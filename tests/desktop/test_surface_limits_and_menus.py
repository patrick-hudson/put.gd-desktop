"""The bar after a chosen area, the limit above Upload, and a shortcut over the open tray menu: what these checks accept, and what they don't."""
from contextlib import nullcontext
from pathlib import Path
import sys
import tempfile
import tomllib
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tests.desktop.test_surface_in_turn import Context  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import area_to_bar, in_turn, menu_shortcut, upload_limit  # noqa: E402

SIZE = 35_777_216       # 34.12 MB


def said(section, name, **values):
    """put.gd's own words, from the catalog."""
    text = tomllib.loads((ROOT / 'src/strings/en' / (section + '.toml')).read_text(encoding='utf-8'))
    for part in name.split('.'):
        text = text[part]
    text = text['text']
    for key, value in values.items():
        text = text.replace('%%{%s}' % key, str(value))
    return text


class TheLimit(unittest.TestCase):
    def words(self, size='34.12 MB', limit='20 MB', extension='gif', how='subject_is'):
        return (said('core', 'core.destination_rules.' + how, subject=said('record', 'record.review_window.clip'), size=size) + ' '
                + said('core', 'core.destination_rules.accepts_type', destination='Catbox', extension=extension, limit=limit)
                + ' Trim it or use a smaller format.')

    def test_the_size_of_the_file_and_the_limit_are_what_counts(self):
        right = lambda words: upload_limit.says_size(words, SIZE)
        self.assertTrue(right(self.words()))
        self.assertTrue(right(self.words(size='3412 MB')))      # a full stop that the reader lost
        for wrong in (self.words(size='34.13 MB'), self.words(limit='200 MB'), self.words(extension='mp4'), self.words(how='subject_may_be'), ''):
            with self.subTest(wrong):
                self.assertFalse(right(wrong))

    def test_a_size_is_written_as_put_gd_writes_it(self):
        self.assertEqual([upload_limit.amount(n * upload_limit.MB) for n in (20, 20.5, 34.119)], ['20', '20.5', '34.12'])

    def test_a_refused_type_is_read_in_put_gds_own_words(self):
        words = lambda extension: said('core', 'core.destination_rules.refuses_type', destination='Images only', extension=extension)
        self.assertTrue(upload_limit.says_type(words('mp4')))
        self.assertFalse(upload_limit.says_type(words('gif')))

    def test_the_words_have_to_stand_above_the_button(self):
        line = lambda text, y: {'text': text, 'rect': [0, y, 90, 12]}
        right = lambda words: upload_limit.says_size(words, SIZE)
        said_at = lambda y: [line('Review recording', 0), line(self.words(), y), line('Upload', 300)]
        self.assertTrue(upload_limit.above_upload(said_at(250), right)[0])
        self.assertFalse(upload_limit.above_upload(said_at(350), right)[0])
        self.assertFalse(upload_limit.above_upload([line('Upload', 300)], right)[0])


class TheBar(unittest.TestCase):
    def test_the_size_on_the_bar(self):
        words = 'Ready to record ' + said('record', 'record.record_session.region_width_height', width=960, height=540) + ' System audio MP4 (H.264)'
        self.assertEqual(area_to_bar.sizes(words), [[960, 540]])
        self.assertEqual(area_to_bar.sizes('Region 960 x 540'), [[960, 540]])
        self.assertEqual(area_to_bar.sizes('Ready to record'), [])


class Desktop(Context):
    """A screen with a tray menu, and a put.gd that saves an area of it or all of it. STAYS: no shortcut closes the menu. ALWAYS: every one does."""

    def __init__(self, out, red, stays=False, always=False):
        super().__init__(out, red, names=('shortcut.closes-tray-menu',))
        self.menu, self.stays, self.always, self.saved, self.operations = False, stays, always, None, []
        self.review, self.banner = None, 1      # put.gd's own, from before the check
        self.target = SimpleNamespace(key=self.key)

    def looks(self):
        screen = Image.new('RGB', (400, 300), (30, 60, 90))
        if self.banner:
            screen.paste((20, 20, 20), (240, 200, 390, 290))
        if self.menu:
            screen.paste((250, 250, 250), (260, 100, 380, 280))
        return screen

    def key(self, codes):
        action = 'region' if codes[-1] == '1' else 'desktop'
        self.menu = self.menu and (self.stays or not self.always and action == 'desktop')
        self.operations.append({'id': str(len(self.operations)), 'action': action})
        self.saved = self.looks()

    def drag_drawn(self, start, end, head, still_drawn):
        self.saved = self.looks().crop((*start, *end))

    def wait(self, right, what, timeout=0):
        self.expect(right(), what)
        return right()

    def _try_clear_screen(self):
        self.banner = 0

    def frame(self, label, **_):
        super().frame(label)


class OverTheMenu(unittest.TestCase):
    def run_check(self, **how):
        def menu(ctx): ctx.menu = True
        def away(ctx, keys): ctx.menu = False
        bound = {'shortcuts': {'bindings': {name: {'bound': True} for name in ('region', 'desktop')}}}
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(in_turn, 'write_json', lambda path, value, redactor: path.write_text(str(value))),
              patch.object(in_turn, 'picture', lambda ctx, label, image: ctx.frame(label)),
              patch.object(menu_shortcut.time, 'sleep', lambda seconds: None),
              patch.object(menu_shortcut, 'input_release', lambda *_, **__: nullcontext()),
              patch.multiple(menu_shortcut.seen, screen=lambda ctx: ctx.looks(), picture=lambda ctx, path: ctx.saved),
              patch.multiple(menu_shortcut.tray, _local=lambda ctx, **_: nullcontext(), _bound=lambda ctx, action: bound, _menu=menu, _dismiss_menu=away,
                             _menu_frame=lambda ctx, label: ctx.frame(label), _recent=lambda ctx: list(ctx.operations), _selector=lambda ctx: True,
                             _new_operation=lambda ctx, previous, action: ctx.operations[-1], _recent_state=lambda ctx, identity: 'accepted',
                             _settled=lambda ctx, operation: {'state': 'completed'}, _saved_paths=lambda ctx, settled: ['one']),
              patch.object(Desktop, 'call', lambda *_, **__: {}, create=True)):
            ctx = Desktop(Path(folder) / 'out', **how)
            menu_shortcut.closes_tray_menu(ctx)
        return ctx

    def test_a_menu_that_closes_first_and_one_that_is_captured(self):
        self.assertFalse(self.run_check(red=False).menu)

    def test_a_menu_that_stays_open_is_noticed(self):
        with self.assertRaisesRegex(RecipeFailed, '^' + menu_shortcut.GONE):
            self.run_check(red=False, stays=True)

    def test_a_desktop_shortcut_that_closes_it_is_noticed(self):
        with self.assertRaisesRegex(RecipeFailed, '^' + menu_shortcut.KEPT):
            self.run_check(red=False, always=True)

    def test_the_failure_on_purpose_misses_both(self):
        with self.assertRaisesRegex(RecipeFailed, '^2 broken in turn') as failure:
            self.run_check(red=True)
        self.assertTrue(failure.exception.every_break)

    def test_a_menu_that_never_came_up_is_no_answer(self):
        with patch.object(Desktop, 'looks', lambda self: Image.new('RGB', (400, 300))), self.assertRaisesRegex(RecipeBlocked, 'place of the menu'):
            self.run_check(red=False)


if __name__ == '__main__':
    unittest.main()
