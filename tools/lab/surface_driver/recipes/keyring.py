"""What put.gd says when the desktop's own keyring is locked, as it is after an automatic login.

The Proton Drive destination here is made up: its account reference names a session that exists nowhere,
so nobody is signed in and nothing leaves the guest.
"""
from __future__ import annotations

import json
import uuid

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures.base import Scope

from . import monitors, tray

KEY = 'Ctrl+Shift+F7'
LOCKED = "Your system keychain is locked, so put.gd can't read the saved Proton session. Unlock the keychain and try again."
SECRETS = '''from gi.repository import Gio, GLib
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
def ask(path, interface, method, args, reply):
    return bus.call_sync('org.freedesktop.secrets', path, interface, method, args, GLib.VariantType(reply), 0, 5000, None).unpack()
root = '/org/freedesktop/secrets'
def locked():
    if ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0] == '/':
        return True   # a new Plasma user has no wallet yet
    return ask(root + '/aliases/default', 'org.freedesktop.DBus.Properties', 'Get',
               GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Locked')), '(v)')[0]
'''


# Plasma: a wallet with a password, opened from the password's hash as a login does, and closed by KWallet's own call.
WALLET = SECRETS + """import hashlib, os, time
from pathlib import Path
name, folder = 'putgdlocked', Path.home() / '.local/share/kwalletd'
def wallet(method, args, reply):
    return ask('/ksecretd', 'org.kde.KWallet', method, args, reply)
def default():
    return ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0]
def restart(label):
    \"\"\"The default collection's own object keeps the old wallet until the wallet service starts again.\"\"\"
    def shown():
        return ask(root + '/aliases/default', 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Label')), '(v)')[0]
    if shown() == label:
        return
    pid = bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetConnectionUnixProcessID',
                        GLib.Variant('(s)', ('org.freedesktop.secrets',)), GLib.VariantType('(u)'), 0, 5000, None).unpack()[0]
    assert Path('/proc/%d/comm' % pid).read_text().strip() == 'ksecretd'
    os.kill(pid, 15)
    while Path('/proc/%d' % pid).exists():
        time.sleep(.2)
    bus.call_sync('org.kde.secretservicecompat', '/', 'org.freedesktop.DBus.Peer', 'Ping', None, None, 0, 20000, None)
    assert shown() == label
def opened():
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    salt = folder / (name + '.salt')
    if not salt.exists():
        salt.write_bytes(os.urandom(56))
    wallet('pamOpen', GLib.Variant('(sayi)', (name, hashlib.pbkdf2_hmac('sha512', b'putgd-lab', salt.read_bytes(), 50000, dklen=56), 0)), '()')
    for _ in range(50):
        if name in wallet('wallets', None, '(as)')[0] and wallet('isOpen', GLib.Variant('(s)', (name,)), '(b)')[0]:
            return
        time.sleep(.2)
    raise SystemExit('the wallet did not open')
"""


def _plasma(ctx):
    return ctx.environment['desktop'].endswith(('kde-wayland', 'kde-x11'))


def _wallet(ctx, scope):
    """Plasma's own wallet has no password after an automatic login, so nothing could lock it. One that has is the default until restore()."""
    ctx.wallet = ctx.__dict__.get('wallet') or scope.json(WALLET + "import json\nprint(json.dumps(default()))\n")
    scope.python(WALLET + """opened()
ask(root, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', root + '/collection/' + name)), '()')
restart(name)
opened()
# KWallet calls it unlocked once an app has asked for it. It asks nobody for the password of an open wallet.
prompt = ask(root, 'org.freedesktop.Secret.Service', 'Unlock', GLib.Variant('(ao)', ([root + '/collection/' + name],)), '(aoo)')[1]
if prompt != '/':
    ask(prompt, 'org.freedesktop.Secret.Prompt', 'Prompt', GLib.Variant('(s)', ('',)), '()')
""")


def restore(ctx, scope, was):
    """Leave the keyring as it WAS: locked or not, and on Plasma the desktop's own wallet."""
    if not ctx.__dict__.get('wallet'):
        (lock if was else unlock)(ctx, scope)
        return
    if ctx.wallet != '/':
        scope.python(WALLET + "ask(root, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', %r)), '()')\nrestart(%r)\n"
                     % (ctx.wallet, ctx.wallet.rsplit('/', 1)[1]))


def locked(ctx, scope):
    """Whether the desktop's own default keyring is locked."""
    return scope.json(SECRETS + 'import json\nprint(json.dumps(locked()))\n')


def lock(ctx, scope):
    """Lock it, as the desktop's own password app does."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is locked")
    if _plasma(ctx):
        _wallet(ctx, scope)
        scope.python(WALLET + """wallet('close', GLib.Variant('(sb)', (name, True)), '(i)')
""")
        ctx.wait(lambda: locked(ctx, scope), "the desktop's keyring is locked")
        return
    scope.python(SECRETS + '''name = ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0]
if not locked():
    ask(root, 'org.freedesktop.Secret.Service', 'Lock', GLib.Variant('(ao)', ([name],)), '(aoo)')
''')
    ctx.wait(lambda: locked(ctx, scope), "the desktop's keyring is locked")


def unlock(ctx, scope):
    """Unlock it with the guest login's password, as a login with a password does."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is unlocked")
    if _plasma(ctx):
        _wallet(ctx, scope)
        ctx.wait(lambda: not locked(ctx, scope), "the desktop's keyring is unlocked")
        return
    scope.python(SECRETS + '''_, session = ask(root, 'org.freedesktop.Secret.Service', 'OpenSession', GLib.Variant('(sv)', ('plain', GLib.Variant('s', ''))), '(vo)')
name = ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0]
ask(root, 'org.gnome.keyring.InternalUnsupportedGuiltRiddenInterface', 'UnlockWithMasterPassword',
    GLib.Variant('(o(oayays))', (name, (session, b'', b'putgd-lab', 'text/plain'))), '()')
''')
    ctx.wait(lambda: not locked(ctx, scope), "the desktop's keyring is unlocked")


def _upload(ctx):
    """Capture the desktop with its hotkey, to be uploaded to Proton Drive: the error it ended with."""
    before = {o['id'] for o in tray._recent(ctx)}
    ctx.key_drawn(KEY, 0, lambda image: True)
    operation = tray._settled(ctx, tray._new_operation(ctx, before, 'desktop'))
    ctx.expect(operation['state'] in ('failed', 'partial'), 'nothing was uploaded')
    return next((item['error'] for item in operation['items'] if item.get('error')), operation.get('error')) or {}


def _unlocked(ctx):
    """The keyring is open, so nothing is locked."""
    unlock(ctx, ctx.keyring)


@recipe('notification.upload-failed', checks=('release.locked-keyring',), named_only=True, red=_unlocked, desktop_drawn=True, timeout=300)
def locked_keyring(ctx):
    """An upload to Proton Drive while the keyring is locked says so, on screen too; once it is unlocked it asks for the sign-in."""
    ctx.fixture('app-profile')
    scope = ctx.keyring = Scope(ctx)
    was = locked(ctx, scope)
    try:
        lock(ctx, scope)
        profile = {'id': 'surface-proton', 'label': 'Proton Drive', 'provider': 'proton-drive',
                   'settings': {'accountRootUid': 'A' * 22 + '~' + 'B' * 22, 'folderUid': 'A' * 22 + '~' + 'C' * 22, 'shareByDefault': False,
                                'linkExpirationDays': 0, 'sharePasswordReference': None, 'requestTimeoutMs': 30000},
                   'credentials': {'mode': 'keychain', 'reference': 'surface-nobody-' + uuid.uuid4().hex}}
        scope.patch({'profiles': [profile], 'actions': {'desktop': {'destination': 'upload', 'profileId': profile['id'], 'shortcut': KEY}}})
        ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings'].get('desktop', {}).get('bound'), 'the desktop bound the hotkey')
        ctx.break_here()
        error = _upload(ctx)
        right = error.get('code') == 'keychain_unavailable' and error['message'].startswith(LOCKED)
        ctx.expect(right, 'put.gd says that the keyring is locked' + ('' if right else ', not ' + json.dumps({key: error.get(key) for key in ('code', 'message')})))
        monitors._says(ctx, "couldn't read the saved credentials from the keyring")
        ctx.view('ui.show', {'view': 'settings'})
        window = monitors.Menu(ctx, layout=11)
        window.before = None
        window.press('Error log')
        monitors._says(ctx, 'Your system keychain is locked')
        unlock(ctx, scope)
        error = _upload(ctx)
        right = error.get('code') == 'authentication_required'
        ctx.expect(right, 'with the keyring open put.gd asks for the sign-in' + ('' if right else ', not ' + json.dumps(error)[:300]))
    finally:
        scope.patch({'actions': {'desktop': {'shortcut': '', 'destination': 'local', 'profileId': None}}, 'profiles': []})
        restore(ctx, scope, was)
        errors = scope.close()
        ctx.expect(not errors, 'nothing of the setup is left' + (': ' + str(errors) if errors else ''))
