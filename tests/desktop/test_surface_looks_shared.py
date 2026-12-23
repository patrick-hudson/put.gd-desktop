"""Checks that looked at the wrong thing on one desktop: where they look now (the shared driver, 2026-12-23)."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver import browser, probe  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.context import DriverContext  # noqa: E402
from tools.lab.surface_driver.fixtures import desktop  # noqa: E402
from tools.lab.surface_driver.fixtures.base import Scope  # noqa: E402
from tools.lab.surface_driver.recipes import recording, settings_input  # noqa: E402


class TitleWithTheApplicationsName(unittest.TestCase):
    def test_dolphin_on_debian(self):
        window = dict(pid=7, title='pictures — Dolphin', frame=[579, 228, 762, 579], content=[580, 257, 760, 550], id='w', type=0)
        # Started by hand, or by a check in put.gd's own private session (albums.dropped on Debian, 2026-12-23).
        for private in (False, True):
            for changed, right in (({}, True), ({'pid': 8}, False), ({'content': [580, 257, 700, 550]}, False), ({'title': 'pictures of a cat'}, False), ({'content': None}, False)):
                placement = probe.WaylandPlacement({})
                placement._windows = [{**window, **changed}]
                with mock.patch.object(probe, 'owned', return_value=private), mock.patch.object(placement, 'MAP_SETTLE', 0):
                    if right:
                        self.assertEqual(placement.toplevel(7, 'pictures', [0, 0, 760, 550])['dx'], 580)
                    else:
                        with self.assertRaisesRegex(RuntimeError, '0 matches'):
                            placement.toplevel(7, 'pictures', [0, 0, 760, 550])


class WhichWindowIsInFront(unittest.TestCase):
    """recording.tray_menu_status on Fedora, 2026-12-23: the review window was in front of the check's own, and nothing said how it got there."""

    def asked(self, orders, in_front, kind='gnome-lab-witness', probe=None, program=lambda: {'running': True}):
        titles = {'review': 'Review recording \u2014 put.gd', 'other': 'putgd external focus 01234567', 'mail': 'Private mail'}
        left, found, notes = list(orders), [], []

        def windows(name, query):
            self.assertEqual(name, 'compositor_windows')
            order = left.pop(0) if len(left) > 1 else left[0]
            return {'windows': [{'title': titles[w], 'stack': i, 'focus': w == order[-1]} for i, w in enumerate(order)]}

        def expect(right, words):
            if not right:
                raise RecipeFailed('Expected: ' + words)
        ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, _probe=probe or windows, note=notes.append, expect=expect)
        other = SimpleNamespace(title=titles['other'], program=program)
        with mock.patch.object(recording.time, 'sleep'), mock.patch.object(recording.in_turn, 'found', lambda _ctx, **what: found.append(what)):
            try:
                recording._behind_another(ctx, other, lambda: in_front)
            except RecipeFailed as error:
                return str(error), found, notes
        return None, found, notes

    def test_a_failure_says_when_the_review_window_came_in_front(self):
        said, found, _ = self.asked([['mail', 'review', 'other']] * 3 + [['mail', 'other', 'review']], True)
        self.assertEqual(said, 'Expected: another window is in front of the review window')
        rows = found[0]['windows_from_the_front']
        ours, review, foreign = "the check's window", 'the review window', 'another window'
        self.assertEqual([row['windows'] for row in rows[2:4]], [[ours, review, foreign], [review, ours, foreign]])
        self.assertEqual([row['has the keyboard'] for row in rows[2:4]], [[ours], [review]])
        self.assertTrue(rows[-1]['asked'])
        self.assertEqual(found[0]['the_window_of_the_check'], {'running': True})
        self.assertNotIn('Private mail', str(found))

    def test_a_window_that_is_covered_passes_and_leaves_nothing(self):
        self.assertEqual(self.asked([['review', 'other']], False), (None, [], []))

    def test_what_cannot_be_read_never_changes_the_verdict(self):
        def broken(*_):
            raise RecipeBlocked('no answer')
        self.assertIsNone(self.asked([['review']], False, probe=broken)[0])
        said, found, notes = self.asked([['review']], True, probe=broken)
        self.assertEqual(said, 'Expected: another window is in front of the review window')
        self.assertTrue(notes)

    def test_the_order_is_kept_when_the_program_cannot_be_asked(self):
        def broken():
            raise RecipeBlocked('no answer')
        said, found, notes = self.asked([['other', 'review']], True, program=broken)
        self.assertEqual(said, 'Expected: another window is in front of the review window')
        self.assertEqual(len(found[0]['windows_from_the_front']), 9)
        self.assertEqual(found[0]['the_window_of_the_check'], 'not known')
        self.assertTrue(notes)

    def test_the_program_is_described_without_its_own_words(self):
        with tempfile.TemporaryDirectory() as root:
            child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])
            try:
                start = Path('/proc/%d/stat' % child.pid).read_text().split(') ', 1)[1].split()[19]
                ctx = SimpleNamespace(profile={}, fixture=lambda name: None, wait=lambda *_, **__: None)
                scope = SimpleNamespace(ctx=ctx, token='0123456789', root=root, launch=lambda *_, **__: {'pid': child.pid, 'start': start}, defer=lambda *_: None,
                                        json=lambda code: json.loads(subprocess.check_output([sys.executable, '-c', code])))
                log = Path(root, 'external-focus.log')
                log.write_text('qt.qpa: /home/someone/.config is not writable\n')
                with mock.patch.object(desktop, 'require_owned_session'):
                    other = desktop.focus_loss(scope)
                self.assertEqual(other.program(), {'running': True, 'lines written': 1, 'last error': None})
                child.kill()
                child.wait()
                log.write_text('Traceback (most recent call last):\n  File "/home/someone/x.py", line 1\nModuleNotFoundError: No module named someone\n')
                said = other.program()
                self.assertEqual(said, {'running': False, 'lines written': 3, 'last error': 'ModuleNotFoundError'})
                self.assertNotIn('someone', str(said))
            finally:
                child.kill()
                child.wait()

    def test_other_desktops_are_only_asked_the_question(self):
        said, _, notes = self.asked([['review']], False, kind='kwin-script', probe=lambda *_: self.fail('asked'))
        self.assertEqual((said, notes), (None, []))


class WindowsByName(unittest.TestCase):
    def test_x11_leaves_out_the_windows_of_another_name(self):
        # Mint: every window of put.gd's was given, so "Delete remote file?" was found twice (#3185).
        there = [{'name': 'put.gd'}, {'name': 'About put.gd'}, {'name': 'Create diagnostics package — put.gd'}]
        with mock.patch.dict(os.environ, XDG_SESSION_TYPE='x11'), mock.patch.object(probe, 'x11_windows', return_value=there):
            for query, names in (({'name': 'About*'}, ['About put.gd']), ({'name': 'Create diagnostics package'}, [there[2]['name']]), ({'name': 'Delete*'}, []),
                                 ({'title': '.*'}, [w['name'] for w in there])):
                self.assertEqual([w['name'] for w in probe.windows(query)], names)


class FirefoxEntry(unittest.TestCase):
    def test_it_is_told_which_window_may_come_to_the_front(self):
        # Without this line GLib keeps the token for itself, and a hidden Firefox stays hidden (Fedora and Kubuntu, 2026-12-23).
        self.assertIn('StartupNotify=true', (ROOT / 'tools/lab/surface_driver/browser.py').read_text())


class FirefoxInATile(unittest.TestCase):
    def test_only_the_right_page_on_hyprland_is_given_the_whole_screen(self):
        from tools.lab.surface_driver import browser
        right = dict(named=True, media=True, hostOK=True, status=200, content=True, complete=True, focused=True, fullscreen=False, blank=False,
                     networkError=False, certificateError=False)
        for desktop, change, asked in (('Hyprland', {}, True), ('KDE', {}, False), ('Hyprland', {'blank': True}, False), ('Hyprland', {'named': False}, False),
                                       ('Hyprland', {'fullscreen': True}, False)):
            client = mock.Mock(broken=False)
            client.call.side_effect = lambda what, *_: ['one'] if what.endswith('GetWindowHandles') else None
            client.script.return_value = {'matched': False, 'diagnostic': {**right, **change}}
            with mock.patch.dict(os.environ, XDG_CURRENT_DESKTOP=desktop):
                self.assertIn('pending', browser._observe(client, {}))
            self.assertEqual(mock.call('WebDriver:FullscreenWindow') in client.call.mock_calls, asked)


class LateControls(unittest.TestCase):
    def test_a_control_that_is_not_told_yet_is_looked_for_once_more_and_a_missing_one_says_what_is_there(self):
        for window, late, looks in (('editor', 1, 2), ('editor', 9, 2), ('settings', 1, 1)):
            seen, notes = [], []

            def find(*_):
                seen.append(1)
                if len(seen) <= late:
                    raise RecipeBlocked('control: RuntimeError: owned live control is missing, hidden, disabled or ambiguous (0 matches)')
                return 'row'
            ctx = SimpleNamespace(accessible=lambda query: [{'name': 'Upload', 'role': 'push button'}, {'name': 'Text', 'role': 'label'}], note=notes.append)
            with mock.patch('tools.lab.surface_driver.context.time.sleep'):
                if (window, late) == ('editor', 1):
                    self.assertEqual(DriverContext._soon(ctx, find, 'placeMark', window, {}, []), 'row')
                else:
                    self.assertRaises(RecipeBlocked, DriverContext._soon, ctx, find, 'placeMark', window, {}, [])
            self.assertEqual(len(seen), looks)
            self.assertEqual(notes, ['no placeMark among the 2 controls the desktop tells of; buttons: Upload'] if late == 9 else [])


class Budgie(unittest.TestCase):
    def test_it_knows_put_gds_own_controls(self):
        from tools.lab.surface_driver.profiles import load_profile
        own, gnome = load_profile('fedora-budgie-wayland'), load_profile('ubuntu-gnome-wayland')
        for key in ('settingsSection0', 'settingsSection6'):
            self.assertEqual(own['live_controls'][key], gnome['live_controls'][key])
        self.assertEqual(own['control_names']['placeMark'], gnome['control_names']['placeMark'])
        self.assertIn('editorSavedMenu', own['windows'])


class Cleanup(unittest.TestCase):
    def test_what_went_wrong_before_is_told_too(self):
        notes = []
        scope = Scope(SimpleNamespace(target=SimpleNamespace(root='/r'), _deadline=0, note=notes.append))
        scope.defer('window', mock.Mock(side_effect=RecipeBlocked('0 matches')))
        scope.defer('program', mock.Mock(side_effect=OSError('a path')))
        try:
            raise RecipeFailed('Expected: the picture is there')
        except RecipeFailed:
            self.assertEqual(sorted(scope.close()), ['program: OSError', 'window: RecipeBlocked'])
        self.assertEqual(notes, ['went wrong before the cleanup: Expected: the picture is there', 'cleanup, window: 0 matches'])


class Places(unittest.TestCase):
    def test_the_wheel_turns_over_the_part_that_scrolls(self):
        window = {'x': 100, 'y': 100, 'width': 1000, 'height': 800, 'pid': 5}
        for control, point in (('errorLogStep_retry', (976, 750)), ('errorLogClear', (1076, 500))):
            ctx = mock.Mock()
            ctx.accessible.return_value = [{'rect': [400, 600, 600, 300]}]
            settings_input.native_wheel(ctx, window, -3, control)
            self.assertEqual(ctx.scroll.call_args.args, (*point, -3))

    def test_a_button_with_a_menu_is_found_without_its_role(self):
        ctx = mock.Mock(profile={}, catalog=mock.Mock(inventories={}))
        ctx.catalog.candidates.return_value = [{'class': 'QPushButton'}]
        row = {'rect': [200, 200, 50, 30], 'ancestors': [{'role': 'frame', 'rect': [100, 100, 1000, 800]}]}
        ctx.accessible.side_effect = lambda query: [] if 'role' in query else [row]
        self.assertIsNone(settings_input.native_viewport(ctx, 'errorLogClear', {'x': 100, 'y': 100, 'width': 1000, 'height': 800, 'pid': 5}, 0))


class LateActivation(unittest.TestCase):
    def test_a_late_answer_is_looked_for_again(self):
        # Mint: xdotool waited two seconds for an activation that came a moment later.
        active = iter(['0', '0', '10'])
        with mock.patch.object(probe, 'x11_active', side_effect=lambda: next(active)), mock.patch.object(probe.time, 'sleep'), \
                mock.patch.object(probe.subprocess, 'run', side_effect=subprocess.TimeoutExpired('xdotool', 2)):
            self.assertTrue(probe.x11_settle({'window_id': '10', 'pid': 7}))


if __name__ == '__main__':
    unittest.main()
