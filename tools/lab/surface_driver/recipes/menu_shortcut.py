"""A capture shortcut that is pressed while put.gd's tray menu is open."""
from __future__ import annotations

import time
from contextlib import contextmanager

from tools.lab.surface_driver import seen, tray_pixels
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, Stopped, recipe
from tools.lab.surface_driver.target import input_release, qcodes

from . import in_turn, tray

GONE = 'the shortcut for an area closes the menu first: the picture shows what lay behind it'
KEPT = 'the shortcut for the desktop leaves the menu open: it is in the picture'
# Cinnamon gives no program a way to close its open tray menu (#3884): there put.gd says what to do, and that has to work.
ASKS = "the menu stays open, and put.gd's message on the screen asks to close it and try again"
AGAIN = 'with the menu closed, the same shortcut selects an area: the picture shows what lies there'
MESSAGE = 'Close it, then try again.'


def place(before, opened):
    """Where the menu has come up between two pictures of the screen, or None. The clock and the icon are smaller. The menu stands at the
    panel, along the top or the bottom, and isn't as wide as a window: the border of one that lost the keyboard changes all around."""
    reach = opened.height // 20 + 48
    boxes = [b for b in tray_pixels.changed(before, opened, (0, 0, 0, 0))
             if 80 <= b[2] - b[0] <= opened.width / 2 and b[3] - b[1] >= 120 and (b[1] <= reach or b[3] >= opened.height - reach)]
    return max(boxes, key=lambda b: (b[2] - b[0]) * (b[3] - b[1]), default=None)


def inner(box):
    """BOX without its edge: a menu has a shadow and round corners."""
    return box and (box[0] + 16, box[1] + 16, box[2] - 16, box[3] - 16)


def shared(saved, shown):
    """Both pictures without what only one of them has. At a scale like 125% a chosen area is up to two pixels larger or smaller."""
    size = min(saved.width, shown.width), min(saved.height, shown.height)
    return saved.crop((0, 0, *size)), shown.crop((0, 0, *size))


def needs_shortcut(ctx, action):
    """The desktop has put.gd's shortcut for ACTION. Where it has no way to take one, this can't be tried."""
    diagnostics = tray._bound(ctx, action)
    status, helper = diagnostics.get('shortcuts', {}), diagnostics.get('capabilities', {}).get('source', {}).get('helper', {})
    bound = status.get('bindings', {}).get(action, {}).get('bound')
    if not status.get('available'):
        profile = tray._profile(ctx)
        ctx.blocked('put.gd has no way to global shortcuts here: ' + profile.get('shortcut_reason', 'the desktop offers none'), profile.get('shortcut_issue'))
    if not bound and helper.get('outdated'):
        ctx.blocked("put.gd's GNOME extension on this machine is too old for the shortcut: " + action, 670)
    ctx.expect(bound, 'the shortcut is bound: ' + action)


def stays_open(ctx):
    """No program can close the tray menu on this desktop."""
    return 'cinnamon' in ctx.desktop


def _begin(ctx):
    """Both shortcuts save on this machine. put.gd's window stays closed: it would change behind the menu when that takes the keyboard."""
    tray._begin(ctx, show_ui=False)
    local = {'destination': 'local', 'profileId': None}
    tray._patch(ctx, {'actions': {action: {**local, 'shortcut': tray.CHORDS[action]} for action in ('region', 'desktop')},
                      'captureDefaults': {**local, 'publicationMode': 'default'},
                      'archive': {'root': ctx.fixture('app-profile').output_dir, 'keepUploads': True,
                                  'folders': {kind: None for kind in ('images', 'videos', 'text', 'other')}},
                      'preferences': {'notifications': stays_open(ctx)}})


def off_the_icon(ctx):
    """A pointer left on the tray icon brings the icon's tooltip, and that comes up where the menu does (Fedora, 2026-12-24)."""
    width, height = seen.screen(ctx).size
    ctx.click_drawn(width // 2, height // 2, 0, lambda image: True, button=None)


def quiet_screen(ctx):
    """The screen once put.gd's banners are gone and nothing comes or goes. At its first start put.gd tells about the file manager's menu,
    right where its own menu opens (Kubuntu, 2026-12-24)."""
    ctx._try_clear_screen()
    off_the_icon(ctx)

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


@recipe('shortcut.closes-tray-menu', desktop_drawn=True, timeout=420, red=in_turn.red)
@in_turn.check
def closes_tray_menu(ctx):
    """Over the open menu the area shortcut starts a selection without it, and the desktop shortcut takes a picture with it.
    Cinnamon keeps its menu open: there put.gd asks to close it, and the area shortcut works after that."""
    _begin(ctx)
    for action in ('region', 'desktop'):
        needs_shortcut(ctx, action)
    ctx._operation = None

    def is_open(before, box):
        return seen.alike(seen.screen(ctx).crop(box), before.crop(box)) < seen.SHARE

    def opened_menu():
        """The screen before put.gd's menu was opened, the screen with it, and the place of the menu."""
        before = quiet_screen(ctx)
        in_turn.picture(ctx, 'without-the-menu', before)
        tray._menu(ctx)
        time.sleep(.5)
        opened = seen.screen(ctx)
        # Without a tree of the menu, tray.py has already looked for it at the icon.
        box = inner(ctx._tray_drawn.box() if tray._by_pixels(ctx) else place(before, opened))
        if not box or not is_open(before, box):
            ctx.blocked('the place of the menu could not be told from the screen')
        return before, opened, box

    def close(before, box):
        tray._dismiss_menu(ctx, keys=False)
        off_the_icon(ctx)       # a tooltip would pass for the menu below, and the click that closes it opens it again
        ctx.wait(lambda: not is_open(before, box), 'the menu is closed by hand')

    @contextmanager
    def tidy(before, box):
        """Puts away what a try leaves. After a failure, trouble with that is only noted: the failure is what the check has to tell.
        The end of the recipe or of the run ends this too."""
        try:
            yield
        except Stopped:
            raise
        except Exception:
            try:
                put_away(before, box)
            except Stopped:
                raise
            except (RecipeFailed, RecipeBlocked) as error:
                ctx.note('not all was put away after the failure: %s' % error)
            raise
        put_away(before, box)

    def put_away(before, box):
        """After a try: no selection is left, and no menu. A banner of put.gd may lie over the place of the menu."""
        if ctx._operation and tray._recent_state(ctx, ctx._operation) not in tray.TERMINAL:
            in_turn.picture(ctx, 'still-selecting', seen.screen(ctx))
            ctx.call('operation.cancel', {'id': ctx._operation})
            time.sleep(1)
        if stays_open(ctx):
            ctx._try_clear_screen()
        if is_open(before, box):
            tray._dismiss_menu(ctx, keys=False)
            time.sleep(1)

    def picture(action, menu=True, says=None):
        """What the shortcut for ACTION saved of the place of the menu, that place without the menu, and with it. SAYS are the words
        for a selection that doesn't start."""
        before, opened, box = opened_menu()
        behind, over = before.crop(box), opened.crop(box)
        with tidy(before, box):
            if not menu:
                close(before, box)
            else:
                tray._menu_frame(ctx, 'menu-open')
            previous = {o['id'] for o in tray._recent(ctx)}
            _press(ctx, action)
            operation = tray._new_operation(ctx, previous, action)
            ctx._operation = operation['id']
            if says:
                # With a menu open put.gd tries for three seconds, and its cover can be there meanwhile. A drag would go to the menu.
                time.sleep(5)
                ctx.expect(tray._recent_state(ctx, operation['id']) not in tray.TERMINAL, says)
            if action == 'region':
                ctx.wait(lambda: tray._recent_state(ctx, operation['id']) not in tray.TERMINAL and tray._selector(ctx), 'the selector is on the screen', timeout=8)
                ctx.frame('selector')
                ctx.drag_drawn(box[:2], box[2:], 0, lambda _picture: True)
            settled = tray._settled(ctx, operation)
            ctx.expect(settled['state'] == 'completed', 'the capture is finished')
            saved = seen.picture(ctx, tray._saved_paths(ctx, settled)[0])
            if action == 'desktop':
                saved = saved.crop(box)
            ctx.expect(all(abs(a - b) <= 2 for a, b in zip(saved.size, behind.size)), 'the picture has the size of what was chosen')
        return saved, behind, over

    # The deliberate failure presses the shortcut that leaves the menu open.
    pressed = {'action': 'region', 'menu': True}

    def closed():
        saved, behind, _ = picture(pressed['action'])
        in_turn.picture(ctx, 'place-of-the-menu', saved)
        alike = seen.alike(*shared(saved, behind))
        in_turn.found(ctx, shortcut=pressed['action'], like_the_screen_without_the_menu=round(alike, 3))
        ctx.expect(alike >= seen.SHARE, GONE)

    def asked():
        before, _, box = opened_menu()
        with tidy(before, box):
            if not pressed['menu']:
                close(before, box)
            known = [n['id'] for n in ctx.notifications() if isinstance(n.get('id'), int)]
            previous = {o['id'] for o in tray._recent(ctx)}
            _press(ctx, 'region')
            ctx._operation = tray._new_operation(ctx, previous, 'region')['id']

            def message():
                return next((n for n in ctx.notifications() if n.get('id') not in known and MESSAGE in n.get('body', '')), None)
            notice = ctx.wait(message, ASKS, timeout=10)
            tray._drawn_notice(ctx, notice)
            in_turn.picture(ctx, 'put-gd-asks', seen.screen(ctx))
            in_turn.found(ctx, message=notice['body'], menu_open=is_open(before, box))
            ctx.expect(is_open(before, box), ASKS)

    def works_again():
        saved, behind, _ = picture('region', menu=not pressed['closed'], says=AGAIN)
        in_turn.picture(ctx, 'after-the-menu-is-closed', saved)
        alike = seen.alike(*shared(saved, behind))
        in_turn.found(ctx, shortcut='region', menu_closed_by_hand=pressed['closed'], like_the_screen_without_the_menu=round(alike, 3))
        ctx.expect(alike >= seen.SHARE, AGAIN)
    if stays_open(ctx):
        pressed['closed'] = True
        in_turn.look(ctx, lambda: pressed.update(menu=False), asked, lambda: pressed.update(menu=True), shows=ASKS, kept='put-gd-asks')
        in_turn.look(ctx, lambda: pressed.update(closed=False), works_again, lambda: pressed.update(closed=True), shows=AGAIN, kept='after-the-menu-is-closed')
    else:
        in_turn.look(ctx, lambda: pressed.update(action='desktop'), closed, lambda: pressed.update(action='region'), shows=GONE, kept='place-of-the-menu')

    def left_open():
        saved, _, over = picture('desktop', pressed['menu'])
        in_turn.picture(ctx, 'menu-in-the-picture', saved)
        alike = seen.alike(*shared(saved, over))
        in_turn.found(ctx, shortcut='desktop', menu_open_when_pressed=pressed['menu'], like_the_open_menu=round(alike, 3))
        ctx.expect(alike >= seen.SHARE, KEPT)
    in_turn.look(ctx, lambda: pressed.update(menu=False), left_open, lambda: pressed.update(menu=True), shows=KEPT, kept='menu-in-the-picture')
    in_turn.end(ctx)
