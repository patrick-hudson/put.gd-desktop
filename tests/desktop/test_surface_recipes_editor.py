"""The editor checks break several things in turn: what a failure run may count as missed, and when it is no failure at all."""
import inspect
import os
import tempfile
import unittest
from contextlib import contextmanager
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from PIL import Image, ImageDraw

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import proof
from tools.lab.surface_driver.api import REGISTRY, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver import probe
from tools.lab.surface_driver.profiles import load_profile
from tools.lab.surface_driver.recipes import agents, albums, editor, links, settings_folders, text
from tools.lab.surface_driver.recipes.selectors import _broken, _each, _in_turn

NAME, WORDS = 'editor.apply-crop', 'the picture is cut'


class Turns(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.cut = False
        self.ctx = SimpleNamespace(out=Path(folder.name) / 'run', red=True, broken=False, frames=[], expect=self.expect, break_here=self.break_here,
                                   wait=None, recipe=SimpleNamespace(interactions=(NAME,), checks=(), red=_in_turn))

    def expect(self, condition, what, issue=None):
        if not condition:
            error = RecipeFailed(what)
            error.expected = True
            raise error

    def break_here(self):
        if self.ctx.red and not self.ctx.broken:
            self.ctx.recipe.red(self.ctx)
            self.ctx.broken = True

    def seen(self, words=WORDS):
        with editor._claim(self.ctx, NAME, words, None):
            self.ctx.expect(self.cut, words)

    def missed(self):
        return [part['shown_by'] for part in proof.read(self.ctx.out)['missed']]

    def press(self):
        self.cut = True

    def test_only_what_is_broken_at_that_moment_is_missed(self):
        _each(self.ctx, self.press, self.seen)
        self.assertEqual(self.missed(), [WORDS])
        self.cut = False        # put.gd itself goes wrong at the next step, which nobody has broken
        with self.assertRaisesRegex(RecipeBlocked, 'nothing was broken at this moment'):
            self.seen('the saved picture is cut too')
        self.assertEqual(self.missed(), [WORDS])

    def test_a_press_that_does_nothing_by_itself_ends_the_failure_run(self):
        with self.assertRaisesRegex(RecipeBlocked, 'nothing was broken at this moment'):
            _each(self.ctx, lambda: None, self.seen)

    def test_a_save_that_fails_is_not_the_break(self):
        def saved():
            with editor._claim(self.ctx, NAME, WORDS, None), editor._whole(self.ctx):
                self.ctx.expect(False, 'the picture was uploaded')
        with self.assertRaisesRegex(RecipeBlocked, 'this step was not broken'):
            _broken(self.ctx, lambda ctx: None, saved)
        self.assertEqual(self.missed(), [])

    def test_every_check_that_breaks_several_things_ends_with_all_of_them(self):
        """selectors.recipe refuses a failure run that stops before _tell."""
        found = [r.function for r in REGISTRY if r.function.__module__ == editor.__name__ and r.red is _in_turn]
        self.assertGreater(len(found), 10)
        for check in found:
            self.assertTrue(hasattr(check, '__wrapped__'), check.__name__)
            self.assertRegex(inspect.getsource(check), r'_tell\(ctx\)|_asked_edit\(', check.__name__)

    def test_a_normal_run_only_fails(self):
        self.ctx.red = False
        with self.assertRaises(RecipeFailed):
            self.seen()
        self.assertEqual(self.missed(), [WORDS])

    def test_a_break_made_with_undo_is_taken_back_with_redo(self):
        steps = ['drawn', 'nudged', 'coloured']
        self.ctx._shown = 3
        def step(by):
            return lambda ctx: setattr(ctx, '_shown', max(0, min(3, ctx._shown + by)))
        shown = lambda ctx, op: {'shapes': steps[:ctx._shown]}
        def seen():
            with editor._claim(self.ctx, NAME, WORDS, None):
                self.ctx.expect(self.ctx._shown == 3, WORDS)
            return 'seen'
        with mock.patch.multiple(editor, _inspect=shown, _undone=step(-1), _redone=step(1)):
            self.assertEqual(editor._broken_and_back(self.ctx, 'op', seen, breaks=editor._undone), 'seen')
        self.assertEqual(self.missed(), [WORDS])

    def held(self, notices):
        """A drag with Ctrl held, in an editor that notices the key or doesn't: how many marks are there, and what the drag did each time."""
        marks, keys, drags = ['first'], [], []
        @contextmanager
        def held_keys(key):
            keys.append(key)
            yield
            keys.clear()
        def drag(at):
            drags.append(bool(keys))
            if keys or not notices:
                marks.append('second')
            else:
                marks[0] = 'moved'
        def seen(at):
            with editor._claim(self.ctx, NAME, WORDS, None):
                self.ctx.expect(marks == ['first', 'second'], WORDS)
        self.ctx.held_keys = held_keys
        with mock.patch.multiple(editor, _inspect=lambda ctx, op: {'shapes': list(marks)}, _undone=lambda ctx: marks.__setitem__(slice(None), ['first'])):
            editor._held(self.ctx, 'op', 'Ctrl', lambda: None, drag, seen)
        return marks, drags

    def test_a_drag_with_a_key_is_first_made_without_it(self):
        self.assertEqual(self.held(True), (['first', 'second'], [False, True]))
        self.assertEqual(self.missed(), [WORDS])

    def test_a_drag_that_does_the_same_without_the_key_ends_the_failure_run(self):
        with self.assertRaisesRegex(RecipeBlocked, 'the check says yes without the key'):
            self.held(False)

    def test_an_ordinary_run_makes_the_drag_once(self):
        self.ctx.red = False
        self.assertEqual(self.held(True), (['first', 'second'], [True]))


class Pictures(unittest.TestCase):
    """What the editor checks read from a saved picture and from the screen."""
    def fixture(self):
        def expect(condition, what, issue=None):
            if not condition:
                raise RecipeFailed(what)
        image = Image.new('RGB', (640, 320))
        image.putdata([editor._fixture_colour(x, y) for y in range(320) for x in range(640)])
        return SimpleNamespace(note=lambda text: None, expect=expect), image, ImageDraw.Draw(image)

    def test_a_line_has_no_head_and_no_gap(self):
        ctx, image, draw = self.fixture()
        shape = {'from': [340, 20], 'to': [600, 140], 'width': 4}
        draw.line((340, 20, 600, 140), fill='white', width=4)
        editor._still_there(ctx, 'line', shape, image)
        with self.assertRaisesRegex(RecipeFailed, 'its head where the drag ended'):
            editor._still_there(ctx, 'arrow', shape, image)
        gap = image.copy()
        gap.paste(editor._fixture_colour(470, 80), (455, 60, 485, 100))
        with self.assertRaisesRegex(RecipeFailed, 'no gap'):
            editor._still_there(ctx, 'line', shape, gap)
        draw.polygon([(600, 140), (582, 141), (589, 126)], fill='white')
        with self.assertRaisesRegex(RecipeFailed, 'same width'):
            editor._still_there(ctx, 'line', shape, image)

    def test_a_pen_stroke_goes_where_the_pointer_went(self):
        way = ((340, 30), (470, 140), (600, 30))
        for drawn, wrong in ((way, None), ((way[0], way[2]), 'follows'), ((*way, way[0]), 'short cut'), ((way[0], (457, 129), (483, 129), way[2]), 'corner')):
            ctx, image, draw = self.fixture()
            draw.line(drawn, fill='white', width=4)
            if wrong:
                with self.assertRaisesRegex(RecipeFailed, wrong):
                    editor._followed(ctx, image, way)
            else:
                editor._followed(ctx, image, way)

    def test_an_arrow_has_its_head_where_the_drag_ended(self):
        ctx, image, draw = self.fixture()
        draw.line((340, 20, 590, 135), fill='white', width=4)
        draw.polygon([(600, 140), (582, 141), (589, 126)], fill='white')
        start, end = [340, 20], [600, 140]
        editor._still_there(ctx, 'arrow', {'from': start, 'to': end, 'width': 4}, image)
        with self.assertRaisesRegex(RecipeFailed, 'where the drag ended'):
            editor._still_there(ctx, 'arrow', {'from': end, 'to': start, 'width': 4}, image)

    def test_a_control_is_found_by_what_it_says_only_where_no_names_are_given(self):
        rows = [{'name': 'Undo', 'objectName': ''}, {'name': 'Discard\u2026', 'objectName': ''}]
        ctx = SimpleNamespace(accessible=lambda query: rows)
        self.assertIs(editor._on_screen(ctx, 'editorCancel'), rows[1])
        self.assertIsNone(editor._on_screen(ctx, 'selectAffectedText'))
        rows[0]['objectName'] = 'editorUndo'
        self.assertIsNone(editor._on_screen(ctx, 'editorCancel'))


class LookField(unittest.TestCase):
    """The words in the Look field are compared, on a light and on a dark theme."""
    def ink(self, word, paper, pen, left=8):
        image = Image.new('RGB', (180, 24), paper)
        ImageDraw.Draw(image).text((left, 6), word, fill=pen)
        return editor._ink(image)

    def test_light_and_dark(self):
        for paper, pen in (((250, 250, 250), (30, 30, 30)), ((35, 38, 41), (239, 240, 241))):
            with self.subTest(paper=paper):
                chosen = self.ink('Aurora', paper, pen)
                self.assertTrue(editor._same_words(chosen, self.ink('Aurora', paper, pen)))
                self.assertTrue(editor._same_words(chosen, self.ink('Aurora', paper, pen, left=9)))
                for other in ('', 'Custom', 'Sunset'):
                    self.assertFalse(editor._same_words(chosen, self.ink(other, paper, pen)), other)
                self.assertFalse(editor._same_words(self.ink('', paper, pen), self.ink('', paper, pen)))


class Names(unittest.TestCase):
    def test_mint_finds_a_button_whatever_it_says_now(self):
        """Mint's Qt gives no object names, and one catalog picture knows one state of a control only."""
        names = load_profile('mint-cinnamon-x11')['control_names']
        for control, kind, role, says in (('editorCancel', 'QPushButton', 'push button', ('Cancel', 'Discard…')),
                                          ('editorStyleLook', 'QComboBox', 'combo box', ('Graphite', 'Paper', 'Amber', 'Clear')),
                                          ('editorStylePaddingSmall', 'QToolButton', 'check box', ('Padding: small',))):
            candidate = {'name': control, 'class': kind, 'accessibleNames': names[control]}
            for words in says:
                self.assertEqual(probe.selector_matches({'objectName': '', 'name': words, 'role': role}, control, [candidate]), 1, words)

    def test_keyboard_help_is_a_button_by_its_new_name_too(self):
        """Newer desktops call the role "button"."""
        for role in ('push button', 'button', 'toggle button', 'check box'):
            node = {'enabled': True, 'role': role, 'rect': [10, 10, 40, 20], 'pid': 7}
            ctx = mock.Mock()
            ctx.geometry.return_value = {'x': 0, 'y': 0, 'width': 200, 'height': 200, 'pid': 7}
            ctx.accessible.return_value = [node, {**node, 'role': 'label'}]
            editor._click_keyboard_help(ctx)
            ctx.click_at.assert_called_once_with(30, 20, head=0)


class Arrows(unittest.TestCase):
    def test_what_a_pass_says_is_what_the_failure_run_misses(self):
        for held in ('', 'Shift+'):
            place, said, missed = [5, 5], [], []

            def keys(chord):
                dx, dy = {key: by for key, *by in editor.ARROWS}[chord.rsplit('+', 1)[-1]]
                step = 10 if chord.startswith('Ctrl+') else 1
                place[:] = [place[0] + dx * step, place[1] + dy * step]

            def expect(ok, says):
                (said if ok else missed).append(says)
            ctx = SimpleNamespace(keys=keys, expect=expect)
            with mock.patch.object(editor, '_without', lambda _, check: check()):
                editor._by_arrows(ctx, lambda: list(place), 'mark', lambda at, dx, dy: [at[0] + dx, at[1] + dy], held)
            self.assertEqual(missed, [held + 'Right changes the mark by 1'])
            self.assertIn(missed[0], said)


class FileDialog(unittest.TestCase):
    def test_the_desktops_own_dialog_is_looked_for_in_other_programs_too(self):
        seen = []

        def accessible(query, toplevel=False):
            seen.append(query)
            return [] if query['owned'] else [{'name': query['name'], 'role': 'dialog', 'visible': True, 'showing': True, 'states': [], 'pid': 7,
                                               'rect': [20, 560, 930, 500]}]
        dialog = {'title': 'Save a copy (1)', 'backend': 'portal'}
        nixos = SimpleNamespace(profile=load_profile('nixos-hyprland-wayland'))
        with mock.patch.dict(probe.os.environ, {'XDG_SESSION_TYPE': 'wayland'}), mock.patch.object(probe, 'accessible', accessible):
            self.assertEqual(probe.geometry(editor._dialog_window(nixos, dialog))['pid'], 7)
            with self.assertRaises(RuntimeError):
                probe.geometry(editor._dialog_window(nixos, {**dialog, 'backend': 'fallback'}))
        self.assertNotIn('accessible', editor._dialog_window(SimpleNamespace(profile=load_profile('mint-cinnamon-x11')), dialog))


class FileManagers(unittest.TestCase):
    def test_on_x11_the_process_says_which_windows_are_the_file_managers(self):
        rows = [{'pid': 5, 'name': 'Desktop'}, {'pid': 9, 'name': 'pg-edit.abc'}, {'pid': None, 'name': 'panel'}, {'pid': 11, 'name': 'pg-edit.abc'}]
        ctx = SimpleNamespace(profile={'session': 'x11'}, windows=lambda query: rows,
                              shell=lambda command: {'returncode': 0, 'stdout': '11 putgd-ui\n5 nemo-desktop\n9 nemo\n'})
        self.assertEqual(settings_folders._windows(ctx), [{'pid': 9, 'title': 'pg-edit.abc', 'wm_class': 'nemo'}])

    def test_where_no_window_list_names_the_process_the_accessibility_tree_does(self):
        for desktop, manager in (('fedora-gnome-wayland', 'nautilus'), ('fedora-budgie-wayland', 'dolphin')):
            ctx = SimpleNamespace(profile=load_profile(desktop), windows=lambda query: [{'pid': 9, 'name': 'out'}, {'pid': 4, 'name': 'put.gd'}],
                                  shell=lambda command: {'returncode': 0, 'stdout': '4 putgd-ui\n9 %s\n' % manager})
            self.assertEqual(settings_folders._windows(ctx), [{'pid': 9, 'title': 'out', 'wm_class': manager}], desktop)

    def test_only_the_file_manager_is_closed_also_under_its_name_on_nixos(self):
        started = Path('/proc/self/stat').read_text().rsplit(')', 1)[1].split()[19]
        for program, closed in (('dolphin', True), ('.dolphin-wrapped', True), ('folio', True), ('nemo-desktop', False), ('.kate-wrapped', False)):
            with mock.patch('os.readlink', return_value='/store/bin/' + program), mock.patch('os.kill') as kill, \
                    mock.patch('sys.argv', ['-c', str(os.getpid()), started]):
                try:
                    exec(settings_folders.CLOSE, {})
                except SystemExit:
                    pass
            self.assertEqual(kill.called, closed, program)


class PlainShell(unittest.TestCase):
    def test_commands_run_in_every_sh(self):
        """The commands run in sh, which is dash on Debian, Ubuntu and Mint: no <<< and no pipefail."""
        for module in (agents, albums, editor, links, text):
            source = '\n'.join(line.split('# ')[0] for line in inspect.getsource(module).splitlines())
            for word in ('<<<', 'pipefail'):
                self.assertNotIn(word, source, module.__name__)


if __name__ == '__main__':
    unittest.main()
