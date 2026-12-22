"""Scrolling capture of a page this run opened, judged by the image put.gd saved."""
from __future__ import annotations

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures.scroll import BURSTS

HANDS = {"by hand": "user", "auto-scroll": "putgd"}


def drop_rows(ctx):
    """The page itself loses three rows."""
    ctx.fixture("scroll").page("drop", rows=[31, 32, 33])


def repeat_rows(ctx):
    """The page itself shows four rows twice."""
    ctx.fixture("scroll").page("repeat", rows=[41, 42, 43, 44])


def cover_header(ctx):
    """Something hides the page's fixed header."""
    ctx.fixture("scroll").page("cover", rect=[200, 120, 1000, 40])


def freeze(ctx):
    """The page stops scrolling."""
    ctx.fixture("scroll").page("freeze")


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
    s.hand(["to", 700, 480], ["scroll", 1200, BURSTS])
    s.picture("while the person scrolls")
    s.hand(["scroll", "end", BURSTS])
    s.finish("done")
    s.expect_end(state="done", endReason="done", truncated=False, scrolledBy="user")
    ctx.expect(not s.injected(), "put.gd turned no wheel itself")
    s.expect_rows()


@recipe("scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.auto",), red=freeze, timeout=180)
def by_itself(ctx):
    s = ctx.fixture("scroll")
    s.open()
    ctx.break_here()
    s.begin("putgd")
    s.picture("while put.gd scrolls")
    s.by_itself()
    s.expect_end(state="done", endReason="end_of_content", truncated=False, scrolledBy="putgd")
    s.expect_rows()


@recipe("scrollbar.user-scrolls", "scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.sticky",),
        red=cover_header, timeout=300)
def sticky(ctx):
    s = ctx.fixture("scroll")
    s.open(header=40, footer=40)
    outcomes = {}
    for name, driver in HANDS.items():
        outcomes[name] = s.whole_page(driver)
        s.again()
    s.expect_all(outcomes, known=2819)


@recipe("scrollbar.user-scrolls", needs=("scroll",), checks=("scroll.back-and-forth",), red=repeat_rows, timeout=240)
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


@recipe("scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.from-the-top",), red=drop_rows, timeout=240)
def from_the_top(ctx):
    s = ctx.fixture("scroll")
    s.open(settings={"scrollCaptureFromTop": True})
    s.again(1640)
    s.begin("putgd")
    ctx.break_here()
    s.by_itself()
    s.expect_end(state="done", endReason="end_of_content", topReached=None)  # only a missed top is written down
    s.expect_rows()


@recipe("scrollbar.auto-scroll", "scrollbar.user-scrolls", "scrollbar.mouse-pauses", needs=("scroll",),
        checks=("scroll.handoff",), red=drop_rows, timeout=240)
def handoff(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.begin("user")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", 500, BURSTS])
    s.press("autoScroll")
    s.until(lambda v: v.get("activity") == "autoScrolling", 10, "Auto-scroll on the bar takes over")
    s.moves_past(1000)
    s.hand(["nudge", 90, 40])
    s.until(lambda v: v.get("activity") == "paused", 5, "moving the mouse pauses auto-scroll")
    turned, y = len(s.injected()), s.state()["y"]
    s.hand(["rest", 2.5])
    s.expect(len(s.injected()) == turned and s.look()["activity"] == "paused",
             "nothing scrolls until Auto-scroll is pressed again", f"the page went from {y} to {s.state()['y']} px")
    s.picture("paused by the mouse")
    s.press("autoScroll")
    s.by_itself()
    s.expect_end(state="done", endReason="end_of_content", scrolledBy="both")
    s.expect_rows()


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


@recipe("scrollbar.user-scrolls", needs=("scroll",), checks=("scroll.lost-and-found",), red=drop_rows, timeout=300)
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


@recipe("scrollbar.user-scrolls", "scrollbar.states", needs=("scroll",), checks=("scroll.scrollbar-jump",),
        red=repeat_rows, timeout=240)
def scrollbar_jump(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.begin("user")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", 700, BURSTS])
    was = s.state()["y"]
    s.drag_scrollbar(3000)
    s.until(lambda v: v.get("activity") == "lost", 10, "a jump far down loses the page")
    s.picture("after the jump")
    s.drag_scrollbar(was)
    s.hand(["to", 700, 480], ["scroll", max(0, was - 200), BURSTS], lost_is_fine=True)
    s.until(lambda v: v.get("activity") == "following", 10, "the capture finds the page again")
    s.hand(["scroll", "end", BURSTS])
    s.finish("done")
    s.expect_end(state="done", endReason="done", truncated=False)
    s.expect_rows()


@recipe("scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.height-limit",), red=drop_rows, timeout=180)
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


@recipe("scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.long-page",), red=repeat_rows, timeout=300)
def long_page(ctx):
    s = ctx.fixture("scroll")
    s.open("chromium", rows=700)
    ctx.break_here()
    s.begin("putgd")
    s.by_itself(limit=240)
    s.expect_end(state="done", endReason="end_of_content")
    s.expect_rows()


STATES = ("waiting", "following", "autoScrolling", "paused", "lost", "scrollingToTop")


def reach(s, state):
    """Bring a new capture into one state of the bar; the page's place when it is told apart from the end."""
    s.again(2400 if state == "scrollingToTop" else 0)
    if state in ("waiting", "following", "lost"):
        s.begin("user")
        if state != "waiting":
            s.hand(["to", 700, 480], ["scroll", 700, BURSTS])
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


@recipe("scrollbar.done", needs=("scroll",), checks=("scroll.done-halfway",), red=drop_rows, timeout=420)
def done_halfway(ctx):
    s = ctx.fixture("scroll")
    s.open()
    outcomes = {}
    for state in STATES:
        if state == "scrollingToTop":
            s.scope.patch({"preferences": {"scrollCaptureFromTop": True}})
        reach(s, state)
        place = s.state()["y"]
        if state == "following":
            ctx.break_here()
        s.press("done")
        s.until(lambda v: v["state"] in ("done", "failed", "cancelled"), 30, "Done ends the capture")
        reason = "lost_track" if state == "lost" else "done"
        problems = [] if s.view.get("endReason") == reason else [f"it ended {s.describe()} instead of {reason}"]
        if state == "scrollingToTop":
            result = s.rows(start=s.state()["y"], height="any")
        else:
            result = s.rows(height={"waiting": 720, "following": place + 720}.get(state, "any"))
        outcomes[state] = "; ".join(problems + result.problems)
        if state == "lost":
            s.page("foreign", on=False)
    s.expect_all(outcomes)


@recipe("scrollbar.cancel", needs=("scroll",), checks=("scroll.cancel",), red=finish_instead, timeout=420)
def cancel(ctx):
    s = ctx.fixture("scroll")
    s.open()
    outcomes = {}
    for state in STATES:
        if state == "scrollingToTop":
            s.scope.patch({"preferences": {"scrollCaptureFromTop": True}})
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
    wrong = [f"{name}: {problem}" for name, problem in outcomes.items() if problem]
    ctx.expect(not wrong, "; ".join(wrong) if wrong else "Cancel left no picture and no files when " + ", ".join(outcomes))


@recipe("scrollbar.user-scrolls", "scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.browsers",),
        red=drop_rows, timeout=420)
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


@recipe("scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.text-views",), timeout=600)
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


@recipe("scrollbar.inside", "scrollbar.done", "scrollbar.cancel", needs=("scroll",), checks=("scroll.full-screen",),
        red=drop_rows, timeout=240)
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
    s.expect_rows(ignore=[bar[0] - 24, end + bar[1] - 24, bar[2] + 48, bar[3] + 48])
    s.again()
    s.begin("user")
    s.press("cancel")
    s.until(lambda v: v["state"] != "capturing", 15, "Cancel ends the capture")
    s.expect_end(state="cancelled")


CHORD = "Ctrl+Alt+7"
KEYS = ("ctrl", "alt", "7")


def bound(ctx, action):
    ctx.wait(lambda: ctx.call("ui.snapshot")["diagnostics"].get("shortcuts", {}).get("bindings", {}).get(action, {}).get("bound"),
             "the hotkey is bound on this desktop", timeout=15)


@recipe("shortcut.scroll", needs=("scroll",), checks=("scroll.hotkey-and-drag",), red=drop_rows, timeout=240)
def hotkey_and_drag(ctx):
    s = ctx.fixture("scroll")
    s.open(shortcut=CHORD)
    bound(ctx, "scroll")
    s.hand(["chord", *KEYS])
    s.select()
    s.picture("the ring and the bar beside the region")
    ctx.break_here()
    s.hand(["to", 700, 480], ["scroll", "end", BURSTS])
    s.finish("done")
    s.expect_end(state="done", endReason="done", scrolledBy="user")
    s.expect_rows()


@recipe("shortcut.scroll", "scrollbar.esc", needs=("scroll",), checks=("scroll.finish-keys",), red=drop_rows, timeout=300)
def finish_keys(ctx):
    s = ctx.fixture("scroll")
    s.open(shortcut=CHORD)
    bound(ctx, "scroll")
    ways = {CHORD: KEYS, **({"Esc": ("esc",)} if ctx.profile["session"] == "x11" else {})}
    outcomes = {}
    for name, keys in ways.items():
        s.begin("user")
        ctx.break_here()
        named = str(s.look().get("finishKey"))
        s.hand(["to", 700, 480], ["scroll", 1600, BURSTS])
        place = s.state()["y"]
        s.hand(["chord", *keys])
        s.until(lambda v: v["state"] not in ("capturing", "finishing"), 15, name + " ends the capture")
        problems = [] if name in named else [f"the bar names {named} as the finish key"]
        if s.view["state"] != "done":
            problems.append("it ended " + s.describe())
        else:
            problems += s.rows(height=place + 720).problems
        outcomes[name] = "; ".join(problems)
        s.again()
    s.expect_all(outcomes)


@recipe("shortcut.scrolledit", needs=("scroll",), checks=("scroll.hotkey-edit",), timeout=240)
def hotkey_edit(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.scope.patch({"actions": {"scrolledit": {"shortcut": CHORD}}})
    bound(ctx, "scrolledit")
    s.hand(["chord", *KEYS])
    s.select()
    s.hand(["to", 700, 480], ["scroll", 1600, BURSTS])
    place = s.state()["y"]
    s.hand(["chord", *KEYS])
    s.opens_editor(place + 720)


@recipe("scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.memory",), timeout=420)
def memory(ctx):
    s = ctx.fixture("scroll")
    s.open()
    s.begin("putgd")
    s.by_itself()
    s.expect_end(state="done")
    s.saved()
    ctx.wait(lambda: s.memory()["helpers"] == 0, "the capture's helper process is gone", timeout=30)
    low = ctx.wait(lambda: (m if (m := s.memory()["resident"]) < 40 * 1024 else None),
                   "put.gd is back under 40 MiB of memory", timeout=240, interval=5)
    ctx.note(f"resident memory {low} KiB")
