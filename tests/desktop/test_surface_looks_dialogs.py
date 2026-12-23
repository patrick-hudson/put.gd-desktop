"""Checks that looked at the wrong thing on one desktop: where they look now (file dialogs and windows, 2026-12-23)."""
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import dialogs, shell_window  # noqa: E402


class NameThatDidNotArrive(unittest.TestCase):
    def test_it_is_counted_but_not_shown(self):
        ctx = mock.Mock()
        ctx.wait.side_effect = [True, RecipeFailed('timeout: the text')]
        with mock.patch.object(dialogs, '_review_filename', return_value={'text': '/private/ouput'}), self.assertRaises(RecipeFailed):
            dialogs._type_review_filename(ctx, '/private/output', 'Save a copy')
        said = ctx.note.call_args.args[0]
        self.assertEqual(said, 'the filename field has 14 characters; 15 were typed, and the first 11 are the same')
        self.assertEqual(ctx.type_text.call_count, 1)


class CancelInGnomesDialog(unittest.TestCase):
    def cancelled(self, chooser, clicks, cancels=9, told=(300, 40, 34, 34)):
        """What was clicked in a dialog that closes at click number CLICKS, or never. It has a Cancel for the first CANCELS of them."""
        done, chosen = [], {'archive': {'root': '/before'}}

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)

        def call(name, what):
            if what['action'] == 'open':
                done.clear()
            return {'open': len(done) < clicks, 'last': {'status': 'cancelled'}}
        ctx = SimpleNamespace(profile={'dialogs': {'backends': {'portal': {'chooser': chooser}}}, 'session': 'wayland'}, view=mock.Mock(), call=call, shell=mock.Mock(), note=mock.Mock(),
                              geometry=lambda window: {'x': 100, 'y': 40, 'width': 800, 'height': 500}, focus=mock.Mock(),
                              click_at=lambda x, y, head=0: done.append((x, y)),
                              expect=expect, wait=lambda look, words, **_: look() or expect(False, words), keys=lambda key: done.extend([key] * clicks))
        with mock.patch.multiple(dialogs, _frame=mock.DEFAULT, _ready=mock.DEFAULT, _typed=mock.DEFAULT, _settings=lambda ctx: chosen,
                                 _portal_buttons=lambda ctx, name: [{'rect': list(told)}] if name == 'Close' or len(done) < cancels else [],
                                 _click_portal=lambda ctx, name: done.append(name)), \
                mock.patch.object(dialogs.in_turn, 'look', lambda ctx, breaks, look, heals, **_: look()), mock.patch.object(dialogs.in_turn, 'found'):
            dialogs._cancelled(ctx, 'portal', {'folder': '/chosen'})
        return done

    def test_a_click_that_only_closes_the_list_is_followed_by_another(self):
        self.assertEqual([len(self.cancelled('gnome', n)) for n in (1, 2, 3, 4)], [1, 2, 3, 4])

    def test_a_dialog_without_a_cancel_of_its_own_is_left_with_its_x(self):
        """Ubuntu, 2026-12-23: the only Cancel belonged to the typed path and was gone after the first click."""
        self.assertEqual(self.cancelled('gnome', 2, cancels=1), ['*Cancel*', 'Close'])

    def test_an_x_that_is_told_in_the_wrong_corner_is_clicked_at_the_right_end_of_the_title_bar(self):
        """Ubuntu, 2026-12-23: Cancel and Close were both told at the dialog's own corner, where its search button is."""
        self.assertEqual(self.cancelled('gnome', 2, told=(100, 40, 34, 34)), [(877, 63), (877, 63)])

    def test_a_dialog_that_stays_open_fails(self):
        for chooser, clicks in (('gnome', 5), ('kde', 2), ('gtk', 2)):
            with self.assertRaisesRegex(RecipeFailed, 'folder chooser cancelled'):
                self.cancelled(chooser, clicks)


class Places(unittest.TestCase):
    def test_a_drag_leaves_the_file_manager_at_the_side(self):
        ctx = SimpleNamespace(profile={'session': 'wayland'}, target=mock.Mock())
        ctx.target.capture_image.return_value.width = 1920
        self.assertEqual(shell_window._beside(ctx, {'x': 540, 'width': 900}, (780, 380), (1500, 220)), (1460, 380))
        self.assertEqual(shell_window._beside(ctx, {'x': 960, 'width': 960}, (1100, 380), (350, 220)), (940, 380))
        # put.gd's button is at the left: a drag that left at the right would cross the file manager again.
        self.assertEqual(shell_window._beside(ctx, {'x': 540, 'width': 900}, (780, 380), (350, 220)), (520, 380))
        # The button is where the screen has it: on a second monitor and with a scale that is another number than the window's own.
        self.assertEqual(shell_window._beside(ctx, {'x': 1400, 'width': 900, 'screen_x': 1280}, (300, 380), (620, 220)), (1040, 380))
        ctx.target.capture_image.return_value.width = 3840
        self.assertEqual(shell_window._beside(ctx, {'x': 540, 'width': 900, 'scale': 2}, (1500, 760), (700, 440)), (1060, 760))

    def test_a_button_without_a_size_is_none(self):
        ctx = mock.Mock(profile={'dialogs': {'portal_identity': {'pid': 7}}})
        ctx.accessible.return_value = [{'rect': [100, 40, 0, 0]}, {'rect': [100, 40, 80, 30]}]
        self.assertEqual(dialogs._portal_buttons(ctx, 'Close'), [{'rect': [100, 40, 80, 30]}])

    def test_kdes_folder_field_is_clicked_only_if_it_lacks_the_keyboard(self):
        for focused, clicks in ((False, 1), (True, 0)):
            ctx = mock.Mock(profile={'dialogs': {'portal_identity': {'pid': 7}}})
            ctx.accessible.return_value = [{'rect': [10, 20, 300, 30], 'text': '/home', 'states': {'focused': focused}}, {'rect': [10, 90, 300, 30], 'text': 'a filter'}]
            with mock.patch.object(dialogs, '_click_place') as click:
                dialogs._click_folder_field(ctx)
            self.assertEqual(click.call_count, clicks)


if __name__ == '__main__':
    unittest.main()
