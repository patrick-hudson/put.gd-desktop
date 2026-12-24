#!/usr/bin/env python3
"""The bar inside a captured area that fills the screen: what the check for scrollbar.inside accepts, and what it doesn't."""
import json
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from PIL import ImageDraw  # noqa: E402

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.fixtures.scroll import Scroll  # noqa: E402
from tools.lab.surface_driver.fixtures.scroll_ruler import Layout, cell, paint  # noqa: E402
from tools.lab.surface_driver.recipes import scroll_inside as inside  # noqa: E402

WIDTH, HEIGHT, ROWS = 1920, 1080, 100
LAYOUT = Layout(WIDTH)
PLACES = {"bar": (1317, 1018, 593, 52), "autoScroll": (1617, 1026, 128, 36), "done": (1753, 1026, 64, 36), "cancel": (1825, 1026, 73, 36)}
STRIPE = 1696


def page(rows=range(ROWS)):
    picture = paint(LAYOUT, list(rows))
    for y in range(0, picture.height, 40):      # each row's words
        picture.paste((10, 15, 28), (20, y + 14, 120, y + 24))
    return picture


DARK, INK = (0x18, 0x18, 0x1B), (0xED, 0xED, 0xEF)      # Theme.cpp


def bar(screen, places=PLACES, colour=(246, 246, 246), ink=(20, 20, 20)):
    draw = ImageDraw.Draw(screen)
    x, y, w, h = places["bar"]
    draw.rounded_rectangle((x, y, x + w - 1, y + h - 1), 6, fill=colour)
    for name in inside.BUTTONS:
        x, y, w, h = places[name]
        draw.rectangle((x + 8, y + 8, x + w - 9, y + h - 9), outline=ink, width=2)
    return screen


def saved(rows=range(ROWS)):
    """What put.gd saves: behind the bar it never saw the last rows, and draws the colours above them on down."""
    picture = page(rows)
    top = picture.height - HEIGHT + 1018 - 18
    for x in range(1317 - 22, WIDTH):
        picture.paste(picture.getpixel((x, top - 1)), (x, top, x + 1, picture.height))
    return picture


def last_screen(picture):
    return picture.crop((0, picture.height - HEIGHT, WIDTH, picture.height))


class TheBarOnTheScreen(unittest.TestCase):
    def wrong(self, places=PLACES, **look):
        plain = last_screen(paint(LAYOUT, range(ROWS)))
        return inside.bar_wrong(places, bar(last_screen(page()), places, **look), plain)

    def test_a_whole_bar_in_a_corner_passes_light_or_dark(self):
        self.assertEqual(self.wrong(), "")
        self.assertEqual(self.wrong(colour=DARK, ink=INK), "")

    def moved(self, dx, dy):
        return {name: (x + dx, y + dy, w, h) for name, (x, y, w, h) in PLACES.items()}

    def test_something_of_many_colours_there_is_not_the_bar(self):
        plain, screen = last_screen(paint(LAYOUT, range(ROWS))), bar(last_screen(page()), colour=DARK, ink=INK)
        for x in range(1317, 1910, 8):      # as large as the bar and with its buttons, but with stripes behind them
            screen.paste((x % 251, 40, 200), (x, 1018, x + 5, 1070))
        self.assertEqual(inside.bar_wrong(PLACES, screen, plain), "its place does not have the one flat colour of the bar")

    def test_only_the_lower_right_corner_is_the_right_one(self):
        for dx, dy in ((-1307, 0), (0, -1008), (-1307, -1008)):
            for look in ({}, {"colour": DARK, "ink": INK}):
                self.assertIn("not in the lower right corner", self.wrong(self.moved(dx, dy), **look), (dx, dy))
        self.assertEqual(self.wrong(self.moved(0, -44)), "")      # above a panel

    def test_one_that_is_cut_off_or_in_no_corner_fails(self):
        self.assertIn("and the screen has 1920 by 1080", self.wrong(self.moved(20, 0)))
        self.assertIn("not in the lower right corner", self.wrong(self.moved(-300, 0)))
        self.assertIn("not in the lower right corner", self.wrong(self.moved(0, -300)))

    def test_one_that_is_not_there_or_half_covered_fails(self):
        plain, rows = last_screen(paint(LAYOUT, range(ROWS))), last_screen(page())
        self.assertRegex(inside.bar_wrong(PLACES, rows, plain), r"only \d+% of its place is covered")
        half = bar(rows.copy())
        half.paste(rows.crop((1600, 1018, 1910, 1070)), (1600, 1018))
        self.assertRegex(inside.bar_wrong(PLACES, half, plain), r"only \d+% of its place is covered")

    def test_a_missing_button_or_a_larger_bar_fails(self):
        plain = last_screen(paint(LAYOUT, range(ROWS)))
        screen = bar(last_screen(page()))
        without = screen.copy()
        without.paste((246, 246, 246), (1753, 1026, 1817, 1062))
        self.assertEqual(inside.bar_wrong(PLACES, without, plain), "nothing is drawn where its button done is")
        screen.paste((246, 246, 246), (1317, 970, 1910, 1018))
        self.assertEqual(inside.bar_wrong(PLACES, screen, plain), "something else lies beside it")


class TheSavedPicture(unittest.TestCase):
    def judge(self, picture):
        return inside.picture_wrong(picture, LAYOUT, PLACES["bar"], ROWS, HEIGHT)

    def test_every_row_with_the_corner_filled_in_passes(self):
        self.assertEqual(self.judge(saved()), ("", 0))

    def test_the_known_stripe_is_told_and_not_taken_for_the_bar(self):
        picture = saved()
        picture.paste(cell(42, 73), (STRIPE, 1720, STRIPE + 16, 2168))
        wrong, stripe = self.judge(picture)
        self.assertEqual(wrong, "")
        self.assertGreater(stripe, 1000)

    def test_a_desktop_that_shows_colours_a_little_differently_passes_with_the_stripe_too(self):
        picture = saved()
        picture.paste(cell(42, 73), (STRIPE, 1720, STRIPE + 16, 2168))
        for by in (6, -6):      # Debian's Plasma
            wrong, stripe = self.judge(picture.point(lambda v: max(0, min(255, v + by))))
            self.assertEqual(wrong, "")
            self.assertGreater(stripe, 1000)

    def test_any_other_colour_in_that_column_and_a_stripe_elsewhere_fail(self):
        for colour, x in (((246, 246, 246), STRIPE), ((20, 20, 20), STRIPE), (cell(42, 70), STRIPE - 48), (cell(95, 9), 672)):
            picture = saved()
            picture.paste(colour, (x, 1720, x + 16, 1900))
            self.assertIn("something else is painted", self.judge(picture)[0], (colour, x))

    def test_the_bar_is_noticed_wherever_it_got_in(self):
        x, y, w, h = PLACES["bar"]
        piece = bar(last_screen(page())).crop((x, y, x + w, y + h))
        for part, top, said in ((piece, 1500, "something else is painted"), (piece, 2920 + y, "the bar is in the picture"),
                                (piece.crop((0, 0, w, 4)), 2920 + y, "the bar is in the picture")):
            picture = saved()
            picture.paste(part, (x, top))
            self.assertIn(said, self.judge(picture)[0])

    def test_a_shadow_that_stayed_in_the_corner_is_noticed(self):
        picture, box = saved(), (1317, 3930, 1910, 3938)
        picture.paste(picture.crop(box).point(lambda v: v * 7 // 10), box[:2])
        self.assertIn("the bar is in the picture", self.judge(picture)[0])

    def test_rows_that_are_missing_twice_or_cut_off_fail(self):
        rows = list(range(ROWS))
        for order, said in ((rows[:60] + rows[63:], "rows 60-62 missing"), (rows[:45] + rows[41:], "there more than once")):
            self.assertIn(said, self.judge(saved(order))[0])
        self.assertIn("px tall instead of 4000", self.judge(saved().crop((0, 0, WIDTH, 3900)))[0])


class TheCheck(unittest.TestCase):
    """The recipe itself, with a put.gd that does right or wrong."""

    def run_check(self, red=False, on_screen=None, picture=None, scale=1, told=True, screens=1, wlr=None):
        self.proved, self.opened, notes, s = [], [], [], Scroll.__new__(Scroll)
        pictures = iter([on_screen or bar(last_screen(page()))])

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)
            self.proved.append(words)

        def blocked(words, issue=None):
            raise RecipeBlocked(words)

        def shell(script, cleanup=False):      # display_scale.py read, by the driver's own way there, and on Budgie wlr-randr after it
            if script.endswith("wlr-randr --json"):
                self.assertFalse(told)
                off = {"name": "off", "enabled": False, "scale": 2.0}
                return {"returncode": 0, "stdout": json.dumps([off] + [{"name": "one", "enabled": True, "scale": scale}] * screens) if wlr is None else wlr}
            self.assertIn("base64", script)
            said = {"displays": [{"name": "one", "scale": scale}] * screens} if told else {"cannot": "this check knows no way to set the display's scale on this desktop"}
            return {"returncode": 0, "stdout": json.dumps(said)}

        def opens(**spec):      # a page as large as the picture of a scaled screen never fits, and the real one ends like this
            self.opened.append(spec)
            if scale != 1:
                raise RecipeBlocked("the page never showed")

        def break_here():
            if red:
                ctx.recipe.red(ctx)
                ctx.broken = True
        ctx = SimpleNamespace(red=red, shell=shell, broken=False, expect=expect, blocked=blocked, break_here=break_here, note=notes.append, notes=notes,
                              fixture=lambda name: s, wait=lambda good, *_a, **_k: self.assertTrue(good()),
                              target=SimpleNamespace(capture_image=lambda: next(pictures, last_screen(page()))),
                              recipe=next(one for one in inside.scroll.api.REGISTRY if one.name == "scroll_inside.no_room"))
        s.ctx, s.app, s.missed, s.called, s.view, s.origin, rows_left = ctx, "firefox", None, "saved", {}, (0, 0), list(range(ROWS))
        s.spec = {"left": 0, "top": 0, "width": WIDTH, "height": HEIGHT, "header": 0, "footer": 0, "rows": ROWS}
        doing = dict(screen=lambda: (WIDTH, HEIGHT), open=opens, hand=lambda *_: None, begin=lambda _: None, again=lambda: None,
                     state=lambda: {"dpr": scale, "still": True, "y": 2920, "max": 2920}, buttons=lambda: PLACES, picture=lambda _: None,
                     keep=lambda *_: None, finish=lambda _: None, expect_end=lambda **_: None, lines=lambda *_: [],
                     page=lambda do, rows: [rows_left.remove(row) for row in rows], saved=lambda: picture or saved(rows_left))
        ctx.out = Path(self.enterContext(__import__("tempfile").TemporaryDirectory()))
        with patch.multiple(s, **doing):
            ctx.recipe.function(ctx)
        return notes

    def test_a_right_bar_and_a_right_picture_pass(self):
        self.run_check()
        self.assertEqual(self.proved, ["the bar lies whole inside the lower right corner of the captured area",
                                       "the picture has every row of the page and nothing of the bar"])

    def test_the_stripe_is_only_noted(self):
        picture = saved()
        picture.paste(cell(42, 73), (STRIPE, 1720, STRIPE + 16, 2168))
        self.assertTrue(any("#2821" in note for note in self.run_check(picture=picture)))

    def test_a_bar_that_is_not_there_or_got_into_the_picture_fails(self):
        with self.assertRaisesRegex(RecipeFailed, "the bar lies whole inside the lower right corner"):
            self.run_check(on_screen=last_screen(page()))
        picture = saved()
        picture.paste((246, 246, 246), (1317, 2000, 1910, 2052))
        with self.assertRaisesRegex(RecipeFailed, "nothing of the bar"):
            self.run_check(picture=picture)

    def test_all_six_breaks_are_missed(self):
        with self.assertRaisesRegex(RecipeFailed, "^6 broken in turn, each one missed: "):
            self.run_check(red=True)

    def test_a_wrong_picture_before_the_breaks_is_no_failure_on_purpose(self):
        with self.assertRaises((RecipeBlocked, RecipeFailed)) as caught:
            self.run_check(red=True, picture=page(range(60)))
        self.assertNotIn("broken in turn", str(caught.exception))

    def test_a_scaled_screen_is_not_judged(self):
        for told in (True, False):      # False: Budgie, which display_scale.py doesn't know
            with self.subTest(told=told):
                with self.assertRaisesRegex(RecipeBlocked, "this one is at 125%"):
                    self.run_check(scale=1.25, told=told)
                self.assertEqual(self.opened, [])
                with self.assertRaisesRegex(RecipeBlocked, "there are 2"):
                    self.run_check(screens=2, told=told)
                self.assertEqual(self.opened, [])

    def test_budgie_is_asked_in_its_own_way(self):
        self.run_check(told=False)
        self.assertEqual(len(self.proved), 2)
        for answer in ("", "[{}]", "null"):
            with self.assertRaisesRegex(RecipeBlocked, "did not say how many displays"):
                self.run_check(told=False, wlr=answer)


if __name__ == "__main__":
    unittest.main()
