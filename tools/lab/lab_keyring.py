#!/usr/bin/env python3
"""Make a blank-password lab keyring the default Secret Service collection (stdlib + PyGObject).

Runs in a desktop session (a builder over SSH, or a disposable lab guest through
proton_lab.py lend). gnome-keyring gets a collection created through its
CreateWithMasterPassword call with an empty master password; KWallet (ksecretd)
gets a wallet created the way kwallet-pam creates one, from the empty password's
hash. Either is stored unencrypted, so it is open after every boot and autologin
with no prompt. Existing keyrings and wallets stay as they are; only the default
alias moves. Patrick approved blank lab keyrings on the builders on 2026-10-23.

oo7-daemon (Fedora 45's Secret Service) opens only its `login` keyring by itself
and opens an empty-password collection only through a prompt, so its lab
collection, `putgdlab`, has the fixed password OO7_LAB_PASSWORD. That password is
not a secret: it is published here so this script can open the collection with no
prompt. oo7 also forgets aliases when it restarts, so putgd-lab-keyring.service
runs this script after every oo7 start (installed with --install-unit).
Approved for f44 on 2026-12-19, in place of a blank keyring oo7 can't open.

  lab_keyring.py           # create if needed, set as default, print JSON
  lab_keyring.py --status  # the default collection's provider, label and lock state
  lab_keyring.py --unlock  # gnome-keyring: open the lab collection with its empty password
  lab_keyring.py --install-unit  # oo7: run this script after every oo7-daemon start
"""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time


def secret_service(run=subprocess.run):
    """The default Secret Service collection's label and lock state (D-Bus properties only)."""
    def call(*arguments):
        try:
            result = run(['busctl', '--user', *arguments], capture_output=True, text=True, timeout=20)
        except (OSError, subprocess.TimeoutExpired):  # no busctl, or a bus that doesn't answer
            return None
        return result.stdout.strip() if result.returncode == 0 else None
    destination = os.environ.get('SECRET_SERVICE_BUS_NAME', 'org.freedesktop.secrets')
    # ReadAlias first: a method call D-Bus-activates a daemon that isn't running yet, and busctl
    # status never does, so asking for the owner first reads none on a fresh login or guest.
    alias = call('call', destination, '/org/freedesktop/secrets', 'org.freedesktop.Secret.Service',
                 'ReadAlias', 's', 'default')
    owner = call('status', destination)
    status = dict(line.split('=', 1) for line in (owner or '').splitlines() if '=' in line)
    provider = status.get('Comm')
    # nixpkgs wraps gnome-keyring-daemon: the daemon runs as bin/.gnome-keyring-daemon-wrapped, which
    # the kernel shortens to .gnome-keyring-. Name it by the program it wraps, when the process name
    # is that wrapper's own (the kernel keeps its first 15 characters).
    wrapped = re.fullmatch(r'\.(.+)-wrapped', status.get('Exe', '').rsplit('/', 1)[-1])
    if wrapped and provider == wrapped[0][:15]:
        provider = wrapped[1][:15]
    path = alias.split('"')[1] if alias and '"' in alias else '/'
    if path == '/':
        return {'provider': provider, 'default': None, 'locked': None}
    label = call('get-property', destination, path, 'org.freedesktop.Secret.Collection', 'Label')
    locked = call('get-property', destination, path, 'org.freedesktop.Secret.Collection', 'Locked')
    return {'provider': provider, 'default': path, 'label': label.split('"')[1] if label and '"' in label else None,
            'locked': None if locked is None else locked.endswith('true')}


LAB_KEYRING = 'putgd lab'
OO7_LAB = 'putgdlab'
OO7_LAB_PATH = '/org/freedesktop/secrets/collection/' + OO7_LAB
# Not a secret (see the module docstring): anyone may read it, as anyone may open a blank keyring.
OO7_LAB_PASSWORD = b'putgd-lab'
OO7_UNIT = 'putgd-lab-keyring.service'


# Secret Service owners lab_keyring() knows, by the process name busctl reports (the kernel keeps
# 15 characters, so gnome-keyring-daemon is gnome-keyring-d).
GNOME_KEYRING = 'gnome-keyring-d'
KNOWN_PROVIDERS = (GNOME_KEYRING, 'ksecretd', 'oo7-daemon')


class KeyringFailure(RuntimeError):
    """The lab collection could not be made the open default; the message says which step."""


def step(name, function):
    """Run one Secret Service step; any failure becomes a KeyringFailure that names it."""
    try:
        return function()
    except KeyringFailure:
        raise
    except Exception as error:  # GLib.Error carries the daemon's own reason
        raise KeyringFailure(f'{name} failed: {getattr(error, "message", error)}') from error


def lab_keyring():
    """gnome-keyring only: create a collection with an empty master password (stored unencrypted, so it
    is open after every boot and autologin, with no prompt) and make it the default alias. Existing
    keyrings stay as they are. Patrick approved blank lab keyrings on 2026-10-23."""
    # Which daemon this is decides every later step, so an unknown one stops here: oo7 given the
    # gnome-keyring calls would get a collection with an empty password it can't open again.
    provider = secret_service().get('provider')
    if provider not in KNOWN_PROVIDERS:
        raise KeyringFailure(f'the Secret Service owner is {provider or "unknown (busctl status failed)"}, '
                             f'not one of {", ".join(KNOWN_PROVIDERS)}')
    import gi  # PyGObject, present with GNOME, Cinnamon and Plasma
    gi.require_version('Gio', '2.0')
    from gi.repository import Gio, GLib
    bus = step('session bus', lambda: Gio.bus_get_sync(Gio.BusType.SESSION, None))

    def call(path, interface, method, parameters, reply):
        return bus.call_sync(os.environ.get('SECRET_SERVICE_BUS_NAME', 'org.freedesktop.secrets'), path, interface, method, parameters,
                             GLib.VariantType(reply), Gio.DBusCallFlags.NONE, 20000, None).unpack()

    service = '/org/freedesktop/secrets'
    current = step('ReadAlias', lambda: call(service, 'org.freedesktop.Secret.Service', 'ReadAlias',
                                             GLib.Variant('(s)', ('default',)), '(o)')[0])
    if provider == 'oo7-daemon':
        return oo7_lab_collection(call, GLib, current)
    if provider == 'ksecretd':
        path = kwallet_lab_wallet(call, GLib)
        call(service, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', path)), '()')
        restarted = refresh_ksecretd_alias(bus, call, Gio, GLib)
        return {'collection': path, 'previousDefault': None if current == '/' else current, 'restarted': restarted}
    for path in call(service, 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant(
            '(ss)', ('org.freedesktop.Secret.Service', 'Collections')), '(v)')[0]:
        label = call(path, 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant(
            '(ss)', ('org.freedesktop.Secret.Collection', 'Label')), '(v)')[0]
        if label == LAB_KEYRING:
            break
    else:
        # The session belongs to this connection; the empty secret is the (blank) master password.
        session = call(service, 'org.freedesktop.Secret.Service', 'OpenSession',
                       GLib.Variant('(sv)', ('plain', GLib.Variant('s', ''))), '(vo)')[1]
        path = call(service, 'org.gnome.keyring.InternalUnsupportedGuiltRiddenInterface', 'CreateWithMasterPassword',
                    GLib.Variant('(a{sv}(oayays))', ({'org.freedesktop.Secret.Collection.Label':
                                                      GLib.Variant('s', LAB_KEYRING)},
                                                     (session, b'', b'', 'text/plain'))), '(o)')[0]
    call(service, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', path)), '()')
    return {'collection': path, 'previousDefault': None if current == '/' else current}


def oo7_lab_collection(call, GLib, previous, status=None):
    """oo7: create the `putgdlab` collection with OO7_LAB_PASSWORD if it is missing, open it with that
    password through the internal interface oo7 shares with gnome-keyring, and make it the default.
    `login` is never opened, changed or deleted; it only stops being the default. Each step is checked:
    the internal interface is unsupported, and an oo7 update may change it."""
    service = '/org/freedesktop/secrets'
    internal = 'org.gnome.keyring.InternalUnsupportedGuiltRiddenInterface'

    def master():
        session = call(service, 'org.freedesktop.Secret.Service', 'OpenSession',
                       GLib.Variant('(sv)', ('plain', GLib.Variant('s', ''))), '(vo)')[1]
        return (session, b'', OO7_LAB_PASSWORD, 'text/plain')

    def check(name, function):
        return step('oo7 ' + name, function)

    collections = check('Collections', lambda: call(service, 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant(
        '(ss)', ('org.freedesktop.Secret.Service', 'Collections')), '(v)')[0])
    created = OO7_LAB_PATH not in collections
    if created:
        path = check('CreateWithMasterPassword', lambda: call(service, internal, 'CreateWithMasterPassword', GLib.Variant(
            '(a{sv}(oayays))', ({'org.freedesktop.Secret.Collection.Label': GLib.Variant('s', OO7_LAB)}, master())),
            '(o)')[0])
        if path != OO7_LAB_PATH:
            raise KeyringFailure(f'oo7 created {path}, not {OO7_LAB_PATH}; another collection may hold the name')
    locked = lambda: call(OO7_LAB_PATH, 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant(
        '(ss)', ('org.freedesktop.Secret.Collection', 'Locked')), '(v)')[0]
    if check('Locked', locked):
        check('UnlockWithMasterPassword', lambda: call(service, internal, 'UnlockWithMasterPassword', GLib.Variant(
            '(o(oayays))', (OO7_LAB_PATH, master())), '()'))
    check('SetAlias', lambda: call(service, 'org.freedesktop.Secret.Service', 'SetAlias',
                                  GLib.Variant('(so)', ('default', OO7_LAB_PATH)), '()'))
    status = (status or secret_service)()
    if status.get('default') != OO7_LAB_PATH or status.get('locked') is not False:
        raise KeyringFailure(f'after SetAlias the default is {status.get("default")} (locked: {status.get("locked")}), '
                             f'not the open {OO7_LAB_PATH}')
    return {'collection': OO7_LAB_PATH, 'created': created,
            'previousDefault': None if previous == '/' else previous, 'locked': False}


def install_unit(here=Path(__file__).resolve().parent, libexec=Path.home() / '.local/libexec/putgd-lab',
                 units=Path.home() / '.config/systemd/user', run=subprocess.run):
    """oo7: copy this script to a stable path and enable the unit that runs it after every oo7 start."""
    if secret_service(run).get('provider') != 'oo7-daemon':
        raise KeyringFailure('the Secret Service is not oo7-daemon; the unit is for oo7 only')
    libexec.mkdir(mode=0o700, parents=True, exist_ok=True)
    shutil.copyfile(here / 'lab_keyring.py', libexec / 'lab_keyring.py')
    units.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(here / OO7_UNIT, units / OO7_UNIT)
    for command in (['daemon-reload'], ['enable', OO7_UNIT]):
        if run(['systemctl', '--user', *command]).returncode != 0:
            raise KeyringFailure(f'systemctl --user {" ".join(command)} failed')
    if run(['systemctl', '--user', 'restart', OO7_UNIT]).returncode != 0:
        raise KeyringFailure(f'{OO7_UNIT} failed; its reason is in journalctl --user -u {OO7_UNIT}')
    return dict(secret_service(run), unit=str(units / OO7_UNIT), script=str(libexec / 'lab_keyring.py'))


def refresh_ksecretd_alias(bus, call, Gio, GLib):
    """ksecretd builds its aliases/default object when it starts: SetAlias moves ReadAlias and the
    default wallet, but libsecret writes through aliases/default, which keeps the old wallet until
    ksecretd restarts. Stop exactly the process that owns the name, then activate it again."""
    def alias_label():
        return call('/org/freedesktop/secrets/aliases/default', 'org.freedesktop.DBus.Properties', 'Get',
                    GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Label')), '(v)')[0]
    if alias_label() == KWALLET_LAB:
        return False
    pid = bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
                        'GetConnectionUnixProcessID', GLib.Variant('(s)', ('org.freedesktop.secrets',)),
                        GLib.VariantType('(u)'), Gio.DBusCallFlags.NONE, 20000, None).unpack()[0]
    if Path(f'/proc/{pid}/comm').read_text().strip() != 'ksecretd':
        raise RuntimeError('org.freedesktop.secrets is not owned by ksecretd')
    os.kill(pid, 15)
    deadline = time.monotonic() + 20
    while Path(f'/proc/{pid}').exists():
        if time.monotonic() > deadline:
            raise RuntimeError('ksecretd did not stop')
        time.sleep(.2)
    # org.kde.secretservicecompat activates ksecretd; org.freedesktop.secrets alone is not activatable.
    bus.call_sync('org.kde.secretservicecompat', '/', 'org.freedesktop.DBus.Peer', 'Ping', None, None,
                  Gio.DBusCallFlags.NONE, 20000, None)
    if alias_label() != KWALLET_LAB:
        raise RuntimeError('aliases/default still names another wallet after restarting ksecretd')
    return True


def unlock_lab_keyring():
    """gnome-keyring only: open the 'putgd lab' collection with its empty master password. A new
    daemon (the nightly's live keyring started again after a crash) loads it from disk locked; no
    prompt or login password is involved. Prints the status afterwards, never a secret."""
    import gi
    gi.require_version('Gio', '2.0')
    from gi.repository import Gio, GLib
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)

    def call(path, interface, method, parameters, reply):
        return bus.call_sync(os.environ.get('SECRET_SERVICE_BUS_NAME', 'org.freedesktop.secrets'), path, interface, method,
                             parameters, GLib.VariantType(reply), Gio.DBusCallFlags.NONE, 20000, None).unpack()

    service = '/org/freedesktop/secrets'
    status = secret_service()
    if status.get('provider') == 'oo7-daemon':
        lab_keyring()
        return secret_service()
    if status.get('provider') == 'ksecretd' or status.get('label') != LAB_KEYRING:
        raise RuntimeError('the default collection is not the gnome-keyring lab keyring')
    if status.get('locked'):
        session = call(service, 'org.freedesktop.Secret.Service', 'OpenSession',
                       GLib.Variant('(sv)', ('plain', GLib.Variant('s', ''))), '(vo)')[1]
        call(service, 'org.gnome.keyring.InternalUnsupportedGuiltRiddenInterface', 'UnlockWithMasterPassword',
             GLib.Variant('(o(oayays))', (status['default'], (session, b'', b'', 'text/plain'))), '()')
    return secret_service()


KWALLET_LAB = 'putgdlab'


def kwallet_lab_wallet(call, GLib):
    """KWallet (ksecretd): create the blank-password wallet the way kwallet-pam creates kdewallet, from
    a PBKDF2-SHA512 hash (50000 rounds, 56 bytes) of the empty password and a new 56-byte salt. kwalletd
    opens a wallet whose password is empty without asking, so it is open after every boot."""
    import hashlib
    wallets = call('/ksecretd', 'org.kde.KWallet', 'wallets', None, '(as)')[0]
    if KWALLET_LAB not in wallets:
        folder = Path.home() / '.local/share/kwalletd'
        folder.mkdir(mode=0o700, parents=True, exist_ok=True)
        salt_path = folder / f'{KWALLET_LAB}.salt'
        if not salt_path.exists():
            with open(os.open(salt_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'wb') as stream:
                stream.write(os.urandom(56))
        digest = hashlib.pbkdf2_hmac('sha512', b'', salt_path.read_bytes(), 50000, dklen=56)
        call('/ksecretd', 'org.kde.KWallet', 'pamOpen', GLib.Variant('(sayi)', (KWALLET_LAB, digest, 0)), '()')
        deadline = time.monotonic() + 20
        while KWALLET_LAB not in call('/ksecretd', 'org.kde.KWallet', 'wallets', None, '(as)')[0]:
            if time.monotonic() > deadline:
                raise RuntimeError('KWallet did not create the lab wallet')
            time.sleep(.5)
    return '/org/freedesktop/secrets/collection/' + KWALLET_LAB


if __name__ == '__main__':
    action = {'--status': secret_service, '--unlock': unlock_lab_keyring,
              '--install-unit': install_unit}.get(sys.argv[1] if sys.argv[1:] else None, lab_keyring)
    try:
        print(json.dumps(action()))
    except KeyringFailure as failure:
        # One line the journal shows as the unit's failure, and JSON for the lab tools.
        print(f'lab_keyring: the lab keyring is not the open default: {failure}', file=sys.stderr)
        print(json.dumps({'error': 'keychain_unavailable', 'reason': str(failure)}))
        sys.exit(1)
