#!/usr/bin/env python3
"""Review recipe contracts: kept-time arithmetic and the target-side verifier. Not acceptance evidence."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import contextlib
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof
from tools.lab.surface_driver import api
from tools.lab.surface_driver.target import Target
from tools.lab.surface_driver.api import Frame, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.context import DriverContext
from tools.lab.surface_driver import fixtures
from tools.lab.surface_driver.fixtures import recordings
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.recipes import dialogs, events, recording, review, selectors
from tools.lab.surface_driver.redact import Redactor


def run_target_python(script, *, timeout):
    source = script.split('\n', 1)[1].rsplit('\n', 2)[0]
    stdout, stderr = StringIO(), StringIO()
    code = 0
    with redirect_stdout(stdout), redirect_stderr(stderr):
        try:
            exec(source, {})
        except SystemExit as error:
            code = error.code
    return {'returncode': code, 'stdout': stdout.getvalue(), 'stderr': stderr.getvalue()}


class TheSizeOfTheReviewWindow(unittest.TestCase):
    def sized(self, kind, size=(915, 554), fullscreen=2, **monitor):
        """What Hyprland was told, what put.gd was asked for, and the window at the end. This Hyprland does what each call says."""
        window = {'title': 'Review recording — put.gd', 'address': '0xab', 'monitor': 0, 'fullscreen': fullscreen, 'floating': False, 'at': [0, 0], 'size': [1920, 1080]}
        monitor = {'id': 0, 'x': 0, 'y': 0, 'width': 1920, 'height': 1080, 'scale': 1, 'transform': 0, 'reserved': [0, 30, 0, 0], **monitor}
        told, asked = [], []

        def shell(command):
            if '-j' in command:
                return {'returncode': 0, 'stdout': json.dumps([{'title': 'another', 'address': '0xcd'}, window] if 'clients' in command else [monitor])}
            name, words = re.search(r'hl\.dsp\.window\.(\w+)\(\{(.*?)\}\)', command).groups()
            given = dict(re.findall(r'(\w+)="?([^",]+)', words))
            self.assertEqual(given['window'], 'address:0xab')
            told.append(name)
            if name == 'fullscreen':
                window['fullscreen'] &= ~{'maximized': 1, 'fullscreen': 2}[given['mode']]
            elif name == 'float':
                window['floating'] = True
            elif window['floating'] and not window['fullscreen']:
                window[{'resize': 'size', 'move': 'at'}[name]] = [int(given['x']), int(given['y'])]
            return {'returncode': 0, 'stdout': ''}

        def call(method, params):
            if params['action'] == 'resize':
                asked.append([params['width'], params['height']])
            return {'size': (asked or [window['size']])[-1]}

        def wait(test, words):
            found = test()
            self.assertTrue(found, words)
            return found
        review._sized(SimpleNamespace(profile={'compositor': {'kind': kind}}, shell=shell, call=call, wait=wait, expect=self.assertTrue), 'one', list(size))
        return told, asked, window

    def test_hyprland_itself_floats_the_window_and_gives_it_the_size(self):
        # put.gd asked for it alone, and Hyprland went on counting the window as large as the screen.
        for fullscreen, first in ((0, []), (1, ['fullscreen']), (2, ['fullscreen']), (3, ['fullscreen'] * 2)):
            told, asked, window = self.sized('hyprctl', fullscreen=fullscreen)
            self.assertEqual((told, asked), (first + ['float', 'resize', 'move'], []))
            self.assertEqual((window['size'], window['at']), ([915, 554], [502, 278]))

    def test_it_lies_on_the_screen_and_clear_of_the_panel(self):
        self.assertEqual(self.sized('hyprctl', width=1280, height=720, scale=1.25)[2]['at'], [54, 30])      # 1024x576 with a panel of 30
        self.assertEqual(self.sized('hyprctl', size=(1920, 1080))[2]['at'], [0, 30])        # as large as the screen: its lower end is off it
        self.assertEqual(self.sized('hyprctl', transform=1)[2]['at'], [82, 698])            # turned: 1080x1920
        self.assertEqual(self.sized('hyprctl', x=1920)[2]['at'], [2422, 278])

    def test_elsewhere_put_gd_does(self):
        told, asked, _ = self.sized('kwin-script')
        self.assertEqual((told, asked), ([], [[915, 554]]))


class TheEditsListInAWideWindow(unittest.TestCase):
    def sizes(self, kind, size, *monitors):
        """The sizes the check gives the review window that opens with SIZE."""
        given, rows = [], iter([[], ['the cover'], []] * 2)
        shell = lambda command: {'returncode': 0, 'stdout': json.dumps([{'width': 1920, 'height': 1080, 'scale': 1, 'transform': 0, 'reserved': [0, 30, 0, 0], **m} for m in monitors or ({},)])}
        ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, shell=shell, keys=Mock(), expect=self.assertTrue, wait=lambda test, words: self.assertTrue(test(), words))
        with patch.multiple(review, _open=lambda ctx: 'one', _add=Mock(), _state=lambda ctx, rid: {'size': size}, _sized=lambda ctx, rid, size, words: given.append(size),
                            _rows=lambda ctx: next(rows), _press_button=Mock(), _frame=Mock(), _each=lambda ctx, act, look: (act(), look()), _tell=Mock()):
            review.edits_panel(ctx)
        self.assertEqual(given[0], [1100, 700])
        return given[1]

    def test_on_hyprland_it_has_room_beside_the_panel(self):
        self.assertEqual(self.sizes('hyprctl', [1920, 1080]), [1600, 900])
        self.assertEqual(self.sizes('hyprctl', [1300, 1000]), [1300, 900])
        self.assertEqual(self.sizes('hyprctl', [1600, 900], {'width': 1600, 'height': 900}), [1600, 870])
        self.assertEqual(self.sizes('hyprctl', [1536, 864], {'scale': 1.25}), [1536, 834])
        self.assertEqual(self.sizes('hyprctl', [1920, 1080], {}, {'width': 1280, 'height': 800, 'reserved': [40, 0, 0, 0]}), [1240, 800])      # whichever monitor it is on

    def test_elsewhere_it_gets_its_own_size_back(self):
        self.assertEqual(self.sizes('kwin-script', [1920, 1080]), [1920, 1080])


class ARecordingLongEnoughToZoomTwice(unittest.TestCase):
    def test_the_check_of_the_zoom_takes_the_longer_recording(self):
        scope, asked = Mock(), []

        def capture(scope, scene, *, seconds, automatic=False):
            asked.append(seconds)
            raise RecipeBlocked('far enough')
        with patch.object(recordings, 'capture', capture):
            for name in ('recording', 'recording-long'):
                with self.assertRaises(RecipeBlocked):
                    fixtures.FACTORIES[name](scope)
        # put.gd offers a third level from 8 px * pictures / width > 2 on; the strip of the smallest window is 876 px wide.
        self.assertEqual(asked[0], 6)
        self.assertGreater(8 * asked[1] * 30 / 876, 2)
        self.assertLess(8 * asked[0] * 30 / 876, 2)
        zoom, = (r for r in api.REGISTRY if r.name == 'review.timeline_zoom')
        self.assertEqual(zoom.needs, ('recording-long',))


class MintGivesNoObjectNames(unittest.TestCase):
    def ctx(self, *nodes):
        def accessible(query):
            return [n for n in nodes if query.get('objectName') in (None, n['objectName'])]

        def wait(ready, words):
            if not ready():
                raise RecipeFailed(words)
        return Mock(accessible=accessible, geometry=lambda window: {'pid': 1}, wait=wait, red=False)

    def test_the_fit_button_is_found_by_its_words_there(self):
        self.assertEqual(review._fit_button(self.ctx({'objectName': 'pictureZoomFit', 'name': 'Fit · 162%'})), 'pictureZoomFit')
        self.assertEqual(review._fit_button(self.ctx({'objectName': '', 'name': 'Fit · 162%'})), 'text-glob:Fit · *')

    def test_the_button_for_the_other_server_is_found_by_its_words_there(self):
        ask = lambda **node: review._by_words(self.ctx(node), 'uploadLimitSwitch', 'Upload to * instead')
        self.assertEqual(ask(objectName='uploadLimitSwitch', name='any'), 'uploadLimitSwitch')
        self.assertEqual(ask(objectName='', name='Upload to loopback instead'), 'text-glob:Upload to * instead')

    def test_the_notice_is_found_by_what_it_is_called_there(self):
        inspected = {'stopReason': 'budget', 'stopDetails': {'limit': 1}}
        notice, other = {'objectName': '', 'name': 'Why the recording stopped', 'rect': [0, 0, 600, 20]}, {'objectName': '', 'name': 'Upload', 'rect': [0, 0, 600, 20]}

        def runs(*nodes):
            with patch.object(review, '_open', return_value='r'), patch.object(review, '_inspect', return_value=inspected), patch.object(review, '_frame'), \
                    patch.object(review, '_state', return_value={'notice': 'raise Largest file in Settings'}):
                review.stop_notice(self.ctx(*nodes))
        runs(notice, other)
        runs({**notice, 'objectName': 'notice', 'name': 'any'}, other)
        for nodes in ([other], [], [notice, {**other, 'objectName': 'upload'}]):
            with self.assertRaisesRegex(RecipeFailed, 'the notice is on screen'):
                runs(*nodes)


    def test_buttons_whose_words_are_not_their_name_are_found_there(self):
        for node, found in (({'objectName': 'playSpeed', 'name': 'any'}, 'playSpeed'), ({'objectName': '', 'name': 'Playback speed'}, 'text-glob:Playback speed')):
            ctx = self.ctx(node)
            review._press_button(ctx, 'playSpeed')
            ctx.click.assert_called_once_with(found, window='review')

    def test_those_names_are_what_put_gd_tells_screen_readers(self):
        import re
        window = (ROOT / 'src/record/ReviewWindow.cpp').read_text()
        words = dict(re.findall(r'^\[record\.review_window\.(\w+)\]\ntext = "(.*)"', (ROOT / 'src/strings/en/record.toml').read_text(), re.MULTILINE))
        for name, spoken in review.SPOKEN.items():
            member = re.search(r'(\w+)->setObjectName\("' + name + '"\)', window)[1]
            made = re.search(r'\b' + member + r' = tool\((.*)', window)[1]
            self.assertIn(spoken, [words.get(key) for key in re.findall(r'review_window::(\w+)\(', made)], name)

    def test_the_play_button_is_looked_for_by_what_it_is_called_now(self):
        for playing, name in ((False, 'Play'), (True, 'Pause')):
            known, clicked = {'play': {'name': 'Play', 'role': 'push button'}}, []
            ctx = SimpleNamespace(profile={'live_controls': known})
            ctx.click = lambda control, window, offset: clicked.append((control, ctx.profile['live_controls'][control]['name']))
            with patch.object(review, '_state', return_value={'playing': playing}):
                review._press_play(ctx, 'r')
            self.assertEqual((clicked, ctx.profile['live_controls']), ([('play', name)], known))


class TheSizeOfThePicture(unittest.TestCase):
    """The pictures don't tell a good run from a red one, so the widths are written down, also the wrong one."""
    def widths(self, red, stuck=False):
        now, found = {'width': 600}, []

        class Context(PressesInTurn.Context):
            def click(self, button, window):
                if not stuck:
                    now['width'] = {'pictureZoomActual': 960, 'fit': 600}[button]

            def geometry(self, window):
                return {}
        ctx = Context(red)
        with patch.object(review, '_open', return_value='r'), patch.object(review, '_state', lambda ctx, rid: {'video': {'rect': [0, 0, now['width'], 400]}}), \
                patch.object(review, '_inspect', return_value={'canvas': [960, 640]}), patch.object(review, '_counter', return_value=77), \
                patch.object(review, '_fit_button', return_value='fit'), patch.object(review.in_turn, 'found', lambda ctx, **what: found.append(what)):
            said = None
            try:
                review.picture_zoom(ctx)
            except RecipeFailed as error:
                said = str(error)
        return [(row['at'], row['width_drawn']) for row in found], said

    def test_each_look_writes_down_the_width_it_saw(self):
        start = ('the start, which is Fit', 600)
        self.assertEqual(self.widths(False), ([start, ('after 100%', 960), ('after Fit', 600)], None))
        rows, said = self.widths(True)
        self.assertEqual(rows, [start, ('after 100%', 600), ('after 100%', 960), ('after Fit', 960), ('after Fit', 600)])
        self.assertIn('100% draws every pixel as one', said)
        self.assertEqual(self.widths(False, stuck=True)[0], [start, ('after 100%', 600)])


class PressesInTurn(unittest.TestCase):
    """A red run leaves out every press once, makes it after that, and fails at the end with all it missed."""

    class Context(DriverContext):
        def __init__(self, red):
            self.red, self.broken, self.lamps, self.recipe = red, False, [], Mock(red=selectors._in_turn)
            self.evidence = Mock()

        def wait(self, predicate, what, timeout=10.0, interval=.2):
            self.expect(predicate(), 'timeout: ' + what)

        note = _prove = lambda self, text: None

    def switches(self, ctx, blind=False):
        for name in ('first', 'second'):
            selectors._each(ctx, lambda: ctx.lamps.append(name), lambda: ctx.wait(lambda: blind or name in ctx.lamps, name + ' is on'))
        selectors._broken(ctx, lambda ctx: ctx.lamps.clear(), lambda: ctx.expect(len(ctx.lamps) == 2, 'both stay on'))
        selectors._tell(ctx)

    def test_an_ordinary_run_presses_once(self):
        ctx = self.Context(False)
        self.switches(ctx)
        self.assertEqual(ctx.lamps, ['first', 'second'])

    def test_a_red_run_names_every_miss(self):
        ctx = self.Context(True)
        with self.assertRaisesRegex(RecipeFailed, '^3 left out .*: first is on; second is on; both stay on$'):
            self.switches(ctx)

    def test_a_check_that_sees_nothing_missing_proves_nothing(self):
        with self.assertRaisesRegex(RecipeBlocked, 'says yes without the press'):
            self.switches(self.Context(True), blind=True)


class AButtonOfANewLine(unittest.TestCase):
    """review.status_actions on NixOS, #3722: nothing said where the click right after Ctrl+Z went."""

    def press(self, *places):
        looks, order, found, now = iter(places), [], [], [0.0]

        class Context(DriverContext):
            _deadline, _check_time, _stop_if_over, _prove = 1e9, lambda self: None, lambda self, words: None, lambda self, words: None

            def __init__(self):
                pass

            def geometry(self, window):
                return {'pid': 7}

            def accessible(self, query):
                rect = next(looks)
                order.append(rect)
                return [{'role': 'button', 'rect': rect}] if rect else []

            def click(self, control, window):
                order.append(control)

            def shell(self, command):
                return {'stdout': '866, 122\n'}
        clock = Mock(monotonic=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0] + s))
        with patch.object(review, '_state', return_value={'statusRow': [{'text': 'GIF is limited'}]}), patch.object(review.in_turn, 'found', lambda ctx, **what: found.append(what)), \
                patch('tools.lab.surface_driver.context.time', clock):
            review._press_new(Context(), 'r', 'Use MP4 (H.264)')
        return order, found

    def test_the_click_waits_until_the_button_stays(self):
        order, found = self.press(None, [0, 0, 100, 30], [812, 110, 108, 24], [812, 110, 108, 24])
        self.assertEqual(order[-3:], [[812, 110, 108, 24], [812, 110, 108, 24], 'text:Use MP4 (H.264)'])
        self.assertEqual((found[0]['the_pointer_is_at'], found[0]['the_button_was_at'][-1]), ('866, 122', [[812, 110, 108, 24]]))

    def test_one_that_never_stays_is_said_and_the_click_decides(self):
        order, found = self.press(*([n, 0, 10, 10] for n in range(100)))
        self.assertEqual((order[-1], found[0]['never_at_one_place']), ('text:Use MP4 (H.264)', 'Use MP4 (H.264)'))


class NoPictureWhileAClipRuns(unittest.TestCase):
    """#3084: our pictures of the screen make a virtual machine's screen stall, so none is taken while a clip that is judged runs."""

    def setUp(self):
        self.taken = []
        self.out = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def context(self, red):
        ctx = PressesInTurn.Context(red)
        ctx.recipe.configure_mock(interactions=('bar.record',), checks=())
        ctx.out, ctx.frames, ctx.broken = self.out / 'run', [], red
        ctx.evidence = SimpleNamespace(out=ctx.out, redactor=Redactor())

        def frame(label):
            self.taken.append(label)
            ctx.frames.append(Frame(label, label.replace(' ', '_') + '.png', None, None))
            (ctx.out / ctx.frames[-1].path).write_bytes(b'png')
        ctx.frame = frame
        ctx.out.mkdir(exist_ok=True)
        return ctx

    def proof(self, ctx, words, right=True, said=None):
        selectors._proof(ctx, 'bar.record', words, lambda: (ctx.expect(right, words), said)[1])

    def test_every_proof_has_its_file_and_it_is_from_that_moment(self):
        ctx = self.context(False)
        selectors._runs(ctx)
        self.proof(ctx, 'it records', said={'state': 'recording', 'durationUs': 7, 'target': 'x'})
        self.assertEqual(self.taken, [])
        selectors._stands(ctx)
        self.proof(ctx, 'it is paused')
        self.assertEqual(self.taken, ['it is paused'])
        self.assertEqual([(p['shown_by'], p.get('file')) for p in proof.read(ctx.out)['shown']], [('it records', 'found.json'), ('it is paused', 'it_is_paused.png')])
        self.assertEqual(json.loads((ctx.out / 'found.json').read_text()), [{'shown': 'it records', 'put gd says': {'state': 'recording', 'durationUs': 7}}])

    def test_a_test_that_ends_the_clip_itself_gets_a_picture(self):
        ctx = self.context(False)
        selectors._runs(ctx)
        selectors._proof(ctx, 'bar.record', 'it is paused', lambda: selectors._stands(ctx))
        self.assertEqual((self.taken, proof.read(ctx.out)['shown'][0]['file']), (['it is paused'], 'it_is_paused.png'))

    def test_a_break_that_was_missed_meanwhile_gets_no_picture_and_a_failure_gets_one(self):
        ctx = self.context(True)
        ctx._missed = []
        selectors._runs(ctx)
        selectors._without(ctx, lambda: self.proof(ctx, 'it is paused', right=False))
        selectors._stands(ctx)
        self.assertEqual((self.taken, ctx._missed), ([], ['it is paused']))
        selectors._runs(ctx)
        ctx._missed = None
        with self.assertRaises(RecipeFailed):
            self.proof(ctx, 'it goes on', right=False)
        self.assertEqual(self.taken, ['it goes on'])

    def test_a_recording_by_mcp_that_fails_leaves_the_next_check_its_pictures(self):
        ctx = self.context(False)
        with patch.object(recording, 'while_shown', lambda *_: contextlib.nullcontext()), patch.object(recording, '_inspect', side_effect=RecipeFailed('gone')), \
                self.assertRaises(RecipeFailed):
            recording._mcp_take(ctx, lambda *_: None, 'r', None)
        self.assertFalse(ctx._clip_runs)


class DropDownList(unittest.TestCase):
    """The open list is found by the ids of its items, or without ids on Mint; other list items are left alone where ids exist."""

    def picked(self, rows, wanted, late=0):
        """The keys that were pressed. LATE: so many looks still tell of the choice before."""
        ctx, keys, looks = Mock(), [], []
        order = sorted(range(len(rows)), key=lambda i: rows[i][2])
        first = next((k for k, i in enumerate(order) if rows[i][3]), 0)
        told = first - 1 if late else first

        def accessible(query):
            looks.append(1)
            now = told if len(looks) <= late else first + keys.count('Down') - keys.count('Up')
            return [{'name': n, 'accessibleId': a, 'rect': [0, y, 90, 20], 'unclipped_rect': None, 'states': {'selected': order.index(i) == now}}
                    for i, (n, a, y, _) in enumerate(rows)]
        ctx.accessible.side_effect = accessible
        ctx.keys.side_effect = lambda *pressed: keys.extend(pressed)
        ctx.wait.side_effect = lambda test, what: test() or self.fail(what)
        ctx.expect.side_effect = lambda ok, what: ok or self.fail(what)
        with patch.object(selectors.time, 'sleep'):
            selectors.pick_from_list(ctx, 7, wanted)
        self.assertEqual(rows[order[first + keys.count('Down') - keys.count('Up')]][0], next(r[0] for r in rows if r[0].startswith(wanted)))
        return tuple(keys)

    def test_with_and_without_ids(self):
        for name in ('Bar.QComboBoxPrivateContainer', '', None):
            rows = [('Animated GIF', name, 60, False), ('Compatible video — MP4', name, 20, True), ('Browser video — WebM', name, 40, False)]
            self.assertEqual(self.picked(rows, 'Animated GIF'), ('Down', 'Down', 'Return'))
        with self.assertRaisesRegex(AssertionError, 'the open list offers'):
            self.picked([('Animated GIF', 'History.list', 20, True)], 'Animated GIF')
        with self.assertRaisesRegex(AssertionError, 'the open list offers'):
            self.picked([('Compatible video — MP4', '', 20, True)], 'Animated GIF')

    def test_a_list_that_tells_late_what_is_marked(self):
        rows = [('Compatible', '', 20, False), ('Smaller', '', 40, True), ('Browser', '', 60, False), ('Animated GIF', '', 80, False), ('Animated WebP', '', 100, False)]
        for late in (1, 2):
            self.assertEqual(self.picked(rows, 'Browser', late)[-1], 'Return')

    def test_the_format_box_goes_by_its_choice_and_role_only_where_it_has_no_id(self):
        choice = {'name': 'MP4 (H.265)', 'role': 'combo box'}
        for name, found in (('', choice), (None, choice), ('Footer.format', None)):
            ctx, clicks = Mock(profile={'live_controls': {}}), []
            ctx.accessible.return_value = [{'name': 'MP4 (H.265)', 'accessibleId': name}]
            selectors.click_format_box(ctx, 7, lambda box: clicks.append((box, ctx.profile['live_controls'].get('format'))))
            self.assertEqual(clicks, [('format', found)])
            self.assertEqual(ctx.profile, {'live_controls': {}})


class StepsOfOneFrame(unittest.TestCase):
    """put.gd's viewer shows the first frame at or after the playhead (#3502). Clips of 23 December 2026: some began 142 ms off
    their own clock, and some held the same picture in two frames in a row."""
    FPS = 30

    def ctx(self, numbers=None, counts='nearest', pixel=0, red=False):
        numbers = numbers or [1000 + 4 * i for i in range(210)]
        time_of = lambda i: round(i * 1e6 / self.FPS)
        shown = lambda: next(i for i in range(len(numbers)) if round(i * 1000 / self.FPS) >= round(ctx.playhead / 1000))

        def blocked(why, issue=None):
            raise RecipeBlocked(why)

        def expect(holds, words, issue=None):
            if not holds:
                error = RecipeFailed(words)
                error.expected, error.issue = True, issue
                raise error

        def wait(ready, words, timeout=10, interval=0, known=None):
            expect(value := ready(), words)
            return value

        def press(ctx, name):
            step = {'nextFrame': 1, 'previousFrame': -1}[name]
            ctx.playhead = time_of((shown() if counts == 'shown' else round(ctx.playhead * self.FPS / 1e6)) + step)

        def click_at(x, y):
            ctx.playhead = round(x + pixel)
        ctx = SimpleNamespace(playhead=0, notes=[], blocked=blocked, expect=expect, wait=wait, click_at=click_at, break_here=lambda: None, red=red,
                              _each_frame={'one': [[round(i * 1000 / self.FPS), n] for i, n in enumerate(numbers)]})
        ctx.note = ctx.notes.append
        if red:
            ctx._missed = []
        for name, stand_in in {'_state': lambda ctx, rid: {'playheadUs': ctx.playhead, 'preview': {'shownUs': 1, 'stale': False}},
                               '_strip': lambda ctx, rid: (None, lambda moment: (moment, 0)), '_press_button': press,
                               '_counter': lambda ctx, rid, label: numbers[shown()], 'time': Mock()}.items():
            patcher = patch.object(review, name, stand_in)
            patcher.start()
            self.addCleanup(patcher.stop)
        return ctx

    def step(self, ctx, step=1):
        review._step_between(ctx, 'one', self.FPS, step, 'nextFrame' if step > 0 else 'previousFrame')

    def test_a_step_that_counts_from_the_nearest_frame_is_the_known_fault(self):
        for step, words in (1, 'the next frame button'), (-1, 'the previous frame button'):
            with self.subTest(step), self.assertRaisesRegex(RecipeFailed, words) as raised:
                self.step(self.ctx(), step)
            self.assertEqual(raised.exception.issue, review.STEP_BETWEEN)

    def test_one_that_counts_from_the_frame_on_screen_passes(self):
        for step in 1, -1:
            ctx = self.ctx(counts='shown')
            self.step(ctx, step)
            self.assertIn('from frame 147.25: the picture goes from 1592 to %d' % (1592 + 4 * step), ctx.notes[0])

    def test_a_press_that_is_left_out_is_missed(self):
        ctx = self.ctx(counts='shown', red=True)
        self.step(ctx)
        self.assertEqual(ctx._missed, ['the time moves on'])

    def test_a_click_that_lands_on_a_frame_says_nothing(self):
        with self.assertRaisesRegex(RecipeBlocked, 'no click on the filmstrip left the playhead'):
            self.step(self.ctx(pixel=10_000))

    def test_the_place_has_four_different_pictures_in_a_row(self):
        numbers = [1000 + 4 * i for i in range(200)]
        numbers[141] = numbers[140]
        index, around = review._moving(self.ctx(numbers), 'one', self.FPS)[0]
        self.assertIn(index, (138, 142))
        self.assertEqual(around, numbers[index - 1:index + 3])
        with self.assertRaisesRegex(RecipeBlocked, 'no four different pictures'):
            review._moving(self.ctx([1000 + 4 * (i // 2) for i in range(200)]), 'one', self.FPS)

    def test_the_picture_of_a_moment_is_the_one_that_the_recording_holds_there(self):
        ctx = self.ctx([1017] * 5 + [1000 + 4 * i for i in range(5, 200)])
        ctx.playhead = 5_000_000
        self.assertEqual(review._shows(ctx, 'one', 'there', 1017, 5_000_000), 1600)     # 17 more than its first picture lets expect
        for off in -200_000, 200_000:
            with self.assertRaisesRegex(RecipeFailed, 'the picture of that moment'):
                review._shows(ctx, 'one', 'there', 1017, 5_000_000 + off)

    def test_after_retry_preview_it_is_the_picture_that_the_recording_holds_a_second_in(self):
        """review.preview_error on Fedora and Budgie, 2026-12-23: put.gd showed the right picture, 111 and 112 numbers after the first one."""
        for first, there, before in (1395, 1506, 2175), (756, 868, 1521):
            ctx = self.ctx([first] * 6 + [there - 4 * (30 - i) for i in range(6, 200)])
            review._a_second_in(ctx, 'one', there, first, before)
            for shown, earlier in (there - 8, before), (there + 9, before), (before, before), (there, there):    # the last: it was there already
                with self.assertRaisesRegex(RecipeFailed, 'the one recorded a second in: %d after %d, where the recording has %d' % (shown, first, there)):
                    review._a_second_in(ctx, 'one', shown, first, earlier)


class ChangedCover(unittest.TestCase):
    def test_the_id_goes_beside_the_cover_because_putgd_refuses_it_inside(self):
        cover = {'id': 'a', 'kind': 'solid', 'rect': [10, 20, 30, 40], 'start': 0, 'end': 9}
        with patch.object(review, 'edit_now') as sent:
            review._moved_cover(Mock())
        self.assertEqual(sent.call_args.args[1]({'masks': [cover]}),
                         {'op': 'updateMask', 'maskId': 'a', 'mask': {'kind': 'solid', 'rect': [40, 20, 30, 40], 'start': 0, 'end': 9}})


class StoppedEarly(unittest.TestCase):
    """A red run that ends before its last break is no failure on purpose, whatever it missed by then (from Text's checks)."""

    def run_it(self, red, last):
        ctx = PressesInTurn.Context(red)
        ctx.recipe = Mock(red=selectors._in_turn)

        def check(ctx):
            selectors._each(ctx, lambda: ctx.lamps.append('on'), lambda: ctx.expect('on' in ctx.lamps, 'it is on'))
            ctx.expect(last, 'the export ends')
            selectors._tell(ctx)
        with patch.object(selectors.api, 'recipe', return_value=lambda function: function):
            selectors.recipe('review.cut', red=selectors._in_turn)(check)(ctx)

    def test_a_plain_test_that_fails_after_the_first_break(self):
        with self.assertRaisesRegex(RecipeBlocked, 'it stopped before every break was made: the export ends'):
            self.run_it(True, last=False)

    def test_a_run_that_came_to_its_end_is_a_failure(self):
        with self.assertRaisesRegex(RecipeFailed, '^1 left out .*: it is on$'):
            self.run_it(True, last=True)

    def test_an_ordinary_run_only_fails(self):
        self.run_it(False, last=True)
        with self.assertRaisesRegex(RecipeFailed, '^the export ends$'):
            self.run_it(False, last=False)

    def test_every_check_that_breaks_one_thing_after_the_other_has_it(self):
        from tools.lab.surface_driver.recipes import recording
        for module in (selectors, review, recording):
            for found in api.REGISTRY:
                if found.function.__module__ == module.__name__ and found.red is selectors._in_turn:
                    self.assertTrue(hasattr(found.function, '__wrapped__'), found.function.__name__)
                    self.assertTrue(any(name in found.function.__wrapped__.__code__.co_names + found.function.__wrapped__.__code__.co_freevars
                                        for name in ('_tell', '_selector_cancelled', '_steps', '_switches')), found.function.__name__)


class Proofs(unittest.TestCase):
    """What a pass shows, its red run misses with the same words, and each has the screen as it was at that answer."""

    class Context(PressesInTurn.Context):
        def __init__(self, red, out):
            super().__init__(red)
            self.recipe.interactions, self.recipe.checks, self.out, self.frames = ['review.cut'], [], out, []

        def frame(self, label):
            path = '%d.png' % len(self.frames)
            (self.out / path).write_text(','.join(self.lamps))
            self.frames.append(Frame(label, path, None, None))

    def test_a_miss_of_something_that_is_not_broken_proves_nothing(self):
        with tempfile.TemporaryDirectory() as folder:
            ctx = self.Context(True, Path(folder))
            selectors._broken(ctx, lambda _: None, lambda: selectors._proof(ctx, 'review.cut', 'cut', lambda: ctx.expect(False, 'it is cut')))
            missed = proof.read(ctx.out)['missed']
            with self.assertRaisesRegex(RecipeBlocked, 'nothing was broken at this moment.*: it is still cut'):
                selectors._proof(ctx, 'review.cut', 'still cut', lambda: ctx.expect(False, 'it is still cut'))
            self.assertEqual([p['shown_by'] for p in missed], ['cut'])
            self.assertEqual(ctx._missed, ['cut; it is cut'])       # the words of the proof first, then what its test said
            self.assertEqual(proof.read(ctx.out)['missed'], missed)

    def run_it(self, red):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        out = Path(folder.name) / 'run'
        out.mkdir()
        ctx = self.Context(red, out)
        for name in ('button', 'key'):
            selectors._each(ctx, lambda: ctx.lamps.append(name), lambda: selectors._proof(
                ctx, 'review.cut', 'cut by the ' + name, lambda: ctx.wait(lambda: name in ctx.lamps, name + ' has cut')))
        return {kind: [(p['name'], p['shown_by'], (out / p['file']).read_text()) for p in parts] for kind, parts in proof.read(out).items()}

    def test_a_pass(self):
        self.assertEqual(self.run_it(False), {'missed': [], 'shown': [
            ('review.cut', 'cut by the button', 'button'), ('review.cut', 'cut by the key', 'button,key')]})

    def test_its_failure_on_purpose(self):
        self.assertEqual(self.run_it(True)['missed'], [('review.cut', 'cut by the button', ''), ('review.cut', 'cut by the key', 'button')])


class RecordingIsNew(unittest.TestCase):
    """A recording's own test comes first, with the load of the machine beside it; then the marker."""

    def ctx(self, *stolen):
        """A pattern that shows 0 at second 0; the STOLEN share of the processor time in each of the looks at it."""
        ctx, looks = PressesInTurn.Context(False), iter(stolen)
        ctx.recipe.interactions, ctx.recipe.checks, ctx.proved, ctx.notes = ['bar.stop'], [], [], []
        ctx.note, ctx.clock, ctx.counters = ctx.notes.append, 100., [0, 0, 0., 0]
        ctx.programs, ctx.call = {}, lambda *_: {'progress': {'framesDelivered': 40, 'framesCaptured': 31, 'frameRate': 30, 'bytes': 9}}
        ctx._fixture_manager = Mock(scope=Mock(values=['counter-desktop'], root='/run'))
        ctx.asked, ctx.before, ctx.during = [], 60, 60       # pictures a second that the pattern draws
        ctx.fixture = lambda _: SimpleNamespace(began=100., command=ctx.asked.append)
        ctx.wait = lambda look, *_, **__: look()

        def shell(command, **_):
            if command.startswith('grep') and 'drawn' in command:
                since, until = map(float, ctx.asked[-1].split()[1:])
                rate = ctx.before if until <= ctx.pressed else ctx.during
                rows = [{'state': 'drawn', 'since': 0, 'until': 1, 'pictures': 7},
                        {'state': 'drawn', 'since': since, 'until': until, 'pictures': round((until - since) * rate)}]
                return {'returncode': 0, 'stdout': '\n'.join(map(json.dumps, rows))}
            if 'proc/stat' not in command:
                return {'returncode': 0, 'stdout': str(ctx.clock)}
            lines = []
            for _ in range(int(command.split()[-1]) + 1):
                ctx.clock += 1
                share = next(looks, stolen[-1])
                ctx.counters = [ctx.counters[0] + 1000, ctx.counters[1] + share * 10, ctx.clock, ctx.counters[3]]
                lines.append(json.dumps([*ctx.counters, ctx.programs]))
            return {'returncode': 0, 'stdout': '\n'.join(lines)}
        ctx.shell = shell
        return ctx

    def record(self, ctx, problems=(), old=0, slow=True, few=(), **plan):
        with recordings.while_shown(ctx, 'one', 'first'):
            first = (ctx.clock - 100) * recordings.RATE
        ctx.clock += 5
        with recordings.while_shown(ctx, 'one', 'last'):
            last = (ctx.clock - 100) * recordings.RATE
        ends = {'first': [0, first - old, 0], 'last': [0, last - old, 0], 'slow': [p for p in problems if p not in few] if slow else [], **({'few': list(few)} if few else {})}
        ctx.pressed = first / recordings.RATE
        with patch.object(recordings, 'grade', return_value=(list(problems), ends)), patch.object(recordings, 'real_size', return_value=[1, 1]):
            return recordings.grade_source(ctx, 'one', 'clip', [0, 0, 1, 1], **plan)

    def test_the_numbers_of_all_frames_are_kept_for_the_review_checks_and_not_noted(self):
        ctx, each = self.ctx(0), [[0, 7], [33, 11]]
        with patch.object(recordings, 'grade', return_value=([], {'each': each})), patch.object(recordings, 'real_size', return_value=[1, 1]):
            facts = recordings.grade_source(ctx, 'one', 'clip', [0, 0, 1, 1])[1]
        self.assertEqual((ctx._each_frame, 'each' in facts, 'each' in ctx.notes[-1]), ({'one': each}, False, False))

    def test_where_our_own_pictures_held_it_up_only_its_smoothness_is_left_out(self):
        problems, facts = self.record(self.ctx(0), problems=['it is late'], timed=False)
        self.assertEqual((problems, facts['notJudged']), ([], ['it is late']))
        self.assertEqual(self.record(self.ctx(0), problems=['a ring is in it'], slow=False, timed=False)[0], ['a ring is in it'])
        self.assertEqual(self.record(self.ctx(0), problems=['it is late'])[0], ['it is late'])

    def test_too_few_pictures_are_the_machine_s_only_when_it_was_slow_before(self):
        """NixOS and Omarchy in virtual machines, 2026-12-23: 4 to 13 different pictures a second, and nobody knew who was slow."""
        few, both = 'the recorded pattern does not move: 40 different pictures in 150 frames', 'pattern %s times a second before the recording and %s times during it'
        for before, during, others, blocked in (
                (12, 9, (), True), (12, 9, ['it is late'], True),   # slow already, with nothing recording
                (12, 9, ['a ring is in it'], False),                # that is never the machine's fault
                (60, 9, (), False), (30, 9, (), False),             # slow only while put.gd recorded
                (60, 60, (), False)):                               # never slow: put.gd took too few
            with self.subTest(before=before, during=during, others=others):
                ctx = self.ctx(0)
                ctx.before, ctx.during = before, during
                grade = lambda: self.record(ctx, problems=[few, *others], few=[few], slow='it is late' in others)
                if blocked:
                    with self.assertRaisesRegex(RecipeBlocked, 'too slow to judge a recording on, also with nothing recording: .*' + both % (float(before), float(during))):
                        grade()
                else:
                    problems, facts = grade()
                    self.assertIn(both % (float(before), float(during)), problems[0])
                    self.assertEqual((facts['drawnBefore'], facts['drawnDuring']), (before, during))

    def test_a_slow_desktop_excuses_nothing_in_a_clip_that_has_its_pictures(self):
        ctx = self.ctx(0)
        ctx.before = ctx.during = 12
        self.assertEqual(self.record(ctx, problems=['it is late'])[0], ['it is late'])
        self.assertEqual(self.record(self.ctx(0))[0], [])

    def test_a_recording_whose_timing_was_not_judged_does_not_claim_that_it_ran_in_real_time(self):
        for timed, says in ((True, 'the recording shows the chosen area, moving, in real time'),
                            (False, 'the recording shows the chosen area, moving, but how smoothly was not judged')):
            ctx = Mock()
            inspected = {'target': {'rect': [0, 0, 640, 320]}, 'canvas': [640, 320]}
            with patch.multiple(selectors, _inspect=lambda *_: inspected, _env=lambda _: {'rect': [0, 0, 640, 320]}, keep_source=Mock(), _new=Mock(),
                                grade_source=Mock(return_value=([], {}))):
                selectors._recorded(ctx, 'one', timed=timed)
            ctx.expect.assert_called_once_with(True, says)

    def to_edit(self, *graded):
        """The recording the review checks edit, with these gradings of one recording after the other; and what put.gd was told."""
        ids, graded, calls, ctx = iter(('one', 'two', 'three')), list(graded), [], self.ctx(0)
        ctx.fixture, ctx._ids, ctx.catalog = lambda name: Mock(rect=[0, 0, 1, 1]), {}, Mock()
        ctx.call = lambda method, params=None: calls.append((method, (params or {}).get('id'))) or {'active': None}
        ctx.wait = lambda ready, what, timeout: self.assertTrue(ready(), what)

        def grade(ctx, identity, *_, **__):
            answer = graded.pop(0)
            if isinstance(answer, str):
                raise recordings.Late(answer, identity)
            return answer
        with patch.multiple(recordings, capture=lambda *_, **__: (next(ids), None), keep_source=lambda ctx, identity: 'copy of ' + identity,
                            grade_source=grade, review_catalog=Mock()):
            made = recordings.recording(SimpleNamespace(ctx=ctx, root='/run'))
        return made, [call for call in calls if call[0] == 'recording.cancel'], ctx.notes

    LATE = ['it is late'], {'slow': ['it is late']}

    def test_a_late_recording_to_edit_is_made_once_more_and_no_oftener(self):
        """review.window_close on Fedora, 2026-12-23: a recording like those of #3381 kept a check from running that only closes the window."""
        for first in (self.LATE, 'the host was busy with something else'):
            made, cancelled, notes = self.to_edit(first, ([], {}))
            self.assertEqual((made.id, made.source, cancelled), ('two', 'copy of two', [('recording.cancel', 'one')]))
            self.assertRegex(notes[-1], 'because of the first one: (.* it is late|the host was busy)')
            with self.assertRaises(RecipeBlocked):
                self.to_edit(first, self.LATE, ([], {}))
        self.assertEqual(self.to_edit(([], {}))[1:], ([], []))

    def test_a_recording_that_is_wrong_in_any_other_way_is_not_made_again(self):
        with self.assertRaisesRegex(RecipeFailed, 'the picture is another one'):
            self.to_edit((['it is late', 'the picture is another one'], {'slow': ['it is late']}), ([], {}))

    def test_it_says_how_many_pictures_of_the_screen_were_taken_meanwhile(self):
        ctx = self.ctx(0)
        ctx.target = Mock(pictures_taken=3)
        with recordings.while_shown(ctx, 'one', 'first'):
            pass
        ctx.target.pictures_taken = 5
        with recordings.while_shown(ctx, 'one', 'last'):
            pass
        self.assertEqual(ctx._load['one']['picturesMeanwhile'], 2)

    def test_a_new_one_passes_and_says_how_busy_the_machine_was(self):
        ctx = self.ctx(0, 0, 1)
        facts = self.record(ctx)[1]
        self.assertEqual((facts['stolen'], facts['waited']), (1.0, 0.0))
        self.assertIn('"stolen": 1.0', ctx.notes[-1])
        with tempfile.TemporaryDirectory() as folder:
            ctx.out = Path(folder) / 'run'
            recordings.is_new(ctx, 'one')
            self.assertEqual([p['name'] for p in proof.read(ctx.out)['shown']], [proof.MARKER])

    def test_it_says_which_programs_kept_the_machine_busy_and_what_put_gd_counted(self):
        ctx = self.ctx(0)
        ctx.programs = {'7 100': ['Hyprland', 50.], '8 100': ['old', 9.]}
        with recordings.while_shown(ctx, 'one', 'first'):
            began = ctx.clock
        # One more of the same name, and another program that took over the number of one that ended.
        ctx.programs = {'7 100': ['Hyprland', 53.], '9 200': ['Hyprland', 1.], '8 300': ['putgd-record', 2.], '10 1': ['idle', 0.]}
        ctx.clock = began + 3
        with recordings.while_shown(ctx, 'one', 'last'):
            pass
        self.assertEqual(ctx._load['one']['busiest'], {'Hyprland': 100, 'putgd-record': 50})
        self.assertEqual(ctx._load['one']['putgd'], {'framesDelivered': 40, 'framesCaptured': 31, 'frameRate': 30})

    def test_a_put_gd_that_does_not_tell_its_counts_changes_nothing_about_the_recording(self):
        ctx = self.ctx(0)
        ctx.call = Mock(side_effect=RecipeFailed('recording.inspect was refused'))
        problems, facts = self.record(ctx)
        self.assertEqual((problems, 'putgd' in facts), ([], False))
        self.assertTrue(any('how many pictures put.gd got from the desktop is not known' in note for note in ctx.notes))

    def test_the_programs_of_this_machine_can_be_read(self):
        with tempfile.TemporaryDirectory() as folder:
            script = Path(folder) / 'cover_player.py'
            script.write_text('print(flush=True)\nwhile True: pass')
            pattern = subprocess.Popen([sys.executable, str(script), '--title', 'made up'], stdout=subprocess.PIPE)
            self.addCleanup(lambda: (pattern.kill(), pattern.wait(), pattern.stdout.close()))
            pattern.stdout.readline()
            before, after = (json.loads(line) for line in subprocess.run(
                [sys.executable, '-c', recordings.PROCESSOR, '1'], capture_output=True, text=True, check=True).stdout.splitlines())
        # By its own number: on a busy machine eight others may have used more.
        one = next(one for one in after[4] if one.split()[0] == str(pattern.pid))
        (name, began), (_, ended) = before[4][one], after[4][one]
        self.assertEqual(name, 'cover_player.py')
        self.assertTrue(0 < ended - began < 1.5 * (after[2] - before[2]), (began, ended))      # seconds, not ticks

    def test_only_the_name_of_a_program_is_kept(self):
        text = 'import time; print(flush=True); time.sleep(60)'
        with tempfile.TemporaryDirectory() as folder:
            tool, odd, script, viewer = (Path(folder) / name for name in ('tool', '--key=private.py', 'private.py', 'python_viewer'))
            for one in (tool, odd, script):
                one.write_text(text)
            viewer.symlink_to(sys.executable)       # another program, by its name
            there = []
            for words in (['-c', text + '\n# private.py'], ['-c' + text + '\n# private.py'], ['-c' + text + '\n# /private.py'],
                          ['-u', str(tool), 'private.py'], ['-Xkey=private.py', str(tool)], [str(tool), 'private.py'],
                          [str(tool), '--key=private.py'], [str(odd)]):
                there.append((words, sys.executable, '^python[0-9.]*$'))
            there.append(([str(script)], str(viewer), '^python_viewer$'))
            started = []
            for words, program, _ in there:
                started.append(subprocess.Popen([program, *words], stdout=subprocess.PIPE))
                self.addCleanup(lambda one=started[-1]: (one.kill(), one.wait(), one.stdout.close()))
                started[-1].stdout.readline()
            told = json.loads(subprocess.run([sys.executable, '-c', recordings.PROCESSOR, '0'], capture_output=True, text=True, check=True).stdout)[4]
        names = {one.split()[0]: name for one, (name, _) in told.items()}
        for (words, _, expected), one in zip(there, started):
            with self.subTest(words=words):
                self.assertRegex(names[str(one.pid)], expected)

    def test_the_eight_that_used_most_are_named(self):
        before = [0, 0, 0., 0, {}]
        after = [0, 0, 10., 0, {'%d 1' % n: ['p%d' % n, float(n)] for n in range(12)}]
        self.assertEqual(recordings._busiest(before, after), {'p%d' % n: 10 * n for n in range(11, 3, -1)})

    def viewer(self, hold=0, back=0, held='held'):
        """A physical desktop whose wall viewer answers so; what was asked of it stands in ctx.viewer."""
        ctx = self.ctx(0)
        ctx.placement, ctx.viewer, ctx.ends, plain = 'native', [], [], ctx.shell
        ctx.target = SimpleNamespace(physical=True, pictures_taken=0, before_picture=None)
        ctx._fixture_manager.scope.defer = lambda label, function, **_: ctx.ends.append(function)

        def shell(command, **how):
            if recordings.VIEWER not in command:
                return plain(command, **how)
            holding = 'systemd-run' in command
            ctx.viewer.append('hold' if holding else 'back')
            return {'returncode': hold if holding else back, 'stdout': '' if holding else held}
        ctx.shell = shell
        return ctx

    def test_the_wall_s_viewer_is_held_still_only_while_it_records_and_the_result_says_so(self):
        ctx = self.viewer()
        with recordings.while_shown(ctx, 'one', 'first'):
            self.assertEqual(ctx.viewer, ['hold'])
        with recordings.while_shown(ctx, 'one', 'last'):
            self.assertEqual(ctx.viewer, ['hold'])
        self.assertEqual(ctx.viewer, ['hold', 'back'])
        self.assertIn('"wallViewer": "held still, except for our own pictures"', self.record(ctx) and ctx.notes[-1])
        self.assertEqual((ctx.viewer, len(ctx.ends)), (['hold', 'back'] * 2, 1))

    def test_it_goes_on_when_the_check_ends_before_the_recording_does(self):
        ctx = self.viewer()
        with recordings.while_shown(ctx, 'one', 'first'):
            pass
        ctx.ends[0]()
        ctx.ends[0]()
        self.assertEqual(ctx.viewer, ['hold', 'back'])

    def test_it_goes_on_for_a_picture_and_is_held_again_after_it(self):
        ctx, seen = self.viewer(), []
        ctx.target._read_display = lambda *_: seen.append(list(ctx.viewer))
        with recordings.while_shown(ctx, 'one', 'first'):
            pass
        Target.capture_image.__wrapped__(ctx.target)
        self.assertEqual((seen, ctx.viewer), ([['hold', 'back']], ['hold', 'back', 'hold']))
        with recordings.while_shown(ctx, 'one', 'last'):
            pass
        self.assertEqual((ctx.viewer[3:], ctx._load['one']['wallViewer']), (['back'], 'held still, except for our own pictures'))
        Target.capture_image.__wrapped__(ctx.target)
        self.assertEqual(ctx.viewer[4:], [], 'nothing is recorded any more')

    def test_it_is_held_again_after_a_picture_that_failed(self):
        ctx = self.viewer()
        ctx.target._read_display = Mock(side_effect=TimeoutError)
        with recordings.while_shown(ctx, 'one', 'first'):
            pass
        with self.assertRaises(TimeoutError):
            Target.capture_image.__wrapped__(ctx.target)
        self.assertEqual(ctx.viewer, ['hold', 'back', 'hold'])

    def test_the_result_says_when_it_was_not_still_all_the_time(self):
        for let_go, held in ((True, 'held'), (False, '')):      # for good, or by its own time limit
            with self.subTest(let_go=let_go):
                ctx = self.viewer(held=held)
                with recordings.while_shown(ctx, 'one', 'first'):
                    pass
                if let_go:
                    ctx.target.before_picture()
                with recordings.while_shown(ctx, 'one', 'last'):
                    pass
                self.assertEqual((ctx.viewer, ctx._load['one']['wallViewer']), (['hold', 'back'], 'held still for only a part of it'))

    def test_a_desktop_without_that_viewer_is_left_alone(self):
        ctx = self.viewer(hold=4)
        self.assertNotIn('wallViewer', self.record(ctx)[1])
        self.assertEqual(ctx.viewer, ['hold'])
        ctx = self.viewer()
        ctx.placement = 'guest'
        self.assertNotIn('wallViewer', self.record(ctx)[1])
        self.assertEqual(ctx.viewer, [])

    def test_a_viewer_that_cannot_be_held_or_does_not_go_on_blocks_the_check(self):
        ctx = self.viewer(hold=1)
        with self.assertRaisesRegex(RecipeBlocked, 'could not be held still'):
            self.record(ctx)
        self.assertEqual(ctx.viewer, ['hold', 'back'])
        with self.assertRaisesRegex(RecipeBlocked, 'did not go on after the recording'):
            self.record(self.viewer(back=1))

    def test_each_check_of_a_run_lets_it_go_at_its_own_end(self):
        ctx = self.viewer()
        for number in (1, 2):
            with recordings.while_shown(ctx, 'one', 'first'):       # and it breaks off, or cancels the recording
                pass
            self.assertEqual(len(ctx.ends), number)
            ctx.ends[-1]()
            self.assertEqual(ctx.viewer, ['hold', 'back'] * number)
            ctx._fixture_manager.scope = Mock(values=['counter-desktop'], root='/run', defer=ctx._fixture_manager.scope.defer)      # as after a check

    def test_a_let_go_that_was_cut_off_is_made_up_for(self):
        for cut in (TimeoutError, KeyboardInterrupt):
            for again in ('the end of the check', 'the picture after it'):
                with self.subTest(cut=cut.__name__, again=again):
                    ctx = self.viewer()
                    ctx.target._read_display = lambda *_: None
                    with recordings.while_shown(ctx, 'one', 'first'):
                        pass
                    answers, ctx.shell = ctx.shell, Mock(side_effect=cut)
                    with self.assertRaises(cut):
                        recordings.viewer_back(ctx)
                    ctx.shell = answers
                    if again == 'the end of the check':
                        ctx.ends[0]()
                    else:
                        Target.capture_image.__wrapped__(ctx.target)
                    self.assertEqual(ctx.viewer[:2], ['hold', 'back'])

    def test_it_goes_on_even_when_the_unit_that_held_it_is_gone(self):
        with tempfile.TemporaryDirectory() as folder:
            state, stand_in = Path(folder) / 'state', Path(folder) / 'systemctl'
            state.write_text('frozen')
            stand_in.write_text('#!/bin/sh\ncase "$*" in\n*is-active*|*stop*) exit 3;;\n*thaw*) echo running > %s;;\n*show*) cat %s;;\nesac\n' % (state, state))
            stand_in.chmod(0o755)
            ran = subprocess.run(['sh', '-c', recordings.LET_GO], env={**os.environ, 'PATH': folder + ':' + os.environ['PATH']}, capture_output=True, text=True)
            self.assertEqual((ran.returncode, ran.stdout, state.read_text()), (0, '', 'running\n'))

    def test_an_older_one_is_refused(self):
        ctx = self.ctx(0)
        self.record(ctx, old=10 * recordings.RATE)
        with tempfile.TemporaryDirectory() as folder, self.assertRaisesRegex(RecipeFailed, 'the picture is new'):
            ctx.out = Path(folder) / 'run'
            recordings.is_new(ctx, 'one')

    def test_a_wrong_one_on_a_busy_machine_says_nothing_about_putgd(self):
        self.assertEqual(self.record(self.ctx(0), ['frames are missing'])[0], ['frames are missing'])
        with self.assertRaisesRegex(RecipeBlocked, '40.0 % of the processor time was missing during the recording. frames are missing'):
            self.record(self.ctx(0, 0, 40), ['frames are missing'])
        self.assertEqual(self.record(self.ctx(0, 0, 40))[0], [], 'one that is right in spite of it counts')
        self.assertEqual(self.record(self.ctx(0, 0, 40), ['its size is wrong'], slow=False)[0], ['its size is wrong'], 'the load explains no size')
        self.assertEqual(self.record(self.ctx(0, 0, 40), ['it is older'], its_own=False)[0], ['it is older'], 'nor another recording')

    def test_nothing_is_recorded_while_the_host_is_busy(self):
        ctx = self.ctx(40)
        with patch.object(recordings.time, 'sleep'), patch.object(recordings.time, 'monotonic', side_effect=range(0, 200, 10)), \
                self.assertRaisesRegex(RecipeBlocked, 'the host is busy with something else: 40.0 %'):
            self.record(ctx)
        with patch.object(recordings.time, 'sleep'):
            self.record(self.ctx(40, 40, 40, 0))        # it calms down


class BarIsGone(unittest.TestCase):
    """The bar is its window, whatever it says: while put.gd finishes a recording it has no button any more."""

    REVIEW, BAR = 'Review recording (putgd-record)', selectors.BAR_TITLE + ' (putgd-record)'

    def ask(self, question, listed, tree=(), red=False):
        ctx = PressesInTurn.Context(red)
        ctx.accessible = Mock(side_effect=lambda query: [{'rect': None}] if query['name'] in tree else [])     # not even its place is known
        if red:
            ctx.break_here()
        with patch.object(selectors.leftovers, 'windows', return_value=listed):
            question(ctx)
        return ctx

    def stands(self, ctx):
        selectors._bar_stands(ctx, lambda: selectors._no_bar(ctx))

    def test_the_review_window_is_not_the_bar(self):
        self.ask(selectors._no_bar, [self.REVIEW])

    def test_a_bar_in_the_window_list_is_not_gone(self):
        with self.assertRaisesRegex(RecipeFailed, 'the bar is gone'):
            self.ask(selectors._no_bar, [self.REVIEW, self.BAR])

    def test_a_bar_listed_without_its_title_or_not_at_all_is_not_gone(self):
        for listed in (['no name (putgd-record)'], [], None):       # KDE and Hyprland, Budgie, nothing lists windows
            with self.subTest(listed), self.assertRaisesRegex(RecipeFailed, 'the bar is gone'):
                self.ask(selectors._no_bar, listed, tree=[selectors.BAR_TITLE])

    def test_a_desktop_that_never_shows_the_bar_does_not_count_as_gone(self):
        for listed in (['no name (putgd-record)'], [], None):
            with self.subTest(listed), self.assertRaisesRegex(RecipeFailed, 'the bar is listed while it stands'):
                self.ask(self.stands, listed)

    def test_an_empty_tree_does_not_count_as_gone(self):
        after = lambda ctx: selectors._no_bar(ctx, beside='Review recording*')
        self.ask(after, None, tree=['Review recording*'])
        with self.assertRaisesRegex(RecipeFailed, 'the bar is gone'):
            self.ask(after, None)

    def test_a_tree_that_does_not_answer_does_not_count_as_gone(self):
        ctx = PressesInTurn.Context(False)
        ctx.accessible = Mock(side_effect=RecipeBlocked('AT-SPI: unavailable'))
        with patch.object(selectors.leftovers, 'windows', return_value=None), self.assertRaises(RecipeBlocked):
            selectors._no_bar(ctx)

    def test_a_red_run_misses_the_bar_that_stands(self):
        self.assertEqual(self.ask(self.stands, [], tree=[selectors.BAR_TITLE], red=True)._missed, ['the bar is gone'])


class SelectorIsGone(unittest.TestCase):
    """GNOME Shell draws the screenshot selector itself. No screen reader is told of it, so only the Shell can say whether it is there."""

    NONE = RecipeBlocked('geometry: RuntimeError: live window match is missing or ambiguous (0 matches)')

    def ctx(self, *, shell=None, tree=False, kind='gnome-lab-witness'):
        ctx = PressesInTurn.Context(False)
        ctx.profile = {'compositor': {'kind': kind}}
        ctx.accessible = Mock(return_value=[{'rect': [0, 0, 100, 100]}] if tree else [])
        ctx._probe = Mock(side_effect=shell or [{'x': 0}] * 9)
        ctx.blocked = Mock(side_effect=lambda reason, **_: (_ for _ in ()).throw(RecipeBlocked(reason)))
        return ctx

    def test_a_selector_that_only_the_shell_knows_is_not_gone(self):
        selectors._selector_stands(self.ctx())
        with self.assertRaisesRegex(RecipeFailed, 'the selector is gone from the screen'):
            selectors._selector_closed(self.ctx())

    def test_it_is_gone_when_neither_knows_it(self):
        selectors._selector_closed(self.ctx(shell=self.NONE))

    def test_other_desktops_ask_the_tree_for_screen_readers(self):
        with self.assertRaisesRegex(RecipeFailed, 'the selector is gone from the screen'):
            selectors._selector_closed(self.ctx(tree=True, kind='kwin-script'))
        ctx = self.ctx(kind='kwin-script')
        selectors._selector_closed(ctx)
        ctx._probe.assert_not_called()

    def test_a_shell_that_does_not_answer_does_not_count_as_gone(self):
        with self.assertRaisesRegex(RecipeBlocked, 'did not answer'):
            selectors._selector_closed(self.ctx(shell=RecipeBlocked('geometry: RuntimeError: compositor witness (gnome-shell) did not answer Selector within 3 s')))

    def test_a_desktop_that_never_finds_it_proves_nothing(self):
        for ctx in (self.ctx(shell=self.NONE), self.ctx(kind='portal')):
            with self.assertRaisesRegex(RecipeBlocked, 'nothing tells here'):
                selectors._selector_stands(ctx)


class ArrowKeysOfTheRecording(unittest.TestCase):
    """The picker as the keys leave it. In a red run every key is left out once, and Enter too."""

    STEPS = {'Right': (0, 1), 'Down': (1, 1), 'Left': (0, -1), 'Up': (1, -1)}

    def run_it(self, red=False, dead=()):
        ctx = PressesInTurn.Context(red)
        ctx.recipe, ctx.frame, picker = Mock(red=selectors._in_turn), Mock(), {'rect': None, 'selecting': True}

        def keys(*chords):
            for chord in chords:
                *held, key = chord.split('+')
                if key == 'Return':
                    picker['selecting'] = False
                elif picker['rect'] is None:
                    picker['rect'] = [480.0, 270.0, 960.0, 540.0]
                elif chord not in dead:
                    axis, by = self.STEPS[key]
                    picker['rect'][axis + 2 * ('Shift' in held)] += by * (10 if 'Ctrl' in held else 1)
        ctx.keys = keys
        inspect = lambda *_: {'selecting': picker['selecting'], 'target': {'rect': None if picker['selecting'] else picker['rect']}}
        opens = lambda _ctx: picker.update(rect=None) or 'one'
        with patch.multiple(selectors, _local=lambda _ctx: contextlib.nullcontext(), _open_record=opens, _screen=lambda _ctx: [0, 0, 1920, 1080],
                            _rect=lambda *_: picker['rect'] and list(picker['rect']), _inspect=inspect, _state=Mock(), _cancel_record=Mock(),
                            _frame=Mock(), proves=lambda *_: contextlib.nullcontext()):
            selectors.recording_keyboard(ctx)
        return picker['rect']

    def test_it_ends_away_from_the_start(self):
        self.assertEqual(self.run_it(), [480.0, 270.0, 1002.0, 582.0])

    def test_the_failure_misses_every_kind_of_key_and_enter(self):
        with self.assertRaisesRegex(RecipeFailed, '^6 left out .*; the recording has that area$'):
            self.run_it(red=True)

    def test_a_key_that_does_nothing_is_noticed(self):
        for key in ('Up', 'Ctrl+Left', 'Shift+Down', 'Ctrl+Shift+Right'):
            with self.subTest(key), self.assertRaisesRegex(RecipeFailed, 'selector rectangle'):
                self.run_it(dead=(key,))


class PlaysTheKeptPart(unittest.TestCase):
    """review.playback against a scripted player: 10 s, cut from 3 to 5 s, trimmed at 8.5 s."""
    JUMPS, SILENT = 'playback jumps over the cut part and stops at the trim end', 'playback makes no sound'

    def run_it(self, red=False, sound=(), goes_on=False):
        said = {'proved': [], 'missed': None}
        state = dict(playing=False, playheadUs=0, trimEnd=0, cut=True, sound=list(sound))

        def expect(right, what):
            if not right:
                error = RecipeFailed(what)
                error.expected = True
                raise error
            said['proved'].append(what)

        def keys(*names):
            if names == ('O',):
                state['trimEnd'] = state['playheadUs']
            if names == ('Space',):
                state['playing'] = not state['playing']

        def wait(right, what, *_):
            expect(right(), what)

        def seek(_ctx, _rid, part):
            state.update(playheadUs=int(part * 10_000_000), playing=False)
            return dict(state)

        def watch(_ctx, _rid, _seconds, play):
            play()
            end = 10_000_000 if goes_on or not state['trimEnd'] else state['trimEnd']
            moments = [us for us in range(0, end + 1, 100_000) if not (state['cut'] and 3_000_000 < us < 5_000_000)]
            state.update(playing=False, playheadUs=end)
            return dict(rows=[[n / 10, n / 10, us, True] for n, us in enumerate(moments)], last=[0, 0, end, False], sounds=list(state['sound']))
        ctx = SimpleNamespace(red=red, broken=False, recipe=None, keys=keys, expect=expect, wait=wait, note=lambda *_: None, break_here=lambda: None)
        if red:
            ctx._missed = []
        fakes = dict(_open=lambda _: 'r', _cut=lambda *_: dict(start=3_000_000, end=5_000_000), _shown=lambda *_: None, _counter=lambda *_: 0, _picture=lambda *_: None,
                     _seek=seek, _drive=lambda *_, **__: None, _press_play=lambda *_: keys('Space'), _state=lambda *_: dict(state), _shows=lambda *_: None, _watch=watch,
                     _inspect=lambda *_: dict(edit=dict(trimEnd=state['trimEnd']), config=dict(fps=30)),
                     edit_now=lambda *_: state.update(trimEnd=0, cut=False), _other_sound=lambda _: state['sound'].append('?, pacat'))
        with patch.multiple(review, **fakes), patch.object(review.in_turn, 'found', lambda *_, **__: None):
            review.playback(ctx)
        return said['proved']

    def test_a_pass_says_the_same_words_that_the_failure_misses(self):
        proved = self.run_it()
        self.assertLessEqual({self.JUMPS, self.SILENT}, set(proved))
        with self.assertRaises(RecipeFailed) as caught:
            self.run_it(red=True)
        missed = str(caught.exception)
        for words in (self.JUMPS + '; playback shows the cut part; it does not stop at the trim end', self.SILENT + '; something plays a sound: ?, pacat'):
            self.assertIn(words, missed)

    def test_a_sound_or_a_clip_that_goes_on_fails_an_ordinary_run(self):
        with self.assertRaisesRegex(RecipeFailed, 'makes no sound; something plays'):
            self.run_it(sound=['put.gd, putgd-ui'])
        with self.assertRaisesRegex(RecipeFailed, 'it does not stop at the trim end'):
            self.run_it(goes_on=True)


class TheTestSound(unittest.TestCase):
    """Kubuntu's virtual machine has no gst-launch-1.0: the tone then comes from pacat, which is there with parec."""
    def test_it_is_played_without_gstreamers_tool(self):
        from tools.lab import virtual_mic
        with tempfile.TemporaryDirectory() as folder:
            for name, does in (('pacat', 'exec cat > "$HEARD"'), ('parec', 'sleep .2; exec head -c 96000 "$HEARD"')):
                tool = Path(folder, name)
                tool.write_text('#!/bin/sh\n' + does + '\n')
                tool.chmod(0o755)
            for tool in ('cat', 'head', 'sleep'):
                os.symlink(shutil.which(tool), Path(folder, tool))
            with patch.dict(os.environ, PATH=folder, HEARD=folder + '/sound'):
                self.assertEqual(virtual_mic.heard_peak('sink', 'sink.monitor'), 6553)
                without_plugins = Path(folder, 'gst-launch-1.0')     # it is there, and ends at once
                without_plugins.write_text('#!/bin/sh\nexit 1\n')
                without_plugins.chmod(0o755)
                Path(folder, 'sound').unlink()
                self.assertEqual(virtual_mic.heard_peak('sink', 'sink.monitor'), 6553)
                Path(folder, 'pacat').unlink()
                self.assertIsNone(virtual_mic.heard_peak('sink', 'sink.monitor'))


class OlderPictures(unittest.TestCase):
    """The saved picture has to be the one of this moment. A red run lets the screen go on after the capture."""

    AREA = [40, 40, 120, 80]

    def refused(self, red, saved=None, stands=False):
        from PIL import Image, ImageDraw, ImageOps

        def screen(step):
            image = Image.new('RGB', (200, 160), 'white')
            ImageDraw.Draw(image).rectangle((50 + step, 50, 90 + step, 90), fill='blue')
            return image
        ctx, now = PressesInTurn.Context(red), {'step': 0}
        disk = {'one': screen(0 if saved is None else saved).crop((40, 40, 160, 120))}
        ctx.shell, ctx._captured = Mock(), ['one']
        ctx.blocked = Mock(side_effect=lambda reason, **_: (_ for _ in ()).throw(RecipeBlocked(reason)))
        command = lambda word: now.update(step=now['step'] + 20 * (word == 'resume' and not stands))
        is_right = lambda *_: selectors.seen.shows(ctx, disk['one'], screen(now['step']), self.AREA[:2], 'the picture is that part of the screen')
        with patch.multiple(selectors, _env=lambda _ctx: {'command': command, 'rect': self.AREA}, _picture_is=is_right), \
             patch.multiple(selectors.seen, screen=lambda _ctx: screen(now['step']), picture=lambda _ctx, path: disk[path],
                            spoil=lambda _ctx, path: disk.update({path: ImageOps.invert(disk[path])})):
            selectors._refused(ctx, 'operation', self.AREA)
            selectors._tell(ctx)

    def test_the_right_picture_passes(self):
        self.refused(False)

    def test_an_older_one_does_not(self):
        with self.assertRaisesRegex(RecipeFailed, 'that part of the screen'):
            self.refused(False, saved=20)

    def test_the_failure_misses_another_picture_and_an_older_one(self):
        with self.assertRaisesRegex(RecipeFailed, '^2 left out .*: the picture is that part of the screen; the picture is from this moment, not an older one$'):
            self.refused(True)

    def test_a_pattern_that_stands_proves_nothing(self):
        with self.assertRaisesRegex(RecipeBlocked, 'the pattern did not go on'):
            self.refused(True, stands=True)


class SizeLimit(unittest.TestCase):
    """The recording that has to run into the size limit, and the one of the failure run, whose limit is out of reach."""

    def capture(self, reason, **noted):
        calls = []

        def call(method, params):
            calls.append(method)
            return {'state': 'reviewing', 'stopReason': reason, 'durationUs': 8_000_000}
        ctx = SimpleNamespace(call=call, wait=lambda ready, words, **_: ready(), shell=lambda script: {'returncode': 0}, **noted)
        scope = SimpleNamespace(ctx=ctx, root='/r', python=lambda script: None)
        with patch.object(recordings, 'started', return_value='r'), patch.object(recordings, 'actual_working', return_value='/w'), \
                patch.object(recordings.time, 'sleep'):
            recordings.capture(scope, None, automatic=True)
        return calls

    def test_only_the_limit_ends_the_ordinary_one(self):
        self.assertNotIn('recording.stop', self.capture('budget'))
        with self.assertRaisesRegex(RecipeFailed, 'without the required byte-budget reason'):
            self.capture('user')

    def test_the_failure_run_reaches_the_review_window_without_the_limit(self):
        self.assertIn('recording.stop', self.capture('user', _file_limit=4 * 1024**3))


class ChooserSave(unittest.TestCase):
    def test_review_fixture_forces_owned_chooser_before_recording(self):
        scope = Mock()
        recordings.copy_recording(scope)
        self.assertEqual([call.args[0] for call in scope.ctx.fixture.call_args_list],
                         ['file-dialog-fallback', 'recording'])

    def test_foreign_portal_is_refused_without_review_input(self):
        ctx = Mock()
        ctx.shell.return_value = {'returncode': 0}
        ctx.expect.side_effect = self.assertTrue
        ctx.wait.return_value = {'open': True, 'backend': 'portal'}
        ctx.blocked.side_effect = RecipeBlocked('foreign chooser')
        ctx.call.return_value = {'fileDialog': {'open': True, 'backend': 'portal'}}
        with self.assertRaisesRegex(RecipeBlocked, 'foreign chooser'):
            dialogs.choose_review_copy(ctx, 'current', '/tmp/private/out/a.mp4', output_dir='/tmp/private/out')
        ctx.keys.assert_not_called()
        ctx.type_text.assert_not_called()
        ctx.click.assert_not_called()


    def test_export_fault_restores_owned_working_file_on_input_error(self):
        scope = Mock()
        scope.ctx.fixture.return_value = recordings.Fixture(id='current', output_dir='/tmp/private/out')
        restore = Mock()
        with patch.object(recordings, 'break_working', return_value=restore), \
             patch.object(dialogs, 'choose_review_copy', side_effect=RuntimeError('chooser failed')):
            with self.assertRaisesRegex(RuntimeError, 'chooser failed'):
                recordings.export_failure(scope)
        restore.assert_called_once_with()


class OutOfTime(RecipeFailed):
    """The check's time is up while it waits."""


class MintGivesNoIds(unittest.TestCase):
    """Mint, 2026-12-22: the controls were on the picture, and the check looked for them by an id that Qt 6.4 doesn't pass on."""
    def asked(self, look, **at_spi):
        ctx = Mock(profile={'at_spi': at_spi})
        ctx.geometry.return_value = {'pid': 7}
        look(ctx)
        return {key: value for key, value in ctx.accessible.call_args.args[0].items() if key in ('objectName', 'name', 'role')}

    def test_the_controls_and_the_rows_of_edits(self):
        from tools.lab.surface_driver.recipes import recording
        for look, words, name in ((recording.on_the_bar, {'name': 'Start recording', 'role': 'push button'}, 'record'),
                                  (lambda ctx: recording.on_the_bar(ctx, 'stop'), {'name': 'Stop recording', 'role': 'push button'}, 'stop'),
                                  (review._rows, {'name': '*, *', 'role': 'filler'}, 'reviewPanelRow')):
            self.assertEqual(self.asked(look, object_names=False), words)
            self.assertEqual(self.asked(look, available=True), {'objectName': name})


class WhatPlaysASound(unittest.TestCase):
    """Aurora, 2026-12-22: the desktop's speech service keeps a silent stream open, and the check blamed put.gd."""
    def test_only_a_new_stream_or_one_of_putgd(self):
        code = review.WATCH.split('try: seen = watch()')[0].replace('SECONDS', '1').replace('ANSWER', "''").replace('REQUEST', "''")
        program = {}
        with patch.dict(os.environ, XDG_RUNTIME_DIR='/run/user/1000'):
            exec(code, program)
        streams = [{'index': 7, 'properties': {'application.name': 'speech-dispatcher-dummy', 'application.process.binary': 'sd_dummy'}}]
        program['run'] = lambda command, **more: json.dumps(streams)
        before = program['streams']()
        self.assertEqual(program['heard'](before, program['streams']()), [])
        streams.append({'index': 8, 'properties': {'application.name': 'put.gd', 'application.process.binary': 'putgd-ui'}})
        self.assertEqual(program['heard'](before, program['streams']()), ['put.gd, putgd-ui'])
        self.assertEqual(program['heard'](program['streams'](), program['streams']()), ['put.gd, putgd-ui'])
        streams[1:] = [{'index': 9}]
        self.assertEqual(program['heard'](before, program['streams']()), ['?, ?'])


class NothingStaysAfterTheTimeLimit(unittest.TestCase):
    def setUp(self):
        self.ctx = ctx = Mock(placement='guest', profile={'session': 'x11', 'guest': 'unit'}, red=False, _missed=None, _deadline=0, _watched=0)
        ctx.target.root = '/run/check'
        ctx.wait.side_effect = OutOfTime('timeout')
        ctx.windows.return_value = []
        ctx.shell.side_effect = lambda script, **more: self.asked.append(script) or {'returncode': 0, 'stdout': '7 nemo\n'}
        ctx.expect.side_effect = lambda right, what: self.assertTrue(right, what)
        self.asked = []
        self.scope = ctx._fixture_manager.scope = Scope(ctx)

    def test_the_program_that_watches_the_playhead_is_ended(self):
        me = {'pid': 4711, 'start': '99'}
        with patch.object(self.scope, 'initialize'), patch.object(self.scope, 'json', return_value=me), patch.object(self.scope, 'stop') as stop:
            with self.assertRaises(OutOfTime):
                review._watch(self.ctx, 'clip', 1, lambda: None)
            stop.assert_not_called()
            self.assertEqual(self.scope.close(), [])
        stop.assert_called_once_with(me)

    def test_the_file_manager_is_closed(self):
        self.ctx.click.side_effect = lambda *args, **more: self.ctx.windows.configure_mock(return_value=[{'pid': 7, 'name': 'out'}])   # as the driver lists it: no 'id', no 'title'
        with self.assertRaises(OutOfTime):
            review._folder_shown(self.ctx, '/run/check/out/clip.mp4')
        self.assertFalse([script for script in self.asked if 'SIGTERM' in script])
        self.ctx.wait.side_effect = None
        self.assertEqual(self.scope.close(), [])
        self.assertEqual([script.split()[-2] for script in self.asked if 'SIGTERM' in script], ['7'])

    def test_the_recording_ends_and_the_size_limit_is_the_old_one(self):
        done, limits = [], {'maxFileBytes': 5}
        self.ctx.fixture.return_value = {'synthetic': True, 'prepare': {}}

        def call(method, params=None):
            if method == 'settings.patch':
                limits.update(params['patch']['limits'])
                done.append(limits['maxFileBytes'])
            return {'document': {'limits': dict(limits)}, 'metadata': {'observedRevision': 1}, 'recordingId': 'clip'}
        self.ctx.call.side_effect = call
        self.ctx.cli.side_effect = lambda method, params: done.append(method) or {'returncode': 0, 'stdout': '{}'}
        with self.assertRaises(OutOfTime):
            events.recording_budget_stop(self.ctx)
        self.assertEqual(done, [64 * 1024 ** 2])
        self.assertEqual(self.scope.close(), [])
        self.assertEqual(done[1:], ['recording.cancel', 5])


class ThePointerIsNotInTheRecording(unittest.TestCase):
    """NixOS, 2026-12-24: it lay just above the cover, left there by the check before, and all 120 frames had "the cover spilling over its box"."""
    PATTERN = (640, 380, 640, 320)

    def setUp(self):
        self.done = []
        self.ctx = SimpleNamespace(call=lambda method, _params=None: self.done.append(method) or {'recordingId': 'r'},
                                   target=SimpleNamespace(capture_image=lambda _head: SimpleNamespace(size=(1920, 1080))),
                                   click_drawn=lambda x, y, _head, _still, button: self.done.append((x, y, button)))

    def beside(self, moved):
        x, y, button = moved
        self.assertIsNone(button)
        self.assertTrue(0 < x < self.PATTERN[0] and 0 < y < 1080, moved)

    def test_it_lies_beside_the_pattern_before_the_commands_prepare_a_recording(self):
        def prepared(*_, **__):
            self.done.append('prepared')
            raise RecipeFailed('far enough')
        with patch.object(recording, '_prepared', prepared), self.assertRaisesRegex(RecipeFailed, 'far enough'):
            recording._record(self.ctx, None, SimpleNamespace(rect=self.PATTERN))
        moved, then = self.done
        self.beside(moved)
        self.assertEqual(then, 'prepared')

    def test_it_lies_there_after_the_consent_and_before_the_recording_starts(self):
        """The click on the consent is in the middle of the screen."""
        scope = SimpleNamespace(ctx=self.ctx)
        with patch.object(recordings, 'whole_again'), patch.object(recordings, 'track'), patch.object(recordings.consent, 'start'), \
                patch.object(recordings.consent, 'await_ready', lambda *_, **__: self.done.append('consent')):
            recordings.started(scope, SimpleNamespace(command=lambda _word: None, prepare={}))
        self.assertEqual([self.done[0], self.done[1], self.done[3]], ['recording.prepare', 'consent', 'recording.start'])
        self.beside(self.done[2])


class WhatTheServerHas(unittest.TestCase):
    """The receipt of a check says which file was compared, also when there was none."""
    def setUp(self):
        self.state, self.notes = 'completed', []
        self.ctx = Mock(note=self.notes.append, shell=lambda command: {'returncode': 0})
        self.ctx.call = lambda method, params=None: {
            'operation.inspect': {'state': self.state}, 'history.detail': {'local': {'path': '/kept.mp4'}},
            'history.list': {'records': [{'id': 1, 'operationId': 'clip', 'receipt': {'directUrl': 'http://server/greenshelf/clip.mp4'}}]}}[method]
        self.ctx._fixture_manager.scope.root = '/run/check'

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)

        def wait(test, words, timeout=10):
            expect(test(), 'timeout: ' + words)
            return test()
        self.ctx.expect, self.ctx.wait = expect, wait

    def test_the_file_from_the_server_was_compared(self):
        recording.received(self.ctx, 'clip', lambda path: None)
        self.assertIn('the file from the server was compared', self.notes[-1])

    def test_a_wrong_file_is_not_called_right(self):
        def wrong(path):
            raise RecipeFailed('a frame is wrong')
        with self.assertRaisesRegex(RecipeFailed, 'a frame is wrong'):
            recording.received(self.ctx, 'clip', wrong)
        self.assertEqual(self.notes, [])

    def test_without_an_upload_there_was_no_file(self):
        self.state = 'reviewing'
        with self.assertRaisesRegex(RecipeFailed, 'the upload ends'):
            recording.received(self.ctx, 'clip', lambda path: None)
        self.assertEqual(self.notes, ['no file from the server could be compared: the upload has not ended, the recording is reviewing'])


if __name__ == '__main__':
    unittest.main()
