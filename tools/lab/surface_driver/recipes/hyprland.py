"""put.gd on Hyprland, beside Omarchy's own hotkeys, themes, clipboard history and capture permissions.

The same numbered picture as the two-monitor checks covers every monitor, so each saved picture and clip
is compared pixel for pixel with what the screen must show. Hyprland itself is asked about hotkeys,
animations and monitors; grim, another program, is asked what a rotated monitor looks like.
"""
from __future__ import annotations

import contextlib
import functools
import io
import json
import shlex
import time
from contextlib import contextmanager

from tools.lab.surface_driver import marker
from tools.lab.surface_driver.api import DriverFailed, RecipeFailed, beside_the_failure, recipe
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.fixtures import clipboard
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.target import qcodes

from . import monitors as m, outcomes, selectors, tray

KEYS = {'region': 'Ctrl+Shift+F6', 'desktop': 'Ctrl+Shift+F7', 'window': 'Ctrl+Shift+F8'}
RECT = [360, 20, 560, 420]   # the top centre, where put.gd's hint and countdown are, and the middle


def _ask(ctx, request):
    """What Hyprland answers, as JSON."""
    reply = ctx.shell('hyprctl -i 0 -j ' + request)
    ctx.expect(reply['returncode'] == 0, 'Hyprland answers ' + request)
    return json.loads(reply['stdout'])


def _tell(ctx, lua):
    """Change the running Hyprland; ``hyprctl reload`` goes back to its configuration."""
    reply = ctx.shell('hyprctl -i 0 eval ' + shlex.quote(lua))
    if reply['stdout'].strip() != 'ok':
        ctx.blocked('Hyprland did not take: ' + lua + ': ' + reply['stdout'].strip())


# Hyprland answers "ok" to a size that is not in the monitor's own list and keeps the old one. The full timing it does take (CTA-861, 1080p at 60 Hz).
TIMINGS = {(1920, 1080): 'modeline 148.5 1920 2008 2052 2200 1080 1084 1089 1125 +hsync +vsync'}


def _as_it_is(one, transform):
    """Words for _tell: the monitor ONE, as Hyprland lists it, in the size it has and turned by TRANSFORM. And whether Hyprland can take that size."""
    size = one['width'], one['height']
    listed = any(mode.startswith('%dx%d@' % size) for mode in one.get('availableModes', []))
    mode = '%dx%d@%.2f' % (*size, one['refreshRate']) if listed or size not in TIMINGS else TIMINGS[size]
    return ('hl.monitor({ output = "%s", mode = "%s", position = "%dx%d", scale = %s, transform = %d })' % (
        one['name'], mode, one['x'], one['y'], one['scale'], transform), listed or size in TIMINGS)


@contextmanager
def _changed(ctx):
    """Whatever the body tells Hyprland ends with it.

    A monitor without EDID, as the real NixOS desktop's, has 1920x1080 only from the kernel's start line. "preferred" gave it 1024x768 after
    a reload, and it stayed so for every check after that one (#3394). So each monitor gets the mode back that it had."""
    def monitors():
        reply = ctx.shell('hyprctl -i 0 -j monitors', cleanup=True)
        return {one['name']: one for one in json.loads(reply['stdout'])} if reply['returncode'] == 0 else {}

    def others():
        now = monitors()
        return [one for name, one in before.items() if name not in now or any(now[name][key] != one[key] for key in ('width', 'height', 'transform', 'scale'))]

    def back():
        ctx.shell('hyprctl -i 0 reload', cleanup=True)
        time.sleep(1.5)
        for one in (wrong := others()):
            ctx.shell('hyprctl -i 0 eval ' + shlex.quote(_as_it_is(one, one['transform'])[0]), cleanup=True)
        if wrong:
            time.sleep(1.5)
            ctx.note('after the reload the desktop had another picture size, and got its own back')
            ctx.expect(not others(), "the desktop's screen has the size back that it had before the check")
    before = monitors()
    try:
        yield
    except BaseException:
        with beside_the_failure(ctx, 'whether the desktop is as it was'):
            back()
        raise
    back()


OMARCHY = ('export OMARCHY_PATH=$(tr "\\0" "\\n" < /proc/$(pidof -s Hyprland)/environ | sed -n "s/^OMARCHY_PATH=//p") '
           'XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=${WAYLAND_DISPLAY##*/}; '
           'unset XDG_CONFIG_HOME XDG_STATE_HOME XDG_DATA_HOME XDG_CACHE_HOME; [ -n "$OMARCHY_PATH" ] && ')


def _omarchy(ctx, command):
    """Run one of Omarchy's own commands as its session does, not with this run's private folders."""
    return ctx.shell(OMARCHY + command, timeout=60)


def theme_programs():
    """Omarchy's own commands as argument vectors: one prints the theme in use, the other takes the name of the next one."""
    now = "omarchy-theme-current | tr 'A-Z ' 'a-z-'"      # it says "Tokyo Night" and is told tokyo-night
    # The command is back before everything has the new theme. The change also has to end in the 30 seconds of a cleanup.
    change = 'omarchy-theme-set "$1" >/dev/null 2>&1 && for i in $(seq 30); do test "$(' + now + ')" = "$1" && exit 0; sleep .5; done; exit 1'
    program = lambda script: ['bash', '-c', OMARCHY + '{ ' + script + '; }', 'bash']
    return program(now), program(change)


def _needs_omarchy(ctx):
    if 'omarchy' not in ctx.environment['desktop']:
        ctx.blocked('this check is about Omarchy')


def _repaint(ctx):
    """The screen changes after grim has seen it, so put.gd's picture is not grim's. settle() doesn't know a turned monitor."""
    m._wall(ctx).set(settled=False, repaint=True)
    time.sleep(2)


def _region(ctx, wall, rect, action='region'):
    operation = m._press(ctx, wall, action)
    m._selecting(ctx, wall, operation)
    m._drag(ctx, wall, operation, rect, 0)
    return operation


def _fresh(ctx, wall):
    """A number that this run has not shown yet is on every monitor: a saved picture without it is an older one."""
    return marker.fresh(ctx, marker.wall(ctx, wall, heads=tuple(range(len(wall.monitors)))))


@contextmanager
def _no_banners(ctx):
    """Banners from before are off the screen: put.gd's own about the file manager menu stayed there, and it lies in a picture of the whole desktop."""
    ctx.clear_screen()
    yield


@contextmanager
def _in_front(ctx, wall):
    """The first monitor's picture as an ordinary floating window, as large as before, so the same pixels are due."""
    from . import editor
    mine = lambda: next((w for w in _ask(ctx, 'clients') if w['title'] == 'put.gd geometry head 0'), None)
    x, y, width, height = m._rect(wall.monitors[0])
    window = 'address:' + ctx.wait(mine, 'Hyprland lists the test window')['address']
    try:
        try:
            editor._hyprland(ctx, 'fullscreen({action="unset",mode="fullscreen",window="%s"})' % window, 'fullscreenstate 0 0')
            editor._hyprland(ctx, 'float({action="enable",window="%s"})' % window, 'setfloating ' + window)
            editor._hyprland(ctx, 'resize({x=%d,y=%d,window="%s"})' % (width, height, window), 'resizewindowpixel exact %d %d,%s' % (width, height, window))
            editor._hyprland(ctx, 'move({x=%d,y=%d,window="%s"})' % (x, y, window), 'movewindowpixel exact %d %d,%s' % (x, y, window))
            ctx.wait(lambda: (now := mine()) and (now['fullscreen'], now['floating'], now['at'], now['size']) == (0, True, [x, y], [width, height]),
                     'the test window floats, as large as the monitor')
        except DriverFailed:
            raise
        except RecipeFailed as error:       # put.gd has no part in it yet
            ctx.blocked('the desktop did not show the test window without full screen: %s' % error)
        time.sleep(1)       # until it is drawn there
        yield
    finally:
        # Whether it worked shows in the settle() that comes next: an error here would hide why the check stopped.
        for call in ('float({action="disable",window="%s"})', 'fullscreen({action="set",mode="fullscreen",window="%s"})'):
            ctx.shell('hyprctl -i 0 dispatch ' + shlex.quote('hl.dsp.window.' + call % window), cleanup=True)


def _seen_in_the_picture(check):
    """The drag of a red run is one pixel off. Only a picture that is not the screen shows that; any other stop is no answer."""
    @functools.wraps(check)
    def run(ctx):
        try:
            check(ctx)
        except RecipeFailed as error:
            if ctx.red and 'every pixel of' not in str(error):
                ctx.blocked('it failed before the picture was compared: %s' % error)
            raise
    return run


@recipe('region.live-mode', 'region.screenshot-first', 'shortcut.window', 'shortcut.desktop', needs=('every-monitor',),
        checks=('hypr.pixel-exact',), red=m._shift, desktop_drawn=True, timeout=240)
@_seen_in_the_picture
def pixel_exact(ctx):
    """A region live and screenshot first, the desktop, and a window with another app's notification on top of it."""
    for mode in ('live', 'screenshot_first'):
        with m._keys(ctx, KEYS, regionSelectionMode=mode) as wall, _no_banners(ctx), _fresh(ctx, wall) as mark:
            ctx.break_here()
            wall.move(*m.AWAY)
            m._marked(ctx, wall, mark, m._picture(ctx, _region(ctx, wall, RECT), 'saved-' + mode.replace('_', '-')), RECT,
                      'the region, ' + mode.replace('_', ' '))
            if mode != 'live':
                continue
            mark.change()
            wall.move(*m.AWAY)
            m._marked(ctx, wall, mark, m._picture(ctx, m._press(ctx, wall, 'desktop'), 'saved-desktop'), m._desktop(wall), 'the desktop')
            mark.change()
            ctx.click_drawn(*m.AWAY[1:], 0, lambda image: wall.drawn(image, 0))   # the active window
            # Omarchy holds ordinary notifications back while a window is fullscreen.
            # NixOS has no notify-send (#3196); busctl asks the same service.
            service = 'busctl --user call org.freedesktop.Notifications /org/freedesktop/Notifications org.freedesktop.Notifications '
            plain = 'omarchy' in ctx.environment['desktop']     # its own command takes the card down again
            # Mako draws nothing over a window that fills the screen, so on NixOS it is an ordinary one. The panel lies over that.
            with contextlib.nullcontext() if plain else _in_front(ctx, wall):
                before = 0 if plain else wall.difference(ctx.target.capture_image(0), 0)[1]
                sent = ctx.shell('notify-send -u critical "Another app" "This is not part of the window"' if plain else service
                                 + 'Notify "susssasa{sv}i" "Another app" 0 "" "Another app" "This is not part of the window" 0 1 urgency y 2 0')
                if sent['returncode']:
                    ctx.blocked('this machine can send no notification of another app')
                try:
                    covered = lambda image: before + .002 < wall.difference(image, 0)[1] < .3
                    try:
                        ctx.wait(lambda: covered(ctx.target.capture_image(0)), 'the notification covers part of the window', interval=.2)
                    except DriverFailed:
                        raise
                    except RecipeFailed:    # mako on NixOS, 2026-12-23. put.gd has no part in it yet.
                        ctx.blocked("this desktop shows another app's notification not over the window")
                    m._show(ctx, 'covered-window')
                    operation = m._started(ctx, lambda: ctx.key_drawn(KEYS['window'], 0, covered))
                    rect = m._rect(wall.monitors[0])
                    m._marked(ctx, wall, mark, m._picture(ctx, operation, 'saved-window'), rect, 'the window under a notification')
                finally:
                    gone = (_omarchy(ctx, 'omarchy-notification-dismiss "Another app"') if plain
                            else ctx.shell(service + 'CloseNotification u ' + shlex.quote(sent['stdout'].split()[-1]), cleanup=True))
                if gone['returncode']:
                    ctx.blocked('the other app\'s notification could not be dismissed')
            wall.settle()


@recipe('shortcut.region', 'region.drag', needs=('every-monitor',), checks=('hypr.drag-after-hotkey',), red=m._shift,
        desktop_drawn=True, timeout=180)
@_seen_in_the_picture
def drag_after_hotkey(ctx):
    """A drag that starts right after the hotkey selects exactly what was dragged over, three times in a row."""
    with m._keys(ctx, KEYS, regionSelectionMode='live') as wall, _fresh(ctx, wall) as mark:
        ctx.break_here()
        for n, (x, y, w, h) in enumerate(([200, 180, 413, 307], [620, 90, 380, 512], [150, 420, 700, 260])):
            if n:
                mark.change()
            wall.settle()
            off = wall.get('off', 0)
            operation = m._started(ctx, lambda: ctx.drag_drawn(
                (x + off, y), (x + w + off, y + h), 0, lambda image: wall.drawn(image, 0), after_key=KEYS['region']))
            wall['pointer'] = (wall.monitors[0]['x'] + x + w, wall.monitors[0]['y'] + y + h)
            rect = [wall.monitors[0]['x'] + x, wall.monitors[0]['y'] + y, w, h]
            m._marked(ctx, wall, mark, m._picture(ctx, operation, 'saved-%d' % (n + 1)), rect, 'drag %d' % (n + 1))


def _others(ctx):
    """Every bind that isn't put.gd's, as Hyprland lists them."""
    return sorted((b['modmask'], b['key'], b['keycode'], b['submap'], b['description'])
                  for b in _ask(ctx, 'binds') if not b['description'].startswith('put.gd: '))


def _mine(ctx):
    return [b for b in _ask(ctx, 'binds') if b['description'].startswith('put.gd: ')]


def _unbind(ctx):
    """One of Omarchy's keys stops working while put.gd's are bound."""
    _tell(ctx, 'hl.unbind("SUPER + code:11")')


@recipe('shortcut.desktop', 'shortcut.region', needs=('every-monitor',), checks=('hypr.hotkeys',), red=_unbind,
        desktop_drawn=True, timeout=240)
def hotkeys(ctx):
    """put.gd's keys and Omarchy's all work, a key Omarchy uses is refused by name, and a theme change keeps put.gd's keys."""
    _needs_omarchy(ctx)
    before = _others(ctx)
    ctx.expect(len(before) > 50, 'Omarchy has its hotkeys')
    with _changed(ctx), m._keys(ctx, KEYS) as wall, _no_banners(ctx), _fresh(ctx, wall) as mark:
        ctx.break_here()
        whole = m._desktop(wall)
        ctx.expect(len(_mine(ctx)) == len(KEYS), 'Hyprland lists put.gd\'s %d keys' % len(KEYS))
        ctx.expect(_others(ctx) == before, 'every key Omarchy had is still bound as it was')

        wall.move(*m.AWAY)
        def workspace(number):
            ctx.target.key(qcodes('Super+%d' % number))
            ctx.wait(lambda: _ask(ctx, 'activeworkspace')['id'] == number, 'Omarchy\'s Super+%d shows workspace %d' % (number, number), timeout=5)
        workspace(2)
        workspace(1)
        wall.settle()
        wall.move(*m.AWAY)
        m._marked(ctx, wall, mark, m._picture(ctx, m._press(ctx, wall, 'desktop'), 'saved'), whole, 'the desktop by hotkey')

        scope = Scope(ctx)
        scope.patch({'actions': {'window': {'shortcut': 'Print'}}})
        def refused():
            found = ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings']['window']
            return found if found.get('requested') == 'Print' and found.get('state') != 'pending' else None
        answer = ctx.wait(refused, 'put.gd answers about the Print key', timeout=15, interval=.5)
        ctx.expect(not answer.get('bound') and 'Screenshot' in json.dumps(answer), 'put.gd names Omarchy\'s use of Print; it says ' + json.dumps(answer))
        ctx.expect(_others(ctx) == before, 'Omarchy keeps its Print key')
        scope.patch({'actions': {'window': {'shortcut': KEYS['window']}}})

        theme = _omarchy(ctx, 'omarchy-theme-current')['stdout'].strip()
        ctx.expect(_omarchy(ctx, 'omarchy-theme-set ' + shlex.quote(theme.lower().replace(' ', '-')))['returncode'] == 0, 'Omarchy applied a theme')
        ctx.wait(lambda: len(_mine(ctx)) == len(KEYS), 'put.gd\'s keys are bound again after a theme change', timeout=15, interval=.5)
        ctx.expect(_others(ctx) == before, 'and so are Omarchy\'s')
        mark.change()
        wall.settle()
        m._marked(ctx, wall, mark, m._picture(ctx, m._press(ctx, wall, 'desktop'), 'saved-after-theme'), whole,
                  'the desktop by hotkey after a theme change')


@recipe('region.hint-pill', 'region.live-mode', needs=('every-monitor',), checks=('hypr.selector-not-in-picture',), red=m._plate,
        desktop_drawn=True, timeout=240)
def selector_not_in_picture(ctx):
    """With layers that take three seconds to fade, neither the selector nor the countdown is in the picture."""
    with _changed(ctx), m._keys(ctx, KEYS, regionSelectionMode='live', captureDelaySeconds=0, captureDelayShortcuts=True) as wall, \
            _fresh(ctx, wall) as mark:
        _tell(ctx, 'hl.config({ animations = { enabled = true } })')
        for leaf in ('layers', 'layersIn', 'layersOut', 'fadeLayers', 'fadeLayersIn', 'fadeLayersOut'):
            _tell(ctx, 'hl.animation({ leaf = "%s", enabled = true, speed = 30, bezier = "default" })' % leaf)
        slow = {a['name']: a for a in _ask(ctx, 'animations')[0]}
        ctx.expect(_ask(ctx, 'getoption animations:enabled').get('bool', _ask(ctx, 'getoption animations:enabled').get('int')) in (True, 1)
                   and slow['fadeLayersOut']['speed'] == 30 and slow['layersOut']['speed'] == 30, 'Hyprland fades layers for three seconds')
        ctx.break_here()
        wall.move(*m.AWAY)
        m._marked(ctx, wall, mark, m._picture(ctx, _region(ctx, wall, RECT), 'saved-region'), RECT, 'the region')
        time.sleep(4)
        mark.change()
        Scope(ctx).patch({'preferences': {'captureDelaySeconds': 3}})
        wall.move(*m.AWAY)
        operation, whole = m._press(ctx, wall, 'desktop'), m._desktop(wall)
        ctx.wait(lambda: wall.pill(ctx.target.capture_image(0), 0), 'the countdown shows', interval=.2)
        m._show(ctx, 'countdown')
        m._marked(ctx, wall, mark, m._picture(ctx, operation, 'saved-desktop'), whole, 'the desktop after a countdown')


@recipe('shortcut.desktop', needs=('every-monitor',), checks=('hypr.rotated-monitor',), red=_repaint, desktop_drawn=True, timeout=240)
def rotated_monitor(ctx):
    """A monitor turned to portrait is captured upright, as grim sees it; turned back, the picture is exact again."""
    if len(m._wall(ctx).monitors) != 1:
        ctx.blocked('needs a desktop with one monitor')
    with _changed(ctx), m._keys(ctx, KEYS) as wall, _no_banners(ctx):
        wall.move(*m.AWAY)
        resident = ctx.call('ui.snapshot').get('pid') or ctx.shell('pidof putgd')['stdout'].strip()
        one = _ask(ctx, 'monitors')[0]
        if not _as_it_is(one, 1)[1]:
            ctx.blocked('%s has %dx%d, which is not among its own sizes (%s), and no timing for it is known here: Hyprland would turn it to another size'
                        % (one['name'], one['width'], one['height'], ', '.join(one.get('availableModes', [])) or 'none'))
        Image, _, _ = image_modules()

        def grim():
            path = ctx.target.root + '/files/grim.png'
            reply = ctx.shell('mkdir -p ' + shlex.quote(ctx.target.root + '/files') + ' && grim -o ' + one['name'] + ' ' + shlex.quote(path)
                              + ' && sha256sum ' + shlex.quote(path) + ' && base64 -w0 ' + shlex.quote(path))
            if reply['returncode']:
                ctx.blocked('grim could not read the monitor')
            import base64
            return Image.open(io.BytesIO(base64.b64decode(reply['stdout'].split()[-1]))).convert('RGBA')
        try:
            _tell(ctx, _as_it_is(one, 1)[0])
            ctx.wait(lambda: _ask(ctx, 'monitors')[0]['transform'] == 1, 'Hyprland turned the monitor')
            time.sleep(2)
            seen = [grim()]
            ctx.wait(lambda: seen.append(grim()) or seen[-1].tobytes() == seen[-2].tobytes(), 'the turned monitor shows a still picture', interval=.5)
            if seen[-1].size != (one['height'], one['width']):
                ctx.note('%s had %dx%d and shows %dx%d after the turn' % (one['name'], one['width'], one['height'], *seen[-1].size))
            ctx.expect(seen[-1].size == (one['height'], one['width']), 'the monitor is portrait now')
            ctx.expect(len(seen[-1].convert('RGB').resize((64, 64)).getcolors(4096)) > 3, 'the turned monitor shows the picture, not a blank screen')
            ctx.break_here()
            operation = m._started(ctx, lambda: ctx.target.key(qcodes(KEYS['desktop'])))
            m._same(ctx, m._picture(ctx, operation, 'saved-portrait'), seen[-1], 'the turned monitor', [0, 0, *seen[-1].size])
        finally:
            _tell(ctx, _as_it_is(one, 0)[0])
        ctx.wait(lambda: _ask(ctx, 'monitors')[0]['transform'] == 0, 'Hyprland turned the monitor back')
        wall.settle()
        wall.move(*m.AWAY)
        with _fresh(ctx, wall) as mark:
            m._marked(ctx, wall, mark, m._picture(ctx, m._press(ctx, wall, 'desktop'), 'saved-back'), m._desktop(wall), 'the monitor turned back')
        ctx.expect((ctx.call('ui.snapshot').get('pid') or ctx.shell('pidof putgd')['stdout'].strip()) == resident, 'put.gd is the same process as before')


HISTORY = '~/.local/state/omarchy/clipboard-history.json'


def _only_grew(ctx, before, after, what):
    """Nobody's entry is gone or changed; put.gd may have added the one picture it copied itself."""
    ctx.expect(all(entry in after for entry in before), what + ': everything in Omarchy\'s list is still there')
    kept = [entry for entry in after if entry in before]
    ctx.expect(kept == before or kept[1:] == [e for e in before if e != kept[0]], what + ': in the same order')
    ctx.expect(len(after) - len(before) <= 1, '%s: put.gd added at most its own picture; the list grew by %d' % (what, len(after) - len(before)))


@recipe('shell.command-upload-clipboard', needs=('every-monitor',), checks=('hypr.clipboard-history',),
        red=m._shift, desktop_drawn=True, timeout=240)
@_seen_in_the_picture
def clipboard_history(ctx):
    """put.gd takes a picture another app copied, another app gets the region put.gd copied, and Omarchy's list only grows."""
    _needs_omarchy(ctx)
    Image, _, _ = image_modules()

    def listed():
        # By content: Omarchy lists a picture once, and gives it a new time and place when it is copied again.
        return [e.get('text') or e['path'] for e in json.loads(ctx.shell('cat ' + HISTORY)['stdout'] or '[]')]
    with m._keys(ctx, {**KEYS, 'copyimage': 'Ctrl+Shift+F9', 'clipboard': 'Ctrl+Shift+F10'}, regionSelectionMode='live',
                 uploadClipboardBehavior='each_link') as wall, _fresh(ctx, wall) as mark:
        scope = Scope(ctx)
        scope.initialize()
        off = 'omarchy.clipboard' in json.dumps(json.loads(ctx.shell('cat ~/.config/omarchy/shell.json')['stdout']).get('disabledPlugins') or [])
        try:
            if off:   # The lab turns Omarchy's list off in its guests; a person's Omarchy has it on.
                ctx.expect(_omarchy(ctx, 'omarchy-plugin-enable omarchy.clipboard')['returncode'] == 0, 'Omarchy\'s clipboard list is on')
                time.sleep(3)
            earlier = listed()
            words = 'Copied in another app ' + scope.token[:8]
            scope.write(scope.root + '/words.txt', words.encode())
            first = clipboard.owner(scope, scope.root + '/words.txt', 'text/plain;charset=utf-8', name='other-app-text')
            ctx.wait(lambda: words in listed(), 'Omarchy listed the text', timeout=10, interval=.5)
            ctx.shell('printf %s "Selected in another app" | wl-copy --primary >/dev/null 2>&1')
            picture = wall.expected([40, 60, 333, 222], stamp=marker.stamp(mark.value))
            stream = io.BytesIO()
            picture.convert('RGB').save(stream, 'PNG')
            scope.write(scope.root + '/picture.png', stream.getvalue())
            clipboard.owner(scope, scope.root + '/picture.png', 'image/png', name='other-app-picture')
            scope.stop(first)
            time.sleep(1.5)
            before = listed()
            ctx.expect(all(entry in before for entry in earlier) and before[1] == words, 'Omarchy listed the picture and the text')
            taken = m._picture(ctx, m._press(ctx, wall, 'clipboard'), 'saved-from-clipboard')
            mark.check(taken)
            m._same(ctx, taken, picture, 'the picture another app copied')
            time.sleep(1.5)
            _only_grew(ctx, before, listed(), 'after taking the clipboard')
            before = listed()

            mark.change()
            wall.move(*m.AWAY)
            seen = {o['id'] for o in tray._recent(ctx)}
            ctx.key_drawn('Ctrl+Shift+F9', 0, lambda image: wall.drawn(image, 0))
            ctx.wait(lambda: wall.pill(ctx.target.capture_image(0), 0), 'the region selector opened', interval=.2)
            ctx.break_here()
            shift = wall.get('off', 0)
            ctx.drag_drawn((RECT[0] + shift, RECT[1]), (RECT[0] + RECT[2] + shift, RECT[1] + RECT[3]), 0, lambda image: True)
            wall['pointer'] = (RECT[0] + RECT[2], RECT[1] + RECT[3])
            def pasted():
                data = outcomes._clipboard_bytes(scope, 'image/png')
                return data if data and data != stream.getvalue() else None
            data = ctx.wait(pasted, 'another app can paste the region put.gd copied', timeout=10, interval=.4)
            image = Image.open(io.BytesIO(data)).convert('RGBA')
            m._save(ctx, 'pasted', image)
            m._marked(ctx, wall, mark, image, RECT, 'the region pasted by another app')
            ctx.expect({o['id'] for o in tray._recent(ctx)} == seen, "copying a region starts no capture that History would list")
            time.sleep(1.5)
            _only_grew(ctx, before, listed(), 'after copying a region')
            ctx.expect(ctx.shell('wl-paste --primary --no-newline')['stdout'] == 'Selected in another app', 'the selection of another app is unchanged')
        finally:
            if off:
                _omarchy(ctx, 'omarchy-plugin-disable omarchy.clipboard')
            ctx.expect(not scope.close(), 'the other apps\' clipboards were given up')


def _recorded(ctx, wall, rid, rect, what):
    """Record while the picture changes; the clip's first and last pictures are the two scenes, and nothing else. Both carry the number
    that the page got for this recording alone: an older clip has another one (suite.py runs the check once more with that)."""
    with marker.fresh(ctx, marker.wall(ctx, wall, heads=(0,))) as mark:
        stamp = marker.stamp(mark.value)
        selectors._start(ctx, rid)
        ctx.break_here()
        time.sleep(2)
        m._show(ctx, 'recording-' + what)
        red = wall['scene']['plate']
        wall.set(settled=False, repaint=True, plate=red)
        time.sleep(2)
        frames = m._stopped(ctx, rid)
        selectors._cancel_record(ctx, rid)      # the review window lies on the page, whose number has to be seen again below
        for name, image in frames.items():
            m._save(ctx, 'clip-%s-%s' % (what, name), image)
        for name, image in frames.items():
            right = image.size == (rect[2], rect[3])
            ctx.expect(right, 'the clip has the size of the %s' % what + ('' if right else ': %dx%d, not %dx%d' % (*image.size, rect[2], rect[3])))
            stray = wall.solid(image, 0, 9, 60, wall.expected(rect, repaint=name == 'last', stamp=stamp))
            ctx.expect(stray is None, 'the clip of the %s shows what the screen showed' % what + (
                '' if stray is None else '; its %s picture differs around %s' % (name, stray)))
        for name, image in frames.items():
            mark.check(image, what='the %s picture of the clip' % name)
    wall.set(settled=False, repaint=False, plate=False, stamp=None)


def _picker(ctx):
    windows = [w['class'] + ' ' + w['title'] for w in _ask(ctx, 'clients')]
    return [w for w in windows if 'share' in w.lower() or 'portal' in w.lower()]


@recipe(needs=('every-monitor',), checks=('hypr.record',), red=m._clip_over, desktop_drawn=True, timeout=240)
def record_region(ctx):
    """A region is recorded without a picker, and the clip shows what was on the screen."""
    wall, rect = m._wall(ctx), [RECT[0], RECT[1], 560, 420]
    rid = selectors._open_record(ctx, rect=rect)
    try:
        ctx.expect(not _picker(ctx), 'no picker opened for the region')
        _recorded(ctx, wall, rid, rect, 'region')
    finally:
        selectors._cancel_record(ctx, rid)


@recipe(needs=('every-monitor',), checks=('hypr.record',), red=m._clip_over, desktop_drawn=True, timeout=240)
def record_window(ctx):
    """A window is recorded without a picker, stays as it is meanwhile, and the clip shows what it showed."""
    wall = m._wall(ctx)
    rect = m._rect(wall.monitors[0])
    window = [w for w in _ask(ctx, 'clients') if w['fullscreen'] and w['size'] == rect[2:]]
    ctx.expect(len(window) == 1, 'one window covers the monitor')
    listed = [w for w in ctx.call('recording.windows')['windows'] if w['title'] == window[0]['title'] and w['appId'] == window[0]['class']]
    ctx.expect(len(listed) == 1, 'put.gd lists the window once')
    opened = ctx.view('recording.prepare', {'target': {'kind': 'window', 'identity': listed[0]['identity']}, 'format': 'mp4', 'codec': 'h264',
                                            'fps': 15, 'audio': {'system': False}})
    rid = opened['recordingId']
    try:
        selectors._state(ctx, rid, 'ready')
        ctx.expect(not _picker(ctx), 'no picker opened for the window')
        time.sleep(1)
        m._show(ctx, 'window-ready')
        now = [w for w in _ask(ctx, 'clients') if w['address'] == window[0]['address']]
        ctx.expect(now and now[0]['size'] == window[0]['size'], 'the window keeps its size of %dx%d while put.gd is ready to record it; it is %s now'
                   % (*window[0]['size'], 'x'.join(map(str, now[0]['size'])) if now else 'gone'))
        _recorded(ctx, wall, rid, rect, 'window')
    finally:
        selectors._cancel_record(ctx, rid)


THEMES = {'tokyo-night': False, 'catppuccin-latte': True}


def _theme(ctx, slug):
    ctx.expect(_omarchy(ctx, 'omarchy-theme-set ' + slug)['returncode'] == 0, 'Omarchy applied the theme ' + slug)
    ctx.wait(lambda: _omarchy(ctx, 'omarchy-theme-current')['stdout'].strip().lower().replace(' ', '-') == slug, 'the theme is ' + slug)
    time.sleep(3)


def _dark_again(ctx):
    _theme(ctx, 'tokyo-night')


@recipe('tray.context-menu', 'event.panel-theme-changed', 'notification.saved-locally', needs=('app-profile',),
        checks=('hypr.menus-and-themes',), red=_dark_again, desktop_drawn=True, timeout=420)
def menus_and_themes(ctx):
    """In a dark and in a light theme: the window follows, and the tray menu, a notification and the file manager's menu are readable."""
    _needs_omarchy(ctx)
    manager = ctx.profile['file_manager']
    was = _omarchy(ctx, 'omarchy-theme-current')['stdout'].strip().lower().replace(' ', '-')
    scope = Scope(ctx)
    scope.initialize()
    before = ctx.call('settings.get')['document']
    try:
        scope.patch({'actions': {'desktop': {'destination': 'local', 'profileId': None, 'shortcut': KEYS['desktop']}},
                     'preferences': {'notifications': True, 'captureDelaySeconds': 0}})
        for slug, light in THEMES.items():
            _theme(ctx, slug)
            if light:
                ctx.break_here()
            ctx.view('ui.show', {'view': 'history'})
            def follows():
                image = ctx.target.capture_image(0).convert('L')
                middle = image.crop((image.width // 4, image.height // 4, image.width * 3 // 4, image.height * 3 // 4))
                pixels = middle.histogram()
                bright = sum(pixels[160:]) / sum(pixels)
                return image if (bright > .6 if light else bright < .2) else None
            ctx.wait(follows, 'put.gd\'s window is ' + ('light' if light else 'dark'), timeout=10, interval=.5)
            m._save(ctx, 'window-' + slug, ctx.target.capture_image(0))
            with m._tray(ctx) as menu:
                for label in ('Capture region', 'Other captures', 'Settings'):
                    menu.find(label)
                lines = menu._lines()[1]
                area = (*(min(line['rect'][i] for line in lines) for i in (0, 1)), *(max(line['rect'][i] + line['rect'][i + 2] for line in lines) for i in (0, 1)))
                m._save(ctx, 'tray-' + slug, ctx.target.capture_image(0))
                # Omarchy's menu takes no Escape: a click beside it closes it.
                ctx.click_drawn(300, 700, 0, lambda image: True)
                ctx.wait(lambda: not any('Capture delay' in line['text'] for line in tray._ocr(ctx, ctx.target.capture_image(0).crop(area).convert('RGB'), 4)),
                         'the tray menu closed', interval=.5)
            time.sleep(1)
            known = {n['id'] for n in ctx.notifications() if isinstance(n.get('id'), int)}
            operation = m._started(ctx, lambda: ctx.target.key(qcodes(KEYS['desktop'])))
            m._picture(ctx, operation, 'saved-' + slug)
            notice = tray._notice(ctx, 'Saved locally', exclude=known)
            tray._drawn_notice(ctx, notice)
            m._save(ctx, 'notification-' + slug, ctx.target.capture_image(0))
            files = Scope(ctx)
            files.initialize()
            try:
                role, name, _, _ = outcomes._file_manager_window(ctx, files, manager)
                clicked = outcomes._right_click_file(ctx, role, name, manager, scope=files)
                outcomes._drawn_entry(ctx, files, clicked[0], near=clicked[1])
                m._save(ctx, 'file-menu-' + slug, ctx.target.capture_image(0))
                ctx.target.key(['esc'])
            finally:
                ctx.expect(not files.close(), 'the file manager is closed')
    finally:
        _theme(ctx, was)
        scope.patch({'actions': {'desktop': {'shortcut': before['actions']['desktop'].get('shortcut', '')}},
                     'preferences': {'notifications': before['preferences'].get('notifications', True)}})
        ctx.expect(not scope.close(), 'the settings are as they were')


def _no_server(ctx):
    """The server the uploads go to stops answering."""
    Scope(ctx).stop(ctx.fixture('loopback-s3').process)


@recipe('shortcut.desktop', needs=('every-monitor',), checks=('hypr.upload',), red=_no_server, desktop_drawn=True, timeout=300)
def upload_capture(ctx):
    """A capture by hotkey arrives on the server byte for byte, and it is what the screen showed."""
    Image, _, _ = image_modules()
    with outcomes._lane(ctx) as (scope, service), m._keys(ctx, KEYS) as wall, _no_banners(ctx), _fresh(ctx, wall) as mark:
        scope.patch({'actions': {'desktop': {'destination': 'upload', 'profileId': service.profile_id}}})
        ctx.break_here()
        wall.move(*m.AWAY)
        whole = m._desktop(wall)
        _, data = outcomes._complete(scope, service, m._press(ctx, wall, 'desktop')['id'])
        image = Image.open(io.BytesIO(data)).convert('RGBA')
        m._save(ctx, 'uploaded', image)
        m._marked(ctx, wall, mark, image, whole, 'the uploaded desktop')


@recipe('event.file-manager-upload', checks=('hypr.upload',), red=_no_server, desktop_drawn=True, timeout=300)
def upload_files(ctx):
    """Files chosen in the file manager arrive on the server byte for byte."""
    ctx.break_here()
    try:
        outcomes.file_manager_upload(ctx)
    finally:
        if 'omarchy' in ctx.environment['desktop']:   # Omarchy would leave this card over the next recipe's picture.
            _omarchy(ctx, 'omarchy-notification-dismiss "Finished with errors"')


def _permission(ctx):
    """What Hyprland was told about put.gd at its start: 'deny', 'allow', or '' when it doesn't enforce anything."""
    enforced = _ask(ctx, 'getoption ecosystem:enforce_permissions')
    if enforced.get('bool', enforced.get('int')) not in (True, 1):
        return ''
    rules = ctx.shell('sed -n "s/.*putgd-lab-permission: \\([a-z]*\\).*/\\1/p" ~/.config/hypr/hyprland.lua')['stdout'].split()
    return rules[0] if len(rules) == 1 else ''


def _other_permission(ctx):
    """Nothing to change: the red run goes to a guest prepared the other way round."""


@recipe('region.live-mode', needs=('every-monitor',), checks=('hypr.permission',), red=_other_permission, desktop_drawn=True, timeout=180)
def permission(ctx):
    """Where Hyprland denies put.gd the screen, a capture saves nothing and says which rule allows it."""
    if _permission(ctx) != ('allow' if ctx.red else 'deny'):
        ctx.blocked('prepare the guest first: tools/lab/hyprland_permission.py RUN ' + ('allow' if ctx.red else 'deny'))
    ctx.break_here()
    with m._keys(ctx, KEYS) as wall:
        files = m._saved(ctx)[0]
        Scope(ctx).patch({'preferences': {'notifications': True}})
        operation = m._press(ctx, wall, 'desktop')
        done = tray._settled(ctx, operation)
        m._show(ctx, 'message')
        ctx.expect(done['state'] == 'failed' and done['error']['code'] == 'capture_permission',
                   'the capture failed for want of the permission; it ended ' + done['state'])
        ctx.expect(m._saved(ctx)[0] == files, 'no file was saved')
        text = done['error']['message']
        for part in ('Hyprland denied screen capture to put.gd', 'Allow it in your Hyprland configuration', 'hl.permission(', 'screencopy', 'mode = "allow"'):
            ctx.expect(part in text, 'the message has "%s"; it is: %s' % (part, text))
    # The window says it too, where a person can copy it.
    ctx.view('ui.show', {'view': 'history'})
    time.sleep(1.5)
    window = m.Menu(ctx, layout=11)
    window.before = None
    read = ' '.join(line['text'] for line in window._lines()[1])
    m._save(ctx, 'window', ctx.target.capture_image(0))
    ctx.expect('denied screen capture' in read or 'hl.permission' in read, 'the window shows the message; it reads: ' + read[:400])


@recipe('region.live-mode', 'shortcut.desktop', needs=('every-monitor',), checks=('package.companion',), red=_other_permission,
        desktop_drawn=True, timeout=240)
def permission_allowed(ctx):
    """With the rule put.gd names, and Hyprland enforcing permissions, captures are exact."""
    if _permission(ctx) != ('deny' if ctx.red else 'allow'):
        ctx.blocked('prepare the guest first: tools/lab/hyprland_permission.py RUN ' + ('deny' if ctx.red else 'allow'))
    ctx.break_here()
    with m._keys(ctx, KEYS, regionSelectionMode='live') as wall, _no_banners(ctx), _fresh(ctx, wall) as mark:
        wall.move(*m.AWAY)
        m._marked(ctx, wall, mark, m._picture(ctx, m._press(ctx, wall, 'desktop'), 'saved-desktop'), m._desktop(wall), 'the desktop')
        mark.change()
        m._marked(ctx, wall, mark, m._picture(ctx, _region(ctx, wall, RECT), 'saved-region'), RECT, 'the region')
