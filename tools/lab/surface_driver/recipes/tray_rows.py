"""Real clicks on the tray menu's submenu rows, each checked by what the click started."""
from __future__ import annotations

import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.recipes import in_turn, tray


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


READABLE_BADGE = 6      # pixels: in a smaller one the exclamation mark is less than half a pixel wide


def _activity(ctx):
    return ctx.call('ui.snapshot')['diagnostics']['trayIcon']['activity']


@recipe('tray.icon-attention', 'tray.menu-attention', desktop_drawn=True, timeout=1800, red=in_turn.red)
@in_turn.check
def attention(ctx):
    """Upload clipboard fails by its hotkey in three ways. Each leaves its row in the menu, which leads to what went wrong and is gone after
    that. The icon is red and has a badge with an exclamation mark for the first seconds.

    "Capture failed" is not tried: nothing a person can do makes a capture fail for certain on every desktop."""
    from ..fixtures.uploads import clipboard_files
    tray._begin(ctx)
    scope, root = ctx._fixture_manager.scope, ctx.target.root
    archive = ctx.fixture('app-profile').output_dir
    tray._patch(ctx, {'actions': {'clipboard': {'destination': 'local', 'profileId': None, 'shortcut': tray.CHORDS['clipboard']}},
                      'archive': {'root': archive, 'keepUploads': True}, 'preferences': {'notifications': False}})      # a banner can lie over the menu
    tray._earlier_banners_away(ctx)

    def deleted_file():
        path = root + '/files/deleted.txt'
        tray._shell(ctx, 'mkdir -p -m 700 -- %s && echo lantern > %s' % (shlex.quote(root + '/files'), shlex.quote(path)))
        clipboard_files(scope, [path])
        tray._shell(ctx, 'rm -f -- ' + shlex.quote(path))

    def no_folder():
        tray._clipboard(ctx)
        blocked = root + '/files/a-file-and-no-folder'
        tray._shell(ctx, 'echo lantern > ' + shlex.quote(blocked))
        tray._patch(ctx, {'archive': {'root': blocked}})

    def no_output():
        """Only Upload clipboard has nowhere to go. If nothing had, Settings would say so beside the choice and show no banner (#2151)."""
        server = ctx.fixture('loopback-s3')
        # A new profile has no default output of its own yet, so put.gd wants the whole of it (Mint, 2026-12-24).
        tray._patch(ctx, {'archive': {'root': archive, 'keepUploads': False},
                          'captureDefaults': {'destination': 'upload', 'profileId': server.profile_id, 'publicationMode': 'default'}})

    def fail():
        """The hotkey is pressed, and put.gd has shown the failure. The window is on a page that no row leads to."""
        ctx.wait(lambda: _activity(ctx) != 'failed', 'the badge of the last failure is over', timeout=15)
        for view in ('history', 'settings'):        # the banner of the last failure goes with the change of the tab
            ctx.view('ui.show', {'view': view})
        tray._bound(ctx, 'clipboard')
        time.sleep(2)       # put.gd takes the same failure within two seconds as one press
        ctx.keys(tray.CHORDS['clipboard'])
        try:
            ctx.wait(lambda: _activity(ctx) == 'failed', 'put.gd has seen the failure', timeout=15, interval=.1)
        except RecipeFailed:
            ctx.blocked('pressing the hotkey did not end in a failure')

    def press(row):
        tray._menu(ctx)
        tray._press(ctx, row, 'menu item')
        time.sleep(1)

    def icon_now(label=None):
        """The icon where it is now: another program's new icon moves it along the bar."""
        return tray._look(ctx, tray._moved(ctx, box), label)

    def badge():
        def drawn():
            look = icon_now()
            disc = look.badge()
            if disc and disc[2] < READABLE_BADGE:
                ctx.blocked('the badge is %d pixels wide on this bar, too small to tell what is in it' % disc[2])
            return disc and look.bars(disc) == 1 and look.mark_is_red(disc)
        right = tray._said(lambda: ctx.wait(drawn, 'a badge is drawn', timeout=5))
        icon_now('failed' if right else 'without-badge')
        tray._frame(ctx, 'with-the-badge')
        ctx.expect(right, marked)

    def fail_and_see():
        """The bar shows the failed icon too, and not the plain one from before. It draws it a moment after put.gd has changed it."""
        fail()
        if not tray._said(lambda: ctx.wait(lambda: icon_now().badge(), 'the bar has the icon of the failure', timeout=3, interval=.2)):
            ctx.blocked('the bar did not draw the icon of the failure in time')

    def plain():
        # The bar draws it a moment after put.gd has changed it. The badge stands for eight seconds, longer than this waits.
        right = tray._said(lambda: ctx.wait(lambda: icon_now().share('plain') > .95, 'the icon is plain', timeout=4))
        icon_now('later')
        tray._frame(ctx, 'plain-again')
        ctx.expect(right, bare)

    def opened(row, page):
        def look():
            if page:
                right = tray._said(lambda: tray._page(ctx, page))
            else:
                right = tray._said(lambda: ctx.wait(lambda: tray._nodes(ctx, 'Dismiss action error'), 'the banner is there', timeout=10))
            tray._frame(ctx, 'opened-by-' + row.lower().replace(' ', '-'))
            ctx.expect(right, leads(row, page))
        return look
    marked, bare = 'the icon is red and has a badge with an exclamation mark', 'the icon is plain again some seconds later'
    leads = lambda row, page: 'the row %s opens %s' % (row, page or "put.gd's window with a banner about the failure")
    icon, menu = ['tray.icon-attention'], ['tray.menu-attention']

    deleted_file()      # before the icon is looked for: Plasma's own icon for the clipboard moves it along the bar
    # Asked before a failure: the look for the icon in the accessibility tree takes five seconds where it isn't (Mint, Budgie), and the badge
    # stands for eight. The answer is kept.
    tray._by_pixels(ctx)
    box, _, _ = tray._on_bar(ctx, tray._published_glyphs(ctx)[0])
    in_turn.act(ctx, fail, badge, shows=marked, names=icon, kept='with-the-badge')
    over = lambda: ctx.wait(lambda: _activity(ctx) != 'failed', 'put.gd says that the failure was shown long enough', timeout=15)
    over()
    in_turn.look(ctx, fail_and_see, plain, over, shows=bare, names=icon, kept='plain-again')
    press('Action failed')

    def in_menu(row, right, words, label):
        # The badge goes after eight seconds, also between the look at put.gd's icon and the search for it on the bar. Then put.gd's button in
        # the window list was the nearest to it and got the click (Mint, 2026-12-24). The row stays longer than the badge.
        over()
        tray._in_menu(ctx, row, right, words, label)
    for row, prepare, page in (('Action failed', None, 'History'), ('Local save failed', no_folder, None), ('Destination error', no_output, None)):
        if prepare:
            prepare()
        label = row.lower().replace(' ', '-')
        there, gone = 'the menu has the row ' + row, 'the row %s is gone once it was opened' % row
        in_turn.act(ctx, fail, lambda: in_menu(row, True, there, label), shows=there, names=menu, kept=label)
        in_turn.act(ctx, lambda: press(row), opened(row, page), shows=leads(row, page), names=menu, kept='opened-by-' + label)
        in_turn.look(ctx, fail, lambda: in_menu(row, False, gone, 'after-' + label), lambda: press(row),
                     shows=gone, names=menu, kept='after-' + label)
    in_turn.end(ctx)
