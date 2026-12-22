"""Captures on two monitors, started with real keys and compared with what each monitor shows.

The ``two-monitors`` fixture puts a different numbered picture on each monitor, and the host
computes what any rectangle of the desktop must look like from the same shapes. Every saved
picture is compared with that, pixel for pixel, so a capture of the wrong monitor, a shifted
rectangle, a wrong size or anything left on top of the picture is a failure.
"""
from __future__ import annotations

import base64
import io
import json
import shlex
import subprocess
import time
from contextlib import contextmanager
from datetime import datetime

from tools.lab.surface_driver.api import Frame, RecipeFailed, recipe
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.target import qcodes

from . import history, outcomes, selectors, tray

KEYS = {'region': 'Ctrl+Shift+F6', 'desktop': 'Ctrl+Shift+F7', 'monitor': 'Ctrl+Shift+F8', 'repeat': 'Ctrl+Shift+F9'}
AWAY = (0, 600, 560)   # head, x, y: a place for the pointer that no picture mark or test region uses


def _wall(ctx):
    return ctx.fixture(next(name for name in ('second-monitor', 'every-monitor', 'two-monitors') if name in ctx.recipe.needs))


def _show(ctx, label):
    """Evidence: the monitors as they look now, arranged as they are on the desktop."""
    wall = _wall(ctx)
    Image, _, _ = image_modules()
    heads = [ctx.target.capture_image(head) for head in range(len(wall.monitors))]
    left, top = min(m['x'] for m in wall.monitors), min(m['y'] for m in wall.monitors)
    both = Image.new('RGB', (max(m['x'] + m['width'] for m in wall.monitors) - left,
                             max(m['y'] + m['height'] for m in wall.monitors) - top))
    for image, m in zip(heads, wall.monitors):
        both.paste(image.convert('RGB'), (m['x'] - left, m['y'] - top))
    _save(ctx, label, both)
    return heads


def _save(ctx, label, image):
    path = ctx.out / 'frames' / ctx.recipe.name / ('%02d-%s.png' % (len(ctx.frames), label))
    path.parent.mkdir(parents=True, exist_ok=True)
    ctx.evidence.frame(image.convert('RGB'), path)
    ctx.frames.append(Frame(label, str(path.relative_to(ctx.out))))


HOTKEY_ONLY = ('repeat', 'copyimage')   # these actions follow another one's output


@contextmanager
def _keys(ctx, keys=None, **preferences):
    """The monitors with put.gd's KEYS (action: chord) bound, notifications off and captures saved locally."""
    wall, keys = _wall(ctx), keys or KEYS
    scope = Scope(ctx)
    before = ctx.call('settings.get')['document']
    wall['keys'] = keys
    try:
        scope.patch({'actions': {action: {**({} if action in HOTKEY_ONLY else {'destination': 'local', 'profileId': None}),
                                          'shortcut': chord} for action, chord in keys.items()},
                     'preferences': {'notifications': False, 'captureDelaySeconds': 0, **preferences}})
        def bound():
            bindings = ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings']
            return all(bindings.get(action, {}).get('bound') for action in keys)
        ctx.wait(bound, 'the desktop bound all %d capture keys' % len(keys), timeout=15, interval=.5)
        yield wall
    finally:
        # A key left bound would start captures in the next recipe.
        scope.patch({'actions': {action: {'shortcut': before['actions'].get(action, {}).get('shortcut', '')} for action in keys},
                     'preferences': {'captureDelaySeconds': 0, 'notifications': before['preferences'].get('notifications', True)}})


def _started(ctx, trigger):
    """The one operation that TRIGGER, a real input, started."""
    before = {o['id'] for o in tray._recent(ctx)}
    trigger()
    fresh = ctx.wait(lambda: [o for o in tray._recent(ctx) if o['id'] not in before], 'the input started a capture', interval=.1)
    ctx.expect(len(fresh) == 1, 'one input starts one capture')
    return fresh[0]


def _press(ctx, wall, action, head=0):
    return _started(ctx, lambda: ctx.key_drawn(wall['keys'][action], head, lambda image: wall.drawn(image, head)))


def _picture(ctx, operation, label):
    """The one picture a finished capture saved, read back from its file and checked against its digest."""
    done = tray._settled(ctx, operation)
    ctx.expect(done['state'] == 'completed' and len(done['items']) == 1,
               'the capture finished with one picture, not ' + done['state'] + ' ' + str((done.get('error') or {}).get('code', '')))
    item = done['items'][0]
    data = outcomes._payload(ctx, item['local']['path'], 'png', item['artifact']['sha256'])
    Image, _, _ = image_modules()
    image = Image.open(io.BytesIO(data)).convert('RGBA')
    _save(ctx, label, image)
    return image


def _same(ctx, picture, expected, what, rect=None):
    """PICTURE is EXPECTED in every pixel. RECT says which part of the desktop it shows, for the pointer."""
    _, ImageChops, _ = image_modules()
    ctx.expect(picture.size == expected.size, '%s is %dx%d; saved %dx%d' % (what, *expected.size, *picture.size))
    box = ImageChops.difference(picture, expected).convert('RGB').getbbox() or ImageChops.difference(
        picture.getchannel('A'), expected.getchannel('A')).getbbox()
    pointer = rect and _wall(ctx).drawn_pointer(rect)
    if box and pointer and all(a >= b for a, b in zip(box[:2], pointer)) and all(a <= b for a, b in zip(box[2:], pointer[2:])):
        ctx.note('%s differs only inside %s, where the guest drew the mouse pointer into its own screen' % (what, box))
        box = None
    if box:
        _save(ctx, 'expected-' + str(len(ctx.frames)), expected)
    ctx.expect(box is None, 'every pixel of %s is what the screen showed%s' % (what, box and '; it differs inside %s' % (box,) or ''))
    ctx.note('%s: %dx%d, compared pixel for pixel' % (what, *picture.size))


def _rect(monitor):
    return [monitor[k] for k in ('x', 'y', 'width', 'height')]


def _desktop(wall):
    left, top = min(m['x'] for m in wall.monitors), min(m['y'] for m in wall.monitors)
    return [left, top, max(m['x'] + m['width'] for m in wall.monitors) - left,
            max(m['y'] + m['height'] for m in wall.monitors) - top]


def _op(ctx, operation):
    return ctx.call('operation.inspect', {'id': operation['id']})


def _read(ctx, image, box):
    """The words on a pill, light on dark: its inside alone, turned dark on white for tesseract."""
    from PIL import ImageOps
    Image, _, _ = image_modules()
    inside = ImageOps.invert(image.convert('L').crop((box[0] + 12, box[1] + 2, box[2] - 12, box[3] - 2)))
    page = Image.new('L', (inside.width + 60, inside.height + 60), 255)
    page.paste(ImageOps.autocontrast(inside), (30, 30))
    return ' '.join(line['text'] for line in tray._ocr(ctx, page))


def _pill(ctx, wall, head, label):
    """Wait for put.gd's countdown on monitor HEAD and nowhere else; returns its box there."""
    other = 1 - head
    seen = []
    def counting():
        images = [ctx.target.capture_image(h) for h in (0, 1)]
        box = wall.pill(images[head], head)
        if box:
            seen[:] = [box, images]
        return bool(box)
    ctx.wait(counting, 'a countdown on monitor %d' % (head + 1), timeout=6, interval=.15)
    box, images = seen
    width = wall.monitors[head]['width']
    ctx.expect(abs((box[0] + box[2]) / 2 - width / 2) <= 2 and box[1] >= 4, 'the countdown is at the top centre')
    ctx.expect(wall.pill(images[other], other) is None, 'the other monitor shows no countdown')
    _save(ctx, label, images[head])
    text = _read(ctx, images[head], box)
    right = 'Capturing in' in text and 'cancel' in text
    ctx.expect(right, 'the countdown reads "Capturing in N · Click to cancel"' + ('' if right else ', not "%s"' % text))
    return box


def _selecting(ctx, wall, operation):
    """Wait until the region selector is up and takes input.

    It draws a hint for two seconds, except on a desktop with animations off (a GNOME guest without
    a GPU), so the hint only shortens the wait. A selector that isn't there fails at the drag.
    """
    ctx.wait(lambda: _op(ctx, operation)['state'] == 'acquiring', 'the region selector opened', timeout=12, interval=.1)
    for _ in range(4):
        if any(wall.pill(ctx.target.capture_image(head), head) for head in range(len(wall.monitors))):
            break
        time.sleep(.25)


def _drag(ctx, wall, operation, rect, head):
    """Select RECT, a rectangle of the whole desktop, with one real drag on monitor HEAD."""
    m, off = wall.monitors[head], wall.get('off', 0)   # a red run drags OFF pixels to the right
    x, y, w, h = rect[0] - m['x'] + off, rect[1] - m['y'], *rect[2:]
    ctx.drag_drawn((x, y), (x + w, y + h), head, lambda image: _op(ctx, operation)['state'] == 'acquiring')
    wall['pointer'] = (m['x'] + x + w, m['y'] + y + h)


def _saved(ctx):
    """What captures leave behind: files in the save folder and History rows."""
    root = ctx.call('settings.get')['document']['archive']['root']
    files = ctx.shell('find ' + shlex.quote(root) + ' -type f ! -name ".*" 2>/dev/null | sort')['stdout'].split('\n')
    return [f for f in files if f], sorted(i['id'] for i in ctx.call('history.list', {'limit': 100})['records'])


def _leaves_nothing(ctx, before, operation, *codes):
    """The capture ended without a picture, with one of CODES, and left no file and no History row."""
    done = tray._settled(ctx, operation)
    ctx.expect(done['state'] != 'completed' and not done.get('items'), 'no picture was taken')
    seen = done['state'] if done['state'] == 'cancelled' else (done.get('error') or {}).get('code')
    ctx.expect(seen in codes, 'the capture ended as ' + ' or '.join(codes) + ('' if seen in codes else ', not ' + str(seen)))
    ctx.expect(_saved(ctx) == before, 'no file and no History row was left')


def _swap(ctx):
    _wall(ctx).set(swap=True)


def _plate(ctx):
    """Leave something that looks like the countdown on the screen while the picture is taken."""
    _wall(ctx).set(plate=True)


def _shift(ctx):
    _wall(ctx)['off'] = 1


def _no_delay(ctx):
    """Turn the delay off again behind the recipe's back: the capture then waits for nothing."""
    Scope(ctx).patch({'preferences': {'captureDelaySeconds': 0}})


def _other_mode(ctx):
    """Select regions the other way: on frozen pictures instead of the live desktop, or the reverse."""
    mode = ctx.call('settings.get')['document']['preferences']['regionSelectionMode']
    Scope(ctx).patch({'preferences': {'regionSelectionMode': 'live' if mode == 'screenshot_first' else 'screenshot_first'}})


def _miss(ctx):
    _wall(ctx)['miss'] = True


@recipe('shortcut.desktop', needs=('two-monitors',), checks=('two.capture-monitor',), named_only=True, red=_swap,
        desktop_drawn=True, timeout=180)
def capture_monitor(ctx):
    """The monitor under the pointer alone at its own size, then the whole desktop."""
    with _keys(ctx) as wall:
        wall.move(*AWAY)
        ctx.break_here()
        _show(ctx, 'both-monitors')
        for head, monitor in enumerate(wall.monitors):
            wall.move(head, 600, 560)
            picture = _picture(ctx, _press(ctx, wall, 'monitor', head), 'saved-monitor-%d' % (head + 1))
            _same(ctx, picture, wall.expected(_rect(monitor)), 'the picture of monitor %d' % (head + 1), _rect(monitor))
        picture = _picture(ctx, _press(ctx, wall, 'desktop'), 'saved-desktop')
        _same(ctx, picture, wall.expected(_desktop(wall)), 'the picture of both monitors', _desktop(wall))


@recipe('shell.capture-delay', needs=('two-monitors',), checks=('two.delay-desktop',), named_only=True, red=_plate, desktop_drawn=True, timeout=180)
def delay_desktop(ctx):
    """The countdown shows on the pointer's monitor, leaves the pointed-at app alone and is not in the picture."""
    with _keys(ctx, captureDelaySeconds=3, captureDelayShortcuts=True) as wall:
        ctx.break_here()
        for head in (0, 1):
            wall.point_at_square(head)
            operation = _press(ctx, wall, 'desktop', head)
            _pill(ctx, wall, head, 'countdown-monitor-%d' % (head + 1))
            _same(ctx, _picture(ctx, operation, 'saved-desktop-%d' % (head + 1)), wall.expected(_desktop(wall)),
                  'the delayed picture of both monitors', _desktop(wall))


@recipe('region.live-mode', 'region.screenshot-first', needs=('two-monitors',), checks=('two.delay-region',), named_only=True,
        red=_no_delay, desktop_drawn=True, timeout=240)
def delay_region(ctx):
    """Live: select, count down, then capture. Screenshot first: count down, freeze, then select."""
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    with _keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True, regionSelectionMode='live') as wall:
        ctx.break_here()
        wall.move(1, 600, 560)
        operation = _press(ctx, wall, 'region', 1)
        _selecting(ctx, wall, operation)
        _drag(ctx, wall, operation, rect, 1)
        ctx.wait(lambda: not wall.pill(ctx.target.capture_image(0), 0), 'the selector closed', interval=.1)
        _pill(ctx, wall, 1, 'countdown-live')
        wall.set(settled=False, repaint=True)   # the picture is taken after the countdown, so it shows this
        _same(ctx, _picture(ctx, operation, 'saved-live'), wall.expected(rect, repaint=True), 'the delayed live region', rect)
        wall.set(repaint=False)
    with _keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True, regionSelectionMode='screenshot_first') as wall:
        wall.move(1, 600, 560)
        operation = _press(ctx, wall, 'region', 1)
        _pill(ctx, wall, 1, 'countdown-screenshot-first')
        time.sleep(5)   # the rest of the countdown
        _selecting(ctx, wall, operation)
        wall.set(settled=False, repaint=True)   # the screen was frozen before this, so the picture doesn't show it
        _drag(ctx, wall, operation, rect, 1)
        _same(ctx, _picture(ctx, operation, 'saved-screenshot-first'), wall.expected(rect), 'the delayed screenshot-first region', rect)
        wall.settle()   # and the repaint did happen


def _changed_while_selecting(ctx, wall, rect, live):
    """Change both monitors while the selector is open, look at them, then select RECT; returns the picture."""
    wall.move(1, 600, 560)
    operation = _press(ctx, wall, 'region', 1)
    _selecting(ctx, wall, operation)
    time.sleep(2.5)   # the hint is gone
    wall.set(settled=False, repaint=True)
    time.sleep(1.5)
    images = _show(ctx, 'changed-under-the-selector')
    ctx.expect(_op(ctx, operation)['state'] == 'acquiring', 'the selector was open all the time')
    for head, image in enumerate(images):
        ctx.expect(wall.drawn(image, head) == live, 'monitor %d %s the change under the selector' % (head + 1, 'shows' if live else 'does not show'))
    _drag(ctx, wall, operation, rect, 1)
    return _picture(ctx, operation, 'saved')


@recipe('region.live-mode', needs=('two-monitors',), red=_other_mode, desktop_drawn=True, timeout=180)
def live_selector(ctx):
    """While a region is selected live, both monitors keep showing the desktop as it is, undimmed, and so does the picture."""
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    with _keys(ctx, regionSelectionMode='live') as wall:
        ctx.break_here()
        _same(ctx, _changed_while_selecting(ctx, wall, rect, True), wall.expected(rect, repaint=True), 'the region selected live', rect)


@recipe('region.screenshot-first', needs=('two-monitors',), red=_other_mode, desktop_drawn=True, timeout=180)
def frozen_selector(ctx):
    """With Screenshot first both monitors stand still while a region is selected, and the picture shows the frozen moment."""
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    with _keys(ctx, regionSelectionMode='screenshot_first') as wall:
        ctx.break_here()
        _same(ctx, _changed_while_selecting(ctx, wall, rect, False), wall.expected(rect), 'the region selected on the frozen picture', rect)
        wall.settle()   # and the change did happen


@recipe('tray.menu-capture-delay', needs=('two-monitors',), checks=('two.delay-cancel',), named_only=True, red=_miss, desktop_drawn=True, timeout=180)
def delay_cancel(ctx):
    """A click on the countdown cancels the capture, and so does an agent's cancel: no file, no History row."""
    with _keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True) as wall:
        ctx.break_here()
        for action, head in (('desktop', 0), ('monitor', 1)):
            wall.move(head, 600, 560)
            before = _saved(ctx)
            operation = _press(ctx, wall, action, head)
            box = _pill(ctx, wall, head, 'countdown-' + action)
            x, y = (box[0] + box[2]) // 2, (box[1] + box[3]) // 2
            if wall.get('miss'):
                y = box[3] + 40
            ctx.click_drawn(x, y, head, lambda image: wall.pill(image, head) is not None)
            time.sleep(6)   # past the end of the countdown
            _leaves_nothing(ctx, before, operation, 'cancelled')
            _show(ctx, 'after-' + action)
        wall.move(0, 600, 560)
        before = _saved(ctx)
        operation = _press(ctx, wall, 'desktop')
        _pill(ctx, wall, 0, 'countdown-agent')
        ctx.call('operation.cancel', {'id': operation['id']})
        wall.settle()   # the countdown is gone
        time.sleep(5)
        _leaves_nothing(ctx, before, operation, 'cancelled')


LOCK = {'hyprland': 'Super+Ctrl+L', 'gnome': 'Super+L', 'kde': 'Super+L', 'budgie': 'Super+L', 'cinnamon': 'Ctrl+Alt+L'}


def _locked(ctx):
    """The desktop's own word on whether it is locked: Hyprland's, Budgie's running lock screen, or logind's.

    Neither Omarchy's lock screen nor Budgie's tells logind.
    """
    return ctx.shell('hyprctl -i 0 locked 2>/dev/null || { pidof -q gtklock && echo yes; } || for s in $(loginctl list-sessions --no-legend | awk \'$4=="seat0"{print $1}\'); '
                     'do loginctl show-session "$s" -p LockedHint --value; done')['stdout'].strip() in ('yes', 'true')


def _unlock(ctx):
    """Unlock a lab guest: through logind, or where its lock screen ignores that, with the guest's published login."""
    ctx.shell('loginctl unlock-session $(loginctl list-sessions --no-legend | awk \'$4=="seat0"{print $1}\')')
    try:
        ctx.wait(lambda: not _locked(ctx), 'the guest unlocked', timeout=5)
    except RecipeFailed:
        # Shift only wakes it. Return would try an empty password, after which Budgie's takes no more keys.
        ctx.target.key(['shift'])
        time.sleep(1)
        for letter in 'putgd-lab':
            ctx.target.key(['minus' if letter == '-' else letter])
        ctx.target.key(['ret'])
        try:
            ctx.wait(lambda: not _locked(ctx), 'the guest unlocked', timeout=10)
        except RecipeFailed:
            ctx.blocked('the guest stayed locked')
    # Locking may also have put the displays to sleep; a key press wakes them.
    ctx.target.key(['shift'])


def _stay_unlocked(ctx):
    _wall(ctx)['unlocked'] = True


@recipe('shortcut.locked-session', needs=('two-monitors',), checks=('two.lock',), named_only=True, red=_stay_unlocked, desktop_drawn=True, timeout=180)
def lock_during_countdown(ctx):
    """Locking the screen while a capture counts down ends it: no picture, no file, no History row."""
    chord = next((keys for name, keys in LOCK.items() if name in ctx.environment['desktop']), None)
    with _keys(ctx, captureDelaySeconds=10, captureDelayShortcuts=True) as wall:
        ctx.break_here()
        wall.move(0, 600, 560)
        before = _saved(ctx)
        operation = _press(ctx, wall, 'desktop')
        _pill(ctx, wall, 0, 'countdown')
        try:
            if not wall.get('unlocked'):
                ctx.key_drawn(chord, 0, lambda image: wall.drawn(image, 0))
                try:
                    ctx.wait(lambda: _locked(ctx), 'the screen locked', timeout=5)
                except RecipeFailed:
                    ctx.blocked('this desktop did not lock with ' + chord)
                # The session says so a moment before the lock screen is up, or the monitors are off.
                ctx.wait(lambda: not any(wall.drawn(ctx.target.capture_image(head), head) for head in (0, 1)),
                         'neither monitor shows the desktop any more', timeout=8, interval=.3)
                _show(ctx, 'locked')
            _leaves_nothing(ctx, before, operation, 'session_locked')
            started = {o['id'] for o in tray._recent(ctx)}
            ctx.target.key(qcodes(KEYS['monitor']))   # the lock screen has the keyboard: a hotkey starts nothing
            time.sleep(1.5)
            ctx.expect({o['id'] for o in tray._recent(ctx)} == started, 'a hotkey does nothing while the screen is locked')
            ctx.expect(_locked(ctx), 'the screen was still locked')
        finally:
            if _locked(ctx):
                _unlock(ctx)
        wall.settle()


def _another(ctx):
    """Take another region, so the last region is no longer the one the recipe repeats."""
    wall = _wall(ctx)
    m = wall.monitors[1]
    _region(ctx, wall, [m['x'] + 320, m['y'] + 260, 413, 307], 1)


def _region(ctx, wall, rect, head):
    wall.move(head, 600, 560)
    operation = _press(ctx, wall, 'region', head)
    _selecting(ctx, wall, operation)
    _drag(ctx, wall, operation, rect, head)
    return _picture(ctx, operation, 'saved-region')


@recipe('region.drag', needs=('two-monitors',), checks=('two.repeat-region',), named_only=True, red=_another, desktop_drawn=True, timeout=240)
def repeat_region(ctx):
    """Repeat last region takes the same area again, wherever the pointer is, and shows the screen as it is now.

    With no region to repeat, or on another monitor layout, it says so and takes nothing.
    """
    a, m = _wall(ctx).monitors
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    if ctx.call('capabilities')['source']['capture']['repeat'].get('remembered'):
        Scope(ctx).restart()   # put.gd forgets the region when it quits
    with _keys(ctx, regionSelectionMode='live') as wall:
        before = _saved(ctx)
        _leaves_nothing(ctx, before, _press(ctx, wall, 'repeat'), 'repeat_unavailable')
        first = _region(ctx, wall, rect, 1)
        _same(ctx, first, wall.expected(rect), 'the region on monitor 2', rect)
        ctx.break_here()
        wall.move(*AWAY)   # on the other monitor
        again = _picture(ctx, _press(ctx, wall, 'repeat'), 'repeated')
        _same(ctx, again, first, 'the repeated region')
        wall.set(repaint=True)
        _same(ctx, _picture(ctx, _press(ctx, wall, 'repeat'), 'repeated-after-change'), wall.expected(rect, repaint=True),
              'the region repeated after the screen changed', rect)
        before = _saved(ctx)
        sizes = '%dx%d+0+0,%dx%d' % (a['width'], a['height'], m['width'], m['height'])
        # The desktop may swap the two full-screen pictures when the monitors move, so from here on
        # what a monitor shows is read from the monitor itself.
        def press():
            wall.move(*AWAY)
            return _started(ctx, lambda: ctx.key_drawn(wall['keys']['repeat'], 0, lambda image: True))
        wall.place(sizes + '+0+%d' % a['height'])
        _leaves_nothing(ctx, before, press(), 'repeat_layout_changed')
        wall.place(sizes + '+%d+%d' % (m['x'], m['y']))
        time.sleep(2)
        again = _picture(ctx, press(), 'repeated-on-the-old-layout')
        _same(ctx, again, ctx.target.capture_image(1).convert('RGBA').crop((200, 180, 613, 487)), 'the region repeated once the monitors were back')


@recipe('region.multi-display', needs=('two-monitors',), red=_shift, desktop_drawn=True, timeout=240)
def drag_across(ctx):
    """The selector covers both monitors: a drag on either, and one from the first into the second."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        ctx.break_here()
        first = wall.monitors[0]
        for head, monitor in enumerate(wall.monitors):
            rect = [monitor['x'] + 240, monitor['y'] + 200, 301, 203]
            _same(ctx, _region(ctx, wall, rect, head), wall.expected(rect), 'the region on monitor %d' % (head + 1), rect)
        rect = [first['x'] + 1000, 300, 700, 200]
        _same(ctx, _region(ctx, wall, rect, 0), wall.expected(rect), 'the region dragged across both monitors', rect)


@recipe('region.key-tab', needs=('two-monitors',), red=_shift, desktop_drawn=True, timeout=240)
def tab_between(ctx):
    """Tab and Shift+Tab carry the selection to the other monitor at its size and place there."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        ctx.break_here()
        for keys in (('Tab',), ('Tab', 'Shift+Tab'), ('Shift+Tab',)):
            wall.move(0, 600, 560)
            operation = _press(ctx, wall, 'region', 0)
            _selecting(ctx, wall, operation)
            for key in ('Right', *(['Right'] if wall.get('off') else []), *keys, 'Return'):
                ctx.key_drawn(key, 0, lambda image: _op(ctx, operation)['state'] == 'acquiring')
                time.sleep(.3)
            a, b = wall.monitors
            x, y, w, h = a['width'] // 4, a['height'] // 4, a['width'] // 2, a['height'] // 2
            to = b if len(keys) == 1 else a
            rect = [to['x'] + min(x, to['width'] - w), to['y'] + min(y, to['height'] - h), w, h]
            _same(ctx, _picture(ctx, operation, 'saved-' + '-'.join(keys)), wall.expected(rect), 'the region after ' + ', '.join(keys), rect)


def _stay(ctx):
    _wall(ctx)['place'] = lambda spec: None


@recipe('event.display-changed', needs=('two-monitors',), red=_stay, desktop_drawn=True, timeout=180)
def display_changed(ctx):
    """Moving a monitor while a region is being selected ends the selection and leaves nothing behind."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        ctx.break_here()
        wall.move(0, 600, 560)
        before = _saved(ctx)
        operation = _press(ctx, wall, 'region', 0)
        _selecting(ctx, wall, operation)
        a, b = wall.monitors
        wall.place('%dx%d+0+0,%dx%d+0+%d' % (a['width'], a['height'], b['width'], b['height'], a['height']))
        time.sleep(3)
        state = _op(ctx, operation)
        if state['state'] not in tray.TERMINAL:
            ctx.call('operation.cancel', {'id': operation['id']})
            ctx.expect(False, 'the selection ended when the monitor moved, not ' + state['state'])
        _leaves_nothing(ctx, before, operation, 'display_changed')


@recipe('region.key-enter', needs=('two-monitors',), red=_swap, desktop_drawn=True, timeout=180)
def enter_whole_monitor(ctx):
    """Enter takes the selection, or without one the whole monitor the pointer is on."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        ctx.break_here()
        for head in (0, 1):
            wall.move(head, 600, 560)
            operation = _press(ctx, wall, 'region', head)
            _selecting(ctx, wall, operation)
            _show(ctx, 'selecting-on-monitor-%d' % (head + 1))
            ctx.key_drawn('Return', head, lambda image: _op(ctx, operation)['state'] == 'acquiring')
            rect = _rect(wall.monitors[head])
            _same(ctx, _picture(ctx, operation, 'saved-monitor-%d' % (head + 1)), wall.expected(rect),
                  'the whole of monitor %d, where the pointer is' % (head + 1), rect)
        m = wall.monitors[0]
        wall.move(0, 600, 560)
        operation = _press(ctx, wall, 'region')
        _selecting(ctx, wall, operation)
        for key in ('Right', 'Return'):   # an arrow key starts with the middle of the monitor
            ctx.key_drawn(key, 0, lambda image: _op(ctx, operation)['state'] == 'acquiring')
            time.sleep(.3)
        rect = [m['x'] + m['width'] // 4, m['y'] + m['height'] // 4, m['width'] // 2, m['height'] // 2]
        _same(ctx, _picture(ctx, operation, 'saved-selection'), wall.expected(rect), 'the selection taken with Enter', rect)


class Menu:
    """A popup driven as a person does: by the words drawn on it. The same way for the tray and the window."""

    def __init__(self, ctx, head=0, layout=4):
        self.ctx, self.head, self.layout, self.before = ctx, head, layout, ctx.target.capture_image(head)
        self.row = None   # the height of the row pressed last

    def _lines(self):
        """The popup's text, read once it has stopped changing. Everything that changed since BEFORE is the popup;
        without a BEFORE it is all the monitor shows."""
        ctx, (Image, ImageChops, _) = self.ctx, image_modules()
        from PIL import ImageFilter
        def settled():
            one = ctx.target.capture_image(self.head)
            time.sleep(.3)
            two = ctx.target.capture_image(self.head)
            changed = None if self.before is None else ImageChops.difference(
                two.convert('RGB'), self.before.convert('RGB')).convert('L').point(lambda v: 255 if v > 12 else 0)
            box = (0, 0, *two.size) if changed is None else changed.getbbox()
            same = ImageChops.difference(one.convert('RGB'), two.convert('RGB')).getbbox() is None
            return (two, changed, box) if same and box and box[3] - box[1] > 30 else None
        image, changed, box = ctx.wait(settled, 'the menu is drawn', timeout=8)
        page = image.convert('RGB')
        if changed is not None:
            # A row of the menu that was there before, at the same height, would be read as one line with the new row.
            near = changed.reduce(8).point(lambda v: 255 if v else 0).filter(ImageFilter.MaxFilter(5))
            near = near.resize((near.width * 8, near.height * 8), Image.NEAREST).crop((0, 0, *image.size))
            colours = page.crop(box).getcolors(1 << 24)
            page = Image.composite(page, Image.new('RGB', image.size, max(colours)[1]), near)
        # Only what differs from its surroundings: tesseract skips the rows of a submenu on a darker ground.
        page = page.crop(box).convert('L')
        page = ImageChops.difference(page, page.filter(ImageFilter.MedianFilter(21))).point(lambda v: max(0, 255 - 2 * v))
        lines = tray._ocr(ctx, page, self.layout)
        for line in lines:
            line['rect'][0] += box[0]
            line['rect'][1] += box[1]
        return image, lines

    def find(self, label):
        """(capture, line) of the one row that reads LABEL."""
        ctx, read = self.ctx, []
        def look():
            image, lines = self._lines()
            wanted = ''.join(label.lower().split())
            read[:] = [line['text'] for line in lines]
            texts = [''.join(line['text'].lower().split()) for line in lines]
            # "Capture region" is a row of its own beside "Capture region & edit".
            found = [line for line, text in zip(lines, texts) if text == wanted] or [line for line, text in zip(lines, texts) if wanted in text]
            return (image, found[0]) if len(found) == 1 else None
        try:
            return ctx.wait(look, 'the menu shows "%s"' % label, timeout=10)
        except RecipeFailed:
            _save(ctx, 'menu-without-row', ctx.target.capture_image(self.head))
            raise RecipeFailed('the menu shows "%s" once; it reads: %s' % (label, ' | '.join(read)))

    def press(self, label, evidence=None):
        """Click the row that reads LABEL."""
        ctx = self.ctx
        _, ImageChops, _ = image_modules()
        # GNOME scrolls an opened submenu when the menu is taller than the monitor, and remembers how far.
        wheels = ['wheel-down', 'wheel-up'] if self.row is not None and 'gnome' in ctx.environment['desktop'] else []
        while True:
            try:
                image, line = self.find(label)
                break
            except RecipeFailed:
                if not wheels:
                    raise
            wheel, size = wheels.pop(0), ctx.target.capture_image(self.head).size
            for down in (True, False) * 4:
                ctx.target.pointer(self.column, self.row + 30, *size, down=down, button=wheel, head=self.head)
        if self.row is not None:
            # Along the row into its submenu, then down: the straight way crosses other rows, which close it.
            x, _, w, _ = line['rect']
            ctx.target.pointer(min(image.width - 1, x + w + 6), self.row, image.width, image.height, head=self.head)
            image, line = self.find(label)   # the row may be lit now
        if evidence:
            _save(ctx, evidence, image)
        x, y, w, h = line['rect']
        box = (x, y, x + w, y + h)
        self.row, self.column, self.before = y + h // 2, x + w // 2, image
        # A hand glides onto the row. Qt may ignore a click right after a jump into a submenu that just opened.
        for step in (18, 12, 6, 0):
            ctx.target.pointer(min(image.width - 1, self.column + step), self.row, image.width, image.height, head=self.head)
            time.sleep(.08)
        time.sleep(.3)
        image = ctx.target.capture_image(self.head)   # with the row lit
        ctx.click_drawn(x + w // 2, y + h // 2, self.head, lambda now: ImageChops.difference(
            now.convert('RGB').crop(box), image.convert('RGB').crop(box)).getbbox() is None)
        time.sleep(.3)   # Plasma may take a click that moves on at once for one on the row it moves to
        # Rest beside the words, where the pointer can't cover the row that is read next.
        ctx.target.pointer(max(1, x - 24), y + h // 2, image.width, image.height, head=self.head)


@contextmanager
def _tray(ctx):
    """put.gd's tray menu, opened with a real right-click on its icon."""
    pixels = tray._profile(ctx).get('pixels')
    if not pixels:
        menu = Menu(ctx)
        tray._icon_input(ctx, 'right')
        yield menu
        return
    def idle():
        # The icon shows how the last capture went for a moment before it is itself again.
        rows = [ctx.tray(pixels=True), time.sleep(1), ctx.tray(pixels=True)]
        one, two = ([p['sha256'] for p in row[0].get('icon_pixmaps', [])] if len(row) == 1 else None for row in (rows[0], rows[2]))
        return one and one == two and not rows[2][0].get('tooltip', {}).get('title', '').startswith(tray.TRAY_TITLES)
    ctx.wait(idle, 'the tray icon is idle', timeout=30)
    glyphs, item = tray._published_glyphs(ctx)
    with tray._tray_shown(ctx, item):
        found, panel, _ = tray._pixel_icon(ctx, glyphs)
        x, y, w, h = found['rect']
        menu = Menu(ctx)
        ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: tray._same_icon(image, panel, glyphs, found['rect']), button='right')
        try:
            yield menu
        except BaseException:
            for _ in range(2):   # an open menu would cover the icon for the next recipe
                ctx.target.key(['esc'])
            raise


def _capture_button(ctx):
    """The window's Capture region button, on monitor 1: (its accessible node, x and y of its arrow)."""
    _, node, (x, y) = history._window_node(ctx, 'history', {'name': 'Capture region'})
    return node, x + node['rect'][2] / 2 - 9, y


@contextmanager
def _window_menu(ctx, how='right-click'):
    """The menu of the window's Capture region button, opened by a person: right-click, its arrow or Alt+Down."""
    _use_monitor_1(ctx)
    window = Menu(ctx, layout=11)
    window.before = None
    ctx.view('ui.show', {'view': 'history'})
    time.sleep(1)
    image, line = window.find('Capture region')
    x, y, w, h = line['rect']
    if how == 'right-click':
        menu = Menu(ctx)
        ctx.click_drawn(x + w // 2, y + h // 2, 0, lambda now: True, button='right')
    elif how == 'arrow':
        _, x, y = _capture_button(ctx)
        menu = Menu(ctx)
        ctx.click_drawn(x, y, 0, lambda now: True)
    else:
        window.press('History')   # the tab of the page that is shown: the window has the keyboard now
        query = {'owned': True, 'visible': True, 'showing': True, 'name': 'Capture region', 'states': {'focused': True},
                 'pid': ctx.geometry('history')['pid']}
        for _ in range(25):
            if ctx.accessible(query):
                break
            ctx.key_drawn('Tab', 0, lambda now: True)
            time.sleep(.2)
        else:
            ctx.expect(False, 'Tab reaches the Capture region button')
        menu = Menu(ctx)
        ctx.key_drawn('Alt+Down', 0, lambda now: True)
    yield menu


def _shown_monitor(ctx, picture, head, what):
    """PICTURE is monitor HEAD as its own display shows it, but for a clock that may tick."""
    _, ImageChops, _ = image_modules()
    screen = ctx.target.capture_image(head).convert('RGB')
    ctx.expect(picture.size == screen.size, '%s is %dx%d; saved %dx%d' % (what, *screen.size, *picture.size))
    changed = ImageChops.difference(picture.convert('RGB'), screen).convert('L').point(lambda v: 255 if v > 8 else 0)
    share = changed.histogram()[255] / (screen.width * screen.height)
    if share >= .005:
        _save(ctx, 'expected-screen', screen)
    ctx.expect(share < .005, '%s is what monitor %d shows; %.1f%% of it differs' % (what, head + 1, 100 * share))


def _use_monitor_1(ctx):
    """Point at monitor 1, where the desktop then opens the next window."""
    wall = _wall(ctx)
    wall.move(0, 600, 560)
    time.sleep(.5)
    if 'kde' in ctx.environment['desktop']:
        # Plasma opens it beside the active window instead, so click the empty desktop there.
        ctx.click_drawn(600, 560, 0, lambda image: True)
        time.sleep(.5)


def _hotkey_rows(ctx):
    """Settings lists both captures under Hotkeys, without a key until the user sets one."""
    _use_monitor_1(ctx)
    ctx.view('ui.show', {'view': 'settings'})
    time.sleep(1)
    window = Menu(ctx, layout=11)
    window.before = None
    window.press('Hotkeys')
    def listed():
        image, lines = window._lines()
        unset = [y + h / 2 for x, y, w, h in (line['rect'] for line in lines if 'not set' in line['text'].lower())]
        rows = [line for line in lines if line['text'].lower().startswith(('capture monitor', 'repeat last region'))]
        return image if len(rows) == 2 and all(any(abs(y - r['rect'][1] - r['rect'][3] / 2) < 14 for y in unset) for r in rows) else None
    try:
        _save(ctx, 'hotkeys', ctx.wait(listed, 'both captures have a row under Hotkeys that says "Not set"', timeout=15))
    except RecipeFailed:
        _save(ctx, 'hotkeys', ctx.target.capture_image(0))
        raise


def _waited(ctx, operation):
    """Seconds from the start of a finished capture until its file was written, by the guest's clock."""
    done = _op(ctx, operation)
    written = float(ctx.shell('stat -c %.3Y ' + shlex.quote(done['items'][0]['local']['path']))['stdout'])
    return written - datetime.fromisoformat(done['created'].replace('Z', '+00:00')).timestamp()


def _from(ctx, opened, label, evidence=None, **how):
    """Start the capture called LABEL from the tray's or the window's menu."""
    with opened(ctx, **how) as menu:
        if opened is _tray:
            menu.press('Other captures')
        return _started(ctx, lambda: menu.press(label, evidence))


def _repeat_from(ctx, wall, opened, ways=({},)):
    """Repeat last region from the menu, opened in each of WAYS, after a region on monitor 2."""
    m = wall.monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    _same(ctx, _region(ctx, wall, rect, 1), wall.expected(rect), 'the region on monitor 2', rect)
    ctx.break_here()
    for how in ways:
        _same(ctx, _picture(ctx, _from(ctx, opened, 'Repeat last region', 'menu', **how), 'repeated'), wall.expected(rect),
              'the region repeated from the menu' + ''.join(', opened with ' + v for v in how.values()), rect)


def _monitor_from(ctx, wall, opened, seconds=0):
    """Capture monitor from the menu on monitor 1, SECONDS after the click."""
    operation = _from(ctx, opened, wall.get('row', 'Capture monitor'), 'capture-menu')
    if seconds:
        time.sleep(1.5)
        _save(ctx, 'countdown', ctx.target.capture_image(0))
    _shown_monitor(ctx, _picture(ctx, operation, 'saved-monitor'), 0, 'the picture of the monitor with the menu')
    waited = _waited(ctx, operation)
    ctx.expect(seconds <= waited < seconds + 2, 'Capture monitor waited for %d seconds; it took %.1f' % (seconds, waited))


def _delay_from(ctx, wall, opened, delays):
    """Choose each of DELAYS in the menu and take a picture with it. A hotkey takes its own at once."""
    now = 0
    for number, seconds in enumerate(delays):
        with opened(ctx) as menu:
            menu.press('Capture delay', 'menu')
            if now:
                menu.find('Hotkeys capture at once')
            menu.press('%d seconds' % seconds if seconds else 'None', 'delay-menu')
            ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == seconds,
                     'Capture delay is %d seconds' % seconds)
        now = seconds
        if not number:
            ctx.break_here()
            m = wall.monitors[1]
            wall.move(1, 600, 560)
            operation = _press(ctx, wall, 'monitor', 1)
            _same(ctx, _picture(ctx, operation, 'saved-by-hotkey'), wall.expected(_rect(m)), 'the picture taken with the hotkey', _rect(m))
            waited = _waited(ctx, operation)
            ctx.expect(waited < 2, 'the hotkey did not wait for the %d seconds; it took %.1f' % (seconds, waited))
        _monitor_from(ctx, wall, opened, seconds)


@recipe('tray.menu-capture-monitor', 'shell.command-capture-monitor', needs=('second-monitor',), checks=('two.menus',), named_only=True,
        red=_another, desktop_drawn=True, timeout=600)
def menus(ctx):
    """Capture delay, Capture monitor and Repeat last region do what they say in the tray menu and in the window's menu.

    Both captures have a row without a key under Hotkeys, and a hotkey takes its picture at once whatever the delay.
    """
    _hotkey_rows(ctx)
    with _keys(ctx, regionSelectionMode='live') as wall:
        _repeat_from(ctx, wall, _tray)
        _delay_from(ctx, wall, _tray, (10, 0))
        _repeat_from(ctx, wall, _window_menu)
        _delay_from(ctx, wall, _window_menu, (3, 0))


def _row_beside(ctx):
    """Press the row below or above it, Capture desktop: what the menu would do if the row took the wrong thing."""
    _wall(ctx)['row'] = 'Capture desktop'


@recipe('tray.menu-capture-monitor', needs=('second-monitor',), red=_row_beside, desktop_drawn=True, timeout=180)
def tray_monitor(ctx):
    """Capture monitor in the tray menu takes the monitor with the menu, and no other."""
    with _keys(ctx) as wall:
        ctx.break_here()
        _monitor_from(ctx, wall, _tray)


@recipe('tray.menu-repeat', needs=('second-monitor',), red=_another, desktop_drawn=True, timeout=180)
def tray_repeat(ctx):
    """Repeat last region in the tray menu takes the same area again."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        _repeat_from(ctx, wall, _tray)


@recipe('tray.menu-capture-delay', needs=('second-monitor',), red=_no_delay, desktop_drawn=True, timeout=300)
def tray_delay(ctx):
    """Each Capture delay in the tray menu delays the next capture from it by that much. Hotkeys skip it, and the menu says so."""
    with _keys(ctx) as wall:
        _delay_from(ctx, wall, _tray, (3, 5, 10, 0))


@recipe('shell.command-capture-monitor', needs=('second-monitor',), red=_row_beside, desktop_drawn=True, timeout=180)
def window_monitor(ctx):
    """Capture monitor in the window's Capture region menu takes the monitor with the window, and no other."""
    with _keys(ctx) as wall:
        ctx.break_here()
        _monitor_from(ctx, wall, _window_menu)


@recipe('shell.region-menu', needs=('second-monitor',), red=_another, desktop_drawn=True, timeout=240)
def window_repeat(ctx):
    """The Capture region menu opens with a right-click, its arrow and Alt+Down, and Repeat last region takes the area again."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        _repeat_from(ctx, wall, _window_menu, [{'how': way} for way in ('right-click', 'arrow', 'Alt+Down')])


@recipe('shell.capture-delay', needs=('second-monitor',), red=_no_delay, desktop_drawn=True, timeout=300)
def window_delay(ctx):
    """Each Capture delay in the Capture region menu delays the next capture from it by that much."""
    with _keys(ctx) as wall:
        _delay_from(ctx, wall, _window_menu, (3, 5, 10, 0))


def _current_extension(ctx):
    """Nothing to change: the red run goes to a guest whose extension is up to date, which allows what must be refused."""


def _outdated(ctx, version):
    """This guest runs put.gd's extension of an older build, whose number is VERSION."""
    if 'gnome' not in ctx.environment['desktop']:
        ctx.blocked('only GNOME has a put.gd extension')
    helper = ctx.call('capabilities')['source']['helper']
    if not ctx.red and (not helper.get('outdated') or helper.get('extensionVersion') != version):
        ctx.blocked('needs an older extension loaded: tools/lab/old_gnome_extension.py RUN %d' % version)


NEEDS_NEWER = ('Update the put.gd GNOME extension to capture one monitor, repeat a region or delay a capture. '
               'Log out and back in once to load the new version.')


def _says(ctx, text):
    """Wait until monitor 1 shows TEXT, read off the screen."""
    def words(value):
        return value.lower().replace('.', ' ').replace(',', ' ').split()
    shown, wanted, read = Menu(ctx, layout=11), words(text), []
    shown.before = None
    def said():
        image, lines = shown._lines()
        read[:] = [' '.join(line['text'] for line in lines), image]
        seen = words(read[0])
        return sum(word in seen for word in wanted) >= .9 * len(wanted)
    try:
        ctx.wait(said, 'the screen shows "%s"' % text, timeout=15, interval=1)
    except RecipeFailed:
        _save(ctx, 'message', read[1])
        raise RecipeFailed('put.gd says "%s"; the screen reads: %s' % (text, read[0][:400]))
    _save(ctx, 'message', read[1])


@recipe('shell.command-capture-monitor', needs=('second-monitor',), checks=('two.gnome-outdated',), named_only=True, red=_current_extension,
        desktop_drawn=True, timeout=300)
def gnome_outdated(ctx):
    """With an extension from before these captures, one monitor, a repeat and a delay are refused and put.gd says why.

    Window and desktop pictures still work.
    """
    _outdated(ctx, 19)
    ctx.break_here()
    wall, before = _wall(ctx), _saved(ctx)
    m = wall.monitors[1]
    with _window_menu(ctx) as menu:
        operation = _started(ctx, lambda: menu.press('Capture monitor', 'menu'))
    _says(ctx, NEEDS_NEWER)
    _leaves_nothing(ctx, before, operation, 'helper_outdated')
    # From the tray: the notification covers the window's button.
    with _tray(ctx) as menu:
        menu.press('Other captures')
        operation = _started(ctx, lambda: menu.press('Repeat last region'))
    _leaves_nothing(ctx, before, operation, 'helper_outdated')
    with _tray(ctx) as menu:
        menu.press('Capture delay')
        menu.press('3 seconds')
    ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == 3, 'Capture delay is 3 seconds')
    with _tray(ctx) as menu:
        menu.press('Other captures')
        operation = _started(ctx, lambda: menu.press('Capture desktop'))
    _leaves_nothing(ctx, before, operation, 'helper_outdated')
    with _tray(ctx) as menu:
        menu.press('Capture delay')
        menu.press('None')
    ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == 0, 'Capture delay is off')
    with _tray(ctx) as menu:
        menu.press('Other captures')
        operation = _started(ctx, lambda: menu.press('Capture desktop'))
    picture = _picture(ctx, operation, 'saved-desktop')
    left, top = m['x'] - _desktop(wall)[0], m['y'] - _desktop(wall)[1]
    _same(ctx, picture.crop((left, top, left + m['width'], top + m['height'])), wall.expected(_rect(m)), 'monitor 2 in the desktop picture', _rect(m))
    # The picture on monitor 2 is a window: click it, and it is the active one.
    ctx.click_drawn(600, 560, 1, lambda image: wall.drawn(image, 1))
    with _tray(ctx) as menu:
        menu.press('Other captures')
        operation = _started(ctx, lambda: menu.press('Capture window'))
    _same(ctx, _picture(ctx, operation, 'saved-window'), wall.expected(_rect(m)), 'the picture of the active window', _rect(m))


def _clipboard_picture(ctx):
    """The picture on the guest's clipboard, as another app reads it, or None."""
    reply = ctx.shell('wl-paste --type image/png | base64 -w0')
    Image, _, _ = image_modules()
    try:
        return Image.open(io.BytesIO(base64.b64decode(reply['stdout']))).convert('RGBA')
    except OSError:   # no picture there
        return None


@recipe('shell.command-capture-region', 'tray.menu-capture-region', 'tray.menu-copy-image', 'region.key-esc', needs=('second-monitor',),
        checks=('two.gnome-outdated',), named_only=True, red=_current_extension, desktop_drawn=True, timeout=480)
def gnome_update_waiting(ctx):
    """After an update and before the next login, with the oldest extension that still selects a region.

    Both ways of selecting a region work from the tray and the hotkey, and Copy image works from the tray.
    Its hotkey needs a newer extension: Settings says so, and pressing it does nothing.
    """
    _outdated(ctx, 25)
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    COPY = 'Ctrl+Shift+F10'
    for mode in ('live', 'screenshot_first'):
        with _keys(ctx, {'region': KEYS['region']}, regionSelectionMode=mode) as wall:
            ctx.break_here()
            def tray_region():
                with _tray(ctx) as menu:
                    return _started(ctx, lambda: menu.press('Capture region'))
            for how, start in (('hotkey', lambda: _press(ctx, wall, 'region', 1)), ('tray', tray_region)):
                wall.move(1, 600, 560)
                operation = start()
                _selecting(ctx, wall, operation)
                _drag(ctx, wall, operation, rect, 1)
                what = '%s-%s' % (mode, how)
                _same(ctx, _picture(ctx, operation, 'saved-' + what), wall.expected(rect), 'the region selected %s from the %s' % (mode, how), rect)
                before = _saved(ctx)
                wall.move(1, 600, 560)
                operation = start()
                _selecting(ctx, wall, operation)
                ctx.key_drawn('Escape', 1, lambda image: _op(ctx, operation)['state'] == 'acquiring')
                _leaves_nothing(ctx, before, operation, 'cancelled')
    scope, wall = Scope(ctx), _wall(ctx)
    try:
        scope.patch({'actions': {'copyimage': {'shortcut': COPY}}, 'preferences': {'regionSelectionMode': 'live'}})
        with _tray(ctx) as menu:
            menu.press('Copy from region')
            menu.press('Copy image')
        time.sleep(1.5)   # the selector shows no sign of itself on a guest without a GPU; if it isn't there, nothing gets copied
        x, y, w, h = rect[0] - m['x'], rect[1] - m['y'], *rect[2:]
        ctx.drag_drawn((x, y), (x + w, y + h), 1, lambda image: True)
        copied = ctx.wait(lambda: _clipboard_picture(ctx), 'the picture is on the clipboard')
        _save(ctx, 'copied', copied)
        _same(ctx, copied, wall.expected(rect), 'the copied region', rect)
        binding = ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings'].get('copyimage'), 'put.gd reports the Copy image hotkey')
        refused = not binding.get('bound') and 'helper_outdated' in json.dumps(binding)
        ctx.expect(refused, 'the Copy image hotkey is refused as helper_outdated' + ('' if refused else ', not ' + json.dumps(binding)))
        ctx.shell('wl-copy --clear')
        wall.settle()
        ctx.key_drawn(COPY, 1, lambda image: wall.drawn(image, 1))
        time.sleep(2)
        ctx.expect(wall.drawn(ctx.target.capture_image(1), 1) and _clipboard_picture(ctx) is None, 'the hotkey did nothing')
    finally:
        scope.patch({'actions': {'copyimage': {'shortcut': ''}}})


def _login(ctx, waiting):
    """What works in a GNOME session whose loaded extension is older (WAITING for the next login) or current."""
    if 'gnome' not in ctx.environment['desktop']:
        ctx.blocked('only GNOME has a put.gd extension')
    ctx.break_here()
    helper = ctx.call('capabilities')['source']['helper']
    loaded, installed = helper.get('extensionVersion'), helper.get('packagedExtensionVersion')
    ctx.note('extension %s is loaded, %s is installed' % (loaded, installed))
    if waiting:
        ctx.expect(helper.get('outdated') and loaded < installed, 'put.gd knows that the loaded extension %s is older than %s' % (loaded, installed))
        right = helper['setup'].get('state') == 'login_required' and 'Log out and back in' in helper['setup'].get('message', '')
        ctx.expect(right, 'put.gd says to log out and back in' + ('' if right else ', not ' + json.dumps(helper['setup'])))
    else:
        ctx.expect(not helper.get('outdated') and loaded == installed and helper['setup'].get('state') == 'ready',
                   'the installed extension %s is the loaded one after the login%s' % (installed, '' if installed == loaded else ', not %s' % loaded))
    # Copy image from region got its hotkey in extension 26. The other two are in both.
    keys = {'desktop': KEYS['desktop'], 'monitor': KEYS['monitor'], **({} if waiting else {'copyimage': 'Ctrl+Shift+F10'})}
    with _keys(ctx, keys) as wall:
        m = wall.monitors[1]
        for action, rect in (('desktop', _rect(m)), ('monitor', _rect(m))):
            wall.move(1, 600, 560)
            picture = _picture(ctx, _press(ctx, wall, action, 1), 'saved-' + action)
            if action == 'desktop':
                left, top = m['x'] - _desktop(wall)[0], m['y'] - _desktop(wall)[1]
                picture = picture.crop((left, top, left + m['width'], top + m['height']))
            _same(ctx, picture, wall.expected(rect), 'monitor 2, captured with the %s hotkey' % action, rect)
        with _tray(ctx) as menu:
            menu.press('Other captures', 'tray')
            operation = _started(ctx, lambda: menu.press('Capture desktop'))
        _picture(ctx, operation, 'saved-from-the-tray')
        with selectors._portal_scope(ctx):
            rid = selectors._open_record(ctx, rect=_rect(m))
            try:
                selectors._start(ctx, rid)
                time.sleep(2)
                for name, image in _stopped(ctx, rid).items():
                    _save(ctx, 'clip-' + name, image)
                    ctx.expect(image.size == (m['width'], m['height']), 'the clip has the size of monitor 2, %dx%d; it is %dx%d' % (m['width'], m['height'], *image.size))
                    stray = wall.solid(image, 1, 9, 60, wall.expected(_rect(m)))
                    ctx.expect(stray is None, 'the %s frame of the clip shows what monitor 2 showed' % name + ('' if stray is None else '; it differs around %s' % (stray,)))
            finally:
                selectors._cancel_record(ctx, rid)


def _other_login(ctx):
    """Nothing to change: the red run goes to a guest on the other side of the login."""


@recipe('shortcut.desktop', needs=('second-monitor',), checks=('release.gnome-relogin',), named_only=True, red=_other_login, desktop_drawn=True, timeout=300)
def before_login(ctx):
    """After an update, until the next login: put.gd says so, and hotkeys, tray, capture and recording keep working."""
    _login(ctx, True)


@recipe('shortcut.desktop', needs=('second-monitor',), checks=('release.gnome-relogin',), named_only=True, red=_other_login, desktop_drawn=True, timeout=300)
def after_login(ctx):
    """After the login the new extension is loaded, with its new hotkey, and everything works."""
    _login(ctx, False)


def _bar(ctx, wall):
    """Where the recording bar is drawn on each monitor, from what the monitors show: a box, or None.

    put.gd dims what it doesn't record, so each monitor is compared with its picture as dark as it is
    shown now. Dimming alone is not a bar, and neither is the pointer or an outline, which are smaller.
    """
    boxes = []
    for head in (0, 1):
        image = ctx.target.capture_image(head).convert('RGB')
        m = wall.monitors[head]
        plain = wall.expected([m['x'], m['y'], m['width'], m['height']]).convert('RGB')
        spots = [(x, y) for x in range(20, m['width'], 97) for y in range(20, m['height'], 61)]
        ratios = sorted(sum(image.getpixel(spot)) / sum(plain.getpixel(spot)) for spot in spots if sum(plain.getpixel(spot)) > 150)
        shade = ratios[len(ratios) // 2]
        boxes.append(wall.solid(image, head, 25, 24, plain.point(lambda v: round(v * shade))))
    return boxes


def _clip_frames(ctx, path):
    """The first and last picture of a saved clip, decoded on this machine: some guests have no FFmpeg."""
    selectors._retain(ctx, path, 'mp4')
    clip = max((ctx.out.with_name(ctx.out.name + '-functional')).glob('*.mp4'), key=lambda p: p.stat().st_mtime_ns)
    Image, _, _ = image_modules()
    frames = {}
    for name, at in (('first', []), ('last', ['-sseof', '-0.4'])):
        try:
            png = subprocess.run(['ffmpeg', '-nostdin', '-v', 'error', *at, '-i', str(clip), '-frames:v', '1', '-c:v', 'png', '-f', 'image2pipe', '-'],
                                 check=True, capture_output=True, timeout=60).stdout
            frames[name] = Image.open(io.BytesIO(png)).convert('RGB')
        except (OSError, subprocess.SubprocessError) as error:
            ctx.blocked('no FFmpeg here can read the clip: ' + str(error))
    return frames


def _stopped(ctx, rid):
    """Stop recording RID, save the clip and return its first and last picture."""
    ctx.view('recording.stop', {'id': rid})
    selectors._state(ctx, rid, 'reviewing')
    path = ctx.target.root + '/files/' + rid + '.mp4'
    ctx.call('recording.saveCopy', {'id': rid, 'path': path, 'overwrite': False})
    done = ctx.wait(lambda: (e if (e := selectors._inspect(ctx, rid).get('lastExport') or {}).get('path') == path
                             and e.get('status') in ('saved', 'failed') else None), 'the clip was saved', timeout=60)
    ctx.expect(done['status'] == 'saved', 'the clip was saved' + (', not ' + str(done['error']) if done.get('error') else ''))
    return _clip_frames(ctx, path)


def _clip_over(ctx):
    """Something else is on top of the monitor while it is recorded."""
    # put.gd dims monitor 1 now, so the usual picture isn't waited for.
    _wall(ctx).set(settled=False, plate=True)


@recipe('bar.placement', needs=('two-monitors',), red=_clip_over, desktop_drawn=True, timeout=300)
def bar_other_monitor(ctx):
    """Recording all of monitor 2 puts the bar on monitor 1, and the clip never shows it. On X11 a drag can't bring it over either."""
    wall = _wall(ctx)
    m = wall.monitors[1]
    rect = [m[k] for k in ('x', 'y', 'width', 'height')]
    with selectors._portal_scope(ctx):
        rid = selectors._open_record(ctx, rect=rect)
        try:
            placement = selectors._inspect(ctx, rid)['overlayPlacement']
            ctx.note('put.gd says the bar is ' + placement)
            _show(ctx, 'bar')
            here, there = _bar(ctx, wall)
            ctx.expect(here is not None, 'the bar is on monitor 1')
            ctx.expect(here[2] - here[0] < wall.monitors[0]['width'] and here[3] - here[1] < 200, 'what covers monitor 1 is a bar, at %s' % (here,))
            ctx.note('the bar is drawn at %s on monitor 1' % (here,))
            if placement == 'outside':
                ctx.expect(there is None, 'no part of the bar is on the recorded monitor; it is at %s' % (there,))
            if ctx.profile['session'] == 'x11':
                w = wall.monitors[0]
                # The bar's top edge holds no control. Monitor 2 is to the right of monitor 1.
                ctx.target.pointer((here[0] + here[2]) // 2, here[1] + 3, w['width'], w['height'], head=0)
                ctx.drag_drawn(((here[0] + here[2]) // 2, here[1] + 3), (w['width'] - 2, w['height'] // 2), 0, lambda image: True)
                _show(ctx, 'dragged')
                moved, there = _bar(ctx, wall)
                ctx.expect(moved is not None and moved != here, 'the bar moved under the pointer')
                ctx.expect(there is None, 'the drag kept the bar off the recorded monitor')
            selectors._start(ctx, rid)
            ctx.break_here()
            time.sleep(2)
            _show(ctx, 'recording')
            for name, image in _stopped(ctx, rid).items():
                _save(ctx, 'clip-' + name, image)
                ctx.expect(image.size == (m['width'], m['height']), 'the clip has the size of monitor 2, %dx%d; it is %dx%d' % (m['width'], m['height'], *image.size))
                stray = wall.solid(image, 1, 9, 60, wall.expected(rect))
                ctx.expect(stray is None, 'the %s frame of the clip shows only what monitor 2 showed' % name + ('' if stray is None else '; it differs around %s' % (stray,)))
        finally:
            selectors._cancel_record(ctx, rid)
