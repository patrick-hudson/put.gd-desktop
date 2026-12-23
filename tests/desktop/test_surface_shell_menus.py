"""The checks of the menus beside the capture buttons refuse a put.gd that hands out an older or another picture."""
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tests.desktop.test_surface_in_turn import Context  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import in_turn, shell_menus  # noqa: E402


class Desktop(Context):
    """A pattern that changes while it runs, a clipboard, and a put.gd that captures an area of the screen."""
    profile = {'session': 'x11'}

    def __init__(self, out, red, repeats='now'):
        super().__init__(out, red, names=('shell.region-menu',))
        self.moment, self.last, self.files, self.repeats = 0, None, [], repeats
        self.made = self.operation = None

    def fixture(self, name):
        return SimpleNamespace(command=lambda what: setattr(self, 'moment', self.moment + (what == 'resume')), output_dir='/out', screens=[[0, 0, 90, 90]])

    def looks(self, aside=False):
        return Image.new('RGB', (40, 40), (self.moment * 40, 90 * aside, 7))

    def region(self, aside=False):
        self.last = aside
        self.files.append(self.looks(aside))
        return len(self.files) - 1

    def screen(self):
        whole = Image.new('RGB', (90, 90), (self.moment * 40, 0, 200))
        whole.paste(self.looks(), (25, 25))
        return whole

    def pick(self, entry):
        if entry == 'Repeat last region':
            return self.repeat()
        if self.repeats == 'before' and self.files:
            return 0
        self.files.append(self.screen())
        if self.repeats == 'panel':     # the desktop's panel is still there in what put.gd saves
            self.files[-1].paste((0, 0, 0), (0, 85, 90, 90))
        elif self.repeats == 'covered':
            self.files[-1].paste((0, 0, 0), (0, 70, 90, 90))
        return len(self.files) - 1

    def repeat(self):
        if self.repeats == 'now':
            return self.region(self.last)
        return 0        # the first picture once more

    view = call = lambda self, *args, **more: {}


class Banner(Context):
    """Settings on General with the banner above it; a button that isn't DEAD opens the page of the setting."""
    def __init__(self, out, red, dead=False):
        super().__init__(out, red, names=('shell.action-recovery-banner',))
        self.page, self.dead, self.pressed = None, dead, False

    def fixture(self, name): pass

    def wait(self, right, what):
        self.expect(right(), what)
        return right()

    def call(self, name, params=None):
        self.page = params['page']

    def click(self, node):
        if node['name'] == 'Change output' and not self.dead:
            self.page = 'Output'


class TheButtonOnTheBanner(unittest.TestCase):
    def run_check(self, **how):
        def on_the_setting(ctx):
            ctx.expect(True, 'Settings navigation tab selected')       # true before the click, too
            ctx.expect(ctx.page == 'Output', 'resident reports Settings Save & share section')
        with (tempfile.TemporaryDirectory() as folder,
              patch.multiple(shell_menus, _open=lambda ctx: None, _window_buttons_ready=lambda ctx: None, _recent=lambda ctx: [], _command_control=lambda name: name,
                             _nodes=lambda ctx, **node: ctx.pressed, _button=lambda ctx, control: setattr(ctx, 'pressed', True),
                             _click_history_node=lambda ctx, node: ctx.click(node), _capture_settings=on_the_setting),
              patch.object(shell_menus.settings, 'patch', lambda ctx, change: None), patch.object(shell_menus.settings, 'page', lambda ctx: ctx.page)):
            shell_menus.recovery_banner(Banner(Path(folder) / 'out', **how))

    def test_it_opens_the_page_of_the_setting(self):
        self.run_check(red=False)

    def test_a_dead_button_is_noticed(self):
        with self.assertRaisesRegex(RecipeFailed, 'Save & share section'):
            self.run_check(red=False, dead=True)

    def test_the_failure_run_misses_the_page_before_the_click(self):
        with self.assertRaisesRegex(RecipeFailed, '^1 broken in turn') as failure:
            self.run_check(red=True)
        self.assertTrue(failure.exception.every_break)


class TheRightPicture(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out, self.whole_screen = Path(folder.name) / 'out', shell_menus._whole_screen
        for where, name, stand_in in (
                (in_turn, 'write_json', lambda path, value, redactor: path.write_text(str(value))), (in_turn, 'picture', lambda *args: None),
                (shell_menus.time, 'sleep', lambda seconds: None), (shell_menus, '_start', lambda ctx: None),
                (shell_menus, '_region', lambda ctx, aside=False: ctx.region(aside)), (shell_menus, '_dragged_area', lambda ctx: ctx.looks()),
                (shell_menus, '_entry', lambda ctx, control, entry: ctx.pick(entry)), (shell_menus, '_whole_screen', lambda ctx: ctx.screen()),
                (shell_menus, '_settle', lambda ctx, made: {'state': 'completed', 'items': [{'local': {'path': made}}]}),
                (shell_menus.seen, 'picture', lambda ctx, path: ctx.files[path])):
            patcher = patch.object(where, name, stand_in)
            patcher.start()
            self.addCleanup(patcher.stop)

    def test_a_capture_that_went_wrong_leaves_put_gds_reason(self):
        ctx = Desktop(self.out, False)
        for state, right in (({'state': 'completed', 'items': [{'local': {'path': 'a.png'}}]}, True),
                             ({'state': 'failed', 'items': [], 'error': {'code': 'capture_failed', 'message': 'No screen.'}}, False),
                             ({'state': 'cancelled', 'items': []}, False)):
            with self.subTest(state=state['state']), patch.object(shell_menus, '_settle', lambda ctx, made: state):
                if right:
                    self.assertEqual(shell_menus._one(ctx, 'x'), 'a.png')
                else:
                    with self.assertRaisesRegex(RecipeFailed, 'one picture is saved'):
                        shell_menus._one(ctx, 'x')
                    self.assertEqual(ctx.found[-1], {'the capture ended': state['state'], 'pictures': 0, 'error': (state.get('error') or {}).get('code'),
                                                     'message': (state.get('error') or {}).get('message')})

    def test_put_gds_banner_is_closed_where_it_reaches_the_picture(self):
        whole = self.whole_screen
        for server, closed in (('mako', 1), ('quickshell', 1), ('budgie-daemon', 1), ('plasmashell', 0)):
            ctx = SimpleNamespace(profile={'notification_server': server}, fixture=lambda name: SimpleNamespace(command=lambda what: None), _try_clear_screen=Mock())
            with self.subTest(server=server), patch.object(shell_menus.seen, 'screen', lambda ctx: 'the screen'):
                self.assertEqual(whole(ctx), 'the screen')
                self.assertEqual(ctx._try_clear_screen.call_count, closed)

    def test_the_same_area_as_it_is_now(self):
        shell_menus.repeat_last_region(Desktop(self.out, red=False))

    def test_the_older_picture_once_more_is_refused(self):
        with self.assertRaisesRegex(RecipeFailed, 'what the same area shows now'):
            shell_menus.repeat_last_region(Desktop(self.out, red=False, repeats='before'))

    def test_the_failure_run_misses_another_area_and_the_older_picture(self):
        with self.assertRaisesRegex(RecipeFailed, '^2 broken in turn') as failure:
            shell_menus.repeat_last_region(Desktop(self.out, red=True))
        self.assertTrue(failure.exception.every_break)

    def test_a_pattern_that_stood_still_proves_nothing(self):
        desktop = Desktop(self.out, red=False)
        desktop.fixture = lambda name: SimpleNamespace(command=lambda what: None)
        with self.assertRaisesRegex(RecipeBlocked, 'did not run on'):
            shell_menus.repeat_last_region(desktop)

    def test_the_whole_monitor_as_it_is_now(self):
        for repeats in ('now', 'panel'):
            shell_menus.capture_monitor(Desktop(self.out.with_name(repeats), red=False, repeats=repeats))

    def test_an_older_picture_of_the_monitor_is_refused(self):
        with self.assertRaisesRegex(RecipeFailed, 'whole monitor as it is now'):
            shell_menus.capture_monitor(Desktop(self.out, red=False, repeats='before'))

    def test_a_picture_that_isnt_the_screen_proves_nothing(self):
        with self.assertRaisesRegex(RecipeBlocked, 'could not be compared'):
            shell_menus.capture_monitor(Desktop(self.out, red=False, repeats='covered'))

    def test_the_failure_run_misses_an_area_of_the_monitor_and_the_older_picture(self):
        with self.assertRaisesRegex(RecipeFailed, '^2 broken in turn') as failure:
            shell_menus.capture_monitor(Desktop(self.out, red=True))
        self.assertTrue(failure.exception.every_break)


if __name__ == '__main__':
    unittest.main()
