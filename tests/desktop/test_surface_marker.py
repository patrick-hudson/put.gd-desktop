"""The marker that tells a new picture from an older one."""
from contextlib import contextmanager
from collections import Counter
import io
from pathlib import Path
import os
import random
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from PIL import Image, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof  # noqa: E402
from tools.lab import multi_output_fixture as pattern  # noqa: E402
from tools.lab.surface_driver import marker  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.fixtures import marker_window  # noqa: E402
from tools.lab.surface_driver.recipes import monitors  # noqa: E402

LEFT, RIGHT = {'x': 0, 'y': 0, 'width': 1280, 'height': 800}, {'x': 1280, 'y': 32, 'width': 1024, 'height': 768}


class Context:
    """The few parts of the driver's context that the marker uses, with a page that shows what it is told."""

    def __init__(self, red=False, frozen=False):
        self.red, self.recipe, self.proved, self.frozen = red, SimpleNamespace(name='a check'), [], frozen
        folder = tempfile.TemporaryDirectory()
        self.folder, self.out = folder, Path(folder.name) / 'run'
        self.screen = Image.new('RGB', (400, 300), 'white')
        self.target, self.heads = SimpleNamespace(capture_image=lambda head: self.screen), (0,)

    def show(self, stamp):
        if not self.frozen:
            value = next(v for v in marker.VALUES if marker.stamp(v) == stamp)
            self.screen = marker.picture(value, 400, 300)

    def wait(self, predicate, what, interval=.2):
        if not predicate():
            raise RecipeFailed('timeout: ' + what)
        self.proved.append(what)

    def expect(self, condition, what):
        if not condition:
            error = RecipeFailed(what)
            error.expected = True
            raise error
        self.proved.append(what)

    def blocked(self, why):
        raise RecipeBlocked(why)


@contextmanager
def fresh(**how):
    ctx = Context(**how)
    with marker.fresh(ctx, ctx) as mark:
        yield ctx, mark


class ReadingTests(unittest.TestCase):
    def test_every_number_is_read_back(self):
        for value in marker.VALUES:
            self.assertEqual(set(marker.read(marker.picture(value, 64, 64))), {value})

    def test_every_scale(self):
        page = marker.picture(2731, 640, 400)
        for scale in (.6, .75, 1, 1.1, 1.25, 1.33, 1.5, 1.67, 1.75, 2, 2.25, 3, 4):
            for way in (Image.NEAREST, Image.BILINEAR, Image.LANCZOS):
                size = round(640 * scale), round(400 * scale)
                self.assertEqual(set(marker.read(page.resize(size, way))), {2731}, (scale, way))

    def test_every_small_area_has_a_whole_stamp(self):
        page = marker.picture(77, 400, 400)
        for x in range(0, 128, 3):
            for y in range(0, 128, 5):
                self.assertEqual(set(marker.read(page.crop((x, y, x + 117, y + 117)))), {77}, (x, y))

    def test_dimmed_and_compressed(self):
        page = marker.picture(1999, 640, 320)
        self.assertEqual(set(marker.read(page.point(lambda v: v * .4))), {1999})
        packed = io.BytesIO()
        page.filter(ImageFilter.GaussianBlur(1.2)).save(packed, 'jpeg', quality=40)
        self.assertEqual(set(marker.read(Image.open(packed))), {1999})

    def test_half_a_stamp_is_no_stamp(self):
        """Cut from any side, at any place, from where less than half of its white edge is left."""
        whole = marker.picture(1234, 64, 64)
        for cut in range(9, 64):
            for box in ((cut, 0, 64, 64), (0, cut, 64, 64), (0, 0, 64 - cut, 64), (0, 0, 64, 64 - cut)):
                self.assertFalse(marker.read(whole.crop(box)), box)

    def test_halves_of_two_stamps_are_no_third_one(self):
        """An older half beside a newer half gives neither a number of its own nor, but for equal halves, one of the two."""
        chance = random.Random(1)
        for _ in range(400):
            one, two = chance.sample(marker.VALUES, 2)
            a, b = marker.picture(one, 64, 64), marker.picture(two, 64, 64)
            for box in ((0, 0, 35, 64), (0, 0, 64, 35)):     # between two blocks
                mixed = b.copy()
                mixed.paste(a.crop(box), box)
                if mixed.tobytes() not in (a.tobytes(), b.tobytes()):
                    self.assertFalse(marker.read(mixed), (one, two, box))

    def test_other_pictures_have_no_marker(self):
        chance = random.Random(2)
        noise = Image.frombytes('L', (320, 200), chance.randbytes(64000))
        for image in (Image.new('RGB', (300, 200)), Image.new('RGB', (300, 200), 'white'), noise, noise.resize((1920, 1200), Image.NEAREST),
                      pattern.expected_picture([LEFT, RIGHT], (0, 0, 2304, 800))):
            self.assertFalse(marker.read(image))

    def test_a_picture_made_of_an_old_and_a_new_part_shows_both(self):
        page = marker.picture(5, 400, 200)
        page.paste(marker.picture(6, 200, 200), (200, 0))
        self.assertEqual(set(marker.read(page)), {5, 6})

    def test_the_two_monitor_pictures(self):
        for value in (1, 4095):
            scene = {**pattern.SCENE, 'stamp': marker.stamp(value)}
            for rect in ((0, 0, 2304, 800), (1480, 212, 413, 307), (1301, 47, 181, 181)):
                self.assertEqual(set(marker.read(pattern.expected_picture([LEFT, RIGHT], rect, (), scene))), {value}, rect)


class CheckTests(unittest.TestCase):
    def test_a_new_picture_passes(self):
        with fresh() as (ctx, mark):
            mark.check(ctx.screen)
        self.assertEqual(ctx.proved, [marker.IS_NEW], 'nothing the lab did with its page counts as proof')

    def test_an_old_picture_is_refused(self):
        ctx = Context()
        with marker.fresh(ctx, ctx) as before:
            old = ctx.screen
            before.check(old)
        with self.assertRaisesRegex(RecipeFailed, '^' + marker.IS_NEW + ': it shows marker'):
            with marker.fresh(ctx, ctx) as mark:
                mark.used.add(before.value)
                mark.change()
                mark.check(old)

    def test_a_picture_without_a_whole_marker_is_refused(self):
        for image in (Image.new('RGB', (400, 300), 'white'), marker.picture(9, 400, 300).crop((20, 0, 60, 300))):
            with self.assertRaisesRegex(RecipeFailed, 'no whole marker'), fresh() as (_, mark):
                mark.check(image)

    def test_an_old_and_a_new_part_are_refused(self):
        with self.assertRaisesRegex(RecipeFailed, 'shows marker .* and '), fresh() as (ctx, mark):
            half = ctx.screen.crop((0, 0, 200, 300))
            mark.change()
            ctx.screen.paste(half)
            mark.check(ctx.screen)

    def test_the_deliberate_failure_stops_for_that_reason_only_and_in_a_red_run_only(self):
        with self.assertRaisesRegex(RecipeFailed, '^' + marker.IS_NEW + ': it shows marker'), fresh(red=True) as (ctx, mark):
            marker.older(ctx)
            mark.check(ctx.screen)
        with fresh(red=True) as (ctx, mark):
            marker.older(ctx)
            marker.older(ctx, False)
            mark.check(ctx.screen)
        with fresh(red=True) as (ctx, mark):
            marker.older(ctx)
            ctx.recipe = SimpleNamespace(name='the next check')
            mark.check(ctx.screen)
        with fresh() as (ctx, mark):
            marker.older(ctx)
            mark.check(ctx.screen)

    def test_the_suite_gives_any_check_an_older_picture(self):
        """Without a word in the check, and the run then says that the marker's test missed."""
        with fresh() as (ctx, mark):
            mark.check(ctx.screen)
            self.assertEqual([p['name'] for p in proof.read(ctx.out)['shown']], [proof.MARKER])
            with mock.patch.dict(os.environ, {proof.OLDER: '1'}), self.assertRaisesRegex(RecipeFailed, '^' + marker.IS_NEW + ': it shows marker'):
                mark.check(ctx.screen)
            self.assertEqual(proof.read(ctx.out)['missed'], [dict(name=proof.MARKER, shown_by=marker.IS_NEW)])

    def test_a_countdown(self):
        """Taken at the key press instead of at the end: refused."""
        with self.assertRaisesRegex(RecipeFailed, marker.IS_NEW), fresh() as (ctx, mark):
            early = ctx.screen
            mark.change()
            mark.check(early)

    def test_a_frozen_screen(self):
        with fresh() as (ctx, mark):
            frozen, taken = mark.value, ctx.screen
            ctx.show, show = lambda stamp: setattr(ctx, 'later', stamp), ctx.show
            mark.change(on_screen=False)
            show(ctx.later)             # the selector closed
            mark.check(taken, frozen)
            with self.assertRaisesRegex(RecipeFailed, marker.IS_NEW):
                mark.check(ctx.screen, frozen)

    def test_a_page_that_does_not_change_is_the_labs_fault(self):
        with self.assertRaisesRegex(RecipeBlocked, 'never showed'), fresh(frozen=True):
            pass

    def test_a_page_that_fills_the_screen_is_waited_for_until_it_reaches_the_edges(self):
        """Hyprland lets it grow: a strip of the wallpaper was left beside it in the saved picture (#3431)."""
        from PIL import Image
        def screen(left=0, top=0):
            image = Image.new('RGB', (400, 300), 'white')
            image.paste((60, 80, 90), (0, 0, left, 300))
            image.paste((60, 80, 90), (0, 0, 400, top))
            return image
        for looks, taken, noted in (([screen()], 1, 0), ([screen(9, 6), screen(1), screen(0, 1), screen()], 4, 0), ([screen(1)] * 99, None, 1)):
            seen, notes, clock = [], [], iter(range(99))
            ctx = SimpleNamespace(note=notes.append, target=SimpleNamespace(capture_image=lambda head: seen.append(head) or looks[len(seen) - 1]))
            with mock.patch.object(marker, 'time', SimpleNamespace(monotonic=lambda: next(clock), sleep=lambda _: None)):
                marker._full(ctx, 0)
            self.assertEqual(len(notes), noted)
            if taken:
                self.assertEqual(len(seen), taken)

    def test_the_small_page_opens_on_its_monitor_whichever_is_the_main_one(self):
        """monitors.tray_monitor on Mint: with monitor 2 as the main one, X11 and GTK list it first, and the page opened on monitor 1."""
        corners, opened = [(0, 0), (1280, 0)], []
        display = SimpleNamespace(get_monitor=lambda n: SimpleNamespace(get_geometry=lambda: SimpleNamespace(x=corners[1 - n][0], y=0)))
        scope = SimpleNamespace(root='/run', initialize=lambda: None, write=lambda *_: None, close=lambda: [],
                                launch=lambda command, **_: opened.append(marker_window.corner(command[4], display)))
        wall = type('Wall', (dict,), dict(monitors=[dict(x=x, y=y) for x, y in corners], move=lambda *_: None))()
        with mock.patch.object(marker, 'Scope', lambda ctx: scope), mock.patch.object(monitors.time, 'sleep'), \
                mock.patch.object(marker, 'Fixture', lambda **_: SimpleNamespace(show=lambda _: None)):
            for head in 0, 1:
                with monitors._page(SimpleNamespace(profile={'session': 'x11'}), wall, head):
                    pass
        self.assertEqual(opened, corners)
        self.assertEqual(marker_window.corner('1', display), (0, 0), 'a check that changes no main monitor may give the number')

    def test_a_check_that_never_looks_cannot_pass(self):
        with self.assertRaisesRegex(RecipeBlocked, 'never compared'), fresh():
            pass

    def test_the_page_is_white_while_text_is_read_and_has_its_marker_again(self):
        for shown in ([], marker.stamp(7)):
            seen, screen = [], [Counter(), Counter({7: 40})]       # the screen shows the blocks a moment after the page has drawn them
            ctx = SimpleNamespace(proved=['before'], target=SimpleNamespace(capture_image=lambda head: screen.pop(0)))
            page = SimpleNamespace(shown=shown, heads=(0,), show=lambda blocks: (seen.append(blocks), ctx.proved.append('the marker window drew')))
            with mock.patch.object(marker, 'read', lambda image: image), self.assertRaises(RecipeFailed), marker.plain(ctx, page):
                self.assertEqual(seen, [[]] if shown else [], 'a page without a marker is left alone')
                ctx.proved.append('the menu shows a row')
                raise RecipeFailed('the row is not there')
            self.assertEqual(seen, [[], shown] if shown else [])
            self.assertEqual(len(screen), 0 if shown else 2, 'whoever comes next finds them on the screen')
            self.assertEqual(ctx.proved, ['before', 'the menu shows a row'], 'only what the check itself saw')
        with marker.plain(ctx, None):
            pass


class RecordingTests(unittest.TestCase):
    """A clip of the counter pattern, whose counter was START and STOP on the screen."""

    def clip(self, first, last, start=1000, stop=1600, frozen=False, **how):
        ctx, shown = Context(**how), iter([start, stop])
        if how.get('red'):
            marker.older(ctx)
        later = iter([] if frozen else range(stop + 100, stop + 9000, 200))
        now = lambda: next(shown, None) or next(later, stop) % marker.COUNTS  # noqa: E731
        ctx.wait = lambda right, what: next((None for _ in range(20) if right()), None) if not frozen else Context.wait(ctx, right, what)
        with marker.recording(ctx, now) as clock:
            clock.started()
            clock.stopped()
            clock.check(first, last)
        return ctx

    def test_a_new_recording_passes(self):
        for first, last in ((1000, 1600), (1050, 1580), (990, 1601)):
            self.assertEqual(self.clip(first, last).proved, [marker.IS_NEW])
        self.clip(65500, 60, start=65400, stop=70)      # the counter began again

    def test_an_older_recording_is_refused(self):
        for first, last in ((100, 700), (1000, 1400), (700, 1600), (1000, 1800), (None, 1600), (1000, None)):
            with self.assertRaisesRegex(RecipeFailed, marker.IS_NEW):
                self.clip(first, last)

    def test_the_deliberate_failure(self):
        for ends in ((1000, 1600), (65400, 464)):
            with self.assertRaisesRegex(RecipeFailed, marker.IS_NEW):
                self.clip(*ends, *ends, red=True)

    def test_a_pattern_that_stands_still_is_the_labs_fault(self):
        for how in ({'stop': 1000}, {'frozen': True, 'red': True}):
            with self.assertRaises(RecipeBlocked):
                self.clip(1000, how.get('stop', 1600), **how)

    def test_a_check_that_never_compares_cannot_pass(self):
        with self.assertRaises(RecipeBlocked), marker.recording(Context(), lambda: 1):
            pass

    def test_the_counter_is_read_from_a_picture_of_the_screen(self):
        for scale in (1, 1.5, 2):
            screen, bars = Image.new('RGB', (1500, 900), 'red'), Image.new('RGB', (640, 320), (15, 25, 36))
            for bit in range(16):
                bars.paste((255 * (40007 >> bit & 1),) * 3, (bit * 40 + 2, 4, bit * 40 + 38, 52))
            size = round(640 * scale), round(320 * scale)
            screen.paste(bars.resize(size, Image.BILINEAR), (31, 17))
            self.assertEqual(marker.counter(screen, (31, 17, *size)), 40007)


if __name__ == '__main__':
    unittest.main()
