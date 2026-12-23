"""Which monitor a capture belongs to when the pointer is on one and the active window on the other."""
import functools
import json
import shlex
import time
from contextlib import contextmanager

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


@contextmanager
def _picker(ctx):
    """A function that makes the window on monitor NUMBER the active one and leaves the pointer where it is.

    With the desktop's own keys. Hyprland has none that goes from monitor to monitor: there the active window follows the pointer, and with
    another window Hyprland takes the pointer along, unless the user has switched that off (cursor:no_warps). So it is off meanwhile, and
    the window is picked with Hyprland's own command."""
    if 'hyprland' not in ctx.environment['desktop']:
        keys = _next_window(ctx)
        yield lambda number: ctx.target.key(keys)
        return

    def hyprland(request, cleanup=False):
        return ctx.shell('hyprctl -i 0 ' + request, cleanup=cleanup)['stdout'].strip()

    def warps(off, cleanup=False):
        reply = hyprland('eval ' + shlex.quote('hl.config({ cursor = { no_warps = %s } })' % ('true' if off else 'false')), cleanup)
        if reply != 'ok' and not cleanup:
            ctx.blocked('Hyprland did not take cursor:no_warps: ' + reply)
    option = json.loads(hyprland('-j getoption cursor:no_warps'))
    before = bool(option.get('bool', option.get('int')))

    def pick(number):
        place = lambda: json.loads(hyprland('-j cursorpos'))
        windows, pointer = json.loads(hyprland('-j clients')), place()
        address = [w['address'] for w in windows if w['title'] == 'put.gd geometry head %d' % (number - 1)]
        ctx.expect(len(address) == 1, 'monitor %d has one test window' % number)
        reply = hyprland('dispatch ' + shlex.quote('hl.dsp.focus({ window = "address:%s" })' % address[0]))
        if reply != 'ok':
            ctx.blocked('Hyprland did not take its own command for the active window: ' + reply)
        if place() != pointer:
            ctx.blocked('Hyprland took the pointer along to the other window')
    with m._put_back(ctx, 'Hyprland takes the pointer along again', lambda: warps(before, cleanup=True)):
        warps(True)
        yield pick


@recipe(needs=('two-monitors',), checks=('two.countdown-monitor',), red=m._in_turn, desktop_drawn=True,
        timeout=300)
@m._every_break
def countdown_monitor(ctx):
    """The countdown shows on the monitor with the pointer, also while everything else points at the other one.

    The failures, for each monitor by itself: the pointer goes to the other one behind the check's back.
    """
    with m._keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True) as wall, _picker(ctx) as pick:
        def look():
            for head in (0, 1):
                here, other = head + 1, 2 - head
                # The last click, the active window and the last switch between windows are all on the other monitor.
                wall.move(other - 1, 640, 600)
                ctx.click_drawn(600, 560, other - 1, lambda image: wall.drawn(image, other - 1))
                ctx.wait(lambda: active_monitors(ctx) == [other], 'the click made the window on monitor %d active' % other, timeout=5)
                wall.move(head, 640, 600)   # Plasma calls this monitor the active one now, until another window is picked (#2934)
                for monitor in (here, other):
                    pick(monitor)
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
