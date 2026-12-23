"""Checks that looked at the wrong thing on one desktop: where they look now (the review window, 2026-12-23)."""
import json
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver import browser  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import outcomes, review, tray  # noqa: E402


class PictureOfTheReview(unittest.TestCase):
    def test_its_name_finds_it_where_there_are_no_object_names(self):
        for known in ({'objectName': 'frame'}, {'name': 'Recording frame'}):
            ctx = SimpleNamespace(geometry=lambda window: {'pid': 7}, expect=lambda right, words: self.assertTrue(right, words),
                                  accessible=lambda query: [{'rect': [10, 20, 100, 50]}] if known.items() <= query.items() else [])
            self.assertEqual(review._view_middle(ctx, 'r'), (60, 45))


class TheReviewWindowsButtons(unittest.TestCase):
    """NixOS, 2026-12-23: its Hyprland is told to ignore Maximize from every app, as Hyprland's example configuration says."""
    RULE = 'hl.window_rule({\n    match = { class = ".*" },\n    suppress_event = "maximize",\n})\n'

    def close(self, config, kind='hyprctl', closes=True):
        """What review.window_close clicks where a window can't be maximized, and its notes."""
        clicked, notes, asks = [], [], [False]

        def click(name, window):
            clicked.append(name)
            asks[0] = asks[0] or closes and name == 'windowClose'

        def wait(look, words, **_):
            if not look():
                raise RecipeFailed(words)
        ctx = SimpleNamespace(desktop='nixos-hyprland-wayland', profile={'compositor': {'kind': kind}, 'windows': {}}, note=notes.append, click=click, wait=wait,
                              shell=lambda command: {'returncode': 0, 'stdout': config}, break_here=lambda: None, focus=lambda window: None,
                              keys=lambda key: asks.__setitem__(0, False), expect=lambda right, words: wait(lambda: right, words),
                              accessible=lambda query: [{'objectName': name} for name in ('windowMinimize', 'windowMaximize', 'windowClose')],
                              call=lambda method, params: {'state': 'exporting'})
        with mock.patch.multiple(review, _open=lambda ctx: 'r', _frame=lambda *_: None, _tell=lambda ctx: None, _inspect=lambda *_: {'state': 'reviewing'},
                                 _state=lambda *_: {'size': [933, 1008], 'discardConfirmation': {'open': asks[0]}}):
            review.window_close.__wrapped__(ctx)
        return clicked, notes

    def test_maximize_is_left_out_only_where_the_desktop_ignores_it(self):
        clicked, notes = self.close(self.RULE)
        self.assertEqual(clicked, ['windowClose'])
        self.assertEqual(notes[:2], ['Hyprland is told here to ignore Maximize from every app', 'Maximize was not tried'])
        for config, kind in (('', 'hyprctl'), ('-- ' + self.RULE.replace('\n', '\n-- '), 'hyprctl'), (self.RULE, 'kwin-script')):
            with self.subTest(config=config, kind=kind), self.assertRaisesRegex(RecipeFailed, 'Maximize fills the screen'):
                self.close(config, kind)
        with self.assertRaisesRegex(RecipeFailed, 'window close asks before discard'):      # the rest of the check stays
            self.close(self.RULE, closes=False)


class QuestionOfTheReview(unittest.TestCase):
    def test_only_a_profile_that_names_the_window_changes_where_it_is_looked_for(self):
        profiles = ROOT / 'tools/lab/surface_driver/profiles'
        from tools.lab.surface_driver.profiles import load_profile
        for path in sorted(p for p in profiles.glob('*.json') if json.loads(p.read_text()).get('desktop') == p.stem):
            with self.subTest(path.stem):
                self.assertEqual(review._question(SimpleNamespace(profile=load_profile(path.stem))), 'reviewDiscard' if path.stem == 'mint-cinnamon-x11' else 'confirmAction')


class ReviewComesBack(unittest.TestCase):
    def test_a_window_that_is_off_the_screen_for_a_moment_is_looked_for_again_on_x11(self):
        gone = RecipeBlocked('geometry: RuntimeError: live window match is missing or ambiguous (0 matches); the app shows: …')
        for session, passes in (('x11', True), ('wayland', False)):
            said = {'review': [gone]}

            def focus(role, **_):
                if said.get(role):
                    raise said[role].pop()

            def wait(look, *_, **__):
                self.assertTrue(look() or look())
            ctx = mock.Mock(profile={'session': session, 'window_titles': {'review': 'Review'}}, focus=focus, wait=wait)
            ctx.fixture.return_value.inspect.return_value = {'state': 'reviewing'}
            with mock.patch.multiple(tray, _recent=lambda _ctx: [], _frame=mock.DEFAULT, _kept_behind=lambda *_: None), mock.patch.object(outcomes, '_show_banners'):
                if passes:
                    tray._record_toggle(ctx)
                else:
                    self.assertRaises(RecipeBlocked, tray._record_toggle, ctx)


class HiddenFirefox(unittest.TestCase):
    def test_only_the_check_that_hides_firefox_lets_it_raise_its_window(self):
        # Marionette's focusmanager.testmode only pretends to raise a window (Fedora, Kubuntu and Ubuntu).
        for options, wanted in (({}, None), ({'comes_forward': True}, True)):
            ctx = SimpleNamespace(profile={}, placement='guest', destination='s3', note=mock.Mock(), review=mock.Mock())
            with mock.patch.object(browser, '_remote', side_effect=RuntimeError('far enough')) as remote, self.assertRaises(RuntimeError):
                browser.default_browser(ctx, 'firefox', **options).__enter__()
            self.assertEqual(remote.call_args_list[0].args[1], 'prepare')
            self.assertEqual(remote.call_args_list[0].args[2].get('comes_forward'), wanted)


class Minimized(unittest.TestCase):
    """A window that is gone altogether, because put.gd closed it or crashed, isn't minimized."""

    def test_a_mapped_window_with_that_state_is_minimized_on_x11(self):
        for rows, wanted in (([], False), ([{'states': {'minimized': True}}], True), ([{'states': {'minimized': False}}], False), ([{'states': {}}], False)):
            ctx = SimpleNamespace(profile={'session': 'x11'}, windows=lambda _query, rows=rows: rows)
            self.assertEqual(review._minimized(ctx), wanted, rows)

    def test_the_desktops_own_list_decides_on_wayland(self):
        title = 'Review recording — put.gd'
        for rows, wanted in (([], False), ([{'title': title, 'minimized': True}], True), ([{'title': title, 'minimized': False}], False), ([{'title': 'put.gd', 'minimized': True}], False)):
            ctx = SimpleNamespace(profile={'session': 'wayland', 'compositor': {'kind': 'kwin-script'}}, _probe=lambda *_, rows=rows: {'windows': rows})
            self.assertIs(review._minimized(ctx), wanted, rows)

    def test_where_no_list_tells_it_the_window_has_to_be_there_but_not_on_the_screen(self):
        for there, shown, wanted in (([1], [], True), ([1], [1], False), ([], [], False)):
            ctx = SimpleNamespace(profile={'session': 'wayland'}, windows=lambda query, there=there, shown=shown: there if query.get('include_hidden') else shown)
            self.assertIs(review._minimized(ctx), wanted)

    def test_a_window_that_was_closed_instead_did_not_come_back(self):
        for rows, wanted in (([], False), ([{'states': {}}], True), ([{'states': {'minimized': True}}], False)):
            ctx = SimpleNamespace(profile={'session': 'x11'}, windows=lambda _query, rows=rows: rows)
            self.assertIs(review._on_screen_again(ctx), wanted, rows)


if __name__ == '__main__':
    unittest.main()
