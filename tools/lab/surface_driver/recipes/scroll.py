"""Scrolling capture of a page this run opened, judged by the image put.gd saved."""
from __future__ import annotations

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures.scroll import BURSTS


def drop_rows(ctx):
    """The page itself loses three rows."""
    ctx.fixture("scroll").page("drop", rows=[31, 32, 33])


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


@recipe("scrollbar.auto-scroll", needs=("scroll",), checks=("scroll.auto",), red=drop_rows, timeout=180)
def by_itself(ctx):
    s = ctx.fixture("scroll")
    s.open()
    ctx.break_here()
    s.begin("putgd")
    s.picture("while put.gd scrolls")
    s.by_itself()
    s.expect_end(state="done", endReason="end_of_content", truncated=False, scrolledBy="putgd")
    s.expect_rows()
