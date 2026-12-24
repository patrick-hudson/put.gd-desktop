"""Real clicks on the tray menu's submenu rows, each checked by what the click started."""
from __future__ import annotations

import re
import shlex
import time
from datetime import datetime

from tools.lab.surface_driver import seen, tray_pixels
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, recipe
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


def _last_operation(ctx, before):
    """What put.gd has done since, in words, where a failure was expected: the operations that aren't in BEFORE. And whether one of them failed."""
    said, failed = ['put.gd shows ' + str(tray._activity(ctx))], False
    for row in tray._recent(ctx):
        if row['id'] not in before:
            state = ctx.call('operation.inspect', {'id': row['id']})
            failed = failed or state.get('state') == 'failed'
            copies = [(item.get('local') or {}).get('status') for item in state.get('items') or ()]
            said.append('%s is %s, %s, local copies: %s' % (state.get('action'), state.get('state'), state.get('phase'), copies))
    return '; '.join(said) if len(said) > 1 else said[0] + ' and started nothing', failed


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

    case = ['with a deleted file']

    def deleted_file():
        path = root + '/files/deleted.txt'
        tray._shell(ctx, 'mkdir -p -m 700 -- %s && echo lantern > %s' % (shlex.quote(root + '/files'), shlex.quote(path)))
        clipboard_files(scope, [path])
        tray._shell(ctx, 'rm -f -- ' + shlex.quote(path))

    def no_folder():
        case[0] = 'with no folder for local copies'
        tray._clipboard(ctx)
        blocked = root + '/files/a-file-and-no-folder'
        tray._shell(ctx, 'echo lantern > ' + shlex.quote(blocked))
        tray._patch(ctx, {'archive': {'root': blocked}})

    def no_output():
        """Only Upload clipboard has nowhere to go. If nothing had, Settings would say so beside the choice and show no banner (#2151)."""
        case[0] = 'with nowhere to save or upload to'
        server = ctx.fixture('loopback-s3')
        # A new profile has no default output of its own yet, so put.gd wants the whole of it (Mint, 2026-12-24).
        tray._patch(ctx, {'archive': {'root': archive, 'keepUploads': False},
                          'captureDefaults': {'destination': 'upload', 'profileId': server.profile_id, 'publicationMode': 'default'}})

    def fail():
        """The hotkey is pressed, and put.gd has shown the failure. The window is on a page that no row leads to."""
        ctx.wait(lambda: tray._activity(ctx) != 'failed', 'the badge of the last failure is over', timeout=15)
        for view in ('history', 'settings'):        # the banner of the last failure goes with the change of the tab
            ctx.view('ui.show', {'view': view})
        tray._bound(ctx, 'clipboard')
        before = {o['id'] for o in tray._recent(ctx)}
        time.sleep(2)       # put.gd takes the same failure within two seconds as one press
        ctx.keys(tray.CHORDS['clipboard'])
        try:
            ctx.wait(lambda: tray._activity(ctx) == 'failed', 'put.gd has seen the failure', timeout=15, interval=.1)
        except RecipeFailed:
            tray._frame(ctx, 'no-failure')
            said, failed = _last_operation(ctx, before)
            if failed and not ctx.broken:
                ctx.expect(False, 'the icon shows the failure %s; %s' % (case[0], said))
            ctx.blocked('pressing the hotkey did not end in a failure %s; %s' % (case[0], said))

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
    over = lambda: tray._badge_over(ctx)
    over()
    in_turn.look(ctx, fail_and_see, plain, over, shows=bare, names=icon, kept='plain-again')
    press('Action failed')
    for row, prepare, page in (('Action failed', None, 'History'), ('Local save failed', no_folder, None), ('Destination error', no_output, None)):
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
DRAWS_TOOLTIPS = ('nixos', 'omarchy')
HELD_SECONDS = 600          # as long as the storage server of the checks holds an upload
COMPLETE_SECONDS = 1.5      # put.gd says "Upload complete" no longer than that
SAME_SHAPE = .85    # two pictures of one icon are at least this alike; see _Tooltip.ours
SEEN_SECONDS = 1    # words that stand shorter than this can't be asked of the bar


def _tooltip_box(before, now, panel, box):
    """Where something new is drawn beside the icon in BOX, next to the bar, since the picture BEFORE; or None. For a screen at 100 %."""
    middle, near = (box[0] + box[2]) / 2, []
    for x0, y0, x1, y1 in tray_pixels.changed(before, now, tuple(panel)):
        gap = y0 - panel[3] if panel[1] <= before.height - panel[3] else panel[1] - y1
        # What is lower than a line of words is the bar's own light around the icon under the pointer.
        if gap <= 60 and x0 - 60 <= middle <= x1 + 60 and x1 - x0 >= 24 and y1 - y0 >= 18:
            near.append((x0, y0, x1, y1))
    return (min(b[0] for b in near), min(b[1] for b in near), max(b[2] for b in near), max(b[3] for b in near)) if near else None


def _whole_bar(ctx, image, box):
    """The whole bar with the icon in BOX, up to the edge of the screen. What lights up on it under the pointer is no tooltip."""
    if tray._profile(ctx).get('pixels'):
        return tray._panel(ctx, image)
    top = box[1] + box[3] < image.height
    left, right = max(0, box[0] - 6), min(image.width, box[2] + 6)
    colour = tray_pixels.background(image.crop((left, box[1], right, box[3])))
    y, step = (box[3], 1) if top else (box[1] - 1, -1)
    for _ in range(25):
        row = [image.getpixel((x, y)) for x in range(left, right)]
        if sum(max(abs(a - b) for a, b in zip(pixel, colour)) <= 24 for pixel in row) < len(row) / 2:
            return (0, 0, image.width, y) if top else (0, y + 1, image.width, image.height)
        y += step
    ctx.blocked('where the bar ends could not be told from what lies beside it')


BORDER = 5      # pixels: more than the border of a tooltip with its round corners, less than the space around the words


def _readings(ctx, image):
    """The lines of words in a tooltip, from the top, as they are read in each of three ways, with how sure tesseract is of them."""
    inside = image.crop((BORDER, BORDER, image.width - BORDER, image.height - BORDER))
    for picture, turned in ((image, False), (inside, False), (inside, True)):
        lines = tray._ocr(ctx, tray._dark_on_light(picture, turned), 6)
        yield sum(line['sure'] for line in lines), [line['text'].strip() for line in lines]


def _lines(ctx, image):
    """The lines of words in a tooltip, from the top. Cinnamon's dark border around white words on a middling blue left nothing to read (Mint,
    2026-12-24), so it is read as it is, without the border, and then the other way round. The reading that tesseract is surest of counts,
    whatever it says; the first of them if two are the same. Nothing if every reading is more doubtful than not."""
    sure, lines = max(_readings(ctx, image), key=lambda reading: reading[0])
    return lines if sure > 0 else []


def _titled(lines, title):
    """TITLE is a line of its own. A picture beside the words can be read as a letter or two before it, a small letter as its capital, and
    the round ends of the tooltip as a letter on each side: "Last action Failed" (Mint), "v Uploading N" (Fedora, both 2026-12-24)."""
    return any(re.fullmatch(r'(?:\S{1,2} )?' + re.escape(title) + r'(?: \S)?', line, re.I) for line in lines)


def _named(lines):
    """The tooltip has put.gd's name, perhaps with the season's greeting, and nothing under that. The picture beside it can be read as a
    letter or two before it, an exclamation mark as a letter, and the tooltip's round end as one more."""
    return bool(re.fullmatch('[a-z0-9]{0,2}putgd(happyholidays[li1]?)?[a-z0-9]?', re.sub('[^a-z0-9]', '', ' '.join(lines).lower())))


def _progress(lines):
    """The progress in "Uploading: 18 MB of 60 MB (30%)" as a share, or None if a part is missing, the file isn't that large or they don't agree.

    The reading sometimes takes the bracket for a 1 or another upright stroke: "169%)" for "(69%)" (Fedora, 2026-12-24).
    Then the number stands right behind it, the closing bracket is there too, and the share still has to agree with the two sizes."""
    found = re.search(r'Uploading ?: ?([\d.]+) ?MB of ([\d.]+) ?MB ?(?:\( ?(100|[1-9]?\d) ?%|[1lI|\[](100|[1-9]?\d) ?% ?\))', ' '.join(lines))
    if not found:
        return None
    try:
        sent, total, percent = (float(part) for part in found.groups() if part is not None)
    except ValueError:
        return None
    return percent / 100 if total == tray.BIG / 1024 ** 2 and abs(sent / total - percent / 100) <= .03 else None


def _stages(ctx):
    """What put.gd itself has shown on its icon lately, and when."""
    return [(stage['activity'], stage['at']) for stage in ctx.call('ui.snapshot')['diagnostics']['trayIcon'].get('history', [])]


def _complete_for(stages):
    """For how many seconds put.gd was at "complete", by its own record STAGES. 0 if it never was, or if it still is."""
    when = lambda at: datetime.fromisoformat(at.replace('Z', '+00:00'))
    return max(((when(after[1]) - when(stage[1])).total_seconds() for stage, after in zip(stages, stages[1:]) if stage[0] == 'complete'), default=0)


class _Tooltip:
    """What the desktop draws beside put.gd's icon while the pointer rests on it.

    Another program's tooltip is nobody's business here. So the icon is looked for each time before the pointer goes there, in every picture,
    and once more before a picture is kept or read. If anything else stood under the pointer, the check stops and the pictures are gone."""

    def __init__(self, ctx):
        self.ctx, self.resting, self.point, self.strange, self.box = ctx, False, None, 0, None
        self.withheld = getattr(ctx, '_frames_withheld', None)
        ctx._tray_tip = self        # for _pointer_away
        tray._by_pixels(ctx)        # takes five seconds where no accessibility tree has the icon; the answer is kept
        if any(screen.get('scale', 1) != 1 for screen in ctx.profile.get('screens', ())):
            ctx.blocked('where the tooltip is drawn is known only for a screen at 100 %')
        self.away()

    def away(self):
        width, height = seen.screen(self.ctx).size
        self.ctx.click_drawn(width // 2, height // 2, 0, lambda image: True, button=None)
        time.sleep(1)
        self.resting, self.ctx._frames_withheld = False, self.withheld

    def node(self):
        """The icon in the accessibility tree under the title of put.gd's tooltip, which Plasma gives it as its name; or None.

        A notification can have the same words as its heading or its sender. Those are labels, so the icon is never looked for as one here.
        The profile's selector, which all checks of the tray share, stays as it is."""
        ctx, selector, found = self.ctx, tray._profile(self.ctx).get('icon'), []
        if not selector or tray._by_pixels(ctx):
            return None
        role = selector.get('role') or 'label'
        named = {**selector, **({'role': 'button', 'objectName': ''} if role in ('label', 'button') else {})}

        def drawn():
            titles = [(item.get('tooltip') or {}).get('title') for item in ctx.tray()]
            if len(titles) != 1 or not titles[0]:
                return None
            try:
                found[:] = tray._drawn_nodes(ctx.accessible({**named, 'name': titles[0]}))
            except RecipeBlocked:
                return None     # no accessibility tree here
            if len(found) > 1:
                ctx.blocked("more than one thing on the bar has the title of put.gd's tooltip as its name")
            return found
        # The desktop follows a moment after put.gd. A failure is shown for eight seconds, so this can't take long.
        return found[0] if tray._said(lambda: ctx.wait(drawn, "the icon has the title of put.gd's tooltip", timeout=3)) else None

    def find(self):
        """The place [x, y, w, h] of put.gd's icon as it is published and drawn at this moment, its box, and the picture of the screen."""
        ctx, rows = self.ctx, self.ctx.tray(pixels=True)
        if len(rows) != 1 or not rows[0].get('icon_pixmaps'):
            ctx.blocked('put.gd publishes no single icon to look for')
        glyphs = tray._glyphs_of(ctx, rows[0])
        if self.box and not tray._by_pixels(ctx):
            # Where it stood last. To ask Plasma's accessibility tree again takes longer than put.gd shows a failure (Kubuntu, 2026-12-24).
            image = seen.screen(ctx)
            try:
                return tray_pixels.locate(image, self.box, glyphs)['rect'], self.box, image
            except tray_pixels.NoMatch:
                pass        # the bar draws it late, or it has moved: looked for as at first
        try:
            box, panel, image = tray._on_bar(ctx, glyphs, rows[0], self.node())
            # The same look at the same picture again: the box has room for a badge around the icon, and a neighbour can stand in that.
            return tray_pixels.locate(image, panel if tray._by_pixels(ctx) else box, glyphs)['rect'], box, image
        except (DriverFailed, RecipeBlocked):
            raise
        except (RecipeFailed, tray_pixels.NoMatch) as error:
            raise RecipeBlocked("put.gd's icon was not found on the bar, so the pointer has no place to rest: " + str(error)) from error

    def rest(self):
        """The pointer comes from elsewhere and stays on put.gd's icon."""
        if self.resting:
            self.away()
        self.place, box, self.before = self.find()
        x, y, w, h = self.place
        self.box, self.panel, self.point, self.strange = box, _whole_bar(self.ctx, self.before, box), (x + w // 2, y + h // 2), 0
        same = lambda image: seen.alike(image.convert('RGB').crop(box), self.before.crop(box)) >= .98
        # Until it is known that the pointer has left, the driver takes no picture of the whole screen either.
        self.resting, self.ctx._frames_withheld = True, "the pointer may still rest on the bar, and another program's tooltip may be drawn there"
        self.ctx.click_drawn(*self.point, 0, same, button=None)

    def leave(self):
        """The pointer goes, and it was on put.gd's icon until then."""
        self.away()
        (x, y, w, h), at = self.find()[0], self.point
        if self.strange and x <= at[0] < x + w and y <= at[1] < y + h:
            self.ctx.blocked("the icon under the pointer had another shape for a while: put.gd's own lost the badge of its failure, or another program's "
                             "stood there, so the tooltip can be another program's; it was not read or kept")
        if not (x <= at[0] < x + w and y <= at[1] < y + h):
            self.ctx.blocked("put.gd's icon moved along the bar under the pointer, so the tooltip can be another program's; it was not read or kept")

    def _shape(self, image):
        """How far each pixel of the icon's upper half stands out in IMAGE. The arrow or hand of the pointer lies over the lower half."""
        x, y, w, _ = self.place
        colour = tray_pixels.background(image.crop((max(0, x - 6), y, min(image.width, x + w + 6), self.point[1] - 2)))
        return tray_pixels.contrast(image.crop((x, y, x + w, self.point[1] - 2)), colour).tobytes()

    def ours(self, image):
        """Whether put.gd's icon stands under the pointer in IMAGE. Its colours change with what put.gd does, its shape doesn't."""
        # Counting drawn pixels took the icon for another one as it went from blue to all green at 100 %: its soft edges stand out more then.
        # Aurora, 2026-12-24, 180 pictures: put.gd's icon is alike by .96 or more in all its colours, the other icons there by .64 at most.
        new = self._shape(image)
        if tray_pixels.correlation(self._shape(self.before), new) >= SAME_SHAPE:
            return True
        self.strange += max(new) >= tray_pixels.CONTRAST        # nothing at all is a bar that is about to draw the icon again
        return False

    def now(self):
        """The tooltip as it is drawn now, or None."""
        image = seen.screen(self.ctx)
        if not self.ours(image):
            return None
        box = _tooltip_box(self.before, image, self.panel, self.box)
        return image.crop(box) if box else None

    def comes(self):
        """The tooltip once it has stopped growing and fading in, or None."""
        shown = []

        def drawn():
            one = self.now()
            time.sleep(.3)
            two = self.now()
            shown[:] = [two] if one and two and one.size == two.size and seen.alike(one, two) >= .98 else []
            return shown
        return shown[0] if tray._said(lambda: self.ctx.wait(drawn, 'something is drawn beside the icon', timeout=5)) else None

    def read(self, label):
        """The lines that come up under a pointer that rests on the icon."""
        self.rest()
        shown = self.comes()
        self.leave()
        if shown is None:
            self.nothing()
        in_turn.picture(self.ctx, label, shown)
        lines = _lines(self.ctx, shown)
        in_turn.found(self.ctx, **{label.replace('-', '_'): lines})
        if not lines:
            self.ctx.blocked('the words in the tooltip could not be read for certain; its picture is kept')
        return lines

    def hold(self):
        """The pointer rests on the icon and the tooltip is there, however long that takes."""
        if self.resting and self.now():
            return
        self.rest()
        if self.comes() is None:
            self.leave()
            self.nothing()

    def nothing(self):
        ctx = self.ctx
        tray._frame(ctx, 'no-tooltip')
        if not ctx.desktop.startswith(DRAWS_TOOLTIPS):
            ctx.blocked('nothing is drawn beside the icon under a resting pointer, and it is not known whether this desktop shows tooltips there')
        ctx.expect(False, 'a tooltip is drawn beside the icon while the pointer rests on it')

    def watch(self, label, title, seconds=15):
        """Whether a tooltip with TITLE was drawn within SECONDS. It may stand for a moment only: pictures first, reading later."""
        ctx, pictures, times, end = self.ctx, [], [], time.monotonic() + seconds
        while time.monotonic() < end:
            times.append(time.monotonic())
            shown = self.now()
            if shown and not (pictures and pictures[-1].size == shown.size and pictures[-1].tobytes() == shown.tobytes()):
                pictures.append(shown)
        over = ctx.broken or tray._activity(ctx) == 'idle'       # all that put.gd shows about the upload has been there
        self.leave()
        if not pictures:
            ctx.blocked('the tooltip was there and went away before it could be read again')
        others = []
        for shown in reversed(pictures[-25:]):
            lines = _lines(ctx, shown)
            if right := _titled(lines, title):
                break
            others.append((shown, lines))
        slowest = max((b - a for a, b in zip(times, times[1:])), default=seconds)
        in_turn.picture(ctx, label, shown)
        in_turn.found(ctx, **{label.replace('-', '_'): lines, 'different_pictures': len(pictures), 'seconds_between_two_looks': round(slowest, 2)})
        if not right and not ctx.broken:        # was it put.gd, the desktop, or the reading?
            for number, (other, words) in enumerate(others[:-1][:5], 1):
                in_turn.picture(ctx, '%s-instead-%d' % (label, number), other)
                in_turn.found(ctx, **{'instead_%d' % number: words})
            in_turn.found(ctx, putgd_showed=['%s at %s' % stage for stage in _stages(ctx)[-6:]])
        if not right and not lines:
            ctx.blocked('the words in the tooltip could not be read for certain; its picture is kept')
        if not right and not over:
            ctx.blocked('the upload was not over %d seconds after the server let it go on' % seconds)
        if not right and not ctx.broken:
            if slowest > COMPLETE_SECONDS / 2:
                ctx.blocked('the screen could not be looked at often enough to see words that stand for %s seconds' % COMPLETE_SECONDS)
            if len(pictures) == 1:
                ctx.blocked('the tooltip stayed as it was for %d seconds, so this desktop may not change one that is already open' % seconds)
        return right


class _TitleTooltip(_Tooltip):
    """On Omarchy. Its bar takes the words when the pointer comes to the icon, so each look needs a pointer that comes anew. "Upload complete"
    stands for 1.5 seconds: the icon is looked for before that, and what put.gd shows is asked once the bar had a moment to see the pointer."""
    ready, does = None, None

    def prepare(self):
        self.away()
        self.ready = self.find()[:2]

    def find(self):
        ready, self.ready = self.ready, None
        return (*ready, seen.screen(self.ctx)) if ready else super().find()

    def rest(self):
        super().rest()
        time.sleep(.2)
        self.does = tray._activity(self.ctx)


def _has_title(lines, title):
    """LINES are put.gd's name with all of the TITLE that put.gd gives its tooltip, such as the season's greeting: the name of the icon alone,
    which a bar can draw in place of a title, is not enough."""
    letters = lambda text: re.sub('[^a-z0-9]', '', text.lower())
    return _named(lines) and letters(title) in letters(' '.join(lines))


@recipe('tray.tooltip', desktop_drawn=True, timeout=900, red=in_turn.red)
@in_turn.check
def tooltip(ctx):
    """The pointer rests on the icon. The words that the desktop draws beside it say what put.gd does: its name while it is idle, an upload with
    how far it has got, a failure with what to do about it, and an upload that is complete.
    Omarchy's bar shows only a tooltip's title, for every program, so the words of the text are not judged there."""
    only_title = ctx.desktop.startswith('omarchy')      # seen with put.gd's icon and another one, 2026-12-24
    if only_title:
        ctx.note("Omarchy's bar shows only a tooltip's title, for every program, so the words of the text are not judged here")
    big = tray.BIG
    tray._begin(ctx, show_ui=False)
    server = ctx.fixture('loopback-s3')
    tray._patch(ctx, {'limits': {'maxFileBytes': 2 * big, 'maxBatchBytes': 2 * big}, 'preferences': {'notifications': False}})
    tray._earlier_banners_away(ctx)
    # An upload is held here for longer than the 25 and 30 seconds after which this profile gives up.
    patient = {**server.profile['settings'], 'requestTimeoutMs': HELD_SECONDS * 1000, 'lowSpeedTimeSeconds': HELD_SECONDS}
    tray._patch(ctx, {'profiles': [{**server.profile, 'settings': patient}]})
    path = ctx.target.root + '/files/big.bin'
    ctx._tray_uploads, before, earlier = [], [0], [()]

    def server_has(share):
        """This upload stands still once the server has SHARE of it. The server counts over all uploads."""
        wanted = before[0] + int(share * big)
        server.control(holdBytes=wanted)
        try:
            ctx.wait(lambda: tray._received(ctx, server) >= wanted, 'the server has %d%% of the file' % (share * 100), timeout=30)
        except RecipeFailed as error:
            if not getattr(error, 'expected', False):
                raise
            ctx.blocked('the upload did not get as far as the check needs it: ' + str(error))
        time.sleep(1.5)

    def upload():
        """A new upload stands still once the server has 30 % of it."""
        tray._shell(ctx, 'mkdir -p -m 700 -- %s && head -c %d /dev/urandom > %s' % (shlex.quote(ctx.target.root + '/files'), big, shlex.quote(path)))
        before[0] = tray._received(ctx, server)
        server.control(holdBytes=before[0] + int(.3 * big))
        sent = ctx.call('upload.files', {'paths': [path], 'profileId': server.profile_id})
        ctx._tray_uploads = [sent.get('operationId') or sent['id']]
        ctx.wait(lambda: tray._activity(ctx) == 'uploading', 'put.gd uploads', timeout=20)
        server_has(.3)

    def cancelled():
        tray._uploads_over(ctx)
        ctx.wait(lambda: tray._activity(ctx) == 'idle', 'put.gd is idle again', timeout=15)

    # The link of the last upload is copied. Plasma's own icon for the clipboard is there before that then, and moves nothing.
    tray._clipboard(ctx)
    tip = (_TitleTooltip if only_title else _Tooltip)(ctx)

    def refused():
        tray._sent(ctx, server, 'refused.txt', refused=True)
        # The operation ends a moment before the tray shows it, and the icon has to be the one of the failure when it is looked for.
        if not tray._said(lambda: ctx.wait(lambda: tray._activity(ctx) == 'failed', 'put.gd shows the failure', timeout=5, interval=.1)):
            ctx.blocked('put.gd did not show the failure of the upload')
        time.sleep(.5)

    def idle():
        ctx.expect(_named(tip.read('idle')), says_idle)

    def uploading():
        ctx.expect(_titled(tip.read('uploading'), 'Uploading'), says_uploading)

    def progress():
        share = _progress(tip.read('progress'))
        ctx.expect(share is not None and abs(share - .7) <= .1, says_progress)

    def failed():
        lines = tip.read('failed')
        right = _titled(lines, 'Last action failed') and re.search(r'Failed uploads\W+Open the tray menu to review', ' '.join(lines))
        if not right and not ctx.broken and tray._activity(ctx) != 'failed':
            ctx.blocked('put.gd shows a failure for eight seconds, and they were over before the tooltip was read')
        ctx.expect(right, says_failed)

    def complete():
        if ctx.broken:
            tip.hold()      # as release() does it
        for number in (1, 2, 3):
            right = tip.watch('complete', 'Upload complete')
            if ctx.broken or right and number == 1:
                break
            # On Mint "Finalizing" once stood there for all of the 1.5 seconds, in one of 12 uploads, while put.gd's own record said "complete"
            # (2026-12-24). So there is another upload, at most three in all, but only if put.gd was at "complete" long enough to be seen.
            stood = _complete_for([stage for stage in _stages(ctx) if stage not in earlier[0]])
            ctx.note('upload %d: put.gd was at complete for %.2f seconds, and the bar %s it' % (number, stood, 'drew' if right else 'did not draw'))
            if right or number == 3 or stood < SEEN_SECONDS:
                break
            upload()
            release()
        ctx.expect(right, says_complete)

    def release():
        tip.hold()      # first, while the upload waits: these words don't stand long enough for a pointer to come
        earlier[0] = _stages(ctx)
        server.control()

    def title_only(label, right):
        """The bar shows a title for which RIGHT is true, and nothing with it."""
        lines = tip.read(label)
        good = right(lines)
        if good and not ctx.broken and len([line for line in lines if re.search(r'\w', line)]) > 1:
            ctx.blocked("Omarchy's bar shows more than the title now, so this check has to judge the text too")
        return good

    def idle_title():
        titles = [(item.get('tooltip') or {}).get('title') for item in ctx.tray()]
        if len(titles) != 1:
            ctx.blocked('put.gd publishes no single icon to look for')
        # Where the title is missing, the bar draws the name of the icon.
        ctx.expect(title_only('idle', lambda lines: bool(titles[0]) and _has_title(lines, titles[0])), says_idle)

    def failed_title():
        right = title_only('failed', lambda lines: _titled(lines, 'Last action failed'))
        if not right and not ctx.broken and tip.does != 'failed':
            ctx.blocked('put.gd shows a failure for eight seconds, and they were over before the pointer came')
        ctx.expect(right, says_failed)

    def complete_title():
        in_time = 0
        for number in (1, 2, 3):
            right = title_only('complete', lambda lines: _titled(lines, 'Upload complete'))
            if ctx.broken or right:
                break
            # The pointer came too late, or the bar had not read the new title yet. A title that is wrong is wrong three times.
            in_time += tip.does == 'complete'
            tray._said(lambda: ctx.wait(lambda: tray._activity(ctx) != 'complete', 'put.gd has shown it long enough', timeout=5))
            stood = _complete_for([stage for stage in _stages(ctx) if stage not in earlier[0]])
            ctx.note('upload %d: put.gd was at complete for %.2f seconds, and the pointer came %s' % (
                number, stood, 'in that time' if tip.does == 'complete' else 'after that'))
            if stood < SEEN_SECONDS:        # too short for anyone, and that is put.gd's fault
                break
            if number == 3 and not in_time:
                ctx.blocked('the pointer never came to the icon while put.gd showed that the upload was complete')
            if number < 3:
                upload()
                let_go()
        ctx.expect(right, says_complete)

    def let_go():
        tip.prepare()       # while the upload waits
        earlier[0] = _stages(ctx)
        server.control()
        # If put.gd never says it, the look at the bar does.
        tray._said(lambda: ctx.wait(lambda: tray._activity(ctx) in ('complete', 'idle'), 'the upload is over', timeout=30, interval=.05))
        time.sleep(.2)      # the bar reads the new title and draws the icon in its new colours
    says_idle, says_uploading = "the tooltip has put.gd's name while it is idle", 'the title of the tooltip is Uploading'
    says_progress = 'the tooltip has the size of the upload and the 70 % that the server has of it'
    says_failed, says_complete = 'the tooltip says that the last action failed and what to do', 'the tooltip says Upload complete'
    if only_title:
        says_idle, says_failed = "the title of the tooltip is put.gd's own while it is idle", 'the title of the tooltip is Last action failed'
        says_complete = 'the title of the tooltip is Upload complete'
        in_turn.look(ctx, upload, idle_title, cancelled, shows=says_idle, kept='idle')
        in_turn.act(ctx, upload, lambda: ctx.expect(title_only('uploading', lambda lines: _titled(lines, 'Uploading')), says_uploading),
                    shows=says_uploading, kept='uploading')
        cancelled()
        in_turn.act(ctx, refused, failed_title, shows=says_failed, kept='failed')
        upload()
        in_turn.act(ctx, let_go, complete_title, shows=says_complete, kept='complete')
        in_turn.end(ctx)
        return
    in_turn.look(ctx, upload, idle, cancelled, shows=says_idle, kept='idle')
    in_turn.act(ctx, upload, uploading, shows=says_uploading, kept='uploading')
    in_turn.act(ctx, lambda: server_has(.7), progress, shows=says_progress, kept='progress')
    cancelled()
    in_turn.act(ctx, refused, failed, shows=says_failed, kept='failed')
    upload()
    in_turn.act(ctx, release, complete, shows=says_complete, kept='complete')
    in_turn.end(ctx)


def _pointer_away(ctx):
    """Whatever ended the check, also its time: the driver gives this some of its own, before it takes its last picture."""
    tip = getattr(ctx, '_tray_tip', None)
    if tip and tip.resting:
        tip.away()


tooltip.cleanup = _pointer_away
