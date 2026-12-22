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
    return ask(root + '/aliases/default', 'org.freedesktop.DBus.Properties', 'Get',
               GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Locked')), '(v)')[0]
'''


def locked(ctx, scope):
    """Whether the desktop's own default keyring is locked."""
    return scope.json(SECRETS + 'import json\nprint(json.dumps(locked()))\n')


def lock(ctx, scope):
    """Lock it, as the desktop's own password app does."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is locked")
    scope.python(SECRETS + '''name = ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0]
if not locked():
    ask(root, 'org.freedesktop.Secret.Service', 'Lock', GLib.Variant('(ao)', ([name],)), '(aoo)')
''')
    ctx.wait(lambda: locked(ctx, scope), "the desktop's keyring is locked")


def unlock(ctx, scope):
    """Unlock it with the guest login's password, as a login with a password does."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is unlocked")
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


@recipe('notification.upload-failed', checks=('release.locked-keyring',), red=_unlocked, desktop_drawn=True, timeout=300)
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
        (lock if was else unlock)(ctx, scope)
        errors = scope.close()
        ctx.expect(not errors, 'nothing of the setup is left' + (': ' + str(errors) if errors else ''))
