"""The map suite's guest mode: which guest a recipe gets, and what a lost one costs."""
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
from tools.lab.map_suite import login, machine, suite  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED  # noqa: E402


class FakeMachine(machine.Machine):
    """A guest without QEMU: it writes down what was asked of it."""

    def __init__(self, run, dies=(), stuck=()):
        super().__init__(run, None)
        self.dies, self.stuck, self.did, self.alive = set(dies), set(stuck), [], False

    def open(self, wanted):
        self.did.append('new')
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
    def execute(self, answers, **trouble):
        """Run one recipe for each answer through the real loop, in a fake guest."""
        with tempfile.TemporaryDirectory() as base:
            folder = Path(base)
            (folder / 'run.json').write_text(json.dumps(dict(
                tag='v1', asset='x', commit='c', mode='guest', desktop='ubuntu-gnome-wayland', package='deb', parked=False, red=False,
                recipes=[dict(name=n, interactions=['a.b'], checks=[], timeout=60) for n in answers])))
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


class Images(unittest.TestCase):
    def test_only_an_image_that_is_there_is_used(self):
        with tempfile.TemporaryDirectory() as base:
            listed, golden = Path(base) / 'guests.json', Path(base) / 'image.qcow2'
            listed.write_text(json.dumps([{'desktop': 'fedora-budgie-wayland', 'golden': str(golden)}]))
            with mock.patch.object(machine, 'IMAGES', listed):
                with self.assertRaises(CouldntRun):
                    machine.image('fedora-budgie-wayland')
                golden.touch()
                self.assertEqual(machine.image('fedora-budgie-wayland')['golden'], str(golden))
                with self.assertRaises(CouldntRun):
                    machine.image('ubuntu-gnome-wayland')

    def test_a_desktop_runs_its_own_kind_of_package(self):
        self.assertEqual(machine.asset('ubuntu-gnome-wayland'), ('deb', 'ubuntu26.04-x86_64.deb'))
        self.assertEqual(machine.asset('fedora-budgie-wayland', 'appimage'), ('appimage', 'x86_64.AppImage'))
        for wrong in (('ubuntu-gnome-wayland', 'rpm'), ('mint-cinnamon-x11', None)):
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
