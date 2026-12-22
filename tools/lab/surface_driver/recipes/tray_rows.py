"""Real clicks on the tray menu's submenu rows, each checked by what the click started."""
from __future__ import annotations

import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.recipes import tray


def _open(ctx, *rows):
    """Open the tray menu and click through ROWS."""
    tray._menu(ctx)
    for row in rows:
        tray._press(ctx, row, 'menu item')


def _saved(ctx, operation):
    """The one picture a local capture saved; a red run changes it on disk first."""
    settled = tray._settled(ctx, operation)
    ctx.expect(settled['state'] == 'completed' and len(settled['items']) == 1, 'one picture was captured')
    path = tray._saved_paths(ctx, settled)[0]
    ctx._tray = operation['id'], [path], False
    ctx.break_here()
    return seen.picture(ctx, path)


def _selector_row(interaction, parent, label, action):
    @recipe(interaction, desktop_drawn=True, red=tray._undone)
    def row(ctx):
        """The row opens the region selector for its own action, and Escape ends that."""
        with tray._local(ctx, desktop_menu=True):
            previous = {o['id'] for o in tray._recent(ctx)}
            _open(ctx, parent)
            tray._menu_frame(ctx, 'before')
            tray._press(ctx, label, 'menu item')
            operation = tray._new_operation(ctx, previous, action)
            ctx.wait(lambda: _selector(ctx), 'the selector is on the screen')
            tray._frame(ctx, 'after')
            ctx._tray = operation['id'], [], False
            ctx.break_here()
            time.sleep(.5)
            ctx.expect(_selector(ctx) and tray._recent_state(ctx, operation['id']) not in tray.TERMINAL,
                       'the selector stays on the screen')
            tray._focus(ctx, 'region')
            ctx.keys('Esc')
            ctx.expect(tray._settled(ctx, operation)['state'] == 'cancelled', 'Escape cancels it')
    row.__name__ = interaction.replace('.', '_').replace('-', '_')
    return row


def _selector(ctx):
    return any((n.get('rect') or [0, 0, 0, 0])[2] > 0 for n in ctx.accessible(
        {'owned': True, 'name': 'Capture region', 'visible': True, 'showing': True}))


for _id, _parent, _label, _action in (
    ('tray.menu-capture-scroll', 'other-captures', 'Capture scrolling region', 'scroll'),
    ('tray.menu-scroll-edit', 'edit-sources', 'Scroll capture & edit', 'scrolledit'),
    ('tray.menu-copy-text', 'copy-sources', 'Copy text from region', 'text'),
    ('tray.menu-copy-image', 'copy-sources', 'Copy image from region', 'copyimage'),
):
    globals()[_id.replace('.', '_').replace('-', '_')] = _selector_row(_id, _parent, _label, _action)


@recipe('tray.menu-edit-sources', desktop_drawn=True, red=tray._menu_gone)
def edit_sources(ctx):
    with tray._local(ctx, desktop_menu=True):
        _open(ctx, 'edit-sources')
        try:
            ctx.break_here()
            for row in ('scrolledit', 'trayEditClipboard', 'trayEditFile'):
                tray._node(ctx, tray.CONTROLS[row], 'menu item')
            tray._menu_frame(ctx, 'after', 'edit')
        finally:
            tray._dismiss_menu(ctx, depth=2)


@recipe('tray.menu-capture-monitor', desktop_drawn=True, red=tray._undone)
def capture_monitor(ctx):
    """Capture monitor saves the whole screen the pointer is on."""
    with tray._local(ctx, desktop_menu=True):
        previous = {o['id'] for o in tray._recent(ctx)}
        _open(ctx, 'other-captures')
        tray._menu_frame(ctx, 'before')
        tray._press(ctx, 'Capture monitor', 'menu item')
        picture = _saved(ctx, tray._new_operation(ctx, previous, 'monitor'))
        tray._shows_window(ctx, picture, 'monitor')
        tray._frame(ctx, 'after')


@recipe('tray.menu-repeat', desktop_drawn=True, red=tray._undone)
def repeat_region(ctx):
    """Repeat last region saves the same part of the screen again, without a selector."""
    with tray._local(ctx):
        ctx.fixture('selector-desktop').command('freeze')
        tray._focus(ctx, 'trayFixture')
        box = ctx.geometry('trayFixture')
        x, y = round(box['x'] + box['width'] / 4), round(box['y'] + box['height'] / 4)
        width, height = round(box['width'] / 2), round(box['height'] / 2)
        previous = {o['id'] for o in tray._recent(ctx)}
        ctx.keys(tray.CHORDS['region'])
        first = tray._new_operation(ctx, previous, 'region')
        ctx.wait(lambda: _selector(ctx), 'the selector is on the screen')
        tray._focus(ctx, 'region')
        ctx.drag((x, y), (x + width, y + height))
        settled = tray._settled(ctx, first)
        ctx.expect(settled['state'] == 'completed', 'a first region was captured')
        original = seen.picture(ctx, tray._saved_paths(ctx, settled)[0])
        previous.add(first['id'])
        _open(ctx, 'other-captures')
        tray._menu_frame(ctx, 'before')
        tray._press(ctx, 'Repeat last region', 'menu item')
        again = _saved(ctx, tray._new_operation(ctx, previous, 'repeat'))
        ctx.expect(again.size == original.size, 'the repeated capture has the first one\'s size')
        ctx.expect(seen.alike(again, original) >= seen.SHARE, 'the repeated capture shows the same part of the screen')
        seen.shows(ctx, again, seen.screen(ctx), (x, y), 'the repeated capture is on the screen where it was selected')
        tray._frame(ctx, 'after')


def _no_delay(ctx):
    tray._patch(ctx, {'preferences': {'captureDelaySeconds': 0}})


@recipe('tray.menu-capture-delay', desktop_drawn=True, red=_no_delay)
def capture_delay(ctx):
    """Choosing 3 seconds changes the row's name, and the next capture from the menu waits that long."""
    with tray._local(ctx, desktop_menu=True):
        _open(ctx, 'Capture delay: none')
        tray._menu_frame(ctx, 'before')
        tray._press(ctx, '3 seconds')
        ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == 3,
                 'the delay is 3 seconds')
        _open(ctx, 'Capture delay: 3s')
        rows = tray._nodes(ctx, 'Hotkeys capture at once')
        ctx.expect(len(rows) == 1 and rows[0].get('enabled') is False, 'the menu says hotkeys capture at once')
        tray._menu_frame(ctx, 'chosen')
        tray._dismiss_menu(ctx, depth=2)
        ctx.break_here()
        previous = {o['id'] for o in tray._recent(ctx)}
        _open(ctx, 'other-captures')
        tray._press(ctx, 'Capture monitor', 'menu item')
        operation = tray._new_operation(ctx, previous, 'monitor')
        time.sleep(1.2)
        ctx.expect(tray._recent_state(ctx, operation['id']) not in tray.TERMINAL, 'the capture is still waiting')
        tray._frame(ctx, 'waiting')
        settled = tray._settled(ctx, operation)
        ctx.expect(settled['state'] == 'completed', 'the capture finishes after the wait')
        tray._frame(ctx, 'after')


@recipe('tray.menu-recording-status', desktop_drawn=True, timeout=240, red=tray._recording_over)
def recording_status(ctx):
    """During a recording the Record screen row is Show recording, and follows its state."""
    active = ctx._tray_recording = ctx.fixture('tray-active-recording')
    ctx.wait(lambda: active.inspect().get('state') == 'recording', 'recording phase')
    tray._menu(ctx)
    tray._node(ctx, 'Show recording (live)', 'menu item')
    ctx.expect(not tray._nodes(ctx, 'Record screen', 'menu item'), 'Record screen is not in the menu')
    tray._menu_frame(ctx, 'live')
    ctx.keys('Esc')
    active.pause()
    ctx.wait(lambda: active.inspect().get('state') == 'paused', 'the recording is paused')
    ctx.break_here()
    tray._menu(ctx)
    tray._node(ctx, 'Show recording (paused)', 'menu item')
    tray._menu_frame(ctx, 'paused')
    tray._press(ctx, 'Show recording (paused)', 'menu item')
    ctx.wait(lambda: ctx.geometry('bar').get('width'), 'the recording bar is on the screen')
    ctx.expect(active.inspect().get('state') == 'paused', 'the same recording is still paused')
    tray._frame(ctx, 'after')
    active.stop()


@recipe('tray.menu-update-available', needs=('events.update-feed',), desktop_drawn=True, timeout=240, red=tray._menu_gone)
def update_row(ctx):
    """When the (loopback) feed has a newer version, the menu names it and the row opens the Updates settings."""
    feed = ctx.fixture('events.update-feed')
    ctx.call('update.check')
    ctx.wait(lambda: (ctx.call('update.status').get('result') or {}).get('updateAvailable'), 'the feed offers a newer version')
    tray._menu(ctx)
    ctx.break_here()
    tray._menu_frame(ctx, 'before')
    tray._press(ctx, 'Update: ' + feed['version'], 'menu item')
    ctx.wait(lambda: ctx.call('ui.viewState').get('settings', {}).get('section') == 'General', 'the row opens the page with the updates')
    tray._frame(ctx, 'after')
