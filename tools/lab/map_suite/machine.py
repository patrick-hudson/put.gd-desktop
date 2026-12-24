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

from tools.lab import fresh_guest, guest_reboot, hyprland_permission, lab, nightly_desktop_guest, nightly_desktops as nightly, old_gnome_extension
from tools.lab.map_suite import guard, guest, nixos, suite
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
# GNOME warns below 1 GB and 5 % free. Ubuntu's image starts with 3 GB, a run took it below that, and the banner lay over the page of a
# scrolling capture (2026-12-23, #3520). The size is the one it never warns above.
LOW_DISK_OFF = 'gsettings set org.gnome.settings-daemon.plugins.housekeeping free-size-gb-no-notify 0\n'
# Two code readers that are not put.gd's, and two more languages for Tesseract: the text checks compare with them.
# Fedora has the second reader only as a Python module. FFmpeg and Pillow grade the recordings, pactl gives them sound.
# python3-gi-cairo: SHADES and the driver's own windows draw with it, and Debian's Plasma comes without it, as without GTK 4
# for Python, which shows the long text of scroll.text_views.
READERS = {'apt': 'apt-get install -y --no-install-recommends zbar-tools zxing-cpp-tools tesseract-ocr-deu tesseract-ocr-fra ffmpeg python3-pil python3-gi-cairo gir1.2-gtk-4.0 pulseaudio-utils',
           'dnf': 'dnf --color=never install -y zbar python3-zxing-cpp tesseract-langpack-deu tesseract-langpack-fra ffmpeg-free python3-pillow',
           'pacman': 'pacman -S --noconfirm --needed tesseract-data-deu tesseract-data-fra'}
# Aurora's system is read-only, and each layer on it is a second copy of the system: these come in one layer with the lab's own tools.
LAYERED = 'zbar python3-zxing-cpp tesseract-langpack-deu tesseract-langpack-fra'
AURORA_DESKTOP = 'kwin plasma-workspace qt6-qtbase qt6-qtwayland xdg-desktop-portal xdg-desktop-portal-kde'
AURORA_GIB = 20                         # the first guest had used 12.3 GiB, with two layers, before its state was saved
# Every December Plasma asks for a donation, in a banner that stays on the screen. It closes only while the part that
# shows it still runs; after that the banner stayed in two guests.
NO_DONATION = '''set +e
export XDG_CONFIG_HOME="$HOME/.config"
for n in $(seq 1 30); do busctl --user call org.freedesktop.Notifications /org/freedesktop/Notifications org.freedesktop.Notifications CloseNotification u $n; done
kwriteconfig6 --file kded6rc --group Module-donationmessage --key autoload --type bool false
busctl --user call org.kde.kded6 /kded org.kde.kded6 unloadModule s donationmessage
true'''
SCREEN = '1920x1080+0+0'                # the scrolling pages don't fit on the 1280x800 a guest starts with
TWO_SCREENS = '1280x800+0+0,1024x768+1280+0'   # for the checks that need two monitors
# Checks of put.gd's GNOME extension: what GNOME loads before the check, and before its deliberate failure. A number is an
# older version, REBOOT loads the installed one again. The guest is set up with the installed one loaded.
REBOOT = 'reboot'
EXTENSION = {'monitors.gnome_outdated': ([19], []), 'monitors.gnome_update_waiting': ([25], []), 'monitors.before_login': ([25], []),
             'monitors.after_login': ([25, REBOOT], [25])}
# What Hyprland is told about put.gd's screen capture before the check, and before its deliberate failure. It reads that only at its start.
# Only on Omarchy: NixOS writes Hyprland's configuration anew at every start.
PERMISSION = {'hyprland.permission': (['deny'], ['allow']), 'hyprland.permission_allowed': (['allow'], ['deny'])}
STEP_SECONDS = 500                      # for one of these steps: a download and a reboot
# Budgie's compositor gives a dialog no place, so the checks need it at a known one (see the profile's own rules).
# Without a rule here a check never finds the dialog it has opened. These are all of put.gd's dialogs that belong to another window.
# A "*" stands for the name of a file.
DIALOGS = {
    'putgd-ui': ('Add destination', 'Backdrop color', 'Cancel all uploads', "Can't delete from Proton Drive", 'Choose a ShareX custom uploader file',
                 'Choose a backdrop picture', 'Choose output folder', 'Choose the SSH key file', 'Choose the browser program', 'Clear error log',
                 'Clear history records', 'Clear logs', 'Clear temporary files', 'Create diagnostics package', 'Custom color', 'Deletion technical details', 'Destination removed',
                 'Discard album', 'Discard edits', 'Download the original?', 'Edit an image file', 'Error', 'Forget key', 'Gradient end color', 'Help', 'History preview storage', 'Import Google OAuth Client JSON',
                 'Import Service Account JSON', 'Import a ShareX custom uploader', 'Make an album from images', 'New Dropbox folder',
                 'New Google Drive folder', 'New Proton folder', 'Preview: *', 'QR code: *', 'Reload settings from file', 'Remove destination', 'Remove from History only', 'Remove item', 'Remove items',
                 'Reset limits to defaults', 'Save QR code', 'Save a copy', 'Save diagnostics packages to', 'Save original file as',
                 'Switch to an older version', "Upload didn't start", 'Upload encrypted files', 'Upload files',
                 'Use an untested destination'),
    'putgd-record': ('Discard recording', 'Export failed', 'Recording error', 'Save a copy')}
# "How capture actions work" is 991 px high: from 100 down its Close button lies behind the panel, and its end below the screen.
LABWC_RULES = [dict(app_id=app, title=topic + ' — put.gd', position=[120, 20 if topic == 'Help' else 100])
               for app, topics in DIALOGS.items() for topic in topics]
# A state that is saved while the screen draws can be a bad one: after every `loadvm` of it the screen stands still for good, while
# everything else works, and each picture from then on is an old one. This window has another shade in every frame, on every
# monitor, so a living screen changes with it.
SHADES = '''import gi
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, GLib, Gtk
shade, areas = [0], []
def draw(_area, paint):
    paint.set_source_rgb(*[shade[0] * 37 % 256 / 255] * 3)
    paint.paint()
def turn():
    shade[0] += 1
    for area in areas:
        area.queue_draw()
    return True
for number in range(Gdk.Display.get_default().get_n_monitors()):
    window = Gtk.Window(title='putgd screen')
    window.set_decorated(False)
    areas.append(Gtk.DrawingArea())
    areas[-1].connect('draw', draw)
    window.add(areas[-1])
    window.show_all()
    window.fullscreen_on_monitor(Gdk.Screen.get_default(), number)
GLib.timeout_add(100, turn)
GLib.timeout_add_seconds(40, Gtk.main_quit)
Gtk.main()
'''
LIVE_PICTURES, LIVE_WAIT = 5, 15        # so many different pictures within so many seconds
STATES, SETTLE = ('ready', 'spare'), 3  # what is saved of a guest, each after so many seconds in which nothing should move
GUESTS = 3                              # so many are started when none of these states can be used
TROUBLE = (lab.LabError, OSError, RuntimeError, subprocess.SubprocessError, ValueError)


class StandsStill(CouldntRun):
    """This guest has no state to go back to with a screen that moves."""


def asset(desktop, package=None):
    """(kind, release file) of the package to run in a guest of this desktop: its own kind when none is named."""
    fitting = guest.ASSETS.get(desktop, {})
    kind = package or next(iter(fitting), None)
    if kind not in fitting:
        raise CouldntRun('no virtual machine of this desktop runs that package')
    return kind, fitting[kind]


def monitor(run, command):
    with lab.QMP(run / 'qmp.sock', timeout=guest.STATE_SECONDS) as qmp:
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
        self.clean, self.monitors, self.recipe, self.state = False, 1, {}, STATES[0]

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
        limit = min(MOST, needed, (guard.free_until(self.plan['host'], now) - now).total_seconds() - 300)   # it may wait for memory first
        if limit < SETUP + wanted:
            raise CouldntRun('too little time is left before the nightly desktop check')
        row = guest.rows().get(self.plan['desktop'])
        if not row:
            raise CouldntRun('this machine has no image of that desktop')
        if self.plan.get('package') == 'appimage' and self.plan['desktop'].startswith(('kubuntu', 'debian')):
            raise CouldntRun('no virtual machine of this desktop is made ready for the AppImage')
        # An image that takes a distribution's own package takes the AppImage by a profile of its own.
        if self.plan.get('package') == 'appimage' and (ROOT / 'tools/lab/profiles' / (row['profile'] + '-appimage.yaml')).is_file():
            row = dict(row, profile=row['profile'] + '-appimage')
        out = self.owner.folder / 'guests' / uuid.uuid4().hex[:4]
        out.mkdir(parents=True, mode=0o700)
        self.run_folder = ROOT / 'work/lab-runs' / ('m' + uuid.uuid4().hex[:7])
        self.stack = contextlib.ExitStack()
        try:
            self.held = suite.enter_job(self.stack, self.owner, {'timeout': limit - suite.SETUP_SECONDS}, self,
                                        **dict(NEEDS, need_disk_gib=AURORA_GIB if 'aurora' in self.plan['desktop'] else NEEDS['need_disk_gib']))
            print('starting a virtual machine', flush=True)
            guest.launch(row, self.run_folder, out, self.held, TWO_SCREENS if self.monitors == 2 else None)
            self.prepare(row, out)
            self.save()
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
        elif kind == 'arch':
            nightly_desktop_guest.install_arch(run, self.package, out, 'nightly' if self.plan['tag'].endswith('-nightly') else 'stable')
        else:
            if kind == 'appimage' and (missing := fresh_guest.lacking(fresh_guest.look(run, self.package, out))):
                raise CouldntRun(missing)
            with (out / 'install.log').open('wb') as log:
                if self.held.run([sys.executable, ROOT / 'tools/lab/lab.py', 'install', '--run', run, '--' + kind, self.package],
                                 stdout=log, stderr=log, cwd=ROOT, timeout=1200).returncode:
                    raise CouldntRun('put.gd could not be installed in the virtual machine')
        # The nightly's own preparation takes an AppImage's guest for Aurora; elsewhere the test tools come as they do beside the package.
        if kind == 'appimage' and self.plan['desktop'].startswith('fedora'):
            kept = nightly_desktop_guest.PROTECTED_DESKTOPS.get(row['profile'], nightly_desktop_guest.FEDORA_DESKTOP)
            lab.ssh(run, "sudo -n dnf --color=never --exclude=%s install -y %s" % (
                shlex.quote(','.join(kept)), nightly_desktop_guest.fedora_tools(row['profile'])), timeout=900)
            row = dict(row, probePackageManager='rpm')     # the tray extension comes too
        elif kind == 'appimage' and self.plan['desktop'].split('-')[0] in ('ubuntu', 'mint'):
            lab.ssh(run, 'sudo -n apt-get -q update', timeout=300)      # the image's own package lists are old
            row = dict(row, probePackageManager='deb')
        if aurora := 'aurora' in self.plan['desktop']:
            tools = nightly_desktop_guest.ATOMIC_TOOLS.replace(' gnome-keyring;', ' gnome-keyring %s;' % LAYERED)
            # The nightly's own look at these comes after this layer, so it can't see what this one changes.
            before = lab.ssh(run, 'rpm -q ' + AURORA_DESKTOP)
            (out / 'layer.txt').write_text(lab.guest_session(run, tools + NO_DONATION, timeout=1200))
            if lab.ssh(run, 'rpm -q ' + AURORA_DESKTOP) != before:
                raise CouldntRun("the lab's tools changed a part of Aurora's desktop")
        if 'gnome' in self.plan['desktop']:
            lab.guest_session(run, LOW_DISK_OFF, timeout=30)
        self.profiles = nightly_desktop_guest.prepare(run, dict(row, package=kind), out)
        if 'mint' in self.plan['desktop']:
            lab.ssh(run, UPDATE_MANAGER_OFF)
        self.guest = guest.Guest(run, dict(row, package=kind), self.plan['tag'], out, self.held)
        # Without them those checks say so themselves.
        if not aurora:
            self.guest.ssh('sudo -n ' + READERS.get(self.guest.package_manager, 'true'), timeout=600, check=False)
        if (out / 'lab-libraries.json').exists():
            brought = fresh_guest.added(run, out)['libraries']
            print("the lab's own tools brought %d system libraries; %s/lab-libraries.json has them" % (len(brought), out.name), flush=True)
        # Fedora's own FFmpeg decodes no H.264 or H.265, which the check of a recording's exports reads (clips.py).
        lab.ssh(run, 'mkdir -p "$HOME/.local/bin"')
        lab.put(run, str(suite.whole_ffmpeg()), '.local/bin/ffmpeg-full')
        if self.guest.package_manager == 'nix':
            self.lend_nixos_tools()
        elif any(recipe['name'].startswith(('scroll.', 'scroll_inside.')) for recipe in self.owner.left()):
            self.lend_chrome()
        # Some checks have a mouse and a keyboard of their own.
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

    def lend_chrome(self):
        """Chrome beside the system, where the scrolling checks look for it. Without it those that want it say so themselves."""
        try:
            with suite.chrome().open('rb') as archive:
                subprocess.run([*map(str, lab.ssh_args(self.run_folder)),
                                'mkdir -p {0} && tar -xJf - -C {0} ./opt'.format('work/map-suite/borrowed/google-chrome')],
                               stdin=archive, check=True, timeout=300)
        except (CouldntRun, OSError, subprocess.SubprocessError) as error:
            print('no Chrome in this virtual machine: %s' % error, file=sys.stderr, flush=True)

    def lend_nixos_tools(self):
        """NixOS starts no program that was made for another system, Google's Chrome included, so its guest gets Nix packages.
        Without them the checks that want one say so themselves."""
        try:
            print("the lab's programs brought %d Nix packages" % nixos.lend_tools(self.run_folder), flush=True)
        except (CouldntRun, *TROUBLE) as error:
            print("the lab's programs are not in this virtual machine: %s" % error, file=sys.stderr, flush=True)

    def screens(self):
        return lab.layout(self.run_folder, TWO_SCREENS if self.monitors == 2 else SCREEN)['ok']

    def moves(self):
        """The screen shows what changes on it: on each monitor several different pictures in a row."""
        number = int(lab.guest_session(self.run_folder, 'python3 -c %s < /dev/null > /dev/null 2>&1 &\necho $!\n' % shlex.quote(SHADES), timeout=30).split()[-1])
        seen, end = [set() for _ in range(self.monitors)], time.monotonic() + LIVE_WAIT
        try:
            while time.monotonic() < end:
                for head, pictures in enumerate(seen):
                    pictures.add(lab.screenshot(self.run_folder, 'live', head)['sha256'])
                if min(map(len, seen)) >= LIVE_PICTURES:
                    return True
                time.sleep(.1)
        finally:
            ran = lab.ssh(self.run_folder, 'kill {0} 2> /dev/null && echo ran; while kill -0 {0} 2> /dev/null; do sleep .1; done'.format(number), timeout=30)
        print('its screen stands still' if ran.strip() else 'the window that shows whether its screen moves did not run', file=sys.stderr, flush=True)
        return False

    def save(self):
        """The state that go_back() returns to: the first that comes back with a screen that moves. After a bad one the guest
        itself can't be saved again, so there are two before either is loaded."""
        for state in STATES:
            time.sleep(SETTLE)
            monitor(self.run_folder, 'savevm ' + state)
        for self.state in STATES:
            if self.loads() and self.moves():
                break
            print('the saved state %r is a bad one' % self.state, flush=True)
        else:
            raise StandsStill('the screen of the virtual machine stands still after it went back')
        for state in STATES:
            if state != self.state:
                monitor(self.run_folder, 'delvm ' + state)

    def loads(self):
        """Load the state, once more after a refusal. With two monitors QEMU now and then can't
        ("Missing section footer ... virtio-gpu"); the next try can."""
        for _ in range(2):
            try:
                self.load()
                return True
            except CouldntRun as error:
                print('the virtual machine did not go back: %s' % error, file=sys.stderr, flush=True)
        return False

    def load(self):
        self.hang_up()
        monitor(self.run_folder, 'loadvm ' + self.state)
        monitor(self.run_folder, 'cont')    # after a load that failed it stands still, also when the next one works
        self.guest.root('date -s @%d' % time.time(), timeout=60, check=False)

    def answers(self):
        try:
            lab.verify_owned_guest(self.run_folder)
            lab.guest_session(self.run_folder, 'true', timeout=30)
            if self.monitors == 1 or self.screens():   # a check may have moved the monitors
                return self.moves()
            print('its monitors are not as they were', file=sys.stderr, flush=True)
        except TROUBLE as error:
            print('it does not answer: %s: %s' % (type(error).__name__, error), file=sys.stderr, flush=True)
        return False

    def hang_up(self):
        """The connection that the driver's logins shared ends for a guest that goes back or restarts, but this side would wait on it."""
        if (self.run_folder / 'ssh.sock').exists():
            subprocess.run([*map(str, lab.ssh_args(self.run_folder)), '-O', 'exit', '-S', str(self.run_folder / 'ssh.sock')],
                           capture_output=True, timeout=20)

    def load_step(self, step):
        self.hang_up()
        if 'omarchy' in self.plan['desktop']:
            hyprland_permission.load(self.run_folder, step)
            self.guest.root('modprobe uinput; chmod 666 /dev/uinput', check=False)   # the restart took that back
        elif step == REBOOT:
            guest_reboot.reboot(self.run_folder)
        else:
            old_gnome_extension.load(self.run_folder, step)
        if not self.screens():
            raise CouldntRun('the virtual machine did not take its monitors after a restart')

    def steps(self, recipe):
        broken = (recipe.get('red') or self.plan['red']) and not recipe.get('older')
        known = EXTENSION if 'gnome' in self.plan['desktop'] else PERMISSION if 'omarchy' in self.plan['desktop'] else {}
        return known.get(recipe['name'], ([], []))[bool(broken)]

    def seconds(self, recipe):
        return recipe['timeout'] + suite.SETUP_SECONDS + STEP_SECONDS * len(self.steps(recipe))

    def go_back(self):
        """To the state right after the setup. The next try can work after one that was refused, see loads()."""
        for _ in range(2):
            try:
                self.load()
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
            for left in reversed(range(GUESTS)):
                try:
                    self.open(whole)
                    break
                except StandsStill as error:
                    print('%s; %s' % (error, 'a new one is started' if left else 'that was the last try'), flush=True)
                    if not left:
                        raise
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
                self.load_step(step)
        except TROUBLE as error:
            print('the virtual machine was not prepared for this check: %s' % error, file=sys.stderr, flush=True)
            raise CouldntRun('the virtual machine did not load what this check needs before it') from error
        yield (['--placement', 'guest', '--guest', self.profile, '--run', str(self.run_folder), '--profiles', str(self.profiles),
                '--session-root', '/dev/shm/m' + uuid.uuid4().hex[:8]],
               dict(os.environ, PUTGD_LAB_SSH_SHARE='1', PUTGD_PROBE_PRELOAD='1'))

    def passed(self):
        # With two, a check may leave another extension or main monitor. A permission stays until the guest goes back.
        self.clean = self.monitors == 1 and not self.steps(self.recipe)

