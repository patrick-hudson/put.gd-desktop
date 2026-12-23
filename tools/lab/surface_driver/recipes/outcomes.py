"""Tier 1 Phase A: synthetic outcomes, real input, local/loopback only.

Run with --destination local --recipes outcomes. Each recipe owns its fixtures;
no live credentials, preuploaded results, or production desktop are admitted.
The frozen player's independent VNC frame is the capture oracle, taken before
invoking capture. Pixel tolerance is zero (these runs require scale 1).
"""
from contextlib import contextmanager
import base64
import glob
import hashlib
import io
import json
import os
import re
import shlex
import subprocess
import sys
import time
import tomllib
import uuid
from pathlib import Path
from urllib.parse import urlsplit

from ..api import RecipeBlocked, RecipeFailed, recipe
from ..browser import default_browser, open_and_verify
from ..catalog import image_modules
from ..fixtures.base import Scope
from . import editor, history, selectors, tray


def pixels_equal(actual, expected):
    """Reject wrong dimensions, offsets, black frames and retained overlays."""
    return actual.size == expected.size and actual.convert('RGBA').tobytes() == expected.convert('RGBA').tobytes()


def pattern_visible(image, rect):
    """The known cover is magenta everywhere outside the player's video."""
    Image, _, _ = image_modules()
    x, y, w, h = rect
    background = image.convert('RGB').copy()
    background.paste((255, 0, 255), (x, y, x + w, y + h))
    return (pixels_equal(background, Image.new('RGB', image.size, (255, 0, 255)))
            and len(image.crop((x, y, x + w, y + h)).getcolors(w * h) or []) > 5)


def edited_pixels(actual, original):
    """Independent, fixed image-space oracle, not an editor-state assertion."""
    if actual.size != original.size or actual.convert('RGBA').getextrema()[3] != (255, 255):
        return False
    actual, original = actual.convert('RGB'), original.convert('RGB')
    # Interiors of the requested redaction must be solid black, not a blur.
    if set(actual.crop((365, 195, 545, 275)).getdata()) != {(0, 0, 0)}:
        return False
    boxes = ((20, 20, 265, 105), (340, 20, 605, 125), (30, 195, 290, 265), (350, 180, 560, 290))
    _, ImageChops, _ = image_modules()
    bounds = []
    for box in boxes:
        changed = ImageChops.difference(actual.crop(box), original.crop(box)).getbbox()
        if changed is None:
            return False
        bounds.append(tuple(value + box[i % 2] for i, value in enumerate(changed)))
    # Stroke edges and mouse-to-image quantization get four raster pixels;
    # glyph bearings get a small anchor band, independent of desktop fonts.
    for index, wanted in ((0, (30, 30, 251, 91)), (1, (350, 30, 591, 111)), (3, (360, 190, 551, 281))):
        if any(abs(a - b) > 4 for a, b in zip(bounds[index], wanted)):
            return False
    left, top, right, bottom = bounds[2]
    if not (35 <= left <= 45 and 217 <= top <= 231 and 20 <= right - left <= 180 and 5 <= bottom - top <= 60):
        return False
    for box in boxes[:3]:
        if sum(a != b for a, b in zip(actual.crop(box).getdata(), original.crop(box).getdata())) < 20:
            return False
    # No marks may appear elsewhere; this also rejects a shifted canvas/export.
    masked = actual.copy()
    for box in boxes:
        masked.paste(original.crop(box), box)
    return pixels_equal(masked, original)


def _frame(ctx, label):
    return selectors._frame(ctx, label)


@contextmanager
def _lane(ctx):
    ctx.expect(ctx.destination == 'local' and ctx.placement in ('boat', 'guest')
               and ctx.profile.get('guest') and not ctx.target.physical,
               'Phase A uses only an owned disposable guest and synthetic loopback destination')
    service = ctx.fixture('loopback-s3')
    scope = Scope(ctx)
    scope.initialize()
    scope.patch({'actions': {name: {'destination': 'upload', 'profileId': service.profile_id,
                                   'shortcut': {'window': 'Ctrl+Shift+2', 'desktop': 'Ctrl+Shift+3'}.get(name, '')}
                             for name in ('region', 'window', 'desktop', 'clipboard', 'edit', 'record')},
                 'archive': {'keepUploads': True},
                 'preferences': {'uploadClipboardBehavior': 'each_link'}})
    try:
        yield scope, service
        no_app_error_banner(ctx)
    except BaseException:
        note_app_error_banners(ctx)
        try:
            _frame(ctx, 'outcome-failed-before-cleanup')
        except Exception as error:
            ctx.note('failure frame unavailable: ' + type(error).__name__)
        raise
    finally:
        ctx.expect(not scope.close(), 'outcome scope cleanup succeeded')


def note_app_error_banners(ctx):
    """For a flow already failing: name any put.gd failure banner without replacing that failure."""
    try:
        if banners := ctx.app_error_banners():
            ctx.note('put.gd error banner in this flow: ' + ' | '.join(banners))
    except Exception as error:
        ctx.note('notification check unavailable: ' + type(error).__name__)


def no_app_error_banner(ctx):
    """Clearing the screen must not hide an app failure: name any banner and fail the cell."""
    banners = ctx.app_error_banners()
    ctx.expect(not banners, 'put.gd error banner in this flow: ' + ' | '.join(banners))


def _clipboard_reader(scope):
    from ..fixtures.clipboard import tool
    wayland = scope.ctx.profile['session'] == 'wayland'
    executable = tool(scope, 'wl-paste' if wayland else 'xclip')
    return [executable, '--no-newline', '--type'] if wayland else [executable, '-selection', 'clipboard', '-out', '-target']


def _clipboard_bytes(scope, mime):
    # Binary data stays in memory until the synthetic image is retained. Neither
    # failed readers' stderr nor clipboard text enters evidence/command output.
    # Match ctx.clipboard_text's text selector: GNOME advertises only the
    # UTF-8-qualified MIME; X11 managers may retain only UTF8_STRING.
    selection = ('text' if scope.ctx.profile['session'] == 'wayland' else 'UTF8_STRING') if mime == 'text/plain' else mime
    result = scope.json('''import base64,json,subprocess
try:
 reply=subprocess.run(READ,capture_output=True,timeout=3)
 assert len(reply.stdout)<=32*1024*1024
 print(json.dumps({'available':reply.returncode==0,'data':base64.b64encode(reply.stdout).decode() if reply.returncode==0 else ''}))
except subprocess.TimeoutExpired:print(json.dumps({'timeout':True}))
'''.replace('READ', repr(_clipboard_reader(scope) + [selection])))
    if result.get('timeout'):
        raise RecipeBlocked('independent desktop clipboard reader timed out')
    return base64.b64decode(result['data']) if result['available'] else None


def _auto_copy(ctx, scope, detail):
    wanted = detail['receipt']['directUrl'].encode('utf-8')
    ctx.wait(lambda: _clipboard_bytes(scope, 'text/plain') == wanted,
             'auto-copy desktop clipboard equals exact uploaded URL without a copy click')
    ctx.note('auto_copy_exact_link_count=1; independent desktop clipboard reader; no copy click')


def _payload(ctx, path, kind, digest):
    selectors._retain(ctx, path, kind)
    saved = ctx.out.with_name(ctx.out.name + '-functional') / (digest + '.' + kind)
    data = saved.read_bytes()
    ctx.expect(hashlib.sha256(data).hexdigest() == digest, 'retained result has verified SHA-256')
    return data


def _object(scope, service, detail, *, absent=False):
    """Independent HTTP GET, confined to this fixture's exact loopback endpoint."""
    url = detail['receipt']['directUrl']
    parsed, endpoint = urlsplit(url), urlsplit(service.endpoint)
    scope.ctx.expect((parsed.scheme, parsed.hostname, parsed.port) == (endpoint.scheme, '127.0.0.1', endpoint.port),
                     'object verification cannot contact a live provider')
    local = detail['local']['path']
    result = scope.json('''import hashlib,json,urllib.request,urllib.error
from pathlib import Path
p=Path(LOCAL);assert p.resolve(strict=True).is_relative_to(Path(ROOT))
digest=hashlib.sha256(p.read_bytes()).hexdigest()
try:
 with urllib.request.urlopen(URL,timeout=10) as response:
  data=response.read(32*1024*1024+1);assert len(data)<=32*1024*1024
  result={'status':response.status,'sha256':hashlib.sha256(data).hexdigest()}
except urllib.error.HTTPError as error:result={'status':error.code}
print(json.dumps(dict(result,local_sha256=digest)))
'''.replace('LOCAL', repr(local)).replace('ROOT', repr(scope.ctx.target.root)).replace('URL', repr(url)))
    scope.ctx.expect(result['status'] == (404 if absent else 200), 'object no longer resolves' if absent else 'uploaded object exists')
    if not absent:
        scope.ctx.expect(result['sha256'] == result['local_sha256'], 'uploaded SHA-256 equals locally saved file')
        scope.ctx.note('uploaded/local sha256=' + result['sha256'])
    return result['local_sha256']


def _complete(scope, service, oid, kind='png'):
    ctx = scope.ctx
    ctx.note('operationId=' + oid)
    def terminal():
        op = ctx.call('operation.inspect', {'id': oid})
        return op if op['state'] in ('completed', 'failed', 'partial', 'cancelled') else None
    op = ctx.wait(terminal, 'publication settled', timeout=120)
    _frame(ctx, 'publication-result')
    ctx.expect(op['state'] == 'completed', 'publication completed: ' + op['state'])
    records = ctx.wait(lambda: [r for r in ctx.call('history.list', {'limit': 100})['records']
                               if r.get('operationId') == oid], 'durable result row')
    ctx.expect(len(records) == 1, 'one result has one durable history row')
    detail = ctx.call('history.detail', {'id': records[0]['id']})
    ctx.note('historyId=' + detail['id'])
    ctx.expect(detail['uploadStatus'] == 'uploaded' and detail['local']['status'] == 'saved', 'remote and local writes confirmed')
    digest = _object(scope, service, detail)
    return detail, digest if kind is None else _payload(ctx, detail['local']['path'], kind, digest)


def _pattern(ctx):
    scene = ctx.fixture('selector-desktop')
    scene.command('freeze')
    scene.command('raise')
    previous = ctx.profile.get('windows', {})
    ctx.profile['windows'] = {**previous, 'outcome-pattern': {'title': '^putgd synthetic fixture$'}}
    ctx._fixture_manager.scope.defer('pattern role', lambda: ctx.profile.__setitem__('windows', previous))
    ctx.focus('outcome-pattern', raise_window=False)
    ctx.expect(ctx.geometry('outcome-pattern').get('scale', 1) == 1, 'pixel-exact oracle requires scale 1; no implicit scaling tolerance')
    # Wait for a genuinely frozen frame, after freeze/raise have been presented.
    last = [None]
    def stable():
        current = ctx.target.capture_image()
        same = last[0] is not None and pixels_equal(last[0], current)
        last[0] = current
        return current if same else None
    image = ctx.wait(stable, 'frozen independent pattern frame', interval=.5)
    # A banner can arrive just after a clear, so try as often as the input guard does.
    for _ in range(3):
        if pattern_visible(image, scene.rect) or not ctx._try_clear_screen(above=ctx.geometry('outcome-pattern').get('window_id')):
            break
        last[0] = None
        image = ctx.wait(stable, 'frozen pattern frame after clearing the screen', interval=.5)
    if not pattern_visible(image, scene.rect):
        from ..receipts import write_json
        layout = ctx._probe('layout', {'compositor': ctx.profile.get('compositor')})
        if ctx.profile.get('session') == 'x11':
            ids = [str(w['id']) for w in layout['windows']]
            result = ctx.shell("python3 - <<'CLASSES'\nimport json,subprocess\n"+
                "ids="+repr(ids)+"\nprint(json.dumps({wid:subprocess.run(['xprop','-id',wid,'WM_CLASS'],capture_output=True,text=True).stdout.strip() for wid in ids}))\nCLASSES")
            ctx.expect(result['returncode'] == 0, 'pattern obstruction classes read')
            classes = json.loads(result['stdout'])
            for window in layout['windows']:
                window['class'] = classes.get(str(window['id']), '')
        layout['pattern_rect'] = list(scene.rect)
        Image, ImageChops, _ = image_modules()
        background = image.convert('RGB').copy()
        x, y, w, h = scene.rect
        background.paste((255, 0, 255), (x, y, x+w, y+h))
        layout['outside_pattern_difference_bounds'] = ImageChops.difference(
            background, Image.new('RGB', image.size, (255, 0, 255))).getbbox()
        colors = image.crop((x, y, x+w, y+h)).convert('RGB').getcolors(4)
        layout['video_color_count'] = len(colors) if colors is not None else '>4'
        write_json(ctx.out/'pattern-occlusion.json', layout, redactor=ctx.evidence.redactor)
        ctx.evidence.frame(image, ctx.out/'frames/pattern-occlusion.png')
    ctx.expect(pattern_visible(image, scene.rect), 'known fullscreen pattern covers the chosen monitor without foreign UI')
    _frame(ctx, 'independent-frozen-pattern')
    return scene, image


def _scene_proof(ctx, data, **oracle):
    # Bind only a successful local fixture oracle to the retained bytes.
    # This alone never clears a frame for archival.
    key = hashlib.sha256(data).hexdigest()
    path = ctx.out.with_name(ctx.out.name+'-functional')/(key+'.scene.json')
    proof = dict(schema=1, sha256=key, scene='smpte75-clock', controls='independent-review-required',
                 source='guest-region', **oracle)
    with os.fdopen(os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600), 'w') as stream:
        json.dump(proof, stream)
    ctx.note('Scene proof sha256='+hashlib.sha256(path.read_bytes()).hexdigest())


def _capture(ctx, scope, service, kind):
    if kind == 'region':
        _clipboard_reader(scope)  # Missing tools are infrastructure, before capture.
    scene, oracle = _pattern(ctx)
    with selectors._portal_scope(ctx):
        if kind == 'region':
            x, y, w, h = scene.rect
            rect = (x + 20, y + 20, x + w - 20, y + h - 20)
            oid = selectors._open_region(ctx, accessible=False)
            ctx.drag(rect[:2], rect[2:])
            expected = oracle.crop(rect)
        else:
            # The active fullscreen pattern is the exact window/monitor oracle.
            ctx.focus('outcome-pattern', raise_window=False)
            ctx.click_at(scene.rect[0] + 10, scene.rect[1] + 10)
            before = {o['id'] for o in ctx.call('operation.recent')['operations']}
            shortcut = ctx.call('settings.get')['document']['actions'][kind]['shortcut']
            ctx.expect(bool(shortcut), 'capture has a real keyboard shortcut')
            ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings'].get(kind, {}).get('bound'),
                     'native capture shortcut bound')
            ctx.keys(shortcut)
            fresh = ctx.wait(lambda: [o for o in ctx.call('operation.recent')['operations'] if o['id'] not in before], 'shortcut capture accepted')
            ctx.expect(len(fresh) == 1, 'shortcut created exactly one operation')
            oid = fresh[0]['id']
            expected = oracle
        detail, data = _complete(scope, service, oid)
        if kind == 'region':
            _auto_copy(ctx, scope, detail)
    Image, _, _ = image_modules()
    actual = Image.open(io.BytesIO(data))
    ctx.expect(pixels_equal(actual, expected), kind + ' pixels equal independent frozen pattern (tolerance=0)')
    if kind == 'region' and ctx.out.name.startswith('region_upload-'):
        _scene_proof(ctx, data, pixelOracle=True)
    ctx.note('pixel oracle: ' + str(actual.size) + ', tolerance=0')
    return detail


@recipe('region.to-upload', 'region.drag', desktop_drawn=True, timeout=300)
def region_upload(ctx):
    with _lane(ctx) as (scope, service):
        _capture(ctx, scope, service, 'region')


@recipe('region.to-upload', desktop_drawn=True, timeout=300)
def auto_copy(ctx):
    with _lane(ctx) as (scope, service):
        _capture(ctx, scope, service, 'region')


@recipe('shell.command-upload-clipboard', desktop_drawn=True, timeout=420)
def upload_clipboard(ctx):
    from ..fixtures.clipboard import owner
    from ..fixtures.uploads import clipboard_files, track
    with _lane(ctx) as (scope, service):
        # A successful publication's Cinnamon banner covers the next toolbar
        # click. Notification behaviour has its own recipes; keep this private
        # multi-import fixture's real input unobstructed.
        scope.patch({'preferences': {'notifications': False}})
        ctx.note('private clipboard fixture: notifications disabled before publication')
        source = ctx.fixture('image')
        Image, _, _ = image_modules()
        original = Image.new('RGB', (source.width, source.height))
        from tools.lab.lab import FIXTURE_RGB
        for index, color in enumerate(FIXTURE_RGB):
            x, y = index % 2 * 320, index // 2 * 160
            original.paste(color, (x, y, x + 320, y + 160))
        image_digest = history._local_digest(ctx, source.path)
        text = 'putgd Tier 1 clipboard: exact UTF-8 \u2713\nsecond line\n'
        text_path = scope.root + '/source.txt'
        scope.write(text_path, text.encode('utf-8'))
        file_data = b'putgd Tier 1 URI-list file: byte preservation\x00\x01\xff\n'
        file_path = scope.root + '/source-file.bin'
        scope.write(file_path, file_data)
        failures = []
        for kind, mime, path, expected in (
                ('image', 'image/png', source.path, image_digest),
                ('file', 'text/uri-list', file_path, hashlib.sha256(file_data).hexdigest()),
                ('text', 'text/plain', text_path, hashlib.sha256(text.encode('utf-8')).hexdigest())):
            try:
                if kind == 'file':
                    clipboard_files(scope, [path])
                else:
                    owner(scope, path, mime, name=kind+'-clipboard')
                ctx.view('ui.show', {'view': 'history'})
                before = {o['id'] for o in ctx.call('operation.recent')['operations']}
                _frame(ctx, 'clipboard-'+kind+'-before-upload')
                history._click_history_node(ctx, history._command_control('clipboard'))
                oid = history._new_operation(ctx, before, 'clipboard')['id']
                track(scope, 'operation.cancel', oid)
                detail, data = _complete(scope, service, oid, 'png' if kind == 'image' else None)
                actual = hashlib.sha256(data).hexdigest() if kind == 'image' else data
                ctx.note('clipboard_'+kind+'_source_sha256='+expected+'; uploaded_sha256='+actual)
                _auto_copy(ctx, scope, detail)
                if kind == 'image':
                    try:
                        decoded = Image.open(io.BytesIO(data))
                        decoded.load()
                    except (OSError, ValueError) as error:
                        raise RecipeFailed('uploaded clipboard image is not a decodable PNG') from error
                    ctx.expect(decoded.format == 'PNG' and pixels_equal(decoded, original),
                               'uploaded clipboard image dimensions and RGBA pixels equal independent source (tolerance=0)')
                    ctx.note('clipboard_image_rgba_sha256='+hashlib.sha256(decoded.convert('RGBA').tobytes()).hexdigest()
                             +'; PNG re-encode informational='+str(actual != expected))
                else:
                    ctx.expect(actual == expected, 'uploaded clipboard '+kind+' SHA-256 equals independent source bytes')
                ctx.note('upload_clipboard_'+kind+('_pixels_match_count=1' if kind == 'image' else '_hash_match_count=1'))
            except RecipeFailed as error:
                failures.append(str(error))
                ctx.note(kind+' clipboard oracle failed: '+str(error))
        ctx.expect(not failures, '; '.join(failures))


@recipe('history.inspector-more', desktop_drawn=True, timeout=300)
def copy_image(ctx):
    from ..fixtures.clipboard import owner
    with _lane(ctx) as (scope, service):
        scope.patch({'preferences': {'notifications': False}})
        _clipboard_reader(scope)
        detail, data = _complete(scope, service, ctx.fixture('upload').operation_id)
        # Replace any earlier image with a text-only source so stale pixels
        # cannot satisfy the oracle if History's copy action is broken.
        sentinel = scope.root + '/text-only'
        scope.write(sentinel, b'putgd synthetic text-only clipboard')
        owner(scope, sentinel, 'text/plain', name='copy-image-sentinel')
        _history(ctx, detail)
        ctx.click('historyInspectorMore', window='history')
        history._wait_menu(ctx, 'Copy image')
        ctx.click('text:Copy image', window='historyRowMenu')
        copied = ctx.wait(lambda: _clipboard_bytes(scope, 'image/png'), 'History Copy image offers desktop image/png')
        Image, _, _ = image_modules()
        try:
            actual, expected = Image.open(io.BytesIO(copied)), Image.open(io.BytesIO(data))
            ctx.expect(actual.format == 'PNG' and pixels_equal(actual, expected), 'desktop image/png pixels equal retained original (tolerance=0)')
        except (OSError, ValueError) as error:
            raise RecipeFailed('desktop image/png is not a decodable PNG') from error
        ctx.note('copy_image_exact_pixels_count=1; independent desktop image/png reader')
        _frame(ctx, 'copy-image-exact-pixels')


def _clipboard_handlers(scope):
    # Query only metadata: known process names, bus owner and ICCCM manager.
    return scope.json('''import ctypes,ctypes.util,json,os
from pathlib import Path
import dbus
names={'klipper','plasmashell','gnome-shell','cinnamon','csd-clipboard','gsd-clipboard','copyq','clipit','parcellite','xfce4-clipman','diodon','gpaste-daemon'}
processes=[]
for p in Path('/proc').iterdir():
 try:
  if p.name.isdigit() and p.stat().st_uid==os.getuid():
   name=(p/'comm').read_text().strip()
   if name in names:processes.append({'name':name,'pid':int(p.name)})
 except OSError:pass
bus=dbus.SessionBus()
klipper=str(bus.get_name_owner('org.kde.klipper')) if bus.name_has_owner('org.kde.klipper') else None
manager=None
if __X11__:
 lib=ctypes.CDLL(ctypes.util.find_library('X11'))
 lib.XOpenDisplay.argtypes=[ctypes.c_char_p];lib.XOpenDisplay.restype=ctypes.c_void_p
 lib.XInternAtom.argtypes=[ctypes.c_void_p,ctypes.c_char_p,ctypes.c_int];lib.XInternAtom.restype=ctypes.c_ulong
 lib.XGetSelectionOwner.argtypes=[ctypes.c_void_p,ctypes.c_ulong];lib.XGetSelectionOwner.restype=ctypes.c_ulong
 lib.XCloseDisplay.argtypes=[ctypes.c_void_p]
 display=lib.XOpenDisplay(None);assert display
 try:manager=int(lib.XGetSelectionOwner(display,lib.XInternAtom(display,b'CLIPBOARD_MANAGER',False)))
 finally:lib.XCloseDisplay(display)
print(json.dumps({'processes':processes,'klipperBusOwner':klipper,'x11ManagerWindow':manager}))
'''.replace('__X11__', repr(scope.ctx.profile['session'] == 'x11')))


@recipe('tray.menu-quit', 'cli.launcher-background', desktop_drawn=True, timeout=360)
def survives_exit(ctx):
    from ..fixtures.resident import lifecycle
    with _lane(ctx) as (scope, service):
        resident = lifecycle(ctx._fixture_manager.scope)
        handlers = _clipboard_handlers(scope)
        ctx.note('clipboard_handlers='+json.dumps(handlers, sort_keys=True))
        detail = _capture(ctx, scope, service, 'region')
        wanted = detail['receipt']['directUrl'].encode('utf-8')
        resident.quit()  # Production CLI Quit, never terminate/kill the owner.
        ctx.wait(resident.stopped, 'private resident quit and released socket', timeout=30)
        started = time.monotonic()
        ctx.wait(lambda: time.monotonic()-started >= 2, 'two seconds after Quit', timeout=4)
        after = _clipboard_bytes(scope, 'text/plain')
        expected_loss = (ctx.profile['session'] == 'x11' and handlers['x11ManagerWindow'] == 0
                         and not handlers['klipperBusOwner']
                         and not any(p['name'] in ('klipper', 'copyq', 'clipit', 'parcellite', 'xfce4-clipman', 'diodon', 'gpaste-daemon')
                                     for p in handlers['processes'])
                         and after in (None, b''))
        ctx.expect(after == wanted or expected_loss, 'clipboard retains exact auto-copied URL two seconds after Quit')
        _frame(ctx, 'clipboard-after-quit')
        resident.launch()
        started = time.monotonic()
        ctx.wait(lambda: time.monotonic()-started >= 2, 'two seconds after restart', timeout=4)
        ctx.expect(_clipboard_bytes(scope, 'text/plain') == after, 'restart does not clobber desktop clipboard')
        _frame(ctx, 'clipboard-after-restart')
        if expected_loss:
            ctx.blocked('Expected X11 clipboard loss without CLIPBOARD_MANAGER; docs/desktops/cinnamon.md: '
                        'resident must continue running to serve clipboard results. Restart preserved empty clipboard.')
        if handlers['klipperBusOwner']:
            handler = 'KDE Klipper (org.kde.klipper); text re-ownership is allowed'
        elif any(p['name'] == 'gnome-shell' for p in handlers['processes']):
            handler = 'GNOME Shell / Mutter clipboard handling'
        else:
            handler = 'X11 CLIPBOARD_MANAGER window '+str(handlers['x11ManagerWindow'])
            managers = [p['name'] for p in handlers['processes'] if p['name'] in
                        ('csd-clipboard', 'gsd-clipboard', 'copyq', 'clipit', 'parcellite', 'xfce4-clipman', 'diodon', 'gpaste-daemon')]
            handler += '; detected managers='+','.join(managers)
        ctx.note('survives_exit_exact_link_count=1; persistence_handler='+handler)


@recipe('shell.command-capture-window', 'shell.command-capture-desktop', desktop_drawn=True, timeout=360)
def window_desktop(ctx):
    with _lane(ctx) as (scope, service):
        for kind in ('window', 'desktop'):
            _capture(ctx, scope, service, kind)


def _measure(ctx, helper, path):
    reply = ctx.shell(shlex.quote(helper) + ' --motion ' + shlex.quote(path) + ' 8')
    match = re.search(r'motion=([\d.]+) compared=(\d+) samples=8 durationMs=(\d+) size=640x320', reply.get('stdout', ''))
    ctx.expect(reply['returncode'] == 0 and match is not None and int(match[2]) >= 6, 'real 640x320 clip decoded for motion and duration')
    score, duration = float(match[1]), int(match[3])
    ctx.expect(4000 <= duration <= 30000, 'decoded file duration in declared 4–30 second range')
    return score, duration


def _clip(ctx, scene, frozen):
    scene.command('freeze' if frozen else 'resume')
    scene.command('raise')
    # Tier 1 prepares the known source rectangle, then drives the actual bar
    # and explicit Upload. Recording-selector gestures belong to Tier 2.
    rid = selectors._open_record(ctx, rect=scene.rect)
    ctx.expect(selectors._inspect(ctx, rid)['target']['rect'] == scene.rect, 'recording uses the known pattern rectangle')
    try:
        selectors._start(ctx, rid)
        started = time.monotonic()
        ctx.wait(lambda: time.monotonic() - started >= 4.5, 'four seconds of actual capture', timeout=7)
        role = 'bar-handle' if selectors._inspect(ctx, rid).get('overlayPlacement') == 'handle' else 'bar-recording'
        selectors._bar_click(ctx, 'stop', window=role)
        state = selectors._state(ctx, rid, 'reviewing')
        ctx.expect(4_000_000 <= state['durationUs'] <= 30_000_000, 'recording duration in declared 4–30 second range')
        path = scene.output_dir + '/' + rid + '.mp4'
        ctx.call('recording.saveCopy', {'id': rid, 'path': path, 'overwrite': False})
        exported = ctx.wait(lambda: (s if (s := selectors._inspect(ctx, rid)).get('lastExport')
                                    and s['lastExport'].get('path') == path
                                    and s['lastExport'].get('status') in ('saved', 'failed') else None),
                            'clip exported', timeout=60)
        ctx.expect(exported['lastExport']['status'] == 'saved', 'clip export succeeded')
        score, duration = _measure(ctx, scene.record_helper, path)
        selectors._retain(ctx, path, 'mp4')
        ctx.note(('frozen' if frozen else 'moving') + f' clip motion={score}, durationMs={duration}')
        return rid, score
    except BaseException:
        selectors._cancel_record(ctx, rid)
        raise


@recipe('review.upload', desktop_drawn=True, timeout=480)
def recording_upload(ctx):
    with _lane(ctx) as (scope, service), selectors._portal_scope(ctx):
        ctx.expect(not ctx.call('recording.capabilities').get('active'), 'private recording session starts idle')
        def cleanup():
            active = ctx.call('recording.capabilities').get('active')
            if active:
                selectors._cancel_record(ctx, active)
        scope.defer('owned active recording', cleanup, priority=100)
        scene = ctx.fixture('selector-desktop')
        frozen, control = _clip(ctx, scene, True)
        selectors._cancel_record(ctx, frozen)
        ctx.expect(control <= 1.0, 'frozen control contains no motion')
        moving, score = _clip(ctx, scene, False)
        try:
            ctx.expect(score > max(1.0, control + 1.0), 'moving clip beats frozen control by >1.0')
            _frame(ctx, 'recording-private-review')
            ctx.click('upload', window='review')
            detail, data = _complete(scope, service, moving, 'mp4')
            uploaded_score, duration = _measure(ctx, scene.record_helper, detail['local']['path'])
            ctx.expect(uploaded_score > max(1.0, control + 1.0), 'exact uploaded clip beats frozen control by >1.0')
            _scene_proof(ctx, data, motionVerified=True)
            ctx.note(f'uploaded clip motion={uploaded_score}, durationMs={duration}, frozen={control}')
        finally:
            selectors._cancel_record(ctx, moving)


@recipe('editor.upload', 'editor.mouse-draw', 'editor.text-typing', desktop_drawn=True, timeout=360)
def edit_upload(ctx):
    with _lane(ctx) as (scope, service), editor._session(ctx) as oid:
        for kind, start, end in (('arrow', (30, 30), (250, 90)), ('rectangle', (350, 30), (590, 110)),
                                 ('text', (40, 220), None), ('redact', (360, 190), (550, 280))):
            editor._tool(ctx, oid, kind)
            if end:
                ctx.drag(editor._point(ctx, oid, *start), editor._point(ctx, oid, *end))
            else:
                ctx.click_at(*editor._point(ctx, oid, *start))
                ctx.wait(lambda: editor._inspect(ctx, oid)['view']['editingText'], 'mouse text anchor opened')
                ctx.type_text('Tier 1')
                ctx.keys('Return')
        shapes = editor._inspect(ctx, oid)['shapes']
        ctx.expect([s['kind'] for s in shapes] == ['arrow', 'rectangle', 'text', 'redact'], 'four real mouse marks exist')
        ctx.expect(shapes[2]['text'] == 'Tier 1', 'mouse-placed text contains the typed label')
        _frame(ctx, 'four-marks-before-upload')
        ctx.click('editorUpload', window='editor')
        _, data = _complete(scope, service, oid)
        Image, _, _ = image_modules()
        original = Image.new('RGB', (640, 320))
        from tools.lab.lab import FIXTURE_RGB
        for i, color in enumerate(FIXTURE_RGB):
            x, y = (i % 2) * 320, (i // 2) * 160
            original.paste(color, (x, y, x + 320, y + 160))
        ctx.expect(edited_pixels(Image.open(io.BytesIO(data)), original), 'solid redaction and annotations occupy the drawn image coordinates')


# Bijection of the 16 hex digits onto visually distinct lowercase characters
# (no 0/1/5/6/8/9/b/c/e/g/i/j/l/n/o/q/s/u/v/z lookalike pairs) so drawn-file OCR stays exact.
_FILE_TAG_ALPHABET = str.maketrans('0123456789abcdef', 'hk234mp7rwatxdyf')

# Directional monospace OCR lookalikes used only as a bounded fallback when exact
# matching misses a drawn filename (e.g. Folio's slashed zero '0' read as 'o'/'d').
_OCR_LOOKALIKES = {
    '0': frozenset('0oOdDe689bB'),
    '5': frozenset('5sS'),
    '1': frozenset('1lIi'),
    'w': frozenset('wuv'),
}

# Dark-theme luminance transfer curves (background floor, foreground span):
# (60, 100) gives blue/colored selected rows (L~51 bg, L~159 fg) crisp black-on-white
# contrast; (80, 120) uses lighter strokes that keep tight glyphs open when needed.
_DARK_FILE_CURVES = ((60, 100), (80, 120))


def _file_manager_window(ctx, scope, manager, count=1, pictures=()):
    """The desktop's own file manager, in the private family, on `count` synthetic files, or on PICTURES (PNG bytes).

    A running one must go first, as the notice's restart does: a plugin loads
    only at start, and it would run the entry outside the private family.
    Returns the first file's name and the SHA-256 of every file, by name.
    """
    label = 'fm-' + scope.token[:8].translate(_FILE_TAG_ALPHABET)
    digests = {}
    for index in range(len(pictures) or count):
        name = label + ('.txt' if count == 1 else '-' + str(index + 1) + '.txt')
        if pictures:
            name = label + '-' + str(index + 1) + '.png'
        data = pictures[index] if pictures else ('putgd file manager upload ' + scope.token + ' ' + str(index + 1) + '\n').encode()
        scope.write(scope.root + '/' + label + '/' + name, data)
        digests[name] = hashlib.sha256(data).hexdigest()
    name = sorted(digests)[0]
    if manager.get('quit'):
        ctx.shell(shlex.join(manager['quit']))  # Fails when none is running; the wait decides.
        running = 'pgrep -u "$(id -u)" -x ' + shlex.quote(manager['process'])
        ctx.wait(lambda: ctx.shell(running)['returncode'] == 1, manager['process'] + ' is gone before the restart', timeout=15)
    window = scope.launch(manager['command'] + [scope.root + '/' + label], name='file-manager')
    role = 'outcome-file-manager'
    previous = ctx.profile.get('windows', {})
    ctx.profile['windows'] = {**previous, role: {'title': re.escape(label), **manager.get('window', {})}}
    scope.defer('file manager input role', lambda: ctx.profile.__setitem__('windows', previous))
    history._wait_window(ctx, role)
    ctx.focus(role, raise_window=False)
    # Some icon views export no file bounds; their list views do.
    if manager.get('view_keys'):
        ctx.keys(*manager['view_keys'])
    return role, name, digests, window


def _show_banners(ctx, scope):
    """Nightly GNOME guests turn banners off; this flow asserts one, so turn them on for it. Returns what turns them off before the check ends."""
    native = 'XDG_CONFIG_HOME="$HOME/.config" XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" gsettings '
    key = ' org.gnome.desktop.notifications show-banners'
    turn = lambda value, **more: ctx.shell(native + 'set' + key + ' ' + value, **more)
    before = ctx.shell(native + 'get' + key)['stdout'].strip()
    if before == 'false':
        ctx.expect(turn('true')['returncode'] == 0, 'GNOME banners turned on')
        scope.defer('GNOME banners', lambda: turn('false', cleanup=True))

    def off():
        if before == 'true':
            scope.defer('GNOME banners', lambda: turn('true', cleanup=True))
        ctx.expect(turn('false')['returncode'] == 0, 'GNOME banners turned off')
    return off


def _head_scale(ctx, box):
    return 1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1)


def _node_point(ctx, role, node):
    """A point on a live node, toward its start, as head pixels.

    A list view's row runs past the file name, and past it is empty space to Nemo.
    """
    box = ctx.geometry(role)
    x, y, width, height = node['rect']
    point = (x + min(width / 2, 2 * height), y + height / 2)
    ctx.expect(min(width, height) > 0 and node.get('coordinate_space') != 'window-relative',
               'file manager node has desktop bounds')
    scale = _head_scale(ctx, box)
    return box, tuple(round((value - box.get(origin, 0)) * scale) for value, origin in zip(point, ('screen_x', 'screen_y')))


def _tsv_words(tsv):
    """Yield (token, (left, top, width, height)) for every valid non-empty word box in TSV."""
    for row in tsv.splitlines()[1:]:
        columns = row.split('\t')
        if len(columns) != 12:
            continue
        token = columns[11].strip()
        if not token:
            continue
        try:
            left, top, width, height = map(int, columns[6:10])
        except ValueError:
            continue
        if width > 0 and height > 0:
            yield token, (left, top, width, height)


def _box_center(box):
    left, top, width, height = box
    return left + width // 2, top + height // 2


def _boxes_overlap(first, second):
    l1, t1, w1, h1 = first
    l2, t2, w2, h2 = second
    return l1 < l2 + w2 and l2 < l1 + w1 and t1 < t2 + h2 and t2 < t1 + h1


def _drawn_file_match(token, word):
    """True when `token` matches `word` allowing only bounded directional monospace lookalikes."""
    if len(token) != len(word):
        return False
    dot = word.rfind('.')
    stem_len = dot if dot > 0 else len(word)
    if token[stem_len:] != word[stem_len:]:
        return False
    mismatches = 0
    for expected, actual in zip(word[:stem_len], token[:stem_len]):
        if actual == expected:
            continue
        if actual not in _OCR_LOOKALIKES.get(expected, ()):
            return False
        mismatches += 1
    exact_stem = stem_len - mismatches
    return exact_stem >= 4 and mismatches <= min(3, stem_len // 3)


def _unique_fuzzy_center(tsvs, word):
    """Return (cx, cy) iff lookalike matches across `tsvs` agree on one drawn token."""
    boxes = []
    for tsv in tsvs:
        hits = [box for token, box in _tsv_words(tsv) if _drawn_file_match(token, word)]
        if len(hits) > 1:
            return None
        boxes.extend(hits)
    if not boxes:
        return None
    if not all(_boxes_overlap(a, b) for index, a in enumerate(boxes) for b in boxes[index + 1:]):
        return None
    return _box_center(boxes[0])


def _exact_word(tsv, word, *, allow_lookalikes=True):
    """(x, y) of a single-word filename token in tesseract's TSV, or None.

    Prefers an exact match; when `allow_lookalikes` is true, falls back to a unique
    bounded directional lookalike match so monospace glyph confusions (such as Folio's
    slashed zero) do not flake while missing, wrong, truncated, or ambiguous tokens
    stay rejected.
    """
    for token, box in _tsv_words(tsv):
        if token == word:
            return _box_center(box)
    return _unique_fuzzy_center([tsv], word) if allow_lookalikes else None


def _prepare_drawn_file(image, *, dark_curve=_DARK_FILE_CURVES[0]):
    """Scale and contrast-normalize a file-manager window crop for Tesseract OCR.

    Returns (prepared_image, is_dark).
    """
    Image, _, _ = image_modules()
    gray = image.convert('L')
    scaled = gray.resize((gray.width * 3, gray.height * 3), Image.Resampling.BICUBIC)
    histogram = scaled.histogram()
    dark = sum(histogram[:128]) >= sum(histogram[128:])
    if not dark:
        return scaled, False
    floor, span = dark_curve
    return scaled.point(lambda v: 255 if v <= floor else max(0, 255 - int((v - floor) * 255 / span))), True


def _drawn_file(ctx, scope, role, name, manager):
    """Read a drawn file row on screen when a file manager exports no row names to AT-SPI (Folio)."""
    box = ctx.geometry(role)
    scale = _head_scale(ctx, box)
    x0, y0 = (round((box[k] - box.get(origin, 0)) * scale) for k, origin in (('x', 'screen_x'), ('y', 'screen_y')))
    w0, h0 = (round(box[k] * scale) for k in ('width', 'height'))
    tag = uuid.uuid4().hex[:8]
    attempts = []
    whitelist = ''.join(sorted(set('abcdefghijklmnopqrstuvwxyz0123456789-._') | set(name)))

    def ocr(prepared):
        stream = io.BytesIO()
        prepared.save(stream, format='PNG')
        attempts.append(None)
        path = scope.root + '/file-' + tag + '-' + str(len(attempts)) + '.png'
        scope.write(path, stream.getvalue())
        read = ctx.shell('tesseract ' + shlex.quote(path) + ' - --psm 6 -c '
                         + shlex.quote('tessedit_char_whitelist=' + whitelist) + ' tsv')
        if read['returncode']:
            ctx.blocked('tesseract could not read the drawn file list')
        return read['stdout']

    def read_file():
        crop = ctx.target.capture_image(box.get('head', 0)).crop((x0, y0, x0 + w0, y0 + h0))
        prepared, dark = _prepare_drawn_file(crop, dark_curve=_DARK_FILE_CURVES[0])
        tsvs = [ocr(prepared)]
        exact = _exact_word(tsvs[0], name, allow_lookalikes=False)
        if exact is not None:
            return exact
        if dark:
            for curve in _DARK_FILE_CURVES[1:]:
                alt, _ = _prepare_drawn_file(crop, dark_curve=curve)
                tsv = ocr(alt)
                exact = _exact_word(tsv, name, allow_lookalikes=False)
                if exact is not None:
                    return exact
                tsvs.append(tsv)
        return _unique_fuzzy_center(tsvs, name)

    line = ctx.wait(read_file, 'the file is visible in ' + manager['process'], timeout=30)
    return box, (x0 + line[0] // 3, y0 + line[1] // 3)


def _right_click_file(ctx, role, name, manager, select_all=False, scope=None):
    if manager.get('files') == 'drawn':
        box, point = _drawn_file(ctx, scope, role, name, manager)
    else:
        # Nautilus adds the file type to the cell's name.
        query = {'owned': True, 'name': glob.escape(name) + '*', 'visible': True, 'showing': True, **manager.get('accessible', {})}
        def files():
            return [n for n in ctx.accessible(query) if n.get('rect') and min(n['rect'][2:]) > 0]
        nodes = ctx.wait(files, 'the file is visible in ' + manager['process'], timeout=30)
        # A row and its label both name the file; the smallest is on the name itself.
        node = min(nodes, key=lambda n: n['rect'][2] * n['rect'][3])
        box, point = _node_point(ctx, role, node)
    ctx.focus(role, raise_window=False)
    if select_all:
        # The file is listed, so the view is ready: select every file in the folder.
        ctx.keys('Ctrl+A')
        ctx.frame('file-manager-selection')
        return box, point
    ctx.click_at(*point, button='right', head=box.get('head', 0))
    return box, point


ENTRY = 'Upload with put.gd'


def _drawn_entry(ctx, scope, box, entry=ENTRY, near=None):
    """GTK4 exports its menu items without names, so read the drawn popup (head pixels).

    Where the compositor lists no popups (Hyprland, labwc), the popover is read
    inside its file manager window, where GTK4 draws it.
    """
    from ..probe import POPUP_WINDOW_TYPES
    if ctx.profile['compositor'].get('kind') in ('hyprctl', 'toplevel-pixels'):
        # The popover opens at the right-click (head pixels): read the window around it.
        scale = _head_scale(ctx, box)
        x0, y0 = (round((box[k] - box.get(origin, 0)) * scale) for k, origin in (('x', 'screen_x'), ('y', 'screen_y')))
        w0, h0 = (round(box[k] * scale) for k in ('width', 'height'))
        if near:
            left, top = max(x0, round(near[0]) - 360), max(y0, round(near[1]) - 300)
            frame = [left, top, min(x0 + w0, round(near[0]) + 360) - left, min(y0 + h0, round(near[1]) + 400) - top]
        else:
            frame = [x0, y0, w0, h0]
        # The input guard compares this rectangle with the click in desktop coordinates.
        rect = [frame[0] / scale + box.get('screen_x', 0), frame[1] / scale + box.get('screen_y', 0),
                frame[2] / scale, frame[3] / scale]
        menu = {'pid': box['pid'], 'frame': frame, 'rect': rect}
    else:
        def popup():
            windows = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
            found = [w for w in windows if w['pid'] == box['pid'] and w.get('type') in POPUP_WINDOW_TYPES]
            return found[0] if len(found) == 1 else None
        menu = ctx.wait(popup, 'the right-click menu is drawn', timeout=15)
    x, y, width, height = menu['frame']
    attempts = []
    def read_menu():
        crop = ctx.target.capture_image(box.get('head', 0)).convert('RGB').crop((x, y, x + width, y + height))
        stream = io.BytesIO()
        crop.resize((width * 2, height * 2)).save(stream, format='PNG')
        attempts.append(None)
        path = scope.root + '/menu-' + re.sub('[^a-z]', '', wanted.lower())[:12] + '-' + str(len(attempts)) + '.png'
        scope.write(path, stream.getvalue())
        read = ctx.shell('tesseract ' + shlex.quote(path) + ' - --psm 6 tsv')
        if read['returncode']:
            ctx.blocked('tesseract could not read the drawn menu')
        return _menu_line(read['stdout'], wanted)
    wanted = entry
    line = ctx.wait(read_menu, wanted + ' is in the right-click menu', timeout=15)
    return menu, (x + line[0] // 2, y + line[1] // 2)


def _menu_line(tsv, entry=ENTRY):
    """(x, y) of the entry's first word in tesseract's TSV, or None."""
    rows = [row.split('\t') for row in tsv.splitlines()[1:]]
    words = [row for row in rows if len(row) == 12 and row[11].strip()]
    wanted = entry.split()
    for index in range(len(words) - len(wanted) + 1):
        group = words[index:index + len(wanted)]
        # The last word only by its start: "put.gd" is the one tesseract can misread.
        if ([w[11] for w in group[:-1]] == wanted[:-1] and group[-1][11].startswith(wanted[-1][:3])
                and len({tuple(w[1:5]) for w in group}) == 1):
            left, top, width, height = map(int, group[0][6:10])
            return left + width // 2, top + height // 2
    return None


def _click_in_popup(ctx, popup, point, box, hover=False):
    ctx._popup = popup
    try:
        (ctx.hover if hover else ctx.click_at)(*point, head=box.get('head', 0))
    finally:
        ctx._popup = None


def _click_menu_entry(ctx, scope, role, manager, clicked=None):
    if manager.get('menu') == 'drawn':
        box = ctx.geometry(role)
        near = clicked[1] if clicked else None
        if manager.get('submenu'):
            # The AppImage's Nautilus entry is a script: Scripts, then the entry.
            menu, point = _drawn_entry(ctx, scope, box, manager['submenu'], near)
            popup = {'pid': menu['pid'], 'rect': menu.get('rect', menu['frame'])}
            _click_in_popup(ctx, popup, point, box)
            if near:
                # The submenu is drawn where its parent was, so the pointer left on the
                # submenu's row can cover an entry's first word and spoil the read (#2144).
                # Back to the right-click: the popover's corner, clear of every label.
                _click_in_popup(ctx, popup, near, box, hover=True)
        menu, point = _drawn_entry(ctx, scope, box, near=near)
        ctx.frame('right-click-menu')
        _click_in_popup(ctx, {'pid': menu['pid'], 'rect': menu.get('rect', menu['frame'])}, point, box)
        return
    query = {'owned': True, 'name': glob.escape(ENTRY), 'visible': True, 'showing': True, 'enabled': True,
             **manager.get('accessible', {})}
    def entries():
        return [n for n in ctx.accessible(query) if n.get('rect') and min(n['rect'][2:]) > 0]
    nodes = ctx.wait(entries, ENTRY + ' is in the right-click menu', timeout=15)
    ctx.frame('right-click-menu')
    ctx.expect(len(nodes) == 1, 'one ' + ENTRY + ' entry in the right-click menu')
    box, point = _node_point(ctx, role, nodes[0])
    _click_in_popup(ctx, nodes[0].get('popup'), point, box)


@recipe('event.file-manager-upload', desktop_drawn=True, timeout=300)
def file_manager_upload(ctx):
    manager = ctx.profile.get('file_manager')
    if not manager:
        ctx.blocked('this desktop declares no file manager')
    # Read before any upload, so a build without its catalog in the checkout blocks with nothing to clean up.
    body = file_manager_notice(ctx)
    with _lane(ctx) as (scope, service):
        _clipboard_reader(scope)
        if manager.get('show_banners'):
            _show_banners(ctx, scope)
        # #2287: several selected files, as a person uploads them: every one uploads and has its own History row.
        role, name, digests, window = _file_manager_window(ctx, scope, manager, FILE_MANAGER_FILES)
        ctx.frame('file-manager-open')
        before = {o['id'] for o in ctx.call('operation.recent')['operations']}
        # Select all, then right-click one of them: every file manager keeps the selection for its menu.
        _right_click_file(ctx, role, name, manager, select_all=True, scope=scope)
        clicked = _right_click_file(ctx, role, name, manager, scope=scope)
        _click_menu_entry(ctx, scope, role, manager, clicked)
        oid = history._new_operation(ctx, before, 'files')['id']
        # The lane copies each link as it finishes (#2289): the notice says so.
        notice = tray._notice(ctx, 'Upload complete', body)
        tray._drawn_notice(ctx, notice)
        ctx.frame('upload-banner')
        details = _complete_files(scope, service, oid, digests)
        _auto_copy_batch(ctx, scope, details)
        ctx.expect(len([n for n in ctx.notifications() if n.get('summary') == 'Upload complete']) == 1, 'one upload banner')
        # GNOME keeps a window opened from elsewhere behind the focused one, so the
        # file manager goes first: the frame must show the rows, not cover them.
        scope.stop(window)
        _history_rows(ctx, details)
        _frame(ctx, 'file-manager-history-row')


FILE_MANAGER_FILES = 3
CHECKOUT = Path(__file__).resolve().parents[4]
TRAY_CATALOG = 'src/strings/en/tray.toml'


def file_manager_notice(ctx):
    """The notice body the tested build says for the lane's links, from that build's English catalog.

    TrayController joins whole catalog sentences with a space: tray.copy.links counts every
    link, then tray.copy.holds_last says the clipboard has the last one. A copied literal went
    stale when #2685 reworded holds_last, and every desktop's right-click cell timed out. The
    driver checkout runs ahead of the published tag it tests, so the catalog is read at the
    commit the resident reports (the worker has fetched it), never from the working tree.
    """
    build = ctx.call('ui.snapshot').get('build') or {}
    commit = str(build.get('gitCommit') or build.get('commit') or '')
    if not re.fullmatch('[0-9a-f]{40}', commit):
        raise RecipeBlocked('the resident reports no exact commit to read its notice wording from')
    try:
        text = subprocess.run(['git', '-C', str(CHECKOUT), 'show', commit + ':' + TRAY_CATALOG],
                              capture_output=True, text=True, check=True, timeout=120).stdout
    except (OSError, subprocess.SubprocessError) as error:
        if not (CHECKOUT / '.git').exists():
            # A copy of the checks on a machine has no history. Its own catalog may be newer than the build: then the
            # words differ and this check fails, but it can't pass with wrong ones.
            return _links_notice((CHECKOUT / TRAY_CATALOG).read_text(encoding='utf-8'))
        raise RecipeBlocked('the tested build ' + commit[:12] + ' has no string catalog in the driver checkout') from error
    return _links_notice(text)


def _links_notice(text):
    copy = tomllib.loads(text)['tray']['copy']
    return copy['links']['text'].replace('%{count}', str(FILE_MANAGER_FILES)) + ' ' + copy['holds_last']['text']


def _complete_files(scope, service, oid, digests):
    """One operation of every selected file: each uploaded, each its own durable record, each the exact bytes."""
    ctx = scope.ctx
    ctx.note('operationId=' + oid)
    def terminal():
        op = ctx.call('operation.inspect', {'id': oid})
        return op if op['state'] in ('completed', 'failed', 'partial', 'cancelled') else None
    op = ctx.wait(terminal, 'publication settled', timeout=120)
    _frame(ctx, 'publication-result')
    ctx.expect(op['state'] == 'completed', 'publication completed: ' + op['state'])
    ctx.expect(len(op['items']) == len(digests), str(len(digests)) + ' selected files make ' + str(len(digests)) + ' uploads')
    def stored():
        rows = [r for r in ctx.call('history.list', {'limit': 100})['records'] if r.get('operationId') == oid]
        return rows if len(rows) == len(digests) else None
    records = ctx.wait(stored, str(len(digests)) + ' durable result records')
    details, uploaded = [], {}
    for record in records:
        detail = ctx.call('history.detail', {'id': record['id']})
        ctx.note('historyId=' + detail['id'] + ' name=' + detail['name'])
        ctx.expect(detail['uploadStatus'] == 'uploaded' and detail['local']['status'] == 'saved',
                   'remote and local writes confirmed for ' + detail['name'])
        uploaded[detail['name']] = _object(scope, service, detail)
        details.append(detail)
    ctx.expect(uploaded == digests, 'every uploaded object SHA-256 equals its right-clicked file, by name')
    return details


def _auto_copy_batch(ctx, scope, details):
    """Copy each link as it finishes (the lane's setting, #2289): the clipboard ends with one of this upload's links, never a joined list."""
    links = [d['receipt']['directUrl'] for d in details]
    def copied():
        text = (_clipboard_bytes(scope, 'text/plain') or b'').decode('utf-8', 'replace').strip()
        return text if text in links else None
    link = ctx.wait(copied, 'auto-copy desktop clipboard holds exactly one of this upload\'s links, copied on its own, without a copy click')
    ctx.note('auto_copy_last_link_index=' + str(links.index(link)) + ' of ' + str(len(links)) + '; independent desktop clipboard reader; no copy click')


def _history_rows(ctx, details):
    """History lists each uploaded file as its own row (#2287): selecting the files selects as many rows."""
    ctx.view('ui.show', {'view': 'history'})
    ids = sorted(d['id'] for d in details)
    state = ctx.view('ui.history', {'action': 'select', 'ids': ids})
    ctx.expect(sorted(state['selectedIds']) == ids, 'History contains and selects every uploaded file')
    rows = (state.get('selectionSummary') or {}).get('items', 1)
    ctx.expect(rows == len(ids), str(len(ids)) + ' uploaded files are ' + str(len(ids)) + ' History rows, not ' + str(rows))


def _history(ctx, detail):
    ctx.view('ui.show', {'view': 'history'})
    state = ctx.view('ui.history', {'action': 'select', 'ids': [detail['id']]})
    ctx.expect(state['selectedIds'] == [detail['id']], 'History contains and selects the exact uploaded row')
    ctx.view('ui.history', {'action': 'openDetails'})


@recipe('history.copy-link', 'history.open-link', desktop_drawn=True, timeout=300)
def link_browser(ctx):
    with _lane(ctx) as (scope, service):
        detail, _ = _complete(scope, service, ctx.fixture('upload').operation_id)
        with default_browser(ctx, 'firefox') as browser:
            previous = ctx.profile.get('windows', {})
            ctx.profile['windows'] = {**previous, 'outcome-browser': {'title': '.*Firefox.*'}}
            scope.defer('browser input role', lambda: ctx.profile.__setitem__('windows', previous))
            _history(ctx, detail)
            ctx.click('copyHistoryLink', window='history')
            ctx.wait(lambda: ctx.clipboard_text() == detail['receipt']['directUrl'], 'copied link equals uploaded object URL')
            ctx.click('windowClose', window='history')
            if ctx.profile.get('focus', {}).get('raise_browser'):
                # Hyprland gives focus back to the last focused tiled window, not the fullscreen
                # kiosk under it, and ignores Firefox's own activation request.
                ctx.focus('outcome-browser', raise_window=True)
            def paste():
                # The helper proves the private blank kiosk's foreground first;
                # bind keyboard input through the normal owned-window guard.
                try:
                    ctx.focus('outcome-browser', raise_window=False)
                except RecipeBlocked:
                    # Local-only metadata diagnosis. Never emit argv, profile
                    # bytes, environment values, page text or a share URL.
                    try:
                        proof=scope.json('''import json,os
from pathlib import Path
s=json.loads((Path(DIRECTORY)/'transaction.json').read_text());p=Path('/proc')/str(s['pid'])
result={'pid':s['pid'],'processPresent':p.exists(),'environmentReadable':False,'runtimeMatches':False}
try:
 env=(p/'environ').read_bytes().split(b'\\0');result['environmentReadable']=True
 result['runtimeMatches']=('XDG_RUNTIME_DIR='+os.environ['XDG_RUNTIME_DIR']).encode() in env
except OSError:pass
print(json.dumps(result))
'''.replace('DIRECTORY', repr(browser.state['directory'])))
                        query={'pid':proof['pid']}
                        if ctx.profile.get('session')=='x11':query['owned']=False
                        rows=[r for r in ctx._probe('windows',query) if r.get('pid')==proof['pid']]
                        proof.update(accessibleWindows=len(rows),ownedAccessibleWindows=
                                     sum(bool(r['owned']) for r in rows) if all('owned' in r for r in rows) else None)
                        ctx.note('private Firefox observation: '+json.dumps(proof,sort_keys=True))
                    except Exception as error:
                        ctx.note('private Firefox metadata unavailable: '+type(error).__name__)
                    raise
                ctx.keys('Ctrl+L', 'Ctrl+V', 'Return')
            result = open_and_verify(ctx, paste,
                                     {'kind': 's3', 'name': detail['name'], 'preview': True, 'url_host': '127.0.0.1'})
            ctx.expect(result['matched'] and result['frames'], 'guarded Firefox shows uploaded image with full-desktop frame')
            if not all(ctx.evidence.frames[f['path']]['visible_pixels'] for f in result['frames']):
                ctx.blocked('Firefox navigation matched, but its required content frame is fully masked', issue=952)



IDLE_SECONDS = 180
IDLE_BUDGET_KB = 40*1024  # Acceptance matrix gate C.
# Matched on mapped basenames. libgdk_pixbuf is not GTK; libcrypto is recorded only. TLS in the
# resident shows as QtNetwork or a Qt TLS backend plugin; libssl alone is excused only by QtCore
# (QTCORE_LIBSSL below).
IDLE_FORBIDDEN = re.compile(r'lib(?:gtk|gdk)-\d|libqgtk3\.so|KDEPlasmaPlatformTheme\d*\.so|libssl\.so|libQt6Network\.so'
                            r'|libq(?:openssl|gnutls|certonly)backend\.so')
# nixpkgs links OpenSSL into QtCore for QCryptographicHash. Its libQt6Core.so.6 names libssl.so.3
# in DT_NEEDED although it uses only libcrypto, so the loader maps libssl into every Qt process
# before main(). The receipt records that as libssl=qtcore-dt-needed; any other libssl stays red.
QTCORE_LIBSSL = 'qtcore-dt-needed'


def elf_needed(data):
    """The DT_NEEDED names in an ELF file's .dynamic section, from its section headers."""
    import struct
    if data[:4] != b'\x7fELF' or data[4] not in (1, 2) or data[5] not in (1, 2):
        return []
    wide, end = data[4] == 2, '<' if data[5] == 1 else '>'
    if wide:
        shoff, = struct.unpack_from(end+'Q', data, 0x28)
        shentsize, shnum = struct.unpack_from(end+'HH', data, 0x3A)
        section, entry = end+'IIQQQQIIQQ', end+'qQ'
    else:
        shoff, = struct.unpack_from(end+'I', data, 0x20)
        shentsize, shnum = struct.unpack_from(end+'HH', data, 0x2E)
        section, entry = end+'IIIIIIIIII', end+'iI'
    headers = [struct.unpack_from(section, data, shoff+i*shentsize) for i in range(shnum)]
    names = []
    for header in headers:
        if header[1] != 6:  # SHT_DYNAMIC
            continue
        offset, size, link = header[4], header[5], header[6]
        strings = headers[link][4]
        for at in range(offset, offset+size, struct.calcsize(entry)):
            tag, value = struct.unpack_from(entry, data, at)
            if tag == 0:
                break
            if tag == 1:  # DT_NEEDED
                names.append(data[strings+value:data.index(b'\0', strings+value)].decode())
    return names


IDLE_READ = r"""import json,os
from pathlib import Path
p=Path('/proc')/str(IDENTITY['pid'])
assert (p/'stat').read_text().split(') ',1)[1].split()[19]==IDENTITY['start']
fields=[line.split(None,5) for line in (p/'maps').read_text().splitlines()]
paths=sorted({f[5] for f in fields if len(f)==6 and f[5].startswith('/')})
names=sorted({path.rsplit('/',1)[-1] for path in paths})
ELF_NEEDED
# The exact QtCore files mapped, each read from its own path.
qtcore=sorted({n for path in paths if path.rsplit('/',1)[-1].startswith('libQt6Core.so')
               for n in elf_needed(Path(path).read_bytes())})
print(json.dumps(dict(rollup=(p/'smaps_rollup').read_text(),names=names,qtcoreNeeded=qtcore,
                      load=os.getloadavg()[0],cpus=os.cpu_count())))
""".replace('ELF_NEEDED', __import__('inspect').getsource(elf_needed))


def idle_summary(reading, host_load, host_cpus):
    """The receipt's flat record of one idle reading; sizes in kB as the kernel gives them."""
    kb = {m[1]: int(m[2]) for m in re.finditer(r'^(Rss|Pss|Private_Clean|Private_Dirty|Swap):\s+(\d+) kB$',
                                               reading['rollup'], re.M)}
    needed = set(reading.get('qtcoreNeeded') or ())
    excused = [n for n in reading['names'] if n.startswith('libssl.so') and n in needed]
    summary = dict(rssKb=kb['Rss'], pssKb=kb['Pss'], ussKb=kb['Private_Clean']+kb['Private_Dirty'], swapKb=kb['Swap'],
                   forbidden=[n for n in reading['names'] if IDLE_FORBIDDEN.match(n) and n not in excused],
                   libcrypto=[n for n in reading['names'] if n.startswith('libcrypto.so')],
                   guestLoad=round(reading['load'], 2), guestCpus=reading['cpus'],
                   builderLoad=round(host_load, 2), builderCpus=host_cpus)
    if excused:
        summary['libssl'] = QTCORE_LIBSSL
    return summary


def judge_idle(summary):
    """Gate C. A library map does not depend on load; a size over the bar on a busy host proves nothing."""
    mib = lambda kb: format(kb/1024, '.2f')+' MiB'
    if summary['forbidden']:
        raise RecipeFailed('forbidden libraries mapped in the idle resident: '+', '.join(summary['forbidden']))
    if max(summary['rssKb'], summary['pssKb']) < IDLE_BUDGET_KB:
        return
    text = 'idle resident RSS '+mib(summary['rssKb'])+', PSS '+mib(summary['pssKb'])+' at or over the 40 MiB budget'
    if summary['guestLoad'] >= summary['guestCpus'] or summary['builderLoad'] >= summary['builderCpus']:
        raise RecipeBlocked(text+', but the host was not quiet')
    raise RecipeFailed(text)


@recipe('cli.launcher-background', timeout=320)
def idle_memory(ctx):
    from ..fixtures.resident import identity
    ctx.expect(ctx.destination == 'local' and ctx.placement in ('boat', 'guest')
               and ctx.profile.get('guest') and not ctx.target.physical,
               'idle memory uses only an owned disposable guest')
    scope = Scope(ctx)
    original = ctx.target.app_executable
    red = None
    def restore():
        ctx.target.app_executable = original
        scope.restart({})
    try:
        scope.initialize()
        # The driver forces Qt's accessibility bridge on for its probes. That is the
        # row's workload, not the resident's: measure a fresh process without it.
        wrapper = scope.root+'/idle-resident'
        scope.write(wrapper, ('#!/bin/sh\nunset QT_LINUX_ACCESSIBILITY_ALWAYS_ON\nexec '+shlex.quote(original)+' "$@"\n').encode())
        scope.python('import os\nos.chmod('+repr(wrapper)+',0o700)')
        scope.defer('original resident route', restore, priority=500)
        ctx.target.app_executable = wrapper
        scope.restart({})
        resident = identity(scope)  # Exactly the socket's owner, never a process-name match.
        started = time.monotonic()
        ctx.wait(lambda: time.monotonic()-started >= IDLE_SECONDS, str(IDLE_SECONDS)+' s idle window',
                 timeout=IDLE_SECONDS+30, interval=1)
        host_load, host_cpus = os.getloadavg()[0], os.cpu_count()
        summary = idle_summary(scope.json(IDLE_READ.replace('IDENTITY', repr(resident))), host_load, host_cpus)
        # Asked only after the read, because answering faults pages back in. The resident
        # unmaps its clean library pages once quiet, so these say what the RSS leaves out.
        try:
            released = ctx.call('diagnostics').get('memory', {})
        except RecipeFailed:
            released = {}
        summary.update(imagePageReleases=released.get('imagePageReleaseCount'),
                       imagePageReleaseBytes=released.get('lastImagePageReleaseBytes'))
        ctx.note('idle_memory='+json.dumps(summary, sort_keys=True))
        judge_idle(summary)
    except RecipeFailed as error:
        red = error
        raise
    finally:
        # A red reading stands: a cleanup failure must not turn it grey.
        if scope.close():
            if red:
                ctx.note('idle_memory_cleanup_failed=1')
            else:
                ctx.blocked('idle memory cleanup failed')

@recipe('history.delete-remote', 'confirm.history-delete', desktop_drawn=True, timeout=300)
def history_delete(ctx):
    with _lane(ctx) as (scope, service):
        detail, _ = _complete(scope, service, ctx.fixture('upload').operation_id)
        row = history._row(ctx, 'upload')
        ctx.expect(row['id'] == detail['id'], 'real History row selection names the uploaded object')
        _frame(ctx, 'owned-history-row')
        ctx.keys('Shift+F10')
        history._wait_menu(ctx, 'Delete from destination…')
        ctx.click('text:Delete from destination…', window='historyRowMenu')
        history._wait_window(ctx, 'confirmAction')
        ctx.call('ui.history', {'action': 'copyDeletionDetails'})
        prepared = json.loads(ctx.clipboard_text())
        ctx.expect([t['historyId'] for t in prepared['targets']] == [detail['id']]
                   and bool(prepared['acknowledgement']), 'confirmation prepares exact owned ID and effects')
        _frame(ctx, 'exact-deletion-confirmation')
        history._confirm_button(ctx, 'confirmAction', 'Delete 1 file')
        final = ctx.wait(lambda: (d if (d := ctx.call('history.detail', {'id': detail['id']})).get('remoteStatus')
                                 in ('removed', 'already_missing', 'failed', 'unknown', 'changed') else None),
                         'UI deletion settled', timeout=60)
        ctx.expect(final['remoteStatus'] in ('removed', 'already_missing') and not final['linkAvailable'], 'history reports removal')
        ctx.note('deleteOperationId=' + final['deleteOperationId'])
        _object(scope, service, detail, absent=True)
        _frame(ctx, 'deleted-object-no-longer-resolves')


CLIP = re.compile(r'motion=([\d.]+) compared=(\d+) samples=8 durationMs=(\d+) size=(\d+)x(\d+)')


def _clip_facts(ctx, helper, path):
    """The exported clip as the exact-build analyzer decodes it: motion, frames compared, duration, size."""
    reply = ctx.shell(shlex.quote(helper) + ' --motion ' + shlex.quote(path) + ' 8')
    match = CLIP.search(reply.get('stdout', ''))
    ctx.expect(reply['returncode'] == 0 and match is not None, 'exported clip decoded by the motion analyzer')
    return dict(motion=float(match[1]), compared=int(match[2]), durationMs=int(match[3]),
                size=[int(match[4]), int(match[5])])


def _pattern_window(ctx, windows):
    """The one listed window that is the fixture, by its exact title."""
    found = [w for w in windows if w.get('title') == 'putgd synthetic fixture']
    ctx.expect(len(found) == 1, 'recording.windows lists the fixture window once')
    return found[0]


@recipe('mcp.recording', desktop_drawn=True, timeout=360)
def window_recording(ctx):
    # No consent monitor: since #1278 a window recording never shows the portal's picker on
    # Plasma or GNOME, and Budgie and Hyprland have none. A picker that came back never gets
    # answered here, so the recording never becomes ready and the cell fails.
    with _lane(ctx) as (scope, service):
        caps = ctx.call('recording.capabilities')
        ctx.expect(not caps.get('active'), 'private recording session starts idle')
        ctx.expect('window' in (caps.get('targets') or []),
                   'window recording offered: ' + str((caps.get('targetReasons') or {}).get('window', '')))
        scope.defer('owned active recording', lambda: (lambda active: active and selectors._cancel_record(ctx, active))(
            ctx.call('recording.capabilities').get('active')), priority=100)
        scene, _ = _pattern(ctx)
        geometry = ctx.geometry('outcome-pattern')
        scene.command('resume')
        target = {'kind': 'window'}
        if ctx.profile.get('session') == 'wayland':
            # The desktop's own window list, as an agent or the picker-free bar uses it.
            target['identity'] = _pattern_window(ctx, ctx.call('recording.windows')['windows'])['identity']
        else:
            # X11 takes the window's X id (recording.windows is Wayland only), found independently by its title.
            found = ctx.shell("xdotool search --onlyvisible --name '^putgd synthetic fixture$'")
            ids = found.get('stdout', '').split()
            ctx.expect(found['returncode'] == 0 and len(ids) == 1, 'one visible X window is the fixture')
            target['identity'] = ids[0]
        ctx.note('recording window acquisition=' + str(caps.get('windowAcquisition')))
        opened = ctx.view('recording.prepare', {'target': target, 'format': 'mp4', 'codec': 'h264', 'fps': 15,
                                                'audio': {'system': False}})
        rid = opened.get('recordingId')
        ctx.expect(bool(rid), 'window recording prepare returns an operation identity')
        try:
            ready = selectors._state(ctx, rid, 'ready')
            window = ready.get('window') or {}
            ctx.note('recording window=' + json.dumps({k: window.get(k) for k in ('appId', 'rect')}, sort_keys=True))
            # The fixture covers its monitor, so the size alone cannot tell a window from a monitor recording:
            # the resident must have frozen exactly the identity asked for (and, where it reports one, the title).
            ctx.expect(ready.get('target', {}).get('kind') == 'window'
                       and ready['target'].get('identity') == target['identity']
                       and (not window or (window.get('identity') == target['identity']
                                           and window.get('title') == 'putgd synthetic fixture'))
                       and (window or ctx.profile.get('session') == 'x11'),
                       'the resident froze the fixture window, not another one')
            ctx.call('recording.start', {'id': rid})
            selectors._state(ctx, rid, 'recording')
            started = time.monotonic()
            ctx.wait(lambda: time.monotonic() - started >= 5, 'five seconds of window recording', timeout=8)
            ctx.call('recording.stop', {'id': rid})
            state = selectors._state(ctx, rid, 'reviewing')
            ctx.expect(4_000_000 <= state['durationUs'] <= 30_000_000, 'window recording duration in declared 4–30 second range')
            path = scene.output_dir + '/' + rid + '.mp4'
            ctx.call('recording.saveCopy', {'id': rid, 'path': path, 'overwrite': False})
            exported = ctx.wait(lambda: (s if (s := selectors._inspect(ctx, rid)).get('lastExport')
                                        and s['lastExport'].get('path') == path
                                        and s['lastExport'].get('status') in ('saved', 'failed') else None),
                                'window clip exported', timeout=60)
            ctx.expect(exported['lastExport']['status'] == 'saved', 'window clip export succeeded')
            facts = _clip_facts(ctx, scene.record_helper, path)
            selectors._retain(ctx, path, 'mp4')
            ctx.note('window_clip=' + json.dumps(dict(facts, canvas=state.get('canvas'),
                                                      window=[geometry.get('width'), geometry.get('height')]), sort_keys=True))
            ctx.expect(facts['compared'] >= 6 and 4000 <= facts['durationMs'] <= 30000,
                       'exported window clip has its frames and a 4–30 second duration')
            ctx.expect(facts['motion'] > 1.0, 'exported window clip frames differ: the moving pattern was recorded')
            scale = geometry.get('scale', 1)
            wanted = [round(geometry['width'] * scale), round(geometry['height'] * scale)]
            # Encoders take even dimensions; nothing else may change the window's size.
            ctx.expect(all(0 <= w - s <= 1 for w, s in zip(wanted, facts['size'])),
                       'exported clip is the window size ' + 'x'.join(map(str, wanted)) + ', not '
                       + 'x'.join(map(str, facts['size'])))
            _frame(ctx, 'window-recording-reviewed')
        finally:
            selectors._cancel_record(ctx, rid)


# The agreed consolidated tray layout (#1532, #2342; docs/user/user-guide.md lists it), idle and
# with no update. It and TRAY_SUBMENUS must match tests/fixtures/tray/lane-menu.txt, the menu
# ui/TrayMenu builds for the lane's state: tray_menu_contract fails PR CI when the app's menu leaves
# that file, and tests/desktop/test_surface_recipes_outcomes.py when this oracle does.
TRAY_LAYOUT = ('Capture region', 'Other captures', 'Capture region & edit', 'Edit image',
               'Copy from region', 'Record screen', 'Upload clipboard', 'Files & albums',
               'Capture delay: *', 'Output: *', 'Open put.gd', 'Settings', 'Quit put.gd')
# The depth-1 action submenus and their idle non-separator rows, in order.
TRAY_SUBMENUS = {
    'Other captures': ('Repeat last region', 'Capture window', 'Capture monitor',
                       'Capture desktop', 'Capture scrolling region'),
    'Edit image': ('Scroll capture & edit', 'Edit clipboard image', 'Edit an image file…'),
    'Copy from region': ('Copy text from region', 'Copy image from region'),
    'Files & albums': ('Upload files…', 'Shorten clipboard link', 'Make an album', 'Album from images…'),
}
# The tray's two conditional rows (council 2026-12-02, #2300, reparented into depth-1 submenus by
# #2342), naming (submenu, row, after). Each has its own condition by design: Upload encrypted
# files… shows wherever the file manager's encrypted entry does (OperationService::encryptedEntryState);
# Capture region (encrypted) shows only once the check passed or the destination encrypts by default
# (OperationService::encryptedRegionEntry).
TRAY_CONDITIONAL = (('Other captures', 'Capture region (encrypted)', 'Capture scrolling region'),
                    ('Files & albums', 'Upload encrypted files…', 'Upload files…'))


def tray_layout(encrypted_region=False, encrypted_upload=False):
    """Top-level tray rows put.gd shows in this state (conditional rows sit inside depth-1 submenus)."""
    return TRAY_LAYOUT


def tray_submenu_layout(submenu, encrypted_region=False, encrypted_upload=False):
    """TRAY_SUBMENUS[submenu] with its conditional row when active, in agreed order."""
    shown = {'Capture region (encrypted)': encrypted_region, 'Upload encrypted files…': encrypted_upload}
    rows = []
    for row in TRAY_SUBMENUS[submenu]:
        rows.append(row)
        rows += [extra for parent, extra, after in TRAY_CONDITIONAL
                 if parent == submenu and after == row and shown[extra]]
    return tuple(rows)


def _lane_tray_layout(ctx):
    """The top-level rows and submenu children the tray must show on the lane's loopback S3 destination.

    S3 can always make encrypted links, so Upload encrypted files… shows inside Files & albums.
    The lane never runs the encrypted-page check, so Capture region (encrypted) stays hidden inside
    Other captures. Top-level rows stay 13 non-separator items (16 total with separators).
    """
    capabilities = ctx.call('capabilities')
    entry = capabilities.get('uploadFiles', {}).get('encryptedEntry', {})
    region = capabilities.get('encryptedRegion', {})
    ctx.note('tray_encrypted_entries=' + json.dumps(dict(uploadFiles=entry, region=region), sort_keys=True))
    ctx.expect(entry.get('shown') is True, 'the file manager\'s encrypted entry shows for the lane\'s S3 destination, '
               'which can make encrypted links: ' + json.dumps(entry, sort_keys=True))
    ctx.expect(region.get('shown') is False, 'Capture region (encrypted) is hidden while the lane\'s destination '
               'has not passed its encrypted-page check and Encrypted links is off: ' + json.dumps(region, sort_keys=True))
    return tray_layout(encrypted_upload=True)


def _lane_tray_submenus():
    return {name: tray_submenu_layout(name, encrypted_upload=True) for name in TRAY_SUBMENUS}


def _verify_served_submenus(ctx, rows):
    """Check submenu children put.gd served (NativeTray::menuActivity) against the lane oracle."""
    by_label = {r.get('label'): r for r in rows if r.get('submenu')}
    for name, expected in _lane_tray_submenus().items():
        row = by_label.get(name)
        ctx.expect(row is not None and isinstance(row.get('children'), list),
                   'served tray menu includes submenu children for: ' + name)
        actual = tuple(c.get('label', '') for c in row['children'] if c.get('visible'))
        ctx.expect(actual == expected,
                   f'tray submenu "{name}" served {list(actual)}, expected {list(expected)}')


def _box(node):
    rect = node.get('rect', node.get('bounds'))
    return [rect[k] for k in ('x', 'y', 'width', 'height')] if isinstance(rect, dict) else list(rect)


def _top(node):
    return _box(node)[1]


def _menu_chain(node):
    """The menu a row sits in: its accessible ancestors, leaving out menu-item wrappers (GNOME's labels)."""
    return json.dumps([[a.get('role'), a.get('name'), a.get('rect')] for a in node.get('ancestors', [])
                       if a.get('role') != 'menu item'])


@recipe('tray.context-menu', 'tray.menu-capture-region', desktop_drawn=True, timeout=300)
def tray_menu(ctx):
    with _lane(ctx) as (scope, service):
        _clipboard_reader(scope)
        tray._begin(ctx, show_ui=False)
        before = {o['id'] for o in ctx.call('operation.recent')['operations']}
        # A tray that exports put.gd's icon to AT-SPI is driven through it; one that exports
        # nothing (Cinnamon, Budgie, Omarchy) by the icon's own pixels (tray_pixels.py).
        by_pixels = bool(tray._profile(ctx).get('pixels')) and tray._icon_node(ctx, timeout=5) is None
        ctx._tray_by_pixels = by_pixels     # asked once: tray._menu and tray._nodes go by the same answer
        if by_pixels:
            _tray_menu_by_pixels(ctx)
        else:
            _tray_menu_by_accessibility(ctx)
        oid = tray._new_operation(ctx, before, 'region')['id']
        selectors._focus_selector(ctx, 'region')
        if by_pixels:
            # The selector covers the output; a fixture window opened over it now never shows on Omarchy.
            selector = ctx.geometry('region')
            x, y, w, h = (selector[k] for k in ('x', 'y', 'width', 'height'))
        else:
            x, y, w, h = selectors._screen(ctx)
        rect = (round(x + w / 4), round(y + h / 4), round(x + w / 4) + 400, round(y + h / 4) + 240)
        ctx.drag(rect[:2], rect[2:])
        detail, _ = _complete(scope, service, oid, None)
        selectors._png_dimensions(ctx, detail['local']['path'], 400, 240)
        _auto_copy(ctx, scope, detail)
        ctx.note('tray_capture_count=1; region from the tray menu uploaded with the dragged size')


def _tray_menu_by_accessibility(ctx):
    layout = _lane_tray_layout(ctx)
    tray._menu(ctx)
    rows = []
    for name in layout:
        found = ctx.wait(lambda: tray._nodes(ctx, name, 'menu item'), 'tray menu row: ' + name, timeout=5)
        ctx.expect(len(found) == 1, 'tray menu shows one row: ' + name)
        rows.append(found[0])
    tops = [_top(n) for n in rows]
    ctx.note('tray_rows=' + json.dumps([[n['name'], top] for n, top in zip(rows, tops)]))
    ctx.expect(tops == sorted(tops) and len(set(tops)) == len(tops), 'tray rows are in the agreed order')
    # Nothing else in the menu: every shown, named row inside the same open menu is an agreed one.
    menus = {_menu_chain(n) for n in rows}
    ctx.expect(len(menus) == 1 and next(iter(menus)) != '[]', 'the agreed rows share one open tray menu')
    role = tray._profile(ctx).get('menu', {}).get('role', 'menu item')
    inside = [n for n in ctx.accessible({'name': '*', 'role': role,
                                         'application': tray._profile(ctx)['icon']['application']})
              if n.get('name') and n.get('visible', True) and n.get('showing', True) and _menu_chain(n) in menus]
    extra = sorted({n['name'] for n in inside} - {r['name'] for r in rows})
    ctx.expect(not extra, 'tray menu shows only the agreed rows; also: ' + ', '.join(extra))
    menu = tray._menu_activity(ctx)
    _verify_served_submenus(ctx, [r for r in menu['rows'] if r.get('visible')])
    tray._menu_frame(ctx, 'tray-menu-agreed-layout')
    tray._press(ctx, 'region', 'menu item')


def _agreed(label, want):
    return label.startswith(want[:-1]) if want.endswith('*') else label == want


def _tray_menu_by_pixels(ctx):
    """The same checks where the tray exports nothing to AT-SPI.

    The rows are those put.gd served the host that asked for the menu after the right-click; the
    drawn popup must read as them in order; the click lands on the drawn Capture region row, and
    put.gd must record that row as the one the host reported clicked.
    """
    layout = _lane_tray_layout(ctx)
    glyphs, item = tray._published_glyphs(ctx)
    with tray._tray_shown(ctx, item):
        opened = tray._pixel_menu(ctx, layout, glyphs)
        pressed = False
        try:
            labels = [r.get('label', '') for r in opened['rows']]
            ctx.note('tray_rows=' + json.dumps(labels, ensure_ascii=False))
            ctx.expect(len(labels) == len(layout) and all(_agreed(a, b) for a, b in zip(labels, layout)),
                       'put.gd served its tray host the agreed rows, in order, and no other: ' + ', '.join(labels))
            _verify_served_submenus(ctx, opened['rows'])
            unread = [label for label in layout if not opened['read'].get(label)]
            if unread:
                ctx.blocked('the drawn tray menu could not be read for: ' + ', '.join(unread), 670)
            earlier = tray._menu_activity(ctx).get('clicked', [])
            tray._press_drawn_row(ctx, opened, 'Capture region')
            pressed = True
            clicked = ctx.wait(lambda: (c if (c := tray._menu_activity(ctx).get('clicked', [])) != earlier else None),
                               'put.gd recording the row its tray host reported clicked', timeout=5)
            ctx.expect(clicked[-1].get('name') == 'region',
                       'the tray host reported the Capture region row clicked, not ' + str(clicked[-1].get('label')))
        except BaseException:
            # Also after a press: a click the host ignored leaves the menu open, holding the grab
            # the row's later cells need. Never on success, where the press opened the selector.
            try:
                tray._dismiss_drawn_menu(ctx, opened, pressed='Capture region' if pressed else None)
            except Exception as error:  # The cell's own result stands; the cleanup's failure is a note.
                ctx.note('tray menu dismissal failed: ' + type(error).__name__ + ': ' + str(error))
            raise


TEXT_WORDS = ('QUARTZ', 'HARBOR', 'VIOLET', 'MESA', 'LANTERN', 'COPPER', 'MEADOW', 'TIMBER')


def _text_lines(token):
    """Two lines from fixed words and fresh digits, so an earlier run's text cannot pass."""
    pick = [TEXT_WORDS[int(token[i], 16) % len(TEXT_WORDS)] for i in range(4)]
    digits = [str(1000 + int(token[4:8], 16) % 9000), str(1000 + int(token[8:12], 16) % 9000)]
    return [pick[0]+' '+pick[1]+' '+digits[0], pick[2]+' '+pick[3]+' '+digits[1]]


def _normal(text):
    return [' '.join(line.split()) for line in text.strip().splitlines() if line.strip()]


def _copy_text(ctx, scope):
    from ..fixtures.clipboard import owner
    caps = ctx.call('capabilities').get('text', {})
    ctx.expect(caps.get('available') is True, 'text recognition available: ' + str(caps.get('error', '')))
    lines = _text_lines(scope.token)
    scene = ctx.fixture('text-desktop', lines=lines)
    scene.command('freeze')
    scene.command('raise')
    previous = ctx.profile.get('windows', {})
    ctx.profile['windows'] = {**previous, 'outcome-pattern': {'title': '^putgd synthetic fixture$'}}
    scope.defer('text pattern role', lambda: ctx.profile.__setitem__('windows', previous))
    ctx.focus('outcome-pattern', raise_window=False)
    # A known text-only clipboard first: the copy must replace it.
    sentinel = scope.root + '/copy-text-sentinel'
    scope.write(sentinel, b'putgd synthetic copy-text sentinel')
    owner(scope, sentinel, 'text/plain', name='copy-text-sentinel')
    _frame(ctx, 'text-pattern')
    with selectors._portal_scope(ctx):
        opened = ctx.view('action.invoke', {'action': 'text'})
        oid = opened['operationId']
        ctx.wait(lambda: selectors._op(ctx, oid)['state'] == 'acquiring', 'text selector acquiring')
        selectors._focus_selector(ctx, 'region')
        x, y, w, h = scene.rect
        ctx.drag((x + 10, y + 10), (x + w - 10, y + h - 10))
        done = ctx.wait(lambda: (t if (t := ctx.call('text.inspect', {'id': oid}))['state']
                                 in ('completed', 'failed', 'cancelled') else None), 'text recognition ended', timeout=60)
    ctx.note('copy_text=' + json.dumps({k: done.get(k) for k in ('state', 'copyStatus', 'characterCount', 'timings')},
                                       sort_keys=True))
    ctx.expect(done['state'] == 'completed' and done.get('copyStatus') == 'copied', 'Copy text completed and copied')
    copied = _clipboard_bytes(scope, 'text/plain')
    ctx.expect(copied is not None and _normal(copied.decode('utf-8', 'replace')) == lines,
               'desktop clipboard holds exactly the two pattern lines')
    ctx.note('copy_text_exact_lines=2; independent desktop clipboard reader')
    scene.command('quit')


QUICK_TERM = 'ZEPHYRINE'


def _redact_image(login):
    """A white image with the login, a listed term and two decoy words; their boxes in image pixels."""
    Image, _, _ = image_modules()
    from PIL import ImageDraw, ImageFont
    try:
        font = ImageFont.load_default(size=44)
    except TypeError:
        raise RecipeBlocked('builder Pillow has no scalable default font (needs Pillow 10.1)') from None
    image = Image.new('RGB', (960, 330), (255, 255, 255))
    draw = ImageDraw.Draw(image)
    boxes = {}
    for key, (label, value, top) in dict(name=('Owner', login, 40), decoy=('Keep', 'ORCHARD LANTERN', 140),
                                       term=('Code', QUICK_TERM, 240)).items():
        draw.text((40, top), label, fill=(0, 0, 0), font=font)
        left = 40 + draw.textlength(label + ' ', font=font)
        draw.text((left, top), value, fill=(0, 0, 0), font=font)
        boxes[key] = [int(v) for v in draw.textbbox((left, top), value, font=font)]
    stream = io.BytesIO()
    image.save(stream, format='PNG')
    return image, stream.getvalue(), boxes


def _quick_redact(ctx, scope):
    login = ctx.shell('id -un')['stdout'].strip()
    ctx.expect(re.fullmatch(r'[a-z_][a-z0-9_-]{2,31}', login) is not None, 'guest login name readable (3+ characters)')
    original, png, boxes = _redact_image(login)
    path = scope.root + '/quick-redact.png'
    scope.write(path, png)
    oid = editor._result(ctx.call('editor.open', {'source': 'file', 'path': path}))['operationId']
    try:
        def ready():
            reply = json.loads(ctx.cli('editor.inspect', json.dumps({'id': oid}))['stdout'])
            if reply.get('ok') is False and reply.get('error', {}).get('code') == 'editor_starting':
                return None
            return editor._result(reply)
        state = ctx.wait(ready, 'editor ready on the quick redact image', timeout=30)
        ctx.expect([state['width'], state['height']] == [960, 330] and not state['shapes'], 'fresh editor on the 960x330 image')
        applied = editor._result(ctx.call('editor.apply', {'id': oid, 'commands': [
            {'op': 'redactText', 'categories': ['name', 'list'], 'terms': [QUICK_TERM]}]}))
        ctx.note('quick_redact=' + json.dumps({k: v for k, v in applied.items() if k != 'created'}, sort_keys=True))
        ctx.expect(not applied.get('nameUnchecked'), 'the account name lookup answered')
        output = scope.root + '/quick-redact-out.png'
        editor._result(ctx.call('editor.saveCopy', {'id': oid, 'path': output, 'overwrite': False}))
        data = _payload(ctx, output, 'png', ctx.wait(lambda: (history._local_digest(ctx, output) if ctx.shell(
            'test -s ' + shlex.quote(output))['returncode'] == 0 else None), 'redacted copy saved', timeout=30))
        Image, ImageChops, _ = image_modules()
        actual = Image.open(io.BytesIO(data)).convert('RGB')
        ctx.expect(actual.size == original.size, 'saved copy keeps the image size')
        for key in ('name', 'term'):
            ctx.expect(set(actual.crop(boxes[key]).getdata()) == {(0, 0, 0)},
                       'output pixels over the ' + {'name': 'login name', 'term': 'listed word'}[key] + ' are solid redaction')
        ctx.expect(ImageChops.difference(actual.crop(boxes['decoy']), original.crop(boxes['decoy'])).getbbox() is None,
                   'output pixels over the unlisted words are unchanged')
        _frame(ctx, 'quick-redact-applied')
    finally:
        # A live editor is cancelled here; a resident cleanup call may only touch recordings.
        failed = sys.exc_info()[0] is not None
        try:
            if editor._result(ctx.call('operation.inspect', {'id': oid}))['state'] == 'editing':
                ctx.call('editor.cancel', {'id': oid})
        except Exception as error:
            ctx.note('quick redact editor cleanup unavailable: ' + type(error).__name__)
            if not failed:
                raise
    ctx.note('quick_redact_pixels: login and listed word solid, decoy unchanged')


@recipe('mcp.perform-action', 'mcp.editor', desktop_drawn=True, timeout=360)
def copy_text(ctx):
    with _lane(ctx) as (scope, service):
        _copy_text(ctx, scope)
        _quick_redact(ctx, scope)
