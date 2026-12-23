"""The map suite's guest mode: which guest a recipe gets, and what a lost one costs."""
import argparse
import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import lab  # noqa: E402
from tools.lab.map_suite import guest, login, machine, suite  # noqa: E402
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


class Image(unittest.TestCase):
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
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(guest, 'free_display', lambda heads: said.append(heads) or 72), contextlib.redirect_stdout(io.StringIO()):
            for monitors in (machine.TWO_SCREENS, None):
                with self.assertRaises(CouldntRun):
                    guest.launch(dict(profile='p', golden='g', bootstrapKey='k', desktop='d'), Path(folder), Path(folder), job, monitors)
        self.assertEqual((said[0], said[1][-4:]), (2, ['--heads', '2', '--layout', machine.TWO_SCREENS]))
        self.assertEqual((said[2], '--heads' in said[3]), (1, False))

    def test_a_port_of_the_second_monitor_that_is_in_use_is_seen(self):
        class Socket(contextlib.nullcontext):
            def bind(self, address):
                if address[1] == 5900 + 72:
                    raise OSError('in use')

            def __enter__(self):
                return self
        with mock.patch.object(guest.socket, 'socket', Socket), mock.patch.object(guest, 'DISPLAYS', [71, 72, 73]):
            self.assertEqual((guest.free_display(), guest.free_display(2)), (71, 73))

    def test_each_gnome_check_and_its_failure_have_the_extension_they_need(self):
        known = {r.name for r in suite.choose('monitors', 'ubuntu-gnome-wayland', None, 'deb')}
        self.assertLessEqual(set(machine.EXTENSION), known)
        for name, passing, broken in (('before_login', [25], []), ('after_login', [25, machine.REBOOT], [25]), ('gnome_outdated', [19], []), ('menus', [], [])):
            did = []
            made = machine.Machine(types.SimpleNamespace(plan=dict(desktop='ubuntu-gnome-wayland', red=False)), None)
            made.profile, made.run_folder, made.profiles, made.load_extension = 'p', Path('r'), 'x', did.append
            for more, wanted in (({}, passing), ({'red': True}, broken), ({'red': True, 'older': True}, passing)):
                did.clear()
                made.recipe = dict(name='monitors.' + name, timeout=300, **more)
                with made.session(None):
                    self.assertEqual(did, wanted, (name, more))
                self.assertEqual(made.seconds(made.recipe), 300 + suite.SETUP_SECONDS + machine.EXTENSION_SECONDS * len(wanted))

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
        made.load_extension = mock.Mock(side_effect=lab.LabError('no'))
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(CouldntRun), made.session(None):
            pass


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


if __name__ == '__main__':
    unittest.main()
