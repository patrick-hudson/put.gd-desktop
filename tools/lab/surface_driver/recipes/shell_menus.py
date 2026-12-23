"""The menus beside the capture buttons: every entry does what it says."""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.target import input_release, qcodes
from .breaks import other_clipboard, write_clipboard
from .history import (_capture_settings, _dragged_back, _resize_point, _click_history_node, _command_control, _new_operation, _nodes, _open, _recent, _result, _settle,
                      _wait_menu, _wait_window, _window_buttons_ready, _window_node)
from . import editor, in_turn, settings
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


def _one(ctx, identity):
    """The file of the one picture this operation saved."""
    state = _settle(ctx, identity)
    if state['state'] != 'completed' or len(state.get('items', [])) != 1:
        in_turn.found(ctx, the_capture_ended=state['state'], pictures=len(state.get('items', [])), error=(state.get('error') or {}).get('code'),
                      message=(state.get('error') or {}).get('message'))
        ctx.expect(False, 'one picture is saved')
    return state['items'][0]['local']['path']


def _cancelled(ctx):
    ctx.call('operation.cancel', {'id': ctx.operation})


def _scroll_state(ctx, identity):
    view = ctx.call('scroll.inspect', {'id': identity})
    return view.get('session', view).get('state')


def _state(ctx, identity):
    return _result(ctx.call('operation.inspect', {'id': identity}))['state']


def _close_editor(ctx):
    _result(ctx.call('editor.cancel', {'id': ctx.operation}))


def _drag_region(ctx, aside=False):
    """Select the middle quarter of the first screen, or an area of the same size a little ASIDE of it."""
    _wait_window(ctx, 'region')
    x, y, width, height = ctx.fixture('selector-desktop').screens[0]
    x, y = (x + width // 8, y + height // 8) if aside else (x, y)
    ctx.focus('region', raise_window=False)
    ctx.drag((x + width // 4, y + height // 4), (x + 3 * width // 4, y + 3 * height // 4))


def _region(ctx, aside=False):
    """Capture that area with Capture region. Gives the saved file; put.gd's window stays away."""
    ctx.view('ui.show', {'view': 'history'})
    ctx.previous = {row['id'] for row in _recent(ctx)}
    _button(ctx, _command_control('region'))
    operation = _new_operation(ctx, ctx.previous, 'region')
    _drag_region(ctx, aside)
    return _settle(ctx, operation['id'])['items'][0]['local']['path']


def _entry(ctx, control, *entries):
    """Pick an entry of History's menus. Gives the operation it started."""
    ctx.view('ui.show', {'view': 'history'})
    ctx.previous = {row['id'] for row in _recent(ctx)}
    _pick(ctx, control, *entries)
    return _next(ctx, ctx.previous)['id']


def _still(ctx):
    """As _start, with a pattern that stands still, so that a picture and the screen can be compared."""
    _start(ctx)
    ctx.fixture('selector-desktop').command('freeze')
    time.sleep(1)


def _share(one, other, edge=0):
    """The share of pixels that match, without a strip along the edges that is EDGE of the height wide. 0 for pictures of different sizes."""
    if one.size != other.size:
        return 0
    cut = round(one.height * edge)
    one, other = (picture.crop((cut, cut, picture.width - cut, picture.height - cut)) for picture in (one, other))
    return seen.alike(one, other)


def _whole_screen(ctx):
    """What the first screen shows. put.gd's window is away since the capture before this."""
    ctx.fixture('selector-desktop').command('raise')
    if ctx.profile.get('notification_server') in ('mako', 'quickshell', 'budgie-daemon'):
        ctx._try_clear_screen()      # put.gd's "Saved locally" stays for ten seconds, further in than the strip that isn't compared
    time.sleep(1)
    return seen.screen(ctx)


def _dragged_area(ctx):
    """What the screen shows where _drag_region drags."""
    screen = _whole_screen(ctx)
    width, height = ctx.fixture('selector-desktop').screens[0][2:]
    by = screen.width / width
    return screen.crop(tuple(round(v * by) for v in (width // 4, height // 4, 3 * width // 4, 3 * height // 4)))


def _later(ctx, older, area=None, edge=0):
    """The pattern runs on for a moment and stops again, so that OLDER, a picture just taken, is an old one. Gives what the AREA shows now,
    which is the dragged one unless said otherwise."""
    scene, area = ctx.fixture('selector-desktop'), area or _dragged_area
    then = area(ctx)
    in_turn.picture(ctx, 'the-older-picture', older)
    if _share(older, then, edge) < seen.SHARE:
        in_turn.picture(ctx, 'the-screen-then', then)
        ctx.blocked('the first capture and the screen could not be compared')
    scene.command('resume')
    time.sleep(2)
    scene.command('freeze')
    time.sleep(1)
    now = area(ctx)
    if _share(older, now, edge) >= seen.SHARE:
        ctx.blocked('the test pattern did not run on')
    in_turn.picture(ctx, 'the-screen-now', now)
    return now


def _is(ctx, made, wanted, shows, edge=0):
    """MADE, a picture of put.gd, is the WANTED one."""
    in_turn.picture(ctx, 'the-picture', made)
    share = _share(made, wanted, edge)
    in_turn.found(ctx, size_of_the_picture=made.size, wanted_size=wanted.size, percent_of_the_pixels_that_match=round(share * 100, 2))
    ctx.expect(share >= seen.SHARE, shows)


def _copied(ctx, path):
    writer = ctx.profile.get('settings', {}).get('clipboard_write_command') or 'wl-copy'
    ctx.expect(ctx.shell(writer.replace(' --type text/plain', '') + ' -t image/png < ' + shlex.quote(path) + ' >/dev/null 2>&1')['returncode'] == 0,
               'a picture is on the clipboard')


@recipe('shell.region-menu', needs=NEEDS, timeout=480, red=in_turn.red)
@in_turn.check
def repeat_last_region(ctx):
    """Repeat last region saves what that area shows now. Red: the last region was another one; put.gd hands out the picture from before."""
    _still(ctx)
    shows = 'the picture is what the same area shows now'
    older = seen.picture(ctx, _region(ctx))
    now = _later(ctx, older)

    def repeated():
        ctx.made = seen.picture(ctx, _one(ctx, _entry(ctx, _command_control('region'), 'Repeat last region')))
        _is(ctx, ctx.made, now, shows)
    in_turn.look(ctx, lambda: _region(ctx, aside=True), repeated, lambda: _region(ctx), shows=shows)
    handed = [ctx.made]
    in_turn.look(ctx, lambda: handed.insert(0, older), lambda: _is(ctx, handed[0], now, shows), lambda: handed.pop(0), shows=shows)
    ctx.frame('repeated')
    in_turn.end(ctx)


@recipe('shell.command-capture-monitor', needs=NEEDS, timeout=480, red=in_turn.red)
@in_turn.check
def capture_monitor(ctx):
    """Capture monitor saves a picture as large as the monitor, of what it shows now. Red: only an area of the monitor is captured;
    put.gd hands out the picture from before. A strip along the edges is not compared: the desktop's own panel comes and goes there."""
    _still(ctx)
    shows, strip, handed = 'the picture is the whole monitor as it is now', 1 / 15, []

    def monitor():
        operation = _entry(ctx, _command_control('region'), 'Capture monitor')
        if len(ctx.fixture('selector-desktop').screens) > 1:
            _wait_window(ctx, 'region')
            ctx.focus('region', raise_window=False)
            ctx.keys('Return')
        return _one(ctx, operation)

    def hand(path):
        handed[:] = [seen.picture(ctx, path)]
    older = seen.picture(ctx, monitor())
    now = _later(ctx, older, _whole_screen, strip)
    hand(monitor())
    right = lambda: _is(ctx, handed[0], now, shows, strip)
    in_turn.look(ctx, lambda: hand(_region(ctx)), right, lambda: hand(monitor()), shows=shows)
    in_turn.look(ctx, lambda: handed.insert(0, older), right, lambda: handed.pop(0), shows=shows)
    ctx.frame('captured')
    in_turn.end(ctx)


def _drag_and_stop(ctx):
    """Drag the area of a scrolling capture and end it there: a picture of one screen."""
    ctx.wait(lambda: _scroll_state(ctx, ctx.operation) == 'selecting', 'the selector waits for the drag', timeout=10)
    if ctx.profile.get('session') != 'x11':
        _wait_window(ctx, 'recsel')
    time.sleep(1)       # a drag that begins before the selector is drawn is lost
    x, y, width, height = ctx.fixture('selector-desktop').screens[0]
    ctx.fixture('scroll')._sweep((x + width // 4, y + height // 4), (x + 3 * width // 4, y + 3 * height // 4))
    ctx.wait(lambda: _scroll_state(ctx, ctx.operation) == 'capturing', 'the scrolling capture starts after the drag', timeout=15)
    time.sleep(1.2)     # its first frame
    ctx.call('scroll.stop', {'id': ctx.operation})


@recipe('shell.command-capture-scroll', 'shell.edit-menu-scroll', needs=NEEDS, timeout=480, red=in_turn.red)
@in_turn.check
def scroll_entries(ctx):
    """Both entries ask for the region to scroll. Escape cancels the first; after the second the capture opens in the editor.
    Red: each selector is cancelled, and the first entry is used where the editor has to follow."""
    _still(ctx)
    plain, edit = (_command_control('region'), 'Capture scrolling region'), (EDIT, 'Capture scrolling region & edit')
    x11 = ctx.profile.get('session') == 'x11'
    for name, entry in (('shell.command-capture-scroll', plain), ('shell.edit-menu-scroll', edit)):
        shows = entry[1] + ' waits for the region to scroll'

        def waits():
            ctx.wait(lambda: _scroll_state(ctx, ctx.operation) == 'selecting', shows, timeout=10)
            if not x11:
                _wait_window(ctx, 'recsel')     # put.gd asks with the selector of recordings, on GNOME too
            time.sleep(1)
            ctx.frame('selector-' + entry[1])
            ctx.expect(_scroll_state(ctx, ctx.operation) == 'selecting', shows)
        _entry(ctx, *entry)
        in_turn.look(ctx, lambda: (_cancelled(ctx), _settle(ctx, ctx.operation)), waits, lambda: _entry(ctx, *entry),
                     shows=shows, names=[name], kept='selector-' + entry[1])
        if entry is edit:
            break
        if x11:
            # On X11 this selector is only a pointer until the drag begins. It has no window that can be found, and it has the keyboard.
            with input_release(ctx.review, label='a key chord'):
                ctx.target.key(qcodes('Esc'))
        else:
            ctx.focus('recsel', raise_window=False)
            ctx.keys('Esc')
        ctx.expect(_settle(ctx, ctx.operation)['state'] == 'cancelled', 'Escape cancels it')
    shows = 'the scrolling capture opens in the editor'
    _drag_and_stop(ctx)

    def follows():
        # put.gd says "editing" before the editor's window is there, and would say it without one too.
        ctx.wait(lambda: _state(ctx, ctx.operation) == 'editing' and ctx.windows({'title': ctx.profile['window_titles']['editor']}), shows, timeout=20)
        ctx.frame('editor')

    def without_edit():
        ctx.wait(lambda: _state(ctx, ctx.operation) == 'editing', 'the editor of the first capture is open', timeout=20)
        _close_editor(ctx)
        _entry(ctx, *plain)
        _drag_and_stop(ctx)
    in_turn.look(ctx, without_edit, follows, lambda: (_entry(ctx, *edit), _drag_and_stop(ctx)), shows=shows, names=['shell.edit-menu-scroll'], kept='editor')
    _close_editor(ctx)
    in_turn.end(ctx)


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


@recipe('shell.region-menu-copy-image', needs=NEEDS, timeout=480, red=in_turn.red)
@in_turn.check
def copy_region_image(ctx):
    """The clipboard has the picture of what the dragged area shows now. Red: a picture of another area, and the one from before."""
    _still(ctx)
    shows, session = 'the picture on the clipboard is what the dragged area shows now', ctx.profile['session']
    first = _region(ctx)
    now = _later(ctx, seen.picture(ctx, first))
    copy = ctx.fixture('app-profile').output_dir + '/copied.png'

    def copies():
        write_clipboard(ctx, 'text from before')
        ctx.view('ui.show', {'view': 'history'})
        _pick(ctx, COPY, 'Copy image from region')
        _drag_region(ctx)
        ctx.wait(lambda: 'image/png' in ctx.shell(OFFERED[session])['stdout'], 'the clipboard holds a picture', timeout=20)

    def on_the_clipboard():
        ctx.expect(ctx.shell(PICTURE[session] + ' > ' + shlex.quote(copy))['returncode'] == 0, 'the picture stays on the clipboard')
        _is(ctx, seen.picture(ctx, copy), now, shows)
    copies()
    in_turn.look(ctx, lambda: _copied(ctx, _region(ctx, aside=True)), on_the_clipboard, copies, shows=shows)
    in_turn.look(ctx, lambda: _copied(ctx, first), on_the_clipboard, shows=shows)
    ctx.frame('copied')
    in_turn.end(ctx)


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


@recipe('shell.edit-source-menu', needs=NEEDS, timeout=480, red=in_turn.red)
@in_turn.check
def edit_sources(ctx):
    """Edit clipboard image opens the picture on the clipboard, which isn't the last capture. Red: the last capture is on the clipboard."""
    _still(ctx)
    shows = 'the editor has the picture from the clipboard'
    wanted, last = _region(ctx, aside=True), _region(ctx)
    picture = seen.picture(ctx, wanted)
    if _share(picture, seen.picture(ctx, last)) >= seen.SHARE:
        ctx.blocked('the two captures look the same')
    _copied(ctx, wanted)

    def opened():
        operation = _entry(ctx, EDIT, 'Edit clipboard image')
        ctx.wait(lambda: _state(ctx, operation) == 'editing', 'the clipboard picture opens in the editor', timeout=20)
        ctx.frame('editor')
        path = ctx._fixture_manager.scope.root + '/from-the-editor.png'
        ctx.call('editor.saveCopy', {'id': operation, 'path': path, 'overwrite': True})
        _close_editor(ctx)
        _is(ctx, seen.picture(ctx, path), picture, shows)
    in_turn.look(ctx, lambda: _copied(ctx, last), opened, lambda: _copied(ctx, wanted), shows=shows)
    in_turn.end(ctx)


@recipe('shell.action-recovery-banner', needs=('settings-multi-profile',), timeout=300, red=in_turn.red)
@in_turn.check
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
    # Settings is open already, so only its page tells whether the click did anything. The failure run looks before the click.
    in_turn.act(ctx, lambda: _click_history_node(ctx, {'name': 'Change output', 'role': 'push button'}), lambda: _capture_settings(ctx),
                shows='resident reports Settings Save & share section', kept=in_turn.SCREEN)
    in_turn.end(ctx)


def _commands(ctx):
    """The command buttons in the header: name -> [x, y, width, height]."""
    buttons = _nodes(ctx, objectName='captureActionButton')
    if not buttons and ctx.profile['at_spi'].get('object_names') is False:       # Mint: by the names a person hears
        controls = _command_control('region'), EDIT, _command_control('record'), COPY, _command_control('clipboard'), {'name': 'Make an album'}
        buttons = [node for control in controls for node in _nodes(ctx, **control)]
    return {node['name']: node['rect'] for node in buttons if node.get('rect')}


def _tiled(ctx):
    return (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl'


def _as_wide_as(ctx, width, height=800):
    """Hyprland gives a window its place in a row of tiles, with no edges to drag: its own commands float it and set its size."""
    box = ctx.geometry('history')
    window = 'address:' + box['window_id']
    editor._hyprland(ctx, 'float({action="enable",window="%s"})' % window, 'setfloating ' + window)
    editor._hyprland(ctx, 'resize({x=%d,y=%d,window="%s"})' % (width, height, window), 'resizewindowpixel exact %d %d,%s' % (width, height, window))
    ctx.wait(lambda: [ctx.geometry('history')[k] for k in ('width', 'height')] == [width, height], 'the desktop resized the window')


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
