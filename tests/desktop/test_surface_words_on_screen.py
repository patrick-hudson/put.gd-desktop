"""Three checks that read put.gd's own words off the screen, here with a made-up put.gd: each passes when it is right and says no when it is not."""
import contextlib
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tests.desktop.test_surface_in_turn import Context  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import albums, destinations, history, in_turn, settings_effects, tray  # noqa: E402


class WordsOffTheScreen(unittest.TestCase):
    def test_a_letter_may_be_misread_but_no_number_and_no_word_may_be_missing(self):
        asked = 'Remove "Surface destination 2" from Destinations?'
        for read, right in (('Remove “Surface destination 2” from Destinations?', True), ('x Rernove', False), ('', False),
                            ('Remove "Surface destlnation 2" from Destinations? |', True), ('Remove "Surface destination 1" from Destinations?', False),
                            ('Remove "Surface destination" from Destinations?', False)):
            self.assertIs(history._has_words(read, asked), right, read)
        self.assertTrue(history._has_words('This album isn’t encrypted.', "This album isn't encrypted."))
        self.assertFalse(history._has_words('secret.png was uploaded encrypted.', 'drive.png was uploaded encrypted.'))

    def test_a_label_that_is_not_there_says_nothing(self):
        shown, moved = [], mock.Mock()
        ctx = SimpleNamespace(geometry=lambda window: {'pid': 7, 'x': 100, 'y': 50, 'width': 400, 'height': 300, 'screen_x': 60}, accessible=lambda query: shown,
                              profile={}, focus=mock.Mock(), hover=moved, _dimensions=lambda head: (1000, 600))
        with mock.patch.object(history, '_drawn_words', return_value='as drawn') as drawn:
            self.assertEqual(history._label_drawn(ctx, 'album', 'Encrypted*'), '')
            moved.assert_not_called()
            shown.append({'rect': [120, 60, 200, 20]})
            self.assertEqual(history._label_drawn(ctx, 'album', 'Encrypted*'), 'as drawn')
            moved.assert_called_once_with(52, 338, head=0)      # the corner of the window: the pointer would lie on the words
            drawn.assert_called_once_with(ctx, 'album', {'name': 'Encrypted*', 'role': 'label'}, 6)

    def drawn(self, rect, **box):
        """What is read of a label at RECT, with the real look for it and a tesseract that always reads something."""
        def accessible(query):
            x, y, w, h = query.get('within', (-5000, -5000, 10000, 10000))
            middle = rect[0] + rect[2] / 2, rect[1] + rect[3] / 2
            return [{'rect': rect}] if x <= middle[0] < x + w and y <= middle[1] < y + h else []

        def wait(look, what):
            if not (value := look()):
                raise RecipeFailed('timeout: ' + what)
            return value

        def blocked(reason, issue=None):
            raise RecipeBlocked(reason)
        box = {'pid': 7, 'x': 0, 'y': 0, 'width': 600, 'height': 380, **box}
        ctx = SimpleNamespace(geometry=lambda window: box, accessible=accessible, wait=wait, blocked=blocked, profile={}, focus=mock.Mock(), hover=mock.Mock(),
                              _dimensions=lambda head: (1000, 600), target=SimpleNamespace(capture_image=lambda head: Image.new('L', (1000, 600), 255)))
        with mock.patch.object(tray, '_ocr', lambda *_: [{'text': 'words'}]):
            return history._label_drawn(ctx, 'settings', 'Local copies')

    def test_a_label_out_of_view_says_nothing_and_does_not_stop_the_check(self):
        """A page that put.gd didn't scroll to the label is put.gd's failure, and not a check that couldn't run."""
        self.assertEqual(self.drawn([100, 40, 200, 20]), 'words')
        self.assertEqual(self.drawn([100, 700, 200, 20]), '')

    def test_a_label_that_is_partly_outside_is_not_read(self):
        """What lies beside the window, or black beyond the edge of the screen, would be read with it."""
        for rect in ([-10, 40, 200, 20], [100, -5, 200, 20], [450, 40, 200, 20], [100, 370, 200, 20]):
            self.assertEqual(self.drawn(rect), '', rect)
        moved = dict(x=700, y=300)      # a window that goes on beyond the right and the lower edge of the screen
        self.assertEqual(self.drawn([750, 340, 200, 20], **moved), 'words')
        for rect in ([850, 340, 200, 20], [750, 590, 200, 20]):
            self.assertEqual(self.drawn(rect, **moved), '', rect)
        # At 150 percent the screen is 666 wide and 400 high in the window's own measure.
        self.assertEqual(self.drawn([450, 340, 200, 20], scale=1.5, width=900), 'words')
        self.assertEqual(self.drawn([500, 340, 200, 20], scale=1.5, width=900), '')

    def test_the_whole_label_is_read_at_any_scale_and_on_any_screen(self):
        """At 150 percent half of each word was cut off, and a window on the second screen was looked for on the first."""
        for session, scale, head, edges in (('wayland', 1, 0, (100, 40, 300, 60)), ('wayland', 1.5, 0, (150, 60, 450, 90)),
                                            ('wayland', 1.5, 1, (150, 60, 450, 90)), ('x11', 1.5, 0, (100, 40, 300, 60))):
            for paper, ink in ((255, 0), (0, 255)):
                # The label alone is filled with INK's stripes, so a crop that is too small, too large or beside it has another share of them.
                screens = [Image.new('L', (1000, 600), 128) for _ in range(2)]
                draw = ImageDraw.Draw(screens[head])
                draw.rectangle((edges[0], edges[1], edges[2] - 1, edges[3] - 1), fill=paper)
                draw.rectangle((edges[0], edges[1], edges[0] + 4, edges[3] - 1), fill=ink)
                draw.rectangle((edges[2] - 5, edges[1], edges[2] - 1, edges[3] - 1), fill=ink)
                left = 2000 * head
                box = {'x': left, 'y': 0, 'width': 600, 'height': 380, 'screen_x': left, 'screen_y': 0, 'scale': scale, 'head': head}
                ctx = SimpleNamespace(profile={'session': session}, target=SimpleNamespace(capture_image=lambda number: screens[number]))
                node, seen = {'rect': [left + 100, 40, 200, 20]}, []
                with mock.patch.object(history, '_window_node', lambda *_: (box, node, history._node_point(ctx, box, node))), \
                        mock.patch.object(tray, '_ocr', lambda ctx, page, layout: seen.append(page) or []):
                    history._drawn_words(ctx, 'album', 'any', 6)
                wide, high = edges[2] - edges[0], edges[3] - edges[1]
                self.assertEqual(seen[0].size, ((wide + 40) * 2, (high + 40) * 2), (session, scale, head))
                inside = seen[0].resize((wide + 40, high + 40), Image.NEAREST).crop((20, 20, 20 + wide, 20 + high))
                self.assertEqual([inside.getpixel((x, high // 2)) for x in (1, wide // 2, wide - 2)], [0, 255, 0], (session, scale, head, paper))


class Checks(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        for patched in (mock.patch.object(in_turn, 'write_json', lambda path, value, redactor: path.write_text(str(value))),
                        mock.patch.object(in_turn.time, 'sleep')):
            patched.start()
            self.addCleanup(patched.stop)

    def context(self, red, name):
        ctx = Context(self.folder / str(len(list(self.folder.iterdir()))), red, names=(name,))
        ctx.frame = lambda label, window=None, frame=ctx.frame: frame(label)
        ctx.focus = ctx.keys = lambda *_: None

        def wait(look, what, timeout=None):
            if not (value := look()):
                error = RecipeFailed('timeout: ' + what)
                error.expected = True
                raise error
            ctx.proved.append(what)
            return value
        ctx.wait = wait
        return ctx

    def destinations(self, check, red, name, **wrong):
        """A Destinations page with a question and a menu. WRONG says what this put.gd does badly."""
        app = {'document': {'profiles': [], 'theme': 'dark'}, 'chosen': 0, 'question': None, 'menu': False, 'page': None}
        profiles = lambda: app['document']['profiles']

        def opened(ctx, count=1):
            app['document']['profiles'] = [{'label': 'Surface destination %d' % (n + 1)} for n in range(count)]
            return None, list(profiles())

        def click(ctx, control, window='destinations'):
            if control == 'text:Remove destination…':
                app['question'] = wrong.get('asks_about', app['chosen'])
            elif control == 'text:Cancel':
                if wrong.get('cancel_removes'):
                    app['document'] = dict(app['document'], profiles=profiles()[1:])
                app['question'] = None
            elif control == 'confirmDiscard':
                kept = [p for n, p in enumerate(profiles()) if n != app['chosen'] and not (wrong.get('removes_two') and n == 0)]
                app['document'], app['question'] = dict(app['document'], profiles=kept), None
                if wrong.get('changes_theme'):
                    app['document']['theme'] = 'light'

        def drawn(ctx, window, words, role='label'):
            if window == 'settings':
                return app['page'] or ''
            if words == wrong.get('lacks'):
                return ''
            if app['question'] is not None and window == 'confirmDestinationRemove':
                return 'Remove "%s" from Destinations?' % profiles()[app['question']]['label']
            return words if window == 'destinations' and not profiles() and not wrong.get('says_nothing') else ''

        def add(ctx, window, query):
            if query == {'name': 'Local copy settings'}:
                app['page'] = 'Local copies' if not wrong.get('stays_there') else None
                return
            self.assertEqual(query, {'name': 'Add destination'})
            app['menu'] = not wrong.get('no_menu')
        ctx = self.context(red, name)
        ctx.geometry = lambda window: {'pid': 7}
        ctx.accessible = lambda query: [{}] if app['menu'] else []
        listed = lambda ctx: [{'name': p['label'] + '\nReady'} for p in profiles()][wrong.get('list_lacks', 0):]
        with mock.patch.multiple(destinations, _open=opened, _click=click, _get=lambda ctx: {'document': app['document']}, _rows=listed,
                                 _patch=lambda ctx, patch: app.update(document={**app['document'], **patch}),
                                 _selected=lambda ctx, index: app.update(chosen=index), _confirmation_capture=mock.Mock(), _confirmation_frame=mock.Mock(),
                                 _accessible=lambda ctx, control: {'text': profiles()[app['chosen']]['label']}, _frame=mock.Mock(),
                                 _saved=lambda ctx, right, what: ctx.expect(right(app['document']), what)), \
                mock.patch.multiple(history, _label_drawn=drawn, _click_window_node=add):
            check(ctx)
        return ctx

    def test_the_question_about_removing_a_destination(self):
        run = lambda red=False, **wrong: self.destinations(destinations.remove_question, red, 'confirm.remove-destination', **wrong)
        run()
        for wrong, words in (({'asks_about': 0}, 'the question names'), ({'cancel_removes': True}, 'Cancel keeps'), ({'removes_two': True}, 'nothing else'),
                             ({'changes_theme': True}, 'nothing else'), ({'list_lacks': 1}, 'Cancel keeps')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                run(**wrong)
        with self.assertRaisesRegex(RecipeFailed, '^3 broken in turn, each one missed: the question names .*; Cancel keeps .*; Remove destination removes'):
            run(True)

    def test_the_page_without_a_destination(self):
        run = lambda red=False, **wrong: self.destinations(destinations.none_left, red, 'destinations.empty', **wrong)
        run()
        for wrong, words in (({'says_nothing': True}, 'the page asks where'), ({'no_menu': True}, 'opens the list of services'),
                             ({'lacks': 'Local copy settings'}, 'the page asks where'), ({'stays_there': True}, 'about local copies')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                run(**wrong)
        with self.assertRaisesRegex(RecipeFailed, '^3 broken in turn, each one missed: without a destination .*; Add destination on this page .*; Local copy settings'):
            run(True)

    def album(self, red, **wrong):
        """An album window over a made-up History; the script that marks an upload as one to Proton Drive is the real one."""
        ctx, app = self.context(red, 'page.privacy-warning'), {'rows': [], 'encrypt': None}
        data = self.folder / ('data%d' % len(list(self.folder.iterdir())))
        (data / 'putgd').mkdir(parents=True)
        base = data / 'putgd/history.sqlite'
        with contextlib.closing(sqlite3.connect(base)) as db, db:
            for table in ('operations', 'history', 'item_state'):
                db.execute('CREATE TABLE ' + table + ' (id TEXT PRIMARY KEY, data BLOB)')

        def records():
            with contextlib.closing(sqlite3.connect(base)) as db:
                return {key: json.loads(value) for key, value in db.execute('SELECT id, data FROM history')}

        def uploaded(ctx, items, service, encrypt=False):
            for item in items:
                item['id'] = 'h%d' % (len(records()) + 1)
                with contextlib.closing(sqlite3.connect(base)) as db, db:
                    db.execute('INSERT INTO history VALUES (?, ?)', (item['id'], json.dumps(
                        {'name': item['name'], 'encrypted': encrypt, 'receipt': {'destination': {'providerId': 's3'}}}).encode()))
            return items

        def note():
            rows = [records()[key] for key in app['rows']]
            proton = [r['name'] for r in rows if r['receipt']['destination']['providerId'] == 'proton-drive' and not wrong.get('forgets_proton')]
            secret = [r['name'] for r in rows if r['encrypted'] and not wrong.get('forgets_encrypted')]
            if app['encrypt'] and not wrong.get('warns_always'):
                return 'Encrypted. Only someone with the full link can open it.'
            return ' '.join(["This album isn't encrypted. Anyone with the link can open it."] + [n + ' was uploaded encrypted.' for n in secret]
                            + [n + ' was uploaded to Proton Drive.' for n in proton])

        def call(method, params=None):
            if method == 'page.addToDraft':
                app.update(rows=params['historyIds'], encrypt=True)
            return {'operationsReady': True, 'operationId': 'o1'}

        def script(ctx, code, *arguments):
            return subprocess.run([sys.executable, '-c', code, *arguments], capture_output=True, text=True, check=True).stdout
        ctx.call = call
        ctx.click = lambda control, window: app.update(encrypt=not app['encrypt'])
        ctx._fixture_manager = SimpleNamespace(scope=SimpleNamespace(restart=lambda environment, before: before()))
        written = []

        def write(path, data):
            self.assertNotIn(path, written)     # the real one writes no file twice (Aurora, 2026-12-24)
            written.append(path)

        @contextlib.contextmanager
        def lane(ctx):
            try:
                yield SimpleNamespace(root='/r', write=write)
            except RecipeFailed as failure:
                albums.text.stopped_early(ctx, failure)      # as the real one does
                raise
        with mock.patch.object(albums.text, 'lane', lane), mock.patch.object(albums.time, 'sleep'), \
                mock.patch.multiple(albums, server=mock.Mock(), tested=mock.Mock(), in_history=uploaded, open_album=mock.Mock(), throw_away=mock.Mock(),
                                    composer=lambda ctx: {'rows': app['rows'], 'encrypt': {'checked': app['encrypt']}},
                                    saved_draft=lambda ctx, right, what: ctx.expect(right(app), what), says=lambda ctx, words, window: words in note()), \
                mock.patch.multiple(settings_effects, _script=script, _data=lambda ctx: str(data)), \
                mock.patch.object(history, '_label_drawn', lambda ctx, window, words: note() if note().startswith(words.rstrip('*')) else ''):
            albums.private_elsewhere(ctx)
        return records()

    def test_the_warning_about_what_was_private_elsewhere(self):
        kept = self.album(False)
        self.assertEqual([(r['name'], r['encrypted'], r['receipt']['destination']['providerId']) for r in kept.values()],
                         [('secret.png', True, 's3'), ('drive.png', False, 'proton-drive')])
        for wrong, words in (('forgets_encrypted', 'uploaded encrypted'), ('forgets_proton', 'uploaded to Proton Drive'), ('warns_always', 'the warning is gone')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                self.album(False, **{wrong: True})
        with self.assertRaisesRegex(RecipeFailed, '^3 broken in turn, each one missed: .*encrypted; .*Proton Drive; with Encrypt on'):
            self.album(True)

    def test_a_failure_run_of_a_put_gd_that_is_wrong_proves_nothing(self):
        with self.assertRaises(RecipeBlocked):
            self.album(True, forgets_proton=True)


if __name__ == '__main__':
    unittest.main()
