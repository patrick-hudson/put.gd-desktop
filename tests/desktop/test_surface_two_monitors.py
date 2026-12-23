"""The two-monitor checks, and the others that use their helpers, keep their own proof."""
import contextlib
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from PIL import Image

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
    def order(self, urgency=1, appears=True, reads=None):
        """The steps of the check when put.gd's messages have this URGENCY. READS: what comes of reading the first one."""
        order, helpers = [], ('_outdated', '_count_from_here', '_wall', '_saved', '_window_menu', '_started', '_tray', '_marked', '_of_monitor_2', '_picture', '_rect')
        sent, self.deferred = iter((4, 5, 6)), []

        def message(ctx, known):
            known.add(one := next(sent))
            return {'id': one, 'hints': {'urgency': urgency}}

        def first(ctx, known):
            order.append('message read, not %s' % known)
            if reads:
                raise reads
            return message(ctx, known)

        def wait(ready, words, **_):
            if not ready():
                error = RecipeFailed('timeout: ' + words)
                error.expected = True
                raise error

        def blocked(words):
            raise RecipeBlocked(words)
        ctx = mock.MagicMock()
        ctx.call.side_effect = lambda *_: {'document': {'preferences': mock.MagicMock(get=lambda key: mock.ANY)}}
        ctx.notifications.return_value = [{'id': 3}]
        ctx.wait, ctx.blocked = wait, blocked
        ctx._fixture_manager.scope.defer = lambda label, back: self.deferred.append(back) or order.append('clean-up is sure')
        with mock.patch.multiple(monitors, **{name: mock.MagicMock() for name in helpers}), \
                mock.patch.object(monitors, 'marker', mock.MagicMock()), mock.patch.object(monitors.time, 'sleep'), \
                mock.patch.object(monitors, '_message_read', first), mock.patch.object(monitors, '_refusal', message), \
                mock.patch.object(monitors, '_leaves_nothing', lambda *_: order.append('nothing left')), \
                mock.patch.object(monitors, '_close_window', lambda ctx: order.append('window closed')), \
                mock.patch.object(monitors, '_afterwards', lambda ctx: order.append('looked')), \
                mock.patch.multiple(monitors.tray, _banners_on=lambda ctx: order.append('notifications on'), no_banner=lambda ctx: order.append('message closed'),
                                    _gnomes_banner=lambda ctx, new: order.append('banner %d there' % new['id']) or appears, _banner_open=lambda ctx, notice: True,
                                    _next_banner_can_come=lambda ctx, gone: order.append('banner %d gone' % gone['id'])):
            try:
                monitors.gnome_outdated(ctx)
            finally:
                self.steps = order
        return order

    def test_before_anything_is_looked_for_on_the_monitors(self):
        # Since #3384 a refusal is an ordinary notification, which the lab's GNOME guests don't show by themselves (Fedora, 2026-12-23, run 1d22).
        # Each later one has to have come before it can be gone: the next menu is read beside it otherwise.
        self.assertEqual(self.order(), ['notifications on', 'clean-up is sure', 'message read, not {3}', 'nothing left', 'banner 4 gone', 'banner 5 there', 'nothing left', 'banner 5 gone',
                                        'banner 6 there', 'nothing left', 'banner 6 gone', 'window closed', 'message closed', 'looked'])

    def test_an_urgent_one_stays_until_a_person_closes_it(self):
        self.assertFalse([step for step in self.order(urgency=2) if 'gone' in step])

    def test_a_later_banner_that_gnome_does_not_show_is_no_fault_of_put_gds(self):
        with self.assertRaisesRegex(RecipeBlocked, 'GNOME did not show the banner of the refusal'):
            self.order(appears=False)

    def test_after_a_failure_too_no_banner_stays(self):
        with self.assertRaisesRegex(RecipeFailed, 'cut'):
            self.order(reads=RecipeFailed('cut'))
        self.assertEqual(self.steps, ['notifications on', 'clean-up is sure', 'message read, not {3}'])     # so before the notifications go off again
        with mock.patch.object(monitors.tray, '_pointer_away') as away:
            back, = self.deferred
            self.assertEqual((back.func, back.args[1]), (monitors.tray._leave_no_banner, {3}))
            away.assert_not_called()


class WhatGnomeShowsOfTheMessage(unittest.TestCase):
    """GNOME cuts an ordinary notification to one line. What a person has to do must be in that line (#3663)."""
    TODAY = {'id': 4, 'at': 104.0, 'sender': ':1.42', 'server': ':1.10', 'timeout': -1, 'summary': 'Finished with errors', 'hints': {'urgency': 1, 'x-putgd-warning': True},
             'body': 'Update the put.gd GNOME extension to capture one monitor, repeat a region or delay a capture. Log out and back in once to load the new version.'}
    # As it was read off GNOME's banner on Fedora, 2026-12-23, run 2fb3.
    CUT = 'f put.gd Just now x Finished with errors Update the put.gd GNOME extension to capture one monitor, repe... a'
    PROPOSED = {**TODAY, 'summary': 'Log out and back in once',
                'body': "This loads put.gd's updated GNOME extension. Until then it can't capture one monitor, repeat a region or delay a capture."}
    IN_THE_TEXT = {**TODAY, 'body': 'Log out and back in once to use the new version. Until then one monitor, a repeat of a region and a delay are unavailable.'}

    def read(self, notice, *shown, closed=None, over=False, known=()):
        """The real _message_read when the banner reads SHOWN, one look after the other. Returns the message."""
        self.moved, self.saved, looks, clock = [], [], [], [0.0]

        def wait(ready, words, timeout=10):
            until = clock[0] + timeout
            while clock[0] < until:
                if over:
                    raise Stopped('recipe deadline exceeded')
                if found := ready():
                    return found
                clock[0] += 1
            error = RecipeFailed('timeout: ' + words)
            error.expected = True
            raise error

        def expect(right, words):
            if not right:
                error = RecipeFailed(words)
                error.expected = True
                raise error

        def blocked(words):
            raise RecipeBlocked(words)

        def reads(ctx, image):
            looks.append(1)
            return [shown[min(len(looks), len(shown)) - 1]]
        rows = [{**self.TODAY, 'id': 3, 'summary': 'Saved locally', 'body': 'Saved locally', 'hints': {'urgency': 1}}, *([{**notice, 'closed': closed}] if notice else [])]
        # There is no accessible and no click here: the check touches nothing.
        ctx = SimpleNamespace(wait=wait, expect=expect, blocked=blocked, notifications=lambda: rows, target=SimpleNamespace(capture_image=lambda head: 'the screen'))
        self.known = {3, *known}
        with mock.patch.object(monitors, '_wall', lambda ctx: SimpleNamespace(move=lambda *place: self.moved.append(place))), \
                mock.patch.object(monitors, '_proves', lambda *_: contextlib.nullcontext()), mock.patch.object(monitors, '_banner_reads', reads), \
                mock.patch.object(monitors, '_save', lambda ctx, label, image: self.saved.append((label, image))):
            try:
                return monitors._message_read(ctx, self.known)
            finally:
                self.assertEqual((self.moved, self.saved if not over else [('message', 'the screen')]), ([(0, 600, 560)], [('message', 'the screen')]))

    def test_todays_message_is_cut_before_it_says_what_to_do(self):
        with self.assertRaisesRegex(RecipeFailed, "without opening put.gd's banner .*; cut: log out, and back in; it reads: .*repe\\.\\.\\."):
            self.read(self.TODAY, self.CUT)

    def test_other_words_in_another_order_pass(self):
        for notice, shown in ((self.PROPOSED, "put.gd Just now Log out and back in once This loads put.gd's updated GNOME extension. Until then it..."),
                              (self.IN_THE_TEXT, 'Finished with errors 1og out and back 1n once to use the new ver...'),
                              ({**self.IN_THE_TEXT, 'body': 'Log out, then log in again. Until then no single monitor, repeated region or delay.'}, 'Finished with errors Log out, then log in ag...'),
                              ({**self.TODAY, 'hints': {'urgency': 2}}, 'Finished with errors ' + self.TODAY['body'])):     # nightly 9898's is urgent, and so open
            with self.subTest(shown=shown):
                self.assertEqual(self.read(notice, shown)['id'], 4)
                self.assertEqual(self.known, {3, 4})

    def test_half_of_what_to_do_is_not_enough(self):
        body = 'To load the new version, log out and back in once. Until then one monitor, a repeat of a region and a delay are unavailable.'
        with self.assertRaisesRegex(RecipeFailed, 'cut: and back in;'):
            self.read({**self.TODAY, 'body': body}, 'Finished with errors To load the new version, log out and ba...')

    def test_a_word_that_the_reader_missed_is_no_fault_of_put_gds(self):
        for slip in ('Finished with errors Log cut and back in once to use the new ver...', 'Finished with errors Log out and bock in once to use the new ver...'):
            with self.subTest(slip=slip):
                with self.assertRaisesRegex(RecipeBlocked, 'could not be read for certain'):
                    self.read(self.IN_THE_TEXT, slip)
                self.read(self.IN_THE_TEXT, slip, 'Finished with errors Log out and back in once to use the new ver...')      # the next look reads it

    def test_only_put_gds_own_banner_counts(self):
        """Another program's, an empty screen, or put.gd's while its text isn't drawn yet."""
        for shown in ('Software Updates ready to install', '', 'put.gd Just now Finished with errors'):
            with self.subTest(shown=shown), self.assertRaisesRegex(RecipeBlocked, 'could not be read for certain'):
                self.read(self.TODAY, shown)

    def test_the_banner_is_open_still_after_the_picture(self):
        for shown in (self.CUT, ''):
            with self.subTest(shown=shown):
                with self.assertRaisesRegex(RecipeBlocked, 'closed or was replaced'):
                    self.read(self.TODAY, shown, closed={'reason': 2, 'at': 105.0})
                with self.assertRaisesRegex(RecipeFailed, 'put.gd leaves its banner there'):
                    self.read(self.TODAY, shown, closed={'reason': 3, 'at': 105.0, 'by': 'put.gd'})

    def test_what_is_unavailable_is_in_the_message_that_put_gd_sends(self):
        for left, missing in (('one monitor', 'one monitor'), ('repeat', 'a repeat'), ('region', 'of a region'), ('delay', 'a delay')):
            with self.subTest(left=left), self.assertRaisesRegex(RecipeFailed, 'message that put.gd sends .*; missing: %s$' % missing):
                self.read({**self.PROPOSED, 'body': self.PROPOSED['body'].replace(left, '')}, self.PROPOSED['summary'] + ' This loads')

    def test_the_failure_on_purpose_stays_one(self):
        """An extension that is up to date takes the picture: put.gd sends nothing about a failure, or only what was there before."""
        for case in ({'notice': None}, {'notice': self.TODAY, 'known': (4,)}, {'notice': {**self.TODAY, 'id': None}}):
            with self.subTest(case=case), self.assertRaisesRegex(RecipeFailed, 'put.gd sends a message about the refusal'):
                self.read(**case)

    def test_the_end_of_the_time_stays_what_it_is(self):
        with self.assertRaisesRegex(Stopped, 'deadline'):
            self.read(self.TODAY, self.CUT, over=True)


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

    def look(self, plain, bare):
        """What find() gives when the reader sees PLAIN, and BARE without the outlines. It looks four times at most."""
        def wait(look, words, timeout):
            for _ in range(4):
                if found := look():
                    return found
            raise RecipeFailed(words)
        menu = monitors.Menu(SimpleNamespace(wait=wait, target=SimpleNamespace(capture_image=lambda head: None)))
        rows = lambda texts: ('the picture', [{'text': text} for text in texts])
        menu._lines = lambda outlines=True: rows(plain if outlines else bare)
        with mock.patch.object(monitors, '_save'):
            return menu.find('None')[1]['text']

    def test_a_row_is_looked_for_both_ways_and_must_still_be_there_once(self):
        self.assertEqual(self.look(['None', '3 seconds'], []), 'None')
        self.assertEqual(self.look(['=', '3 seconds'], ['None', '3 seconds']), 'None')
        for bare in ([], ['None', 'None']):
            with self.assertRaises(RecipeFailed):
                self.look(['='], bare)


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
