"""The level of green in put.gd's tray icon, on the rows a real panel drew during an upload."""
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.context import DriverContext  # noqa: E402
from tools.lab.surface_driver.recipes import tray  # noqa: E402
from tools.lab.surface_driver.tray_look import Look  # noqa: E402

GREEN, BLUE, THIN = (98, 214, 155), (141, 180, 232), (42, 57, 71)


def icon(*rows):
    """An icon twelve pixels wide on a black panel; a THIN row is one no colour can be read from."""
    image = Image.new("RGB", (20, len(rows) + 6))
    for y, colour in enumerate(rows):
        image.paste(colour, (4, 3 + y, 16, 4 + y))
    return Look(image, (0, 0, *image.size))


class Filled(unittest.TestCase):
    def test_rows_without_a_colour_do_not_move_the_level(self):
        # Fedora with 77 % sent: blue is left only in the star's tip, above two thin rows. Counting rows said 91 %.
        look = icon(BLUE, THIN, THIN, *[GREEN] * 9, THIN, GREEN, GREEN)
        self.assertAlmostEqual(look.filled(), .8, places=2)

    def test_the_ends_and_the_wrong_way_round(self):
        self.assertEqual(icon(*[BLUE] * 10).filled(), 0)
        self.assertEqual(icon(*[GREEN] * 10).filled(), 1)
        self.assertIsNone(icon(*[GREEN] * 5, *[BLUE] * 5).filled())


class LeftBehind(unittest.TestCase):
    def test_put_gd_is_woken_by_the_scope_too(self):
        done, later = [], []
        scope = SimpleNamespace(defer=lambda label, function, priority: (done.append("deferred"), later.append(function)))
        ctx = SimpleNamespace(_tray_pid=4711, _fixture_manager=SimpleNamespace(scope=scope),
                              shell=lambda script, cleanup=False: done.append((script, cleanup)))
        tray._put_gd_frozen(ctx)
        self.assertEqual(done, ["deferred", ("kill -STOP 4711", False)])
        later[0]()
        self.assertEqual(done[-1], ("kill -CONT 4711", True))

    def test_only_the_x_of_put_gds_own_banner_is_clicked(self):
        asked, clicked = [], []
        banner = {"rect": [716, 50, 130, 20], "ancestors": [{"role": "window", "rect": [0, 0, 1920, 1080]}, {"role": "notification", "rect": [704, 4, 512, 146]},
                                                            {"role": "panel", "rect": [716, 50, 480, 90]}]}
        rows = {"title": [banner], "x": [{"rect": [1180, 16, 24, 24]}, {"rect": [1150, 16, 24, 24]}]}

        def accessible(query):
            asked.append(query)
            return rows["x" if "role" in query else "title"]
        ctx = SimpleNamespace(profile={"notifications": {"accessible": {"application": "gnome-shell*"}}}, accessible=accessible,
                              target=SimpleNamespace(capture_image=lambda head: Image.new("RGB", (1920, 1080))),
                              click_drawn=lambda x, y, head, still: clicked.append((x, y, still(Image.new("RGB", (1920, 1080))))))
        tray._close_warning(ctx, {"*Recording stopped*"})
        self.assertEqual(clicked, [(1192, 28, True)])
        self.assertEqual(asked[-1]["within"], [704, 4, 512, 48])
        rows["title"] = []
        tray._close_warning(ctx, {"*Recording stopped*"})
        self.assertEqual(len(clicked), 1)

    def test_a_check_forgets_what_the_one_before_it_noted(self):
        kept = {"_left_out": True, "_slip": 120, "_tray_other_colours": True, "_tray_by_pixels": True, "_tray_drawn": object()}
        ctx = DriverContext.__new__(DriverContext)
        ctx.__dict__.update(kept, _press_open=False, _held_codes=(), profile={}, _tier1_policy={}, _map_policy={})
        ctx.begin(SimpleNamespace(name="tray.menu_quit", timeout=60))
        self.assertEqual(kept.keys() & ctx.__dict__.keys(), set())


if __name__ == "__main__":
    unittest.main()
