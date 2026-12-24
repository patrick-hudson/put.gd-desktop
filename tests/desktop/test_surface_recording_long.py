"""What the check of a two-minute recording makes of the file: a picture that stopped is told from a slow machine."""
import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver import clips  # noqa: E402
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import recording_long  # noqa: E402

PRESSED, STOPPED = [500, 501], [621, 622]       # the pattern's number begins again at 546 s, in the middle of this
BEGAN = 500.4


def file(shown, sound=(), seconds=120.6, fps=30):
    """What READ says of a file. SHOWN(second) is the time of the picture that it shows then; SOUND: its silent parts."""
    rows = []
    for i in range(round(seconds * fps)):
        number = shown(i / fps)
        rows.append((i * 1000 / fps, 1000 / fps, SimpleNamespace(counter=lambda number=number: None if number is None else int((BEGAN + number) * clips.RATE) % 2 ** clips.BITS, sx=1)))
    levels = [0 if any(a <= i / 10 < b for a, b in sound) else .05 for i in range(int(seconds * 10))]
    plan = {'path': 'two-minutes.mp4', 'crop': [640, 380, 640, 320], 'sound': True, 'outside': None, 'still': 1}
    said = io.StringIO()
    with mock.patch.dict(sys.modules, clips=clips), mock.patch.object(sys, 'argv', ['-c', '/nowhere', json.dumps(plan)]), mock.patch.object(sys, 'path', [*sys.path]), \
            mock.patch.multiple(clips, video_frames=lambda path, crop: iter(rows), container=lambda path: ('mp4', 'h264', 1920, 1080, 1),
                                sound=lambda path: {'seconds': seconds, 'kept': levels}), contextlib.redirect_stdout(said), contextlib.suppress(SystemExit):
        exec(recording_long.READ, {})
    return json.loads(said.getvalue())


class ThePicture(unittest.TestCase):
    def judged(self, shown, screen=60):
        """SCREEN: how many new pictures a second the pattern itself had on the screen, or a function of the seconds asked for."""
        return self.of(file(shown), screen)

    def of(self, seen, screen=60, still=1):
        """The pattern is stopped with the recording and draws nothing new after that."""
        showed = screen if callable(screen) else lambda since, until: round(max(0, min(until, STOPPED[0]) - since) * screen)
        return recording_long._picture(seen, PRESSED, STOPPED, showed, still)

    def test_a_picture_that_goes_on_to_the_end_is_right(self):
        self.assertEqual(self.judged(lambda at: at), ([], []))

    def test_a_slow_machine_is_no_stop(self):
        for rate in (15, 5, 2.5):
            with self.subTest(rate=rate):
                self.assertEqual(self.judged(lambda at: int(at * rate) / rate, screen=rate), ([], []))

    def test_a_picture_that_stopped_is_told_with_its_second(self):
        for stop in (4, 17, 100):
            with self.subTest(stop=stop):
                problems, excused = self.judged(lambda at: min(at, stop))
                self.assertEqual((len(problems), excused), (1, []))
                self.assertRegex(problems[0], r'^the picture stopped at %d\.\d s and did not go on until the recording was stopped at 120\.\d s, while the screen showed \d+ new' % stop)

    def test_a_picture_that_stopped_and_went_on_is_told_too(self):
        problems, _ = self.judged(lambda at: 30 if 30 < at < 34 else at)
        self.assertEqual(len(problems), 1)
        self.assertRegex(problems[0], r'^the picture stood still from 30\.\d to 34\.\d s')

    def test_beside_background_work_a_short_pause_is_a_stutter_and_a_long_one_is_a_stop(self):
        for goes_on, stopped in ((34, 0), (36, 1)):
            with self.subTest(goes_on=goes_on):
                seen = file(lambda at: 30 if 30 < at < goes_on else at)
                problems, excused = self.of(seen, still=recording_long.STUTTER)
                self.assertEqual((len(problems), excused, len(recording_long._stutters(seen, recording_long.STUTTER))), (stopped, [], 1 - stopped))

    def test_a_screen_that_stood_still_itself_is_not_put_gds_fault(self):
        problems, excused = self.judged(lambda at: min(at, 60), screen=0)
        self.assertEqual((problems, len(excused)), ([], 1))

    def test_a_missing_part_an_older_recording_and_a_hidden_number_are_told(self):
        for shown, words in ((lambda at: at + 5 * (at > 50), '5.0 s of the picture are missing at 50.'), (lambda at: at - 30, 'it begins with a picture that was not on the screen'),
                             (lambda at: at * 1.1, 'it ends with a picture that was not on the screen'), (lambda at: None if 3 < at < 4 else at, 'have no readable number')):
            with self.subTest(words=words):
                self.assertIn(words, self.judged(shown)[0][0])


    def test_one_new_picture_a_second_is_told_unless_the_screen_was_as_slow(self):
        slow = lambda at: at if at < 40 else int(at * 1.2) / 1.2
        problems, excused = self.judged(slow)
        self.assertEqual((len(problems), excused), (8, []))
        self.assertRegex(problems[0], r'^only 1\d new pictures came from 40 to 50 s, while the screen showed 600$')
        self.assertEqual([len(part) for part in self.judged(slow, screen=9)], [0, 8])

    def test_a_file_shorter_than_what_it_shows_and_one_that_stands_still_after_the_stop_are_told(self):
        many = file(lambda at: at + .9 * int(at), seconds=63.5)      # no single jump is a whole second
        self.assertEqual((many['far'], self.of(many)[0]), ([], ['120.2 s of the screen last 63.5 s in the file']))
        self.assertEqual(self.of(file(lambda at: min(at, 120.2), seconds=123)), (['the picture stands still from 120.2 s to the end of the file at 123.0 s'], []))

    def test_a_picture_that_stops_shortly_before_the_end_is_no_stutter(self):
        problems, excused = self.of(file(lambda at: min(at, 117)), still=recording_long.STUTTER)
        self.assertEqual((len(problems), excused), (1, []))
        self.assertRegex(problems[0], r'^the picture stopped at 117\.0 s')

    def test_a_pause_of_the_screen_does_not_excuse_few_pictures_elsewhere(self):
        shown = lambda at: 25 if 25 < at < 35 else at if at < 60 else int(at * 1.2) / 1.2
        problems, excused = self.judged(shown, lambda since, until: 0 if since < BEGAN + 30 else round((until - since) * 60))
        self.assertEqual((len(problems), len(excused)), (6, 1))
        self.assertRegex(problems[0], r'^only 1\d new pictures came from 60 to 70 s')

    def test_a_file_without_a_picture_is_a_fault_of_the_file(self):
        self.assertIn('the file does not decode', recording_long._picture(file(lambda at: at, seconds=0), PRESSED, STOPPED, None)[0][0])


class TheBands(unittest.TestCase):
    def test_the_pattern_is_drawn_in_its_place_and_nothing_beside_it_reads_as_a_number(self):
        program = recording_long.more_moves(recording_long.counter_pattern.source())
        compile(program, 'cover_player.py', 'exec')
        body = program[program.index('    def draw(self'):]
        body = body[:body.index('def media_pipeline(')]
        space = {}
        exec('class Counted:\n' + body, space)
        steps, at = [], [0, 0]
        paint = mock.Mock()
        paint.set_source_rgb.side_effect = lambda *colour: steps.append(['colour', *colour])
        paint.rectangle.side_effect = lambda x, y, w, h: steps.append(['at', x + at[0], y + at[1], w, h])
        paint.translate.side_effect = lambda x, y: at.__setitem__(slice(None), [x, y])
        paint.fill.side_effect = lambda: None
        area = SimpleNamespace(get_allocated_width=lambda: 1920, get_allocated_height=lambda: 1080)
        shown = SimpleNamespace(held=1000, last=1000, number=None)
        space['Counted'].draw(shown, area, paint)
        self.assertIn(['at', 640, 380, 640, 320], steps)        # where the fixture says that the pattern is
        self.assertEqual(steps[0], ['at', 320, 180, 1280, 720])
        for grey in (step[1] for step in steps[:16] if step[0] == 'colour' and step[1] == step[2] == step[3]):
            self.assertTrue(70 < grey * 255 < 185)
        with self.assertRaises(recording_long.RecipeBlocked):
            recording_long.more_moves('something else')


class TheLibraries(unittest.TestCase):
    def test_the_versions_are_those_of_the_loaded_files(self):
        space = {}
        exec(recording_long.RUNS_ON.split('facts={}')[0], space)
        with tempfile.TemporaryDirectory() as folder:
            plugin = Path(folder) / 'libgstpipewire.so'
            plugin.write_bytes(b'\x7fELF\0pipewire\x001.6.2\x00LGPL\x0012.0.10\0')
            lines = ['7f0-7f1 r-xp 00000000 08:02 1 %s' % path for path in
                     ('/usr/lib/libpipewire-0.3.so.0.1602.0', '/tmp/.mount_putgdAb/usr/lib/libgstreamer-1.0.so.0.2602.0', plugin)]
            (Path(folder) / 'maps').write_text('\n'.join([*lines, '7f2-7f3 rw-p 00000000 00:00 0']))
            self.assertEqual(space['loaded'](Path(folder)), {
                'PipeWire': {'version': '1.6.2', 'file': '/usr/lib/libpipewire-0.3.so.0.1602.0'},
                'GStreamer': {'version': '1.26.2', 'file': 'the AppImage/usr/lib/libgstreamer-1.0.so.0.2602.0'},
                "PipeWire's GStreamer plugin": {'version': ['1.6.2'], 'file': str(plugin)}})


class TheBackgroundWork(unittest.TestCase):
    def test_it_ends_by_itself_and_its_processor_time_is_read(self):
        with subprocess.Popen([sys.executable, '-c', recording_long.WORK, '1.5']) as work:
            one = {'pid': work.pid, 'start': Path('/proc/%d/stat' % work.pid).read_text().rsplit(') ', 1)[1].split()[19]}
            time.sleep(1)
            during = self.machine(one)
            self.assertEqual(work.wait(20), 0)
        self.assertGreater(during['work'][0], 0)
        self.assertEqual((len(during['load']), self.machine(one)['work']), (3, [None]))

    def machine(self, one):
        return json.loads(subprocess.run([sys.executable, '-c', recording_long.MACHINE, json.dumps([one])], capture_output=True, text=True, check=True).stdout)

    def test_the_second_window_says_what_drew_it_and_how_often(self):
        def told(log, now=1000):
            seen = recording_long._beside(SimpleNamespace(shell=lambda _: {'stdout': log + 'now %s\n' % now}), '/log')
            return seen['drawn a second'], seen['it said']
        counts = lambda first, last: ''.join('%d %.2f\n' % (60 * n, 870 + 1.5 * n) for n in range(first, last))     # 40 a second, up to 1000
        noise = '3\n3.24.41\n4.6 23 1\n'      # a warning of GTK may hold numbers
        self.assertEqual(told('drawn by Mesa Intel\n' + noise + counts(1, 87) + noise), (40, 'drawn by Mesa Intel'))
        self.assertEqual(told('drawn by Mesa Intel\n' + counts(1, 37)), (15, 'drawn by Mesa Intel'))       # it ended after a third of the recording
        self.assertEqual(told('there is no X11 here\n'), (0, 'there is no X11 here'))
        self.assertEqual(told(''), (0, 'nothing'))
        compile(recording_long.BESIDE, 'beside', 'exec')

    def test_a_pass_without_the_second_window_says_nothing_on_a_real_desktop(self):
        window = lambda rate: {'drawn a second': rate, 'it said': 'there is no X11 here'}
        self.assertIn('there is no X11 here', recording_long._alone(window(0), True))
        self.assertIn('15', recording_long._alone(window(15), True))
        for there, physical in ((window(40), True), (window(0), False), (None, True)):     # none: the region check has no such window
            self.assertIsNone(recording_long._alone(there, physical))

    def test_a_fault_is_told_before_the_missing_window(self):
        """Both are judged first: a recording that stopped is a failure, whatever moved beside it."""
        for faulty in (None, 'the picture', 'the sound'):
            asked = []

            def look(_ctx, _do, test, shows):
                asked.append(shows)
                if faulty and faulty in shows:
                    raise RecipeFailed(shows)
            ctx = mock.MagicMock(red=True)      # red: nothing is recorded before the looks
            ctx.blocked.side_effect, ctx._fixture_manager.scope.root = RecipeBlocked('no window'), '/nowhere'
            with mock.patch.multiple(recording_long, _local=mock.MagicMock(), _call=mock.Mock(return_value={}), grade=mock.Mock(), _bands=mock.MagicMock(),
                                     _alone=mock.Mock(return_value='no window')), mock.patch.object(recording_long.in_turn, 'look', look):
                with self.assertRaises(RecipeFailed if faulty else RecipeBlocked):
                    recording_long._two_minutes(ctx, None, by_hand=False, busy=True)
            self.assertEqual(asked, [recording_long.GOES_ON, recording_long.SOUNDS][:1 if faulty == 'the picture' else 2])

    def test_a_guest_gets_four_at_most(self):
        loops = lambda physical, processors: recording_long._loops(SimpleNamespace(target=SimpleNamespace(physical=physical)), processors)
        self.assertEqual((loops(True, 4), loops(True, 16), loops(False, 2), loops(False, 8)), (5, 17, 3, 4))


class TheSound(unittest.TestCase):
    def judged(self, *silent):
        return recording_long._sound(file(lambda at: at, silent), 120)

    def test_a_short_gap_is_only_written_down(self):
        self.assertEqual(self.judged(), ([], 120.6))
        self.assertEqual(self.judged((0, .6), (.7, 1.5))[0], [])

    def test_a_sound_that_stopped_or_was_away_is_told(self):
        self.assertEqual(self.judged((80, 121)), (['the sound stopped at 80.0 s, the recording at 120.6 s'], 80))
        self.assertEqual(self.judged((40, 43)), (['nothing is heard from 40.0 to 43.0 s'], 120.6))
        self.assertEqual(recording_long._sound(file(lambda at: at, [(119.5, 125)], seconds=125), 120), (['the sound stopped at 119.5 s, the recording at 125.0 s'], 119.5))
        self.assertEqual(recording_long._sound({}, 120)[0], ['the file has no sound'])


class TheMonitor(unittest.TestCase):
    def named(self, *names):
        def blocked(why):
            raise RecipeBlocked(why)
        said = {'returncode': 0, 'stdout': json.dumps({'logical': [{'names': list(names)}]})}
        ctx = SimpleNamespace(shell=lambda script: said, blocked=blocked, _fixture_manager=SimpleNamespace(scope=SimpleNamespace(root='/r')))
        return recording_long._monitor(ctx)

    def test_a_monitor_without_a_name_is_never_asked_for(self):
        """On NixOS a python3 without GTK 4 said "?", and put.gd was asked to record that (2026-12-24)."""
        self.assertEqual(self.named('HDMI-A-2'), {'kind': 'monitor', 'identity': 'HDMI-A-2'})
        with self.assertRaisesRegex(RecipeBlocked, 'what the monitor is called'):
            self.named('?')

    def test_a_recording_that_ended_before_it_was_ready_says_why(self):
        def state(ctx, rid, wanted):
            raise DriverFailed('resident recording.inspect: ' + code)
        ctx = SimpleNamespace(view=lambda *args: {'recordingId': 'one'})
        ended = {'state': 'failed', 'error': {'code': 'recording_target', 'message': 'No monitor is called Secret.'}}
        with mock.patch.multiple(recording_long, whole_again=lambda ctx: None, _call=lambda *args: {}, _state=state, _op=lambda ctx, rid: ended):
            code = 'recording_unavailable'
            with self.assertRaises(DriverFailed) as raised:
                recording_long._controls(ctx, {'kind': 'monitor'})
            self.assertEqual(str(raised.exception), 'put.gd ended the recording before it was ready: failed, recording_target')
            code = 'timeout'
            with self.assertRaisesRegex(DriverFailed, 'inspect: timeout$'):
                recording_long._controls(ctx, {'kind': 'monitor'})


if __name__ == '__main__':
    unittest.main()
