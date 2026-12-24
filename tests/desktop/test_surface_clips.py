#!/usr/bin/env python3
"""The recording grader on drawn frames: a right export passes, and each kind of wrong one is named."""
from functools import lru_cache
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver import clips
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.fixtures import counter_pattern, recordings

COVER = {'rect': [80, 140, 150, 70], 'start': 5000, 'end': 6000}
PLAN = {'path': __file__, 'working': 'working.mkv', 'format': 'mp4', 'codec': 'h264', 'fps': 30, 'sound': True,
        'trim': [1000, 7000], 'cuts': [[2000, 4000]], 'masks': [COVER]}
PAUSE, TICK = 700, 1000 / 30


def value_offset(number):
    return number * 2 % 64 - 32


def drawn(number, cover=None, window=None):
    return painted(number, cover and tuple(cover), window and tuple(window))


@lru_cache(maxsize=None)
def painted(number, cover, window):
    """The pattern as counter_pattern.py draws it, with a WINDOW lying on it and a cover painted over it."""
    rows = bytearray(clips.WIDTH * clips.HEIGHT)

    def fill(x, y, w, h, level):
        for line in range(y, y + h):
            rows[line * clips.WIDTH + x:line * clips.WIDTH + x + w] = bytes([level]) * w
    for bit in range(clips.BITS):
        fill(bit * 40 + 2, 4, 36, 48, 255 * (number >> bit & 1))
    for top in range(56, 312, 32):
        for left in range(-32, 704, 32):
            at = left + value_offset(number)
            low, high = max(0, at), min(clips.WIDTH, at + 32)
            if low < high:
                fill(low, top, high - low, 32, 205 if (left // 32 + (top - 56) // 32) % 2 else 70)
    fill(*clips.PANEL, 250)
    fill(*clips.DIGITS, 30)
    if window:
        fill(*window, 244)
    if cover:
        fill(*cover, 0)
    return clips.Picture(bytes(rows), clips.WIDTH, clips.HEIGHT)


def number(ms):
    """The counter on screen at MS of clip time; 5.1 s in, the recording was paused."""
    return int((ms + (PAUSE if ms >= 5100 else 0)) * clips.RATE / 1000) + 7


def source(moving=True):
    return [[i * TICK, TICK, value, drawn(value)] for i in range(250) for value in [number(i * TICK) if moving else 7]]


def export(cut=True, cover=COVER['rect'], swap=()):
    kept = [i * TICK for i in range(30, 210) if not (cut and 60 <= i < 120)]
    rows = []
    for index, at in enumerate(kept):
        value = number(kept[swap[0]] if swap and swap[0] <= index < swap[1] else at)
        rows.append([index * TICK, TICK, value, drawn(value, cover if 5000 - TICK / 2 <= at < 6000 - TICK / 2 else None)])
    return rows


def heard(seconds=4.0, kept=.07, cut=0.0):
    return {'seconds': seconds, 'kept': [kept] * int(seconds * 10), 'cut': [cut] * int(seconds * 10)}


class Export(unittest.TestCase):
    def grade(self, rows, sound=None, tracks=1, **plan):
        media = {'working.mkv': source(), __file__: rows}
        with patch.object(clips, 'frames', media.get), patch.object(clips, 'sound', lambda path: sound or heard()), \
             patch.object(clips, 'container', lambda path: ('mp4', 'h264', 640, 320, tracks)), \
             patch.dict(clips.STAMP, {Path(__file__).suffix[1:]: 1.0}):
            return clips.check_export(dict(PLAN, **plan))[0]

    def test_a_right_export_passes(self):
        self.assertEqual(self.grade(export()), [])

    def test_a_cover_starting_with_the_next_gif_frame_leaves_this_one_open(self):
        step = 1000 / 15
        rows = [[i * step, step, number(at), drawn(number(at), COVER['rect'] if at > 4999 and at < 5999 else None)]
                for i, at in enumerate(k * step for k in range(15, 105) if not 30 <= k < 60)]
        self.assertEqual(self.grade(rows, fps=15), [])

    def test_a_cover_inside_another_does_not_spill_over(self):
        # viewer_covers draws one on top of another: around the small one the picture is dark because of the large one.
        large, small = [100, 130, 60, 40], [115, 140, 30, 20]
        self.assertEqual(drawn(7, large).cover(small, others=[large])[1], 255)
        self.assertLess(drawn(7, large).cover(small)[1], 200)
        self.assertLess(drawn(7, large).cover([100, 130, 60, 30], others=[small])[1], 200)

    def test_a_cover_that_is_not_there_now_excuses_no_spill(self):
        large, small = {'rect': [80, 130, 150, 80], 'start': 1000, 'end': 1500}, {'rect': [200, 150, 60, 36], 'start': 5000, 'end': 6000}
        oversized = [180, 150, 80, 36]      # 20 pixels too many at the left, where the large one was: its time is long over
        rows = lambda box: [[i * TICK, TICK, value, drawn(value, large['rect'] if at < 1499 else box if 4999 < at < 5999 else None)]
                            for i, at in enumerate(k * TICK for k in range(30, 210) if not 60 <= k < 120) for value in [number(at)]]
        self.assertEqual(self.grade(rows(small['rect']), masks=[large, small]), [])
        self.assertIn('spilling over', ' '.join(self.grade(rows(oversized), masks=[large, small])))

    def test_a_cut_on_a_frame_edge_takes_the_frame_after_it(self):
        # put.gd keeps whole microseconds, so the cut starts a hair after the frame it begins with.
        cut = [2066.667, 3266.667]
        kept = [i for i in range(210) if not 62 <= i < 98]
        rows = [[n * TICK, TICK, number(i * TICK), drawn(number(i * TICK))] for n, i in enumerate(kept)]
        self.assertEqual(self.grade(rows, heard(5.8), trim=[0, 7000], cuts=[cut], masks=[]), [])

    def test_a_cut_between_two_gif_frames_joins_on_the_nearest_whole_frame(self):
        # 2033.333 ms is 30.5 GIF frames: the join lies on frame 30, half a frame early, and so does all that follows.
        step = 1000 / 15
        shown = [k * step for k in range(30)] + [3100 + TICK + k * step for k in range(56)]
        rows = [[i * step, step, number(at), drawn(number(at))] for i, at in enumerate(shown)]
        cut = {'fps': 15, 'trim': [0, 6833], 'cuts': [[2033.333, 3100]], 'masks': []}
        self.assertEqual(self.grade(rows, heard(5.77), **cut), [])
        late = rows[:40] + [[*rows[i][:2], *rows[i + 1][2:]] for i in range(40, 85)] + rows[85:]
        self.assertIn('from the wrong moment', '; '.join(self.grade(late, heard(5.77), **cut)))

    def test_a_gif_keeps_the_whole_frames_that_fit(self):
        # 4.2 s is 63 GIF frames, and 62 when the recording ends a microsecond earlier. 61 is a lost frame.
        step = 1000 / 15
        rows = [[i * step, step, number(i * step), drawn(number(i * step))] for i in range(63)]
        plan = {'fps': 15, 'trim': [0, 4200], 'cuts': [], 'masks': []}
        with patch.object(clips.Path, 'suffix', '.gif'), patch.dict(clips.STAMP, {'gif': 10.0}):
            self.assertEqual([len(self.grade(rows[:n], heard(n / 15), **plan)) > 0 for n in (63, 62, 61)], [False, False, True])

    def test_only_the_last_picture_of_a_webp_may_end_a_little_early(self):
        # The times of a real export: 74 pictures, the last from 4866 to 4932 ms, where 4866.67 to 4933.33 is due.
        step = 1000 / 15
        starts = [int(i * step + 1e-6) for i in range(74)]
        rows = [[at, (starts + [4932])[i + 1] - at, number(i * step), drawn(number(i * step))] for i, at in enumerate(starts)]
        plan = {'fps': 15, 'trim': [0, 4950], 'cuts': [], 'masks': []}

        def last(duration):
            return [*rows[:-1], [rows[-1][0], duration, *rows[-1][2:]]]

        def graded(rows, kind='webp'):
            with patch.object(clips.Path, 'suffix', '.' + kind), patch.dict(clips.STAMP, {kind: 1.0}):
                return '; '.join(self.grade(rows, heard(4.9), **plan))
        self.assertEqual(graded(rows), '')
        shorter = [[*r[:1], r[1] - 1, *r[2:]] if i == 40 else r for i, r in enumerate(rows)]
        swapped = [[*r[:2], *rows[i + 3][2:]] if i == 40 else r for i, r in enumerate(rows)]
        for what, wrong, kind, problem in (
                ('the last picture 1 ms shorter still', last(65), 'webp', '1 frames not shown at their own time (73)'),
                ('the last picture too long', last(69), 'webp', '1 frames not shown at their own time (73)'),
                ('another picture as short as the last may be', shorter, 'webp', '1 frames not shown at their own time (40)'),
                ('a wrong picture', swapped, 'webp', '1 frames from the wrong moment (40)'),
                ('a missing picture', rows[:40] + rows[41:], 'webp', '73 frames exported, 74 expected'),
                ('the same times in an MP4', rows, 'mp4', '1 frames not shown at their own time (73)')):
            with self.subTest(what):
                self.assertIn(problem, graded(wrong, kind))

    def test_the_ends_have_the_numbers_that_were_on_the_screen(self):
        first, last = export()[0][2], export()[-1][2]
        self.assertEqual(self.grade(export(), numbers=[first, last]), [])
        self.assertIn('were on the screen', '; '.join(self.grade(export(), numbers=[first, last + 4])))

    def test_wrong_exports_are_named(self):
        moved = [COVER['rect'][0] + 90, *COVER['rect'][1:]]
        for what, problem, rows, more in (
                ('a cut that was not applied', 'from the wrong moment', export(cut=False), {}),
                ('a cover moved off its target', 'showing what the cover must hide', export(cover=moved), {}),
                ('a window over the picture', '3 frames with something else in the picture',
                 [r if i > 2 else [*r[:3], drawn(r[2], window=[0, 150, 640, 52])] for i, r in enumerate(export())], {}),
                ('no cover', 'showing what the cover must hide', export(cover=None), {}),
                ('half a second of held frames', 'from the wrong moment', export(swap=(40, 55)), {}),
                ('frames from the cut', 'from footage that was cut away',
                 [r if i != 20 else [r[0], r[1], number(3000), drawn(number(3000))] for i, r in enumerate(export())], {}),
                ('a missing frame', '119 frames exported, 120 expected', export()[:-1], {}),
                ('sound turned off', '0 sound tracks', export(), {'tracks': 0}),
                ('silent sound', 'stretches of the export are silent', export(), {'sound': heard(kept=0)}),
                ('sound from the cut', 'sound from the footage that was cut away', export(), {'sound': heard(cut=.05)}),
                ('another format', 'not webm/vp9', export(), {'format': 'webm', 'codec': 'vp9'})):
            with self.subTest(what):
                sound, tracks = more.pop('sound', None), more.pop('tracks', 1)
                self.assertIn(problem, '; '.join(self.grade(rows, sound, tracks, **more)))


class Animation(unittest.TestCase):
    """A GIF or WebP is judged by time: equal neighbours may be stored as one picture, a lost picture may not."""

    def test_a_picture_that_stays_twice_as_long_counts_twice(self):
        rows = list(clips.in_time([(0, 66, 'a'), (66, 67, 'b'), (133, 133, 'c'), (266, 67, 'd')]))
        self.assertEqual([picture for *_, picture in rows], ['a', 'b', 'c', 'c', 'd'])
        for i, (start, duration, _) in enumerate(rows):
            self.assertAlmostEqual(start, i * 1000 / 15, delta=1.01)
            self.assertAlmostEqual(duration, 1000 / 15, delta=1.01)

    def test_a_gifs_ten_millisecond_clock_adds_no_picture(self):
        stored = [(0, 70, 'a'), (70, 60, 'b'), (130, 70, 'c'), (200, 0, 'd')]
        self.assertEqual(list(clips.in_time(stored)), stored)


class Recording(unittest.TestCase):
    def grade(self, rows, pauses, tracks=0, size=(640, 320), heard=None, **plan):
        with patch.object(clips, 'frames', lambda path, crop: rows), patch.object(clips, 'sound', lambda path: heard), \
             patch.object(clips, 'container', lambda path: ('mkv', 'h264', *size, tracks)):
            return clips.check_source({'path': 'working.mkv', 'pauses': pauses, **plan})[0]

    def test_sound_comes_only_when_asked_for_and_when_it_was_played(self):
        def tone(seconds, start=2.2, silent_after=99):
            windows = range(int(seconds * 10))
            marker = [start <= i / 10 < start + .6 for i in windows]
            return {'seconds': seconds, 'cut': [.07 * m for m in marker],
                    'kept': [.07 * (not m and i / 10 < silent_after) for i, m in zip(windows, marker)]}
        paused, asked = [[5000, 5150, 690, 740]], {'tracks': 1, 'sound': True, 'marker': [2300, 2700]}
        self.assertEqual(self.grade(source(), paused, heard=tone(8.3), **asked), [])
        self.assertIn('not asked for', '; '.join(self.grade(source(), paused, tracks=1)))
        for heard, problem in ((tone(8.3, start=4), 'the marker tone is heard from 4.0'), (tone(4.0), 'the tone is heard from 0.0 to 4.0 s of 4.00 s'),
                               (tone(8.3, silent_after=4), 'the tone is heard from 0.0 to 4.0 s of 8.30 s')):
            self.assertIn(problem, '; '.join(self.grade(source(), paused, heard=heard, **asked)))

    def test_a_recording_has_the_size_and_the_pictures_it_should(self):
        paused = [[5000, 5150, 690, 740]]
        for size, wanted, problems in (((800, 400), [801, 401], []), ((320, 160), [640, 320], ['the picture is 320 x 160, not 640 x 320'])):
            with patch.object(clips, 'frames', lambda path, crop: source()), patch.object(clips, 'container', lambda path: ('mkv', 'h264', *size, 0)):
                self.assertEqual(clips.check_source({'path': 'working.mkv', 'pauses': paused, 'size': wanted})[0], problems)
        slow = [[i * 100, 100, value, drawn(value)] for i in range(83) for value in [number(i * 100)]]
        self.assertIn('different pictures a second', '; '.join(self.grade(slow, paused)))
        # Of 15 a second that were asked for, 12 are enough and 10 are not.
        twelve = [[i * 1000 / 12, 1000 / 12, value, drawn(value)] for i in range(99) for value in [number(i * 1000 / 12)]]
        self.assertIn('different pictures a second', '; '.join(self.grade(twelve, paused)))
        self.assertEqual(self.grade(twelve, paused, fps=15), [])
        self.assertIn('different pictures a second', '; '.join(self.grade(slow, paused, fps=15)))

    def test_the_pause_is_missing_and_nothing_else_is(self):
        self.assertEqual(self.grade(source(), [[5000, 5150, 690, 740]]), [])
        self.assertIn('0 were paused', '; '.join(self.grade(source(), [])))
        self.assertIn('a pause of 1500', '; '.join(self.grade(source(), [[5000, 5150, 1500, 1600]])))

    def test_a_window_over_the_pattern_is_seen_and_a_mouse_pointer_is_not(self):
        for shape, problems in (([0, 150, 640, 52], ['something else is in the picture of 9 recorded frames (0, 1, 2, 3, 4, 5…)']), ([300, 80, 24, 24], [])):
            rows = [[*r[:3], drawn(r[2], window=shape)] if i < 9 else r for i, r in enumerate(source())]
            self.assertEqual(self.grade(rows, [[5000, 5150, 690, 740]]), problems)

    def test_the_ends_show_what_was_on_the_screen_at_start_and_stop(self):
        ends = {'first': [0, 200], 'last': [8900, 9100]}      # number() counts from 7, and 700 ms were paused
        paused = [[5000, 5150, 690, 740]]
        self.assertEqual(self.grade(source(), paused, **ends), [])
        # The same recording handed in for one made a minute later, one that began late, and one that ended early.
        for rows, plan, problem in ((source(), {k: [v + 60000 for v in at] for k, at in ends.items()}, 'the first picture has the number 7, not one of 7200 to 7224'),
                                    (source()[30:], ends, 'the first picture has the number 127'),
                                    (source()[:-30], ends, 'the last picture has the number')):
            self.assertIn(problem, '; '.join(self.grade(rows, paused, **plan)))

    def test_only_the_first_picture_may_be_a_little_off_the_clock(self):
        paused = [[5000, 5150, 690, 740]]

        def off(ms, frames):       # the screen was MS further on, or less far, in FRAMES than their place says
            return [[*r[:2], number_at, drawn(number_at)] for i, r in enumerate(source())
                    for number_at in [max(source()[0][2], r[2] + ms * clips.RATE // 1000) if i in frames else r[2]]]
        rows = source()
        later = range(1, len(rows))
        for ms, frames, problem in ((167, later, None), (-150, later, None),
                                    (300, later, 'the first picture is 300 ms off the clock'), (-300, later, 'the first picture is -300 ms off the clock'),
                                    (200, range(60, len(rows)), 'does not run in real time: off by -'),      # from 2 s on
                                    (200, range(60, 90), 'does not run in real time: off by 200 ms at 2')):     # for one second
            with self.subTest(ms=ms, frames=str(frames)[:20]):
                said = '; '.join(self.grade(off(ms, frames), paused))
                self.assertIn(problem, said) if problem else self.assertEqual(said, '')

    def test_a_busy_machine_explains_less_than_a_second_and_nothing_but_time(self):
        paused, ends = [[5000, 5150, 690, 740]], {'first': [0, 200]}
        covered = [[*r[:3], drawn(r[2], window=[0, 150, 640, 52])] for r in source()]
        gap = [[i * TICK, TICK, value, drawn(value)] for i in range(250) for value in [number(i * TICK) + (36 if i > 40 else 0)]]
        for name, rows, plan, all_slow in (
                ('300 ms missing', gap, {'pauses': paused}, True), ('began 1 s late', source()[30:], {'pauses': paused, **ends}, True),
                ('an older one', source(), {'pauses': paused, 'first': [60000, 60200]}, False),
                ('the pause recorded', source()[:140], {'pauses': paused}, False),
                ('one picture a second', [[i * 1000, 1000, value, drawn(value)] for i in range(10) for value in [number(i * 1000) - (84 if i > 4 else 0)]],
                 {'pauses': []}, False),
                ('five times 900 ms missing', [[i * TICK, TICK, value, drawn(value)] for i in range(250) for value in [number(i * TICK) + i // 42 * 108]],
                 {'pauses': paused}, False),
                ('a window over it', covered, {'pauses': paused}, False), ('sound nobody asked for', gap, {'pauses': paused, 'tracks': 1}, False)):
            with self.subTest(name), patch.object(clips, 'frames', lambda path, crop: rows), \
                    patch.object(clips, 'container', lambda path: ('mkv', 'h264', 640, 320, plan.get('tracks', 0))):
                problems, facts = clips.check_source({'path': 'working.mkv', **plan})
                self.assertTrue(problems)
                self.assertEqual(set(problems) <= set(facts.get('slow', [])), all_slow, (problems, facts))

    def test_the_numbers_of_all_frames_come_only_when_asked_for(self):
        with patch.object(clips, 'frames', lambda path, crop: source()), patch.object(clips, 'container', lambda path: ('mkv', 'h264', 640, 320, 0)):
            asked, plain = (clips.check_source({'path': 'working.mkv', **plan})[1] for plan in ({'each': True}, {}))
        self.assertEqual(asked['each'], [[row[0], row[2]] for row in source()])
        self.assertNotIn('each', plain)

    def test_a_still_pattern_is_not_a_recording(self):
        self.assertIn('does not move', '; '.join(self.grade(source(moving=False), [])))

    def test_a_still_start_is_not_hidden_by_too_few_pictures(self):
        """#3100 on Hyprland, 2026-12-23: only "does not move" was said of clips whose first picture also stood for 1.6 s."""
        def rows(each, still=0):    # a new picture every EACH frames, and the first one stands for STILL frames
            return [[i * TICK, TICK, value, drawn(value)] for i in range(180) for value in [7 + (still if i < still else i // each * each) * 4]]
        self.assertEqual(self.grade(rows(1), []), [])
        self.assertIn('does not move: 60 different pictures in 180 frames', self.grade(rows(3), [])[0])
        said = '; '.join(self.grade(rows(3, 48), []))
        self.assertIn('does not move', said)
        self.assertRegex(said, 'the first picture is -1[56]')


class Decoder(unittest.TestCase):
    H264 = (' V....D h264_qsv             H264 video (Intel Quick Sync Video acceleration) (codec h264)\n'
            ' V....D libopenh264          OpenH264 H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 (codec h264)\n')
    WRAPPERS = (' V....D hevc_qsv             HEVC video (Intel Quick Sync Video acceleration) (codec hevc)\n'
                ' V..... hevc_v4l2m2m         V4L2 mem2mem HEVC decoder wrapper (codec hevc)\n')

    def test_controls_beside_the_pattern_are_seen_in_a_recording_of_the_whole_screen(self):
        def screen(value, *lying):
            """The pattern in the middle of a plain screen of 800 x 480, and boxes that lie on it."""
            rows = bytearray(b'\x49' * (800 * 480))
            for y in range(320):
                rows[(y + 80) * 800 + 80:(y + 80) * 800 + 720] = drawn(value).data[y * 640:(y + 1) * 640]
            for x, y, w, h in lying:
                for line in range(y, y + h):
                    rows[line * 800 + x:line * 800 + x + w] = b'\x14' * w
            return bytes(rows)

        def around(pictures):
            with patch.object(clips, 'container', lambda path: ('mkv', 'h264', 800, 480, 0)), patch.object(clips, 'decoder', lambda codec: 'ffmpeg'), \
                    patch.object(clips, 'run', lambda arguments: b''.join(pictures)):
                return clips.check_around({'path': 'working.mkv', 'until': 3000, 'pointer': 64, 'first': [0, 200], 'crop': [80, 80, 640, 320]})[0]
        numbers, pointer, controls = [number(i * 250) for i in range(8)], (20, 20, 16, 24), (350, 440, 120, 30)
        self.assertEqual(around([screen(n, pointer) for n in numbers]), [])
        self.assertEqual(around([screen(n, controls) if i > 5 else screen(n) for i, n in enumerate(numbers)]),
                         ['something lies beside the pattern in 2 of 8 pictures, last at [350, 440, 120, 30]'])
        self.assertIn('does not show the moving pattern', around([screen(numbers[0])] * 8)[0])
        self.assertIn('it begins with the number', around([screen(n + 1000) for n in numbers])[0])

    def test_an_ffmpeg_that_needs_special_hardware_is_passed_over(self):
        lists = {'ffmpeg': self.H264 + self.WRAPPERS, 'ffmpeg-full': ' VFS..D hevc                 HEVC (High Efficiency Video Coding)\n'}
        with patch.object(clips.shutil, 'which', side_effect=lambda name: name if name in lists else None), \
             patch.object(clips, 'run', side_effect=lambda command: lists[command[0]].encode()):
            self.assertEqual(clips.decoder('h264'), 'ffmpeg')       # Fedora's, through a library
            self.assertEqual(clips.decoder('hevc'), 'ffmpeg-full')
            del lists['ffmpeg-full']
            with self.assertRaisesRegex(clips.Unjudged, 'decodes hevc'):
                clips.decoder('hevc')


class Pattern(unittest.TestCase):
    def test_the_drawing_still_fits_the_cover_player(self):
        compile(counter_pattern.source(), 'cover_player.py', 'exec')

    def test_it_says_how_many_different_pictures_it_drew(self):
        from unittest.mock import MagicMock
        words, said, clock = {}, [], [100.]
        exec(counter_pattern.DRAWING, words)
        gi = MagicMock()
        with patch.dict('sys.modules', {'gi': gi, 'gi.repository': gi.repository}), patch('time.monotonic', lambda: clock[0]):
            pattern = words['Counted'](MagicMock(), lambda **fields: said.append(fields))
            for at in (.5, 1, 1, 1.5, 2, 3):        # the desktop asked twice for the same picture
                clock[0] = 100 + at
                pattern.draw(None, MagicMock())
            pattern.command('freeze')
            for at in (3.1, 3.2):
                clock[0] = 100 + at
                pattern.draw(None, MagicMock())
            pattern.command('drawn 0.9 3.5')
        self.assertEqual(said[-1], {'ok': True, 'state': 'drawn', 'since': .9, 'until': 3.5, 'pictures': 4})

    def test_it_covers_the_screen_again_when_asked(self):
        from unittest.mock import MagicMock
        # A review opened beside it: it is no full-screen window, then one, but still as high as beside the panel.
        whole = ([0, 0, 1920, 1080], [1920, 1080])
        for places, asked in (([whole], 0), ([None, (whole[0], [1920, 1050]), whole], 2)):
            said, places = [], iter(places)
            window, glib = MagicMock(), MagicMock()
            glib.timeout_add = lambda _delay, again: again() and glib.timeout_add(_delay, again)
            names = {'command': 'whole 3', 'state': {'pipeline': MagicMock()}, 'window': window, 'GLib': glib, 'index': 1,
                     'target': {'rect': whole[0]}, 'placed': lambda: next(places), 'emit': lambda **words: said.append(words)}
            exec('def run():\n' + counter_pattern.COMMANDS + 'run()', names)
            self.assertEqual(said, [{'ok': True, 'state': 'whole', 'serial': '3', 'asked': asked}])
            self.assertEqual(window.fullscreen_on_monitor.call_count, asked)

    def test_only_hyprland_is_asked_and_a_pattern_that_stays_small_blocks_the_check(self):
        from unittest.mock import MagicMock
        ctx = MagicMock(profile={'compositor': {'kind': 'hyprctl'}}, _whole=4)
        ctx._fixture_manager.scope.values, ctx._fixture_manager.scope.root = {'counter-desktop': 1}, '/run'
        ctx.wait = lambda look, words, timeout: look() or self.fail(words)
        answers = '{"state": "whole", "serial": "4", "asked": 9}\n{"state": "whole", "serial": "5", "asked": 1}\n{"state": "wh'
        ctx.shell.return_value = {'stdout': answers}
        with patch('time.sleep'):
            recordings.whole_again(ctx)
        ctx.fixture.return_value.command.assert_called_once_with('whole 5')
        ctx.note.assert_called_once()
        ctx.wait = MagicMock(side_effect=RecipeFailed('it stays'))
        with self.assertRaises(RecipeBlocked):
            recordings.whole_again(ctx)
        ctx.fixture.reset_mock()
        ctx.profile = {'compositor': {'kind': 'kwin-script'}}
        recordings.whole_again(ctx)
        ctx.fixture.assert_not_called()


if __name__ == '__main__':
    unittest.main()
