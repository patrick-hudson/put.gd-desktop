"""What the checks of Microphone and of Cancel during an export make of what they see."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest import mock

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import recording_sound  # noqa: E402

SOURCE = {'path': '/source.mkv', 'seconds': 45.0}
STILL = 'the export stands still: 300 different pictures in 645 frames'


class Seen(unittest.TestCase):
    def setUp(self):
        self.found = {}
        patcher = mock.patch.object(recording_sound.in_turn, 'found', lambda ctx, **what: self.found.update(what))
        patcher.start()
        self.addCleanup(patcher.stop)
        self.ctx = SimpleNamespace(expect=self.expect, blocked=self.blocked, broken=False)

    @staticmethod
    def expect(right, what):
        if not right:
            raise RecipeFailed(what)

    @staticmethod
    def blocked(why):
        raise RecipeBlocked(why)


class TheLevelBar(unittest.TestCase):
    def filled(self, share, scale):
        """The controls at (100, 50) with a level bar of 44 by 10 at (60, 15) in them, drawn as put.gd does."""
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        picture = Image.new('RGB', (300 * scale, 40 * scale), 'white')
        draw = ImageDraw.Draw(picture)
        at = lambda *box: [v * scale for v in box]
        draw.rounded_rectangle(at(60, 16, 103, 23), 3 * scale, '#c4c9d1')
        if share:
            draw.rounded_rectangle(at(60, 16, 60 + max(7, 43 * share), 23), 3 * scale, '#2f6fed')
        picture.save(folder.name + '/bar.png')
        ctx = SimpleNamespace(out=Path(folder.name), geometry=lambda window: {'pid': 7, 'x': 100, 'y': 50, 'width': 300, 'height': 40},
                              accessible=lambda query: [{'rect': [160, 65, 44, 10]}], frame=lambda label, window: SimpleNamespace(path='bar.png'), expect=Seen.expect)
        return recording_sound._level(ctx, 'level')

    def test_it_is_read_from_the_picture_at_any_scale(self):
        for scale in (1, 2):
            self.assertEqual(self.filled(0, scale), 0)
            self.assertAlmostEqual(self.filled(.27, scale), .22, delta=.06)
            self.assertGreater(self.filled(.8, scale), .7)


class TheSoundOfTheFile(Seen):
    def judged(self, look, stolen=0, **facts):
        with mock.patch.object(recording_sound, '_heard', lambda ctx, saved: {'facts': facts, 'problems': []}):
            look(self.ctx, ('/out/with.mp4', [2500, 2700], stolen))

    def test_the_tone_has_to_be_there_nearly_all_the_time(self):
        self.judged(recording_sound._has_the_tone, tracks=1, tone=.99)
        for facts in ({'tracks': 0}, {'tracks': 1, 'tone': 0}, {'tracks': 1, 'tone': .6}):
            with self.subTest(facts), self.assertRaisesRegex(RecipeFailed, '^' + recording_sound.HAS + '; '):
                self.judged(recording_sound._has_the_tone, **facts)

    def test_a_busy_host_is_blamed_only_for_what_went_wrong(self):
        self.judged(recording_sound._has_the_tone, stolen=30, tracks=1, tone=1)
        with self.assertRaisesRegex(RecipeBlocked, 'the host was busy'):
            self.judged(recording_sound._has_the_tone, stolen=30, tracks=1, tone=.6)
        self.ctx.broken = True      # a red run still has to miss it
        with self.assertRaisesRegex(RecipeFailed, 'the tone is heard in 0 %'):
            self.judged(recording_sound._has_the_tone, stolen=30, tracks=1, tone=0)

    def test_with_the_box_off_there_is_no_sound_track_at_all(self):
        self.judged(recording_sound._has_none, tracks=0)
        with self.assertRaisesRegex(RecipeFailed, '^' + recording_sound.NONE + '; '):
            self.judged(recording_sound._has_none, tracks=1, tone=0)


class TheSimulatedMicrophoneGoes(Seen):
    """Whatever went wrong before, and only once put.gd's recorder has ended: its controls would open the real input that is the default then."""

    def removed(self, recorders='0', active=None, cancel=None, quiet=None, left=()):
        """What was asked of the desktop in turn, and the error."""
        asked, self.notes = [], []

        def shell(script, timeout=60, cleanup=False):
            self.assertTrue(cleanup, script)
            what = next(name for name, words in (('state', 'test -e'), ('recorders', 'putgd-record'), ('remove', ' remove --state ')) if words in script)
            asked.append(what)
            if what == 'recorders' and isinstance(recorders, Exception):
                raise recorders
            return {'returncode': 0, 'stdout': {'state': '', 'recorders': recorders, 'remove': json.dumps({'left': left})}[what]}

        def call(ctx, method, params=None, cleanup=False):
            self.assertTrue(cleanup)
            asked.append(method)
            if isinstance(active, Exception):
                raise active
            return {'active': active}

        def cancelled(ctx, rid):
            asked.append('cancel ' + rid)
            if cancel:
                raise cancel
        microphone = object.__new__(recording_sound.Microphone)
        microphone.ctx = SimpleNamespace(shell=shell, note=self.notes.append)
        microphone.program, microphone.state = '/s/virtual_mic.py', '/s/microphone.json'
        microphone.quiet = mock.Mock(side_effect=quiet)
        error = None
        with mock.patch.multiple(recording_sound, _call=call, _cancel_record=cancelled):
            try:
                microphone._remove()
            except Exception as raised:
                error = raised
        return asked, error

    def test_the_recording_goes_first_then_the_recorder_and_then_the_microphone(self):
        self.assertEqual(self.removed(active='one'), (['state', 'recording.capabilities', 'cancel one', 'recorders', 'remove'], None))
        self.assertEqual(self.notes, [])

    def test_it_goes_whatever_fails_before(self):
        trouble = RuntimeError('no answer')
        for how in dict(quiet=trouble), dict(active=trouble), dict(active='one', cancel=trouble), dict(recorders=trouble):
            with self.subTest(how):
                asked, error = self.removed(**how)
                self.assertEqual(asked[-2:], ['recorders', 'remove'])
                self.assertIs(error, trouble)

    def test_a_recorder_that_does_not_end_is_told_and_does_not_keep_it(self):
        for recorders in '1', '':
            asked, error = self.removed(recorders=recorders)
            self.assertEqual((asked[-1], str(error), self.notes), ('remove', recording_sound.LATE, [recording_sound.LATE]))

    def test_one_that_is_left_is_a_failure(self):
        self.assertIn('is still there', str(self.removed(left=['putgd_mic_1'])[1]))

    def recorders(self, seconds):
        """The number from the real program, beside a stand-in for put.gd's recorder that runs for so long, waiting one second in place of ten."""
        with tempfile.TemporaryDirectory() as folder:
            shutil.copy(shutil.which('sleep'), folder + '/putgd-record')
            environment = dict(os.environ, XDG_RUNTIME_DIR=folder)
            stand_in = subprocess.Popen(['sleep', str(seconds)], executable=folder + '/putgd-record', env=environment)
            threading.Thread(target=stand_in.wait, daemon=True).start()
            try:
                program = recording_sound.RECORDERS.replace('+10\n', '+1\n')
                return subprocess.run([sys.executable, '-c', program], env=environment, capture_output=True, text=True, check=True).stdout.strip()
            finally:
                stand_in.terminate()
                stand_in.wait()

    def test_the_recorder_is_waited_for(self):
        self.assertEqual(self.recorders(.4), '0')
        self.assertEqual(self.recorders(30), '1')


def screen(*drawn):
    """A screen of 900 by 200 with a button at each of these places."""
    picture = Image.new('RGB', (900, 200), 'white')
    for x, y in drawn:
        ImageDraw.Draw(picture).rounded_rectangle((x - 30, y - 12, x + 30, y + 12), 4, outline='#444')
        ImageDraw.Draw(picture).text((x - 18, y - 6), 'Cancel', fill='black')
    return picture


class AfterCancel(Seen):
    OLDER = {'path': '/out/cancelled.webp', 'status': 'saved', 'bytes': 7}
    PLACE = (600, 100, 0)

    def cancel(self, *states, pictures=(), withheld=None, before=None):
        """The click on Cancel. STATES: what put.gd says of the export in turn, the last one from then on; the first is before it begins.
        PICTURES: the screen in turn, one before each try to click. WITHHELD: what keeps the click back once the button is drawn,
        BEFORE: what does so before anybody looks, from this try on: (try, words)."""
        states = [dict(state='reviewing', lastExport=self.OLDER) if last == 'older' else
                  dict(state='exporting' if last == 'exporting' else 'reviewing', lastExport=last and {'path': '/out/cancelled.webp', 'status': last})
                  for last in ('older', *states)]
        pictures, self.clicks, self.kept, self.tries = list(pictures) or [screen(self.PLACE[:2])], 0, [], 0

        def click_drawn(x, y, head, still_drawn):
            self.assertEqual((x, y, head), self.PLACE)
            self.tries += 1
            if before and self.tries >= before[0]:
                raise RecipeBlocked(before[1])
            if not still_drawn(pictures.pop(0) if len(pictures) > 1 else pictures[0]):
                raise RecipeBlocked('the drawn target moved or was covered before the input')
            if withheld:
                raise RecipeBlocked(withheld)
            self.clicks += 1
        ctx = SimpleNamespace(expect=self.expect, blocked=self.blocked, note=lambda what: None, click_drawn=click_drawn, pressed=(11, 11.1),
                              shell=lambda script: {'stdout': '7.50 6.00 5.00 1/900 4242\n'})
        clock = iter(range(1000))
        known = dict(takes=12, plays=50, load=3.5, place=self.PLACE, looks=recording_sound._around(screen(self.PLACE[:2]), self.PLACE))
        with mock.patch.multiple(recording_sound, _inspect=lambda ctx, rid: states.pop(0) if len(states) > 1 else states[0], _start=lambda *args: (10, 10.2),
                                 pointer_beside=lambda ctx: None, time=SimpleNamespace(monotonic=lambda: 10 + next(clock))), \
                mock.patch.object(recording_sound.in_turn, 'picture', lambda ctx, label, image: self.kept.append((label, image.size))):
            return recording_sound._cancel_export(ctx, 'id', '/out/cancelled.webp', known)

    def test_it_is_clicked_as_soon_as_it_is_drawn(self):
        self.assertEqual(self.cancel('exporting'), dict(began=(10, 10.2), down=(11, 11.1), takes=12, plays=50, load=[3.5, 7.5]))
        self.assertEqual((self.clicks, self.kept), (1, [('exporting', (720, 120))]))
        self.cancel('exporting', pictures=[screen(), screen((600, 60)), screen(self.PLACE[:2])])
        self.assertEqual(self.clicks, 1)

    def test_a_button_that_is_not_there_is_never_clicked(self):
        for picture in screen(), screen((600, 60)), screen((620, 100)):
            with self.assertRaisesRegex(RecipeBlocked, 'not drawn where it was'):
                self.cancel('exporting', pictures=[picture])
            self.assertEqual(self.clicks, 0)

    def test_what_keeps_a_click_back_is_told(self):
        with self.assertRaisesRegex(RecipeBlocked, 'the lab lost its lock'):
            self.cancel('exporting', withheld='the lab lost its lock')

    def test_what_keeps_a_click_back_before_anybody_looked_is_told_at_once(self):
        """Also after a picture without the button: that one is not the reason of this try."""
        for number, pictures in (1, ()), (2, [screen()]), (3, [screen(), screen((600, 60))]):
            with self.subTest(number), self.assertRaisesRegex(RecipeBlocked, '^the desktop shell crashed$'):
                self.cancel('exporting', pictures=pictures, before=(number, 'the desktop shell crashed'))
            self.assertEqual((self.tries, self.clicks), (number, 0))

    def test_only_a_copy_that_is_saved_already_was_too_quick(self):
        with self.assertRaisesRegex(RecipeBlocked, 'over before Cancel'):
            self.cancel('saved', pictures=[screen()])

    def test_an_export_that_failed_or_never_began_is_a_failure(self):
        for state, words in (('failed', 'calls it failed'), (None, 'began none'), ('older', 'began none')):
            with self.subTest(state), self.assertRaisesRegex(RecipeFailed, '^' + recording_sound.RUNS + '; put.gd ' + words):
                self.cancel(state, pictures=[screen()])

    def uncancelled(self, takes, running=True, there=True):
        shell = mock.Mock(return_value={'stdout': '3.50 6.00 5.00 1/900 4242\n'})
        ctx = SimpleNamespace(expect=self.expect, blocked=self.blocked, note=lambda what: None, wait=lambda seen, what, timeout: seen(), shell=shell,
                              place_of=lambda control, window: self.PLACE, target=SimpleNamespace(capture_image=lambda head: screen(self.PLACE[:2])))
        progress = [.1, .2 if running else None, None]
        with mock.patch.multiple(recording_sound, _inspect=lambda ctx, rid: {'lastExport': {'path': '/n.webp', 'status': 'saved'}} if not running and len(progress) < 2 else {},
                                 _start=lambda *args: (10, 10.5), pointer_beside=lambda ctx: None, _progress=lambda ctx, rid: progress.pop(0),
                                 _by_words=lambda *args: 'cancel', _ended=lambda *args: {'status': 'saved', 'durationUs': 50_000_000},
                                 _written=lambda ctx, path: (10.5 + takes, 11 + takes) if there else None):
            return recording_sound._uncancelled(ctx, 'id', '/n.webp'), shell

    def test_the_export_before_tells_the_time_and_the_place(self):
        known, shell = self.uncancelled(14)
        self.assertEqual(known['plays'], 50)
        self.assertEqual((known['takes'], known['place'], known['looks'].size, known['load']), (14, self.PLACE, (48, 18), 3.5))
        shell.assert_called_with('rm -- /n.webp')

    def test_an_export_that_is_too_short_to_tell_cannot_be_used(self):
        with self.assertRaisesRegex(RecipeBlocked, 'takes only 3.0 seconds'):
            self.uncancelled(3)
        with self.assertRaisesRegex(RecipeBlocked, 'over before Cancel'):
            self.uncancelled(14, running=False)

    def test_a_saved_copy_that_is_not_there_is_a_failure(self):
        with self.assertRaisesRegex(RecipeFailed, 'the export that nobody cancels is saved; put.gd says so, but the file is not there'):
            self.uncancelled(14, there=False)
        self.assertIsNone(recording_sound._written(SimpleNamespace(shell=lambda script: {'stdout': '3700.25\n'}), '/out/a.webp'))
        with self.assertRaisesRegex(RecipeFailed, 'calls it saved; the file is not there$'):
            self.timed('saved', None)
        self.assertEqual(self.found['the_export'], 'saved')

    def test_the_time_of_the_file_is_told_in_our_own_clock(self):
        """The computer's clock is an hour ahead, and the file was finished four seconds before it was asked."""
        clock = iter([100, 100.5])
        ctx = SimpleNamespace(shell=lambda script: {'stdout': '3700.25\n3696.25\n'})
        with mock.patch.object(recording_sound, 'time', SimpleNamespace(monotonic=lambda: next(clock))):
            self.assertEqual(recording_sound._written(ctx, '/out/a.webp'), (96, 96.5))

    def timed(self, status, finished, files=(), plays=50):
        with mock.patch.multiple(recording_sound, _ended=lambda *args: {'status': status, 'durationUs': plays * 1_000_000}, _files=lambda ctx, rid: list(files),
                                 _written=lambda ctx, path: finished and (finished, finished + .2)):
            recording_sound._stopped(self.ctx, 'id', '/out/cancelled.webp', [], dict(began=(10, 10.2), down=(10.7, 10.8), takes=12, plays=50, load=[3.5, 7.5]))

    def test_a_click_that_came_too_late_is_not_put_gds_fault(self):
        for finished in 9, 10.8, 11.7:
            with self.subTest(finished), self.assertRaisesRegex(RecipeBlocked, 'came too late to tell'):
                self.timed('saved', finished, ['cancelled.webp'])

    def test_a_piece_that_a_cancel_kept_is_a_failure_at_any_time(self):
        for finished in 10.9, 22:
            with self.subTest(finished), self.assertRaisesRegex(RecipeFailed, 'calls it saved; left behind: cancelled.webp; it plays 4.0 seconds and not 50.0'):
                self.timed('saved', finished, ['cancelled.webp'], plays=4)
        with self.assertRaisesRegex(RecipeBlocked, 'came too late to tell'):
            self.timed('saved', 10.9, ['cancelled.webp'], plays=46)

    def test_a_cancel_that_put_gd_ignored_is(self):
        with self.assertRaisesRegex(RecipeFailed, 'calls it saved; left behind: cancelled.webp; it was still written 11.2 seconds after Cancel was pressed'):
            self.timed('saved', 22, ['cancelled.webp'])
        self.assertEqual({k: v for k, v in self.found.items() if 'seconds' in k},
                         dict(seconds_the_export_takes=12, cancel_pressed_after_seconds=.8, seconds_the_copy_plays=50, seconds_the_uncancelled_one_plays=50, seconds_it_was_written_after_the_press=11.2))

    def test_a_half_file_after_a_cancel_is_a_failure_at_any_time(self):
        self.timed('cancelled', None)
        with self.assertRaisesRegex(RecipeFailed, 'left behind: cancelled.webp$'):
            self.timed('cancelled', None, ['cancelled.webp'])

    def stopped(self, status, files):
        with mock.patch.multiple(recording_sound, _ended=lambda *args: {'status': status}, _files=lambda ctx, rid: files):
            recording_sound._stopped(self.ctx, 'id', '/out/cancelled.webp', ['older.mp4'])

    def test_a_file_that_is_left_or_an_export_that_went_on_is_noticed(self):
        self.stopped('cancelled', ['older.mp4'])
        self.stopped('cancelled', ['older.mp4', 'where-0123abcd/'])         # a folder of the test's own, made while the name was typed
        for status, files, words in (('cancelled', ['cancelled.webp', 'older.mp4'], 'left behind: cancelled.webp'), ('cancelled', ['export-1.webp'], 'left behind: export-1.webp'),
                                     ('cancelled', ['where-0123abcd'], 'left behind: where-0123abcd'),
                                     ('saved', ['older.mp4'], 'put.gd calls it saved')):
            with self.subTest(status=status, files=files), self.assertRaisesRegex(RecipeFailed, words):
                self.stopped(status, files)

    def judged(self, recorded, exported, *problems):
        with mock.patch.object(recording_sound, 'grade', lambda *args: ([*problems], {'pictures': exported, 'endsMs': 43000})):
            recording_sound._right(self.ctx, '/out/cancelled.webp', dict(SOURCE, pictures=recorded))

    def test_a_copy_may_stand_as_still_as_a_slow_desktop_did_and_no_more(self):
        self.judged(1300, 640)
        self.judged(450, 400, STILL)                    # the desktop drew ten pictures a second
        for recorded, exported, problem in ((1300, 300, STILL), (450, 400, '3 frames from footage that was cut away (1, 2, 3)')):
            with self.subTest(recorded=recorded), self.assertRaisesRegex(RecipeFailed, '^' + recording_sound.RIGHT + '; '):
                self.judged(recorded, exported, problem)


if __name__ == '__main__':
    unittest.main()
