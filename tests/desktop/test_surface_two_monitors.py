"""The two-monitor checks, and the others that use their helpers, keep their own proof."""
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof  # noqa: E402
from tools.lab.surface_driver.api import REGISTRY, DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.context import DriverContext  # noqa: E402
from tools.lab.surface_driver.recipes import active_monitor, keyring, monitors, shorteners  # noqa: E402

FILES = {module.__name__ for module in (active_monitor, keyring, monitors, shorteners)}
# These look at no captured picture: at a countdown or a notice on the screen, at the clipboard, or at what was left behind.


class Broken:
    """As much of a deliberate failure's context as the breaks and proof.py use. The recipe tests two things, A and B."""
    red, broken, frames, spoiled = True, False, (), False
    break_here = DriverContext.break_here

    def __init__(self, out):
        self.out, self.right, self.missing = Path(out), {'a': True, 'b': True, 'between': True}, []
        self.recipe = SimpleNamespace(name='x.y', needs=(), interactions=(), checks=('two.lock',), red=monitors._in_turn)
        self.target = SimpleNamespace(capture_image=lambda head: None)

    def note(self, text):
        pass

    def expect(self, right, words):
        if not right:
            error = RecipeFailed(words)
            error.expected = True
            raise error

    def wait(self, right, words):
        self.expect(right(), words)

    def blocked(self, reason):
        raise RecipeBlocked(reason)

    def tests(self, name):
        with proof.proves(self, 'two.lock', name + ' is right'):
            self.expect(self.right[name], name + ' is right')

    def run(self, between=lambda: None):
        @monitors._every_break
        def check(ctx):
            for name in 'ab':
                monitors._behaves(ctx, lambda: ctx.tests(name), name + ' is right', lambda: ctx.right.update({name: name in ctx.missing}),
                                  lambda: ctx.right.update({name: True}))
                between()
            monitors._all_caught(ctx)
        with mock.patch.object(monitors, '_save'):
            check(self)


class BreaksInTurnTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.ctx = Broken(Path(folder.name) / 'run-red')

    def missed(self):
        return [p['shown_by'] for p in proof.read(self.ctx.out)['missed']]

    def test_every_break_is_made_and_noted_once(self):
        with self.assertRaisesRegex(RecipeFailed, '2 behaviours broken in turn, each one caught: a is right; b is right'):
            self.ctx.run()
        self.assertEqual(self.missed(), ['a is right', 'b is right'])

    def test_a_failure_between_two_breaks_is_not_the_deliberate_one(self):
        """After the first break the thing is whole again. A test that says no then has a reason of its own: no proof, and no deliberate failure."""
        def between():
            self.ctx.right['b'] = False
            self.ctx.tests('b')
        with self.assertRaisesRegex(RecipeBlocked, 'before everything was broken in turn, after 1: b is right'):
            self.ctx.run(between)
        self.assertEqual(self.missed(), ['a is right'])

    def test_a_plain_wait_that_fails_between_two_breaks_ends_as_couldnt_run(self):
        with self.assertRaisesRegex(RecipeBlocked, 'before everything was broken in turn, after 1: the window opened'):
            self.ctx.run(lambda: self.ctx.wait(lambda: False, 'the window opened'))
        self.assertEqual(self.missed(), ['a is right'])

    def test_a_failure_for_another_reason_is_not_the_deliberate_one(self):
        self.ctx.tests = lambda name: self.ctx.expect(False, 'the page is there')
        with self.assertRaisesRegex(RecipeBlocked, 'broken was: a is right; but it failed for another reason: the page is there'):
            self.ctx.run()

    def test_a_break_that_nobody_notices_is_not_passed_over(self):
        self.ctx.missing = ['b']
        with self.assertRaisesRegex(RecipeBlocked, 'the check says yes although this was broken: b is right'):
            self.ctx.run()
        self.assertFalse(self.ctx.broken)

    def test_the_next_check_gets_its_own_tests_back(self):
        for missing in ([], ['b']):
            with self.subTest(missing=missing):
                ctx = Broken(self.ctx.out.with_name('next-%d' % len(missing)))
                ctx.missing, before = missing, (ctx.expect, ctx.wait)
                with self.assertRaises((RecipeFailed, RecipeBlocked)):
                    ctx.run()
                self.assertEqual((ctx.expect, ctx.wait, ctx.spoiled), (*before, False))

    def test_every_check_with_several_breaks_ends_this_way(self):
        several = [r for r in REGISTRY if r.red is monitors._in_turn]
        self.assertGreater(len(several), 20)
        for r in several:
            self.assertTrue(hasattr(r.function, '__wrapped__'), r.name + ' needs @_every_break')


class SettingsTests(unittest.TestCase):
    def test_a_check_puts_every_setting_back_and_counts_its_own_captures(self):
        route = {'shortcut': '', 'destination': 'upload', 'profileId': 'mine'}
        document = {'actions': {name: dict(route) for name in monitors.KEYS}, 'preferences': {'notifications': True, 'regionSelectionMode': 'screenshot_first'}}
        now = json.loads(json.dumps(document))

        class Settings:
            def __init__(self, _ctx):
                pass

            def patch(self, patch):
                for name, values in patch['actions'].items():
                    now['actions'][name].update(values)
                now['preferences'].update(patch['preferences'])
        ctx, counted, later = SimpleNamespace(recipe='first', call=lambda _method: {'document': json.loads(json.dumps(now))}, wait=lambda *_, **__: None), [], []
        ctx._fixture_manager = SimpleNamespace(scope=SimpleNamespace(defer=lambda label, back: later.append(back)))

        def count(ctx):
            counted.append(ctx.recipe)
            ctx.counted_by = ctx.recipe
        with mock.patch.multiple(monitors, Scope=Settings, _wall=lambda _ctx: {}, _count_from_here=count):
            for ctx.recipe in ('first', 'first', 'second'):
                with monitors._keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True, regionSelectionMode='live'):
                    self.assertEqual(now['actions']['region'], {'shortcut': monitors.KEYS['region'], 'destination': 'local', 'profileId': None})
        self.assertEqual(now['actions'], document['actions'])
        self.assertEqual(now['preferences'], {**document['preferences'], 'captureDelaySeconds': 0, 'captureDelayShortcuts': False})
        self.assertEqual(counted, ['first', 'second'])
        with mock.patch.object(Settings, 'patch', side_effect=AssertionError('the clean-up has nothing left to do')):
            for back in later:
                back()

    def test_a_capture_that_ends_by_itself_before_it_is_cancelled_is_no_failure(self):
        def ctx(code):
            def call(method, _parameters):
                if method == 'operation.cancel':
                    raise DriverFailed('resident operation.cancel: ' + code)
            return SimpleNamespace(call=call)
        with mock.patch.object(monitors, '_op', lambda _ctx, operation: {**operation, 'state': 'acquiring'}):
            monitors._cancel(ctx('operation_inactive'), {'id': 'a'})
            with self.assertRaises(RecipeFailed):
                monitors._cancel(ctx('unknown'), {'id': 'a'})

    def test_the_password_is_typed_only_into_a_screen_that_is_still_locked(self):
        for still in (True, False):
            keys = []

            def wait(_right, words, timeout):
                if timeout == 5:
                    raise RecipeFailed(words)
            ctx = SimpleNamespace(shell=lambda _command: None, wait=wait, target=SimpleNamespace(key=keys.append))
            with mock.patch.multiple(monitors, _locked=lambda _ctx: still, time=mock.Mock()):
                monitors._unlock(ctx)
            self.assertEqual(['ret'] in keys, still)
            self.assertEqual(len(keys), 12 if still else 2)


class ProofTests(unittest.TestCase):
    def test_every_check_promises_one_name(self):
        mine = [r for r in REGISTRY if r.function.__module__ in FILES]
        self.assertGreater(len(mine), 20)
        for r in mine:
            name = r.function.__name__
            self.assertEqual(len([*r.interactions, *r.checks]), 1, name + ' promises one thing, so _proves needs no name')

    def test_what_a_cancelled_capture_leaves_is_kept_for_a_look(self):
        with tempfile.TemporaryDirectory() as folder:
            def ends(state, red, files=()):
                out = Path(folder) / ('red' if red else 'pass')
                out.mkdir()

                def expect(right, words):
                    if not right:
                        error = RecipeFailed(words)
                        error.expected = True
                        raise error
                ctx = SimpleNamespace(out=out, frames=[], red=red, broken=red, expect=expect, recipe=SimpleNamespace(interactions=(), checks=('two.lock',)))
                with mock.patch.object(monitors.tray, '_settled', return_value={'state': state}), mock.patch.object(monitors, '_saved', return_value=(list(files), [])):
                    monitors._leaves_nothing(ctx, ([], []), {}, 'cancelled', proof=True)
                return out
            shown = proof.read(ends('cancelled', None))['shown']
            words = 'the capture ended as cancelled, without a picture, a file or a History row'
            self.assertEqual(shown, [dict(name='two.lock', shown_by=words, file='ended.json')])
            with self.assertRaisesRegex(RecipeFailed, 'no file and no History row'):
                ends('cancelled', True, ['one.png'])
            self.assertEqual(proof.read(Path(folder) / 'red')['missed'], shown, 'the same words')
            self.assertEqual(json.loads((Path(folder) / 'red/ended.json').read_text())[0]['new files'], 1)


class TheWindowIsReallyClosed(unittest.TestCase):
    """Ubuntu, 2026-12-22: the open menu took the click on Close, and the window went on covering the page with the marker."""
    def close(self, clicks_needed):
        clicks = []

        def blocked(words):
            raise RecipeBlocked(words)
        ctx = SimpleNamespace(click_drawn=lambda *where: clicks.append(where[:3]), blocked=blocked,
                              accessible=lambda query: [] if len(clicks) >= clicks_needed else [{'name': 'Close window'}])
        with mock.patch.object(monitors, '_wall', return_value=SimpleNamespace(monitors=[{'width': 1280}, {'width': 1024}])), \
             mock.patch.object(monitors.history, '_window_node', return_value=(None, None, (1290, 20))), mock.patch.object(monitors.time, 'sleep'):
            monitors._close_window(ctx)
        return clicks

    def test_it_is_clicked_until_the_window_is_gone(self):
        self.assertEqual(self.close(1), [(10, 20, 1)])
        self.assertEqual(len(self.close(2)), 2)
        with self.assertRaisesRegex(RecipeBlocked, 'did not close'):
            self.close(9)

    def test_its_button_is_clicked_on_the_monitor_that_the_window_is_on(self):
        """Kubuntu, 2026-12-22: the window was on monitor 2, and the click went to the same place on monitor 1."""
        for box, point, wanted in (({'head': 0}, (900, 40), (900, 40, 0)), ({}, (900, 40), (900, 40, 0)), ({'head': 1, 'screen_x': 1280}, (900, 40), (900, 40, 1)),
                                   ({'head': 0}, (1400, 40), (120, 40, 1))):      # the last one: it reaches from monitor 1 into monitor 2
            clicked = []
            ctx = SimpleNamespace(click_drawn=lambda x, y, head, _drawn: clicked.append((x, y, head)), accessible=lambda query: [], blocked=self.fail)
            with mock.patch.object(monitors, '_wall', lambda ctx: SimpleNamespace(monitors=[{'width': 1280}, {'width': 1024}])), \
                 mock.patch.object(monitors.history, '_window_node', lambda *a: (box, {}, point)), mock.patch.object(monitors.time, 'sleep'):
                monitors._close_window(ctx)
            self.assertEqual(clicked, [wanted])


class TheMessageIsClosedFirst(unittest.TestCase):
    """GNOME opens the program whose notification is clicked. The first click on the plain page did that (Fedora, 2026-12-23, run 5786)."""
    def test_before_anything_is_looked_for_on_the_monitors(self):
        order, helpers = [], ('_outdated', '_count_from_here', '_wall', '_saved', '_window_menu', '_started', '_says', '_leaves_nothing', '_tray',
                              '_marked', '_of_monitor_2', '_picture', '_rect')
        ctx = mock.MagicMock()
        ctx.call.return_value = {'document': {'preferences': {}}}
        with mock.patch.multiple(monitors, **{name: mock.MagicMock() for name in helpers}), \
                mock.patch.object(monitors, 'marker', mock.MagicMock()), mock.patch.object(monitors.time, 'sleep'), \
                mock.patch.object(monitors.tray, 'no_banner', lambda ctx: order.append('message closed')), \
                mock.patch.object(monitors, '_close_window', lambda ctx: order.append('window closed')), \
                mock.patch.object(monitors, '_afterwards', lambda ctx: order.append('looked')):
            monitors.gnome_outdated(ctx)
        self.assertEqual(order, ['window closed', 'message closed', 'looked'])


class ThePictureIsFullScreenAgain(unittest.TestCase):
    """Omarchy, 2026-12-22: after the lab's page closed, the numbered picture was an ordinary window under the bar."""
    def run_on(self, desktop, answer='ok'):
        told, windows = [], [{'title': 'put.gd geometry head 0', 'address': '0xa', 'fullscreen': 0}, {'title': 'put.gd geometry head 1', 'address': '0xb', 'fullscreen': 2},
                             {'title': 'History', 'address': '0xc', 'fullscreen': 0}]

        def shell(command):
            if 'clients' in command:
                return {'stdout': json.dumps(windows)}
            told.append(command)
            return {'stdout': answer}

        def blocked(words):
            raise RuntimeError(words)
        monitors._pattern_full_screen(SimpleNamespace(environment={'desktop': desktop}, shell=shell, blocked=blocked))
        return told

    def test_on_hyprland_only_and_only_the_one_that_lost_it(self):
        told = self.run_on('omarchy-hyprland-wayland')
        self.assertEqual((len(told), 'address:0xa' in told[0], 'action="set"' in told[0]), (1, True, True))
        self.assertEqual(self.run_on('ubuntu-gnome-wayland'), [])

    def test_the_picture_is_dimmed_there_without_a_window_and_put_back(self):
        told, later, late = [], [], []

        def shell(command, cleanup=False):
            if late and not cleanup:
                raise DriverFailed('recipe deadline exceeded')
            told.append(command)
            return {'stdout': '{"float": 0.95}' if 'getoption' in command else 'ok'}
        ctx = SimpleNamespace(environment={'desktop': 'omarchy-hyprland-wayland'}, shell=shell,
                              _fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda label, back: later.append(back))))
        with self.assertRaises(RecipeFailed), monitors._dimmer(ctx) as dim:
            dim()
            raise RecipeFailed('undimmed')
        self.assertEqual([c.split('= ')[-1].split(' ')[0] for c in told if 'eval' in c], ['0.6', '0.95'])
        told.clear()
        with monitors._dimmer(ctx):
            pass
        self.assertEqual(told, [])
        with self.assertRaisesRegex(DriverFailed, 'deadline'), monitors._dimmer(ctx) as dim:     # the time is up while it is dim
            dim()
            late.append(True)
            shell('anything')
        self.assertIn('0.95', told[-1])

    def test_a_refusal_is_said(self):
        with self.assertRaisesRegex(RuntimeError, 'full screen again: no such window'):
            self.run_on('omarchy-hyprland-wayland', 'no such window')


class ThePanelMayChangeItsShade(unittest.TestCase):
    """Kubuntu, 2026-12-22: Plasma's panel was still dark in the picture and light a moment later; nothing else differed."""
    def setUp(self):
        from PIL import Image, ImageDraw
        self.screen = Image.new('RGB', (1280, 800), (190, 200, 220))
        self.panel = lambda image, colour: ImageDraw.Draw(image).rectangle((0, 747, 1279, 799), fill=colour)
        self.panel(self.screen, (57, 61, 65))
        self.picture, self.draw = self.screen.copy(), ImageDraw.Draw
        self.panel(self.picture, (47, 51, 55))

    def test_only_on_plasma(self):
        self.assertEqual(monitors._differs(self.picture, self.screen, True), (0, True))
        share, shade = monitors._differs(self.picture, self.screen)
        self.assertTrue(share > .05 and not shade)
        self.assertEqual(monitors._differs(self.screen, self.screen, True), (0, False))

    def test_what_is_on_the_panel_counts_and_everything_above_it(self):
        self.draw(self.picture).rectangle((400, 750, 600, 795), fill=(220, 220, 220))
        self.assertGreater(monitors._differs(self.picture, self.screen, True)[0], .005)
        self.panel(self.picture, (47, 51, 55))
        self.draw(self.picture).rectangle((400, 300, 600, 400), fill=(200, 212, 232))      # a small change of shade, but not on the panel
        self.assertGreater(monitors._differs(self.picture, self.screen, True)[0], .005)

    def test_a_picture_without_the_panel_fails(self):
        self.panel(self.picture, (190, 200, 220))
        self.assertGreater(monitors._differs(self.picture, self.screen, True)[0], .05)


if __name__ == '__main__':
    unittest.main()
