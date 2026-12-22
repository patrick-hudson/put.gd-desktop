#!/usr/bin/env python3
"""Grade a recorded or exported clip of the counter pattern, frame by frame.

  clips.py grade '<json>'    grade one exported file against the recording it came from
  clips.py source '<json>'   grade the recording itself: moving, in real time, pause left out
  clips.py tone FILE SECONDS START END    raw 48 kHz mono s16le: 440 Hz, 880 Hz between START and END

Runs on the machine that made the clip, with the standard library, FFmpeg and (for GIF and WebP,
whose FFmpeg decoders lose frames or timing) Pillow. Every picture carries a 16-bit counter that
advances 120 times a second, so each decoded frame names the moment it was drawn. The caller passes
what it asked put.gd for (trim, cuts, covers, sound, size); nothing here reads put.gd's own account
of its edit. The answer is one JSON object: ``problems`` holds a plain sentence for each wrong
outcome, ``facts`` the measurements. Exit 3 means the file could not be judged here (a tool is
missing), which is never a result about put.gd.

One grader for what the 9027 release checked by hand with frames27.py, grade27.py and movie32.py.
"""
import array
import bisect
import json
import math
from pathlib import Path
import shutil
import subprocess
import sys

# The pattern, in its own 640 x 320 pixels (fixtures/counter_pattern.py draws it).
WIDTH, HEIGHT = 640, 320
BITS, BIT_WIDTH, BIT_ROWS = 16, 40, (16, 28, 40)
RATE = 120                          # counter steps a second
PANEL = (48, 112, 224, 128)         # flat bright area: a cover here is dark, its surroundings stay bright
VIDEO, ANIMATION = ('mp4', 'webm', 'mkv'), ('gif', 'webp')
CODECS = {'h264': 'h264', 'h265': 'hevc', 'vp9': 'vp9'}
# What the container's own clock can express, in milliseconds.
STAMP = {'mp4': 1.0, 'webm': 1.0, 'mkv': 1.0, 'webp': 1.0, 'gif': 10.0}
SOUND = 48000
WINDOW = SOUND // 10                # 100 ms: whole periods of both tones


class Unjudged(Exception):
    """This machine cannot read the file; not a result."""


def run(arguments):
    if not shutil.which(arguments[0]):
        raise Unjudged(arguments[0] + ' is not installed here')
    return subprocess.run(['nice', *arguments], check=True, stdin=subprocess.DEVNULL, capture_output=True, timeout=120).stdout


def mean(values):
    return sum(values) / len(values)


class Picture:
    """One grey frame, addressed in pattern pixels whatever size the export has."""

    def __init__(self, data, width, height):
        self.data, self.width = data, width
        self.sx, self.sy = width / WIDTH, height / HEIGHT

    def strip(self, x, y, w):
        row = int(y * self.sy) * self.width
        return self.data[row + int(x * self.sx):row + max(int(x * self.sx) + 1, int((x + w) * self.sx))]

    def counter(self):
        """The drawn number, or None when a bit is neither black nor white."""
        value = 0
        for bit in range(BITS):
            level = mean([mean(self.strip(bit * BIT_WIDTH + 12, y, 16)) for y in BIT_ROWS])
            if 70 < level < 185:
                return None
            value |= (level >= 185) << bit
        return value

    def cover(self, rect, margin=4):
        """(brightest patch inside RECT, darkest patch just outside it)."""
        x, y, w, h = rect
        step = max(8, w // 8)
        inside = [mean(self.strip(px, py, min(step, x + w - margin - px)))
                  for py in range(y + margin, y + h - margin, 4)
                  for px in range(x + margin, x + w - margin - 1, step)]
        rows = [y - 2 * margin, y + h + 2 * margin - 1]
        outside = [mean(self.strip(px, py, step)) for py in rows for px in range(x, x + w - step + 1, step)]
        outside += [mean(self.strip(px, py, margin)) for px in (x - 3 * margin, x + w + 2 * margin)
                    for py in range(y, y + h, 4)]
        return max(inside), min(outside)


def software_decoder(line, codec):
    """Whether this line of `ffmpeg -decoders` decodes CODEC without special hardware: its own decoder, or a
    library's (libopenh264). hevc_qsv, hevc_cuvid and hevc_v4l2m2m are listed on machines that can't use them."""
    name = (line.split() + ['', ''])[1]
    return name == codec or name.startswith('lib') and line.rstrip().endswith('(codec %s)' % codec)


def decoder(codec):
    """The FFmpeg that can decode CODEC: Fedora's and NixOS's leave H.265 out, so the suite brings one."""
    for name in ('ffmpeg', 'ffmpeg-full', str(Path.home() / '.local/bin/ffmpeg-full')):
        if shutil.which(name) and any(software_decoder(line, codec) for line in
                                      run([name, '-hide_banner', '-v', 'error', '-decoders']).decode().splitlines()):
            return name
    raise Unjudged('no FFmpeg here decodes ' + codec)


def video_frames(path, crop=None):
    """(start ms, duration ms, Picture) for every frame FFmpeg decodes; none added, none dropped.

    crop: where the pattern is, [x, y, width, height], when the recording shows more than it."""
    meta = json.loads(run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                           'stream=codec_name,width,height:packet=pts_time,duration_time', '-of', 'json', path]))
    stream = meta['streams'][0]
    width, height = stream['width'], stream['height']
    # In display order. Each packet is one frame here, and the decoded count below must agree.
    packets = sorted((float(p['pts_time']) * 1000, float(p.get('duration_time') or 0) * 1000) for p in meta['packets'])
    stamps = [start for start, _ in packets] + [sum(packets[-1])]
    raw = run([decoder(stream['codec_name']), '-nostdin', '-v', 'error', '-xerror', '-i', path, '-map', '0:v:0',
               '-fps_mode', 'passthrough', *(['-vf', 'crop=%d:%d:%d:%d' % (*crop[2:], *crop[:2])] if crop else []), '-pix_fmt', 'gray', '-f', 'rawvideo', '-'])
    if crop:
        width, height = crop[2:]
    size = width * height
    if len(raw) != size * len(packets):
        raise ValueError('%d pictures decoded from %d packets' % (len(raw) // size, len(packets)))
    for i, (start, end) in enumerate(zip(stamps, stamps[1:])):
        yield start, end - start, Picture(raw[i * size:(i + 1) * size], width, height)


def animation_frames(path):
    try:
        from PIL import Image
    except ImportError:
        raise Unjudged('Pillow is not installed here')
    image, at = Image.open(path), 0
    for number in range(getattr(image, 'n_frames', 1)):
        image.seek(number)
        image.load()
        duration = image.info.get('duration', 0)
        yield at, duration, Picture(image.convert('L').tobytes(), *image.size)
        at += duration


def frames(path, crop=None):
    """[start ms, duration ms, counter, Picture] rows."""
    source = animation_frames(path) if Path(path).suffix[1:] in ANIMATION else video_frames(path, crop)
    return [[start, duration, picture.counter(), picture] for start, duration, picture in source]


def container(path):
    """(container name, video codec, width, height, number of sound streams)."""
    if Path(path).suffix[1:] in ANIMATION:
        try:
            from PIL import Image
        except ImportError:
            raise Unjudged('Pillow is not installed here')
        image = Image.open(path)
        return image.format.lower(), image.format.lower(), image.width, image.height, 0
    meta = json.loads(run(['ffprobe', '-v', 'error', '-show_streams', '-show_format', '-of', 'json', path]))
    video = [s for s in meta['streams'] if s['codec_type'] == 'video']
    names = meta['format']['format_name'].split(',')
    suffix = Path(path).suffix[1:]
    return (suffix if suffix in names or (suffix == 'mkv' and 'matroska' in names) else names[0], video[0]['codec_name'],
            video[0]['width'], video[0]['height'], sum(s['codec_type'] == 'audio' for s in meta['streams']))


def tone_level(samples, hertz):
    """Amplitude of one tone in a window that holds whole periods of it (Goertzel)."""
    turn = 2 * math.cos(2 * math.pi * hertz / SOUND)
    one = two = 0.0
    for sample in samples:
        one, two = sample + turn * one - two, one
    return 2 * math.sqrt(max(0.0, one * one + two * two - turn * one * two)) / len(samples)


def sound(path):
    """Seconds of sound, and the 440 and 880 Hz levels of every 100 ms."""
    samples = array.array('f')
    samples.frombytes(run(['ffmpeg', '-nostdin', '-v', 'error', '-i', path, '-map', '0:a:0', '-ac', '1',
                           '-ar', str(SOUND), '-f', 'f32le', '-']))
    windows = [samples[i:i + WINDOW] for i in range(0, len(samples) - WINDOW + 1, WINDOW)]
    return {'seconds': len(samples) / SOUND, 'kept': [round(tone_level(w, 440), 4) for w in windows],
            'cut': [round(tone_level(w, 880), 4) for w in windows]}


def kept_spans(trim, cuts, duration):
    """Source time [start, end] in ms that an export keeps: the trim minus every cut."""
    spans = [[trim[0], trim[1] if trim[1] is not None else duration]]
    for low, high in sorted(cuts):
        spans = [part for start, end in spans
                 for part in ([start, min(end, low)], [max(start, high), end]) if part[1] > part[0]]
    return spans


def check_source(plan):
    """The recording itself is a fair witness: it moves, runs in real time and leaves the pause out."""
    problems, rows = [], frames(plan['path'], plan.get('crop'))
    counters = [row[2] for row in rows]
    facts = {'frames': len(rows), 'seconds': round((rows[-1][0] + rows[-1][1]) / 1000, 3), 'pictures': len(set(counters))}
    unread = sum(c is None for c in counters)
    if unread:
        problems.append('%d recorded frames have no readable counter' % unread)
        return problems, facts
    if len(set(counters)) < len(rows) * .7:
        problems.append('the recorded pattern does not move: %d different pictures in %d frames' % (len(set(counters)), len(rows)))
        return problems, facts
    # Time the picture lost against the clip's clock. It may only happen at a pause.
    jumps = [(rows[i][0], (counters[i] - counters[i - 1]) * 1000 / RATE - (rows[i][0] - rows[i - 1][0])) for i in range(1, len(rows))]
    if any(after < before for before, after in zip(counters, counters[1:])):
        problems.append('recorded frames are out of order')
    pauses = plan.get('pauses') or []
    left_out = [(round(at), round(lost)) for at, lost in jumps if lost > 250]
    facts['leftOut'] = left_out
    if len(left_out) != len(pauses):
        problems.append('%d stretches are missing from the recording, %d were paused' % (len(left_out), len(pauses)))
    # A pause is [earliest, latest] clip time and [shortest, longest] length, all in ms: put.gd
    # stopped somewhere inside the calls that asked it to.
    for (at, lost), (earliest, latest, least, most) in zip(left_out, pauses):
        if not (earliest - 100 <= at <= latest + 100 and least - 100 <= lost <= most + 100):
            problems.append('a pause of %d to %d ms, %d to %d ms in, shows as %d ms missing at %d ms'
                            % (least, most, earliest, latest, lost, at))
    drift = (counters[-1] - counters[0]) * 1000 / RATE - sum(lost for _, lost in left_out) - (rows[-1][0] - rows[0][0])
    facts['driftMs'] = round(drift, 1)
    if abs(drift) > 150:
        problems.append('the recording does not run in real time: off by %d ms' % drift)
    if plan.get('sound') and not container(plan['path'])[4]:
        problems.append('the recording has no sound track')
    elif plan.get('sound'):
        heard = sound(plan['path'])
        facts['sound'] = {'seconds': round(heard['seconds'], 3), 'marked': [i for i, v in enumerate(heard['cut']) if v > .01]}
        if not facts['sound']['marked']:
            problems.append('the marker tone that the cut must remove was never recorded')
    return problems, facts


def check_export(plan):
    path = plan['path']
    if not Path(path).is_file() or not Path(path).stat().st_size:
        return ['no exported file'], {}
    problems, kind, fps = [], Path(path).suffix[1:], plan['fps']
    source = frames(plan['working'])
    length = source[-1][0] + source[-1][1]
    spans = kept_spans(plan.get('trim') or [0, None], plan.get('cuts') or [], length)
    kept = sum(end - start for start, end in spans)
    name, codec, width, height, tracks = container(path)
    wanted = (plan['format'], CODECS.get(plan.get('codec') or '', plan['format']))
    if (name, codec) != wanted:
        problems.append('the file is %s/%s, not %s/%s' % (name, codec, *wanted))
    if [width, height] != plan.get('size', [WIDTH, HEIGHT]):
        problems.append('the picture is %d x %d, not %d x %d' % (width, height, *plan.get('size', [WIDTH, HEIGHT])))
    rows = frames(path)
    ticks, tick, slack = round(kept * fps / 1000), 1000 / fps, STAMP[kind] + .01
    facts = {'container': name, 'codec': codec, 'size': [width, height], 'bytes': Path(path).stat().st_size,
             'frames': len(rows), 'wantedFrames': ticks, 'endsMs': round(rows[-1][0] + rows[-1][1], 2), 'sourceFrames': len(source)}
    if len(rows) != ticks:
        problems.append('%d frames exported, %d expected for %.3f s at %d fps' % (len(rows), ticks, kept / 1000, fps))
    if abs(rows[-1][0] + rows[-1][1] - kept) > slack + tick / 2:
        problems.append('the file lasts %.0f ms, %.0f ms were kept' % (rows[-1][0] + rows[-1][1], kept))
    drawn = {}
    for start, duration, counter, _ in source:
        drawn.setdefault(counter, []).append((start, start + duration))
    source_starts = [row[0] for row in source]
    frame = 1000 / plan.get('sourceFps', 30)
    seams, total = [], 0
    for start, end in spans:
        seams.append((total, total + end - start, start))
        total += end - start
    wrong = {}

    def note(what, index):
        wrong.setdefault(what, []).append(index)

    covered = {i: [] for i in range(len(plan.get('masks') or []))}
    for index, (start, duration, counter, picture) in enumerate(rows):
        ideal = index * tick
        if abs(start - ideal) > slack or abs(start + duration - ideal - tick) > slack:
            note('not shown at their own time', index)
        low, high, at = next((s for s in seams if s[0] <= ideal + .01 < s[1]), seams[-1])   # put.gd keeps whole microseconds
        moment = at + ideal - low                      # the source time this tick must show
        if counter is None:
            note('without a readable counter', index)
            continue
        if counter not in drawn:
            note('that were never recorded', index)
            continue
        shown, until = min(drawn[counter], key=lambda span: abs(span[0] - moment))
        held = source[max(0, bisect.bisect_right(source_starts, moment + .01) - 1)][2] == counter
        if not held and abs(shown - moment) > frame + slack:
            removed = not any(s[2] - frame <= shown < s[2] + s[1] - s[0] for s in seams)
            note('from footage that was cut away' if removed else 'from the wrong moment', index)
        for number, mask in enumerate(plan.get('masks') or []):
            inside, outside = picture.cover(mask['rect'])
            # Needed when the picture was captured under the cover, or its place in the output is.
            hidden = (shown < mask['end'] - .01 and until > mask['start'] + .01
                      or moment < mask['end'] - .01 and moment + tick > mask['start'] + .01)
            edge = min(abs(shown - mask['start']), abs(shown - mask['end']), abs(until - mask['start'])) <= frame + slack
            if inside < 24:
                covered[number].append(index)
                if not hidden and not edge:
                    note('covered outside the cover\'s time', index)
            elif hidden:
                note('showing what the cover must hide', index)
            elif inside < 200:
                note('partly covered', index)
            if outside < 200:
                note('with the cover spilling over its box', index)
    for what, indexes in wrong.items():
        problems.append('%d frames %s (%s)' % (len(indexes), what, ', '.join(map(str, indexes[:6])) + ('…' if len(indexes) > 6 else '')))
    pictures = len({row[2] for row in rows})
    facts.update(pictures=pictures, covered=[[v[0], v[-1], len(v)] if v else [] for v in covered.values()],
                 joins=[[rows[i - 1][2], rows[i][2]] for s in seams[1:] if 0 < (i := round(s[0] / tick)) < len(rows)])
    if pictures < len(rows) * .7:
        problems.append('the export stands still: %d different pictures in %d frames' % (pictures, len(rows)))
    problems += check_sound(plan, path, tracks, kept, facts)
    return problems, facts


def check_sound(plan, path, tracks, kept, facts):
    if not plan.get('sound'):
        return ['the export has sound that was not asked for'] if tracks else []
    if tracks != 1:
        return ['the export has %d sound tracks, 1 was asked for' % tracks]
    heard, problems = sound(path), []
    # The first and last window hold the encoder's fade, not the tone.
    body = heard['kept'][1:-1]
    facts['sound'] = {'seconds': round(heard['seconds'], 3), 'quietest': min(body, default=0), 'cutTone': max(heard['cut'], default=0)}
    silent = sum(level < .01 for level in body)
    if not body or silent:
        problems.append('%d of %d stretches of the export are silent' % (silent, len(body)))
    if max(heard['cut'], default=0) > .01:
        problems.append('sound from the footage that was cut away is in the export')
    if abs(heard['seconds'] - kept / 1000) > .06:
        problems.append('the sound lasts %.2f s, the picture %.2f s' % (heard['seconds'], kept / 1000))
    return problems


def write_tone(path, seconds, start, end):
    samples, phase = array.array('h'), 0.0
    for i in range(int(SOUND * seconds)):
        phase += 2 * math.pi * (880 if start <= i / SOUND < end else 440) / SOUND
        samples.append(round(2400 * math.sin(phase)))
    if sys.byteorder == 'big':
        samples.byteswap()
    Path(path).write_bytes(samples.tobytes())


def main(arguments):
    if arguments[0] == 'tone':
        write_tone(arguments[1], *map(float, arguments[2:5]))
        return 0
    try:
        problems, facts = {'grade': check_export, 'source': check_source}[arguments[0]](json.loads(arguments[1]))
    except Unjudged as reason:
        print(json.dumps({'unjudged': str(reason)}))
        return 3
    except ValueError as error:
        problems, facts = ['the file does not decode: ' + str(error)], {}
    except subprocess.CalledProcessError as error:
        # The decoder's own refusal of the file is a finding about the file.
        problems, facts = ['the file does not decode: ' + error.stderr.decode(errors='replace').strip()[:200]], {}
    print(json.dumps({'problems': problems, 'facts': facts}))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
