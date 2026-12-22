"""Which monitor a capture belongs to when the pointer is on one and the active window on the other."""
import time

from ..api import recipe
from . import monitors as m


@recipe(needs=('two-monitors',), checks=('two.countdown-monitor',), red=m._no_delay, desktop_drawn=True,
        timeout=240)
def countdown_monitor(ctx):
    """The countdown shows on the monitor with the pointer, also while the active window is on the other one."""
    with m._keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True) as wall:
        ctx.break_here()
        for head in (0, 1):
            wall.move(head, 640, 600)
            ctx.click_drawn(600, 560, head, lambda image: wall.drawn(image, head))
            ctx.target.key(['alt', 'tab'])   # to the window on the other monitor; the pointer stays here
            time.sleep(1)
            operation = m._press(ctx, wall, 'desktop', head)
            time.sleep(1.2)
            m._show(ctx, 'pointer-on-monitor-%d' % (head + 1))
            m._pill(ctx, wall, head, 'countdown-monitor-%d' % (head + 1))
            m._picture(ctx, operation, 'saved-%d' % (head + 1))
            wall.settle()
