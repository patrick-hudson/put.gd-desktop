#!/usr/bin/env python3
"""Grade a recorded or exported clip of the counter pattern, frame by frame.

  clips.py grade '<json>'    grade one exported file against the recording it came from
  clips.py source '<json>'   grade the recording itself: moving, in real time, pause left out
  clips.py around '<json>'   a recording of the whole screen shows nothing beside the pattern
  clips.py tone FILE SECONDS START END    raw 48 kHz mono s16le: 440 Hz, 880 Hz between START and END
  clips.py take-one-out FILE    a GIF or WebP loses two pictures in a row, and the one before them stays for their time

Runs on the machine that made the clip, with the standard library, FFmpeg and (for GIF and WebP,
whose FFmpeg decoders lose frames or timing) Pillow. Every picture carries a 16-bit counter that
advances 120 times a second, so each decoded frame names the moment it was drawn. The caller passes
what it asked put.gd for (trim, cuts, covers, sound, size, and ``marks`` when it also drew or blurred
something, which is not compared); nothing here reads put.gd's own account
of its edit. The answer is one JSON object: ``problems`` holds a plain sentence for each wrong
outcome, ``facts`` the measurements. Exit 3 means the file could not be judged here (a tool is
missing), which is never a result about put.gd.

One grader for what the 9027 release checked by hand with frames27.py, grade27.py and movie32.py.
"""
import array
import bisect
from collections import Counter
import json
import math
from pathlib import Path
import shutil
from statistics import median
import subprocess
import sys

# The pattern, in its own 640 x 320 pixels (fixtures/counter_pattern.py draws it).
WIDTH, HEIGHT = 640, 320
BITS, BIT_WIDTH, BIT_ROWS = 16, 40, (16, 28, 40)
RATE = 120                          # counter steps a second
PANEL = (48, 112, 224, 128)         # flat bright area: a cover here is dark, its surroundings stay bright
DIGITS = (308, 132, 264, 86)        # the number for people to read
BESIDE_DIGITS = (322, 535, 558)     # empty places in that box
SQUARE, BOARD_TOP = 32, 56          # the board, which moves two pixels to the right with every counter step
VIDEO, ANIMATION = ('mp4', 'webm', 'mkv'), ('gif', 'webp')
CODECS = {'h264': 'h264', 'h265': 'hevc', 'vp9': 'vp9'}
# What the container's own clock can express, in milliseconds.
STAMP = {'mp4': 1.0, 'webm': 1.0, 'mkv': 1.0, 'webp': 1.0, 'gif': 10.0}
# How early the last picture of a WebP may end: put.gd cuts both its start and its 66.67 ms to whole milliseconds.
# Measured in nine exports: 0.67, 1.00 or 1.33 ms, by the number of pictures. All other times were within 1 ms.
WEBP_LAST = 1.34
EDGE = 250                          # ms between a press and the first or last picture
FIRST = 200                         # ms the very first picture may be off the clock of all that follow: seen up to 167
OFF = 150                           # ms any later picture may be off that clock
LOAD = 1000                         # ms: what a busy machine may explain. More than this is a fault, whatever the load was
PER_SECOND = 14                     # different pictures: 30 are asked for, 26 or more come, and put.gd never goes below 15
SHARE = .7                          # of the pictures are different ones, however many were asked for
ANIMATION_FPS = 15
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

    def cover(self, rect, margin=4, others=()):
        """(brightest patch inside RECT, darkest patch just outside it). A patch that lies under one of the OTHERS is dark because of that one."""
        x, y, w, h = rect
        step = max(8, w // 8)
        inside = [mean(self.strip(px, py, min(step, x + w - margin - px)))
                  for py in range(y + margin, y + h - margin, 4)
                  for px in range(x + margin, x + w - margin - 1, step)]
        rows = [y - 2 * margin, y + h + 2 * margin - 1]
        around = [(px, py, step) for py in rows for px in range(x, x + w - step + 1, step)]
        around += [(px, py, margin) for px in (x - 3 * margin, x + w + 2 * margin) for py in range(y, y + h, 4)]
        free = lambda px, py, wide: not any(left < px + wide and px < left + across and top <= py < top + down for left, top, across, down in others)
        return max(inside), min((mean(self.strip(*patch)) for patch in around if free(*patch)), default=255)

    def strange(self, number, leave_out=()):
        """How many places are not as the drawing with this NUMBER has them: two in each square of the
        board, and the empty dark parts beside the digits.

        The panel, the digits and the rectangles in LEAVE_OUT are not looked at."""
        def seen(x, y, areas):
            return 8 <= x <= WIDTH - 8 and not any(left - 12 < x < left + w + 12 and top - 12 < y < top + h + 12 for left, top, w, h in areas)
        offset = number * 2 % (2 * SQUARE) - SQUARE + SQUARE // 2
        places = [(x, BOARD_TOP + row * SQUARE + part, (column + row) % 2)
                  for row in range((HEIGHT - BOARD_TOP) // SQUARE) for part in (8, 24) for column in range(-1, WIDTH // SQUARE + 2)
                  if seen(x := column * SQUARE + offset, BOARD_TOP + row * SQUARE + part, (PANEL, DIGITS, *leave_out))]
        places += [(x, y, 0) for x in BESIDE_DIGITS for y in range(DIGITS[1] + 8, DIGITS[1] + DIGITS[3], 14) if seen(x, y, leave_out)]
        return sum((mean(self.strip(x - 4, y, 8)) > 132) != bool(light) for x, y, light in places)


# A mouse pointer may lie on a square or two; a window over the pattern hides more.
STRANGE_PLACES = 6


def listed(indexes):
    return ', '.join(map(str, indexes[:6])) + ('…' if len(indexes) > 6 else '')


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


def in_time(rows, tick=1000 / ANIMATION_FPS):
    """(start, duration, picture) for each frame's time. WebP stores two equal neighbours as one picture that
    stays twice as long, so its stored pictures cannot be counted: such a one comes twice here."""
    for start, duration, picture in rows:
        times = max(1, round(duration / tick))
        for i in range(times):
            yield start + i * duration / times, duration / times, picture


def stored_pictures(path):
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
    source = in_time(stored_pictures(path)) if Path(path).suffix[1:] in ANIMATION else video_frames(path, crop)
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


def wrong_size(size, wanted, off=0):
    """OFF: how many pixels a side may differ. A scale like 1.25 leaves half pixels to round."""
    if any(abs(one - other) > off for one, other in zip(size, wanted)):
        return ['the picture is %d x %d, not %d x %d' % (*size, *wanted)]
    return []


def misplaced(rows):
    """The sides on which a clip of more than the pattern shows its bright surroundings where the pattern's dark edge must be."""
    edges = {'left': (0, 28, 1), 'right': (WIDTH - 1, 28, 1), 'top': (100, 0, 440)}
    return [side for side, strip in edges.items() if median(mean(picture.strip(*strip)) for *_, picture in rows) > 65]


def check_source(plan):
    """The recording itself is a fair witness: it moves, runs in real time and leaves the pause out.

    size: what the recorded area has on this screen. sound: whether it was asked for; marker: [earliest, latest] ms at
    which the 880 Hz of the test tone begin. each: facts['each'] is [ms, number] of every frame. fps: what was asked for, 30 if it isn't said. facts['slow']: those of the problems that a busy machine may explain; facts['few']: the one about too few pictures."""
    _, _, width, height, tracks = container(plan['path'])
    problems = wrong_size([width, height], plan['size'], off=2) if plan.get('size') else []
    if problems:
        return problems, {'size': [width, height]}
    rows = frames(plan['path'], plan.get('crop'))
    counters = [row[2] for row in rows]
    facts = {'frames': len(rows), 'seconds': round((rows[-1][0] + rows[-1][1]) / 1000, 3), 'pictures': len(set(counters))}

    def late(problem, by):
        problems.append(problem)
        if by <= LOAD:
            facts.setdefault('slow', []).append(problem)
    unread = sum(c is None for c in counters)
    if unread:
        problems.append('%d recorded frames have no readable counter' % unread)
        return problems, facts
    if plan.get('each'):
        facts['each'] = [[row[0], row[2]] for row in rows]
    enough = min(PER_SECOND, plan.get('fps', 30) * SHARE)
    if len(set(counters)) < len(rows) * SHARE:
        problems.append('the recorded pattern does not move: %d different pictures in %d frames' % (len(set(counters)), len(rows)))
        if len(set(counters)) < 2:
            return problems, facts
        facts['few'] = problems[-1:]
    elif len(set(counters)) < facts['seconds'] * enough:
        late('only %.1f different pictures a second' % (len(set(counters)) / facts['seconds']),
             (facts['seconds'] - len(set(counters)) / enough) * 1000)
    if plan.get('crop') and (sides := misplaced(rows)):
        problems.append('the recorded area does not lie where it was chosen: what is around the pattern shows on its ' + ' and '.join(sides))
    painted = [i for i, (_, _, counter, picture) in enumerate(rows) if picture.strange(counter) >= STRANGE_PLACES]
    if painted:
        facts['painted'] = [painted[0], painted[-1], len(painted)]
        problems.append('something else is in the picture of %d recorded frames (%s)' % (len(painted), listed(painted)))
    for end, counter in (('first', counters[0]), ('last', counters[-1])):
        if plan.get(end):       # [earliest, latest] time in ms after number 0 at which this end was on the screen
            low, high = (int(at * RATE / 1000) for at in plan[end])
            facts[end] = [low, counter, high]
            slack = EDGE * RATE // 1000
            if (counter - low + slack) % 2 ** BITS > high - low + 2 * slack:
                off = min((low - counter) % 2 ** BITS, (counter - high) % 2 ** BITS) * 1000 / RATE
                late('the %s picture has the number %d, not one of %d to %d that were on the screen then' % (end, counter, low, high), off)
    if any(after < before for before, after in zip(counters, counters[1:])):
        problems.append('recorded frames are out of order')
    # How far the screen went on between two frames beyond the clip's clock. More than this may only be missing at a pause.
    ahead = [0] + [(counters[i] - counters[i - 1]) * 1000 / RATE - (rows[i][0] - rows[i - 1][0]) for i in range(1, len(rows))]
    second = next((i for i, counter in enumerate(counters) if counter != counters[0]), 0)
    left_out, places, off = [], [], sum(ahead[:second])
    for i in range(second, len(rows)):
        if ahead[i] > 250 and i > second:
            left_out.append((round(rows[i][0]), round(ahead[i])))
        else:
            off += ahead[i]
        if counters[i] != counters[i - 1]:      # one that stands still is late until the next comes
            places.append((off, rows[i][0]))
    # The clock is the middle of all pictures but the first, which can be a little older or younger than its place says.
    clock = median(off for off, _ in places)
    facts['firstOffMs'] = round(clock)
    if abs(clock) > FIRST:
        late('the first picture is %d ms off the clock' % round(clock), abs(clock))
    pauses = plan.get('pauses') or []
    facts['leftOut'] = left_out
    if len(left_out) != len(pauses):
        # The shortest ones are those that nobody paused. A pause that isn't there is no matter of load.
        extra = sorted(left_out, key=lambda one: one[1])[:max(0, len(left_out) - len(pauses))]
        late('%d stretches are missing from the recording, %d were paused' % (len(left_out), len(pauses)), sum(lost for _, lost in extra) if extra else math.inf)
        left_out = [one for one in left_out if one not in extra]
    # A pause is [earliest, latest] clip time and [shortest, longest] length, all in ms: put.gd
    # stopped somewhere inside the calls that asked it to.
    for (at, lost), (earliest, latest, least, most) in zip(left_out, pauses):
        if not (earliest - 100 <= at <= latest + 100 and least - 100 <= lost <= most + 100):
            late('a pause of %d to %d ms, %d to %d ms in, shows as %d ms missing at %d ms' % (least, most, earliest, latest, lost, at),
                 max(earliest - at, at - latest, least - lost, lost - most))
    worst = max(places, key=lambda place: abs(place[0] - clock))
    facts['driftMs'], facts['worstMs'] = round(places[-1][0] - clock), round(worst[0] - clock)
    if abs(worst[0] - clock) > OFF:
        late('the recording does not run in real time: off by %d ms at %d ms' % (facts['worstMs'], worst[1]), abs(worst[0] - clock))
    if tracks and not plan.get('sound'):
        problems.append('the recording has a sound track that was not asked for')
    if plan.get('sound') and not tracks:
        problems.append('the recording has no sound track')
    elif plan.get('sound'):
        problems += recorded_sound(plan, facts)
    return problems, facts


def recorded_sound(plan, facts):
    """The test tone lasts as long as the picture, and its marker is heard when it was played. A gap in between is not looked for."""
    heard, problems = sound(plan['path']), []
    marked = [i for i, level in enumerate(heard['cut']) if level > .01]
    tone = [i for i, level in enumerate(heard['kept']) if level > .01]
    first, last = (tone[0] / 10, tone[-1] / 10 + .1) if tone else (0, 0)
    facts['sound'] = {'seconds': round(heard['seconds'], 3), 'marked': marked, 'heard': [first, last]}
    if abs(heard['seconds'] - facts['seconds']) > EDGE / 1000 or first > 2 * EDGE / 1000 or last < facts['seconds'] - 2 * EDGE / 1000:
        problems.append('the tone is heard from %.1f to %.1f s of %.2f s of sound, the picture lasts %.2f s' % (first, last, heard['seconds'], facts['seconds']))
    if not marked:
        return problems + ['the marker tone that the cut must remove was never recorded']
    if plan.get('marker'):
        low, high = plan['marker']
        if not (low - EDGE <= marked[0] * 100 <= high + EDGE and 4 <= len(marked) <= 8 and marked[-1] - marked[0] < 8):
            problems.append('the marker tone is heard from %.1f to %.1f s, not for 0.6 s from %.1f to %.1f s on' % (marked[0] / 10, marked[-1] / 10 + .1, low / 1000, high / 1000))
    return problems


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
    problems += wrong_size([width, height], plan.get('size') or container(plan['working'])[2:4])
    rows = frames(path)
    ticks, tick, slack = round(kept * fps / 1000), 1000 / fps, STAMP[kind] + .01
    facts = {'container': name, 'codec': codec, 'size': [width, height], 'bytes': Path(path).stat().st_size,
             'frames': len(rows), 'wantedFrames': ticks, 'endsMs': round(rows[-1][0] + rows[-1][1], 2), 'sourceFrames': len(source)}
    if kind in ('gif', 'webp'):
        # These keep the whole frames that fit in the kept time. The container rounds that time to a
        # millisecond, so at a frame's edge the last one may or may not still fit.
        ticks = max(1, int(kept * fps / 1000 + 1e-6))
        if len(rows) == max(1, int((kept - 1) * fps / 1000)):
            ticks = len(rows)
        facts['wantedFrames'], kept = ticks, ticks * tick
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
        # The output is whole frames, so a join lies on the frame nearest to the kept time before it.
        seams.append((round(total * fps / 1000), total, total + end - start, start))
        total += end - start
    wrong = {}

    def note(what, index):
        wrong.setdefault(what, []).append(index)

    covered = {i: [] for i in range(len(plan.get('masks') or []))}
    for index, (start, duration, counter, picture) in enumerate(rows):
        ideal = index * tick
        early = WEBP_LAST if kind == 'webp' and index == len(rows) - 1 else slack
        if abs(start - ideal) > slack or not -early <= start + duration - ideal - tick <= slack:
            note('not shown at their own time', index)
        first, _, _, at = next(s for s in reversed(seams) if s[0] <= index)
        moment = at + (index - first) * tick           # the source time this frame must show
        if counter is None:
            note('without a readable counter', index)
            continue
        if counter not in drawn:
            note('that were never recorded', index)
            continue
        if not plan.get('marks') and picture.strange(counter, [m['rect'] for m in plan.get('masks') or []]) >= STRANGE_PLACES:
            note('with something else in the picture', index)
        shown, until = min(drawn[counter], key=lambda span: abs(span[0] - moment))
        held = source[max(0, bisect.bisect_right(source_starts, moment + .01) - 1)][2] == counter
        if not held and abs(shown - moment) > frame + slack:
            removed = not any(at - frame <= shown < at + high - low for _, low, high, at in seams)
            note('from footage that was cut away' if removed else 'from the wrong moment', index)
        # Needed when the picture was captured under the cover, or its place in the output is.
        needed = [shown < mask['end'] - .01 and until > mask['start'] + .01
                  or moment < mask['end'] - .01 and moment + tick > mask['start'] + .01 for mask in plan.get('masks') or []]
        edges = [min(abs(shown - mask['start']), abs(shown - mask['end']), abs(until - mask['start'])) <= frame + slack
                 for mask in plan.get('masks') or []]
        for number, (mask, hidden, edge) in enumerate(zip(plan.get('masks') or [], needed, edges)):
            # Only a cover that is there in this very frame can be what makes the place beside this one dark.
            there = [m['rect'] for i, m in enumerate(plan['masks']) if i != number and (needed[i] or edges[i])]
            inside, outside = picture.cover(mask['rect'], others=there)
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
        problems.append('%d frames %s (%s)' % (len(indexes), what, listed(indexes)))
    ends = [rows[0][2], rows[-1][2]]
    if plan.get('numbers') and ends != plan['numbers']:
        problems.append('it runs from number %s to %s, but %d and %d were on the screen when it was trimmed' % (*ends, *plan['numbers']))
    pictures = len({row[2] for row in rows})
    facts.update(ends=ends, pictures=pictures, covered=[[v[0], v[-1], len(v)] if v else [] for v in covered.values()],
                 joins=[[rows[i - 1][2], rows[i][2]] for s in seams[1:] if 0 < (i := s[0]) < len(rows)])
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


def check_around(plan):
    """A recording of the whole screen shows only the plain cover around the pattern, looked at four times a second.

    crop: where the pattern is, [x, y, width, height]. until: ms, the end of the part to look at.
    first: [earliest, latest] ms after number 0 at which it began. pointer: the pixels that a mouse pointer may take."""
    _, codec, width, height, _ = container(plan['path'])
    left, top, wide, high = plan['crop']
    size, margin = width * height, 8        # compression smears the pattern's edge a little
    raw = run([decoder(codec), '-nostdin', '-v', 'error', '-xerror', '-i', plan['path'], '-map', '0:v:0', '-t', '%.3f' % (plan['until'] / 1000),
               '-vf', 'fps=4', '-pix_fmt', 'gray', '-f', 'rawvideo', '-'])
    pictures = [raw[at:at + size] for at in range(0, len(raw) - size + 1, size)]
    counters = [Picture(b''.join(picture[y * width + left:y * width + left + wide] for y in range(top, top + high)), wide, high).counter()
                for picture in (pictures[:1] + pictures[-1:])]
    facts, problems, found = {'pictures': len(pictures), 'counters': counters}, [], []
    low, late = (int(at * RATE / 1000) for at in plan['first'])
    if len(pictures) < 4 or None in counters or counters[0] == counters[1]:
        problems.append('the recording of the whole screen does not show the moving pattern')
    elif (counters[0] - low + RATE // 2) % 2 ** BITS > late - low + RATE:       # a half second more at either end: fps=4 rounds
        problems.append('it begins with the number %d, not one of %d to %d that were on the screen then' % (counters[0], low, late))
    for picture in pictures:
        plain = Counter(picture[::97]).most_common(1)[0][0]
        other = picture.translate(bytes(abs(level - plain) > 20 for level in range(256)))
        rows = []
        for y in range(height):
            row = other[y * width:(y + 1) * width]
            if top - margin <= y < top + high + margin:
                row = row[:max(0, left - margin)] + bytes(wide + 2 * margin) + row[left + wide + margin:]
            if (first := row.find(1)) >= 0:
                rows.append((y, first, row.rfind(1)))
        if rows:
            x, y = min(row[1] for row in rows), rows[0][0]
            box = [x, y, max(row[2] for row in rows) + 1 - x, rows[-1][0] + 1 - y]
            if max(box[2:]) > plan['pointer']:
                found.append(box)
    if found:
        facts['beside'] = found[-1]
        problems.append('something lies beside the pattern in %d of %d pictures, last at %s' % (len(found), len(pictures), found[-1]))
    return problems, facts


def take_one_out(path):
    """For a red run: two pictures in a row leave the file, where the one before them is then the oldest. A single one is still
    shown within the time that a recorded picture may be late."""
    from PIL import Image
    image, pictures, stay = Image.open(path), [], []
    numbers = [picture.counter() for *_, picture in stored_pictures(path)]
    for i in range(image.n_frames):
        image.seek(i)
        image.load()
        pictures.append(image.convert('RGB'))
        stay.append(image.info['duration'])
    gone = max(range(1, len(numbers) - 2), key=lambda i: numbers[i + 1] - numbers[i - 1])
    stay[gone - 1] += stay.pop(gone) + stay.pop(gone)
    del pictures[gone:gone + 2]
    pictures[0].save(path, save_all=True, append_images=pictures[1:], duration=stay, loop=0)


def main(arguments):
    if arguments[0] == 'tone':
        write_tone(arguments[1], *map(float, arguments[2:5]))
        return 0
    if arguments[0] == 'take-one-out':
        take_one_out(arguments[1])
        return 0
    try:
        problems, facts = {'grade': check_export, 'source': check_source, 'around': check_around}[arguments[0]](json.loads(arguments[1]))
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
