#!/usr/bin/env python3
"""A disposable virtual machine for the map's checks: `suite.py run ... --guest` runs its recipes in one.

It is a fresh overlay of an image that is already on the builder, started under guard.py and retired at the end,
also after a crash. ~/work/map-suite/guests.json says where the images are, for each desktop
  {"desktop": "ubuntu-gnome-wayland", "profile": "gnome-wayland", "golden": ".../image.qcow2", "knownHosts": ".../known_hosts"}
Without a "bootstrapKey" the run makes a login key of its own and types it into the desktop (login.py).
"""
import contextlib
import datetime as dt
import functools
import json
import os
from pathlib import Path
import shlex
import socket
import subprocess
import sys
import time
import types
import uuid

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab import lab, nightly_desktop_guest, nightly_desktops as nightly  # noqa: E402
from tools.lab.map_suite import guard, login, suite  # noqa: E402
from tools.lab.map_suite.api import CouldntRun  # noqa: E402

IMAGES = Path.home() / 'work/map-suite/guests.json'
MEMORY_MIB = 4096
# What one guest may still use on the builder, which is not ours alone.
NEEDS = dict(need_disk_gib=12, need_ram_gib=MEMORY_MIB / 1024 + .4, max_output_gib=4, guest=True)
SSH_PORT, VNC_DISPLAY = 22471, 71      # or the next free ones
SETUP, MOST = 2400, 5 * 3600           # seconds: preparing a guest, and the longest that one is kept
# desktop -> the published package of each kind that fits its system, the usual one first
PACKAGES = {
    'ubuntu-gnome-wayland': {'deb': 'ubuntu26.04-x86_64.deb'},
    'fedora-budgie-wayland': {'rpm': 'fedora45-x86_64.rpm', 'appimage': 'x86_64.AppImage'},
}
TROUBLE = (lab.LabError, OSError, RuntimeError, subprocess.SubprocessError, ValueError)


def asset(desktop, package=None):
    """(kind, release file) of the package to run in a guest of this desktop."""
    fitting = PACKAGES.get(desktop, {})
    kind = package or next(iter(fitting), None)
    if kind not in fitting:
        raise CouldntRun('no virtual machine of this desktop runs that package')
    return kind, fitting[kind]


def image(desktop):
    """Where the desktop's image and its pinned host key are on this builder."""
    listed = json.loads(IMAGES.read_text()) if IMAGES.exists() else []
    for row in listed:
        if row['desktop'] == desktop and Path(row['golden']).exists():
            return row
    raise CouldntRun('this machine has no image of that desktop')


def free(first):
    """The first port from FIRST that nothing listens on."""
    for port in range(first, first + 20):
        with socket.socket() as probe, contextlib.suppress(OSError):
            probe.bind(('127.0.0.1', port))
            return port
    raise CouldntRun('no free port for a virtual machine')


def launch(row, run, out, job):
    """Boot a fresh overlay of the desktop's image; its own package updaters are held."""
    key = next(' '.join(line.split()[1:3]) for line in Path(row['knownHosts']).read_text().splitlines() if ' ssh-ed25519 ' in line)
    port, display = free(SSH_PORT), free(5900 + VNC_DISPLAY) - 5900
    known = out / 'known_hosts'
    known.write_text('[127.0.0.1]:%d %s\n' % (port, key))
    job.track(run.parent)
    job.at_end([sys.executable, Path(__file__).resolve(), 'retire', run, out])
    own = None if row.get('bootstrapKey') else login.new_key(out)
    with (out / 'launch.log').open('wb') as log, login.typed_in(run, row['desktop'], own) if own else contextlib.nullcontext():
        done = job.run([sys.executable, ROOT / 'tools/lab/lab.py', 'launch', '--profile', row['profile'], '--golden', row['golden'],
                        '--run', run, '--bootstrap-key', own or row['bootstrapKey'], '--known-hosts', known, '--ssh-port', port,
                        '--vnc-display', display, '--memory-mib', MEMORY_MIB, '--timeout', '300'],
                       timeout=420, stdout=log, stderr=log, cwd=ROOT)
    if done.returncode:
        raise CouldntRun('the virtual machine did not start')
    job.register(lab.state(run)['pid'])
    # The disk is thrown away afterwards, so nothing has to reach it safely: a snapshot takes seconds, not minutes.
    monitor(run, 'qemu-io virtio0 "reopen -c unsafe"')
    nightly_desktop_guest.hold_package_updates(run, out)


def retire(run, out):
    """Stop the guest and remove its disk and keys; safe to repeat. A machine still saving a snapshot answers only after it."""
    login.forget(out)
    end = time.monotonic() + 120
    while (run / 'state.json').exists():
        try:
            if (run / 'disk.qcow2').exists():
                nightly.retire(run, out, {})
            done = lab.reset(run)
            (run / 'identity').unlink(missing_ok=True)
            return done
        except TROUBLE:
            if time.monotonic() > end:
                raise
            time.sleep(10)


def monitor(run, command):
    with lab.QMP(run / 'qmp.sock', timeout=240) as qmp:
        said = qmp.execute('human-monitor-command', {'command-line': command})
    if said.strip():
        raise CouldntRun('the virtual machine refused a command: ' + said.strip().splitlines()[0])


# As in VERSION_COUNT_OFF: these images let the account run either anything or only apt-get as root.
SET_CLOCK = '''sudo -n date -s @{now} >/dev/null 2>&1 && exit 0
hook=$(mktemp); echo 'date -s @{now}' > "$hook"; chmod 644 "$hook"
LC_ALL=C sudo -n /usr/bin/apt-get -o Debug::NoLocking=1 -o Dir::Etc::sourcelist=/dev/null -o Dir::Etc::sourceparts=- \\
 -o APT::Get::List-Cleanup=0 -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache= \\
 -o "APT::Update::Pre-Invoke::=sh $hook" update >/dev/null 2>&1
rm -f "$hook"
'''


class Machine:
    """The guest that a run's recipes share. A recipe that did not pass may have left something behind, so the next
    one starts from the state right after the setup; a guest that no longer answers is replaced by a new one."""
    lost = None

    def __init__(self, run, package):
        self.plan, self.owner, self.package = run.plan, run, package
        self.held = self.run_folder = self.profiles = None
        self.clean = False

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def close(self):
        if self.held:
            self.held = None
            with contextlib.suppress(CouldntRun):   # why the guard ended it is in the recipe's result already
                self.stack.close()

    def open(self, wanted):
        """Start and prepare a guest that can stay for the recipes that are left, or as long as is allowed."""
        now = dt.datetime.now(dt.timezone.utc)
        needed = SETUP + sum(r['timeout'] + suite.SETUP_SECONDS for r in self.owner.left())
        limit = min(MOST, needed, (guard.next_nightly(now) - now).total_seconds() - 60)
        if limit < SETUP + wanted:
            raise CouldntRun('too little time is left before the nightly desktop check')
        row = image(self.plan['desktop'])
        out = self.owner.folder / 'guests' / uuid.uuid4().hex[:4]
        out.mkdir(parents=True, mode=0o700)
        self.run_folder = ROOT / 'work/lab-runs' / ('m' + uuid.uuid4().hex[:7])
        self.stack = contextlib.ExitStack()
        try:
            self.held = suite.enter_job(self.stack, self.owner, {'timeout': limit - suite.SETUP_SECONDS}, self, **NEEDS)
            print('starting a virtual machine', flush=True)
            launch(row, self.run_folder, out, self.held)
            self.prepare(row, out)
            monitor(self.run_folder, 'savevm ready')
        except TROUBLE as error:
            # Its own words are only for the log: they may name addresses and folders.
            print('the virtual machine could not be prepared: %s' % error, file=sys.stderr, flush=True)
            why = self.held and self.held.reason
            self.close()
            raise CouldntRun(why or 'the virtual machine could not be prepared (%s)' % type(error).__name__) from error
        except BaseException:
            self.close()
            raise
        self.profile, self.clean = row['profile'], True
        print('the virtual machine is ready; its screen is at 127.0.0.1:%d' % (5900 + lab.state(self.run_folder)['vnc_display']), flush=True)

    def prepare(self, row, out):
        """What the nightly desktop check does to its guests, and put.gd's MCP helper."""
        run, kind = self.run_folder, self.plan['package']
        if kind == 'rpm':
            nightly_desktop_guest.install_rpm(run, self.package, out)
        else:
            with (out / 'install.log').open('wb') as log:
                if self.held.run([sys.executable, ROOT / 'tools/lab/lab.py', 'install', '--run', run, '--' + kind, self.package],
                                 stdout=log, stderr=log, cwd=ROOT, timeout=1200).returncode:
                    raise CouldntRun('put.gd could not be installed in the virtual machine')
        self.profiles = nightly_desktop_guest.prepare(run, dict(row, package=kind), out)
        folder = lab.ssh(run, 'mkdir -p "$HOME/putgd-lab/mcp"; cd "$HOME/putgd-lab/mcp"; pwd').strip()
        version = int(lab.ssh(run, 'python3 -c "import sys; print(\'%d%d\' % sys.version_info[:2])"'))
        for source in (suite.mcp_libraries(version), ROOT / 'tools/mcp'):
            with subprocess.Popen(['tar', '-C', str(source), '--exclude=.venv', '-cf', '-', '.'], stdout=subprocess.PIPE) as archive:
                subprocess.run([*map(str, lab.ssh_args(run)), 'tar -xf - -C ' + shlex.quote(folder)], stdin=archive.stdout,
                               check=True, timeout=120)
        python = '#!/bin/sh\nPYTHONPATH=%s exec python3 ' % shlex.quote(folder)
        for name, words in {'python': '', 'helper': '-c "from share_mcp.server import main; main()" '}.items():
            lab.ssh(run, "cat > {0} <<'MAP_END'\n{1}\nMAP_END\nchmod 755 {0}\n".format(
                shlex.quote('%s/map-%s' % (folder, name)), python + words + '"$@"'))
        nightly.save(self.profiles / (self.plan['desktop'] + '.d') / 'zz-map.json',
                     dict(mcp_python=folder + '/map-python', mcp_helper=folder + '/map-helper'))

    def answers(self):
        try:
            lab.verify_owned_guest(self.run_folder)
            lab.guest_session(self.run_folder, 'true', timeout=30)
            return True
        except TROUBLE:
            return False

    def go_back(self):
        """To the state right after the setup."""
        try:
            # The connection that the driver's logins shared ends here for the guest, but this side would wait on it.
            if (self.run_folder / 'ssh.sock').exists():
                subprocess.run([*map(str, lab.ssh_args(self.run_folder)), '-O', 'exit', '-S', str(self.run_folder / 'ssh.sock')],
                               capture_output=True, timeout=20)
            monitor(self.run_folder, 'loadvm ready')
            lab.ssh(self.run_folder, SET_CLOCK.format(now=int(time.time())), timeout=60)
            self.clean = self.answers()
        except (CouldntRun, *TROUBLE):
            self.clean = False

    @contextlib.contextmanager
    def job(self, recipe):
        limit = recipe['timeout'] + suite.SETUP_SECONDS
        if self.held and (self.held.reason or self.held.remaining() < limit + 60):
            self.close()
        if self.held and not self.clean:
            self.go_back()
            if not self.clean:
                print('the virtual machine no longer answers', flush=True)
                self.close()
        if not self.held:
            self.open(limit)
        self.clean = False
        yield types.SimpleNamespace(run=functools.partial(self.drive, limit))

    def drive(self, limit, command, **popen):
        try:
            return self.held.run(command, timeout=limit, **popen)
        except subprocess.TimeoutExpired:
            raise CouldntRun('the time limit of %d s passed' % limit) from None

    @contextlib.contextmanager
    def session(self, _run):
        """What the driver must know to work in this guest, and its environment."""
        yield (['--placement', 'guest', '--guest', self.profile, '--run', str(self.run_folder), '--profiles', str(self.profiles),
                '--session-root', '/dev/shm/m' + uuid.uuid4().hex[:8]],
               dict(os.environ, PUTGD_LAB_SSH_SHARE='1', PUTGD_PROBE_PRELOAD='1'))

    def passed(self):
        self.clean = True


if __name__ == '__main__':
    if sys.argv[1:2] != ['retire'] or len(sys.argv) != 4:
        raise SystemExit(__doc__)
    retire(Path(sys.argv[2]), Path(sys.argv[3]))
