"""Captures on two monitors, started with real keys and compared with what each monitor shows.

The ``two-monitors`` fixture puts a different numbered picture on each monitor, and the host
computes what any rectangle of the desktop must look like from the same shapes. Every saved
picture is compared with that, pixel for pixel, so a capture of the wrong monitor, a shifted
rectangle, a wrong size or anything left on top of the picture is a failure.
"""
from __future__ import annotations

import io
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


def _same(ctx, picture, expected, what):
    _, ImageChops, _ = image_modules()
    ctx.expect(picture.size == expected.size, '%s is %dx%d; saved %dx%d' % (what, *expected.size, *picture.size))
    box = ImageChops.difference(picture, expected).convert('RGB').getbbox() or ImageChops.difference(
        picture.getchannel('A'), expected.getchannel('A')).getbbox()
    if box:
        _save(ctx, 'expected-' + str(len(ctx.frames)), expected)
    ctx.expect(box is None, '%s pixel for pixel; it differs inside %s' % (what, box))
    ctx.note('%s: %dx%d, every pixel equal' % (what, *picture.size))


def _rect(monitor):
    return [monitor[k] for k in ('x', 'y', 'width', 'height')]


def _desktop(wall):
    left, top = min(m['x'] for m in wall.monitors), min(m['y'] for m in wall.monitors)
    return [left, top, max(m['x'] + m['width'] for m in wall.monitors) - left,
            max(m['y'] + m['height'] for m in wall.monitors) - top]


def _swap(ctx):
    _wall(ctx).set(swap=True)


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
            _same(ctx, picture, wall.expected(_rect(monitor)), 'the picture of monitor %d' % (head + 1))
        picture = _picture(ctx, _press(ctx, wall, 'desktop'), 'saved-desktop')
        _same(ctx, picture, wall.expected(_desktop(wall)), 'the picture of both monitors')
