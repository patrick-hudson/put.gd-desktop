"""The two update buttons' checks: which process is the updater, how it is ended, and where the check refuses to start."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import suite
from tools.lab.surface_driver import probe
from tools.lab.surface_driver import updater_processes as processes
from tools.lab.surface_driver.api import REGISTRY, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.recipes import update_buttons as buttons


class RealDesktop(unittest.TestCase):
    def test_it_refuses_before_anything_is_started(self):
        recipe = next(r for r in REGISTRY if r.function is buttons.open_updater)
        self.assertEqual(recipe.needs, ())      # the driver sets these up before the check itself can say no
        ctx = mock.Mock(spec=['placement', 'blocked', 'red', 'recipe'], placement='native', red=False)
        ctx.blocked.side_effect = lambda reason: (_ for _ in ()).throw(RecipeBlocked(reason))
        with self.assertRaisesRegex(RecipeBlocked, 'disposable virtual machine'):
            buttons.open_updater(ctx)
        self.assertEqual([call[0] for call in ctx.method_calls], ['blocked'])

    def test_a_run_on_a_real_desktop_does_not_start_it(self):
        self.assertTrue(suite.parked('update_buttons.open_updater', 'mint-cinnamon-x11', 'physical'))
        self.assertIsNone(suite.parked('update_buttons.open_updater', 'mint-cinnamon-x11', 'guest'))


class Windows(unittest.TestCase):
    ROWS = [dict(pid=7, name='Software', visible=False, showing=False, owned=True), dict(pid=7, name='Updates', visible=True, showing=True, owned=True),
            dict(pid=8, name='Terminal', visible=True, showing=True, owned=False), dict(pid=9, name='Discover', visible=True, showing=True, owned=False)]

    def seen(self, session, pids):
        """What the check finds when the desktop is asked as it really is: exactly by 'owned' on Wayland, and on X11 False means any."""
        asked = []

        def windows(query):
            query = {'owned': True, **query}
            asked.append(query)
            if session == 'x11':
                return [r for r in self.ROWS if r['visible'] and (r['owned'] or not query['owned'])]
            return [r for r in self.ROWS if probe.matches(r, query)]
        ctx = SimpleNamespace(profile={'session': session}, shell=lambda script, **_: {'returncode': 0, 'stdout': json.dumps(pids)}, windows=windows)
        return buttons._windows(ctx, 'gnome-software'), asked

    def test_a_window_that_nobody_sees_does_not_count(self):
        for session in ('x11', 'wayland'):
            self.assertEqual(self.seen(session, [7])[0], [(7, 'Updates')], session)

    def test_it_counts_whoever_started_the_updater(self):
        for session in ('x11', 'wayland'):
            self.assertEqual(self.seen(session, [7, 9])[0], [(7, 'Updates'), (9, 'Discover')], session)

    def test_on_wayland_no_other_program_is_read(self):
        self.assertEqual({query.get('pid') for query in self.seen('wayland', [7, 9])[1]}, {7, 9})
        self.assertEqual(self.seen('wayland', [])[1], [])


class Processes(unittest.TestCase):
    PROGRAM = 'putgd-test-updater'      # no real updater has this name, so the test can't meet one

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.script = Path(folder.name) / (self.PROGRAM + '.py')

    def start(self, code='', *arguments):
        self.script.write_text(code + '\nprint("ready", flush=True)\nimport time\ntime.sleep(60)\n')
        child = subprocess.Popen([sys.executable, str(self.script), *arguments], stdout=subprocess.PIPE)
        self.addCleanup(lambda: (child.poll() is None and child.kill(), child.wait(), child.stdout.close()))
        child.stdout.readline()
        return child

    def test_the_program_itself_is_the_updater(self):
        for arguments, program in ((['/usr/bin/plasma-discover', '--mode', 'update'], 'plasma-discover'), (['gnome-software', '--mode=updates'], 'gnome-software'),
                                   (['/usr/bin/python3', '/usr/lib/linuxmint/mintUpdate/mintUpdate.py', 'show'], 'mintupdate'), (['mintupdate'], 'mintupdate')):
            self.assertTrue(processes.is_updater(arguments, program), arguments)

    def test_another_program_is_not(self):
        for arguments in ([], [''], ['python3'], ['man', 'mintupdate'], ['nemo', '/home/lab/mintupdate'], ['xed', 'a\nmintupdate'], ['gnome-software']):
            self.assertFalse(processes.is_updater(arguments, 'mintupdate'), arguments)

    def test_one_that_stays_after_term_is_killed(self):
        child = self.start('import signal\nsignal.signal(signal.SIGTERM, signal.SIG_IGN)')
        known = processes.running(self.PROGRAM)
        self.assertEqual(list(known), [child.pid])
        processes.end(child.pid, known[child.pid], patience=.2)
        self.assertEqual(child.wait(5), -9)

    def test_a_later_process_with_the_same_number_is_left_alone(self):
        child = self.start()
        processes.end(child.pid, (os.getuid(), 'another start'), patience=.2)
        self.assertIsNone(child.poll())
        processes.end(child.pid, (os.getuid() + 1, processes.identity(child.pid)[1]), patience=.2)
        self.assertIsNone(child.poll())

    def test_one_that_comes_up_during_the_cleanup_is_ended_too(self):
        first, late = self.start(), []
        real = processes.end

        def end(pid, known):
            real(pid, known)
            if not late:
                late.append(self.start())
        with mock.patch.object(processes, 'end', end):
            self.assertEqual(processes.stop(self.PROGRAM, quiet=.3), 2)
        self.assertEqual((first.wait(5), late[0].wait(5)), (-15, -15))


class Terminal(unittest.TestCase):
    """Omarchy's page: a button that put.gd stops showing is a failure, and only a page that can't be read is no answer."""

    def look(self, *missing):
        page = {'checkForUpdatesNow', 'updateReleaseNotes', 'copyUpdateCommand'} - set(missing)

        def expect(yes, what):
            if not yes:
                raise RecipeFailed(what)
        ctx = SimpleNamespace(expect=expect, wait=lambda predicate, what, **_: None, blocked=mock.Mock(side_effect=RecipeBlocked('stopped')))

        class Seen(Exception):
            pass

        def look(ctx, breaks, seen, repair, *, shows):
            if 'no button' in shows:
                seen()
                raise Seen
        with mock.patch.object(buttons, '_there', lambda ctx, names: [name for name in names if name in page]), \
                mock.patch.multiple(buttons.in_turn, look=look, found=mock.DEFAULT), mock.patch.object(buttons.settings, 'live_click'):
            try:
                buttons._in_a_terminal(ctx, SimpleNamespace(ledger=list), 'a command')
            except Seen:
                return None
            except (RecipeBlocked, RecipeFailed) as error:
                return type(error)

    def test_what_a_missing_button_means(self):
        self.assertIsNone(self.look())
        self.assertIs(self.look('updateReleaseNotes'), RecipeFailed)
        self.assertIs(self.look('copyUpdateCommand'), RecipeFailed)
        self.assertIs(self.look('checkForUpdatesNow'), RecipeBlocked)


class StandIn(unittest.TestCase):
    def made(self, free):
        said, deferred = [], []
        ctx = SimpleNamespace(shell=lambda command, **_: said.append(command) or {'returncode': 0 if free else 1}, blocked=mock.Mock(side_effect=RecipeBlocked('stopped')),
                              _fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda label, function, **_: deferred.append((len(said), function)))))
        try:
            buttons._stand_in(ctx)
        except RecipeBlocked:
            return said, deferred, True
        return said, deferred, False

    def test_a_program_that_is_there_already_stays(self):
        said, deferred, stopped = self.made(free=False)
        self.assertEqual((len(said), deferred, stopped), (1, [], True))

    def test_its_end_is_arranged_before_it_is_made(self):
        said, deferred, stopped = self.made(free=True)
        self.assertEqual((len(said), deferred[0][0], stopped), (2, 1, False))
        deferred[0][1]()
        self.assertIn('rm -f -- ' + buttons.STAND_IN, said[-1])


class Question(unittest.TestCase):
    SAYS = 'Switch to stable 26.101.1 (older than 26.1224.11411- nightly)? Replaces /x/put.gd.AppImage'

    def test_both_versions_are_named(self):
        self.assertTrue(buttons.asks_about(self.SAYS, 'stable 26.101.1', '26.1224.11411-nightly'))

    def test_a_missing_or_other_version_is_not_enough(self):
        self.assertFalse(buttons.asks_about(self.SAYS, 'stable 26.101.2', '26.1224.11411-nightly'))
        self.assertFalse(buttons.asks_about(self.SAYS, 'stable 26.101.1', '26.1224.11412-nightly'))
        self.assertFalse(buttons.asks_about('Switch to stable 26.101.1?', 'stable 26.101.1', '26.1224.11411-nightly'))


if __name__ == '__main__':
    unittest.main()
