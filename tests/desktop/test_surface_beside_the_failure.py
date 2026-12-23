"""What a check still asks when it has failed already: it may lose no failure, no secret and no time (api.beside_the_failure)."""
import contextlib
import os
from pathlib import Path
import signal
import sys
import time
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(Path(__file__).parent))

import test_review_adversarial as runner  # noqa: E402
from tools.lab.surface_driver.api import DriverFailed, Recipe, RecipeBlocked, RecipeFailed, Stopped, beside_the_failure  # noqa: E402
from tools.lab.surface_driver.fixtures.base import Scope  # noqa: E402
from tools.lab.surface_driver.recipes import albums, dialogs, history, monitors, selectors, tray  # noqa: E402

PRIVATE = 'quarterly-figures-for-nobody'
GONE = "input target 'region' is obscured by 'put.gd selector request changed or its actor is covered: it is gone'"


class OnTheRealContext(unittest.TestCase):
    def setUp(self):
        self.case = runner.Adv()
        self.case.setUp()
        self.addCleanup(self.case.tearDown)
        self.ctx = self.case.ctx

    def test_an_error_that_is_not_the_drivers_own_leaves_only_its_type(self):
        with beside_the_failure(self.ctx, 'where the click went'):
            raise ValueError('ssh guest cat /home/somebody/' + PRIVATE)
        self.assertEqual(self.ctx.notes, ['where the click went is not known: driver error: ValueError'])

    def test_the_drivers_own_words_stay_without_what_is_secret_in_them(self):
        self.ctx.evidence.redactor.remember(runner.PUTGD)
        with beside_the_failure(self.ctx, 'where the click went'):
            raise RecipeBlocked('the guest does not answer about ' + runner.PUTGD)
        self.assertIn('where the click went is not known: the guest does not answer about ', self.ctx.notes[0])
        self.assertNotIn(runner.TOKEN, self.ctx.notes[0])

    def test_the_questions_have_a_short_time_and_the_recipe_gets_its_own_back(self):
        own = self.ctx._deadline
        with beside_the_failure(self.ctx, 'it'):
            self.assertAlmostEqual(self.ctx._deadline, time.monotonic() + 5, delta=1)
        self.assertEqual(self.ctx._deadline, own)
        for error in RecipeFailed('no'), KeyError('no'), Stopped('over'), KeyboardInterrupt():
            try:
                with beside_the_failure(self.ctx, 'it', seconds=1):
                    raise error
            except (Stopped, KeyboardInterrupt):
                pass
            self.assertEqual(self.ctx._deadline, own)
        self.ctx._deadline = own = time.monotonic() + 2     # less is left than the questions may have
        with beside_the_failure(self.ctx, 'it'):
            self.assertEqual(self.ctx._deadline, own)

    def test_questions_that_take_too_long_are_noted_and_what_follows_still_works(self):
        with beside_the_failure(self.ctx, 'it', seconds=.05):
            self.ctx.wait(lambda: False, 'never', interval=.01)
        with beside_the_failure(self.ctx, 'that', seconds=.05):
            time.sleep(.1)
            self.ctx.shell('true')
        for what, note in zip(('it', 'that'), self.ctx.notes, strict=True):
            self.assertRegex(note, '^%s is not known: .*the 0.05 s for this question were over, not the recipe.s time' % what)
        self.assertTrue(self.ctx.wait(lambda: True, 'the recipe goes on'))

    def ends(self, *asks):
        """What each question ends with."""
        for ask in asks:
            with self.assertRaises(DriverFailed) as over:
                ask()
            yield type(over.exception)

    def test_only_the_end_of_the_recipes_own_time_is_a_stop(self):
        waits, shell = lambda: self.ctx.wait(lambda: False, 'never', interval=.01), lambda: self.ctx.shell('true')
        def probe():
            self.ctx._probe('foreground', {})
        self.ctx.target.probe = Mock(side_effect=AssertionError('asked too late'))

        def beside():
            with beside_the_failure(self.ctx, 'it'):
                shell()

        def late(*_, **__):
            time.sleep(.1)
            raise RecipeBlocked('no answer in time')
        self.ctx.begin(Recipe(('editor.undo',), late, timeout=.05))
        time.sleep(.1)
        self.assertEqual(list(self.ends(waits, shell, probe, beside)), [Stopped] * 4)
        with patch.object(self.ctx, '_check_time'):     # it ran out right after that look
            self.assertEqual(list(self.ends(probe)), [Stopped])
        self.assertEqual(self.ctx.notes, [])
        self.ctx.begin(Recipe(('editor.undo',), late, timeout=.05))
        self.ctx.target.probe = late        # it runs out while the desktop is asked
        self.assertEqual(list(self.ends(probe)), [Stopped])
        # It runs out while a condition is looked at, while a command runs, and while put.gd is still starting.
        def slow(answer):
            def ask(*_, **__):
                time.sleep(.1)
                return answer
            return ask
        starting, editor = ({'returncode': 0, 'stderr': '', 'stdout': '{"ok": false, "error": {"code": "%s"}}' % code} for code in ('initializing', 'editor_starting'))
        known = Mock(side_effect=AssertionError('asked too late'))
        for ask, answers in ((lambda: self.ctx.wait(slow(False), 'never', timeout=5, known=known), late), (shell, late), (beside, late), (lambda: self.ctx.cli('ui.show'), late),
                             (lambda: self.ctx.call('ui.show'), slow(starting)), (lambda: self.ctx.call('history.list'), slow(editor))):
            with patch.multiple(self.ctx.target, execute=late, cli=answers):
                self.ctx.begin(Recipe(('editor.undo',), late, timeout=.05))
                self.assertEqual(list(self.ends(ask)), [Stopped])
                self.assertEqual([note for note in self.ctx.notes if 'is not known' in note], [])
        # What fails before that stays what it was.
        self.ctx.begin(Recipe(('editor.undo',), late, timeout=60))
        with patch.multiple(self.ctx.target, execute=late, cli=late):
            for ask, error in ((lambda: self.ctx.wait(lambda: False, 'never', timeout=.01, interval=.01), RecipeFailed), (shell, RecipeBlocked),
                               (lambda: self.ctx.cli('ui.show'), RecipeBlocked)):
                with self.assertRaises(error) as raised:
                    ask()
                self.assertIs(type(raised.exception), error)
        # A shorter limit inside the recipe.
        self.ctx.begin(Recipe(('editor.undo',), late, timeout=60))
        with beside_the_failure(self.ctx, 'it', seconds=.05):
            time.sleep(.1)
            self.assertEqual(list(self.ends(waits, shell, probe)), [DriverFailed] * 3)
        # The time that the clean-up has for itself, during the recipe and after its end.
        for timeout in (60, .05):
            self.ctx.begin(Recipe(('editor.undo',), late, timeout=timeout))
            time.sleep(.1)
            scope, found, now = Scope(self.ctx), [], time.monotonic

            def finalizer():
                shell()
                with patch('time.monotonic', lambda: now() + 200):
                    found.extend(self.ends(shell))
            scope.defer('it', finalizer)
            self.assertEqual((scope.close(), found), ([], [DriverFailed]))

    def test_nothing_more_is_asked_when_the_recipes_own_time_is_over(self):
        """The real wait() notices it here, without any signal."""
        notice = {'id': 4, 'summary': 'Upload complete', 'at': 1, 'actions': ['default', 'Open']}
        self.ctx.notifications, self.ctx.keys = lambda: [notice], Mock()
        self.ctx.notification_action = Mock(side_effect=DriverFailed('did not pick the expected notification control'))
        clicked = patch.object(tray, '_click_title', return_value=(1, 2))
        for name, asks, notes in (('the rows of History', lambda: albums.select_rows(self.ctx, (4, 5)), 0), ('a click on a card', lambda: tray._card_clicked(self.ctx, notice), 0),
                                  ('a click where the words are read', lambda: tray._action(self.ctx, notice, 'default'), 1),       # only where the click goes
                                  ('the lines of an album', lambda: albums.comes_true(self.ctx, 'a lock', lambda: False, []), 0)):
            self.ctx.begin(Recipe(('editor.undo',), albums.select_rows, timeout=.3))
            self.ctx.keys.reset_mock()
            with self.subTest(name), clicked, patch.object(history, '_state', return_value={'selectedRows': 1, 'selectedIds': []}), \
                    patch.object(tray, '_click_unreported') as asked:
                self.assertEqual(list(self.ends(asks)), [Stopped])
                self.assertEqual((len(self.ctx.notes), asked.call_count, self.ctx.keys.call_count), (notes, 0, name.startswith('the rows')))

    def run_one(self, ends, timeout=60):
        went_on = []

        def recipe(ctx):
            with beside_the_failure(ctx, 'it'):
                ends()
                time.sleep(3)
            went_on.append(1)
        with patch.object(runner, 'Recipe', lambda names, function: Recipe(names, function, timeout=timeout)):
            rows, _, _ = self.case.run_one(recipe)
        self.assertEqual(went_on, [])
        return rows[0]

    def test_the_end_of_the_recipes_time_ends_it(self):
        row = self.run_one(lambda: None, timeout=1)
        self.assertEqual((row.functional, 'recipe deadline exceeded: ' in row.reason), ('failed', True))

    def test_the_end_of_the_run_ends_it(self):
        row = self.run_one(lambda: os.kill(os.getpid(), signal.SIGTERM))
        self.assertEqual((row.functional, 'runner interrupted by SIGTERM' in row.reason), ('failed', True))


class ForAStandIn(unittest.TestCase):
    def test_without_a_redactor_only_the_type_is_noted(self):
        notes = []
        with beside_the_failure(SimpleNamespace(note=notes.append), 'it'):
            raise RecipeBlocked(PRIVATE)
        self.assertEqual(notes, ['it is not known: RecipeBlocked'])


class WhereAFailureIsCaught(unittest.TestCase):
    """The end of the recipe or of the run is raised at once there: nothing more is asked, and it does not become another verdict."""
    NOTICE = {'id': 4, 'summary': 'Upload complete', 'body': 'x', 'at': 1, 'actions': ['default', 'Open']}

    def ctx(self, error, **more):
        def blocked(words):
            raise RecipeBlocked(words)
        return SimpleNamespace(recipe=SimpleNamespace(name='tray.upload_complete', red=None), note=Mock(), frame=Mock(), shell=Mock(), wait=Mock(side_effect=error),
                               notifications=lambda: [self.NOTICE], blocked=blocked, profile={'notifications': {'accessible': {'application': 'gnome-shell*'}}}, **more)

    def test_a_click_on_budgies_banner(self):
        for at in 'click', 'wait':
            for error, raised in ((Stopped('over'), Stopped), (DriverFailed('input is covered'), DriverFailed), (RecipeFailed('no'), RecipeBlocked)):
                ctx = self.ctx(error if at == 'wait' else None)
                with self.subTest(at=at, error=error), patch.object(tray, '_click_title', side_effect=error if at == 'click' else None), self.assertRaises(raised):
                    tray._budgie_clicked(ctx, self.NOTICE, 'default')
                self.assertEqual(ctx.note.call_count, raised is RecipeBlocked)

    def test_a_line_of_the_history_that_is_waited_for(self):
        for error, broken, raised, missing in ((None, False, None, []), (None, True, RecipeBlocked, []), (RecipeFailed('no'), True, None, ['a lock']),
                                               (Stopped('over'), False, Stopped, []), (Stopped('over'), True, Stopped, [])):
            said = []
            with self.subTest(error=error, broken=broken), self.assertRaises(raised) if raised else contextlib.nullcontext():
                albums.comes_true(self.ctx(error), 'a lock', None, said, broken)
            self.assertEqual(said, missing)

    def test_a_click_where_the_words_are_read(self):
        ctx = self.ctx(Stopped('over'), notification_action=Mock(side_effect=DriverFailed('did not pick the expected notification control')))
        with patch.object(tray, '_click_title', return_value=(1, 2)), self.assertRaises(Stopped):
            tray._action(ctx, self.NOTICE, 'default')
        self.assertEqual((ctx.note.call_count, ctx.frame.call_count), (1, 0))      # only where the click goes

    def test_the_pointer_on_a_banner_and_a_click_on_omarchys_card(self):
        with patch.object(tray, '_click_title', side_effect=Stopped('over')), self.assertRaises(Stopped):
            tray._pointer_on_banner(self.ctx(None), self.NOTICE)
        for error, raised in ((Stopped('over'), Stopped), (DriverFailed('input is covered'), DriverFailed), (RecipeFailed('no'), RecipeBlocked)):
            with self.subTest(error=error), patch.object(tray, '_click_title', return_value=(1, 2)), self.assertRaises(raised):
                tray._card_clicked(self.ctx(error), self.NOTICE)

    def test_the_filename_of_a_recordings_review(self):
        for error, asked in ((Stopped('over'), 0), (RecipeFailed('no'), 1)):
            ctx = Mock(evidence=None)
            ctx.wait.side_effect = [True, error]
            with self.subTest(error=error), patch.object(dialogs, '_review_filename', return_value=None) as field, patch.object(dialogs, '_frame') as frame, \
                    self.assertRaises(type(error)):
                dialogs._type_review_filename(ctx, '/made/up', 'Save')
            self.assertEqual((field.call_count, frame.call_count), (asked, asked))

    def test_a_banner_that_is_waited_for(self):
        ctx = self.ctx(Stopped('over'))
        with patch.object(tray, '_older_banners_away'), patch.object(tray.in_turn, 'found') as found, self.assertRaises(Stopped):
            tray._drawn_notice(ctx, self.NOTICE)
        found.assert_not_called()

    def test_a_window_that_is_to_close(self):
        ctx = Mock()
        ctx.wait.side_effect = Stopped('over')
        with patch.multiple(history, _row=Mock(), _result=MagicMock(), _launcher_identity=Mock(), _launcher=Mock(), _frame=Mock(), _wait_window=Mock(), _window_buttons_ready=Mock(),
                            _click_history_node=Mock()), patch.object(history, '_close_after_moving') as again, self.assertRaises(Stopped):
            history.launcher_history(ctx)
        again.assert_not_called()

    def test_on_hyprland_the_pointer_moves_before_the_window_that_opened_under_it_is_closed(self):
        """Omarchy, 2026-12-23: the second click on Close was lost, and one after a move of the pointer closed the window (#3443)."""
        for kind, moves in (('hyprctl', [(740, 140), (900, 20)]), ('kwin-script', [])):
            ctx, did = Mock(profile={'compositor': {'kind': kind}}), []
            ctx.hover.side_effect = lambda x, y, head: did.append((x, y))
            with self.subTest(kind=kind), patch.multiple(
                    history, _row=Mock(), _result=MagicMock(), _launcher_identity=Mock(), _launcher=Mock(return_value={'returncode': 0}), _frame=Mock(), _wait_window=Mock(),
                    _window_buttons_ready=Mock(), _window_node=Mock(return_value=({}, None, (900, 20))), _click_history_node=lambda ctx, node: did.append('click')), \
                    patch.object(history.time, 'sleep'):
                history.launcher_history(ctx)
                self.assertEqual(did, ['click', *moves, 'click'])

    def test_an_open_menu_is_closed_all_the_same(self):
        asked, ctx = Mock(return_value=3), Mock()
        ctx.tray.return_value = [{'icon_pixmaps': [{'sha256': 'a'}]}]
        ctx.wait.side_effect = None
        with patch.multiple(monitors.tray, _published_glyphs=lambda ctx: ([], {}), _tray_shown=lambda *_: patch.object(monitors, 'marker'),
                            _pixel_icon=lambda *_: ({'rect': [1, 1, 9, 9]}, None, None)), \
                patch.multiple(monitors, _use_monitor_1=Mock(), _come_over=Mock(), Menu=Mock(), _menu_asked=asked), patch.object(monitors.time, 'sleep'):
            for error, questions in ((Stopped('over'), 1), (RecipeFailed('no'), 2)):
                asked.reset_mock()
                ctx.target.key.reset_mock()
                with self.assertRaises(type(error)), monitors._tray(ctx):
                    raise error
                self.assertEqual((asked.call_count, ctx.target.key.call_count), (questions, 2))
            asked.side_effect = [3, Stopped('over')]       # the time ends while the question is asked
            ctx.target.key.reset_mock()
            with self.assertRaises(Stopped), monitors._tray(ctx):
                raise RecipeFailed('no')
            self.assertEqual(ctx.target.key.call_count, 2)


class TierOne(unittest.TestCase):
    def test_a_refused_selector_is_asked_nothing_more(self):
        for name, calls in (('outcomes.region', ['focus']), ('text.copy_text', ['focus', 'frame', 'call'])):
            did = []

            def refused(role, raise_window):
                did.append('focus')
                raise DriverFailed(GONE)
            ctx = SimpleNamespace(recipe=SimpleNamespace(name=name), focus=refused, frame=lambda label: did.append('frame'),
                                  call=lambda method: did.append('call') or {'operations': []})
            with self.subTest(name), self.assertRaisesRegex(DriverFailed, 'selector request changed'):
                selectors._focus_selector(ctx, 'region')
            self.assertEqual(did, calls)


if __name__ == '__main__':
    unittest.main()
