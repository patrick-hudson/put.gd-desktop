"""What the checks of Microphone and of Cancel during an export make of what they see."""
from pathlib import Path
import sys
import tempfile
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


class AfterCancel(Seen):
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
