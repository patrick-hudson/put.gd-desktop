"""Screen recording from start to finished file, driven the way scripts and agents drive it: record a moving
numbered pattern, pause, trim, cut, cover, export and upload, and read every frame of the result back.

clips.py is the grader. A recipe says what it asked for; what put.gd reports about its own edit is never the measure.
"""
from __future__ import annotations

import base64
from contextlib import nullcontext
import io
import json
import shlex
import time

from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.clips import RATE, Picture
from tools.lab.surface_driver.fixtures.recordings import grade, grade_source, keep_source, pointer_beside, recording, shown as at_the_ends, take, while_shown, whole_again
from tools.lab.surface_driver.fixtures.uploads import track
from tools.lab.surface_driver.recipes import in_turn, tray
from tools.lab.surface_driver.recipes.selectors import (
    _broken, _each, _in_turn, _new, _proof, _requester_hidden, _runs, _stand_in, _stands, _tell, _without, bar_beside, recipe)

EXPORT_BUDGET = 480


def _inspect(ctx, rid):
    return ctx.call('recording.inspect', {'id': rid})


def judge(ctx, path, source, *, trim, cuts, masks, fmt, codec, size=None, sound=False, marks=False, numbers=None):
    """Decode a finished file and compare every frame with the recording it was made from. Times in microseconds.
    SIZE: the recording's own when left out.
    MARKS: the edit also draws or blurs something, so the rest of the picture is not compared.
    NUMBERS: what the first and the last picture show, as read from the screen."""
    problems, facts = grade(ctx, 'grade', json.dumps({
        'path': path, 'working': source, 'format': fmt, 'codec': codec, 'fps': 15 if fmt in ('gif', 'webp') else 30,
        'trim': [None if t is None else t / 1000 for t in trim], 'cuts': [[t / 1000 for t in cut] for cut in cuts], 'size': size,
        'masks': [{'rect': m['rect'], 'start': m['start'] / 1000, 'end': m['end'] / 1000} for m in masks],
        'marks': marks, 'numbers': numbers, 'sound': sound and fmt not in ('gif', 'webp')}))
    name = (fmt + ' ' + codec).strip()
    ctx.note(name + ': ' + json.dumps(facts, sort_keys=True))
    ctx.expect(not problems, 'the ' + name + ' file: ' + ('; '.join(problems) or 'every frame is right'))
    return facts


def still(ctx, path, time, look):
    """The picture that the clip at PATH shows at TIME, through FFmpeg's filter LOOK."""
    from PIL import Image
    reply = ctx.shell('$(command -v ffmpeg-full || command -v ffmpeg) -nostdin -v error -ss %.3f -i %s -frames:v 1 -vf %s -c:v png -f image2pipe - | base64 -w0'
                      % (time / 1_000_000, shlex.quote(path), look))
    ctx.expect(reply['returncode'] == 0 and reply['stdout'], 'a frame of the clip can be read')
    with Image.open(io.BytesIO(base64.b64decode(reply['stdout']))) as picture:
        return picture.convert('RGB')


def received(ctx, operation, check):
    """The upload ended well; CHECK the file its link serves, which is also the one History kept. Returns that link.
    The receipt says which file was compared: a person who reads it can't see the server."""
    last = [{}]

    def over():
        last[0] = ctx.call('operation.inspect', {'id': operation})
        return last[0] if last[0]['state'] in ('completed', 'partial', 'failed', 'cancelled') else None
    try:
        ended = ctx.wait(over, 'the upload ends', timeout=180)
    except RecipeFailed:
        ctx.note('no file from the server could be compared: the upload has not ended, the recording is ' + str(last[0].get('state')))
        raise
    why = [(i.get('error') or {}).get('code') for i in ended.get('items', [])]
    ctx.expect(ended['state'] == 'completed', 'the upload completes' + ('' if ended['state'] == 'completed' else '; it is %s: %s' % (ended['state'], why)))
    row = next(r for r in ctx.call('history.list', {'limit': 20})['records'] if r.get('operationId') == operation)
    scope = ctx._fixture_manager.scope
    fetched = scope.root + '/received.mp4'
    scope.python('import urllib.request\nfrom pathlib import Path\nPath(' + repr(fetched)
                 + ').write_bytes(urllib.request.urlopen(' + repr(row['receipt']['directUrl']) + ',timeout=20).read())')
    check(fetched)
    kept = ctx.call('history.detail', {'id': row['id']})['local']['path']
    ctx.expect(not ctx.shell('cmp -- ' + shlex.quote(fetched) + ' ' + shlex.quote(kept))['returncode'], 'the server holds the bytes History kept')
    ctx.note("the file from the server was compared with the recording, frame by frame, and with History's file, byte by byte: both are right")
    return row['receipt']['directUrl']


# What a red run breaks: the edit or the file itself, after the recipe has said what it wants.

def edit_now(ctx, *commands):
    rid = ctx.call('recording.capabilities')['active']
    edit = _inspect(ctx, rid)['edit']
    ctx.call('recording.edit', {'id': rid, 'revision': edit['revision'], 'commands': [c(edit) if callable(c) else c for c in commands]})


def uncut(ctx):
    """Red: the cut the recipe made is not in the edit put.gd exports."""
    edit_now(ctx, lambda edit: {'op': 'removeCut', 'cutId': edit['cuts'][0]['id']})


def undone(ctx):
    """Red: the last edit is taken back."""
    edit_now(ctx, {'op': 'undo'})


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


def _prepared(ctx, ask, target, sound=None, **options):
    whole_again(ctx)
    ctx.before_recording()      # Plasma knows the controls only as a window that wasn't there before
    rid = ask('recording.prepare', {'target': target, 'format': 'mp4', 'codec': 'h264', 'fps': 30, 'adaptiveFps': False,
                                    'audio': {'system': bool(sound)}, **options})['recordingId']
    track(ctx._fixture_manager.scope, 'recording.cancel', rid)
    return rid


def _record(ctx, ask, scene, *, sound=None, **options):
    """The numbered pattern, ready to be recorded."""
    pointer_beside(ctx)
    rid = _prepared(ctx, ask, {'kind': 'region', 'rect': scene.rect}, sound, **options)
    ctx.wait(lambda: _inspect(ctx, rid)['state'] == 'ready', 'the recording is ready', timeout=20)
    return rid


def _witness(ctx, rid, pauses, sound=False, issue=None):
    """The untouched recording, graded: it moves, runs in real time and leaves the pause out."""
    info = ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['state'] == 'reviewing' else None), 'the recording is in review', timeout=30)
    source = keep_source(ctx, rid)
    problems, facts = grade_source(ctx, rid, source, ctx.fixture('counter-desktop').rect, pauses=pauses, sound=sound)
    ctx.expect(not problems, '; '.join(problems) or 'the recording moves, in real time, without the pause and with nothing over it', issue=issue)
    ctx.expect(abs(info['durationUs'] / 1e6 - facts['seconds']) < .1, 'put.gd names the length its recording has')
    return source, info


def on_the_bar(ctx, button='record'):
    """The recording controls' BUTTON while it is on the screen. Mint's Qt gives no ids, but the words."""
    shown = {'owned': True, 'visible': True, 'showing': True}
    if ctx.profile.get('at_spi', {}).get('object_names') is False:
        return ctx.accessible({**shown, 'role': 'push button', 'name': {'record': 'Start recording', 'stop': 'Stop recording'}[button]})
    return ctx.accessible({**shown, 'objectName': button})


def _chosen_and_hidden(ctx, ask, scene, shows):
    """The two commands a finished recording doesn't show: one answers the open picker, one hides the controls."""
    controls = lambda: on_the_bar(ctx)
    rid = _prepared(ctx, ask, {'kind': 'region'})
    ctx.wait(lambda: _inspect(ctx, rid).get('selecting'), 'the picker is open')

    def chosen():
        ready = ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['state'] == 'ready' else None), 'select answers the picker', timeout=20)
        ctx.expect(ready['target']['rect'] == list(scene.rect) and not ready['selecting'], 'with the area it was given')
    _each(ctx, lambda: ask('recording.select', {'id': rid, 'rect': scene.rect}), lambda: shows('select answers the picker with the area it was given', chosen))
    ctx.wait(controls, 'the controls are on the screen')
    for visible, words in ((False, 'overlay hides the controls'), (True, 'overlay shows the controls again')):
        _each(ctx, lambda: ask('recording.overlay', {'id': rid, 'visible': visible}),
              lambda: shows(words, lambda: ctx.wait(lambda: bool(controls()) == visible, words)))
    ctx.call('recording.cancel', {'id': rid})
    ctx.wait(lambda: ctx.call('recording.capabilities').get('active') != rid, 'that recording is gone')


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
    return judge(ctx, path, source, trim=TRIM, cuts=[CUT], masks=[COVER], fmt=fmt, codec=codec, size=size, sound=sound)


def _copy(ctx, ask, rid, path):
    ask('recording.saveCopy', {'id': rid, 'path': path})
    done = ctx.wait(lambda: (s['lastExport'] if (s := _inspect(ctx, rid))['state'] == 'reviewing' and s.get('lastExport') else None),
                    'the export ends', timeout=120)
    ctx.expect(done['status'] == 'saved' and done['path'] == path, 'the copy is saved where it was asked for')
    return path


def _uploaded(ctx, ask, rid, shows, check):
    """Upload the clip; CHECK what the server got. The upload has the recording's own name."""
    _each(ctx, lambda: ask('recording.upload', {'id': rid, 'revision': _inspect(ctx, rid)['edit']['revision']}),
          lambda: shows('the server has the uploaded clip', lambda: received(ctx, rid, check)))


def _every_format(ctx, names, working=lambda: None):
    """Record with sound and a pause, trim, cut, cover, and export every format put.gd offers, which shows NAMES. WORKING
    looks at put.gd's recorder while it still has the recording open. A red run exports one clip that lacks its cut."""
    ask, scene, sound = _cli(ctx), ctx.fixture('counter-desktop'), ctx.fixture('private-sound')
    caps = ask('recording.capabilities')
    ctx.expect(caps['audio']['system'], 'this desktop offers system audio')
    rid = _record(ctx, ask, scene, sound=True)
    ctx.frame('ready')
    taken = take(ctx, rid, dict(sound))
    ctx.expect(taken['stopped']['stopReason'] == 'user', 'Stop ends the recording')
    source, info = _witness(ctx, rid, taken['pauses'], sound=True)
    _new(ctx, rid)
    working()
    info = _edited(ctx, ask, rid, info)
    for at, kept in ((1_500_000, True), (3_000_000, False), (5_500_000, True)):
        shown = ask('recording.preview', {'id': rid, 'time': at, 'maxEdge': 320})
        ctx.expect(shown.get('png') and shown['retained'] is kept, 'the preview says what the export keeps')
    ctx.frame('edited')
    for fmt in caps['formats']:
        for codec in caps['codecs'].get(fmt) or ['']:
            def exported():
                path = _copy(ctx, ask, rid, '%s/cli-%s.%s' % (scene.output_dir, codec or fmt, fmt))
                _proof(ctx, names, 'the exported file keeps what was left, with its cover and its sound',
                       lambda: _graded(ctx, path, source, info, fmt=fmt, codec=codec, sound=True))
            ask('recording.review', {'id': rid, 'action': 'format', 'format': fmt, **({'codec': codec} if codec else {})})
            ctx.wait(lambda: (c := _inspect(ctx, rid)['config'])['format'] == fmt and c.get('codec', '') == codec, 'the format is taken')
            _broken(ctx, uncut, exported)
            if ctx.broken:
                undone(ctx)
                return rid, source, info
    return rid, source, info


@recipe('cli.recording', 'dialog.review-save-copy', needs=('file-dialog-fallback', 'counter-desktop', 'private-sound', 'loopback-s3'), timeout=2 * EXPORT_BUDGET,
        checks=('recording.review-export',), red=_in_turn)
def cli_recording(ctx):
    """Record with sound, pause, trim, cut, cover, export every format and upload, all by CLI; then the same edit in a
    small window with its Edits list, and a copy saved through the file window."""
    from tools.lab.surface_driver.recipes.dialogs import choose_review_copy
    from tools.lab.surface_driver.recipes.review import _press_button, _rows, _sized
    # The file window's fixture comes first: it starts put.gd anew, which forgets the destination's unlocked credentials.
    ask, scene, service = _cli(ctx), ctx.fixture('counter-desktop'), ctx.fixture('loopback-s3')
    ctx._fixture_manager.scope.patch({'actions': {'record': {'destination': 'upload', 'profileId': service.profile_id}}})
    _chosen_and_hidden(ctx, ask, scene, lambda words, test: _proof(ctx, 'cli.recording', words, test))
    rid, source, info = _every_format(ctx, ('cli.recording', 'recording.review-export'))
    ask('recording.review', {'id': rid, 'action': 'format', 'format': 'mp4', 'codec': 'h264'})
    ctx.wait(lambda: _inspect(ctx, rid)['config']['format'] == 'mp4', 'the format is taken')
    ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
    _sized(ctx, rid, [1100, 700])
    _press_button(ctx, 'editsToggle')
    rows = lambda: _rows(ctx)
    ctx.wait(lambda: len(rows()) == 3, 'Edits lists the trim, the cut and the cover')
    ctx.frame('small-with-edits', window='review')
    _press_button(ctx, 'editsToggle')
    ctx.wait(lambda: not rows(), 'and closes')
    path = scene.output_dir + '/through-the-file-window.mp4'

    def through_the_window():
        ctx.click('saveCopy', window='review')
        ctx.wait(lambda: ask('recording.review', {'id': rid, 'action': 'inspect'})['fileDialog']['open'], 'Save a copy… opens the file window')
        choose_review_copy(ctx, rid, path, output_dir=scene.output_dir)

    def saved():
        ctx.wait(lambda: (e := _inspect(ctx, rid).get('lastExport') or {}).get('path') == path and e['status'] == 'saved', 'the copy is saved under the typed name', timeout=120)
        _graded(ctx, path, source, info, sound=True)
    _each(ctx, through_the_window, lambda: _proof(ctx, 'dialog.review-save-copy', 'the clip is saved under the name typed in the file window', saved))
    _uploaded(ctx, ask, rid, lambda words, test: _proof(ctx, 'cli.recording', words, test), lambda path: _graded(ctx, path, source, info, sound=True))
    _tell(ctx)


@recipe('bar.hidden-overlay', needs=('counter-desktop',), timeout=420, red=_in_turn)
def controls_shown_again(ctx):
    """Hidden controls stay out of a recording of the whole screen until they are raised. Shown again before a smaller
    recording they are back in their place, so it holds none of them."""
    ask, scene = _cli(ctx), ctx.fixture('counter-desktop')
    issue = 2896 if 'gnome' in ctx.desktop else None
    controls = lambda button='record': bool(on_the_bar(ctx, button))
    shows = lambda words, test: _proof(ctx, 'bar.hidden-overlay', words, test)

    def gone(rid):
        ask('recording.cancel', {'id': rid})
        ctx.wait(lambda: not ctx.call('recording.capabilities').get('active'), 'that recording is gone')

    def recorded(step, look):
        """STEP: hide them, and show them again. LOOK: at the recording. Only what these two leave out or break may be missed."""
        rid = _record(ctx, ask, scene)
        ctx.wait(controls, 'the controls are on the screen')
        for visible, words in ((False, 'the controls are hidden when they are told to'), (True, 'the controls come back when they are told to')):
            step(lambda: ask('recording.overlay', {'id': rid, 'visible': visible}), lambda: shows(
                words, lambda: ctx.wait(lambda: controls() == visible, words)))
            time.sleep(1)
        ctx.frame('shown-again')
        # On GNOME's real desktop nothing tells where a window is; the recording shows it there.
        wrong = '' if ctx.placement == 'native' and 'gnome' in ctx.desktop else bar_beside(ctx, scene.rect)
        with while_shown(ctx, rid, 'first'):
            ask('recording.start', {'id': rid})
        ctx.wait(lambda: _inspect(ctx, rid)['durationUs'] >= 3_000_000, 'three seconds are recorded', timeout=20)
        with while_shown(ctx, rid, 'last'):
            ask('recording.stop', {'id': rid})
        look(lambda: shows('the recording moves and holds nothing of the controls', lambda: _witness(ctx, rid, [], issue=issue)))
        ctx.expect(not wrong, wrong or 'the controls come back below the recorded area', issue=issue)
        return rid

    def whole_screen(hide, look):
        """Record all of the screen, with the controls hidden if HIDE. LOOK: at them, and at the part of the clip before they are raised."""
        screen = list(scene.screens[0])
        tray.no_banner(ctx)
        rid = _prepared(ctx, ask, {'kind': 'region', 'rect': screen})
        ctx.wait(lambda: _inspect(ctx, rid)['state'] == 'ready', 'the recording is ready', timeout=20)
        ctx.wait(controls, 'the controls are on the screen')
        ctx.note('recording the whole screen, the controls are placed: ' + str(_inspect(ctx, rid).get('overlayPlacement')))
        if hide:
            ask('recording.overlay', {'id': rid, 'visible': False})
            ctx.wait(lambda: not controls(), 'the controls are hidden')
        time.sleep(1)
        with while_shown(ctx, rid, 'first'):
            ask('recording.start', {'id': rid})
        ctx.wait(lambda: _inspect(ctx, rid)['durationUs'] >= 3_000_000, 'three seconds are recorded', timeout=20)
        look(lambda: shows('the controls stay hidden when the recording starts', lambda: ctx.expect(not controls('stop'), 'no Stop is on the screen')))
        until = _inspect(ctx, rid)['durationUs'] / 1000 - 300
        if hide:
            words = 'the controls come back when they are raised'
            _each(ctx, lambda: ask('recording.raise', {'id': rid}), lambda: shows(words, lambda: ctx.wait(lambda: controls('stop'), words)))
        ask('recording.stop', {'id': rid})
        info = ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['state'] == 'reviewing' else None), 'the recording is in review', timeout=30)
        source, scale = keep_source(ctx, rid), info['canvas'][0] / screen[2]
        x, y, w, h = scene.rect
        plan = {'path': source, 'until': until, 'pointer': round(64 * scale), 'first': at_the_ends(ctx, rid)['first'],
                'crop': [round(v * scale) for v in (x - screen[0], y - screen[1], w, h)]}

        def clean():
            in_turn.picture(ctx, 'from-the-clip', still(ctx, source, until * 1000, 'scale=1280:-2'))
            problems, facts = grade(ctx, 'around', json.dumps(plan))
            ctx.note('the whole screen: ' + json.dumps(facts))
            ctx.expect(not problems, '; '.join(problems) or 'only the pattern and the plain cover around it are in the clip')
        look(lambda: shows('nothing of the hidden controls is in a recording of the whole screen', clean))
        gone(rid)
    ctx.break_here()
    rid = recorded(lambda act, seen: _each(ctx, act, seen), lambda test: test())
    _new(ctx, rid)
    gone(rid)
    whole_screen(True, lambda test: test())
    if ctx.broken:
        # KWin leaves put.gd's own windows out of what it records, so there a window of ours stands for the controls.
        unseen = _requester_hidden(ask('recording.capabilities'))
        with _stand_in(ctx, 'putgd controls beside the pattern', ('controls beside the pattern ' * 6 + '\n') * 40) if unseen else nullcontext():
            whole_screen(False, lambda test: _broken(ctx, lambda _ctx: None, test))
        # put.gd can't be made to leave its controls there. A window with this many words covers the pattern wherever it opens.
        with _stand_in(ctx, 'putgd controls over the picture', ('controls over the picture ' * 6 + '\n') * 40):
            recorded(lambda act, seen: (act(), seen()), lambda test: _broken(ctx, lambda _ctx: None, test))
    _tell(ctx)


# The recording engine of each package: the package, the system it is made for and the lab desktops that run that system.
ENGINES = {'ubuntu24': ('deb', 'noble', ('mint-cinnamon-x11', 'ubuntu-gnome-x11')),
           'ubuntu26': ('deb', 'ubuntu 26.04', ('kubuntu-kde-wayland', 'kubuntu-kde-x11', 'ubuntu-gnome-wayland')),
           'debian13': ('deb', 'debian 13', ('debian-kde-wayland',)), 'fedora44': ('rpm', 'fedora 44', ('fedora-gnome-wayland',)),
           'appimage': ('appimage', None, None)}
# How put.gd should read each desktop's screen.
ROUTES = {'x11': 'x11', 'kde-wayland': 'kde-screencast', 'gnome-wayland': 'mutter-screencast'}
SYSTEM = """. /etc/os-release; echo "$UBUNTU_CODENAME"; echo "$ID ${VERSION_ID}" """
LIBRARIES = r"""
import json,os
from pathlib import Path
mine=os.environ['XDG_RUNTIME_DIR'].encode();found=set();root=None
for p in Path('/proc').glob('[0-9]*'):
 try:
  if os.path.basename(os.readlink(p/'exe'))=='putgd-record' and b'XDG_RUNTIME_DIR='+mine in (p/'environ').read_bytes().split(b'\0'):
   root=os.readlink(p/'exe').split('/usr/')[0]
   found|={l.split(None,5)[5].strip() for l in (p/'maps').read_text().splitlines() if '/' in l}
 except OSError:pass
print(json.dumps([root,sorted(f for f in found if os.path.basename(f).startswith(('libgst','libavcodec','libavformat','libavfilter')))]))
"""
# One of those libraries with everything it needs from the same package, copied to a folder of the check's own.
ELSEWHERE = r"""
import json,os,shutil,subprocess
from pathlib import Path
to=Path(TO);to.mkdir(mode=0o700)
env=dict(os.environ,LC_ALL='C')
if ROOT:env['LD_LIBRARY_PATH']=ROOT+'/usr/lib:'+ROOT+'/usr/lib/putgd'
said=subprocess.run(['ldd',LIBRARY],env=env,capture_output=True,text=True,timeout=20).stdout
needs=[l.split('=>',1)[1].split(' (')[0].strip() for l in said.splitlines() if '=>' in l]
copy=to/os.path.basename(LIBRARY)
shutil.copy(LIBRARY,copy)
for f in needs:
 if ROOT and f.startswith(ROOT+'/'):shutil.copy(f,to/os.path.basename(f))
print(json.dumps(None if not needs or any('not found' in f for f in needs) else str(copy)))
"""


def _engine(ctx, name):
    """Record and export with this package's own recorder, on a system it is made for."""
    package, system, _ = ENGINES[name]
    here = ctx.shell(SYSTEM)['stdout'].split('\n')
    if ctx.package != package or system and system not in here:
        ctx.blocked('this is not the package or the system of this engine: %s on %s' % (ctx.package, ' '.join(here).strip()))
    route = next((r for desktop, r in ROUTES.items() if ctx.desktop.endswith(desktop)), 'wlr-capture')
    ctx.expect(_cli(ctx)('recording.capabilities')['acquisition'] == route, 'put.gd reads the screen by ' + route)

    def loaded():
        root, used = ctx._fixture_manager.scope.json(LIBRARIES)
        ctx.note('media libraries: ' + ', '.join(used))
        return root, used

    def own():
        root, used = loaded()
        ctx.expect(any('libgst' in f for f in used) and any('libavcodec' in f for f in used), 'the recorder has its media libraries loaded')
        strange = [f for f in used if not f.startswith(root + '/usr/')]
        ctx.expect(bool(root) is (package == 'appimage') and not strange, words + (': not ' + ', '.join(strange[:4]) if strange else ''))
    words = 'every media library of the recorder comes from ' + ('the AppImage' if package == 'appimage' else 'the system')
    libraries = lambda: _proof(ctx, 'recording.engine-' + name, words, own)
    rid, *_ = _every_format(ctx, ('cli.recording', 'recording.engine-' + name), libraries)
    if ctx.broken:
        _another_library(ctx, rid, loaded, libraries)


def _another_library(ctx, rid, loaded, libraries):
    """Red run: put.gd's recorder starts with a copy of one media library that lies outside its package."""
    scope = ctx._fixture_manager.scope
    root, used = loaded()
    library = next((f for f in used if '/libgstapp-1.0.so' in f), None)
    copy = library and scope.json('ROOT,LIBRARY,TO=%r,%r,%r\n' % (root, library, scope.root + '/elsewhere') + ELSEWHERE)
    if not copy:
        ctx.blocked('no media library of the recorder can be put elsewhere')
    ctx.call('recording.cancel', {'id': rid})
    ctx.wait(lambda: ctx.call('recording.capabilities').get('active') != rid, 'that recording is gone')
    scope.restart({'LD_PRELOAD': copy, 'LD_LIBRARY_PATH': scope.root + '/elsewhere'})
    _record(ctx, _cli(ctx), ctx.fixture('counter-desktop'))
    if copy not in loaded()[1]:
        ctx.blocked('the recorder did not take the library from elsewhere')
    _broken(ctx, lambda _ctx: None, libraries)


def _engine_recipe(name):
    def engine(ctx):
        _engine(ctx, name)
        _tell(ctx)
    package, _, desktops = ENGINES[name]
    engine.__name__ = 'engine_' + name
    engine.made_for = lambda desktop, having: having == package and (desktops is None or desktop in desktops)   # suite.py asks
    recipe('cli.recording', needs=('counter-desktop', 'private-sound'), timeout=EXPORT_BUDGET,
           checks=('recording.engine-' + name,), red=_in_turn)(engine)


for _name in ENGINES:
    _engine_recipe(_name)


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
                    'recording.upload': 'upload_recording', 'recording.overlay': 'set_recording_overlay', 'recording.select': 'select_recording_region',
                    'recording.review': 'drive_recording_review'}[method]
        return _reply(ctx, ctx.mcp(tool, p))
    return ask


def _mcp_take(ctx, ask, rid, shows=lambda words, test: test()):
    """One pause, each step its own MCP call; the pause is known to within the two calls around it."""
    asked, done = {}, {}

    def call(command):
        asked[command] = time.monotonic()
        ask('recording.' + command, {'id': rid})
        done[command] = time.monotonic()

    def until(microseconds):
        ctx.wait(lambda: _inspect(ctx, rid)['durationUs'] >= microseconds, 'the recording reaches %.1f s' % (microseconds / 1e6), timeout=15)

    def stands():
        ctx.expect((had := _inspect(ctx, rid))['state'] == 'paused', 'the recording is paused')
        _stands(ctx)
        time.sleep(1.5)     # the last frames before the pause may still be on their way, and put.gd tells the length once a second
        had = _inspect(ctx, rid)
        time.sleep(1)
        now = _inspect(ctx, rid)
        ctx.expect(now['durationUs'] == had['durationUs'], 'and gets no longer: %d us, then %d us' % (had['durationUs'], now['durationUs']))

    def goes_on():
        return ctx.wait(lambda: s if (s := _inspect(ctx, rid))['state'] == 'recording' and s['durationUs'] > at else None, 'the recording goes on')
    try:
        with while_shown(ctx, rid, 'first'):
            ask('recording.start', {'id': rid})
        _runs(ctx)
        until(5_000_000)
        _each(ctx, lambda: call('pause'), lambda: shows('pause stops the recording', stands))
        at = _inspect(ctx, rid)['durationUs']
        _each(ctx, lambda: (_runs(ctx), call('resume')), lambda: shows('resume goes on with it', goes_on))
        until(at + 3_000_000)
        with while_shown(ctx, rid, 'last'):
            ctx.expect(ask('recording.stop', {'id': rid})['stopReason'] == 'user', 'Stop ends the recording')
    finally:
        _stands(ctx)        # the next check on this desktop takes pictures again
    return [[at / 1000, at / 1000, (asked['resume'] - done['pause']) * 1000, (done['resume'] - asked['pause']) * 1000]]


@recipe('mcp.recording', needs=('counter-desktop', 'mcp'), timeout=EXPORT_BUDGET, red=_in_turn)
def mcp_recording(ctx):
    """Record, pause, trim, cut, cover and export at half size, all by MCP."""
    ask, scene = _mcp(ctx), ctx.fixture('counter-desktop')
    shows = lambda words, test: _proof(ctx, 'mcp.recording', words, test)
    ctx.expect(ask('recording.capabilities')['available'], 'this desktop can record')
    _chosen_and_hidden(ctx, ask, scene, shows)
    rid = _record(ctx, ask, scene, maxEdge=320)
    source, info = _witness(ctx, rid, _mcp_take(ctx, ask, rid, shows))
    _new(ctx, rid)
    info = _edited(ctx, ask, rid, info)

    def number(moment):
        """The number in the picture preview_recording returns for MOMENT."""
        shown = ctx.mcp('preview_recording', {'id': rid, 'time_us': moment, 'max_edge': 640})
        from PIL import Image
        with Image.open(io.BytesIO(base64.b64decode(next(c['data'] for c in shown['content'] if c.get('type') == 'image')))) as image:
            image = image.convert('L')
        value = Picture(image.tobytes(), *image.size).counter()
        ctx.expect(value is not None, 'the number in the preview can be read')
        return value
    ctx.expect(abs(number(4_500_000) - number(1_500_000) - 3 * RATE) <= RATE / 10, 'the previews are three seconds apart')

    def exported():
        path = _copy(ctx, ask, rid, scene.output_dir + '/mcp.mp4')
        shows('the exported file keeps what was left, with its cover, at half size', lambda: _graded(ctx, path, source, info, size=[320, 160]))
    _broken(ctx, uncut, exported)
    ctx.frame('after')
    _tell(ctx)


@recipe('mcp.recording-review', needs=('counter-desktop', 'loopback-s3', 'mcp'), timeout=EXPORT_BUDGET, red=_in_turn)
def mcp_recording_review(ctx):
    """Edit in the review window by MCP, save a copy, upload, and compare what the server received."""
    ask, scene, service = _mcp(ctx), ctx.fixture('counter-desktop'), ctx.fixture('loopback-s3')
    shows = lambda words, test: _proof(ctx, 'mcp.recording-review', words, test)
    ctx._fixture_manager.scope.patch({'actions': {'record': {'destination': 'upload', 'profileId': service.profile_id}}})
    rid = _record(ctx, ask, scene)
    source, info = _witness(ctx, rid, _mcp_take(ctx, ask, rid))
    _new(ctx, rid)
    cover = _cover(info)['rect']
    drive = lambda action, **fields: ask('recording.review', {'id': rid, 'action': action, **fields})

    def edit():
        drive('setTrim', start_us=TRIM[0], end_us=TRIM[1])
        drive('selectRange', start_us=CUT[0], end_us=CUT[1])
        drive('cut')
        drive('selectRange', start_us=COVER['start'], end_us=COVER['end'])
        drive('armRedact')
        drive('placeMask', rect=cover)
    info = _each(ctx, edit, lambda: shows('the review window makes the edits', lambda: ctx.wait(
        lambda: (s if len((s := _inspect(ctx, rid))['edit']['masks']) == len(s['edit']['cuts']) == 1 else None), 'the review window makes the edits')))
    preview = ctx.mcp('preview_recording', {'id': rid, 'time_us': 5_500_000, 'max_edge': 320})
    ctx.expect(any(c.get('type') == 'image' and c.get('data') for c in preview.get('content', [])), 'the MCP preview is a picture')
    ctx.frame('edited')

    def saved():
        path = _copy(ctx, ask, rid, scene.output_dir + '/review.mp4')
        shows('the saved copy keeps what was left, with its cover', lambda: _graded(ctx, path, source, info))
    _broken(ctx, uncut, saved)
    if ctx.broken:
        undone(ctx)
    _uploaded(ctx, ask, rid, shows, lambda path: _graded(ctx, path, source, info))
    _tell(ctx)


def _own_output(ctx):
    """Record screen gets an output of its own."""
    ctx._fixture_manager.scope.patch({'actions': {'record': {'destination': 'upload', 'profileId': 'greenshelf'}}})


def _no_own_output(ctx):
    """Record screen goes by Capture region's output again."""
    document = ctx.call('settings.get')['document']
    for key in ('destination', 'profileId'):
        document['actions']['record'].pop(key, None)
    ctx._fixture_manager.scope.save(document)


@recipe('recsel.inherits-region-output', needs=('counter-desktop', 'loopback-s3'), timeout=EXPORT_BUDGET, red=_in_turn)
def region_output(ctx):
    """A recording is uploaded where Capture region uploads, until Record screen is given an output of its own."""
    service, scope = ctx.fixture('loopback-s3'), ctx._fixture_manager.scope
    # Names that occur nowhere else: a folder's name is taken out of the evidence.
    folder = lambda name: dict(service.profile, id=name, label=name, settings=dict(service.profile['settings'], objectPrefix=name + '/'))
    scope.patch({'profiles': [folder('blueshelf'), folder('greenshelf')], 'actions': {'region': {'destination': 'upload', 'profileId': 'blueshelf'}}})
    ctx.expect('destination' not in ctx.call('settings.get')['document']['actions'].get('record', {}), 'Record screen has no output of its own yet')

    def uploaded(label):
        """Record, press Upload in the review window, and get the link of what arrived on the server, which is that clip."""
        clip = recording(scope)
        ctx.view('recording.review', {'id': clip.id, 'action': 'inspect'})
        try:
            ctx.geometry('review')
        except RecipeBlocked as error:
            if 'no compositor window witness' not in error.reason:
                raise
            # A real GNOME desktop tells nobody where a window is. The check is about where the clip goes, not about the button.
            ctx.note('Upload is asked for by command: this desktop does not say where the button is')
            ctx.frame(label)
            ctx.call('recording.upload', {'id': clip.id, 'revision': _inspect(ctx, clip.id)['edit']['revision']})
        else:
            ctx.frame(label, window='review')
            ctx.click('upload', window='review')
        link = received(ctx, clip.id, lambda path: judge(ctx, path, clip.source, trim=[0, None], cuts=[], masks=[], fmt='mp4', codec='h264'))
        _new(ctx, clip.id)
        return link

    folders = {'blueshelf': 'the folder where Capture region uploads', 'greenshelf': "Record screen's own folder"}

    def lies_in(link, name, words):
        def there():
            lies = next((said for folder, said in folders.items() if '/' + folder + '/' in link), 'neither folder')
            ctx.note('on the server the clip lies in ' + lies + '; it has to be ' + folders[name])
            ctx.expect('/' + name + '/' in link, 'on the server the clip lies in ' + folders[name])
        _proof(ctx, 'recsel.inherits-region-output', words, there)
    inherited = lambda link: lies_in(link, 'blueshelf', 'without an output of its own the clip goes where Capture region uploads')
    its_own = lambda link: lies_in(link, 'greenshelf', 'with an output of its own the clip goes there')
    ctx.break_here()
    # The clip has to arrive in either run. In a red one Record screen has its own output first, and none the second time.
    if ctx.broken:
        _own_output(ctx)
    link = uploaded('no-output-of-its-own')
    _broken(ctx, lambda _ctx: None, lambda: inherited(link))
    (_no_own_output if ctx.broken else _own_output)(ctx)
    link = uploaded('an-output-of-its-own')
    _broken(ctx, lambda _ctx: None, lambda: its_own(link))
    _tell(ctx)


RECORDING_ROWS = ('Record screen', 'Show recording', *('Show recording (%s)' % phase for phase in ('setup', 'ready', 'live', 'paused', 'ending', 'review', 'saving', 'encode')))


def _review_drawn(ctx):
    """Wait for the review window. put.gd says reviewing a moment before it is there. Where the menu is told from the screen as it was before,
    a window that is drawn later counts as an open menu: the check then clicked the icon to close it, which opened it again (Omarchy, 2026-12-24)."""
    ctx.wait(lambda: ctx.windows({'title': ctx.profile['window_titles']['review']}), 'the review window is open', timeout=20)
    if tray._by_pixels(ctx):
        _at_rest(ctx)


def _at_rest(ctx):
    before = ctx.target.capture_image(0)
    for _ in range(12):
        time.sleep(.5)
        now = ctx.target.capture_image(0)
        if now.size == before.size and tray._same(before, now, (0, 0, *now.size)):
            return
        before = now
    ctx.note('the screen with the review window did not come to rest within 6 s')


def _pointer_ready(ctx):
    """Put the pointer where the tray menu's check puts it, and wait until the windows are at rest. On Omarchy the window under the pointer
    gets the focus and the windows' outlines fade to other colours. That counted as part of the menu, which then seemed to reach from one side
    of the screen to the other (2026-12-24)."""
    if not tray._by_pixels(ctx):
        return
    width, height = ctx.target.capture_image(0).size
    ctx.click_drawn(width // 2, height // 2, 0, lambda image: True, button=None)
    first = ctx.target.capture_image(0)
    _at_rest(ctx)
    if moved := tray.tray_pixels.changed(first, ctx.target.capture_image(0), (0, 0, 0, 0)):
        ctx.note('the screen still changed after the pointer had moved, at %s' % moved)


def _click_own_window(ctx, role):
    """A click on an empty part of the check's own test window ROLE, to close a menu. Only if that window is what the screen shows there."""
    box = ctx.geometry(role)
    x, y = box['x'] + box['width'] / 2, box['y'] + box['height'] * 7 / 8        # its button is in the middle
    at = ctx._map_geometry(dict(box, x=x, y=y))
    if at['head'] != 0:
        ctx.blocked("the check's own window is not on the monitor with the tray menu")
    try:
        ctx._guard(window=role, point=(x, y), geometry=box, looks_only=True)
    except DriverFailed as error:
        ctx.blocked("the check's own window is not on top where the click would close the menu: " + str(error))
    ctx.click_drawn(*(round((v - at.get(origin, 0)) * at.get('scale', 1)) for v, origin in ((x, 'screen_x'), (y, 'screen_y'))), 0, lambda image: True)


@recipe('tray.menu-recording-status', desktop_drawn=True, timeout=420, red=_in_turn)
def tray_menu_status(ctx):
    """While a recording is there, the tray menu offers to show it where Record screen was: the review window comes to the front."""
    def menu(label, beside=None):
        """What the menu has now for recordings."""
        tray._menu(ctx)
        rows = ctx.wait(lambda: tray._row_names(ctx, ('Show recording*', 'Record screen'), RECORDING_ROWS), 'the menu has a row for recordings', timeout=30)
        ctx.note('%s: the menu has %s' % (label, ', '.join(rows)))
        tray._menu_frame(ctx, label)
        if drawn := getattr(ctx, '_tray_drawn', None):      # whether the menu has closed is told by this picture (#3733)
            in_turn.picture(ctx, label + '-before-the-menu', drawn.before)
        tray._dismiss_menu(ctx, keys=False, beside=beside)      # the recording's bar lies over put.gd's window
        return rows
    with tray._local(ctx, desktop_menu=True):
        ctx.break_here()
        turning = getattr(ctx, '_missed', None) is not None
        had = menu('no-recording') if turning else None
        active = ctx.fixture('tray-active-recording')     # under way
        tray._panel_in_sight(ctx, active.uncover)
        rid = active.id
        own = None
        for phase, act, said in (('recording', None, 'live'), ('paused', active.pause, 'paused'), ('reviewing', active.stop, 'review')):
            if act:
                act()
            ctx.wait(lambda: _inspect(ctx, rid)['state'] == phase, 'the recording is ' + phase, timeout=30)
            if phase == 'reviewing':
                _review_drawn(ctx)
                if tray._by_pixels(ctx) and (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
                    # Hyprland puts the windows side by side, and a click in the gap between them leaves Omarchy's menu open (#3733).
                    other = ctx.fixture('settings-focus-loss')
                    own = lambda ctx: _click_own_window(ctx, other.role)
                    _review_drawn(ctx)
                    _pointer_ready(ctx)
            right = lambda rows: ctx.expect(rows == ['Show recording (%s)' % said], 'the menu says Show recording (%s) in the place of Record screen' % said)
            if turning:      # the menu as it was before this happened
                _without(ctx, lambda: right(had), 'what happened to the recording')
            had = menu(phase, own)
            right(had)

        # The review window opens by itself. Another window goes in front, so that only the click can bring it back.
        ctx.fixture('settings-focus-loss').focus()

        def in_front():
            try:
                ctx.focus('review', looks_only=True)      # not raised by the driver
            except DriverFailed as error:
                if not str(error).startswith("input target 'review' is obscured by "):
                    raise
                ctx.note('not yet: ' + str(error))
                return False
            return True
        ctx.expect(not in_front(), 'another window is in front of the review window')
        ctx.frame('covered')

        def show():
            _pointer_ready(ctx)
            tray._menu(ctx)
            tray._press(ctx, 'Show recording (review)', 'menu item')
        _each(ctx, show, lambda: ctx.wait(in_front, 'the click brings the review window to the front',
                                          known=lambda: tray.kept_back(ctx)))
        ctx.expect(_inspect(ctx, rid)['state'] == 'reviewing', 'the recording is still there to review')
        ctx.frame('after')
    _tell(ctx)
