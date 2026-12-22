#!/usr/bin/env python3
"""Review recipe contracts: kept-time arithmetic and the target-side verifier. Not acceptance evidence."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import contextlib
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof
from tools.lab.surface_driver import api
from tools.lab.surface_driver.api import Frame, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.context import DriverContext
from tools.lab.surface_driver.fixtures import recordings
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.recipes import dialogs, events, review, selectors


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


class DropDownList(unittest.TestCase):
    """The open list is found by the ids of its items, or without ids on Mint; other list items are left alone where ids exist."""

    def picked(self, rows, wanted):
        ctx = Mock()
        ctx.accessible.return_value = [{'name': n, 'accessibleId': i, 'rect': [0, y, 90, 20], 'unclipped_rect': None, 'states': {'selected': s}} for n, i, y, s in rows]
        ctx.wait.side_effect = lambda test, what: test() or self.fail(what)
        ctx.expect.side_effect = lambda ok, what: ok or self.fail(what)
        selectors.pick_from_list(ctx, 7, wanted)
        return ctx.keys.call_args.args

    def test_with_and_without_ids(self):
        for name in ('Bar.QComboBoxPrivateContainer', '', None):
            rows = [('Animated GIF', name, 60, False), ('Compatible video — MP4', name, 20, True), ('Browser video — WebM', name, 40, False)]
            self.assertEqual(self.picked(rows, 'Animated GIF'), ('Down', 'Down', 'Return'))
        with self.assertRaisesRegex(AssertionError, 'the open list offers'):
            self.picked([('Animated GIF', 'History.list', 20, True)], 'Animated GIF')
        with self.assertRaisesRegex(AssertionError, 'the open list offers'):
            self.picked([('Compatible video — MP4', '', 20, True)], 'Animated GIF')

    def test_the_format_box_goes_by_its_choice_only_where_it_has_no_id(self):
        ctx = Mock()
        for name, found in (('', 'text:MP4 (H.265)'), (None, 'text:MP4 (H.265)'), ('Footer.format', 'format')):
            ctx.accessible.return_value = [{'name': 'MP4 (H.265)', 'accessibleId': name}]
            self.assertEqual(selectors.format_box(ctx, 7), found)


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
        ctx._fixture_manager = Mock(scope=Mock(values=['counter-desktop']))
        ctx.fixture = lambda _: Mock(began=100.)

        def shell(command, **_):
            if 'proc/stat' not in command:
                return {'returncode': 0, 'stdout': str(ctx.clock)}
            lines = []
            for _ in range(int(command.split()[-1]) + 1):
                ctx.clock += 1
                share = next(looks, stolen[-1])
                ctx.counters = [ctx.counters[0] + 1000, ctx.counters[1] + share * 10, ctx.clock, ctx.counters[3]]
                lines.append(json.dumps(ctx.counters))
            return {'returncode': 0, 'stdout': '\n'.join(lines)}
        ctx.shell = shell
        return ctx

    def record(self, ctx, problems=(), old=0, slow=True, **plan):
        with recordings.while_shown(ctx, 'one', 'first'):
            first = (ctx.clock - 100) * recordings.RATE
        ctx.clock += 5
        with recordings.while_shown(ctx, 'one', 'last'):
            last = (ctx.clock - 100) * recordings.RATE
        ends = {'first': [0, first - old, 0], 'last': [0, last - old, 0], 'slow': list(problems) if slow else []}
        with patch.object(recordings, 'grade', return_value=(list(problems), ends)), patch.object(recordings, 'real_size', return_value=[1, 1]):
            return recordings.grade_source(ctx, 'one', 'clip', [0, 0, 1, 1], **plan)

    def test_a_new_one_passes_and_says_how_busy_the_machine_was(self):
        ctx = self.ctx(0, 0, 1)
        facts = self.record(ctx)[1]
        self.assertEqual((facts['stolen'], facts['waited']), (1.0, 0.0))
        self.assertIn('"stolen": 1.0', ctx.notes[-1])
        with tempfile.TemporaryDirectory() as folder:
            ctx.out = Path(folder) / 'run'
            recordings.is_new(ctx, 'one')
            self.assertEqual([p['name'] for p in proof.read(ctx.out)['shown']], [proof.MARKER])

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
        with patch.multiple(selectors, _local=lambda _ctx: contextlib.nullcontext(), _open_record=Mock(return_value='one'), _screen=lambda _ctx: [0, 0, 1920, 1080],
                            _rect=lambda *_: picker['rect'] and list(picker['rect']), _inspect=inspect, _state=Mock(), _cancel_record=Mock(),
                            _frame=Mock(), proves=lambda *_: contextlib.nullcontext()):
            selectors.recording_keyboard(ctx)
        return picker['rect']

    def test_it_ends_away_from_the_start(self):
        self.assertEqual(self.run_it(), [522.0, 312.0, 1002.0, 582.0])

    def test_the_failure_misses_every_kind_of_key_and_enter(self):
        with self.assertRaisesRegex(RecipeFailed, '^6 left out .*; the recording has that area$'):
            self.run_it(red=True)

    def test_a_key_that_does_nothing_is_noticed(self):
        for key in ('Up', 'Ctrl+Left', 'Shift+Down', 'Ctrl+Shift+Right'):
            with self.subTest(key), self.assertRaisesRegex(RecipeFailed, 'selector rectangle'):
                self.run_it(dead=(key,))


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


if __name__ == '__main__':
    unittest.main()
