"""Recording review recipes. Fixtures are fresh, synthetic and private per recipe.

``recording`` supplies id, output_dir and source: a graded recording of the numbered
pattern, and put.gd's own working clip as it was before any edit (clips.py).
``destination`` supplies id and label and configures local saving or an isolated
remote destination before recording.prepare snapshots configuration. No secrets
or publication URLs are written into notes. Error fixtures are opt-in needs.
"""
from __future__ import annotations

import json
import shlex
import time
from pathlib import PurePosixPath

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures.recordings import break_working, grade, keep_source, take
from tools.lab.surface_driver.fixtures.uploads import track
from tools.lab.surface_driver.recipes.dialogs import choose_review_copy
from tools.lab.surface_driver.recipes.selectors import pick_from_list

REFERENCE = '30-review'
# Each native fixture waits for two captures, then the recipe exercises the
# window and may decode several exports. Keep those phases inside one deadline.
CAPTURE_BUDGET = 240
EXPORT_BUDGET = 480
MULTI_EXPORT_BUDGET = 720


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
    ctx.click('format', window='review')
    pick_from_list(ctx, ctx.geometry('review')['pid'], FORMAT_NAMES[fmt, codec])
    choice = {'format': fmt, 'codec': codec}
    ctx.wait(lambda: _state(ctx, rid)['format'] == choice, 'the window accepts the menu selection')

    def accepted():
        config = _inspect(ctx, rid)['config']
        return config['format'] == fmt and config.get('codec', '') == codec

    ctx.wait(accepted, 'resident accepts format choice')


def _judge(ctx, path, source, *, trim, cuts, masks, fmt, codec, size, sound=False):
    """Decode a finished file and compare every frame with the recording it was made from. Times in microseconds."""
    problems, facts = grade(ctx, 'grade', json.dumps({
        'path': path, 'working': source, 'format': fmt, 'codec': codec, 'fps': 15 if fmt in ('gif', 'webp') else 30,
        'trim': [None if t is None else t / 1000 for t in trim], 'cuts': [[t / 1000 for t in cut] for cut in cuts], 'size': size,
        'masks': [{'rect': m['rect'], 'start': m['start'] / 1000, 'end': m['end'] / 1000} for m in masks],
        'sound': sound and fmt not in ('gif', 'webp')}))
    name = (fmt + ' ' + codec).strip()
    ctx.note(name + ': ' + json.dumps(facts, sort_keys=True))
    ctx.expect(not problems, 'the ' + name + ' file: ' + ('; '.join(problems) or 'every frame is right'))
    return facts


def _verify(ctx, path, info):
    """Grade an export against INFO, the edit the gestures left behind, read before the export began.

    Each recipe checks its own gestures against that edit. Only solid covers on the pattern's bright
    panel can be read back from the picture.
    """
    edit, config, scale = info['edit'], info['config'], info['canvas'][0] / 640
    masks = [dict(m, rect=[round(v / scale) for v in m['rect']]) for m in edit['masks'] if m['kind'] == 'solid']
    end = edit.get('trimEnd')
    _judge(ctx, path, ctx.fixture('recording')['source'], trim=[edit['trimStart'], end],
           cuts=[[c['start'], c['end']] for c in edit.get('cuts') or []], masks=masks,
           fmt=config['format'], codec=config.get('codec', ''), size=info['canvas'])


def _saved_copy_actions(state):
    """The saved-copy status's actions still offered in the status band."""
    return {a['drive'].get('action') for row in state['statusFacts'] for a in row['actions']
            } & {'copyPath', 'showInFolder', 'dismissSavedCopy'}


def _saved(ctx, rid, path, asked, retry=False):
    """The export ended at PATH, belongs to the current edit, and holds every frame ASKED describes."""
    # A retry targets the path the failed export already holds: only its new result counts.
    done = ('saved',) if retry else ('saved', 'failed')
    info = ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['state'] == 'reviewing'
                            and (s.get('lastExport') or {}).get('path') == path
                            and (s.get('lastExport') or {}).get('status') in done else None),
                    'export finishes at requested path', timeout=180)
    ctx.expect(info['lastExport'].get('revision') == info['edit']['revision'], 'copy export matches current edit revision')
    ctx.expect(info['lastExport']['status'] == 'saved', 'copy export succeeded')
    ctx._saved_copy = path
    ctx.break_here()
    _verify(ctx, path, asked)
    return info


def _export(ctx, rid, name='review-check'):
    asked = _inspect(ctx, rid)
    ctx.break_here()
    path = str(PurePosixPath(ctx.fixture('recording')['output_dir']) / (name + '.' + asked['config']['format']))
    ctx.call('recording.saveCopy', {'id': rid, 'path': path, 'overwrite': False})
    return _saved(ctx, rid, path, asked)


def _received(ctx, operation, check):
    """The upload ended well; CHECK the file its link serves, which is also the one History kept."""
    ended = ctx.wait(lambda: (s if (s := ctx.call('operation.inspect', {'id': operation}))['state'] in ('completed', 'failed', 'cancelled') else None),
                     'the upload ends', timeout=180)
    ctx.expect(ended['state'] == 'completed', 'the upload completes')
    row = next(r for r in ctx.call('history.list', {'limit': 20})['records'] if r.get('operationId') == operation)
    scope = ctx._fixture_manager.scope
    received = scope.root + '/received.mp4'
    scope.python('import urllib.request\nfrom pathlib import Path\nPath(' + repr(received)
                 + ').write_bytes(urllib.request.urlopen(' + repr(row['receipt']['directUrl']) + ',timeout=20).read())')
    check(received)
    kept = ctx.call('history.detail', {'id': row['id']})['local']['path']
    ctx.expect(not ctx.shell('cmp -- ' + shlex.quote(received) + ' ' + shlex.quote(kept))['returncode'], 'the server holds the bytes History kept')


def _playback_sample(ctx, rid):
    request = json.dumps({'id': rid, 'action': 'inspect'})
    result = ctx.shell(f"""python3 - <<'SD_PLAYBACK'
import json, os, subprocess, time
command = ['putgd-cli', '--socket', os.environ['XDG_RUNTIME_DIR'] + '/putgd/session.sock',
           '--params-stdin', 'recording.review']
before = time.monotonic_ns()
response = subprocess.run(command, input={request!r}, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, timeout=5, check=True)
after = time.monotonic_ns()
state = json.loads(response.stdout)['result']
print(json.dumps([state['playheadUs'], before, after] if state['playing'] else None))
SD_PLAYBACK
""", timeout=8)
    ctx.expect(result['returncode'] == 0, 'target timed a recording.review inspect call')
    return json.loads(result['stdout'])


def _playback_rate(first, last):
    # Each playhead was observed somewhere inside its target-side CLI interval.
    elapsed_us = last[0] - first[0]
    shortest_ns, longest_ns = last[1] - first[2], last[2] - first[1]
    return elapsed_us * 1000 / longest_ns, elapsed_us * 1000 / shortest_ns


# What a red run breaks: the edit or the file itself, after the recipe has said what it wants.

def _edit_now(ctx, *commands):
    rid = ctx.call('recording.capabilities')['active']
    edit = _inspect(ctx, rid)['edit']
    ctx.call('recording.edit', {'id': rid, 'revision': edit['revision'], 'commands': [c(edit) if callable(c) else c for c in commands]})


def _uncut(ctx):
    """Red: the cut the recipe made is not in the edit put.gd exports."""
    _edit_now(ctx, lambda edit: {'op': 'removeCut', 'cutId': edit['cuts'][0]['id']})


def _untrimmed(ctx):
    """Red: the export starts and ends where the recording does."""
    _edit_now(ctx, {'op': 'resetTrim'})


def _moved_cover(ctx):
    """Red: the solid cover sits beside what it must hide."""
    def moved(edit):
        mask = next(m for m in edit['masks'] if m['kind'] == 'solid')
        x, y, w, h = mask['rect']
        return {'op': 'updateMask', 'maskId': mask['id'], 'mask': dict(mask, rect=[x + w, y, w, h])}
    _edit_now(ctx, moved)


def _undone(ctx):
    """Red: the last edit is taken back."""
    _edit_now(ctx, {'op': 'undo'})


def _still(ctx):
    """Red: the picture on screen stops moving."""
    ctx.fixture('counter-desktop').command('freeze')


def _thrown_away(ctx):
    """Red: the recording is gone behind the question."""
    ctx.call('recording.cancel', {'id': ctx.call('recording.capabilities')['active']})


def _broken_again(ctx):
    """Red: the recording still can't be read when the preview is tried again."""
    break_working(ctx._fixture_manager.scope, ctx.call('recording.capabilities')['active'])


def _replaced_frames(ctx):
    """Red: half a second of the finished file shows one held picture."""
    path = ctx._saved_copy
    reply = ctx.shell('nice $(command -v ffmpeg-full || command -v ffmpeg) -nostdin -v error -i ' + shlex.quote(path) + ' -i ' + shlex.quote(path)
                      + ' -filter_complex "[0:v][1:v]freezeframes=first=40:last=54:replace=40[v]" -map "[v]" -b:v 6M '
                      + shlex.quote(path + '.changed.mp4') + ' && mv ' + shlex.quote(path + '.changed.mp4') + ' ' + shlex.quote(path), timeout=60)
    if reply['returncode']:
        raise RuntimeError('FFmpeg could not replace the frames')


@recipe('review.play', 'review.speed', needs=('recording',), timeout=CAPTURE_BUDGET,
        red=lambda ctx: _drive(ctx, ctx.fixture('recording').id, 'speed', speed=1))
def playback(ctx):
    rid = _open(ctx)
    ctx.expect(_state(ctx, rid)['speed'] == 1, 'playback starts at 1x')
    # The split button's last 26 logical pixels open its speed menu.
    ctx.click('play', window='review', offset=(51, 16))
    _menu_choice(ctx, 'reviewSpeedMenu', 'text:2×')
    ctx.wait(lambda: _state(ctx, rid)['speed'] == 2, 'the speed menu selected 2×')
    ctx.click_at(*_video(ctx, rid, .05, .95))   # below the note about a saved copy
    ctx.break_here()
    ctx.keys('Space')

    first = ctx.wait(lambda: _playback_sample(ctx, rid), 'playback begins')
    last = ctx.wait(lambda: point if (point := _playback_sample(ctx, rid)) and point[1] - first[2] >= 750_000_000 else None,
                    'a second playing sample spans at least 750 ms', timeout=3)
    lower, upper = _playback_rate(first, last)
    elapsed = (last[1] - first[2]) / 1_000_000_000
    ctx.note(f'Native 2× playback measured {lower:.2f}–{upper:.2f}× over at least {elapsed:.3f} s on the target')
    ctx.expect(1.55 <= lower <= upper <= 2.45, 'target sample bounds show the playhead advancing at twice elapsed time')
    ctx.keys('Space')
    ctx.wait(lambda: not _state(ctx, rid)['playing'], 'Space pauses playback')
    ctx.expect(_inspect(ctx, rid)['state'] == 'reviewing', 'playback remains private')
    _frame(ctx, 'after')


@recipe('review.timeline', 'review.cut', 'review.undo-redo', 'review.edit-step', needs=('recording',), timeout=MULTI_EXPORT_BUDGET, red=_uncut)
def cut_flow(ctx):
    rid = _open(ctx)
    duration = _inspect(ctx, rid)['durationUs']
    # The real gesture: a drag on the filmstrip selects time, C cuts it.
    s, at = _strip(ctx, rid)
    before = _inspect(ctx, rid)['edit']
    ctx.drag(at(duration * .3), at(duration * .45))
    s = ctx.wait(lambda: (v if (v := _state(ctx, rid))['selection'] else None), 'a filmstrip drag selects time')
    ctx.expect(s['selection']['end'] > s['selection']['start'] and s['panel']['mode'] == 'selection' and s['tools']['cut'],
               'the selection enables Cut and the panel offers it')
    _frame(ctx, 'selected', None)
    ctx.keys('C')
    info = _changed(ctx, rid, before['revision'])
    cut = info['edit']['cuts'][-1]
    s = _state(ctx, rid)
    ctx.expect(len(info['edit']['cuts']) == 1, 'C cut the selection')
    ctx.expect(s['outputDurationUs'] < duration and s['selection'] is None, 'the cut shortens the output and clears the selection')
    # Select the cut as a click does, then Restore it; Undo and Redo step the history.
    state = _drive(ctx, rid, 'selectCut', cutId=cut['id'])
    ctx.expect(state['selectedEdit'] == {'kind': 'cut', 'id': cut['id']} and state['panel']['mode'] == 'cut', 'a selected cut shows Restore and Play across')
    _drive(ctx, rid, 'adjustCut', cutId=cut['id'], start=cut['start'], end=min(duration - 1, cut['end'] + 200_000))
    info = _changed(ctx, rid, info['edit']['revision'])
    ctx.expect(info['edit']['cuts'][-1]['end'] > cut['end'], 'adjustCut moves the cut edge')
    _drive(ctx, rid, 'restoreCut', cutId=cut['id'])
    info = _changed(ctx, rid, info['edit']['revision'])
    ctx.expect(not info['edit']['cuts'], 'Restore removes the cut')
    ctx.expect(_state(ctx, rid)['undo']['canUndo'], 'the history can step back')
    _drive(ctx, rid, 'undo')
    info = _changed(ctx, rid, info['edit']['revision'])
    ctx.expect(len(info['edit']['cuts']) == 1, 'Undo brings the cut back')
    _drive(ctx, rid, 'redo')
    info = _changed(ctx, rid, info['edit']['revision'])
    ctx.expect(not info['edit']['cuts'], 'Redo restores it again')
    # Edits in source order: Alt+Right / Alt+Left.
    _drive(ctx, rid, 'undo')
    info = _changed(ctx, rid, info['edit']['revision'])
    _drive(ctx, rid, 'clearSelection')
    ctx.expect(_drive(ctx, rid, 'nextEdit')['selectedEdit']['kind'] == 'cut', 'nextEdit selects the first edit')
    ctx.expect(_state(ctx, rid)['edits'], 'inspect lists the Edits rows')
    # Export the edited clip and decode it through the cut, in every offered format that
    # matters here: the default, then H.265 and VP9 where the host has them.
    info = _inspect(ctx, rid)
    ctx.expect(len(info['edit']['cuts']) == 1 and info['retainedUs'] < duration, 'the edit to export has its cut')
    _export(ctx, rid, 'cut-flow')
    caps = ctx.call('recording.capabilities')
    for fmt, codec in (('mp4', 'h265'), ('webm', 'vp9')):
        if codec not in (caps['codecs'].get(fmt) or []):
            ctx.note(f'{fmt}/{codec} is not offered here; its cut export was not run')
            continue
        _choose_format(ctx, rid, fmt, codec)
        _export(ctx, rid, f'cut-flow-{fmt}-{codec}')
    _frame(ctx, 'after', None)


@recipe('review.trim-in', 'review.trim-out', 'review.trim-reset', 'review.key-timeline', 'review.frame-step', needs=('recording',), timeout=EXPORT_BUDGET, red=_untrimmed)
def trim(ctx):
    rid = _open(ctx)
    duration = _inspect(ctx, rid)['durationUs']
    before = _inspect(ctx, rid)['edit']
    _drive(ctx, rid, 'setTrim', start=int(duration * .1), end=int(duration * .9))
    info = _changed(ctx, rid, before['revision'])
    ctx.expect(info['edit']['trimStart'] > 0 and info['edit']['trimEnd'] < duration, 'setTrim sets both brackets')
    _seek(ctx, rid, .25)
    ctx.keys('I')
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['trimStart'] > info['edit']['trimStart'], 'I trims the start at the playhead')
    target = _seek(ctx, rid, .75)['playheadUs']
    _shown(ctx, rid, target)
    ctx.keys('O')
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['trimEnd'] < info['edit']['trimEnd'], 'O trims the end at the playhead')
    _export(ctx, rid)
    ctx.click_at(*_video(ctx, rid, .05, .95))   # below the note about a saved copy
    ctx.wait(lambda: _state(ctx, rid)['frameFocus'], 'the picture has keyboard focus for timeline shortcuts')
    _seek(ctx, rid, .5)
    ctx.keys('Home')
    start = ctx.wait(lambda: (s if abs((s := _state(ctx, rid))['playheadUs'] - s['trim']['start']) < 100_000 else None),
                     'Home jumps to the first kept frame')
    fps = _inspect(ctx, rid)['config']['fps']
    ctx.keys('Right')
    stepped = _nominal_frame_time(start['playheadUs'], fps, step=1)
    ctx.wait(lambda: abs(_state(ctx, rid)['playheadUs'] - stepped) <= 1000, 'Right steps one frame')
    stepped = _state(ctx, rid)['playheadUs']
    at = max(0, stepped - 1_000_000)
    ctx.keys('Shift+Left')
    ctx.wait(lambda: _state(ctx, rid)['playheadUs'] == at, 'Shift+Left steps one second')
    after = _drive(ctx, rid, 'frameStep', delta=1)['playhead']['sourceUs']
    ctx.expect(after == _nominal_frame_time(at, fps, step=1), 'frameStep moves one frame')
    ctx.expect(_drive(ctx, rid, 'frameStep', delta=-1)['playhead']['sourceUs'] == _nominal_frame_time(at, fps),
               'frameStep -1 returns to the original frame on the FPS grid')
    ctx.keys('End')
    ctx.wait(lambda: abs((s := _state(ctx, rid))['playheadUs'] - s['trim']['end']) < 100_000,
             'End jumps to the last kept frame')
    _drive(ctx, rid, 'selectEdit', kind='trim')
    _drive(ctx, rid, 'resetTrim')
    ctx.wait(lambda: (s := _inspect(ctx, rid))['edit']['trimStart'] == 0 and s['edit']['trimEnd'] is None, 'Reset restores the whole clip')
    _frame(ctx, 'after')


@recipe('review.annotate', needs=('recording',), timeout=CAPTURE_BUDGET, red=_undone)
def annotate(ctx):
    rid = _open(ctx)
    _select_time(ctx, rid, .25, .75)
    _drive(ctx, rid, 'armAnnotation', kind='arrow')
    _drive(ctx, rid, 'placeAnnotation', annotation={'points': [[28, 38], [120, 90]]})
    state = _state(ctx, rid)
    ctx.expect(state['armed'] == 'arrow' and state['selectedMaskId'], 'placing selects the arrow and stays armed')
    _drive(ctx, rid, 'updateAnnotation', annotation={'size': 8, 'color': '#3b82f6'})
    ctx.break_here()
    mark = _inspect(ctx, rid)['edit']['masks'][-1]
    ctx.expect(mark['size'] == 8 and mark['color'] == '#3b82f6', 'annotation style reaches the edit')
    _frame(ctx, 'arrow', None)
    ctx.keys('Esc')
    ctx.wait(lambda: _state(ctx, rid)['armed'] is None, 'Escape disarms the drawing tool')


@recipe('review.add-mask', 'review.frame', 'review.mask-disarm', 'review.placement-cancel',
        'review.masks', 'review.mask-in-out', 'review.mask-delete', 'review.key-frame-nudge', needs=('recording',), timeout=EXPORT_BUDGET, red=_moved_cover)
def masks(ctx):
    rid = _open(ctx)
    # Arm, then cancel: the Select tool, the banner's Cancel and Esc all leave no edit.
    _arm(ctx, rid)
    _frame(ctx, 'placing', None)
    ctx.keys('Esc')
    ctx.expect(_state(ctx, rid)['armed'] is None, 'Escape cancels placing')
    _arm(ctx, rid, 'blur')
    ctx.expect(_state(ctx, rid)['warning'], 'arming Blur shows the reversible-blur warning')
    _drive(ctx, rid, 'cancelPlacement')
    ctx.expect(_state(ctx, rid)['placement'] is None, 'cancelPlacement leaves the placement')
    # Drawing the box with the pointer places the cover: one edit.
    mask = _add(ctx, rid)
    state = _state(ctx, rid)
    ctx.expect(state['selectedEdit'] == {'kind': 'cover', 'id': mask['id']} and state['panel']['mode'] == 'cover', 'the new cover is selected')
    _select_mask(ctx, rid, mask)
    ctx.keys('Right', 'Ctrl+Right', 'Shift+Down')
    def nudged():
        info = _inspect(ctx, rid)
        rect = info['edit']['masks'][0]['rect']
        return info if rect[0] == mask['rect'][0] + 11 and rect[3] == mask['rect'][3] + 1 else None
    info = ctx.wait(nudged, 'all three frame key edits reach the resident')
    # The agent's box: placeMask draws while armed, moves the selected cover otherwise.
    _arm(ctx, rid, 'blur')
    canvas = info['canvas']
    _drive(ctx, rid, 'placeMask', rect=[canvas[0] // 2, canvas[1] // 2, canvas[0] // 4, canvas[1] // 4])
    info = _changed(ctx, rid, info['edit']['revision'])
    ctx.expect(len(info['edit']['masks']) == 2 and info['edit']['masks'][-1]['kind'] == 'blur', 'placeMask while armed draws the box')
    # The covers' times: Shows from / Until and Set to playhead.
    _select_mask(ctx, rid, info['edit']['masks'][0])
    first = _drive(ctx, rid, 'seekCoverStart')['playhead']['sourceUs']
    last = _drive(ctx, rid, 'seekCoverEnd')['playhead']['sourceUs']
    ctx.expect(last > first, 'Shows from and Until seek to the first and last covered frame')
    _seek(ctx, rid, .2)
    ctx.keys('Shift+I')
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['masks'][0]['start'] > 0, 'Shift+I sets the cover start')
    target = _seek(ctx, rid, .8)['playheadUs']
    _shown(ctx, rid, target)
    _drive(ctx, rid, 'setCoverEdgeToPlayhead', edge='end')
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['masks'][0]['end'] < _inspect(ctx, rid)['durationUs'], 'Set to playhead sets the cover end')
    info = _inspect(ctx, rid)
    start = int(info['durationUs'] * .3)
    snapped = _nominal_frame_time(start, info['config']['fps'])
    _drive(ctx, rid, 'setCoverEdge', edge='start', time=start)
    updated = _changed(ctx, rid, info['edit']['revision'])
    ctx.expect(updated['edit']['masks'][0]['start'] == snapped, 'setCoverEdge snaps the selected cover start to the frame grid')
    ctx.note(f'setCoverEdge start: requested {start} us, stored {snapped} us')
    _export(ctx, rid)
    # Export temporarily disables the review. Re-focus the picture by clicking
    # inside the solid cover at a time when it is drawn, then use the native key.
    solid = updated['edit']['masks'][0]
    middle = (solid['start'] + solid['end']) // 2
    _shown(ctx, rid, _drive(ctx, rid, 'seek', time=middle)['playheadUs'])
    x, y, w, h = solid['rect']
    ctx.click_at(*_video(ctx, rid, (x + w / 2) / canvas[0], (y + h / 2) / canvas[1]))
    ctx.wait(lambda: (s := _state(ctx, rid))['frameFocus'] and (s['selectedEdit'] or {}).get('id') == solid['id'],
             'the solid cover is selected in the focused picture')
    count = len(updated['edit']['masks'])
    ctx.keys('Delete')
    ctx.wait(lambda: len(_inspect(ctx, rid)['edit']['masks']) == count - 1, 'Delete removes the selected cover')
    _add(ctx, rid, centered=True)
    # The tool stays on for the next cover, where a click is an unfinished drag: put it away first.
    ctx.keys('Esc')
    ctx.wait(lambda: _state(ctx, rid)['armed'] is None, 'Escape puts the tool away')
    ctx.click_at(*_video(ctx, rid, .05, .95))
    ctx.wait(lambda: _state(ctx, rid)['selectedEdit'] is None, 'an empty frame click clears the selection')
    _frame(ctx, 'after')


@recipe('review.mask-options', 'review.picture-zoom', needs=('recording',), timeout=CAPTURE_BUDGET, red=_undone)
def edits_panel(ctx):
    rid = _open(ctx)
    mask = _add(ctx, rid, 'blur')
    ctx.expect(_state(ctx, rid)['warning'], 'a selected blur shows the warning')
    _drive(ctx, rid, 'coverKind', kind='solid')
    ctx.wait(lambda: _inspect(ctx, rid)['edit']['masks'][0]['kind'] == 'solid', 'the panel\'s Redact converts the blur')
    ctx.break_here()
    ctx.expect(_inspect(ctx, rid)['edit']['masks'][0]['kind'] == 'solid', 'the cover stays converted')
    ctx.expect(_state(ctx, rid)['selectedEdit']['id'] == mask['id'], 'the conversion keeps the cover selected')
    # Picture zoom: Fit and 100 %, pan at 100 %.
    ctx.expect(_drive(ctx, rid, 'viewerZoom', mode='actual')['viewer']['zoom'] == 'actual', 'viewerZoom actual shows 100 %')
    _drive(ctx, rid, 'viewerPan', dx=40, dy=0)
    ctx.expect(_drive(ctx, rid, 'viewerZoom', mode='fit')['viewer']['zoom'] == 'fit', 'viewerZoom fit restores Fit')
    # Edits rail starts collapsed at every window size and opens/closes on demand.
    wide = _state(ctx, rid)['size']
    narrow = [1100, 700]
    _drive(ctx, rid, 'resize', width=narrow[0], height=narrow[1])
    ctx.wait(lambda: (s := _state(ctx, rid))['size'] == narrow and s['folded'],
             'resize changes the window dimensions with Edits rail collapsible')
    ctx.note('resize: 1100 × 700, Edits rail collapsed')
    opened = _drive(ctx, rid, 'panel', open=True)
    ctx.expect(opened['panel']['overlayOpen'], 'the Edits toggle opens the Edits rail')
    _frame(ctx, 'overlay', None)
    ctx.expect(not _drive(ctx, rid, 'panel', open=False)['panel']['overlayOpen'], 'the Edits rail closes')
    _drive(ctx, rid, 'resize', width=wide[0], height=wide[1])
    ctx.wait(lambda: _state(ctx, rid)['size'] == wide, 'resize restores the wide window')


@recipe('review.wheel-lanes', 'review.timeline-zoom', needs=('recording',), timeout=CAPTURE_BUDGET, red=_undone)
def wheel_lanes(ctx):
    rid = _open(ctx)
    # Five overlapping covers over the first part of the recording: the "+n"
    # chip closes only the lower lane's right end (T17), so two lanes show.
    for _ in range(5):
        _select_time(ctx, rid, .1, .4)
        _add(ctx, rid, centered=True)
    ctx.break_here()
    s = _state(ctx, rid)
    ctx.expect(s['timeline']['lanes'] == 2 and s['timeline']['hiddenCovers'] == 3, 'overlapping covers use two lanes and a +3 chip')
    level = s['timeline']['zoomLevels'][-1]   # a longer recording offers more of them
    ctx.expect(level > 1 and _drive(ctx, rid, 'timelineZoom', level=level)['timeline']['zoom'] == level, 'timelineZoom zooms the strip')
    visible = _state(ctx, rid)['timeline']['visible']
    ctx.expect(visible['end'] - visible['start'] < _inspect(ctx, rid)['durationUs'], 'a zoomed strip shows part of the recording')
    ctx.expect(_drive(ctx, rid, 'timelineFit')['timeline']['zoom'] == 1, 'timelineFit shows the whole recording')
    ctx.expect(len(_inspect(ctx, rid)['edit']['masks']) == 5, 'zooming preserves the covers')
    _frame(ctx, 'after', None)


@recipe('review.format', needs=('recording',), timeout=MULTI_EXPORT_BUDGET, red=_uncut)
def formats(ctx):
    rid = _open(ctx)
    # Every format exports the same edited clip: a cut, so the decode checks the join.
    _cut(ctx, rid)
    caps = ctx.call('recording.capabilities')
    for fmt in caps['formats']:
        for codec in caps['codecs'].get(fmt) or ['']:
            _choose_format(ctx, rid, fmt, codec)
            ctx.expect(_inspect(ctx, rid)['config']['format'] == fmt, 'resident accepts format')
            _export(ctx, rid, 'format-' + fmt + '-' + codec)
    _frame(ctx, 'after')


@recipe('review.save-copy', needs=('recording-copy',), timeout=EXPORT_BUDGET, red=_replaced_frames)
def save_copy(ctx):
    rid = _open(ctx, 'recording-copy')
    info = _inspect(ctx, rid)
    fixture = ctx.fixture('recording-copy')
    path = str(PurePosixPath(fixture['output_dir']) / ('user-copy.' + info['config']['format']))
    choose_review_copy(ctx, rid, path, output_dir=fixture['output_dir'])
    info = _saved(ctx, rid, path, info)
    ctx.expect(info['lastExport']['path'] == path, 'chooser exports to chosen absolute path')
    ctx.wait(lambda: (s := _state(ctx, rid))['visible'] and (s.get('savedCopy') or {}).get('current'),
             'saved copy keeps private review open')
    _frame(ctx, 'saved', '49-review-saved-copy')
    _check_saved_actions(ctx, rid, path)
    ctx.wait(lambda: not _saved_copy_actions(_state(ctx, rid)), 'Dismiss hides saved-copy result')
    _frame(ctx, 'after')



def _check_saved_actions(ctx, rid, path):
    ctx.wait(lambda: {'copyPath', 'showInFolder', 'dismissSavedCopy'} <= _saved_copy_actions(_state(ctx, rid)),
             'the saved copy offers Copy path, Show in folder and Dismiss')
    ctx.expect(not ctx.clipboard_matches(path), 'the clipboard differs from the fresh output before Copy path')
    _drive(ctx, rid, 'copyPath')
    ctx.wait(lambda: ctx.clipboard_matches(path), 'Copy path changes the clipboard to the saved output path')
    _drive(ctx, rid, 'dismissSavedCopy')


@recipe('review.status-actions', needs=('recording-export-failure',), timeout=MULTI_EXPORT_BUDGET, red=_replaced_frames)
def status_actions(ctx):
    rid = _open(ctx, 'recording-export-failure')
    path = ctx.fixture('recording-export-failure')['retry_path']
    ctx.expect(_inspect(ctx, rid)['lastExport']['status'] == 'failed', 'fixture has a genuine failed export')
    _frame(ctx, 'export-failed', None)
    asked = _inspect(ctx, rid)
    _drive(ctx, rid, 'retryExport')
    _saved(ctx, rid, path, asked, retry=True)
    _check_saved_actions(ctx, rid, path)
    ctx.wait(lambda: not _saved_copy_actions(_state(ctx, rid)), 'Dismiss removes the retry result and its actions')
    _frame(ctx, 'after')
    ctx.review('Try again, Copy path and Dismiss are checked. Show in folder is offered but not opened, and nothing here is over a limit.')


@recipe('review.destination-menu', 'review.upload', needs=('counter-desktop', 'loopback-s3'), timeout=EXPORT_BUDGET, red=_uncut)
def upload(ctx):
    """Upload from the review window; the server must hold every frame of the edited recording."""
    service = ctx.fixture('loopback-s3')
    ctx._fixture_manager.scope.patch({'actions': {'record': {'destination': 'upload', 'profileId': service.profile_id}}})
    rid = _open(ctx)
    # The menu says where this recording goes; it was settled when the recording began.
    ctx.click('uploadDestinationMenu', window='review')
    said = 'Destination: ' + service.profile['label'] + '\n'
    ctx.wait(lambda: any(said in n.get('name', '') + n.get('text', '') for n in ctx.accessible({'owned': True, 'visible': True, 'showing': True})),
             'the destination menu names the server')
    ctx.frame('destination-menu')
    ctx.keys('Esc')
    _cut(ctx, rid)
    asked = _inspect(ctx, rid)
    ctx.break_here()
    ctx.click('upload', window='review')
    _received(ctx, rid, lambda path: _verify(ctx, path, asked))
    # Upload closes review; frame the terminal surface, retaining a catalog reference.
    ctx.view('ui.history')
    _frame(ctx, 'after', '01-history-list', 'history')


@recipe('confirm.review-discard', 'review.discard', needs=('recording',), timeout=CAPTURE_BUDGET,
        red=lambda ctx: _edit_now(ctx, {'op': 'setTrim', 'start': 1_000_000, 'end': None}))
def discard(ctx):
    rid = _open(ctx)
    before = _inspect(ctx, rid)['edit']
    ctx.click('discard', window='review')
    ctx.wait(lambda: _state(ctx, rid)['discardConfirmation']['open'], 'discard confirmation opens')
    _frame(ctx, 'confirmation', '41-review-discard-confirm', 'confirmAction')
    ctx.click('keepReviewing', window='confirmAction')
    ctx.wait(lambda: not _state(ctx, rid)['discardConfirmation']['open'], 'Keep reviewing returns to review')
    ctx.break_here()
    ctx.expect(_inspect(ctx, rid)['edit'] == before, 'Keep reviewing preserves edits')
    _frame(ctx, 'kept')
    ctx.click('discard', window='review')
    ctx.wait(lambda: _state(ctx, rid)['discardConfirmation']['open'], 'second discard confirmation opens')
    ctx.click('confirmDiscard', window='confirmAction')
    op = ctx.wait(lambda: (s if (s := ctx.call('operation.inspect', {'id': rid}))['state'] == 'cancelled' else None),
                  'discard ends operation as cancelled')
    ctx.expect(not op.get('items'), 'discard published nothing')
    ctx.view('ui.history')
    _frame(ctx, 'after', '01-history-list', 'history')


@recipe('review.window-close', needs=('recording',), timeout=CAPTURE_BUDGET, red=_thrown_away)
def window_close(ctx):
    rid = _open(ctx)
    ctx.click('windowMaximize', window='review')
    ctx.expect(_state(ctx, rid)['visible'], 'maximized review remains visible')
    ctx.click('windowMaximize', window='review')
    ctx.click('windowMinimize', window='review')
    ctx.call('recording.raise', {'id': rid})
    ctx.wait(lambda: _state(ctx, rid)['visible'], 'review restored after minimize')
    ctx.click('windowClose', window='review')
    ctx.wait(lambda: _state(ctx, rid)['discardConfirmation']['open'], 'window close asks before discard')
    _frame(ctx, 'after', '41-review-discard-confirm', 'confirmAction')
    ctx.focus('confirmAction')
    ctx.keys('Esc')
    ctx.break_here()
    ctx.expect(ctx.call('operation.inspect', {'id': rid})['state'] != 'cancelled' and _inspect(ctx, rid)['state'] == 'reviewing',
               'Escape keeps the recording')


@recipe('review.advice', needs=('recording-export-failure',), timeout=MULTI_EXPORT_BUDGET, red=_replaced_frames)
def advice(ctx):
    rid = _open(ctx, 'recording-export-failure')
    path = ctx.fixture('recording-export-failure')['retry_path']
    ctx.expect(_inspect(ctx, rid)['lastExport']['status'] == 'failed', 'fixture has a genuine failed export')
    ctx.expect(_state(ctx, rid)['errorDetails']['visible'], 'the failed export offers Details')
    details = _drive(ctx, rid, 'showAdvice')['adviceDialog']
    ctx.expect(details['open'] and details['text'], 'Details explains the failure in the live window')
    dialog = 'reviewErrorDetails'
    ctx.profile.setdefault('windows', {})[dialog] = {
        'title': '^Export failed$',
        'accessible': {'name': 'Export failed', 'role': 'dialog', 'application': 'putgd*'},
    }
    ctx.focus(dialog)
    ctx.frame('details')
    ctx.keys('Esc')
    ctx.wait(lambda: not _state(ctx, rid)['adviceDialog']['open'], 'Escape closes the details')
    ctx.expect(_inspect(ctx, rid)['state'] == 'reviewing', 'the details leave the recording in review')
    ctx.expect(_drive(ctx, rid, 'showAdvice')['adviceDialog']['open'], 'Details opens again')
    asked = _inspect(ctx, rid)
    ctx.click('text:Try again', window=dialog)
    ctx.wait(lambda: not _state(ctx, rid)['adviceDialog']['open'], 'Try again closes the details')
    _saved(ctx, rid, path, asked, retry=True)
    ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
    _frame(ctx, 'after')
    ctx.review('Checks the Export failed dialog. The Recording error dialog has the same window and needs a preview that fails.')


@recipe('review.notice', needs=('recording-budget-stop',), timeout=240)
def stop_notice(ctx):
    rid = _open(ctx, 'recording-budget-stop')
    info = _inspect(ctx, rid)
    if info.get('stopReason') != 'budget':
        ctx.blocked('Needs a genuine byte-budget stopped motion recording, not a synthetic notice')
    ctx.expect(bool(_state(ctx, rid)['notice']) and bool(info.get('stopDetails')), 'budget notice explains actual stop')
    ctx.click('play', window='review')
    ctx.keys('Space')
    _frame(ctx, 'after')


@recipe('review.preview-error', needs=('recording-preview-error',), timeout=CAPTURE_BUDGET, red=_broken_again)
def preview_error(ctx):
    rid = _open(ctx, 'recording-preview-error')
    if not _state(ctx, rid)['preview']['error']:
        ctx.blocked('Needs a reversible decoder failure fixture; do not corrupt a shared working clip')
    _frame(ctx, 'error', '40-review-preview-error')
    ctx.break_here()
    ctx.click('retryPreview', window='review')
    ctx.wait(lambda: not _state(ctx, rid)['preview']['error'], 'Retry preview recovers decoder')
    ctx.expect(_inspect(ctx, rid)['state'] == 'reviewing', 'preview recovery preserves private review')
    _frame(ctx, 'after')


def _reply(ctx, result):
    if 'returncode' in result:
        ctx.expect(result['returncode'] == 0, 'production CLI command succeeds')
        result = json.loads(result['stdout'])
    ctx.expect(not result.get('isError'), 'MCP tool succeeds')
    if 'content' in result:
        texts = [c['text'] for c in result['content'] if c.get('type') == 'text']
        ctx.expect(bool(texts), 'MCP JSON tool returns text or structured content')
        result = json.loads(texts[0])
    ctx.expect(result.get('ok', True), 'recording command succeeds')
    return result.get('result', result)


# What every full recording check asks for, in microseconds of clip time and 640 x 320 pattern pixels.
# Before the trim is footage nobody keeps, inside the cut is the marker tone, and the cover lies on
# the pattern's flat bright panel across the pause.
TRIM = (1_000_000, 7_000_000)
CUT = (2_000_000, 4_000_000)
COVER = {'kind': 'solid', 'rect': [80, 140, 150, 70], 'start': 5_000_000, 'end': 6_000_000}


def _cli(ctx):
    return lambda method, params=None: _reply(ctx, ctx.cli(method, json.dumps(params or {})))


def _record(ctx, ask, scene, *, sound=None, **options):
    """Record the numbered pattern with one pause, and check the recording before anything is edited."""
    prepared = ask('recording.prepare', {'target': {'kind': 'region', 'rect': scene.rect}, 'format': 'mp4', 'codec': 'h264',
                                         'fps': 30, 'adaptiveFps': False, 'audio': {'system': bool(sound)}, **options})
    rid = prepared['recordingId']
    track(ctx._fixture_manager.scope, 'recording.cancel', rid)
    ctx.wait(lambda: _inspect(ctx, rid)['state'] == 'ready', 'the recording is ready', timeout=20)
    return rid


def _witness(ctx, rid, pauses, sound=False):
    """The untouched recording, graded: it moves, runs in real time and leaves the pause out."""
    info = ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['state'] == 'reviewing' else None), 'the recording is in review', timeout=30)
    source = keep_source(ctx, rid)
    problems, facts = grade(ctx, 'source', json.dumps({'path': source, 'pauses': pauses, 'sound': sound}))
    ctx.note('recording: ' + json.dumps(facts, sort_keys=True))
    ctx.expect(not problems, '; '.join(problems) or 'the recording moves, in real time and without the pause')
    ctx.expect(abs(info['durationUs'] / 1e6 - facts['seconds']) < .1, 'put.gd names the length its recording has')
    return source, info


def _cover(info):
    """COVER in this recording's own pixels (a scaled display records more of them)."""
    scale = info['canvas'][0] / 640
    return dict(COVER, rect=[round(v * scale) for v in COVER['rect']])


def _edited(ctx, ask, rid, info):
    """Trim, cut and cover, each stepped back and forward once."""
    def signature(state):
        return [state['edit'].get(k) for k in ('trimStart', 'trimEnd', 'cuts', 'masks')]

    def change(command):
        nonlocal info
        info = ask('recording.edit', {'id': rid, 'revision': info['edit']['revision'], 'commands': [command]})
        return signature(info)

    for command in ({'op': 'setTrim', 'start': TRIM[0], 'end': TRIM[1]}, {'op': 'addCut', 'start': CUT[0], 'end': CUT[1]},
                    {'op': 'addMask', 'mask': _cover(info)}):
        before, after = signature(info), change(command)
        ctx.expect(after != before, command['op'] + ' changes the edit')
        ctx.expect(change({'op': 'undo'}) == before, 'Undo takes ' + command['op'] + ' back')
        ctx.expect(change({'op': 'redo'}) == after, 'Redo brings ' + command['op'] + ' back')
    return info


def _graded(ctx, path, source, info, *, fmt='mp4', codec='h264', sound=False, size=None):
    """Grade a file against what this recipe asked for, never against put.gd's account of the edit."""
    return _judge(ctx, path, source, trim=TRIM, cuts=[CUT], masks=[COVER], fmt=fmt, codec=codec, size=size or info['canvas'], sound=sound)


def _copy(ctx, ask, rid, path):
    ask('recording.saveCopy', {'id': rid, 'path': path})
    done = ctx.wait(lambda: (s['lastExport'] if (s := _inspect(ctx, rid))['state'] == 'reviewing' and s.get('lastExport') else None),
                    'the export ends', timeout=120)
    ctx.expect(done['status'] == 'saved' and done['path'] == path, 'the copy is saved where it was asked for')
    return path


@recipe('cli.recording', needs=('counter-desktop', 'private-sound'), timeout=EXPORT_BUDGET,
        checks=('recording.review-export',), red=_uncut)
def cli_recording(ctx):
    """Record with sound, pause, trim, cut, cover, and export every format put.gd offers, all by CLI."""
    ask, scene, sound = _cli(ctx), ctx.fixture('counter-desktop'), ctx.fixture('private-sound')
    caps = ask('recording.capabilities')
    ctx.expect(caps['audio']['system'], 'this desktop offers system audio')
    rid = _record(ctx, ask, scene, sound=True)
    for visible in (False, True):
        ask('recording.overlay', {'id': rid, 'visible': visible})
    ctx.frame('ready')
    taken = take(ctx, rid, dict(sound))
    ctx.expect(taken['stopped']['stopReason'] == 'user', 'Stop ends the recording')
    source, info = _witness(ctx, rid, taken['pauses'], sound=True)
    info = _edited(ctx, ask, rid, info)
    for at, kept in ((1_500_000, True), (3_000_000, False), (5_500_000, True)):
        shown = ask('recording.preview', {'id': rid, 'time': at, 'maxEdge': 320})
        ctx.expect(shown.get('png') and shown['retained'] is kept, 'the preview says what the export keeps')
    ctx.frame('edited')
    ctx.break_here()
    for fmt in caps['formats']:
        for codec in caps['codecs'].get(fmt) or ['']:
            ask('recording.review', {'id': rid, 'action': 'format', 'format': fmt, **({'codec': codec} if codec else {})})
            ctx.wait(lambda: (c := _inspect(ctx, rid)['config'])['format'] == fmt and c.get('codec', '') == codec, 'the format is taken')
            path = _copy(ctx, ask, rid, '%s/cli-%s.%s' % (scene.output_dir, codec or fmt, fmt))
            _graded(ctx, path, source, info, fmt=fmt, codec=codec, sound=True)


# The CLI's method names for the MCP tools that do the same thing.
def _mcp(ctx):
    def ask(method, params=None):
        p = dict(params or {})
        if method == 'recording.prepare':
            tool, p = 'prepare_recording', {'target': p['target'], 'format': p['format'], 'codec': p['codec'], 'fps': p['fps'],
                                            'adaptive_fps': p['adaptiveFps'], 'system_audio': p['audio']['system'],
                                            **({'max_edge': p['maxEdge']} if 'maxEdge' in p else {})}
        elif method in ('recording.start', 'recording.pause', 'recording.resume', 'recording.stop'):
            tool, p = 'control_recording', {'id': p['id'], 'command': method.split('.')[1]}
        else:
            tool = {'recording.capabilities': 'get_recording_capabilities', 'recording.inspect': 'get_recording',
                    'recording.edit': 'edit_recording', 'recording.saveCopy': 'save_recording_copy',
                    'recording.upload': 'upload_recording', 'recording.overlay': 'set_recording_overlay',
                    'recording.review': 'drive_recording_review'}[method]
        return _reply(ctx, ctx.mcp(tool, p))
    return ask


def _mcp_take(ctx, ask, rid):
    """One pause, each step its own MCP call; the pause is known to within the two calls around it."""
    def until(microseconds):
        ctx.wait(lambda: _inspect(ctx, rid)['durationUs'] >= microseconds, 'the recording reaches %.1f s' % (microseconds / 1e6), timeout=15)
    ask('recording.start', {'id': rid})
    until(5_000_000)
    asked = time.monotonic()
    ask('recording.pause', {'id': rid})
    paused = time.monotonic()
    at = _inspect(ctx, rid)['durationUs'] / 1000
    again = time.monotonic()
    ask('recording.resume', {'id': rid})
    resumed = time.monotonic()
    until(8_000_000)
    ctx.expect(ask('recording.stop', {'id': rid})['stopReason'] == 'user', 'Stop ends the recording')
    return [[at, at, (again - paused) * 1000, (resumed - asked) * 1000]]


@recipe('mcp.recording', needs=('counter-desktop', 'mcp'), timeout=EXPORT_BUDGET, red=_still)
def mcp_recording(ctx):
    """Record, pause, trim, cut, cover and export at half size, all by MCP."""
    ask, scene = _mcp(ctx), ctx.fixture('counter-desktop')
    ctx.expect(ask('recording.capabilities')['available'], 'this desktop can record')
    rid = _record(ctx, ask, scene, maxEdge=320)
    ctx.break_here()
    source, info = _witness(ctx, rid, _mcp_take(ctx, ask, rid))
    info = _edited(ctx, ask, rid, info)
    path = _copy(ctx, ask, rid, scene.output_dir + '/mcp.mp4')
    _graded(ctx, path, source, info, size=[320, 160])
    ctx.frame('after')


@recipe('mcp.recording-review', needs=('counter-desktop', 'loopback-s3', 'mcp'), timeout=EXPORT_BUDGET, red=_replaced_frames)
def mcp_recording_review(ctx):
    """Edit in the review window by MCP, save a copy, upload, and compare what the server received."""
    ask, scene, service = _mcp(ctx), ctx.fixture('counter-desktop'), ctx.fixture('loopback-s3')
    ctx._fixture_manager.scope.patch({'actions': {'record': {'destination': 'upload', 'profileId': service.profile_id}}})
    rid = _record(ctx, ask, scene)
    source, info = _witness(ctx, rid, _mcp_take(ctx, ask, rid))
    drive = lambda action, **fields: ask('recording.review', {'id': rid, 'action': action, **fields})
    drive('setTrim', start_us=TRIM[0], end_us=TRIM[1])
    drive('selectRange', start_us=CUT[0], end_us=CUT[1])
    drive('cut')
    drive('selectRange', start_us=COVER['start'], end_us=COVER['end'])
    drive('armRedact')
    drive('placeMask', rect=_cover(info)['rect'])
    info = ctx.wait(lambda: (s if len((s := _inspect(ctx, rid))['edit']['masks']) == 1 else None), 'the review window makes the edits')
    preview = ctx.mcp('preview_recording', {'id': rid, 'time_us': 5_500_000, 'max_edge': 320})
    ctx.expect(any(c.get('type') == 'image' and c.get('data') for c in preview.get('content', [])), 'the MCP preview is a picture')
    ctx.frame('edited')
    ctx._saved_copy = _copy(ctx, ask, rid, scene.output_dir + '/review.mp4')
    ctx.break_here()
    _graded(ctx, ctx._saved_copy, source, info)
    operation = ask('recording.upload', {'id': rid, 'revision': info['edit']['revision']})['operationId']
    _received(ctx, operation, lambda path: _graded(ctx, path, source, info))
