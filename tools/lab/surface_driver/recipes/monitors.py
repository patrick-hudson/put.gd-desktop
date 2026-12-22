"""Captures on two monitors, started with real keys and compared with what each monitor shows.

The ``two-monitors`` fixture puts a different numbered picture on each monitor, and the host
computes what any rectangle of the desktop must look like from the same shapes. Every saved
picture is compared with that, pixel for pixel, so a capture of the wrong monitor, a shifted
rectangle, a wrong size or anything left on top of the picture is a failure.
"""
from __future__ import annotations

import io
import shlex
import time
from contextlib import contextmanager

from tools.lab.surface_driver.api import Frame, recipe
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.fixtures.base import Scope

from . import outcomes, tray

KEYS = {'region': 'Ctrl+Shift+F6', 'desktop': 'Ctrl+Shift+F7', 'monitor': 'Ctrl+Shift+F8', 'repeat': 'Ctrl+Shift+F9'}
AWAY = (0, 600, 560)   # head, x, y: a place for the pointer that no picture mark or test region uses


def _wall(ctx):
    return ctx.fixture('two-monitors')


def _show(ctx, label):
    """Evidence: both monitors as they look now, side by side as they are arranged."""
    wall = _wall(ctx)
    Image, _, _ = image_modules()
    heads = [ctx.target.capture_image(head) for head in (0, 1)]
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


@contextmanager
def _keys(ctx, **preferences):
    """The two monitors with put.gd's capture keys bound, notifications off and captures saved locally."""
    wall = _wall(ctx)
    scope = Scope(ctx)
    before = ctx.call('settings.get')['document']
    try:
        scope.patch({'actions': {action: {**({} if action == 'repeat' else {'destination': 'local', 'profileId': None}),
                                          'shortcut': chord} for action, chord in KEYS.items()},
                     'preferences': {'notifications': False, 'captureDelaySeconds': 0, **preferences}})
        def bound():
            bindings = ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings']
            return all(bindings.get(action, {}).get('bound') for action in KEYS)
        ctx.wait(bound, 'the desktop bound all four capture keys', timeout=15, interval=.5)
        yield wall
    finally:
        # A key left bound would start captures in the next recipe.
        scope.patch({'actions': {action: {'shortcut': before['actions'].get(action, {}).get('shortcut', '')} for action in KEYS},
                     'preferences': {'captureDelaySeconds': 0, 'notifications': before['preferences'].get('notifications', True)}})


def _started(ctx, trigger):
    """The one operation that TRIGGER, a real input, started."""
    before = {o['id'] for o in tray._recent(ctx)}
    trigger()
    fresh = ctx.wait(lambda: [o for o in tray._recent(ctx) if o['id'] not in before], 'the input started a capture', interval=.1)
    ctx.expect(len(fresh) == 1, 'one input starts one capture')
    return fresh[0]


def _press(ctx, wall, action, head=0):
    return _started(ctx, lambda: ctx.key_drawn(KEYS[action], head, lambda image: wall.drawn(image, head)))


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
    ctx.expect('Capturing in' in text and 'cancel' in text, 'the countdown reads "Capturing in N · Click to cancel", not "%s"' % text)
    return box


def _selecting(ctx, wall, operation):
    """Wait until the region selector is up, by the hint it draws at the top of one monitor."""
    ctx.wait(lambda: _op(ctx, operation)['state'] == 'acquiring' and any(
             wall.pill(ctx.target.capture_image(head), head) for head in (0, 1)),
             'the region selector is showing', timeout=12, interval=.15)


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


def _leaves_nothing(ctx, before, operation, code):
    done = tray._settled(ctx, operation)
    ctx.expect(done['state'] != 'completed' and not done.get('items'), 'no picture was taken')
    seen = done['state'] if done['state'] == 'cancelled' else (done.get('error') or {}).get('code')
    ctx.expect(seen == code, 'the capture ended as %s, not %s' % (code, seen))
    ctx.expect(_saved(ctx) == before, 'no file and no History row was left')


def _swap(ctx):
    _wall(ctx).set(swap=True)


def _plate(ctx):
    """Leave something that looks like the countdown on the screen while the picture is taken."""
    _wall(ctx).set(plate=True)


def _shift(ctx):
    _wall(ctx)['off'] = 1


def _miss(ctx):
    _wall(ctx)['miss'] = True


@recipe('shortcut.desktop', needs=('two-monitors',), checks=('two.capture-monitor',), red=_swap,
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


@recipe('shell.capture-delay', needs=('two-monitors',), checks=('two.delay-desktop',), red=_plate, desktop_drawn=True, timeout=180)
def delay_desktop(ctx):
    """The countdown shows on the pointer's monitor, leaves the pointed-at app alone and is not in the picture."""
    with _keys(ctx, captureDelaySeconds=3, captureDelayShortcuts=True) as wall:
        ctx.break_here()
        for head in (0, 1):
            wall.move(head, 112, 112)   # over the square that lights up while it is pointed at
            wall.settle()
            operation = _press(ctx, wall, 'desktop', head)
            _pill(ctx, wall, head, 'countdown-monitor-%d' % (head + 1))
            _same(ctx, _picture(ctx, operation, 'saved-desktop-%d' % (head + 1)), wall.expected(_desktop(wall)),
                  'the delayed picture of both monitors', _desktop(wall))


@recipe('region.live-mode', 'region.screenshot-first', needs=('two-monitors',), checks=('two.delay-region',), red=_shift,
        desktop_drawn=True, timeout=240)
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
        ctx.wait(lambda: _op(ctx, operation)['state'] == 'acquiring', 'the countdown ended')
        time.sleep(5)
        _selecting(ctx, wall, operation)
        wall.set(settled=False, repaint=True)   # the screen was frozen before this, so the picture doesn't show it
        _drag(ctx, wall, operation, rect, 1)
        _same(ctx, _picture(ctx, operation, 'saved-screenshot-first'), wall.expected(rect), 'the delayed screenshot-first region', rect)
        wall.settle()   # and the repaint did happen


@recipe('tray.menu-capture-delay', needs=('two-monitors',), checks=('two.delay-cancel',), red=_miss, desktop_drawn=True, timeout=180)
def delay_cancel(ctx):
    """A click on the countdown cancels the capture: no file, no History row."""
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


@recipe('region.drag', needs=('two-monitors',), checks=('two.repeat-region',), red=_another, desktop_drawn=True, timeout=240)
def repeat_region(ctx):
    """Repeat last region takes the same area again, wherever the pointer is, and shows the screen as it is now."""
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    with _keys(ctx, regionSelectionMode='live') as wall:
        first = _region(ctx, wall, rect, 1)
        _same(ctx, first, wall.expected(rect), 'the region on monitor 2', rect)
        ctx.break_here()
        wall.move(*AWAY)   # on the other monitor
        again = _picture(ctx, _press(ctx, wall, 'repeat'), 'repeated')
        _same(ctx, again, first, 'the repeated region')
        wall.set(repaint=True)
        _same(ctx, _picture(ctx, _press(ctx, wall, 'repeat'), 'repeated-after-change'), wall.expected(rect, repaint=True),
              'the region repeated after the screen changed', rect)


@recipe('region.multi-display', needs=('two-monitors',), red=_shift, desktop_drawn=True, timeout=240)
def drag_across(ctx):
    """The selector covers both monitors, and a drag that leaves its monitor stops at the edge."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        ctx.break_here()
        first, second = wall.monitors
        for head, monitor in enumerate(wall.monitors):
            rect = [monitor['x'] + 240, monitor['y'] + 200, 301, 203]
            _same(ctx, _region(ctx, wall, rect, head), wall.expected(rect), 'the region on monitor %d' % (head + 1), rect)
        wall.move(0, 600, 560)
        operation = _press(ctx, wall, 'region', 0)
        _selecting(ctx, wall, operation)
        _drag(ctx, wall, operation, [first['x'] + 1000, 300, 900, 200], 0)
        rect = [first['x'] + 1000, 300, first['width'] - 1000, 200]
        _same(ctx, _picture(ctx, operation, 'saved-clamped'), wall.expected(rect), 'the region that was dragged past the edge', rect)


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
            ctx.call('operation.cancel', {'id': operation['id']}, cleanup=True)
            ctx.expect(False, 'the selection ended when the monitor moved, not ' + state['state'])
        _leaves_nothing(ctx, before, operation, 'display_changed')


@recipe('region.key-enter', needs=('two-monitors',), red=_swap, desktop_drawn=True, timeout=180)
def enter_whole_monitor(ctx):
    """Enter without a selection takes the whole monitor the pointer is on."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        ctx.break_here()
        for head in (0, 1):
            wall.move(head, 600, 560)
            operation = _press(ctx, wall, 'region', head)
            _selecting(ctx, wall, operation)
            ctx.key_drawn('Return', head, lambda image: _op(ctx, operation)['state'] == 'acquiring')
            rect = _rect(wall.monitors[head])
            _same(ctx, _picture(ctx, operation, 'saved-monitor-%d' % (head + 1)), wall.expected(rect),
                  'the whole of monitor %d, where the pointer is' % (head + 1), rect)
