"""Real chooser input, with independent portal and fallback recipe variants.

Backend fixtures launch a fresh private resident/helper family while preserving
native desktop buses. A choice fails (failure-strip) when the desktop's dialog
gives back a place that is no local file; put.gd's own dialog has none to offer.

Shell results use Context.shell's {returncode, stdout, stderr} contract. Call,
view results are resident objects; the official MCP helper returns CLI envelopes.
Fallback catalog captures are requested through the profile; absent captures
are explicitly sent to review. Never compare a portal frame to a Qt catalog.
"""
from __future__ import annotations

import base64
import glob
import json
import re
import shlex
from pathlib import PurePosixPath
from urllib.parse import quote
from uuid import uuid4

from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, Stopped, beside_the_failure, recipe
from . import in_turn
from .settings_input import enter_text


BACKENDS = ('portal', 'fallback')
BROWSE = {'root': 'Choose default output folder', 'images': 'Choose images folder', 'videos': 'Choose recordings folder',
          'text': 'Choose clipboard text folder', 'other': 'Choose other files folder'}
SCENARIOS = (
    'edit-image', 'history-save-as', 'output-folder', 'diagnostics-folder',
    'editor-save-copy', 'review-save-copy', 'portal', 'fallback', 'cancel',
    'failure-strip', 'mcp.file-dialogs',
)


def _shell(ctx, script):
    result = ctx.shell(script)
    ctx.expect(result['returncode'] == 0, 'synthetic file witness succeeded')
    return result['stdout'].strip()


def _archive(ctx, **changed):
    current = ctx.call('settings.get')
    ctx.call('settings.patch', {'expectedRevision': current['metadata']['observedRevision'], 'patch': {'archive': changed}})


def _files(ctx):
    # New paths avoid overwrite prompts and never touch user objects. The run
    # retains these synthetic artifacts for collection, even after a failure.
    return json.loads(_shell(ctx, """python3 - <<'PY'
import json, pathlib, struct, tempfile, zlib
root = pathlib.Path(tempfile.mkdtemp(prefix='pgfd.', dir=ROOT))
(root / 'Chosen folder').mkdir(mode=0o700)
def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
png = b'\\x89PNG\\r\\n\\x1a\\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 32, 24, 8, 2, 0, 0, 0))
png += chunk(b'IDAT', zlib.compress((b'\\0' + b'\\x32\\x96\\xc8' * 32) * 24)) + chunk(b'IEND', b'')
(root / 'Synthetic image.png').write_bytes(png)
print(json.dumps({'root': str(root), 'image': str(root / 'Synthetic image.png'), 'folder': str(root / 'Chosen folder')}))
PY""".replace('ROOT', repr(ctx.target.root))))


def _backend(ctx, backend):
    fixture = ctx.fixture('file-dialog-' + backend)
    if not fixture['available']:
        ctx.blocked(backend + ' chooser unavailable: ' + fixture['reason'], issue=671)
    settings = ctx.profile['dialogs']['backends'][backend]
    if not settings['available']:
        ctx.blocked(settings['reason'], issue=671)
    ctx.note('Requested chooser backend: ' + backend)
    return settings


def _frame(ctx, label, backend, mode=None):
    reference = None
    if backend == 'fallback' and mode:
        reference = ctx.profile['dialogs']['backends'][backend]['references'].get(mode)
        if not reference:
            ctx.review('No current fallback ' + mode + ' chooser catalog capture is registered')
    # Desktop frames include portal windows even when they cover their owner.
    # A fallback reference must crop the chooser, never the owning main window.
    ctx.frame(label, window='putgdFileDialog' if reference else None, reference=reference)


def _ready(ctx, inspect, backend, mode):
    state = ctx.wait(lambda: (s if s.get('open') and s.get('backend') else None)
                     if (s := inspect()) else None, 'chooser prepared', timeout=12)
    if state['backend'] != backend:
        ctx.blocked('Requested ' + backend + ', got ' + state['backend'] +
                    '; fallbackReason=' + str(state.get('fallbackReason')), issue=671)
    if backend == 'fallback':
        expected = ctx.profile['dialogs']['backends'][backend]['expected_reason']
        if state.get('fallbackReason') != expected:
            ctx.blocked('Fallback launch did not apply the profile environment; reason=' +
                        str(state.get('fallbackReason')), issue=671)
    ctx.expect(state['mode'] == mode, 'chooser has the requested mode')
    if backend == 'portal':
        def drawn():
            current = inspect()
            if current.get('backend') != backend:
                ctx.blocked('Portal changed backend before becoming ready; fallbackReason=' +
                            str(current.get('fallbackReason')), issue=671)
            scope = ctx.profile['dialogs']['backends'][backend].get('accessible', {})
            nodes = ctx.accessible({**scope, 'name': current['title'], 'owned': False,
                                    'visible': True, 'showing': True})
            # GTK can expose the title label before its window enters AT-SPI.
            # Readiness requires the unique input target, not any named child.
            top = [node for node in nodes if node.get('role') in ('dialog', 'file chooser', 'frame')]
            if not top and ctx.profile['dialogs']['backends'][backend].get('chooser') == 'gnome':
                # Fedora 45's GTK gives a window no role of its own; its title is a label beside it.
                top = [node for node in nodes if node.get('role') == 'filler' and node.get('rect')]
            # KDE's folder chooser is listed twice: the window, and Qt's own empty one that is never on screen.
            top = [node for node in top if node.get('rect')] or top
            return top if len(top) == 1 else None
        top = ctx.wait(drawn, 'desktop chooser top-level is accessible and drawn')
        # Desktop-owned portal windows are outside the private app family.
        # Bind the input guard to the observed chooser title and process, never
        # the obscured Settings/History owner behind the modal window.
        identity = {'name': state['title'], 'pid': top[0]['pid'], 'owned': False}
        ctx.profile['dialogs']['portal_identity'] = identity
        spec = {'title': '^' + re.escape(state['title']) + '$', 'owned': False}
        if ctx.profile['dialogs']['backends']['portal'].get('geometry_accessible', True):
            spec['accessible'] = identity
        ctx.profile.setdefault('windows', {})['portalFileDialog'] = spec
        geometry = ctx.geometry('portalFileDialog')
        ctx.expect(geometry['pid'] == identity['pid'], 'native chooser and AT-SPI process identities agree')
        ctx.focus('portalFileDialog', raise_window=False)
    else:
        nodes = ctx.accessible({'name': state['title'], 'owned': True, 'visible': True, 'showing': True})
        ctx.note('Fallback accessible surfaces: ' + json.dumps([{key: n.get(key) for key in
                 ('name', 'role', 'application', 'pid', 'rect')} for n in nodes], sort_keys=True))
        ctx.profile.setdefault('windows', {}).setdefault('putgdFileDialog', {})['title'] = '^' + re.escape(state['title']) + '$'
        ctx.focus('putgdFileDialog', raise_window=False)
    ctx.note('Chooser ready: backend=' + backend + ', mode=' + mode + ', title=' + state['title'])
    _frame(ctx, 'dialog-ready', backend, mode)
    return state


def _same_path(actual, expected, mode):
    # GTK folder completion may append a selected slash. File names stay exact:
    # accepting a suffix in Save mode could conceal a duplicated extension.
    return isinstance(actual, str) and (actual == expected or
            mode == 'folder' and actual.rstrip('/') == expected.rstrip('/'))


def _portal_buttons(ctx, name):
    pid = ctx.profile['dialogs']['portal_identity']['pid']
    return [n for n in ctx.accessible({'pid': pid, 'name': name, 'role': 'push button', 'visible': True, 'showing': True}) if n.get('rect') and min(n['rect'][2:]) > 0]


def _click_portal(ctx, name):
    """A click on a button of the desktop's own dialog, which is a window of its own and no part of the desktop's panels."""
    def button():
        nodes = _portal_buttons(ctx, name)
        return nodes[0] if len(nodes) == 1 else None
    _click_place(ctx, ctx.wait(button, "the desktop's dialog has one button " + name.strip('*'))['rect'], 'the button ' + name.strip('*'))


def _in_corner(ctx, rect):
    """Ubuntu's file window says of buttons in its title bar that they stand in its top left corner, wherever they are (2026-12-23)."""
    box = ctx.geometry('portalFileDialog')
    return abs(rect[0] - box['x']) <= 2 and abs(rect[1] - box['y']) <= 2


def _click_x(ctx, rect):
    """The X of a window that doesn't say where it is: at the right end of the title bar, as far from the corner as the picture shows it."""
    box, (_, _, w, h) = ctx.geometry('portalFileDialog'), rect
    _click_place(ctx, [box['x'] + box['width'] - w - 6, box['y'] + 6, w, h], 'the X at the right end of the title bar')


def _click_place(ctx, rect, what):
    x, y, w, h = rect
    box = ctx.geometry('portalFileDialog')
    x, y = x + w / 2, y + h / 2
    if not (box['x'] <= x < box['x'] + box['width'] and box['y'] <= y < box['y'] + box['height']):
        ctx.blocked(what + " has no place inside the desktop's dialog")
    scale = 1 if ctx.profile['session'] == 'x11' else box.get('scale', 1)
    ctx.focus('portalFileDialog', raise_window=False)
    ctx.note('a click on %s at %d,%d, %d,%d inside the dialog' % (what, x, y, x - box['x'], y - box['y']))
    ctx.click_at(round((x - box.get('screen_x', 0)) * scale), round((y - box.get('screen_y', 0)) * scale), head=box.get('head', 0))


def _portal_content(ctx, path, mode):
    def contains_path():
        identity = ctx.profile['dialogs']['portal_identity']
        nodes = ctx.accessible({'text': path + '*' if mode == 'folder' else path,
                                'pid': identity['pid'], 'visible': True, 'showing': True})
        matches = [node for node in nodes if any(_same_path(node.get(key), path, mode)
                   for key in ('text', 'value'))]
        if nodes and not matches and not any('text' in node or 'value' in node for node in nodes):
            ctx.blocked('AT-SPI probe exposes names only; cannot prove typed chooser path', issue=671)
        return matches
    ctx.wait(contains_path, 'desktop chooser contains the typed path')


def _save_name_focus(ctx, settings):
    # Nautilus 50 separates location and filename. Its filename edit button
    # enters the text field; use native Tab/Space, with AT-SPI focus readback.
    pid = ctx.profile['dialogs']['portal_identity']['pid']
    scope = {'pid': pid, 'visible': True, 'showing': True, 'states': {'focused': True}}
    for _ in range(24):
        fields = ctx.accessible({**scope, 'states': {'focused': True, 'editable': True}})
        fields = [n for n in fields if any(isinstance(n.get(k), str) and n[k] and
                  not n[k].startswith('/') for k in ('text', 'value'))]
        if len(fields) == 1:
            return
        buttons = ctx.accessible({**scope, 'role': 'push button',
                                  'description': settings['save_name_button']})
        if len(buttons) == 1:
            ctx.keys('Space')
        else:
            ctx.keys('Tab')
    ctx.blocked('Desktop Save chooser filename field could not be focused through keys', issue=671)


def _click_folder_field(ctx):
    """KDE's chooser for a folder opens with the keyboard in its tree, where no key leads to the field for the path. A user clicks into it."""
    fields = [n for n in ctx.accessible({'pid': ctx.profile['dialogs']['portal_identity']['pid'], 'visible': True, 'showing': True, 'states': {'editable': True}})
              if n.get('rect') and min(n['rect'][2:]) > 0 and any(str(n.get(key) or '').startswith('/') for key in ('text', 'value'))]
    if len({tuple(n['rect']) for n in fields}) == 1 and not any((n.get('states') or {}).get('focused') for n in fields):
        _click_place(ctx, fields[0]['rect'], "the folder's field")


def _left_the_path_field(ctx, name):
    """Omarchy's file window (Folio): Return in the path field only goes to that place, and the field gives way to the folder's name."""
    scope = {'pid': ctx.profile['dialogs']['portal_identity']['pid'], 'visible': True, 'showing': True}
    try:
        ctx.wait(lambda: not any(str(n.get(key) or '').startswith('/') for n in ctx.accessible({**scope, 'states': {'editable': True}})
                                 for key in ('text', 'value')), 'the dialog goes to the typed place')
    except DriverFailed:
        raise
    except RecipeFailed:
        ctx.blocked('the desktop\'s dialog did not go to the typed place')
    try:
        ctx.wait(lambda: ctx.accessible({**scope, 'name': glob.escape(name)}), 'the dialog names the typed place', timeout=5)
    except DriverFailed:
        raise
    except RecipeFailed:
        ctx.note('the dialog does not tell screen readers the name of the place it went to')


def _click_name_field(ctx):
    """The one field for the file's name, below the list."""
    def field():
        found = [n for n in ctx.accessible({'pid': ctx.profile['dialogs']['portal_identity']['pid'], 'visible': True, 'showing': True, 'states': {'editable': True}})
                 if n.get('rect') and min(n['rect'][2:]) > 0 and any(n.get(key) for key in ('text', 'value'))]
        return found[0] if len({tuple(n['rect']) for n in found}) == 1 else None
    try:
        place = ctx.wait(field, 'the dialog has one field with a name')['rect']
    except DriverFailed:
        raise
    except RecipeFailed:
        ctx.blocked('the desktop\'s dialog has no single field for the file\'s name')
    _click_place(ctx, place, "the field for the file's name")


def _typed(ctx, backend, path, mode, *, paste=True):
    """Put the path into the open dialog, and accept nothing yet. Without PASTE the clipboard stays as it is."""
    write = enter_text if paste else (lambda ctx, text: ctx.type_text(text))
    settings = ctx.profile['dialogs']['backends'][backend]
    typed_path = path
    if backend == 'fallback':
        # QFileDialog exposes one live editable field, but Qt 6.4 AT-SPI
        # omits its objectName. The class selector still requires a unique,
        # visible owned QLineEdit inside the guarded chooser.
        ctx.click('class:QLineEdit', window='putgdFileDialog')
        ctx.keys('Ctrl+A')
    else:
        # KDE's chooser opens with the cursor in its Name field, which takes a whole path. Its location
        # bar only goes to the file's folder on Return.
        if mode == 'folder' and settings.get('folder_first_keys'):
            # GTK's window opens on "Recent" when put.gd has no folder to begin with. There the button Select is off, and stays off while a path
            # is typed, so Return does nothing (NixOS, 2026-12-23). A user goes to a real place first, and types the path there.
            ctx.keys(*settings['folder_first_keys'])
        if mode not in settings.get('name_field_modes', ()):
            ctx.keys(*settings['location_keys'])
        if mode == 'folder' and settings.get('chooser') == 'kde':
            _click_folder_field(ctx)
        # SaveFile selects only the old basename; replace the extension too.
        ctx.keys('Ctrl+A')
        if mode == 'save' and settings.get('save_name_button'):
            folder, typed_path = path.rsplit('/', 1)
            write(ctx, folder)
            _portal_content(ctx, folder, 'folder')
            ctx.keys('Return')
            _save_name_focus(ctx, settings)
            ctx.keys('Ctrl+A')
        elif mode == 'save' and settings.get('accept_buttons'):
            # A file that isn't there yet is refused in the path field ("doesn't exist"): its folder goes there, and its name below.
            folder, typed_path = path.rsplit('/', 1)
            write(ctx, folder)
            _portal_content(ctx, folder, 'folder')
            ctx.keys('Return')
            _left_the_path_field(ctx, folder.rsplit('/', 1)[1])
            _click_name_field(ctx)
            ctx.keys('Ctrl+A')
    by_pixels = (ctx.profile.get('compositor') or {}).get('kind') == 'toplevel-pixels'
    if backend == 'fallback' and by_pixels:
        # Qt lists what fits the text. On Budgie the driver finds the dialog by its pixels, and couldn't any more with that list over it
        # (2026-12-23, #3303). Qt takes a path in quotes too, and nothing begins with one. The way below didn't help: Fedora's Qt opens the
        # list after the Delete.
        write(ctx, '"' + typed_path + '"')
    elif backend == 'fallback' and not paste and mode == 'save':
        # Qt lists what fits each letter, and on Debian that list lies over the dialog (2026-12-23). Nothing begins with "!", so that
        # goes in front of a file that isn't there yet, and away again at the end.
        ctx.type_text('!' + typed_path)
        ctx.keys('Home', 'Delete')
    else:
        write(ctx, typed_path)
    if backend == 'portal':
        # A title-only AT-SPI witness is insufficient: inspect the typed path
        # before Return can navigate, accept, or trigger an overwrite prompt.
        # GTK's entry can belong to 'File Chooser Widget'; PID scopes content.
        _portal_content(ctx, typed_path, mode)
    _frame(ctx, 'path-entered', backend)


def _input(ctx, backend, path, mode, inspect, *, paste=True):
    settings = ctx.profile['dialogs']['backends'][backend]
    _typed(ctx, backend, path, mode, paste=paste)
    if backend == 'portal' and settings.get('accept_buttons'):
        if mode != 'save':
            ctx.keys('Return')
            _left_the_path_field(ctx, path.rstrip('/').rsplit('/', 1)[1])
        name = settings['accept_buttons'][mode]
        try:
            _click_portal(ctx, '*' + name + '*')
        except RecipeFailed as error:
            if isinstance(error, DriverFailed) or 'the desktop\'s dialog has one button' not in str(error):
                raise
            ctx.blocked('the desktop\'s dialog has no single button ' + name)
        try:
            ctx.wait(lambda: not inspect()['open'], 'the button ' + name + ' closes the dialog', timeout=5)
        except DriverFailed:
            raise
        except RecipeFailed:
            _frame(ctx, 'still-open', backend)      # the caller judges what became of it
        return
    ctx.keys('Return')
    accept_keys = (settings['folder_accept_keys'] if mode == 'folder' else
                   settings.get(mode + '_accept_keys', [])) if backend == 'portal' else []
    if accept_keys and inspect()['open']:
        try:
            ctx.keys(*accept_keys)
        except RecipeBlocked as error:
            # Return can accept an already completed folder path. If the
            # chooser closes between inspect and the next guarded key, no
            # second key is needed. Reconcile only the exact completed choice.
            state = inspect()
            last = state.get('last') or {}
            if not (error.reason.startswith('geometry:') and not state['open'] and
                    last.get('status') == 'chosen' and last.get('backend') == backend and
                    _same_path(last.get('path'), path, mode)):
                raise
            ctx.note('Return completed the exact choice before the optional accept key')


def _review_filename(ctx, title):
    pid = ctx.geometry('putgdFileDialog')['pid']
    query = {'pid': pid, 'owned': True, 'visible': True, 'showing': True,
             'states': {'focused': True, 'editable': True}}
    fields = [node for node in ctx.accessible(query)
              if node['window'] == title and node['role'] in ('text', 'entry')]
    return fields[0] if len(fields) == 1 else None


def _type_review_filename(ctx, path, title):
    ctx.wait(lambda: _review_filename(ctx, title), 'the owned chooser filename field is focused')
    ctx.keys('Ctrl+A')
    ctx.type_text(path)
    try:
        ctx.wait(lambda: (_review_filename(ctx, title) or {}).get('text') == path,
                 'the filename field contains the exact requested text')
    except Stopped:
        raise
    except RecipeFailed:
        _filename_differs(ctx, path, title, 'were typed')
        raise


def _filename_differs(ctx, wanted, title, how):
    """Beside the failure: how the filename field differs from WANTED, and a picture of that moment.

    Not the text itself: it is a private path (Aurora, 2026-12-22: failed once, and nothing said why)."""
    with beside_the_failure(ctx, 'what the filename field has'):
        text = (_review_filename(ctx, title) or {}).get('text')
        ctx.note('no focused filename field' if text is None else 'the filename field has %d characters; %d %s, and the first %d are the same' % (
            len(text), len(wanted), how, next((n for n, (a, b) in enumerate(zip(text, wanted)) if a != b), min(len(text), len(wanted)))))
        if text and text[0] != wanted[0]:
            ctx.note('it begins with "%s"' % text[0])
    with beside_the_failure(ctx, 'what the screen showed then'):
        _frame(ctx, 'filename-differs', 'fallback')


def _enter_review_path(ctx, path, title):
    # Avoid completing each partial absolute path in Qt on Wayland. Enter an
    # unused relative prefix first, then remove it when the full folder is ready.
    folder = str(path.parent)
    marker = 'where-' + uuid4().hex[:8]
    ctx.expect(ctx.shell('mkdir -m 700 -- ' + shlex.quote(folder + '/' + marker))['returncode'] == 0,
               'the owned output directory has a unique navigation witness')
    prefix = '!'
    ctx.expect(ctx.shell('test ! -e "$HOME/!" && test ! -L "$HOME/!"')['returncode'] == 0,
               'the temporary filename prefix has no matching directory')
    _type_review_filename(ctx, prefix + folder, title)
    ctx.keys('Home', 'Delete')
    try:
        ctx.wait(lambda: (_review_filename(ctx, title) or {}).get('text') == folder,
                 'the filename field contains the exact private folder')
    except Stopped:
        raise
    except RecipeFailed:    # the real NixOS desktop, 2026-12-24: failed once, and nothing said why
        _filename_differs(ctx, folder, title, 'should be left without the "%s"' % prefix)
        raise
    ctx.click('text:Open', window='putgdFileDialog')
    ctx.click('text:Detail View', window='putgdFileDialog')
    pid = ctx.geometry('putgdFileDialog')['pid']
    def has_witness():
        rows = ctx.accessible({'name': marker, 'pid': pid, 'owned': True, 'window': title})
        return any(node['showing'] and any(parent['name'] == 'Files' and parent['role'] in ('tree', 'tree table', 'table', 'list')
                                           for parent in node['ancestors']) for node in rows)

    witness = 'the chooser file list shows the private output directory witness'
    try:
        ctx.wait(has_witness, witness, timeout=5)
    except RecipeFailed as error:
        if str(error) != 'timeout: ' + witness:
            raise
        # Qt's completer may consume the first pointer click to dismiss itself.
        # Open again only with the same verified directory still in the field.
        ctx.click('class:QLineEdit', window='putgdFileDialog')

        def retry_state():
            still_entered = (_review_filename(ctx, title) or {}).get('text') == folder
            if has_witness():
                return 'arrived'
            return 'retry' if still_entered else None

        ready = ctx.wait(retry_state, 'the directory marker or focused exact private folder before retrying Open', timeout=3)
        if ready == 'retry':
            ctx.click('text:Open', window='putgdFileDialog')
            ctx.note('Retried Open after waiting for the directory marker and rechecking the exact folder')
    _frame(ctx, 'directory-navigation', 'fallback')
    ctx.wait(has_witness, witness)
    ctx.click('class:QLineEdit', window='putgdFileDialog')
    _type_review_filename(ctx, path.name, title)
    _frame(ctx, 'path-entered', 'fallback')
    ctx.keys('Return')


def choose_review_copy(ctx, identity, path, *, output_dir, check_cancel=False):
    """Use the app-owned chooser and verify the exact private output path."""
    target = PurePosixPath(path)
    ctx.expect(target.is_absolute() and '..' not in target.parts and target.parent == PurePosixPath(output_dir),
               'review copy targets a file directly inside the owned output directory')
    ctx.expect(ctx.shell('test ! -e ' + shlex.quote(path) + ' && test ! -L ' + shlex.quote(path))['returncode'] == 0,
               'review copy uses a fresh filename')
    params = {'id': identity}

    def command(action):
        return ctx.call('recording.review', dict(params, action=action))['fileDialog']

    def inspect():
        return command('inspect')

    before = ctx.call('recording.review', dict(params, action='inspect')) if check_cancel else None
    if not inspect()['open']:       # a second one is refused while the button's is open
        command('saveCopyDialog')
    try:
        state = _ready(ctx, inspect, 'fallback', 'save')
        if check_cancel:
            ctx.keys('Escape')
            ctx.wait(lambda: not inspect()['open'], 'Escape closes the owned chooser')
            ctx.expect(inspect()['last']['status'] == 'cancelled', 'the chooser reports cancellation')
            after = ctx.call('recording.review', dict(params, action='inspect'))
            ctx.expect(all(after[key] == before[key] for key in ('edit', 'savedCopy')),
                       'cancel preserves the edit and saved-copy state')
            command('saveCopyDialog')
            state = _ready(ctx, inspect, 'fallback', 'save')
        if ctx.profile['session'] == 'wayland':
            _enter_review_path(ctx, target, state['title'])
        else:
            _type_review_filename(ctx, path, state['title'])
            _frame(ctx, 'path-entered', 'fallback')
            ctx.keys('Return')
        final = ctx.wait(lambda: (s if not (s := inspect())['open'] else None), 'review save chooser accepted')
        last = final.get('last') or {}
        ctx.expect(last.get('status') == 'chosen' and last.get('backend') == 'fallback'
                   and last.get('path') == path, 'the Qt chooser accepted the exact private path')
    finally:
        if inspect()['open']:
            command('closeFileDialog')
    ctx.view('recording.review', dict(params, action='inspect'))


def _exercise(ctx, backend, mode, request, consumer, path, press=None, *, mcp=False):
    """PRESS opens the dialog as a person does; without it the command does."""
    def command(action):
        method, params = request
        if mcp:
            envelope = ctx.mcp('drive_file_dialog', dict(params, action=action))
            ctx.expect(envelope.get('ok') is True, 'MCP file-dialog request succeeded')
            return envelope['result']
        return ctx.call(method, dict(params, action=action))

    before = consumer()
    _frame(ctx, 'before', backend)
    press = press or (lambda: command('open'))
    press()
    try:
        _ready(ctx, lambda: command('inspect'), backend, mode)
        ctx.keys('Escape')
        cancelled = ctx.wait(lambda: (s if not s['open'] else None)
                             if (s := command('inspect')) else None, 'chooser cancelled')
        ctx.expect(cancelled['last']['status'] == 'cancelled', 'Escape reports cancellation')
        ctx.expect(consumer() == before, 'cancel leaves the owning surface unchanged')
        _frame(ctx, 'after-cancel', backend)
        if mcp:
            command('cancel')
        press()
        _ready(ctx, lambda: command('inspect'), backend, mode)
        _input(ctx, backend, path, mode, lambda: command('inspect'))
        chosen = ctx.wait(lambda: (s if not s['open'] else None)
                          if (s := command('inspect')) else None, 'chooser accepted')
        ctx.expect(chosen['last']['status'] == 'chosen', 'resident reports a choice')
        ctx.expect(chosen['last']['backend'] == backend, 'resident confirms the actual backend')
        ctx.expect(_same_path(chosen['last']['path'], path, mode), 'resident received the exact typed path')
    except Exception:
        try:
            ctx.note('Chooser state at failure: ' + json.dumps(command('inspect'), sort_keys=True))
        except Exception as observation:
            ctx.note('Chooser failure state unavailable: ' + type(observation).__name__)
        _frame(ctx, 'dialog-failure', backend)
        raise
    finally:
        # Review disables mutating controls during export. Do not send a
        # redundant cancel after a successful choice has started that export.
        if command('inspect')['open']:
            command('cancel')


def _settings(ctx):
    return ctx.call('settings.get')['document']


def _ui_request(dialog, **params):
    return 'ui.fileDialog', dict(dialog=dialog, **params)


def _editor_ready(ctx, identity):
    def inspect():
        result = ctx.cli('editor.inspect', json.dumps({'id': identity}))
        response = json.loads(result['stdout'])
        return response.get('result') if response.get('ok') else None
    return ctx.wait(inspect, 'editor helper is ready', timeout=30)


def _browse(ctx, field):
    """The Browse button beside FIELD on the Output page."""
    from .settings_input import click
    ctx.focus('settings')
    if field != 'root' and not ctx.accessible({'owned': True, 'name': BROWSE[field], 'visible': True, 'showing': True}):
        click(ctx, 'categoryFoldersToggle')
        ctx.use_catalog('settings', 'settings-category-folders')
    click(ctx, 'text:' + BROWSE[field])


def _kept(ctx, label, path):
    """The file put.gd wrote, beside the run's pictures for whoever looks later."""
    data = base64.b64decode(_shell(ctx, 'base64 -w0 -- ' + shlex.quote(path)))
    folder = ctx.out.with_name(ctx.out.name + '-compared')
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    (folder / ('%02d-%s%s' % (len(list(folder.iterdir())), label, PurePosixPath(path).suffix))).write_bytes(data)


def _output(ctx, backend, files, *, mcp=False, single=False):
    ctx.view('ui.show', {'view': 'settings'})
    if not mcp:
        from .settings_input import click
        ctx.focus('settings')
        click(ctx, 'settingsSection4')
    fields = ('root',) if mcp or single else ('root', 'images', 'videos', 'text', 'other')
    for field in fields:
        folder = files['folder'] + (' ' + field if len(fields) > 1 else '')
        _shell(ctx, 'mkdir -p -m 700 -- ' + shlex.quote(folder))
        _exercise(ctx, backend, 'folder', _ui_request('outputFolder', field=field),
                  lambda: _settings(ctx), folder, None if mcp else lambda: _browse(ctx, field), mcp=mcp)

        def accepted():
            archive = _settings(ctx)['archive']
            value = archive['root'] if field == 'root' else archive['folders'][field]
            return _same_path(value, folder, 'folder')
        ctx.wait(accepted, 'resident autosaved chosen ' + field + ' folder')
        _frame(ctx, 'after-%s-folder' % field, backend)


def _cancelled(ctx, backend, files):
    """Another folder stands in the dialog, and Escape or its Cancel button (where it has none, its X) leaves put.gd's own as it was."""
    ctx.view('ui.show', {'view': 'settings'})
    request = _ui_request('outputFolder', field='root')
    inspect = lambda: ctx.call(request[0], dict(request[1], action='inspect'))
    before = _settings(ctx)

    def button():
        if backend == 'fallback':
            for _ in range(2):      # the first may only close the list of folders that match
                if inspect()['open']:
                    ctx.click('text:Cancel', window='putgdFileDialog')
                    ctx.shell('sleep .5')
        elif ctx.profile['dialogs']['backends'][backend].get('chooser') == 'gnome':
            for _ in range(4):      # as with Escape: a click may only close the list of folders that match (Ubuntu, 2026-12-23)
                # Newer GNOME has a Cancel only beside the path that is typed, and it ends the typing. The dialog itself is left with its X.
                leave = '*Cancel*' if any(not _in_corner(ctx, n['rect']) for n in _portal_buttons(ctx, '*Cancel*')) else 'Close'
                if leave == 'Close' and (told := [n['rect'] for n in _portal_buttons(ctx, 'Close')]) and all(_in_corner(ctx, r) for r in told):
                    _click_x(ctx, told[0])
                else:
                    _click_portal(ctx, leave)
                try:
                    ctx.wait(lambda: not inspect()['open'], 'the button closes the dialog', timeout=3)
                    ctx.note('the dialog was left with its button ' + leave.strip('*'))
                    break
                except DriverFailed:
                    raise
                except RecipeFailed:
                    ctx.note('the dialog is still open after a click on ' + leave.strip('*'))
                    _frame(ctx, 'still-open', backend)
        else:
            _click_portal(ctx, '*Cancel*')

    def escape():
        for _ in range(3):      # the first may only close the list of folders that match
            if inspect()['open']:
                ctx.keys('Escape')
                ctx.shell('sleep .5')

    def same():
        now = _settings(ctx)
        in_turn.found(ctx, the_dialog_ended_as=inspect()['last']['status'],
                      the_save_folder='as before' if now['archive'] == before['archive'] else 'another one')
        ctx.expect(now == before, 'cancel preserves accepted settings')
    for how, leave in (('escape', escape), ('button', button)):
        _frame(ctx, 'before-' + how, backend)
        ctx.call(request[0], dict(request[1], action='open'))
        try:
            _ready(ctx, inspect, backend, 'folder')
            _typed(ctx, backend, files['folder'], 'folder')
            leave()
            state = ctx.wait(lambda: (s if not s['open'] else None) if (s := inspect()) else None, 'folder chooser cancelled')
            ctx.expect(state['last']['status'] == 'cancelled', 'resident reports cancellation')
        finally:
            if inspect()['open']:
                ctx.call(request[0], dict(request[1], action='cancel'))
        # Red: the folder that stood in the dialog is taken although the person cancelled.
        in_turn.look(ctx, lambda: _archive(ctx, root=files['folder']), same, lambda: _archive(ctx, root=before['archive']['root']),
                     shows='cancel preserves accepted settings')
        _frame(ctx, 'after-' + how, backend)


def _whose(ctx, backend, files):
    """The dialog that opens is the desktop's own, or put.gd's own one; and a folder chosen in it is saved."""
    request = _ui_request('outputFolder', field='root')
    inspect = lambda: ctx.call(request[0], dict(request[1], action='inspect'))
    words = "the dialog is the desktop's own" if backend == 'portal' else "the dialog is put.gd's own"

    def starts_with(one):
        ctx._fixture_manager.scope.restart({'PUTGD_FILE_DIALOG': 'fallback' if one == 'fallback' else ''})

    def whose():
        ctx.view('ui.show', {'view': 'settings'})
        ctx.call(request[0], dict(request[1], action='open'))
        try:
            state = ctx.wait(lambda: (s if (s := inspect()).get('open') and s.get('backend') else None), 'chooser prepared', timeout=12)

            def drawn():
                nodes = ctx.accessible({'name': state['title'], 'visible': True, 'showing': True})
                # Fedora 45's GTK calls its file window "filler". put.gd has a "filler" of that name too, which it never draws, and its own dialog is a "dialog".
                found = [node for node in nodes if node.get('role') in ('dialog', 'file chooser', 'frame') or node.get('role') == 'filler' and not node['owned']]
                # Debian, NixOS and Omarchy call that window of put.gd's a "dialog" too (2026-12-23). While the desktop's own dialog is there,
                # it counts only if the desktop has a place for it.
                others = any(not node['owned'] for node in found)
                return [node['owned'] for node in found if not node['owned'] or node.get('rect') or not others]
            owned = ctx.wait(drawn, 'the dialog is on the screen', timeout=12)
            in_turn.found(ctx, the_dialog_belongs_to=sorted({'put.gd' if one else 'the desktop' for one in owned}))
            ctx.frame('dialog-of-' + ('put.gd' if owned[0] else 'the-desktop'))
            ctx.expect(set(owned) == {backend == 'fallback'}, words)
        finally:
            ctx.call(request[0], dict(request[1], action='cancel'))
            ctx.wait(lambda: not inspect()['open'], 'the dialog is closed again')
    # Red: put.gd is started so that it opens the other one.
    in_turn.look(ctx, lambda: starts_with('portal' if backend == 'fallback' else 'fallback'), whose, lambda: starts_with(backend), shows=words)
    old = _settings(ctx)['archive']['root']
    _output(ctx, backend, files, single=True)

    def saved():
        same = _same_path(_settings(ctx)['archive']['root'], files['folder'], 'folder')
        in_turn.found(ctx, the_save_folder='the chosen one' if same else 'another one')
        ctx.expect(same, 'the chosen folder is saved')
    # Red: put.gd keeps the folder it had.
    in_turn.look(ctx, lambda: _archive(ctx, root=old), saved, shows='the chosen folder is saved')


def _by_agent(ctx, backend, files):
    """drive_file_dialog opens the dialog for the save folder, closes it without a choice, and says which folder was chosen in it."""
    method, params = _ui_request('outputFolder', field='root')

    def ask(action):
        envelope = ctx.mcp('drive_file_dialog', dict(params, action=action))
        ctx.expect(envelope.get('ok') is True, 'MCP file-dialog request succeeded')
        return envelope['result']

    def told(opened, words):
        try:
            ctx.wait(lambda: bool(ask('inspect')['open']) == opened, words)
        finally:
            in_turn.found(ctx, the_dialog='open' if ask('inspect')['open'] else 'closed')
        if opened:
            _ready(ctx, lambda: ask('inspect'), backend, 'folder')
    ctx.view('ui.show', {'view': 'settings'})
    old = _settings(ctx)['archive']['root']
    try:
        for action, opened, words in (('open', True, "the agent's request opened the dialog"), ('cancel', False, "the agent's request closed the dialog")):
            # Red: looked at before the request.
            in_turn.act(ctx, lambda: ask(action), lambda: told(opened, words), shows=words)
        ctx.expect(_settings(ctx)['archive']['root'] == old, 'a closed dialog changes nothing')
    finally:
        if ask('inspect')['open']:
            ask('cancel')
    _output(ctx, backend, files, mcp=True)

    def saved():
        same = _same_path(_settings(ctx)['archive']['root'], files['folder'], 'folder')
        in_turn.found(ctx, the_save_folder='the chosen one' if same else 'another one')
        ctx.expect(same, 'the chosen folder is saved')
    # Red: put.gd keeps the folder it had.
    in_turn.look(ctx, lambda: _archive(ctx, root=old), saved, shows='the chosen folder is saved')


NOT_LOCAL = 'the chosen location is not a local file.'
ELSEWHERE = 'sftp://files.example/Pictures'


def _failure_shown(ctx, chooser):
    """The line that says why the choice failed, if it is on the screen."""
    return ctx.accessible({'owned': True, 'name': "Couldn't open the %s chooser: %s" % (chooser, NOT_LOCAL), 'visible': True, 'showing': True})


def _refused(ctx, files):
    """The desktop's dialog answers with a folder on a server: put.gd says why it can't be, keeps the folder it had, and Try again asks once more."""
    from .settings_input import click
    dialog, request = ctx.fixture('chooser-failure'), _ui_request('outputFolder', field='root')
    before = _settings(ctx)['archive']
    ctx.view('ui.show', {'view': 'settings'})
    ctx.focus('settings')
    click(ctx, 'settingsSection4')

    def choose():
        dialog.answers(ELSEWHERE)
        _browse(ctx, 'root')
        ctx.wait(lambda: any(ELSEWHERE in line for line in dialog.asked()), 'the desktop was asked for a folder')

    def said():
        words = 'Settings says that the chosen place is not a local file'
        ctx.wait(lambda: _failure_shown(ctx, 'folder'), words)
        ctx.expect(_settings(ctx)['archive'] == before, 'the save folder is as before')

    def again():
        dialog.answers('file://' + quote(files['folder']))
        click(ctx, 'text:Try opening the folder chooser again')

    def taken():
        right = lambda: _same_path(_settings(ctx)['archive']['root'], files['folder'], 'folder') and not _failure_shown(ctx, 'folder')
        try:
            ctx.wait(right, 'Try again takes the folder chosen then, and the message goes')
        finally:
            in_turn.found(ctx, the_save_folder='the chosen one' if _same_path(_settings(ctx)['archive']['root'], files['folder'], 'folder') else 'the one from before',
                          the_message='there' if _failure_shown(ctx, 'folder') else 'gone', the_dialog_said=ctx.call(request[0], dict(request[1], action='inspect'))['last']['status'])
    # Red: each is looked at before it can be there.
    in_turn.act(ctx, choose, said, shows='Settings says that the chosen place is not a local file', kept=in_turn.SCREEN)
    in_turn.act(ctx, again, taken, shows='Try again takes the folder chosen then, and the message goes')
    ctx.frame('after')


SAMPLES = """import json,struct,sys,zipfile,zlib
from pathlib import Path
root=Path(sys.argv[1]);root.mkdir(mode=0o700,exist_ok=True)
def chunk(kind,data):return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data))
(root/'images.png').write_bytes(b'\\x89PNG\\r\\n\\x1a\\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',8,8,8,2,0,0,0))+
    chunk(b'IDAT',zlib.compress((b'\\0'+b'\\x32\\x96\\xc8'*8)*8))+chunk(b'IEND',b''))
(root/'videos.mp4').write_bytes(struct.pack('>I',24)+b'ftypisom'+struct.pack('>I',512)+b'isommp41'+struct.pack('>I',16)+b'mdat'+b'\\0'*8)
(root/'text.txt').write_text('synthetic text for the text folder\\n')
with zipfile.ZipFile(root/'other.zip','w') as z:z.writestr('inside.txt','synthetic')
"""


FILES = {'images': 'images.png', 'videos': 'videos.mp4', 'text': 'text.txt', 'other': 'other.zip'}


def _lands(ctx, server, sent, kind, folder, words):
    """Upload a file of KIND; FOLDER must then have one copy of it more, byte for byte: one from an earlier upload may be there already."""
    path = sent + '/' + FILES[kind]

    def copies():
        return _shell(ctx, 'for f in ' + shlex.quote(folder) + '/*; do cmp -s -- "$f" ' + shlex.quote(path) + ' && echo found; done; true').split().count('found')
    before = copies()
    begun = ctx.call('upload.files', {'paths': [path], 'profileId': server['profile_id']})['operationId']
    ctx.wait(lambda: ctx.call('operation.inspect', {'id': begun})['state'] == 'completed', 'put.gd took the files', timeout=40)
    new = copies() - before
    in_turn.found(ctx, uploaded=FILES[kind], its_copy_is_in=folder.rsplit('/', 1)[-1] if new else 'another folder')
    ctx.expect(new == 1, words)


def _output_used(ctx, backend, files):
    """Choose five different folders, then upload a file of each kind and find put.gd's copy where it belongs."""
    server = ctx.fixture('loopback-s3')
    sent = files['root'] + '/Sent'
    _shell(ctx, 'python3 -c ' + shlex.quote(SAMPLES) + ' ' + shlex.quote(sent))
    _archive(ctx, keepUploads=True)
    old = _settings(ctx)['archive']
    _output(ctx, backend, files)
    chosen = _settings(ctx)['archive']
    # Red, one after the other: put.gd saves where it did before, as if this folder had not been chosen.
    for kind in FILES:
        words = 'the ' + kind + ' file is saved in the folder chosen for it'
        in_turn.look(ctx, lambda: _archive(ctx, folders={kind: old['folders'][kind]}), lambda: _lands(ctx, server, sent, kind, files['folder'] + ' ' + kind, words),
                     lambda: _archive(ctx, folders={kind: chosen['folders'][kind]}), shows=words)
    # Without a folder of its own a kind goes into the chosen main folder.
    _archive(ctx, folders=dict.fromkeys(FILES))
    words = 'a file without a folder of its own is saved in the chosen main folder'
    in_turn.look(ctx, lambda: _archive(ctx, root=old['root']), lambda: _lands(ctx, server, sent, 'text', files['folder'] + ' root/text', words),
                 shows=words)


def _run(ctx, backend, scenario):
    _backend(ctx, backend)
    files = None if scenario == 'review-save-copy' else _files(ctx)
    if scenario == 'output-folder':
        _output_used(ctx, backend, files)
    elif scenario in BACKENDS:
        _whose(ctx, backend, files)
    elif scenario == 'cancel':
        _cancelled(ctx, backend, files)
    elif scenario == 'failure-strip':
        _refused(ctx, files)
    elif scenario == 'mcp.file-dialogs':
        _by_agent(ctx, backend, files)
    elif scenario == 'diagnostics-folder':
        ctx.view('ui.show', {'view': 'settings'})
        ctx.call('ui.diagnostics', {'action': 'openPackage', 'includeNames': False})
        ctx.call('ui.diagnostics', {'action': 'setPackage', 'upload': False})
        def consumer():
            return ctx.call('ui.diagnostics', {'action': 'inspect'})['package']['folder']
        try:
            old = consumer()
            ctx.expect(not _same_path(old, files['folder'], 'folder'), 'another folder is set before')
            _exercise(ctx, backend, 'folder', _ui_request('diagnosticsFolder'), consumer, files['folder'],
                      lambda: ctx.click('choosePackageFolder', window='diagnostics'))
            ctx.wait(lambda: _same_path(consumer(), files['folder'], 'folder'), 'the package dialog shows the chosen folder')
            _frame(ctx, 'chosen', backend)
            package = lambda: ctx.call('ui.diagnostics', {'action': 'inspect'})['package']
            ctx.wait(lambda: not package().get('previewing'), 'the package is ready to be saved')
            ctx.use_catalog('diagnostics', '58-diagnostics-package')
            ctx.click('text:Save package', window='diagnostics')
            ctx.wait(lambda: package().get('saved') if not package().get('saving') else None, 'the package is saved', timeout=90)
            there, before = shlex.quote(files['folder']), shlex.quote(old)

            def saved():
                names = _shell(ctx, 'python3 - ' + there + """ <<'PY'
import sys,zipfile
from pathlib import Path
found=[p for p in Path(sys.argv[1]).iterdir() if p.suffix=='.zip']
for p in found:
    with zipfile.ZipFile(p) as z:
        assert z.testzip() is None and z.namelist() and any(z.read(n) for n in z.namelist())
        print(p.name,len(z.namelist()),'files inside')
PY""").splitlines()
                in_turn.found(ctx, in_the_chosen_folder=names)
                ctx.expect(len(names) == 1, 'one readable package is in the chosen folder')
            # Red: the package is where it would have gone before, as if no folder had been chosen.
            in_turn.look(ctx, lambda: _shell(ctx, 'mkdir -p -- %s && mv -- %s/*.zip %s' % (before, there, before)), saved,
                         shows='one readable package is in the chosen folder')
            _frame(ctx, 'after', backend)
        finally:
            ctx.call('ui.diagnostics', {'action': 'closePackage'})
    elif scenario == 'history-save-as':
        fixture = ctx.fixture('history')
        if not fixture.path:
            ctx.blocked('Core history fixture did not retain its original file path', issue=671)
        ctx.view('ui.show', {'view': 'history'})
        ctx.wait(lambda: not ctx.call('ui.history', {'action': 'inspect'})['busy'], 'history loaded')
        ctx.call('ui.history', {'action': 'select', 'ids': [fixture.history_id]})
        path = files['root'] + '/History copy.png'
        _exercise(ctx, backend, 'save', _ui_request('historySaveAs', id=fixture.history_id),
                  lambda: ctx.call('ui.history', {'action': 'inspect'})['savedPath'], path, lambda: _save_a_copy(ctx))
        ctx.wait(lambda: ctx.call('ui.history', {'action': 'inspect'}).get('copyJob', {}).get('status') == 'saved',
                 'resident finished saving original')
        ctx.expect(ctx.call('ui.history', {'action': 'inspect'})['savedPath'] == path, 'history saved path')
        _kept(ctx, 'original', fixture.path)
        _kept(ctx, 'saved', path)

        def original():
            same = ctx.shell('cmp -s -- ' + shlex.quote(fixture.path) + ' ' + shlex.quote(path))['returncode'] == 0
            in_turn.found(ctx, the_saved_copy='the original, byte for byte' if same else 'another file')
            ctx.expect(same, 'the saved copy is the original, byte for byte')
        # Red: another picture has been saved.
        in_turn.look(ctx, lambda: _shell(ctx, 'cp -- %s %s' % (shlex.quote(files['image']), shlex.quote(path))), original,
                     shows='the saved copy is the original, byte for byte')
        _frame(ctx, 'after', backend)
    elif scenario == 'editor-save-copy':
        op = ctx.call('editor.open', {'source': 'file', 'path': files['image']})['operationId']
        try:
            _editor_ready(ctx, op)
            ctx.view('editor.view', {'id': op, 'action': 'fit'})
            ctx.call('editor.apply', {'id': op, 'commands': [{'op': 'add', 'shape': {'kind': 'redact', 'rect': [4, 6, 10, 8]}}]})
            path = files['root'] + '/Edited copy.png'
            def consumer():
                state = ctx.call('editor.inspect', {'id': op})
                return {'document': {k: v for k, v in state.items() if k != 'view'},
                        'lastSave': state['view']['lastSave']}
            _exercise(ctx, backend, 'save', ('editor.fileDialog', {'id': op}), consumer, path,
                      lambda: (ctx.focus('editor'), ctx.click('editorSaveCopy', window='editor')))
            ctx.wait(lambda: (consumer()['lastSave'] or {}).get('status') == 'saved', 'resident finished saving edit')
            ctx.expect(consumer()['lastSave']['path'] == path, 'editor saved path')
            # Red: the picture was saved without its black box.
            in_turn.look(ctx, lambda: _shell(ctx, 'cp -- %s %s' % (shlex.quote(files['image']), shlex.quote(path))), lambda: _png(ctx, path),
                         shows=EDITED)
            _frame(ctx, 'after', backend)
        finally:
            ctx.call('editor.cancel', {'id': op})
    elif scenario == 'review-save-copy':
        fixture = ctx.fixture('recording-copy')
        op = fixture.id
        ctx.view('recording.review', {'id': op, 'action': 'inspect'})
        path = fixture['output_dir'] + '/dialog-copy.mp4'
        from . import review
        asked = ctx.call('recording.inspect', {'id': op})
        choose_review_copy(ctx, op, path, output_dir=fixture['output_dir'], check_cancel=True)
        review._written(ctx, op, path)
        ctx.wait(lambda: ctx.call('recording.review', {'id': op, 'action': 'inspect'})['savedCopy']['path'] == path,
                 'review reports the chosen saved copy')
        words = 'the saved copy is the recording, every frame of it'

        def recording():
            problem = None
            try:
                review._verify(ctx, path, asked)
            except RecipeFailed as error:
                problem = str(error)
            in_turn.found(ctx, the_saved_copy=problem or 'the whole recording')
            ctx.expect(not problem, words + ('; ' + problem if problem else ''))
        # Red: the saved clip ends after two seconds.
        in_turn.look(ctx, lambda: _shell(ctx, '$(command -v ffmpeg-full || command -v ffmpeg) -v error -nostdin -y -i {0} -t 2 -c copy {0}.short.mp4 && mv -- {0}.short.mp4 {0}'.format(shlex.quote(path))),
                     recording, shows=words)
        _frame(ctx, 'after', backend)
    elif scenario == 'edit-image':
        for number, (path, size, colour) in enumerate(_pictures(ctx, files)):
            _edit_chosen(ctx, backend, path, size, colour, last=number == 1)


def _save_a_copy(ctx):
    """More file actions, then Save a copy…."""
    ctx.focus('history')
    ctx.click('historyInspectorMore', window='history')
    ctx.click('text:Save a copy…', window='historyInspectorMenu')


def _pictures(ctx, files):
    """A PNG and a JPEG to choose, each with its own size and colour, and a third nobody chooses."""
    made = files['root'] + '/Synthetic photo.jpg', files['root'] + '/Not chosen.png'
    _shell(ctx, 'python3 -c ' + shlex.quote("import sys;from PIL import Image;Image.new('RGB',(48,40),(200,80,40)).save(sys.argv[1],quality=95);"
                                            "Image.new('RGB',(20,20),(10,200,10)).save(sys.argv[2])") + ' ' + ' '.join(map(shlex.quote, made)))
    ctx.other_image = made[1]
    return (files['image'], (32, 24), (0x32, 0x96, 0xc8)), (made[0], (48, 40), (200, 80, 40))


def _edit_chosen(ctx, backend, path, size, colour, last):
    """Choose PATH in the dialog; the editor that opens must hold that picture."""
    from tools.lab.surface_driver import seen
    from .shell_menus import EDIT, _pick
    ctx.view('ui.show', {'view': 'history'})
    before_ids = {op['id'] for op in ctx.call('operation.recent')['operations']}
    _exercise(ctx, backend, 'open', _ui_request('editImage'),
              lambda: {op['id'] for op in ctx.call('operation.recent')['operations']}, path,
              lambda: _pick(ctx, EDIT, 'Edit an image file…'))
    def opened():
        return next((op for op in ctx.call('operation.recent')['operations']
                     if op['id'] not in before_ids and op['action'] == 'edit'), None)
    ctx.opened = ctx.wait(opened, 'chosen image created an edit operation')['id']
    try:
        def chosen():
            state = _editor_ready(ctx, ctx.opened)
            ctx.expect(state['phase'] == 'editing', 'the editor is open')
            copy = path + ' as opened.png'
            ctx.call('editor.saveCopy', {'id': ctx.opened, 'path': copy})
            _kept(ctx, 'opened-' + path.rsplit('.', 1)[1], copy)
            image = seen.picture(ctx, copy)
            same = image.size == size and all(abs(a - b) <= 4 for pixel in image.getdata() for a, b in zip(pixel, colour))
            in_turn.found(ctx, chosen=path.rsplit('/', 1)[1], the_editor_has='this picture' if same else 'another picture')
            ctx.expect(same, 'the editor has the chosen picture')
        if last:
            # Red: the editor has another picture than the chosen one.
            in_turn.look(ctx, lambda: _another_picture(ctx), chosen, shows='the editor has the chosen picture')
        else:
            chosen()
        _frame(ctx, 'after-' + path.rsplit('.', 1)[1], backend)
    finally:
        ctx.call('editor.cancel', {'id': ctx.opened})


EDITED = 'every pixel is the edited picture, with its black box'


def _png(ctx, path):
    from tools.lab.surface_driver import seen
    _kept(ctx, 'saved', path)
    image = seen.picture(ctx, path)
    ctx.expect(image.size == (32, 24), 'the saved copy has the size of the picture')
    wrong = [(x, y) for x in range(32) for y in range(24) if image.getpixel((x, y)) !=
             ((0, 0, 0) if 4 <= x < 14 and 6 <= y < 14 else (0x32, 0x96, 0xc8))]
    in_turn.found(ctx, pixels_that_are_wrong_in_the_saved_picture=len(wrong))
    ctx.expect(not wrong, EDITED + ('; not at ' + str(wrong[:3]) if wrong else ''))
    ctx.note('Saved PNG: ' + _shell(ctx, 'sha256sum -- ' + shlex.quote(path)))


def _another_picture(ctx):
    """Red run: open the third picture in place of the chosen one."""
    ctx.call('editor.cancel', {'id': ctx.opened})
    ctx.opened = ctx.call('editor.open', {'source': 'file', 'path': ctx.other_image})['operationId']
    _editor_ready(ctx, ctx.opened)


def _register(scenario, backend):
    needs = ['file-dialog-' + backend] + ['chooser-failure'] * (scenario == 'failure-strip')
    if scenario == 'history-save-as':
        needs.append('history')
    if scenario == 'output-folder':
        needs.append('loopback-s3')
    if scenario == 'review-save-copy':
        needs = ['recording-copy']
    interaction = scenario if scenario.startswith('mcp.') else 'dialog.' + scenario

    # Five independent folder fields require ten guarded chooser lifecycles.
    # AT-SPI ownership checks run before every typed character, so give this
    # composite row its measured workload budget without changing core limits.
    @recipe(interaction, needs=needs, destinations=('local',), desktop_drawn=backend == 'portal',
            red=in_turn.red,
            timeout=1200 if scenario == 'output-folder' else 600 if scenario in ('review-save-copy', 'cancel', 'mcp.file-dialogs', *BACKENDS) else 300)
    @in_turn.check
    def run(ctx):
        _run(ctx, backend, scenario)
        in_turn.end(ctx)
    run.__name__ = scenario.replace('.', '_').replace('-', '_') + '_' + backend
    return run


for _scenario in SCENARIOS:
    for _variant in BACKENDS:
        # put.gd's own dialog offers local files only, so no choice in it can fail. Save a copy in the review window always
        # opens put.gd's own dialog, and which dialog it is can only be asked about the one that is used.
        if (_scenario, _variant) in (('failure-strip', 'fallback'), ('review-save-copy', 'portal'), ('portal', 'fallback'), ('fallback', 'portal')):
            continue
        globals()[_scenario.replace('.', '_').replace('-', '_') + '_' + _variant] = _register(_scenario, _variant)
