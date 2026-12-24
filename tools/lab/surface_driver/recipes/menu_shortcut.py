"""A capture shortcut that is pressed while put.gd's tray menu is open."""
from __future__ import annotations

import time

from tools.lab.surface_driver import seen, tray_pixels
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.target import input_release, qcodes

from . import in_turn, tray

GONE = 'the shortcut for an area closes the menu first: the picture shows what lay behind it'
KEPT = 'the shortcut for the desktop leaves the menu open: it is in the picture'


def place(before, opened):
    """The middle of the menu that has come up between two pictures of the screen, or None. The clock and the icon are smaller, and a
    menu's edge has a shadow and round corners."""
    boxes = [b for b in tray_pixels.changed(before, opened, (0, 0, 0, 0)) if b[2] - b[0] >= 80 and b[3] - b[1] >= 120]
    if not boxes:
        return None
    x0, y0, x1, y1 = max(boxes, key=lambda b: (b[2] - b[0]) * (b[3] - b[1]))
    return x0 + 16, y0 + 16, x1 - 16, y1 - 16


def quiet_screen(ctx):
    """The screen once put.gd's banners are gone and nothing comes or goes. At its first start put.gd tells about the file manager's menu,
    right where its own menu opens (Kubuntu, 2026-12-24)."""
    ctx._try_clear_screen()

    def still():
        first = seen.screen(ctx)
        time.sleep(1)
        second = seen.screen(ctx)
        return second if seen.alike(first, second) > .9995 else None     # the clock may go on
    return ctx.wait(still, 'nothing moves on the screen', timeout=20)


def _press(ctx, action):
    # Not ctx.keys: that wants one of put.gd's windows in front, and here the desktop's menu is.
    with input_release(ctx.review, label='a key chord'):
        ctx.target.key(qcodes(tray.CHORDS[action]))


@recipe('shortcut.closes-tray-menu', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def closes_tray_menu(ctx):
    """Over the open menu the area shortcut starts a selection without it, and the desktop shortcut takes a picture with it."""
    with tray._local(ctx, notifications=False, desktop_menu=True):
        for action in ('region', 'desktop'):
            bound = tray._bound(ctx, action).get('shortcuts', {}).get('bindings', {}).get(action, {})
            ctx.expect(bound.get('bound'), 'the shortcut is bound: ' + action)
        ctx._operation = None

        def is_open(before, box):
            return seen.alike(seen.screen(ctx).crop(box), before.crop(box)) < seen.SHARE

        def picture(action, menu=True):
            """What the shortcut for ACTION saved of the place of the menu, that place without the menu, and with it."""
            before = quiet_screen(ctx)
            in_turn.picture(ctx, 'without-the-menu', before)
            tray._menu(ctx)
            time.sleep(.5)
            opened = seen.screen(ctx)
            box = place(before, opened)
            if not box or not is_open(before, box):
                ctx.blocked('the place of the menu could not be told from the screen')
            behind, over = before.crop(box), opened.crop(box)
            try:
                if not menu:
                    tray._dismiss_menu(ctx, keys=False)
                    ctx.wait(lambda: not is_open(before, box), 'the menu is closed by hand')
                else:
                    tray._menu_frame(ctx, 'menu-open')
                previous = {o['id'] for o in tray._recent(ctx)}
                _press(ctx, action)
                operation = tray._new_operation(ctx, previous, action)
                ctx._operation = operation['id']
                if action == 'region':
                    ctx.wait(lambda: tray._recent_state(ctx, operation['id']) not in tray.TERMINAL and tray._selector(ctx), 'the selector is on the screen', timeout=8)
                    ctx.frame('selector')
                    ctx.drag_drawn(box[:2], box[2:], 0, lambda _picture: True)
                settled = tray._settled(ctx, operation)
                ctx.expect(settled['state'] == 'completed', 'the capture is finished')
                saved = seen.picture(ctx, tray._saved_paths(ctx, settled)[0])
                if action == 'desktop':
                    saved = saved.crop(box)
                ctx.expect(saved.size == behind.size, 'the picture has the size of what was chosen')
            finally:
                if ctx._operation and tray._recent_state(ctx, ctx._operation) not in tray.TERMINAL:
                    ctx.call('operation.cancel', {'id': ctx._operation}, cleanup=True)
                    time.sleep(1)
                if is_open(before, box):
                    tray._dismiss_menu(ctx, keys=False)
                    time.sleep(1)
            return saved, behind, over

        # The deliberate failure presses the shortcut that leaves the menu open.
        pressed = {'action': 'region', 'menu': True}

        def closed():
            saved, behind, _ = picture(pressed['action'])
            in_turn.picture(ctx, 'place-of-the-menu', saved)
            alike = seen.alike(saved, behind)
            in_turn.found(ctx, shortcut=pressed['action'], like_the_screen_without_the_menu=round(alike, 3))
            ctx.expect(alike >= seen.SHARE, GONE)
        in_turn.look(ctx, lambda: pressed.update(action='desktop'), closed, lambda: pressed.update(action='region'), shows=GONE, kept='place-of-the-menu')

        def left_open():
            saved, _, over = picture('desktop', pressed['menu'])
            in_turn.picture(ctx, 'menu-in-the-picture', saved)
            alike = seen.alike(saved, over)
            in_turn.found(ctx, shortcut='desktop', menu_open_when_pressed=pressed['menu'], like_the_open_menu=round(alike, 3))
            ctx.expect(alike >= seen.SHARE, KEPT)
        in_turn.look(ctx, lambda: pressed.update(menu=False), left_open, lambda: pressed.update(menu=True), shows=KEPT, kept='menu-in-the-picture')
    in_turn.end(ctx)
