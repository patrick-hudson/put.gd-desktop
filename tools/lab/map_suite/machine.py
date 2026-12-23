"""One disposable virtual machine for many recipes: what `suite.py run ... --guest` runs them in.

It is guest.py's machine, from the image that ~/work/map-suite/guests.json names, prepared the way the nightly
desktop check prepares its own, and retired at the end, also after a crash.
"""
import contextlib
import datetime as dt
import functools
import os
import shlex
import subprocess
import sys
import time
import types
import uuid

from tools.lab import fresh_guest, guest_reboot, lab, nightly_desktop_guest, nightly_desktops as nightly, old_gnome_extension
from tools.lab.map_suite import guard, guest, suite
from tools.lab.map_suite.api import CouldntRun
from tools.lab.surface_driver.profiles import load_profile

ROOT = suite.ROOT
NEEDS = dict(need_disk_gib=12, need_ram_gib=guest.RAM_GIB, max_output_gib=4, guest=True)
SETUP, MOST = 2400, 5 * 3600           # seconds: preparing a guest, and the longest that one is kept
# Mint's Update Manager opens a window some ten minutes after the login. The nightly's set-up looks for it by its path, but it calls itself mintUpdate.
UPDATE_MANAGER_OFF = '''mkdir -p ~/.config/autostart
printf '[Desktop Entry]\\nType=Application\\nName=Update Manager\\nHidden=true\\n' > ~/.config/autostart/mintupdate.desktop
for _ in 1 2 3 4 5; do
  pids=$(pgrep -u "$(id -u)" -x mintUpdate) || exit 0
  kill $pids; sleep 1
done'''
# Two code readers that are not put.gd's, and two more languages for Tesseract: the text checks compare with them.
# Fedora has only one of the readers. FFmpeg and Pillow grade the recordings, pactl gives them sound.
READERS = {'apt': 'apt-get install -y --no-install-recommends zbar-tools zxing-cpp-tools tesseract-ocr-deu tesseract-ocr-fra ffmpeg python3-pil pulseaudio-utils',
           'dnf': 'dnf --color=never install -y zbar tesseract-langpack-deu tesseract-langpack-fra ffmpeg-free python3-pillow'}
SCREEN = '1920x1080+0+0'                # the scrolling pages don't fit on the 1280x800 a guest starts with
TWO_SCREENS = '1280x800+0+0,1024x768+1280+0'   # for the checks that need two monitors
# Checks of put.gd's GNOME extension: what GNOME loads before the check, and before its deliberate failure. A number is an
# older version, REBOOT loads the installed one again. The guest is set up with the installed one loaded.
REBOOT = 'reboot'
EXTENSION = {'monitors.gnome_outdated': ([19], []), 'monitors.gnome_update_waiting': ([25], []), 'monitors.before_login': ([25], []),
             'monitors.after_login': ([25, REBOOT], [25])}
EXTENSION_SECONDS = 500                 # for one of these steps: a download and a reboot
# Budgie's compositor gives a dialog no place, so the checks need it at a known one (see the profile's own rules).
LABWC_RULES = [dict(app_id='putgd-ui', title='Save a copy — put.gd', position=[120, 100])]
TROUBLE = (lab.LabError, OSError, RuntimeError, subprocess.SubprocessError, ValueError)


def asset(desktop, package=None):
    """(kind, release file) of the package to run in a guest of this desktop: its own kind when none is named."""
    fitting = guest.ASSETS.get(desktop, {})
    kind = package or next(iter(fitting), None)
    if kind not in fitting:
        raise CouldntRun('no virtual machine of this desktop runs that package')
    return kind, fitting[kind]


def monitor(run, command):
    with lab.QMP(run / 'qmp.sock', timeout=240) as qmp:
        said = qmp.execute('human-monitor-command', {'command-line': command})
    if said.strip():
        raise CouldntRun('the virtual machine refused a command: ' + said.strip().splitlines()[0])


class Machine:
    """The guest that a run's recipes share. A recipe that did not pass may have left something behind, so the next
    one starts from the state right after the setup; a guest that no longer answers is replaced by a new one."""
    lost = None

    def __init__(self, run, package):
        self.plan, self.owner, self.package = run.plan, run, package
        self.held = self.run_folder = self.profiles = self.guest = None
        self.clean, self.monitors, self.recipe = False, 1, {}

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
        needed = SETUP + sum(self.seconds(r) for r in self.owner.left())
        limit = min(MOST, needed, (guard.free_until(self.plan['host'], now) - now).total_seconds() - 60)
        if limit < SETUP + wanted:
            raise CouldntRun('too little time is left before the nightly desktop check')
        row = guest.rows().get(self.plan['desktop'])
        if not row:
            raise CouldntRun('this machine has no image of that desktop')
        out = self.owner.folder / 'guests' / uuid.uuid4().hex[:4]
        out.mkdir(parents=True, mode=0o700)
        self.run_folder = ROOT / 'work/lab-runs' / ('m' + uuid.uuid4().hex[:7])
        self.stack = contextlib.ExitStack()
        try:
            self.held = suite.enter_job(self.stack, self.owner, {'timeout': limit - suite.SETUP_SECONDS}, self, **NEEDS)
            print('starting a virtual machine', flush=True)
            guest.launch(row, self.run_folder, out, self.held, TWO_SCREENS if self.monitors == 2 else None)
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
        print('the virtual machine is ready', flush=True)

    def prepare(self, row, out):
        """What the nightly desktop check does to its guests, and put.gd's MCP helper."""
        run, kind = self.run_folder, self.plan['package']
        if kind == 'rpm':
            # One slow mirror held an install for over 15 minutes; Fedora has others.
            lab.ssh(run, 'sudo -n dnf config-manager setopt minrate=300k timeout=10 max_parallel_downloads=10')
            nightly_desktop_guest.install_rpm(run, self.package, out)
        else:
            if kind == 'appimage' and (missing := fresh_guest.lacking(fresh_guest.look(run, self.package, out))):
                raise CouldntRun(missing)
            with (out / 'install.log').open('wb') as log:
                if self.held.run([sys.executable, ROOT / 'tools/lab/lab.py', 'install', '--run', run, '--' + kind, self.package],
                                 stdout=log, stderr=log, cwd=ROOT, timeout=1200).returncode:
                    raise CouldntRun('put.gd could not be installed in the virtual machine')
        self.profiles = nightly_desktop_guest.prepare(run, dict(row, package=kind), out)
        if 'mint' in self.plan['desktop']:
            lab.ssh(run, UPDATE_MANAGER_OFF)
        self.guest = guest.Guest(run, dict(row, package=kind), self.plan['tag'], out, self.held)
        # Without them those checks say so themselves.
        self.guest.ssh('sudo -n ' + READERS.get(self.guest.package_manager, 'true'), timeout=600, check=False)
        if (out / 'lab-libraries.json').exists():
            brought = fresh_guest.added(run, out)['libraries']
            print("the lab's own tools brought %d system libraries; %s/lab-libraries.json has them" % (len(brought), out.name), flush=True)
        # Fedora's own FFmpeg decodes no H.264 or H.265, which the check of a recording's exports reads (clips.py).
        lab.ssh(run, 'mkdir -p "$HOME/.local/bin"')
        lab.put(run, str(suite.whole_ffmpeg()), '.local/bin/ffmpeg-full')
        # Some checks have a mouse and a keyboard of their own. Fedora's image lets its account run only dnf as root;
        # there those checks say so, and after go_back() the clock stays behind.
        self.guest.root('modprobe uinput; chmod 666 /dev/uinput', check=False)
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
        own = dict(mcp_python=folder + '/map-python', mcp_helper=folder + '/map-helper')
        if rules := load_profile(self.plan['desktop'], self.profiles).get('compositor', {}).get('window_rules'):
            own['compositor'] = dict(window_rules=rules + LABWC_RULES, clear_banners_only=True, popups_in_captures=True)
            nightly_desktop_guest.prepare_labwc_rules(run, out, own['compositor']['window_rules'])
        nightly.save(self.profiles / (self.plan['desktop'] + '.d') / 'zz-map.json', own)
        if self.monitors == 2 and 'budgie' in self.plan['desktop']:   # its panel, with the tray, goes to the monitor that appeared first
            lab.guest_session(run, 'gsettings set com.solus-project.budgie-panel primary-monitor-list "[\'Virtual-1\']"\n', timeout=15)
        if not self.screens():
            raise CouldntRun('the virtual machine did not take its screen size')

    def screens(self):
        return lab.layout(self.run_folder, TWO_SCREENS if self.monitors == 2 else SCREEN)['ok']

    def answers(self):
        try:
            lab.verify_owned_guest(self.run_folder)
            lab.guest_session(self.run_folder, 'true', timeout=30)
            if self.monitors == 1 or self.screens():   # a check may have moved the monitors
                return True
            print('its monitors are not as they were', file=sys.stderr, flush=True)
        except TROUBLE as error:
            print('it does not answer: %s: %s' % (type(error).__name__, error), file=sys.stderr, flush=True)
        return False

    def hang_up(self):
        """The connection that the driver's logins shared ends for a guest that goes back or restarts, but this side would wait on it."""
        if (self.run_folder / 'ssh.sock').exists():
            subprocess.run([*map(str, lab.ssh_args(self.run_folder)), '-O', 'exit', '-S', str(self.run_folder / 'ssh.sock')],
                           capture_output=True, timeout=20)

    def load_extension(self, step):
        self.hang_up()
        if step == REBOOT:
            guest_reboot.reboot(self.run_folder)
        else:
            old_gnome_extension.load(self.run_folder, step)
        if not self.screens():
            raise CouldntRun('the virtual machine did not take its monitors after a restart')

    def steps(self, recipe):
        broken = (recipe.get('red') or self.plan['red']) and not recipe.get('older')
        return EXTENSION.get(recipe['name'], ([], []))[bool(broken)] if 'gnome' in self.plan['desktop'] else []

    def seconds(self, recipe):
        return recipe['timeout'] + suite.SETUP_SECONDS + EXTENSION_SECONDS * len(self.steps(recipe))

    def go_back(self):
        """To the state right after the setup. With two monitors QEMU 11.1 now and then can't load it
        ("Missing section footer ... virtio-gpu"); the next try can."""
        for _ in range(2):
            try:
                self.hang_up()
                monitor(self.run_folder, 'loadvm ready')
                monitor(self.run_folder, 'cont')    # after a load that failed it stands still, also when the next one works
                self.guest.root('date -s @%d' % time.time(), timeout=60, check=False)
                self.clean = self.answers()
            except (CouldntRun, *TROUBLE) as error:
                print('the virtual machine did not go back: %s: %s' % (type(error).__name__, error), file=sys.stderr, flush=True)
                self.clean = False
            if self.clean:
                return

    @contextlib.contextmanager
    def job(self, recipe):
        limit = recipe['timeout'] + suite.SETUP_SECONDS
        whole, monitors, self.recipe = self.seconds(recipe), recipe.get('monitors', 1), recipe
        if self.held and (self.held.reason or self.held.remaining() < whole + 60 or self.monitors != monitors):
            self.close()
        if self.held and not self.clean:
            self.go_back()
            if not self.clean:
                print('the virtual machine no longer answers', flush=True)
                self.close()
        if not self.held:
            self.monitors = monitors
            self.open(whole)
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
        try:
            for step in self.steps(self.recipe):
                self.load_extension(step)
        except TROUBLE as error:
            print('GNOME did not load the extension: %s' % error, file=sys.stderr, flush=True)
            raise CouldntRun('GNOME did not load the extension that this check needs') from error
        yield (['--placement', 'guest', '--guest', self.profile, '--run', str(self.run_folder), '--profiles', str(self.profiles),
                '--session-root', '/dev/shm/m' + uuid.uuid4().hex[:8]],
               dict(os.environ, PUTGD_LAB_SSH_SHARE='1', PUTGD_PROBE_PRELOAD='1'))

    def passed(self):
        self.clean = self.monitors == 1   # with two, a check may leave another extension or main monitor

