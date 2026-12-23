"""Which monitor a capture belongs to when the pointer is on one and the active window on the other."""
import functools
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


def _next_window(ctx):
    """The desktop's own keys for the next window. GNOME's Alt+Tab goes from app to app, and both test windows are one app;
    Ubuntu sets it to windows."""
    windows = 'gnome' not in ctx.environment['desktop'] or '<Alt>Tab' in ctx.shell(
        'gsettings get org.gnome.desktop.wm.keybindings switch-windows')['stdout']
    return ['alt', 'tab' if windows else 'esc']


@recipe(needs=('two-monitors',), checks=('two.countdown-monitor',), red=m._in_turn, desktop_drawn=True,
        timeout=300)
@m._every_break
def countdown_monitor(ctx):
    """The countdown shows on the monitor with the pointer, also while everything else points at the other one.

    The failures, for each monitor by itself: the pointer goes to the other one behind the check's back.
    """
    with m._keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True) as wall:
        keys = _next_window(ctx)

        def look():
            for head in (0, 1):
                here, other = head + 1, 2 - head
                # The last click, the active window and the last switch between windows are all on the other monitor.
                wall.move(other - 1, 640, 600)
                ctx.click_drawn(600, 560, other - 1, lambda image: wall.drawn(image, other - 1))
                ctx.wait(lambda: active_monitors(ctx) == [other], 'the click made the window on monitor %d active' % other, timeout=5)
                wall.move(head, 640, 600)   # Plasma calls this monitor the active one now, until another window is picked (#2934)
                for monitor in (here, other):
                    ctx.target.key(keys)
                    ctx.wait(lambda: active_monitors(ctx) == [monitor], 'the window on monitor %d is the active one' % monitor, timeout=5)
                if wall.get('away') == here:
                    wall.move(other - 1, 640, 600)
                operation = m._press(ctx, wall, 'desktop', head)
                with m._ended(ctx, operation):
                    time.sleep(1.2)
                    m._show(ctx, 'both-monitors-%d' % here)
                    m._pill(ctx, wall, head, 'countdown-monitor-%d' % here, proof=True)
                    m._picture(ctx, operation, 'saved-%d' % here)
                wall.settle()
        m._spoilt(ctx, look, *(('a countdown on monitor %d' % monitor, functools.partial(wall.update, away=monitor), functools.partial(wall.update, away=None))
                               for monitor in (1, 2)))
