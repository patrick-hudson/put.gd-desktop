"""Real clicks on the tray menu's submenu rows, each checked by what the click started."""
from __future__ import annotations

import re
import shlex
import time

from tools.lab.surface_driver import seen, tray_pixels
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


def _activity(ctx):
    return ctx.call('ui.snapshot')['diagnostics']['trayIcon']['activity']


@recipe('tray.icon-attention', 'tray.menu-attention', desktop_drawn=True, timeout=1800, red=in_turn.red)
@in_turn.check
def attention(ctx):
    """Upload clipboard fails by its hotkey in three ways. Each leaves its row in the menu, which leads to what went wrong and is gone after
    that. The icon has a red badge with an exclamation mark for the first seconds.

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

    def no_destination():
        tray._patch(ctx, {'archive': {'root': archive}})
        ctx.fixture('settings-no-output')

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

    def badge():
        def drawn():
            look = tray._look(ctx, box)
            dot = look.dot()
            return dot and look.bars(dot) == 1
        right = tray._said(lambda: ctx.wait(drawn, 'a badge is drawn', timeout=5))
        tray._look(ctx, box, 'failed' if right else 'without-badge')
        tray._frame(ctx, 'with-the-badge')
        ctx.expect(right, marked)

    def plain():
        right = tray._look(ctx, box, 'later').share('plain') > .95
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
    marked, bare = 'the icon has a red badge with an exclamation mark', 'the icon is plain again some seconds later'
    leads = lambda row, page: 'the row %s opens %s' % (row, page or "put.gd's window with a banner about the failure")
    icon, menu = ['tray.icon-attention'], ['tray.menu-attention']

    deleted_file()      # before the icon is looked for: Plasma's own icon for the clipboard moves it along the bar
    box, _, _ = tray._on_bar(ctx, tray._published_glyphs(ctx)[0])
    in_turn.act(ctx, fail, badge, shows=marked, names=icon, kept='with-the-badge')
    over = lambda: ctx.wait(lambda: _activity(ctx) != 'failed', 'put.gd says that the failure was shown long enough', timeout=15)
    over()
    in_turn.look(ctx, fail, plain, over, shows=bare, names=icon, kept='plain-again')
    press('Action failed')
    for row, prepare, page in (('Action failed', None, 'History'), ('Local save failed', no_folder, None), ('Destination error', no_destination, None)):
        if prepare:
            prepare()
        label = row.lower().replace(' ', '-')
        there, gone = 'the menu has the row ' + row, 'the row %s is gone once it was opened' % row
        in_turn.act(ctx, fail, lambda: tray._in_menu(ctx, row, True, there, label), shows=there, names=menu, kept=label)
        in_turn.act(ctx, lambda: press(row), opened(row, page), shows=leads(row, page), names=menu, kept='opened-by-' + label)
        in_turn.look(ctx, fail, lambda: tray._in_menu(ctx, row, False, gone, 'after-' + label), lambda: press(row),
                     shows=gone, names=menu, kept='after-' + label)
    in_turn.end(ctx)


# Desktops on whose bar a tooltip of put.gd's icon has been seen. Of the others it isn't known, and nothing drawn is no failure there.
DRAWS_TOOLTIPS = ('omarchy', 'nixos')
# Only the title is drawn: "put.gd" stood there alone while put.gd's tooltip had the season's greeting as its text (Omarchy, 2026-12-24).
TITLE_ONLY = ('omarchy',)
COMPLETE_SECONDS = 1.5      # put.gd says "Upload complete" no longer than that


def _tooltip_box(before, now, panel, box):
    """Where something new is drawn beside the icon in BOX, next to the bar, since the picture BEFORE; or None."""
    middle, near = (box[0] + box[2]) / 2, []
    for x0, y0, x1, y1 in tray_pixels.changed(before, now, tuple(panel)):
        gap = y0 - panel[3] if panel[1] <= before.height - panel[3] else panel[1] - y1
        if gap <= 60 and x0 - 60 <= middle <= x1 + 60 and x1 - x0 >= 40 and y1 - y0 >= 12:
            near.append((x0, y0, x1, y1))
    if not near:
        return None
    return (max(0, min(b[0] for b in near) - 6), max(0, min(b[1] for b in near) - 6),
            min(now.width, max(b[2] for b in near) + 6), min(now.height, max(b[3] for b in near) + 6))


def _words(ctx, image):
    """The words of a tooltip in one line."""
    from PIL import ImageOps
    grey = ImageOps.autocontrast(image.convert('L'))
    if grey.resize((1, 1)).getpixel((0, 0)) < 128:
        grey = ImageOps.invert(grey)
    return ' '.join(line['text'] for line in tray._ocr(ctx, grey, 6))


def _progress(text):
    """The progress in "Uploading: 18 MB of 60 MB (30%)" as a share, or None if a part is missing or they don't agree."""
    found = re.search(r'([\d.]+) ?MB of ([\d.]+) ?MB ?\((\d+) ?%', text)
    if not found:
        return None
    try:
        sent, total, percent = map(float, found.groups())
    except ValueError:
        return None
    return percent / 100 if total and abs(sent / total - percent / 100) <= .03 else None


class _Tooltip:
    """What the desktop draws beside put.gd's icon while the pointer rests on it."""

    def __init__(self, ctx):
        self.ctx = ctx
        self.box, self.panel, self.before = tray._on_bar(ctx, tray._published_glyphs(ctx)[0])
        self.away()
        self.before = seen.screen(ctx)

    def away(self):
        self.ctx.click_drawn(self.before.width // 2, self.before.height // 2, 0, lambda image: True, button=None)
        time.sleep(1)

    def rest(self):
        """The pointer comes from elsewhere and stays on the icon."""
        self.away()
        self.ctx.click_drawn((self.box[0] + self.box[2]) // 2, (self.box[1] + self.box[3]) // 2, 0, lambda image: True, button=None)

    def now(self):
        """The tooltip as it is drawn now, or None."""
        image = seen.screen(self.ctx)
        box = _tooltip_box(self.before, image, self.panel, self.box)
        return image.crop(box) if box else None

    def read(self, label):
        """The words that come up under a pointer that rests on the icon."""
        ctx, shown = self.ctx, []
        self.rest()

        def drawn():
            one = self.now()
            time.sleep(.3)
            two = self.now()
            shown[:] = [two] if one and two and one.size == two.size else []      # it can grow or fade in
            return shown
        if not tray._said(lambda: ctx.wait(drawn, 'something is drawn beside the icon', timeout=5)):
            self.nothing()
        in_turn.picture(ctx, label, shown[0])
        text = _words(ctx, shown[0])
        in_turn.found(ctx, **{label.replace('-', '_'): text})
        return text

    def nothing(self):
        ctx = self.ctx
        tray._frame(ctx, 'no-tooltip')
        if not ctx.desktop.startswith(DRAWS_TOOLTIPS):
            ctx.blocked('nothing is drawn beside the icon under a resting pointer, and it is not known whether this desktop shows tooltips there')
        ctx.expect(False, 'a tooltip is drawn beside the icon while the pointer rests on it')

    def watch(self, label, wanted, seconds=10):
        """Whether a tooltip with the word WANTED was drawn within SECONDS. It may stand for a moment only: pictures first, reading later."""
        ctx, pictures, times, end = self.ctx, [], [], time.monotonic() + seconds
        while time.monotonic() < end:
            times.append(time.monotonic())
            shown = self.now()
            if shown and not (pictures and pictures[-1].size == shown.size and pictures[-1].tobytes() == shown.tobytes()):
                pictures.append(shown)
        if not pictures:
            self.nothing()
        for shown in reversed(pictures[-25:]):
            text = _words(ctx, shown)
            if wanted in text:
                break
        slowest = max((b - a for a, b in zip(times, times[1:])), default=seconds)
        in_turn.picture(ctx, label, shown)
        in_turn.found(ctx, **{label.replace('-', '_'): text, 'different_pictures': len(pictures), 'seconds_between_two_looks': round(slowest, 2)})
        if wanted not in text and slowest > COMPLETE_SECONDS / 2 and not ctx.broken:
            ctx.blocked('the screen could not be looked at often enough to see words that stand for %s seconds' % COMPLETE_SECONDS)
        return wanted in text


@recipe('tray.tooltip', desktop_drawn=True, timeout=900, red=in_turn.red)
@in_turn.check
def tooltip(ctx):
    """The pointer rests on the icon. The words that the desktop draws beside it say what put.gd does: its name while it is idle, an upload with
    how far it has got, a failure with what to do about it, and an upload that is complete."""
    big, title_only = tray.BIG, ctx.desktop.startswith(TITLE_ONLY)
    if title_only:
        ctx.note("this desktop draws the tooltip's title only, so the progress and the sentence about a failure can't be read")
    tray._begin(ctx, show_ui=False)
    server = ctx.fixture('loopback-s3')
    tray._patch(ctx, {'limits': {'maxFileBytes': 2 * big, 'maxBatchBytes': 2 * big}, 'preferences': {'notifications': False}})
    tray._earlier_banners_away(ctx)
    path = ctx.target.root + '/files/big.bin'
    ctx._tray_uploads = []

    def upload():
        """A new upload stands still once the server has 30 % of it."""
        tray._shell(ctx, 'mkdir -p -m 700 -- %s && head -c %d /dev/urandom > %s' % (shlex.quote(ctx.target.root + '/files'), big, shlex.quote(path)))
        server.control(holdBytes=int(.3 * big))
        sent = ctx.call('upload.files', {'paths': [path], 'profileId': server.profile_id})
        ctx._tray_uploads = [sent.get('operationId') or sent['id']]
        ctx.wait(lambda: _activity(ctx) == 'uploading', 'put.gd uploads', timeout=20)
        time.sleep(1.5)

    def cancelled():
        tray._uploads_over(ctx)
        ctx.wait(lambda: _activity(ctx) == 'idle', 'put.gd is idle again', timeout=15)

    def further():
        server.control(holdBytes=int(.7 * big))
        time.sleep(4)

    tip = _Tooltip(ctx)

    def idle():
        text = tip.read('idle')
        ctx.expect(''.join(text.lower().split()).startswith('put.gd') and not any(title in text for title in tray.TRAY_TITLES), says_idle)

    def uploading():
        text = tip.read('uploading')
        ctx.expect(text.startswith('Uploading'), says_uploading)

    def progress():
        share = _progress(tip.read('progress'))
        ctx.expect(share is not None and abs(share - .7) <= .1, says_progress)

    def failed():
        text = tip.read('failed')
        ctx.expect('Last action failed' in text and (title_only or 'Open the tray menu to review' in text), says_failed)

    def complete():
        ctx.expect(tip.watch('complete', 'Upload complete'), says_complete)

    def release():
        tip.rest()
        server.control()
    says_idle, says_uploading = "the tooltip has put.gd's name while it is idle", 'the title of the tooltip is Uploading'
    says_progress = 'the tooltip has the 70 % that the server has of the upload'
    says_failed = 'the tooltip says that the last action failed' + ('' if title_only else ' and what to do')
    says_complete = 'the tooltip says Upload complete'
    in_turn.look(ctx, upload, idle, cancelled, shows=says_idle, kept='idle')
    in_turn.act(ctx, upload, uploading, shows=says_uploading, kept='uploading')
    if not title_only:
        in_turn.act(ctx, further, progress, shows=says_progress, kept='progress')
    cancelled()
    in_turn.act(ctx, lambda: tray._sent(ctx, server, 'refused.txt', refused=True), failed, shows=says_failed, kept='failed')
    upload()
    # Last: the link is copied then, and on Plasma the icon for the clipboard moves put.gd's along the bar.
    in_turn.act(ctx, release, complete, shows=says_complete, kept='complete')
    in_turn.end(ctx)
