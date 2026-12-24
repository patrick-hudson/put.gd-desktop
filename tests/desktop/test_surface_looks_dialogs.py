"""Checks that looked at the wrong thing on one desktop: where they look now (file dialogs and windows, 2026-12-23)."""
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, Stopped  # noqa: E402
from tools.lab.surface_driver.catalog import image_modules  # noqa: E402
from tools.lab.surface_driver.profiles import load_profile  # noqa: E402
from tools.lab.surface_driver.recipes import dialogs, outcomes, shell_window  # noqa: E402


class NameThatDidNotArrive(unittest.TestCase):
    def test_it_is_counted_but_not_shown(self):
        ctx = mock.Mock()
        ctx.wait.side_effect = [True, RecipeFailed('timeout: the text')]
        with mock.patch.object(dialogs, '_review_filename', return_value={'text': '/private/ouput'}), self.assertRaises(RecipeFailed):
            dialogs._type_review_filename(ctx, '/private/output', 'Save a copy')
        said = ctx.note.call_args.args[0]
        self.assertEqual(said, 'the filename field has 14 characters; 15 were typed, and the first 11 are the same')
        self.assertEqual(ctx.type_text.call_count, 1)
        # A guest that is gone by then hides that no more.
        ctx = mock.Mock()
        ctx.wait.side_effect = [True, RecipeFailed('timeout: the text')]
        with mock.patch.object(dialogs, '_review_filename', side_effect=RecipeBlocked('no answer')), mock.patch.object(dialogs, '_frame', side_effect=RecipeBlocked('no answer')), \
                self.assertRaisesRegex(RecipeFailed, 'timeout: the text'):
            dialogs._type_review_filename(ctx, '/private/output', 'Save a copy')
        self.assertEqual(ctx.note.call_count, 2)

    def test_a_sign_that_was_not_taken_away_is_said(self):
        """The real NixOS desktop, 2026-12-24: the folder was typed with a "!" in front, and without it the field never had the right text."""
        for has, said in (('!/private/out', ['the filename field has 13 characters; 12 should be left without the "!", and the first 0 are the same', 'it begins with "!"']),
                          ('/private/ou', ['the filename field has 11 characters; 12 should be left without the "!", and the first 11 are the same']),
                          (None, ['no focused filename field'])):
            ctx = mock.Mock(evidence=None)
            ctx.shell.return_value = {'returncode': 0}
            ctx.wait.side_effect = [True, True, RecipeFailed('timeout: the folder')]
            with self.subTest(has=has), mock.patch.object(dialogs, '_review_filename', return_value=has and {'text': has}), \
                    mock.patch.object(dialogs, '_frame') as frame, self.assertRaisesRegex(RecipeFailed, 'timeout: the folder'):
                dialogs._enter_review_path(ctx, Path('/private/out/clip.mp4'), 'Save a copy')
            self.assertEqual([call.args[0] for call in ctx.note.call_args_list], said)
            frame.assert_called_once_with(ctx, 'filename-differs', 'fallback')
            self.assertEqual(ctx.keys.call_args_list, [mock.call('Ctrl+A'), mock.call('Home', 'Delete')])   # pressed once only
            ctx.click.assert_not_called()

    def test_a_deadline_is_no_verdict_on_the_desktops_dialog(self):
        for step in (lambda ctx: dialogs._left_the_path_field(ctx, 'folder'), dialogs._click_name_field):
            for error, ends in ((RecipeFailed('timeout'), RecipeBlocked), (DriverFailed('recipe deadline exceeded'), DriverFailed)):
                ctx = mock.Mock(profile={'dialogs': {'portal_identity': {'pid': 1}}})
                ctx.wait.side_effect, ctx.blocked.side_effect = error, RecipeBlocked('blocked')
                with self.assertRaises(ends):
                    step(ctx)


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

    def test_folios_file_is_read_off_the_screen_and_the_drag_leaves_at_the_side(self):
        """Omarchy: Folio tells other programs no file. With put.gd's window beside it, the drag goes out between the two."""
        manager = load_profile('omarchy-hyprland-wayland')['file_manager']
        box, ctx = {'x': 966, 'y': 38, 'width': 943, 'height': 1030}, mock.Mock(profile={'session': 'wayland'})
        ctx.target.capture_image.return_value.width = 1920
        with mock.patch.object(outcomes, '_drawn_file', return_value=(box, (1300, 130))) as read:
            self.assertEqual(shell_window._file(ctx, 'scope', 'role', 'dropped.png', manager, (300, 90)), (box, (1300, 130), [(946, 130)]))
        read.assert_called_once_with(ctx, 'scope', 'role', 'dropped.png', manager)
        ctx.accessible.assert_not_called()

    def test_the_pictures_preview_is_not_read_as_letters_of_its_name(self):
        """Folio draws the preview beside the name. The old picture's was read as part of it: "waljdropped.png"."""
        Image, ImageChops, _ = image_modules()
        picture, _ = shell_window._picture()
        for part in (picture, picture.crop((60, 0, 260, 200))):
            for size in ((20, 20), (20, 13)):
                for scaling in (Image.Resampling.NEAREST, Image.Resampling.BILINEAR, Image.Resampling.BICUBIC, Image.Resampling.BOX):
                    window = Image.new('RGB', (200, 60), (26, 27, 38))
                    window.paste(part.resize(size, scaling), (20, 20))
                    for curve in outcomes._DARK_FILE_CURVES:
                        read, dark = outcomes._prepare_drawn_file(window, dark_curve=curve)
                        self.assertTrue(dark)
                        self.assertGreaterEqual(read.getextrema()[0], 230, (size, scaling, curve))      # 255 is empty, 0 is a letter
        # It still tells every other picture apart: bright and dark in each colour, and no pixel row or column like the next.
        self.assertTrue(all(low <= 40 and high >= 200 for low, high in picture.getextrema()))
        for x, y in ((1, 0), (0, 1)):
            moved = ImageChops.difference(picture.crop((0, 0, 319, 199)), picture.crop((x, y, 319 + x, 199 + y)))
            self.assertGreater(max(high for _, high in moved.getextrema()), 100)

    def test_a_name_that_is_not_read_leaves_a_picture_of_the_file_manager(self):
        manager = load_profile('omarchy-hyprland-wayland')['file_manager']
        for error, frames in ((RecipeFailed('timeout: the file is visible in folio'), 1), (Stopped('the run was stopped'), 0)):
            for frame in (None, RecipeBlocked('no answer')):
                ctx = mock.Mock(profile={'session': 'wayland'})
                ctx.frame.side_effect = frame
                with mock.patch.object(outcomes, '_drawn_file', side_effect=error), self.assertRaises(type(error)) as raised:
                    shell_window._file(ctx, 'scope', 'role', 'dropped.png', manager, (300, 90))
                self.assertIs(raised.exception, error)
                self.assertEqual(ctx.frame.call_count, frames)

    def test_other_file_managers_are_asked_where_the_file_is(self):
        nodes = [{'rect': [980, 120, 900, 32]}, {'rect': [1000, 124, 90, 20]}]
        for desktop, way in (('kubuntu-kde-wayland', []), ('ubuntu-gnome-wayland', [(940, 134)])):
            ctx = mock.Mock(profile={'session': 'wayland'}, wait=lambda look, *_, **__: look())
            ctx.accessible.return_value, ctx.geometry.return_value = nodes, {'x': 960, 'y': 38, 'width': 940}
            ctx.target.capture_image.return_value.width = 1920
            self.assertEqual(shell_window._file(ctx, 'scope', 'role', 'dropped.png', load_profile(desktop)['file_manager'], (300, 90))[1:], ((1040, 134), way))

    def test_a_button_without_a_size_is_none(self):
        ctx = mock.Mock(profile={'dialogs': {'portal_identity': {'pid': 7}}})
        ctx.accessible.return_value = [{'rect': [100, 40, 0, 0]}, {'rect': [100, 40, 80, 30]}]
        self.assertEqual(dialogs._portal_buttons(ctx, 'Close'), [{'rect': [100, 40, 80, 30]}])

    def test_the_file_manager_is_closed_by_the_desktop_where_no_key_does_it(self):
        """NixOS's Hyprland has no Alt+F4: the file manager stayed open (#3430)."""
        for kind, wanted in (('hyprctl', []), (None, ['Alt+F4'])):
            open_, pressed, sent = [True], [], []
            shell = lambda command: (sent.append(command), open_.clear(), {'returncode': 0, 'stdout': '', 'stderr': ''})[-1]
            ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, windows=lambda query: list(open_), geometry=lambda role: {'window_id': '0xabc'}, shell=shell,
                                  focus=lambda role, raise_window: None, keys=lambda key: (pressed.append(key), open_.clear()),
                                  expect=lambda right, what: self.assertTrue(right, what), wait=lambda right, what, timeout: self.assertTrue(right(), what))
            shell_window._close_manager(ctx, 'drop-file-manager', 'pictures-1')
            self.assertEqual((pressed, bool(sent)), (wanted, not wanted))
            if sent:
                self.assertIn('hl.dsp.window.close({window="address:0xabc"})', sent[0])
            shell_window._close_manager(ctx, 'drop-file-manager', 'pictures-1')     # nothing is open any more
            self.assertEqual(len(pressed) + len(sent), 1)

    def test_kdes_folder_field_is_clicked_only_if_it_lacks_the_keyboard(self):
        for focused, clicks in ((False, 1), (True, 0)):
            ctx = mock.Mock(profile={'dialogs': {'portal_identity': {'pid': 7}}})
            ctx.accessible.return_value = [{'rect': [10, 20, 300, 30], 'text': '/home', 'states': {'focused': focused}}, {'rect': [10, 90, 300, 30], 'text': 'a filter'}]
            with mock.patch.object(dialogs, '_click_place') as click:
                dialogs._click_folder_field(ctx)
            self.assertEqual(click.call_count, clicks)


class TheWindowIsClosedAsThisDesktopDoesIt(unittest.TestCase):
    """NixOS's Hyprland guest, 2026-12-23: Super+Up and Alt+F4 are bound to nothing there. The window stayed, and so did its size."""
    def closes(self, profile, resized=True):
        did, size = [], [1700, 980]

        def command(ctx, call, older):
            did.append(older)
            if resized and older.startswith('resize'):
                size[:] = [1580, 900]

        def wait(look, words, timeout=None):
            if not look():
                raise RecipeFailed(words)
        ctx = SimpleNamespace(profile=profile, geometry=lambda role: {'window_id': '0xa1'}, wait=wait, key_drawn=lambda key, head, drawn: did.append(key))
        with mock.patch.object(shell_window.editor, '_hyprland', command), \
                mock.patch.object(shell_window.editor, '_all_windows', lambda ctx: [{'address': '0xb2', 'size': [1, 1]}, {'address': '0xa1', 'size': list(size)}]):
            for step in shell_window._closes(ctx):
                step()
        return did

    def test_by_its_own_commands_on_hyprland_and_by_its_keys_elsewhere(self):
        hyprland = {'compositor': {'kind': 'hyprctl'}}
        self.assertEqual(self.closes(hyprland), ['setfloating address:0xa1', 'resizewindowpixel exact 1580 900,address:0xa1', 'closewindow address:0xa1'])
        with self.assertRaisesRegex(RecipeFailed, 'has another size'):
            self.closes(hyprland, resized=False)
        self.assertEqual(self.closes({'compositor': {'kind': 'kwin-script'}}), ['Super+Up', 'Alt+F4'])
        self.assertEqual(self.closes({'notification_server': 'cinnamon'}), ['Alt+F10', 'Alt+F4'])


if __name__ == '__main__':
    unittest.main()
