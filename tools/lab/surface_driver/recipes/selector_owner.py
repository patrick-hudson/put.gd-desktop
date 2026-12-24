"""Which program puts the area selector on the screen, on every desktop but Hyprland (that one is in selectors.py)."""
from __future__ import annotations

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed

from .selectors import NEEDS, _call, _each, _half, _hold_still, _in_turn, _local, _op, _open_region, _picture_is, _proof, _screen, _selector_closed, _tell, _without, recipe

NAME = 'region.backends'


def expected(ctx):
    """The program that draws it here, as docs/desktops says, and how a person would call it."""
    if ctx.profile.get('session') == 'x11':
        return 'putgd-capture', "put.gd's own cover for X11"
    if 'gnome' in ctx.desktop:
        return 'gnome-shell', "GNOME Shell's, with put.gd's extension"
    if 'kde' in ctx.desktop or 'budgie' in ctx.desktop:
        return 'putgd-region', "put.gd's own layer over the desktop"
    return None


def owner(ctx, box):
    """The program behind the selector at BOX. GNOME Shell tells of the one it draws itself; its pid is put.gd's, who asked for it."""
    if box.get('gnome_selector'):
        return 'gnome-shell'
    path = ctx.shell("tr '\\0' '\\n' < /proc/%d/cmdline | head -n 1" % int(box['pid']))['stdout'].strip()
    return path.rsplit('/', 1)[-1] or 'nobody'


@recipe(NAME, needs=NEEDS, timeout=240, red=_in_turn)
def selector_of_this_desktop(ctx):
    """The selector is the one meant for this desktop and covers the whole screen; a drag on it takes exactly that area, and then it is gone."""
    program, words = expected(ctx) or ctx.blocked('which selector belongs to this desktop is not written down in this check')
    words = 'the selector over the whole screen is ' + words
    opened = []

    def belongs():
        try:
            box = ctx.geometry('region')
        except (RecipeBlocked, RecipeFailed):       # no selector: a check that says no, and not one that can't look
            ctx.expect(False, 'there is none')
        seen, covers = owner(ctx, box), [round(box[k]) for k in ('x', 'y', 'width', 'height')]
        ctx.note('the selector is drawn by %s, at %s' % (seen, covers))
        right = seen == program and covers == list(map(round, _screen(ctx)))
        ctx.expect(right, words if right else 'it is of %s, at %s' % (seen, covers))
    with _local(ctx):
        _hold_still(ctx)
        area = _half(_screen(ctx))
        x, y, w, h = map(int, area)
        try:
            _each(ctx, lambda: opened.append(_open_region(ctx)), lambda: _proof(ctx, NAME, words, belongs))
            taken = lambda: _proof(ctx, NAME, 'a drag on it takes exactly that area', lambda: _picture_is(ctx, opened[0], area))
            _without(ctx, taken, 'the drag')
            ctx.drag((x, y), (x + w, y + h))
            taken()
            _selector_closed(ctx)
        finally:
            for oid in opened:
                if _op(ctx, oid)['state'] in ('accepted', 'acquiring'):
                    _call(ctx, 'operation.cancel', {'id': oid})
    _tell(ctx)
