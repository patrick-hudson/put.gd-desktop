"""The check of the desktop's own notification list, against a small model of a desktop that has one."""
import contextlib
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tests.desktop.test_surface_in_turn import Context  # noqa: E402
from tools.lab.map_suite import suite  # noqa: E402
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import in_turn, notice_list, tray  # noqa: E402

TITLE, BUTTON, SAVED = notice_list.TITLE, notice_list.BUTTON, notice_list.SAVED


class Desktop:
    """Its popup goes after some looks. The list keeps the notification unless it is told otherwise."""

    def __init__(self, test, red, server='plasmashell', **wrong):
        self.wrong, self.popup, self.list, self.open, self.answer, self.package, self.id = wrong, 0, None, False, False, None, 0
        folder = tempfile.TemporaryDirectory()
        test.addCleanup(folder.cleanup)
        self.ctx = ctx = Context(Path(folder.name) / 'run', red, names=('notification.kept-in-list',))
        ctx.profile, ctx.package = {'notification_server': server}, 'deb'
        ctx.wait, ctx.click_drawn, ctx.shell = self.wait, self.click, self.shell
        ctx.target = SimpleNamespace(key=lambda codes: setattr(self, 'open', False), capture_image=lambda head: None)
        ctx.notifications = lambda: [{'id': self.id, 'closed': None, 'timeout': 10000}] if self.id else []

    def wait(self, right, what, known=None, **more):
        for _ in range(3 if self.ctx.broken else 30):
            if value := right():
                self.ctx.proved.append(what)
                return value
        error = RecipeFailed('timeout: ' + what)
        error.expected, error.issue = True, known() if known else None
        raise error

    def send(self, ctx):
        self.id += 1
        ctx._notice, ctx._failed = {'id': self.id}, lambda: 'operation-%d' % self.id
        self.popup = 0 if self.wrong.get('no_popup') else 9
        self.list = None if self.wrong.get('not_kept') else [TITLE] if self.wrong.get('no_button') else [TITLE, BUTTON]

    def on_screen(self, ctx, *words, listed=False):
        shown = [TITLE] if self.popup else []
        if listed:
            shown = list(self.list or []) if self.open else []
        if self.answer:
            shown.append(SAVED)
        return {word: [10, 100 + 60 * at, 50, 12] for at, word in enumerate([TITLE, BUTTON, SAVED]) if word in words and word in shown}

    def popup_there(self, ctx):
        if self.popup and not self.ctx.broken and not self.wrong.get('stays'):
            self.popup -= 1
        return bool(self.popup)

    def click(self, x, y, head, still, button='left'):
        if button and not self.wrong.get('dead_button'):
            self.answer, self.package = True, None if self.wrong.get('no_package') else 'here'

    def shell(self, script):
        if 'CloseNotification' in script and not self.wrong.get('only_the_sender'):
            self.list = None
        if script.startswith('mv '):
            self.package = self.package and ('here' if script.endswith('/run/diagnostics') else 'away')
        return {'returncode': 0, 'stdout': '1 a.zip' if 'zipfile' in script and self.package == 'here' else '0'}

    def run(self):
        local = mock.Mock(side_effect=lambda *a, **k: contextlib.nullcontext('/run'))
        opened = lambda ctx: vars(self).update(open=True) or vars(ctx).update(_list_open=True)
        with mock.patch.multiple(tray, _earlier_banners_away=mock.DEFAULT, _local=local, _patch=mock.DEFAULT, _clipboard=mock.DEFAULT,
                                 _shell=lambda ctx, script: self.shell(script), _frame=lambda ctx, label: ctx.frame(label)), \
                mock.patch.multiple(notice_list, _send=self.send, _on_screen=self.on_screen, _popup=self.popup_there, _open_list=opened,
                                    _pointer_rests=mock.DEFAULT), \
                mock.patch.object(notice_list, 'time'), mock.patch.object(in_turn, 'write_json', lambda path, value, redactor: path.write_text(str(value))):
            notice_list.kept_in_the_list(self.ctx)


class TheList(unittest.TestCase):
    def test_it_passes_when_the_list_keeps_it_and_says_what_is_wrong_when_not(self):
        Desktop(self, False).run()
        for wrong, words in (({'no_popup': True}, 'comes up on the screen'), ({'stays': True}, 'goes by itself'), ({'not_kept': True}, 'the list has the notification with its button'),
                             ({'no_button': True}, 'has the notification with its button'), ({'dead_button': True}, 'put.gd says Diagnostics saved'),
                             ({'no_package': True}, 'the package about this upload')):
            words = words.replace('the list has', "the desktop's list has")
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                Desktop(self, False, **wrong).run()

    def test_only_the_appimage_on_plasma_has_the_known_fault(self):
        for server, package, wrong, issue in (('plasmashell', 'appimage', 'not_kept', 3941), ('plasmashell', 'deb', 'not_kept', None),
                                              ('gnome-shell', 'appimage', 'not_kept', None), ('plasmashell', 'appimage', 'no_button', None)):
            with self.subTest(server=server, package=package, wrong=wrong), self.assertRaises(RecipeFailed) as failed:
                desk = Desktop(self, False, server, **{wrong: True})
                desk.ctx.package = package
                desk.run()
            self.assertEqual(failed.exception.issue, issue)

    def test_on_purpose_each_of_the_five_is_missed(self):
        for server in 'plasmashell', 'gnome-shell':
            with self.assertRaisesRegex(RecipeFailed, '^5 broken in turn'):
                Desktop(self, True, server).run()

    def test_on_purpose_it_stops_where_the_notification_cannot_be_closed(self):
        with self.assertRaisesRegex(RecipeBlocked, 'nobody but put.gd'):
            Desktop(self, True, only_the_sender=True).run()

    def test_a_desktop_whose_popup_stays_is_left_alone(self):
        with self.assertRaisesRegex(RecipeBlocked, 'stays until it is used'):
            Desktop(self, False, 'cinnamon').run()
        self.assertTrue(suite.parked('notice_list.kept_in_the_list', 'mint-cinnamon-x11', 'physical'))
        self.assertIsNone(suite.parked('notice_list.kept_in_the_list', 'debian-kde-wayland', 'guest'))

    def test_without_a_bell_in_the_tray_it_is_opened_from_the_hidden_icons(self):
        """Kubuntu on 24 December 2026: nothing was unread, so the bell stood behind the arrow."""
        def node(name, x):
            return {'application': 'plasmashell', 'name': name, 'role': 'push button', 'rect': [x, 1034, 22, 32]}

        def read(ctx, image, **way):
            line = lambda text, y: {'text': text, 'rect': [20, y, 200, 14], 'words': [(word, [20 + 60 * at, y, 50, 14]) for at, word in enumerate(text.split())]}
            return [line('Status and Notifications', 10), line('Notifications Vaults', 60), line('Power Management', 190)]
        for unread in False, True:
            with self.subTest(unread=unread):
                ctx, clicks = Desktop(self, False).ctx, []
                ctx.target.capture_image = lambda head: SimpleNamespace(size=(1920, 1080), crop=lambda box: None)
                ctx.accessible = lambda query: ([node('Show hidden icons', 1750)] if 'icons' in query['name'] else [node('Notifications', 1700)] * unread)
                ctx.click_accessible, ctx.note = lambda query: clicks.append(query['name']), lambda words: None
                ctx.click_drawn = lambda x, y, head, still, button='left': clicks.append((x, y))
                with mock.patch.object(tray, '_frame'), mock.patch.object(tray, '_ocr', read), mock.patch.object(notice_list, '_pointer_rests'), \
                        mock.patch.object(notice_list, 'time'):
                    notice_list._open_list(ctx)
                self.assertEqual(clicks, ['Notifications'] if unread else ['Show hidden icons', (1920 - 560 + 45, 270 + 67)])
                self.assertTrue(ctx._list_open)

    def test_a_light_word_on_a_marked_row_is_read_as_a_dark_one(self):
        """Kubuntu on 24 December 2026: Plasma marked the bell among the hidden icons in blue, and only the picture with light and dark swapped had its word."""
        from PIL import Image

        def read(ctx, picture, **way):
            margin = picture.width - 560
            line = lambda text, y: {'text': text, 'rect': [44 + margin // 2, y + margin // 2, 200, 14], 'words': [(text, [44 + margin // 2, y + margin // 2, 77, 14])]}
            return [line('Vaults', 373), *([line('Notifications', 373), line(TITLE, 400)] if picture.convert('L').getpixel((0, 0)) > 128 else [])]
        ctx, screen = Desktop(self, False).ctx, Image.new('RGB', (1920, 1080), (42, 46, 50))
        with mock.patch.object(tray, '_ocr', read):
            self.assertEqual(notice_list._drawn_bell(ctx, screen), [1920 - 560 + 44, 270 + 373, 77, 14])
            self.assertEqual(notice_list._read(ctx, screen, [TITLE], listed=True)[TITLE][:2], [1920 - 560 + 44, 270 + 400])
            self.assertEqual(notice_list._read(ctx, screen, [TITLE]), {})

    def test_a_tray_that_plasma_draws_anew_is_looked_at_again_before_the_click(self):
        """Debian and Kubuntu on 24 December 2026: the bell changed as the popup went, and the driver withheld the click."""
        redrawn, covered = ("desktop input is obscured by %r" % words for words in (notice_list.REDRAWN, 'Another window'))
        for refusals, places, ends in (([redrawn], [1700, 1722], None), ([redrawn] * 3, [1700] * 3, notice_list.REDRAWN), ([covered], [1700], 'Another window')):
            with self.subTest(refusals=refusals):
                ctx, clicks, seen, left = Desktop(self, False).ctx, [], iter(places), iter(refusals)
                bell = lambda ctx: {'application': 'plasmashell', 'name': 'Notifications', 'role': 'push button', 'rect': [next(seen), 1034, 22, 32]}

                def click(query):
                    if words := next(left, None):
                        raise DriverFailed(words)
                    clicks.append(query['within'][0])
                ctx.click_accessible, ctx.note = click, lambda words: None
                with mock.patch.multiple(notice_list, _bell=bell, _pointer_rests=mock.DEFAULT, time=mock.DEFAULT), mock.patch.object(tray, '_frame'):
                    if ends:
                        with self.assertRaisesRegex(DriverFailed, ends):
                            notice_list._open_list(ctx)
                    else:
                        notice_list._open_list(ctx)
                self.assertEqual(clicks, [] if ends else [1722])


if __name__ == '__main__':
    unittest.main()
