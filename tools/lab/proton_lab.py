#!/usr/bin/env python3
"""A builder's put.gd Proton lab profile and session registry (stdlib only).

Run this on the builder itself, from a checkout there; it never contacts the
workstation. Each builder holds one put.gd Proton session that Patrick signed in
once, in the lab profile under ~/putgd-lab/proton/ (its own XDG_CONFIG_HOME,
XDG_DATA_HOME and XDG_STATE_HOME). The session lives in the builder's default
secret-service collection under `ch.proton.drive/putgd` and the reference in
~/putgd-lab/locks/proton-registry.json. Every refresh rotates its refresh token,
so one user at a time holds the builder's Proton lock
(`desktop_lock.py ... --resource proton`).

  proton_lab.py status
  proton_lab.py install-app APPIMAGE|DEB|RPM
  proton_lab.py seed HOST
  proton_lab.py lab-keyring                 # blank 'putgd lab' keyring as the default (oo7: 'putgdlab')
  proton_lab.py keychain                    # synthetic write/read/delete in the default keyring
  proton_lab.py open --session ID           # under the desktop lock: Settings for the sign-in
  proton_lab.py close --session ID
  proton_lab.py check --session ID --owner NAME [--new-folder]
  proton_lab.py sweep-links --session ID --owner NAME [--runtime TREE] [--older-than HOURS] [--list-only]
  proton_lab.py keepalive | install-keepalive   # weekly check under the Proton lock

No command prints, logs, hashes or writes session material.
"""
import argparse
import contextlib
import datetime
import fcntl
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess
import tempfile
import threading
import time

HERE = Path(__file__).resolve().parent


def _load(name, filename):
    spec = importlib.util.spec_from_file_location(name, HERE / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


desktop_lock = _load('putgd_desktop_lock', 'desktop_lock.py')
bridge = _load('putgd_live_credentials', 'provision_live_credentials.py')
keyrings = _load('putgd_lab_keyring', 'lab_keyring.py')
lab = bridge.lab

# Resolved: on Fedora Atomic (Aurora) /home is a symlink to /var/home, which lab.py refuses as a
# path component.
ROOT = Path.home().resolve() / 'putgd-lab/proton'
LOCKS = Path.home().resolve() / 'putgd-lab/locks'
REGISTRY = 'proton-registry.json'
PROFILE_ID = 'proton-lab'
SESSION_PROCESSES = ('gnome-shell', 'plasmashell', 'cinnamon', '.waybar-wrapped')
SESSION_VARIABLES = ('DISPLAY', 'XAUTHORITY', 'DBUS_SESSION_BUS_ADDRESS', 'XDG_SESSION_TYPE',
                     'XDG_CURRENT_DESKTOP', 'WAYLAND_DISPLAY', 'XDG_CONFIG_DIRS', 'XDG_DATA_DIRS',
                     'XDG_RUNTIME_DIR', 'XDG_SESSION_DESKTOP', 'DESKTOP_SESSION', 'KDE_SESSION_VERSION',
                     'KDE_FULL_SESSION', 'HYPRLAND_INSTANCE_SIGNATURE')
BROKERS = ('putgd-lab-secret-bridge', 'putgd-lab-proton-secrets')
LOCK_MINUTES = 30
HEARTBEAT_SECONDS = 300
SETUP_DEADLINE = 300
# Older tools left this marker on a lock when the host copy could be stale.
OUTSTANDING = 'lent copy outstanding'


class LabFailure(RuntimeError):
    """A refused or failed step; the message is safe to print."""


def now_text():
    return desktop_lock.stamp(desktop_lock.now_utc())


class Layout:
    """The lab profile's fixed paths on this builder."""

    def __init__(self, root=ROOT, locks=LOCKS):
        self.root, self.locks = Path(root), Path(locks)
        self.config, self.data, self.state = self.root / 'config', self.root / 'data', self.root / 'state'
        self.apps, self.logs, self.receipts = self.root / 'app', self.root / 'logs', self.root / 'receipts'
        self.host_bridge, self.guest_bridge = self.root / 'bridge', self.root / 'guest-bridge'
        self.open_record = self.root / 'open.json'
        self.registry = self.locks / REGISTRY

    def private_directory(self, path):
        path.mkdir(mode=0o700, parents=True, exist_ok=True)
        info = path.lstat()
        if not path.is_dir() or path.is_symlink() or info.st_uid != os.getuid():
            raise LabFailure(f'{path} is not a private directory owned by this user')
        path.chmod(0o700)
        return path

    def prepare(self):
        for path in (self.root, self.config, self.data, self.state, self.logs, self.receipts):
            self.private_directory(path)

    def environment(self):
        return {'XDG_CONFIG_HOME': str(self.config), 'XDG_DATA_HOME': str(self.data),
                'XDG_STATE_HOME': str(self.state)}


def read_registry(layout):
    try:
        value = json.loads(layout.registry.read_text())
    except FileNotFoundError:
        return None
    except ValueError as error:
        raise LabFailure(f'{layout.registry} is unreadable: {error}') from None
    if not isinstance(value, dict) or value.get('schema') != 1:
        raise LabFailure(f'{layout.registry} has an unknown schema')
    return value


def write_registry(layout, value):
    """Nonsecret facts only: host, keychain reference, profile paths, app, check results."""
    layout.private_directory(layout.locks)
    temporary = layout.registry.with_name(f'.{REGISTRY}.{os.getpid()}')
    temporary.write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')
    os.replace(temporary, layout.registry)
    return value


def require_registry(layout, signed_in=True):
    registry = read_registry(layout)
    if registry is None:
        raise LabFailure(f'No {layout.registry}; run seed first')
    if signed_in and not registry.get('signedIn'):
        raise LabFailure('The lab profile has no verified sign-in yet; Patrick signs in, then run check')
    return registry


def reference_for(host):
    if host not in desktop_lock.HOSTS:
        raise LabFailure('Unknown builder ' + host)
    return f'putgd/proton/lab-{host}'


def proton_lock(layout, host, clock=desktop_lock.now_utc):
    return desktop_lock.Desktop(layout.locks, host, clock, resource='proton')


@contextlib.contextmanager
def holding(lock, session, owner, purpose, minutes=LOCK_MINUTES, heartbeat=True):
    """Take the builder's Proton lock, or reuse it when this session already holds it.

    A sweep that may still refresh the session keeps the lock blocked."""
    state = lock.status()
    acquired = False
    progress = {'outstanding': False}
    if state['state'] == 'free':
        lock.acquire(owner, session, purpose, minutes)
        acquired = True
    elif state.get('lock', {}).get('session') != session:
        holder = state.get('lock') or {}
        raise LabFailure(f'The {lock.host} Proton session is held by {holder.get("owner")} '
                         f'({holder.get("session")}); tell your coordinator and try again later')
    else:
        blocked = state.get('blocked') or ''
        running = re.search(r'PID (\d+)', blocked) if blocked.startswith(SWEEP_RUNNING) else None
        if running and Path(f'/proc/{running[1]}').exists():
            # That sweep may still be refreshing the session: nothing else may use it until it exits.
            raise LabFailure(f'A link sweep (PID {running[1]}) is still running on the {lock.host} session; '
                             'wait for it to exit')
        if OUTSTANDING in blocked:
            raise LabFailure('An earlier guest loan is unresolved')
        lock.heartbeat(session)  # clears a blocked reason
        lock.extend(session, minutes)
    stop = threading.Event()
    beat = None
    if heartbeat:
        def beating():
            while not stop.wait(HEARTBEAT_SECONDS):
                try:
                    lock.extend(session, minutes)
                except desktop_lock.LockError:
                    return
        beat = threading.Thread(target=beating, daemon=True)
        beat.start()
    try:
        yield progress
    except BaseException as error:
        stop.set()
        if progress['outstanding']:
            with contextlib.suppress(desktop_lock.LockError):
                lock.heartbeat(session, blocked=(progress['reason'] + ': ' +
                                                 (str(error) or type(error).__name__))[:300])
            raise
        if acquired:
            with contextlib.suppress(desktop_lock.LockError):
                lock.release(session, verified_clean=True)
        raise
    finally:
        stop.set()
        if beat is not None:
            beat.join()
    if acquired:
        lock.release(session, verified_clean=True)


# The lab profile's app ----------------------------------------------------------------------

# The first nightly whose Proton helper asks the keychain again after a refused read and has the
# app start one fresh helper after an empty one (#1419). Older helpers lose about one check in
# fifty to KDE's secret service, which fails ~1 new process in 100 (#1418, #2313).
OLDEST_APP = (26, 1113)
# A lab app this many days older than today still works but has missed product fixes: the check says so.
STALE_APP_DAYS = 14
REFRESH_APP = ('take the Proton lock (desktop_lock.py acquire HOST --resource proton), download the current '
               "nightly's package for this builder (ubuntu26.04 .deb on k72, debian13 .deb on d69, AppImage on "
               'f44, m74 and nixos66, fedora45 .rpm on aurora-amd), run proton_lab.py install-app FILE, then proton_lab.py check')


def app_built(version):
    """The (YY, MDD) a lab app was built on, from its CalVer baseVersion, or None."""
    parts = str((version or {}).get('baseVersion', '')).split('.')
    return (int(parts[0]), int(parts[1])) if len(parts) >= 2 and parts[0].isdigit() and parts[1].isdigit() else None


def require_current_app(version):
    """Refuse to start a lab app built before OLDEST_APP: its check would fail for its age, not the session's."""
    built = app_built(version)
    if built is None or built < OLDEST_APP:
        base = (version or {}).get('baseVersion') or 'of unknown version'
        raise LabFailure(f'The lab app is put.gd {base}, older than {OLDEST_APP[0]}.{OLDEST_APP[1]}: its Proton '
                         'helper fails now and then on a keychain fault it has no retry for (#2313). To refresh '
                         'it, ' + REFRESH_APP)


def stale_app_warning(version, today):
    """A warning when the lab app is more than STALE_APP_DAYS older than today, else None."""
    built = app_built(version)
    try:
        day = datetime.date(2000 + built[0], built[1] // 100, built[1] % 100)
    except (TypeError, ValueError):
        return None
    age = (today - day).days
    if age <= STALE_APP_DAYS:
        return None
    return (f'The lab app is put.gd {version["baseVersion"]}, {age} days old; it may lack product fixes the '
            'nightly has. To refresh it, ' + REFRESH_APP)


def app_root(registry):
    app = (registry or {}).get('app') or {}
    root = Path(app.get('root', ''))
    if not app.get('root') or not (root / launcher_name(root)).is_file():
        raise LabFailure('No extracted put.gd AppImage or package; run install-app first')
    return root


def launcher_name(root):
    """An extracted AppImage starts through AppRun; an extracted distro package through its launcher."""
    return 'AppRun' if (Path(root) / 'AppRun').is_file() else 'usr/bin/putgd-launcher'


def app_environment(root, base):
    environment = dict(base)
    if launcher_name(root) == 'AppRun':  # the CLI has no AppRun route; give it the image's libraries
        library = f'{root}/usr/lib:{root}/usr/lib/putgd'
        environment['LD_LIBRARY_PATH'] = library + (':' + base['LD_LIBRARY_PATH'] if base.get('LD_LIBRARY_PATH')
                                                    else '')
        environment['QT_PLUGIN_PATH'] = f'{root}/usr/plugins:{root}/usr/lib/qt6/plugins'
    return environment


def processes_with(name, value):
    """PIDs of this user's processes whose environment has NAME=VALUE (exact)."""
    wanted = f'{name}={value}'.encode()
    found = []
    for entry in Path('/proc').iterdir():
        if not entry.name.isdigit() or int(entry.name) == os.getpid():
            continue
        try:
            if entry.stat().st_uid != os.getuid():
                continue
            if wanted in (entry / 'environ').read_bytes().split(b'\0'):
                found.append(int(entry.name))
        except OSError:
            continue
    return sorted(found)


def lab_app_processes(layout):
    return processes_with('XDG_CONFIG_HOME', str(layout.config))


class Resident:
    """One put.gd resident of the lab profile, reached through its own session socket."""

    def __init__(self, layout, registry, environment, runtime):
        self.layout, self.root = layout, app_root(registry)
        self.version = ((registry or {}).get('app') or {}).get('version')
        self.environment, self.runtime = environment, runtime

    def cli(self, method, params=None, timeout=120):
        result = subprocess.run([str(self.root / 'usr/bin/putgd-cli'), method, json.dumps(params or {})],
                                env=app_environment(self.root, self.environment), capture_output=True,
                                text=True, timeout=timeout)
        try:
            reply = json.loads(result.stdout)
        except ValueError:
            raise LabFailure(f'putgd-cli {method} gave no JSON reply (exit {result.returncode})') from None
        if not reply.get('ok'):
            error = reply.get('error') or {}
            raise LabFailure(f'putgd-cli {method}: {error.get("code", "failed")}: {error.get("message", "")}')
        return reply.get('result')

    def answering(self):
        try:
            self.cli('capabilities', timeout=15)
            return True
        except (LabFailure, subprocess.TimeoutExpired):
            return False

    def wait(self, timeout=60):
        deadline = time.monotonic() + timeout
        while not self.answering():
            if time.monotonic() > deadline:
                raise LabFailure('The lab resident did not answer in time; see ' + str(self.layout.logs))
            time.sleep(1)

    def start(self, log_name):
        require_current_app(self.version)
        log = self.layout.logs / f'{log_name}-{now_text().replace(":", "-")}.log'
        with open(log, 'x') as stream:
            subprocess.Popen([str(self.root / launcher_name(self.root)), '--background'], env=self.environment, stdin=subprocess.DEVNULL,
                             stdout=stream, stderr=subprocess.STDOUT, start_new_session=True)
        self.wait()
        return log

    def quit(self, pids, timeout=30):
        """ui.quit, then SIGTERM only the exact PIDs that are still the lab profile's."""
        with contextlib.suppress(LabFailure, subprocess.TimeoutExpired):
            self.cli('ui.quit', timeout=15)
        deadline = time.monotonic() + timeout
        left = list(pids)
        while time.monotonic() < deadline:
            left = [pid for pid in pids if pid in lab_app_processes(self.layout)]
            if not left:
                return []
            time.sleep(.5)
        for pid in left:
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGTERM)
        time.sleep(2)
        return [pid for pid in left if pid in lab_app_processes(self.layout)]

    def profile(self):
        settings = self.cli('settings.get')
        for profile in settings['document']['profiles']:
            if profile['id'] == PROFILE_ID:
                return settings, profile
        raise LabFailure(f'The lab profile has no {PROFILE_ID} destination; run seed')

    def patch_profile(self, settings_patch):
        settings, profile = self.profile()
        profiles = settings['document']['profiles']
        merged = dict(profile, settings=dict(profile['settings'], **settings_patch))
        self.cli('settings.patch', {'patch': {'profiles': [merged if item['id'] == PROFILE_ID else item
                                                           for item in profiles]},
                                    'expectedRevision': settings['metadata']['observedRevision']})

    def setup(self, kind, params):
        settings, _ = self.profile()
        job = self.cli('setup.' + kind, dict(params, profileId=PROFILE_ID,
                                             expectedRevision=settings['metadata']['observedRevision']))
        deadline = time.monotonic() + SETUP_DEADLINE
        while True:
            state = self.cli('setup.inspect', {'id': job['setupId']})
            if state.get('state') != 'running':
                return state
            if time.monotonic() > deadline:
                raise LabFailure(f'setup.{kind} did not finish in {SETUP_DEADLINE} s')
            time.sleep(1)


def minimal_environment():
    keep = ('HOME', 'USER', 'LOGNAME', 'PATH', 'LANG', 'LC_ALL', 'SHELL', 'TZ',
            'NIX_LD', 'NIX_LD_LIBRARY_PATH', 'XKB_CONFIG_ROOT', 'SSL_CERT_FILE')
    return {name: os.environ[name] for name in keep if name in os.environ}


@contextlib.contextmanager
def headless(layout, registry, keychain):
    """A lab resident with no display and a private runtime directory (and so its own session
    socket). With `keychain` it joins the user's real session bus, where the secret service is."""
    # tmpfs-ok: holds only the resident's sockets; the short path keeps them under 107 bytes
    runtime = Path(tempfile.mkdtemp(prefix='pgp', dir='/tmp'))
    if len(os.fsencode(runtime.resolve()/'putgd/session.sock')) > 107:
        runtime.rmdir()
        raise LabFailure('Lab session socket exceeds the Linux path limit')
    environment = dict(minimal_environment(), **layout.environment(), XDG_RUNTIME_DIR=str(runtime),
                       QT_QPA_PLATFORM='offscreen')
    if keychain:
        environment['DBUS_SESSION_BUS_ADDRESS'] = f'unix:path=/run/user/{os.getuid()}/bus'
    resident = Resident(layout, registry, environment, runtime)
    pids = []
    try:
        resident.start('headless')
        pids = processes_with('XDG_RUNTIME_DIR', str(runtime))
        yield resident
    finally:
        pids = sorted(set(pids) | set(processes_with('XDG_RUNTIME_DIR', str(runtime))))
        left = resident.quit(pids)
        if left:
            raise LabFailure('Lab resident PIDs did not exit: ' + ' '.join(map(str, left)))
        shutil.rmtree(runtime)


def desktop_environment():
    """The live desktop session's display, bus and runtime variables."""
    for name in SESSION_PROCESSES:
        found = subprocess.run(['pgrep', '-u', str(os.getuid()), '-n', '-x', name], capture_output=True, text=True)
        if found.returncode == 0 and found.stdout.strip():
            raw = Path(f'/proc/{found.stdout.split()[0]}/environ').read_bytes()
            values = dict(entry.decode(errors='replace').partition('=')[::2] for entry in raw.split(b'\0') if entry)
            return {name: values[name] for name in SESSION_VARIABLES if values.get(name)}
    raise LabFailure('No GNOME, Plasma, Cinnamon or Hyprland session is running on this builder')


# Commands -----------------------------------------------------------------------------------

def install_app(layout, package):
    """Extract a put.gd AppImage (no FUSE) or nightly .deb or .rpm (no system package) into the lab profile.
    The .deb and .rpm serve builders whose host libsecret needs a newer GLib than the AppImage bundles: there
    the AppImage's Proton helper cannot load the keychain (Debian 13, Ubuntu 26.04, Aurora's Fedora 45)."""
    source = Path(package).resolve()
    kind = next((kind for kind, suffix in (('appimage', '.AppImage'), ('deb', '.deb'), ('rpm', '.rpm'))
                 if source.name.endswith(suffix)), None)
    if kind is None or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._+~-]*', source.name) or not source.is_file():
        raise LabFailure('Pass an existing .AppImage, .deb or .rpm file')
    layout.prepare()
    layout.private_directory(layout.apps)
    digest = lab.hash_file(source)
    target = layout.apps / digest[:16]
    root = target / ('squashfs-root' if kind == 'appimage' else 'root')
    if not (root / launcher_name(root)).is_file():
        staging = Path(tempfile.mkdtemp(prefix='.extract-', dir=layout.apps))
        if kind == 'appimage':
            copy = staging / source.name
            shutil.copyfile(source, copy)
            copy.chmod(0o700)
            subprocess.run([str(copy), '--appimage-extract'], cwd=staging, check=True, stdout=subprocess.DEVNULL)
            copy.unlink()
        elif kind == 'deb':
            subprocess.run(['dpkg-deb', '-x', str(source), str(staging / 'root')], check=True)
        else:
            (staging / 'root').mkdir()
            with subprocess.Popen(['rpm2cpio', str(source)], stdout=subprocess.PIPE) as archive:
                subprocess.run(['cpio', '-idm', '--quiet', '--no-absolute-filenames'], cwd=staging / 'root',
                               stdin=archive.stdout, check=True)
            if archive.returncode:
                raise LabFailure(f'rpm2cpio could not read {source.name}')
        if target.exists():
            raise LabFailure(f'{target} exists without an extracted launcher; inspect it')
        staging.rename(target)
    version = json.loads(subprocess.run([str(root / launcher_name(root)), '--version-json'], capture_output=True,
                                        text=True, check=True).stdout)
    require_current_app(version)
    registry = read_registry(layout) or {'schema': 1}
    registry['app'] = {'kind': kind, 'package': source.name, 'sha256': digest, 'root': str(root),
                       'version': version, 'installed': now_text()}
    write_registry(layout, registry)
    return registry['app']


def seed(layout, host):
    """Create the profile folders and its Proton Drive destination (no account yet)."""
    layout.prepare()
    registry = read_registry(layout) or {'schema': 1}
    app_root(registry)
    reference = reference_for(host)
    if registry.get('reference') not in (None, reference):
        raise LabFailure('The registry already names another reference; never replace a signed-in session')
    if lab_app_processes(layout):
        raise LabFailure('The lab profile is running; close it first')
    with headless(layout, registry, keychain=False) as resident:
        settings = resident.cli('settings.get')
        profiles = settings['document']['profiles']
        if not any(profile['id'] == PROFILE_ID for profile in profiles):
            profile = {'id': PROFILE_ID, 'label': f'Proton lab ({host})', 'provider': 'proton-drive',
                       'settings': {'accountRootUid': '', 'folderUid': '', 'shareByDefault': False,
                                    'linkExpirationDays': 0, 'sharePasswordReference': None,
                                    'requestTimeoutMs': 120000},
                       'credentials': {'mode': 'keychain', 'reference': reference}}
            resident.cli('settings.patch', {'patch': {'profiles': profiles + [profile]},
                                            'expectedRevision': settings['metadata']['observedRevision']})
        _, profile = resident.profile()
        if profile['credentials'] != {'mode': 'keychain', 'reference': reference}:
            raise LabFailure(f'{PROFILE_ID} does not use {reference}')
        config_path = resident.cli('settings.get')['metadata']['path']
    registry.update(host=host, reference=reference, service='ch.proton.drive/putgd', profileId=PROFILE_ID,
                    profile=dict(layout.environment(), config=config_path), signedIn=registry.get('signedIn'))
    return write_registry(layout, registry)


def held_desktop(layout, host, session):
    state = desktop_lock.Desktop(layout.locks, host).status()
    if state['state'] == 'free' or state.get('lock', {}).get('session') != session:
        raise LabFailure(f'Take the {host} desktop lock first (desktop_lock.py acquire {host} ...)')


def open_settings(layout, session):
    """Start the lab profile's app in the desktop session and show Settings."""
    registry = require_registry(layout, signed_in=False)
    held_desktop(layout, registry['host'], session)
    if lab_app_processes(layout):
        raise LabFailure('The lab profile is already running')
    environment = dict(minimal_environment(), **desktop_environment(), **layout.environment())
    resident = Resident(layout, registry, environment, environment.get('XDG_RUNTIME_DIR'))
    if resident.answering():
        raise LabFailure('Another put.gd already answers on this desktop session; quit it first')
    log = resident.start('desktop')
    resident.cli('ui.show', {'view': 'settings'})
    pids = lab_app_processes(layout)
    layout.open_record.write_text(json.dumps({'session': session, 'pids': pids, 'log': str(log),
                                              'opened': now_text()}) + '\n')
    return {'pids': pids, 'log': str(log)}


def close_settings(layout, session):
    registry = require_registry(layout, signed_in=False)
    record = json.loads(layout.open_record.read_text()) if layout.open_record.exists() else {'pids': []}
    environment = dict(minimal_environment(), **desktop_environment(), **layout.environment())
    resident = Resident(layout, registry, environment, environment.get('XDG_RUNTIME_DIR'))
    left = resident.quit(sorted(set(record['pids']) | set(lab_app_processes(layout))))
    if left:
        raise LabFailure('Lab profile PIDs did not exit: ' + ' '.join(map(str, left)))
    layout.open_record.unlink(missing_ok=True)
    return {'closed': record['pids']}


# What a failed check means for the builder's session, and what to do about it.
DIAGNOSES = {
    'authentication_required': ('signed_out', 'The session is gone: signed out, password changed, revoked in '
                                "Proton's security settings, or a refused refresh (the official code then deletes "
                                'the keychain entry). Patrick signs in again on this builder only: open, Connect account.'),
    'keychain_unavailable': ('keychain_unavailable', 'The keyring is locked or has no default collection (for '
                             'example after a reboot under autologin). Unlock it on this desktop; the session itself '
                             'may still be valid. Check again before asking for a new sign-in.'),
    'account_reference_in_use': ('needs_new_reference', 'The keychain entry exists but holds no usable session. Patrick '
                                 'signs in again on this builder; seed then records the replacement reference.'),
    'account_changed': ('account_changed', 'A different Proton account is connected; reconnect the lab test account.'),
    'destination_unavailable': ('folder_unavailable', 'The session works but the selected folder is gone; '
                                'check --new-folder selects a new one.'),
}


def diagnose(code):
    state, action = DIAGNOSES.get(code, ('service_error', 'Proton or the network failed; the session is not known '
                                         'to be lost. Check again later.'))
    return {'state': state, 'error': code, 'action': action}


def setup_or_fail(resident, kind, params):
    state = resident.setup(kind, params)
    if state.get('state') != 'completed':
        raise SessionFailure((state.get('error') or {}).get('code') or 'operation_failed', kind)
    return state.get('result') or {}


class SessionFailure(LabFailure):
    def __init__(self, code, step, reason=None):
        self.diagnosis = dict(diagnose(code), step=step, **({'reason': reason} if reason else {}))
        super().__init__(f'{step} failed ({code}): ' + (f'{reason}. ' if reason else '') + self.diagnosis['action'])


def keyring_problem(service=None):
    """Why the builder's default collection can't serve the session, or None. A locked default (oo7's
    `login` after autologin, when putgd-lab-keyring.service didn't run) hides a saved session, so the
    helper reports it signed out; that must not read as a lost session."""
    try:
        state = service() if service else keyrings.secret_service()
    except Exception:  # busctl missing or the bus gone: the check's own error stands
        return None
    name = state.get('label') or state.get('default') or 'unset'
    if state.get('provider') == 'oo7-daemon' and state.get('default') != keyrings.OO7_LAB_PATH:
        return (f"oo7's default collection is {name}, not the lab collection: "
                f'{keyrings.OO7_UNIT} did not run or failed (journalctl --user -u {keyrings.OO7_UNIT})')
    if state.get('locked'):
        return f"the default collection {name} is locked"
    return None


def check(layout, session, owner, new_folder=False, clock=desktop_lock.now_utc, purpose='proton_lab.py check',
          heartbeat=True):
    """Non-destructive proof that the builder's session works: inspect the account, optionally
    create a new isolated synthetic folder for it, then run Test connection (read-only).
    The outcome, and on failure what it means, is recorded in the registry as `lastCheck`."""
    registry = require_registry(layout, signed_in=False)
    host = registry['host']
    if lab_app_processes(layout):
        raise LabFailure('The lab profile is open on the desktop; close it (close) before a check')
    outcome = {'at': now_text(), 'by': owner, 'app': (registry.get('app') or {}).get('version', {}).get('version')}
    warning = stale_app_warning((registry.get('app') or {}).get('version'), clock().date())
    if warning:  # in the reply and the registry only: Tier 1 keeps stdout and stderr in one JSON file
        outcome['warning'] = warning
    account = {}
    try:
        with holding(proton_lock(layout, host, clock), session, owner, purpose, heartbeat=heartbeat) as progress:
            with headless(layout, registry, keychain=True) as resident:
                account = setup_or_fail(resident, 'inspectAccount', {})
                changes = {'accountRootUid': account['accountRootUid']} if account.get('accountRootUid') else {}
                if new_folder:
                    name = f'putgd-lab-{host}-check-{now_text().replace(":", "")}'
                    folder = setup_or_fail(resident, 'createFolder', {'input': {'name': name}})
                    changes.update(folderUid=folder['uid'], folderName=folder.get('name', name))
                if changes:
                    resident.patch_profile(changes)
                _, profile = resident.profile()
                if profile['settings'].get('folderUid'):
                    tested = setup_or_fail(resident, 'testDestination', {})
                    outcome['testScope'] = tested.get('testScope')
                outcome['folderName'] = profile['settings'].get('folderName')
            # The resident has quit, so the sweep may use the session. Its outcome is the
            # check's warning, not its failure: the session itself works.
            if sweep_due(registry, clock):
                try:
                    swept = guarded_sweep(progress, layout, registry, helper_tree(registry['linkSweep']['runtime']),
                                          owner, clock=clock)
                    outcome['linkSweep'] = {'labLinks': len(swept['links']), 'revoked': swept['revoked'],
                                            'outsideLabFolders': swept['outsideLabFolders']}
                except SweepLeftRunning:
                    raise  # the lock stays held and blocked until that process exits
                except LabFailure as failure:
                    outcome['linkSweep'] = {'failed': str(failure)[:300]}
        outcome.update(passed=True, state='ok')
    except SessionFailure as failure:
        reason = keyring_problem() if failure.diagnosis['error'] in (
            'authentication_required', 'keychain_unavailable') else None
        if reason:
            failure = SessionFailure('keychain_unavailable', failure.diagnosis['step'], reason)
        outcome.update(failure.diagnosis, passed=False)
        raise failure
    finally:
        registry = require_registry(layout, signed_in=False)
        registry['lastCheck'] = outcome
        registry['session'] = outcome.get('state', 'unknown')
        if outcome.get('passed') and not registry.get('signedIn'):
            registry['signedIn'] = outcome['at']
        if account.get('accountEmail'):
            registry['account'] = account['accountEmail']
        write_registry(layout, registry)
    return outcome


def keepalive(layout, clock=desktop_lock.now_utc):
    """The scheduled check: skipped, never queued, while anyone holds the builder's Proton lock."""
    registry = require_registry(layout)
    state = proton_lock(layout, registry['host'], clock).status()
    if state['state'] != 'free':
        return {'skipped': 'the Proton lock is held by ' + str((state.get('lock') or {}).get('owner'))}
    if lab_app_processes(layout):
        return {'skipped': 'the lab profile app is open'}
    return check(layout, 'keepalive-' + registry['host'], 'proton-keepalive', clock=clock,
                 purpose='scheduled keep-alive (proton_lab.py keepalive)', heartbeat=False)


# Stale public links ---------------------------------------------------------------------------

# A lab run's link lives for minutes; one this old belongs to a run that ended without revoking it
# (killed, timed out, its guest lost, or a tool that never revokes; #2412). The account is shared by
# every builder's session, so a younger link may be a live run's on another builder and is kept. A
# sweep never revokes a younger link, whatever --older-than says.
LINK_AGE_HOURS = 12
# Only lab folders are swept: the account is also Patrick's own put.gd destination (its `put.gd`
# folder), whose links may be shared on purpose. A lab folder sits directly in My files and is named
# by `check --new-folder` or by one of the two retired guest jobs.
LAB_FOLDERS = (r'putgd-lab-[a-z0-9-]+-check-\d{4}-\d\d-\d\dT\d{6}Z',  # proton_lab.py check --new-folder
               r'putgd-lab-[a-z0-9.-]+-\d{8}T\d{6}Z',                  # legacy guest smoke
               r'putgd-tier1-[0-9a-f]{32}')                              # legacy Tier 1
# `check` sweeps at most this often, so the nightly's checks before and after each Proton cell
# don't each list the whole account.
SWEEP_EVERY_HOURS = 6
SWEEP_SECONDS = 900
SWEEP_SCRIPT = HERE / 'proton_links.ts'
BUN = 'node_modules/@oven/bun-linux-x64/bin/bun'
# Where the application keeps its per-account locks (ProtonProvider::start).
ACCOUNT_LOCKS = Path(f'/tmp/putgd-proton-accounts-{os.getuid()}')


def helper_tree(path):
    """A provisioned Proton helper source tree (build/dependencies/proton-runtime/build-source): its
    account.ts opens the account exactly as the helper does, with its own node_modules and Bun."""
    tree = Path(path or '').expanduser().resolve()
    if not SWEEP_SCRIPT.is_file():
        raise LabFailure(f'{SWEEP_SCRIPT} is missing; run proton_lab.py from a checkout or install-keepalive again')
    if not path or not (tree / 'account.ts').is_file() or not (tree / BUN).is_file():
        raise LabFailure(f'{path or "No helper source tree"} is not a provisioned Proton helper source tree; run '
                         'tools/proton/provision_runtime.py in a checkout on this builder and pass its '
                         'build/dependencies/proton-runtime/build-source with --runtime')
    return tree


def lab_link(link):
    """Whether LINK's file is in a lab folder (LAB_FOLDERS) that sits directly in My files. Only the
    names the lab's tools give: never a folder a profile merely selects, such as `put.gd`."""
    folder = link.get('folder') or ''
    return link.get('topFolder') is True and any(re.fullmatch(pattern, folder) for pattern in LAB_FOLDERS)


def stale_lab_link(link, cutoff):
    """Whether the sweep revokes LINK: in a lab folder, and made at or before CUTOFF (exact time)."""
    try:
        created = datetime.datetime.fromisoformat(str(link.get('created')).replace('Z', '+00:00'))
    except ValueError:
        return False
    return lab_link(link) and created.tzinfo is not None and created <= cutoff


class SweepLeftRunning(LabFailure):
    """The sweep's Bun process outlived its time and may still be using the session."""


SWEEP_RUNNING = 'link sweep still running'


def guarded_sweep(progress, *args, **options):
    """sweep(), keeping the Proton lock held and blocked (not released) while a sweep process the call
    had to leave running may still refresh the session."""
    progress.update(outstanding=True, reason=SWEEP_RUNNING)
    try:
        record = sweep(*args, **options)
    except SweepLeftRunning:
        raise
    except BaseException:
        progress.update(outstanding=False, reason=None)
        raise
    progress.update(outstanding=False, reason=None)
    return record


def lend_processes():
    """This user's proton_lab.py lend or recover processes: while one runs, its session may be lent."""
    found = []
    for entry in Path('/proc').iterdir():
        if not entry.name.isdigit() or int(entry.name) == os.getpid():
            continue
        try:
            if entry.stat().st_uid != os.getuid():
                continue
            argv = (entry / 'cmdline').read_bytes().decode(errors='replace').split('\0')
        except OSError:
            continue
        if any(Path(word).name == 'proton_lab.py' for word in argv) and ({'lend', 'recover'} & set(argv)):
            found.append(int(entry.name))
    return found


class Sweeper:
    """proton_links.ts in a new folder inside TREE, holding the application's per-account lock.

    The lock file (ProtonProvider::start's, as QLockFile writes it) names the Bun process and its
    descriptor is inherited by it, so the lock lasts as long as Bun does even if this process is
    killed: no put.gd helper can refresh the session while Bun may be refreshing it."""

    def __init__(self, tree, reference, start=subprocess.Popen):
        self.tree, self.reference, self.start = tree, reference, start

    def __enter__(self):
        root = ACCOUNT_LOCKS
        with contextlib.suppress(FileExistsError):
            root.mkdir(mode=0o700)
        info = root.lstat()
        if root.is_symlink() or not root.is_dir() or info.st_uid != os.getuid() or info.st_mode & 0o077:
            raise LabFailure(f'{root} is not a private folder of this user')
        self.lock = root / (hashlib.sha256(self.reference.encode()).hexdigest() + '.lock')
        try:
            self.descriptor = os.open(self.lock, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
        except FileExistsError:
            raise LabFailure('A put.gd process is using the lab account (its account lock is held); '
                             'let it finish first') from None
        self.work = self.process = None
        try:
            fcntl.flock(self.descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)  # as QLockFile's native lock
            self.work = Path(tempfile.mkdtemp(prefix='.lab-links-', dir=self.tree))
            (self.work / 'data').mkdir(mode=0o700)
            shutil.copyfile(SWEEP_SCRIPT, self.work / SWEEP_SCRIPT.name)
            environment = dict(minimal_environment(), PUTGD_PROTON_DATA_DIR=str(self.work / 'data'),
                               DBUS_SESSION_BUS_ADDRESS=f'unix:path=/run/user/{os.getuid()}/bus')
            self.process = self.start([str(self.tree / BUN), 'run', str(self.work / SWEEP_SCRIPT.name)], cwd=self.work,
                                      env=environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      stderr=subprocess.DEVNULL, text=True, pass_fds=(self.descriptor,))
            os.write(self.descriptor, f'{self.process.pid}\n{BUN.rsplit("/", 1)[-1]}\n{socket.gethostname()}\n'.encode())
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self

    def ask(self, value):
        """One line to the sweep and its one-line reply; None closes its input instead."""
        if value is None:
            self.process.stdin.close()
        else:
            self.process.stdin.write(json.dumps(value) + '\n')
            self.process.stdin.flush()
        # Read beside, so a sweep that stops answering can't hold `check` forever.
        read = []
        reader = threading.Thread(target=lambda: read.append(self.process.stdout.readline()), daemon=True)
        reader.start()
        reader.join(SWEEP_SECONDS)
        line = read[0] if read else ''
        try:
            reply = json.loads(line)
        except ValueError:
            reply = None
        if not isinstance(reply, dict):  # only the exit status is ever kept, never the process's text
            raise LabFailure(f'The link sweep gave no reply (exit {self.process.poll()})')
        return reply

    def __exit__(self, *failure):
        if self.process is not None:
            with contextlib.suppress(OSError):
                self.process.stdin.close()
            try:
                self.process.wait(timeout=SWEEP_SECONDS)
            except subprocess.TimeoutExpired:
                # Left running and still holding the account lock: ending it mid-refresh could lose the session.
                raise SweepLeftRunning(f'The link sweep did not finish in {SWEEP_SECONDS} s; its PID '
                                       f'{self.process.pid} still holds the account lock') from None
        os.close(self.descriptor)
        self.lock.unlink(missing_ok=True)
        if self.work is not None:
            for path in (self.work / SWEEP_SCRIPT.name, *(self.work / 'data').glob('*')):
                path.unlink(missing_ok=True)
            with contextlib.suppress(FileNotFoundError):
                (self.work / 'data').rmdir()
            self.work.rmdir()


def sweep_links(layout, session, owner, runtime=None, older_than=LINK_AGE_HOURS, revoke=True,
                clock=desktop_lock.now_utc, heartbeat=True, start=subprocess.Popen):
    """List the lab account's public links and revoke those in lab folders made more than OLDER_THAN
    hours ago, under this builder's Proton lock. Refused when the list was incomplete, the account
    isn't the lab's, or a revoke is unconfirmed."""
    registry = require_registry(layout)
    tree = helper_tree(runtime or (registry.get('linkSweep') or {}).get('runtime'))
    if lab_app_processes(layout):
        raise LabFailure('The lab profile is open on the desktop; close it (close) before a sweep')
    lock = proton_lock(layout, registry['host'], clock)
    if OUTSTANDING in (lock.status().get('blocked') or '') or lend_processes():
        # A guest may hold the current session: this builder's copy is stale until it comes back.
        raise LabFailure('The session is lent (a lend or recover is running, or a lent copy is outstanding); '
                         'sweep after it is back')
    with holding(lock, session, owner, 'proton_lab.py sweep-links', heartbeat=heartbeat) as progress:
        return guarded_sweep(progress, layout, registry, tree, owner, older_than, revoke, clock, start)


def sweep(layout, registry, tree, owner, older_than=LINK_AGE_HOURS, revoke=True, clock=desktop_lock.now_utc,
          start=subprocess.Popen):
    """The sweep itself, for a caller that holds the Proton lock and has no lab resident running.
    Recorded in the registry as `lastLinkSweep`: names, folders, times and states only, never a link."""
    if older_than < LINK_AGE_HOURS:
        raise LabFailure(f'A sweep never revokes a link younger than {LINK_AGE_HOURS} hours: it may be a '
                         "running lab's on another builder")
    cutoff = clock() - datetime.timedelta(hours=older_than)
    record = {'at': now_text(), 'by': owner, 'revoke': revoke, 'olderThanHours': older_than, 'labFolders': list(LAB_FOLDERS)}
    chosen, left_running = [], None
    try:
        with Sweeper(tree, registry['reference'], start) as sweeper:
            listing = sweeper.ask({'reference': registry['reference'], 'account': registry.get('account')})
            links = listing.get('links') or []
            chosen = [link['index'] for link in links if revoke and listing.get('accountMatches')
                      and stale_lab_link(link, cutoff)]
            outcome = {result['index']: result['revoke']
                       for result in sweeper.ask({'revoke': chosen} if chosen else None).get('results') or []}
    except LabFailure as error:
        listing, links, outcome = {'ok': False, 'error': str(error)[:300]}, [], {}
        left_running = error if isinstance(error, SweepLeftRunning) else None
    except (OSError, ValueError) as error:  # the process, its pipes or its folder: by kind only
        listing, links, outcome = {'ok': False, 'error': type(error).__name__}, [], {}
    record.update({key: listing.get(key) for key in ('ok', 'error', 'accountMatches', 'complete', 'sharedNodes',
                                                      'unreadable')})
    # Lab links, where each was and what became of it; other folders' links are only counted.
    kept = [dict({key: link.get(key) for key in ('name', 'folder', 'created')},
                 revoke=outcome.get(link['index'], 'kept')) for link in links
            if lab_link(link)]
    record['links'] = kept
    record['outsideLabFolders'] = len(links) - len(kept)
    record['revoked'] = sum(link['revoke'] == 'revoked' for link in kept)
    record['failed'] = sum(link['revoke'] in ('failed', 'still_public') for link in kept) + \
        sum(index not in outcome for index in chosen)
    try:
        registry = require_registry(layout)
        registry['linkSweep'] = {'runtime': str(tree)}
        registry['lastLinkSweep'] = record
        write_registry(layout, registry)
    finally:
        if left_running:
            raise left_running  # as itself, even if recording failed: the caller keeps the lock blocked
    if not listing.get('ok'):
        raise LabFailure(f'The link sweep failed: {listing.get("error")}')
    if revoke and not listing.get('accountMatches'):
        raise LabFailure("The signed-in account is not the one this builder's registry records; nothing was revoked")
    if not listing.get('complete') or record['failed']:
        raise LabFailure(f'The link sweep is incomplete: {listing.get("unreadable")} shared items unreadable, '
                         f'{record["failed"]} revokes unconfirmed; see lastLinkSweep in {layout.registry}')
    return record


def sweep_due(registry, clock=desktop_lock.now_utc):
    """Whether `check` should sweep: a helper tree is recorded and the last sweep is old or failed."""
    if not (registry.get('linkSweep') or {}).get('runtime'):
        return False
    last = registry.get('lastLinkSweep') or {}
    try:
        age = clock() - datetime.datetime.fromisoformat(str(last.get('at')).replace('Z', '+00:00'))
    except ValueError:
        return True
    # A list-only sweep revoked nothing, so it doesn't count.
    return not (last.get('ok') and last.get('accountMatches') and last.get('complete') and last.get('revoke')
                and not last.get('failed')) or \
        age > datetime.timedelta(hours=SWEEP_EVERY_HOURS)


def brokers(directory):
    endpoint = {'qt': str(directory / BROKERS[0]), 'proton': str(directory / BROKERS[1])}
    for path in map(Path, endpoint.values()):
        info = path.lstat() if path.exists() or path.is_symlink() else None
        if info is None or path.is_symlink() or info.st_uid != os.getuid() or info.st_mode & 0o022 \
                or not os.access(path, os.X_OK):
            raise LabFailure(f'{path} must be an owned executable that only you can write; build the bridge '
                             '(tools/lab/secret_bridge/README.md)')
    return endpoint


def keychain(layout):
    """Prove the default collection takes, returns and removes a synthetic put.gd entry without a prompt,
    through the same relay and Bun.secrets path the app uses. Records the result."""
    registry = require_registry(layout, signed_in=False)
    service = keyrings.secret_service()
    reference = 'putgd-lab-' + str(__import__('uuid').uuid4())
    synthetic = json.dumps({'session': {'uid': 'synthetic-uid', 'accessToken': 'synthetic-access'},
                            'userKeyPassword': 'synthetic-key-password'})
    broker = brokers(layout.host_bridge)
    writable = False
    try:
        bridge.host_call(broker, 'proton', {'op': 'import', 'reference': reference, 'snapshot': synthetic})
        writable = bridge.host_call(broker, 'proton', {'op': 'export', 'reference': reference})['snapshot'] == synthetic
    except bridge.ProvisionError:
        writable = False
    finally:
        with contextlib.suppress(bridge.ProvisionError):
            bridge.host_call(broker, 'proton', {'op': 'delete', 'reference': reference})
    # A blank-password collection may report locked until first use; it then opens without a prompt.
    registry['keychain'] = dict(service, lockedBefore=service['locked'], locked=keyrings.secret_service()['locked'],
                                writable=writable, checked=now_text())
    write_registry(layout, registry)
    if not writable:
        raise LabFailure('The default secret-service collection refused a synthetic entry (keychain_unavailable): '
                         'create or unlock a default collection first; see docs/user/proton-drive.md')
    return registry['keychain']


KEEPALIVE_UNITS = ('putgd-proton-keepalive.service', 'putgd-proton-keepalive.timer')


def install_keepalive(layout, libexec=Path.home() / '.local/libexec/putgd-proton',
                      units=Path.home() / '.config/systemd/user', run=subprocess.run):
    """Copy this tool set to a stable path and enable the weekly keep-alive timer."""
    require_registry(layout)
    layout.private_directory(libexec)
    for path in [*HERE.glob('*.py'), SWEEP_SCRIPT]:  # lab.py imports its siblings; check may sweep links
        shutil.copyfile(path, libexec / path.name)
    shutil.copytree(HERE / 'profiles', libexec / 'profiles', dirs_exist_ok=True)
    units.mkdir(parents=True, exist_ok=True)
    for name in KEEPALIVE_UNITS:
        shutil.copyfile(HERE / name, units / name)
    run(['systemctl', '--user', 'daemon-reload'], check=True)
    run(['systemctl', '--user', 'enable', '--now', KEEPALIVE_UNITS[1]], check=True)
    return {'libexec': str(libexec), 'units': [str(units / name) for name in KEEPALIVE_UNITS]}


def status(layout):
    registry = read_registry(layout)
    lock = proton_lock(layout, registry['host']).status() if registry and registry.get('host') else None
    last = (registry or {}).get('lastCheck') or {}
    if not registry or not registry.get('signedIn'):
        session = {'state': 'not_signed_in', 'action': 'Patrick signs in once on this builder: open, Connect account'}
    else:
        session = {'state': registry.get('session', 'unknown'), 'checked': last.get('at'),
                   'action': last.get('action') or 'none'}
    return {'session': session, 'registry': registry, 'lock': lock, 'running': lab_app_processes(layout),
            'hostBridge': all((layout.host_bridge / name).is_file() for name in BROKERS),
            'guestBridge': all((layout.guest_bridge / name).is_file() for name in BROKERS)}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='action', required=True)
    commands.add_parser('status', help='registry, session state, Proton lock, running lab app and bridge')
    commands.add_parser('keepalive', help='the scheduled check; skipped while the Proton lock is held')
    commands.add_parser('install-keepalive', help='enable the weekly keep-alive timer on this builder')
    commands.add_parser('keychain', help='prove the default keyring takes a synthetic entry without a prompt')
    commands.add_parser('lab-keyring', help="make a blank-password lab keyring (gnome-keyring) or wallet (KWallet) "
                                            'the default')
    installing = commands.add_parser('install-app', help='extract a put.gd AppImage, .deb or .rpm (26.1113 or newer) '
                                                         'into the lab profile')
    installing.add_argument('package')
    seeding = commands.add_parser('seed', help='create the lab profile and its Proton Drive destination')
    seeding.add_argument('host', choices=sorted(desktop_lock.HOSTS))
    opening = commands.add_parser('open', help='show the lab profile Settings on the desktop (desktop lock)')
    closing = commands.add_parser('close', help='quit the lab profile app on the desktop')
    checking = commands.add_parser('check', help='inspect the account and run Test connection (Proton lock)')
    checking.add_argument('--new-folder', action='store_true', help='first create a new isolated check folder')
    sweeping = commands.add_parser('sweep-links', help="list the lab account's public links and revoke those in lab "
                                                       'folders older than --older-than hours (Proton lock)')
    sweeping.add_argument('--runtime', metavar='TREE', help='a provisioned Proton helper source tree (build/dependencies/'
                                                            'proton-runtime/build-source); recorded, so check sweeps too')
    sweeping.add_argument('--older-than', type=float, default=LINK_AGE_HOURS, metavar='HOURS',
                          help=f'revoke lab links at least this old (default and minimum {LINK_AGE_HOURS})')
    sweeping.add_argument('--list-only', action='store_true', help='list and record, revoke nothing')
    for sub in (opening, closing, checking, sweeping):
        sub.add_argument('--session', required=True, help='your session id')
    for sub in (checking, sweeping):
        sub.add_argument('--owner', required=True, help='short session name')
    args = parser.parse_args(argv)
    layout = Layout()
    try:
        if args.action == 'status':
            reply = status(layout)
        elif args.action == 'install-app':
            reply = install_app(layout, args.package)
        elif args.action == 'seed':
            reply = seed(layout, args.host)
        elif args.action == 'open':
            reply = open_settings(layout, args.session)
        elif args.action == 'close':
            reply = close_settings(layout, args.session)
        elif args.action == 'lab-keyring':
            reply = keyrings.lab_keyring()
        elif args.action == 'keychain':
            reply = keychain(layout)
        elif args.action == 'install-keepalive':
            reply = install_keepalive(layout)
        elif args.action == 'keepalive':
            reply = keepalive(layout)
        elif args.action == 'check':
            reply = check(layout, args.session, args.owner, args.new_folder)
        elif args.action == 'sweep-links':
            reply = sweep_links(layout, args.session, args.owner, args.runtime, args.older_than, not args.list_only)
    except (LabFailure, desktop_lock.LockError, lab.LabError, keyrings.KeyringFailure) as error:
        print(json.dumps({'ok': False, 'action': args.action, 'message': str(error)}))
        return 1
    except bridge.ProvisionError:
        print(json.dumps({'ok': False, 'action': args.action, 'message': 'credential bridge step failed'}))
        return 1
    print(json.dumps(dict(ok=True, action=args.action, result=reply), indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
