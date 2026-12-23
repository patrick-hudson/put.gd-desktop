"""The scrolling checks' mouse finds its point on any page, however little a push moves the pointer there."""
import importlib.util
from pathlib import Path
import sys
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/lab"))
spec = importlib.util.spec_from_file_location("scroll_host_under_test", ROOT / "tools/lab/surface_driver/fixtures/scroll_host.py")
host = importlib.util.module_from_spec(spec)
spec.loader.exec_module(host)


class Desk:
    """A desktop whose page fills the screen: how far a push takes the pointer, and when the page says so, LATE seconds after it."""

    def __init__(self, width, height, unit, start, silent=(), slow=.3, late=0.):
        self.now, self.size, self.unit, self.silent, self.slow = 0., (width, height), unit, silent, slow
        self.at, self.told, self.corners, self.late, self.way = [*start], None, 0, late, [(-1e9, [int(v) for v in start])]

    def rel(self, dx, dy):
        self.corners += abs(dx) > 1000
        gain = self.unit * (self.slow if max(abs(dx), abs(dy)) < 5 else 1)   # a desktop slows a slow mouse down further
        for axis, push in enumerate((dx, dy)):
            self.at[axis] = min(self.size[axis] - 1, max(0, self.at[axis] + push * gain))
        self.way.append((self.now, [int(v) for v in self.at]))

    def sleep(self, seconds):
        self.now += seconds

    def time(self):
        return self.now

    def state(self):
        if not any(start <= self.now < end for start, end in self.silent):
            self.told = [place for when, place in self.way if when <= self.now - self.late][-1]
        return {"point": self.told}


class HandTests(unittest.TestCase):
    def go(self, desk, x, y, near=12):
        hand = host.Hand.__new__(host.Hand)
        hand.devices, hand.state, hand.halt = desk, desk.state, lambda: False
        with mock.patch.object(host, "time", desk):
            hand.to(x, y, near)
        self.assertLessEqual(max(abs(desk.at[0] - x), abs(desk.at[1] - y)), near + 1)

    def test_it_arrives_at_125_percent_after_two_silences(self):
        # Mint draws a display at 125% twice as large and shrinks it: one step of the mouse is half a px of the page.
        for slow in (.2, .25, .3, .5, 1):
            for first, between, second in ((6.5, 1, 6.5), (8, 1, 8), (8, 3, 8)):
                with self.subTest(slow=slow, silences=(first, between, second)):
                    begin = .2 + first + between
                    desk = Desk(1536, 864, .5, (140, 320), silent=((.2, .2 + first), (begin, begin + second)), slow=slow)
                    self.go(desk, 600, 360)

    def test_it_arrives_in_time_where_the_page_answers_late(self):
        # Mint's guest, 2026-12-23: the minute was up 24 px beside the point. Each push went a small part of the way that was left.
        # And where a word about an earlier push came last, the hand took that for its place: go() looks where the pointer really is.
        for late in (0, .3, 1, 1.5, 2.5):
            for unit in (.35, .5, 1, 2):
                for silent in ((), ((.2, 8),)):
                    with self.subTest(late=late, unit=unit, silent=silent):
                        desk = Desk(1536, 864, unit, (140, 320), silent=silent, late=late)
                        self.go(desk, 600, 360)
                        self.assertLess(desk.now, 45)

    def test_a_word_about_an_earlier_push_does_not_confuse_it(self):
        # What the hand did before is still on its way to the page when it is sent somewhere else.
        for late in (.3, 1, 2.5):
            with self.subTest(late=late):
                desk = Desk(1920, 1080, 1, (900, 700), late=late)
                desk.now = 1.
                desk.rel(-400, -300)
                self.go(desk, 600, 360)

    def test_it_does_not_swing_round_a_small_target(self):
        # The page's scrollbar has to be met within 3 px, by a mouse that a desktop makes faster when it is moved fast.
        for unit in (.5, 1, 1.3, 2):
            for late in (0, .5):
                with self.subTest(unit=unit, late=late):
                    self.go(Desk(1536, 864, unit, (140, 320), late=late), 600, 360, near=3)

    def test_it_comes_in_from_the_corner_where_the_page_answers_late(self):
        # Several pushes are on their way when the page speaks again: its first word is about one of them only.
        for unit in (.35, .65, 1):
            for late in (.5, 1.5, 2.5):
                for silent in (3, 6.5, 8):
                    with self.subTest(unit=unit, late=late, silent=silent):
                        self.go(Desk(1536, 864, unit, (140, 320), silent=((.2, .2 + silent),), late=late), 600, 360)

    def test_a_silent_page_still_sends_it_to_the_corner(self):
        # Pushing on while the page says nothing would take the pointer anywhere (#3413).
        desk = Desk(1920, 1080, 1, (140, 320), silent=((.2, 9),))
        self.go(desk, 600, 360)
        self.assertGreater(desk.corners, 0)

    def test_a_page_that_never_hears_the_mouse_is_still_reported(self):
        with self.assertRaisesRegex(host.Stuck, r"never reached the page.*\d+ pushes in 6\d s, \d+ times in from the corner; the page's slowest answer took"):
            self.go(Desk(1920, 1080, 0, (140, 320)), 600, 360)


if __name__ == "__main__":
    unittest.main()
