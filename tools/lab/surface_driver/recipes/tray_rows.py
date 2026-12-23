"""Real clicks on the tray menu's submenu rows, each checked by what the click started."""
from __future__ import annotations

import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.recipes import tray


def _open(ctx, *rows):
    """Open the tray menu and click through ROWS."""
    tray._menu(ctx)
    for row in rows:
        tray._press(ctx, row, 'menu item')


def _open_submenu(ctx, row, first):
    """Open the submenu of ROW, whose entry FIRST must be there."""
    _open(ctx, row)
    try:
        tray._node(ctx, first, 'menu item', timeout=5)
    except RecipeFailed:
        # Mint, 2026-12-22: the desktop had just read the menu anew, and the submenu that was opening stayed away.
        ctx.note('the submenu did not open; the menu is closed and opened again')
        tray._dismiss_menu(ctx, depth=2)
        time.sleep(1)
        _open(ctx, row)


def _saved(ctx, operation):
    """The one picture a local capture saved; a red run changes it on disk first."""
    settled = tray._settled(ctx, operation)
    ctx.expect(settled['state'] == 'completed' and len(settled['items']) == 1, 'one picture was captured')
    path = tray._saved_paths(ctx, settled)[0]
    ctx._tray = operation['id'], [path], False
    ctx.break_here()
    return seen.picture(ctx, path)


def _selector(ctx):
    return tray._selector(ctx)


@recipe('tray.menu-edit-sources', desktop_drawn=True, timeout=300, red=tray._menu_gone)
def edit_sources(ctx):
    with tray._local(ctx, desktop_menu=True):
        _open_submenu(ctx, 'edit-sources', tray.CONTROLS['scrolledit'])
        try:
            ctx.break_here()
            for row in ('scrolledit', 'trayEditClipboard', 'trayEditFile'):
                tray._node(ctx, tray.CONTROLS[row], 'menu item')
            tray._menu_frame(ctx, 'after', 'edit')
        finally:
            tray._dismiss_menu(ctx, depth=2)


@recipe('tray.menu-capture-monitor', desktop_drawn=True, timeout=300, red=tray._undone)
def capture_monitor(ctx):
    """Capture monitor saves the whole screen the pointer is on."""
    with tray._local(ctx, desktop_menu=True):
        tray._other_colours(ctx)
        previous = {o['id'] for o in tray._recent(ctx)}
        _open(ctx, 'other-captures')
        tray._menu_frame(ctx, 'before')
        tray._press(ctx, 'Capture monitor', 'menu item')
        picture = _saved(ctx, tray._new_operation(ctx, previous, 'monitor'))
        tray._shows_window(ctx, picture, 'monitor')
        tray._frame(ctx, 'after')


def _first_again(ctx):
    """Red run: the repeat hands out the first picture once more."""
    done = ctx.shell('cp -- %s %s' % (shlex.quote(ctx._first), shlex.quote(ctx._tray[1][0])))
    ctx.expect(done['returncode'] == 0, 'the first picture lies in the place of the second')


@recipe('tray.menu-repeat', desktop_drawn=True, timeout=300, red=_first_again)
def repeat_region(ctx):
    """Repeat last region saves the same part of the screen again, without a selector."""
    with tray._local(ctx):
        box = ctx.geometry('settings')   # not a full-screen window: it would hide the tray
        scale = 1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1)
        x, y, width, height = (round(v * scale) for v in (box['x'] + box['width'] / 4, box['y'] + box['height'] / 4, box['width'] / 2, box['height'] / 2))
        previous = {o['id'] for o in tray._recent(ctx)}
        ctx.keys(tray.CHORDS['region'])
        first = tray._new_operation(ctx, previous, 'region')
        ctx.wait(lambda: _selector(ctx), 'the selector is on the screen')
        tray._focus(ctx, 'region')
        ctx.drag((x, y), (x + width, y + height))
        settled = tray._settled(ctx, first)
        ctx.expect(settled['state'] == 'completed', 'a first region was captured')
        ctx._first = tray._saved_paths(ctx, settled)[0]
        original = seen.picture(ctx, ctx._first)
        # The same place shows something else by the time of the repeat.
        tray._other_colours(ctx)
        previous.add(first['id'])
        _open(ctx, 'other-captures')
        tray._menu_frame(ctx, 'before')
        tray._press(ctx, 'Repeat last region', 'menu item')
        again = _saved(ctx, tray._new_operation(ctx, previous, 'region'))   # put.gd records a repeat as a region capture
        ctx.expect(again.size == original.size, 'the repeated capture has the first one\'s size')
        seen.shows(ctx, again, seen.screen(ctx), (x, y), 'the repeated capture is what the same part of the screen shows now')
        tray._frame(ctx, 'after')


def _no_delay(ctx):
    tray._patch(ctx, {'preferences': {'captureDelaySeconds': 0}})


@recipe('tray.menu-capture-delay', desktop_drawn=True, timeout=300, red=_no_delay)
def capture_delay(ctx):
    """Choosing 3 seconds changes the row's name, and the next capture from the menu waits that long."""
    with tray._local(ctx, desktop_menu=True):
        _open(ctx, 'Capture delay: none')
        tray._menu_frame(ctx, 'before')
        tray._press(ctx, '3 seconds', 'menu item')
        ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == 3,
                 'the delay is 3 seconds')
        _open(ctx, 'Capture delay: 3s')
        rows = tray._nodes(ctx, 'Hotkeys capture at once', 'menu item')
        ctx.expect(len(rows) == 1 and rows[0].get('enabled') is False, 'the menu says hotkeys capture at once')
        tray._menu_frame(ctx, 'chosen')
        tray._dismiss_menu(ctx, depth=2)
        ctx.break_here()
        previous = {o['id'] for o in tray._recent(ctx)}
        _open_submenu(ctx, 'other-captures', 'Capture monitor')
        tray._press(ctx, 'Capture monitor', 'menu item')
        operation = tray._new_operation(ctx, previous, 'monitor')
        time.sleep(1.2)
        ctx.expect(tray._recent_state(ctx, operation['id']) not in tray.TERMINAL, 'the capture is still waiting')
        tray._frame(ctx, 'waiting')
        settled = tray._settled(ctx, operation)
        ctx.expect(settled['state'] == 'completed', 'the capture finishes after the wait')
        tray._frame(ctx, 'after')


def _bar(ctx):
    """The recording bar is on the screen."""
    try:
        return bool(ctx.geometry('bar').get('width'))
    except RecipeBlocked:
        return False


@recipe('tray.menu-recording-status', desktop_drawn=True, timeout=240, red=tray._recording_over)
def recording_status(ctx):
    """During a recording the Record screen row is Show recording, and follows its state."""
    active = ctx._tray_recording = ctx.fixture('tray-active-recording')
    ctx.wait(lambda: active.inspect().get('state') == 'recording', 'recording phase')
    active.uncover()
    tray._menu(ctx)
    tray._node(ctx, 'Show recording (live)', 'menu item')
    ctx.expect(not tray._nodes(ctx, 'Record screen', 'menu item'), 'Record screen is not in the menu')
    tray._menu_frame(ctx, 'live')
    tray._dismiss_menu(ctx, keys=False)      # put.gd may have no window here that keys could go to (Debian, 2026-12-23)
    active.pause()
    ctx.wait(lambda: active.inspect().get('state') == 'paused', 'the recording is paused')
    ctx.wait(lambda: _bar(ctx), 'the recording bar is there')
    ctx.call('recording.overlay', {'id': active.id, 'visible': False})   # so that only the click can bring it back
    ctx.wait(lambda: not _bar(ctx), 'the recording bar is hidden')
    ctx.break_here()
    tray._menu(ctx)
    tray._node(ctx, 'Show recording (paused)', 'menu item')
    tray._menu_frame(ctx, 'paused')
    tray._press(ctx, 'Show recording (paused)', 'menu item')
    ctx.wait(lambda: _bar(ctx), 'the click brings the recording bar back')
    ctx.expect(active.inspect().get('state') == 'paused', 'the same recording is still paused')
    tray._frame(ctx, 'after')
    active.stop()


@recipe('tray.menu-update-available', needs=('events.update-feed',), desktop_drawn=True, timeout=240, red=tray._somewhere_else)
def update_row(ctx):
    """When the (loopback) feed has a newer stable version, the menu names it and the row opens the Updates settings."""
    feed, version = ctx.fixture('events.update-feed'), '99.1231.999'
    # The menu says nothing about nightly versions.
    tray._patch(ctx, {'preferences': {'updates': {'channel': 'stable'}}})
    if ctx.call('update.status').get('channel') != 'stable':
        ctx.blocked('this package gets nightly versions only, and the menu has no row for those')
    feed.publish({'schema': 1, 'channel': 'stable', 'release': {'version': version, 'tag': 'v' + version, 'assets': {}}})
    ctx.call('update.check')
    ctx.wait(lambda: (ctx.call('update.status').get('result') or {}).get('latest') == version, 'the feed offers a newer version')
    tray._opens_updates(ctx, version)
