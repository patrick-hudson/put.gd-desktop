#!/usr/bin/env python3
"""The recording grader on drawn frames: a right export passes, and each kind of wrong one is named."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver import clips
from tools.lab.surface_driver.fixtures import counter_pattern

COVER = {'rect': [80, 140, 150, 70], 'start': 5000, 'end': 6000}
PLAN = {'path': __file__, 'working': 'working.mkv', 'format': 'mp4', 'codec': 'h264', 'fps': 30, 'sound': True,
        'trim': [1000, 7000], 'cuts': [[2000, 4000]], 'masks': [COVER]}
PAUSE, TICK = 700, 1000 / 30


def drawn(number, cover=None):
    """The pattern's counter row and bright panel, with a cover painted over it."""
    rows = bytearray(clips.WIDTH * clips.HEIGHT)

    def fill(x, y, w, h, level):
        for line in range(y, y + h):
            rows[line * clips.WIDTH + x:line * clips.WIDTH + x + w] = bytes([level]) * w
    for bit in range(clips.BITS):
        fill(bit * 40 + 2, 4, 36, 48, 255 * (number >> bit & 1))
    fill(*clips.PANEL, 250)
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

    def test_a_cut_on_a_frame_edge_takes_the_frame_after_it(self):
        # put.gd keeps whole microseconds, so the cut starts a hair after the frame it begins with.
        cut = [2066.667, 3266.667]
        kept = [i for i in range(210) if not 62 <= i < 98]
        rows = [[n * TICK, TICK, number(i * TICK), drawn(number(i * TICK))] for n, i in enumerate(kept)]
        self.assertEqual(self.grade(rows, heard(5.8), trim=[0, 7000], cuts=[cut], masks=[]), [])

    def test_wrong_exports_are_named(self):
        moved = [COVER['rect'][0] + 90, *COVER['rect'][1:]]
        for what, problem, rows, more in (
                ('a cut that was not applied', 'from the wrong moment', export(cut=False), {}),
                ('a cover moved off its target', 'showing what the cover must hide', export(cover=moved), {}),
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


class Recording(unittest.TestCase):
    def grade(self, rows, pauses):
        with patch.object(clips, 'frames', lambda path, crop: rows):
            return clips.check_source({'path': 'working.mkv', 'pauses': pauses})[0]

    def test_the_pause_is_missing_and_nothing_else_is(self):
        self.assertEqual(self.grade(source(), [[5000, 5150, 690, 740]]), [])
        self.assertIn('0 were paused', '; '.join(self.grade(source(), [])))
        self.assertIn('a pause of 1500', '; '.join(self.grade(source(), [[5000, 5150, 1500, 1600]])))

    def test_a_still_pattern_is_not_a_recording(self):
        self.assertIn('does not move', '; '.join(self.grade(source(moving=False), [])))


class Decoder(unittest.TestCase):
    H264 = (' V....D h264_qsv             H264 video (Intel Quick Sync Video acceleration) (codec h264)\n'
            ' V....D libopenh264          OpenH264 H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 (codec h264)\n')
    WRAPPERS = (' V....D hevc_qsv             HEVC video (Intel Quick Sync Video acceleration) (codec hevc)\n'
                ' V..... hevc_v4l2m2m         V4L2 mem2mem HEVC decoder wrapper (codec hevc)\n')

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


if __name__ == '__main__':
    unittest.main()
