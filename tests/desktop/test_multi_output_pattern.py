"""The numbered pictures that two-monitor captures are compared with."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import lab, multi_output_fixture as pattern  # noqa: E402

LEFT, RIGHT = {'x': 0, 'y': 0, 'width': 1280, 'height': 800}, {'x': 1280, 'y': 32, 'width': 1024, 'height': 768}


def picture(rect, **scene):
    return pattern.expected_picture([LEFT, RIGHT], rect, (), {**pattern.SCENE, **scene})


class PatternTests(unittest.TestCase):
    def test_no_wrong_capture_looks_right(self):
        """Another monitor, a rectangle one pixel off and a leftover countdown each differ from what is expected."""
        region = [1480, 212, 413, 307]
        right = picture(region)
        for wrong in (picture(region, swap=True), picture(region, repaint=True), picture([1481, 212, 413, 307]), picture([1480, 213, 413, 307])):
            self.assertNotEqual(wrong.tobytes(), right.tobytes())
        self.assertNotEqual(picture([1280, 32, 1024, 768], plate=True).tobytes(), picture([1280, 32, 1024, 768]).tobytes())

    def test_a_region_is_that_part_of_the_desktop(self):
        desktop = picture([0, 0, 2304, 800])
        self.assertEqual(picture([1180, 100, 700, 200]).tobytes(), desktop.crop((1180, 100, 1880, 300)).tobytes())
        self.assertEqual(desktop.getpixel((2000, 10))[3], 0, 'no monitor covers this place')

    def test_wlroots_monitors_are_in_the_order_of_the_guest(self):
        """labwc lists its outputs in the order they appeared, the VM numbers them."""
        listed = [{'name': name, 'enabled': True, 'position': {'x': m['x'], 'y': m['y']},
                   'modes': [{'width': m['width'], 'height': m['height'], 'current': True}]}
                  for name, m in (('Virtual-2', RIGHT), ('Virtual-1', LEFT))]
        self.assertEqual([o['name'] for o in lab.parse_wlr_randr(listed)['outputs']], ['Virtual-1', 'Virtual-2'])


if __name__ == '__main__':
    unittest.main()
