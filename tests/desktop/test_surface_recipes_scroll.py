#!/usr/bin/env python3
"""The scrolling checks' reader: a right picture passes, and each way a capture goes wrong is named."""
from __future__ import annotations

from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from PIL import Image  # noqa: E402

from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.fixtures.scroll import Scroll
from tools.lab.surface_driver.recipes import scroll
from tools.lab.surface_driver.recipes.scroll import end_unlike  # noqa: E402
from tools.lab.surface_driver.fixtures.scroll_ruler import FOOTER, HEADER, Layout, paint, score

PAGE = Layout(1000, header=40, footer=40)
ROWS = [HEADER, *range(100), FOOTER]


def page(rows, layout=PAGE):
    picture = paint(layout, rows)
    for y in range(0, picture.height, round(layout.row)):   # each row's text, beside its code
        picture.paste((10, 15, 28), (20, y + 14, 120, y + 24))
    return picture


class StoppedEarly(unittest.TestCase):
    """A red run that ends before its last break is no failure on purpose, whatever it missed by then."""

    def run_it(self, red, ready):
        def expect(right, what):
            if not right:
                raise RecipeFailed(what)
        ctx = SimpleNamespace(broken=red, expect=expect)

        def check(ctx):
            expect(ready, "a scrolling capture gets ready")
            if red:
                fixture = Scroll.__new__(Scroll)
                fixture.ctx, fixture.missed = ctx, ["rows 80-82 missing"]
                fixture.tell()
        with patch.object(scroll.api, "recipe", return_value=lambda function: function):
            scroll.recipe(red=scroll.in_turn)(check)(ctx)

    def test_a_failure_before_the_end_is_not_the_break(self):
        with self.assertRaisesRegex(RecipeBlocked, "the red run stopped at something it did not break: a scrolling capture gets ready"):
            self.run_it(True, ready=False)

    def test_a_run_that_came_to_its_end_is_a_failure(self):
        with self.assertRaisesRegex(RecipeFailed, "^1 broken in turn, each one missed: rows 80-82 missing$"):
            self.run_it(True, ready=True)

    def test_an_ordinary_run_only_fails(self):
        self.run_it(False, ready=True)
        with self.assertRaisesRegex(RecipeFailed, "^a scrolling capture gets ready$"):
            self.run_it(False, ready=False)

    def test_a_driver_that_gives_up_where_the_break_is_due_saw_nothing(self):
        for error, due in ((RecipeFailed, True), (DriverFailed, False)):
            with self.assertRaises(error) as caught, Scroll.due(None):
                raise error("Esc ends the capture")
            self.assertIs(caught.exception.due, due)

    def test_every_check_with_a_red_run_says_where_its_break_is_due(self):
        found = [one.function for one in scroll.api.REGISTRY if one.function.__module__ == scroll.__name__ and one.red]
        self.assertGreater(len(found), 30)
        ways = ("tell", "due", "midway", "drag_out", "by_agent")
        for function in found:
            self.assertTrue(set(ways) & set(function.__wrapped__.__code__.co_names), function.__name__)


class DoneOnTheWayUp(unittest.TestCase):
    """The mouse has to stop put.gd before the page is at its top. After that the picture rightly starts there (#3099)."""

    def run_it(self, **view):
        s, ctx = MagicMock(missed=None, view={"state": "done", "endReason": "done", **view}), MagicMock()
        s.look.return_value, s.state.return_value = s.view, {"y": 900}
        s.read.return_value.problems = []
        s.describe.return_value = s.view["state"]
        ctx.fixture.return_value = s
        ctx.blocked.side_effect = lambda reason: (_ for _ in ()).throw(RecipeBlocked(reason))
        with patch.object(scroll, "STATES", {"scrollingToTop": "Scrolling to the top"}), patch.object(scroll, "reach"):
            scroll.done_halfway(ctx)
        return s

    def test_a_run_that_was_at_the_top_already_could_not_run(self):
        with self.assertRaisesRegex(RecipeBlocked, "at the top"):
            self.run_it()

    def test_a_run_stopped_on_its_way_is_judged(self):
        self.run_it(topReached=False).expect_all.assert_called_once_with({"scrollingToTop": ""})

    def test_a_run_that_failed_is_a_failure(self):
        for state in ("failed", "cancelled"):
            (outcomes,), _ = self.run_it(state=state, endReason=None).expect_all.call_args
            self.assertIn("instead of done", outcomes["scrollingToTop"])


class SavedPicture(unittest.TestCase):
    def read(self, rows, *, layout=PAGE, height=4080, **wanted):
        return str(score(page(rows, layout), layout, height=height, **wanted))

    def test_a_right_picture_passes(self):
        self.assertEqual(self.read(ROWS), "rows 0-99 are there once, in order, in an image 4080 px tall")
        self.assertIn("rows 15-99 are there once", self.read([HEADER, *range(15, 100), FOOTER], height=3480, start=600))
        self.assertIn("rows 0-99 are there once", self.read(ROWS, layout=PAGE.scaled(1.25), height=5100))

    def test_wrong_rows_are_named(self):
        self.assertIn("rows 29-31 missing", self.read(ROWS[:30] + ROWS[33:]))
        self.assertIn("rows 26-28 there more than once", self.read(ROWS[:30] + ROWS[27:]))
        self.assertIn("out of order", self.read([*ROWS[:30], ROWS[31], ROWS[30], *ROWS[32:]]))
        self.assertFalse(score(page(ROWS[:60]), PAGE, height=4080).ok)
        self.assertFalse(score(page(ROWS[1:]), PAGE, height=4040).ok, "a missing header")

    def test_torn_bars_are_not_called_missing_rows(self):
        picture = page(ROWS)
        for top in (900, 1700, 2500, 3300):   # two bars keep the pixels of another moment
            picture.paste(picture.crop((256, top, 304, top + 400)), (256, top + 27))
        said = str(score(picture, PAGE, height=4080))
        self.assertIn("the bars it reads are torn", said)
        self.assertNotIn(" missing", said)
        self.assertNotIn("torn", self.read(ROWS[:30] + ROWS[33:]))

    def test_something_painted_over_a_right_page_is_seen(self):
        picture = page(ROWS)
        picture.paste((0, 0, 0), (900, 900, 912, 916))
        self.assertIn("something else is painted at 900,900", str(score(picture, PAGE, height=4080)))
        self.assertIn("the text is gone from rows 0-99", str(score(paint(PAGE, ROWS), PAGE, height=4080)))
        covered = page(ROWS)
        covered.paste((0, 0, 0), (0, 40, 208, 4040))
        self.assertIn("the text is gone from rows 0-99", str(score(covered, PAGE, height=4080)))


class LastScreen(unittest.TestCase):
    """The last lines of two captures put.gd really damaged (#3047), beside the same lines of the page."""

    def test_the_damage_of_3047_is_seen(self):
        for desktop, where in (("omarchy", "70,121 to 426,131"), ("budgie", "0,102 to 548,173")):
            page, saved = (Image.open(ROOT / f"tests/fixtures/scroll-last-lines-{desktop}-{what}.png") for what in ("page", "saved"))
            above = Image.new("RGB", (page.width, 100), "white")
            whole = {}
            for name, end in (("page", page), ("saved", saved)):
                whole[name] = Image.new("RGB", (page.width, 100 + page.height))
                whole[name].paste(above, (0, 0))
                whole[name].paste(end, (0, 100))
            self.assertEqual(end_unlike(whole["page"], page), "")
            self.assertIn(where, end_unlike(whole["saved"], page))

    def test_a_picture_of_another_size_is_refused(self):
        self.assertIn("999 by 720", end_unlike(Image.new("RGB", (999, 720)), Image.new("RGB", (1000, 720))))
        self.assertIn("1000 by 700", end_unlike(Image.new("RGB", (1000, 700)), Image.new("RGB", (1000, 720))))


if __name__ == "__main__":
    unittest.main()
