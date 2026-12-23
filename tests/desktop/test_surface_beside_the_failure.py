"""What a check still asks when it has failed already: it may lose no failure, no secret and no time (api.beside_the_failure)."""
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
from tools.lab.surface_driver.recipes import dialogs, history, monitors, selectors, tray  # noqa: E402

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

    def test_a_click_where_the_words_are_read(self):
        ctx = self.ctx(Stopped('over'), notification_action=Mock(side_effect=DriverFailed('did not pick the expected notification control')))
        with patch.object(tray, '_click_title', return_value=(1, 2)), self.assertRaises(Stopped):
            tray._action(ctx, self.NOTICE, 'default')
        self.assertEqual((ctx.note.call_count, ctx.frame.call_count), (1, 0))      # only where the click goes

    def test_the_pointer_on_a_banner_and_a_click_on_omarchys_card(self):
        with patch.object(tray, '_click_title', side_effect=Stopped('over')), self.assertRaises(Stopped):
            tray._pointer_on_banner(self.ctx(None), self.NOTICE)
        for error, raised in ((Stopped('over'), Stopped), (DriverFailed('recipe deadline exceeded'), DriverFailed), (RecipeFailed('no'), RecipeBlocked)):
            with self.subTest(error=error), patch.object(tray, '_click_title'), self.assertRaises(raised):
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
