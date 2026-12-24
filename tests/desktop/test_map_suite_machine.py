"""The map suite's guest mode: which guest a recipe gets, and what a lost one costs."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import contextlib
import errno
import hashlib
import io
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import threading
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import lab  # noqa: E402
from tools.lab.map_suite import guest, login, machine, nixos, suite  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED  # noqa: E402


class FakeMachine(machine.Machine):
    """A guest without QEMU: it writes down what was asked of it."""

    def __init__(self, run, dies=(), stuck=()):
        super().__init__(run, None)
        self.dies, self.stuck, self.did, self.alive = set(dies), set(stuck), [], False

    def open(self, wanted):
        self.did.append('new' if self.monitors == 1 else 'new with two monitors')
        self.stack = contextlib.ExitStack()
        self.held = mock.Mock(reason=None, remaining=lambda: 9999)
        self.held.run.side_effect = self.drive_app
        self.profile = 'gnome-wayland'
        self.alive = self.clean = True

    def drive_app(self, name, timeout):
        self.did.append(name)
        if name in self.dies:
            self.alive = False
        if name in self.stuck:
            raise subprocess.TimeoutExpired(name, timeout)

    def go_back(self):
        self.did.append('back')
        self.clean = self.alive


class Guests(unittest.TestCase):
    def execute(self, answers, two=(), **trouble):
        """Run one recipe for each answer through the real loop, in a fake guest."""
        with tempfile.TemporaryDirectory() as base:
            folder = Path(base)
            (folder / 'run.json').write_text(json.dumps(dict(
                tag='v1', asset='x', commit='c', mode='guest', desktop='ubuntu-gnome-wayland', package='deb', parked=False, red=False,
                recipes=[dict(name=n, interactions=['a.b'], checks=[], timeout=60, **({'monitors': 2} if n in two else {})) for n in answers])))
            run, made = suite.Run(folder), []

            def attempt(run, recipe, place, job):
                name = recipe['name']
                try:
                    job.run(name)
                except CouldntRun as error:
                    return suite.finished(recipe, COULDNT_RUN, str(error), seconds=1)
                return suite.finished(recipe, *answers[name], seconds=1)

            def make(run, _package):
                made.append(FakeMachine(run, **trouble))
                return made[0]
            with mock.patch.multiple(suite, attempt=attempt, published=lambda *_: (None, 'c')), \
                    mock.patch.object(machine, 'Machine', make), contextlib.redirect_stdout(io.StringIO()):
                code = suite.execute(run)
            return code, made[0].did, [(r['recipe'], r['result']) for r in run.results]

    def test_one_guest_serves_all_and_goes_back_after_a_recipe_that_did_not_pass(self):
        code, did, _ = self.execute({'a': (PASSED, 'x'), 'b': (FAILED, 'x'), 'c': (PASSED, 'x')})
        self.assertEqual((code, did), (0, ['new', 'a', 'b', 'back', 'c']))

    def test_a_guest_that_dies_costs_only_its_own_recipe(self):
        code, did, results = self.execute({'a': (COULDNT_RUN, 'the session was lost'), 'b': (PASSED, 'x')}, dies={'a'})
        self.assertEqual((code, did), (0, ['new', 'a', 'back', 'new', 'b']))
        self.assertEqual(results, [('a', COULDNT_RUN), ('b', PASSED)])

    def test_a_recipe_that_hangs_is_no_result_about_the_app(self):
        _, did, results = self.execute({'a': (PASSED, 'x'), 'b': (PASSED, 'x')}, stuck={'a'})
        self.assertEqual(results, [('a', COULDNT_RUN), ('b', PASSED)])
        self.assertEqual(did, ['new', 'a', 'back', 'b'])


    def test_a_check_with_two_monitors_gets_such_a_guest_and_always_a_clean_one(self):
        code, did, _ = self.execute({n: (PASSED, 'x') for n in 'abcd'}, two='bc')
        self.assertEqual((code, did), (0, ['new', 'a', 'new with two monitors', 'b', 'back', 'c', 'new', 'd']))


class Chrome(unittest.TestCase):
    def fetch(self, base, digest=None):
        """suite.chrome() with a small package in the place of Google's."""
        def part(name, data):
            return name.encode().ljust(48) + str(len(data)).encode().ljust(10) + b'`\n' + data + b'\n' * (len(data) % 2)
        package = b'!<arch>\n' + part('debian-binary', b'2.0\n') + part('control.tar.xz', b'odd') + part('data.tar.xz', b'its files')
        index = 'Package: google-chrome-beta\nFilename: pool/b.deb\nSHA256: 0\n\nPackage: google-chrome-stable\n' \
            'Description: a browser\n Homepage: none\nFilename: pool/s.deb\nSHA256: %s\n' % (digest or hashlib.sha256(package).hexdigest())
        pages = {suite.CHROME + 'pool/s.deb': package, suite.CHROME + 'dists/stable/main/binary-amd64/Packages': index.encode()}
        with mock.patch.object(suite, 'BASE', Path(base)), \
                mock.patch.object(suite.urllib.request, 'urlopen', lambda url, timeout: io.BytesIO(pages[url])):
            return suite.chrome().read_bytes()

    def test_a_guest_gets_the_files_of_googles_current_package(self):
        with tempfile.TemporaryDirectory() as base:
            self.assertEqual(self.fetch(base), b'its files')

    def test_another_file_than_google_names_is_not_kept(self):
        with tempfile.TemporaryDirectory() as base:
            with self.assertRaisesRegex(CouldntRun, 'not the file'):
                self.fetch(base, digest='0')
            self.assertEqual(list(Path(base).iterdir()), [])

    def test_a_guest_without_it_is_still_a_guest(self):
        with mock.patch.object(suite, 'chrome', side_effect=CouldntRun('no network')), contextlib.redirect_stderr(io.StringIO()) as said:
            FakeMachine(types.SimpleNamespace(plan={})).lend_chrome()
        self.assertIn('no network', said.getvalue())


class NixTools(unittest.TestCase):
    """What a NixOS guest gets instead of packages of its own distribution."""

    def lend(self, missing='', export=0, build=0):
        """The scripts that ran in the guest, and what was exported."""
        asked, sent = [], []

        def ssh(_run, script, timeout=60):
            asked.append(script)
            return missing

        def run(command, **_):
            return subprocess.CompletedProcess(command, build, '/nix/store/x-map-suite-tools\n', '')
        archive = mock.MagicMock(returncode=export)
        archive.__enter__.return_value = archive
        with mock.patch.multiple(nixos.subprocess, run=run, check_output=lambda *a, **k: '/nix/store/a\n/nix/store/b\n',
                                 Popen=lambda command, **_: sent.append(command) or archive), \
                mock.patch.object(nixos.shutil, 'which', lambda _: '/bin/nix'), mock.patch.multiple(nixos.lab, ssh=ssh, ssh_args=lambda _: ['ssh']):
            nixos.lend_tools(Path('/run'))
        return asked, sent

    def test_only_what_the_guest_lacks_is_sent(self):
        asked, sent = self.lend('/nix/store/b\n')
        self.assertEqual(sent, [['nix-store', '--export', '/nix/store/b']])
        self.assertIn('/nix/store/a\n/nix/store/b\n', asked[0])
        self.assertIn('/nix/var/nix/profiles/default --set /nix/store/x-map-suite-tools', asked[-1])
        self.assertEqual(self.lend()[1], [])

    def test_programs_that_were_not_built_or_not_read_are_not_installed(self):
        for trouble in dict(build=1), dict(missing='/nix/store/b\n', export=1):
            with self.assertRaises(CouldntRun):
                self.lend(**trouble)

    def test_a_guest_without_them_is_still_a_guest(self):
        for error in CouldntRun('no Nix here'), subprocess.TimeoutExpired('nix', 900), lab.LabError('no answer'):
            with mock.patch.object(nixos, 'lend_tools', side_effect=error), contextlib.redirect_stderr(io.StringIO()) as said:
                FakeMachine(types.SimpleNamespace(plan={})).lend_nixos_tools()
            self.assertIn("the lab's programs are not in this virtual machine", said.getvalue())


class Aurora(unittest.TestCase):
    """Its system is read-only: every tool comes in one layer, and that takes more of the builder's disk."""

    def prepare(self, desktop, versions=('kwin 6.5', 'kwin 6.5'), ends=KeyboardInterrupt):
        """The scripts for the guest up to the nightly's own preparation, which is left out here. VERSIONS: its desktop's, before and after."""
        ran, made = [], machine.Machine(types.SimpleNamespace(plan=dict(desktop=desktop, package='appimage')), 'p.AppImage')
        made.held, made.run_folder = mock.Mock(), Path('r')
        made.held.run.return_value.returncode = 0
        with tempfile.TemporaryDirectory() as out, mock.patch.object(lab, 'guest_session', lambda run, script, **_: ran.append(script) or ''), \
                mock.patch.object(lab, 'ssh', side_effect=list(versions)), \
                mock.patch.object(machine.fresh_guest, 'look', return_value=dict(missing={})), \
                mock.patch.object(machine.nightly_desktop_guest, 'prepare', side_effect=KeyboardInterrupt), self.assertRaises(ends):
            made.prepare({}, Path(out))
        return ran

    def test_the_text_checks_tools_are_in_the_same_layer_as_the_labs_own(self):
        layer, = self.prepare('aurora-kde-wayland')
        wanted = next(line for line in layer.splitlines() if line.startswith('for package in '))
        for name in ('python3-pyqt6', 'gnome-keyring', *machine.LAYERED.split()):
            self.assertIn(name, wanted.partition(';')[0].split())
        self.assertIn('donationmessage', layer)
        self.assertEqual(self.prepare('kubuntu-kde-wayland'), [])

    def test_gnome_does_not_warn_of_a_disk_that_is_nearly_full(self):
        for desktop in ('ubuntu-gnome-wayland', 'mint-cinnamon-x11'):
            self.assertEqual(self.prepare(desktop, versions=['']), [machine.LOW_DISK_OFF] if 'gnome' in desktop else [], desktop)

    def test_a_layer_that_changes_the_desktop_makes_no_guest(self):
        self.prepare('aurora-kde-wayland', ('kwin 6.5', 'kwin 6.6'), CouldntRun)

    def test_it_asks_for_the_disk_that_it_needs(self):
        asked = []
        for desktop in ('aurora-kde-wayland', 'kubuntu-kde-wayland'):
            owner = types.SimpleNamespace(plan=dict(desktop=desktop, host='x'), folder=Path(self.enterContext(tempfile.TemporaryDirectory())), left=lambda: [])
            with mock.patch.object(guest, 'rows', lambda: {desktop: {'golden': 'g'}}), mock.patch.object(suite, 'enter_job', side_effect=lambda *_, **needs: asked.append(needs) or 1 / 0), \
                    mock.patch.object(machine.guard, 'free_until', lambda host, now: now + machine.dt.timedelta(hours=9)), self.assertRaises(ZeroDivisionError):
                machine.Machine(owner, None).open(0)
        self.assertEqual([needs['need_disk_gib'] for needs in asked], [machine.AURORA_GIB, machine.NEEDS['need_disk_gib']])


class Image(unittest.TestCase):
    def test_fedora_s_guests_get_the_labs_tools_beside_an_appimage_and_keep_their_desktop(self):
        for desktop, profile, kept in (('fedora-budgie-wayland', 'fedora45-budgie', 'labwc*'), ('fedora-gnome-wayland', 'fedora-gnome-wayland-appimage', 'mutter*')):
            asked, made = [], machine.Machine(types.SimpleNamespace(plan=dict(desktop=desktop, package='appimage')), 'p.AppImage')
            made.held, made.run_folder = mock.Mock(), Path('r')
            made.held.run.return_value.returncode = 0
            with self.subTest(desktop), tempfile.TemporaryDirectory() as out, mock.patch.object(machine.fresh_guest, 'look', return_value=None), \
                    mock.patch.object(lab, 'ssh', lambda run, command, **_: asked.append(shlex.split(command))), mock.patch.object(lab, 'guest_session'), \
                    mock.patch.object(machine.nightly_desktop_guest, 'prepare', side_effect=KeyboardInterrupt) as prepare, self.assertRaises(KeyboardInterrupt):
                made.prepare(dict(profile=profile), Path(out))
            (command,), row = asked, prepare.call_args.args[1]
            self.assertEqual((command[:4], row['probePackageManager']), (['sudo', '-n', 'dnf', '--color=never'], 'rpm'))
            self.assertIn(kept, command[4].removeprefix('--exclude=').split(','))
            self.assertIn('python3-pyqt6', command)
            self.assertEqual('kf6-kconfig >= 6.33' in command, 'budgie' in desktop)

    def test_the_guests_with_apt_get_the_labs_tools_beside_an_appimage(self):
        for desktop in 'ubuntu-gnome-wayland', 'kubuntu-kde-wayland', 'debian-kde-wayland', 'mint-cinnamon-x11':
            asked, made = [], machine.Machine(types.SimpleNamespace(plan=dict(desktop=desktop, package='appimage')), 'p.AppImage')
            made.held, made.run_folder = mock.Mock(), Path('r')
            made.held.run.return_value.returncode = 0
            with self.subTest(desktop), tempfile.TemporaryDirectory() as out, mock.patch.object(machine.fresh_guest, 'look', return_value=None), \
                    mock.patch.object(lab, 'ssh', lambda run, command, **_: asked.append(command)), mock.patch.object(lab, 'guest_session'), \
                    mock.patch.object(machine.nightly_desktop_guest, 'prepare', side_effect=KeyboardInterrupt) as prepare, self.assertRaises(KeyboardInterrupt):
                made.prepare({}, Path(out))
            self.assertEqual((asked, prepare.call_args.args[1]['probePackageManager']), (['sudo -n apt-get -q update'], 'deb'))

    def test_a_check_beside_an_appimage_that_lacks_a_library_could_not_run_and_says_which(self):
        place = machine.Machine(mock.Mock(plan=dict(package='appimage', desktop='ubuntu-gnome-wayland')), 'x.AppImage')
        with mock.patch.object(machine.fresh_guest, 'look', return_value=dict(missing={'libOpenGL.so.0': ['usr/bin/putgd']})), \
                self.assertRaisesRegex(CouldntRun, r'libOpenGL\.so\.0 \(needed by usr/bin/putgd\)'):
            place.prepare({}, Path('unused'))


class TwoMonitors(unittest.TestCase):
    def test_the_plan_names_the_checks_that_need_two_monitors(self):
        asked = argparse.Namespace(tag='v1', desktop='ubuntu-gnome-wayland', package='deb', missing_since=None, red=False, parked=False, guest=True,
                                   recipes='monitors.menus,monitors.live_selector,history.search')
        with mock.patch.multiple(suite, published=lambda *_: (Path(__file__), 'c'), catalog=lambda *_: 'x'), mock.patch.object(suite.guard, 'machine', lambda: 'nixos66'):
            plan = suite.plan_run(asked)
        self.assertEqual({r['name']: r.get('monitors', 1) for r in plan['recipes']},
                         {'monitors.menus': 2, 'monitors.live_selector': 2, 'history.search': 1})

    def test_the_machine_starts_with_two_monitors_on_two_free_ports(self):
        said, job = [], mock.Mock()
        job.run.side_effect = lambda command, **_: said.append(command) or mock.Mock(returncode=1)
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(guest, 'free_display', lambda _job, heads: said.append(heads) or 72), contextlib.redirect_stdout(io.StringIO()):
            for monitors in (machine.TWO_SCREENS, None):
                with self.assertRaises(CouldntRun):
                    guest.launch(dict(profile='p', golden='g', bootstrapKey='k', desktop='d'), Path(folder), Path(folder), job, monitors)
        self.assertEqual((said[0], said[1][-4:]), (2, ['--heads', '2', '--layout', machine.TWO_SCREENS]))
        self.assertEqual((said[2], '--heads' in said[3]), (1, False))

    def test_a_port_of_the_second_monitor_that_is_in_use_is_seen(self):
        class Socket(contextlib.nullcontext):
            def bind(self, address):
                if address[1] == 5900 + 72:
                    raise OSError(reason, 'made up')

            def __enter__(self):
                return self
        reason = errno.EADDRINUSE
        with self.locks(), mock.patch.object(guest.socket, 'socket', Socket), mock.patch.object(guest, 'DISPLAYS', [71, 72, 73]):
            for monitors, number in (1, 71), (2, 73):
                with self.runner() as job:      # each has gone when the next one asks: only the port is in the way
                    self.assertEqual(guest.free_display(job, monitors), number)
            reason = errno.EACCES
            with self.runner() as job, self.assertRaisesRegex(CouldntRun, 'cannot be told: PermissionError'):
                guest.free_display(job, 2)

    @contextlib.contextmanager
    def locks(self):
        """The folder of the locks. It isn't there yet."""
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(guest.guard, 'STATE', Path(folder) / 'state'):
            yield guest.guard.STATE

    @contextlib.contextmanager
    def runner(self):
        """A job as free_display() knows it. What it holds is let go at the end."""
        with contextlib.ExitStack() as held:
            yield types.SimpleNamespace(hold=held.push)

    def test_a_display_that_a_runner_holds_is_not_given_away(self):
        for first, number, then, other in (2, 71, 1, 73), (1, 72, 2, 73):       # both monitors of the first count, and both of the second
            with self.subTest(first=first), self.locks(), mock.patch.object(guest.socket, 'socket', lambda: mock.MagicMock()), \
                    mock.patch.object(guest, 'DISPLAYS', [number]), self.runner() as job, self.runner() as next_job:
                self.assertEqual(guest.free_display(job, first), number)
                with mock.patch.object(guest, 'DISPLAYS', [71, 72, 73]):
                    self.assertEqual(guest.free_display(next_job, then), other)
                with self.assertRaisesRegex(CouldntRun, 'is taken'):
                    guest.free_display(next_job)

    def test_a_lock_that_cannot_be_opened_is_not_a_display_in_use(self):
        with self.locks() as folder, mock.patch.object(guest.socket, 'socket', lambda: mock.MagicMock()), self.runner() as job:
            (folder / ('display-%d.lock' % guest.DISPLAYS[0])).mkdir(parents=True)
            with self.assertRaisesRegex(CouldntRun, 'cannot be told: IsADirectoryError'):
                guest.free_display(job)

    def test_runners_that_ask_at_the_same_moment_get_different_displays(self):
        # No port is in use yet: QEMU opens them only after the overlay is ready (#3488).
        with self.locks() as folder, mock.patch.object(guest.socket, 'socket', lambda: mock.MagicMock()), mock.patch.object(guest, 'DISPLAYS', range(71, 79)):
            folder.mkdir()
            (folder / 'display-71.lock').touch()      # of a runner that has ended
            together = threading.Barrier(4)

            with self.runner() as job:
                def asks(monitors):
                    together.wait(10)
                    return set(range(first := guest.free_display(job, monitors), first + monitors))
                with ThreadPoolExecutor(4) as pool:
                    taken = list(pool.map(asks, (1, 2, 1, 1)))
                self.assertEqual(len(set().union(*taken)), 5, taken)      # one has two monitors
            with self.runner() as job:
                self.assertEqual(guest.free_display(job, 2), 71)

    def test_the_display_of_a_runner_that_was_killed_is_free_again(self):
        holds = """
import sys, time
from pathlib import Path
from types import SimpleNamespace
from unittest import mock
sys.path.insert(0, sys.argv[1])
from tools.lab.map_suite import guest
guest.guard.STATE, guest.DISPLAYS, held = Path(sys.argv[2]), [71, 72], []
with mock.patch.object(guest.socket, 'socket', lambda: mock.MagicMock()):
    print(guest.free_display(SimpleNamespace(hold=held.append)), flush=True)
time.sleep(60)
"""
        with self.locks() as folder, mock.patch.object(guest.socket, 'socket', lambda: mock.MagicMock()), mock.patch.object(guest, 'DISPLAYS', [71, 72]):
            other = subprocess.Popen([sys.executable, '-B', '-c', holds, str(ROOT), str(folder)], stdout=subprocess.PIPE, text=True)
            try:
                self.assertEqual(other.stdout.readline(), '71\n')
                with self.runner() as job:
                    self.assertEqual(guest.free_display(job), 72)
            finally:
                other.kill()
                other.communicate()
            with self.runner() as job:
                self.assertEqual(guest.free_display(job), 71)

    def test_every_desktop_starts_for_the_appimage_with_a_profile_that_installs_it(self):
        import datetime as dt
        later, started = dt.datetime.now(dt.timezone.utc) + dt.timedelta(hours=9), []
        for desktop, profile, wanted in (('kubuntu-kde-wayland', 'kde-wayland', 'kde-wayland-appimage'), ('debian-kde-wayland', 'kde-wayland', 'kde-wayland-appimage'),
                                         ('ubuntu-gnome-wayland', 'gnome-wayland', 'gnome-wayland-appimage'), ('mint-cinnamon-x11', 'cinnamon-x11', 'cinnamon-x11-appimage'),
                                         ('fedora-gnome-wayland', 'fedora-gnome-wayland', 'fedora-gnome-wayland-appimage')):
            for package, expected in (('appimage', wanted), ('deb', profile)):
                folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
                owner = types.SimpleNamespace(plan=dict(desktop=desktop, package=package, host='h', recipes=[]), left=lambda: [], folder=folder)
                with self.subTest(desktop, package=package), mock.patch.object(machine.guard, 'free_until', lambda *_: later), \
                        mock.patch.object(machine.guest, 'rows', lambda: {desktop: dict(profile=profile)}), mock.patch.object(suite, 'enter_job'), \
                        mock.patch.object(machine.guest, 'launch', side_effect=lambda row, *_: started.append(row['profile']) or 1 / 0), self.assertRaises(ZeroDivisionError):
                    machine.Machine(owner, None).open(0)
                self.assertEqual(started.pop(), expected)
        self.assertEqual(lab.install_format(lab.load_profile('kde-wayland-appimage')), 'appimage')
        plain, image = lab.load_profile('kde-wayland'), lab.load_profile('kde-wayland-appimage')
        self.assertEqual(image, dict(plain, name='kde-wayland-appimage', install='appimage'), 'otherwise the same guest')

    def test_each_gnome_check_and_its_failure_have_the_extension_they_need(self):
        known = {r.name for r in suite.choose('monitors', 'ubuntu-gnome-wayland', None, 'deb')}
        self.assertLessEqual(set(machine.EXTENSION), known)
        for name, passing, broken in (('before_login', [25], []), ('after_login', [25, machine.REBOOT], [25]), ('gnome_outdated', [19], []), ('menus', [], [])):
            did = []
            made = machine.Machine(types.SimpleNamespace(plan=dict(desktop='ubuntu-gnome-wayland', red=False)), None)
            made.profile, made.run_folder, made.profiles, made.load_step = 'p', Path('r'), 'x', did.append
            for more, wanted in (({}, passing), ({'red': True}, broken), ({'red': True, 'older': True}, passing)):
                did.clear()
                made.recipe = dict(name='monitors.' + name, timeout=300, **more)
                with made.session(None):
                    self.assertEqual(did, wanted, (name, more))
                self.assertEqual(made.seconds(made.recipe), 300 + suite.SETUP_SECONDS + machine.STEP_SECONDS * len(wanted))

    def test_the_hotkey_over_another_programs_menu_is_left_out_on_x11_where_it_can_only_stop(self):
        for desktop, chosen in (('omarchy-hyprland-wayland', True), ('fedora-gnome-wayland', True), ('mint-cinnamon-x11', False),
                                ('kubuntu-kde-x11', False), ('ubuntu-gnome-x11', False)):
            with self.subTest(desktop):
                self.assertEqual([r.name for r in suite.choose('shortcut.over-open-menu', desktop)], ['tray.other_client_menu'] * chosen)

    def test_hyprland_is_told_about_the_screen_before_each_permission_check_and_the_next_check_gets_a_clean_guest(self):
        known = {r.name for r in suite.choose('hyprland', 'omarchy-hyprland-wayland', None, 'arch')}
        self.assertLessEqual(set(machine.PERMISSION), known)
        for name, passing, broken in (('permission', ['deny'], ['allow']), ('permission_allowed', ['allow'], ['deny']), ('hotkeys', [], [])):
            for red, wanted in ((False, passing), (True, broken)):
                made = machine.Machine(types.SimpleNamespace(plan=dict(desktop='omarchy-hyprland-wayland', red=red)), None)
                made.profile, made.run_folder, made.profiles, made.guest, made.hang_up, made.screens = 'p', Path('r'), 'x', mock.Mock(), mock.Mock(), lambda: True
                made.recipe = dict(name='hyprland.' + name, timeout=180)
                with mock.patch.object(machine.hyprland_permission, 'load') as load, made.session(None):
                    self.assertEqual([call.args for call in load.call_args_list], [(Path('r'), step) for step in wanted], (name, red))
                made.passed()
                self.assertEqual(made.clean, not wanted, (name, red))

    def test_nixos_keeps_its_own_hyprland_configuration(self):
        for name in machine.PERMISSION:
            made = machine.Machine(types.SimpleNamespace(plan=dict(desktop='nixos-hyprland-wayland', red=False)), None)
            self.assertEqual(made.steps(dict(name=name)), [])
            self.assertIn('NixOS', suite.parked(name, 'nixos-hyprland-wayland', 'guest'))
            self.assertIsNone(suite.parked(name, 'omarchy-hyprland-wayland', 'guest'))

    def test_a_state_that_did_not_load_is_loaded_again_and_the_machine_goes_on(self):
        """QEMU leaves the machine standing still after a load that failed, also when the next load works."""
        did = []

        def monitor(_run, command):
            did.append(command)
            if len(did) == 1:
                raise CouldntRun('Missing section footer')
        made = machine.Machine(types.SimpleNamespace(plan=dict(desktop='mint-cinnamon-x11', red=False)), None)
        made.guest, made.hang_up, made.answers = mock.Mock(), mock.Mock(), lambda: did[-1] == 'cont'
        with mock.patch.object(machine, 'monitor', monitor), contextlib.redirect_stderr(io.StringIO()):
            made.go_back()
        self.assertEqual((made.clean, did), (True, ['loadvm ready', 'loadvm ready', 'cont']))

    def test_an_extension_that_does_not_load_is_no_result_about_the_app(self):
        made = machine.Machine(types.SimpleNamespace(plan=dict(desktop='ubuntu-gnome-wayland', red=False)), None)
        made.recipe = dict(name='monitors.before_login', timeout=300)
        made.load_step = mock.Mock(side_effect=lab.LabError('no'))
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(CouldntRun), made.session(None):
            pass


class StillScreen(unittest.TestCase):
    """A guest that answers, but whose screen shows the same old picture after it went back (2026-12-22)."""

    def machine(self, monitors=1, pictures=None, alive=True, bad=machine.STATES):
        """PICTURES: how many different ones each monitor still shows after a BAD state is loaded; else there is a new one at every look."""
        made, self.did, shown = machine.Machine(types.SimpleNamespace(plan=dict(desktop='kubuntu-kde-wayland', red=False)), None), [], []
        made.monitors, made.guest, made.hang_up, made.screens = monitors, mock.Mock(), mock.Mock(), lambda: True

        def screenshot(_run, _name, head):
            shown.append(head)
            most = (pictures or {}).get(head)
            loaded = [d for d in self.did if d.startswith('loadvm')][-1:]
            return {'sha256': '%d %d' % (head, min(len(shown), most) if most and loaded and loaded[0].split()[1] in bad else len(shown))}
        clock = iter(range(10 ** 6))
        for patch in (mock.patch.multiple(machine.lab, verify_owned_guest=mock.Mock(), guest_session=lambda *_, **__: '4711\n', screenshot=screenshot,
                                          ssh=lambda *_, **__: 'ran\n' if alive else ''),
                      mock.patch.object(machine, 'monitor', lambda _run, command: self.did.append(command)),
                      mock.patch.object(machine.time, 'monotonic', lambda: next(clock)), mock.patch.object(machine.time, 'sleep')):
            patch.start()
            self.addCleanup(patch.stop)
        self.said = io.StringIO()
        for redirect in (contextlib.redirect_stderr(self.said), contextlib.redirect_stdout(self.said)):
            redirect.__enter__()
            self.addCleanup(redirect.__exit__, None, None, None)
        return made

    def test_a_guest_that_answers_but_stands_still_is_not_clean(self):
        made = self.machine(pictures={0: 1})
        made.go_back()
        self.assertEqual((made.clean, self.did.count('loadvm ready')), (False, 2))
        self.assertIn('its screen stands still', self.said.getvalue())

    def test_a_screen_that_moves_is_enough(self):
        made = self.machine()
        made.go_back()
        self.assertEqual((made.clean, self.did), (True, ['loadvm ready', 'cont']))

    def test_the_few_pictures_that_were_on_their_way_prove_nothing(self):
        made = self.machine(pictures={0: machine.LIVE_PICTURES - 1})
        made.go_back()
        self.assertFalse(made.clean)

    def test_each_of_two_monitors_must_move(self):
        made = self.machine(monitors=2, pictures={1: 1})
        made.go_back()
        self.assertFalse(made.clean)

    def test_a_window_that_did_not_run_is_told_from_a_screen_that_stands_still(self):
        made = self.machine(pictures={0: 1}, alive=False)
        made.go_back()
        self.assertFalse(made.clean)
        self.assertIn('did not run', self.said.getvalue())

    def test_a_state_is_tried_before_the_first_check_and_a_bad_one_is_not_used(self):
        for bad, used, loads in (((), 'ready', 1), (('ready',), 'spare', 2)):
            made = self.machine(pictures={0: 1}, bad=bad)
            made.save()
            other, = set(machine.STATES) - {used}
            self.assertEqual((made.state, self.did[:2], self.did[-1]), (used, ['savevm ready', 'savevm spare'], 'delvm ' + other))
            self.assertEqual(self.did.count('cont'), loads)
            self.did.clear()
            made.go_back()
            self.assertEqual((made.clean, self.did), (True, ['loadvm ' + used, 'cont']))
        with self.assertRaises(machine.StandsStill):
            self.machine(pictures={0: 1}).save()

    def test_a_state_that_qemu_refuses_is_asked_for_once_more_while_the_guest_is_set_up(self):
        """Kubuntu with two monitors, 2026-12-22: the first `loadvm` said "Missing section footer", and the run ended there."""
        for refused, used in ((1, 'ready'), (2, 'spare'), (4, None)):
            made, left = self.machine(monitors=2), [refused]

            def monitor(_run, command, left=left):
                self.did.append(command)
                if command.startswith('loadvm') and left[0]:
                    left[0] -= 1
                    raise CouldntRun('Missing section footer')
            with mock.patch.object(machine, 'monitor', monitor), self.assertRaises(machine.StandsStill) if not used else contextlib.nullcontext():
                made.save()
            if used:
                self.assertEqual((made.state, self.did[-2]), (used, 'cont'))
            self.assertEqual(sum(d.startswith('loadvm') for d in self.did), min(refused + 1, 4))
            self.assertEqual(self.said.getvalue().count('Missing section footer'), refused)

    def test_a_state_that_stands_still_gets_a_new_guest_and_the_third_ends_it(self):
        for bad, starts in ((1, 2), (2, 3), (3, 3)):
            made, tries = self.machine(), []

            def start(_seconds, tries=tries, bad=bad):
                tries.append(1)
                if len(tries) <= bad:
                    raise machine.StandsStill('it stands still')
            made.open = start
            with self.assertRaises(CouldntRun) if bad == 3 else contextlib.nullcontext(), made.job(dict(name='history.search', timeout=60)):
                pass
            self.assertEqual(len(tries), starts)


class Packages(unittest.TestCase):
    def test_a_desktop_runs_its_own_kind_of_package(self):
        self.assertEqual(machine.asset('ubuntu-gnome-wayland'), ('deb', 'ubuntu26.04-x86_64.deb'))
        self.assertEqual(machine.asset('fedora-budgie-wayland', 'appimage'), ('appimage', 'x86_64.AppImage'))
        for wrong in (('ubuntu-gnome-wayland', 'rpm'), ('neon-kde-wayland', None)):
            with self.assertRaises(CouldntRun):
                machine.asset(*wrong)


class Key(unittest.TestCase):
    def test_the_whole_command_can_be_typed(self):
        """Every letter of a public key and the shell around it has a key on the guest's keyboard."""
        typed = []
        qmp = types.SimpleNamespace(execute=lambda _name, arguments: typed.append(arguments['events'][-1]['data']['key']['data']))
        command = "printf '\\n%s\\n' >> ~/.ssh/authorized_keys; sync" % 'ssh-ed25519 AZaz09+/=' 
        with mock.patch.object(lab, 'QMP') as made, mock.patch.object(login.time, 'sleep'):
            made.return_value.__enter__.return_value = qmp
            for desktop in ('ubuntu-gnome-wayland', 'fedora-gnome-wayland'):
                login.write(Path('x'), desktop, command)
        known = set('abcdefghijklmnopqrstuvwxyz0123456789') | set(login.PLAIN.values()) | set(login.SHIFTED.values())
        self.assertLessEqual(set(typed), known | {'ctrl', 'alt', 't', 'f2', 'shift'})


class WindowRules(unittest.TestCase):
    def test_budgies_guest_has_one_place_for_each_window(self):
        from tools.lab.nightly_desktop_guest import merge_labwc_rules
        from tools.lab.surface_driver.profiles import load_profile
        rules = load_profile('fedora-budgie-wayland')['compositor']['window_rules'] + machine.LABWC_RULES
        names = [(rule['app_id'], rule['title']) for rule in rules]
        self.assertEqual(len(names), len(set(names)))       # a window with two rules is refused
        self.assertIn(('putgd-ui', 'Custom color — put.gd'), names)
        self.assertEqual(merge_labwc_rules('<labwc_config/>', rules).count('<windowRule '), len(rules))
        # put.gd's three viewers belong to another window too; two of them have the name of a file in their title.
        self.assertLessEqual({('putgd-ui', name + ' — put.gd') for name in ('Deletion technical details', 'Preview: *', 'QR code: *')}, set(names))
        for title in ('*', 'Preview* — put.gd', 'Preview: * — *', 'Save [it] — put.gd', 'Real?y — put.gd'):
            with self.assertRaises(ValueError):
                merge_labwc_rules('<labwc_config/>', [dict(app_id='putgd-ui', title=title, position=[1, 1])])

    def test_the_help_lies_above_the_panel_with_its_close_button(self):
        """Measured in the runs of 2026-12-23: the help is 991 px high on seven desktops, and Budgie's panel starts at 1045 of 1080."""
        help_window, = [rule for rule in machine.LABWC_RULES if rule['title'] == 'Help — put.gd']
        self.assertGreaterEqual(help_window['position'][1], 0)
        self.assertLessEqual(help_window['position'][1] + 991, 1045)

    def test_every_question_in_put_gd_has_a_place(self):
        import re
        import tomllib
        from tools.lab.surface_driver.profiles import load_profile
        root, words = Path(__file__).parents[2], {}
        def read(name, entry):
            if texts := {entry[kind] for kind in ('text', 'one', 'other') if isinstance(entry.get(kind), str)}:
                words.setdefault(name, set()).update(texts)
            for inner, value in entry.items():
                if isinstance(value, dict):
                    read(inner, value)
        for catalog in (root / 'src/strings/en').glob('*.toml'):
            read('', tomllib.loads(catalog.read_text()))
        asked = {}
        for source in (root / 'src').rglob('*.cpp'):
            # the call and the first catalog text in it, which is the title; the colour picker has only its title
            for name in re.findall(r'(?:Ui::(?:confirm|askText|chooseColor)|!ask)\((?:(?!Ui::confirm)[^;{}]){0,200}?(?:strings(?:::\w+)*|labels|names)::(\w+)\(',
                                   source.read_text()):
                asked[name] = words[name]
        self.assertGreater(len(asked), 20)
        placed = {rule['title'] for rule in load_profile('fedora-budgie-wayland')['compositor']['window_rules'] + machine.LABWC_RULES}
        self.assertEqual({}, {name: titles for name, titles in asked.items() if not {title + ' — put.gd' for title in titles} <= placed})


if __name__ == '__main__':
    unittest.main()
