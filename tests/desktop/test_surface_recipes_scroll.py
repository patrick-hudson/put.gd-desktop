#!/usr/bin/env python3
"""The scrolling checks' reader: a right picture passes, and each way a capture goes wrong is named."""
from __future__ import annotations

from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.fixtures.scroll_ruler import FOOTER, HEADER, Layout, paint, score

PAGE = Layout(1000, header=40, footer=40)
ROWS = [HEADER, *range(100), FOOTER]


def page(rows, layout=PAGE):
    picture = paint(layout, rows)
    for y in range(0, picture.height, round(layout.row)):   # each row's text, beside its code
        picture.paste((10, 15, 28), (20, y + 14, 120, y + 24))
    return picture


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

    def test_something_painted_over_a_right_page_is_seen(self):
        picture = page(ROWS)
        picture.paste((0, 0, 0), (900, 900, 912, 916))
        self.assertIn("something else is painted at 900,900", str(score(picture, PAGE, height=4080)))
        self.assertIn("the text is gone from rows 0-99", str(score(paint(PAGE, ROWS), PAGE, height=4080)))
        covered = page(ROWS)
        covered.paste((0, 0, 0), (0, 40, 208, 4040))
        self.assertIn("the text is gone from rows 0-99", str(score(covered, PAGE, height=4080)))


if __name__ == "__main__":
    unittest.main()
