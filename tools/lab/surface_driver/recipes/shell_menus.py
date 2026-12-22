"""The menus beside the capture buttons: every entry does what it says."""
from __future__ import annotations

import json
import time

from tools.lab.surface_driver.api import recipe
from .breaks import other_clipboard, settings_not_saved, write_clipboard
from .history import (_capture_settings, _dragged_back, _resize_point, _click_history_node, _command_control, _history_shown, _is_picture, _new_operation, _nodes, _open, _recent, _result, _settle,
                      _wait_menu, _wait_window, _window_buttons_ready, _window_node)
from . import settings
from .settings import persisted, value_is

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
    import shlex
    ctx.expect(ctx.shell('printf broken > ' + shlex.quote(ctx.made))['returncode'] == 0, 'the saved file is replaced')


def _cancelled(ctx):
    ctx.call('operation.cancel', {'id': ctx.operation})


def _drag_region(ctx):
    """Select the middle quarter of the first screen."""
    _wait_window(ctx, 'region')
    x, y, width, height = ctx.fixture('selector-desktop').screens[0]
    ctx.focus('region', raise_window=False)
    ctx.drag((x + width // 4, y + height // 4), (x + 3 * width // 4, y + 3 * height // 4))


@recipe('shell.region-menu', needs=NEEDS, timeout=300, red=_spoiled)
def repeat_last_region(ctx):
    previous = _start(ctx)
    _button(ctx, _command_control('region'))
    first = _new_operation(ctx, previous, 'region')
    _drag_region(ctx)
    state = _settle(ctx, first['id'])
    size = _is_picture(ctx, state['items'][0]['local']['path'])
    ctx.view('ui.show', {'view': 'history'})
    previous.add(first['id'])
    _pick(ctx, _command_control('region'), 'Repeat last region')
    ctx.expect(_saved(ctx, _next(ctx, previous)['id']) == size, 'the same region is captured again without selecting it')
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
        _wait_window(ctx, 'region')
        time.sleep(1)
        ctx.expect(_result(ctx.call('operation.inspect', {'id': operation['id']}))['state'] in ('accepted', 'acquiring'),
                   entry + ' waits for the region to scroll')
        ctx.frame('selector-' + entry)
        ctx.focus('region', raise_window=False)
        ctx.keys('Esc')
        ctx.expect(_settle(ctx, operation['id'])['state'] == 'cancelled', 'Escape cancels it')


@recipe('shell.capture-delay', needs=NEEDS, timeout=300, red=settings_not_saved)
def capture_delay(ctx):
    previous = _start(ctx)
    path = 'preferences.captureDelaySeconds'
    ctx.break_here()
    _pick(ctx, _command_control('region'), 'Capture delay*', '3 seconds')
    ctx.wait(lambda: value_is(persisted(ctx), path, 3), 'a delay of 3 seconds is saved')
    began = time.monotonic()
    _pick(ctx, _command_control('region'), 'Capture desktop')
    operation = _next(ctx, previous)
    clicked = time.monotonic()
    ctx.frame('countdown')
    ctx.expect(_settle(ctx, operation['id'])['state'] == 'completed', 'the delayed capture is saved')
    ctx.expect(time.monotonic() - clicked >= 2, 'the capture waited')
    ctx.note('from the menu to the saved picture: %.1f s' % (time.monotonic() - began))
    ctx.view('ui.show', {'view': 'history'})
    _pick(ctx, _command_control('region'), 'Capture delay*', 'None')
    ctx.wait(lambda: not persisted(ctx)['preferences'].get('captureDelaySeconds'), 'no delay is saved again')


@recipe('shell.region-menu-copy-image', needs=NEEDS, timeout=240, red=other_clipboard)
def copy_region_image(ctx):
    _start(ctx)
    write_clipboard(ctx, 'text from before')
    before = {row['id'] for row in _recent(ctx)}
    _pick(ctx, COPY, 'Copy image from region')
    _drag_region(ctx)
    ctx.wait(lambda: 'image/png' in ctx.shell('timeout 5 wl-paste --list-types')['stdout'], 'the clipboard holds a picture', timeout=20)
    ctx.break_here()
    ctx.expect('image/png' in ctx.shell('timeout 5 wl-paste --list-types')['stdout'], 'the picture stays on the clipboard')
    ctx.note('operations started: %d' % len({row['id'] for row in _recent(ctx)} - before))
    ctx.frame('copied')


@recipe('shell.command-copy-text', needs=('app-profile', 'text-desktop'), timeout=240, red=other_clipboard)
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
    import shlex
    ctx.expect(ctx.shell('wl-copy --type image/png < ' + shlex.quote(path) + ' >/dev/null 2>&1')['returncode'] == 0, 'a picture is on the clipboard')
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
    _button(ctx, _command_control('region'))
    ctx.wait(lambda: _nodes(ctx, objectName='actionRecoveryLink'), 'a banner says why nothing was captured')
    ctx.expect({row['id'] for row in _recent(ctx)} == previous, 'no capture was started')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('banner', window='history')
    _click_history_node(ctx, {'objectName': 'actionRecoveryLink'})
    ctx.break_here()
    _capture_settings(ctx)
    ctx.frame('setting', window='settings')


def _commands(ctx):
    """The command buttons in the header: name -> [x, y, width, height]."""
    return {node['name']: node['rect'] for node in _nodes(ctx, objectName='captureActionButton') if node.get('rect')}


@recipe('shell.narrow-labels', needs=('app-profile',), timeout=180, red=_dragged_back)
def narrow_labels(ctx):
    """In a narrow window the later commands shrink to icons and every command stays on one row."""
    ctx.fixture('app-profile')
    _open(ctx)
    wide = _commands(ctx)
    ctx.expect(len(wide) >= 4, 'the header has its commands')
    ctx.frame('wide', window='history')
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
