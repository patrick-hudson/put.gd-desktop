"""Which monitor a capture belongs to when the pointer is on one and the active window on the other."""
import time

from ..api import recipe
from . import monitors as m


def active_monitors(ctx):
    """The monitors whose test window the desktop itself calls the active one."""
    title = 'put.gd geometry head '
    if ctx.profile['session'] == 'x11':
        active = [w['name'] for w in ctx.windows({'owned': False}) if w['states'].get('active')]
    else:
        active = [w['title'] for w in ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows'] if w.get('focus')]
    return [int(name.removeprefix(title)) + 1 for name in active if (name or '').startswith(title)]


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
            ctx.wait(lambda: active_monitors(ctx) == [2 - head], 'the window on monitor %d is the active one' % (2 - head), timeout=5)
            operation = m._press(ctx, wall, 'desktop', head)
            time.sleep(1.2)
            m._show(ctx, 'pointer-on-monitor-%d' % (head + 1))
            m._pill(ctx, wall, head, 'countdown-monitor-%d' % (head + 1))
            m._picture(ctx, operation, 'saved-%d' % (head + 1))
            wall.settle()
