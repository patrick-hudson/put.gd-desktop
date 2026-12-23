#!/usr/bin/env python3
"""The scrolling checks' reader: a right picture passes, and each way a capture goes wrong is named."""
from __future__ import annotations

import json
from pathlib import Path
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

from PIL import Image  # noqa: E402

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
                          state=lambda: {"size": (400, 300), "dpr": 1})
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
        self.assertEqual(self.done, ["closed", (50, 260)] * 2)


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
        screen.paste((40, 40, 40), (850, 780, 950, 820))        # the bar's right end, 690 to 760 px of the page
        with patch.object(scroll_fixture, "time") as time, self.assertRaisesRegex(AssertionError, "something is at 850,780 to 950,820 px, by the bar"):
            time.monotonic.side_effect = range(100).__iter__().__next__
            s._no_banners = lambda: None
            s.ctx.click_drawn = lambda *_a: None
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
    """Google's package doesn't start there. The lab brings Chromium, and only there may it take Chrome's place."""

    def starts(self, asked, nixos, *installed):
        import json
        with tempfile.TemporaryDirectory() as folder:
            (programs := Path(folder, "bin")).mkdir()
            for name in installed:
                (programs / name).write_text("#!/bin/sh\n")
                (programs / name).chmod(0o755)
            if nixos:
                Path(folder, "NIXOS").touch()

            def on_the_desktop(code):
                self.assertIn("'/etc/NIXOS'", code)
                code = code.replace("'/etc/NIXOS'", repr(folder + "/NIXOS"))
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

    def test_only_there_chromium_is_taken(self):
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
