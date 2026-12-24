"""The bar after a chosen area, the limit above Upload, and a shortcut over the open tray menu: what these checks accept, and what they don't."""
from contextlib import nullcontext, suppress
import json
import os
from pathlib import Path
import re
import subprocess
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
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, Stopped  # noqa: E402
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

    def test_the_words_may_go_on_in_the_next_line(self):
        line = lambda text, y: {'text': text, 'rect': [0, y, 90, 12]}
        words = said('core', 'core.destination_rules.refuses_type', destination='Images only', extension='mp4')
        start, rest = words[:len('Images only')], words[len('Images only '):]
        lines = [line('Review recording', 0), line(start, 240), line(rest, 256), line('Upload', 300)]
        self.assertTrue(upload_limit.above_upload(lines, upload_limit.says_type)[0])
        self.assertFalse(upload_limit.above_upload([*lines[:2], line('Upload', 250), line(rest, 256)], upload_limit.says_type)[0])

    def test_the_pale_button_is_read_by_itself_and_at_its_own_place(self):
        """The window lies at 100, 50 on a screen drawn at twice the size, and the word is hardly darker than its button."""
        window = Image.new('L', (400, 200), 0)
        window.paste(246, (300, 160, 380, 190))
        window.paste(200, (330, 170, 350, 180))
        seen = []
        ctx = SimpleNamespace(geometry=lambda name: {'x': 100, 'y': 50, 'width': 200, 'height': 100, 'scale': 2, 'pid': 7}, accessible=lambda query: nodes,
                              blocked=lambda reason: Context.blocked(None, reason))
        nodes = [{'rect': [250, 130, 40, 15]}]
        with patch.object(upload_limit.tray, '_ocr', lambda ctx, picture, layout: seen.append(picture) or [{'text': 'Upload'}]):
            self.assertEqual(upload_limit._button(ctx, window), {'text': 'Upload', 'rect': [300, 160, 80, 30]})
            self.assertEqual(sorted(value for _, value in seen[0].getcolors(256) if value in (0, 255)), [0, 255])      # as dark and as light as can be
            for nodes in ([], nodes * 2):
                with self.assertRaises(RecipeBlocked):
                    upload_limit._button(ctx, window)

    def test_the_log_counts_the_refusals_of_this_recording(self):
        source = (ROOT / 'src/app/RecordingService.cpp').read_text(encoding='utf-8')
        message = 'Upload refused by its destination after export'
        self.assertIn('"%s"' % message, source)
        with tempfile.TemporaryDirectory() as folder:
            logs = Path(folder) / 'putgd/logs'
            logs.mkdir(parents=True)
            row = lambda message, rid: json.dumps({'message': message, 'fields': {'operationId': rid}}) + '\n'
            (logs / 'putgd-1.jsonl').write_text(row(message, 'mine') + row(message, 'other') + row('Recording step', 'mine') + row(message, 'mine') + '{"cut')
            count = subprocess.run([sys.executable, '-c', upload_limit.REFUSALS, 'mine'], env={**os.environ, 'XDG_STATE_HOME': folder},
                                   capture_output=True, text=True, check=True)
        self.assertEqual(int(count.stdout), 2)


class TheKeys(unittest.TestCase):
    """Ctrl+Return while Upload is off. The second refusal gives the same answer as the first."""

    def run_check(self, sends=False, again=(), refused=1):
        tries, answer = [None] * refused, {'state': 'reviewing', 'lastExport': {'status': 'failed'}, 'edit': {'revision': 1}}
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(in_turn, 'write_json', lambda path, value, redactor: path.write_text(str(value))),
              patch.object(upload_limit.time, 'sleep', lambda seconds: None),
              patch.object(upload_limit, '_refusals', lambda ctx, rid: len(tries)),
              patch.multiple(upload_limit.review, _inspect=lambda ctx, rid: answer, _picture=lambda ctx, rid: None),
              patch.multiple(Context, create=True, keys=lambda ctx, chord: sends and tries.append(chord), call=lambda ctx, method, params: tries.append(method))):
            upload_limit.keys_send_nothing(Context(Path(folder) / 'out', False), 'one', again)

    def test_keys_that_do_nothing(self):
        self.run_check()

    def test_a_second_refused_upload_is_noticed(self):
        for how in ({'sends': True}, {'again': [True]}):
            with self.subTest(how), self.assertRaisesRegex(RecipeFailed, '^' + upload_limit.STILL):
                self.run_check(**how)

    def test_a_log_without_the_first_refusal_is_no_answer(self):
        with self.assertRaisesRegex(RecipeBlocked, 'log'):
            self.run_check(refused=0)


class TheBar(unittest.TestCase):
    def test_the_size_on_the_bar(self):
        words = 'Ready to record ' + said('record', 'record.record_session.region_width_height', width=960, height=540) + ' System audio MP4 (H.264)'
        self.assertEqual(area_to_bar.sizes(words), [[960, 540]])
        self.assertEqual(area_to_bar.sizes('Region 960 x 540'), [[960, 540]])
        self.assertEqual(area_to_bar.sizes('Ready to record'), [])

    def test_the_bar_says_that_it_is_ready(self):
        self.assertTrue(area_to_bar.ready('@ Ready torecord Region 960x540 System audio'))
        self.assertTrue(area_to_bar.ready('Ready to record Region 960×540'))
        for words in ('Region 960×540 Start recording Cancel', 'Getting ready Region 960×540', 'Recording 00:03'):
            with self.subTest(words=words):
                self.assertFalse(area_to_bar.ready(words))

    def desktop(self, scale=1, name='kubuntu-kde-wayland', session='wayland'):
        return SimpleNamespace(desktop=name, profile={'session': session, 'screens': [{'x': 100, 'y': 0, 'scale': scale}]})

    def test_a_drag_is_in_pixels_of_the_screen(self):
        for scale, session, point in ((1, 'wayland', (480, 270)), (1.5, 'wayland', (720, 405)), (2, 'wayland', (960, 540)), (2, 'x11', (480, 270))):
            with self.subTest(scale=scale, session=session):
                self.assertEqual(area_to_bar.pixels(self.desktop(scale, session=session), [100, 0, 1920, 1080], 580, 270), point)

    def test_the_size_may_be_rounded_and_no_more(self):
        area = [0, 0, 683, 384]
        self.assertTrue(area_to_bar.right_size(self.desktop(), 'Region 682×384', area))
        self.assertFalse(area_to_bar.right_size(self.desktop(), 'Region 603×384', area))
        self.assertTrue(area_to_bar.right_size(self.desktop(1.5), 'Region 1024×576', area))
        self.assertFalse(area_to_bar.right_size(self.desktop(1.5), 'Region 682×384', area))
        self.assertTrue(area_to_bar.right_size(self.desktop(1.5, 'ubuntu-gnome-wayland'), 'Region 682×384', area))


class Desktop(Context):
    """A screen with a tray menu, and a put.gd that saves an area of it or all of it. STAYS: no shortcut closes the menu. ALWAYS: every one does."""

    def __init__(self, out, red, stays=False, always=False):
        super().__init__(out, red, names=('shortcut.closes-tray-menu',))
        self.fixture = lambda name: SimpleNamespace(output_dir='/pictures')
        self.menu, self.stays, self.always, self.saved, self.operations = False, stays, always, None, []
        self.review, self.banner = None, 1      # put.gd's own, from before the check
        self.pointed, self.rested = False, 0    # the pointer is on the tray icon, and for how many looks without a menu
        self.target, self.asked = SimpleNamespace(key=self.key), []
        self.desktop = 'fedora-gnome-wayland'

    def notifications(self):
        return []

    def state(self, identity):
        return 'accepted'

    def settled(self):
        return {'state': 'completed'}

    def looks(self):
        screen = Image.new('RGB', (400, 300), (30, 60, 90))
        if self.banner:
            screen.paste((20, 20, 20), (240, 200, 390, 290))
        if self.menu:
            screen.paste((250, 250, 250), (260, 100, 380, 280))
        elif self.pointed:
            self.rested += 1
            if self.rested > 2:                 # the icon's tooltip comes after a while
                screen.paste((10, 10, 10), (280, 250, 380, 280))
        return screen

    def click_drawn(self, x, y, head, still_drawn, button='left'):
        assert button is None and (x, y) == (200, 150)
        self.pointed, self.rested = False, 0

    def key(self, codes):
        action = 'region' if codes[-1] == '1' else 'desktop'
        self.pointed = self.pointed and action == 'desktop'     # a selector covers the icon
        self.menu = self.menu and (self.stays or not self.always and action == 'desktop')
        self.operations.append({'id': str(len(self.operations)), 'action': action})
        self.saved = self.looks()

    def drag_drawn(self, start, end, head, still_drawn):
        self.saved = self.looks().crop((*start, *end))

    def wait(self, right, what, timeout=0):
        self.expect(right(), what)
        return right()

    def blocked(self, reason, issue=None):
        super().blocked(reason)

    def _try_clear_screen(self):
        self.banner = 0

    def frame(self, label, **_):
        super().frame(label)


class Mint(Desktop):
    """Cinnamon keeps the menu open, so put.gd can't select an area and says so. SILENT: it doesn't. DEAF: the shortcut never works."""

    def __init__(self, out, red, silent=False, deaf=False):
        super().__init__(out, red, stays=True)
        self.desktop, self.silent, self.deaf, self.failed, self.notices = 'mint-cinnamon-x11', silent, deaf, set(), [{'id': 1, 'body': 'Hello'}]

    def key(self, codes):
        held = self.menu
        super().key(codes)
        if self.operations[-1]['action'] == 'region' and (held or self.deaf):
            self.failed.add(self.operations[-1]['id'])
            if held and not self.silent:
                self.notices.append({'id': len(self.notices) + 1, 'body': said('platform', 'platform.native_region_overlay.region_selection_couldnt_start_because')})

    def drag_drawn(self, *how):
        assert not self.menu, 'the drag went to the menu'
        super().drag_drawn(*how)

    def notifications(self):
        return self.notices

    def state(self, identity):
        return 'failed' if identity in self.failed else 'accepted'


class OverTheMenu(unittest.TestCase):
    def run_check(self, diagnostics=None, kind=Desktop, **how):
        def click(ctx): ctx.menu, ctx.pointed, ctx.rested = not ctx.menu, True, 0       # one on the icon opens the menu or closes it
        def menu(ctx):
            click(ctx)
            self.assertTrue(ctx.menu, 'the menu was open already')
        def away(ctx, keys): click(ctx)
        shown = []
        bound = diagnostics or {'shortcuts': {'available': True, 'bindings': {name: {'bound': True} for name in ('region', 'desktop')}}}
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(in_turn, 'write_json', lambda path, value, redactor: path.write_text(str(value))),
              patch.object(in_turn, 'picture', lambda ctx, label, image: ctx.frame(label)),
              patch.object(menu_shortcut.time, 'sleep', lambda seconds: None),
              patch.object(menu_shortcut, 'input_release', lambda *_, **__: nullcontext()),
              patch.multiple(menu_shortcut.seen, screen=lambda ctx: ctx.looks(), picture=lambda ctx, path: ctx.saved),
              patch.multiple(menu_shortcut.tray, _by_pixels=lambda ctx: False, _profile=lambda ctx: {},
                             _begin=lambda ctx, *, show_ui: shown.append(show_ui), _patch=lambda ctx, patch: None,
                             _bound=lambda ctx, action: bound, _menu=menu, _dismiss_menu=away,
                             _menu_frame=lambda ctx, label: ctx.frame(label), _recent=lambda ctx: list(ctx.operations), _selector=lambda ctx: True,
                             _new_operation=lambda ctx, previous, action: ctx.operations[-1], _recent_state=lambda ctx, identity: ctx.state(identity),
                             _drawn_notice=lambda ctx, notice: ctx.drawn.append(notice['body']),
                             _settled=lambda ctx, operation: ctx.settled(), _saved_paths=lambda ctx, settled: ['one']),
              patch.object(Desktop, 'call', lambda ctx, method, params: ctx.asked.append(method), create=True)):
            ctx = kind(Path(folder) / 'out', **how)
            ctx.drawn = []
            menu_shortcut.closes_tray_menu(ctx)
        self.assertEqual(shown, [False])        # put.gd's window stays closed
        return ctx

    def test_a_menu_that_closes_first_and_one_that_is_captured(self):
        self.assertFalse(self.run_check(red=False).menu)

    def test_a_menu_that_stays_open_is_noticed(self):
        with self.assertRaisesRegex(RecipeFailed, '^' + menu_shortcut.GONE):
            self.run_check(red=False, stays=True)

    def test_a_drag_that_selects_nothing_is_told_as_that(self):
        """Budgie, 2026-12-24: the selection that was left had to be ended, and the check told of that only."""
        class Endless(Desktop):
            def settled(self):
                self.expect(False, 'operation settled')
        kept = []
        with patch.object(Endless, '__init__', lambda ctx, out, red: (kept.append(ctx), Desktop.__init__(ctx, out, red))[1]):
            with self.assertRaisesRegex(RecipeFailed, '^operation settled'):
                self.run_check(kind=Endless, red=False)
        self.assertEqual((kept[0].asked, kept[0].menu), (['operation.cancel'], False))
        self.assertIn('still-selecting', [frame.label for frame in kept[0].frames])

    def test_trouble_with_the_putting_away_never_hides_the_failure(self):
        for trouble in (DriverFailed('resident operation.cancel: operation_inactive'), RecipeBlocked('no picture of the screen')):
            class Endless(Desktop):
                def settled(self):
                    self.expect(False, 'operation settled')

                def call(self, method, params):
                    raise trouble
            with self.subTest(str(trouble)), self.assertRaisesRegex(RecipeFailed, '^operation settled'):
                self.run_check(kind=Endless, red=False)
            with self.subTest(str(trouble), after='a good try'), self.assertRaisesRegex(type(trouble), str(trouble)):
                self.run_check(kind=type('Good', (Endless,), {'settled': Desktop.settled}), red=False)

    def test_the_end_of_the_run_is_the_end(self):
        """Nothing is put away any more after it, and it never becomes a miss of the failure on purpose."""
        for end in (Stopped('the recipe ran out of time'), KeyboardInterrupt()):
            asked = []

            class Ended(Desktop):
                def settled(self):
                    raise end

                def call(self, method, params):
                    asked.append(method)
            with self.subTest(type(end).__name__, at='a try'), self.assertRaises(type(end)):
                self.run_check(kind=Ended, red=False)
            self.assertEqual(asked, [])

            class Later(Ended):
                def settled(self):
                    self.expect(False, 'operation settled')

                def call(self, method, params):
                    raise end
            with self.subTest(type(end).__name__, at='the putting away'), self.assertRaises(type(end)):
                self.run_check(kind=Later, red=False)

    def test_a_desktop_shortcut_that_closes_it_is_noticed(self):
        with self.assertRaisesRegex(RecipeFailed, '^' + menu_shortcut.KEPT):
            self.run_check(red=False, always=True)

    def test_the_failure_on_purpose_misses_both(self):
        with self.assertRaisesRegex(RecipeFailed, '^2 broken in turn') as failure:
            self.run_check(red=True)
        self.assertTrue(failure.exception.every_break)

    def test_mint_asks_to_close_the_menu_and_then_the_shortcut_works(self):
        ctx = self.run_check(kind=Mint, red=False)
        self.assertFalse(ctx.menu)
        self.assertEqual([menu_shortcut.MESSAGE in text for text in ctx.drawn], [True])

    def test_mint_is_never_said_to_close_the_menu(self):
        for red in (False, True):
            with patch.object(in_turn, 'look', wraps=in_turn.look) as look, suppress(RecipeFailed):
                self.run_check(kind=Mint, red=red)
            self.assertEqual([call.kwargs['shows'] for call in look.call_args_list], [menu_shortcut.ASKS, menu_shortcut.AGAIN, menu_shortcut.KEPT])

    def test_mint_without_a_message_or_with_a_shortcut_that_stays_dead_is_noticed(self):
        for how, words in (({'silent': True}, menu_shortcut.ASKS), ({'deaf': True}, menu_shortcut.AGAIN)):
            with self.subTest(how), self.assertRaisesRegex(RecipeFailed, '^' + re.escape(words)):
                self.run_check(kind=Mint, red=False, **how)

    def test_the_failure_on_purpose_misses_all_three_on_mint(self):
        with self.assertRaisesRegex(RecipeFailed, '^3 broken in turn') as failure:
            self.run_check(kind=Mint, red=True)
        self.assertTrue(failure.exception.every_break)

    def test_a_desktop_without_the_shortcut(self):
        missing = {'bindings': {'region': {'bound': False}}}
        for how, error in (({'shortcuts': {'available': False}}, RecipeBlocked), ({'shortcuts': {'available': True, **missing}}, RecipeFailed),
                           ({'shortcuts': {'available': True, **missing}, 'capabilities': {'source': {'helper': {'outdated': True}}}}, RecipeBlocked)):
            with self.subTest(how), self.assertRaises(error):
                self.run_check(red=False, diagnostics=how)

    def test_the_menu_stands_at_the_panel(self):
        before = Image.new('RGB', (1000, 800))
        def after(*boxes):
            screen = before.copy()
            for box in boxes:
                screen.paste((250, 250, 250), box)
            return screen
        window, below, above = (100, 200, 700, 600), (800, 500, 960, 760), (800, 32, 960, 300)
        for menu in (below, above):
            self.assertEqual(menu_shortcut.place(before, after(window, menu)), menu)
        self.assertIsNone(menu_shortcut.place(before, after(window)))

    def test_the_border_of_a_window_that_lost_the_keyboard_is_no_menu(self):
        """NixOS: Hyprland draws put.gd's window below the bar with a border of two pixels, in another colour once the menu has the keyboard."""
        before = Image.new('RGB', (1920, 1080))
        def after(menu):
            screen = before.copy()
            screen.paste((89, 89, 89), (20, 50, 1900, 1060))
            screen.paste((0, 0, 0), (22, 52, 1898, 1058))
            screen.paste((250, 250, 250), menu)
            return screen
        for menu in ((1500, 32, 1760, 400), (1500, 68, 1760, 400)):      # over the border, or inside it
            self.assertIsNone(menu_shortcut.place(before, after(menu)))

    def test_a_picture_that_is_a_pixel_larger_is_still_compared(self):
        def larger(self, start, end, head, still_drawn): self.saved = self.looks().crop((*start, end[0] + 1, end[1] - 2))
        with patch.object(Desktop, 'drag_drawn', larger):
            self.run_check(red=False)
            with self.assertRaisesRegex(RecipeFailed, '^' + menu_shortcut.GONE):
                self.run_check(red=False, stays=True)

    def test_a_menu_that_never_came_up_is_no_answer(self):
        with patch.object(Desktop, 'looks', lambda self: Image.new('RGB', (400, 300))), self.assertRaisesRegex(RecipeBlocked, 'place of the menu'):
            self.run_check(red=False)


if __name__ == '__main__':
    unittest.main()
