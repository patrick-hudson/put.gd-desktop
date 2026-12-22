"""The menus beside the capture buttons: every entry does what it says."""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.target import input_release, qcodes
from .breaks import other_clipboard, write_clipboard
from .history import (_capture_settings, _dragged_back, _resize_point, _click_history_node, _command_control, _history_shown, _is_picture, _new_operation, _nodes, _open, _recent, _result, _settle,
                      _wait_menu, _wait_window, _window_buttons_ready, _window_node)
from . import editor, settings
from .settings import persisted
from .settings_effects import _changed, no_effect

NEEDS = ('app-profile', 'selector-desktop')
MENU = 'captureOutputMenu'      # any menu that History's window owns
EDIT, COPY = {'name': 'Capture region*edit'}, {'name': 'Copy text*'}


def _button(ctx, control, button='left'):
    box, _, point = _window_node(ctx, 'history', control)
    ctx.focus('history', raise_window=False)
    ctx.click_at(*point, button=button, head=box.get('head', 0))


def _pick(ctx, control, *entries):
    """Right-click a command and pick an entry, through a submenu when there are two."""
    _button(ctx, control, button='right')
    for entry in entries[:-1]:
        _wait_menu_glob(ctx, entry)
        ctx.hover_accessible({'owned': True, 'pid': ctx.geometry('history')['pid'], 'name': entry})
    _wait_menu(ctx, entries[-1])
    ctx.frame('menu-' + entries[-1])
    ctx.click('text:' + entries[-1], window=MENU)


def _wait_menu_glob(ctx, entry):
    ctx.wait(lambda: ctx.accessible({'owned': True, 'name': entry, 'visible': True, 'showing': True}), 'the menu shows ' + entry)


def _start(ctx):
    ctx.fixture('app-profile')
    ctx.fixture('selector-desktop').command('raise')
    _open(ctx)
    _window_buttons_ready(ctx)
    return {row['id'] for row in _recent(ctx)}


def _next(ctx, previous):
    """The one new operation a menu entry started, whatever its action is called."""
    value = ctx.wait(lambda: next((row for row in _recent(ctx) if row['id'] not in previous), None), 'the entry starts one operation')
    ctx.operation = value['id']
    ctx.note('operationId=' + value['id'] + ' action=' + value['action'])
    return value


def _saved(ctx, identity):
    state = _settle(ctx, identity)
    ctx.expect(state['state'] == 'completed' and len(state.get('items', [])) == 1, 'one picture is saved')
    ctx.made = state['items'][0]['local']['path']
    ctx.break_here()
    return _is_picture(ctx, ctx.made)


def _spoiled(ctx):
    """The saved picture is overwritten."""
    ctx.expect(ctx.shell('printf broken > ' + shlex.quote(ctx.made))['returncode'] == 0, 'the saved file is replaced')


def _cancelled(ctx):
    ctx.call('operation.cancel', {'id': ctx.operation})


def _selecting(ctx, identity):
    view = ctx.call('scroll.inspect', {'id': identity})
    return view.get('session', view).get('state') == 'selecting'


def _drag_region(ctx, aside=False):
    """Select the middle quarter of the first screen, or an area of the same size a little ASIDE of it."""
    _wait_window(ctx, 'region')
    x, y, width, height = ctx.fixture('selector-desktop').screens[0]
    x, y = (x + width // 8, y + height // 8) if aside else (x, y)
    ctx.focus('region', raise_window=False)
    ctx.drag((x + width // 4, y + height // 4), (x + 3 * width // 4, y + 3 * height // 4))


def _region(ctx, aside=False):
    """Capture that area with Capture region. Gives the saved file."""
    _button(ctx, _command_control('region'))
    operation = _new_operation(ctx, ctx.previous, 'region')
    ctx.previous.add(operation['id'])
    _drag_region(ctx, aside)
    path = _settle(ctx, operation['id'])['items'][0]['local']['path']
    ctx.view('ui.show', {'view': 'history'})
    return path


def _still(ctx):
    """As _start, with a pattern that stands still, so that one area looks the same twice."""
    ctx.previous = _start(ctx)
    ctx.fixture('selector-desktop').command('freeze')
    time.sleep(1)


def _same_area(ctx, first, second, what):
    first, second = seen.picture(ctx, first), seen.picture(ctx, second)
    share = seen.alike(first, second) if first.size == second.size else 0
    ctx.note('%s: %s and %s, %.2f%% of the pixels match' % (what, first.size, second.size, share * 100))
    ctx.expect(share >= seen.SHARE, what)


def _another_region(ctx):
    """Red run: the region that was captured last is another one of the same size."""
    _region(ctx, aside=True)


def _other_area_copied(ctx):
    """Red run: the clipboard has a picture of another area of the same size."""
    _copied(ctx, _region(ctx, aside=True))


def _copied(ctx, path):
    writer = ctx.profile.get('settings', {}).get('clipboard_write_command') or 'wl-copy'
    ctx.expect(ctx.shell(writer.replace(' --type text/plain', '') + ' -t image/png < ' + shlex.quote(path) + ' >/dev/null 2>&1')['returncode'] == 0,
               'a picture is on the clipboard')


@recipe('shell.region-menu', needs=NEEDS, timeout=300, red=_another_region)
def repeat_last_region(ctx):
    _still(ctx)
    first = _region(ctx)
    ctx.break_here()
    _pick(ctx, _command_control('region'), 'Repeat last region')
    state = _settle(ctx, _next(ctx, ctx.previous)['id'])
    ctx.expect(state['state'] == 'completed' and len(state.get('items', [])) == 1, 'one picture is saved')
    _same_area(ctx, first, state['items'][0]['local']['path'], 'the same region is captured again without selecting it')
    ctx.frame('repeated')


@recipe('shell.command-capture-monitor', needs=NEEDS, timeout=240, red=_spoiled)
def capture_monitor(ctx):
    previous = _start(ctx)
    _pick(ctx, _command_control('region'), 'Capture monitor')
    operation = _next(ctx, previous)
    if len(ctx.fixture('selector-desktop').screens) > 1:
        _wait_window(ctx, 'region')
        ctx.focus('region', raise_window=False)
        ctx.keys('Return')
    width, height = _saved(ctx, operation['id'])
    screen = ctx.fixture('selector-desktop').screens[0]
    ctx.expect(width >= screen[2] and height >= screen[3], 'the picture is the whole monitor')
    ctx.frame('captured')


@recipe('shell.command-capture-scroll', 'shell.edit-menu-scroll', needs=NEEDS, timeout=240, red=_cancelled)
def scroll_entries(ctx):
    for control, entry in ((_command_control('region'), 'Capture scrolling region'), (EDIT, 'Capture scrolling region & edit')):
        previous = _start(ctx)
        _pick(ctx, control, entry)
        operation = _next(ctx, previous)
        ctx.break_here()
        ctx.wait(lambda: _selecting(ctx, operation['id']), entry + ' waits for the region to scroll', timeout=10)
        x11 = ctx.profile.get('session') == 'x11'
        if not x11:
            _wait_window(ctx, 'region')
        time.sleep(1)
        ctx.expect(_selecting(ctx, operation['id']), 'the selector stays open')
        ctx.frame('selector-' + entry)
        if x11:
            # On X11 this selector is only a pointer until the drag begins. It has no window that can be found, and it has the keyboard.
            with input_release(ctx.review, label='a key chord'):
                ctx.target.key(qcodes('Esc'))
        else:
            ctx.focus('region', raise_window=False)
            ctx.keys('Esc')
        ctx.expect(_settle(ctx, operation['id'])['state'] == 'cancelled', 'Escape cancels it')


@recipe('shell.capture-delay', needs=NEEDS, timeout=360, red=no_effect)
def capture_delay(ctx):
    """With 3, 5 and 10 seconds the next capture waits that long. With None it starts at once."""
    previous = _start(ctx)
    waited = {}
    for seconds in (3, 5, 10, 0):
        _pick(ctx, _command_control('region'), 'Capture delay*', '%d seconds' % seconds if seconds else 'None')
        ctx.wait(lambda: (persisted(ctx)['preferences'].get('captureDelaySeconds') or 0) == seconds, 'the delay is saved')
        _changed(ctx, {'preferences': {'captureDelaySeconds': 0}})
        _pick(ctx, _command_control('region'), 'Capture desktop')
        clicked = time.monotonic()
        operation = _next(ctx, previous)['id']
        previous.add(operation)
        if seconds == 10:
            ctx.frame('countdown')
        ctx.expect(_settle(ctx, operation)['state'] == 'completed', 'the capture is saved')
        waited[seconds] = round(time.monotonic() - clicked, 1)
        ctx.view('ui.show', {'view': 'history'})
        # The click itself comes a moment before the clock starts.
        ctx.expect(waited[seconds] >= seconds - .5, 'the capture waits %d seconds' % seconds)
    ctx.note('seconds from the click to the saved picture, by delay: ' + json.dumps(waited))
    ctx.expect(waited[0] <= 2.5, 'without a delay it starts at once')


# What is on the clipboard, and its picture.
OFFERED = {'wayland': 'timeout 5 wl-paste --list-types', 'x11': 'timeout 5 xclip -selection clipboard -t TARGETS -o'}
PICTURE = {'wayland': 'timeout 5 wl-paste --type image/png', 'x11': 'timeout 5 xclip -selection clipboard -t image/png -o'}


@recipe('shell.region-menu-copy-image', needs=NEEDS, timeout=300, red=_other_area_copied)
def copy_region_image(ctx):
    """The clipboard has the picture that Capture region saves of the same area."""
    _still(ctx)
    first, session = _region(ctx), ctx.profile['session']
    write_clipboard(ctx, 'text from before')
    before = {row['id'] for row in _recent(ctx)}
    _pick(ctx, COPY, 'Copy image from region')
    _drag_region(ctx)
    ctx.wait(lambda: 'image/png' in ctx.shell(OFFERED[session])['stdout'], 'the clipboard holds a picture', timeout=20)
    if ctx.red:
        ctx.previous.update(row['id'] for row in _recent(ctx))
        ctx.view('ui.show', {'view': 'history'})
    ctx.break_here()
    copy = ctx.fixture('app-profile').output_dir + '/copied.png'
    ctx.expect(ctx.shell(PICTURE[session] + ' > ' + shlex.quote(copy))['returncode'] == 0, 'the picture stays on the clipboard')
    _is_picture(ctx, copy)
    _same_area(ctx, first, copy, 'it is the selected part of the screen')
    ctx.note('operations started: %d' % len({row['id'] for row in _recent(ctx)} - before))
    ctx.frame('copied')


@recipe('shell.command-copy-text', needs=('app-profile',), timeout=240, red=other_clipboard)
def copy_region_text(ctx):
    ctx.fixture('app-profile')
    scene = ctx.fixture('text-desktop', lines=['SURFACE COPY', 'ORANGE LADDER'])
    scene.command('raise')
    _open(ctx)
    _window_buttons_ready(ctx)
    write_clipboard(ctx, 'text from before')
    _button(ctx, COPY)
    _wait_window(ctx, 'region')
    x, y, width, height = scene.rect
    ctx.focus('region', raise_window=False)
    ctx.drag((x + 8, y + 8), (x + width - 8, y + height - 8))
    read = lambda: ' '.join(ctx.clipboard_text().upper().split())
    ctx.wait(lambda: 'ORANGE LADDER' in read(), 'the text in the region is on the clipboard', timeout=30)
    ctx.break_here()
    ctx.expect('ORANGE LADDER' in read(), 'the text stays on the clipboard')
    ctx.frame('copied')


@recipe('shell.edit-source-menu', needs=NEEDS, timeout=300, red=_cancelled)
def edit_sources(ctx):
    previous = _start(ctx)
    _button(ctx, _command_control('region'))
    first = _new_operation(ctx, previous, 'region')
    _drag_region(ctx)
    path = _settle(ctx, first['id'])['items'][0]['local']['path']
    _copied(ctx, path)
    ctx.view('ui.show', {'view': 'history'})
    previous.add(first['id'])
    _pick(ctx, EDIT, 'Edit clipboard image')
    operation = _next(ctx, previous)
    state = lambda: _result(ctx.call('operation.inspect', {'id': operation['id']}))['state']
    ctx.wait(lambda: state() == 'editing', 'the clipboard picture opens in the editor', timeout=20)
    ctx.frame('editor')
    ctx.break_here()
    ctx.expect(state() == 'editing', 'the editor stays open')
    _result(ctx.call('editor.cancel', {'id': operation['id']}))


@recipe('shell.action-recovery-banner', needs=('settings-multi-profile',), timeout=240, red=_history_shown)
def recovery_banner(ctx):
    """Captures have a destination, but Capture region keeps nothing: the button says so, and Change output leads back to the setting."""
    ctx.fixture('settings-multi-profile')
    settings.patch(ctx, {'archive': {'keepUploads': False}, 'actions': {'region': {'destination': 'local', 'profileId': None}}})
    _open(ctx)
    _window_buttons_ready(ctx)
    previous = {row['id'] for row in _recent(ctx)}
    banner = lambda: _nodes(ctx, name='Dismiss action error')       # its own button; the line above the list has a Change output too
    ctx.expect(not banner(), 'there is no banner before the click')
    _button(ctx, _command_control('region'))
    ctx.wait(banner, 'a banner says why nothing was captured')
    ctx.expect({row['id'] for row in _recent(ctx)} == previous, 'no capture was started')
    # put.gd has opened that setting by itself. On another page of Settings the banner stays; on another tab it goes.
    ctx.call('ui.settingsPage', {'action': 'show', 'page': 'General'})
    ctx.wait(lambda: settings.page(ctx) == 'General' and banner(), 'the banner is still there on another page of Settings')
    ctx.frame('banner', window='history')
    _click_history_node(ctx, {'name': 'Change output', 'role': 'push button'})
    ctx.break_here()
    _capture_settings(ctx)
    ctx.frame('setting', window='settings')


def _commands(ctx):
    """The command buttons in the header: name -> [x, y, width, height]."""
    buttons = _nodes(ctx, objectName='captureActionButton')
    if not buttons and ctx.profile['at_spi'].get('object_names') is False:       # Mint: by the names a person hears
        controls = _command_control('region'), EDIT, _command_control('record'), COPY, _command_control('clipboard'), {'name': 'Make an album'}
        buttons = [node for control in controls for node in _nodes(ctx, **control)]
    return {node['name']: node['rect'] for node in buttons if node.get('rect')}


def _tiled(ctx):
    return (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl'


def _as_wide_as(ctx, width):
    """Hyprland gives a window its place in a row of tiles, with no edges to drag: its own commands float it and set its size."""
    box = ctx.geometry('history')
    window = 'address:' + box['window_id']
    editor._hyprland(ctx, 'float({action="enable",window="%s"})' % window, 'setfloating ' + window)
    editor._hyprland(ctx, 'resize({x=%d,y=%d,window="%s"})' % (width, 800, window), 'resizewindowpixel exact %d %d,%s' % (width, 800, window))
    ctx.wait(lambda: ctx.geometry('history')['width'] == width, 'the desktop resized the window')


def _wide_again(ctx):
    """Red run: the window is as wide as it was."""
    if _tiled(ctx):
        _as_wide_as(ctx, ctx.was_wide)
    else:
        _dragged_back(ctx)


@recipe('shell.narrow-labels', needs=('app-profile',), timeout=180, red=_wide_again)
def narrow_labels(ctx):
    """In a narrow window the later commands shrink to icons and every command stays on one row."""
    ctx.fixture('app-profile')
    _open(ctx)
    wide = _commands(ctx)
    ctx.expect(len(wide) >= 4, 'the header has its commands')
    ctx.frame('wide', window='history')
    if _tiled(ctx):
        ctx.was_wide = ctx.geometry('history')['width']
        _as_wide_as(ctx, 1070)      # what dragging leaves elsewhere of its 1440
    else:
        edge = _resize_point(ctx, ctx.geometry('history'))
        ctx.dragged = edge, (edge[0] - 370, edge[1])
        ctx.drag(*ctx.dragged)
    ctx.break_here()
    narrow = ctx.wait(lambda: (now if set(now := _commands(ctx)) == set(wide) and any(now[n][2] < wide[n][2] - 20 for n in now) else None),
                      'the narrow window shows shorter command buttons')
    ctx.note('command widths: ' + json.dumps({n: [wide[n][2], narrow[n][2]] for n in wide}))
    left, right = min(narrow, key=lambda n: narrow[n][0]), max(narrow, key=lambda n: narrow[n][0])
    ctx.expect(narrow[left][2] >= wide[left][2] - 2 and narrow[right][2] < wide[right][2] - 20, 'the main command keeps its words, the last one gives them up')
    middles = [r[1] + r[3] / 2 for r in narrow.values()]
    ctx.expect(max(middles) - min(middles) <= 4, 'every command is still on one row')
    ctx.frame('narrow', window='history')
