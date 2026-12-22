"""Capture on Hyprland, as the release checks name it: exact pixels, a quick drag, and no selector in the picture."""
from __future__ import annotations

import json
import re
import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.recipes import selectors

NEEDS = selectors.NEEDS
CHORD = 'Ctrl+Alt+Shift+R'
SLOW = 20        # tenths of a second a closing layer takes to fade; the desktop's own is 1.5


def _hyprland(ctx):
    if (ctx.profile.get('compositor') or {}).get('kind') != 'hyprctl':
        ctx.blocked('Only for Hyprland')


def _saved(ctx, oid):
    """The picture of the finished capture OID, saved here and not uploaded."""
    op = ctx.wait(lambda: (o if (o := selectors._op(ctx, oid))['state'] in ('completed', 'failed', 'cancelled') else None),
                  'the capture ends')
    ctx.expect(op['state'] == 'completed' and len(op['items']) == 1, 'the capture made one picture')
    path = op['items'][0]['local']['path']
    ctx._captured = [path]
    return path


def _exact(ctx, path, origin, inside, what):
    """Every pixel of the picture is the pixel the screen has there; no tolerance at all."""
    shown, saved = seen.screen(ctx), seen.picture(ctx, path)
    ctx.break_here()
    saved = seen.picture(ctx, path)
    x, y, w, h = (round(v) for v in inside)
    left, top = (round(v) for v in origin)
    ctx.expect(x >= left and y >= top and x + w <= left + saved.width and y + h <= top + saved.height,
               'the picture covers ' + what)
    part = saved.crop((x - left, y - top, x - left + w, y - top + h)).tobytes()
    there = shown.crop((x, y, x + w, y + h)).tobytes()
    off = sum(part[i:i + 3] != there[i:i + 3] for i in range(0, len(there), 3)) if part != there else 0
    ctx.note('%s: %d of %d pixels differ' % (what, off, w * h))
    ctx.expect(off == 0, 'every pixel is right: ' + what)


@recipe('region.drag', needs=NEEDS, timeout=300, checks=('hypr.pixel-exact',), red=selectors._spoiled)
def pixel_exact(ctx):
    """A region in both modes, a window and the whole desktop have exactly the pixels the screen shows."""
    _hyprland(ctx)
    for mode in ('live', 'screenshot_first'):
        with selectors._local(ctx, mode):
            selectors._hold_still(ctx)
            x, y, w, h = map(int, selectors._half(selectors._screen(ctx)))
            oid = selectors._open_region(ctx, accessible=False)
            ctx.drag((x, y), (x + w, y + h))
            path = _saved(ctx, oid)
            selectors._png_dimensions(ctx, path, w, h)
            ctx.shell('sleep 1')
            _exact(ctx, path, (x, y), (x, y, w, h), 'region, ' + mode.replace('_', ' '))
            ctx.frame(mode + '-after')
    with selectors._local(ctx):
        selectors._hold_still(ctx)
        box = [int(v) for v in selectors._env(ctx)['rect']]
        inner = (box[0] + 20, box[1] + 20, box[2] - 40, box[3] - 40)
        for action in ('window', 'desktop'):
            opened = selectors._result(ctx.call('action.invoke', {'action': action}))
            path = _saved(ctx, opened['operationId'])
            origin = (0, 0)
            if action == 'window':
                active = json.loads(ctx.shell('hyprctl activewindow -j')['stdout'])
                origin = active['at']
                ctx.expect([seen.picture(ctx, path).size] == [tuple(active['size'])], 'the picture has the window\'s size')
            ctx.shell('sleep 1')
            _exact(ctx, path, origin, inner, action)
        ctx.frame('after')


def _no_selector(ctx):
    """Red run: the selector goes away behind the recipe's back."""
    ctx.call('operation.cancel', {'id': ctx._selecting})
    ctx.wait(lambda: selectors._op(ctx, ctx._selecting)['state'] == 'cancelled', 'the selector is cancelled')


def _put_layers(ctx, pids):
    """put.gd's own surfaces above all windows, as Hyprland lists them."""
    screens = json.loads(ctx.shell('hyprctl layers -j')['stdout'])
    return [s for screen in screens.values() for s in screen['levels'].get('3', []) if s['pid'] in pids]


@recipe('region.backends', needs=NEEDS, red=_no_selector)
def selector_is_a_layer(ctx):
    """Here the selector is put.gd's own surface above every window, as large as the screen, and gone after Escape."""
    _hyprland(ctx)
    with selectors._local(ctx):
        oid = ctx._selecting = selectors._open_region(ctx)
        pids = {n['pid'] for n in ctx.accessible({'owned': True, 'name': 'Capture region'})}
        ctx.break_here()
        layers = _put_layers(ctx, pids)
        ctx.expect(len(layers) == 1 and [layers[0]['w'], layers[0]['h']] == selectors._screen(ctx)[2:],
                   'one surface of put.gd covers the whole screen')
        ctx.frame('selector')
        selectors._cancel_region(ctx, oid)
        ctx.wait(lambda: not _put_layers(ctx, pids), 'the surface is gone after Escape')
        ctx.frame('after')


def _bind(ctx, chord):
    now = selectors._call(ctx, 'settings.get')
    before = now['document']['actions']['region'].get('shortcut')
    selectors._call(ctx, 'settings.patch', {'expectedRevision': now['metadata']['acceptedRevision'],
                                            'patch': {'actions': {'region': {'shortcut': chord}}}})
    return before


@recipe('shortcut.region', 'region.drag', needs=NEEDS, checks=('hypr.drag-after-hotkey',), red=selectors._spoiled)
def drag_after_hotkey(ctx):
    """The first drag, as soon as the selector is there after the hotkey, selects what was dragged."""
    _hyprland(ctx)
    with selectors._local(ctx):
        before = _bind(ctx, CHORD)
        try:
            ctx.wait(lambda: selectors._call(ctx, 'ui.snapshot')['diagnostics']['shortcuts']['bindings']['region'].get('bound'),
                     'the hotkey is bound')
            selectors._hold_still(ctx)
            x, y, w, h = map(int, selectors._half(selectors._screen(ctx)))
            known = {o['id'] for o in selectors._call(ctx, 'operation.recent')['operations']}
            ctx.focus('trayFixture', raise_window=False)
            pressed = time.monotonic()
            ctx.keys(CHORD)
            ctx.focus('region', raise_window=False)
            ctx.note('the drag began %.1f s after the hotkey was sent' % (time.monotonic() - pressed))
            ctx.drag((x, y), (x + w, y + h))
            new = [o for o in selectors._call(ctx, 'operation.recent')['operations'] if o['id'] not in known]
            ctx.expect(len(new) == 1 and new[0]['action'] == 'region', 'the hotkey started one region capture')
            selectors._picture_is(ctx, new[0]['id'], [x, y, w, h])
            ctx.frame('after')
        finally:
            _bind(ctx, before or '')


def _animate(ctx, leaf, speed, bezier, style):
    """Set how long one kind of layer fades, in whichever language this Hyprland is configured."""
    for word in (leaf, bezier, style):
        ctx.expect(re.fullmatch(r'[A-Za-z0-9 %]*', word) is not None, 'a plain animation name')
    lua = 'hl.animation({leaf="%s",enabled=true,speed=%s,bezier="%s"%s})' % (leaf, speed, bezier, ',style="%s"' % style if style else '')
    plain = ','.join([leaf, '1', str(speed), bezier] + ([style] if style else []))
    done = ctx.shell('hyprctl eval ' + shlex.quote(lua) + ' 2>/dev/null | grep -qx ok || hyprctl keyword animation '
                     + shlex.quote(plain) + ' | grep -qx ok')
    ctx.expect(done['returncode'] == 0, 'the desktop took the animation')


@recipe('region.drag', needs=NEEDS, checks=('hypr.selector-not-in-picture',), red=selectors._spoiled)
def selector_not_in_picture(ctx):
    """With layers that take two seconds to fade, the dimmed selector is still not in the picture."""
    _hyprland(ctx)
    leaves = {a['name']: a for a in json.loads(ctx.shell('hyprctl animations -j')['stdout'])[0]
              if a['name'] in ('layersOut', 'fadeLayersOut')}
    ctx.expect(len(leaves) == 2, 'the desktop names its layer animations')
    with selectors._local(ctx):
        selectors._hold_still(ctx)
        try:
            for leaf in leaves:
                _animate(ctx, leaf, SLOW, 'default', 'fade' if leaf == 'layersOut' else '')
            x, y, w, h = map(int, selectors._half(selectors._screen(ctx)))
            oid = selectors._open_region(ctx, accessible=False)
            ctx.drag((x, y), (x + w, y + h))
            path = _saved(ctx, oid)
            ctx.shell('sleep 3')
            _exact(ctx, path, (x, y), (x, y, w, h), 'region with slow layers')
            ctx.frame('after')
        finally:
            for leaf, was in leaves.items():
                _animate(ctx, leaf, was['speed'] or SLOW / 10, was['bezier'] or 'default', was['style'])
