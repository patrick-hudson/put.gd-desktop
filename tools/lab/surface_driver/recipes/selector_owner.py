"""Which program puts the area selector on the screen, on every desktop but Hyprland (that one is in selectors.py)."""
from __future__ import annotations

import re
import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, beside_the_failure

from .selectors import (NEEDS, _call, _each, _env, _focus_selector, _half, _hold_still, _in_turn, _local, _op, _picture_is, _proof, _result, _screen,
                        _selector_closed, _tell, _turning, _without, acquiring, recipe)

NAME = 'region.backends'
COVER, LAYER = "putgd-capture's own X11 cover", "putgd-region's layer"


def expected(ctx):
    """What draws it here, as docs/desktops says, and how a person would call it. None for a desktop that nobody wrote down."""
    x11 = ctx.profile.get('session') == 'x11'
    if x11 and 'cinnamon' in ctx.desktop:
        return COVER, "put.gd's own cover for X11"
    if not x11 and 'gnome' in ctx.desktop:
        return 'gnome-shell', "GNOME Shell's, with put.gd's extension"
    if not x11 and 'kde' in ctx.desktop:
        return LAYER, "put.gd's own layer over the desktop"
    if not x11 and 'budgie' in ctx.desktop:
        return 'putgd-region', "put.gd's own, from the program that makes layers"
    return None


def owner(ctx, box):
    """What is behind the selector at BOX. GNOME Shell tells of the one it draws itself; its pid is put.gd's, who asked for it."""
    if box.get('gnome_selector'):
        return 'gnome-shell'
    path = ctx.shell("tr '\\0' '\\n' < /proc/%d/cmdline | head -n 1" % int(box['pid']))['stdout'].strip()
    program = path.rsplit('/', 1)[-1] or 'nobody'
    if program == 'putgd-capture' and ctx.profile.get('session') == 'x11':
        # Its other selector is a window of Qt's, and Qt gives every window a class. The cover has none.
        said = ctx.shell('xprop -id %s WM_CLASS' % shlex.quote(str(box['window_id'])))
        if said['returncode']:
            ctx.blocked("X11 did not say what kind of window the selector is")
        return COVER if 'not found' in said['stdout'] else 'a window of putgd-capture'
    if program == 'putgd-region' and 'kde' in ctx.desktop:
        windows = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
        layer = any((w['pid'], w['id']) == (box['pid'], box['window_id']) and w.get('surface_class') == 'KWin::LayerShellV1Window' for w in windows)
        return LAYER if layer else 'a window of putgd-region'
    return program


@recipe(NAME, needs=NEEDS, timeout=300, red=_in_turn)
def selector_of_this_desktop(ctx):
    """The selector is the one meant for this desktop and covers the whole screen; a drag on it takes exactly that area, and then it is gone.

    On Plasma KWin says that it is a layer, and on X11 the window says that it is put.gd's own cover. Budgie tells nobody what kind of
    surface it is: there the check shows which program draws it and that it covers the screen, not that it is a layer."""
    program, words = expected(ctx) or ctx.blocked('which selector belongs to this desktop is not written down in this check')
    screen, opened = list(map(round, _screen(ctx))), []
    # At another scale the desktop's own size of the screen is not that of a picture of it.
    if len(_env(ctx)['screens']) != 1 or list(seen.screen(ctx).size) != screen[2:]:
        ctx.blocked('this check knows one screen at 100 percent only')
    words = 'the selector over the whole screen is ' + words

    def opens():
        # Not _open_region: it says "couldn't run" for every selector that it doesn't find, and here a missing or wrong one is the finding.
        opened.append(_result(ctx.view('action.invoke', {'action': 'region'}))['operationId'])

        def begun():
            now = _op(ctx, opened[-1])
            ctx.expect(now['state'] != 'failed', 'the capture does not fail before its selector is there')
            return acquiring(now)
        ctx.wait(begun, 'put.gd starts to take the picture')

    def place():
        # labwc tells no place of a selector. The driver takes it from the output of the same size, so a smaller selector has none, and
        # that is no lab trouble. From when it is first seen it gets a moment, since it may still be growing.
        end = None
        while True:
            try:
                return ctx.geometry('region')
            except RecipeBlocked as error:
                small = re.search(r'Capture region: selector (\d+x\d+) matches 0 outputs', str(error))
                if not small or small[1] == '%dx%d' % tuple(screen[2:]):       # as large as the screen: then the lab knows no output
                    raise
            now = time.monotonic()
            end = end or now + 5
            if now >= end:
                ctx.expect(False, 'the selector is as large as the screen and not ' + small[1])
            time.sleep(.3)

    def look():
        # A selector that isn't there within the driver's time is a failure. A probe that can't look, and the end of the time, stay what they are.
        try:
            box = place()
        except RecipeFailed:
            if opened:
                with beside_the_failure(ctx, 'what became of the capture'):
                    now = _op(ctx, opened[-1])
                    ctx.note('the capture by then: %s, %s' % (now['state'], (now.get('error') or {}).get('code')))
            raise
        found = owner(ctx, box), [round(box[k]) for k in ('x', 'y', 'width', 'height')]
        ctx.note('the selector is drawn by %s, at %s' % found)
        return found

    def belongs(found, program=program, screen=screen):
        right = found == (program, screen)
        ctx.expect(right, words if right else 'it is %s, at %s' % found)
    with _local(ctx):
        _hold_still(ctx)
        area = _half(_screen(ctx))
        x, y, w, h = map(int, area)
        drag = lambda x, y, w, h: ctx.drag((x, y), (x + w, y + h))
        taken = lambda: _proof(ctx, NAME, 'a drag on it takes exactly that area', lambda: _picture_is(ctx, opened[-1], area))
        try:
            _each(ctx, opens, lambda: _proof(ctx, NAME, words, lambda: belongs(look())))
            _focus_selector(ctx, 'region')
            if _turning(ctx):
                # With the selector there: it is not the one asked for, and it is not as large as the screen.
                found = look()
                _without(ctx, lambda: belongs(found, program=COVER if program != COVER else LAYER), 'the right program')
                _without(ctx, lambda: belongs(found, screen=[*screen[:3], screen[3] - 40]), 'the right size')
                # Another area is dragged than the one that is compared: a smaller one, and one beside it.
                for other in ((x, y, w - 40, h), (x + 60, y + 40, w, h)):
                    drag(*other)
                    # Outside the break: a capture that is slow or never ends must not pass for a wrong area that was noticed.
                    ctx.wait(lambda: _op(ctx, opened[-1])['state'] == 'completed', 'the capture of another area is finished')
                    _without(ctx, taken, 'the drag of that area')
                    _selector_closed(ctx)
                    opens()
                    place()
                    _focus_selector(ctx, 'region')
            drag(x, y, w, h)
            taken()
            _selector_closed(ctx)
        finally:
            for oid in opened:
                if _op(ctx, oid)['state'] in ('accepted', 'acquiring'):
                    _call(ctx, 'operation.cancel', {'id': oid})
    _tell(ctx)
