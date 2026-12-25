#!/usr/bin/env python3
"""The scrolling checks' reader: a right picture passes, and each way a capture goes wrong is named."""
from __future__ import annotations

import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from PIL import Image, ImageDraw  # noqa: E402

from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.fixtures import scroll as scroll_fixture, scroll_host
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


class BarPlaces(unittest.TestCase):
    def places(self, *lines):
        fixture = Scroll.__new__(Scroll)
        fixture.lines = lambda *_words: list(lines)
        return fixture.buttons()

    def test_the_shell_moves_the_bar_with_all_its_buttons(self):
        own = "scroll: bar at 0,0 592x52 outside; autoScroll 300,8 120x36, done 430,8 64x36, cancel 500,8 80x36"
        shell = "scroll: the Shell put the bar at 200,848 592x52; done 630,856 64x36"
        for lines in ((own, shell), (shell, own)):
            self.assertEqual(self.places(*lines), {"bar": (200, 848, 592, 52), "autoScroll": (500, 856, 120, 36),
                                                   "done": (630, 856, 64, 36), "cancel": (700, 856, 80, 36)})
        self.assertEqual(self.places(own)["autoScroll"], (300, 8, 120, 36))
        self.assertNotIn("autoScroll", self.places(shell))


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


class WordsOnTheBar(unittest.TestCase):
    """scrollbar.states, against a small model of the capture's bar. What the reader makes of a picture is left out."""

    def run_it(self, red, **wrong):
        bar = {"state": None, "height": 720}

        def expect(right, what, seen="", known=None):
            if not right:
                raise RecipeFailed(f"{what} ({seen})")

        def blocked(reason):
            raise RecipeBlocked(reason)
        ctx = SimpleNamespace(broken=red, break_here=lambda: None, note=lambda text: None, expect=expect, target=MagicMock(), blocked=blocked)
        s = Scroll.__new__(Scroll)
        s.ctx, s.missed, s.expect = ctx, [] if red else None, expect
        ctx.fixture = lambda name: s
        s.open, s.picture, s.finish = (lambda **more: None), (lambda label: None), (lambda: None)
        s.view, s.keep, s.shown, self.hands = {}, (lambda label, image: None), 4, []

        def look():
            s.view = {"height": bar["height"], "activity": wrong.get("goes_to", bar["state"])}
            return s.view

        def hand(*steps):
            self.hands.append((bar["state"], *steps))
            if len(steps) > 1:
                bar["height"] = 1420

        def reach(s, state, shown):
            bar.update(state=state, height=720 if state == "waiting" else 1548)
            shown()
            self.assertEqual(s.shown, 4, "the fixture counts its pages with it")
        s.look, s.hand = look, hand

        def read(ctx, image, layout):
            state = wrong.get("says", bar["state"])
            words = scroll.STATES.get(state, state) + f" {wrong.get('height', bar['height']):,} px"
            return [{"text": "e " + words}, {"text": "Select Done to finish"}]
        with patch.object(scroll, "reach", reach), patch.object(scroll, "let_go"), patch("tools.lab.surface_driver.recipes.tray._ocr", read), \
                patch("tools.lab.surface_driver.recipes.tray._dark_on_light"), patch.object(scroll.time, "sleep"), \
                patch.object(Scroll, "buttons", return_value={"bar": (0, 0, 400, 50), "autoScroll": (200, 5, 60, 40)}), \
                patch.object(Scroll, "_on_picture", return_value=1):
            scroll.states(ctx)

    def test_right_words_and_heights_pass(self):
        self.run_it(False)
        self.assertEqual([state for state, *_ in self.hands], ["waiting", "paused"])      # the mouse is off the words there

    def test_one_letter_read_wrong_is_no_other_state(self):
        for says in ("Fo1lowing", "Folowing"):
            with self.assertRaisesRegex(RecipeFailed, "the bar reads Scroll the page"):
                self.run_it(False, says=says)
        s = SimpleNamespace(ctx=None, expect=lambda right, what, seen: self.assertTrue(right, seen))
        for state, line in (("following", "@ Fo1lowing 1,548 px"), ("resuming", "e Auto-scrollin a moment... 1,548 px"), ("lost", "Lost the paqe 1,548 px")):
            with patch.object(scroll, "bar_reads", return_value=[line, "Select Done to finish"]):
                self.assertEqual(scroll.names_state(s, state, None), 1548)

    def test_a_state_that_is_over_before_the_picture_is_not_judged(self):
        with self.assertRaisesRegex(RecipeBlocked, "left the state waiting"):
            self.run_it(False, goes_to="following")

    def test_the_pictures_of_the_other_checks_stay_as_they_were(self):
        s = MagicMock(shown=4, seen_to=0)
        s.state.return_value = {"y": 900, "max": 1000}
        scroll.reach(s, "following")
        s.picture.assert_called_once_with("the bar when following")
        self.assertEqual(s.shown, 4)

    def test_wrong_words_or_a_wrong_height_fail(self):
        for wrong, words in (({"says": "lost"}, "the bar reads Scroll the page"), ({"height": 999}, "the bar has the height so far"),
                             ({"height": 1548}, "the bar has the height so far")):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                self.run_it(False, **wrong)

    def test_each_state_and_the_height_are_broken_and_missed(self):
        with self.assertRaisesRegex(RecipeFailed, "^6 broken in turn, each one missed: the bar reads Scroll the page .*the bar has the height so far"):
            self.run_it(True)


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


class SavedDuringThisCapture(unittest.TestCase):
    """k72, 2026-12-22: two captures of one page were the same to the byte, and History still listed only the first."""

    def saved(self, *answers, said=()):
        from types import SimpleNamespace
        from tools.lab.surface_driver.api import RecipeFailed
        from tools.lab.surface_driver.fixtures.scroll import Scroll
        answers, written = list(answers), {"old": 77.0, "new": 101.0}

        def wait(test, what, timeout):
            while answers:
                if test():
                    return
            raise RecipeFailed(what)

        def expect(right, what, seen=""):
            if not right:
                raise RecipeFailed(f"{what} ({seen})")
        records = lambda: [{"id": path, "sha256": "same", "local": {"status": "saved", "path": path}} for path in answers.pop(0)]
        s = SimpleNamespace(view={"result": {"sha256": "same"}}, asked=100.0, expect=expect, describe=str, _fetched=lambda path: path, _refused=lambda: list(said),
                            ctx=SimpleNamespace(wait=wait, call=lambda *_: {"records": records()}),
                            scope=SimpleNamespace(json=lambda code: next(at for path, at in written.items() if repr(path) in code)))
        with patch('tools.lab.surface_driver.recipes.in_turn.found') as self.found:
            return Scroll.saved(s)

    def test_the_older_of_two_equal_pictures_is_not_taken(self):
        self.assertEqual(self.saved(["old"], ["new", "old"]), "new")
        self.assertEqual(self.found.call_args.kwargs["rows_of_history_with_it"], {"old": "written -23.0 s after this capture was asked for", "new": "written 1.0 s after this capture was asked for"})

    def test_a_driver_that_gives_up_says_so_itself(self):
        from tools.lab.surface_driver.api import DriverFailed
        from tools.lab.surface_driver.fixtures.scroll import Scroll

        def wait(*_, **_more):
            raise DriverFailed("recipe deadline exceeded")
        s = SimpleNamespace(view={"result": {"sha256": "same"}}, expect=lambda right, *_: self.assertTrue(right), describe=str, ctx=SimpleNamespace(wait=wait))
        with self.assertRaisesRegex(DriverFailed, "deadline"):
            Scroll.saved(s)

    def test_no_picture_of_this_capture_fails(self):
        with self.assertRaisesRegex(Exception, "saved during this capture .the one it has is 23 s older"):
            self.saved(["old"], ["old"])

    def test_why_putgd_did_not_save_it_is_told(self):
        """#3256: put.gd's own notice had said it all along: not enough free disk space."""
        with self.assertRaisesRegex(RecipeFailed, "saved during this capture .put.gd says disk_space_insufficient: Not enough"):
            self.saved([], said=["put.gd says disk_space_insufficient: Not enough free disk space."])
        full = {"code": "disk_space_insufficient", "message": "Not enough free disk space."}
        none = {"code": "", "message": ""}
        operations = [{"id": "other", "error": {"code": "cancelled"}, "items": []},
                      {"id": "mine", "error": none, "items": [{"error": full, "local": {"status": "failed", "error": full}}]}]
        s = SimpleNamespace(id="mine", ctx=SimpleNamespace(call=lambda *_: {"operations": operations}))
        self.assertEqual(Scroll._refused(s), ["put.gd says disk_space_insufficient: Not enough free disk space."])
        s.id = "gone"
        self.assertEqual(Scroll._refused(s), [])


class NothingOverTheRegion(unittest.TestCase):
    """d69, 2026-12-23: put.gd's notice "Scrolling capture incomplete" lay over the region, and only GNOME's were closed."""

    def look(self, rests, application="plasmashell"):
        """bar_gone() on a screen where a box lies over the region in the first looks. RESTS says for each clearing whether it goes."""
        from tools.lab.surface_driver.fixtures.scroll import BACKDROP, Scroll
        clock, rests, self.done, shown = [0.0], list(rests), [], [True]

        def image():
            screen = Image.new("RGB", (400, 300), BACKDROP)
            if shown[0]:
                screen.paste((200, 200, 200), (200, 100, 260, 140))
            return screen

        def clear(how):
            self.done.append(how)
            shown[0] = rests.pop(0)

        def expect(right, what, seen=""):
            if not right:
                raise RecipeFailed(f"{what} ({seen})")
        ctx = SimpleNamespace(profile={"session": "x11", "notifications": {"accessible": {"application": application}}},
                              target=SimpleNamespace(capture_image=image), clear_screen=lambda: clear("closed"),
                              click_drawn=lambda x, y, *_: self.done.append((x, y)))
        kind = type("OnThisScreen", (Scroll,), {"rect": [10, 10, 380, 200]})
        s = kind.__new__(kind)
        s.__dict__.update(ctx=ctx, origin=(0, 0), expect=expect, buttons=lambda: {"bar": (20, 240, 200, 40)},
                          state=lambda: {"size": (400, 300), "dpr": 1}, keep=lambda _label, image: self.done.append(image.getpixel((210, 110))))
        with patch("tools.lab.surface_driver.fixtures.scroll.time") as time, \
                patch("tools.lab.surface_driver.recipes.tray.no_banner", lambda _ctx: clear("x")):
            time.monotonic.side_effect = lambda: clock[0]
            time.sleep.side_effect = lambda s: clock.__setitem__(0, clock[0] + s)
            s.bar_gone(5)

    def test_a_notice_is_closed_and_the_pointer_comes_back(self):
        self.look([False])
        self.assertEqual(self.done, ["closed", (50, 260)])
        self.look([False], "gnome-shell")
        self.assertEqual(self.done, ["x", (50, 260)])

    def test_one_that_comes_late_is_closed_too(self):
        self.look([True, False])
        self.assertEqual(self.done, ["closed", (50, 260)] * 2)

    def test_what_is_no_notice_fails(self):
        with self.assertRaisesRegex(RecipeFailed, "off the screen .something is at 200,100"):
            self.look([True, True, True])
        self.assertEqual(self.done, ["closed", (50, 260)] * 2 + [(200, 200, 200)])      # and the picture it was seen on is kept


class OnAScaledDisplay(unittest.TestCase):
    """Mint, 2026-12-23: at 125% put.gd got the region in the page's px and laid its bar over the point where the hand was to go."""

    def page(self, session, dpr, picture=(1920, 1080), size=(1536, 864)):
        kind = type("OnThisScreen", (Scroll,), {"state": lambda _s: {"dpr": dpr, "size": size}})
        s = kind.__new__(kind)
        self.asked = []

        def call(method, options=None):
            self.asked.append((method, options))
            return {"available": True, "id": "one"}
        screen = Image.new("RGB", picture, scroll_fixture.BACKDROP)
        s.__dict__.update(spec=dict(left=200, top=60, width=800, height=520), origin=(0, 0), asks=lambda: None, until=lambda *_a: None, view={"state": "capturing"},
                          expect=lambda right, what, seen="": self.assertTrue(right, seen), buttons=lambda: {"bar": (200, 612, 593, 52)},
                          ctx=SimpleNamespace(profile={"session": session}, call=call, target=SimpleNamespace(capture_image=lambda: screen)))
        return s, screen

    def test_put_gd_gets_the_region_in_its_own_px(self):
        for session, dpr, region in (("x11", 2, [400, 120, 1600, 1040]), ("x11", 1.5, [300, 90, 1200, 780]), ("x11", 1, [200, 60, 800, 520]),
                                     ("wayland", 1.25, [200, 60, 800, 520]), ("wayland", 1, [200, 60, 800, 520])):
            with self.subTest(session=session, dpr=dpr):
                self.page(session, dpr)[0].begin()
                self.assertEqual(self.asked[1], ("scroll.prepare", {"rect": region, "driver": "user"}))

    def test_the_place_of_the_bar_on_a_picture(self):
        for session, dpr, picture, size, at in (("x11", 2, (1920, 1080), (1536, 864), (288, 798)), ("x11", 2, (3840, 2160), (1920, 1080), (460, 1276)),
                                                ("x11", 1, (1920, 1080), (1920, 1080), (230, 638)), ("wayland", 1.25, (1920, 1080), (1536, 864), (288, 798))):
            with self.subTest(session=session, dpr=dpr, picture=picture):
                self.assertEqual(self.page(session, dpr, picture, size)[0].beside_buttons(), at)

    def test_a_bar_that_stays_is_seen_there(self):
        s, screen = self.page("x11", 2)
        s.bar_gone(1)
        kept = []
        screen.paste((40, 40, 40), (850, 780, 950, 820))        # the bar's right end, 690 to 760 px of the page
        with patch.object(scroll_fixture, "time") as time, self.assertRaisesRegex(AssertionError, "something is at 850,780 to 950,820 px, by the bar"):
            time.monotonic.side_effect = range(100).__iter__().__next__
            s._no_banners = lambda: None
            s.ctx.click_drawn = lambda *_a: None
            s.keep = lambda _label, image: kept.append(image.getpixel((900, 800)))
            s.bar_gone(1)
        self.assertEqual(kept, [(40, 40, 40)])

    def test_both_places_are_named(self):
        s, screen = self.page("x11", 2)
        screen.paste((40, 40, 40), (240, 700, 1240, 860))
        s.keep, s._no_banners, s.ctx.click_drawn = (lambda *_a: None for _ in range(3))
        with patch.object(scroll_fixture, "time") as time, \
                self.assertRaisesRegex(AssertionError, "something is at 240,700 to 1240,740 px, by the region and at 240,750 to 1006,845 px, by the bar"):
            time.monotonic.side_effect = range(100).__iter__().__next__
            s.bar_gone(1)


class TheHandWaitsForThePage(unittest.TestCase):
    """The page is drawn every FRAME seconds, and what the wheel did since then shows at once."""
    NOTCH, REGION, END = 408, 780, 5220

    def scrolled(self, frame, says=True, sticks=False):
        """(the longest way between two pictures, the seconds it took) of a hand that scrolls to the end."""
        now, page = [0.0], dict(y=0, goal=0, wheels=0, next=frame, same=3, longest=0)

        def sleep(seconds):
            now[0] += seconds
            while page["next"] <= now[0]:
                page["next"] += frame
                moved = page["goal"] - page["y"]
                page.update(y=page["goal"], longest=max(page["longest"], moved), same=0 if moved else page["same"] + 1)

        def wheel(step):
            page.update(wheels=page["wheels"] + 1, same=0, goal=page["goal"] if sticks else min(self.END, page["goal"] + self.NOTCH))

        hand = scroll_host.Hand.__new__(scroll_host.Hand)
        hand.devices = SimpleNamespace(wheel=wheel)
        hand.halt, hand.away = lambda: False, []
        hand.state = lambda: {"y": page["y"], "max": self.END, "wheels": page["wheels"], "focus": True, **({"still": page["same"] > 2} if says else {})}
        with patch.object(scroll_host, "time", SimpleNamespace(time=lambda: now[0], sleep=sleep)):
            hand.scroll("end", scroll_fixture.BURSTS)
        self.assertEqual(page["y"], self.END)
        return page["longest"], now[0]

    def test_a_page_that_is_drawn_late_moves_one_notch_between_two_pictures(self):
        for frame in (.25, .39, .6):
            with self.subTest(frame):
                self.assertEqual(self.scrolled(frame)[0], self.NOTCH)
        # What went wrong on Debian: a hand that knows only that the wheel turned.
        self.assertGreater(self.scrolled(.6, says=False)[0], self.REGION)

    def test_a_desktop_that_draws_in_time_is_scrolled_as_fast_as_before(self):
        for frame in (1 / 60, 1 / 25):
            with self.subTest(frame):
                self.assertAlmostEqual(self.scrolled(frame)[1], self.scrolled(frame, says=False)[1], delta=.1)

    def test_a_page_that_does_not_move_is_still_reported(self):
        with self.assertRaisesRegex(scroll_host.Stuck, "did not move with the wheel"):
            self.scrolled(1 / 60, sticks=True)

    @unittest.skipUnless(shutil.which("node"), "no node here to run the page's own script")
    def test_the_page_says_when_it_stands_again(self):
        script = """const on={},frames=[];let out='';
globalThis.scrollY=0;globalThis.innerWidth=globalThis.innerHeight=9;globalThis.devicePixelRatio=1;globalThis.location={origin:''};
globalThis.document={documentElement:{style:{},scrollHeight:99},hasFocus:()=>true,readyState:'complete'};
globalThis.addEventListener=(n,f)=>on[n]=f;globalThis.setInterval=()=>0;globalThis.EventSource=class{};
globalThis.requestAnimationFrame=f=>frames.push(f);globalThis.fetch=(u,o)=>{out+=+JSON.parse(o.body).still;return Promise.resolve()};
SPY
const draw=()=>{const f=frames.splice(0);f.forEach(f=>f());last='';tell()};
last='';tell();on.wheel();draw();scrollY=5;on.scroll();draw();draw();scrollY=9;on.scroll();draw();draw();draw();draw();draw();
if(frames.length)out+=' it goes on drawing';console.log(out)""".replace("SPY", scroll_host.SPY)
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder, "page.js")
            file.write_text(script)
            done = subprocess.run(["node", str(file)], capture_output=True, text=True, timeout=20)
        # At rest; the wheel turned; moved, moved, moved again, and three drawings at the last place.
        self.assertEqual((done.stdout.strip(), done.stderr), ("100000011", ""))


class TheKeyboardGoesAwayForAMoment(unittest.TestCase):
    """NixOS, 2026-12-23 (#3433): the page had the keyboard again within a second, three runs of three."""

    def hand(self, gone, halted=False):
        """A hand whose page is without the keyboard for GONE seconds. Returns it, what it did and its clock."""
        now, did = [0.0], []
        hand = scroll_host.Hand.__new__(scroll_host.Hand)
        hand.away, hand.halt = [], lambda: halted
        hand.devices = SimpleNamespace(wheel=lambda step: did.append((step, now[0])), key=lambda name, down: did.append((name, now[0])))
        hand.state = lambda: {"focus": now[0] >= gone, "y": 0}
        clock = SimpleNamespace(time=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0] + s))
        return hand, did, patch.object(scroll_host, "time", clock)

    def test_the_hand_waits_for_it_and_says_how_long(self):
        for act in (lambda hand: hand.notch(-1), lambda hand: hand.key("down")):
            for gone, away in ((0, 0), (.8, 1), (1.9, 1)):
                hand, did, clock = self.hand(gone)
                with self.subTest(gone=gone), clock:
                    act(hand)
                    self.assertGreaterEqual(did[0][1], gone)        # nothing is sent while another window would get it
                    self.assertEqual(len(hand.away), away)
                    self.assertTrue(all(abs(seconds - gone) < .1 for seconds in hand.away))

    def test_a_page_that_stays_without_it_is_still_reported(self):
        for halted in (False, True):
            for act in (lambda hand: hand.notch(-1), lambda hand: hand.key("down")):
                hand, did, clock = self.hand(2.5, halted)
                if halted:
                    act = lambda hand: hand.notch(-1)
                with self.subTest(halted=halted), clock, self.assertRaisesRegex(scroll_host.Stuck, "lost the keyboard focus"):
                    act(hand)
                self.assertEqual(did, [])


class TheHandWaitsForThePointer(unittest.TestCase):
    """Debian's guest, 2026-12-23: the hand was sent to 140,370 and gave up at 196,450. The page told of each push late."""

    def to(self, late, start=(900, 200)):
        """The pushes it took a hand whose page tells LATE seconds later where the pointer is."""
        now, was, pushes = [0.0], [(0.0, *start)], []

        def push(x, y):
            pushes.append((x, y))
            was.append((now[0], was[-1][1] + x, was[-1][2] + y))
        hand = scroll_host.Hand.__new__(scroll_host.Hand)
        hand.devices, hand.halt = SimpleNamespace(rel=push), lambda: False
        hand.state = lambda: {"point": list(next(row for row in reversed(was) if row[0] <= max(0, now[0] - late))[1:])}
        with patch.object(scroll_host, "time", SimpleNamespace(time=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0] + s))):
            hand.to(140, 370)
        self.assertLessEqual(max(abs(was[-1][1] - 140), abs(was[-1][2] - 370)), 12)
        return pushes

    def test_it_arrives_however_late_the_page_tells(self):
        in_time = self.to(.02)
        for late in (.3, .7, 1.5):
            with self.subTest(late):
                self.assertLessEqual(len(self.to(late)), len(in_time) + 2)

    def test_a_pointer_that_left_a_silent_page_comes_in_again(self):
        """#3413: NixOS's page said nothing for some seconds. The hand pushed on, and the pointer went into the desktop's bar."""
        page, screen = (21, 51, 1899, 1059), (1919, 1079)
        for start, to in (((779, 398), (140, 370)), ((1793, 500), (1915, 500)), ((75, 931), (30, 430))):
            for silent in (0, 7, 15):
                now, at, told = [0.0], list(start), [list(start)]

                def push(x, y):
                    for axis, way in enumerate((x, y)):       # with the acceleration of a real pointer
                        at[axis] = max(0, min(screen[axis], at[axis] + way * (1.7 if abs(way) > 8 else 1)))
                    if now[0] >= silent and page[0] <= at[0] and page[1] <= at[1] <= page[3]:
                        told[0] = list(at)
                hand = scroll_host.Hand.__new__(scroll_host.Hand)
                hand.devices, hand.halt = SimpleNamespace(rel=push), lambda: False
                hand.state = lambda: {"point": told[0]}
                with self.subTest(to=to, silent=silent), patch.object(
                        scroll_host, "time", SimpleNamespace(time=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0] + s))):
                    hand.to(*to, near=3)
                    self.assertLessEqual(max(abs(at[0] - to[0]), abs(at[1] - to[1])), 3)

    def test_a_hand_that_is_told_to_stop_is_still_at_once(self):
        """put.gd ended the capture, or time is up: the driver waits 5 seconds for the hand and takes it away 3 seconds later."""
        for name, point in ("under another window", lambda now: None), ("beside the point", lambda now: [900, 200]), ("on its way", lambda now: [900 + now, 200]):
            for at in (.03, 2, 7.77):
                now, did = [0.0], []
                hand = scroll_host.Hand.__new__(scroll_host.Hand)
                hand.devices = SimpleNamespace(rel=lambda *_: did.append(now[0]), button=lambda *_: did.append("pressed"))
                hand.halt, hand.state = lambda: now[0] >= at, lambda: {"point": point(now[0])}
                with self.subTest(name, at=at), patch.object(
                        scroll_host, "time", SimpleNamespace(time=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0] + s))):
                    hand.drag([1915, 300], 2500)
                    self.assertNotIn("pressed", did)
                    self.assertLessEqual(max(did), at + .1)
                    self.assertLess(now[0], at + .2)

    def test_the_scrollbar_is_pulled_no_further_than_the_page_went(self):
        """#3413: on NixOS a page that is drawn late was pulled to and fro until the hand gave up."""
        for late in (.02, .15, .4):
            now, way, turns = [0.0], [(0.0, 700.0)], []

            def push(_x, y):
                turns.append(y)
                way.append((now[0], max(0, min(3280, way[-1][1] + y * 4000 / 1080))))
            hand = scroll_host.Hand.__new__(scroll_host.Hand)
            hand.devices = SimpleNamespace(rel=push, button=lambda *_: None)
            hand.to, hand.halt = lambda *_, **_more: None, lambda: False
            hand.state = lambda: {"y": next(y for at, y in reversed(way) if at <= max(0, now[0] - late)), "max": 2920, "size": [1920, 1080]}
            with self.subTest(late), patch.object(
                    scroll_host, "time", SimpleNamespace(time=lambda: now[0], sleep=lambda s: now.__setitem__(0, now[0] + s))):
                hand.drag([1915, 300], 2500)
                self.assertLess(abs(way[-1][1] - 2500), 60)
                self.assertTrue(all(y > 0 for y in turns), turns)
                self.assertGreater(way[1][1] - way[0][1], 720, "the first pull is still the jump that the check is about")

    def test_a_silent_page_is_given_up_and_says_how_long(self):
        hand = scroll_host.Hand.__new__(scroll_host.Hand)
        for silent in (4, 14):
            with tempfile.TemporaryDirectory() as folder:
                hand.folder = Path(folder)
                scroll_host.put(hand.folder / "state.json", {"point": None, "at": time.time() - silent})
                if silent == 4:
                    self.assertIsNone(hand.state()["point"])
                else:
                    with self.assertRaisesRegex(scroll_host.Stuck, "stopped answering: its last word is 14 s old"):
                        hand.state()


class ThePageIsSeen(unittest.TestCase):
    """The place of a page in a window, taken from pictures of the screen: Firefox's logo may lie over it at first, and a window slides in."""

    def found(self, *screens, colour=scroll_fixture.BACKDROP):
        clock, screens = [0.0], list(screens)

        def picture():
            at = screens.pop(0) if len(screens) > 1 else screens[0]
            image = Image.new("RGB", (400, 300), "white")
            if at:
                image.paste(colour, (*at, 390, 290))
            return image
        page = SimpleNamespace(SEEN=Scroll.SEEN, ctx=SimpleNamespace(target=SimpleNamespace(capture_image=picture)), state=lambda: {"dpr": 2})
        with patch.object(scroll_fixture.time, "monotonic", lambda: clock[0]), \
                patch.object(scroll_fixture.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s)):
            return Scroll._found(page)

    def test_the_logo_goes_and_the_window_comes_to_rest(self):
        self.assertEqual(self.found(*[None] * 30, (60, 80), (60, 40), (60, 32), (60, 32)), (30, 16))

    def test_a_monitor_that_shows_the_colour_a_little_differently(self):
        self.assertEqual(self.found((60, 32), (60, 32), colour=(193, 31, 159)), (30, 16))       # Debian's real desktop, 2026-12-23
        with self.assertRaisesRegex(RecipeBlocked, "not on the screen"):
            self.found((60, 32), colour=(255, 25, 80))        # one of the page's own rows

    def test_a_page_that_never_shows_or_never_rests_is_said(self):
        with self.assertRaisesRegex(RecipeBlocked, "not on the screen"):
            self.found(None)
        with self.assertRaisesRegex(RecipeBlocked, "does not come to rest"):
            self.found(*[(60 + n % 2, 32) for n in range(200)])


class OneProfileAtATime(unittest.TestCase):
    """#3256: the profiles of seven browsers lay in memory beside put.gd's data, until it had too little space to save a picture."""

    def test_the_browser_before_leaves_nothing(self):
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder, "bin", "firefox")
            program.parent.mkdir()
            program.write_text("#!/bin/sh\n")
            program.chmod(0o755)
            environment = {"PATH": f"{program.parent}:/usr/bin:/bin", "HOME": folder}
            left, later, stopped = lambda: [found.name for found in Path(folder).rglob("putgd-scroll-*")], [], []

            def python(code):
                return subprocess.run([sys.executable, "-c", code], env=environment, capture_output=True, text=True, check=True).stdout

            def stop(process):
                self.assertTrue(left() or process == "page1", "a browser that runs still needs its profile")
                stopped.append(process)
            scope = SimpleNamespace(root=folder, token="0123456789", python=python, json=lambda code: json.loads(python(code)), stop=stop,
                                    defer=lambda _label, function, **_more: later.append(function), launch=lambda _argv, name: name)
            s = Scroll.__new__(Scroll)
            s.scope, s.folder, s.windows, s.spec, s.shown, s.profile = scope, folder, [], {"left": 0, "top": 0, "width": 9, "height": 9}, 0, None
            s._soon = lambda *_wanted, **_more: {"url": "http://localhost"}
            with patch.object(scroll_fixture.time, "sleep"):
                for shown in (1, 2, 3):
                    s.show("firefox")
                    self.assertEqual(left(), [f"putgd-scroll-01234567-{shown}-firefox"])
            self.assertEqual(stopped, ["page1", "browser1", "page2", "browser2"])
            for function in later:
                function()
            self.assertEqual(left(), [])


class ABrowserThatEnds(unittest.TestCase):
    """#3414: on NixOS nothing came for 40 seconds, and the run didn't say why."""

    def soon(self, *ended, shows=None):
        clock, ended = [0.0], list(ended)
        s = SimpleNamespace(poll=lambda: {"state": {"ready": True} if shows is not None and clock[0] >= shows else None})
        with patch.object(scroll_fixture.time, "monotonic", lambda: clock[0]), \
                patch.object(scroll_fixture.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s)):
            try:
                return Scroll._soon(s, "state.json", 40, "the page never showed", ended=lambda: ended.pop(0) if len(ended) > 1 else ended[0]), clock[0]
            except RecipeBlocked as error:
                return str(error), clock[0]

    def test_its_last_words_are_told_at_once(self):
        said, after = self.soon(None, None, "chrome ended, it said: no libnspr4.so")
        self.assertEqual(said, "the page never showed: chrome ended, it said: no libnspr4.so")
        self.assertLess(after, 7)

    def test_a_browser_that_another_process_goes_on_with_may_show_its_page(self):
        self.assertEqual(self.soon("chrome ended without a word", shows=3)[0], {"ready": True})

    def test_one_that_runs_on_gets_its_time(self):
        said, after = self.soon(None)
        self.assertEqual(said, "the page never showed")
        self.assertGreater(after, 39)

    def test_what_is_read_on_the_machine(self):
        import json
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, "browser2.log").write_text("first\nerror while loading shared libraries: libnspr4.so\n\n")
            running = subprocess.Popen(["sleep", "20"])
            try:
                start = Path(f"/proc/{running.pid}/stat").read_text().split(") ", 1)[1].split()[19]
                s = SimpleNamespace(windows=[{"pid": running.pid, "start": start}], shown=2, app="chrome", scope=SimpleNamespace(
                    root=folder, json=lambda code: json.loads(subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=True).stdout)))
                self.assertIsNone(Scroll._page_ended(s))
            finally:
                running.kill()
                running.wait()
            self.assertEqual(Scroll._page_ended(s), "chrome ended, it said: error while loading shared libraries: libnspr4.so")
            Path(folder, "page2.log").write_text("ValueError: Namespace Gtk not available for version 4.0\n")
            s.app = "gtk"       # the long text's own window (#3435)
            self.assertEqual(Scroll._page_ended(s), "gtk ended, it said: ValueError: Namespace Gtk not available for version 4.0")


class ChromeOnNixOS(unittest.TestCase):
    """NixOS needs Chromium. A lab container can use it when Chrome is missing."""

    def starts(self, asked, nixos, *installed, container=False):
        import json
        with tempfile.TemporaryDirectory() as folder:
            (programs := Path(folder, "bin")).mkdir()
            for name in installed:
                (programs / name).write_text("#!/bin/sh\n")
                (programs / name).chmod(0o755)
            if nixos:
                Path(folder, "NIXOS").touch()
            if container:
                Path(folder, "session.env").touch()

            def on_the_desktop(code):
                self.assertIn("'/etc/NIXOS'", code)
                code = code.replace("'/etc/NIXOS'", repr(folder + "/NIXOS"))
                code = code.replace("'/etc/lab/session.env'", repr(folder + "/session.env"))
                return json.loads(subprocess.run([sys.executable, "-c", code], env={"PATH": str(programs), "HOME": folder},
                                                 capture_output=True, text=True, check=True).stdout)
            scope = SimpleNamespace(root=folder, token="0123456789", json=on_the_desktop, defer=lambda *a, **k: None, launch=lambda argv, name: argv)
            self.said = []
            s = SimpleNamespace(scope=scope, ctx=SimpleNamespace(note=self.said.append), shown=1, spec={}, app=None, _native=lambda argv: argv, _drop_profile=lambda: None)
            try:
                command = Scroll._browser(s, asked, "http://127.0.0.1/")
            except RecipeBlocked as error:
                return str(error)
            return s.app, Path(command[0]).name

    def test_container_prefers_chrome_and_can_use_chromium(self):
        self.assertEqual(self.starts("chrome", False, "chromium", container=True), ("chromium", "chromium"))
        self.assertEqual(self.starts("chrome", False, "chromium", "google-chrome", container=True), ("chrome", "google-chrome"))

    def test_nixos_uses_chromium_even_outside_the_lab(self):
        self.assertEqual(self.starts("chrome", True, "chromium", "firefox"), ("chromium", "chromium"))
        self.assertIn("Chromium shows the page in Chrome's place", " ".join(self.said))
        self.assertEqual(self.starts("chromium", True, "chromium"), ("chromium", "chromium"))
        self.assertEqual(self.said, [])
        self.assertEqual(self.starts("chrome", False, "chromium", "firefox"), "chrome is not installed on this desktop")
        self.assertEqual(self.starts("chrome", False, "chromium", "google-chrome"), ("chrome", "google-chrome"))
        self.assertEqual(self.said, [])


class PutgdOnItsOwn(unittest.TestCase):
    """Debian, 2026-12-22: Done was pressed while put.gd was finding its way back, and its own word for a page end was called wrong."""
    BACK = {"state": "capturing", "activity": "lost", "driver": "putgd", "paused": False}
    END = {"state": "done", "endReason": "done", "scrolledBy": "putgd", "result": {"reachedEnd": True, "endedLost": False, "framesSkipped": 23}}

    def watched(self, *views):
        """by_itself() with one view a second, the last one for good; and the seconds it took."""
        clock = [0.0]
        s = SimpleNamespace(look=lambda: views[min(int(clock[0]), len(views) - 1)], poll=lambda: {"state": {"y": 0}}, ctx=MagicMock())
        with patch.object(scroll_fixture.time, "monotonic", lambda: clock[0]), \
                patch.object(scroll_fixture.time, "sleep", lambda seconds: clock.__setitem__(0, clock[0] + seconds)):
            return Scroll.by_itself(s), clock[0]

    def test_its_way_back_may_take_longer_than_two_seconds(self):
        self.assertEqual(self.watched(*[self.BACK] * 6, self.END)[0], self.END)

    def test_a_way_back_that_leads_nowhere_ends(self):
        view, after = self.watched(self.BACK)
        self.assertEqual(view, self.BACK)
        self.assertLess(after, 32)

    def test_once_it_waits_for_the_person_nobody_waits_for_it(self):
        for more in ({"activity": "paused"}, {"paused": True, "pausedBy": "lost"}, {"driver": "user"}):
            self.assertLess(self.watched({**self.BACK, **more})[1], 3)

    def outcome(self, view, *, problems=()):
        s = MagicMock(view=view)
        s._end_after_skipped = lambda: Scroll._end_after_skipped(s)
        s.finish.side_effect = lambda: setattr(s, "view", self.END)
        s.rows.return_value.problems = list(problems)
        return Scroll.whole_page(s, "putgd"), s

    def test_a_page_end_after_frames_left_out_is_a_page_end(self):
        self.assertEqual(self.outcome(self.END)[0], "")
        self.assertEqual(self.outcome({**self.END, "endReason": "end_of_content"})[0], "")

    def test_the_picture_is_judged_all_the_same(self):
        self.assertEqual(self.outcome(self.END, problems=["rows 5-9 are missing"])[0], "rows 5-9 are missing")

    def test_any_other_done_is_none(self):
        for more in ({"reachedEnd": False}, {"endedLost": True}, {"framesSkipped": 0}):
            self.assertIn("endReason is done", self.outcome({**self.END, "result": {**self.END["result"], **more}})[0])

    def test_a_capture_the_check_had_to_end_did_not_come_to_the_end(self):
        said, s = self.outcome(self.BACK)
        self.assertIn("endReason is done instead of end_of_content", said)
        s.picture.assert_called_once_with("where put.gd stopped")


class NoticesOnGnome(unittest.TestCase):
    """The lab's GNOME guests show no banners: put.gd's own never came, and Ubuntu's word about the disk was taken for it (2026-12-23)."""

    def test_banners_are_on_before_the_page_opens_and_go_back_after_the_check(self):
        class Opened(Exception):
            pass
        state, later, ctx = {"banners": "false"}, [], MagicMock()

        def shell(command, cleanup=False):
            if " set " in command:
                state["banners"] = command.split()[-1]
            return {"returncode": 0, "stdout": state["banners"] + "\n"}

        def opens(*_args, **_look):
            self.assertEqual(state["banners"], "true")
            raise Opened
        ctx.shell.side_effect = shell
        fixture = ctx.fixture.return_value
        fixture.scope.defer.side_effect = lambda _name, undo: later.append(undo)
        fixture.open.side_effect = opens
        with self.assertRaises(Opened):
            scroll.no_notices(ctx)
        for undo in later:
            undo()
        self.assertEqual(state["banners"], "false")


class NoticeDesk:
    """A desktop with a clock of its own. put.gd says that its capture stopped and that the picture is saved; its next capture takes both back.

    KIND: "all" shows every banner at once and says when one runs out (Plasma). "queue" shows one at a time, and nobody is told that one
    ran out (GNOME, Cinnamon); there a banner stays for as long as the pointer rests on it, if it HOLDS. "card" answers a call at once and
    leaves the card where it is (quickshell).
    TAKES: how long after it was asked for the capture put.gd takes its own back, or None. FORGETS: the title of one it never takes back.
    SAVED: when "Saved locally" comes. BUSY: how long the check needs before it asks for the capture. LIVES: how long a banner of that title stays.
    DEAF: put.gd hasn't heard that a banner ran out. PREMATURE: put.gd asked for them before the capture, to no effect. SPECK: a dot on the page.
    OTHER: what another program's banner says that comes right after put.gd's first and stays: beside it, or in the queue behind it.
    LATER: what the reader makes of the banners that are still there 5 s after the capture was asked for.
    """

    def __init__(self, title="", *, kind="all", before=False, closes=True, sends=True, takes=.1, forgets=None, life=8.0, lives=None, saved=0.0, busy=0.0,
                 slow=.6, holds=True, caller=":1.42", deaf=False, premature=False, speck=False, red=False, other=None, later=None):
        self.now, self.rows, self.up, self.waiting, self.later, self.ids, self.next, self.pointer = 100.0, [], [], [], [], {}, 0, None
        self.title, self.kind, self.closes, self.sends, self.takes, self.forgets, self.life = title, kind, closes, sends, takes, forgets, life
        self.lives, self.before, self.saved, self.busy, self.slow, self.holds, self.caller = lives or {}, before, saved, busy, slow, holds, caller
        self.proved, self.settled, self.running, self.spoilt = [], 0, [], False
        self.deaf, self.premature, self.speck, self.other, self.reread = deaf, premature, speck, other, later
        self.page = page(range(21), Layout(1000)).crop((0, 0, 1000, 840))
        self.ctx = SimpleNamespace(
            profile={"desktop": "a-desktop", "notifications": {"accessible": {"application": "cinnamon*" if kind == "queue" else "plasmashell*"}}},
            recipe=SimpleNamespace(red=scroll.notices_stay if red else None), broken=red, notifications=self.monitor, wait=self.wait, expect=self.expect,
            blocked=self.blocked, click_drawn=self.point, shell=lambda *_a, **_k: {"returncode": 0}, break_here=self.break_here)
        scope = SimpleNamespace(root="/run", launch=self.launch, stop=self.stop)
        s = self.s = Scroll.__new__(Scroll)
        s.__dict__.update(ctx=self.ctx, scope=scope, missed=None, id=None, spec={"left": 90, "top": 55, "width": 1000, "height": 840}, origin=(0, 0),
                          mouse=None, state=lambda: {"dpr": 1}, open=lambda *_a, **_k: None, on_screen=self.on_screen, layout=lambda: Layout(1000),
                          settle=self.settle, _no_banners=self.close, begin=self.begin, by_itself=lambda: None, expect_end=self.ended,
                          page=lambda *_a, **_k: None, picture=lambda _label: self.sleep(.5), hand=self.scrolls, finish=lambda *_a: None,
                          expect_rows=lambda: self.expect(not self.spoilt, "the saved picture is right"),
                          expect=lambda right, what, seen="": self.expect(right, what + ": " + seen if not right else what))
        self.ctx.fixture = lambda _name: s

    def sleep(self, seconds):
        """Time passes, in small steps, and what is due happens."""
        until = self.now + seconds
        while self.now < until - 1e-9:
            self.now = min(until, self.now + .05)
            for due in [due for due in self.later if due[0] <= self.now]:
                self.later.remove(due)
                due[1]()
            for one in list(self.up):
                held = self.holds and self.kind == "queue" and self.pointer and 600 <= self.pointer[0] < 960 and 20 <= self.pointer[1] < 100
                if not held and self.now - one["shown"] > one["life"]:
                    self.up.remove(one)
                    self.next = self.now + .3
                    if self.kind != "queue":
                        self.closed(one, 1)
            if self.waiting and (self.kind != "queue" or not self.up and self.now >= self.next):
                one = self.waiting.pop(0)
                one["shown"] = self.now
                self.up.append(one)

    def monitor(self):
        """The bus monitor keeps a message back for a moment."""
        self.sleep(.02)
        seen = self.now - .05
        return [{**row, "closed": row["closed"] if row["closed"] and row["closed"]["at"] <= seen else None,
                 "close_calls": [call for call in row["close_calls"] if call["at"] <= seen]} for row in self.rows if row["at"] <= seen]

    def closed(self, one, why):
        if one["row"] and not one["row"]["closed"]:
            one["row"]["closed"] = {"reason": why, "at": self.now}

    def notify(self, title, *, own=True):
        number = len(self.ids) + 1
        row = {"id": number, "summary": title, "body": "Stopped at 2,000 px. The page continues below.", "at": self.now, "sender": ":1.42",
               "closed": None, "close_calls": []} if own else None
        if own and self.sends:
            self.rows.append(row)
        self.ids[number] = one = {"id": number, "title": title, "life": self.lives.get(title, self.life) if own else 1e9, "row": row}
        self.waiting.append(one)
        return one

    def take(self, one, caller=None):
        """CloseNotification: it takes a banner away, or one that is still to come, and is answered with 3 also long after its time."""
        if caller:
            one["row"]["close_calls"].append({"sender": caller, "at": self.now})
        self.closed(one, 3)
        if self.kind != "card" or not caller:
            self.up = [other for other in self.up if other is not one]
            self.waiting = [other for other in self.waiting if other is not one]

    def take_own(self):
        """put.gd asks for every one it still takes for open: it is told of a time that was up only where the desktop says so."""
        for one in list(self.ids.values()):
            if one["row"] and (self.deaf or not one["row"]["closed"]) and one["title"] != self.forgets:
                self.take(one, self.caller)

    def launch(self, argv, *, name):
        """The sender of the test's own notifications. The bus monitor knows nothing of it."""
        compile(argv[2], name, "exec")
        self.running.append([self.notify(title, own=False) for title in ("Scrolling capture stopped", "Saved locally")])
        return len(self.running) - 1

    def stop(self, which):
        for one in self.running[which]:
            self.take(one)
        self.running[which] = []

    def expect(self, right, what):
        if not right:
            raise RecipeFailed(what)
        self.proved.append(what)

    def blocked(self, why):
        raise RecipeBlocked(why)

    def wait(self, predicate, what, timeout=10, interval=.2):
        until = self.now + timeout
        while not (value := predicate()):
            if self.now >= until:
                raise RecipeFailed("timeout: " + what)
            self.sleep(interval)
        return value

    def close(self):
        self.before = self.before and not self.closes

    def settle(self):
        self.settled, self.pointer = self.settled + 1, None

    def break_here(self):
        self.sleep(self.busy)
        for row in self.rows if self.premature else ():
            row["close_calls"].append({"sender": self.caller, "at": self.now})
        if self.ctx.recipe.red:
            scroll.notices_stay(self.ctx)

    def point(self, x, y, _head, _drawn, button="left"):
        """The driver's own pointer. It looks at the screen first."""
        assert button is None
        self.sleep(self.slow)
        self.pointer = (x - 90, y - 55)

    def scrolls(self, *_steps):
        """The page is scrolled, and what lies over it by now is in the saved picture."""
        self.spoilt = bool(self.up)

    def begin(self, driver, **_more):
        self.sleep(.3)          # it asks put.gd first what it is able to do
        self.s.id, self.s.asked = "a capture", self.now
        if driver == "user" and self.takes is not None:
            self.later.append((self.now + self.takes, self.take_own))
        self.sleep(.4)

    def ended(self, endReason, **_more):
        if endReason == "height_cap":
            self.notify("Scrolling capture stopped")
            if self.other:
                self.notify(self.other, own=False)
            self.later.append((self.now + self.saved, lambda: self.notify("Saved locally")))
            self.sleep(.1)

    def on_screen(self):
        self.sleep(.2)
        screen = self.page.copy()
        for place, one in enumerate(self.up):
            screen.paste((40, 40, 40), (600, 20 + 100 * place, 960, 100 + 100 * place))
            screen.paste((200, 10, one["id"]), (610, 30 + 100 * place, 620, 40 + 100 * place))      # which one it is, for the reader below
            body = one["row"]["body"] if one["row"] else ""
            ImageDraw.Draw(screen).text((630, 30 + 100 * place), one["title"] + "\n" + body, fill="white")
        if self.before:
            screen.paste((40, 40, 40), (600, 20, 960, 100))
        if self.speck:
            screen.paste((0, 0, 0), (560, 700, 566, 706))
        if self.pointer:
            screen.paste((0, 0, 0), (*self.pointer, self.pointer[0] + 14, self.pointer[1] + 20))
        return screen

    def run(self):
        """The whole check. What the reader sees of a banner is its title, or this desktop's TITLE."""
        over = self.s.card_over

        def card_over(plain):
            card = over(plain)
            if card is not None:
                card.info["before"] = self.s.id is None
            return card
        self.s.card_over = card_over

        def read(_ctx, card, _layout):
            if self.reread is not None and not card.info["before"]:
                return [{"text": self.reread}]
            shown = {pixel[2] for _count, pixel in card.getcolors(1 << 20) if pixel[:2] == (200, 10)}
            return [{"text": self.title or self.ids[one]["title"]} for one in sorted(shown)]
        with patch.object(scroll, "time") as clock, patch("tools.lab.surface_driver.recipes.outcomes._show_banners"), \
                patch("tools.lab.surface_driver.recipes.tray._ocr", read):
            clock.monotonic.side_effect = lambda: self.now
            clock.sleep.side_effect = self.sleep
            scroll.no_notices.__wrapped__(self.ctx)
        return self


class WhoseNotice(unittest.TestCase):
    """The check of put.gd's notifications over a page: whose banner it is, and that put.gd itself takes back every one of its own (Neon on #3601)."""
    PASSED = "the capture takes put.gd's notification off the page"
    SAID = "Scrolling capture stopped", "Saved locally"

    def fails(self, why, **desk):
        with self.assertRaisesRegex(RecipeFailed, self.PASSED + ": .*" + why):
            NoticeDesk(**desk).run()

    def couldnt_run(self, why, *title, **desk):
        with self.assertRaisesRegex(RecipeBlocked, why):
            NoticeDesk(*title, **desk).run()

    def test_put_gd_takes_back_every_one_of_its_own(self):
        for desk in ({}, {"kind": "queue", "life": 4.0}, {"title": "Scrolling capture stoppcd | Stopped at 2,000 px"},
                     {"title": "Stopped at 2,000 px. The page continues below."}):      # Mint's guest: only the body was read
            with self.subTest(desk):
                self.assertIn(self.PASSED, NoticeDesk(**desk).run().proved)

    def test_no_time_limit_decides(self):
        # Mint, 2026-12-23: the capture was asked for after 7 s, and two banners in a row are there for 8.4 s. Under the pointer one stays.
        for busy in 3.0, 9.0, 60.0:
            with self.subTest(busy=busy):
                self.assertIn(self.PASSED, NoticeDesk(kind="queue", life=4.0, busy=busy, takes=3.0).run().proved)
        self.assertIn(self.PASSED, NoticeDesk(kind="queue", life=2.0, slow=1.9).run().proved)       # "Saved locally" is in its place by then

    def test_a_only_the_first_is_taken_back_and_the_second_runs_out(self):
        for life in 2.5, 8.0, 60.0:
            with self.subTest(life=life):
                self.fails("Saved locally", forgets="Saved locally", lives={"Saved locally": life})
        self.fails("Saved locally", kind="queue", life=1.0, forgets="Saved locally")

    def test_b_the_first_has_run_out_and_the_second_is_taken_back(self):
        desk = NoticeDesk(lives={"Scrolling capture stopped": 2.0}, busy=3.0).run()
        self.assertIn(self.PASSED, desk.proved)
        self.assertEqual([row["closed"]["reason"] for row in desk.rows], [1, 3])

    def test_c_a_call_after_the_banner_has_gone_does_not_pass(self):
        said = set()
        for busy in range(6, 22, 2):
            for desk in {"life": 3.0}, {"kind": "queue", "life": 3.0, "holds": False, "saved": 1000.0}:
                with self.subTest(busy=busy / 10, **desk), self.assertRaises((RecipeBlocked, RecipeFailed)) as why:
                    NoticeDesk(busy=busy / 10, takes=3.5, **desk).run()
                said.add(re.search("gone before the capture|its time was up|asked the desktop for nothing", str(why.exception)).group())
        self.assertEqual(len(said), 3, said)

    def test_c_a_banner_gone_before_the_capture_is_asked_for(self):
        # put.gd's late call is still answered with 3, although nothing was on the screen any more.
        self.couldnt_run("gone before the capture", kind="queue", life=2.0, holds=False, busy=10.0)
        self.couldnt_run("gone before the capture", life=2.0, busy=10.0)

    def test_c_a_call_right_after_the_banner_ran_out(self):
        late = 0
        for busy in range(12, 20):
            desk = NoticeDesk(life=3.0, deaf=True, takes=.35, busy=busy / 10)
            try:
                desk.run()
            except RecipeBlocked:
                pass
            else:
                self.assertTrue(all(row["close_calls"][0]["at"] <= row["closed"]["at"] for row in desk.rows), busy)
            late += any(row["close_calls"] and row["close_calls"][0]["at"] > row["closed"]["at"] for row in desk.rows)
        self.assertGreater(late, 0)

    def test_c_one_of_two_runs_out_just_before_the_call(self):
        self.couldnt_run("its time was up", lives={"Saved locally": 2.0}, takes=1.5, busy=.3)

    def test_d_one_that_put_gd_sent_later_counts_as_well(self):
        for saved in 1.0, 1.4, 1.8, 2.2:
            with self.subTest(saved=saved):
                self.fails("Saved locally", saved=saved, forgets="Saved locally", lives={"Saved locally": 3.5})
                self.assertIn(self.PASSED, NoticeDesk(saved=saved, takes=1.0).run().proved)

    def test_e_the_monitor_gets_a_moment(self):
        for takes in .35, .4, .55, .6, .65:
            with self.subTest(takes=takes):
                self.assertIn(self.PASSED, NoticeDesk(takes=takes).run().proved)

    def test_put_gd_that_asks_for_nothing_fails(self):
        for kind in "all", "queue", "card":
            for life in 3.0, 60.0:
                with self.subTest(kind, life=life):
                    self.fails("", kind=kind, life=life, takes=None)
        self.fails("asked the desktop for nothing", takes=None, premature=True)

    def test_a_card_that_stays_after_the_answer_fails(self):
        self.fails("still there", kind="card", life=60.0)

    def test_the_pointer_is_no_part_of_a_banner(self):
        self.assertIn(self.PASSED, NoticeDesk(kind="queue", life=4.0, speck=True).run().proved)

    def test_a_call_under_another_name_is_said(self):
        self.couldnt_run("a-desktop.*another program", caller=":1.7")

    def test_another_programs_banner_is_not_taken_for_it(self):
        for title in "Low Disk Space on Filesystem root", "Scrolling capture incomplete", "Saved to Downloads":
            with self.subTest(title):
                self.couldnt_run(r"not what put.gd sent \(Scrolling capture stopped, Saved locally\)$", title)
        self.couldnt_run(r"not what put.gd sent \(Scrolling capture stopped\)$", "Saved locally", saved=1000.0)

    def test_another_programs_banner_that_stays_is_not_put_gds_fault(self):
        """It lies beside put.gd's, or comes up when put.gd's is gone. What it says is somebody's own and is told to nobody."""
        for kind in "all", "queue":
            with self.subTest(kind), self.assertRaisesRegex(RecipeBlocked, "5 s after the capture began something covers the page") as why:
                NoticeDesk(kind=kind, other="Anna: see you at eight").run()
            self.assertNotRegex(str(why.exception), "Anna|eight")

    def test_put_gds_banner_that_stays_is_known_by_its_place_and_look(self):
        """What is read of it the second time takes nothing back."""
        for later in "", "Sto", "Anna: see you at eight":
            with self.subTest(later):
                self.fails("still there", kind="card", life=60.0, later=later)

    def test_put_gds_banner_that_is_read_only_after_five_seconds_fails(self):
        """It lay there from the beginning, although the first picture of it let nobody read a word."""
        self.fails("still there", title="-", kind="card", life=60.0, later="Scrolling capture stopped")
        self.fails("asked the desktop for nothing", title="-", takes=None, life=60.0, later="Scrolling capture stopped")
        self.couldnt_run("not what put.gd sent", title="-", takes=None, life=60.0, later="Anna: see you at eight")

    def test_a_banner_that_nobody_can_read_after_five_seconds_is_said(self):
        self.couldnt_run("could not be read as put.gd's: the pictures show what it is$", title="-", kind="card", life=60.0)

    def test_a_banner_is_known_by_what_put_gd_sent(self):
        """The region's edge can cut its title off, and a letter can be read wrong."""
        for read in ("Stopped at 2,000 px. The page continues below.", "2.000 px. The page contlnues below", "Scrolllng capture stopped", "Saved local1y"):
            with self.subTest(read):
                self.fails("still there", title=read, kind="card", life=60.0)
                self.fails("asked the desktop for nothing", title=read, takes=None, life=60.0)
        for read in ("The page you sent", "below", "Saved", "Capture the flag: scrolling team", "He stopped at the shop", ""):
            with self.subTest(read):
                self.couldnt_run("not what put.gd sent", title=read or "-", takes=None, life=60.0)

    def test_the_page_is_free_for_a_whole_second_also_when_put_gd_was_late(self):
        self.assertIn(self.PASSED, NoticeDesk(takes=4.5, life=60.0).run().proved)
        self.fails("Saved locally", takes=4.5, life=60.0, saved=7.2, forgets="Saved locally")
        self.fails("still there", takes=4.5, life=60.0, saved=7.0, forgets="Saved locally")     # it comes up in the last moment

    def test_one_letter(self):
        for read, near in {"locally": True, "local1y": True, "locall": True, "locallyy": True, "ocally": True, "local": False, "l0cal1y": False}.items():
            with self.subTest(read):
                self.assertEqual(scroll.one_letter_off("locally", read), near)

    def test_put_gds_own_fault_is_seen_beside_another_programs_banner(self):
        self.fails("still there", kind="card", life=60.0, other="Anna: see you at eight")
        for kind in "all", "queue":
            with self.subTest(kind):
                self.fails("asked the desktop for nothing", kind=kind, life=60.0, takes=None, other="Anna: see you at eight")

    def test_a_banner_without_a_word_from_put_gd_fails(self):
        with self.assertRaisesRegex(RecipeFailed, "desktop notification: Scrolling capture stopped"):
            NoticeDesk(sends=False).run()

    def test_a_banner_from_before_is_closed_first(self):
        desk = NoticeDesk(before=True).run()
        self.assertFalse(desk.before)
        self.assertEqual(desk.settled, 1)
        self.couldnt_run("something lies over the page before put.gd has sent", before=True, closes=False)

    def test_the_failure_on_purpose(self):
        for kind in "all", "queue":
            desk = NoticeDesk(kind=kind, life=4.0, red=True)
            with self.subTest(kind):
                with self.assertRaisesRegex(RecipeFailed, "2 broken in turn, each one missed: the saved picture is right; " + self.PASSED):
                    desk.run()
                self.assertEqual(desk.running, [[]], "the test's own notifications are closed")

    def test_the_tests_own_sender_closes_what_it_sent(self):
        """GNOME lets nobody else close them. It is stopped with SIGTERM, also when the run breaks off."""
        said, stopped = [], []

        class Bus:
            def Notify(self, app, _replaces, _icon, title, _body, _actions, hints, timeout):
                said.append((app, title, hints["urgency"], timeout))
                return 40 + len(said)

            def CloseNotification(self, number):
                said.append(number)
        dbus = SimpleNamespace(SessionBus=lambda: SimpleNamespace(get_object=lambda *_: None), Interface=lambda *_: Bus(), UInt32=int, Byte=int,
                               Array=lambda value, signature: value, Dictionary=lambda value, signature: value)
        clock = SimpleNamespace(sleep=lambda _seconds: stopped[0](15, None))
        signals = SimpleNamespace(SIGTERM=15, signal=lambda _which, what: stopped.append(what))
        with tempfile.TemporaryDirectory() as folder, patch.dict(sys.modules, {"dbus": dbus, "time": clock, "signal": signals}), \
                patch.object(sys, "argv", ["-c", folder + "/sent"]), self.assertRaises(SystemExit):
            exec(compile(scroll.ANOTHER_PROGRAM, "sender", "exec"), {})
        self.assertEqual(said, [("Another program", title, 2, 0) for title in self.SAID] + [41, 42])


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



class StoppedItself(unittest.TestCase):
    """2026-12-23: auto-scroll waited for the person although no mouse had moved, and the check names the issue."""
    STEP = "2026-12-22T23:51:09.649 scroll step: 1 notches at 48,671"
    BACK = "2026-12-22T23:51:09.695 scroll inject: t=21198 pointer 16,744 sent"
    PAUSED = "2026-12-22T23:51:09.695 scroll: auto-scroll paused by pointer at t=21198"

    def issue(self, *log, activity="paused"):
        return scroll_fixture.stopped_itself(list(log), {"activity": activity}, [200, 120, 1000, 720])

    def test_gnome_reports_put_gds_own_way_back(self):
        for why in ("on the watch", "moved with nothing sent"):
            seen = "2026-12-22T23:51:09.695 scroll: pointer at 248,791 on the watch (%s)" % why
            self.assertEqual(self.issue(self.STEP, self.BACK, seen, self.PAUSED), 3338)
            self.assertIsNone(self.issue(self.STEP, self.BACK, seen, self.PAUSED, activity="lost"))

    def test_a_hand_is_a_hand(self):
        self.assertIsNone(self.issue(self.STEP, self.BACK, "2026-12-22T23:51:09.695 scroll: pointer at 338,831 on the watch (on the watch)", self.PAUSED))
        self.assertIsNone(self.issue(self.STEP, self.BACK, self.PAUSED))
        self.assertIsNone(self.issue())
        self.assertIsNone(scroll_fixture.stopped_itself([self.PAUSED], None, [0, 0, 1, 1]))

    def test_a_page_without_the_keyboard_says_who_has_it(self):
        for session, active, words in (("wayland", "putgd-ui", "the active window now: putgd-ui; the page has the keyboard again"),
                                       ("x11", None, "the active window now: none that the desktop names; the page still doesn't have it")):
            notes, windows = [], [{"title": "page", "name": "page", "focus": False, "states": {}}]
            if active:
                windows.append({"title": active, "name": active, "focus": True, "states": {"active": True}})
            ctx = SimpleNamespace(profile={"session": session, "compositor": {}}, note=notes.append, windows=lambda query: windows,
                                  _probe=lambda method, query: {"windows": windows})
            page = SimpleNamespace(ctx=ctx, state=lambda: {"focus": bool(active)})
            with patch.object(scroll_fixture.time, "sleep"):
                Scroll._who_has_it(page)
            self.assertEqual(notes, [words])

    def test_hyprlands_late_answer(self):
        self.assertEqual(self.issue(self.STEP, "2026-12-23T01:40:31.149 scroll: auto-scroll handed the wheel back (pointer_unavailable)"), 3110)
        self.assertIsNone(self.issue("2026-12-23T01:40:31.149 scroll: auto-scroll handed the wheel back (pointer_unavailable)", self.STEP, self.PAUSED))


if __name__ == "__main__":
    unittest.main()
