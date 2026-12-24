"""Recording review recipes. Fixtures are fresh, synthetic and private per recipe.

``recording`` supplies id, output_dir and source: a graded recording of the numbered
pattern, and put.gd's own working clip as it was before any edit (clips.py).
``destination`` supplies id and label and configures local saving or an isolated
remote destination before recording.prepare snapshots configuration. No secrets
or publication URLs are written into notes. Error fixtures are opt-in needs.
"""
from __future__ import annotations

import base64
import contextlib
import fnmatch
import io
import json
import shlex
import time
from pathlib import PurePosixPath

from tools.lab.surface_driver.api import RecipeFailed, beside_the_failure
from tools.lab.surface_driver.clips import RATE, Picture
from tools.lab.surface_driver.fixtures.recordings import grade, on_disk, recording, take
from tools.lab.surface_driver.recipes import in_turn
from tools.lab.surface_driver.recipes.dialogs import choose_review_copy
from tools.lab.surface_driver.recipes.recording import CUT, _cli, _copy, _record, _witness, edit_now, judge, received, still, uncut, undone
from tools.lab.surface_driver.recipes.selectors import _broken, _each, _in_turn, _left_out, _new, _press, _proof, _tell, _without, click_format_box, pick_from_list, recipe
from tools.lab.surface_driver.recipes.settings_folders import Folder

REFERENCE = '30-review'
# Each native fixture waits for two captures, then the recipe exercises the
# window and may decode several exports. Keep those phases inside one deadline.
CAPTURE_BUDGET = 240
EXPORT_BUDGET = 480
MULTI_EXPORT_BUDGET = 720

RETRY_PREVIEW = 3114      # Retry preview does not bring the picture back.
STEP_BETWEEN = 3502       # After a click between two pictures Next frame shows the same one again.


def _state(ctx, rid):
    return ctx.call('recording.review', {'id': rid, 'action': 'inspect'})


def _inspect(ctx, rid):
    return ctx.call('recording.inspect', {'id': rid})


def _frame(ctx, label, reference=REFERENCE, window='review'):
    return ctx.frame(label, window=window, reference=reference)


def _open(ctx, fixture_name='recording', *, frame_review=True):
    fixture = ctx.fixture(fixture_name)
    rid = fixture['id']
    ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
    info = _inspect(ctx, rid)
    ctx.expect(info['state'] == 'reviewing', 'fixture is in private review')
    ctx.expect(info['durationUs'] >= 4_000_000, 'moving recording lasts at least four seconds')
    state = _state(ctx, rid)
    ctx.expect(state['visible'] and not state['playing'], 'review is visible and paused')
    ctx.expect(not info['edit']['masks'] and not info['edit'].get('cuts') and info['edit']['trimStart'] == 0
               and info['edit'].get('trimEnd') in (None, info['durationUs']),
               'fresh fixture has no masks, cuts or trim')
    if frame_review:
        _frame(ctx, 'before')
    else:
        ctx.frame('before')
        ctx.review('API full-desktop frames require visual review')
    return rid


def _changed(ctx, rid, revision):
    return ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['edit']['revision'] > revision else None),
                    'resident accepts the real-input edit')


def _point(ctx, state, rect, fx=.5, fy=.5):
    g = ctx.geometry('review')
    if g.get('head', 0) != 0:
        ctx.blocked('Context.click_at/drag cannot select a non-primary head (#672)', issue=672)
    sx, sy = g['width'] / state['size'][0], g['height'] / state['size'][1]
    x, y, w, h = rect
    scale = g.get('scale', 1)
    return (round((g['x'] - g.get('screen_x', 0) + (x + w * fx) * sx) * scale),
            round((g['y'] - g.get('screen_y', 0) + (y + h * fy) * sy) * scale))


def _video(ctx, rid, fx=.5, fy=.5):
    s = _state(ctx, rid)
    return _point(ctx, s, s['video']['rect'], fx, fy)


def _drive(ctx, rid, action, **fields):
    """One recording.review control: the call an agent makes for the button, key or gesture."""
    return ctx.call('recording.review', {'id': rid, 'action': action, **fields})


def _select_time(ctx, rid, start, end):
    """The filmstrip drag, as fractions of the recording (recording.review selectRange)."""
    duration = _inspect(ctx, rid)['durationUs']
    state = _drive(ctx, rid, 'selectRange', start=int(duration * start), end=int(duration * end))
    ctx.expect(state['selection'] and state['selection']['start'] == int(duration * start), 'selectRange selects the span')
    return state


def _arm(ctx, rid, kind='solid'):
    state = _drive(ctx, rid, 'armRedact' if kind == 'solid' else 'armBlur')
    ctx.expect(state['armed'] == kind and state['placement']['kind'] == kind, kind + ' is armed with its placement banner')
    return state


def _add(ctx, rid, kind='solid', centered=False):
    before = _inspect(ctx, rid)['edit']
    _arm(ctx, rid, kind)
    if centered:
        # Enter places on the frame it is meant for and expires after 1 s while
        # that frame loads (W6): press it once the frame is shown.
        ctx.wait(lambda: not _state(ctx, rid)['viewer']['placeWaiting'], 'the placement frame is shown')
        ctx.keys('Return')
    else:
        ctx.drag(_video(ctx, rid, .15, .42), _video(ctx, rid, .35, .65))   # on the pattern's bright panel
    info = _changed(ctx, rid, before['revision'])
    ctx.expect(len(info['edit']['masks']) == len(before['masks']) + 1, 'one mask was placed')
    return info['edit']['masks'][-1]


def _strip(ctx, rid):
    """Window state and a function from source time to the strip's screen point."""
    s = _state(ctx, rid)
    strip, visible = s['timeline']['strip'], s['timeline']['visible']
    span = max(1, visible['end'] - visible['start'])
    def at(time, fy=.5):
        return _point(ctx, s, [strip[0] + (time - visible['start']) / span * strip[2], strip[1], 0, strip[3]], 0, fy)
    return s, at


def _cut(ctx, rid, start=.3, end=.45):
    """Select a span of the recording and cut it: the same edit the filmstrip drag and C make."""
    before = _inspect(ctx, rid)['edit']
    _select_time(ctx, rid, start, end)
    _drive(ctx, rid, 'cut')
    info = _changed(ctx, rid, before['revision'])
    ctx.expect(len(info['edit']['cuts']) == len(before['cuts']) + 1, 'Cut removed the selected span')
    return info['edit']['cuts'][-1]


def _seek(ctx, rid, fraction):
    duration = _inspect(ctx, rid)['durationUs']
    return _drive(ctx, rid, 'seek', time=int(duration * fraction))


def _shown(ctx, rid, target):
    return ctx.wait(lambda: (s if (s := _state(ctx, rid))['playheadUs'] == target
                              and s['preview']['shownUs'] is not None and not s['preview']['stale'] else None),
                    'requested playhead picture is shown')


def _counter(ctx, rid, label, dimmed=False):
    """The number in the picture on screen, read from the pixels of the review window. DIMMED: put.gd shows it at half its brightness."""
    from PIL import Image, ImageOps
    state = _state(ctx, rid)
    frame = ctx.frame(label, window='review')
    with Image.open(ctx.out / frame.path) as image:
        scale = image.width / state['size'][0]
        x, y, w, h = (v * scale for v in state['video']['rect'])
        picture = image.convert('L').crop((round(x), round(y), round(x + w), round(y + h)))
    if dimmed:
        picture = ImageOps.autocontrast(picture, cutoff=2)      # not by the few white pixels of the pointer in it
    number = Picture(picture.tobytes(), *picture.size).counter()
    ctx.expect(number is not None, 'the number in the picture can be read')
    return number


def _numbers_until(ctx, rid, moment):
    """How far the numbers have gone from the recording's first picture to the one at MOMENT."""
    # What the recording itself holds there: its first picture may be up to clips.FIRST off the clock of all others.
    if frames := getattr(ctx, '_each_frame', {}).get(rid):
        return next((n for at, n in frames if at >= moment / 1000 - 1), frames[-1][1]) - frames[0][1]
    return moment * RATE / 1_000_000


def _shows(ctx, rid, label, zero, moment):
    """The picture on screen is the one recorded at MOMENT; ZERO is the number the recording starts with."""
    number = _counter(ctx, rid, label)
    since = _numbers_until(ctx, rid, moment)
    ctx.expect(abs(number - zero - since) <= RATE / 10, 'the window shows the picture of that moment')
    return number


def _moving(ctx, rid, fps, near=.7):
    """Places in the recording, the nearest to NEAR first: (index, numbers of that frame, the one before and two after). All four
    differ, so a step by one frame is seen, and one that stands still or goes two too far as well."""
    frames = ctx._each_frame[rid]
    at = lambda i: frames[i][0] * fps / 1000        # its place, in frames: a few ms are the container's rounding
    places = [(i, [n for _, n in frames[i - 1:i + 3]]) for i in range(1, len(frames) - 2)
              if all(abs(at(j) - j) < .1 for j in range(i - 1, i + 3)) and len({n for _, n in frames[i - 1:i + 3]}) == 4]
    places = sorted((p for p in places if abs(p[0] / len(frames) - near) < .15), key=lambda p: abs(p[0] / len(frames) - near))
    if not places:
        ctx.blocked('this recording has no four different pictures in a row where the steps are tried')
    return places


def _nominal_frame_time(time, fps, step=0):
    # The time field and frame-step shortcut snap to the configured FPS grid.
    index = (time * fps + 500_000) // 1_000_000 + step
    return (index * 1_000_000 + fps // 2) // fps


def _select_mask(ctx, rid, mask):
    ctx.expect(_drive(ctx, rid, 'selectEdit', kind='cover', editId=mask['id'])['selectedEdit']['id'] == mask['id'], 'Edits selects the cover')


FORMAT_NAMES = {
    ('mp4', 'h264'): 'Compatible video — MP4 (H.264)',
    ('mp4', 'h265'): 'Smaller video — MP4 (H.265)',
    ('webm', 'vp9'): 'Browser video — WebM (VP9)',
    ('gif', ''): 'Animated GIF',
    ('webp', ''): 'Animated WebP',
}


def _menu_choice(ctx, menu, selector):
    ctx.profile.setdefault('windows', {})[menu] = {'owner': 'review', 'popup': True, 'title': '.*'}
    ctx.click(selector, window=menu)


def _choose_format(ctx, rid, fmt, codec=''):
    pid = ctx.geometry('review')['pid']
    click_format_box(ctx, pid, lambda box: ctx.click(box, window='review'))
    pick_from_list(ctx, pid, FORMAT_NAMES[fmt, codec])
    choice = {'format': fmt, 'codec': codec}
    ctx.wait(lambda: _state(ctx, rid)['format'] == choice, 'the window accepts the menu selection')

    def accepted():
        config = _inspect(ctx, rid)['config']
        return config['format'] == fmt and config.get('codec', '') == codec

    ctx.wait(accepted, 'resident accepts format choice')


def _verify(ctx, path, info):
    """Grade an export against INFO, the edit the gestures left behind, read before the export began.

    Each recipe checks its own gestures against that edit. Only solid covers on the pattern's bright
    panel can be read back from the picture.
    """
    edit, config, scale = info['edit'], info['config'], info['canvas'][0] / 640
    masks = [dict(m, rect=[round(v / scale) for v in m['rect']]) for m in edit['masks'] if m['kind'] == 'solid']
    end = edit.get('trimEnd')
    judge(ctx, path, ctx.fixture('recording')['source'], trim=[edit['trimStart'], end],
           cuts=[[c['start'], c['end']] for c in edit.get('cuts') or []], masks=masks, marks=len(masks) < len(edit['masks']),
           fmt=config['format'], codec=config.get('codec', ''), numbers=info.get('numbers'))


def _saved_copy_actions(state):
    """The saved-copy status's actions the status band shows now."""
    return {a['drive'].get('action') for row in state['statusRow'] for a in row['actions']
            } & {'copyPath', 'showInFolder', 'dismissSavedCopy'}


def _written(ctx, rid, path, retry=False):
    """The export ended at PATH and belongs to the current edit."""
    # A retry targets the path the failed export already holds: only its new result counts.
    done = ('saved',) if retry else ('saved', 'failed')
    info = ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['state'] == 'reviewing'
                            and (s.get('lastExport') or {}).get('path') == path
                            and (s.get('lastExport') or {}).get('status') in done else None),
                    'export finishes at requested path', timeout=180)
    ctx.expect(info['lastExport'].get('revision') == info['edit']['revision'], 'copy export matches current edit revision')
    ctx.expect(info['lastExport']['status'] == 'saved', 'copy export succeeded')
    return info


def _saved(ctx, rid, path, asked, retry=False):
    """The same, and the file holds every frame ASKED describes."""
    info = _written(ctx, rid, path, retry)
    ctx.break_here()
    _verify(ctx, path, asked)
    return info


def _export(ctx, rid, name='review-check'):
    asked = _inspect(ctx, rid)
    ctx.break_here()
    path = str(PurePosixPath(ctx.fixture('recording')['output_dir']) / (name + '.' + asked['config']['format']))
    ctx.call('recording.saveCopy', {'id': rid, 'path': path, 'overwrite': False})
    return _saved(ctx, rid, path, asked)


WATCH = """
import json, os, subprocess, time, traceback
command = ['putgd-cli', '--socket', os.environ['XDG_RUNTIME_DIR'] + '/putgd/session.sock', '--params-stdin', 'recording.review']
# The desktop's sound server is in the desktop's own runtime folder, not in the check's.
desktop = dict(os.environ, XDG_RUNTIME_DIR=os.environ.get('PIPEWIRE_RUNTIME_DIR') or os.environ['XDG_RUNTIME_DIR'])
def run(command, **more):
    return subprocess.run(command, text=True, capture_output=True, timeout=5, check=True, **more).stdout
def look():
    before = time.monotonic()
    state = json.loads(run(command, input=REQUEST))['result']
    return [before, time.monotonic(), state['playheadUs'], state['playing']]
def streams():
    # What plays into the desktop's sound server: {number: whose it is}.
    own = lambda s: s.get('properties', {})
    return {s['index']: '%s, %s' % (own(s).get('application.name', '?'), own(s).get('application.process.binary', '?'))
            for s in json.loads(run(['pactl', '-f', 'json', 'list', 'sink-inputs'], env=desktop) or '[]')}
def heard(before, now):
    # Aurora's speech service keeps a silent stream open for good. One that is put.gd's counts, whenever it was opened.
    return [whose for number, whose in now.items() if number not in before or 'putgd' in whose or 'put.gd' in whose]
def watch():
    rows, sounds, limit, already = [], None, time.monotonic() + 15, streams()
    while not (row := look())[3] and time.monotonic() < limit: pass
    until = time.monotonic() + SECONDS
    while row[3] and time.monotonic() < until:
        rows.append(row)
        if sounds is None: sounds = heard(already, streams())
        row = look()
    return {'rows': rows, 'last': row, 'sounds': sounds}
try: seen = watch()
except Exception: seen = {'wrong': traceback.format_exc()[-600:]}
with open(ANSWER + '.part', 'w') as f: json.dump(seen, f)
os.replace(ANSWER + '.part', ANSWER)
"""

# Red: another program plays into the desktop's sound server while the clip runs. It is silence, so nobody hears it.
STREAM = """
import json, os, subprocess, time
desktop = dict(os.environ, XDG_RUNTIME_DIR=os.environ.get('PIPEWIRE_RUNTIME_DIR') or os.environ['XDG_RUNTIME_DIR'])
listed = lambda: len(json.loads(subprocess.run(['pactl', '-f', 'json', 'list', 'sink-inputs'], env=desktop, text=True, capture_output=True, timeout=5).stdout or '[]'))
time.sleep(2)      # the watcher has counted by now what played before
before = listed()
with subprocess.Popen(['timeout', '20', 'pacat', '--playback', '--raw', '--format=s16le', '--rate=48000', '--channels=1', '/dev/zero'], env=desktop) as stream:
    while listed() <= before and stream.poll() is None: time.sleep(.1)
    if stream.poll() is None: open(READY, 'w').close()
"""


def _other_sound(ctx):
    ready = ctx._fixture_manager.scope.root + '/another-program-plays'
    ctx._fixture_manager.scope.launch(['python3', '-c', STREAM.replace('READY', repr(ready))], name='another-program')
    ctx.wait(lambda: ctx.shell('test -e ' + shlex.quote(ready) + ' && echo yes')['stdout'].strip(), 'another program plays', timeout=10)


def _watch(ctx, rid, seconds, play):
    """PLAY the clip and return what its playhead did, timed on the target: rows of before, after, playhead, playing.

    The watcher waits there before the key is pressed: a call from here takes longer than a short clip lasts.
    """
    ctx._watched = getattr(ctx, '_watched', 0) + 1
    answer = '%s/watched-%d.json' % (ctx._fixture_manager.scope.root, ctx._watched)
    program = WATCH.replace('SECONDS', str(seconds)).replace('ANSWER', repr(answer)).replace('REQUEST', repr(json.dumps({'id': rid, 'action': 'inspect'})))
    ctx._fixture_manager.scope.launch(['python3', '-c', program], name='watcher-%d' % ctx._watched)     # the scope ends it, also after the time limit
    play()
    seen = json.loads(ctx.wait(lambda: ctx.shell('cat ' + shlex.quote(answer) + ' 2>/dev/null')['stdout'], 'the watcher answers', timeout=seconds + 20))
    if 'wrong' in seen:
        ctx.blocked('the watcher failed: ' + seen['wrong'])
    return seen


# What a red run breaks: the edit or the file itself, after the recipe has said what it wants.

def _cover(mask, **changed):
    """MASK with something changed, as put.gd takes it: the id is said beside it, and refused inside it."""
    return {**{key: value for key, value in mask.items() if key != 'id'}, **changed}


def _moved_cover(ctx):
    """Red: the solid cover sits beside what it must hide."""
    def moved(edit):
        mask = next(m for m in edit['masks'] if m['kind'] == 'solid')
        x, y, w, h = mask['rect']
        return {'op': 'updateMask', 'maskId': mask['id'], 'mask': _cover(mask, rect=[x + w, y, w, h])}
    edit_now(ctx, moved)


def _untimed(ctx):
    """Red: the cover lasts the whole clip after all."""
    def whole(edit):
        mask = edit['masks'][0]
        return {'op': 'updateMask', 'maskId': mask['id'], 'mask': _cover(mask, start=0, end=_inspect(ctx, ctx.call('recording.capabilities')['active'])['durationUs'])}
    edit_now(ctx, whole)


def _press_play(ctx, rid):
    """A click on the button, which is called Pause while the clip plays: where the controls are found by name, that is the name."""
    known = ctx.profile.get('live_controls', {})
    if 'play' not in known:
        return ctx.click('play', window='review', offset=(12, 16))
    ctx.profile['live_controls'] = {**known, 'play': {**known['play'], 'name': 'Pause' if _state(ctx, rid)['playing'] else 'Play'}}
    try:
        ctx.click('play', window='review', offset=(12, 16))
    finally:
        ctx.profile['live_controls'] = known


@recipe('review.play', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def playback(ctx):
    """Play and Space play the kept part in real time: over the cut, silently, to the trim end; pressed again they pause."""
    rid = _open(ctx)
    cut = _cut(ctx, rid, .3, .5)
    _shown(ctx, rid, _seek(ctx, rid, 0)['playheadUs'])      # the cut leaves the playhead elsewhere
    zero = _counter(ctx, rid, 'first-picture')
    _picture(ctx, rid)
    end = _seek(ctx, rid, .85)['playheadUs']
    ctx.keys('O')
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['trimEnd'], 'the clip ends earlier')
    end = _inspect(ctx, rid)['edit']['trimEnd']
    frame = 1_000_000 // _inspect(ctx, rid)['config']['fps']
    _drive(ctx, rid, 'speed', speed=.5)     # at 1x the clip was over before a click arrived on Debian
    for how, press in (('Space', lambda: ctx.keys('Space')), ('Play', lambda: _press_play(ctx, rid))):
        def play():
            _seek(ctx, rid, .05)
            press()

        def pause():
            if not _state(ctx, rid)['playing']:      # it ran to its end while the press was left out
                play()
            before = _state(ctx, rid)
            press()
            after = _state(ctx, rid)
            in_turn.found(ctx, pressed_to_pause=how, clip_ends_at_us=end, **{
                when + name: state[key] for when, state in (('before_', before), ('after_', after)) for name, key in (('playing', 'playing'), ('playhead_us', 'playheadUs'))})
        _each(ctx, play, lambda: ctx.wait(lambda: _state(ctx, rid)['playing'], how + ' plays'))
        _each(ctx, pause,
              lambda: ctx.wait(lambda: not (s := _state(ctx, rid))['playing'] and s['playheadUs'] < end - 2 * frame, how + ' pauses before the end'))
    _drive(ctx, rid, 'speed', speed=1)

    watched = {}

    def watch(first=lambda: None):
        def play():
            first()
            ctx.keys('Space')
        _seek(ctx, rid, 0)
        watched.update(_watch(ctx, rid, 8, play), stopped_at=_state(ctx, rid)['playheadUs'])

    def silent():
        sounds = watched['sounds']
        in_turn.found(ctx, playing_into_the_sound_server_during_playback=sounds)
        says = 'playback makes no sound'
        ctx.expect(sounds == [], says if sounds == [] else says + '; something plays a sound: ' + '; '.join(sounds or ['nobody looked']))

    def played():
        rows = watched['rows']
        ctx.note('playhead: ' + json.dumps([[round(r[1] - rows[0][1], 2), r[2]] for r in rows]))
        ctx.expect(len(rows) > 10 and rows[0][2] < cut['start'] and rows[-1][2] > cut['end'], 'it was watched from before the cut to after it')
        kept, took = (rows[-1][2] - rows[0][2] - (cut['end'] - cut['start'])) / 1e6, rows[-1][1] - rows[0][1]
        in_turn.found(ctx, cut_from_us=cut['start'], cut_to_us=cut['end'], playheads_inside_the_cut=len([r for r in rows if cut['start'] < r[2] < cut['end']]),
                      trim_end_us=end, stopped_at_us=watched['stopped_at'], seconds_of_the_clip=round(kept, 2), seconds_it_took=round(took, 2))
        wrong = [what for holds, what in (
            (not [r for r in rows if cut['start'] + frame < r[2] < cut['end'] - frame], 'playback shows the cut part'),
            (not watched['last'][3], 'playback does not stop by itself'),
            (abs(watched['stopped_at'] - end) <= 2 * frame, 'it does not stop at the trim end'),
            (abs(kept - took) < .35, 'the kept part does not run in real time: %.2f s in %.2f s' % (kept, took))) if not holds]
        ctx.expect(not wrong, '; '.join(['playback jumps over the cut part and stops at the trim end', *wrong]))
        _shows(ctx, rid, 'at-the-trim-end', zero, watched['stopped_at'])

    def whole(ctx):
        edit_now(ctx, {'op': 'resetTrim'}, lambda edit: {'op': 'removeCut', 'cutId': edit['cuts'][0]['id']})
        watch()
    if not ctx.red:
        watch()
    _broken(ctx, lambda ctx: watch(lambda: _other_sound(ctx)), silent)
    _broken(ctx, whole, played)
    _tell(ctx)


@recipe('review.speed', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def speeds(ctx):
    """Every speed of the menu and of the L key, measured: how much of the clip goes by in a second."""
    rid = _open(ctx)
    ctx.expect(_state(ctx, rid)['speed'] == 1, 'playback starts at 1x')

    def runs(speed, play):
        _seek(ctx, rid, 0)
        rows = _watch(ctx, rid, 1.2, play)['rows'][1:]
        ctx.keys('K')
        ctx.wait(lambda: not _state(ctx, rid)['playing'], 'K pauses it')
        ctx.expect(len(rows) > 3, 'it was watched while it played')
        went = (rows[-1][2] - rows[0][2]) / 1e6
        # Each playhead was read somewhere between the two clock readings around it.
        low, high = went / (rows[-1][1] - rows[0][0]), went / max(.01, rows[-1][0] - rows[0][1])
        ctx.note('%s x: between %.2f and %.2f' % (speed, low, high))
        ctx.expect(low <= speed * 1.15 and high >= speed * .85 and high < low * 1.8, 'the clip runs at %s times its speed' % speed)

    def measured(speed, play):
        """The clip runs at that speed; in a red run it is set back to 1x behind the choice, and it must not."""
        if speed == 1:
            return runs(speed, play)
        _broken(ctx, lambda ctx: _drive(ctx, rid, 'speed', speed=1), lambda: runs(speed, play))
        if ctx.broken:
            _drive(ctx, rid, 'speed', speed=speed)
    for speed, label in ((.5, '0.5×'), (2, '2×'), (4, '4×'), (1, '1×')):
        def choose():
            _press_button(ctx, 'playSpeed')
            _menu_choice(ctx, 'reviewSpeedMenu', 'text:' + label)
        _each(ctx, choose, lambda: ctx.wait(lambda: _state(ctx, rid)['speed'] == speed, 'the menu sets ' + label))
        _picture(ctx, rid)
        measured(speed, lambda: ctx.keys('Space'))
    _seek(ctx, rid, 0)
    _each(ctx, lambda: ctx.keys('L'), lambda: ctx.wait(lambda: _state(ctx, rid)['playing'], 'L plays'))
    ctx.keys('K')
    ctx.wait(lambda: not _state(ctx, rid)['playing'], 'K pauses it')
    measured(1, lambda: ctx.keys('L'))
    for speed, presses in ((2, 2), (4, 3)):
        # L plays, and each further L is faster: start slowly enough to see it, then measure from the last press on.
        _seek(ctx, rid, 0)
        _each(ctx, lambda: ctx.keys(*['L'] * presses),
              lambda: ctx.wait(lambda: _state(ctx, rid)['speed'] == speed, '%d times L sets %s times the speed' % (presses, speed)))
        ctx.keys('Space')
        ctx.wait(lambda: not _state(ctx, rid)['playing'], 'Space pauses and keeps the speed')
        measured(speed, lambda: ctx.keys('Space'))
    _frame(ctx, 'after')
    _tell(ctx)


def _press_named(ctx, name, words, window='review'):
    """The button NAME; where the desktop's Qt gives no ids, as Mint's, the topmost button called WORDS. Time that is selected brings a row
    with a second Cut, Redact and Blur below the picture. If none is found, the receipt says what the desktop does list."""
    pid = ctx.geometry('review')['pid']
    nodes = ctx.accessible({'pid': pid, 'visible': True, 'showing': True})
    if any(n['objectName'] for n in nodes):
        return ctx.click(name, window=window)
    named = [n['rect'] for n in nodes if n['rect'] and ('button' in n['role'] or n['role'] == 'menu') and fnmatch.fnmatchcase(n['name'], words)]
    if not named:
        listed = [[n['role'], n['name'][:40], n['rect'], n['visible'], n['showing']] for n in ctx.accessible({'pid': pid}) if 'button' in n['role'] or fnmatch.fnmatchcase(n['name'], words)]
        ctx.blocked('no button called %r is listed for screen readers here; these are: %s' % (words, json.dumps(listed, ensure_ascii=False)[:3000]))
    x, y, w, h = min(named, key=lambda rect: rect[1])
    if window != 'review':
        ctx.focus(window, raise_window=False)       # the question lies over the review window, which was the target so far (Mint, 2026-12-23)
    ctx.click_at(round(x + w / 2), round(y + h / 2))


def _two_cuts(ctx, rid, shows=lambda words, test: test()):
    """Select a time by hand and cut it, once by the button and once by C. SHOWS: the proof of the check that is about this."""
    duration = _inspect(ctx, rid)['durationUs']
    cuts = lambda: _inspect(ctx, rid)['edit']['cuts']

    def select(start, end):
        _, at = _strip(ctx, rid)
        ctx.drag(at(duration * start), at(duration * end))
        chosen = ctx.wait(lambda: _state(ctx, rid)['selection'], 'a drag on the filmstrip selects time')
        ctx.expect(all(abs(chosen[k] - duration * v) < 100_000 for k, v in (('start', start), ('end', end))), 'the time under the drag is selected')
        return chosen
    for count, (span, press, what) in enumerate((((.25, .4), lambda: _press_named(ctx, 'toolCut', 'Cut'), 'the Cut button'),
                                                 ((.6, .7), lambda: ctx.keys('C'), 'C')), 1):
        selection = select(*span)
        _frame(ctx, 'selected', None)
        words = what + ' cuts the selected time'
        _each(ctx, press, lambda: shows(words, lambda: ctx.wait(lambda: len(cuts()) == count, words)))
        ctx.expect([cuts()[-1][k] for k in ('start', 'end')] == [selection[k] for k in ('start', 'end')], 'exactly what was selected')
    return cuts


@recipe('review.cut', needs=('recording',), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def cut_flow(ctx):
    """Cut by the button and by C; the exported clips, in every video format there is, leave out exactly that."""
    rid = _open(ctx)
    shows = lambda words, test: _proof(ctx, 'review.cut', words, test)
    both = _two_cuts(ctx, rid, shows)()

    def export(name, gone, words):
        """In a red run the cut GONE is not in the edit put.gd exports."""
        _export_spoiled(ctx, rid, name, lambda ctx: edit_now(ctx, {'op': 'removeCut', 'cutId': gone['id']}), shows=lambda test: shows(words, test))
        if getattr(ctx, '_missed', None) is not None:
            undone(ctx)
    # The default format, then H.265 and VP9 where this system has them.
    for name, gone in zip(('button', 'key'), both):
        export('cut-by-' + name, gone, 'the exported clip leaves out the cut by the ' + name)
    caps = ctx.call('recording.capabilities')
    for fmt, codec in (('mp4', 'h265'), ('webm', 'vp9')):
        if codec not in (caps['codecs'].get(fmt) or []):
            ctx.note(f'{fmt}/{codec} is not offered here; its cut export was not run')
            continue
        _choose_format(ctx, rid, fmt, codec)
        export(f'cut-flow-{fmt}-{codec}', both[0], f'the {codec} clip leaves out both cuts')
    _new(ctx, rid)
    _frame(ctx, 'after', None)
    _tell(ctx)


def _proving(ctx, name):
    """_each for a check that promises NAME: each(act, right, words) waits until RIGHT holds, which is the proof with these WORDS."""
    return lambda act, right, words: _each(ctx, act, lambda: _proof(ctx, name, words, lambda: ctx.wait(right, words)))


@recipe('review.undo-redo', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def undo_redo(ctx):
    """Every key and both buttons take the last cut back and bring it back; the clip exported after an undo has that part again."""
    each = _proving(ctx, 'review.undo-redo')
    rid = _open(ctx)
    cuts = _two_cuts(ctx, rid)
    both = cuts()
    press = lambda name: _press_button(ctx, name) if name.startswith('tool') else ctx.keys(name)
    for back, again in (('Ctrl+Z', 'Ctrl+Shift+Z'), ('Ctrl+Z', 'Ctrl+Y'), ('toolUndo', 'toolRedo')):
        each(lambda: press(back), lambda: cuts() == both[:1], back + ' takes the last cut back')
        each(lambda: press(again), lambda: cuts() == both, again + ' brings it back')
    _export_spoiled(ctx, rid, 'redone', lambda ctx: edit_now(ctx, {'op': 'undo'}),
                    shows=lambda test: _proof(ctx, 'review.undo-redo', 'the exported clip has this edit', test))
    if cuts() != both:                    # a red run took it back
        edit_now(ctx, {'op': 'redo'})
    ctx.keys('Ctrl+Z')
    ctx.wait(lambda: cuts() == both[:1], 'one cut is left')
    _frame(ctx, 'undone', None)
    _export_spoiled(ctx, rid, 'undone', lambda ctx: edit_now(ctx, {'op': 'redo'}),
                    shows=lambda test: _proof(ctx, 'review.undo-redo', 'the exported clip has this edit', test))
    _new(ctx, rid)
    _frame(ctx, 'after', None)
    _tell(ctx)


@recipe('review.edit-step', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def edit_steps(ctx):
    """Alt+Right and Alt+Left select the next and the previous edit."""
    rid = _open(ctx)
    both = _two_cuts(ctx, rid)()
    _picture(ctx, rid)
    selected = lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id')
    for key, cut in (('Alt+Right', both[0]), ('Alt+Right', both[1]), ('Alt+Left', both[0])):
        _each(ctx, lambda: ctx.keys(key), lambda: ctx.wait(lambda: selected() == cut['id'], key + ' goes to the next edit that way'))
    _frame(ctx, 'first-cut-selected', None)
    _tell(ctx)


@recipe('review.timeline', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def timeline(ctx):
    """The filmstrip by hand: click, hover, drag, both brackets, a cut and its edge, and a cover's bar; then the exported clip."""
    each = _proving(ctx, 'review.timeline')
    rid = _open(ctx)
    info = _inspect(ctx, rid)
    duration, frame = info['durationUs'], 1_000_000 // info['config']['fps']
    edit = lambda: _inspect(ctx, rid)['edit']
    _shown(ctx, rid, _seek(ctx, rid, 0)['playheadUs'])
    zero = _counter(ctx, rid, 'first-picture')
    _, at = _strip(ctx, rid)
    each(lambda: ctx.click_at(*at(duration * .8)),
         lambda: abs((s := _state(ctx, rid))['playheadUs'] - duration * .8) <= 2 * frame and s['preview']['shownUs'] is not None and not s['preview']['stale'], 'a click goes to that moment')
    _shows(ctx, rid, 'clicked', zero, _state(ctx, rid)['playheadUs'])
    ctx.hover(*_video(ctx, rid))
    skim = each(lambda: ctx.hover(*at(duration * .2)),
                lambda: (s if (s := _state(ctx, rid)['timeline']['skim']) and s['exact'] else None), 'a resting pointer looks at that moment')
    _shows(ctx, rid, 'hovered', zero, skim['time'])
    # The brackets sit just outside the kept part.
    for end, near, far, sign in (('trimStart', 0, .1, -1), ('trimEnd', duration, .9, 1)):
        (x, y), (to, _) = at(near), at(duration * far)
        each(lambda: ctx.drag((x + 4 * sign, y), (to + 4 * sign, y)),
             lambda: edit()[end] and abs(edit()[end] - duration * far) <= 2 * frame, 'dragging the bracket moves ' + end)
    each(lambda: ctx.drag(at(duration * .3), at(duration * .4)), lambda: _state(ctx, rid)['selection'], 'a drag selects time')
    ctx.keys('C')
    cut = ctx.wait(lambda: edit()['cuts'], 'it is cut')[0]
    _drive(ctx, rid, 'clearSelection')
    each(lambda: ctx.click_at(*at((cut['start'] + cut['end']) / 2)),
         lambda: _state(ctx, rid)['selectedEdit'] == {'kind': 'cut', 'id': cut['id']}, 'a click on the cut selects it')
    _frame(ctx, 'cut-selected', None)
    each(lambda: ctx.drag(at(cut['end']), at(duration * .5)),
         lambda: abs(edit()['cuts'][0]['end'] - duration * .5) <= 2 * frame, 'dragging its edge makes it longer')
    _select_time(ctx, rid, .6, .8)
    cover = _add(ctx, rid)
    ctx.keys('Esc')
    _drive(ctx, rid, 'clearSelection')
    state = _state(ctx, rid)
    each(lambda: ctx.click_at(*_point(ctx, state, next(m for m in state['masks'] if m['id'] == cover['id'])['timeline'])),
         lambda: _state(ctx, rid)['selectedEdit'] == {'kind': 'cover', 'id': cover['id']}, "a click on the cover's bar selects it")
    _frame(ctx, 'cover-selected', None)
    _export(ctx, rid, 'timeline')
    _new(ctx, rid)
    _tell(ctx)


def _picture(ctx, rid):
    """Give the keyboard to the picture: a click on it, below the note about a saved copy."""
    ctx.click_at(*_video(ctx, rid, .05, .95))
    ctx.wait(lambda: _state(ctx, rid)['frameFocus'], 'the picture has the keyboard')


def _trimmed(ctx, rid, step=lambda key, act, seen: (act(), seen())):
    """I and O, each at a picture whose number is read from the screen. Returns the ends put.gd has, and those two numbers."""
    fps, numbers = _inspect(ctx, rid)['config']['fps'], []
    ends = lambda: [_inspect(ctx, rid)['edit'][k] for k in ('trimStart', 'trimEnd')]
    zero = _counter(ctx, rid, 'first-picture')
    _picture(ctx, rid)
    for key, fraction, end in (('I', .25, 0), ('O', .75, 1)):
        playhead = _seek(ctx, rid, fraction)['playheadUs']
        frame = _shown(ctx, rid, playhead)['preview']['shownUs']
        numbers.append(_shows(ctx, rid, 'at-' + key, zero, playhead))      # from the picture on screen, not put.gd's word
        # The clip begins with the picture on screen, and ends after it.
        edge = _nominal_frame_time(frame, fps, end)
        step(key, lambda: ctx.keys(key),
             lambda: ctx.wait(lambda: ends()[end] and abs(ends()[end] - edge) <= 1000, key + ' trims that end at the picture on screen'))
    _frame(ctx, 'trimmed', None)
    return ends, numbers


@recipe('review.trim-in', 'review.trim-out', needs=('recording',), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def trim(ctx):
    """I and O trim at the playhead, and the exported clip starts and ends exactly there."""
    rid = _open(ctx)
    about = {'I': 'review.trim-in', 'O': 'review.trim-out'}
    _, numbers = _trimmed(ctx, rid, lambda key, act, seen: _each(ctx, act, lambda: _proof(
        ctx, about[key], key + ' trims that end at the picture on screen', seen)))
    # A red run exports once with each end back where the recording has it.
    for name, key, whole in (('start', 'I', lambda edit: {'op': 'setTrim', 'start': 0, 'end': edit['trimEnd']}),
                             ('end', 'O', lambda edit: {'op': 'setTrim', 'start': edit['trimStart'], 'end': None})):
        _export_spoiled(ctx, rid, 'trimmed-' + name, lambda ctx: edit_now(ctx, whole), numbers,
                        lambda test: _proof(ctx, about[key], 'the %s of the exported clip is where %s was pressed' % (name, key), test))
        if getattr(ctx, '_missed', None) is not None:
            undone(ctx)
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


@recipe('review.trim-reset', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def trim_reset(ctx):
    """Reset on the Trim row of Edits brings the ends back into the exported clip, and a cut made before stays cut."""
    rid = _open(ctx)
    shows = lambda words, test: _proof(ctx, 'review.trim-reset', words, test)
    cuts = lambda: _inspect(ctx, rid)['edit']['cuts']
    cut = _cut(ctx, rid, .45, .6)
    _shown(ctx, rid, _seek(ctx, rid, 0)['playheadUs'])
    ends, _ = _trimmed(ctx, rid)
    if not _state(ctx, rid)['panel']['overlayOpen']:
        _press_button(ctx, 'editsToggle')
    trim_row = lambda: next((r['name'] for r in _rows(ctx) if r['name'].startswith('Trim')), None)
    ctx.click('text:' + ctx.wait(trim_row, 'Edits lists the trim'), window='review')
    ctx.wait(lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('kind') == 'trim', 'a click on its row selects the trim')
    _frame(ctx, 'trim-row', None)
    _each(ctx, lambda: ctx.click('reviewPanelRowVerb', window='review'), lambda: shows(
        'Reset brings both ends back', lambda: ctx.wait(lambda: ends() == [0, None], 'Reset brings both ends back')))
    ctx.expect([k for k in ('masks', 'cuts') if _inspect(ctx, rid)['edit'][k]] == ['cuts'], 'nothing but the cut is left in the edit')
    _broken(ctx, lambda ctx: edit_now(ctx, {'op': 'removeCut', 'cutId': cut['id']}), lambda: shows(
        'the cut made before the trim stays', lambda: ctx.expect(cuts() == [cut], 'the cut made before the trim is still there')))
    if ctx.broken:
        undone(ctx)
    _export_spoiled(ctx, rid, 'whole-again', lambda ctx: edit_now(ctx, {'op': 'setTrim', 'start': 1_000_000, 'end': None}),
                    shows=lambda test: shows('the exported clip has both ends again, and not what was cut', test))
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


def _step_between(ctx, rid, fps, step, name):
    """A click on the filmstrip leaves the playhead between two frames, where the window shows the later one. One press
    of the button NAME must show the picture beside that one, and not the same one again or the one after next."""
    _, at = _strip(ctx, rid)
    tried = []
    for index, numbers in _moving(ctx, rid, fps):
        if any(abs(index - other) < 8 for other in tried):      # not a double click, and not the same pixel again
            continue
        tried.append(index)
        ctx.click_at(*at((index + .25) * 1_000_000 / fps))
        time.sleep(.6)
        state = _state(ctx, rid)
        if .05 < state['playheadUs'] * fps / 1_000_000 - index < .45 or len(tried) == 6:
            break
    if not .05 < state['playheadUs'] * fps / 1_000_000 - index < .45:
        ctx.blocked('no click on the filmstrip left the playhead in the first half of a frame')
    clicked = _shown(ctx, rid, state['playheadUs'])['playheadUs']
    before = _counter(ctx, rid, 'clicked-between')
    ctx.expect(before == numbers[2], 'the click shows the frame after that place')

    def beside():
        ctx.wait(lambda: (s := _state(ctx, rid))['playheadUs'] != clicked and s['preview']['shownUs'] is not None and not s['preview']['stale'],
                 'the time moves on')
        number = _counter(ctx, rid, 'stepped-from-between')
        ctx.note('%s from frame %.2f: the picture goes from %d to %d' % (name, clicked * fps / 1_000_000, before, number))
        ctx.expect(number - before == numbers[2 + step] - numbers[2], 'after a click between two frames the %s frame button shows the picture beside it'
                   % ('next' if step > 0 else 'previous'), issue=STEP_BETWEEN)
    _each(ctx, lambda: _press_button(ctx, name), beside)


def _steps(ctx, buttons):
    rid = _open(ctx)
    cut, fps = _cut(ctx, rid), _inspect(ctx, rid)['config']['fps']
    frame = 1_000_000 // fps
    _picture(ctx, rid)
    _shown(ctx, rid, _seek(ctx, rid, 0)['playheadUs'])
    zero = _counter(ctx, rid, 'first-picture')
    # On a picture that differs from its neighbours: a busy desktop can leave the same one in two frames of the recording.
    start = _nominal_frame_time(0, fps, _moving(ctx, rid, fps)[0][0])
    now = _shown(ctx, rid, _drive(ctx, rid, 'seek', time=start)['playheadUs'])['playheadUs']

    def lands(act, target, what):
        nonlocal now
        _each(ctx, act, lambda: ctx.wait(lambda: abs((s := _state(ctx, rid))['playheadUs'] - target) <= frame and s['playheadUs'] != now
                                         and s['preview']['shownUs'] is not None and not s['preview']['stale'], what))
        now = _state(ctx, rid)['playheadUs']
        _shows(ctx, rid, what.split(' ')[0], zero, now)
    key = lambda name: lambda: ctx.keys(name)

    def one_frame(act, step, what):
        """Within half a frame, so standing still or two frames would show."""
        nonlocal now
        target = _nominal_frame_time(now, fps, step=step)
        _each(ctx, act, lambda: ctx.wait(lambda: abs((s := _state(ctx, rid))['playheadUs'] - target) < frame // 2
                                         and s['preview']['shownUs'] is not None and not s['preview']['stale'], what))
        now = _state(ctx, rid)['playheadUs']
    for act, step, what in ((lambda: _press_button(ctx, 'nextFrame'), 1, 'the next frame button goes one frame on'),
                            (lambda: _press_button(ctx, 'previousFrame'), -1, 'the previous frame button goes one frame back'),
                            (key('.'), 1, '. goes one frame on'), (key(','), -1, ', goes one frame back')) if buttons else (
                            (key('Right'), 1, 'Right goes one frame on'), (key('Left'), -1, 'Left goes one frame back')):
        before = _counter(ctx, rid, 'before-a-step')
        one_frame(act, step, what)
        ctx.expect(0 < (_counter(ctx, rid, 'after-a-step') - before) * step < RATE / 8, 'the picture on screen is the next one that way')
    if buttons:
        for step, name in ((1, 'nextFrame'), (-1, 'previousFrame')):
            _step_between(ctx, rid, fps, step, name)
        return _frame(ctx, 'after', None)
    lands(key('Shift+Right'), now + 1_000_000, 'Shift+Right goes a second on')
    lands(key('Shift+Left'), now - 1_000_000, 'Shift+Left goes a second back')
    lands(key('J'), now - 1_000_000, 'J goes a second back')

    def plays():
        _seek(ctx, rid, 0)
        ctx.keys('Space')
        ctx.wait(lambda: _state(ctx, rid)['playing'], 'the clip plays')

    def pause():
        if not _state(ctx, rid)['playing']:      # it ran to its end while the press was left out
            plays()
        ctx.keys('K')
    plays()
    _each(ctx, pause,
          lambda: ctx.wait(lambda: not (s := _state(ctx, rid))['playing'] and s['playheadUs'] < _inspect(ctx, rid)['durationUs'] - 2 * frame, 'K pauses before the end'))
    now = _shown(ctx, rid, _seek(ctx, rid, .7)['playheadUs'])['playheadUs']
    first, last = 0, _inspect(ctx, rid)['durationUs'] - frame
    for name, target, what in (('Up', cut['end'], 'Up goes to the end of the cut'), ('Up', cut['start'] - frame, 'Up again to the last frame before it'),
                               ('Up', first, 'and then to the start'), ('Down', cut['start'] - frame, 'Down comes back to the cut'),
                               ('Down', cut['end'], 'over it'), ('Down', last, 'and to the end'),
                               ('Home', first, 'Home goes to the start'), ('End', last, 'End goes to the end')):
        lands(key(name), target, what)
    _frame(ctx, 'at-the-end', None)
    _select_time(ctx, rid, .55, .8)
    cover = _add(ctx, rid)
    _select_mask(ctx, rid, cover)
    now = _seek(ctx, rid, .65)['playheadUs']
    lands(key('Home'), cover['start'], 'with a cover selected Home goes to its first frame')
    lands(key('End'), cover['end'] - frame, 'and End to its last')
    _frame(ctx, 'after', None)


@recipe('review.frame-step', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def frame_steps(ctx):
    """Both frame buttons, the full stop and the comma go one frame on or back, by the time and by the picture."""
    _steps(ctx, True)
    _tell(ctx)


@recipe('review.key-timeline', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def key_timeline(ctx):
    """Every key that moves the playhead, by the time it lands on and the picture shown for it."""
    _steps(ctx, False)
    _tell(ctx)


def _switches(ctx, about):
    rid = _open(ctx)
    info = _inspect(ctx, rid)
    duration, fps = info['durationUs'], info['config']['fps']
    timeline = lambda: _state(ctx, rid)['timeline']
    ctx.expect(timeline()['skimming'] and timeline()['snapping'], 'skimming and snapping start on')
    _shown(ctx, rid, _seek(ctx, rid, 0)['playheadUs'])
    zero = _counter(ctx, rid, 'first-picture')
    _picture(ctx, rid)
    _shown(ctx, rid, _seek(ctx, rid, .3)['playheadUs'])
    _, at = _strip(ctx, rid)

    def switch(name, key, button, on):
        for press, what in ((lambda: ctx.keys(key), key), (lambda: ctx.click(button, window='review'), 'the button')):
            _each(ctx, press, lambda: ctx.wait(lambda: timeline()[name] is False, what + ' turns it off'))
            _broken(ctx, lambda ctx: press(), lambda: on(False))     # red: it is on again, and must not look like off
            if ctx.broken:
                press()
            _each(ctx, press, lambda: ctx.wait(lambda: timeline()[name] is True, what + ' turns it on'))
            on(True)

    def skims(on):
        ctx.hover(*_video(ctx, rid, .5, .5))
        ctx.wait(lambda: timeline()['skim'] is None, 'nothing is skimmed away from the timeline')
        ctx.hover(*at(duration * .7))
        if on:
            ctx.wait(lambda: (s := timeline()['skim']) and s['exact'], 'a resting pointer looks at its moment')
        else:
            time.sleep(1.5)     # as long as an exact frame may take
        _shows(ctx, rid, 'pointer-at-70-percent-' + ('on' if on else 'off'), zero, duration * (.7 if on else .3))
    if about == 'skimming':
        switch('skimming', 'S', 'skimToggle', skims)
        return _frame(ctx, 'after', None)

    def released_near_playhead():
        """Drag the end of a selection to 5 px beside the playhead: how far from the playhead it stays."""
        ctx.drag(at(duration * .15), at(duration * .3))
        chosen = ctx.wait(lambda: _state(ctx, rid)['selection'], 'a drag selects time')
        playhead = _drive(ctx, rid, 'seek', time=_nominal_frame_time(duration // 2, fps))['playheadUs']
        (x, y), (to, _) = at(chosen['end']), at(playhead)
        ctx.drag((x, y), (to + 5, y))
        ended = ctx.wait(lambda: (s if (s := _state(ctx, rid)['selection']) and s['end'] != chosen['end'] else None), 'its end moves')
        _drive(ctx, rid, 'clearSelection')
        ctx.note('the end stays %d us from the playhead' % (ended['end'] - playhead))
        return ended['end'] - playhead
    # The playhead stands on a frame (2 us are rounding); the end of a selection there is that very moment.
    switch('snapping', 'N', 'snapToggle', lambda on: ctx.expect((abs(released_near_playhead()) <= 2) is on, 'the edge ' + ('jumps to' if on else 'stays beside') + ' the playhead'))
    if not ctx.target.physical:
        held = []

        def beside():
            with ctx.held_keys('Ctrl') if held else contextlib.nullcontext():
                ctx.expect(abs(released_near_playhead()) > 2, 'with Ctrl held the edge stays beside the playhead')
        _each(ctx, lambda: held.append('Ctrl'), beside)
    _frame(ctx, 'after', None)


@recipe('review.skim-toggle', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def skim_toggle(ctx):
    """S and the Skim button, by the picture a pointer resting on the filmstrip brings up."""
    _switches(ctx, 'skimming')
    _tell(ctx)


@recipe('review.snap-key', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def snap_toggle(ctx):
    """N and the Snap button, by where a dragged edge lands; Ctrl leaves snapping out of one drag."""
    _switches(ctx, 'snapping')
    _tell(ctx)


@recipe('review.selection-keys', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def selection_keys(ctx):
    """[ and ] select from the playhead to the playhead, wherever the keyboard is, and are left to a text field."""
    rid = _open(ctx)
    frame = 1_000_000 // _inspect(ctx, rid)['config']['fps']
    places = (('the picture', lambda: _picture(ctx, rid)),
              ('a button', lambda: (ctx.click('snapToggle', window='review'), ctx.click('snapToggle', window='review'))),
              ('the timeline', lambda: ctx.click_at(*_strip(ctx, rid)[1](_inspect(ctx, rid)['durationUs'] * .9))))
    for place, go in places:
        go()
        _drive(ctx, rid, 'clearSelection')
        for key, fraction, end in (('[', .3, 'start'), (']', .6, 'end')):
            playhead = _seek(ctx, rid, fraction)['playheadUs']
            _each(ctx, lambda: ctx.keys(key),
                  lambda: ctx.wait(lambda: (s := _state(ctx, rid)['selection']) and abs(s[end] - playhead) <= frame, key + ' sets that end at the playhead, from ' + place))
        _frame(ctx, 'selected-from-' + place, None)
    _seek(ctx, rid, .1)
    _picture(ctx, rid)
    ctx.keys('I')
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['trimStart'], 'the clip has a trim')
    _drive(ctx, rid, 'selectEdit', kind='trim')
    _seek(ctx, rid, .5)
    ctx.click(_by_words(ctx, 'reviewPanelTrimStartsTime', 'Trim starts*'), window='review')
    ctx.keys('[', ']')
    ctx.expect(_state(ctx, rid)['selection'] is None, 'in a time field the keys select nothing')
    _frame(ctx, 'after', None)
    _tell(ctx)


def _pixels(ctx, path, time, rect):
    """What the clip at PATH shows inside RECT at TIME, as an RGB picture."""
    x, y, w, h = rect
    return still(ctx, path, time, 'crop=%d:%d:%d:%d' % (w, h, x, y))


def _differs(one, other):
    """The mean difference of two pictures of one size, 0 to 255."""
    from PIL import ImageChops, ImageStat
    return sum(ImageStat.Stat(ImageChops.difference(one, other)).mean) / 3


def _detail(picture):
    """How much each pixel differs from its neighbour: a blurred picture has little of it."""
    return _differs(picture.crop((1, 0, picture.width, picture.height)), picture.crop((0, 0, picture.width - 1, picture.height)))


def _export_spoiled(ctx, rid, name, breaks, numbers=None, shows=lambda test: test()):
    """Like _export; a red run lets BREAKS change the edit after what was asked for is read, and the file must not pass.
    NUMBERS: those in the first and the last picture the clip must have. SHOWS: the proof that this test is."""
    asked = dict(_inspect(ctx, rid), numbers=numbers)
    path = str(PurePosixPath(ctx.fixture('recording')['output_dir']) / (name + '.' + asked['config']['format']))
    ctx.break_here()
    if getattr(ctx, '_missed', None) is not None:
        breaks(ctx)
    ctx.call('recording.saveCopy', {'id': rid, 'path': path, 'overwrite': False})
    _written(ctx, rid, path)        # it has to be made in either run; only what is in it may be wrong
    _broken(ctx, lambda _ctx: None, lambda: shows(lambda: _verify(ctx, path, asked)))


def _export_frames(ctx, rid, name, time, rects, breaks=None):
    """Export, and return each rect at TIME as (recorded, exported). For clips without a trim or a cut."""
    path = ctx.fixture('recording')['output_dir'] + '/' + name + '.mp4'
    _export_spoiled(ctx, rid, name, breaks) if breaks else _export(ctx, rid, name)
    source = ctx.fixture('recording')['source']
    return [(_pixels(ctx, source, time, r), _pixels(ctx, path, time, r)) for r in rects]


def _where(ctx, rid, rect, fx=.5, fy=.5):
    """The screen point of a place in RECT, which is in the clip's own pixels."""
    width, height = _inspect(ctx, rid)['canvas']
    x, y, w, h = rect
    return _video(ctx, rid, (x + w * fx) / width, (y + h * fy) / height)


def _covers(ctx, rid):
    return _inspect(ctx, rid)['edit']['masks']


def _close(rect, wanted, slack=4):
    return all(abs(a - b) <= slack for a, b in zip(rect, wanted))


def _drawn(ctx, rid, rect):
    """Draw RECT with the armed tool: one new cover exactly there."""
    before = len(_covers(ctx, rid))
    _each(ctx, lambda: ctx.drag(_where(ctx, rid, rect, 0, 0), _where(ctx, rid, rect, 1, 1)),
          lambda: ctx.wait(lambda: len(_covers(ctx, rid)) == before + 1, 'the drag draws one cover'))
    mask = _covers(ctx, rid)[-1]
    ctx.expect(_close(mask['rect'], rect), 'the cover is where it was drawn: %s for %s' % (mask['rect'], rect))
    return mask


def _armed(ctx, rid, kind):
    ctx.wait(lambda: (s := _state(ctx, rid))['armed'] == kind and not s['viewer']['placeWaiting'], (kind or 'no cover tool') + ' is ready')


# Two places on the pattern's flat bright panel, where a solid cover can be told from the picture, and one on the moving
# board, where a blur can.
def _places(ctx, rid):
    scale = _inspect(ctx, rid)['canvas'][0] / 640
    return [[round(v * scale) for v in r] for r in ([70, 135, 60, 40], [150, 135, 60, 40], [330, 190, 150, 80])]


@recipe('review.add-mask', needs=('recording',), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def arm_covers(ctx):
    """X, B and both buttons arm a cover that stays armed for the next one, for the chosen time or the whole clip."""
    rid = _open(ctx)
    shows = lambda words, test: _proof(ctx, 'review.add-mask', words, test)
    one, two, three = _places(ctx, rid)
    for arm, leave, kind in ((lambda: ctx.click('toolRedact', window='review'), lambda: ctx.click('toolRedact', window='review'), 'solid'),
                             (lambda: ctx.click('toolBlur', window='review'), lambda: ctx.click('toolBlur', window='review'), 'blur'),
                             (lambda: ctx.keys('X'), lambda: ctx.keys('Esc'), 'solid'), (lambda: ctx.keys('B'), lambda: ctx.click('toolSelect', window='review'), 'blur')):
        _each(ctx, arm, lambda: shows('the tool is in hand', lambda: _armed(ctx, rid, kind)))
        _each(ctx, leave, lambda: shows('the tool is put away', lambda: _armed(ctx, rid, None)))
    ctx.expect(not _covers(ctx, rid), 'arming and leaving draws nothing')
    info = _inspect(ctx, rid)
    span = _select_time(ctx, rid, .25, .75)['selection']
    ctx.keys('X')
    _armed(ctx, rid, 'solid')
    _frame(ctx, 'armed', None)
    drawn = [_drawn(ctx, rid, one), _drawn(ctx, rid, two)]
    ctx.expect(_state(ctx, rid)['armed'] == 'solid', 'Redact stays armed after two covers')
    frame = 1_000_000 // info['config']['fps'] + 1
    for mask in drawn:
        ctx.expect(mask['kind'] == 'solid' and 0 <= span['start'] - mask['start'] < frame and 0 <= mask['end'] - span['end'] < frame,
                   'the cover lasts the chosen time, in whole frames')
    ctx.keys('Esc')
    _armed(ctx, rid, None)
    _picture(ctx, rid)
    ctx.keys('Esc', 'Esc', 'Esc')     # the arrows, the cover, the time
    ctx.wait(lambda: _state(ctx, rid)['selection'] is None and not _state(ctx, rid)['selectedEdit'], 'nothing is selected')
    ctx.click('toolBlur', window='review')
    _armed(ctx, rid, 'blur')
    blur = _drawn(ctx, rid, three)
    ctx.expect(blur['kind'] == 'blur' and blur['start'] == 0 and blur['end'] >= info['durationUs'], 'without a chosen time the cover lasts the whole clip')
    _frame(ctx, 'covers', None)
    for recorded, exported in _export_frames(ctx, rid, 'covered', info['durationUs'] / 2, [three], _moved_cover):
        ctx.note('detail under the blur: %.1f recorded, %.1f exported' % (_detail(recorded), _detail(exported)))
        ctx.expect(_detail(exported) < _detail(recorded) / 2, 'the exported picture is blurred there')
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


def _put_away(ctx, act):
    rid = _open(ctx)
    ctx.click('toolRedact', window='review')
    _armed(ctx, rid, 'solid')
    _frame(ctx, 'armed', None)
    _each(ctx, lambda: act(rid), lambda: _armed(ctx, rid, None))
    ctx.expect(_state(ctx, rid)['placement'] is None, 'the placement banner is gone')
    x, y, w, h = _places(ctx, rid)[0]
    ctx.drag(_where(ctx, rid, [x, y, w, h], 0, 0), _where(ctx, rid, [x, y, w, h], 1, 1))
    time.sleep(1)
    ctx.expect(not _covers(ctx, rid), 'a drag over the picture draws no cover any more')
    return rid


@recipe('review.placement-cancel', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def cancel_placement(ctx):
    """Cancel in the placement banner puts the cover tool away."""
    _put_away(ctx, lambda rid: _press_named(ctx, 'cancelPlacement', 'Cancel*'))
    _frame(ctx, 'after')
    _tell(ctx)


@recipe('review.masks', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def select_tool(ctx):
    """Select, by its button and by V, puts the cover tool away."""
    rid = _put_away(ctx, lambda rid: ctx.click('toolSelect', window='review'))
    ctx.click('toolBlur', window='review')
    _armed(ctx, rid, 'blur')
    _each(ctx, lambda: ctx.keys('V'), lambda: _armed(ctx, rid, None))
    _frame(ctx, 'after')
    _tell(ctx)


@recipe('review.mask-disarm', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def disarm(ctx):
    """Esc puts the cover tool away; with none armed it clears what is selected, a cover or a time."""
    rid = _put_away(ctx, lambda rid: ctx.keys('Esc'))
    ctx.keys('X')
    _armed(ctx, rid, 'solid')
    mask = _drawn(ctx, rid, _places(ctx, rid)[0])
    ctx.keys('Esc')
    _armed(ctx, rid, None)
    ctx.click_at(*_where(ctx, rid, mask['rect']))
    ctx.wait(lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id') == mask['id'], 'a click selects the cover')
    _each(ctx, lambda: ctx.keys('Esc', 'Esc'),            # the arrows first, then the cover
          lambda: ctx.wait(lambda: not _state(ctx, rid)['selectedEdit'], 'Esc clears the selected cover'))
    _, at = _strip(ctx, rid)
    duration = _inspect(ctx, rid)['durationUs']
    ctx.drag(at(duration * .3), at(duration * .6))
    ctx.wait(lambda: _state(ctx, rid)['selection'], 'a drag selects a time')
    _each(ctx, lambda: ctx.keys('Esc'), lambda: ctx.wait(lambda: not _state(ctx, rid)['selection'], 'Esc clears the selected time'))
    ctx.expect(len(_covers(ctx, rid)) == 1, 'the cover itself stays')
    _frame(ctx, 'after')
    _tell(ctx)


# About a dozen drags, each up to a minute on a slow guest (Debian, 2026-12-22, ran out of 720 s).
@recipe('review.frame', needs=('recording',), timeout=1500, red=_in_turn)
def viewer_covers(ctx):
    """Draw, move and resize covers in the picture with the tool still in hand, and pan at 100%."""
    each = _proving(ctx, 'review.frame')
    rid = _open(ctx)
    scale = _inspect(ctx, rid)['canvas'][0] / 640
    boxed = lambda *r: [round(v * scale) for v in r]
    of = lambda mask: next(m for m in _covers(ctx, rid) if m['id'] == mask['id'])['rect']
    ctx.click('toolRedact', window='review')
    _armed(ctx, rid, 'solid')
    first, second = _drawn(ctx, rid, boxed(70, 135, 60, 40)), _drawn(ctx, rid, boxed(160, 135, 50, 40))
    # A slip of 2 px is no cover.
    x, y = _where(ctx, rid, boxed(100, 200, 10, 10))
    ctx.drag((x, y), (x + 2, y + 2), steps=2)
    time.sleep(1)
    ctx.expect(len(_covers(ctx, rid)) == 2, 'a slip of 2 px draws nothing')

    def drag(start, end, wanted, what, mask=first, **options):
        each(lambda: ctx.drag(start, end, **options), lambda: _close(of(mask), wanted), what)
        ctx.expect(_state(ctx, rid)['armed'] == 'solid' and len(_covers(ctx, rid)) == 2, 'Redact is still in hand')
    # A click selects a cover, a drag moves it.
    ctx.click_at(*_where(ctx, rid, second['rect']))
    ctx.wait(lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id') == second['id'], 'a click selects the other cover')
    each(lambda: ctx.click_at(*_where(ctx, rid, first['rect'])),
         lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id') == first['id'], 'a click selects the first cover')
    was = of(first)
    step = round(16 * scale)
    moved = [was[0] + step, was[1] + step, *was[2:]]
    drag(_where(ctx, rid, was), _where(ctx, rid, moved), moved, 'a drag moves the cover')
    # Esc, or the right button, takes a move back while the hand still holds it.
    there = of(first)
    for how in ('Esc', 'right'):
        cancel = []

        def taken_back():
            ctx.drag(_where(ctx, rid, there), _where(ctx, rid, [there[0] + 2 * step, *there[1:]]), cancel=how if cancel else None)
            time.sleep(1)
            ctx.expect(of(first) == there, how + ' takes the move back')

        def hold():
            """Cancel the next drag; without it the cover was moved, so put that right first."""
            if of(first) != there:
                edit_now(ctx, lambda edit: {'op': 'updateMask', 'maskId': first['id'], 'mask': _cover(next(m for m in edit['masks'] if m['id'] == first['id']), rect=there)})
            cancel.append(how)
        _each(ctx, hold, taken_back)
    # Each handle pulls its own side or corner outwards, then back.
    for name, fx, fy in (('top left', 0, 0), ('top', .5, 0), ('top right', 1, 0), ('right', 1, .5), ('bottom right', 1, 1), ('bottom', .5, 1),
                         ('bottom left', 0, 1), ('left', 0, .5)):
        x, y, w, h = of(first)
        dx, dy = step // 2 * round(2 * fx - 1), step // 2 * round(2 * fy - 1)
        wanted = [x + min(0, dx), y + min(0, dy), w + abs(dx), h + abs(dy)]
        grip = _where(ctx, rid, [x, y, w, h], fx, fy)
        pulled = _where(ctx, rid, wanted, fx, fy)
        drag(grip, pulled, wanted, 'the %s handle resizes' % name)
        ctx.drag(_where(ctx, rid, of(first), fx, fy), grip)
        ctx.wait(lambda: _close(of(first), [x, y, w, h]), 'and back')
    _frame(ctx, 'resized', None)
    # Ctrl draws a cover on top of one that is there.
    x, y, w, h = of(second)

    def over():
        with ctx.held_keys('Ctrl'):
            ctx.drag(_where(ctx, rid, [x, y, w, h], .25, .25), _where(ctx, rid, [x, y, w, h], .75, .75))
    each(over, lambda: len(_covers(ctx, rid)) == 3, 'Ctrl draws over the cover')
    ctx.expect(_close(of(second), [x, y, w, h], 0), 'and leaves that one alone')
    # At 100 % a drag pans, and a click beside the covers deselects.
    ctx.keys('Esc')
    _armed(ctx, rid, None)
    at = _full_size(ctx, rid)
    was, boxes = at(), [m['rect'] for m in _covers(ctx, rid)]
    x, y = _view_middle(ctx, rid)
    each(lambda: ctx.drag((x, y), (x, y - 30)), lambda: abs(at()[1] - was[1] + 30) <= 3, 'a drag pans the picture')
    ctx.expect([m['rect'] for m in _covers(ctx, rid)] == boxes, 'and moves no cover')
    _frame(ctx, 'panned', None)
    ctx.click(_fit_button(ctx), window='review')
    ctx.click_at(*_where(ctx, rid, of(first)))
    ctx.wait(lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id') == first['id'], 'the cover is selected')
    now = [m['rect'] for m in _covers(ctx, rid)]
    ctx.expect(now == boxes, 'the click leaves the cover where it is (issue 3117); it was at %s and is at %s' % (boxes[0], now[0]))
    # Half-way down: in this small window the playback bar hides the bottom of the picture (issue 3045).
    each(lambda: ctx.click_at(*_video(ctx, rid, .05, .5)), lambda: not _state(ctx, rid)['selectedEdit'], 'a click beside the covers deselects')
    _export_spoiled(ctx, rid, 'review-check', _moved_cover,
                    shows=lambda test: _proof(ctx, 'review.frame', 'the exported clip has this edit', test))
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


def _room(screen):
    """How wide and how high the part of a monitor is that Hyprland's panels leave free. RESERVED: left, top, right, bottom."""
    whole = [round(screen[side] / screen['scale']) for side in (('height', 'width') if screen.get('transform', 0) % 2 else ('width', 'height'))]
    return [all_ - before - after for all_, before, after in zip(whole, screen['reserved'][:2], screen['reserved'][2:])]


def _sized(ctx, rid, size, words='the window is small'):
    """The review window is SIZE. put.gd can ask for that itself, but Hyprland goes on counting such a window as large as its place among
    the others: it was drawn at 915x554 and nothing could be clicked (Omarchy, NixOS, 2026-12-23). There Hyprland floats it and sets its size."""
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        from tools.lab.surface_driver.recipes import editor
        # Not by ctx.geometry(): it refuses a window that is drawn in another size than Hyprland lists.
        mine = lambda: next((w for w in json.loads(ctx.shell('hyprctl -i 0 -j clients')['stdout']) if w['title'].startswith('Review recording')), None)
        window = 'address:' + ctx.wait(mine, 'Hyprland lists the review window')['address']
        for bit, mode in ((2, 'fullscreen'), (1, 'maximized')):
            if mine()['fullscreen'] & bit:
                editor._hyprland(ctx, 'fullscreen({action="unset",mode="%s",window="%s"})' % (mode, window), 'fullscreenstate 0 0')
        editor._hyprland(ctx, 'float({action="enable",window="%s"})' % window, 'setfloating ' + window)
        editor._hyprland(ctx, 'resize({x=%d,y=%d,window="%s"})' % (*size, window), 'resizewindowpixel exact %d %d,%s' % (*size, window))
        screen = next(m for m in json.loads(ctx.shell('hyprctl -i 0 -j monitors')['stdout']) if m['id'] == mine()['monitor'])
        # In the middle of what the panel leaves free, and never above it.
        x, y = (screen[at] + b + max(0, free - part) // 2 for at, b, free, part in zip('xy', screen['reserved'], _room(screen), size))
        editor._hyprland(ctx, 'move({x=%d,y=%d,window="%s"})' % (x, y, window), 'movewindowpixel exact %d %d,%s' % (x, y, window))
        ctx.wait(lambda: (now := mine()) and (now['size'], now['at']) == (list(size), [x, y]), 'the desktop gave the window its size')
    else:
        _drive(ctx, rid, 'resize', width=size[0], height=size[1])
    ctx.wait(lambda: _state(ctx, rid)['size'] == list(size), words)


def _full_size(ctx, rid):
    """The picture at 100% in the smallest window, where it does not fit; returns where its corner is, in points."""
    _sized(ctx, rid, _state(ctx, rid)['minimumSize'])
    ctx.click('pictureZoomActual', window='review')
    at = lambda: _state(ctx, rid)['video']['rect']
    ctx.wait(lambda: abs(at()[2] * ctx.geometry('review').get('scale', 1) - _inspect(ctx, rid)['canvas'][0]) <= 2, 'the picture is at 100%')
    return at


def _by_words(ctx, name, words):
    """The control NAME of the review window, or by its WORDS where the desktop's Qt gives no object names, as Mint's."""
    return name if ctx.accessible({'pid': ctx.geometry('review')['pid'], 'visible': True, 'objectName': name}) else 'text-glob:' + words


# What screen readers are told where that differs from the words on the button, which is all the catalog has.
SPOKEN = {'playSpeed': 'Playback speed', 'previousFrame': 'Previous frame', 'nextFrame': 'Next frame', 'timelineZoom': 'Zoom the timeline',
          'editsToggle': 'Edits', 'toolUndo': 'Undo', 'toolRedo': 'Redo'}


def _press_button(ctx, name):
    ctx.click(_by_words(ctx, name, SPOKEN[name]), window='review')


def _fit_button(ctx):
    """Its words change with the size of the window."""
    return _by_words(ctx, 'pictureZoomFit', 'Fit · *')


def _view_middle(ctx, rid):
    """The middle of the part of the window that shows the picture."""
    here = {'pid': ctx.geometry('review')['pid'], 'visible': True, 'showing': True}
    view = ctx.accessible({**here, 'objectName': 'frame'}) or ctx.accessible({**here, 'name': 'Recording frame'})    # Mint's Qt gives no object names
    ctx.expect(len(view) == 1, 'the picture is on the screen')
    x, y, w, h = view[0]['rect']
    return round(x + w / 2), round(y + h / 2)


def _one_cover(ctx, rid):
    ctx.click('toolRedact', window='review')
    _armed(ctx, rid, 'solid')
    mask = _drawn(ctx, rid, _places(ctx, rid)[0])
    ctx.keys('Esc')
    _armed(ctx, rid, None)
    ctx.click_at(*_where(ctx, rid, mask['rect']))
    ctx.wait(lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id') == mask['id'], 'the cover is selected')
    return mask


@recipe('review.mask-in-out', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def cover_times(ctx):
    """Shift+I and Shift+O make the selected cover begin and end at the playhead, and it does so in the exported clip."""
    each = _proving(ctx, 'review.mask-in-out')
    rid = _open(ctx)
    _one_cover(ctx, rid)
    frame = 1_000_000 // _inspect(ctx, rid)['config']['fps'] + 1
    # The cover begins with the picture that is shown for the playhead and ends after it. That picture can be the next one after the playhead.
    for key, side, fraction, after in (('Shift+I', 'start', .25, 0), ('Shift+O', 'end', .75, frame)):
        playhead = _seek(ctx, rid, fraction)['playheadUs']
        wanted = _shown(ctx, rid, playhead)['preview']['shownUs'] + after
        each(lambda: ctx.keys(key), lambda: abs(_covers(ctx, rid)[0][side] - wanted) <= frame / 2, key + ' sets that end of the cover at the playhead')
    _frame(ctx, 'timed', None)
    _export_spoiled(ctx, rid, 'review-check', _untimed,
                    shows=lambda test: _proof(ctx, 'review.mask-in-out', 'the exported clip has this edit', test))
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


@recipe('review.mask-delete', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def cover_delete(ctx):
    """Del and Backspace remove the selected cover, and cut the selected time, from the picture and from the timeline."""
    each = _proving(ctx, 'review.mask-delete')
    rid = _open(ctx)
    duration = _inspect(ctx, rid)['durationUs']
    for key, focus in (('Delete', 'picture'), ('Backspace', 'timeline')):
        mask = _one_cover(ctx, rid)
        if focus == 'timeline':
            x, y, w, h = next(m for m in _state(ctx, rid)['masks'] if m['id'] == mask['id'])['timeline']
            ctx.click_at(*_point(ctx, _state(ctx, rid), [x, y, w, h]))
            ctx.wait(lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id') == mask['id'] and not _state(ctx, rid)['frameFocus'], 'its bar in the timeline is selected')
        each(lambda: ctx.keys(key), lambda: not _covers(ctx, rid), key + ' removes the cover selected in the ' + focus)
    for key, focus, start, end in (('Backspace', 'picture', .1, .2), ('Delete', 'timeline', .4, .6)):
        _, at = _strip(ctx, rid)
        ctx.drag(at(duration * start), at(duration * end))
        span = ctx.wait(lambda: _state(ctx, rid)['selection'], 'a drag selects a time')
        if focus == 'picture':
            ctx.keys('B', 'V')       # the picture takes the keyboard with the tool
        had = len(_inspect(ctx, rid)['edit']['cuts'])
        cuts = each(lambda: ctx.keys(key),
                    lambda: (c if len(c := _inspect(ctx, rid)['edit']['cuts']) == had + 1 else None), key + ' cuts the time selected in the ' + focus)
        ctx.expect(any(abs(c['start'] - span['start']) <= 1 and abs(c['end'] - span['end']) <= 1 for c in cuts), 'the cut is that time')
    _frame(ctx, 'cut', None)
    _export_spoiled(ctx, rid, 'review-check', uncut,
                    shows=lambda test: _proof(ctx, 'review.mask-delete', 'the exported clip has this edit', test))
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


@recipe('review.key-frame-nudge', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def cover_nudges(ctx):
    """Arrows move the selected cover 1 px, with Ctrl 10 px, and with Shift resize it from the bottom right; at 100% they pan."""
    each = _proving(ctx, 'review.key-frame-nudge')
    rid = _open(ctx)
    _one_cover(ctx, rid)
    rect = list(_covers(ctx, rid)[0]['rect'])
    for prefix, index, step in (('Ctrl+', 0, 10), ('', 0, 1), ('Shift+', 2, 1)):
        for key, axis, delta in (('Right', index, step), ('Down', index + 1, step), ('Down', index + 1, step), ('Left', index, -step), ('Up', index + 1, -step), ('Right', index, step)):
            rect[axis] += delta
            each(lambda: ctx.keys(prefix + key),
                 lambda: _covers(ctx, rid)[0]['rect'] == rect, prefix + key + (' resizes' if index == 2 else ' moves') + ' the cover')
    _frame(ctx, 'nudged', None)
    _export(ctx, rid)
    # At 100 % the picture keeps the arrows after its cover is removed.
    at = _full_size(ctx, rid)
    ctx.keys('X', 'Return')
    ctx.wait(lambda: len(_covers(ctx, rid)) == 2, 'Enter places a cover in the middle')
    ctx.keys('Esc')     # ends the drawing, and gives the arrows back to the timeline
    ctx.click_at(*_view_middle(ctx, rid))       # a click on the cover hands them to the picture
    ctx.keys('Delete')
    ctx.wait(lambda: len(_covers(ctx, rid)) == 1, 'and Delete removes it')
    was = at()
    each(lambda: ctx.keys('Down'), lambda: 10 < was[1] - at()[1] <= 41, 'Down pans the picture')
    each(lambda: ctx.keys('Up'), lambda: at() == was, 'Up pans back')
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


# On the pattern's flat bright panel, where every one of them shows.
MARKS = (('arrow', 'A', (54, 118, 44, 40)), ('rectangle', 'R', (110, 118, 44, 40)), ('ellipse', 'E', (166, 118, 44, 40)), ('line', 'Shift+L', (222, 118, 40, 40)),
         ('pen', 'P', (54, 180, 44, 30)), ('highlighter', 'H', (110, 180, 44, 20)), ('text', 'T', (160, 180, 60, 40)), ('step', 'Shift+N', (250, 205, 0, 0)))


@recipe('review.annotate', needs=('recording',), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def annotate(ctx):
    """All eight drawing tools by their keys and the menu, restyled and retimed by hand, are in the exported picture."""
    each = _proving(ctx, 'review.annotate')
    rid = _open(ctx)
    scale = _inspect(ctx, rid)['canvas'][0] / 640
    marks = lambda: _inspect(ctx, rid)['edit']['masks']
    # Mint's Qt 6.4 passes no ids on: there it is the one field that has the keyboard and takes text.
    field = ({'states': {'focused': True, 'editable': True}} if ctx.profile.get('at_spi', {}).get('object_names') is False
             else {'objectName': 'annotationText'})
    text_field = lambda: ctx.accessible({'pid': ctx.geometry('review')['pid'], 'visible': True, **field})
    drawn = {}
    for kind, key, rect in MARKS:
        rect = [round(v * scale) for v in rect]

        def take_tool():
            if kind != 'ellipse':
                return ctx.keys(key)
            ctx.click('toolAnnotate', window='review')        # one of them from the menu
            _frame(ctx, 'tools', None)
            _menu_choice(ctx, 'annotationTools', 'text:Ellipse')

        def draw():
            if kind not in ('text', 'step'):
                return ctx.drag(_where(ctx, rid, rect, 0, 0), _where(ctx, rid, rect, 1, 1))
            ctx.click_at(*_where(ctx, rid, rect, 0, 0))
            if kind == 'text':
                ctx.wait(text_field, 'a text field opens in the picture')
                ctx.type_text('Mark')
                ctx.keys('Return')
        each(take_tool, lambda: (s := _state(ctx, rid))['armed'] == kind and not s['viewer']['placeWaiting'], ('the Annotate menu' if kind == 'ellipse' else key) + ' takes the tool ' + kind)
        each(draw, lambda: len(marks()) == len(drawn) + 1 and marks()[-1]['kind'] == kind, 'the ' + kind + ' is drawn')
        drawn[kind] = marks()[-1]['id']
    ctx.keys('Esc')
    ctx.wait(lambda: _state(ctx, rid)['armed'] is None, 'the tool is put away')
    _frame(ctx, 'drawn', None)
    of = lambda kind: next(m for m in marks() if m['id'] == drawn[kind])

    def chosen(kind, fx, fy):
        ctx.click_at(*_where(ctx, rid, of(kind)['rect'], fx, fy))
        ctx.wait(lambda: (_state(ctx, rid)['selectedEdit'] or {}).get('id') == drawn[kind], 'a click selects the ' + kind)
        if not _state(ctx, rid)['panel']['overlayOpen']:
            _press_button(ctx, 'editsToggle')
            ctx.wait(lambda: _state(ctx, rid)['panel']['overlayOpen'], 'its settings are shown')
    # Text, colour, size, an endpoint and the time, each by hand.
    chosen('text', .5, .5)

    def retype():
        ctx.click('editAnnotationText', window='review')
        ctx.wait(text_field, 'the text opens again')
        ctx.keys('Ctrl+A')
        ctx.type_text('Other')
        ctx.keys('Return')

    def recolor():
        ctx.click('annotationColor', window='review')
        _menu_choice(ctx, 'annotationColors', 'text:Blue')

    def resize():
        ctx.click('annotationSize', window='review')
        ctx.keys('Ctrl+A')
        ctx.type_text('12')
        ctx.keys('Return')
    each(retype, lambda: of('text')['text'] == 'Other', 'the text is changed')
    chosen('arrow', .5, .5)
    each(recolor, lambda: int(of('arrow')['color'][5:7], 16) > 200 > int(of('arrow')['color'][1:3], 16), 'the arrow is blue')
    each(resize, lambda: of('arrow')['size'] == 12, 'the arrow is 12 px thick')
    tip = of('arrow')['points'][1]
    wanted = [tip[0], tip[1] - round(30 * scale)]
    each(lambda: ctx.drag(_where(ctx, rid, [*tip, 0, 0]), _where(ctx, rid, [*wanted, 0, 0])),
         lambda: _close(of('arrow')['points'][1], wanted), 'its tip is pulled up')
    playhead = _seek(ctx, rid, .5)['playheadUs']
    _shown(ctx, rid, playhead)
    each(lambda: ctx.keys('Shift+I'), lambda: abs(of('arrow')['start'] - playhead) < 40_000, 'the arrow begins in the middle of the clip')
    _frame(ctx, 'changed', None)
    pad = lambda r: [max(0, r[0] - 2), max(0, r[1] - 2), r[2] + 4, r[3] + 4]
    wanted = {kind: pad(of(kind)['rect']) for kind in drawn}
    duration = _inspect(ctx, rid)['durationUs']
    for name, time, there in (('early', .2, set(drawn) - {'arrow'}), ('late', .8, set(drawn))):
        for (kind, rect), (recorded, exported) in zip(wanted.items(), _export_frames(ctx, rid, name, duration * time, wanted.values())):
            ctx.note('%s at %.1f: %.1f' % (kind, time, _differs(recorded, exported)))
            ctx.expect((_differs(recorded, exported) > 6) == (kind in there), '%s %s in the exported picture %s' % (kind, 'is' if kind in there else 'is not yet', name))
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


def _covers_drawn(ctx, rid):
    """The covers whose bar the timeline draws now."""
    return {m['id'] for m in _state(ctx, rid)['masks'] if m['timeline'][2] > 0}


def _rows(ctx):
    """The rows of the Edits list that are on screen."""
    here = {'pid': ctx.geometry('review')['pid'], 'visible': True, 'showing': True}
    if ctx.profile.get('at_spi', {}).get('object_names') is False:      # Mint: a row is known by its name, "Trim, 1 second to 4 seconds"
        return ctx.accessible({**here, 'role': 'filler', 'name': '*, *'})
    return ctx.accessible({**here, 'objectName': 'reviewPanelRow'})


@recipe('review.mask-options', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def edits_panel(ctx):
    """The Edits button opens and closes the list, also in a small window."""
    rid = _open(ctx)
    _add(ctx, rid)
    ctx.keys('Esc')
    wide = _state(ctx, rid)['size']
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        # It may begin as large as the screen. Below the panel its lower end would be off the screen, and no picture of it could be taken (Omarchy, 2026-12-24).
        rooms = [_room(screen) for screen in json.loads(ctx.shell('hyprctl -i 0 -j monitors')['stdout'])]
        wide = [min(most, side, *(room[at] for room in rooms)) for at, (most, side) in enumerate(zip((1600, 900), wide))]
    for name, size in (('small', [1100, 700]), ('wide', wide)):
        _sized(ctx, rid, size, 'the window has its ' + name + ' size')
        ctx.expect(not _rows(ctx), 'the list is closed')
        toggle = lambda: _press_button(ctx, 'editsToggle')
        _each(ctx, toggle, lambda: ctx.wait(lambda: len(_rows(ctx)) == 1, 'Edits opens the list, and it holds the one cover'))
        _frame(ctx, name + '-open', None)
        _each(ctx, toggle, lambda: ctx.wait(lambda: not _rows(ctx), 'Edits closes the list'))
    _tell(ctx)


@recipe('review.picture-zoom', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def picture_zoom(ctx):
    """100% and Fit change the size the picture is drawn at."""
    rid = _open(ctx)
    # The number can only be read where the picture really is, so each reading also proves the size it is drawn at.
    drawn = lambda: _state(ctx, rid)['video']['rect'][2]
    fit = drawn()
    number = _counter(ctx, rid, 'fit')
    scale = ctx.geometry('review').get('scale', 1)
    real = _inspect(ctx, rid)['canvas'][0] / scale
    in_turn.found(ctx, at='the start, which is Fit', width_drawn=fit, width_of_the_recording=real, number_in_the_picture=number)
    ctx.expect(abs(fit - real) > 50, 'Fit draws this picture at another size')

    def measured(button, wanted, within, words):
        """The width is written down whatever it is: in the red run the press is left out, and the old one stands there."""
        try:
            ctx.wait(lambda: abs(drawn() - wanted) <= within, words)
        finally:
            in_turn.found(ctx, at='after ' + button, width_drawn=drawn(), width_wanted=wanted)
    _each(ctx, lambda: ctx.click('pictureZoomActual', window='review'), lambda: measured('100%', real, 1, '100% draws every pixel as one'))
    ctx.expect(_counter(ctx, rid, 'actual') == number, 'the same picture, at its own size')
    _each(ctx, lambda: ctx.click(_fit_button(ctx), window='review'), lambda: measured('Fit', fit, 0, 'Fit fills the window again'))
    ctx.expect(_counter(ctx, rid, 'fit-again') == number, 'with the same picture')
    _tell(ctx)


@recipe('review.wheel-lanes', needs=('recording',), timeout=EXPORT_BUDGET, red=_in_turn)
def wheel_lanes(ctx):
    """More covers than the timeline has room for: the wheel, the scroll bar, the +n button and the divider each bring the others in sight."""
    rid = _open(ctx)
    for _ in range(5):
        _select_time(ctx, rid, .1, .4)
        _add(ctx, rid, centered=True)
    ctx.keys('Esc')
    everyone = {m['id'] for m in _inspect(ctx, rid)['edit']['masks']}
    lane = lambda: _point(ctx, s := _state(ctx, rid), next(m for m in s['masks'] if m['timeline'][2] > 0)['timeline'])
    order = [m['id'] for m in _covers(ctx, rid)]

    def lanes():
        s = _state(ctx, rid)
        return {'lanes_scrolled_px': s['timeline'].get('laneScroll'), 'covers_in_sight': [order.index(m['id']) + 1 for m in s['masks'] if m['timeline'][2] > 0]}
    in_turn.found(ctx, before_the_wheel=lanes())
    for _ in range(4):      # put.gd may have brought the last cover it added in sight; the check starts at the top
        ctx.scroll(*lane(), 10)
        time.sleep(1)
        first = _covers_drawn(ctx, rid)
        in_turn.found(ctx, after_ten_notches_up=lanes())
        if _covers(ctx, rid)[0]['id'] in first:
            break
        ctx.note('the wheel has not brought the first cover in sight yet; it is turned once more')     # Kubuntu, 2026-12-22: it began at the third
    ctx.expect(_covers(ctx, rid)[0]['id'] in first, 'the check starts at the first cover')
    ctx.expect(len(everyone) == 5 and len(first) == 2 and _state(ctx, rid)['timeline']['hiddenCovers'] == 3, 'two of the five covers have a lane, three are out of sight')
    _frame(ctx, 'two-lanes', None)
    pid = ctx.geometry('review')['pid']
    part = lambda name: next(iter(ctx.accessible({'pid': pid, 'visible': True, 'name': name})), None)
    _each(ctx, lambda: ctx.click('text:' + part('3 more covers not shown*')['name'], window='review'),
          lambda: ctx.wait(lambda: len(_rows(ctx)) == 5, '+3 opens the Edits list with all five'))
    ctx.expect(_covers_drawn(ctx, rid) == first, 'the lanes still show the same two')
    _frame(ctx, 'plus-three', None)
    _press_button(ctx, 'editsToggle')
    ctx.wait(lambda: not _rows(ctx), 'the list is closed again')

    def turned(notches, there, which):
        for turn in range(3):
            if turn:
                # Aurora's real desktop, 2026-12-23: ten notches through its remote screen moved the lanes by one cover, as one does elsewhere.
                ctx.note('the wheel has not brought the %s covers in sight yet; it is turned once more' % which)
            ctx.scroll(*lane(), notches)
            time.sleep(1)
            if there(_covers_drawn(ctx, rid)):
                break
    _each(ctx, lambda: turned(-10, lambda drawn: not drawn & first, 'last'), lambda: ctx.wait(lambda: (d := _covers_drawn(ctx, rid)) and not d & first, 'the wheel over the lanes brings the last covers in sight'))
    _frame(ctx, 'wheel-down', None)
    _each(ctx, lambda: turned(10, lambda drawn: drawn == first, 'first'), lambda: ctx.wait(lambda: _covers_drawn(ctx, rid) == first, 'the wheel brings the first ones back'))
    bar = part('Cover lanes scroll*')
    ctx.expect(bar, 'the lanes have a scroll bar')
    box, g = bar['rect'], ctx.geometry('review')
    x, top, bottom = box[0] + box[2] / 2, box[1] + 3, box[1] + box[3] - 2
    screen = lambda y: (round((x - g.get('screen_x', 0)) * g.get('scale', 1)), round((y - g.get('screen_y', 0)) * g.get('scale', 1)))
    _each(ctx, lambda: ctx.drag(screen(top), screen(bottom)),
          lambda: ctx.wait(lambda: _covers_drawn(ctx, rid) - first, 'dragging the scroll bar brings others in sight'))
    _frame(ctx, 'scroll-bar', None)
    s = _state(ctx, rid)
    x, y = _point(ctx, s, s['timeline']['divider'])
    _each(ctx, lambda: ctx.drag((x, y), (x, y - round(120 * g.get('scale', 1)))),
          lambda: ctx.wait(lambda: _covers_drawn(ctx, rid) == everyone, 'dragging the divider up makes room for all five'))
    ctx.expect(_state(ctx, rid)['timeline']['hiddenCovers'] == 0, 'none is out of sight')
    _frame(ctx, 'divider-up', None)
    # Above Fit the wheel over the filmstrip moves through the recording.
    _seek(ctx, rid, 0)
    levels = lambda: _state(ctx, rid)['timeline']['zoomLevels']
    if len(levels()) < 2:
        # Omarchy makes the window as wide as the screen. There this recording has eight points for each picture already at Fit, so there
        # is no level above it and nothing to move to (2026-12-24).
        _sized(ctx, rid, _state(ctx, rid)['minimumSize'])
    if len(levels()) < 2:
        ctx.blocked('the recording is too short for a zoom level above Fit')
    _drive(ctx, rid, 'timelineZoom', level=levels()[-1])
    seen = lambda: _state(ctx, rid)['timeline']['visible']
    before = seen()
    s, at = _strip(ctx, rid)
    middle = at((before['start'] + before['end']) / 2)
    after = _each(ctx, lambda: ctx.scroll(*middle, -3),
                  lambda: ctx.wait(lambda: (v if (v := seen())['start'] > before['start'] else None), 'the wheel over the filmstrip moves to later pictures'))
    ctx.expect(abs((after['end'] - after['start']) - (before['end'] - before['start'])) < 2000, 'without zooming')
    _each(ctx, lambda: ctx.scroll(*middle, 3), lambda: ctx.wait(lambda: seen()['start'] < after['start'], 'the wheel moves back to earlier ones'))
    _frame(ctx, 'after', None)
    _tell(ctx)


@recipe('review.timeline-zoom', needs=('recording-long',), timeout=EXPORT_BUDGET, red=_in_turn)
def timeline_zoom(ctx):
    """Every level of the zoom menu, every key and Ctrl with the wheel; a click then lands on the moment the zoomed strip shows there."""
    # A short recording has two levels only: the deepest one shows eight pixels for each picture. Even in the small window it takes
    # about 220 pictures for a third, and the usual recording had as few as 203.
    rid = _open(ctx, 'recording-long')
    _sized(ctx, rid, _state(ctx, rid)['minimumSize'])
    duration = _inspect(ctx, rid)['durationUs']
    _shown(ctx, rid, _seek(ctx, rid, 0)['playheadUs'])
    zero = _counter(ctx, rid, 'first-picture')
    timeline = lambda: _state(ctx, rid)['timeline']

    def zoomed(level, what):
        ctx.wait(lambda: timeline()['zoom'] == level, what)
        visible = timeline()['visible']
        ctx.expect(abs((visible['end'] - visible['start']) - duration / level) < duration * .02, 'it shows that part of the recording')
        return visible

    def lands():
        """Click the strip a third of the way: the picture must be the one that belongs there at this zoom."""
        visible = timeline()['visible']
        moment = visible['start'] + (visible['end'] - visible['start']) / 3
        ctx.click_at(*_strip(ctx, rid)[1](moment))
        ctx.wait(lambda: abs((s := _state(ctx, rid))['playheadUs'] - moment) <= 50_000 and s['preview']['shownUs'] is not None and not s['preview']['stale'], 'the click goes there')
        _shows(ctx, rid, 'clicked-when-zoomed', zero, moment)
    levels = timeline()['zoomLevels']
    ctx.expect(levels[0] == 1 and len(levels) > 2, 'this recording can be zoomed in by more than one level')
    for level in [*levels[1:], 1]:
        def choose():
            _press_button(ctx, 'timelineZoom')
            _menu_choice(ctx, 'timelineZoomMenu', 'text:Fit' if level == 1 else 'text:%d×' % level)
        _each(ctx, choose, lambda: zoomed(level, 'the menu sets ' + ('Fit' if level == 1 else '%d×' % level)))
        lands()
    _picture(ctx, rid)
    playhead = _seek(ctx, rid, .6)['playheadUs']
    for closer, further in (('=', '-'), ('Ctrl+=', 'Ctrl+-')):
        for key, level in ((closer, levels[1]), (closer, levels[2]), (further, levels[1]), (further, 1)):
            visible = _each(ctx, lambda: ctx.keys(key), lambda: zoomed(level, key + ' goes to %d×' % level))
            ctx.expect(visible['start'] <= playhead <= visible['end'], 'around the playhead')
    ctx.keys('=', '=')
    zoomed(levels[2], 'zoomed in again')
    _each(ctx, lambda: ctx.keys('Shift+Z'), lambda: zoomed(1, 'Shift+Z shows everything'))
    if not ctx.target.physical:
        moment = duration * .25
        _, at = _strip(ctx, rid)
        point = at(moment)

        def wheel():
            with ctx.held_keys('Ctrl'):
                ctx.scroll(*point, 2)
        _each(ctx, wheel, lambda: zoomed(levels[2], 'Ctrl and the wheel zoom in, a level a notch'))
        ctx.expect(abs(_strip(ctx, rid)[1](moment)[0] - point[0]) <= 3, 'around the pointer')
    _frame(ctx, 'after', None)
    _tell(ctx)


def _other_format(ctx):
    """Red: put.gd exports MP4 whatever is chosen."""
    rid = ctx.call('recording.capabilities')['active']
    _drive(ctx, rid, 'format', format='mp4', codec='h264')
    ctx.wait(lambda: _inspect(ctx, rid)['config']['format'] == 'mp4', 'the format is set back')


@recipe('review.format', needs=('counter-desktop', 'private-sound'), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def formats(ctx):
    """Every format chosen by hand is exported with its sound; GIF and WebP only within their limit; without the sound when it is unticked."""
    ctx._fixture_manager.scope.patch({'limits': {'recordingAnimationSeconds': 4}})
    rid = _record(ctx, _cli(ctx), ctx.fixture('counter-desktop'), sound=True)
    source, info = _witness(ctx, rid, take(ctx, rid, dict(ctx.fixture('private-sound')))['pauses'], sound=True)
    edit_now(ctx, {'op': 'addCut', 'start': CUT[0], 'end': CUT[1]})
    ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
    _frame(ctx, 'before')
    offered, end = ctx.call('recording.capabilities'), None
    shows = lambda words, test: _proof(ctx, 'review.format', words, test)

    def saved(fmt, codec, sound, name):
        def copied(name):
            # put.gd refuses an ending that is not its format's, which a red run has changed.
            path = '%s/%s.%s' % (ctx.fixture('counter-desktop').output_dir, name, _inspect(ctx, rid)['config']['format'])
            _copy(ctx, lambda *call: ctx.call(*call), rid, path)
            return path

        def judged(path):
            judge(ctx, path, source, trim=[0, end], cuts=[CUT], masks=[], fmt=fmt, codec=codec, sound=sound)

        def right(path):
            shows('the saved ' + fmt + ' has every picture that was kept', lambda: judged(path))
        if fmt == 'mp4':
            return judged(copied(name))
        if fmt in ('gif', 'webp'):
            path = copied(name)
            _broken(ctx, lambda ctx: grade(ctx, 'take-one-out', path), lambda: right(path))
            if not ctx.broken:
                return
        if ctx.broken:
            _other_format(ctx)
        other = copied(name + '-other')
        _broken(ctx, lambda _ctx: None, lambda: right(other))
        if ctx.broken:
            _drive(ctx, rid, 'format', format=fmt, codec=codec)
    for fmt, codec in (*list(FORMAT_NAMES)[1:], ('mp4', 'h264')):
        if fmt not in offered['formats'] or codec and codec not in offered['codecs'].get(fmt, []):
            # Fedora's own packages leave H.265 out. The plain formats are there on every desktop.
            ctx.expect(codec == 'h265', 'this desktop offers ' + FORMAT_NAMES[fmt, codec])
            continue
        _each(ctx, lambda: _choose_format(ctx, rid, fmt, codec),
              lambda: shows(FORMAT_NAMES[fmt, codec] + ' is chosen', lambda: ctx.wait(
                  lambda: (c := _inspect(ctx, rid)['config'])['format'] == fmt and c.get('codec', '') == codec, FORMAT_NAMES[fmt, codec] + ' is chosen')))
        if fmt == 'gif':
            if _saved_copy_actions(_state(ctx, rid)):       # a build from before #3086: the line about the earlier copy hides the one about the length
                ctx.click('text:Dismiss', window='review')
                ctx.wait(lambda: not _saved_copy_actions(_state(ctx, rid)), 'the line about the earlier copy is gone')
            ctx.wait(lambda: any('4' in f['text'] for f in _state(ctx, rid)['statusFacts']), 'the window says that this clip is over the limit')
            _frame(ctx, 'over-the-limit', None)
            end = CUT[1] + 2_000_000        # four seconds are left with the cut taken out
            _each(ctx, lambda: ctx.click('text:Keep the first 4 s', window='review'),
                  lambda: shows('the clip ends at the limit', lambda: ctx.wait(
                      lambda: abs((_inspect(ctx, rid)['edit']['trimEnd'] or 0) - end) <= 1, 'the clip ends at the limit')))
        saved(fmt, codec, fmt not in ('gif', 'webp'), 'as-' + (codec or fmt))
    _each(ctx, lambda: ctx.click('reviewAudioCheck', window='review'),
          lambda: shows('the sound is unticked', lambda: ctx.wait(lambda: not _inspect(ctx, rid)['config']['audio']['system'], 'the sound is unticked')))
    saved('mp4', 'h264', False, 'without-sound')
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


@recipe('review.save-copy', needs=('recording-copy',), timeout=EXPORT_BUDGET, red=_in_turn)
def save_copy(ctx):
    """The button opens put.gd's file window; the clip is written under the name typed there, right in every frame."""
    rid = _open(ctx, 'recording-copy')
    info = _inspect(ctx, rid)
    fixture = ctx.fixture('recording-copy')
    path = str(PurePosixPath(fixture['output_dir']) / ('user-copy.' + info['config']['format']))
    # Seen open before choose_review_copy, which would open it by itself.
    shows = lambda words, test: _proof(ctx, 'review.save-copy', words, test)
    opens = lambda: shows('the button opens the file window', lambda: ctx.wait(lambda: _state(ctx, rid)['fileDialog']['open'], 'Save a copy… opens the file window'))
    ctx.break_here()
    _without(ctx, opens)

    def made():
        ctx.click('saveCopy', window='review')
        opens()
        choose_review_copy(ctx, rid, path, output_dir=fixture['output_dir'])
        shows('the clip is saved under the typed name with every picture', lambda: _saved(ctx, rid, path, info))
    # A red run saves a clip that lacks its first second.
    _broken(ctx, lambda ctx: edit_now(ctx, {'op': 'setTrim', 'start': 1_000_000, 'end': None}), made)
    ctx.wait(lambda: (s := _state(ctx, rid))['visible'] and (s.get('savedCopy') or {}).get('current'),
             'saved copy keeps private review open')
    _frame(ctx, 'saved', '49-review-saved-copy')
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


def _folder_shown(ctx, path):
    """Press Show in folder, and look for the desktop's file manager with that folder open."""
    folder = Folder(ctx)     # from here on the check's end closes the file manager, also after the time limit
    opened = _each(ctx, lambda: ctx.click('text:Show in folder', window='review'), lambda: folder.shown(PurePosixPath(path).parent.name))
    ctx.note('the file manager: ' + repr(opened['title']))
    ctx.frame('folder')
    folder.close()


@recipe('review.status-actions', needs=('counter-desktop',), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def status_actions(ctx):
    """Every action of the status line, by its button: the retried export, the clipboard, the folder, the limit and the other format."""
    each = _proving(ctx, 'review.status-actions')
    ctx._fixture_manager.scope.patch({'limits': {'recordingAnimationSeconds': 4}})
    shows = lambda words, test: _proof(ctx, 'review.status-actions', words, test)
    failure = ctx.fixture('recording-export-failure')
    rid, path = _open(ctx, 'recording-export-failure'), failure['retry_path']
    ctx.expect(_inspect(ctx, rid)['lastExport']['status'] == 'failed', 'the export really failed')
    _frame(ctx, 'export-failed', None)
    asked = _inspect(ctx, rid)
    _each(ctx, lambda: ctx.click('text:Try again', window='review'),
          lambda: shows('Try again exports the clip to where that failed', lambda: _saved(ctx, rid, path, asked, retry=True)))
    ctx.wait(lambda: {'copyPath', 'showInFolder', 'dismissSavedCopy'} <= _saved_copy_actions(_state(ctx, rid)), 'the saved copy has its actions')
    _frame(ctx, 'saved', None)
    ctx.expect(not ctx.clipboard_matches(path), 'the clipboard holds something else')
    press = lambda name: lambda: ctx.click('text:' + name, window='review')
    each(press('Copy path'), lambda: ctx.clipboard_matches(path), 'Copy path puts the path on the clipboard')
    each(press('Dismiss'), lambda: not _saved_copy_actions(_state(ctx, rid)), 'Dismiss takes the line away')
    _choose_format(ctx, rid, 'gif')
    each(press('Keep the first 4 s'), lambda: _inspect(ctx, rid)['edit']['trimEnd'] == 4_000_000, 'the clip ends after four seconds')
    _export(ctx, rid, 'kept')
    _undo(ctx, rid)
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['trimEnd'] is None, 'the whole clip is back')
    if _saved_copy_actions(_state(ctx, rid)):       # a build from before #3086: the line about the earlier copy stands before the next
        press('Dismiss')()
        ctx.wait(lambda: not _saved_copy_actions(_state(ctx, rid)), 'the line about the earlier copy is gone')
    name, mp4 = 'Use MP4 (H.264)', lambda: _state(ctx, rid)['format'] == {'format': 'mp4', 'codec': 'h264'}
    hyprland = (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl'
    use = (lambda: _press_new(ctx, rid, name)) if hyprland else press(name)
    try:
        each(use, mp4, 'the clip will be an MP4')
    except RecipeFailed:
        if hyprland:    # it stays a failure; this only says whether put.gd took no click there or missed the first one (#3722)
            with beside_the_failure(ctx, 'what a second click does', seconds=20):
                use()
                time.sleep(2)
                in_turn.found(ctx, a_second_click_made_it_an_mp4=mp4())
        raise
    whole = _export(ctx, rid, 'as-mp4')['lastExport']['path']
    ctx.wait(lambda: 'showInFolder' in _saved_copy_actions(_state(ctx, rid)), 'the new copy can be shown in its folder')
    _folder_shown(ctx, whole)
    _new(ctx, rid)
    _tell(ctx)


def _press_new(ctx, rid, name):
    """A click on the button NAME of a line that was built anew a moment ago: it goes there once the button stays at one place.
    The receipt says where the button was before and after, what the line said, and where the pointer is (NixOS, #3722)."""
    here = {'pid': ctx.geometry('review')['pid'], 'name': name, 'visible': True, 'showing': True}
    looks = []

    def rests():
        looks.append([node['rect'] for node in ctx.accessible(here) if 'button' in node['role']])
        return len(looks) > 1 and looks[-1] and looks[-1] == looks[-2]
    line = lambda: [row['text'] for row in _state(ctx, rid)['statusRow']]
    try:
        ctx.wait(rests, name + ' stays at one place', timeout=6, interval=.3)
    except RecipeFailed:    # the click below looks for it once more, and says what is wrong
        in_turn.found(ctx, never_at_one_place=name, looks=looks[-5:])
    before = line()
    ctx.click('text:' + name, window='review')
    # Asked before anything else moves the pointer. It is where the click went.
    pointer = ctx.shell('hyprctl -i 0 cursorpos')['stdout'].strip()
    in_turn.found(ctx, clicked=name, the_button_was_at=looks[-3:], the_pointer_is_at=pointer, the_line_said=before, it_says_now=line())


def _undo(ctx, rid):
    before = _inspect(ctx, rid)['edit']['revision']
    _picture(ctx, rid)
    ctx.keys('Ctrl+Z')
    _changed(ctx, rid, before)


@recipe('review.destination-menu', needs=('counter-desktop', 'loopback-s3'), timeout=EXPORT_BUDGET, red=_left_out)
def destination_menu(ctx):
    """The menu beside Upload says where this recording goes. It holds that one text."""
    service, scope = ctx.fixture('loopback-s3'), ctx._fixture_manager.scope
    scope.patch({'actions': {'record': {'destination': 'upload', 'profileId': service.profile_id}}})
    rid = recording(scope).id
    ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
    named = service.profile['label'] + ' · *'       # how Mint's Qt, without ids, tells the button
    _press(ctx, lambda: _press_named(ctx, 'uploadDestinationMenu', named))
    shown = lambda **query: ctx.accessible({'pid': ctx.geometry('review')['pid'], 'visible': True, 'showing': True, **query})
    ctx.wait(lambda: any(n['role'] in ('menu', 'popup menu') for n in shown()), 'the destination menu opens')
    # AT-SPI does not list that label; the button describes itself with the same words, and the frame shows them.
    nodes = shown()
    ids = any(n['objectName'] for n in nodes)
    said = [n['description'] for n in nodes if (n['objectName'] == 'uploadDestinationMenu' if ids else fnmatch.fnmatchcase(n['name'], named) and n['description'])]
    ctx.note('the button says: ' + repr(said))
    ctx.expect(len(said) == 1 and all(part in said[0] for part in ('Destination: ' + service.profile['label'], 'Sharing: ')), 'it names the server and the sharing')
    ctx.frame('destination-menu')


@recipe('review.upload', needs=('counter-desktop', 'loopback-s3'), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def upload(ctx):
    """Upload by the button, by Ctrl+Enter and by Enter on the button; Enter elsewhere sends nothing. The server must hold every frame."""
    service, scope = ctx.fixture('loopback-s3'), ctx._fixture_manager.scope
    scope.patch({'actions': {'record': {'destination': 'upload', 'profileId': service.profile_id}}})

    def by_enter(rid):
        _picture(ctx, rid)
        ctx.keys('Return')
        time.sleep(2)
        ctx.expect(_inspect(ctx, rid)['state'] == 'reviewing' and _state(ctx, rid)['visible'], 'Enter on the picture uploads nothing')
        button = {'pid': ctx.geometry('review')['pid'], 'objectName': 'upload', 'states': {'focused': True}}
        for _ in range(60):
            if ctx.accessible(button):
                break
            ctx.keys('Tab')
        ctx.expect(ctx.accessible(button), 'Tab reaches Upload')
        _frame(ctx, 'upload-has-the-keyboard', None)
        ctx.keys('Return')

    def by_keys(rid):
        _picture(ctx, rid)
        ctx.keys('Ctrl+Return')
    for how, press in (('the button', lambda rid: ctx.click('upload', window='review')), ('Ctrl+Enter', by_keys), ('Enter', by_enter)):
        clip = recording(scope)
        rid = clip.id
        ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
        cut = _cut(ctx, rid)
        ctx.break_here()
        ctx.note('uploading by ' + how)
        got = lambda: _proof(ctx, 'review.upload', 'the server has the clip uploaded by ' + how, lambda: received(ctx, rid, lambda path: judge(
            ctx, path, clip.source, trim=[0, None], cuts=[[cut['start'], cut['end']]], masks=[], fmt='mp4', codec='h264')))
        # A red run looks for the upload without the press, and then uploads a clip without its cut; the next one is a new recording.
        _without(ctx, got)
        _broken(ctx, uncut, lambda: (press(rid), got()))
    # Upload closes review; frame the terminal surface, retaining a catalog reference.
    ctx.view('ui.history')
    _frame(ctx, 'after', '01-history-list', 'history')
    _new(ctx, rid)
    _tell(ctx)


@recipe('review.upload-instead', 'review.destination-switch', needs=('counter-desktop', 'loopback-s3'),
        timeout=EXPORT_BUDGET, red=_in_turn)
def upload_instead(ctx):
    """A destination that takes only images refuses the clip in the window; the server that takes it gets it instead."""
    each = _proving(ctx, 'review.destination-switch')
    service, scope = ctx.fixture('loopback-s3'), ctx._fixture_manager.scope

    # Never reached: the window has to refuse before anything is sent.
    def picky(*accepts):
        only = {'id': 'images-only', 'label': 'Images only', 'provider': 'custom-http', 'credentials': {'mode': 'session', 'reference': None},
                'settings': {'requestUrl': service.endpoint + '/never', 'accepts': list(accepts),
                             'requestMethod': 'POST', 'body': 'multipart', 'fileFormName': 'file', 'responseUrl': '{response}',
                             'allowInsecureHttp': False, 'dataSecret': False, 'connectTimeoutMs': 1000, 'requestTimeoutMs': 30000,
                             **{name: [] for name in ('arguments', 'headers', 'parameters', 'secrets')},
                             **{name: '' for name in ('data', 'deletionUrl', 'errorMessage', 'thumbnailUrl')}}}
        scope.patch({'profiles': [only, service.profile], 'actions': {'record': {'destination': 'upload', 'profileId': 'images-only'}}})
    upload = lambda: _state(ctx, rid)['upload']

    def refuses():
        _proof(ctx, 'review.upload-instead', 'the window says that this destination does not take the clip', refused_here)

    def refused_here():
        refused = ctx.wait(lambda: (u if (u := upload()).get('warning') else None), 'the window says the destination does not take the clip', timeout=15)
        ctx.expect(refused['blocked'] and not refused['uploadEnabled'] and refused['code'] == 'destination_type_unsupported', 'Upload to it is off')
        ctx.expect('Images only' in refused['warning'] and refused['switcherShown'], 'the warning names it and another destination can be chosen')
    ctx.break_here()
    if ctx.broken:       # red: a clip whose destination takes it after all
        picky('image', 'text', 'file')
        rid = recording(scope).id
        ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
        _without(ctx, refuses, 'the limit')
        ctx.call('recording.cancel', {'id': rid})
    picky('image')
    rid = _open(ctx)
    refuses()
    _frame(ctx, 'refused', '43-review-upload-limit')
    _cut(ctx, rid)

    def choose():
        if _by_words(ctx, 'uploadDestinationChoice', '') == 'uploadDestinationChoice':
            ctx.click('uploadDestinationChoice', window='review')
        else:       # Mint's Qt calls the list by what is chosen in it; it is the only one in this window
            from tools.lab.surface_driver.recipes import history
            history._click_window_node(ctx, 'review', {'role': 'combo box'})
        pick_from_list(ctx, ctx.geometry('review')['pid'], service.profile['label'])
    each(choose,
         lambda: (u := upload())['uploadEnabled'] and not u['blocked'] and u['destination'] == service.profile['label'], 'Upload is on for the chosen server')
    # The list offers only what takes the clip, so an agent asks for the first destination again: the button needs it.
    _drive(ctx, rid, 'destination', profileId='')
    ctx.wait(lambda: upload()['blocked'] and upload()['destination'] == 'Images only', 'back at the first destination, Upload is off again')
    asked = _inspect(ctx, rid)
    _each(ctx, lambda: ctx.click(_by_words(ctx, 'uploadLimitSwitch', 'Upload to * instead'), window='review'), lambda: _proof(
        ctx, 'review.upload-instead', 'the server that takes the clip has it', lambda: received(ctx, rid, lambda path: _verify(ctx, path, asked))))
    ctx.view('ui.history')
    _frame(ctx, 'after', '01-history-list', 'history')
    _new(ctx, rid)
    _tell(ctx)


@recipe('confirm.review-discard', 'review.discard', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def discard(ctx):
    """Discard asks first. Keep reviewing keeps the edits; Discard recording takes the recording off the disk."""
    rid = _open(ctx)
    _cut(ctx, rid)
    before = _inspect(ctx, rid)['edit']
    _each(ctx, lambda: ctx.click('discard', window='review'),
          lambda: ctx.wait(lambda: _state(ctx, rid)['discardConfirmation']['open'], 'discard confirmation opens'))
    _frame(ctx, 'confirmation', '41-review-discard-confirm', _question(ctx))
    _each(ctx, lambda: _press_named(ctx, 'keepReviewing', 'Keep reviewing', _question(ctx)),
          lambda: ctx.wait(lambda: not _state(ctx, rid)['discardConfirmation']['open'], 'Keep reviewing returns to review'))
    ctx.expect(before['cuts'] and _inspect(ctx, rid)['edit'] == before, 'Keep reviewing keeps the cut')
    ctx.expect(_state(ctx, rid)['cuts'] and on_disk(ctx, rid), 'the window still shows it and the recording is on the disk')
    _frame(ctx, 'kept')
    ctx.click('discard', window='review')
    ctx.wait(lambda: _state(ctx, rid)['discardConfirmation']['open'], 'second discard confirmation opens')
    _each(ctx, lambda: _press_named(ctx, 'confirmDiscard', 'Discard recording', _question(ctx)),
          lambda: ctx.wait(lambda: not on_disk(ctx, rid), 'the recording is gone from the disk'))
    op = ctx.wait(lambda: (s if (s := ctx.call('operation.inspect', {'id': rid}))['state'] == 'cancelled' else None),
                  'discard ends operation as cancelled')
    ctx.expect(not op.get('items'), 'discard published nothing')
    ctx.view('ui.history')
    _frame(ctx, 'after', '01-history-list', 'history')
    _tell(ctx)


def _question(ctx):
    """The window that asks "Discard recording?". Newer Qt tells it as an alert and not as a dialog; Mint's profile knows it by its title."""
    return 'reviewDiscard' if 'reviewDiscard' in ctx.profile.get('windows', {}) else 'confirmAction'


def _minimized(ctx):
    """The desktop says that the review window is minimized. On Wayland only its own list of windows knows that, not AT-SPI."""
    compositor = ctx.profile.get('compositor')
    if compositor and ctx.profile.get('session') == 'wayland':
        rows = [w for w in ctx._probe('compositor_windows', {'compositor': compositor})['windows']
                if (w.get('title') or '').startswith('Review recording') and 'minimized' in w]
        return bool(rows) and all(w['minimized'] for w in rows)     # a window that is gone altogether isn't minimized
    rows = ctx.windows({'title': '^Review recording', 'include_hidden': True})
    if ctx.profile.get('session') == 'x11':
        return any((w.get('states') or {}).get('minimized') for w in rows)
    return bool(rows) and not ctx.windows({'title': '^Review recording'})


def _on_screen_again(ctx):
    """The review window is there and not minimized: one that put.gd closed instead isn't minimized either."""
    return bool(ctx.windows({'title': '^Review recording'})) and not _minimized(ctx)


@recipe('review.window-close', needs=('recording',), timeout=CAPTURE_BUDGET, red=_in_turn)
def window_close(ctx):
    from tools.lab.surface_driver.recipes import history
    rid = _open(ctx)
    shown = {n['objectName'] for n in ctx.accessible({'owned': True, 'visible': True, 'showing': True}) if n['objectName'].startswith('window')}
    if 'windowMaximize' in shown and history._ignores_maximize(ctx):
        # Hyprland's example configuration says so, and NixOS's desktop has that one (2026-12-23).
        ctx.note('Maximize was not tried')
    elif 'windowMaximize' in shown:
        was = _state(ctx, rid)['size']
        maximize = lambda: ctx.click('windowMaximize', window='review')
        _each(ctx, maximize,
              lambda: ctx.wait(lambda: all(now > before for now, before in zip(_state(ctx, rid)['size'], was)), 'Maximize fills the screen'))
        _frame(ctx, 'maximized', None)
        _each(ctx, maximize, lambda: ctx.wait(lambda: _state(ctx, rid)['size'] == was, 'Maximize brings the old size back'))
    ctx.note('window buttons on this desktop: ' + ', '.join(sorted(shown)))
    _each(ctx, lambda: ctx.click('windowClose', window='review'),
          lambda: ctx.wait(lambda: _state(ctx, rid)['discardConfirmation']['open'], 'window close asks before discard'))
    _frame(ctx, 'after', '41-review-discard-confirm', _question(ctx))
    ctx.focus(_question(ctx))
    ctx.keys('Esc')
    ctx.expect(ctx.call('operation.inspect', {'id': rid})['state'] != 'cancelled' and _inspect(ctx, rid)['state'] == 'reviewing',
               'Escape keeps the recording')
    ctx.wait(lambda: not _state(ctx, rid)['discardConfirmation']['open'], 'the question goes')
    if 'windowMinimize' in shown and 'hyprland' in ctx.desktop:
        ctx.note('Hyprland has no minimized windows, so Minimize was not tried')
    elif 'windowMinimize' in shown:
        # Last: GNOME doesn't let a program bring back a minimized window of its own.
        ctx.expect(not _minimized(ctx), 'the window is on the screen')
        box = ctx.geometry('review')
        _each(ctx, lambda: ctx.click('windowMinimize', window='review'), lambda: ctx.wait(lambda: _minimized(ctx), 'Minimize takes it away'))
        ctx.expect(_inspect(ctx, rid)['state'] == 'reviewing', 'the recording is still in review')
        ctx.frame('minimized')
        if 'gnome' not in ctx.desktop:
            said = ctx.call('recording.raise', {'id': rid})
            back = lambda **options: ctx.wait(lambda: _on_screen_again(ctx), 'it can be brought back', **options)
            try:
                back(**({'timeout': 5} if ctx.desktop.startswith('debian-kde') else {}))
            except RecipeFailed:
                if not ctx.desktop.startswith('debian-kde'):
                    raise
                # Seen on Plasma 6.3 (2026-12-23), and not on Kubuntu's newer one. A person clicks on it in the bar.
                ctx.note('the desktop kept the window minimized when put.gd asked for it; put.gd said ' + json.dumps(said)[:300])
                ctx._guard(window='review', geometry=box, raise_window=True)
                back()
    _tell(ctx)


@recipe('review.advice', 'confirm.review-error-advice', needs=('recording-export-failure',), timeout=MULTI_EXPORT_BUDGET, red=_in_turn)
def advice(ctx):
    """Details opens the window "Export failed", with Try again, and "Recording error", without it."""
    each = _proving(ctx, 'confirm.review-error-advice')
    details_open = _proving(ctx, 'review.advice')
    shows = lambda words, test: _proof(ctx, 'confirm.review-error-advice', words, test)
    failure = ctx.fixture('recording-export-failure')
    rid, path = _open(ctx, 'recording-export-failure'), failure['retry_path']
    open_now = lambda: _state(ctx, rid)['adviceDialog']['open']

    def details(title):
        """Press Details, and read the window that opens."""
        name = 'advice' + title.replace(' ', '')
        ctx.profile.setdefault('windows', {})[name] = {'title': '^' + title, 'accessible': {'name': title, 'role': 'dialog', 'application': 'putgd*'}}
        details_open(lambda: _press_named(ctx, 'reviewErrorDetails', 'Details*'), open_now, 'Details opens the window ' + title)
        ctx.focus(name)
        texts = [n['name'] or n.get('text') for n in ctx.accessible({'pid': ctx.geometry('review')['pid'], 'window': title + '*', 'visible': True, 'showing': True})]
        ctx.note('the window %s: %s' % (title, json.dumps(texts)))
        return name, texts
    ctx.expect(_inspect(ctx, rid)['lastExport']['status'] == 'failed', 'the export really failed')
    window, texts = details('Export failed')
    ctx.expect('Try again' in texts and 'Close' in texts, 'it offers Try again and Close')
    ctx.frame('export-failed')
    each(lambda: ctx.keys('Esc'), lambda: not open_now(), 'Esc closes it')
    details('Export failed')
    each(lambda: ctx.click('text:Close', window=window), lambda: not open_now(), 'Close closes it')
    ctx.expect(_inspect(ctx, rid)['state'] == 'reviewing', 'the recording is still in review')
    details('Export failed')
    asked = _inspect(ctx, rid)
    _each(ctx, lambda: ctx.click('text:Try again', window=window),
          lambda: shows('Try again exports the clip to where that failed', lambda: _saved(ctx, rid, path, asked, retry=True)))
    ctx.expect(not open_now(), 'Try again closes the window')
    # Any other error, here a folder that is gone, has no Try again.
    folder = failure['output_dir'] + '/gone'
    ctx.expect(not ctx.shell('mkdir ' + shlex.quote(folder))['returncode'], 'a folder is made')
    ctx.call('recording.saveCopy', {'id': rid, 'path': folder + '/copy.mp4', 'overwrite': False})
    _saved(ctx, rid, folder + '/copy.mp4', asked)
    ctx.expect(not ctx.shell('mv %s %s' % (shlex.quote(folder), shlex.quote(folder + '-moved')))['returncode'], 'the folder is moved away')
    ctx.wait(lambda: 'showInFolder' in _saved_copy_actions(_state(ctx, rid)), 'the copy can be shown in its folder')
    ctx.click('text:Show in folder', window='review')
    ctx.wait(lambda: _state(ctx, rid)['errorDetails']['visible'], 'that fails, and the window says so')
    window, texts = details('Recording error')
    ctx.expect('Close' in texts and 'Try again' not in texts, 'there is nothing to try again')
    ctx.frame('recording-error')
    each(lambda: ctx.click('text:Close', window=window), lambda: not open_now(), 'Close closes it')
    _new(ctx, rid)
    _frame(ctx, 'after')
    _tell(ctx)


def _roomy(ctx):
    """Red: the size limit is far above what this recording reaches, and it ends by a stop as any other."""
    ctx._file_limit = 4 * 1024**3


@recipe('review.notice', needs=('events.recording-source',), timeout=240, red=_roomy)
def stop_notice(ctx):
    """A recording that reached the size limit says so in review."""
    ctx.break_here()
    rid = _open(ctx, 'recording-budget-stop')
    info = _inspect(ctx, rid)
    notice = _state(ctx, rid)['notice'] or ''
    ctx.note('the notice says: ' + notice)
    ctx.expect('Largest file' in notice, 'the notice names the setting that holds the limit')
    ctx.expect(info['stopReason'] == 'budget' and info.get('stopDetails'), 'the size limit ended the recording')
    pid, labels, others = ctx.geometry('review')['pid'], [], []

    def shown():
        nodes = ctx.accessible({'pid': pid, 'visible': True, 'showing': True})
        # Mint's Qt gives no object names: there the notice is what is called so.
        named = any(n['objectName'] for n in nodes)
        labels[:] = [n for n in nodes if (n['objectName'] == 'notice' if named else n['name'] == 'Why the recording stopped')]
        others[:] = sorted({n['objectName'] or n['name'] for n in nodes} - {''})
        return len(labels) == 1 and labels[0]['rect'][2] > 100
    try:
        ctx.wait(shown, 'the notice is on screen in the window')
    finally:
        ctx.note('the notice for a screen reader: ' + json.dumps([[n['name'], n.get('text')] for n in labels]) + ('' if labels else '; it finds these: ' + ' '.join(others)))
    _frame(ctx, 'after')


def _a_second_in(ctx, rid, right, zero, before):
    """RIGHT is the number recorded a second in, ZERO the recording's first, BEFORE the one that was on screen with the error."""
    since = _numbers_until(ctx, rid, 1_000_000)
    ctx.expect(abs(right - zero - since) <= 6 and before != right, 'the picture is the one recorded a second in: %d after %d, where the recording has %d, and %d before' % (right, zero, zero + since, before))


@recipe('review.preview-error', needs=('recording-preview-error',), timeout=CAPTURE_BUDGET, red=_in_turn)
def preview_error(ctx):
    """A picture that can't be read is named with an earlier one on screen, and Retry preview brings the right one."""
    rid = _open(ctx, 'recording-preview-error')
    here = {'pid': ctx.geometry('review')['pid'], 'visible': True, 'showing': True}

    def banner():
        nodes = ctx.accessible(here)
        # Mint's Qt gives no object names: there it is what says what couldn't be done.
        ids = any(n['objectName'] for n in nodes)
        return [n for n in nodes if (n['objectName'] == 'previewError' if ids else n['name'].startswith("Couldn't"))]
    named = lambda: ctx.wait(lambda: any("Couldn't" in n['name'] for n in banner()), 'the review window says that the picture could not be read')
    named()
    number = _counter(ctx, rid, 'an-earlier-picture', dimmed=True)
    _frame(ctx, 'error', '40-review-preview-error')

    def read_again():
        try:
            ctx.wait(lambda: not _state(ctx, rid)['preview']['error'], 'Retry preview reads the picture')
        except RecipeFailed as error:
            if getattr(error, 'expected', False):     # the picture was asked for and didn't come: put.gd's own, known failure
                error.issue = RETRY_PREVIEW
            raise
    _each(ctx, lambda: _press_named(ctx, 'retryPreview', 'Retry preview'), read_again)
    ctx.wait(lambda: not banner(), 'the message goes')
    _without(ctx, named, 'an unreadable picture')
    _shown(ctx, rid, _state(ctx, rid)['playheadUs'])
    right = _counter(ctx, rid, 'the-right-picture')
    _seek(ctx, rid, 0)
    _shown(ctx, rid, 0)
    zero = _counter(ctx, rid, 'first-picture')
    _a_second_in(ctx, rid, right, zero, number)
    _frame(ctx, 'after')
    _tell(ctx)
