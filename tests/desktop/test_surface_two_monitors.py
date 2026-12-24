"""The two-monitor checks, and the others that use their helpers, keep their own proof."""
import contextlib
import json
from pathlib import Path
import shlex
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof  # noqa: E402
from tools.lab.surface_driver.api import REGISTRY, DriverFailed, RecipeBlocked, RecipeFailed, Stopped  # noqa: E402
from tools.lab.surface_driver.context import DriverContext  # noqa: E402
from tools.lab.surface_driver.fixtures import monitors as fixture  # noqa: E402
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

    def test_a_selector_can_be_open_once_the_phase_or_an_older_build_s_state_says_acquiring(self):
        for state, phase, can in (('accepted', 'acquiring', True), ('acquiring', 'acquiring', True), ('accepted', 'accepted', False),
                                  ('accepted', 'preparing', False), ('accepted', None, False), ('cancelled', 'acquiring', False), ('completed', '', False)):
            document = {'state': state, **({'phase': phase} if phase is not None else {})}
            self.assertEqual(monitors.selectors.acquiring(document), can, document)

    def test_a_selector_that_never_opens_leaves_a_note_of_what_became_of_the_capture(self):
        notes, asked = [], []

        def wait(right, words, **_how):
            asked.append(right())
            raise RecipeFailed(words)
        ctx = SimpleNamespace(wait=wait, note=notes.append)
        failed = {'state': 'failed', 'phase': 'failed', 'error': {'code': 'capture_timeout'}}
        with mock.patch.object(monitors, '_op', lambda _ctx, _operation: failed), self.assertRaisesRegex(RecipeFailed, 'the region selector opened'):
            monitors._selecting(ctx, None, {'id': 'a'})
        self.assertEqual(asked, [False])
        self.assertIn('failed', notes[0])
        self.assertIn('capture_timeout', notes[0])

    def test_the_password_is_typed_only_into_a_screen_that_is_still_locked(self):
        for still in (True, False):
            keys = []

            def wait(_right, words, timeout):
                if timeout == 5:
                    raise RecipeFailed(words)
            ctx = SimpleNamespace(shell=lambda _command: None, wait=wait, target=SimpleNamespace(key=keys.append, capture_image=lambda head, patience: None))
            with mock.patch.multiple(monitors, _locked=lambda _ctx: still, time=mock.Mock()):
                monitors._unlock(ctx)
            self.assertEqual(['ret'] in keys, still)
            self.assertEqual(len(keys), 12 if still else 2)

    def test_a_guest_that_stays_locked_leaves_the_screen_before_and_after_the_password(self):
        def run(capture, end=RecipeFailed, at=10):
            keys, kept, notes = [], [], []

            def wait(_right, words, timeout):
                raise (end if timeout == at else RecipeFailed)(words)

            def capture_image(head, patience):
                self.assertLess(patience, 5)    # the password must not wait for a display that says nothing
                return capture(len(keys))

            def blocked(words):
                raise RecipeBlocked(words)
            ctx = SimpleNamespace(shell=lambda _command: None, wait=wait, blocked=blocked, note=notes.append,
                                  target=SimpleNamespace(key=keys.append, capture_image=capture_image))
            with mock.patch.multiple(monitors, _locked=lambda _ctx: True, time=mock.Mock()), \
                    mock.patch.object(monitors.in_turn, 'picture', lambda _ctx, label, image: kept.append((label, image))), \
                    self.assertRaises(RecipeBlocked if end is RecipeFailed else end):
                monitors._unlock(ctx)
            return kept, notes, len(keys)
        # The number of keys sent by then: the wake-up, and that, the nine of the password and Return.
        self.assertEqual(run(lambda keys: keys), ([('before-the-password', 1), ('after-the-password', 11)], [], 11))
        for end in Stopped, DriverFailed:   # the run ends, or its time is over: that stays the answer, and no more keys are sent
            self.assertEqual(run(lambda keys: keys, end), ([], [], 11))
            self.assertEqual(run(lambda keys: keys, end, at=5), ([], [], 0))

        def dark(keys):
            raise RecipeBlocked('no picture')
        self.assertEqual(run(dark), ([], ['what the lock screen showed %s the password is not known: RecipeBlocked' % when for when in ('before', 'after')], 11))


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


SCREENS = SimpleNamespace(capture_image=lambda head: Image.new('L', ((1280, 800), (1024, 768))[head]))


class TheWindowIsReallyClosed(unittest.TestCase):
    """Ubuntu, 2026-12-22: the open menu took the click on Close, and the window went on covering the page with the marker."""
    def close(self, clicks_needed):
        clicks = []

        def blocked(words):
            raise RecipeBlocked(words)
        ctx = SimpleNamespace(target=SCREENS, click_drawn=lambda *where: clicks.append(where[:3]), blocked=blocked,
                              accessible=lambda query: [] if len(clicks) >= clicks_needed else [{'name': 'Close window'}])
        with mock.patch.object(monitors, '_wall', return_value=SimpleNamespace(monitors=[{'width': 1280}, {'width': 1024}])), \
             mock.patch.object(monitors.history, '_window_node', return_value=({}, None, (1290, 20))), mock.patch.object(monitors.time, 'sleep'):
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
                                   ({'head': 0}, (1400, 40), (120, 40, 1)),       # it reaches from monitor 1 into monitor 2
                                   # Ubuntu and Fedora, 2026-12-23: the window was wider than monitor 2, and the button was past its edge.
                                   ({'head': 1, 'screen_x': 1280}, (1050, 40), 'Alt+F4'), ({'head': 0}, (2360, 40), 'Alt+F4')):
            clicked = []
            ctx = SimpleNamespace(target=SCREENS, click_drawn=lambda x, y, head, _drawn: clicked.append((x, y, head)), accessible=lambda query: [], blocked=self.fail,
                                  focus=lambda window: None, keys=clicked.append)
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
                mock.patch.object(monitors.outcomes, '_show_banners', lambda ctx, scope: order.append('notifications on') or (lambda: order.append('notifications off'))), \
                mock.patch.multiple(monitors.tray, _pointer_away=lambda ctx: order.append('pointer away'), no_banner=lambda ctx: order.append('message closed')), \
                mock.patch.object(monitors, '_close_window', lambda ctx: order.append('window closed')), \
                mock.patch.object(monitors, '_afterwards', lambda ctx: order.append('looked')):
            monitors.gnome_outdated(ctx)
        # The lab's GNOME guests start without ordinary notifications, and put.gd's is one. The later ones would come up beside a menu.
        self.assertEqual(order, ['notifications on', 'message closed', 'notifications off', 'pointer away', 'window closed', 'message closed', 'looked'])

    def test_the_notification_has_to_be_gone_before_the_next_menu(self):
        def wait(ready, words, timeout):
            if not ready():
                error = RecipeFailed(words)
                error.expected = True
                raise error
        for stays in (False, True):
            ctx = SimpleNamespace(profile={'notifications': {'accessible': {'application': 'gnome-shell*'}}}, accessible=lambda query: ['it'] * stays, wait=wait,
                                  blocked=mock.Mock(side_effect=RecipeBlocked('GNOME keeps it')), _fixture_manager=SimpleNamespace(scope=None))
            with mock.patch.object(monitors.outcomes, '_show_banners', lambda ctx, scope: lambda: None), mock.patch.object(monitors.time, 'sleep'), \
                    mock.patch.multiple(monitors.tray, no_banner=mock.Mock(), _pointer_away=mock.Mock()), \
                    self.assertRaisesRegex(RecipeBlocked, 'GNOME keeps') if stays else contextlib.nullcontext():
                with monitors._notifications_shown(ctx):
                    pass


class WhatPutGdSaysOnTheScreen(unittest.TestCase):
    def says(self, lines, expected=True):
        """LINES: what the reader finds, or None where nothing new comes on the screen."""
        now, saved = object(), []

        def read():
            if lines is None:
                error = RecipeFailed('timeout: the menu is drawn')
                error.expected = expected
                raise error
            return 'as read', [{'text': text, 'rect': [0, 0, 9, 9]} for text in lines]

        def wait(ready, words, **_):
            if not ready():
                error = RecipeFailed('timeout: ' + words)
                error.expected = True
                raise error

        def expect(holds, words):
            if not holds:
                raise RecipeFailed(words)
        ctx = SimpleNamespace(wait=wait, expect=expect, target=SimpleNamespace(capture_image=lambda head: now))
        with mock.patch.multiple(monitors, Menu=lambda *a, **how: SimpleNamespace(_lines=read), _save=lambda ctx, label, image: saved.append(image)):
            try:
                monitors._says(ctx, 'Update the extension.')
                return 'said', saved
            except RecipeFailed as error:
                return str(error), ['now' if image is now else image for image in saved]

    def test_a_message_and_another_one(self):
        self.assertEqual(self.says(['Update the', 'extension.']), ('said', ['as read']))
        self.assertEqual(self.says(['Saved']), ('put.gd says "Update the extension."; the screen reads: Saved', ['as read']))

    def test_a_message_that_has_gone_is_read_from_the_pictures(self):
        """GNOME shows an ordinary notification for four seconds only."""
        empty, message, later, clock = (Image.new('RGB', (400, 300), 'white') for _ in range(4))
        ImageDraw.Draw(message).rectangle((50, 40, 350, 140), fill='black')
        ImageDraw.Draw(later).rectangle((50, 200, 90, 260), fill='gray')
        ImageDraw.Draw(clock).rectangle((190, 5, 210, 20), fill='black')      # the clock alone is nothing new
        screens, moment = [empty, clock, message, message, later, empty], iter(range(99))
        target = SimpleNamespace(capture_image=lambda head: screens.pop(0) if len(screens) > 1 else screens[0])
        with mock.patch.multiple(monitors.time, sleep=mock.DEFAULT, monotonic=lambda: next(moment)):
            pictures = monitors._watched(SimpleNamespace(target=target), empty)
        self.assertEqual([one.tobytes() for one in pictures], [message.tobytes(), later.tobytes()])

        def expect(holds, words):
            if not holds:
                raise RecipeFailed(words)
        for words, wanted in (('Update the extension.', message), ('Saved locally', message)):
            menu, saved = SimpleNamespace(), []
            menu._lines = lambda: (menu._now(), [{'text': words if menu._now() is pictures[0] else 'x', 'rect': [0, 0, 9, 9]}])
            with mock.patch.multiple(monitors, Menu=lambda *a, **how: menu, _save=lambda ctx, label, image: saved.append(image)), \
                    self.assertRaisesRegex(RecipeFailed, 'the screen reads: Saved locally') if words != 'Update the extension.' else contextlib.nullcontext():
                monitors._says(SimpleNamespace(expect=expect), 'Update the extension.', before=empty, pictures=pictures)
            self.assertIs(saved[0], pictures[0])

    def test_no_message_at_all_is_the_answer_no_and_no_fault_of_the_driver(self):
        """The failure on purpose on Fedora, 2026-12-23: an extension that is up to date takes the picture and says nothing (#3207)."""
        self.assertEqual(self.says(None), ('put.gd says "Update the extension."; the screen reads: nothing new', ['now']))

    def test_the_end_of_the_time_stays_what_it_is(self):
        self.assertEqual(self.says(None, expected=False), ('timeout: the menu is drawn', []))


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
        self.assertEqual(monitors._differs(self.picture, self.screen, True), (0, 'the shade'))
        share, shade = monitors._differs(self.picture, self.screen)
        self.assertTrue(share > .05 and not shade)
        self.assertEqual(monitors._differs(self.screen, self.screen, True), (0, ''))

    def test_what_is_on_the_panel_counts_and_everything_above_it(self):
        self.draw(self.picture).rectangle((400, 750, 600, 795), fill=(220, 220, 220))
        self.assertGreater(monitors._differs(self.picture, self.screen, True)[0], .005)
        self.panel(self.picture, (47, 51, 55))
        self.draw(self.picture).rectangle((400, 300, 600, 400), fill=(200, 212, 232))      # a small change of shade, but not on the panel
        self.assertGreater(monitors._differs(self.picture, self.screen, True)[0], .005)

    def test_a_picture_without_the_panel_fails(self):
        self.panel(self.picture, (190, 200, 220))
        self.assertGreater(monitors._differs(self.picture, self.screen, True)[0], .05)


class TheActiveBorderMayComeBackLater(unittest.TestCase):
    """Omarchy, 2026-12-23: the window still had its inactive border just after the tray menu, and its active one a moment later."""
    def screen(self, border, window=(10, 36, 1269, 789), extra=None, width=2):
        from PIL import Image, ImageDraw
        image = Image.new('RGB', (1280, 800), (130, 60, 100))
        draw = ImageDraw.Draw(image)
        draw.rectangle(window, fill=border)
        draw.rectangle((window[0] + width, window[1] + width, window[2] - width, window[3] - width), fill='white')
        if extra:
            draw.rectangle(extra, fill=(121, 161, 247))
        return image

    def drawn(self, *bars, colours=((200, 40, 40),)):
        """The screen with its active border, and thin BARS that only the picture has."""
        from PIL import ImageDraw
        image = self.screen((121, 161, 247))
        for number, bar in enumerate(bars):
            ImageDraw.Draw(image).rectangle(bar, fill=colours[number % len(colours)])
        return image

    def border_in_pieces(self):
        from PIL import ImageDraw
        image = self.screen((98, 75, 103))
        ImageDraw.Draw(image).rectangle((10, 36, 1269, 37), fill=(200, 40, 40))
        return image

    def half_a_border(self):
        """The active border along a part of each side only; four pixels wide, so that it is more than the limit."""
        from PIL import ImageDraw
        image = self.screen((98, 75, 103), width=4)
        for bar in ((10, 36, 700, 39), (560, 786, 1269, 789), (10, 36, 13, 400), (1266, 400, 1269, 789)):
            ImageDraw.Draw(image).rectangle(bar, fill=(121, 161, 247))
        return image

    def share(self, picture, screen, desktop='omarchy-hyprland-wayland', where='the tray menu'):
        """What _shown_monitor says to PICTURE: None when it is right."""
        def expect(right, words, **_):
            if not right:
                raise RecipeFailed(words)
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=lambda head: screen), environment={'desktop': desktop}, note=lambda words: None, expect=expect)
        with mock.patch.object(monitors, '_proves', lambda *_: contextlib.nullcontext()), mock.patch.object(monitors, '_save'):
            try:
                monitors._shown_monitor(ctx, picture, 0, 'it', where, None)
            except RecipeFailed as error:
                return str(error)

    def test_only_its_colour_and_only_on_hyprland(self):
        grey, blue = (98, 75, 103), (121, 161, 247)
        self.assertIsNone(self.share(self.screen(grey), self.screen(blue)))
        self.assertIn('0.8% of it differs', self.share(self.screen(grey), self.screen(blue), 'mint-cinnamon-x11'))
        self.assertIn('0.8% of it differs', self.share(self.screen(grey), self.screen(blue), where="the window's menu"))
        around = (100, 100, 1180, 102), (100, 698, 1180, 700), (100, 100, 102, 700), (1178, 100, 1180, 700)
        pieces = (100, 100, 500, 103), (780, 697, 1180, 700), (100, 100, 103, 400), (1177, 400, 1180, 700)
        for name, picture, screen in (
                ('a frame inside the window that the screen has not', self.drawn(*around), self.screen(blue)),
                ('one as grey as an inactive border', self.drawn(*around, colours=((98, 75, 103),)), self.screen(blue)),
                ('pieces of a frame', self.drawn(*pieces), self.screen(blue)),
                ('a border that is partly red', self.border_in_pieces(), self.screen(blue)),
                ('half of each side', self.screen(grey, width=4), self.half_a_border()),
                ('something else is in the picture too', self.screen(grey, extra=(600, 300, 700, 380)), self.screen(blue)),
                ('a block, and no border', self.screen(blue, extra=(600, 300, 700, 380)), self.screen(blue)),
                ('a block that is gone', self.screen(blue), self.screen(blue, extra=(600, 300, 700, 380))),
                ('one side only', self.screen(blue), self.screen(blue, extra=(14, 40, 22, 785))),
                ('a window of another size', self.screen(blue, window=(10, 36, 1200, 789)), self.screen(blue)),
                ('a wide frame', self.screen(grey, width=12), self.screen(blue, width=12))):
            with self.subTest(name):
                self.assertIn('of it differs', self.share(picture, screen))


class AFloatingPanelMayGlideBack(unittest.TestCase):
    """Debian, 2026-12-23: put.gd's window had just gone, and Plasma's floating panel stood two pixels lower in the picture than a moment later."""
    def screen(self, down=0, extra=False, colour=(33, 44, 51)):
        from PIL import Image, ImageDraw
        image = Image.new('RGB', (1280, 800), (38, 93, 125))
        draw = ImageDraw.Draw(image)
        draw.rectangle((8, 748 + down, 1271, 791 + down), fill=colour)
        for x in range(20, 1200, 40):
            draw.rectangle((x, 756 + down, x + 24, 780 + down), fill=(220, 220, 220))
        if extra:
            draw.rectangle((600, 756 + down, 860, 780 + down), fill=(200, 40, 40))
        return image

    def test_a_few_pixels_and_only_on_plasma(self):
        for down in (2, -3, 8):
            share, what = monitors._differs(self.screen(down), self.screen(), True)
            self.assertTrue(share < .005 and what == 'the place', (down, share, what))
        self.assertGreater(monitors._differs(self.screen(2), self.screen())[0], .005)

    def test_what_is_on_the_panel_still_counts(self):
        self.assertGreater(monitors._differs(self.screen(2, extra=True), self.screen(), True)[0], .005)

    def test_a_panel_that_moved_away_counts(self):
        self.assertGreater(monitors._differs(self.screen(-30), self.screen(), True)[0], .005)
        self.assertGreater(monitors._differs(self.screen(2, colour=(38, 93, 125)), self.screen(), True)[0], .005)


class ThePanelMakesRoom(unittest.TestCase):
    """Aurora, 2026-12-23: the command that hides Plasma's panel has another name there, and nobody saw that it wasn't found."""
    def ask(self, *commands, status=0):
        import subprocess
        with tempfile.TemporaryDirectory() as folder:
            for name in commands:
                file = Path(folder, name)
                file.write_text('#!/bin/sh\necho "%s $3" > "$0.asked"\nexit %d\n' % (name, status))
                file.chmod(0o755)

            def shell(code):
                done = subprocess.run(['/bin/sh', '-c', code], capture_output=True, text=True, env={'PATH': folder})
                return {'returncode': done.returncode, 'stdout': done.stdout, 'stderr': done.stderr}
            fixture.plasma_panel(SimpleNamespace(shell=shell), 'dodgewindows')
            return [file.read_text().split() for file in sorted(Path(folder).glob('*.asked'))]

    def test_by_either_name_and_once(self):
        call = 'org.kde.PlasmaShell.evaluateScript'
        self.assertEqual(self.ask('qdbus6'), [['qdbus6', call]])
        self.assertEqual(self.ask('qdbus-qt6'), [['qdbus-qt6', call]])
        self.assertEqual(self.ask('qdbus-qt6', 'qdbus6'), [['qdbus6', call]])

    def test_a_panel_that_stays_stops_the_check(self):
        for commands, status in ((), 0), (('qdbus6',), 1):
            with self.assertRaisesRegex(RecipeBlocked, "Plasma's panel did not take its setting"):
                self.ask(*commands, status=status)


class TheTrayMenuIsOpenedAsAPersonDoesIt(unittest.TestCase):
    """Debian, 2026-12-23: a pointer that came from monitor 2 never reached the icon, and no menu opened, eight times of eight."""
    def open(self, asked, head=0, lost=None):
        did, notes, row = [], [], {'icon_pixmaps': [{'sha256': 'a'}], 'tooltip': {'title': 'put.gd'}}
        answers = iter(asked)

        def shows():
            answer = next(answers)
            if isinstance(answer, Exception):
                raise answer
            return answer
        ctx = SimpleNamespace(
            tray=lambda pixels: [row], wait=lambda look, words, timeout: look(), note=notes.append,
            target=SimpleNamespace(capture_image=lambda head: did.append('look') or SimpleNamespace(size=(1280, 800)), key=mock.Mock(side_effect=lost or (lambda codes: did.append(codes[0])))),
            call=lambda method: {'diagnostics': {'trayMenu': {'shows': shows(), 'opened': 0}}},
            click_drawn=lambda x, y, head, drawn, button: did.append((x, y, head, button, drawn(None))))
        with mock.patch.multiple(monitors.tray, _profile=lambda ctx: {'pixels': {'edge': 'bottom'}}, _published_glyphs=lambda ctx: ([], {}),
                                 _pixel_icon=lambda ctx, glyphs, at: did.append(('panel', at)) or ({'rect': [1018, 760, 16, 20]}, None, None), _same_icon=lambda *a: 'the icon',
                                 _tray_shown=mock.MagicMock()), mock.patch.object(monitors.time, 'sleep', lambda s: did.append(s)):
            did.clear()
            try:
                with monitors._tray(ctx, head):
                    if len(asked) > 1:
                        raise RecipeFailed('the menu shows "Other captures" once; it reads: ')
            except RecipeFailed:
                did.append('failed')
        return did, notes

    def test_the_pointer_is_on_the_icon_before_the_button_goes_down(self):
        did, notes = self.open([3])
        # The picture before the menu is taken when the pointer is on monitor 1 already.
        self.assertEqual(did[-6:], [(640, 400, 0, None, True), .1, 'look', (1026, 770, 0, None, 'the icon'), .25, (1026, 770, 0, 'right', True)])
        self.assertFalse(notes)

    def test_a_tray_on_monitor_2_is_used_there(self):
        did, _ = self.open([3], head=1)
        self.assertEqual([step[-1] if step[0] == 'panel' else step[2] for step in did if isinstance(step, tuple)], [1, 1, 1, 1])

    def test_plasmas_corner_between_two_monitors_does_not_hold_the_pointer(self):
        """PointerInputRedirection::applyEdgeBarrier of KWin 6.3.6, with Debian's two monitors side by side."""
        one, two = (0, 0, 1280, 800), (1280, 0, 2304, 768)
        at, held = [1700.0, 400.0], [0.0, 0.0]

        def move(x, y):
            here = one if at[0] < 1280 else two
            edge = [min(max(v, here[i]), here[i + 2] - 1) for i, v in enumerate((x, y))]
            corner = min(abs(edge[0] - cx) + abs(edge[1] - cy) for cx in here[::2] for cy in here[1::2]) <= 15
            wide = 2000 if corner else 100
            held[:] = [a + b - c for a, b, c in zip(held, (x, y), edge)]
            far = (held[0] ** 2 + held[1] ** 2) ** .5
            if far > wide:
                edge = [e + h * (1 - wide / far) for e, h in zip(edge, held)]
            if edge == [x, y] or far > wide:
                held[:] = [0.0, 0.0]
            at[:] = edge
        for _ in range(2):
            move(1026, 770)
        self.assertEqual(at[0], 1280, 'as the check did it before: the pointer stays on monitor 2')
        at[:], held[:] = [1700.0, 400.0], [0.0, 0.0]
        for step in self.open([3])[0]:
            if isinstance(step, tuple) and step[0] != 'panel':
                move(*step[:2])
        self.assertEqual(at, [1026, 770])

    def test_omarchys_menu_is_closed_with_a_click_beside_it(self):
        """It takes no Escape: the menu of the look before stayed open, and the next right-click brought no new one (2026-12-23)."""
        for pixels, beside in (({'reveal': 'omarchy-pin'}, 1), ({'edge': 'bottom'}, 0), (None, 0)):
            did = []
            ctx = SimpleNamespace(target=SimpleNamespace(key=lambda codes: did.append(codes[0])))
            with self.subTest(pixels=pixels), mock.patch.multiple(
                    monitors.tray, _profile=lambda ctx: {'pixels': pixels}, _click_beside=lambda ctx: did.append('beside')):
                monitors._menu_away(ctx, keys=2)
                self.assertEqual(did, ['esc', 'esc'] + ['beside'] * beside)

    def test_every_look_into_the_tray_menu_closes_it_before_the_next(self):
        opened, ctx = [], mock.MagicMock()

        @contextlib.contextmanager
        def menu(ctx):
            self.assertFalse(opened, 'the menu is still open')
            opened.append('menu')
            yield mock.MagicMock()

        def look(ctx, seen, *rest):
            if rest[0].startswith('the menu shows'):
                seen()
                self.assertFalse(opened, rest[0])
        with mock.patch.multiple(monitors, _tray=menu, _menu_away=lambda ctx, keys=1: opened.clear(), _behaves=look, _save=mock.Mock(), _keys=mock.MagicMock(),
                                 _choose_delay=mock.Mock(), _delays=mock.Mock()), mock.patch.object(monitors.tray, '_plasma', return_value=False):
            monitors.tray_delay.__wrapped__(ctx)

    def test_a_menu_that_does_not_come_says_whether_put_gd_was_asked(self):
        did, notes = self.open([3, 3])
        self.assertEqual(did[-3:], ['esc', 'esc', 'failed'])
        self.assertEqual(notes, ['since the right-click on the icon the desktop asked put.gd 0 times for its menu'])
        self.assertIn('asked put.gd 1 times', self.open([3, 4])[1][0])

    def test_put_gd_that_does_not_answer_hides_neither_the_failure_nor_the_open_menu(self):
        did, notes = self.open([3, RecipeBlocked('put.gd does not answer')])
        self.assertEqual(did[-3:], ['esc', 'esc', 'failed'])
        self.assertEqual(notes, ['how often the desktop asked put.gd for its menu is not known: RecipeBlocked'])
        did, notes = self.open([3, 3], lost=RecipeBlocked('the guest does not answer'))
        self.assertEqual((did[-1], notes[-1]), ('failed', 'whether the menu closed is not known: RecipeBlocked'))

    def test_the_window_s_menu_on_monitor_2_too(self):
        """Debian, 2026-12-23: the right-click landed 199 px left of Capture region, in the title bar, and opened Minimize, Maximize, Close."""
        for head, sizes in (1, (1024, 768)), (0, (1280, 800)):
            did = []
            menu = SimpleNamespace(find=lambda words: (None, {'rect': [413, 22, 94, 18]}), before=None)
            ctx = SimpleNamespace(
                recipe='shell.region-menu', environment={'desktop': 'debian-kde-wayland'}, view=lambda *a: None,
                target=SimpleNamespace(capture_image=lambda at: SimpleNamespace(size=sizes), key=lambda codes: None),
                click_drawn=lambda x, y, at, drawn, button: did.append((x, y, at, button)))
            with mock.patch.multiple(monitors, _use_monitor_1=lambda ctx: None, _show=lambda *a: None, _wall=lambda ctx: {}, qcodes=lambda keys: [],
                                     Menu=lambda *a, **how: did.append('look') or menu), \
                    mock.patch.object(monitors.time, 'sleep', lambda s: None):
                next(monitors._window_menu.__wrapped__(ctx, head=head))
            self.assertEqual(did, ['look', *([(512, 384, 1, None)] if head else []), 'look', (460, 31, head, 'right')])

    def test_the_key_that_takes_the_window_to_monitor_2_is_the_desktop_s_own(self):
        right = ['meta_l', 'shift', 'right']
        for desktop, keys in {'ubuntu-gnome-wayland': right, 'kubuntu-kde-wayland': right, 'mint-cinnamon-x11': right,
                              'omarchy-hyprland-wayland': ['meta_l', 'shift', 'ctrl', 'right'], 'debian-lxqt-wayland': None}.items():
            pressed = []
            ctx = SimpleNamespace(
                recipe='shell.region-menu', environment={'desktop': desktop}, view=lambda *a: None, click_drawn=lambda *a, **how: None,
                blocked=mock.Mock(side_effect=RecipeBlocked('no key is known')), target=SimpleNamespace(
                    capture_image=lambda at: SimpleNamespace(size=(1280, 800)), key=pressed.append))
            with self.subTest(desktop=desktop), mock.patch.object(monitors.time, 'sleep', lambda s: None), mock.patch.multiple(
                    monitors, _use_monitor_1=lambda ctx: None, _show=lambda *a: None, _wall=lambda ctx: {},
                    Menu=lambda *a, **how: SimpleNamespace(find=lambda words: (None, {'rect': [413, 22, 94, 18]}))):
                with self.assertRaises(RecipeBlocked) if keys is None else contextlib.nullcontext():
                    next(monitors._window_menu.__wrapped__(ctx, head=1))
                self.assertEqual(pressed, [keys] if keys else [])

    def sent(self, taken=True, windows=1, at=20):
        """What Hyprland is told on NixOS, whose lab guest has no key for it. TAKEN: the window goes there."""
        told, at = [], [at, 50]

        def shell(command):
            if ' dispatch ' in command:
                told.append(shlex.split(command)[-1])
                at[0] += 1280 if taken else 0
                return {'stdout': 'ok'}
            put_gd = [{'address': '0x%d' % n, 'pid': 7, 'at': list(at)} for n in range(windows)]
            return {'stdout': json.dumps([*put_gd, {'address': '0xf', 'pid': 8, 'at': [1300, 50]}])}

        def wait(look, words, timeout):
            if not look():
                raise RecipeFailed(words)

        def blocked(words):
            raise RecipeBlocked(words)
        ctx = SimpleNamespace(shell=shell, geometry=lambda window: {'pid': 7}, wait=wait, blocked=blocked)
        with mock.patch.object(monitors, '_wall', lambda ctx: SimpleNamespace(monitors=({'x': 0}, {'x': 1280}))):
            monitors._send_to_monitor_2(ctx)
        return told

    def test_on_nixos_hyprland_is_told_to_take_the_window_there_and_its_ok_is_not_believed(self):
        self.assertEqual(self.sent(), ['hl.dsp.window.move({ monitor = "+1", follow = true, window = "address:0x0" })'])
        with self.assertRaisesRegex(RecipeBlocked, 'did not take'):
            self.sent(taken=False)
        with self.assertRaisesRegex(RecipeBlocked, 'knows 2 windows'):
            self.sent(windows=2)
        self.assertEqual(self.sent(at=1300), [], 'it is there already, and "+1" would take it back')

    def budgie(self, lines, picture=None, monitors_=({'x': 0, 'y': 0, 'width': 1280, 'height': 800}, {'x': 1280, 'y': 0, 'width': 1024, 'height': 768})):
        """What the check does with the mouse and the keyboard to take put.gd's window to monitor 2 on Budgie. LINES: what it reads on monitor 1."""
        did, looked = [], []
        window = SimpleNamespace(_lines=lambda: (picture, lines), find=lambda words: (None, {'rect': [413, 22, 94, 18]}))
        ctx = SimpleNamespace(
            recipe='shell.region-menu', environment={'desktop': 'fedora-budgie-wayland'}, view=lambda *a: None, click_drawn=lambda *a, **how: None,
            note=did.append, blocked=mock.Mock(side_effect=RecipeBlocked('no empty part')), drag_drawn=lambda start, end, head, drawn: did.append((start, end, head)),
            target=SimpleNamespace(capture_image=lambda at: SimpleNamespace(size=(1280, 800)), key=lambda codes: did.append(codes)))
        with mock.patch.object(monitors.time, 'sleep', lambda s: None), mock.patch.multiple(
                monitors, _use_monitor_1=lambda ctx: None, _show=lambda *a: None, _wall=lambda ctx: SimpleNamespace(monitors=monitors_, get=lambda key: None),
                Menu=lambda ctx, head=0, **how: looked.append(head) or window):
            next(monitors._window_menu.__wrapped__(ctx, head=1))
        return did, looked

    def test_on_budgie_the_mouse_takes_the_window_to_monitor_2(self):
        """2026-12-23: Budgie 10.10.3 has the key Super+Shift+Right and does nothing for it, so the window stayed where it was."""
        # A header as in the kept picture 03-window-on-monitor-2.png: the words of the tabs, then the button with its border.
        picture = Image.new('RGB', (1280, 800), (31, 31, 31))
        draw = ImageDraw.Draw(picture)
        for place in range(12):     # the wallpaper beside the window
            draw.line((place, 0, place, 800), fill=(180 + 3 * place, 200, 230))
        for left, right in ((32, 48), (82, 126), (157, 237), (268, 319), (400, 418), (428, 523)):
            for x in range(left, right, 4):
                draw.line((x, 30, x, 44), fill='white')
        draw.rectangle((389, 15, 592, 59), outline=(120, 120, 120))
        did, looked = self.budgie([{'text': 'Capture region', 'rect': [428, 20, 95, 18]}], picture)
        self.assertEqual(len(did), 1)
        start, end, head = did[0]
        self.assertTrue(325 < start[0] < 385 and 15 < start[1] < 60, 'it takes the header where that is empty: %s' % (start,))
        self.assertEqual((end, head), ((start[0] + 1280, start[1]), 0), 'the whole window goes over, to the same place there')
        self.assertIn(0, looked)
        self.assertEqual(looked[-1], 1, 'the menu is looked for on monitor 2')

    def test_a_header_without_an_empty_part_is_not_dragged(self):
        picture = Image.effect_noise((1280, 800), 90).convert('RGB')
        with self.assertRaises(RecipeBlocked):
            self.budgie([{'text': 'Capture region', 'rect': [428, 20, 95, 18]}], picture)

    def test_a_window_that_is_on_monitor_2_already_is_not_dragged(self):
        did, _ = self.budgie([{'text': 'lab', 'rect': [60, 86, 30, 14]}])
        self.assertEqual(did, ["put.gd's window was not seen on monitor 1, so it was not dragged"])


class TheTrayOnMonitorTwo(unittest.TestCase):
    """monitors.tray_monitor stopped on Hyprland and Budgie before its second half, and its clean-up failed too (#3639)."""
    def run_it(self, desktop, setting="['Virtual-1']", known=True, fails=False):
        """The whole check with a desktop that has one Budgie setting. Gives the tray's monitors, the commands and what the setting is afterwards."""
        self.setting, self.asked, self.trays, self.notes, late = setting, [], [], [], []
        wall = fixture.Fixture(monitors=[{'x': 0, 'y': 0, 'width': 1280, 'height': 800}, {'x': 1280, 'y': 0, 'width': 1024, 'height': 768}], drawn=lambda *a: True)

        def shell(command, **_):
            self.asked.append(command)
            words = shlex.split(command)
            if 'gsettings' not in words:
                return {'returncode': 0, 'stdout': '', 'stderr': ''}
            self.assertEqual(words[:2], ['XDG_CONFIG_HOME=$HOME/.config', 'XDG_RUNTIME_DIR=$PIPEWIRE_RUNTIME_DIR'])     # the desktop's, not the run's
            self.assertEqual(words[4:6], ['com.solus-project.budgie-panel', 'primary-monitor-list'])
            if not known:
                return {'returncode': 1, 'stdout': '', 'stderr': 'No such key “primary-monitor-list”\n'}
            if words[3] == 'set':
                self.setting, = words[6:]
            return {'returncode': 0, 'stdout': self.setting + '\n', 'stderr': ''}

        def blocked(words):
            raise RecipeBlocked(words)

        def capture(ctx, wall, opened, head=0):
            self.trays.append((head, self.setting))
            if head and fails:
                raise RecipeFailed('another picture')
        scope = SimpleNamespace(processes=['picture'], stop=lambda process: self.asked.append('stop ' + process), defer=lambda label, act: late.append(act))
        ctx = SimpleNamespace(environment={'desktop': desktop}, red=False, shell=shell, blocked=blocked, note=self.notes.append,
                              click_drawn=lambda *a: None, _fixture_manager=SimpleNamespace(scope=scope))
        with mock.patch.multiple(monitors, _wall=lambda ctx: wall, _keys=lambda ctx: contextlib.nullcontext(wall), _page=lambda *a: contextlib.nullcontext(),
                                 _show=lambda *a: None, _monitor_from=capture, _older=lambda ctx: None, _all_caught=lambda ctx: None,
                                 _behaves=lambda ctx, look, *a: look()), mock.patch.object(monitors.time, 'sleep', lambda s: None):
            try:
                monitors.tray_monitor.__wrapped__(ctx)
            finally:
                for act in late:    # the run's clean-up comes after the check's own
                    act()

    def test_on_hyprland_nothing_moves_and_the_tray_on_monitor_2_is_used(self):
        for desktop in ('omarchy-hyprland-wayland', 'nixos-hyprland-wayland'):
            self.run_it(desktop)
            self.assertEqual([head for head, _ in self.trays], [0, 1])
            self.assertEqual(self.asked, ['stop picture'])
            self.assertIn('the tray used is the one on monitor 2', self.notes[0])

    def test_budgies_panel_goes_to_monitor_2_and_its_setting_comes_back(self):
        for before in ("['Virtual-1']", '@as []', "['Virtual-1', 'Virtual-2']"):
            self.run_it('fedora-budgie-wayland', before)
            self.assertEqual(self.trays, [(0, before), (1, "['Virtual-2']")])
            self.assertEqual(self.setting, before)

    def test_it_comes_back_after_a_failure_too(self):
        with self.assertRaisesRegex(RecipeFailed, '^another picture$'):
            self.run_it('fedora-budgie-wayland', '@as []', fails=True)
        self.assertEqual((self.trays[-1], self.setting), ((1, "['Virtual-2']"), '@as []'))

    def test_an_older_budgie_says_that_its_panel_stays(self):
        with self.assertRaisesRegex(RecipeBlocked, 'no setting for the monitor that its panel is on .*10.10.3'):
            self.run_it('fedora-budgie-wayland', known=False)
        self.assertEqual(self.trays, [(0, "['Virtual-1']")])
        self.assertFalse([command for command in self.asked if ' set ' in command])

    def test_the_other_desktops_do_what_they_did(self):
        for desktop, there, back in (
                ('debian-kde-wayland', 'kscreen-doctor output.Virtual-2.priority.1 output.Virtual-1.priority.2', 'kscreen-doctor output.Virtual-1.priority.1 output.Virtual-2.priority.2'),
                ('mint-cinnamon-x11', 'xrandr --output Virtual-2 --primary', 'xrandr --output Virtual-1 --primary')):
            self.run_it(desktop)
            self.assertEqual(self.asked, ['stop picture', there, back])


class TheLitRowIsReadToo(unittest.TestCase):
    """Aurora, 2026-12-23: Plasma draws a line around the lit row. "None" stood there, and the reader lost it at every look."""
    def test_the_lines_go_and_the_words_stay(self):
        from PIL import Image, ImageDraw
        words = Image.new('L', (420, 160), 255)
        draw = ImageDraw.Draw(words)
        draw.text((60, 20), 'None', fill=20)
        draw.text((60, 90), '3 seconds', fill=20)
        page = words.copy()
        ImageDraw.Draw(page).rectangle((4, 4, 300, 50), outline=60, width=2)
        self.assertEqual(monitors._no_outlines(page).tobytes(), words.tobytes())
        self.assertEqual(monitors._no_outlines(words).tobytes(), words.tobytes())

    def look(self, plain, bare, label='None', desktop='debian-kde-wayland'):
        """What find() gives for LABEL when the reader sees PLAIN, and BARE without the outlines. It looks four times at most."""
        def wait(look, words, timeout):
            for _ in range(4):
                if found := look():
                    return found
            raise RecipeFailed(words)
        menu = monitors.Menu(SimpleNamespace(wait=wait, environment={'desktop': desktop}, target=SimpleNamespace(capture_image=lambda head: None)))
        rows = lambda texts: ('the picture', [{'text': text} for text in texts])
        menu._lines = lambda outlines=True: rows(plain if outlines else bare)
        with mock.patch.object(monitors, '_save'):
            return menu.find(label)[1]['text']

    def test_omarchys_zero_may_be_read_as_an_8_and_its_5_as_an_s_and_nothing_else_may(self):
        rows, omarchy = ['Capture delay: 3s', 'None', '3 seconds', '5 seconds', '18 seconds'], 'omarchy-hyprland-wayland'
        self.assertEqual(self.look(rows, rows, '10 seconds', omarchy), '18 seconds')
        self.assertEqual(self.look([*rows, '10 seconds'], rows, '10 seconds', omarchy), '10 seconds')
        read = ['Capture delay: 3s', 'None', '3 seconds', 'S seconds', '18 seconds']
        self.assertEqual(self.look(read, read, '5 seconds', omarchy), 'S seconds')
        for read, label, desktop in ((rows, '10 seconds', 'debian-kde-wayland'), ([*rows, '18 seconds'], '10 seconds', omarchy), (['15 seconds'], '10 seconds', omarchy),
                                     (['180 seconds'], '10 seconds', omarchy), (['10 seconds'], '18 seconds', omarchy),
                                     (read, '5 seconds', 'debian-kde-wayland'), (['3 seconds', '8 seconds'], '5 seconds', omarchy), (['5 seconds'], 'S seconds', omarchy)):
            with self.subTest(read=read, label=label, desktop=desktop), self.assertRaises(RecipeFailed):
                self.look(read, read, label, desktop)

    def test_a_row_is_looked_for_both_ways_and_must_still_be_there_once(self):
        self.assertEqual(self.look(['None', '3 seconds'], []), 'None')
        self.assertEqual(self.look(['=', '3 seconds'], ['None', '3 seconds']), 'None')
        for bare in ([], ['None', 'None']):
            with self.assertRaises(RecipeFailed):
                self.look(['='], bare)


class WaybarsRowsOneByOne(unittest.TestCase):
    """NixOS in a VM, 2026-12-23: with the test page's black blocks beside it, "Capture monitor" in the submenu was read as "“apture monitor"."""
    def rows(self, head, corner, width=1280):
        """What the menu on monitor HEAD says. Its rows are known at CORNER plus the place that they have in the picture. WIDTH: monitor 1's."""
        screen, drawn = Image.new('RGB', (1280, 800), 'white'), {(1047, 21): 'Capture region', (1047, 46): 'Other captures', (832, 96): 'Capture monitor'}
        for x in range(608, 832, 64):
            screen.paste((0, 0, 0), (x, 60, x + 24, 140))
        nodes = {at: {'rect': [corner[0] + at[0], corner[1] + at[1], 213, 25]} for at in drawn}
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=lambda at: screen if at == head else None), wait=lambda look, *a, **k: look())
        menu = monitors.Menu(ctx, head)
        menu.told = True
        words = {tuple(node['rect'][:2]): drawn[at] for at, node in nodes.items()}

        def read(ctx, image, rect):
            at = tuple(rect[:2])
            self.assertIn(at, drawn, 'the place in the picture')
            return [{'text': word, 'rect': [20 + 60 * n, 11, 50, 12]} for n, word in enumerate(drawn[at].split())]
        self.assertEqual(len(words), 3)
        old = lambda ctx, submenu=False: [node for at, node in nodes.items() if (at[0] == 832) is submenu]

        def wall(ctx):
            self.assertTrue(head, 'a check with one monitor has no wall')
            return SimpleNamespace(monitors=({'x': 0, 'y': 0}, {'x': width, 'y': 0, 'width': 1280}))
        with mock.patch.multiple(monitors.tray, _old_rows=old, _row_words=read), mock.patch.object(monitors.time, 'sleep'), mock.patch.object(monitors, '_wall', wall):
            return {line['text']: line['rect'] for line in menu._lines()[1]}

    def test_each_row_is_read_by_itself_on_either_monitor(self):
        wanted = {'Capture region': [1061, 24, 110, 12], 'Other captures': [1061, 49, 110, 12], 'Capture monitor': [846, 99, 110, 12]}
        for head, corner, width in ((0, (0, 0), 1280), (1, (1280, 0), 1280), (1, (0, 0), 1280), (1, (1024, 0), 1024), (1, (0, 0), 1024)):
            with self.subTest(head=head, corner=corner, width=width):
                self.assertEqual(self.rows(head, corner, width), wanted)

    def test_the_lit_row_reaches_the_reader_as_dark_words_on_light_too(self):
        for ground, words in (('white', 'black'), ((53, 132, 228), 'white')):
            screen, sent = Image.new('RGB', (300, 60), ground), []
            screen.paste(words, (40, 22, 90, 34))
            with mock.patch.object(monitors.tray, '_ocr', lambda ctx, image, layout: sent.append(image.convert('L'))):
                monitors.tray._row_words(None, screen, [10, 15, 213, 25])
            with self.subTest(ground=ground):
                self.assertEqual([sent[0].getpixel(at) for at in ((0, 0), (12, 12), (50, 20))], [255, 255, 0])


class ASubmenuInItsMenusPlace(unittest.TestCase):
    """Omarchy, 2026-12-23: a shorter submenu took the menu's place, and the page that showed again below it was read with it."""
    def test_only_the_submenu_is_read(self):
        bare = Image.new('RGB', (640, 480), 'white')
        for x in range(20, 640, 64):
            for y in range(20, 480, 64):
                bare.paste((0, 0, 0), (x, y, x + 42, y + 42))
        menu, submenu = bare.copy(), bare.copy()
        for page, bottom, rows in ((menu, 450, 12), (submenu, 240, 6)):
            page.paste((26, 27, 38), (400, 32, 630, bottom))
            for row in range(rows):
                page.paste((192, 202, 245), (437, 50 + row * 30 + (page is submenu) * 6, 530, 60 + row * 30 + (page is submenu) * 6))
        submenu.paste((200, 0, 0), (410, 330, 426, 354))     # the pointer
        submenu.paste((122, 162, 247), (520, 20, 534, 22))   # the lit icon in the bar
        shown, read = [bare], []
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=lambda head: shown[0]), wait=lambda look, *a, **k: look())
        ocr = lambda ctx, page, *rest: read.append(page) or [{'text': 'a row', 'rect': [37, 18, 93, 10]}]
        with mock.patch.object(monitors.tray, '_ocr', ocr), mock.patch.object(monitors.time, 'sleep'):
            opened = monitors.Menu(ctx)
            shown[0] = menu
            image, (line,) = opened._lines()
            self.assertEqual((read[-1].size, line['rect']), ((230, 418), [437, 50, 93, 10]))
            opened.pressed(line, image)
            shown[0] = submenu
            opened._lines()
            self.assertEqual(read[-1].size, (230, 208))
            # What was there before the menu stays the same, however many rows are pressed.
            opened.pressed(line, submenu)
            shown[0] = menu
            opened._lines()
            self.assertIs(opened.bare, bare)


class TheDesktopDrawsItsOwnPointer(unittest.TestCase):
    """Hyprland in a VM draws the pointer into the screen: an arrow on Omarchy, a drop of 25 by 31 on NixOS, 2026-12-23."""
    def test_the_drop_fits_on_nixos_and_nothing_larger(self):
        inside = lambda box, desktop: monitors._inside(box, fixture.pointer_box(desktop, [0, 0, 1280, 800], (600, 560)))
        self.assertTrue(inside((597, 558, 622, 589), 'nixos-hyprland-wayland'))
        self.assertFalse(inside((597, 558, 622, 589), 'omarchy-hyprland-wayland'))
        self.assertFalse(inside((597, 558, 624, 589), 'nixos-hyprland-wayland'))
        self.assertFalse(inside((597, 558, 598, 559), 'kubuntu-kde-wayland'))

    def look(self, desktop, left_over=None, drawn=True, size=(-3, -1, 22, 28)):
        """_nothing_over() on one monitor of 1280 by 800, with the drop where the pointer is. LEFT_OVER: what else is on the page."""
        at, moves, m = [(1240, 740)], [], dict(x=0, y=0, width=1280, height=800)

        def screen(head):
            page = Image.new('RGB', (1280, 800), (0, 128, 64))
            for box in [left_over] * bool(left_over) + [tuple(at[0][i % 2] + size[i] for i in range(4))] * drawn:
                page.paste((20, 200, 230), box)
            return page

        def move(head, x, y):
            at[0] = (x, y)
            moves.append((x, y))
        wall = SimpleNamespace(monitors=[m], move=move, drawn_pointer=lambda rect, at=None, on_screen=False, now=at: fixture.pointer_box(desktop, rect, at or now[0], on_screen))

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)
        seen = lambda: {'clicks': [[640, 30], [640, 400], [1240, 740]], 'keys': ['f']}
        ctx = SimpleNamespace(click_drawn=lambda *a: None, target=SimpleNamespace(key=lambda codes: None, capture_image=screen), expect=expect, note=lambda words: None)
        with mock.patch.multiple(monitors, _wall=lambda ctx: wall, _save=lambda *a: None, _plain_page=lambda *a, **how: contextlib.nullcontext(seen)), \
                mock.patch.object(monitors.time, 'sleep', lambda s: None):
            monitors._nothing_over(ctx)
        return moves

    def test_a_frozen_picture_has_the_pointer_where_it_was_at_the_key_press(self):
        """monitors.frozen_selector on NixOS, 2026-12-23: the drag had moved the pointer on, and only its new place was looked at."""
        rect, page = [200, 180, 700, 500], Image.new('RGBA', (700, 500), (0, 128, 64, 255))
        picture = page.copy()
        picture.paste((20, 200, 230, 255), (397, 378, 422, 409))
        wall = SimpleNamespace(drawn_pointer=lambda rect, at=None: fixture.pointer_box('nixos-hyprland-wayland', rect, at or (900, 680)))

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)
        ctx = SimpleNamespace(expect=expect, note=lambda words: None, frames=())

        def same(**where):
            with mock.patch.multiple(monitors, _wall=lambda ctx: wall, _save=lambda *a: None, _proves=lambda *a: contextlib.nullcontext()):
                monitors._same(ctx, picture, page, 'the region', rect, **where)
        same(at=(600, 560))
        with self.assertRaisesRegex(RecipeFailed, 'it differs inside'):
            same()
        picture.paste((255, 0, 0, 255), (10, 10, 12, 12))
        with self.assertRaisesRegex(RecipeFailed, 'it differs inside'):
            same(at=(600, 560))

    def test_a_page_with_nothing_but_the_pointer_is_free(self):
        self.assertEqual(self.look('nixos-hyprland-wayland'), [(600, 560)])
        self.assertEqual(self.look('omarchy-hyprland-wayland', drawn=False), [])

    def test_budgie_draws_the_pointer_into_the_screen_after_a_recording(self):
        """monitors.bar_other_monitor, 2026-12-23: only the arrow was left on monitor 2, at (983, 708, 997, 730) for the point (984, 708)."""
        arrow = (-1, 0, 13, 22)
        self.assertEqual(self.look('fedora-budgie-wayland', size=arrow), [(600, 560)])
        for left_over in (1241, 741, 1250, 750), (100, 100, 110, 110):
            with self.assertRaisesRegex(RecipeFailed, 'there is something at'):
                self.look('fedora-budgie-wayland', left_over, size=arrow)
        # A picture of put.gd's has no such excuse.
        self.assertIsNone(fixture.pointer_box('fedora-budgie-wayland', [0, 0, 1024, 768], (984, 708)))

    def test_what_lies_under_the_pointer_is_still_found(self):
        for desktop, left_over in (('nixos-hyprland-wayland', (1241, 741, 1250, 750)), ('nixos-hyprland-wayland', (100, 100, 110, 110)), ('kubuntu-kde-wayland', None)):
            with self.assertRaisesRegex(RecipeFailed, 'there is something at'):
                self.look(desktop, left_over)


class TheOtherWindowIsPickedOnHyprland(unittest.TestCase):
    """NixOS and Omarchy, 2026-12-23: no key there goes from monitor to monitor, and the pointer goes along with the window."""
    def run_it(self, follows=False):
        state = {'no_warps': False, 'at': {'x': 640, 'y': 600}, 'active': None}

        def shell(command, cleanup=False):
            reply = 'ok'
            if 'getoption' in command:
                reply = json.dumps({'bool': state['no_warps']})
            elif 'eval' in command:
                state['no_warps'] = 'no_warps = true' in command
            elif 'cursorpos' in command:
                reply = json.dumps(state['at'])
            elif 'clients' in command:
                reply = json.dumps([{'title': 'put.gd geometry head %d' % head, 'address': '0x%d' % head} for head in (0, 1)])
            elif 'dispatch' in command:
                state['active'] = command.split('address:')[1][:3]
                if follows or not state['no_warps']:
                    state['at'] = {'x': 1700, 'y': 400}
            return {'stdout': reply, 'returncode': 0}

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)
        with tempfile.TemporaryDirectory() as out:
            ctx = Broken(out)
            ctx.environment, ctx.shell, ctx.expect = {'desktop': 'nixos-hyprland-wayland'}, shell, expect
            ctx._fixture_manager = SimpleNamespace(scope=SimpleNamespace(defer=lambda *a, **how: None))
            try:
                with active_monitor._picker(ctx) as pick:
                    pick(2)
            finally:
                self.assertFalse(state['no_warps'])
        return state

    def test_the_pointer_stays_and_the_setting_is_put_back(self):
        state = self.run_it()
        self.assertEqual((state['active'], state['at']['x']), ('0x1', 640))

    def test_a_pointer_that_goes_along_is_said(self):
        with self.assertRaisesRegex(RecipeBlocked, 'took the pointer along'):
            self.run_it(follows=True)


if __name__ == '__main__':
    unittest.main()
