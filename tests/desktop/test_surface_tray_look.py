"""The level of green in put.gd's tray icon, on the rows a real panel drew during an upload."""
import contextlib
import itertools
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab import record_run  # noqa: E402
from tools.lab.surface_driver import probe, tray_pixels  # noqa: E402
from tools.lab.surface_driver.context import DriverContext  # noqa: E402
from tools.lab.surface_driver.fixtures import tray as tray_fixtures  # noqa: E402
from tools.lab.surface_driver.recipes import history, monitors, outcomes, recording, selectors, tray, tray_rows  # noqa: E402
from tools.lab.surface_driver.recipes.tray import DriverFailed, RecipeBlocked, RecipeFailed, Stopped  # noqa: E402
from tools.lab.surface_driver.tray_look import Look, neighbours_colour  # noqa: E402

GREEN, BLUE, THIN = (98, 214, 155), (141, 180, 232), (42, 57, 71)


def icon(*rows):
    """An icon twelve pixels wide on a black panel; a THIN row is one no colour can be read from."""
    image = Image.new("RGB", (20, len(rows) + 6))
    for y, colour in enumerate(rows):
        image.paste(colour, (4, 3 + y, 16, 4 + y))
    return Look(image, (0, 0, *image.size))


class FromOutside(unittest.TestCase):
    """The icon in pictures of the whole screen, beside what put.gd says at that moment."""

    def test_a_picture_counts_only_with_one_answer_around_it(self):
        words = [(t / 10, t / 10 + .05, 10 <= t < 25) for t in range(40)]
        pictures = [(.3, .5, False), (.9, 1.1, True), (1.3, 1.6, True), (2.4, 2.6, False), (3, 3.2, False), (3.8, 4.2, False)]
        looks = tray._looks(pictures, words, .01)
        self.assertEqual([(round(at, 2), green, said) for at, green, said in looks],
                         [(.4, False, False), (1.45, True, True), (3.1, False, False)])

    def test_green_is_the_icon_that_is_done_and_not_the_plain_one(self):
        self.assertGreater(tray._green(icon(*[GREEN] * 6).image), 12)
        self.assertEqual(tray._green(icon(*[(230, 230, 230)] * 6).image), 0)
        self.assertEqual(tray._green(icon(*[BLUE] * 6).image), 0)

    def test_the_clock_of_the_desktop_and_the_scale_of_its_screen_count(self):
        ahead, done, now = 100, [], [1000.]     # a clock of its own: the machine's speed must not count

        def passes(seconds):
            now[0] += seconds

        def picture(_head):
            passes(.02)
            image = Image.new('RGB', (400, 200))
            if done and .3 < now[0] - done[0] < .9:
                image.paste(GREEN, (380, 0, 400, 20))
            return image

        def shell(_ctx, script):
            if script.startswith('date'):
                passes(.004)
                return '%.6f' % (now[0] - .002 + ahead)
            if script.startswith('cat'):
                at = lambda n: done[0] + ahead - .5 + n / 50
                return '\n'.join('%.3f %.3f %d' % (at(n), at(n) + .01, .3 < at(n) - done[0] - ahead < .9) for n in range(150))
            return ''
        ctx = SimpleNamespace(profile={'session': 'wayland', 'screens': [{'x': 0, 'y': 0, 'width': 200, 'height': 100, 'scale': 2}]},
                              target=SimpleNamespace(capture_image=picture), shell=lambda _script: None, note=lambda _text: None)
        clock = SimpleNamespace(time=lambda: now[0], sleep=passes)
        with patch.object(tray, '_shell', shell), patch.object(tray, 'WATCH_SECONDS', 2), patch.object(tray, 'time', clock):
            looks = tray._watched_from_outside(ctx, (190, 0, 10, 10), {'owner': ':1.1', 'path': '/Item'}, '/nowhere', lambda: done.append(now[0]))
        over = [green for _, green, said in looks if said]
        self.assertGreater(len(over), 5)
        self.assertGreaterEqual(sum(over), .8 * len(over))
        self.assertEqual(looks[-1][1:], (False, False))


class Filled(unittest.TestCase):
    def test_rows_without_a_colour_do_not_move_the_level(self):
        # Fedora with 77 % sent: blue is left only in the star's tip, above two thin rows. Counting rows said 91 %.
        look = icon(BLUE, THIN, THIN, *[GREEN] * 9, THIN, GREEN, GREEN)
        self.assertAlmostEqual(look.filled(), .8, places=2)

    def test_the_line_under_the_bar_is_not_part_of_the_icon(self):
        # NixOS with 33 % sent: the icon is 17 pixels high, the line lies 5 below it. Counting that far said 52 %.
        image = Image.new("RGB", (20, 27), (24, 26, 32))
        image.paste(BLUE, (4, 3, 16, 14))
        image.paste(GREEN, (4, 14, 16, 20))
        self.assertAlmostEqual(Look(image, (0, 0, 20, 27)).filled(), 6 / 17, places=2)
        image.paste((59, 66, 82), (0, 25, 20, 26))
        look = Look(image, (0, 0, 20, 26))
        self.assertAlmostEqual(look.filled(), 6 / 17, places=2)
        self.assertEqual(look.image.size, (12, 17))

    def test_the_ends_and_the_wrong_way_round(self):
        self.assertEqual(icon(*[BLUE] * 10).filled(), 0)
        self.assertEqual(icon(*[GREEN] * 10).filled(), 1)
        self.assertIsNone(icon(*[GREEN] * 5, *[BLUE] * 5).filled())


    def test_the_outline_of_a_small_icon_may_be_half_the_bars_colour(self):
        # Omarchy with 70 % sent, as the screen showed it: 6 of its 36 pixels are neither green nor blue.
        rows = ("...BB...", "...GG...", "..GGGG..", ".GGGGGG.", ".GGGGGG.", "GGGGGGGG", "...GG...", ".o....o.", "..oooo..")
        colours = {"B": BLUE, "G": GREEN, "o": (72, 125, 116), "y": (230, 200, 60), "w": (230, 230, 230), ".": (26, 27, 38)}

        def look(*rows):
            image = Image.new("RGB", (16, len(rows) + 8), colours["."])
            for y, row in enumerate(rows):
                for x, name in enumerate(row):
                    image.putpixel((x + 4, y + 4), colours[name])
            return Look(image, (0, 0, *image.size))
        self.assertEqual(look(*rows).tinted(), 1)
        self.assertLess(look(*rows).share("green") + look(*rows).share("blue"), .85)
        self.assertLess(look(*[row.replace("GGGG", "GyyG") for row in rows]).tinted(), .85)     # another colour inside
        for other in "yw":
            self.assertEqual(look(*[row.replace("G", other).replace("B", other) for row in rows]).tinted(), 0)
        self.assertLess(look(*[row.replace("G", "o") for row in rows]).tinted(), .85)


class TheBadgeOfAFailure(unittest.TestCase):
    """A failed icon, drawn from the shapes of IconArt::liftTrayAtSize: the mark and the disc over it have one colour."""

    def drawn(self, size, red, panel, *, disc=True, sign="!", compact=True, mark_in=None):
        from PIL import ImageDraw
        k = 16      # drawn large and scaled down, which gives the edges of a smooth drawing
        place = (lambda x, y: ((.75 * x - .75) * k, (.75 * y + 6) * k)) if compact else (lambda x, y: (x * k, y * k))

        def bend(start, by, end):
            at = lambda n, a, b, c: (1 - n) ** 2 * a + 2 * n * (1 - n) * b + n * n * c
            return [tuple(at(n / 12, *axis) for axis in zip(start, by, end)) for n in range(13)]
        mark = [(3, 23), *bend((3, 9), (3, 2), (10, 2)), (21, 2), *bend((21, 12), (21, 19), (14, 19)), (11, 19), (11, 15), (14, 12), (14, 15), (17, 15), (17, 6), (8, 6),
                (8, 9), (11, 9), (7.5, 12.5), (7.5, 18.5)]
        shape = Image.new("L", (24 * k, 24 * k))
        draw = ImageDraw.Draw(shape)
        draw.polygon([place(*point) for point in mark], fill=255)
        outline = Image.new("L", shape.size)
        ImageDraw.Draw(outline).line([place(*point) for point in [*mark, mark[0]]], fill=255, width=round(.65 * k), joint="curve")
        body = shape.copy()
        circle = lambda box, fill: draw.ellipse([v * k for v in box], fill=fill)
        if disc:
            circle((12, -1.5, 25.5, 12), 0)
            circle((13.5, 0, 24, 10.5), 255)
            if sign == "!":
                draw.rounded_rectangle([v * k for v in (18, 2, 19.5, 6)], .75 * k, fill=0)
                circle((18, 7, 19.5, 8.5), 0)
            elif sign == "||":
                draw.rectangle([v * k for v in (16.5, 2.5, 18, 8)], fill=0)
                draw.rectangle([v * k for v in (19.5, 2.5, 21, 8)], fill=0)
        image = Image.new("RGB", (size + 12, size + 8), panel)
        large = Image.new("RGB", shape.size, panel)
        large.paste(red, (0, 0), shape)
        if mark_in:
            body.paste(0, (12 * k, 0, 24 * k, 12 * k))
            large.paste(mark_in, (0, 0), body)
        if disc:        # the ring around the disc takes the line away too
            ImageDraw.Draw(outline).ellipse([v * k for v in (12, -1.5, 25.5, 12)], fill=0)
        large.paste((24, 33, 38), (0, 0), outline)
        image.paste(large.resize((size, size), Image.BOX), (6, 4))
        return Look(image, (0, 0, *image.size))

    def test_it_is_told_from_the_mark_below_it(self):
        for red, panel in (((229, 155, 147), (26, 27, 38)), ((164, 65, 57), (250, 250, 250))):
            for size in (16, 22, 24, 32, 48):
                with self.subTest(size=size, panel=panel):
                    look = self.drawn(size, red, panel)
                    self.assertIsNone(look.dot(), "the whole icon is red")
                    self.assertAlmostEqual(look.badge()[2], size * 10.5 / 24, delta=1)
                    self.assertEqual(look.bars(look.badge()), 1)
                    self.assertTrue(look.mark_is_red(look.badge()))
                    grey = self.drawn(size, red, panel, mark_in=(214, 214, 210) if panel[0] < 99 else (60, 60, 60))
                    self.assertEqual(grey.bars(grey.badge()), 1)
                    self.assertFalse(grey.mark_is_red(grey.badge()))

    def test_an_icon_without_it_or_with_another_sign_has_none(self):
        for size in (16, 22, 24, 32, 48):
            with self.subTest(size=size):
                paint = lambda **more: self.drawn(size, (229, 155, 147), (26, 27, 38), **more)
                self.assertIsNone(paint(disc=False).badge())
                self.assertIsNone(paint(disc=False, compact=False).badge())
                empty = paint(sign="")
                self.assertEqual(empty.bars(empty.badge()), 0)
                self.assertIsNone(self.drawn(size, (214, 214, 210), (26, 27, 38)).badge())
        paused = self.drawn(24, (229, 155, 147), (26, 27, 38), sign="||")
        self.assertEqual(paused.bars(paused.badge()), 2)


class WordsOfABanner(unittest.TestCase):
    AREA, SAYS = {"width": 1, "height": 1}, ("Uploaded.", "copied to clipboard.")

    def words(self, *texts):
        """What is noted when the screen shows TEXTS one after the other; the title is read from the first."""
        noted, texts, self.kept = [], list(texts), []

        def area(ctx, where, wanted=()):
            ctx._area_read = texts[0] if texts else ""
            return texts.pop(0) if texts else ""

        def wait(look, what, timeout=0):
            for _ in range(4):
                if look():
                    return
            raise RecipeFailed("timeout: " + what)
        ctx = SimpleNamespace(profile={"notifications": {"ocr_area": self.AREA}}, wait=wait, note=noted.append)
        with patch.object(tray, "_ocr_area", area), patch.object(tray.in_turn, "picture", lambda ctx, label, image: self.kept.append(image)):
            self.assertTrue(tray._ocr_notice(ctx, {"summary": "Upload complete"}, self.AREA))
            try:
                tray._words_drawn(ctx, *self.SAYS)
            except RecipeFailed:
                return noted
        return None

    def test_a_card_that_is_gone_after_one_picture_was_read(self):
        self.assertIsNone(self.words("Upload complete Uploaded. Link copied to clipboard."))
        self.assertEqual(self.kept, ["Upload complete Uploaded. Link copied to clipboard."])

    def test_words_the_card_never_showed_are_missing(self):
        noted, = self.words("Upload complete Uploaded.", "Upload complete Uploaded.")
        self.assertIn("not read on the screen: copied to clipboard.;", noted)
        self.assertIn("Upload complete Uploaded.", noted)


class MenuThatStandsStill(unittest.TestCase):
    def test_the_clock_of_a_recording_moves_and_the_menu_does_not(self):
        # Omarchy: the clock on the recording's controls ran, so the menu beside the icon was never read.
        menu, first = (1676, 30, 1906, 450), Image.new("RGB", (1920, 1080))
        clock, row, faded = first.copy(), first.copy(), first.copy()
        clock.paste(BLUE, (700, 728, 760, 742))
        row.paste(BLUE, (1690, 200, 1890, 215))
        faded.paste(BLUE, (1440, 200, 1650, 400))
        self.assertTrue(monitors._still(first, clock, menu))
        self.assertFalse(monitors._still(first, clock, None))
        self.assertFalse(monitors._still(first, row, menu))
        self.assertFalse(monitors._still(first, faded, menu))      # a submenu comes up beside it
        self.assertTrue(monitors._still(first, first.copy(), None))

    def test_the_cursor_of_an_open_field_may_blink(self):
        first = Image.new("RGB", (1920, 1080))
        cursor, letter = first.copy(), first.copy()
        cursor.paste(BLUE, (300, 280, 301, 298))
        letter.paste(BLUE, (300, 280, 308, 298))
        self.assertTrue(monitors._still(first, cursor, None, cursor=True))
        self.assertFalse(monitors._still(first, cursor, None))
        self.assertFalse(monitors._still(first, letter, None, cursor=True))


class PanelBehindAFullScreenWindow(unittest.TestCase):
    PANEL = "cinnamon panel at [241, 1039, 1501, 40]"

    def hidden(self, cover, state, box=(0, 0, 1920, 1080)):
        window = dict(zip(("x", "y", "width", "height"), box), viewable=True)
        with patch.object(probe, "run", lambda *args: "_NET_CLIENT_LIST_STACKING(WINDOW): window id # 0x4a00003"), \
                patch.object(probe, "xprop", lambda wid, name: state), patch.object(probe, "xwininfo", lambda wid: window):
            return probe.hidden_panel(cover)

    def test_only_the_panel_and_only_under_a_full_screen_window(self):
        full = "_NET_WM_STATE_FULLSCREEN, _NET_WM_STATE_FOCUSED"
        self.assertTrue(self.hidden("cinnamon panel at [241, 1040, 1501, 40]", full))
        self.assertTrue(self.hidden(self.PANEL, full))
        self.assertFalse(self.hidden(self.PANEL, "_NET_WM_STATE_FOCUSED"))
        self.assertFalse(self.hidden(self.PANEL, full, (0, 0, 1280, 720)))
        self.assertFalse(self.hidden(self.PANEL, full + ", _NET_WM_STATE_HIDDEN"))
        self.assertFalse(self.hidden("cinnamon notification 'Upload failed' at [1420, 10, 480, 40]", full))
        self.assertFalse(self.hidden("cinnamon panel at [700, 500, 300, 40]", full))


    def test_the_recording_controls_can_be_clicked_over_a_hidden_panel(self):
        asked = dict(geometry={"window_id": 7, "pid": 1}, point=(1738, 1044), shell_cover="cinnamon*")
        for hidden in (True, False):
            with patch.object(probe, "owned", return_value=True), patch.object(probe, "shell_cover", return_value=self.PANEL), \
                    patch.object(probe, "hidden_panel", return_value=hidden), patch.object(probe, "x11_hit", return_value={"path": ["7"], "name": ""}):
                self.assertEqual(probe.x11_unmanaged_foreground(asked)["ok"], hidden)


class SubmenuThatStaysAway(unittest.TestCase):
    def test_the_menu_is_opened_once_more(self):
        for there, opened in ((True, 1), (False, 2)):
            ctx = Mock()
            with patch.object(tray_rows, "_open") as opens, patch.object(tray_rows.time, "sleep"), patch.object(tray, "_dismiss_menu"), \
                    patch.object(tray, "_node", side_effect=None if there else RecipeFailed("not there")):
                tray_rows._open_submenu(ctx, "edit-sources", "Scroll capture & edit")
            self.assertEqual(opens.call_count, opened)


class SubmenuThatOpensUnderThePointer(unittest.TestCase):
    """Mint, 2026-12-23: resting on the row had opened the submenu, and the click after it, more than a second later, closed it again."""

    def press(self, submenu, opens=True):
        plain, clicks, noted = Image.new("RGB", (1920, 1080), "white"), [], []
        lit = plain.copy()
        lit.paste((225, 225, 225), (1681, 757, 1883, 783))      # the row under the pointer
        lit.paste((0, 0, 0), (1874, 1053, 1890, 1066))          # the clock went on
        if submenu:
            lit.paste((250, 250, 250), (1480, 757, 1680, 840))
            lit.paste((0, 0, 0), (1500, 765, 1600, 830))
        ctx = SimpleNamespace(note=noted.append, target=SimpleNamespace(capture_image=lambda head: lit, pointer=lambda *a, **k: None),
                              click_drawn=lambda x, y, *a: clicks.append((x, y)), environment={"desktop": "mint-cinnamon-x11"})
        menu = monitors.Menu.__new__(monitors.Menu)
        menu.ctx, menu.head, menu.row, menu.before = ctx, 0, None, None
        menu.find = lambda label: (plain, {"text": label, "rect": [1709, 763, 63, 14]})
        with patch.object(monitors.time, "sleep"):
            menu.press("Edit image", opens=opens)
        return clicks, menu.before is plain, len(noted)

    def test_an_open_submenu_is_not_clicked_shut(self):
        self.assertEqual(self.press(True), ([], True, 1))

    def test_a_submenu_that_stays_away_is_clicked_open(self):
        self.assertEqual(self.press(False), ([(1740, 770)], True, 0))

    def test_every_other_row_is_clicked(self):
        self.assertEqual(self.press(True, opens=False), ([(1740, 770)], True, 0))


class ASubmenuUnderThePointer(unittest.TestCase):
    """Debian, 2026-12-23: "Repeat last region" came up right under the pointer that rested on "Other captures", and the click took nothing."""

    def test_its_first_row_is_clicked_by_a_pointer_that_has_moved_enough_for_qt(self):
        """QMenuPrivate::hasMouseMoved of Qt 6.8.2: more than 6 motions, or further than 10 px from where the pointer was when the menu opened."""
        for opened in (1068, 1074, 1080, 1086):      # the pointer was still on its way along the row
            at, motions, taken = [opened, 432], [0], []

            def pointer(x, y, *a, **k):
                motions[0] += [x, y] != at
                at[:] = x, y

            def click(x, y, *a):
                pointer(x, y)
                taken.append(motions[0] > 6 or abs(x - opened) + abs(y - 432) > 10)
            plain = Image.new("RGB", (1280, 800), "white")
            ctx = SimpleNamespace(target=SimpleNamespace(capture_image=lambda head: plain, pointer=pointer), click_drawn=click,
                                  environment={"desktop": "debian-kde-wayland"}, profile={"notification_server": "plasmashell"})
            menu = monitors.Menu.__new__(monitors.Menu)
            menu.ctx, menu.head, menu.row, menu.column, menu.before = ctx, 0, 432, 1068, plain
            menu.find = lambda label: (plain, {"text": label, "rect": [1026, 430, 110, 13]})
            with patch.object(monitors.time, "sleep"):
                menu.press("Repeat last region")
            self.assertEqual(taken, [True], opened)


class TheTrayOnMonitor2(unittest.TestCase):
    def test_the_icon_is_looked_for_in_the_panel_of_that_monitor(self):
        pictures = [Image.new("RGB", size, (33, 44, 51)) for size in ((1280, 800), (1024, 768))]
        shape = Image.new("L", (16, 20))
        for y in range(20):
            shape.paste(255, (8 - (y % 7) - 1, y, 8 + (y % 7) + 1, y + 1))
        pictures[1].paste((220, 220, 220), (762, 728), shape)
        glyph = Image.new("RGBA", shape.size, (220, 220, 220, 0))
        glyph.putalpha(shape)
        glyph = glyph.crop(shape.getbbox())
        ctx = SimpleNamespace(profile={"tray": {"pixels": {"edge": "bottom", "thickness": 60}}}, note=lambda words: None,
                              target=SimpleNamespace(capture_image=lambda head: pictures[head]), wait=lambda look, *a, **k: look())
        found, panel, picture = tray._pixel_icon(ctx, [glyph], 1)
        self.assertEqual((found["rect"], panel, picture is pictures[1]), ([762 + shape.getbbox()[0], 728, glyph.width, 20], (0, 708, 1024, 768), True))


class HowLongABannerWasThere(unittest.TestCase):
    def test_it_says_who_closed_it(self):
        notice = {"id": 4, "at": 100.0, "timeout": 10000, "closed": None}
        ctx = SimpleNamespace(notifications=lambda: [{**notice, "closed": {"at": 110.2, "reason": 1}}])
        self.assertEqual(tray._how_long(ctx, notice), "put.gd asked for 10000 ms; closed after 10.2 s: its time was up")
        for by, words in (({}, "a program closed it, not put.gd"), ({"by": "put.gd"}, "put.gd closed it")):     # the lab closes banners too
            ctx.notifications = lambda: [{**notice, "closed": {"at": 101.0, "reason": 3, **by}}]
            self.assertEqual(tray._how_long(ctx, notice), "put.gd asked for 10000 ms; closed after 1.0 s: " + words)
        ctx.notifications = lambda: [notice]
        self.assertEqual(tray._how_long(ctx, notice), "put.gd asked for 10000 ms; not closed so far")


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
        asked, clicked, moved = [], [], []
        banner = {"rect": [716, 50, 130, 20], "ancestors": [{"role": "window", "rect": [0, 0, 1920, 1080]}, {"role": "notification", "rect": [704, 4, 512, 146]},
                                                            {"role": "panel", "rect": [716, 50, 480, 90]}]}
        rows = {"title": [banner], "x": [{"rect": [1180, 16, 24, 24]}, {"rect": [1150, 16, 24, 24]}]}

        def accessible(query):
            asked.append(query)
            return rows["x" if "role" in query else "title"]
        ctx = SimpleNamespace(profile={"notifications": {"accessible": {"application": "gnome-shell*"}}}, accessible=accessible,
                              target=SimpleNamespace(capture_image=lambda head: Image.new("RGB", (1920, 1080))),
                              click_drawn=lambda x, y, head, still, button="left": (clicked if button else moved).append((x, y, still(Image.new("RGB", (1920, 1080))))))
        tray._close_warning(ctx, {"*Recording stopped*"})
        self.assertEqual(moved, [(1192, 28, True)], "Cinnamon ignores a click that arrives together with the pointer")
        self.assertEqual(clicked, [(1192, 28, True)])
        self.assertEqual(asked[-1]["within"], [704, 4, 512, 48])
        rows["title"] = []
        tray._close_warning(ctx, {"*Recording stopped*"})
        self.assertEqual(len(clicked), 1)
        rows["title"] = [banner]
        for shell, closed in (("cinnamon*", 2), ("plasmashell*", 2)):
            ctx.profile["notifications"]["accessible"]["application"] = shell
            tray._close_warning(ctx, {"*Finished with errors*"})
            self.assertEqual(len(clicked), closed, shell)

    def test_the_x_is_pressed_where_it_is_once_the_pointer_lies_on_it(self):
        done, places = [], [[{"rect": [1180, 16, 24, 24]}], [{"rect": [1180, 20, 24, 24]}], [{"rect": [1180, 16, 24, 24]}], []]
        ctx = SimpleNamespace(profile={"notifications": {"accessible": {"application": "cinnamon*"}}}, accessible=lambda query: places.pop(0),
                              target=SimpleNamespace(capture_image=lambda head: Image.new("RGB", (1920, 1080))),
                              click_drawn=lambda x, y, head, still, button="left": done.append((x, y, button)))
        with patch.object(tray.time, "sleep", lambda seconds: done.append(seconds)):
            self.assertTrue(tray._press_x(ctx, [704, 4, 512, 146]))
            self.assertEqual(done, [(1192, 28, None), .25, (1192, 32, "left")])
            self.assertTrue(tray._press_x(ctx, [704, 4, 512, 146]))       # it went away by itself
        self.assertEqual(done[3:], [(1192, 28, None), .25])

    def test_a_check_forgets_what_the_one_before_it_noted(self):
        kept = {"_left_out": True, "_slip": 120, "_tray_other_colours": True, "_tray_by_pixels": True, "_tray_drawn": object(), "_tray_rows_drawn": True, "_tray_pattern": object(), "_file_limit": 1}
        ctx = DriverContext.__new__(DriverContext)
        ctx.__dict__.update(kept, _press_open=False, _held_codes=(), profile={}, _tier1_policy={}, _map_policy={})
        ctx.begin(SimpleNamespace(name="tray.menu_quit", timeout=60))
        self.assertEqual(kept.keys() & ctx.__dict__.keys(), set())


class PlasmaSaysNothing(unittest.TestCase):
    """Kubuntu's menu was open on the screen, and for half a minute screen readers were told of no row in it."""

    def menu(self, opens, recipe="tray.edit_file"):
        plain, shown = Image.new("RGB", (1920, 1080), (190, 200, 220)), []
        after = plain.copy()
        if opens:
            after.paste((250, 250, 250), (1539, 627, 1707, 1025))
        after.paste((0, 0, 0), (1780, 1030, 1870, 1070))    # the clock went on
        self.looks = []
        ctx = SimpleNamespace(profile={"tray": {"icon": {"application": "plasmashell*"}}}, note=shown.append, recipe=SimpleNamespace(name=recipe),
                              target=SimpleNamespace(capture_image=lambda head: self.looks.append(1) or ctx.now), now=plain)

        def node(ctx, name, role, timeout):
            if ctx._tray_rows_drawn:
                return {"by_pixels": True, "box": ctx._tray_drawn.box()}
            raise RecipeFailed("visible desktop node: " + name)
        with patch.object(tray, "_by_pixels", lambda ctx: False), patch.object(tray, "_node", node), \
                patch.object(tray, "_icon_input", lambda ctx, button: setattr(ctx, "now", after)):
            return tray._menu(ctx)

    def test_the_rows_of_an_open_menu_are_read_off_the_screen(self):
        x0, y0, x1, y1 = self.menu(True)["box"]
        self.assertTrue(x0 <= 1539 and y0 <= 627 and x1 >= 1707 and y1 >= 1020)

    def test_a_menu_that_never_opened_still_fails(self):
        with self.assertRaises(RecipeFailed):
            self.menu(False)

    def test_tier_1s_own_check_stays_as_it_was(self):
        with self.assertRaises(RecipeFailed):
            self.menu(True, "outcomes.tray_menu")
        self.assertEqual(self.looks, [])


class WaybarKeepsTheOldRows(unittest.TestCase):
    """NixOS: put.gd had changed the submenu, and screen readers still had its old rows, eleven pixels too far to the right."""
    ROWS = [{'label': 'Output: mixed', 'children': [
        {'label': 'Default: Local only', 'enabled': False}, {'label': 'Capture window · Capture desktop: Uploads right away · Shared link', 'enabled': False},
        {'label': 'Change output…', 'enabled': True}]}]
    LINES = [{'text': 'Default: Local only', 'rect': [24, 19, 110, 14]}, {'text': 'Capture window - Capture desktop: Uploads right away - Shared link', 'rect': [24, 71, 610, 14]},
             {'text': 'Change output...', 'rect': [24, 97, 100, 14]}]

    def read(self, name, rows=True):
        where = {'role': 'menu item', 'showing': True}
        menu = [{**where, 'name': 'Open put.gd', 'rect': [1506, 280, 276, 26]}]
        submenu = [{**where, 'name': old, 'rect': [830, y, 674, 26]} for old, y in (('All actions: Local only', 254), ('Change output…', 332))]
        ctx = SimpleNamespace(accessible=lambda query: menu + submenu if rows else [], target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080), 'white')),
                              wait=lambda find, words, timeout: find(), call=lambda method: {'diagnostics': {'trayMenu': {'rows': self.ROWS}}})
        with patch.object(tray, '_profile', return_value={'icon': {'application': 'waybar'}, 'menu': {'names_can_be_old': True, 'roles': ['menu item']}}), \
                patch.object(tray, '_ocr', lambda ctx, image, layout=4: self.LINES if image.size == (666, 124) else self.fail(image.size)):
            return tray._row_read(ctx, name, submenu=True)

    def test_each_row_is_read_off_the_submenu(self):
        self.assertEqual({k: v for k, v in self.read('Default: Local only').items() if k in ('rect', 'enabled')}, {'rect': [848, 263, 110, 14], 'enabled': False})
        self.assertIs(self.read('Capture window · Capture desktop: Uploads right away*')['enabled'], False)
        self.assertIs(self.read('Change output…')['enabled'], True)

    def test_a_row_that_is_not_drawn_or_a_closed_menu_is_not_found(self):
        self.assertIsNone(self.read('All actions: Local only'))
        self.assertIsNone(self.read('Default: Local only', rows=False))


class WaybarsRowsAreReadOffTheScreen(unittest.TestCase):
    """NixOS, 2026-12-23: the menu said "Failed uploads (1)" and "Show recording (live)", and the checks missed both."""
    DRAWN = ('Failed uploads (1)', 'Show recording (live)', 'Open put.gd')

    def menu(self):
        """The menu's edge is at 1901. Screen readers know the rows five pixels too far to the right, by their first names."""
        screen = Image.new('L', (1920, 1080), 255)
        screen.paste(0, (1901, 0, 1920, 1080))
        for row in range(3):        # something to tell the rows apart by
            screen.paste(0, (1720, 20 + 25 * row + 8, 1730 + 10 * row, 20 + 25 * row + 16))
        nodes = [{'role': 'menu item', 'showing': True, 'enabled': True, 'name': name, 'rect': [1693, 20 + 25 * row, 213, 25]}
                 for row, name in enumerate(('Failed uploads', 'Show recording', 'Open put.gd'))]

        def read(ctx, image, layout):
            """As Tesseract read it: a strip of the menu's edge is one more letter."""
            inside = image.crop((10, 10, image.width - 10, image.height - 10))
            row = next(row for row in range(3) if inside.getpixel((1725 + 10 * row - 1697, 10)) == 0 and inside.getpixel((1735 + 10 * row - 1697, 10)) != 0)
            edge = inside.getpixel((inside.width - 1, 1)) == 0
            return [{'text': self.DRAWN[row] + (' 1' if edge else '')}]
        ctx = SimpleNamespace(accessible=lambda query: nodes, target=SimpleNamespace(capture_image=lambda head: screen), wait=lambda find, words, timeout: find())
        return ctx, patch.object(tray, '_ocr', read)

    def test_the_edge_of_the_menu_is_not_a_letter_and_an_old_name_is_not_believed(self):
        ctx, reads = self.menu()
        with patch.object(tray, '_profile', return_value={'icon': {'application': 'waybar'}, 'menu': {'names_can_be_old': True, 'roles': ['menu item']}}), reads:
            self.assertEqual(tray._row_read(ctx, 'Failed uploads (1)')['rect'], [1693, 20, 213, 25])
            self.assertIsNone(tray._row_read(ctx, 'Failed uploads (2)'))
            self.assertEqual(tray._row_names(ctx, ('Show recording*', 'Record screen'), recording.RECORDING_ROWS), ['Show recording (live)'])

    def test_a_row_that_had_no_words_at_first_is_read_too(self):
        """NixOS, 2026-12-23: "Uploading 1 file…" stood in the menu, and screen readers knew that row by its first name, which was empty (#3646)."""
        ctx, reads = self.menu()
        nodes = ctx.accessible({})
        nodes[0]['name'] = ''
        nodes += [{**nodes[0], 'role': 'menu', 'rect': [1693, 20, 213, 75]},       # the menu itself
                  {**nodes[0], 'rect': None}, {**nodes[0], 'showing': False}]        # one without a place, one that is hidden
        with patch.object(tray, '_profile', return_value={'icon': {'application': 'waybar'}, 'menu': {'names_can_be_old': True, 'roles': ['menu item', 'menu']}}), reads:
            self.assertEqual(tray._row_read(ctx, 'Failed uploads*')['rect'], [1693, 20, 213, 25])
            self.assertEqual([said for _, said in tray._rows_said(ctx)], list(self.DRAWN))
            self.assertEqual(len(tray._old_rows(ctx, submenu=True)), 0)


class PlasmasBannerIsReadOffTheScreen(unittest.TestCase):
    """Debian, 2026-12-22: the banner was on the screen, and nothing about it in what screen readers get."""
    def test_its_title_in_the_corner_is_enough_and_an_empty_corner_is_not(self):
        read, seen_by, asked = [], [], []

        def waits(ready, words, timeout):
            seen_by.append(timeout)
            if not ready():
                raise AssertionError(words)
        ctx = SimpleNamespace(recipe=SimpleNamespace(name='tray.upload_failed_notice', red=None), profile={'notifications': {'accessible': {'application': 'plasmashell*'}}},
                              accessible=lambda query: asked.append(query) or [], expect=lambda ok, words: self.assertTrue(ok, words), wait=waits,
                              target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080))))
        notice = {'summary': 'Finished with errors', 'body': 'Upload failed'}
        with patch.object(tray, '_ocr_frame', lambda ctx, notice, frame, by_body: read.append(frame) or corner):
            corner = True
            tray._drawn_notice(ctx, notice)
            self.assertEqual((read, seen_by), ([(1440, 540, 480, 540)], [8]))
            self.assertEqual(asked, [])     # the slow question comes second: by then the banner may be gone
            corner = False
            with self.assertRaises(AssertionError):
                tray._drawn_notice(ctx, notice)
            corner, ctx.recipe.name = True, 'outcomes.upload'      # Tier 1's check stays as it was
            with self.assertRaises(AssertionError):
                tray._drawn_notice(ctx, notice)
            self.assertEqual((len(read), seen_by[-1]), (2, 3))

    def test_it_is_read_in_the_same_three_ways_as_before_a_click(self):
        """Debian, 2026-12-23: the whole banner lay on its wallpaper, and the corner was read as one block only: "Jpload complete"."""
        block, scattered, by_place = '--psm 6 2', '--psm 11 2', '--psm 11 -c thresholding_method=1 2'
        body = 'Uploaded. Link copied to clipboard. Click\n\nto open in browser.'
        notice = {'summary': 'Upload complete', 'body': 'Uploaded. Link copied to clipboard.'}

        def drawn(says, server='plasmashell', by_body=False):
            asked = []

            def shell(command):
                asked.append(next(how for how in (block, scattered, by_place) if how in command))
                return {'returncode': 0, 'stdout': says.get(asked[-1], '')}
            ctx = SimpleNamespace(profile={'notification_server': server}, shell=shell, target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (40, 40))))
            return tray._ocr_frame(ctx, notice, (0, 0, 40, 40), by_body), asked
        found = 'put.gd\n\nUpload complete\n\n' + body
        self.assertEqual(drawn({block: 'Jpload complete\nUploaded.', scattered: 'yut.gi\n\naad', by_place: found}), (True, [block, scattered, by_place]))
        self.assertEqual(drawn({block: found}), (True, [block]))
        self.assertEqual(drawn({by_place: found}, by_body=True), (True, [block, scattered, by_place]))
        # Words that lie scattered over the corner are not the banner's title, and other words are not on the screen.
        self.assertEqual(drawn({scattered: 'Upload\n\ncomplete', by_place: 'put.gd\n\nUpload failed\n\n' + body}), (False, [block, scattered, by_place]))
        self.assertEqual(drawn({by_place: found}, server='gnome-shell'), (False, [block]))


class GnomesBannerThatNeverComes(unittest.TestCase):
    """Fedora, 2026-12-23: the banner before it was gone, the album's never came, and the one picture at the end couldn't say what stood there meanwhile."""
    def test_the_place_of_the_banners_is_kept_each_time_it_changes(self):
        colours, kept = ['grey', 'grey', 'black', 'black', 'red'], []

        def waits(ready, words, timeout):
            for left in range(len(colours), 0, -1):     # no endless loop where a look takes no picture
                self.assertFalse(ready())
                self.assertEqual(len(colours), left - 1, 'each look takes one picture')
            raise RecipeFailed(words)
        ctx = SimpleNamespace(recipe=SimpleNamespace(name='tray.upload_complete', red=None), profile={'notifications': {'accessible': {'application': 'gnome-shell*'}}},
                              accessible=lambda query: [], expect=lambda ok, words: self.assertTrue(ok, words), wait=waits, notifications=lambda: [],
                              target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080), colours.pop(0))))
        with patch.object(tray.in_turn, 'found'), patch.object(tray.in_turn, 'picture', lambda ctx, label, image: kept.append((label.split('-')[:2], image.size, image.getpixel((0, 0))))):
            with self.assertRaises(RecipeFailed):
                tray._drawn_notice(ctx, {'summary': 'Album link copied', 'body': 'Album uploaded.'})
        self.assertEqual(kept, [(['top', 'after'], (640, 160), colour) for colour in ((128, 128, 128), (0, 0, 0), (255, 0, 0))])
        # The guest is gone: the failure stays the banner's.
        colours.append('grey')
        notes, ctx.notifications = [], Mock(side_effect=RecipeBlocked('no answer'))
        ctx.note = notes.append
        with patch.object(tray.in_turn, 'picture'), self.assertRaisesRegex(RecipeFailed, 'drawn shell popup'):
            tray._drawn_notice(ctx, {'summary': 'Album link copied', 'body': 'Album uploaded.'})
        self.assertEqual(notes, ['what was sent to the desktop is not known: RecipeBlocked'])


class APointerHidesTheIcon(unittest.TestCase):
    """Omarchy, 2026-12-22: the check before had left the pointer on the icon."""
    def test_it_is_moved_away_once(self):
        moved, tries = [], []

        def locate(image, panel, glyphs):
            tries.append(True)
            if not moved:
                raise tray_pixels.NoMatch('no icon')
            return {'rect': [1, 2, 3, 4]}

        def waits(ready, words, timeout, interval):
            return next(found for found in (ready() for _ in range(9)) if found)
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080))), wait=waits, note=lambda words: None,
                              click_drawn=lambda x, y, head, still, button: moved.append((x, y, button)))
        with patch.object(tray, '_panel', return_value=(0, 0, 1920, 26)), patch.object(tray_pixels, 'locate', locate):
            tray._pixel_icon(ctx, [])
        self.assertEqual((moved, len(tries)), ([(960, 540, None)], 4))


class ARowThatTheTreeLeavesOutForAMoment(unittest.TestCase):
    def test_it_is_asked_once_more_and_nothing_else_is(self):
        def tried(*answers, recipe='tray.edit_file'):
            answers, notes = list(answers), []

            def does():
                if words := answers.pop(0):
                    raise RecipeBlocked(words)
            with patch.object(tray.time, 'sleep'):
                tray._still_there(SimpleNamespace(recipe=SimpleNamespace(name=recipe), note=notes.append), 'Quit', does)
            return len(notes)
        missing = 'desktop input control is missing or ambiguous'
        self.assertEqual((tried(None), tried(missing, None)), (0, 1))
        for case, recipe in (((missing, missing), 'tray.edit_file'), (('the desktop shell crashed', None), 'tray.edit_file'), ((missing, None), 'outcomes.tray')):
            with self.assertRaises(RecipeBlocked):
                tried(*case, recipe=recipe)


class ThePictureOfAWindow(unittest.TestCase):
    def test_it_may_begin_at_the_windows_edge_and_not_further_away_and_is_kept(self):
        screen = Image.new('RGB', (400, 300), 'magenta')
        for x in range(100, 300, 8):
            screen.paste((x % 250, 0, 90), (x, 60, x + 4, 200))
        notes, kept = [], []

        def expect(ok, words):
            if not ok:
                raise RecipeFailed(words)
        ctx = SimpleNamespace(geometry=lambda role: {'x': 100, 'y': 60, 'width': 200, 'height': 140}, expect=expect, note=notes.append, profile={})
        with patch.object(tray.seen, 'screen', return_value=screen), patch.object(tray.in_turn, 'picture', lambda ctx, label, image: kept.append(label)):
            tray._shows_window(ctx, screen.crop((100, 60, 300, 200)), 'window')
            self.assertEqual(len(notes), 1)
            tray._shows_window(ctx, screen.crop((99, 60, 299, 200)), 'window')
            self.assertIn('begins -1, 0 pixels', notes[1])
            for wrong in (screen.crop((95, 60, 295, 200)), Image.new('RGB', (200, 140), 'magenta')):
                with self.assertRaisesRegex(RecipeFailed, 'shows the window'):
                    tray._shows_window(ctx, wrong, 'window')
        self.assertEqual(len(kept), 4)


    def test_plasmas_title_bar_belongs_to_the_picture(self):
        screen = Image.new('RGB', (400, 300), 'magenta')
        for x in range(0, 200, 8):
            screen.paste((x, 0, 90), (100 + x, 60, 104 + x, 228))

        def expect(ok, words):
            if not ok:
                raise RecipeFailed(words)
        ctx = SimpleNamespace(geometry=lambda role: {'x': 100, 'y': 88, 'width': 200, 'height': 140, 'window_id': 'b'}, expect=expect, note=lambda words: None,
                              profile={'compositor': {'kind': 'kwin-script'}},
                              _probe=lambda name, query: {'windows': [{'id': 'a', 'frame': [0, 0, 400, 300]}, {'id': 'b', 'frame': [100, 60, 200, 168]}]})
        with patch.object(tray.seen, 'screen', return_value=screen), patch.object(tray.in_turn, 'picture'):
            tray._shows_window(ctx, screen.crop((100, 60, 300, 228)), 'window')
            with self.assertRaisesRegex(RecipeFailed, 'size; it is 200 by 140, and the window 200 by 168'):
                tray._shows_window(ctx, screen.crop((100, 88, 300, 228)), 'window')

    def test_on_omarchy_put_gds_own_banner_is_taken_off_the_window_first(self):
        window, screen = Image.new('RGB', (400, 300), 'magenta'), Image.new('RGB', (400, 300), 'magenta')
        screen.paste('navy', (300, 0, 400, 40))

        def expect(ok, words):
            if not ok:
                raise RecipeFailed(words)
        for server, right in (('quickshell', True), ('mako', True), ('gnome-shell', False)):
            seen = [screen]
            ctx = SimpleNamespace(geometry=lambda role: {'x': 0, 'y': 0, 'width': 400, 'height': 300}, expect=expect, note=lambda words: None,
                                  profile={'notification_server': server}, _try_clear_screen=lambda: seen.append(window))
            with patch.object(tray.seen, 'screen', lambda ctx: seen[-1]), patch.object(tray.in_turn, 'picture'), patch.object(tray.time, 'sleep'):
                if right:
                    tray._shows_window(ctx, window, 'window')
                else:
                    with self.assertRaises(RecipeFailed):
                        tray._shows_window(ctx, window, 'window')


class ABannerOverMuchWallpaper(unittest.TestCase):
    """NixOS, 2026-12-22: the lines of the wallpaper below the banner made the reader miss the whole banner."""
    def read(self, server='mako', name='tray.upload_complete', first=''):
        answers, sizes = [first, 'Upload  complete'], []

        def shell(command):
            import base64
            import io
            sizes.append(Image.open(io.BytesIO(base64.b64decode(command.split(' ')[2]))).size)
            return {'returncode': 0, 'stdout': answers.pop(0)}
        ctx = SimpleNamespace(profile={'notification_server': server}, recipe=SimpleNamespace(name=name), shell=shell,
                              target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080))))
        return tray._ocr_notice(ctx, {'summary': 'Upload complete'}, {'width': 312, 'height': .5}), sizes

    def test_the_strip_below_the_bar_is_read_when_the_whole_area_gave_nothing(self):
        self.assertEqual(self.read(), (True, [(624, 1080), (624, 338)]))
        self.assertEqual(self.read(first='Upload complete'), (True, [(624, 1080)]))

    def test_tier_1_and_other_desktops_read_as_before(self):
        self.assertEqual(self.read(name='outcomes.upload'), (False, [(624, 1080)]))
        self.assertEqual(self.read(server='quickshell'), (False, [(624, 1080)]))


class TheAlbumsNotice(unittest.TestCase):
    """Fedora and Ubuntu, 2026-12-22: the check waited for "Upload complete", and put.gd calls this one "Album link copied"."""
    def test_the_check_and_putgd_agree_on_its_title_and_words(self):
        import inspect
        import tomllib
        said = tomllib.loads((ROOT / 'src/strings/en/tray.toml').read_text())['tray']
        code = inspect.getsource(tray.upload_complete)
        self.assertIn("banner(%r, 'album', title=%r" % (said['completion']['album_uploaded']['text'], said['completion']['album_link_copied']['text']), code)
        self.assertTrue(said['copy']['album']['text'].endswith('copied to clipboard.'))


class TheBannerThatIsClicked(unittest.TestCase):
    def test_the_checks_own_browser_takes_links_before_the_first_banner_comes(self):
        """The real Debian, 2026-12-23: no browser was chosen there, and the link opened in another program that takes http."""
        for compositor, wanted in ((None, ['browser', 'banner', 'as it was']), ({'kind': 'hyprctl'}, ['banner'])):       # there its window is looked for and closed
            did = []

            def fixture(name):
                if name == 'upload':
                    did.append('banner')
                    raise RecipeFailed('far enough')
                return SimpleNamespace(endpoint='', profile_id='', path='')

            @contextlib.contextmanager
            def default_browser(_ctx, name, on_click=False):
                self.assertEqual((name, on_click), ('firefox', True))
                did.append('browser')
                try:
                    yield
                finally:
                    did.append('as it was')
            ctx = SimpleNamespace(red=False, profile={'compositor': compositor}, fixture=fixture, target=SimpleNamespace(root='/r'), expect=lambda ok, words: self.assertTrue(ok, words))
            with self.subTest(compositor=compositor), patch.multiple(tray, _ready=Mock(), _banners_on=Mock(), _browser_closed_after=Mock()), \
                    patch('tools.lab.surface_driver.recipes.albums.tested'), patch.object(tray, 'default_browser', default_browser, create=True), \
                    self.assertRaisesRegex(RecipeFailed, 'far enough'):
                tray.upload_complete(ctx)
            self.assertEqual(did, wanted)

    def test_it_is_a_new_one_where_a_banner_is_soon_gone(self):
        """NixOS, 2026-12-23: read at 09:34:59, and gone when the click came. Mint, the same day: its words were read, and then it lay in the panel."""
        self.assertEqual([tray._soon_gone(SimpleNamespace(profile={'notification_server': server})) for server in ('mako', 'quickshell', 'cinnamon', 'plasmashell')],
                         [True, True, True, False])


class AurorasBannerIsReadAfterwards(unittest.TestCase):
    """Aurora's guest, 2026-12-23, #3161: its ten seconds were over before the first reading was done."""

    def look(self, shown):
        """SHOWN: which of the pictures have the banner. Returns the place, what was done in which order, and what was kept."""
        clock, order, kept = [100.0], [], []

        def capture(_head):
            order.append('picture')
            image = Image.new('RGB', (1920, 1080))
            if order.count('picture') in shown:
                image.putpixel((1919, 1079), (255, 255, 255))
            return image

        def ocr(_ctx, corner, layout=4, gap=None, uneven=False):
            order.append('read')
            there = corner.getpixel((corner.width - 1, corner.height - 1)) != (0, 0, 0)
            return [{'text': 'Upload complete', 'rect': [136, 384, 124, 15], 'words': [('Upload', [136, 384, 50, 15]), ('complete', [190, 384, 70, 15])]}] if there and uneven else []
        time = SimpleNamespace(monotonic=lambda: clock[0], time=lambda: clock[0], sleep=lambda s: clock.__setitem__(0, clock[0] + s))
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=capture))
        with patch.object(tray, '_ocr', ocr), patch.object(tray, 'time', time), patch.object(tray.in_turn, 'found', lambda _ctx, **what: kept.append(what)), \
                patch.object(tray, '_shell', lambda _ctx, _script: '%.9f\n' % (clock[0] + 500)), \
                patch.object(tray.in_turn, 'picture', lambda _ctx, label, image: kept.append(label)):
            try:
                return tray._seen_as_it_came(ctx, {'summary': 'Upload  complete', 'at': 599.0}), order, kept
            except RecipeFailed as error:
                return str(error), order, kept

    def test_all_pictures_are_taken_before_the_first_is_read(self):
        place, order, kept = self.look({1, 2, 3})
        self.assertEqual((place, kept), ([1556, 924, 124, 15], ['banner']))
        self.assertEqual(order[:7], ['picture'] * 6 + ['read'])
        self.assertNotIn('picture', order[6:])

    def test_a_banner_on_none_of_them_fails_and_all_are_kept(self):
        said, _, kept = self.look(())
        self.assertIn('drawn shell popup: Upload complete', said)
        self.assertEqual((len(kept), kept[-1]['first_picture_after_the_banner_was_sent_s']), (7, 1.0))

    def test_the_click_waits_until_the_banner_has_slid_in(self):
        """By the guest's clock, which here is 500 s ahead of this machine's."""
        for age, waits in ((.4, 1.6), (2, 0), (9, 0), (-3, 2)):
            slept = []
            with patch.object(tray, '_shell', lambda _ctx, _script: '600.0\n'), patch.object(tray.time, 'sleep', slept.append):
                tray._slid_in(None, {'at': 600 - age})
            self.assertEqual([round(s, 3) for s in slept], [waits], age)

    def test_only_aurora_does_it(self):
        self.assertEqual([tray._aurora(SimpleNamespace(desktop=d)) for d in ('aurora-kde-wayland', 'kubuntu-kde-wayland', 'debian-kde-wayland')], [True, False, False])


class TheWordsOfPlasmasBanner(unittest.TestCase):
    """Kubuntu, 2026-12-23: the banner with "Show" lay over the review window, and "Show" was not among the rows that were read."""
    ROWS = [('QF', [170, 108, 40, 15]), ('Recording', [137, 378, 73, 14]), ('local - Local only v Your-récording is waiting for review.', [15, 390, 338, 21])]
    WORDS = [('put.gd', [157, 350, 38, 12]), ('Recording', [137, 378, 73, 14]), ('Your recording is waiting for review.', [136, 398, 217, 13]), ('Show', [421, 426, 32, 10])]

    # Debian's banner on its wallpaper: nothing as rows, scraps as scattered words, all of it with light and dark told place by place.
    SCRAPS = [('yut.gi', [163, 358, 26, 7]), ('lipt', [298, 404, 16, 10])]
    PLACE_BY_PLACE = [('Upload complete', [136, 384, 124, 15]), ('Uploaded. Link copied to clipboard. Click', [137, 404, 246, 14]), ('to open in browser.', [136, 422, 116, 14])]

    def click(self, words, server='plasmashell', button='left', rows=ROWS, scattered=WORDS, by_place=()):
        read = {(4, False): rows, (11, False): scattered, (11, True): by_place}
        clicked, layouts = [], []

        def ocr(_ctx, _image, layout=4, gap=None, uneven=False):
            layouts.append(layout)
            return [{'text': text, 'rect': rect, 'words': [(word, rect) for word in text.split()]} for text, rect in read[layout, uneven]]

        def click_drawn(x, y, _head, still_drawn, button='left'):
            self.assertTrue(still_drawn(image))
            clicked.append((x, y, button))

        def wait(ready, what, timeout):
            return ready() or self.fail(what)
        image = Image.new('RGB', (1920, 1080))
        ctx = SimpleNamespace(profile={'notification_server': server, 'notifications': {}}, wait=wait, click_drawn=click_drawn, target=SimpleNamespace(capture_image=lambda _head: image))
        with patch.object(tray, '_ocr', ocr):
            tray._click_title(ctx, words, button=button)
        return clicked, layouts

    def test_it_is_read_among_scattered_words(self):
        self.assertEqual(self.click('Show')[0], [(1857, 971, 'left')])      # the middle of the button in that picture

    def test_on_debians_wallpaper_light_and_dark_are_told_place_by_place(self):
        self.assertEqual(self.click('Upload complete', button=None, rows=(), scattered=self.SCRAPS, by_place=self.PLACE_BY_PLACE)[0], [(1618, 931.5, None)])
        asked = []
        with patch.object(tray.shlex, 'quote', lambda text: text):
            tray._ocr(SimpleNamespace(shell=lambda command: asked.append(command) or {'returncode': 0, 'stdout': ''}), Image.new('RGB', (9, 9)), 11, uneven=True)
        self.assertTrue(asked[0].endswith('tesseract stdin - --psm 11 -c thresholding_method=1 tsv 2>/dev/null'))

    def test_only_the_banner_is_read_where_kwin_says_that_it_is(self):
        """Aurora, 2026-12-23: black lines of the wallpaper beside the banner were read with its title, and each look took most of its time (#3695)."""
        image, read, clicked, notes = Image.new('RGB', (1920, 1080)), [], [], []
        window = lambda *frame, **more: {'frame': list(frame), 'notification': True, **more}
        ours, other = window(1552, 883, 332, 99), window(1552, 736, 332, 129)
        title = {'text': 'Upload complete', 'rect': [5, 38, 123, 16], 'words': [('Upload', [5, 38, 53, 16]), ('complete', [62, 38, 66, 16])]}

        def click(windows, lines):
            def ocr(_ctx, part, **_how):
                read.append(part.size)
                return lines.get(part.size, [])

            def probe(name, query):
                self.assertEqual((name, query), ('compositor_windows', {'compositor': {'kind': 'kwin-script'}}))
                if isinstance(windows, Exception):
                    raise windows
                return {'windows': windows}

            def wait(ready, what, timeout):
                found = ready()
                if not found:
                    raise RecipeFailed('timeout: ' + what)
                return found

            def click_drawn(x, y, _head, still_drawn, button='left'):
                self.assertTrue(still_drawn(image))
                clicked.append((x, y))
            del read[:], clicked[:], notes[:]
            ctx = SimpleNamespace(profile={'notification_server': 'plasmashell', 'notifications': {}, 'compositor': {'kind': 'kwin-script'}}, _probe=probe, wait=wait,
                                  click_drawn=click_drawn, note=notes.append, target=SimpleNamespace(capture_image=lambda _head: image))
            with patch.object(tray, '_ocr', ocr), patch.object(tray.in_turn, 'picture', lambda *_: None):
                tray._click_title(ctx, 'Upload complete')
            return clicked
        plain = {'frame': [0, 0, 1920, 1080], 'notification': False}
        self.assertEqual(click([plain, ours, other], {(332, 99): [title]}), [(1618.5, 929)])
        self.assertEqual(set(read), {(332, 99), (332, 129)})        # the topmost first, and never the corner of the screen
        # A banner without the words is no reason to look for them on the wallpaper.
        with self.assertRaisesRegex(RecipeFailed, 'the banner is on the screen'):
            click([other], {(500, 540): [title]})
        # Without a frame the corner is read as before: KWin names no banner, or doesn't answer.
        for windows in [plain, window(1552, 883, 0, 0), window(1552, 1070, 332, 99), window(1552, 883, 332, 99, hidden=True)], RecipeBlocked('no answer'):
            self.assertEqual(click(windows, {(500, 540): [title]}), [(1486.5, 586)])
        self.assertIn('no answer', notes[0])
        with self.assertRaises(Stopped):
            click(Stopped('over'), {})

    def test_on_nixos_wallpaper_too(self):
        # Of two greys, 2026-12-23: read as rows it gave no word at all, and the check said that the banner wasn't on the screen.
        found = dict(rows=(), scattered=self.SCRAPS, by_place=self.PLACE_BY_PLACE)
        # The place is counted from the edge of the strip that was read, 342 wide. Mako closes it after ten seconds: the look before the click doesn't begin with the reading that gave nothing.
        self.assertEqual(self.click('Upload complete', server='mako', **found), ([(1776, 421.5, 'left')], [4, 11, 11]))
        with self.assertRaises(AssertionError):
            self.click('Upload complete', server='quickshell', **found)     # Omarchy's is read as before

    def test_the_picture_in_which_the_words_were_not_found_is_kept(self):
        kept, image = [], Image.new('RGB', (1920, 1080))

        def wait(ready, what, timeout):
            self.assertIsNone(ready())
            raise ends('timeout: ' + what)
        ctx = SimpleNamespace(profile={'notification_server': 'mako', 'notifications': {}}, wait=wait, note=self.fail, target=SimpleNamespace(capture_image=lambda _head: image))
        with patch.object(tray, '_ocr', return_value=[]), patch.object(tray.in_turn, 'picture', lambda _ctx, label, shown: kept.append((label, shown))):
            # A pointer that only rests there says so in a note, and nothing goes on once the check's own time is over.
            for button, ends in ('left', RecipeFailed), (None, RecipeFailed), ('left', Stopped):
                with self.assertRaisesRegex(ends, 'the banner is on the screen'):
                    tray._click_title(ctx, 'Upload complete', button=button)
        self.assertEqual(kept, [('words-not-read', image)])

    def test_nor_is_a_longer_line_of_another_window_clicked_there(self):
        longer = [('Upload complete in the history', [136, 384, 240, 15])]
        with self.assertRaises(AssertionError):
            self.click('Upload complete', server='mako', rows=(), by_place=longer)
        # Read as rows it still counts, as before: Mint's reader joins what lies beside the title to it.
        self.assertEqual(self.click('Upload complete', server='mako', rows=longer)[1], [4, 4])

    def test_the_pointer_that_keeps_the_banner_there_hides_none_of_its_title(self):
        """Aurora, 2026-12-23: it lay on the title, which was then read as "Upload camplete", and no click was made. On the real Debian
        the pointer is a bar as high as a line where text can be marked: just below the title, it covered letters of it and of the line below."""
        x, y, w, h = title = [138, 382, 123, 16]
        moved, notes = [], []

        def ocr(_ctx, _image, **_how):
            # The arrow is 14 wide and 21 high in that picture, to the right of its tip and below it. The bar goes 12 up and down.
            hidden = moved and x - 14 < moved[-1][0] - 1420 < x + w and y - 21 < moved[-1][1] - 540 < y + h + 12
            return [{'text': 'Upload camplete' if hidden else 'Upload complete', 'rect': title}]

        def wait(ready, what, timeout):
            found = ready()
            if not found:
                raise RecipeFailed('timeout: ' + what)
            return found

        def click_drawn(x, y, _head, still_drawn, button='left'):
            self.assertTrue(still_drawn(ctx.target.capture_image(0)))
            moved.append((x, y, button))
        ctx = SimpleNamespace(profile={'notification_server': 'plasmashell', 'notifications': {}}, wait=wait, click_drawn=click_drawn, note=notes.append,
                              target=SimpleNamespace(capture_image=lambda _head: Image.new('RGB', (1920, 1080))))
        with patch.object(tray, '_ocr', ocr):
            tray._pointer_on_banner(ctx, {'summary': 'Upload complete'})
            tray._pointer_on_banner(ctx, {'summary': 'Upload complete'})     # once to look at the banner, once before the click
            tray._click_title(ctx, 'Upload complete')
        self.assertEqual(([button for *_, button in moved], notes), ([None, None, 'left'], []))
        self.assertTrue(540 + y - 36 + 4 < moved[0][1] <= 540 + y - 21, moved)     # above the title, still on the banner, which begins 36 higher

    def test_a_banner_that_moved_is_clicked_where_it_is_now(self):
        """Debian, 2026-12-23: the banner below closed, Plasma moved this one down by 116 pixels, and the click went to the bare desktop (#3670)."""
        def click(*tops, button='left', beside=False, still=lambda reads: True):
            reads, sent, notes = list(tops), [], []

            def click_drawn(x, y, _head, still_drawn, button='left'):
                if not still_drawn(ctx.target.capture_image(0)):
                    raise RecipeBlocked('the drawn target moved or was covered before the input')
                sent.append((x, y, button))
            ctx = SimpleNamespace(profile={'notification_server': 'plasmashell', 'notifications': {}}, wait=lambda ready, what, timeout: ready(), click_drawn=click_drawn,
                                  note=notes.append, target=SimpleNamespace(capture_image=lambda _head: Image.new('RGB', (1920, 1080))))
            with patch.object(tray, '_ocr', lambda *_, **__: [{'text': 'Upload complete', 'rect': [138, reads.pop(0), 123, 16]}]):
                try:
                    return tray._click_title(ctx, 'Upload complete', button=button, beside=beside, still=lambda: still(reads)), sent, len(notes), reads
                except RecipeBlocked as error:
                    return str(error), sent, len(notes), reads
        at = lambda top: (1420 + 138 + 61.5, 540 + top + 8, 'left')
        self.assertEqual(click(266, 382, 382), ((1620, 930), [at(382)], 1, []))      # rounded to even, as Python does
        self.assertEqual(click(266, 270), ((1620, 814), [at(266)], 0, []))           # read four pixels lower: the words are still under the pointer
        self.assertEqual(click(266, 382, 266, 382)[0::2], ('the drawn target moved or was covered before the input', 2))
        self.assertEqual(click(266, 382, 266, 382)[1], [])                          # it never lies still: no click at all
        self.assertEqual(click(266, button=None)[2:], (0, []))                      # only resting there reads nothing again
        self.assertEqual(click(266, 266, beside=True)[1:], ([(1619.5, 825, 'left')], 0, []))     # just below words that lie still

        def closed_meanwhile(reads):
            if len(reads) == 1:         # after the second look, which finds the words elsewhere
                raise RecipeBlocked('the banner closed')
            return True
        self.assertEqual(click(266, 382, 382, still=closed_meanwhile), ('the banner closed', [], 0, [382]))      # it closed: no second try, and no word of a move

    def test_on_plasma_no_longer_line_with_the_word_in_it_is_clicked(self):
        """Kubuntu, 2026-12-23: "Show" was found in a line that isn't the button's, and the click went past the banner to the window beneath."""
        longer = ('Click to show it.', [20, 200, 110, 14])
        self.assertEqual(self.click('Show', rows=[longer, ('i Show', [330, 426, 123, 10])])[0], [(1857, 971, 'left')])     # the button's own, among scattered words
        with self.assertRaises(AssertionError):
            self.click('Show', rows=[longer], scattered=[longer])

    def test_a_click_goes_to_the_words_and_not_to_the_middle_of_a_longer_line(self):
        def row(*words):
            return {'text': ' '.join(word for word, _ in words), 'rect': [0, 0, 500, 40], 'words': list(words)}
        lines = [row(('Upload', [138, 382, 50, 16]), ('completed', [192, 382, 80, 16])), row(('=', [2, 380, 9, 9]), ('Upload', [138, 402, 50, 16]), ('Complete×', [192, 402, 69, 14]), ('put.gd', [400, 402, 40, 16]))]
        self.assertEqual(tray._place_of(lines, 'Upload complete', alone=False), [138, 402, 123, 16])
        self.assertIsNone(tray._place_of(lines, 'Upload complete', alone=True))
        self.assertEqual(tray._place_of([row(('=', [2, 380, 9, 9]), ('Show', [421, 426, 32, 10]))], 'Show', alone=True), [421, 426, 32, 10])     # a mark is no word
        aurora = [row(('_', [136, 381, 4, 16]), ('Upload', [140, 382, 50, 16]), ('complete', [194, 382, 66, 16]))]
        self.assertEqual(tray._place_of(aurora, 'Upload complete', alone=True), [140, 382, 120, 16])       # nor is an underscore

    def test_what_the_rows_have_is_read_once(self):
        self.assertEqual(self.click('Recording', button=None), ([(1593.5, 925, None)], [4]))

    def test_a_banner_without_it_and_other_desktops_are_as_before(self):
        with self.assertRaises(AssertionError):
            self.click('Show', scattered=self.WORDS[:-1])
        with self.assertRaises(AssertionError):
            self.click('Show', server='cinnamon')


class BannersOfEarlierChecks(unittest.TestCase):
    """Mint, 2026-12-22: the "Finished with errors" of one check was still on the screen when the next one began."""
    def test_they_are_closed_once_and_only_on_x11_and_never_in_tier_1(self):
        def closed(session, name):
            times = []
            ctx = SimpleNamespace(profile={'session': session}, recipe=SimpleNamespace(name=name), clear_screen=lambda: times.append(1))
            tray._earlier_banners_closed(ctx)
            tray._earlier_banners_closed(ctx)
            ctx.recipe = SimpleNamespace(name=name)
            tray._earlier_banners_closed(ctx)
            return len(times)
        self.assertEqual([closed('x11', 'tray.saved_locally'), closed('wayland', 'tray.saved_locally'), closed('x11', 'outcomes.upload')], [2, 0, 0])


class TheDesktopsOwnChooser(unittest.TestCase):
    """Kubuntu, Mint and Ubuntu, 2026-12-22: it is no window of put.gd's, which lists an empty place holder with the same title."""
    TITLE = 'Edit an image file — put.gd'

    def drawn(self, *nodes):
        def wait(ready, words, timeout):
            return ready() or self.fail(words)
        ctx = SimpleNamespace(call=lambda *_: {'open': True, 'title': self.TITLE}, accessible=lambda query: list(nodes), note=lambda words: None, wait=wait)
        tray._chooser_drawn(ctx)

    def test_the_place_holder_alone_is_not_enough(self):
        holder, rect = {'role': 'filler', 'rect': [0, 0, 900, 600]}, [10, 10, 800, 500]
        self.drawn(holder, {'role': 'dialog', 'rect': rect})
        self.drawn(holder, {'role': 'frame', 'rect': rect}, {'role': 'dialog', 'rect': None})       # KDE's empty second one
        self.drawn(holder, {'role': 'file chooser', 'rect': None})
        for nodes in ((holder,), (), ({'role': 'dialog', 'rect': rect}, {'role': 'frame', 'rect': rect})):
            with self.assertRaises(AssertionError):
                self.drawn(*nodes)


class TheChooserAmongTheDesktopsWindows(unittest.TestCase):
    """GNOME, 2026-12-22: the chooser was open on the screen, and the check said that it wasn't."""
    PUTGD = {'id': 1, 'title': 'put.gd', 'wm_class': 'put.gd', 'minimized': False, 'frame': [240, 116, 1440, 880]}
    OTHER = {'id': 2, 'title': 'Notes', 'wm_class': 'org.gnome.TextEditor', 'minimized': False, 'frame': [0, 0, 800, 600]}
    CHOOSER = {'id': 3, 'title': 'Edit an image file', 'wm_class': 'xdg-desktop-portal-gnome', 'minimized': False, 'frame': [515, 281, 890, 550]}

    def edit(self, *after, kind='gnome-lab-witness'):
        """The check with put.gd saying that its chooser is open, and these windows on the desktop after the click."""
        now, notes = [self.PUTGD, self.OTHER], []

        def wait(ready, words, timeout=None):
            answer = ready()
            if not answer:
                raise RecipeFailed(words)
            return answer
        ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, call=lambda *_: {'open': True, 'title': 'Edit an image file'}, wait=wait, note=notes.append,
                              expect=lambda ok, words: self.assertTrue(ok, words), break_here=lambda: None, accessible=lambda query: [],
                              _probe=lambda name, query: {'windows': list(now)}, _fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda *_, **__: None)))

        def press(ctx, name, role):
            if name == 'trayEditFile':
                now[:] = after
        with patch.object(tray, '_begin', lambda ctx, show_ui: None), patch.object(tray, '_menu', lambda ctx: None), patch.object(tray, '_press', press), \
                patch.object(tray, '_profile', lambda ctx: {}), patch.object(tray, '_menu_frame', lambda *_: None), patch.object(tray, '_frame', lambda *_: None), \
                patch.object(tray.time, 'sleep'):
            tray.edit_file(ctx)
        return notes

    def test_a_new_window_of_another_program_is_the_chooser(self):
        self.assertEqual(self.edit(self.PUTGD, self.OTHER, self.CHOOSER), ['new windows of other programs: Edit an image file'])
        self.assertEqual(self.edit(self.PUTGD, self.OTHER, {**self.CHOOSER, 'layer': None}, kind='hyprctl'), ['new windows of other programs: Edit an image file'])

    def test_without_a_chooser_on_the_screen_the_check_fails(self):
        holder = {**self.PUTGD, 'id': 4, 'title': 'Edit an image file \u2014 put.gd'}
        for windows in ((), (holder,), ({**self.CHOOSER, 'minimized': True},), ({**self.CHOOSER, 'frame': [0, 0, 1, 1]},), ({**self.CHOOSER, 'layer': 'overlay'},)):
            with self.assertRaisesRegex(RecipeFailed, "the desktop's chooser is on the screen"):
                self.edit(self.PUTGD, self.OTHER, *windows)

    def test_a_desktop_that_lists_no_windows_asks_what_screen_readers_are_told(self):
        with self.assertRaisesRegex(RecipeFailed, 'the image chooser is on the screen'):
            self.edit(self.PUTGD, self.OTHER, self.CHOOSER, kind='kwin-script')


class AClickOnABanner(unittest.TestCase):
    REFUSED = "desktop input is obscured by 'compositor shell stage did not pick the expected notification control'"

    def click(self, error, action='default', recipe='tray.upload_complete', kind=DriverFailed, server='cinnamon', becomes=None, beside=()):
        """BECOMES: what is different about the banner once the pointer rests on it. BESIDE: put.gd's other notices."""
        self.rested, self.closed, clicked, notice = [], [], [], {'id': 4, 'at': 104.0, 'summary': 'Upload complete', 'actions': ['save-diagnostics', 'Save diagnostics for this upload']}
        rows = [dict(notice), *beside]

        def refuses(identity, action):
            raise kind(error)

        def wait(ready, words, timeout):
            return ready() or self.fail(words)
        ctx = SimpleNamespace(profile={'notifications': {}, 'notification_server': server}, recipe=SimpleNamespace(name=recipe), notification_action=refuses, note=lambda words: None, wait=wait, blocked=self.blocked,
                              notifications=lambda: [{**row, 'action_events': [{'action': action} for _ in clicked]} for row in rows],
                              expect=lambda ok, words: self.assertTrue(ok, words))

        def click_title(ctx, summary, button='left', beside=False, above=False, still=lambda: True, rest=0):
            self.assertTrue(still())
            if button:
                return clicked.append(summary)
            self.rested.append((summary, 'beside it') if beside else (summary, 'above it') if above else summary)
            rows[0].update(becomes or {})

        def shell(ctx, script):
            if script.startswith('date'):
                return '200.0'
            self.closed.append(int(script.split()[-1]))
            next(n for n in rows if n['id'] == self.closed[-1])['closed'] = {'reason': 3, 'at': 150.0}
        try:
            with patch.object(tray, '_click_title', click_title), patch.object(tray, '_shell', shell), \
                    patch.object(tray, '_pointer_away', lambda ctx: clicked.append('the pointer goes away')):
                tray._action(ctx, notice, action)
        finally:
            self.clicked = clicked
        return clicked

    @staticmethod
    def blocked(words):
        raise RecipeBlocked(words)

    def test_where_the_desktop_names_another_part_the_click_goes_to_the_words(self):
        self.assertEqual(self.click(self.REFUSED), ['Upload complete'])
        self.assertEqual(self.rested, [('Upload complete', 'beside it')])       # Cinnamon counts no click that comes together with the pointer (Mint, 2026-12-23)
        self.assertEqual(self.click(self.REFUSED, 'save-diagnostics'), ['Save diagnostics for this upload'])     # Mint, 2026-12-22: the button too
        for case in ((self.REFUSED, 'not-offered'), (self.REFUSED, 'default', 'outcomes.upload'), ('notification generation changed',)):
            with self.assertRaises(DriverFailed):
                self.click(*case)

    def test_a_banner_that_closed_or_was_replaced_gets_no_click(self):
        for becomes in ({'closed': {'reason': 1, 'at': 109.0}}, {'at': 108.0}, {'id': 5}):
            with self.subTest(becomes=becomes), self.assertRaisesRegex(RecipeBlocked, 'closed or was replaced before the click'):
                self.click(self.REFUSED, becomes=becomes)
            self.assertEqual(self.clicked, [])

    def test_an_older_banner_with_the_same_words_is_closed_first(self):
        older = {'id': 3, 'at': 90.0, 'summary': 'Upload complete', 'actions': []}
        self.assertEqual(self.click(self.REFUSED, beside=[older]), ['Upload complete'])
        self.assertEqual(self.closed, [3])
        self.click(self.REFUSED, beside=[{**older, 'summary': 'Saved locally'}, {**older, 'at': 110.0}])
        self.assertEqual(self.closed, [])       # another one, and a newer one

    def really(self, box, now=None, server='cinnamon', drawn=True, does=None, open_for=99, pauses=False):
        """A click by the real _click_title on words read at BOX of the 500 x 510 pixels at the top right: where the pointer went, with which button.
        The banner is open for the first OPEN_FOR times it is asked for, then it is NOW; DRAWN: it is also on the screen then.
        PAUSES: with the seconds waited in between."""
        notice = {'id': 4, 'at': 104.0, 'sender': ':1.42', 'server': ':1.10', 'timeout': 10000, 'summary': 'Upload complete', 'actions': ['default', 'Open', 'save-diagnostics', 'Upload complete']}
        moved, asked = [], []

        def notifications():
            asked.append(1)
            return [{**notice, 'action_events': [{'action': 'default'}] if any(isinstance(m, tuple) and m[2] for m in moved) else [], **(now if now and len(asked) > open_for else {})}]

        def wait(ready, words, timeout):
            return ready() or self.fail_as_the_driver(words)

        def click_drawn(x, y, head, still, button):
            self.assertTrue(0 <= x < 1920 and 0 <= y < 1080, 'input point outside selected head')
            if not still(ctx.target.capture_image(0)):
                raise RecipeBlocked('the drawn target moved or was covered before the input')
            moved.append((x, y, button))

        def refuses(*_):
            raise DriverFailed(self.REFUSED)

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)
        ctx = SimpleNamespace(profile={'notification_server': server, 'notifications': {}}, recipe=SimpleNamespace(name='tray.upload_complete', red=None), broken=False,
                              notifications=notifications, notification_action=refuses, note=lambda words: None, wait=wait, blocked=self.blocked, expect=expect, click_drawn=click_drawn,
                              target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080))))
        self.moved = moved
        lines = lambda ctx, image, **_: [{'rect': box, 'text': 'Upload complete'}] if drawn or not now or len(asked) <= open_for else []
        with patch.multiple(tray, _ocr=lines, _shell=lambda *_: '200.0', _older_banners_away=lambda *_: None, _on_card=lambda *_: True, _click_unreported=lambda *_: None), \
                patch.object(tray.time, 'sleep', moved.append if pauses else lambda seconds: None):
            (does or (lambda ctx, notice: tray._action(ctx, notice, 'default')))(ctx, notice)
        return moved

    @staticmethod
    def fail_as_the_driver(words):
        raise RecipeFailed('timeout: ' + words)

    def test_the_pointer_rests_on_the_banner_or_button_itself_however_long_its_words_are(self):
        # A title, "Save diagnostics for this upload", and a title that is read together with the banner's x.
        for box in ([108, 3, 106, 14], [260, 100, 225, 16], [48, 3, 424, 14]):
            with self.subTest(box=box):
                rested, _arrived, clicked = self.really(box)
                x, y, w, h = box[0] + 1420, box[1] + 30, *box[2:]
                self.assertTrue(x <= rested[0] <= x + w and y + h < rested[1] <= y + h + 5, rested)     # below the words, inside the button's padding
                self.assertEqual((rested[2], clicked), (None, (x + w / 2, y + h / 2, 'left')))

    def test_the_pointer_lies_on_the_words_for_a_moment_before_the_button_goes_down(self):
        """links.notification_open, 2026-12-23: pressed as the pointer arrived, Mint's Cinnamon heard the release and no press."""
        beside, words = (1581, 50, None), (1581, 40)
        self.assertEqual(self.really([108, 3, 106, 14], pauses=True), [beside, .25, (*words, None), .25, (*words, 'left')])
        card = self.really([108, 3, 106, 14], server='quickshell', does=tray._card_clicked, pauses=True)
        self.assertEqual(card, [(*words, 'left')])      # the other desktops' clicks stay as they are

    def test_a_banner_that_vanished_before_its_words_were_read_again_says_who_closed_it(self):
        gone = {'reason': 1, 'at': 114.0}
        for closed, kind, words in ((gone, RecipeBlocked, 'its time was up'), ({**gone, 'reason': 2}, RecipeBlocked, 'somebody closed it'),
                                    ({**gone, 'reason': 3}, RecipeBlocked, 'a program closed it, not put.gd'), ({**gone, 'reason': 'replaced'}, RecipeBlocked, 'another notice'),
                                    ({**gone, 'reason': 3, 'by': 'put.gd'}, RecipeFailed, 'put.gd closed it'), ({**gone, 'reason': 'replaced', 'by': 'put.gd'}, RecipeFailed, 'put.gd replaced it')):
            for open_for in range(1, 8):        # asked for: before the first look, at each look, after the rest and before each input
                with self.subTest(closed=closed, open_for=open_for), self.assertRaisesRegex(kind, words):
                    self.really([108, 3, 106, 14], {'closed': closed}, drawn=False, open_for=open_for)
                self.assertFalse([m for m in self.moved if m[2]])

    def test_each_way_to_click_the_words_asks_for_the_banner(self):
        for server, does in (('budgie-daemon', lambda ctx, notice: tray._budgie_clicked(ctx, notice, 'default')), ('quickshell', tray._card_clicked),
                             ('mako', lambda ctx, notice: tray._mako_action(ctx, notice, 'default'))):
            for more, kind in (({}, RecipeBlocked), ({'by': 'put.gd'}, RecipeFailed)):
                closed = {'closed': {'reason': 3, 'at': 107.0, **more}}
                for drawn, open_for in itertools.product((False, True), (0, 1, 3) if server == 'budgie-daemon' else (0, 1)):
                    with self.subTest(server=server, kind=kind, drawn=drawn, open_for=open_for), self.assertRaisesRegex(kind, 'closed after 3.0 s'):
                        self.really([108, 3, 106, 14], closed, server, drawn, does, open_for=open_for)
                    self.assertEqual(self.moved, [])

    def test_the_pointer_rests_beside_the_words_and_the_banner_is_asked_for_last(self):
        lines, moved, asked = [{'rect': [108, 3, 106, 14], 'text': 'Upload complete'}], [], []
        ctx = SimpleNamespace(profile={'notification_server': 'cinnamon', 'notifications': {}}, wait=lambda ready, words, timeout: ready(),
                              target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080))),
                              click_drawn=lambda x, y, head, drawn, button: moved.append((x, y, button, drawn(Image.new('RGB', (1920, 1080))))))
        with patch.object(tray, '_ocr', lambda ctx, image: lines):
            tray._click_title(ctx, 'Upload complete', button=None, beside=True, still=lambda: asked.append(1) or True)
            tray._click_title(ctx, 'Upload complete', still=lambda: asked.append(2) or True)
        self.assertEqual(moved, [(1581, 50, None, True), (1581, 40, 'left', True)])       # the words end at 47
        self.assertEqual(asked, [1, 1, 2, 2])

    def test_a_banner_plasma_does_not_name_is_clicked_where_it_is_read(self):
        missing = 'notification is not uniquely drawn in the desktop accessibility tree'       # k72, 2026-12-22: it lay there in full
        self.assertEqual(self.click(missing, kind=RecipeBlocked, server='plasmashell'), ['Upload complete'])
        self.assertEqual(self.rested, [('Upload complete', 'above it')])       # or it is gone after ten seconds, before the click (Kubuntu, 2026-12-22)
        with self.assertRaises(RecipeBlocked):
            self.click(missing, kind=RecipeBlocked)

    def test_a_button_on_omarchys_card_is_clicked_where_it_is_read(self):
        missing = 'notification is not uniquely drawn in the desktop accessibility tree'       # the card lay there with its button, 2026-12-23
        self.assertEqual(self.click(missing, kind=RecipeBlocked, server='quickshell', action='save-diagnostics'),
                         ['the pointer goes away', 'Save diagnostics for this upload'])      # it lay over the words "Show in folder" of the next card

    def test_a_click_that_omarchy_does_not_report_leaves_what_there_was_to_see(self):
        notes, notice = [], {'id': 4, 'summary': 'Local save failed', 'at': 1, 'timeout': 0, 'actions': ['save-diagnostics', 'Save diagnostics for this upload']}

        def refuses(*_):
            raise RecipeBlocked('notification is not uniquely drawn in the desktop accessibility tree')

        def wait(ready, words, timeout):
            self.assertFalse(ready())
            raise RecipeFailed(words)
        ctx = SimpleNamespace(profile={'notification_server': 'quickshell', 'compositor': {'kind': 'hyprctl'}}, recipe=SimpleNamespace(name='tray.show_in_folder'),
                              notification_action=refuses, note=notes.append, wait=wait, notifications=lambda: [notice], frame=notes.append,
                              shell=lambda command: {'stdout': '960, 540\n'} if command == 'hyprctl cursorpos' else self.fail(command))
        def click():
            with patch.object(tray, '_click_title', return_value=(1725, 126)), patch.object(tray, '_pointer_away'), \
                    self.assertRaisesRegex(RecipeFailed, 'the desktop reports the click'):
                tray._action(ctx, notice, 'save-diagnostics')
        click()
        self.assertEqual(notes[-2:], ['it was sent to 1725,126, and Hyprland has the pointer at 960, 540', 'click-not-reported'])
        # Elsewhere the place too, and everywhere the picture in which the words were read last.
        ctx.profile['compositor'], ctx._clicked_on = {'kind': 'kwin-script'}, Image.new('RGB', (9, 9))
        with patch.object(tray.in_turn, 'picture') as kept:
            click()
        self.assertEqual((notes[-2:], kept.call_args.args[1:]), (['it was sent to 1725,126', 'click-not-reported'], ('before-the-click', ctx._clicked_on)))
        ctx.profile['compositor'], ctx._clicked_on = {'kind': 'hyprctl'}, None
        # The guest is gone: that hides the failure no more.
        ctx.shell = ctx.frame = Mock(side_effect=RecipeBlocked('no answer'))
        with patch.object(tray, '_how_long', side_effect=RecipeBlocked('no answer')):
            click()
        self.assertEqual(notes[-3:], [what + ' is not known: RecipeBlocked' for what in ('how long the banner was there', 'where the click went', 'what the screen showed then')])

    def test_the_desktops_that_show_no_banner_beside_a_full_screen_window_are_known(self):
        quiet = {name for name in ('omarchy-hyprland-wayland', 'nixos-hyprland-wayland', 'debian-kde-wayland', 'ubuntu-gnome-wayland', 'mint-cinnamon-x11')
                 if tray._quiet_under_a_full_screen(SimpleNamespace(profile=json.loads((ROOT / 'tools/lab/surface_driver/profiles' / (name + '.json')).read_text())))}
        self.assertEqual(quiet, {'omarchy-hyprland-wayland', 'debian-kde-wayland'})

    def test_an_upload_leaves_the_full_screen_there_before_it_starts(self):
        class Looked(Exception):
            """The check has got as far as its first look at the screen."""
        for quiet, wanted in (True, ['maximized']), (False, []):
            told, service = [], {'isolated': True, 'loopback': True, 'address': '127.0.0.1', 'profile_id': 'one'}
            ctx = Mock(fixture=lambda name: service)
            with patch.multiple(selectors, _local=lambda _: contextlib.nullcontext(), _hold_still=Mock(), _env=lambda _: {'command': told.append},
                                _call=lambda *_: {'metadata': {'acceptedRevision': 1}}), \
                    patch.multiple(tray, _banners_on=Mock(), _quiet_under_a_full_screen=lambda _: quiet), \
                    patch.object(selectors.seen, 'screen', side_effect=Looked), self.assertRaises(Looked):
                selectors.region_upload(ctx)
            self.assertEqual(told, wanted)

    def test_a_card_that_omarchy_does_not_report_leaves_the_same(self):
        def click(end):
            notes, notice = [], {'id': 4, 'summary': 'Upload  complete', 'at': 100, 'timeout': 10000, 'actions': ['default', 'Open']}

            def wait(ready, words, timeout):
                self.assertFalse(ready())
                raise end(words)

            def blocked(words):
                raise RecipeBlocked(words)
            ctx = SimpleNamespace(profile={'notification_server': 'quickshell', 'compositor': {'kind': 'hyprctl'}}, recipe=SimpleNamespace(name='tray.upload_complete'),
                                  note=notes.append, wait=wait, blocked=blocked, notifications=lambda: [notice], frame=notes.append,
                                  shell=lambda command: {'stdout': '1725, 126\n'})
            with patch.object(tray, '_click_title', return_value=(1725, 126)), patch.object(tray.time, 'time', return_value=109.5), \
                    self.assertRaises(RecipeBlocked if end is RecipeFailed else end):
                tray._action(ctx, notice, 'default')
            return notes
        self.assertEqual(click(RecipeFailed), ['the click was sent 9.5 s after the banner; put.gd asked for 10000 ms; not closed so far',
                                               'it was sent to 1725,126, and Hyprland has the pointer at 1725, 126', 'click-not-reported'])
        self.assertEqual((click(Stopped), click(DriverFailed)), ([], []))

    def test_the_words_are_looked_for_where_the_desktop_puts_its_banners(self):
        # Omarchy's and NixOS's compositors say as little of a banner's place as Budgie's, and were taken for it (2026-12-23).
        profiles = [json.loads((ROOT / 'tools/lab/surface_driver/profiles' / name).read_text())
                    for name in ('omarchy-hyprland-wayland.json', 'nixos-hyprland-wayland.json')]
        self.assertEqual([p['notifications']['placement'] for p in profiles], ['unplaced', 'unplaced'])
        for profile, x, y, corner in (({'notification_server': 'cinnamon', 'notifications': {}}, 1420, 30, (500, 510)),
                                      ({'notification_server': 'plasmashell', 'notifications': {}}, 1420, 540, (500, 540)),
                                      (profiles[0], 1520, 30, (400, 510)), (profiles[1], 1520, 30, (400, 510))):
            read, clicks = [], []
            ctx = SimpleNamespace(profile=profile, wait=lambda ready, words, timeout: ready(),
                                  target=SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1920, 1080))),
                                  click_drawn=lambda *at, button: clicks.append(at[:2]))
            with patch.object(tray, '_ocr', lambda ctx, image: read.append(image.size) or [{'rect': [10, 20, 100, 16], 'text': 'Save  diagnostics For this upload'}]):     # what is read in Mint's font, 2026-12-23
                self.assertEqual(tray._click_title(ctx, 'Save diagnostics for this upload'), (x + 60, y + 28))
            self.assertEqual((read, clicks), ([corner], [(x + 60, y + 28)]))


class AClickOnBudgiesBanner(unittest.TestCase):
    """labwc says of no banner where it is. Its pictures of 2026-12-23 show one card of one colour, 384 wide, 8 from the right edge."""
    NOTICE = {'id': 4, 'summary': 'Local save failed', 'at': 1, 'actions': ['default', 'Open', 'save-diagnostics', 'Save diagnostics for this upload']}
    TITLE, BUTTON = [1600, 65, 129, 16], [1607, 141, 225, 16]

    def screen(self, card=True):
        picture = Image.new('RGB', (1920, 1080), (165, 192, 221))
        picture.paste((23, 23, 25), (240, 82, 1680, 962))       # put.gd's window reaches under the banner
        if card:
            picture.paste((22, 22, 22), (1528, 47, 1912, 177))
        return picture

    def click(self, lines, action='default', card=True, reported=True, closed=False, recipe='tray.diagnostics_saved'):
        clicked = []

        def wait(ready, words, timeout):
            answer = ready()
            if not answer:
                raise RecipeFailed(words)
            return answer

        def click_drawn(x, y, head, still_drawn, button):
            self.assertTrue(still_drawn(self.screen(card)))
            clicked.append((x, y))

        def blocked(words):
            raise RecipeBlocked(words)
        row = lambda: {**self.NOTICE, 'closed': closed, 'action_events': [{'action': action}] if clicked and reported else []}
        ctx = SimpleNamespace(profile={'notifications': {'placement': 'unplaced'}, 'notification_server': 'budgie-daemon'}, recipe=SimpleNamespace(name=recipe),
                              target=SimpleNamespace(capture_image=lambda head: self.screen(card)), click_drawn=click_drawn, wait=wait, blocked=blocked,
                              notifications=lambda: [row()], note=lambda words: None, expect=lambda ok, words: self.assertTrue(ok, words),
                              notification_action=lambda *_: blocked('the way of Tier 1'), shell=lambda script: {'stdout': '9.0\n'})
        read = lambda ctx, image, gap: [{'text': text, 'rect': [x - 1528, y - 30, w, h]} for text, (x, y, w, h) in lines]
        with patch.object(tray, '_ocr', read), patch.object(tray, '_how_long', return_value='not closed so far'):
            try:
                tray._action(ctx, self.NOTICE, action)
            except RecipeBlocked as error:
                return clicked, str(error)
        return clicked, None

    def test_the_click_goes_where_the_words_are_read_on_the_card(self):
        lines = [('Local save failed', self.TITLE), ("Local save failed. Couldn't save a local", [1600, 90, 273, 16]), ('Save diagnostics  for this upload', self.BUTTON)]
        self.assertEqual(self.click(lines), ([(1664.5, 73)], None))
        self.assertEqual(self.click(lines, 'save-diagnostics'), ([(1719.5, 149)], None))

    def test_no_click_goes_anywhere_else(self):
        title = ('Local save failed', self.TITLE)
        for lines, how, says in (([title], dict(card=False), 'was not found on a banner'),          # the same words in put.gd's window
                                 ([('Local save failed', [1540, 300, 120, 16])], {}, 'was not found on a banner'),
                                 ([('Local save failed', [1600, 170, 129, 16])], {}, 'was not found on a banner'),
                                 ([('Local save failed. Try again', self.TITLE)], {}, 'was not found on a banner'),
                                 ([title], dict(action='show-in-folder'), 'does not offer'), ([title], dict(closed={'reason': 1, 'at': 9}), 'closed or was replaced'),
                                 ([title], dict(recipe='outcomes.upload'), 'the way of Tier 1')):
            clicked, error = self.click(lines, **how)
            self.assertEqual(clicked, [])
            self.assertIn(says, error)

    def test_a_click_that_the_desktop_does_not_report_proves_nothing(self):
        self.assertIn('did not report', self.click([('Local save failed', self.TITLE)], reported=False)[1])


class ThePageTheMenuLedTo(unittest.TestCase):
    def test_on_mint_what_the_page_shows_counts_where_no_tab_is_told_as_chosen(self):
        for names, told, shown, right in ((False, False, True, True), (False, False, False, False), (None, False, True, False), (None, True, False, True)):
            seen = []
            ctx = SimpleNamespace(profile={'at_spi': {'object_names': names}}, wait=lambda ready, words: seen.append(ready()))
            with patch.object(tray, '_node', lambda *_: {'states': {'selected': told}}), patch.object(history, '_selected_page', lambda *_: shown):
                tray._page(ctx, 'Settings')
            self.assertEqual(seen, [right])


class IsTheHotkeyRegistered(unittest.TestCase):
    """Omarchy, 2026-12-22: one look right after put.gd's start said no, and nobody knew whether it came a moment later."""
    def test_it_gets_time_and_a_no_is_an_answer(self):
        def asked(*answers):
            left = list(answers)

            def wait(ready, words, timeout):
                while left:
                    if ready():
                        return True
                raise RecipeFailed('timeout: ' + words)
            return tray._registered(SimpleNamespace(wait=wait, call=lambda method: {'diagnostics': {'shortcuts': {'bindings': {'clipboard': {'bound': left.pop(0)}}}}}), 'clipboard')
        self.assertIs(asked(False, False, True), True)
        self.assertIs(asked(False, False), False)


class ThePatternRunsOn(unittest.TestCase):
    def undone(self, moves):
        done, screens = [], [Image.new('RGB', (90, 90), 'red'), Image.new('RGB', (90, 90), 'blue' if moves else 'red')]

        def blocked(words):
            raise RuntimeError(words)
        ctx = SimpleNamespace(_tray=('op', ['/picture.png'], False), _tray_pattern=SimpleNamespace(command=done.append), blocked=blocked)
        with patch.object(tray.seen, 'screen', lambda ctx: screens.pop(0)), patch.object(tray.time, 'sleep'), patch.object(tray.seen, 'spoil', side_effect=AssertionError):
            tray._undone(ctx)
        return done

    def test_the_picture_of_the_window_is_an_older_one_then(self):
        self.assertEqual(self.undone(True), ['resume', 'freeze'])
        with self.assertRaisesRegex(RuntimeError, 'did not run on'):
            self.undone(False)


class AMenuIsClosed(unittest.TestCase):
    def closed(self, **more):
        done = []
        ctx = SimpleNamespace(profile={}, keys=lambda *keys: done.extend(keys))
        with patch.object(tray, '_by_pixels', return_value=False), patch.object(tray, '_profile', return_value={}), \
                patch.object(tray, '_click_beside', lambda ctx: done.append('beside')):
            tray._dismiss_menu(ctx, **more)
        return done

    def test_by_a_click_where_the_window_is_covered(self):
        self.assertEqual((self.closed(), self.closed(depth=2), self.closed(keys=False)), (['Esc'], ['Esc', 'Esc'], ['beside']))


class TheDesktopOfAMachine(unittest.TestCase):
    def test_putgd_sees_the_desktops_colours_only_on_plasma_and_only_during_the_check(self):
        # Aurora's Plasma style has no colours: its dark bar comes from the user's own colour scheme.
        for shell, linked in (("plasmashell*", True), ("cinnamon*", False)):
            ran, later = [], []
            ctx = SimpleNamespace(profile={"tray": {"icon": {"application": shell}}}, shell=lambda script: ran.append(script) or {"returncode": 0},
                                  _fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda label, undo: later.append(undo))))
            with patch.object(tray.time, "sleep"):
                tray._plasma_colours(ctx)
            self.assertEqual((len(ran), len(later)), (linked, linked))
            for undo in later:
                undo()
                self.assertEqual(ran[-1], 'rm -f -- "$XDG_CONFIG_HOME/kdeglobals"')

    def test_the_desktops_own_colours_are_copied_and_a_file_that_was_there_stays(self):
        for there in (False, True):
            with self.subTest(there=there), tempfile.TemporaryDirectory() as folder:
                own, private = Path(folder) / "home/.config/kdeglobals", Path(folder) / "private/kdeglobals"
                for path in (own, private):
                    path.parent.mkdir(parents=True)
                own.write_text("dark")
                if there:
                    private.write_text("the check's")
                run = lambda script: {"returncode": subprocess.run(["sh", "-c", script], env={
                    "PATH": os.environ["PATH"], "HOME": str(own.parents[1]), "XDG_CONFIG_HOME": str(private.parent)}).returncode}
                later = []
                ctx = SimpleNamespace(profile={"tray": {"icon": {"application": "plasmashell*"}}}, shell=run,
                                      _fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda label, undo: later.append(undo))))
                with patch.object(tray.time, "sleep"):
                    tray._plasma_colours(ctx)
                self.assertEqual(private.read_text(), "the check's" if there else "dark")
                private.write_text("a KDE program wrote here")
                for undo in later:
                    undo()
                self.assertEqual((own.read_text(), private.exists()), ("dark", there))

    def test_putgd_is_told_where_plasma_keeps_its_style(self):
        # Without these put.gd took Kubuntu's dark panel for a light one and drew a dark icon on it.
        session = {"XDG_CONFIG_DIRS": "/home/someone/.config/kdedefaults:/etc/xdg", "XDG_DATA_DIRS": "/usr/share", "SECRET": "x"}
        environ = "\0".join("%s=%s" % pair for pair in session.items()).encode()
        with patch.object(record_run.subprocess, "run", return_value=SimpleNamespace(stdout="12\n")), \
                patch.object(record_run.Path, "read_bytes", lambda path: environ):
            env, _ = record_run.session_environment()
        self.assertEqual({k: env.get(k) for k in session}, {**session, "SECRET": None})


class IconMovesAlongTheBar(unittest.TestCase):
    def test_it_is_looked_for_where_it_is_now(self):
        # Kubuntu, 2026-12-22: another icon appeared during the upload, and the check read the one beside put.gd's.
        ctx = SimpleNamespace(profile={"tray": {"icon": {"name": "put.gd"}}}, note=Mock())
        for rect, now in (([1545, 1043, 16, 20], [1545, 1043, 1561, 1063]), ([1575, 1043, 16, 20], [1575, 1043, 1591, 1063]),
                          ([1545, 1043, 30, 20], [1575, 1043, 1591, 1063]), ([1545, 500, 16, 20], [1575, 1043, 1591, 1063])):
            with patch.object(tray, "_by_pixels", return_value=False), patch.object(tray, "_icon_node", return_value={"rect": rect}):
                self.assertEqual(tray._moved(ctx, [1575, 1043, 1591, 1063]), now)
        with patch.object(tray, "_by_pixels", return_value=True):
            self.assertEqual(tray._moved(ctx, [1, 2, 3, 4]), [1, 2, 3, 4])


class ThePointerBesideTheMenu(unittest.TestCase):
    """Omarchy, 2026-12-24: the window under the pointer got the focus, and the changed outlines were taken for part of the menu."""
    PANEL, ICON = (0, 0, 1920, 26), [1786, 7, 11, 11]

    def opened(self, kind):
        """What the check takes for the menu once the pointer is beside it, and where the pointer is."""
        at, shown = [], []

        def screen(head=0):
            image = Image.new("RGB", (1920, 1080), (15, 15, 22))
            draw = ImageDraw.Draw(image)
            focused = 1 if at and at[-1][1] > 26 and at[-1][0] > 960 else 0
            for number, box in enumerate(((10, 36, 955, 1069), (965, 36, 1909, 1069))):
                draw.rectangle(box, outline=(120, 160, 240) if number == focused else (70, 70, 80), width=2)
            if shown:
                draw.rectangle((1675, 30, 1906, 450), fill=(60, 60, 90))
            return image

        def click(x, y, head, still, button="left"):
            self.assertTrue(0 <= x < 1920 and 0 <= y < 1080, "input point outside selected head")
            at.append((x, y))
            shown.extend([True] * (button == "right"))
        at.append((400, 500))
        ctx = SimpleNamespace(profile={"compositor": {"kind": kind}, "tray": {"pixels": {}}}, target=SimpleNamespace(capture_image=screen), click_drawn=click,
                              wait=lambda ready, words, timeout: ready(), note=Mock())
        icon = {"by_pixels": (self.PANEL, None), "rect": self.ICON}
        with patch.object(tray, "_by_pixels", return_value=False), patch.object(tray, "_icon", return_value=icon), patch.object(tray.seen, "screen", screen):
            tray._menu_by_pixels(ctx)
        return ctx._tray_drawn.box(), at[-1]

    def test_on_hyprland_it_rests_on_the_bar_so_the_menu_stays_as_wide_as_it_is(self):
        box, at = self.opened("hyprctl")
        self.assertEqual((box[0] >= 1670, box[2] <= 1912, at[1]), (True, True, 13))
        box, at = self.opened("kwin-script")        # elsewhere as before: halfway down beside the menu
        self.assertGreater(at[1], 200)
        self.assertTrue(box[0] < 60 and box[2] + 40 > 1920, box)        # what the check saw on Omarchy


class ARowThatIsCutShort(unittest.TestCase):
    """Omarchy, 2026-12-22: its card ends a long row with …, and the check waited for the whole of it."""
    WHOLE = 'Capture region & edit · Record screen: Save when you choose'

    def rows(self, *drawn, served=(WHOLE, 'Capture window · Capture desktop: Uploads right away', 'Capture region & edit')):
        menu = SimpleNamespace(box=lambda: (0, 0, 300, 200), _lines=lambda gap=24: (None, [{'text': text, 'rect': [9, 9, 80, 9]} for text in drawn]))
        ctx = SimpleNamespace(profile={'tray': {'pixels': {}}}, _tray_drawn=menu, note=Mock())
        with patch.object(tray, '_menu_activity', return_value={'rows': [{'label': label, 'enabled': label == 'Capture region & edit'} for label in served]}):
            return tray._rows_by_pixels(ctx, self.WHOLE)

    def test_its_beginning_and_what_put_gd_told_the_desktop_are_enough(self):
        for drawn in ('Capture region & edit ·…', 'Capture region & edit -...', 'Capture region & edit · Record scr…'):
            self.assertEqual([(row['name'], row['enabled']) for row in self.rows('Default: Local only', drawn)], [(self.WHOLE, False)])
        self.assertEqual(len(self.rows(self.WHOLE)), 1)

    def test_another_row_is_not_taken_for_it(self):
        self.assertEqual(self.rows('Capture region & edit'), [])           # the menu's own row, with nothing cut
        self.assertEqual(self.rows('Capture window · Captur…', 'Capt…'), [])
        self.assertEqual(self.rows('Capture region & edit ·…', served=('Capture region & edit',)), [])      # put.gd sent no such row


class SelectorOnTheScreen(unittest.TestCase):
    def shown(self, *nodes, session="wayland", cover=False):
        geometry = Mock(return_value={"width": 1}) if cover else Mock(side_effect=RecipeFailed("no cover"))
        ctx = SimpleNamespace(accessible=lambda query: list(nodes), profile={"session": session}, geometry=geometry)
        with patch("tools.lab.surface_driver.recipes.selectors._shell_shows", return_value=False):
            return tray._selector(ctx)

    def test_the_button_of_put_gds_window_is_not_the_selector(self):
        rect = [0, 0, 100, 40]
        self.assertTrue(self.shown({"role": "panel", "rect": rect}))
        self.assertFalse(self.shown({"role": "push button", "rect": rect}))
        self.assertTrue(self.shown({"role": "push button", "rect": rect}, session="x11", cover=True))
        self.assertFalse(self.shown({"role": "push button", "rect": rect}, session="x11"))


class ShowRecording(unittest.TestCase):
    """The tray menu's "Show recording" brings the review window to the front, on a desktop whose profile raises a window before input."""

    def checked(self, answers=True, omarchy=False):
        opened, front, phases = [], ['review'], iter(('recording', 'paused', 'reviewing', 'reviewing'))
        rows = iter([['Show recording (%s)' % said] for said in ('live', 'paused', 'review')])

        def focus(role, raise_window=False, looks_only=False):
            if not looks_only:
                front[0] = role
            if front[0] != role:
                raise DriverFailed("input target %r is obscured by %r (window 1)" % (role, front[0]))

        def wait(ready, words, timeout=10, known=None):
            return ready() or self.fail_as_the_driver(words)

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)

        def press(*_):
            if answers:
                front[0] = 'review'
        other = SimpleNamespace(role='own', focus=lambda: front.__setitem__(0, 'other'))

        def fixture(name):
            if name == 'settings-focus-loss':
                opened.append('own window')
                return other
            return active

        def dismiss(ctx, keys, beside):
            opened.append('menu closed' + (' in the own window' if beside else ''))
            if beside:
                beside(ctx)
        active = SimpleNamespace(id='r', pause=lambda: None, stop=lambda: None, uncover=None)
        ctx = SimpleNamespace(profile={'window_titles': {'review': 'Review*'}, 'compositor': {'kind': 'hyprctl' if omarchy else 'kwin-script'}}, red=False, focus=focus, wait=wait, expect=expect, note=lambda _: None,
                              frame=lambda *_, **__: None, break_here=lambda: None, windows=lambda query: [query], fixture=fixture)
        with patch.multiple(tray, _local=lambda *_, **__: contextlib.nullcontext(), _menu=lambda ctx: setattr(ctx, '_tray_drawn', SimpleNamespace(before='the screen without a menu')),
                            _menu_frame=Mock(), _dismiss_menu=dismiss, _panel_in_sight=Mock(), _by_pixels=lambda _: omarchy,
                            _row_names=lambda *_: next(rows), _press=press), \
                patch.multiple(recording, _inspect=lambda *_: {'state': next(phases)}, _each=lambda ctx, act, look: (act(), look()), _tell=Mock(), _review_drawn=Mock(),
                               _click_own_window=lambda ctx, role: front.__setitem__(0, 'other')), \
                patch.object(recording.in_turn, 'picture') as kept:
            recording.tray_menu_status(ctx)
        self.assertEqual([call.args[1:] for call in kept.call_args_list],
                         [(phase + '-before-the-menu', 'the screen without a menu') for phase in ('recording', 'paused', 'reviewing')])
        return opened

    def test_on_omarchy_the_review_phases_menu_is_closed_in_the_checks_own_window(self):
        self.assertEqual(self.checked(omarchy=True), ['menu closed', 'menu closed', 'own window', 'menu closed in the own window', 'own window'])
        self.assertEqual(self.checked(), ['menu closed'] * 3 + ['own window'])
        with self.assertRaisesRegex(RecipeFailed, 'the click brings the review window to the front'):       # the own window alone does not
            self.checked(answers=False, omarchy=True)

    @staticmethod
    def fail_as_the_driver(words):
        raise RecipeFailed('timeout: ' + words)

    def test_the_menu_waits_until_the_review_window_is_drawn_and_at_rest(self):
        from PIL import Image
        screens = [Image.new("RGB", (40, 30), colour) for colour in ("black", "grey", "white", "white", "white")]
        for pixels, looks in ((True, 4), (False, 0)):      # black, grey, white and white again: at rest
            left, opened, notes = iter(screens), iter(([], [], ["the window"])), []

            def wait(ready, words, timeout=10, known=None):
                self.assertEqual(words, "the review window is open")
                while not ready():
                    pass
            target = SimpleNamespace(capture_image=Mock(side_effect=lambda head: next(left)))
            ctx = SimpleNamespace(profile={"window_titles": {"review": "Review*"}}, windows=lambda query: next(opened), wait=wait, target=target, note=notes.append)
            with patch.object(tray, "_by_pixels", return_value=pixels), patch.object(recording.time, "sleep"):
                recording._review_drawn(ctx)
            self.assertEqual((target.capture_image.call_count, notes), (looks, []))

    def test_a_screen_that_never_rests_is_said_and_stops_nothing(self):
        from PIL import Image
        colours, notes = iter(range(200)), []
        ctx = SimpleNamespace(profile={"window_titles": {"review": "Review*"}}, windows=lambda query: ["the window"], wait=lambda ready, words, timeout=10: ready(),
                              target=SimpleNamespace(capture_image=lambda head: Image.new("RGB", (40, 30), (next(colours), 0, 0))), note=notes.append)
        with patch.object(tray, "_by_pixels", return_value=True), patch.object(recording.time, "sleep"):
            recording._review_drawn(ctx)
        self.assertEqual(notes, ["the screen with the review window did not come to rest within 6 s"])

    def test_only_the_click_brings_the_review_window_to_the_front(self):
        self.checked()
        with self.assertRaisesRegex(RecipeFailed, 'the click brings the review window to the front'):
            self.checked(answers=False)


class RecordToggle(unittest.TestCase):
    """The hotkey that starts a recording also stops it and brings its review window to the front."""

    def context(self, refusals):
        ctx, said = Mock(), {role: list(words) for role, words in refusals.items()}

        def focus(role, raise_window=False, looks_only=False):
            if role == "review":
                self.assertTrue(looks_only, "the check may not bring the review window to the front itself")
            if said.get(role):
                raise DriverFailed("input target %r is obscured by %r (window 1)" % (role, said[role].pop(0)))

        def wait(predicate, what, timeout=10, known=None):
            for _ in range(3):
                if predicate():
                    return
            raise RecipeFailed("timeout: " + what)

        def expect(held, what):
            if not held:
                raise RecipeFailed(what)

        ctx.focus.side_effect, ctx.wait.side_effect, ctx.expect.side_effect = focus, wait, expect
        ctx.fixture.return_value.inspect.return_value = {"state": "reviewing"}
        ctx.profile = {"window_titles": {"review": "Review"}}
        ctx.notifications.return_value = []
        return ctx

    def setUp(self):
        for one in (patch.object(outcomes, "_show_banners"), patch.object(tray.time, "sleep"), patch.object(tray.time, "monotonic", side_effect=itertools.count().__next__)):
            one.start()
            self.addCleanup(one.stop)

    def toggle(self, **refusals):
        ctx = self.context(refusals)
        with patch.object(tray, "_recent", return_value=[]), patch.object(tray, "_frame"):
            tray._record_toggle(ctx)
        return [call.args[0] for call in ctx.focus.call_args_list]

    def told(self, presses, application="plasmashell*", offers=("show-recording", "Show"), then=None, summary="Recording", **refusals):
        """What the check does where the desktop keeps the window behind, and put.gd says so after these PRESSES (1 is the first).
        Its message OFFERS that button, and THEN from the second one on."""
        ctx, did, notices = self.context(refusals), [], [dict(id=3, at=1., body=tray.WAITS_FOR_REVIEW, summary=summary, actions=list(offers))]    # an old one
        ctx.profile["notifications"] = {"accessible": {"application": application}}
        ctx.accessible.return_value, ctx.notifications.side_effect = [], lambda: list(notices)

        def keys(chord):
            did.append("press")
            if did.count("press") - 1 in presses:       # the press before the first one stops the recording
                notices.append(dict(id=7, at=float(len(did)), body=tray.WAITS_FOR_REVIEW, summary=summary,
                                    actions=list(offers if then is None or did.count("press") == 2 else then)))
        ctx.keys.side_effect = keys
        ctx.fixture.return_value.small.side_effect = lambda: did.append("no longer full screen")
        with patch.object(tray, "_recent", return_value=[]), patch.object(tray, "_frame"), \
                patch.object(tray, "_pointer_away", lambda ctx: did.append("the pointer moves")), \
                patch.object(tray, "_drawn_notice", lambda ctx, notice: did.append(("drawn", notice["id"], notice["at"]))), \
                patch.object(tray, "_action", lambda ctx, notice, action: did.append((action, notice["id"]))):
            try:
                tray._record_toggle(ctx)
            except RecipeFailed as error:
                did.append(str(error))
        return did

    def test_a_window_that_the_desktop_keeps_behind_is_brought_by_the_message(self):
        # Kubuntu and Debian: put.gd says since #3193 that the recording waits, and its Show brings the window.
        self.assertEqual(self.told([1]), ["press", "press", ("drawn", 7, 2.), ("show-recording", 7)])

    def test_gnome_shows_the_message_from_the_second_press_on(self):
        # Its own banner goes only when somebody was active since it came up.
        again = ["press", "no longer full screen", "press", "the pointer moves", "press"]
        self.assertEqual(self.told([1, 2], "gnome-shell*"), again + [("drawn", 7, 5.), ("show-recording", 7)])
        self.assertEqual(self.told([1], "gnome-shell*"), again + ["the next press says again that the recording waits"])
        self.assertEqual(self.told([1, 2], "gnome-shell*", then=()), again + ["the message about the waiting recording has the button Show"])

    def test_the_message_alone_is_not_enough(self):
        self.assertEqual(self.told([1], review=["the other window"] * 9)[-1], "timeout: Show brings the review window to the front")
        self.assertEqual(self.told([1], offers=())[-1], "the message about the waiting recording has the button Show")

    def test_a_message_without_a_title_says_nothing(self):
        self.assertEqual(self.told([1], summary="", review=["the other window"] * 9)[-1], "timeout: the hotkey brings the review window to the front")

    def test_a_message_from_before_the_press_says_nothing(self):
        self.assertEqual(self.told([], review=["the other window"] * 9)[-1], "timeout: the hotkey brings the review window to the front")

    def test_the_controls_take_the_hotkey_when_they_keep_the_keyboard(self):
        self.assertEqual(self.toggle(trayFixture=["putgd-record"]), ["trayFixture", "bar", "review"])

    def test_any_other_window_in_the_way_still_stops_the_check(self):
        with self.assertRaises(DriverFailed):
            self.toggle(trayFixture=["somebody else"])

    def test_the_hotkey_waits_for_a_review_window_that_it_can_bring_forward(self):
        ctx = self.context({})
        ctx.windows.return_value = []
        with patch.object(tray, "_recent", return_value=[]), patch.object(tray, "_frame"), self.assertRaisesRegex(RecipeFailed, "the review window is open"):
            tray._record_toggle(ctx)
        ctx.fixture.assert_called_once_with("tray-active-recording")

    def test_the_review_window_may_take_a_moment(self):
        self.assertEqual(self.toggle(review=["the other window"] * 2), ["trayFixture"] + ["review"] * 3)

    def test_a_review_window_that_stays_behind_fails(self):
        with self.assertRaises(RecipeFailed) as failure:
            self.toggle(review=["the other window"] * 9)
        self.assertNotIsInstance(failure.exception, DriverFailed)
        self.assertIn("brings the review window to the front", str(failure.exception))


class TheIconMoves(unittest.TestCase):
    """Omarchy, 2026-12-22: the bar got another icon between the look and the click, and nothing was sent."""

    def clicked(self, refusals, name='tray.activate'):
        ctx, places = Mock(), iter(({'rect': [x, 8, 8, 11], 'by_pixels': (None, None)} for x in range(10, 50, 10)))
        ctx.recipe.name = name
        ctx.click_drawn.side_effect = [tray.RecipeBlocked('the drawn target moved or was covered before the input')] * refusals + [None]
        with patch.object(tray, '_icon', lambda _: next(places)), patch.object(tray.time, 'sleep'):
            tray._icon_input(ctx)
        return [call.args[0] for call in ctx.click_drawn.call_args_list]

    def test_it_is_looked_for_again_twice(self):
        self.assertEqual(self.clicked(2), [14, 24, 34])
        with self.assertRaises(tray.RecipeBlocked):
            self.clicked(3)

    def test_tier_1_stays_as_it_was(self):
        with self.assertRaises(tray.RecipeBlocked):
            self.clicked(1, 'outcomes.tray')


class HotkeysInTheMenu(unittest.TestCase):
    def test_what_was_read_on_kubuntu_is_right_and_the_next_hotkey_is_not(self):
        for action, text in (("region", "ctrl+shift+1"), ("record", "ctri+shift+5"), ("window", "ctrl+shift+2canturaraninn2.aditctrl+chift+a")):
            chord = tray.CHORDS[action]
            self.assertTrue(tray._starts_with_chord(text, chord), action)
            self.assertFalse(any(tray._starts_with_chord(text, other) for other in tray.CHORDS.values() if other != chord))
        self.assertFalse(tray._starts_with_chord("", tray.CHORDS["region"]))


class TheIconsNameInTheHolidays(unittest.TestCase):
    """Debian's desktop, 2026-12-22: the icon was drawn, and nothing there was called put.gd."""

    def rows(self, recipe="tray.edit_file"):
        greeting, selector = "put.gd - Happy Holidays!", {"name": "put.gd", "role": "label", "application": "plasmashell*"}
        ctx = Mock()
        ctx.recipe.name = recipe
        ctx.tray.return_value = [{"title": greeting}]
        ctx.accessible.side_effect = lambda query: [self.node("button")] if query["name"] == greeting and query["role"] == "button" else []
        return [n["role"] for n in tray._icon_rows(ctx, selector)], selector["name"]

    def node(self, role, drawn=True):
        return {"role": role, "visible": drawn, "showing": drawn, "rect": [1595, 1044, 22, 28] if drawn else [0, 0, 0, 0]}

    def test_an_invisible_label_does_not_hide_the_button(self):
        for recipe, role in (("tray.edit_file", "button"), ("outcomes.tray", "label")):
            selector, ctx = {"name": "put.gd", "role": "label", "application": "plasmashell*"}, Mock()
            ctx.recipe.name = recipe
            ctx.tray.return_value = [{"title": "put.gd"}]
            ctx.accessible.side_effect = lambda query: [self.node(query["role"], query["role"] == "button")]
            self.assertEqual(([n["role"] for n in tray._icon_rows(ctx, selector)], selector["role"]), ([role], role))

    def test_the_title_that_putgd_publishes_is_looked_for_too(self):
        self.assertEqual(self.rows(), (["button"], "put.gd - Happy Holidays!"))
        self.assertEqual(self.rows("outcomes.tray"), ([], "put.gd"))


class TheBarOfNixOS(unittest.TestCase):
    """2026-12-23: Waybar draws the icon 17 pixels high, and nothing but a workspace number and a clock is on the bar."""
    def bars(self, *row):
        image = Image.new("RGB", (len(row), 14))
        for x, value in enumerate(row):
            image.paste((value,) * 3, (x, 3, x + 1, 11))
        look = Look(image, (0, 0, *image.size))
        return look.bars([0, 2, len(row), 8])

    def test_blurred_bars_are_two_and_one_hole_is_one(self):
        self.assertEqual(self.bars(101, 122, 54, 68, 81, 41, 122, 114), 2)      # the kept picture
        self.assertEqual(self.bars(120, 120, 20, 20, 120, 20, 20, 120), 2)
        self.assertEqual(self.bars(101, 122, 54, 60, 66, 60, 122, 114), 1)
        self.assertEqual(self.bars(120, 120, 20, 20, 20, 20, 120, 120), 1)
        self.assertEqual(self.bars(120, 120, 120, 120, 120, 120, 120, 120), 0)

    def test_the_clock_counts_where_nothing_is_nearer(self):
        bar, box = Image.new("RGB", (1920, 28), (23, 25, 34)), (1895, 7, 1907, 24)
        self.assertIsNone(neighbours_colour(bar, (0, 0, 1920, 28), box))
        bar.paste((216, 222, 233), (930, 8, 990, 20))
        self.assertEqual(neighbours_colour(bar, (0, 0, 1920, 28), box), (216, 222, 233))
        bar.paste((250, 180, 40), (1860, 8, 1865, 12))
        self.assertEqual(neighbours_colour(bar, (0, 0, 1920, 28), box), (250, 180, 40))


class RecordHotkey(unittest.TestCase):
    def test_the_pattern_stands_still_only_where_a_window_is_found_by_its_pixels(self):
        class Stop(Exception):
            pass
        for kind, frozen in (('toplevel-pixels', ['freeze', 'focus']), ('kwin-script', ['focus'])):
            did = []

            def focus(role, raise_window):
                did.append('focus')
                raise Stop
            ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, focus=focus, fixture=lambda name: SimpleNamespace(freeze=lambda: did.append('freeze')))
            with self.subTest(kind=kind), patch.object(tray.time, 'sleep'), self.assertRaises(Stop):
                tray._record_toggle(ctx)
            self.assertEqual(did, frozen)

    def test_the_recording_of_this_check_has_a_pattern_that_can_stand_still(self):
        did = []
        capture = SimpleNamespace(prepare_recording=lambda: {'id': 'r1'}, scene=SimpleNamespace(command=did.append))
        ctx = SimpleNamespace(fixture=lambda name: capture, wait=lambda *a, **how: None, call=lambda *a: {'state': 'ready'})
        tray_fixtures.recording(SimpleNamespace(ctx=ctx)).freeze()
        self.assertEqual(did, ['freeze'])


class WhatIsLeftOutOnPurpose(unittest.TestCase):
    def test_a_known_fault_of_putgd_is_no_reason_there(self):
        asked, ctx = [], DriverContext.__new__(DriverContext)
        ctx._deadline, ctx._recipe_ends, ctx._missed, ctx._prove, ctx.break_here = time.monotonic() + 60, None, [], lambda what: None, lambda: None
        looks = iter([False, True])
        with patch.object(tray.time, 'monotonic', side_effect=itertools.count(time.monotonic(), 5).__next__), patch.object(tray.time, 'sleep'):
            selectors._each(ctx, lambda: None, lambda: ctx.wait(lambda: next(looks), 'the window is in front', known=lambda: asked.append(1) or 3156))
        self.assertEqual((ctx._missed, asked), (['the window is in front'], []))

    def test_a_review_window_that_stays_behind_has_its_issue_by_desktop(self):
        for desktop, session, issue in (('nixos-hyprland-wayland', 'wayland', 3550), ('omarchy-hyprland-wayland', 'wayland', 3156),
                                        ('debian-kde-wayland', 'wayland', 3156), ('mint-cinnamon-x11', 'x11', None)):
            with self.subTest(desktop=desktop):
                self.assertEqual(tray.kept_back(SimpleNamespace(desktop=desktop, profile={'session': session})), issue)


class TheSelectorIsRead(unittest.TestCase):
    """What a check says of a selector that was refused, and of the words in it (2026-12-23)."""
    CHECK = SimpleNamespace(name='text.copy_text')

    def test_what_became_of_the_capture_is_kept_when_its_selector_is_refused(self):
        operations = [dict(id='old', created='2026-12-23T09:00:00Z'), dict(id='new', created='2026-12-23T09:25:00Z'), dict(id='older', created='2026-12-23T08:00:00Z')]
        answers = {'operation.recent': {'operations': operations}, 'operation.inspect': dict(action='text', state='cancelled', error={'code': 'cancelled'})}
        gone = "input target 'region' is obscured by 'put.gd selector request changed or its actor is covered: it is gone'"
        for words, noted in ((gone, 1), ("input target 'region' is obscured by 'Firefox'", 0)):
            ctx = Mock(recipe=self.CHECK)
            ctx.call.side_effect = lambda method, query=None: answers[method]
            ctx.focus.side_effect = DriverFailed(words)
            with self.assertRaisesRegex(DriverFailed, 'obscured'):
                selectors._focus_selector(ctx, 'region')
            self.assertEqual((ctx.note.call_count, ctx.frame.call_count), (noted, noted))
            if noted:
                self.assertIn({'id': 'new'}, ctx.call.call_args.args)
                self.assertIn('"state": "cancelled"', ctx.note.call_args.args[0])

    def test_a_putgd_that_does_not_answer_any_more_does_not_take_the_place_of_the_failure(self):
        gone = "input target 'region' is obscured by 'put.gd selector request changed or its actor is covered: it is gone'"
        for kind in RecipeBlocked, DriverFailed, OSError:
            ctx = Mock(recipe=self.CHECK, evidence=None)
            ctx.focus.side_effect = DriverFailed(gone)
            ctx.call.side_effect = ctx.frame.side_effect = kind('put.gd does not answer')
            with self.assertRaisesRegex(DriverFailed, 'obscured'):
                selectors._focus_selector(ctx, 'region')
            self.assertEqual([c.args[0] for c in ctx.note.call_args_list],
                             [what + ' is not known: ' + kind.__name__ for what in ('what the screen showed then', 'what became of the newest capture')])

    def test_the_hint_is_read_in_grey_where_colour_says_nothing(self):
        """Omarchy, on a page of plain magenta (#3440)."""
        def said(colour, grey):
            asked = []

            def read(ctx, picture):
                asked.append(picture.mode)
                return [{'text': text} for text in (grey if picture.mode == 'L' else colour)]
            with patch.object(tray, '_ocr', read):
                return selectors._hint_words(None, Image.new('RGB', (9, 9))), asked
        hint = 'Drag to select - Esc to cancel'
        self.assertEqual(said([hint], []), (hint, ['RGB']))
        self.assertEqual(said([], [hint]), (hint, ['RGB', 'L']))
        self.assertEqual(said([], ['Drag to']), ('Drag to', ['RGB', 'L']))


class WhosePicker(unittest.TestCase):
    def run_it(self, desktop, owner, logged='helper', session='wayland'):
        def shell(script):
            return {'returncode': 0, 'stdout': '["%s"]\n' % logged if script.startswith('python3') else '/opt/putgd/%s\n' % owner}

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)
        ctx = SimpleNamespace(red=False, recipe=None, profile={'session': session}, desktop=desktop, shell=shell, expect=expect, note=lambda _: None, drag=lambda *_: None,
                              geometry=lambda _: {'pid': 7}, blocked=lambda words: (_ for _ in ()).throw(RecipeBlocked(words)))
        with patch.multiple(selectors, _local=lambda _: contextlib.nullcontext(), _screen=lambda _: None, _half=lambda _: (1, 2, 3, 4), _open_record=lambda _: 'one', _tell=lambda _: None,
                            _each=lambda _, do, seen: (do(), seen()), _proof=lambda _, name, words, test: test(), _frame=lambda *_: None, _cancel_record=lambda *_: None,
                            _state=lambda *_: {'target': {'rect': [1, 2, 3, 4]}}):
            selectors.recording_picker(ctx)

    def test_putgd_draws_it_itself_on_hyprland_and_budgie(self):
        for desktop in ('omarchy-hyprland-wayland', 'nixos-hyprland-wayland', 'fedora-budgie-wayland'):
            with self.subTest(desktop):
                self.run_it(desktop, 'putgd-record')
                with self.assertRaisesRegex(RecipeFailed, 'it is of slurp'):
                    self.run_it(desktop, 'slurp')
                with self.assertRaisesRegex(RecipeFailed, 'names the same picker'):
                    self.run_it(desktop, 'putgd-record', logged='shell')

    def test_a_desktop_nobody_wrote_down_stays_unanswered(self):
        with self.assertRaisesRegex(RecipeBlocked, 'not written down'):
            self.run_it('arch-sway-wayland', 'putgd-record')


class WhatABudgieRunKeeps(unittest.TestCase):
    """Two failures on Budgie said too little to be explained (2026-12-23)."""

    def blocked(self, why, issue=None):
        raise RecipeBlocked(why, issue=issue)

    def test_a_click_that_budgie_does_not_report_says_when_it_was_made(self):
        def wait(asked, what, timeout=None):
            raise RecipeFailed('timeout: ' + what)
        notice = {'id': 4, 'at': 100.0, 'summary': 'Upload complete', 'actions': ['default', 'Open'], 'timeout': 10000}
        notes = []
        ctx = SimpleNamespace(notifications=lambda: [dict(notice)], shell=lambda script: {'stdout': '109.25\n'}, wait=wait, blocked=self.blocked, note=notes.append)
        with patch.object(tray, '_click_title'), patch.object(tray.time, 'monotonic', side_effect=[50.0, 55.0]), \
                self.assertRaisesRegex(RecipeBlocked, 'did not report a click'):
            tray._budgie_clicked(ctx, notice, 'default')
        self.assertRegex(notes[0], r'made 4\.2 s after the banner came; put\.gd asked for 10000 ms')

    def click_among(self, rows, wanted, now=200.0):
        """A click on the banner WANTED of ROWS, on a Budgie that shows an older banner above a newer one: (ids closed, id clicked, pauses)."""
        closed, clicked, pauses = [], [], []

        def shell(script):
            if script.startswith('date'):
                return {'returncode': 0, 'stdout': '%.1f\n' % now}
            closed.append(int(script.split()[-1]))
            next(n for n in rows if n['id'] == closed[-1])['closed'] = {'reason': 3, 'at': now}
            return {'returncode': 0, 'stdout': '()'}

        def click(ctx, words, still):
            self.assertTrue(still())
            top = next(n for n in rows if not n['closed'] and words.casefold() in [t.casefold() for t in (n['summary'], n['body'], *n['actions'][1::2])])
            clicked.append(top['id'])
            wanted['action_events'].append({'action': 'default'})

        def wait(asked, what, timeout=None):
            if not asked():
                raise RecipeFailed('timeout: ' + what)
        ctx = SimpleNamespace(notifications=lambda: rows, shell=shell, wait=wait, blocked=self.blocked, note=lambda words: None,
                              expect=lambda right, words: self.assertTrue(right, words))
        with patch.object(tray, '_click_title', click), patch.object(tray.time, 'sleep', pauses.append):
            tray._budgie_clicked(ctx, wanted, 'default')
        return closed, clicked, pauses

    @staticmethod
    def banner(identity, summary='Upload complete', closed=None, body='', button='Open'):
        return {'id': identity, 'at': 100.0 + identity, 'summary': summary, 'body': body, 'actions': ['default', button],
                'closed': closed and {'reason': 1, 'at': closed}, 'action_events': []}

    def test_the_click_goes_to_the_new_banner_and_not_to_an_older_one_with_the_same_words(self):
        """links.notification_open, 2026-12-23: two uploads, and Budgie shows the first one's banner above the second one's."""
        rows = [self.banner(2, closed=112.0), self.banner(3, 'Saved locally'), self.banner(4), self.banner(5)]
        self.assertEqual(self.click_among(rows, rows[3]), ([4], [5], [.4]))     # a banner that says something else stays

    def test_a_newer_banner_with_the_same_words_stays(self):
        """It lies below, and it may be a notice that put.gd sent twice."""
        rows = [self.banner(4), self.banner(5), self.banner(6)]
        self.assertEqual(self.click_among(rows, rows[1])[:2], ([4], [5]))

    def test_an_older_banner_is_compared_as_the_card_is_read(self):
        for older in (self.banner(4, 'UPLOAD complete'), self.banner(4, 'photo.png', body='Upload complete'), self.banner(4, 'photo.png', button='Upload Complete')):
            with self.subTest(older=older):
                rows = [older, self.banner(5)]
                self.assertEqual(self.click_among(rows, rows[1])[:2], ([4], [5]))

    def test_the_click_waits_until_a_banner_that_closed_by_itself_has_faded(self):
        for closed, pauses in ((199.9, [.4]), (150.0, [])):
            with self.subTest(closed=closed):
                rows = [self.banner(4, closed=closed), self.banner(5)]
                self.assertEqual(self.click_among(rows, rows[1]), ([], [5], pauses))

    def test_a_portal_that_does_not_come_back_says_what_systemd_says(self):
        from tools.lab.surface_driver.fixtures import dialogs
        def shell(script, timeout=None, cleanup=False):
            if 'restart xdg-desktop-portal' in script:
                return {'returncode': 1, 'stdout': '', 'stderr': 'Dependency failed\n'}
            return {'returncode': 0, 'stderr': '', 'stdout': 'Id=graphical-session.target\nActiveState=inactive\n' if ' show ' in script else ''}
        ctx = SimpleNamespace(placement='guest', host='lab', profile={}, shell=shell)
        scope = SimpleNamespace(ctx=ctx, root='/run/x', **{name: lambda *a, **k: None for name in ('initialize', 'write', 'python', 'launch', 'defer')})
        with self.assertRaisesRegex(RecipeBlocked, 'could not be restarted: Dependency failed Id=graphical-session.target ActiveState=inactive'):
            dialogs.failure(scope)

    def test_a_login_without_the_portals_target_is_said_before_anything_is_changed(self):
        from tools.lab.surface_driver.fixtures import dialogs
        for needs, target, why in (('graphical-session.target', 'inactive', "needs graphical-session.target, which is inactive in this login"),
                                   ('graphical-session.target', 'active', 'could not be restarted'),
                                   ('', 'inactive', 'could not be restarted')):        # an older portal starts without it
            asked, wrote = [], []
            def shell(script, timeout=None, cleanup=False):
                asked.append(script)
                if 'PUTGD_PORTAL' in script:
                    return {'returncode': 0, 'stderr': '', 'stdout': '{"no": "nothing runs the portal"}'}
                if '-p Requisite ' in script:
                    return {'returncode': 0, 'stderr': '', 'stdout': needs + '\n'}
                if '-p ActiveState ' in script:
                    return {'returncode': 0, 'stderr': '', 'stdout': target + '\n'}
                return {'returncode': int('restart' in script), 'stdout': '', 'stderr': ''}
            ctx = SimpleNamespace(placement='guest', host='lab', profile={}, shell=shell)
            scope = SimpleNamespace(ctx=ctx, root='/run/x', write=lambda *a: wrote.append(a),
                                    **{name: lambda *a, **k: None for name in ('initialize', 'python', 'launch', 'defer')})
            with self.subTest(needs=needs, target=target), self.assertRaisesRegex(RecipeBlocked, why) as error:
                dialogs.failure(scope)
            self.assertEqual((error.exception.issue, bool(wrote), any('restart' in s for s in asked)),
                             (3424, False, False) if 'this login' in why else (671, True, True))



def stopped(reason):
    raise RecipeBlocked(reason)


class TheClickInTheChecksOwnWindow(unittest.TestCase):
    """recording._click_own_window, with the window as Omarchy laid it out on 2026-12-24 (#3733)."""

    def click(self, box, screens=({"x": 0, "y": 0, "width": 1920, "height": 1080, "scale": 1, "head": 0},), covered=None):
        self.ctx = ctx = SimpleNamespace(profile={"screens": list(screens)}, geometry=lambda role: box, click_drawn=Mock(), _guard=Mock(side_effect=covered),
                                         blocked=stopped)
        ctx._map_geometry = lambda result: DriverContext._map_geometry(ctx, result)
        recording._click_own_window(ctx, "own")
        self.assertTrue(ctx._guard.call_args.kwargs["looks_only"])
        return ctx._guard.call_args.kwargs["point"], ctx.click_drawn.call_args.args[:3]

    def test_it_goes_below_the_button_in_the_middle(self):
        self.assertEqual(self.click({"x": 967, "y": 560, "width": 941, "height": 508}), ((1437.5, 1004.5), (1438, 1004, 0)))

    def test_the_picture_is_counted_in_its_own_pixels(self):
        screens = ({"x": 1280, "y": 100, "width": 1280, "height": 720, "scale": 1.5, "head": 0}, {"x": 0, "y": 0, "width": 1280, "height": 720, "scale": 1, "head": 1})
        self.assertEqual(self.click({"x": 1900, "y": 500, "width": 600, "height": 200}, screens), ((2200, 675), (1380, 862, 0)))
        with self.assertRaisesRegex(RecipeBlocked, "not on the monitor with the tray menu"):
            self.click({"x": 100, "y": 100, "width": 600, "height": 200}, screens)
        self.ctx.click_drawn.assert_not_called()

    def test_nothing_is_clicked_where_another_window_lies(self):
        with self.assertRaisesRegex(RecipeBlocked, "not on top where the click would close the menu: input target .* a launcher"):
            self.click({"x": 967, "y": 560, "width": 941, "height": 508}, covered=DriverFailed("input target 'own' is obscured by a launcher"))
        self.ctx.click_drawn.assert_not_called()


class AMenuThatIsClosed(unittest.TestCase):
    """On Omarchy the click beside the menu took the focus from the review window, whose border changed: as large as a menu (#3733)."""

    def steps(self, closes, border=True, submenu=False, known=True, kind="hyprctl", beside=None, stuck=False):
        """What is done until the menu counts as closed, on a screen where the step CLOSES closes it. The icon opens a closed one again.
        SUBMENU: one is open over the menu's end, and the first Escape closes only that. KNOWN: there is a picture from before the menu.
        STUCK: neither the submenu nor the menu goes, whatever is done."""
        from PIL import Image, ImageDraw
        from tools.lab.surface_driver import tray_pixels
        did, state = [], {"menu": True, "focus": True, "submenu": False}

        def screen(*_):
            image = Image.new("RGB", (1920, 1080), (60, 20, 80))
            draw = ImageDraw.Draw(image)
            draw.rectangle((0, 0, 1919, 25), fill=(26, 27, 38))
            draw.rectangle((966, 37, 1909, 1069), fill=(24, 24, 27), outline=(122, 162, 247) if state["focus"] else (89, 89, 89), width=2)
            draw.rectangle((979, 181, 1895, 638), fill=(190, 190, 0))
            if state["menu"]:
                draw.rectangle((1676, 32, 1906, 450), fill=(26, 27, 38), outline=(169, 177, 214), width=2)
                for row in range(55, 430, 30):
                    draw.text((1713, row), "Capture region", fill=(192, 202, 245))
            if state["submenu"]:
                draw.rectangle((1500, 120, 1890, 445), fill=(225, 225, 225), outline=(169, 177, 214), width=2)
            return image
        state["menu"] = False
        before = screen()
        state["menu"] = True
        opened = screen()
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=screen, key=lambda _keys: step("esc")), review=None, note=Mock(),
                              profile={"compositor": {"kind": kind}}, blocked=stopped)
        menu = ctx._tray_drawn = SimpleNamespace(box=lambda: tray_pixels.menu_box(before, screen(), (0, 0, 1920, 26), [1787, 8, 8, 11]))
        menu.place = menu.box()
        menu.open = opened.crop(menu.place)
        menu.before = before if known else None
        self.did = did
        if submenu:     # its row was pressed: from then on BEFORE is the picture with the menu
            menu.bare, menu.before, state["submenu"] = before, opened, True

        def step(name):
            did.append(name)
            if stuck:
                pass
            elif state["submenu"]:
                state["submenu"] = False
            elif name == "icon":
                state["menu"] = not state["menu"]
            elif name == closes:
                state["menu"] = False
            if border and name == "beside":
                state["focus"] = False
        with patch.multiple(tray, _click_beside=lambda _ctx: step("beside"), _icon_input=lambda *_: step("icon"), input_release=lambda *_, **__: contextlib.nullcontext()), \
                patch.object(tray.time, "sleep"):
            tray._dismiss_by_pixels(ctx, beside and (lambda _ctx: step(beside)))
        return did, state["menu"]

    def test_the_border_of_a_window_is_no_menu(self):
        self.assertEqual(self.steps("beside"), (["esc", "esc", "beside"], False))

    def test_a_menu_that_stays_open_on_hyprland_stops_the_check_and_the_icon_is_not_clicked(self):
        for more in ({}, {"submenu": True}, {"known": False}):
            with self.subTest(more), self.assertRaisesRegex(RecipeBlocked, "still open after Escape and a click beside it"):
                self.steps(None, **more)
            self.assertEqual(self.did, ["esc", "esc", "beside"])

    def test_a_submenu_that_stays_open_stops_the_check_too(self):
        for more in ({}, {"known": False}):
            with self.subTest(more), self.assertRaisesRegex(RecipeBlocked, "changed nothing in the menu's place, so a submenu"):
                self.steps(None, submenu=True, stuck=True, **more)
            self.assertEqual(self.did, ["esc", "esc", "beside"])

    def test_on_other_desktops_the_icon_closes_a_menu_that_stays(self):
        for more in ({}, {"submenu": True}, {"known": False}):
            self.assertEqual(self.steps(None, kind="x11", **more), (["esc", "esc", "beside", "icon"], False))
        self.assertEqual(self.steps("beside", known=False, kind="x11"), (["esc", "esc", "beside", "icon"], True))      # as before #3733

    def test_a_menu_whose_submenu_closed_is_still_open(self):
        self.assertEqual(self.steps("esc", submenu=True), (["esc", "esc"], False))

    def test_the_border_is_no_menu_after_a_submenu_either(self):
        self.assertEqual(self.steps("beside", submenu=True), (["esc", "esc", "beside"], False))

    def test_without_a_picture_from_before_a_closed_menu_is_not_opened_again(self):
        self.assertEqual(self.steps("beside", known=False), (["esc", "esc", "beside"], False))

    def test_the_caller_can_name_a_place_for_the_click(self):
        self.assertEqual(self.steps("own window", beside="own window"), (["esc", "esc", "own window"], False))
        self.assertEqual(self.steps("esc", beside="own window"), (["esc"], False))

    def test_a_menu_that_is_closed_already_gets_nothing(self):
        ctx = SimpleNamespace(profile={"compositor": {"kind": "hyprctl"}}, _tray_drawn=SimpleNamespace(box=lambda: None))
        tray._dismiss_by_pixels(ctx, beside=self.fail)

    def test_one_that_closes_on_escape_gets_no_click(self):
        self.assertEqual(self.steps("esc"), (["esc"], False))


if __name__ == "__main__":
    unittest.main()
