"""OS events and updates. Never replace an OS event with an application signal.

Fixture contracts are intentionally explicit. The driver owns their lifecycle;
missing fixtures block coverage rather than silently exercising the happy path.
No live destination or package repository is used by the Boat lane.
"""
from __future__ import annotations

import html
import json
import shlex
from urllib.parse import urlsplit

from tools.lab.map_suite.proof import proves
from tools.lab.surface_driver.api import Context, DriverFailed, RecipeBlocked, RecipeFailed, beside_the_failure, recipe
from tools.lab.surface_driver.fixtures.uploads import track
from . import in_turn, selectors, tray


# Unimplemented event controllers are declarations, not simulated coverage.
BLOCKED = {
    'event.resident-retired': 'Needs a resident tied to an ended real logind session and a fresh login launcher; changing XDG_SESSION_ID does not create an ended session.',
    'event.keyring-unlock': 'Needs an isolated locked OS keyring and protected console unlock input; never lock or use a personal keyring.',
}


def _result(ctx: Context, method, params=None):
    reply = ctx.call(method, params)
    # Context.call implementations may return the wire envelope or its result.
    if 'ok' in reply:
        ctx.expect(reply['ok'] is True, method + ' succeeds')
        return reply['result']
    return reply


def _shell(ctx: Context, script, what, timeout=60):
    reply = ctx.shell(script, timeout=timeout)
    ctx.expect(reply['returncode'] == 0, what)
    return reply['stdout']


def _fixture(ctx: Context, name):
    try:
        value = ctx.fixture(name)
    except (KeyError, NotImplementedError):
        ctx.blocked('Driver fixture unavailable: ' + name, issue=682)
    if not isinstance(value, dict):
        ctx.blocked('Driver fixture needs a descriptor object: ' + name, issue=682)
    return value


def _guest(ctx: Context):
    if ctx.placement not in ('guest', 'boat'):
        ctx.blocked('Disruptive events run only in an isolated disposable guest')


def _private(ctx: Context):
    """Events that stay inside the run's own session: its settings, processes, clipboard and loopback servers."""
    if ctx.placement not in ('guest', 'boat', 'native'):
        ctx.blocked('This event needs a session of its own')


def _notice(ctx: Context, text):
    return ctx.wait(lambda: next((n for n in ctx.notifications()
                                 if text.casefold() in (n.get('summary', '') + ' ' + n.get('body', '')).casefold()), None),
                    'notification: ' + text)


def _told(ctx: Context, summary, body, what, timeout=10):
    """put.gd gave the desktop a notice with this title and these words."""
    said = lambda: [(html.unescape(n.get('summary', '')), html.unescape(n.get('body', ''))) for n in ctx.notifications()]
    try:
        ctx.wait(lambda: any(title == summary and body in words for title, words in said()), what, timeout=timeout)
    finally:
        in_turn.found(ctx, put_gd_told_the_desktop=[': '.join(notice) for notice in said()])


def _window_ready(ctx: Context, window):
    """Retry an acknowledged helper launch until its native window maps."""
    try:
        return ctx.geometry(window)
    except RecipeBlocked as error:
        if '0 matches' in str(error):
            return None
        raise


def _show_window(ctx: Context, view):
    """ui.show acknowledges a launch before the helper's native window maps."""
    ctx.view('ui.show', {'view': view})
    ctx.wait(lambda: _window_ready(ctx, view), view + ' helper maps before event frames', timeout=15)


def _failure_frame(ctx: Context):
    try:
        ctx.frame('failure-before-cleanup')
    except Exception as error:
        ctx.review('Failure frame unavailable: ' + type(error).__name__)


def _operation(ctx: Context, identity):
    result = _result(ctx, 'operation.inspect', {'id': identity})
    ctx.expect(result.get('id') == identity, 'inspect retains the exact operation ID')
    return result


def _upload(ctx: Context):
    """Fixture starts a real resident upload to a throttled synthetic destination.

    events.slow-upload: operationId, destination, address (literal IP), port,
    timeoutSeconds. Automatic link copying and notifications must be enabled.
    S3 on Boat must use a literal-loopback local fixture, never a cloud endpoint.
    The core retains its payload/fixture request receipts and cleans up that exact
    operation and synthetic object after the recipe.
    """
    _private(ctx)
    f = _fixture(ctx, 'events.slow-upload')
    ctx.expect(f['destination'] == ctx.destination, 'fixture uses the selected destination')
    if ctx.host == 'boat' and (ctx.destination not in ('local', 's3') or f['address'] != '127.0.0.1'):
        ctx.blocked('Boat events use only the loopback S3 fixture')
    op = _operation(ctx, f['operationId'])
    ctx.expect(any(i.get('uploadStatus') == 'uploading' for i in op.get('items', [])),
               'real upload is still in flight before the OS event')
    ctx.note('Slow-upload operation: ' + f['operationId'])
    return f


@recipe('event.config-changed', needs=('app-profile',), timeout=300, red=in_turn.red)
@in_turn.check
def config_changed(ctx: Context):
    """Another program changes the settings file: the open Settings show it, its shortcut works, and the login entry is there."""
    from . import settings, settings_effects
    _private(ctx)
    settings.opened(ctx, 0)
    settings.write_clipboard(ctx, 'synthetic text')
    before = _result(ctx, 'settings.get')
    metadata = before['metadata']
    document = before['document']
    enabled = not document.get('preferences', {}).get('launchAtLogin', False)
    old_shortcut = document['actions']['clipboard']['shortcut']
    used = {a.get('shortcut') for a in document['actions'].values()}
    shortcut = next('Ctrl+Alt+Shift+F' + str(n) for n in range(9, 1, -1)
                    if 'Ctrl+Alt+Shift+F' + str(n) not in used)
    ctx.expect(enabled, 'put.gd does not start at a login yet')
    ctx.frame('before', window='settings')
    # Do not copy a complete user document through a shell command or log. The
    # guest script reads it in memory, checks the revision, and changes one bool.
    script = r'''python3 - <<'PYCONFIG'
import hashlib, json, os, pathlib, socket, stat, tempfile
p = pathlib.Path(PATH)
root = pathlib.Path(os.environ['XDG_CONFIG_HOME']).resolve()
assert p.resolve().is_relative_to(root) and not p.is_symlink()
s = p.stat()
assert stat.S_ISREG(s.st_mode) and s.st_uid == os.getuid() and not s.st_mode & 0o077
raw = p.read_bytes()
assert hashlib.sha256(raw).hexdigest() == REVISION
# Respect the resident's QLockFile: refuse rather than break an existing lock.
lock = pathlib.Path(str(p) + '.lock')
fd = os.open(lock, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
try:
    os.write(fd, f'{os.getpid()}\npython3\n{socket.gethostname()}\n'.encode())
    assert hashlib.sha256(p.read_bytes()).hexdigest() == REVISION
    doc = json.loads(raw)
    doc.setdefault('preferences', {})['launchAtLogin'] = ENABLED
    doc['actions']['clipboard']['shortcut'] = __SHORTCUT__
    tmpfd, name = tempfile.mkstemp(prefix='.events-', dir=p.parent)
    try:
        with os.fdopen(tmpfd, 'w') as out:
            json.dump(doc, out)
            out.flush()
            os.fsync(out.fileno())
        os.replace(name, p)
    finally:
        if os.path.exists(name): os.unlink(name)
finally:
    os.close(fd)
    lock.unlink()
PYCONFIG'''
    script = script.replace('PATH', repr(metadata['path'])).replace('REVISION', repr(metadata['observedRevision'])).replace('ENABLED', repr(enabled)).replace('__SHORTCUT__', repr(shortcut))
    entry = lambda: json.loads(settings_effects._script(ctx, settings_effects.STARTED, 'look'))
    file = '"${XDG_CONFIG_HOME:?}"/autostart/putgd.desktop'
    move = lambda a, b: ctx.expect(ctx.shell('mv -- %s %s' % (a, b))['returncode'] == 0, 'the login entry is moved')

    def on_the_page():
        # Mint's Qt passes on none of put.gd's own names; its profile says what a screen reader calls this switch.
        heard = {} if ctx.profile.get('at_spi', {}).get('object_names', True) else ctx.profile['settings']['live_controls']['launchAtLogin']
        switch = ctx.accessible({'owned': True, **({'name': heard['name'], 'role': heard['role']} if heard else {'objectName': 'launchAtLogin'})})
        in_turn.found(ctx, the_open_page_shows_start_at_login=[bool(node['states'].get('checked')) for node in switch])
        return [bool(node['states'].get('checked')) for node in switch] == [True]

    def at_login():
        started = entry()
        in_turn.found(ctx, the_login_entry_starts=started and started.rsplit('/', 1)[-1])
        ctx.expect(bool(started), 'the login entry is there')
    try:
        in_turn.act(ctx, lambda: _shell(ctx, script, 'external atomic config edit in private profile'),
                    lambda: ctx.wait(on_the_page, 'the open Settings show the new value'), shows='the open Settings show the new value')
        after = _result(ctx, 'settings.get')
        ctx.expect(after['metadata']['validation']['ok'], 'external document validates')
        ctx.expect(after['metadata']['acceptedRevision'] != metadata['acceptedRevision'], 'watcher accepted a new revision')
        ctx.wait(entry, 'the login entry is written')
        # Red: the entry is not there.
        in_turn.look(ctx, lambda: move(file, file + '.kept'), at_login, lambda: move(file + '.kept', file), shows='the login entry is there')
        settings.binding(ctx, 'clipboard', shortcut)
        ctx.frame('after', window='settings')
        # Red: the desktop never got the new shortcut.
        in_turn.look(ctx, lambda: settings_effects._set_behind(ctx, 'clipboard', ''), lambda: settings_effects._press_starts(ctx, 'clipboard', shortcut),
                     lambda: settings_effects._set_behind(ctx, 'clipboard', shortcut), shows=shortcut + ' starts clipboard')
    except Exception:
        _failure_frame(ctx)
        raise
    finally:
        current = _result(ctx, 'settings.get')
        _result(ctx, 'settings.patch', {'expectedRevision': current['metadata']['observedRevision'],
                                     'patch': {'preferences': {'launchAtLogin': document.get('preferences', {}).get('launchAtLogin', False)},
                                               'actions': {'clipboard': {'shortcut': old_shortcut}}}})
    in_turn.end(ctx)


# The put.gd processes of this private session, as the system lists them.
RUNNING = '''python3 - <<'PYRUNNING'
import os, pathlib
found = 0
for p in pathlib.Path('/proc').iterdir():
    try:
        if p.name.isdigit() and p.stat().st_uid == os.getuid() and pathlib.Path(os.readlink(p / 'exe')).name == 'putgd':
            env = dict(x.split(b'=', 1) for x in (p / 'environ').read_bytes().split(b'\\0') if b'=' in x)
            found += env.get(b'XDG_RUNTIME_DIR', b'').decode() == os.environ['XDG_RUNTIME_DIR']
    except OSError:
        pass
print(found)
PYRUNNING'''


@recipe('event.single-instance', needs=('app-profile',), timeout=240, red=in_turn.red)
@in_turn.check
def single_instance(ctx: Context):
    """put.gd is started again while it runs without a window: the one that runs opens its window, and no second one stays."""
    _private(ctx)
    scope = ctx._fixture_manager.scope
    epoch = [_result(ctx, 'ui.snapshot')['residentEpoch']]
    ctx.expect(not _window_ready(ctx, 'settings'), 'no window is open')

    def opened():
        ctx.wait(lambda: _window_ready(ctx, 'settings'), 'the window opens')
        ctx.expect(ctx.geometry('settings')['pid'] == _result(ctx, 'ui.snapshot')['diagnostics']['ui']['pid'],
                   'the window belongs to the put.gd that ran before')

    def same():
        goes_on = _result(ctx, 'ui.snapshot')['residentEpoch'] == epoch[0]
        in_turn.found(ctx, the_put_gd_that_ran_before_goes_on=goes_on)
        ctx.expect(goes_on, 'the put.gd that ran before goes on')

    def one():
        running = int(_shell(ctx, RUNNING, "put.gd's processes are listed"))
        in_turn.found(ctx, put_gd_processes=running)
        ctx.expect(running == 1, 'only one put.gd runs')
    in_turn.act(ctx, lambda: _shell(ctx, 'putgd-launcher', 'the second start ends by itself', timeout=15), opened, shows='the window opens', kept=in_turn.SCREEN)
    # Red: another process with put.gd's name runs in the same session.
    another = []
    in_turn.look(ctx, lambda: another.append(_second_one(ctx, scope)), one, lambda: scope.stop(another.pop()), shows='only one put.gd runs')

    def replaced():
        ctx.fixture('resident-lifecycle').restart()
    # Red: a new put.gd took the place of the running one.
    in_turn.look(ctx, replaced, same, lambda: epoch.insert(0, _result(ctx, 'ui.snapshot')['residentEpoch']), shows='the put.gd that ran before goes on')
    in_turn.end(ctx)


def _second_one(ctx, scope):
    path = scope.root + '/second/putgd'
    _shell(ctx, 'mkdir -p %s && cp "$(readlink -f "$(command -v python3)")" %s' % (shlex.quote(path.rsplit('/', 1)[0]), shlex.quote(path)), 'a second program is there')
    return scope.launch([path, '-c', 'import time; time.sleep(300)'], name='second-putgd')


@recipe('event.ui-helper-crash', desktop_drawn=True, needs=('app-profile',), timeout=240, red=in_turn.red)
@in_turn.check
def ui_helper_crash(ctx: Context):
    """put.gd's window process dies: put.gd says that the window couldn't be opened, runs on, and opens a new one when asked."""
    _private(ctx)
    epoch = _result(ctx, 'ui.snapshot')['residentEpoch']
    crashed = []
    told = lambda: _told(ctx, 'Action failed', "Couldn't open the window. Try opening it again from the tray.", 'put.gd says that the window is gone')

    def closed():
        _show_window(ctx, 'history')
        ctx.click('windowClose', window='history')
        ctx.wait(lambda: not _window_ready(ctx, 'history'), 'the window is closed')

    def crash():
        crashed[:] = [_kill_window(ctx)]
    # Red: the window is closed as usual, which put.gd has nothing to say about.
    if not ctx.red:
        crash()
    in_turn.look(ctx, closed, told, crash, shows='put.gd says that the window is gone')
    ctx.frame('after-crash')
    ctx.expect(_result(ctx, 'ui.snapshot')['residentEpoch'] == epoch, 'resident survives helper crash')
    _show_window(ctx, 'history')
    restarted = _result(ctx, 'ui.snapshot')['diagnostics']['ui']['pid']
    ctx.expect(restarted > 1 and restarted != crashed[0], 'next view creates a new UI helper')
    ctx.frame('recovered', window='history')
    _message_closed(ctx)
    in_turn.end(ctx)


def _message_closed(ctx):
    """Plasma keeps the message about the crash on the screen, and the next check would find it in its way (#3212)."""
    try:
        tray._earlier_banners_away(ctx)
    except RecipeFailed as error:
        raise RecipeBlocked('the message that this check caused stays on the screen: ' + str(error)) from error


def _kill_window(ctx):
    """Kill the window's process, that one only, and say which it was."""
    _show_window(ctx, 'history')
    before = _result(ctx, 'ui.snapshot')
    pid = before['diagnostics']['ui']['pid']
    ctx.expect(isinstance(pid, int) and pid > 1, 'inspect identifies the live UI helper PID')
    ctx.note('UI helper crash target PID: ' + str(pid) + '; resident epoch: ' + before['residentEpoch'])
    ctx.frame('before', window='history')
    # pidfd eliminates PID reuse between validation and the fatal signal. Check
    # ownership, executable and private runtime before killing exactly one PID.
    script = '''python3 - <<'PYKILL'
import os, pathlib, signal
pid = PID
fd = os.pidfd_open(pid)
try:
    p = pathlib.Path('/proc') / str(pid)
    assert p.stat().st_uid == os.getuid()
    assert pathlib.Path(os.readlink(p / 'exe')).name == 'putgd-ui'
    env = dict(x.split(b'=', 1) for x in (p / 'environ').read_bytes().split(b'\\0') if b'=' in x)
    assert env[b'XDG_RUNTIME_DIR'].decode() == os.environ['XDG_RUNTIME_DIR']
    signal.pidfd_send_signal(fd, signal.SIGKILL)
finally:
    os.close(fd)
PYKILL'''.replace('PID', str(pid))
    _shell(ctx, script, 'kill the inspected UI helper only')
    ctx.wait(lambda: _result(ctx, 'ui.snapshot')['diagnostics']['ui']['pid'] == 0, 'resident observes helper death')
    return pid


@recipe('event.clipboard-changed', needs=('events.slow-upload',), destinations=('local',), desktop_drawn=True,
        timeout=240, red=in_turn.red)
@in_turn.check
def clipboard_changed(ctx: Context):
    """Something else is copied during an upload: it stays on the clipboard, and put.gd says that the link wasn't copied."""
    from .breaks import write_clipboard
    f = _upload(ctx)
    server = ctx.fixture('loopback-s3')
    server.control(stallSeconds=120)
    _show_window(ctx, 'history')
    ctx.frame('before', window='history')
    clipboard = _fixture(ctx, 'events.clipboard')
    text = clipboard['text']
    ctx.wait(lambda: ctx.clipboard_text() == text, 'new clipboard text is owned by external tool')
    ended = []

    def ends():
        server.control()
        ended[:] = [ctx.wait(lambda: (o if (o := _operation(ctx, f['operationId'])).get('copyStatus') == 'suppressed' else None),
                             'automatic link copy suppressed', timeout=f['timeoutSeconds'])]
    said = "put.gd says that the link wasn't copied"
    in_turn.act(ctx, ends, lambda: _told(ctx, 'Upload complete', 'Link not copied because your clipboard changed. Copy it from History.', said, timeout=5), shows=said)
    op = ended[0]
    ctx.expect(op['items'] and all(i['uploadStatus'] == 'uploaded' for i in op['items']), 'upload succeeds despite clipboard change')

    def kept():
        same = ctx.clipboard_text() == text
        in_turn.found(ctx, on_the_clipboard='what was copied during the upload' if same else 'something else')
        ctx.expect(same, 'what was copied during the upload is still on the clipboard')
    # Red: put.gd's link is on the clipboard after all.
    link = f['link'] or op['items'][0]['link']
    in_turn.look(ctx, lambda: write_clipboard(ctx, link), kept, lambda: write_clipboard(ctx, text), shows='what was copied during the upload is still on the clipboard')
    ctx.frame('after', window='history')
    in_turn.end(ctx)


@recipe('event.network-stall', needs=('events.slow-upload',), destinations=('local',), desktop_drawn=True, timeout=480,
        red=in_turn.red)
@in_turn.check
def server_stall(ctx: Context):
    """The storage server takes the upload and never answers: no privileged network rule, so it runs on a real desktop too."""
    f = _upload(ctx)
    ctx.fixture('loopback-s3').control(stallSeconds=900)
    _show_window(ctx, 'history')
    ctx.frame('before', window='history')

    def ends():
        ctx.wait(lambda: _operation(ctx, f['operationId']).get('state') in ('completed', 'failed', 'partial'), 'the stalled upload ends', timeout=330)

    def not_uploaded():
        op = _operation(ctx, f['operationId'])
        items = [[i.get('uploadStatus'), (i.get('error') or {}).get('code')] for i in op['items']]
        in_turn.found(ctx, the_upload=op['state'], its_file=items)
        ctx.expect(op['state'] in ('failed', 'partial') and any(status in ('failed', 'unknown') and code for status, code in items),
                   'the upload counts as failed and says why')

    def tray():
        shown = [step.get('activity') for step in _result(ctx, 'ui.snapshot')['diagnostics'].get('trayIcon', {}).get('history', [])]
        in_turn.found(ctx, the_tray_icon_showed=shown)
        ctx.expect('failed' in shown, 'the tray icon showed the failure')
    # Red: each is looked at while the upload still waits for the server.
    said = 'put.gd says that the upload failed'
    in_turn.act(ctx, lambda: in_turn.act(ctx, lambda: in_turn.act(ctx, ends, not_uploaded, shows='the upload counts as failed and says why'),
                                         lambda: _told(ctx, 'Finished with errors', 'Upload failed', said, timeout=5), shows=said),
                tray, shows='the tray icon showed the failure')
    ctx.frame('after', window='history')
    in_turn.end(ctx)


@recipe('event.network-stall', needs=('events.slow-upload',), destinations=('local',), desktop_drawn=True, timeout=180)
def network_stall(ctx: Context):
    """Drop packets to precisely the fixture port; never change a global policy."""
    f = _upload(ctx)
    controllers = _fixture(ctx, 'events.controllers')
    _show_window(ctx, 'history')
    ctx.frame('before', window='history')
    # The core stages the narrow privileged rule and registers rollback before
    # mutation. Its independent finalizer also covers setup/deadline failures.
    table = controllers['network_stall'](f['address'], f['port'])
    try:
        # The tiny request may already be written when the event occurs. On
        # loopback, also drop this server's response packets in the same owned
        # table so a delayed successful response cannot escape the stall.
        _shell(ctx, f'sudo -n /usr/sbin/nft add rule inet {table} output ip saddr 127.0.0.1 tcp sport {f["port"]} counter drop',
               'stall only the loopback fixture response direction')
        op = ctx.wait(lambda: (o if (o := _operation(ctx, f['operationId'])).get('state') in ('failed', 'partial') else None),
                      'stalled upload reaches bounded failure', timeout=f['timeoutSeconds'])
        counters = json.loads(_shell(ctx, f'sudo -n /usr/sbin/nft -j list table inet {table}', 'read real packet-drop counters'))
        count = sum(expr['counter'].get('packets', 0) for row in counters['nftables']
                    for expr in row.get('rule', {}).get('expr', []) if 'counter' in expr)
        ctx.note('Endpoint packet-drop witness: ' + str(count) + ' packets')
        ctx.expect(count > 0, 'nft actually dropped upload packets')
        ctx.expect(any(i.get('uploadStatus') in ('failed', 'unknown') and i.get('error', {}).get('code') for i in op['items']), 'inspect exposes per-item upload error or retained unknown outcome')
        if any(i.get('uploadStatus') == 'unknown' for i in op['items']):
            ctx.note('Publication outcome remains unknown for operation ' + f['operationId'] + '; reconcile its retained identity before any retry')
        _notice(ctx, 'failed')
        ctx.frame('after', window='history')
        ctx.review('Inspect the saved tray frame for the attention latch; resident tray state does not expose the latch.')
    except Exception:
        _failure_frame(ctx)
        raise
    finally:
        # Core owns idempotent teardown, including on an expired recipe deadline.
        ctx.note('Owned nft table cleanup registered with events.controllers: ' + table)


def _feed(ctx: Context, fixture_name='events.update-feed'):
    """Resident launch must inherit this guest-only feed, before any check.

    Descriptor: url (loopback base), residentPid, version, channel, root.
    A guest-local HTTP server serves root; the fixture owns/cleans its PID and
    verifies request receipts. Tagged package bytes are required, never relabelled.
    """
    _private(ctx)
    f = _fixture(ctx, fixture_name)
    url = urlsplit(f['url'])
    ctx.expect(url.scheme == 'http' and url.hostname == '127.0.0.1' and url.port is not None
               and not url.username and not url.password and not url.query and not url.fragment, 'only a guest loopback feed')
    pid = f['residentPid']
    ctx.expect(isinstance(pid, int) and pid > 1, 'fixture identifies resident PID')
    script = '''python3 - <<'PYFEED'
import os, pathlib
p = pathlib.Path('/proc') / str(PID)
assert p.stat().st_uid == os.getuid()
env = dict(x.split(b'=', 1) for x in (p / 'environ').read_bytes().split(b'\\0') if b'=' in x)
assert env[b'PUTGD_UPDATE_FEED_URL'].decode() == __FEED_URL__
assert env[b'XDG_RUNTIME_DIR'].decode() == os.environ['XDG_RUNTIME_DIR']
PYFEED'''.replace('PID', str(pid)).replace('__FEED_URL__', repr(f['url']))
    _shell(ctx, script, 'resident is pinned to local test feed before checking')
    status = _result(ctx, 'update.status')
    if not status['build']['supported']:
        ctx.blocked('Update flow needs tagged package bytes: ' + status['build'].get('reason', 'unsupported'), issue=682)
    ctx.expect(status['channel'] == f['channel'], 'fixture feed matches active channel')
    # Keep serving separate from this lane: the core owns server startup/teardown.
    feed = {'schema': 1, 'channel': f['channel'], 'release': {'version': f['version'], 'tag': 'v' + f['version'], 'assets': {}}}
    script = '''python3 - <<'PYWRITE'
import json, os, pathlib, tempfile
root = pathlib.Path(ROOT)
assert root.resolve().is_relative_to(pathlib.Path(os.environ['XDG_STATE_HOME']).resolve())
fd, name = tempfile.mkstemp(prefix='.feed-', dir=root)
try:
    with os.fdopen(fd, 'w') as out: json.dump(FEED, out)
    os.replace(name, root / CHANNEL)
finally:
    if os.path.exists(name): os.unlink(name)
PYWRITE'''.replace('ROOT', repr(f['root'])).replace('FEED', repr(feed)).replace('CHANNEL', repr(f['channel'] + '.json'))
    _shell(ctx, script, 'publish synthetic feed inside guest')
    return f


def _available(ctx: Context, f):
    status = _result(ctx, 'update.status')
    ctx.expect(status['result']['latest'] == f['version'] and status['result']['updateAvailable'], 'resident reports the fixture update')
    return status


@recipe('event.update-found', needs=('events.update-feed',), desktop_drawn=True, timeout=240, red=in_turn.red)
@in_turn.check
def update_found(ctx: Context):
    """A check finds a newer version, and Settings name it. The notice and the tray item have checks of their own."""
    from . import history
    f = _feed(ctx)
    has = lambda version: f['publish']({'schema': 1, 'channel': f['channel'], 'release': {'version': version, 'tag': 'v' + version, 'assets': {}}})
    _show_window(ctx, 'history')
    ctx.frame('before', window='history')

    def named():
        _result(ctx, 'update.check')
        ctx.view('ui.show', {'view': 'updates'})

        def says():
            words = history._drawn_words(ctx, 'settings', 'updateStatus', 6).replace('- ', '-')     # a version may break at its hyphen
            in_turn.found(ctx, the_page_says=words)
            return f['version'] + ' is available' in words
        ctx.wait(says, 'the page names the newer version')
    # Red: the server has only an old version.
    in_turn.look(ctx, lambda: has(f['version'].replace('99.1231.999', '26.101.1')), named, lambda: has(f['version']), shows='the page names the newer version')
    _available(ctx, f)
    ctx.frame('after', window='settings')
    in_turn.end(ctx)


@recipe('shell.app-menu-check-updates', needs=('events.update-feed',))
def app_menu_check_updates(ctx: Context):
    f = _feed(ctx)
    _show_window(ctx, 'history')
    status = _result(ctx, 'update.status')
    before = status.get('attemptedAt')
    available = status['supported'] and (status['result'] or {}).get('updateAvailable')
    ctx.frame('before', window='history')
    ctx.click('applicationMenu', window='history')
    ctx.click_accessible({'owned': True, 'pid': ctx.geometry('history')['pid'],
                          'role': 'menu item', 'name': 'Update available' if available else 'Check for updates'})
    ctx.wait(lambda: _result(ctx, 'update.status').get('attemptedAt') != before, 'menu triggers a new check')
    ctx.wait(lambda: not _result(ctx, 'update.status')['checking'], 'menu check finishes', timeout=60)
    _available(ctx, f)
    _result(ctx, 'ui.viewState')
    ctx.frame('after', window='settings')


@recipe('shell.update-available-link', needs=('events.update-feed',))
def update_available_link(ctx: Context):
    f = _feed(ctx)
    _result(ctx, 'update.check')
    _available(ctx, f)
    _show_window(ctx, 'history')
    ctx.frame('before', window='history')
    ctx.click('applicationMenu', window='history')
    ctx.click_accessible({'owned': True, 'pid': ctx.geometry('history')['pid'],
                          'role': 'menu item', 'name': 'Update available'})
    _result(ctx, 'ui.viewState')
    ctx.frame('after', window='settings')
    ctx.review('Saved frame must show Updates scrolled into view; ui.viewState has no scroll-position assertion.')


def _asks_for_updates(ctx: Context, ask):
    """ASK, a command from outside put.gd, makes put.gd ask the update server; the answer and the Settings window then name the newer version."""
    from . import history
    f = _feed(ctx)
    _show_window(ctx, 'history')
    ctx.expect(not f['ledger'](), 'put.gd has not asked the update server yet')
    shows = 'after the command the page names the newer version'

    def command():
        answer = ask()
        ctx.expect((answer.get('result') or {}).get('latest') == f['version'], 'the answer names the newer version')
        ctx.expect([request['route'] for request in f['ledger']()] == ['feed'], 'the update server was asked once')

    def named():
        ctx.view('ui.show', {'view': 'updates'})

        def says():
            words = history._drawn_words(ctx, 'settings', 'updateStatus', 6).replace('- ', '-')     # a version may break at its hyphen
            in_turn.found(ctx, the_page_says=words, times_the_server_was_asked=len(f['ledger']()))
            return f['version'] + ' is available' in words
        ctx.wait(says, shows)
    # Red: the page is read before anybody has given the command.
    in_turn.act(ctx, command, named, shows=shows)
    ctx.frame('after', window='settings')


@recipe('cli.update', needs=('events.update-feed',), timeout=240, red=in_turn.red)
@in_turn.check
def cli_update(ctx: Context):
    """putgd-cli update.check. Not shown here: --install-update, --update-info, --check-update and --open-software-updates."""
    from .agents import _cli
    _asks_for_updates(ctx, lambda: _cli(ctx, 'update.check'))
    in_turn.end(ctx)


@recipe('mcp.updates', needs=('events.update-feed', 'mcp'), timeout=240, red=in_turn.red)
@in_turn.check
def mcp_updates(ctx: Context):
    """check_for_updates and get_update_status. Not shown here: install_update, restart_after_update and open_software_updates."""
    from .agents import _mcp

    def ask():
        _mcp(ctx, 'check_for_updates')
        return _mcp(ctx, 'get_update_status')
    _asks_for_updates(ctx, ask)
    in_turn.end(ctx)


@recipe('notification.update-available', needs=('events.update-notification',), desktop_drawn=True, timeout=1000)
def update_notification(ctx: Context):
    _feed(ctx, 'events.update-notification')
    status = _result(ctx, 'update.status')
    ctx.expect(status['notifies'], 'fresh stable build is eligible for notification')
    ctx.frame('before')
    # No manual check: that marks a version seen and suppresses the daily toast.
    _notice_timeout = 960
    ctx.wait(lambda: any('update' in n.get('summary', '').casefold() for n in ctx.notifications()),
             'real scheduled update notification', timeout=_notice_timeout)
    ctx.frame('after')
    ctx.blocked('Scheduled notification observed; opening its release-notes action needs the notification-action/real browser handler fixture')


@recipe('settings.update-links', needs=('events.update-feed', 'events.browser-handler'), desktop_drawn=True)
def update_links(ctx: Context):
    ctx.blocked('Needs a real disposable browser plus launched-handler URL/PID witness; do not fetch/download a synthetic nonexistent release from GitHub')


@recipe('settings.open-software-updates', needs=('events.software-updates-handler',), desktop_drawn=True)
def software_updates(ctx: Context):
    ctx.blocked('Needs an isolated enabled lab package repository and a real software-centre launch witness; the guest must never use a live upgrade feed')


@recipe('confirm.switch-older', needs=('events.older-update-feed',), desktop_drawn=True)
def switch_older(ctx: Context):
    ctx.blocked('Needs signed disposable AppImage switch fixture and confirmation controls; no install against a real release')


@recipe('event.display-changed', needs=('events.controllers',), desktop_drawn=True)
def display_changed(ctx: Context):
    """Change real guest topology while the production region selector is open."""
    _guest(ctx)
    observation = ctx.profile.get('selector_accessible', {}).get('query')
    if not isinstance(observation, dict):
        ctx.blocked('Core selector observation profile is unavailable; needs the owned-focus/Shell hook from PR #767 (tracked by #682)', issue=682)
    controllers = _fixture(ctx, 'events.controllers')
    identity = _result(ctx, 'action.invoke', {'action': 'region'})['operationId']
    terminal = False
    try:
        ctx.wait(lambda: selectors.acquiring(_operation(ctx, identity)), 'region selection is acquiring')
        def selector():
            nodes = ctx.accessible(dict(observation, name='Capture region'))
            if len(nodes) > 1:
                ctx.blocked('Native selector observation is ambiguous', issue=682)
            return nodes[0] if nodes else None
        node = ctx.wait(selector, 'live native selector observation', timeout=10)
        rect = node.get('rect')
        if not isinstance(rect, (list, tuple)) or len(rect) != 4 or rect[2] <= 0 or rect[3] <= 0:
            ctx.blocked('Native selector observation has no usable display bounds', issue=682)
        ctx.frame('selector-before-display-change')
        # Pick a different size from the live selector, not a fixed assumed mode.
        size = '1280x720+0+0' if rect[2] != 1280 else '1600x900+0+0'
        changed = controllers['display_change'](size)
        ctx.expect(changed['ok'], 'QMP and native output readback verify topology mutation')
        op = ctx.wait(lambda: (o if (o := _operation(ctx, identity))['state'] in ('failed', 'cancelled') else None),
                      'display change terminates selection')
        terminal = True
        ctx.expect(op['error']['code'] == 'display_changed', 'selection reports the actual topology event')
        ctx.expect(not op.get('items'), 'display change does not publish a capture')
        ctx.frame('after-display-change')
    finally:
        if not terminal:
            _result(ctx, 'operation.cancel', {'id': identity})


@recipe('event.panel-theme-changed', desktop_drawn=True, timeout=240, red=in_turn.red)
@in_turn.check
def panel_theme_changed(ctx: Context):
    """The desktop's theme changes between light and dark: the tray icon gets the colour for the new panel."""
    _guest(ctx)
    spec = ctx.profile.get('events', {}).get('panelTheme')
    if ctx.profile.get('compositor', {}).get('kind') == 'kwin-script':
        spec = _plasma_colour_schemes(ctx)
    elif 'omarchy' in ctx.environment['desktop']:
        spec = _omarchy_themes(ctx)
    elif ctx.profile.get('notification_server') == 'budgie-daemon':
        spec = _budgie_styles(ctx)
    elif 'nixos' in ctx.environment['desktop']:
        spec = _waybar_styles(ctx)
    if not spec:
        ctx.blocked('Profile needs reversible native panelTheme commands and light/dark theme names')
    read, write = spec['read'], spec['write']
    ctx.expect(isinstance(read, list) and isinstance(write, list) and read and write, 'profile supplies theme argument vectors')
    ctx.fixture('launcher')   # costs nothing, and makes sure that there is a cleanup to join
    _share_session_dconf(ctx, spec.get('sessionDconf'))
    _panel_theme_event(ctx, spec, read, write)
    in_turn.end(ctx)


def _omarchy_themes(ctx: Context):
    """Omarchy's bar has the colours of its theme, and its own commands change that."""
    from .hyprland import THEMES, theme_programs
    source = _result(ctx, 'ui.snapshot')['diagnostics']['trayTint']['source']
    if source != 'omarchy-theme':
        ctx.blocked("put.gd takes the panel's colours from " + source + ", and this check changes only Omarchy's theme")
    names = {'light' if light else 'dark': name for name, light in THEMES.items()}
    read, write = theme_programs()
    return dict(names, read=read, write=write)


# A person changes Waybar's colours with a style.css of their own, which it takes instead of the system's, and a signal that makes it read that.
# These are the rules of tools/lab/nixos66/nightly-image.nix with light colours.
WAYBAR = r'''import os, signal, sys, time
LIGHT = """* { font-family: "Noto Sans", "Symbols Nerd Font", "Font Awesome 6 Free"; font-size: 13px; min-height: 0; }
window#waybar { background: #eff1f5; color: #4c4f69; border-bottom: 1px solid #ccd0da; }
#workspaces button { padding: 0 8px; color: #6c6f85; border-radius: 0; }
#workspaces button.active { color: #1e1e2e; background: #bcc0cc; }
#workspaces button:hover { background: #dce0e8; }
#clock { font-weight: bold; }
#tray { padding: 0 10px; }
"""
what, folder = sys.argv[1], os.path.expanduser('~/.config/waybar')
file = folder + '/style.css'

def now():
    if not os.path.lexists(folder):
        return 'own'
    if os.listdir(folder) == ['style.css'] and open(file).read() == LIGHT:
        return 'light'
    sys.exit('Waybar has a configuration of its user here')

def bar():
    found = []
    for pid in filter(str.isdigit, os.listdir('/proc')):
        try:
            if os.stat('/proc/' + pid).st_uid == os.getuid() and open('/proc/' + pid + '/comm').read().strip() in ('waybar', '.waybar-wrapped'):
                found.append(int(pid))
        except OSError:
            pass
    if len(found) != 1:
        sys.exit('%d Waybars run here' % len(found))
    return found[0]

before = now()
if what == 'now':
    print(before)
elif what == 'again' or what != before:
    pid = bar()
    if what == 'light':
        os.makedirs(folder)
        with open(file, 'w') as out:
            out.write(LIGHT)
    elif what == 'own':
        os.unlink(file)
        os.rmdir(folder)
    os.kill(pid, signal.SIGUSR2)
    time.sleep(2)       # it closes its bar and opens a new one
'''


def _waybar_styles(ctx: Context):
    """The bar of NixOS's guest has the colours of a file, and its user gives it another one."""
    program = ['python3', '-c', WAYBAR]
    now = ctx.shell(shlex.join([*program, 'now']))
    if now['returncode'] or now['stdout'].strip() != 'own':
        ctx.blocked("Waybar already has a configuration of its user here, and this check doesn't touch that")
    # A new bar in the old colours first: put.gd's icon has to come back on it. If it is gone after the change, the colours are the reason.
    _shell(ctx, shlex.join([*program, 'again']), 'Waybar reads its configuration again')
    return {'light': 'light', 'dark': 'own', 'read': [*program, 'now'], 'write': program, 'prove_light': True}


def _budgie_styles(ctx: Context):
    """Budgie draws its panel in its own style, #161616 whatever its "Dark theme" switch says, and white with the theme HighContrast
    (src/theme/common/_colors.scss of 10.10.2). The panel of every other theme that Fedora's Budgie brings is dark too."""
    # The desktop's own settings: ctx.shell has the run's private folders.
    settings = 'XDG_CONFIG_HOME="$HOME/.config" XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" gsettings '
    if _shell(ctx, settings + 'get com.solus-project.budgie-panel builtin-theme', "read whether Budgie's own style is on").strip() != 'true':
        ctx.blocked("Budgie's own style is off here, and this check knows only that one's light panel")
    program = lambda what, *names: ['sh', '-c', settings + what + ' org.gnome.desktop.interface gtk-theme' + ''.join(names), 'sh']
    return {'light': 'HighContrast', 'dark': 'Pocillo-dark', 'read': program('get'), 'write': program('set', ' "$1"'), 'prove_light': True}


# What the page Plasma Style does. A changed file takes the old one's place in ~/.config, and put.gd watches that folder. In a check it
# watches its private one instead, so the file gets there the same way.
PLASMA_STYLE = r'''import json, os, shutil, subprocess, sys
from pathlib import Path
what, spare = sys.argv[1], Path(sys.argv[2])
file, seen = Path.home() / '.config/plasmarc', Path(os.environ['XDG_CONFIG_HOME']) / 'plasmarc'
desktop = {**os.environ, 'XDG_RUNTIME_DIR': '/run/user/%d' % os.getuid()}
desktop.pop('XDG_CONFIG_HOME')
# The style of the global theme is in a folder that only the session names.
for line in subprocess.run(['systemctl', '--user', 'show-environment'], env=desktop, capture_output=True, text=True, check=True, timeout=20).stdout.splitlines():
    if line.startswith('XDG_CONFIG_DIRS='):
        desktop['XDG_CONFIG_DIRS'] = line.partition('=')[2]

def style(*words):
    return subprocess.run(['plasma-apply-desktoptheme', *words], env=desktop, capture_output=True, text=True, check=True, timeout=20).stdout

def now():
    return next(line.split()[1] for line in style('--list-themes').splitlines() if '(current' in line)

def write(path, content):
    if content is None:
        path.unlink(missing_ok=True)
    else:
        new = path.with_name('.putgd-check-' + path.name)
        new.write_text(content)
        new.chmod(0o600)
        os.replace(new, path)

if what == 'now':
    print(now())
elif what == 'keep':
    if os.path.lexists(seen):
        sys.exit('put.gd has a style of its own here')
    spare.write_text(json.dumps([now(), file.read_text() if file.exists() else None]))
elif what == 'forget':
    write(seen, None)
else:
    name, own = json.loads(spare.read_text())
    style(what)
    if what == name:        # the file as it was: it may have named no style, which leaves it to the global theme
        write(file, own)
    write(seen, file.read_text() if file.exists() else None)
'''


def _plasma_styles(ctx: Context):
    """Kubuntu's and Debian's Plasma have a style with colours of its own, and the panel keeps those in every colour scheme."""
    scope = ctx._fixture_manager.scope
    code, spare = scope.root + '/plasma-style.py', scope.root + '/plasmarc'
    scope.write(code, PLASMA_STYLE.encode())
    program = lambda *what: ['python3', code, *what]
    _shell(ctx, shlex.join(program('keep', spare)), "keep the desktop's own Plasma style")
    scope.defer("the desktop's style no longer in the private profile", lambda: _put_back(
        ctx, shlex.join(program('forget', spare)), "put.gd no longer reads the desktop's style"), priority=680, guest_only=True)
    return {'light': 'breeze-light', 'dark': 'breeze-dark', 'read': program('now', spare),
            'write': ['sh', '-c', 'exec python3 "$1" "$3" "$2"', 'sh', code, spare], 'prove_light': True}


def _plasma_colour_schemes(ctx: Context):
    """Plasma draws its panel in the colour scheme's colours, unless its style has some of its own."""
    from .settings_effects import SCHEME
    ctx.fixture('app-profile')
    scope = ctx._fixture_manager.scope
    if _result(ctx, 'ui.snapshot')['diagnostics']['trayTint']['source'] == 'plasma-style':
        scope.initialize()
        return _plasma_styles(ctx)
    scope.initialize()
    code, spare = scope.root + '/colour-scheme.py', scope.root + '/kdeglobals'
    scope.write(code, SCHEME.encode())
    run = lambda *what: shlex.join(['python3', code, what[0], spare, *what[1:]])
    # A link and not a copy, as in settings_effects.themes(): put.gd has to see each change of the desktop's own file.
    link = '"$XDG_CONFIG_HOME/kdeglobals"'
    _shell(ctx, 'touch "$HOME/.config/kdeglobals" && test ! -e ' + link + ' && ln -s "$HOME/.config/kdeglobals" ' + link, "put.gd reads the desktop's colours")
    scope.defer("the desktop's colours no longer in the private profile", lambda: _put_back(
        ctx, 'if test -L ' + link + '; then rm ' + link + '; fi', "put.gd no longer reads the desktop's colours"), priority=680, guest_only=True)
    now, says = (_shell(ctx, run(what), 'read the colours of the desktop').strip() for what in ('now', 'says'))
    _shell(ctx, run('keep'), "keep the desktop's own colours")
    scope.defer("the desktop's own colours", lambda: _put_back(ctx, run('back', now, says), 'the desktop has its own colours back'), priority=690, guest_only=True)
    # A new user's file names no colours yet, and Plasma writes them only with a change: there and back.
    names = {'light': 'BreezeLight', 'dark': 'BreezeDark'}
    for name in (names['light'] if 'dark' in now.casefold() else names['dark'], now):
        _shell(ctx, run(name), 'change the colours of the desktop')
    tint = lambda: _result(ctx, 'ui.snapshot')['diagnostics']['trayTint']
    try:
        ctx.wait(lambda: tint()['source'] == 'kdeglobals', "put.gd reads the panel's colours from the colour scheme", timeout=15)
    except RecipeFailed:
        ctx.blocked("put.gd takes the panel's colours from " + tint()['source'] + ', and this check changes only the colour scheme')
    program = lambda *what: ['python3', code, *what]
    return dict(names, read=program('now', spare), write=['sh', '-c', 'exec python3 "$1" "$3" "$2"', 'sh', code, spare])


def _put_back(ctx: Context, script, what):
    """A step of the cleanup, which has its own time: it runs after the time limit too."""
    reply = ctx.shell(script, cleanup=True)
    ctx.expect(reply['returncode'] == 0, what)
    return reply['stdout']


def _share_session_dconf(ctx: Context, relative):
    """Let the resident read the session's dconf database until the check is over.

    The resident reads the theme with its own gsettings, whose dconf user
    database is $XDG_CONFIG_HOME/dconf/user: in the private profile, a database
    nothing writes, while every writer (Themes settings, gsettings, the profile's
    write vector) goes through dconf-service into the session's (#702). Only that
    directory is shared, by a link inside the run's private configuration home.
    """
    if relative is None:
        return
    parts = relative.split('/') if isinstance(relative, str) else []
    ctx.expect(parts and not relative.startswith('/') and all(p not in ('', '.', '..') for p in parts),
               'profile names the session dconf directory relative to the home directory')
    session = '"$HOME"/' + shlex.quote(relative)
    # Only this link goes away again: a folder that was there before is refused below and stays.
    ctx._fixture_manager.scope.defer('session dconf database unlinked from the private profile', lambda: _put_back(
        ctx, 'set -eu\nlink="$XDG_CONFIG_HOME/dconf"\n'
             'if test -L "$link" && test "$(readlink "$link")" = ' + session + '; then rm "$link"; test ! -L "$link"; fi\n',
        'unlink the session dconf database from the private profile'), priority=690, guest_only=True)
    # Keep mutation, verification and failure rollback in one target script.
    _shell(ctx, 'set -eu\nlink="$XDG_CONFIG_HOME/dconf"\n'
                'test -d ' + session + '\n'
                'test ! -L ' + session + '\n'
                'test ! -e "$link"\n'
                'test ! -L "$link"\n'
                'created=0\n'
                'rollback() { if test "$created" = 1; then\n'
                ' if test -L "$link"; then\n'
                '  if test "$(readlink "$link")" = ' + session + '; then rm "$link"; fi\n'
                ' fi\nfi; }\n'
                'trap rollback EXIT\n'
                'ln -sT ' + session + ' "$link"\n'
                'created=1\n'
                'test "$(readlink "$link")" = ' + session + '\n'
                'test -d "$link"\n'
                'trap - EXIT\n',
           'share the session dconf database with the private profile')


def _luminance(rgb):
    red, green, blue = (v / 3294.6 if v <= 10 else ((v / 255 + .055) / 1.055) ** 2.4 for v in rgb)
    return .2126 * red + .7152 * green + .0722 * blue


def _contrast(one, other):
    """As the WCAG counts it: 1 is no difference, 21 is black on white."""
    dark, light = sorted((_luminance(one), _luminance(other)))
    return (light + .05) / (dark + .05)


def _panel_theme_event(ctx: Context, spec, read, write):
    original = _shell(ctx, shlex.join(read), 'read existing native panel theme').strip()
    # gsettings prints a GVariant string; parse it as one shell word, then quote
    # it again. Do not execute arbitrary output from a desktop setting.
    values = shlex.split(original)
    ctx.expect(len(values) == 1, 'one native theme name')

    def restore():
        _put_back(ctx, shlex.join(write + [values[0]]), 'restore original native panel theme')
        restored = shlex.split(_put_back(ctx, shlex.join(read), 'verify native theme restoration').strip())
        ctx.expect(restored == values, 'native panel theme restored')
        ctx.note('Native panel theme restored: ' + restored[0])
    # Before the link to the session's settings goes: the theme is read through it.
    ctx._fixture_manager.scope.defer('native panel theme', restore, priority=700, guest_only=True)
    # A newly shared dconf database is observed by the resident's periodic
    # gsettings read. Do not choose the opposite tint from its stale baseline.
    if spec.get('sessionDconf'):
        expected = 'dark' if 'dark' in values[0].casefold() else 'light'
        before = ctx.wait(lambda: (t if (t := _result(ctx, 'ui.snapshot')['diagnostics']['trayTint'])['source'] == 'cinnamon-theme'
                                  and t['panel'] == expected else None),
                          'resident re-reads the shared native theme before baseline', timeout=15)
    else:
        before = _result(ctx, 'ui.snapshot')['diagnostics']['trayTint']
    target = spec['light'] if before['panel'] == 'dark' else spec['dark']
    ctx.note('Panel theme original: ' + values[0] + '; target: ' + target + '; resident tint: ' + json.dumps(before, sort_keys=True))
    _show_window(ctx, 'history')
    ctx.frame('before')
    glyphs = tray._published_glyphs(ctx)[0]
    wanted = lambda tint: tuple(int(tint['color'].lstrip('#')[-6:][i:i + 2], 16) for i in (0, 2, 4))
    place = []

    def look():
        """The icon's colour and the panel's, as the screen shows them and not as put.gd says. An icon nobody can see has the panel's."""
        try:
            place[:] = [tray._on_bar(ctx, glyphs)[0]]
        except DriverFailed:
            raise
        except RecipeFailed:
            if not place:
                raise       # else it was there before the change, and nothing of its shape stands out there now
        seen = tray._look(ctx, place[0])
        return seen.main_colour() if seen.solid else seen.panel, seen.panel
    near = lambda one, other: max(abs(a - b) for a, b in zip(one, other)) <= 64
    colour = lambda rgb: '#%02x%02x%02x' % tuple(rgb)
    icon, panel = look()
    ctx.note('before the change: icon %s, panel %s, contrast %.1f to 1' % (colour(icon), colour(panel), _contrast(icon, panel)))
    ctx.expect(near(icon, wanted(before)), 'before the change the icon on the panel has the colour for the old one')

    def change():
        _shell(ctx, shlex.join(write + [target]), 'change real desktop panel theme')
        changed = shlex.split(_shell(ctx, shlex.join(read), 'read actual native panel theme after event').strip())
        ctx.expect(changed == [target], 'native panel theme really changed')
        ctx.note('Native panel theme after event: ' + changed[0])
        if spec.get('prove_light'):
            # put.gd is asked for nothing on a panel that stayed as it was.
            light = target == spec['light']
            becomes = 'light' if light else 'dark'
            try:
                ctx.wait(lambda: (_luminance(look()[1]) > .5) == light, 'the panel is ' + becomes, timeout=20)
            except DriverFailed:
                raise
            except RecipeFailed:
                now = ''
                with beside_the_failure(ctx, 'which colour the panel has'):
                    now = '; it is ' + colour(look()[1])
                ctx.blocked('the panel did not become ' + becomes + ' with ' + target + now)

    def recoloured():
        def other():
            tint = _result(ctx, 'ui.snapshot')['diagnostics']['trayTint']
            icon, panel = look()
            in_turn.found(ctx, putgd_wants=tint['color'], the_icon_on_the_panel=colour(icon), the_panel=colour(panel),
                          contrast='%.1f to 1' % _contrast(icon, panel))
            return (tint['panel'] != before['panel'] and tint['color'] != before['color']
                    and near(icon, wanted(tint)) and not near(icon, wanted(before)))
        ctx.wait(other, 'the tray icon has the colour for the new panel', timeout=15)
    try:
        # Red: looked at before the theme changes.
        in_turn.act(ctx, change, recoloured, shows='the tray icon has the colour for the new panel', kept=in_turn.SCREEN)
        ctx.frame('after')
    except Exception:
        _failure_frame(ctx)
        raise
    restore()
    ctx.wait(lambda: _result(ctx, 'ui.snapshot')['diagnostics']['trayTint'] == before, 'tray tone restored')

def _fill_storage(ctx: Context, fixture_name):
    """Fill a core-owned, preflight-budgeted tmpfs; never the guest root.

    Descriptor: mountPath (private XDG_DATA_HOME subdirectory, an actual tmpfs
    mount used by ArtifactStore). The core mounts 1.5--2 GiB before starting the
    resident. Fill only until below its 1 GiB reserve, keeping journal headroom.
    The fixture must start with >192 MiB available above the reserve, so the
    response is caused by this real write rather than its initial capacity.
    """
    _guest(ctx)
    f = _fixture(ctx, fixture_name)
    ctx.expect(_result(ctx, 'settings.get')['effectiveLimits']['disk']['availableBytes'] > 3 * 64 * 1024 * 1024,
               'storage admission was possible before filling the filesystem')
    path = f['mountPath']
    # The marker and fill path are one recipe-owned file. Leave metadata space
    # for the resident journal; admission must fail on its normal disk reserve.
    script = r'''python3 - <<'PYFILL'
import json, os, pathlib
p = pathlib.Path(__MOUNT__)
root = pathlib.Path(os.environ['XDG_DATA_HOME']).resolve()
assert not p.is_symlink() and p.resolve().is_relative_to(root) and p.resolve() != root
assert p.stat().st_uid == os.getuid() and p.stat().st_mode & 0o077 == 0
# findmnt is read-only. Require a separate tmpfs mount of the exact path.
import subprocess
mount = json.loads(subprocess.check_output(['findmnt', '-J', '-M', str(p), '-o', 'TARGET,FSTYPE']))['filesystems']
assert len(mount) == 1 and mount[0]['target'] == str(p) and mount[0]['fstype'] == 'tmpfs'
v = os.statvfs(p)
assert 1536 * 1024**2 <= v.f_blocks * v.f_frsize <= 2 * 1024**3
fd = os.open(p / '.events-fill', os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
try:
    written = 0
    block = b'\0' * (1024**2)
    while (v := os.statvfs(p)).f_bavail * v.f_frsize >= 1024**3:
        assert written < 1100 * 1024**2
        written += os.write(fd, block)
    os.fsync(fd)
    print(json.dumps({'writtenBytes': written, 'availableBytes': v.f_bavail * v.f_frsize}))
finally:
    os.close(fd)
PYFILL'''.replace('__MOUNT__', repr(path))
    # Cleanup also runs if filling/expectation fails. The fixture creates a new
    # mount per run and guarantees .events-fill did not exist before this call.
    cleanup = r'''python3 - <<'PYCLEAN'
import os, pathlib, stat
p = pathlib.Path(__MOUNT__) / '.events-fill'
if p.exists():
    s = p.lstat()
    assert stat.S_ISREG(s.st_mode) and s.st_uid == os.getuid() and s.st_mode & 0o077 == 0
    p.unlink()
PYCLEAN'''.replace('__MOUNT__', repr(path))
    return script, cleanup


def _asked(ctx: Context, method, params):
    """What put.gd answers, also when it says no: (result, error)."""
    response = ctx.cli(method, json.dumps(params))
    ctx.expect(response['returncode'] in (0, 1), 'resident returned an action response')
    reply = json.loads(response['stdout'])
    return (None, reply['error']) if reply.get('ok') is False else (reply['result'] if 'ok' in reply else reply, None)


def _no_space(error):
    """put.gd refuses because of the space, with numbers that add up."""
    if (error or {}).get('code') != 'disk_space_insufficient':
        return False
    free, reserve, required = (error['details'][name] for name in ('freeBytes', 'reserveBytes', 'requiredBytes'))
    return free < reserve + required


@recipe('event.disk-full-import', needs=('events.import-storage',), desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def disk_full_import(ctx: Context):
    """The disk with put.gd's data is full: copied text is not taken, and put.gd says that there is too little space."""
    fill, free = _fill_storage(ctx, 'events.import-storage')
    _fixture(ctx, 'events.clipboard')
    _show_window(ctx, 'history')
    ctx.frame('before', window='history')

    def refused():
        result, error = _asked(ctx, 'action.invoke', {'action': 'clipboard'})
        state = 'refused at once'
        if result is not None:
            identity = result.get('operationId', result.get('id'))
            ctx.note('Constrained-storage operation: ' + str(identity))
            done = ctx.wait(lambda: (o if (o := _operation(ctx, identity)).get('state') in ('completed', 'failed', 'partial') else None), 'the import ends', timeout=30)
            state, error = done['state'], done.get('error')
        in_turn.found(ctx, the_import=state, because=(error or {}).get('code'), free_bytes=((error or {}).get('details') or {}).get('freeBytes'))
        ctx.expect(state != 'completed' and _no_space(error), 'the text is not taken, because the disk is full')

    def said():
        told = lambda: [html.unescape(n.get('summary', '') + ': ' + n.get('body', '')) for n in ctx.notifications()]
        try:
            ctx.wait(lambda: any('Not enough free disk space' in text for text in told()), 'put.gd says that there is too little space', timeout=5)
        finally:
            in_turn.found(ctx, put_gd_told_the_desktop=told())
    try:
        _shell(ctx, fill, 'fill isolated artifact tmpfs below reserve')
        # Red: first the disk has room, so the text is taken; and the notice is looked for before anything was refused.
        in_turn.act(ctx, lambda: in_turn.look(ctx, lambda: _shell(ctx, free, 'give the space back'), refused,
                                              lambda: _shell(ctx, fill, 'fill isolated artifact tmpfs below reserve'), shows='the text is not taken, because the disk is full'),
                    said, shows='put.gd says that there is too little space')
        ctx.frame('after', window='history')
    except Exception:
        _failure_frame(ctx)
        raise
    finally:
        _shell(ctx, free, 'release only this recipe fill file')
    in_turn.end(ctx)


@recipe('event.disk-full-record', needs=('events.record-storage',), desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def disk_full_record(ctx: Context):
    """The disk with put.gd's data is full: a recording isn't even prepared, and put.gd says that there is too little space to record."""
    fill, free = _fill_storage(ctx, 'events.record-storage')
    _show_window(ctx, 'history')
    ctx.frame('before', window='history')

    def refused():
        result, error = _asked(ctx, 'recording.prepare', {'target': {'kind': 'region', 'rect': [0, 0, 320, 240]}, 'format': 'mp4', 'fps': 15})
        try:
            in_turn.found(ctx, the_recording='refused' if error else 'taken on', because=(error or {}).get('code'), put_gd_says=(error or {}).get('message'))
            ctx.expect(_no_space(error) and 'Not enough free disk space to record' in error['message'], 'the recording is refused, because the disk is full')
        finally:
            if result is not None:
                _result(ctx, 'recording.cancel', {'id': result['recordingId']})
    try:
        _shell(ctx, fill, 'fill isolated recording tmpfs below reserve')
        # Red: the disk has room, so put.gd takes the recording on.
        in_turn.look(ctx, lambda: _shell(ctx, free, 'give the space back'), refused, lambda: _shell(ctx, fill, 'fill isolated recording tmpfs below reserve'),
                     shows='the recording is refused, because the disk is full')
        _result(ctx, 'ui.snapshot')
        ctx.frame('after', window='history')
    except Exception:
        _failure_frame(ctx)
        raise
    finally:
        _shell(ctx, free, 'release only this recipe fill file')
    in_turn.end(ctx)


@recipe('event.recording-budget-stop', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def recording_budget_stop(ctx: Context):
    """A recording reaches the Largest file limit: it stops by itself, put.gd says so, and the review opens. Never issue recording.stop."""
    _private(ctx)
    try:
        f = _fixture(ctx, 'events.recording-source')
    except RecipeFailed as error:
        if str(error) == 'timeout: visible synthetic scrolling pattern':
            ctx.blocked('Core moving-scene fixture did not become ready before the recording event; fixture prerequisites/startup need repair (#672)', issue=672)
        raise
    # The fixture displays a continuously changing synthetic scene in a native
    # external window and supplies a region entirely inside it. No personal
    # desktop or microphone content may be recorded.
    ctx.expect(f['synthetic'] is True, 'record only synthetic moving content')
    old_limit = _result(ctx, 'settings.get')['document']['limits']['maxFileBytes']
    # Both are put back after the check's time is up too: first the recording ends, then the limit is the old one again.
    scope = ctx._fixture_manager.scope
    scope.defer('the old size limit', lambda: scope.patch({'limits': {'maxFileBytes': old_limit}}), priority=60, guest_only=True)
    scope.patch({'limits': {'maxFileBytes': 64 * 1024 * 1024}})
    try:
        prepare = dict(f['prepare'])
        prepare['audio'] = {'system': False, 'microphone': False}
        prepared = _result(ctx, 'recording.prepare', prepare)
        identity = prepared['recordingId']
        track(scope, 'recording.cancel', identity)
        ctx.note('Budget-stop recording operation: ' + identity)
        ctx.wait(lambda: _result(ctx, 'recording.inspect', {'id': identity})['state'] == 'ready', 'recording is ready', timeout=45)
        ctx.frame('before')

        def reaches_the_limit():
            _result(ctx, 'recording.start', {'id': identity})
            ctx.wait(lambda: _result(ctx, 'recording.inspect', {'id': identity})['state'] == 'reviewing', 'real capture reaches file budget and opens review', timeout=150)

        def by_itself():
            state = _result(ctx, 'recording.inspect', {'id': identity})
            why = (state.get('stopDetails') or {}).get('reason')
            in_turn.found(ctx, the_recording=state['state'], it_stopped_because_of=why)
            ctx.expect(state.get('stopReason') == 'budget' and why == 'max_file_bytes', 'the recording stopped at the limit')
            ctx.expect(state['durationUs'] > 0, 'real clip contains recorded time')
        said = 'put.gd says why the recording stopped'
        # Red: each is looked at before the recording starts.
        in_turn.act(ctx, lambda: in_turn.act(ctx, lambda: in_turn.act(ctx, reaches_the_limit, by_itself, shows='the recording stopped at the limit'),
                                             lambda: _told(ctx, 'Recording stopped', 'To record longer, raise Largest file in Settings', said, timeout=5), shows=said),
                    lambda: ctx.wait(lambda: _window_ready(ctx, 'review'), 'the review opens by itself'), shows='the review opens by itself', kept=in_turn.SCREEN)
        op = _operation(ctx, identity)
        ctx.expect(not any(i.get('uploadStatus') in ('uploading', 'uploaded') for i in op['items']), 'private recording was not uploaded')
        ctx.frame('after', window='review')
    except Exception:
        _failure_frame(ctx)
        raise
    in_turn.end(ctx)


def _allowed(ctx: Context):
    """Red run: the storage lets put.gd take the upload back, so nothing is left to tell."""
    ctx.abort_allowed = True


@recipe('event.incomplete-uploads-kept', desktop_drawn=True, timeout=300, red=_allowed)
def incomplete_uploads_kept(ctx: Context):
    """A large upload failed two days ago and its parts are still at the storage. put.gd's own clean-up, a minute after its start, may
    not delete them there: the desktop shows a notice that says how many are left, and in which bucket."""
    _private(ctx)
    tray._banners_on(ctx)
    upload = ctx.fixture('events.expired-multipart')
    ctx.break_here()
    upload.automatic_cleanup(allowed=getattr(ctx, 'abort_allowed', False))
    left = upload.listing()
    in_turn.found(ctx, uploads_left_at_the_storage=len(left))
    shows = 'the desktop shows how many uploads are left and in which bucket'
    with proves(ctx, 'event.incomplete-uploads-kept', shows, 'notice'):
        try:
            notice = tray.incomplete_notice(ctx, body='an incomplete upload in bucket surface-fixture')
        finally:
            ctx.frame('notice')
    in_turn.found(ctx, notice=notice['summary'] + ': ' + notice.get('body', ''))
    ctx.expect(left == upload.initial_uploads, 'the upload the notice tells about is still at the storage')


def _declare_blocked(interaction, reason):
    def declaration(ctx: Context):
        ctx.blocked(reason, issue=682)
    declaration.__name__ = interaction.replace('event.', '').replace('-', '_')
    return recipe(interaction, desktop_drawn=interaction != 'event.resident-retired')(declaration)


for _interaction, _reason in BLOCKED.items():
    globals()[_interaction.replace('event.', '').replace('-', '_')] = _declare_blocked(_interaction, _reason)
