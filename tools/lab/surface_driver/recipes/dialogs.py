"""Real chooser input, with independent portal and fallback recipe variants.

Backend fixtures launch a fresh private resident/helper family while preserving
native desktop buses. The production chooser-failure fixture deliberately blocks
until a real isolated Failed-result boundary exists (#671).

Shell results use Context.shell's {returncode, stdout, stderr} contract. Call,
view results are resident objects; the official MCP helper returns CLI envelopes.
Fallback catalog captures are requested through the profile; absent captures
are explicitly sent to review. Never compare a portal frame to a Qt catalog.
"""
from __future__ import annotations

import json
import re
import shlex
from pathlib import PurePosixPath
from uuid import uuid4

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from .breaks import settings_not_saved
from .settings_input import enter_text


BACKENDS = ('portal', 'fallback')
SCENARIOS = (
    'edit-image', 'history-save-as', 'output-folder', 'diagnostics-folder',
    'editor-save-copy', 'review-save-copy', 'portal', 'fallback', 'cancel',
    'failure-strip', 'mcp.file-dialogs',
)


def _shell(ctx, script):
    result = ctx.shell(script)
    ctx.expect(result['returncode'] == 0, 'synthetic file witness succeeded')
    return result['stdout'].strip()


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


def _input(ctx, backend, path, mode, inspect):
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
        if mode not in settings.get('name_field_modes', ()):
            ctx.keys(*settings['location_keys'])
        # SaveFile selects only the old basename; replace the extension too.
        ctx.keys('Ctrl+A')
        if mode == 'save' and settings.get('save_name_button'):
            folder, typed_path = path.rsplit('/', 1)
            enter_text(ctx, folder)
            _portal_content(ctx, folder, 'folder')
            ctx.keys('Return')
            _save_name_focus(ctx, settings)
            ctx.keys('Ctrl+A')
    enter_text(ctx, typed_path)
    if backend == 'portal':
        # A title-only AT-SPI witness is insufficient: inspect the typed path
        # before Return can navigate, accept, or trigger an overwrite prompt.
        # GTK's entry can belong to 'File Chooser Widget'; PID scopes content.
        _portal_content(ctx, typed_path, mode)
    _frame(ctx, 'path-entered', backend)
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
    ctx.wait(lambda: (_review_filename(ctx, title) or {}).get('text') == path,
             'the filename field contains the exact requested text')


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
    ctx.wait(lambda: (_review_filename(ctx, title) or {}).get('text') == folder,
             'the filename field contains the exact private folder')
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


def _exercise(ctx, backend, mode, request, consumer, path, *, mcp=False):
    def command(action):
        method, params = request
        if mcp:
            envelope = ctx.mcp('drive_file_dialog', dict(params, action=action))
            ctx.expect(envelope.get('ok') is True, 'MCP file-dialog request succeeded')
            return envelope['result']
        return ctx.call(method, dict(params, action=action))

    before = consumer()
    _frame(ctx, 'before', backend)
    command('open')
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
        command('open')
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


def _output(ctx, backend, files, *, mcp=False, cancel_only=False, single=False):
    ctx.view('ui.show', {'view': 'settings'})
    fields = ('root',) if mcp or cancel_only or single else ('root', 'images', 'videos', 'text', 'other')
    for field in fields:
        if cancel_only:
            before = _settings(ctx)
            request = _ui_request('outputFolder', field=field)
            _frame(ctx, 'before', backend)
            ctx.call(request[0], dict(request[1], action='open'))
            try:
                _ready(ctx, lambda: ctx.call(request[0], dict(request[1], action='inspect')), backend, 'folder')
                ctx.keys('Escape')
                state = ctx.wait(lambda: (s if not s['open'] else None)
                                 if (s := ctx.call(request[0], dict(request[1], action='inspect'))) else None,
                                 'folder chooser cancelled')
                ctx.break_here()
                ctx.expect(state['last']['status'] == 'cancelled', 'resident reports cancellation')
                ctx.expect(_settings(ctx) == before, 'cancel preserves accepted settings')
            finally:
                ctx.call(request[0], dict(request[1], action='cancel'))
        else:
            ctx.break_here()
            _exercise(ctx, backend, 'folder', _ui_request('outputFolder', field=field),
                      lambda: _settings(ctx), files['folder'], mcp=mcp)
            def accepted():
                archive = _settings(ctx)['archive']
                value = archive['root'] if field == 'root' else archive['folders'][field]
                return _same_path(value, files['folder'], 'folder')
            ctx.wait(accepted, 'resident autosaved chosen ' + field + ' folder')
        _frame(ctx, 'after-' + field, backend)


def _run(ctx, backend, scenario):
    if scenario == 'failure-strip':
        ctx.fixture('chooser-failure')
        ctx.blocked('Chooser failure fixture did not provide a production Failed result', issue=671)
    if scenario == 'review-save-copy' and backend != 'fallback':
        ctx.blocked('Review Save a copy uses the owned Qt chooser. Portal input needs a request-bound window witness.', issue=671)
    _backend(ctx, backend)
    if scenario in BACKENDS and scenario != backend:
        ctx.blocked(scenario + ' backend state does not exist in a ' + backend + ' run', issue=671)
    files = None if scenario == 'review-save-copy' else _files(ctx)
    if scenario in ('output-folder', 'portal', 'fallback', 'cancel', 'mcp.file-dialogs'):
        _output(ctx, backend, files, mcp=scenario == 'mcp.file-dialogs', cancel_only=scenario == 'cancel',
                single=scenario in BACKENDS)
    elif scenario == 'diagnostics-folder':
        ctx.view('ui.show', {'view': 'settings'})
        ctx.call('ui.diagnostics', {'action': 'openPackage', 'includeNames': False})
        ctx.call('ui.diagnostics', {'action': 'setPackage', 'upload': False})
        def consumer():
            return ctx.call('ui.diagnostics', {'action': 'inspect'})['package']['folder']
        try:
            _exercise(ctx, backend, 'folder', _ui_request('diagnosticsFolder'), consumer, files['folder'])
            ctx.break_here()
            ctx.wait(lambda: _same_path(consumer(), files['folder'], 'folder'), 'diagnostics package uses chosen folder')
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
                  lambda: ctx.call('ui.history', {'action': 'inspect'})['savedPath'], path)
        ctx.wait(lambda: ctx.call('ui.history', {'action': 'inspect'}).get('copyJob', {}).get('status') == 'saved',
                 'resident finished saving original')
        ctx.expect(ctx.call('ui.history', {'action': 'inspect'})['savedPath'] == path, 'history saved path')
        ctx.saved_file = path
        ctx.break_here()
        _shell(ctx, 'cmp -- ' + shlex.quote(fixture.path) + ' ' + shlex.quote(path))
        ctx.note('Saved original: ' + _shell(ctx, 'sha256sum -- ' + shlex.quote(path)))
        _frame(ctx, 'after', backend)
    elif scenario == 'editor-save-copy':
        op = ctx.call('editor.open', {'source': 'file', 'path': files['image']})['operationId']
        try:
            _editor_ready(ctx, op)
            ctx.view('editor.view', {'id': op, 'action': 'fit'})
            path = files['root'] + '/Edited copy.png'
            def consumer():
                state = ctx.call('editor.inspect', {'id': op})
                return {'document': {k: v for k, v in state.items() if k != 'view'},
                        'lastSave': state['view']['lastSave']}
            _exercise(ctx, backend, 'save', ('editor.fileDialog', {'id': op}), consumer, path)
            ctx.wait(lambda: (consumer()['lastSave'] or {}).get('status') == 'saved', 'resident finished saving edit')
            ctx.expect(consumer()['lastSave']['path'] == path, 'editor saved path')
            ctx.saved_file = path
            ctx.break_here()
            _png(ctx, path)
            _frame(ctx, 'after', backend)
        finally:
            ctx.call('editor.cancel', {'id': op})
    elif scenario == 'review-save-copy':
        fixture = ctx.fixture('recording-copy')
        op = fixture.id
        ctx.view('recording.review', {'id': op, 'action': 'inspect'})
        path = fixture['output_dir'] + '/dialog-copy.mp4'
        choose_review_copy(ctx, op, path, output_dir=fixture['output_dir'], check_cancel=True)
        ctx.wait(lambda: ctx.call('recording.review', {'id': op, 'action': 'inspect'})['savedCopy']['path'] == path,
                 'review reports the chosen saved copy')
        ctx.saved_file = path
        ctx.break_here()
        _shell(ctx, 'test -s ' + shlex.quote(path))
        _frame(ctx, 'after', backend)
    elif scenario == 'edit-image':
        ctx.view('ui.show', {'view': 'history'})
        before_ids = {op['id'] for op in ctx.call('operation.recent')['operations']}
        _exercise(ctx, backend, 'open', _ui_request('editImage'),
                  lambda: {op['id'] for op in ctx.call('operation.recent')['operations']}, files['image'])
        def opened():
            return next((op for op in ctx.call('operation.recent')['operations']
                         if op['id'] not in before_ids and op['action'] == 'edit'), None)
        op = ctx.wait(opened, 'chosen image created an edit operation')['id']
        try:
            ctx.break_here()
            state = _editor_ready(ctx, op)
            ctx.expect(state['phase'] == 'editing', 'selected image is open for editing')
            _frame(ctx, 'after', backend)
        finally:
            ctx.call('editor.cancel', {'id': op})


def _png(ctx, path):
    script = "import pathlib,struct; p=pathlib.Path(" + repr(path) + ").read_bytes(); "
    script += "assert p[:8] == b'\\x89PNG\\r\\n\\x1a\\n'; assert struct.unpack('>II', p[16:24]) == (32,24)"
    _shell(ctx, 'python3 -c ' + shlex.quote(script))
    ctx.note('Saved PNG: ' + _shell(ctx, 'sha256sum -- ' + shlex.quote(path)))


def _folder_changes(ctx):
    """Red run: the folder is another one although the person cancelled."""
    current = ctx.call('settings.get')
    ctx.call('settings.patch', {'expectedRevision': current['metadata']['observedRevision'],
                                'patch': {'archive': {'root': _settings(ctx)['archive']['root'] + '/other'}}})


def _saved_file_lost(ctx):
    """Red run: the saved file is empty."""
    _shell(ctx, ': > ' + shlex.quote(ctx.saved_file))


def _editor_closes(ctx):
    for operation in ctx.call('operation.recent')['operations']:
        if operation['action'] == 'edit':
            ctx.call('editor.cancel', {'id': operation['id']})


RED = {'edit-image': _editor_closes, 'history-save-as': _saved_file_lost, 'editor-save-copy': _saved_file_lost,
       'review-save-copy': _saved_file_lost, 'output-folder': settings_not_saved, 'portal': settings_not_saved,
       'fallback': settings_not_saved, 'cancel': _folder_changes,
       'diagnostics-folder': lambda ctx: ctx.call('ui.diagnostics', {'action': 'closePackage'})}


def _register(scenario, backend):
    needs = ['chooser-failure'] if scenario == 'failure-strip' else ['file-dialog-' + backend]
    if scenario == 'history-save-as':
        needs.append('history')
    if scenario == 'review-save-copy':
        needs = ['recording-copy'] if backend == 'fallback' else []
    interaction = scenario if scenario.startswith('mcp.') else 'dialog.' + scenario

    # Five independent folder fields require ten guarded chooser lifecycles.
    # AT-SPI ownership checks run before every typed character, so give this
    # composite row its measured workload budget without changing core limits.
    @recipe(interaction, needs=needs, destinations=('local',), desktop_drawn=backend == 'portal', red=RED.get(scenario),
            timeout=900 if scenario == 'output-folder' else 600 if scenario == 'review-save-copy' else 300)
    def run(ctx):
        _run(ctx, backend, scenario)
    run.__name__ = scenario.replace('.', '_').replace('-', '_') + '_' + backend
    return run


for _scenario in SCENARIOS:
    for _variant in BACKENDS:
        globals()[_scenario.replace('.', '_').replace('-', '_') + '_' + _variant] = _register(_scenario, _variant)
