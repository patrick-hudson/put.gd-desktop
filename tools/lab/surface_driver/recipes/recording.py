"""Screen recording from start to finished file, driven the way scripts and agents drive it: record a moving
numbered pattern, pause, trim, cut, cover, export and upload, and read every frame of the result back.

clips.py is the grader. A recipe says what it asked for; what put.gd reports about its own edit is never the measure.
"""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures.recordings import grade, keep_source, take
from tools.lab.surface_driver.fixtures.uploads import track

EXPORT_BUDGET = 480


def _inspect(ctx, rid):
    return ctx.call('recording.inspect', {'id': rid})


def judge(ctx, path, source, *, trim, cuts, masks, fmt, codec, size, sound=False):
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


def received(ctx, operation, check):
    """The upload ended well; CHECK the file its link serves, which is also the one History kept."""
    ended = ctx.wait(lambda: (s if (s := ctx.call('operation.inspect', {'id': operation}))['state'] in ('completed', 'failed', 'cancelled') else None),
                     'the upload ends', timeout=180)
    ctx.expect(ended['state'] == 'completed', 'the upload completes')
    row = next(r for r in ctx.call('history.list', {'limit': 20})['records'] if r.get('operationId') == operation)
    scope = ctx._fixture_manager.scope
    fetched = scope.root + '/received.mp4'
    scope.python('import urllib.request\nfrom pathlib import Path\nPath(' + repr(fetched)
                 + ').write_bytes(urllib.request.urlopen(' + repr(row['receipt']['directUrl']) + ',timeout=20).read())')
    check(fetched)
    kept = ctx.call('history.detail', {'id': row['id']})['local']['path']
    ctx.expect(not ctx.shell('cmp -- ' + shlex.quote(fetched) + ' ' + shlex.quote(kept))['returncode'], 'the server holds the bytes History kept')


# What a red run breaks: the edit or the file itself, after the recipe has said what it wants.

def edit_now(ctx, *commands):
    rid = ctx.call('recording.capabilities')['active']
    edit = _inspect(ctx, rid)['edit']
    ctx.call('recording.edit', {'id': rid, 'revision': edit['revision'], 'commands': [c(edit) if callable(c) else c for c in commands]})


def uncut(ctx):
    """Red: the cut the recipe made is not in the edit put.gd exports."""
    edit_now(ctx, lambda edit: {'op': 'removeCut', 'cutId': edit['cuts'][0]['id']})


def still(ctx):
    """Red: the picture on screen stops moving."""
    ctx.fixture('counter-desktop').command('freeze')


def replaced_frames(ctx):
    """Red: half a second of the finished file shows one held picture."""
    path = ctx._saved_copy
    reply = ctx.shell('nice $(command -v ffmpeg-full || command -v ffmpeg) -nostdin -v error -i ' + shlex.quote(path) + ' -i ' + shlex.quote(path)
                      + ' -filter_complex "[0:v][1:v]freezeframes=first=40:last=54:replace=40[v]" -map "[v]" -b:v 6M '
                      + shlex.quote(path + '.changed.mp4') + ' && mv ' + shlex.quote(path + '.changed.mp4') + ' ' + shlex.quote(path), timeout=60)
    if reply['returncode']:
        raise RuntimeError('FFmpeg could not replace the frames')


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
    return judge(ctx, path, source, trim=TRIM, cuts=[CUT], masks=[COVER], fmt=fmt, codec=codec, size=size or info['canvas'], sound=sound)


def _copy(ctx, ask, rid, path):
    ask('recording.saveCopy', {'id': rid, 'path': path})
    done = ctx.wait(lambda: (s['lastExport'] if (s := _inspect(ctx, rid))['state'] == 'reviewing' and s.get('lastExport') else None),
                    'the export ends', timeout=120)
    ctx.expect(done['status'] == 'saved' and done['path'] == path, 'the copy is saved where it was asked for')
    return path


@recipe('cli.recording', needs=('counter-desktop', 'private-sound'), timeout=EXPORT_BUDGET,
        checks=('recording.review-export',), red=uncut)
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


@recipe('mcp.recording', needs=('counter-desktop', 'mcp'), timeout=EXPORT_BUDGET, red=still)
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


@recipe('mcp.recording-review', needs=('counter-desktop', 'loopback-s3', 'mcp'), timeout=EXPORT_BUDGET, red=replaced_frames)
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
    received(ctx, operation, lambda path: _graded(ctx, path, source, info))
