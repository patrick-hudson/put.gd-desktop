"""Scrolling capture of a page this run opened, judged by the image put.gd saved."""
from __future__ import annotations

import json
import time

from tools.lab.surface_driver.api import RecipeFailed, recipe
from tools.lab.surface_driver.fixtures.scroll import BURSTS

HANDS = {"by hand": "user", "auto-scroll": "putgd"}


def drop_rows(ctx):
    """The page itself loses three rows, just below what was on the screen so far."""
    s = ctx.fixture("scroll")
    first = round((s.state()["high"] + s.spec["height"]) / s.state().get("row", 40)) + 5
    s.page("drop", rows=[first, first + 1, first + 2])
    time.sleep(2)   # a browser that also serves the desktop's accessibility redraws late after a change


def repeat_rows(ctx):
    """The page itself shows four rows twice."""
    ctx.fixture("scroll").page("repeat", rows=[41, 42, 43, 44])


def cover_header(ctx):
    """Something hides the page's fixed header."""
    ctx.fixture("scroll").page("cover", rect=[200, 120, 1000, 40])


def cut_paragraph(ctx):
    """A paragraph half-way down, one the capture has to show, is gone from the page."""
    s = ctx.fixture("scroll")
    s.page("cut", x=s.spec["left"] + s.spec["width"] // 2)


def notice_over_it(ctx):
    """A card like a notification lies over the page's corner while it is captured."""
    s = ctx.fixture("scroll")
    s.page("cover", rect=[s.spec["left"] + s.spec["width"] - 380, s.spec["top"] + 10, 370, 110])


def freeze(ctx):
    """The page stops scrolling."""
    ctx.fixture("scroll").page("freeze")


def capture_again(ctx):
    """Another scrolling capture is still running."""
    s = ctx.fixture("scroll")
    s.again()
    s.begin("user")


def hand_lets_be(ctx):
    """The hand moves no mouse and presses no key where it should."""
    ctx.fixture("scroll").numb = ("nudge", "chord")


def cancel_instead(ctx):
    """The capture is thrown away, where it should be finished and kept."""
    s = ctx.fixture("scroll")
    ctx.call("scroll.cancel", {"id": s.id})


def finish_instead(ctx):
    """The capture is finished and kept, where it should be thrown away."""
    s = ctx.fixture("scroll")
    ctx.call("scroll.stop", {"id": s.id})


@recipe("scrollbar.user-scrolls", needs=("scroll",), checks=("scroll.by-hand",), red=drop_rows, timeout=180)
def by_hand(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.begin("user")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", 800, BURSTS])
    s.picture("while the person scrolls")
    s.hand(["arrows", 1400])
    s.drag_scrollbar(1900, fastest=5)
    s.hand(["to", 700, 480], ["touchpad", 2500], ["scroll", "end", BURSTS])
    s.finish("done")
    s.expect_end(state="done", endReason="done", truncated=False, scrolledBy="user")
    ctx.expect(not s.injected(), "put.gd turned no wheel itself")
    s.expect_rows()


@recipe(needs=("scroll",), checks=("scroll.auto",), red=freeze, timeout=180)
def by_itself(ctx):
    s = ctx.fixture("scroll")
    s.open()
    ctx.break_here()
    s.begin("putgd")
    s.picture("while put.gd scrolls")
    s.by_itself()
    s.expect_end(state="done", endReason="end_of_content", truncated=False, scrolledBy="putgd")
    s.expect_rows()


@recipe("scrollbar.user-scrolls", needs=("scroll",), checks=("scroll.sticky",), red=cover_header, timeout=300)
def sticky(ctx):
    s = ctx.fixture("scroll")
    s.open(header=40, footer=40)
    outcomes = {}
    for name, driver in HANDS.items():
        outcomes[name] = s.whole_page(driver)
        s.again()
    s.expect_all(outcomes, known=2819)


@recipe(needs=("scroll",), checks=("scroll.back-and-down",), red=repeat_rows, timeout=240)
def back_and_forth(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.again(1200)
    s.begin("user")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", 2000, BURSTS], ["scroll", "start", BURSTS], ["scroll", "end", BURSTS], limit=150)
    s.finish("done")
    s.expect_end(state="done", endReason="done", truncated=False, scrolledBy="user")
    s.expect_rows()


@recipe(needs=("scroll",), checks=("scroll.from-halfway",), red=drop_rows, timeout=240)
def from_the_top(ctx):
    s = ctx.fixture("scroll")
    s.open(settings={"scrollCaptureFromTop": True})
    s.again(1640)
    s.begin("putgd")
    ctx.break_here()
    s.by_itself()
    s.expect_end(state="done", endReason="end_of_content", topReached=None)  # only a missed top is written down
    s.expect_rows()


@recipe("scrollbar.mouse-pauses", needs=("scroll",), checks=("scroll.auto-midway",), red=hand_lets_be, timeout=300)
def handoff(ctx):
    s = ctx.fixture("scroll")
    s.open(rows=160)
    s.begin("user")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", 500, BURSTS])
    resuming(s)
    y = s.state()["y"]
    s.says(STATES["resuming"])
    time.sleep(1.5)
    s.expect(s.state()["y"] == y and not s.injected(), "Auto-scroll waits while the mouse still moves", f"the page went from {y} to {s.state()['y']} px")
    s.halt()   # the hand lets go of the mouse
    s.until(lambda v: v.get("activity") == "autoScrolling", 10, "Auto-scroll on the bar takes over")
    s.moves_past(s.state()["y"] + 500)
    s.hand(["nudge", 90, 40])
    s.until(lambda v: v.get("activity") == "paused", 5, "moving the mouse pauses auto-scroll")
    y = stands(s, "after the mouse moved")
    s.picture("paused by the mouse")
    tall = s.look()["height"]
    s.hand(["to", 700, 480], ["scroll", y + 600, BURSTS])
    s.expect(s.look()["height"] >= tall + 500, "the capture follows the person from there", f"it went from {tall} to {s.view['height']} px")
    s.press("autoScroll")
    s.by_itself()
    s.expect_end(state="done", endReason="end_of_content", scrolledBy="both")
    s.expect_rows()


@recipe("scrollbar.auto-scroll", needs=("scroll",), red=freeze, timeout=240)
def button_on_and_off(ctx):
    s = ctx.fixture("scroll")
    s.open(rows=160)
    s.begin("user")
    ctx.break_here()
    s.press("autoScroll")
    s.moves_past(700)
    s.picture("Auto-scroll is on, and its button shows the pause sign")
    s.press("autoScroll")
    s.picture("just after the click on the pause sign")
    stands(s, "after its button was clicked again", known=2937)
    s.picture("Auto-scroll is off")


def resuming(s):
    """Auto-scroll clicked by a hand that goes on moving the mouse until ``halt``."""
    s.hand(["wiggle", 30], wait=False)
    s.press("autoScroll")
    s.until(lambda v: v.get("activity") == "resuming", 5, "Auto-scroll waits for the mouse")


def stands(s, when, known=None):
    """Nothing turns the page for a while; where it stands."""
    s.hand(["rest", .6])   # a page still glides to where the last turn sent it
    turned, y = len(s.injected()), s.state()["y"]
    s.hand(["rest", 2.5])
    s.expect(len(s.injected()) == turned and s.state()["y"] == y, "the page stands still " + when, f"it went from {y} to {s.state()['y']} px", known)
    return y


def lose(s, times):
    """The person scrolls into something else and back out, TIMES over."""
    for turn in range(times):
        s.hand(["scroll", 600 * (turn + 1), BURSTS])
        s.page("foreign", on=True)
        s.hand(["wheel", -2], lost_is_fine=True)
        s.until(lambda v: v.get("activity") == "lost", 10, "the capture says it lost the page")
        if not turn:
            s.picture("the page is lost")
        s.page("foreign", on=False)
        s.hand(["wheel", 2], lost_is_fine=True)
        s.until(lambda v: v.get("activity") == "following", 10, "the capture finds the page again")


@recipe(needs=("scroll",), checks=("scroll.lose-and-find",), red=drop_rows, timeout=300)
def lost_and_found(ctx):
    s = ctx.fixture("scroll")
    s.open()
    for times, words in ((1, "once"), (3, "3 times")):
        s.begin("user")
        if times == 3:
            ctx.break_here()
        s.hand(["to", 700, 480])
        lose(s, times)
        s.hand(["scroll", "end", BURSTS])
        s.finish()
        s.expect_end(state="done", endReason="done", truncated=False, foundAgain=times)
        s.expect_rows()
        note = f"Lost track of the page {words} while scrolling. Check the image for missing sections."
        s.expect(note in str(s.view.get("note")), f"the capture notes it lost the page {words}", str(s.view.get("note")))
        ctx.wait(lambda: any(note in str(n.get("body")) for n in ctx.notifications()),
                 f"a notification says it lost the page {words}", timeout=10)
        s.again()


@recipe("scrollbar.user-scrolls", needs=("scroll",), checks=("scroll.jump-and-return",), red=repeat_rows, timeout=240)
def scrollbar_jump(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.begin("user")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", 700, BURSTS])
    was = s.state()["y"]
    s.drag_scrollbar(3000)
    try:
        s.until(lambda v: v.get("activity") == "lost", 10, "a jump far down loses the page")
    except RecipeFailed:
        s.finish("done")
        s.expect(False, "a jump far down loses the page", "it kept following; the saved picture: " + str(s.rows(height=s.state()["high"] + 720)), known=2829)
    s.says("Lost the page")
    s.picture("after the jump")
    s.drag_scrollbar(was)
    s.hand(["to", 700, 480], ["scroll", max(0, was - 200), BURSTS], lost_is_fine=True)
    s.until(lambda v: v.get("activity") == "following", 10, "the capture finds the page again")
    s.hand(["scroll", "end", BURSTS])
    s.finish("done")
    s.expect_end(state="done", endReason="done", truncated=False)
    s.expect_rows(known=2872)


@recipe(needs=("scroll",), checks=("scroll.height-cap",), red=drop_rows, timeout=180)
def height_limit(ctx):
    s = ctx.fixture("scroll")
    s.open(max_height=2000)
    ctx.break_here()
    s.begin("putgd")
    s.by_itself()
    s.expect_end(state="done", endReason="height_cap", truncated=True)
    s.expect_rows(height=2000)
    s.expect(s.view.get("note") == "Stopped at 2,000 px. The page continues below.", "the capture says where it stopped",
             str(s.view.get("note")))
    ctx.wait(lambda: any(n.get("summary") == "Scrolling capture stopped" for n in ctx.notifications()),
             "a notification says the capture stopped", timeout=10)


@recipe(needs=("scroll",), checks=("scroll.long-page",), red=repeat_rows, timeout=300)
def long_page(ctx):
    s = ctx.fixture("scroll")
    s.open("chrome", rows=700)
    ctx.break_here()
    s.begin("putgd")
    s.by_itself(limit=240)
    s.expect_end(state="done", endReason="end_of_content")
    s.expect_rows()


STATES = {"waiting": "Scroll the page", "following": "Following", "autoScrolling": "Auto-scrolling",
          "paused": "Paused (mouse moved)", "lost": "Lost the page", "scrollingToTop": "Scrolling to the top…",
          "resuming": "Auto-scroll in a moment…"}


def reach(s, state):
    """Bring a new capture into one state of the bar."""
    s.again(18000 if state == "scrollingToTop" else 0)   # so far down that the hand gets to the bar before put.gd is at the top
    if state in ("waiting", "following", "lost", "resuming"):
        s.begin("user")
        if state != "waiting":
            s.hand(["to", 700, 480], ["scroll", 700, BURSTS])
        if state == "resuming":
            resuming(s)
        if state == "lost":
            s.page("foreign", on=True)
            s.hand(["wheel", -2], lost_is_fine=True)
    else:
        s.begin("putgd")
        if state != "scrollingToTop":
            s.moves_past(500)
        if state == "paused":
            s.hand(["nudge", 90, 40])
    s.until(lambda v: v.get("activity") == state, 10, "the capture reaches the state " + state)
    s.picture("the bar when " + state)


@recipe("scrollbar.done", needs=("scroll",), checks=("scroll.done",), red=cancel_instead, timeout=480)
def done_halfway(ctx):
    s = ctx.fixture("scroll")
    s.open(rows=500)
    outcomes = {}
    for state in STATES:
        s.scope.patch({"preferences": {"scrollCaptureFromTop": state == "scrollingToTop"}})
        reach(s, state)
        place, words = s.state()["y"], s.bar_says()
        if state == "following":
            ctx.break_here()
        if s.look()["state"] == "capturing":
            s.press("done")
        s.until(lambda v: v["state"] in ("done", "failed", "cancelled"), 30, "Done ends the capture")
        reason = "lost_track" if state == "lost" else "done"
        problems = [] if STATES[state] in words else [f"the bar said {words!r}"]
        problems += [] if s.view.get("endReason") == reason else [f"it ended {s.describe()} instead of {reason}"]
        if state == "scrollingToTop":
            result = s.rows(start=s.state()["y"], height="any")
        else:
            result = s.rows(height={"waiting": 720, "following": place + 720, "resuming": place + 720}.get(state, "any"))
        outcomes[state] = "; ".join(problems + result.problems)
        if state == "lost":
            s.page("foreign", on=False)
        if state == "resuming":
            s.halt()
    s.expect_all(outcomes)
    ctx.expect(True, "the bar named each of these states")


@recipe("scrollbar.cancel", needs=("scroll",), checks=("scroll.cancel",), red=finish_instead, timeout=480)
def cancel(ctx):
    s = ctx.fixture("scroll")
    s.open(rows=500)
    outcomes = {}
    for state in STATES:
        s.scope.patch({"preferences": {"scrollCaptureFromTop": state == "scrollingToTop"}})
        reach(s, state)
        ctx.break_here()
        if s.look()["state"] == "capturing":
            s.press("cancel")
        s.until(lambda v: v["state"] in ("done", "failed", "cancelled"), 15, "Cancel ends the capture")
        left = s.leftovers()
        outcomes[state] = "; ".join(filter(None, [
            "" if s.view["state"] == "cancelled" else "it ended " + s.describe(),
            f"History has {left['history']} pictures" if left["history"] else "",
            f"{left['files']} files were left behind" if left["files"] else ""]))
        if state == "lost":
            s.page("foreign", on=False)
        if state == "resuming":
            s.halt()
    wrong = [f"{name}: {problem}" for name, problem in outcomes.items() if problem]
    ctx.expect(not wrong, "; ".join(wrong) if wrong else "Cancel left no picture and no files when " + ", ".join(outcomes))


@recipe(needs=("scroll",), checks=("scroll.browsers",), red=drop_rows, timeout=420)
def browsers(ctx):
    s = ctx.fixture("scroll")
    s.open()
    outcomes = {}
    for app in ("firefox", "chromium"):
        if app != s.app:
            s.show(app)
            s.settle()
        for name, driver in HANDS.items():
            outcomes[f"{app} {name}"] = s.whole_page(driver)
            s.again()
    s.expect_all(outcomes, known=2827)


@recipe(needs=("scroll",), checks=("scroll.toolkits",), red=drop_rows, timeout=600)
def text_views(ctx):
    s = ctx.fixture("scroll")
    outcomes = {}
    for app in ("gtk", "qt"):
        for name, width in (("wide", 1000), ("narrow", 440)):
            if outcomes:
                s.show(app, width=width)
                s.settle()
            else:
                s.open(app, rows=1500, width=width, max_height=60000)
            outcomes[f"{app.upper() if app == 'gtk' else 'Qt'} {name}"] = s.whole_page("putgd")
    s.expect_all(outcomes)


@recipe(needs=("scroll",), checks=("scroll.full-region",), red=drop_rows, timeout=240)
def full_screen(ctx):
    s = ctx.fixture("scroll")
    width, height = s.screen()
    s.open(left=0, top=0, width=width, height=height, bare=True)
    s.hand(["to", 700, 480])
    s.begin("user")
    ctx.break_here()
    s.hand(["scroll", "end", BURSTS])
    bar = s.buttons()["bar"]
    s.expect(bar[0] >= 0 and bar[1] >= 0 and bar[0] + bar[2] <= width and bar[1] + bar[3] <= height,
             "the bar sits inside the region", str(bar))
    s.picture("the bar inside its corner")
    s.finish("done")
    s.expect_end(state="done", endReason="done", truncated=False)
    # The page's last rows behind the bar were never seen: put.gd fills them in plain, so only there may pixels differ.
    end = s.whole() - height
    result = s.rows(ignore=[bar[0] - 48, end + bar[1] - 48, bar[2] + 96, bar[3] + 96])
    s.again()
    s.begin("user")
    s.press("cancel")
    s.until(lambda v: v["state"] != "capturing", 15, "Cancel ends the capture")
    s.expect_end(state="cancelled")
    s.expect(result.ok, "the saved picture is right: " + str(result), known=2821)


CHORD = "Ctrl+Alt+7"
KEYS = ("ctrl", "alt", "7")


def bound(ctx, action):
    ctx.wait(lambda: ctx.call("ui.snapshot")["diagnostics"].get("shortcuts", {}).get("bindings", {}).get(action, {}).get("bound"),
             "the hotkey is bound on this desktop", timeout=15)


@recipe("shortcut.scroll", needs=("scroll",), checks=("scroll.hotkey-drag",), red=drop_rows, timeout=240)
def hotkey_and_drag(ctx):
    s = ctx.fixture("scroll")
    s.open(shortcut=CHORD)
    bound(ctx, "scroll")
    s.hand(["chord", *KEYS])
    s.select()
    s.picture("the ring and the bar beside the region")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", "end", BURSTS], ["chord", *KEYS])
    s.until(lambda v: v["state"] not in ("capturing", "finishing"), 15, "the hotkey pressed again ends the capture")
    s.expect_end(state="done", endReason="done", scrolledBy="user")
    s.expect_rows()


@recipe(needs=("scroll",), checks=("scroll.finish-key",), red=hand_lets_be, timeout=300)
def finish_keys(ctx):
    s = ctx.fixture("scroll")
    s.open(shortcut=CHORD)
    bound(ctx, "scroll")
    ways = {CHORD: KEYS, **({"Esc": ("esc",)} if ctx.profile["session"] == "x11" else {})}
    outcomes = {}
    for name, keys in ways.items():
        s.begin("user")
        ctx.break_here()
        words = s.bar_says()
        s.hand(["to", 700, 480], ["scroll", 1600, BURSTS])
        place = s.state()["y"]
        s.hand(["chord", *keys])
        s.until(lambda v: v["state"] not in ("capturing", "finishing"), 15, name + " ends the capture")
        problems = [] if name in words else [f"the bar says {words!r}, not the key {name}"]
        if s.view["state"] != "done":
            problems.append("it ended " + s.describe())
        else:
            problems += s.rows(height=place + 720).problems
        outcomes[name] = "; ".join(problems)
        s.again()
    s.expect_all(outcomes)


@recipe("scrollbar.esc", needs=("scroll",), red=hand_lets_be, timeout=180)
def esc(ctx):
    if ctx.profile["session"] != "x11":
        ctx.blocked("Esc finishes a scrolling capture on X11 only")
    s = ctx.fixture("scroll")
    s.open()
    s.begin("user")
    ctx.break_here()
    s.says("Esc")
    s.hand(["to", 700, 480], ["scroll", 1600, BURSTS])
    place = s.state()["y"]
    s.hand(["chord", "esc"])
    s.until(lambda v: v["state"] not in ("capturing", "finishing"), 15, "Esc ends the capture")
    s.expect_end(state="done", endReason="done")
    s.expect_rows(height=place + 720)


@recipe("shortcut.scrolledit", needs=("scroll",), red=drop_rows, timeout=240)
def hotkey_edit(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.scope.patch({"actions": {"scrolledit": {"shortcut": CHORD}}})
    bound(ctx, "scrolledit")
    s.hand(["chord", *KEYS])
    s.select()
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", 1600, BURSTS])
    place = s.state()["y"]
    s.hand(["chord", *KEYS])
    s.opens_editor(place + 720)


@recipe(needs=("scroll",), checks=("scroll.rearranging-page",), red=drop_rows, timeout=240)
def rearranging_page(ctx):
    s = ctx.fixture("scroll")
    s.open("any")
    s.begin("putgd")
    s.moves_past(900)
    # Late paragraphs load at the top, as on a pull request: the page it knew is now 4,000 px further down.
    was = s.page("insert", before=0, count=100)["y"]
    s.until(lambda v: v.get("activity") == "lost" and v.get("pausedBy") == "lost", 60, "auto-scroll loses the page")
    s.says("Auto-scroll lost the page")
    s.picture("auto-scroll lost the page")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", was + 4000, BURSTS], lost_is_fine=True)
    s.until(lambda v: v.get("activity") == "paused" and v.get("pausedBy") == "lost", 10, "scrolled to where it was, it finds the page again")
    s.says("Found the page again")
    s.press("autoScroll")
    s.by_itself()
    s.expect_end(state="done", scrolledBy="both", reachedEnd=True)
    # On the way back the late paragraphs right above row 0 came past, so they are at the top of the image.
    picture = s.saved()
    late = picture.height - 4000
    colours = [picture.getpixel((900, late - 20 - 40 * n)) for n in range(late // 40)]
    ctx.expect(0 <= late <= 720 and colours == [((0xd8, 0xc3, 0x9a), (0xf4, 0xe6, 0xc2))[n % 2] for n in range(len(colours))],
               "above row 0 the image has only the paragraphs that are there on the page")
    result = s.read(picture.crop((0, late, picture.width, picture.height)))
    s.expect(result.ok, "the saved picture is right: " + str(result))


@recipe(needs=("scroll",), checks=("scroll.no-notices",), red=notice_over_it, timeout=240)
def no_notices(ctx):
    s = ctx.fixture("scroll")
    # An ordinary window: many desktops hold notifications back over a full-screen one.
    s.open("any", window=True, left=90, top=10, width=1750, height=840)
    plain = s.on_screen()
    notice_over_page(s, plain)
    since = time.monotonic()
    while s.covered(plain) and time.monotonic() - since < 15:
        time.sleep(.2)
    alone = time.monotonic() - since
    notice_over_page(s, plain)
    s.picture("a notification over the page")
    ctx.break_here()
    since = time.monotonic()
    s.begin("user")
    ctx.wait(lambda: not s.covered(plain), "the capture takes put.gd's notification off the page", timeout=5, interval=.1)
    gone = time.monotonic() - since
    ctx.expect(gone < alone - 1.5, f"it went {gone:.1f} s after the capture was asked for; left alone, it stays {alone:.1f} s")
    s.picture("the same place during the capture")
    s.hand(["to", 700, 480], ["scroll", "end", BURSTS])
    s.finish("done")
    s.expect_end(state="done", endReason="done")
    s.expect_rows()


def notice_over_page(s, plain):
    """put.gd says that a capture ended at its height limit, in a notification that covers part of the page."""
    s.begin("putgd", max_height=2000)
    s.by_itself()
    s.expect_end(state="done", endReason="height_cap")
    s.id = None
    s.page("top", y=0)
    s.ctx.wait(lambda: s.covered(plain), "put.gd's notification covers part of the page", timeout=6, interval=.1)


def drag_out(ctx, ask, *, edit=False):
    """ASK for a scrolling capture the way a person does, drag the region over a page and scroll it."""
    s = ctx.fixture("scroll")
    s.open("any", window=True, top=10)
    ask()
    s.select()
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", "end", BURSTS])
    if edit:
        s.press("done")
        s.opens_editor(4000)
    else:
        s.finish("done")
        s.expect_end(state="done", endReason="done", scrolledBy="user")
        s.expect_rows()


def tray_row(ctx, submenu, name):
    from tools.lab.surface_driver.recipes import tray
    s = ctx.fixture("scroll")
    s.readable_panel()
    tray._menu(ctx)
    tray._press(ctx, submenu, "menu item")
    s.click_row(tray.CONTROLS.get(name, name), application=tray._profile(ctx)["icon"]["application"])


@recipe("tray.menu-capture-scroll", needs=("scroll",), red=drop_rows, desktop_drawn=True, timeout=240)
def from_the_tray(ctx):
    drag_out(ctx, lambda: tray_row(ctx, "other-captures", "Capture scrolling region"))


@recipe("tray.menu-scroll-edit", needs=("scroll",), red=drop_rows, desktop_drawn=True, timeout=240)
def tray_edit(ctx):
    drag_out(ctx, lambda: tray_row(ctx, "edit-sources", "scrolledit"), edit=True)


def shell_row(ctx, button, name):
    """The menu behind the arrow of one of History's capture buttons."""
    from tools.lab.surface_driver.recipes import history
    history._open(ctx)
    history._window_buttons_ready(ctx)
    box, node, point = history._window_node(ctx, "history", {"name": button})
    ctx.focus("history", raise_window=False)
    ctx.click_at(point[0] + node["rect"][2] / 2 - 9, point[1], head=box.get("head", 0))
    ctx.fixture("scroll").click_row(name)


@recipe("shell.command-capture-scroll", needs=("scroll",), red=drop_rows, timeout=300)
def from_the_window(ctx):
    drag_out(ctx, lambda: shell_row(ctx, "Capture region", "Capture scrolling region"))


@recipe("shell.edit-menu-scroll", needs=("scroll",), red=drop_rows, timeout=300)
def window_edit(ctx):
    drag_out(ctx, lambda: shell_row(ctx, "Capture region*edit", "Capture scrolling region & edit"), edit=True)


def by_agent(ctx, call, first=None):
    """Every command of a scrolling capture through one of put.gd's own interfaces, with no pointer or key from this side."""
    s = ctx.fixture("scroll")
    s.open()
    if first:
        first()

    def ask(rect, driver):
        s.id = call("prepare", {**({"rect": s.rect} if rect else {}), "driver": driver})["id"]

    def reads(page):
        for y in range(page, 3400, 120):   # the page scrolls itself, as an agent's own browser would
            s.page("top", y=y)

    outcomes = {}
    ask(True, "putgd")
    s.until(lambda v: v["state"] == "ready", 15, "a scrolling capture gets ready")
    ctx.break_here()
    call("start", {"id": s.id})
    s.by_itself()
    outcomes["auto-scroll"] = agent_ends(s, call, "putgd")
    s.again()

    ask(False, "user")
    s.until(lambda v: v["state"] == "selecting", 15, "without a region the selector opens")
    call("select", {"id": s.id, "rect": s.rect})
    s.until(lambda v: v["state"] == "ready", 15, "a region given to the open selector is taken")
    call("start", {"id": s.id})
    s.until(lambda v: v["state"] == "capturing", 10, "the capture starts")
    reads(120)
    call("stop", {"id": s.id})
    outcomes["a page that scrolls itself"] = agent_ends(s, call, "user")
    s.again()

    ask(True, "user")
    s.until(lambda v: v["state"] == "ready", 15, "a scrolling capture gets ready")
    call("start", {"id": s.id})
    s.until(lambda v: v["state"] == "capturing", 10, "the capture starts")
    call("autoScroll", {"id": s.id, "on": True})
    s.moves_past(600)
    call("pause", {"id": s.id})
    s.until(lambda v: v.get("activity") in ("following", "paused", "waiting"), 10, "pause hands the page back")
    still = s.state()["y"]
    s.hand(["rest", 1.5])
    s.expect(s.state()["y"] == still, "the page stands still while paused", f"it went from {still} to {s.state()['y']} px")
    call("resume", {"id": s.id})
    s.moves_past(still + 400)
    call("autoScroll", {"id": s.id, "on": False})
    s.until(lambda v: v.get("activity") == "following", 10, "auto-scroll turned off hands the page back")
    stands(s, "after auto-scroll was turned off")
    call("cancel", {"id": s.id})
    s.until(lambda v: v["state"] == "cancelled", 15, "cancel throws the capture away")
    s.expect_all(outcomes)


def agent_ends(s, call, driver):
    s.until(lambda v: v["state"] not in ("capturing", "finishing"), 30, "the capture ends")
    s.view = call("inspect", {"id": s.id})
    s.expect_end(state="done", scrolledBy=driver)
    return "; ".join(s.rows().problems)


def accepted(ctx, name, reply):
    ctx.expect(reply.get("ok"), name + " is accepted" if reply.get("ok") else f"{name} is refused: {reply.get('error')}")
    return reply["result"]


@recipe("cli.scroll", needs=("scroll",), red=drop_rows, timeout=300)
def from_the_command_line(ctx):
    def call(name, params):
        return accepted(ctx, "scroll." + name, json.loads(ctx.cli("scroll." + name, json.dumps(params))["stdout"]))

    def able():
        can = call("capabilities", {})
        ctx.expect(can.get("available") is True, "capabilities says scrolling capture is there")
    by_agent(ctx, call, able)


@recipe("mcp.scroll", needs=("scroll",), checks=("scroll.agent",), red=drop_rows, timeout=420)
def from_an_agent(ctx):
    names = {"prepare": "prepare_scroll_capture", "inspect": "get_scroll_capture"}

    def call(name, params):
        if name not in names:
            params = {**params, "command": {"autoScroll": "auto_scroll"}.get(name, name)}
        tool = names.get(name, "control_scroll_capture")
        return accepted(ctx, params.get("command", tool), ctx.mcp(tool, params))
    ctx.fixture("scroll").helper()
    by_agent(ctx, call)


PAGES = {"user guide": "https://app.put.gd/userguide", "encyclopedia article": "https://en.wikipedia.org/wiki/Screenshot",
         "documentation page": "https://docs.python.org/3/tutorial/interpreter.html",
         "long discussion": "https://news.ycombinator.com/item?id=8863"}


@recipe(needs=("scroll",), checks=("scroll.real-pages",), red=cut_paragraph, timeout=1500)
def real_pages(ctx):
    s = ctx.fixture("scroll")
    wrong, count = [], 0
    for app in ("firefox", "chromium"):
        for name, url in PAGES.items():
            # The article itself: these pages keep a header and side columns in place.
            look = {"copy": url, "left": 600, "top": 80, "width": 700, "height": 860}
            if count:
                s.show(app, **look)
                s.settle()
            else:
                s.open(app, max_height=60000, **look)
            count += 1
            shown = s.seen()
            for hands, driver in HANDS.items():
                s.again()
                end = s.whole_page(driver, read=lambda picture: s.unlike(picture, shown))
                wrong += [f"{name} in {app} {hands}: {end}"] if end else []
    s.expect(not wrong, "every page is whole, as copies without scripts of " + ", ".join(PAGES), "; ".join(wrong))


@recipe(needs=("scroll",), checks=("scroll.fractional",), red=drop_rows, timeout=480)
def fractional(ctx):
    s = ctx.fixture("scroll")
    outcomes = {}
    for scale in (1.25, 1.5):
        s.scale(scale)
        if outcomes:
            s.show("firefox")
            s.settle()
        else:
            s.open(width=800, height=520, top=60)
        for name, driver in HANDS.items():
            outcomes[f"{scale * 100:g}% {name}"] = s.whole_page(driver)
            s.again()
    s.expect_all(outcomes)


@recipe(needs=("scroll",), checks=("scroll.memory",), red=capture_again, timeout=480)
def memory(ctx):
    s = ctx.fixture("scroll")
    s.open()
    before = at_rest(s, 60)
    s.begin("putgd")
    s.moves_past(2000)
    during = s.memory()
    s.by_itself()
    s.expect_end(state="done")
    s.saved()
    ctx.break_here()
    after = at_rest(s, 180)   # the time put.gd's own memory limit is measured after
    ctx.note(f"MiB before, during and after: {before / 1024:.1f}, {during / 1024:.1f}, {after / 1024:.1f}")
    took = during - before
    ctx.expect(took > 10 * 1024, "the capture itself needs memory")
    ctx.expect(after - before < took / 10, f"the capture's memory is given back: {before // 1024} MiB before, {during // 1024} during, {after // 1024} after")
    ctx.expect(after < 40 * 1024, "put.gd is under its limit of 40 MiB again")


def at_rest(s, seconds):
    """The most memory put.gd uses in the last 20 of SECONDS without work."""
    time.sleep(seconds - 20)
    readings = []
    for _ in range(5):
        readings.append(s.memory())
        time.sleep(4)
    return max(readings)
