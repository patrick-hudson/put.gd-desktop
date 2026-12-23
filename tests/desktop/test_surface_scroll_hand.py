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
    """A desktop whose page fills the screen: how far a push takes the pointer, and when the page says so."""

    def __init__(self, width, height, unit, start, silent=(), slow=.3):
        self.now, self.size, self.unit, self.silent, self.slow = 0., (width, height), unit, silent, slow
        self.at, self.told, self.corners = [*start], None, 0

    def rel(self, dx, dy):
        self.corners += abs(dx) > 1000
        gain = self.unit * (self.slow if max(abs(dx), abs(dy)) < 5 else 1)   # a desktop slows a slow mouse down further
        for axis, push in enumerate((dx, dy)):
            self.at[axis] = min(self.size[axis] - 1, max(0, self.at[axis] + push * gain))

    def sleep(self, seconds):
        self.now += seconds

    def time(self):
        return self.now

    def state(self):
        if not any(start <= self.now < end for start, end in self.silent):
            self.told = [int(self.at[0]), int(self.at[1])]
        return {"point": self.told}


class HandTests(unittest.TestCase):
    def go(self, desk, x, y):
        hand = host.Hand.__new__(host.Hand)
        hand.devices, hand.state, hand.halt = desk, desk.state, lambda: False
        with mock.patch.object(host, "time", desk):
            hand.to(x, y)
        self.assertLessEqual(max(abs(desk.at[0] - x), abs(desk.at[1] - y)), 13)

    def test_it_arrives_at_125_percent_after_two_silences(self):
        # Mint draws a display at 125% twice as large and shrinks it: one step of the mouse is half a px of the page.
        for slow in (.2, .25, .3, .5, 1):
            for first, between, second in ((6.5, 1, 6.5), (8, 1, 8), (8, 3, 8)):
                with self.subTest(slow=slow, silences=(first, between, second)):
                    begin = .2 + first + between
                    desk = Desk(1536, 864, .5, (140, 320), silent=((.2, .2 + first), (begin, begin + second)), slow=slow)
                    self.go(desk, 600, 360)

    def test_a_silent_page_still_sends_it_to_the_corner(self):
        # Pushing on while the page says nothing would take the pointer anywhere (#3413).
        desk = Desk(1920, 1080, 1, (140, 320), silent=((.2, 9),))
        self.go(desk, 600, 360)
        self.assertGreater(desk.corners, 0)

    def test_a_page_that_never_hears_the_mouse_is_still_reported(self):
        with self.assertRaisesRegex(host.Stuck, "never reached the page"):
            self.go(Desk(1920, 1080, 0, (140, 320)), 600, 360)


if __name__ == "__main__":
    unittest.main()
