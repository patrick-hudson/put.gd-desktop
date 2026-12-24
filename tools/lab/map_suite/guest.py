#!/usr/bin/env python3
"""Run the map's checks that need a whole desktop: install, upgrade, removal, logout and reboot.

  guest.py run TAG --desktop ubuntu-gnome-wayland --package deb --checks 'package.*'
  guest.py run ... --red                 break the real thing first: every check must fail
  guest.py run ... --list                only say what would run

Run it on a builder. It starts one disposable virtual machine from an image that is already there,
under guard.py, remembers its clean state, and goes back to that state before each check, so no check
sees what another one did. The machine is retired at the end. Where the images and their keys are is
private to the builder, in ~/work/map-suite/guests.json: desktop, profile, golden, knownHosts and, if the
image has one of its own, bootstrapKey. Without it the run makes a key, see login.py. RUN/run.json and
RUN/results.json are what results.py reads.
"""
import argparse
import contextlib
import datetime as dt
import errno
import fcntl
import fnmatch
import functools
import importlib
import inspect
import io
import json
import os
from pathlib import Path
import pkgutil
import re
import shlex
import socket
import subprocess
import sys
import time
import traceback
import urllib.request
import uuid

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab import lab, nightly_desktops as nightly  # noqa: E402
from tools.lab.map_suite import guard, login, proof, results, source  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED, utc, version  # noqa: E402
from tools.lab.map_suite.suite import BASE, REPOSITORY, published  # noqa: E402

DISK_GIB, MEMORY_MIB = 18, 4096    # what one guest may still use on the builder, which is not ours alone
RAM_GIB = MEMORY_MIB / 1024 + .4
DISPLAYS = range(71, 79)      # VNC display N, SSH port 22400 + N
STATE_SECONDS = 1800        # to save a guest's state or go back to it: on a busy disk it took 183 seconds once, more than 240 three times, and 781 on 2026-12-24
LAB_PASSWORD = 'putgd-lab'         # the images' documented account password (docs/lab/remote-golden-images.md)
# Every December Plasma asks for a donation, in a banner that stays on the screen. It closes only while the part that
# shows it still runs; after that the banner stayed in two guests.
NO_DONATION = '''set +e
export XDG_CONFIG_HOME="$HOME/.config"
for n in $(seq 1 30); do busctl --user call org.freedesktop.Notifications /org/freedesktop/Notifications org.freedesktop.Notifications CloseNotification u $n; done
kwriteconfig6 --file kded6rc --group Module-donationmessage --key autoload --type bool false
busctl --user call org.kde.kded6 /kded org.kde.kded6 unloadModule s donationmessage
true'''
# desktop -> the published package of each kind that fits its system
ASSETS = {
    'ubuntu-gnome-wayland': {'deb': 'ubuntu26.04-x86_64.deb', 'appimage': 'x86_64.AppImage'},
    'kubuntu-kde-wayland': {'deb': 'ubuntu26.04-x86_64.deb', 'appimage': 'x86_64.AppImage'},
    'debian-kde-wayland': {'deb': 'debian13-x86_64.deb', 'appimage': 'x86_64.AppImage'},
    'mint-cinnamon-x11': {'deb': 'ubuntu24.04-x86_64.deb', 'appimage': 'x86_64.AppImage'},
    'fedora-gnome-wayland': {'rpm': 'fedora44-x86_64.rpm', 'appimage': 'x86_64.AppImage'},
    'fedora-budgie-wayland': {'rpm': 'fedora45-x86_64.rpm', 'appimage': 'x86_64.AppImage'},
    'aurora-kde-wayland': {'appimage': 'x86_64.AppImage'},
    # The flake has no file of its own: the AppImage's release names the commit.
    'nixos-hyprland-wayland': {'appimage': 'x86_64.AppImage', 'nix': 'x86_64.AppImage'},
    'omarchy-hyprland-wayland': {'arch': 'archlinux-x86_64.pkg.tar.zst', 'appimage': 'x86_64.AppImage'},
}
CHECKS = {}


class Failed(Exception):
    """An outcome that was seen and is wrong."""
    expected = True     # as RecipeFailed says it, for proof.py


def guest_check(name, *, packages, desktops=None, timeout=900, red=None, needs=None, title='', interactions=(), checks=None, lent=False):
    """Register a check. It gets `g`, and its return value is the sentence of a pass.

    `interactions` are the app actions (ids of the map's model.json) that a pass shows as well. The map adds none by itself.
    NAME is one of the map's checks, unless `checks` says otherwise: an empty tuple is for a check that shows only actions.
    LENT: it needs the builder's Proton session on loan, and only proton.py runs it.

    red(g) breaks the real thing where the check calls g.break_here(); it touches neither what the check
    looks at nor what it expects. Where a check says several things, `red` has one break for each: the check runs once
    with every one, and must fail every time. needs(tag) says why this build can not be checked, or None.
    """
    def register(function):
        if name in CHECKS:
            raise ValueError('two checks are named ' + name)
        CHECKS[name] = argparse.Namespace(name=name, run=function, packages=packages, desktops=desktops, timeout=timeout,
                                          red=red, needs=needs, interactions=list(interactions),
                                          checks=[name] if checks is None else list(checks), lent=lent, code=version(inspect.getsourcefile(function)))
        return function
    return register


def channel(tag):
    return 'nightly' if tag.endswith('-nightly') else 'stable'


LOG_OUT = {     # what runs while somebody is signed in, the desktop's own log-out, and the login screen's service
    'gnome': ('gnome-shell', 'gnome-session-quit --logout --no-prompt --force',
              'systemctl restart gdm.service 2>/dev/null || systemctl restart gdm3.service'),
    'kde-wayland': ('kwin_wayland', 'busctl --user call org.kde.Shutdown /Shutdown org.kde.Shutdown logout',
                    'systemctl restart sddm.service 2>/dev/null || systemctl restart plasmalogin.service'),
    'cinnamon': ('cinnamon', 'DISPLAY=:0 cinnamon-session-quit --logout --no-prompt --force', 'systemctl restart lightdm.service'),
    # This image's login screen signs in again two seconds after a logout. It reads its settings anew at each one, so that is switched off first.
    'budgie': ('labwc', r'''sudo -n sh -c 'printf "[Autologin]\nRelogin=false\n" > /etc/sddm.conf.d/zz-map-relogin.conf' &&
systemd-run --user --quiet --collect budgie-session-quit --logout --no-prompt --force''', 'systemctl restart sddm.service'),
    # Its power menu's own command. greetd signs in by itself only once after a start of the system, and notes that in this file.
    'omarchy': ('Hyprland', '''systemd-run --user --quiet --collect sh -c 'PATH="${OMARCHY_PATH:-/usr/share/omarchy}/bin:$PATH" exec omarchy-system logout' ''',
                'rm -f /run/greetd.run; systemctl restart greetd.service'),
    'nixos': ("'[.]?Hyprland.*'", "hyprctl -i 0 dispatch 'hl.dsp.exit()'", 'systemctl restart display-manager.service'),
}
# There systemd starts the programs of a login. It lists them when the person's own manager starts, and that one goes on while anybody
# is connected: after a logout during our connection, "Launch at login" switched on since then does nothing (Omarchy, 2026-12-24).
LISTED_ONCE = ('omarchy', 'nixos')
MANAGER = 'systemctl show -P InvocationID "user@$(id -u).service"'


class Guest:
    """What a check may use of the running guest."""

    def __init__(self, run, row, tag, out, job):
        self.run, self.row, self.tag, self.out, self.job = run, row, tag, out, job
        self.desktop, self.package, self.channel = row['desktop'], row['package'], channel(tag)
        self.version = tag[1:]
        self.red, self.broken, self.check_out, self.end = None, False, None, None
        self.recipe = None      # the check that runs, for proof.py
        self.snapshots = []

    # --- acting and looking

    def ssh(self, script, timeout=60, check=True):
        """Run a shell script as the desktop user. check=False returns (exit status, output) instead of insisting."""
        self.job.check()
        if self.end:
            timeout = min(timeout, max(1, self.end - time.monotonic()))
        head = ('export XDG_RUNTIME_DIR=/run/user/$(id -u)\nexport DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus\n'
                'export LC_ALL=C.UTF-8\n')
        if self.password:
            head += 'sudo() { [ "$1" != -n ] || shift; printf "%%s\\n" %s | command sudo -S -p "" "$@"; }\n' % LAB_PASSWORD
        try:
            done = lab.command(lab.ssh_args(self.run) + ['sh', '-s'], timeout=timeout, input=head + script + '\n', check=False)
        except subprocess.TimeoutExpired:
            raise CouldntRun('a step in the guest did not end in time') from None
        self.log(script, done)
        if done.returncode == 255:
            raise CouldntRun('the connection to the guest was lost')
        if not check:
            return done.returncode, done.stdout + done.stderr
        if done.returncode:
            raise CouldntRun('a step in the guest failed: ' + (done.stderr.strip().splitlines() or ['no message'])[-1])
        return done.stdout

    @functools.cached_property
    def password(self):
        """The account becomes root with its password, as on an ordinary computer. Some images allow it apt-get alone, without one."""
        return 'yes' in lab.ssh(self.run, "printf '%s\n' | sudo -S -k -p '' true 2>/dev/null && echo yes; true" % LAB_PASSWORD, timeout=30)

    @functools.cached_property
    def home(self):
        return self.ssh('printf %s "$HOME"')

    def json(self, script, timeout=60):
        """The JSON a command prints."""
        try:
            return json.loads(self.ssh(script, timeout))
        except ValueError:
            raise CouldntRun('a step in the guest printed no JSON') from None

    def root(self, script, timeout=300, check=True):
        """The same as root, with the account's password as its owner would type it, or through a hook of apt or dnf."""
        if not self.password and self.package_manager == 'apt':
            # These images let the account run only apt-get as root; it runs our file before an update of nothing.
            code, output = self.ssh('''f=$(mktemp -d)
cat > "$f/do" <<'MAP_ROOT'
%s
MAP_ROOT
chmod 644 "$f/do"; chmod 755 "$f"
sudo -n apt-get -o Debug::NoLocking=1 -o Dir::Etc::sourcelist=/dev/null -o Dir::Etc::sourceparts=- \\
 -o APT::Get::List-Cleanup=0 -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache= \\
 -o "APT::Update::Pre-Invoke::=sh $f/do > $f/out 2>&1; echo \\$? > $f/code; chmod 644 $f/out $f/code; true" update >/dev/null 2>&1
cat "$f/out"; code=$(cat "$f/code"); rm -f "$f/do" "$f/out" "$f/code"; rmdir "$f"; exit "$code"''' % script, timeout, check=False)
        elif not self.password and self.package_manager == 'dnf':
            # And Fedora's only dnf. Its actions plugin, of the same version as dnf, runs our file; asked for its own version, dnf
            # needs no network and changes no package.
            code, output = self.ssh('''f=$(mktemp -d); mkdir "$f/actions.d"
cat > "$f/do" <<'MAP_ROOT'
%s
MAP_ROOT
echo "sh $f/do > $f/out 2>&1; echo \\$? > $f/code; chmod 644 $f/out $f/code" > "$f/run"
echo "post_base_setup::::/bin/sh $f/run" > "$f/actions.d/map.actions"
printf '[main]\\nname = actions\\nenabled = 1\\n' > "$f/actions.conf"
{ rpm -q libdnf5-plugin-actions || sudo -n dnf install -y "libdnf5-plugin-actions-$(rpm -q --qf '%%{version}-%%{release}' libdnf5)"
} > "$f/said" 2>&1 < /dev/null
sudo -n dnf --setopt=pluginconfpath="$f" --version >> "$f/said" 2>&1 < /dev/null
if [ -s "$f/code" ]; then cat "$f/out"; code=$(cat "$f/code"); else cat "$f/said"; code=1; fi
rm -f "$f"/do "$f"/run "$f"/out "$f"/code "$f"/said "$f"/actions.conf "$f"/actions.d/map.actions; rmdir "$f/actions.d" "$f"
exit "$code"''' % script, timeout, check=False)
        else:
            code, output = self.ssh('sudo -n sh -c ' + shlex.quote(script), timeout, check=False)
        if check and code:
            raise CouldntRun('a step as root failed: ' + (output.strip().splitlines() or ['no message'])[-1])
        return output if check else (code, output)

    def ask(self, command, timeout=120, as_root=False, script='in_guest.py', **arguments):
        """One command of in_guest.py, or of another SCRIPT that answers as it does; its answer."""
        script = 'python3 "$HOME/map-check/%s" %s %s' % (script, command, shlex.quote(json.dumps(arguments)))
        if as_root:
            code, output = self.root('HOME=%s; export HOME; %s' % (shlex.quote(self.home), script), timeout, check=False)
        else:
            code, output = self.ssh(script, timeout, check=False)
        try:
            reply = json.loads(output.strip().splitlines()[-1])
        except (IndexError, ValueError):
            raise CouldntRun('looking inside the guest gave no answer') from None
        if reply.get('by') == self.version:     # this build itself ended its work badly; an older one is only the way there
            raise Failed(reply['error'])
        if 'error' in reply:
            raise CouldntRun(reply['error'])
        return reply['result']

    def put(self, path, name=None):
        name = name or Path(path).name
        lab.command(lab.scp_connection(self.run)[0] + [str(path), lab.scp_connection(self.run)[1] + 'map-check/' + name], timeout=300)
        return '$HOME/map-check/' + name

    def click(self, title, name, **more):
        """A real mouse click on a control of put.gd's window TITLE."""
        place = self.ask('spot', title=title, name=name, **more)
        self.click_at(place['x'], place['y'], place['width'], place['height'])

    def click_at(self, *place, button='left'):
        for down in (None, True, False):
            lab.pointer(self.run, *place, down=down, button=button)
            time.sleep(.15)

    def key(self, *names):
        lab.key(self.run, list(names))

    def scroll_to(self, title, name, **more):
        """Turn the mouse wheel over put.gd's window until this control is in sight."""
        for _ in range(25):
            try:
                return self.ask('spot', title=title, name=name, seconds=2, **more)
            except CouldntRun:
                place = self.screen().size
                lab.pointer(self.run, place[0] * 6 // 10, place[1] // 2, *place)
                for down in (True, False) * 2:
                    lab.pointer(self.run, place[0] * 6 // 10, place[1] // 2, *place, down=down, button='wheel-down')
                time.sleep(.4)
        raise CouldntRun('%r did not come into sight' % name)

    def drag(self, box):
        """Draw a rectangle (left, top, right, bottom) with the mouse button held."""
        size = self.screen().size
        lab.pointer(self.run, *box[:2], *size)
        time.sleep(.2)
        lab.pointer(self.run, *box[:2], *size, down=True)
        for step in range(1, 9):
            lab.pointer(self.run, *(a + (b - a) * step // 8 for a, b in zip(box[:2], box[2:])), *size)
            time.sleep(.05)
        lab.pointer(self.run, *box[2:], *size, down=False)

    def screen(self):
        """The picture on the display now, as the machine's own graphics card has it."""
        from PIL import Image
        shot = Path(lab.screenshot(self.run, 'map-' + uuid.uuid4().hex[:8])['path'])
        with Image.open(shot) as image:
            image = image.convert('RGB')
        shot.unlink()
        return image

    def fetch(self, path, name):
        """Copy a file of the guest into the evidence."""
        kept = self.check_out / name
        source = lab.scp_connection(self.run)
        lab.command(source[0] + [source[1] + str(path), str(kept)], timeout=300)
        return kept

    def expect_same(self, picture, screen, what, allowed=.005):
        """PICTURE is what SCREEN showed, but for a clock and the mouse pointer. An empty screen would prove nothing."""
        from PIL import ImageChops
        picture = picture.convert('RGB')
        colours = screen.resize((160, 100)).getcolors(20000)
        self.expect_lab(colours is None or len(colours) > 40, 'the screen shows too little to compare a picture with')
        self.expect(picture.size == screen.size, '%s is %dx%d, not %dx%d' % (what, *picture.size, *screen.size))
        changed = ImageChops.difference(picture, screen).convert('L').point(lambda v: 255 if v > 24 else 0)
        share = changed.histogram()[255] / (screen.width * screen.height)
        self.expect(share <= allowed, '%s is not what the screen showed: %.1f%% of it differs' % (what, 100 * share))
        return round(share, 5)

    def frame(self, name):
        """A picture of the whole desktop, kept as evidence."""
        self.screen().save(self.check_out / (name + '.png'))

    def read(self, name, box=None):
        """The words on the whole desktop or in BOX, read from its picture NAME: some of put.gd's texts reach no accessibility service (#2862)."""
        from PIL import Image
        self.frame(name)
        stream = io.BytesIO()
        with Image.open(self.check_out / (name + '.png')) as image:
            image = image.convert('L').crop(box or (0, 0, *image.size))
            image.resize((image.width * 3, image.height * 3), Image.Resampling.LANCZOS).save(stream, 'PNG')
        try:        # on a busy machine tesseract's own threads wait for each other: 46 s with four, 2 s with one
            done = subprocess.run(['nice', 'tesseract', '-', '-', '--psm', '6' if box else '11'], input=stream.getvalue(), capture_output=True, timeout=60,
                                  check=True, env={**os.environ, 'OMP_THREAD_LIMIT': '1'})
        except (OSError, subprocess.SubprocessError):
            raise CouldntRun('this machine can not read the words of a picture') from None
        return done.stdout.decode()

    def keep(self, name, value):
        """Keep something that was observed, as evidence."""
        nightly.save(self.check_out / (name + '.json'), value)
        return value

    def log(self, script, done):
        with (self.check_out or self.out).joinpath('steps.log').open('a') as stream:
            stream.write('%s $ %s\n[%s] %s%s\n' % (utc(), script, done.returncode, done.stdout, done.stderr))

    # --- the published packages

    @property
    def package_manager(self):
        profile = lab.state(self.run)['profile']
        return {'fedora': 'dnf', 'aurora': 'dnf', 'omarchy': 'pacman', 'nixos': 'nix'}.get(profile.split('-')[0].rstrip('0123456789'), 'apt')

    def artifact(self, tag=None):
        """The published package of TAG (this build when left out) for this desktop, checked against its release."""
        return published(tag or self.tag, self.row['asset'])[0]

    def earlier(self, kind, oldest=False):
        """The newest (or oldest) published release of KIND ('stable' or 'nightly') before this build."""
        number = lambda tag: [int(n) for n in re.findall(r'\d+', tag)]
        with urllib.request.urlopen('https://api.github.com/repos/%s/releases?per_page=100' % REPOSITORY, timeout=60) as reply:
            tags = [r['tag_name'] for r in json.load(reply) if not r['draft'] and r['published_at']]
        older = [t for t in tags if re.fullmatch(r'v\d+\.\d+\.\d+(-nightly)?', t) and channel(t) == kind and number(t) < number(self.tag)]
        if not older:
            raise CouldntRun('no earlier %s release is published' % kind)
        return (min if oldest else max)(older, key=number)

    def commit(self, tag=None):
        return published(tag or self.tag, self.row['asset'])[1]

    # --- the desktop

    def reboot(self):
        """Restart the guest's system and wait for its desktop: a real logout and login."""
        before = self.boot()
        self.ssh('sync')
        with lab.QMP(self.run / 'qmp.sock') as qmp:
            qmp.execute('system_reset')
        self.wait_for_desktop(before)

    def only_virtual(self):
        self.expect_lab((Path(self.run) / 'qmp.sock').is_socket(), 'only a virtual machine of the lab may be logged out or in')

    def sign_out(self):
        """Log out of the desktop with its own log-out, and wait until its session has ended; the system stays up."""
        self.only_virtual()
        kind = next((k for k in LOG_OUT if k in self.desktop), None)
        if kind is None:
            raise CouldntRun('no way yet to log out of this desktop')
        shell, leave, self.login_screen = LOG_OUT[kind]
        self.signed_in = running = 'pgrep -u "$(id -u)" -x %s; true' % shell
        before = set(self.ssh(running).split())
        self.expect_lab(before, 'nobody is signed in')
        self.ssh(leave)
        end = time.monotonic() + 60
        while before & set(self.ssh(running).split()):
            self.expect_lab(time.monotonic() < end, 'the desktop did not end its session')
            time.sleep(1)
        time.sleep(3)
        self.still_out()

    def still_out(self):
        self.expect_lab(not self.ssh(self.signed_in).strip(), 'the desktop signed in again before anybody asked it to')

    def sign_in(self):
        """After sign_out(): let the desktop sign in by itself, as it does on this image."""
        self.only_virtual()
        self.still_out()
        if any(name in self.desktop for name in LISTED_ONCE) and not self.ask('processes'):
            self.stay_away()
            self.still_out()
        self.root(self.login_screen)
        self.wait_for_desktop()

    def stay_away(self):
        """Nobody connects until the manager of the ended login is gone, as after a person's logout. It waits 10 s for them to return, and
        each look brings it back or starts the next one, so the looks are far apart. It takes along every program that it started, a
        put.gd that wrongly outlived the logout too. So this comes only after the check's own look, and only if none runs any more."""
        manager = self.ssh(MANAGER).strip()
        self.expect_lab(manager, 'the guest did not name the manager of its login')
        shared = Path(self.run) / 'ssh.sock'
        for away in (20, 40, 60):
            if shared.exists():
                lab.command([*lab.ssh_args(self.run), '-O', 'exit', '-S', str(shared)], timeout=20, check=False)
            time.sleep(away)
            if self.ssh(MANAGER).strip() != manager:
                return
        raise CouldntRun('the ended login did not go away, although nobody was connected')

    def sign_in_again(self):
        """Log out of the desktop and let it sign in again. What put.gd still ran in between."""
        self.sign_out()
        left = self.ask('processes')
        self.frame('signed-out')
        self.sign_in()
        return left

    def boot(self):
        return self.ssh('cat /proc/sys/kernel/random/boot_id').strip()

    def wait_for_desktop(self, before=None, seconds=240):
        shell = lab.load_profile(lab.state(self.run)['profile'])['session_process']
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            time.sleep(2)
            self.job.check()
            try:
                boot, _, running = lab.ssh(self.run, 'cat /proc/sys/kernel/random/boot_id; pgrep -u "$(id -u)" -x %s | head -1'
                                           % shlex.quote(shell), timeout=10).partition('\n')
            except (lab.LabError, subprocess.TimeoutExpired):
                continue
            if boot != before and running.strip():
                time.sleep(8)   # start-up programs begin after the shell
                self.leave_overview()
                return
        raise CouldntRun('the desktop did not come back after the restart')

    def leave_overview(self):
        """Most GNOME desktops start in the overview, where no window has the keyboard: a user's first click ends it."""
        if 'gnome' in self.desktop:
            self.ssh('busctl --user set-property org.gnome.Shell /org/gnome/Shell org.gnome.Shell OverviewActive b false', check=False)
            time.sleep(1)

    def machine(self, command):
        with lab.QMP(self.run / 'qmp.sock', timeout=STATE_SECONDS) as qmp:
            said = qmp.execute('human-monitor-command', {'command-line': command})
        if said.strip():
            raise CouldntRun('the virtual machine refused: ' + said.strip().splitlines()[0])

    def remember(self, name):
        self.ssh('sync')
        self.machine('savevm ' + name)
        self.snapshots.append(name)

    def go_back(self, name):
        self.machine('loadvm ' + name)
        # The guest's clock stood still with it; signatures and TLS need the real time.
        self.root('date -s @%d' % time.time())

    # --- the verdict

    def expect(self, condition, text):
        if not condition:
            raise Failed(text)

    def expect_lab(self, condition, reason):
        """Something this check needs from the guest, which says nothing about put.gd."""
        if not condition:
            raise CouldntRun(reason)

    def blocked(self, reason):
        raise CouldntRun(reason)

    def break_here(self, *mine):
        """The place where the check is broken. A check with several breaks names at each place the ones that belong there."""
        if self.red and (not mine or self.red in mine):
            self.red(self)
            self.broken = True

    def all_noticed(self, text):
        """The end of a deliberate failure that broke several things in turn: the check has missed every one of them."""
        miss = Failed(text)
        miss.noted = self.broken = True
        raise miss


def rows():
    """desktop -> where its image and key are on this builder."""
    place = BASE / 'guests.json'
    listed = json.loads(place.read_text()) if place.exists() else []
    found = {row['desktop']: row for row in listed if row.get('golden') and Path(row['golden']).exists()}
    # nixos66 keeps its NixOS guest's disk in the Nix store; it holds no key, and tells its own over a private port.
    for disk in (Path.home() / 'putgd-lab/nixos-hyprland-image').glob('*.qcow2'):
        found.setdefault('nixos-hyprland-wayland', dict(desktop='nixos-hyprland-wayland', profile='nixos-hyprland', golden=str(disk.resolve())))
    return found


def free_display(job, monitors=1):
    """A display whose ports nobody uses: other sessions run guests of their own here. Each monitor has the next VNC port.

    JOB holds a lock on each until its guest is gone. The ports alone are free until QEMU opens them, and two runners that
    looked in that time took the same display (#3488). A lock ends with its process; the file that stays behind means nothing.
    """
    guard.STATE.mkdir(mode=0o700, parents=True, exist_ok=True)
    for number in DISPLAYS:
        with contextlib.ExitStack() as locks, contextlib.ExitStack() as ports:
            try:
                for screen in range(number, number + monitors):
                    fcntl.flock(locks.enter_context((guard.STATE / ('display-%d.lock' % screen)).open('a')), fcntl.LOCK_EX | fcntl.LOCK_NB)
                for port in (22400 + number, *range(5900 + number, 5900 + number + monitors)):      # other tools take ports without a lock
                    ports.enter_context(socket.socket()).bind(('127.0.0.1', port))
            except OSError as error:
                if isinstance(error, BlockingIOError) or error.errno == errno.EADDRINUSE:
                    continue
                raise CouldntRun('whether display %d is free cannot be told: %s' % (number, type(error).__name__)) from error
            job.hold(locks.pop_all())
            return number
    raise CouldntRun('every place for a virtual machine is taken')


def launch(row, run, out, job, monitors=None, outside=None):
    """Boot a fresh overlay of the desktop's image and leave it clean: no put.gd, no package updater.
    monitors: lab.py's layout of more than one.
    outside: only for proton.py, the environment of a guest that the job must not stop. It keeps no snapshots, and its caller retires it."""
    from tools.lab.nightly_desktop_guest import before_install, switch_off_version_count
    heads = monitors.count(',') + 1 if monitors else 1
    pinned, number = [], free_display(job, heads)
    if row.get('knownHosts'):
        key = next(' '.join(line.split()[1:3]) for line in Path(row['knownHosts']).read_text().splitlines() if ' ssh-ed25519 ' in line)
        known = out / 'known_hosts'
        known.write_text('[127.0.0.1]:%d %s\n' % (22400 + number, key))
        pinned = ['--known-hosts', str(known)]
    print('its screen is VNC display %d' % number, flush=True)
    job.track(run)      # its own folder: the one above it has other guests' disks too
    if outside is None:
        job.at_end([sys.executable, str(Path(__file__).resolve()), 'retire', str(run), str(out)])
    own = None if row.get('bootstrapKey') else login.new_key(out)
    with (out / 'launch.log').open('wb') as log, login.typed_in(run, row['desktop'], own) if own else contextlib.nullcontext():
        start = [sys.executable, str(ROOT / 'tools/lab/lab.py'), 'launch', '--profile', row['profile'], '--golden', row['golden'],
                 '--run', str(run), '--bootstrap-key', str(own or row['bootstrapKey']), *pinned, '--ssh-port',
                 str(22400 + number), '--vnc-display', str(number), '--memory-mib', str(MEMORY_MIB), *(['--snapshots'] if outside is None else []),
                 '--timeout', '300', *(['--heads', str(heads), '--layout', monitors] if monitors else [])]
        more = dict(timeout=420, stdout=log, stderr=log, cwd=ROOT)
        done = job.run(start, **more) if outside is None else subprocess.run(start, env=outside, start_new_session=True, **more)
    if done.returncode:
        raise CouldntRun('the virtual machine did not start')
    if outside is None:
        job.register(lab.state(run)['pid'])
        # The disk is thrown away afterwards, so nothing has to reach it safely: snapshots take seconds, not minutes.
        with lab.QMP(run / 'qmp.sock') as qmp:
            said = qmp.execute('human-monitor-command', {'command-line': 'qemu-io virtio0 "reopen -c unsafe"'})
        if said.strip():
            raise CouldntRun('the virtual machine refused its disk mode: ' + said.strip().splitlines()[0])
    try:
        before_install(run, out)
    except RuntimeError as error:
        if type(error) is not RuntimeError:     # a LabError's words may name addresses and folders
            raise
        raise CouldntRun(str(error)) from error
    switch_off_version_count(run, out)


def add_programs(g):
    """What the checks call and an image may lack. Without network they stay away, and who needs one of them says so."""
    if g.package_manager == 'apt' and g.desktop.endswith('wayland'):     # to read the clipboard as another program does
        g.ssh('command -v wl-paste >/dev/null || { sudo -n apt-get update; sudo -n apt-get install -y wl-clipboard; }', 300, check=False)
    if g.package_manager == 'apt' and g.desktop.endswith('x11'):     # the same, and to ask the X server for its windows
        g.ssh('command -v xclip && command -v xdotool && command -v xwininfo && command -v xprop && command -v xrandr || '
              '{ sudo -n apt-get update; sudo -n apt-get install -y xclip xdotool x11-utils x11-xserver-utils; }', 300, check=False)


def clean(g):
    """Take off what the image itself carries of put.gd, so that every check starts as a new user does."""
    here = Path(__file__).parent
    g.ssh('mkdir -p "$HOME/map-check"')
    g.put(here / 'in_guest.py')
    g.put(here.parent / 'surface_driver/fixtures/s3_server.py')
    if g.package_manager == 'apt':
        g.ssh('! dpkg-query -W putgd 2>/dev/null || sudo -n apt-get purge -y putgd', 300)
        g.ssh('rm -rf -- "$HOME/.local/share/gnome-shell/extensions/putgd@put.gd"')
    elif g.package_manager == 'dnf':
        g.ssh('! rpm -q putgd || sudo -n dnf remove -y putgd', 300)
    if 'gnome' in g.desktop:    # from its next login, below, the shell says where windows are, for real mouse clicks
        from tools.lab.surface_driver.compositor.stage_gnome_witness import stage
        stage(g.run, here.parent / 'surface_driver/compositor/gnome-witness')
    if 'kde' in g.desktop or g.desktop.endswith('x11'):     # KWin's own list of windows, or the X server's
        g.put(here.parent / 'surface_driver/probe.py')
        lab.guest_session(g.run, NO_DONATION)     # it lay over the words that a check reads (Aurora, 2026-12-24)
    g.ssh('for d in .config/putgd .local/share/putgd .local/state/putgd .cache/putgd; do [ ! -e "$HOME/$d" ] || mv "$HOME/$d" "$HOME/map-check/image-$(basename "$(dirname "$d")")"; done')
    # The image's package lists are old, and every check would fetch put.gd's dependencies again.
    if g.row['package'] in ('deb', 'rpm'):
        package = g.artifact()
        g.put(package)
        g.ssh('sudo -n apt-get update && sudo -n apt-get install -y --download-only "$HOME/map-check/%s"' % package.name
              if g.package_manager == 'apt' else
              'sudo -n dnf --color=never --setopt=minrate=400k --setopt=timeout=8 install -y --downloadonly "$HOME/map-check/%s"' % package.name, 900)
    add_programs(g)
    if g.package_manager == 'nix':
        # Its image takes a typed key only until it starts again.
        from tools.lab.map_suite.nixos import other_system
        other_system(g, 'nix-ld')
        g.reboot()
    g.root('[ -e /etc/putgd/version-count-off ] || install -D -m 644 /dev/null /etc/putgd/version-count-off')
    g.keep('image-leftovers', g.ask('left'))
    if g.package_manager == 'dnf':      # GNOME Software asks about other repositories once, and closes itself after the answer
        g.root('! command -v fedora-third-party >/dev/null || fedora-third-party disable', check=False)
    if 'gnome' in g.desktop:
        g.sign_in_again()
    g.leave_overview()


def execute(plan, chosen, folder, keep=0):
    row = dict(rows().get(plan['desktop']) or {})
    if not row:
        raise CouldntRun('this machine has no image of that desktop')
    row.update(package=plan['package'], asset=ASSETS[plan['desktop']][plan['package']])
    done = []
    run = ROOT / 'work/lab-runs' / ('m' + uuid.uuid4().hex[:7])
    limit = 1200 + sum(c.timeout for c in chosen) + keep * 60
    with guard.job('install-checks', need_disk_gib=DISK_GIB, need_ram_gib=RAM_GIB, timeout=limit, output=folder,
                   max_output_gib=2, guest=True) as job:
        launch(row, run, folder, job)
        g = Guest(run, row, plan['tag'], folder, job)
        g.check_out = folder
        clean(g)
        g.remember('clean')
        print('%s the guest is ready' % utc(), flush=True)
        for number, check in enumerate(chosen, 1):
            result = every_break(g, check) if plan['red'] else attempt(g, check)
            job.check()     # a run the guard ended says nothing about this check
            done.append(result)
            nightly.save(folder / 'results.json', {'results': done})
            print('%s %d/%d %-11s %4ds %s: %s' % (result['at'], number, len(chosen), result['result'], result['seconds'],
                                                  check.name, result['reason']), flush=True)
            if len(done) > 1 and done[-1]['result'] == done[-2]['result'] == COULDNT_RUN and done[-1]['reason'] == done[-2]['reason']:
                print('stopped: two in a row could not run for the same reason', flush=True)
                break
        if keep:
            # For looking around by hand: `lab.py` commands and SSH work on this run until the file is gone.
            hold = folder / 'keep'
            hold.write_text(str(run))
            print('the guest stays up while %s exists, at most %d minutes' % (hold, keep), flush=True)
            end = time.monotonic() + keep * 60
            while hold.exists() and time.monotonic() < end:
                time.sleep(2)
                job.check()
    return done


def breaks_of(check):
    return check.red if isinstance(check.red, tuple) else (check.red,)


def every_break(g, check, only=None):
    """The check once with each of its breaks, or with ONLY one. It failed as it should only if it noticed them all; otherwise the one it missed counts."""
    breaks = [red for red in breaks_of(check) if only is None or red.__name__ == only]
    if not breaks:
        raise CouldntRun('the check has no deliberate failure called %r' % only)
    done = [attempt(g, check, red, '' if number == 1 else '-%d' % number) for number, red in enumerate(breaks, 1)]
    missed = next((r for r in done if r['result'] != FAILED), None)
    reason = missed['reason'] if missed else '; '.join(r['reason'] for r in done)
    if only is not None:
        reason = 'only %s, 1 of %d deliberate failures: %s' % (only, len(breaks_of(check)), reason)
    return dict(missed or done[0], seconds=sum(r['seconds'] for r in done), breaks=[dict(name=red.__name__, **r) for red, r in zip(breaks, done)], reason=reason)


def whereabouts(error):
    """The lines that led to ERROR and its kind, never its words: they can repeat what a program said, and with it a link or its key."""
    return ''.join(traceback.format_tb(error.__traceback__)) + type(error).__name__ + '\n'


def attempt(g, check, red=None, number=''):
    """Run one check from the clean state; always returns a result."""
    g.check_out = g.out / (check.name + ('-red' + number if red else ''))
    g.check_out.mkdir()
    proof.forget(g.check_out)
    g.recipe, g.red, g.broken, started, made_by = check, red, False, time.monotonic(), {}
    g.end = started + check.timeout
    try:
        made_by = source.now()
        if check.needs and (why := check.needs(g.tag)):
            raise CouldntRun(why)
        g.go_back('clean')
        sentence = check.run(g)
        result, reason = PASSED, sentence
        if not any(g.check_out.glob('*.json')):
            result, reason = COULDNT_RUN, 'it left no evidence'
        if red and not g.broken:
            result, reason = COULDNT_RUN, 'the check never reached the point where it is broken'
    except Failed as error:
        result, reason = FAILED, str(error)
        if red and not g.broken:
            result, reason = COULDNT_RUN, 'it failed before it was broken: ' + reason
        elif red and not getattr(error, 'noted', False) and (proof.used(g.check_out) or proof.used(g.out / check.name)):
            # Only the test of a promise notices what was broken. Anything else that goes wrong may end the run before its last break.
            result, reason = COULDNT_RUN, 'it failed at something else than what was broken: ' + reason
    except (CouldntRun, guard.CouldntRun) as error:
        result, reason = COULDNT_RUN, str(error)
    except Exception as error:      # a mistake in one check must not end the others
        result, reason = COULDNT_RUN, 'the runner failed: %s' % type(error).__name__
        (g.check_out / 'error.txt').write_text(whereabouts(error) if check.lent else traceback.format_exc())
    g.end = None
    try:
        g.frame('end')
    except (lab.LabError, OSError, ValueError):
        pass
    return dict(recipe=check.name, interactions=check.interactions, checks=check.checks, code=check.code, source=made_by, result=result, reason=results.sentence(reason), at=utc(),
                seconds=round(time.monotonic() - started), evidence=g.check_out.name)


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
            # QEMU keeps the memory of every snapshot in the first writable disk it has: gigabytes of the guest's own state.
            (run / 'vars.qcow2').unlink(missing_ok=True)
            return done
        except (lab.LabError, OSError, RuntimeError, subprocess.SubprocessError):
            if time.monotonic() > end:
                raise
            time.sleep(10)


def choose(patterns, desktop, package, red=False, lent=False):
    from tools.lab.map_suite import checks
    for module in pkgutil.iter_modules(checks.__path__):
        importlib.import_module(checks.__name__ + '.' + module.name)
    return [c for c in CHECKS.values() if any(fnmatch.fnmatchcase(c.name, p) for p in patterns.split(','))
            and package in c.packages and desktop in (c.desktops or [desktop]) and (c.red or not red) and c.lent == lent]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    actions = parser.add_subparsers(dest='action', required=True)
    running = actions.add_parser('run')
    running.add_argument('tag')
    running.add_argument('--desktop', required=True, choices=sorted(ASSETS))
    running.add_argument('--package', required=True, choices=('deb', 'rpm', 'arch', 'appimage', 'nix'))
    running.add_argument('--checks', default='*')
    running.add_argument('--red', action='store_true')
    running.add_argument('--keep', type=int, default=0, metavar='MINUTES', help='leave the guest up afterwards, to look around by hand')
    running.add_argument('--list', action='store_true')
    ending = actions.add_parser('retire', help=argparse.SUPPRESS)
    ending.add_argument('run', type=Path)
    ending.add_argument('out', type=Path)
    args = parser.parse_args(argv)
    if args.action == 'retire':
        retire(args.run, args.out)
        return 0
    if args.package not in ASSETS[args.desktop]:
        parser.error('put.gd has no such package for this desktop')
    chosen = choose(args.checks, args.desktop, args.package, args.red)
    if args.list or not chosen:
        print('\n'.join(c.name for c in chosen) or 'nothing to run')
        return 0 if chosen else 75
    try:
        _, commit = published(args.tag, ASSETS[args.desktop][args.package])
        folder = BASE / 'runs' / ('%s-%s-%s' % (dt.datetime.now(dt.timezone.utc).strftime('%Y%m%dT%H%M%SZ'), args.desktop,
                                                uuid.uuid4().hex[:4]))
        folder.mkdir(parents=True, mode=0o700)
        plan = dict(tag=args.tag, commit=commit, desktop=args.desktop, package=args.package, mode='guest', red=args.red, started=utc())
        nightly.save(folder / 'run.json', plan)
        print(folder, flush=True)
        done = execute(plan, chosen, folder, args.keep)
    except (CouldntRun, guard.CouldntRun) as error:
        print(json.dumps({'result': COULDNT_RUN, 'reason': str(error)}))
        return 75
    results.write([folder], folder / 'coverage.json')
    if args.red:
        return 0 if all(r['result'] == FAILED for r in done) else 1
    return 0


if __name__ == '__main__':
    # The checks import this file by its package name: register them there, not in a second copy of it.
    from tools.lab.map_suite import guest
    raise SystemExit(guest.main())
