"""What put.gd tells a person beside its own windows, and three things only a person starts: an upload typed in a shell,
the maximum height of a scrolling capture typed in Settings, and Show on the notification about private text."""
from __future__ import annotations

import base64
from hashlib import sha256
import json
import re
import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, recipe
from tools.lab.surface_driver.fixtures import album_truth
from tools.lab.surface_driver.fixtures.geometry import framebuffer
from . import albums, history, in_turn, settings, shell_menus, text, tray
from .history import _open, _wait_window, _window_buttons_ready
from .settings_effects import _files, _script
from .shell_menus import OFFERED, PICTURE

COPIED = 'Copy image'
# Without "px": where it stands on a line of its own, the icon beside the text is read as letters in between (Debian, 2026-12-24).
SIZE = re.compile(r'clipboard\s*\(?\s*(\d{2,5})\s*[^\d\s]{1,2}\s*(\d{2,5})\b')
# Two areas of the first screen, as shares of its width and height. Neither has a side in common with the other.
AREAS = ((.25, .3, .75, .8), (.3, .35, .62, .67))


def _banner_places(ctx, image):
    """The parts of the screen where this desktop puts its banners."""
    width, height = image.size
    side = min(520, width)
    if tray._gnome_shell(ctx):
        return ((width // 4, 0, width - width // 4, min(200, height)),)
    if tray._plasma(ctx):
        return ((width - 420, height - 340, width, height - 40),)
    top, bottom = (width - side, 0, width, min(300, height)), (width - side, height // 2, width, height)
    return (top, bottom) if ctx.profile.get('notification_server') == 'cinnamon' else (top,)


def _size_drawn(ctx):
    """The size in the banner about the copied picture, as it stood on the screen within seven seconds, or None. All pictures are taken
    first: Plasma shows the banner for some seconds only, and reading one can take as long (Debian, 2026-12-24)."""
    parts, until = [], time.monotonic() + 7
    while time.monotonic() < until:
        screen = seen.screen(ctx)
        for place in _banner_places(ctx, screen):
            part = screen.crop(place)
            if all(part.size != other.size or part.tobytes() != other.tobytes() for other in parts):
                parts.append(part)
        time.sleep(.5)
    ctx.note('%d different pictures of the place of the banners' % len(parts))
    # The last ones first would be those from after the banner; in the middle it is drawn in full.
    for part in sorted(parts[:14], key=lambda part: abs(parts.index(part) - len(parts) // 2)):
        for layout, uneven in ((6, False), (11, True)):
            words = ' '.join(line['text'] for line in tray._ocr(ctx, part, layout=layout, uneven=uneven))
            if size := SIZE.search(words):
                in_turn.picture(ctx, 'the-banner', part)
                return [int(size[1]), int(size[2])]
    for part in parts[:3]:
        in_turn.picture(ctx, 'no-banner-read', part)
    return None


@recipe('notification.image-copied', needs=('app-profile',), desktop_drawn=True, timeout=600, red=in_turn.red)
@in_turn.check
def image_copied(ctx):
    """After Copy image from region the desktop shows a notification with the size of the picture that other programs now get.
    Twice, with two areas of different sizes, so that the words are those of this copy. Red: no banner, and another picture."""
    tray._banners_on(ctx)
    _open(ctx)
    _window_buttons_ready(ctx)
    session, folder = ctx.profile['session'], ctx.fixture('app-profile').output_dir
    copy, other = folder + '/from-the-clipboard.png', folder + '/another.png'
    told = 'the desktop shows the notification that the picture was copied'
    right = 'the size in the notification is that of the picture on the clipboard'
    now = {}

    def copies():
        tray._earlier_banners_away(ctx)
        known = [n['id'] for n in ctx.notifications() if isinstance(n.get('id'), int)]
        ctx.view('ui.show', {'view': 'history'})
        shell_menus._pick(ctx, shell_menus.COPY, 'Copy image from region')
        _wait_window(ctx, 'region')
        width, height = ctx._dimensions(0)
        left, top, end, bottom = now['area']
        ctx.focus('region', raise_window=False)
        ctx.drag((round(width * left), round(height * top)), (round(width * end), round(height * bottom)))
        now.update(notice=tray._notice(ctx, COPIED, exclude=known, timeout=20), size=None)

    def on_the_screen():
        now['size'] = _size_drawn(ctx)
        in_turn.found(ctx, size_read_in_the_notification=now['size'], words_sent_to_the_desktop=now['notice'].get('body'))
        ctx.expect(now['size'] is not None, told)

    def same_size():
        ctx.wait(lambda: 'image/png' in ctx.shell(OFFERED[session])['stdout'], 'the clipboard holds a picture')
        ctx.expect(ctx.shell(PICTURE[session] + ' > ' + shlex.quote(copy))['returncode'] == 0, 'another program gets the picture')
        size = list(seen.picture(ctx, copy).size)
        in_turn.found(ctx, size_read_in_the_notification=now['size'], size_of_the_picture_on_the_clipboard=size)
        ctx.expect(now['size'] == size, right)
        return size

    sizes = []
    for area in AREAS:
        now['area'] = area
        copies()
        in_turn.look(ctx, lambda: tray._banners_gone(ctx), on_the_screen, copies, shows=told)
        ctx.frame('copied')
        if ctx.red:
            _small_picture(ctx, other)
        sizes.append(now['size'])
        in_turn.look(ctx, lambda: shell_menus._copied(ctx, other), same_size, shows=right)
        tray._next_banner_can_come(ctx, now['notice'])
    ctx.expect(sizes[0] != sizes[1], 'the two copies have different sizes')
    in_turn.end(ctx)


def _small_picture(ctx, path):
    """A picture of 33 × 21 pixels in the file PATH, for another program to copy."""
    from .breaks import python
    ctx.expect(python(ctx, """import struct, zlib
part = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
open(sys.argv[1], 'wb').write(b'\\x89PNG\\r\\n\\x1a\\n' + part(b'IHDR', struct.pack('>2I5B', 33, 21, 8, 2, 0, 0, 0))
                             + part(b'IDAT', zlib.compress((b'\\0' + b'\\x30\\x60\\x90' * 33) * 21)) + part(b'IEND', b''))""", path)['returncode'] == 0,
               'another picture is made')


# --- putgd-cli upload

# Another file in the place of one on the test server, as if put.gd had sent something else.
INSTEAD = """import re, sys, urllib.request
link, how = sys.argv[1:]
data = b'something else'
if how == 'one byte':
    page = urllib.request.urlopen(link, timeout=10).read()
    at = re.search(rb'data-form="inline">([A-Za-z0-9+/=\\s]*)</script>', page)
    middle = (at.start(1) + at.end(1)) // 2
    data = page[:middle] + (b'B' if page[middle:middle + 1] == b'A' else b'A') + page[middle + 1:]
urllib.request.urlopen(urllib.request.Request(link, data=data, method='PUT'), timeout=10)
"""


def _typed(ctx, folder, *words):
    """putgd-cli upload as typed in a shell that stands in FOLDER: how it ended, and the answer it printed."""
    ran = ctx.shell('cd ' + shlex.quote(folder) + ' && putgd-cli upload ' + shlex.join(words), timeout=60)
    try:
        return ran['returncode'], json.loads(ran['stdout'] or ran['stderr'])
    except ValueError:
        ctx.expect(False, 'the command prints an answer in JSON')


def _holds(served, data):
    """The bytes the server gives out have DATA in them, as they are or in the text form that a page carries."""
    pages = [base64.b64decode(found[1]) for found in album_truth.ELEMENT.findall(served)]
    return any(data in part for part in (served, *pages))


@recipe('cli.upload', timeout=600, red=in_turn.red)
@in_turn.check
def cli_upload(ctx):
    """putgd-cli upload with two files, then with --encrypt, then with a file that isn't there. The server is asked what it has.
    Red: other bytes on the server, the answer of another upload, no --encrypt, one byte of a page changed, and the missing file is there."""
    with text.lane(ctx) as scope:
        service = albums.server(ctx, scope)
        scope.patch({'captureDefaults': {'destination': 'upload', 'profileId': service.profile_id, 'publicationMode': 'default'}})
        albums.tested(ctx, service)
        # Short names: they end up in the links.
        paths = _files(ctx, 'typed', p__png=3, w__txt=4)
        folder, names = paths[0].rpartition('/')[0], [path.rpartition('/')[2] for path in paths]
        wanted = {name: text.read_file(ctx, path) for name, path in zip(names, paths)}
        digests = sorted(sha256(data).hexdigest() for data in wanted.values())
        now = {}

        def uploads(*words):
            until = time.monotonic() + 30
            while True:
                code, answer = _typed(ctx, folder, *words)
                error = (answer.get('error') or {}).get('code')
                # The check has just started put.gd. While that still reads its saved credentials it sends nothing and says so.
                if error != 'initializing' or time.monotonic() > until:
                    break
                ctx.note('put.gd is still starting; the command is typed again')
                time.sleep(1)
            ctx.expect(code == 0 and answer.get('ok') is True, 'the command says that the upload has begun, and ends without an error' + (error and '; it says ' + error or ''))
            identity = answer['result']['operationId']
            ctx.expect(history._settle(ctx, identity)['state'] == 'completed', 'the upload that the command names is completed')
            now.update(upload=identity)

        def rows():
            return [row for row in ctx.call('history.list', {'limit': 50})['records'] if row.get('operationId') == now['upload']]

        same = 'the server has the two files of the upload that the command printed, byte for byte'

        def on_the_server():
            """What each file's link gives. A file that put.gd finished without a link gives nothing, so the numbers don't fit."""
            return [albums.download(ctx, scope, link) for row in rows() if (link := albums.link_of(row))]

        def as_they_are():
            served = on_the_server()
            in_turn.found(ctx, files_named_in_the_command=len(names), files_of_the_printed_upload=len(served),
                          the_same_byte_for_byte=sum(data in wanted.values() for data in served))
            ctx.expect(sorted(sha256(data).hexdigest() for data in served) == digests, same)

        uploads(names[1])
        one = now['upload']
        uploads(*names)
        both = now['upload']
        in_turn.look(ctx, lambda: now.update(upload=one), as_they_are, lambda: now.update(upload=both), shows=same)
        in_turn.look(ctx, lambda: _script(ctx, INSTEAD, albums.link_of(rows()[0]), 'other'), as_they_are, lambda: uploads(*names), shows=same)

        secret = 'nobody can read the two encrypted files on the server'

        def sealed():
            served = on_the_server()
            readable = sum(_holds(page, data) for page in served for data in wanted.values())
            in_turn.found(ctx, encrypted_files_on_the_server=len(served), of_them_readable_there=readable)
            ctx.expect(len(served) == len(names) and not readable and all(album_truth.ELEMENT.search(page) for page in served), secret)

        opens = 'the link of each encrypted file opens it, byte for byte'

        def opened():
            got = []
            for row in rows():
                link = albums.copied_link(ctx, scope, row)
                try:
                    form, sent = album_truth.ELEMENT.findall(albums.download(ctx, scope, link))[0]
                    got.append(album_truth._counted(album_truth._stream(form.decode(), base64.b64decode(sent), album_truth.key_of(link)), 'file')[1])
                except (album_truth.NotAnAlbum, IndexError) as error:
                    ctx.note('an encrypted file does not open: ' + str(error))
            in_turn.found(ctx, encrypted_files=len(rows()), opened_with_their_links=len(got), the_same_byte_for_byte=sum(data in wanted.values() for data in got))
            ctx.expect(sorted(sha256(data).hexdigest() for data in got) == digests, opens)

        if not ctx.red:
            uploads('--encrypt', *names)
        in_turn.look(ctx, lambda: uploads(*names), sealed, lambda: uploads('--encrypt', *names), shows=secret)
        in_turn.look(ctx, lambda: _script(ctx, INSTEAD, albums.link_of(rows()[0]), 'one byte'), opened, shows=opens)

        refused = 'the command ends with an error for a file that is not there'

        def not_there():
            before = albums.writes(ctx, scope, service)
            code, answer = _typed(ctx, folder, 'n.txt')
            now.update(begun=(answer.get('result') or {}).get('operationId'))
            in_turn.found(ctx, the_command_ended_with=code, it_printed_ok=answer.get('ok'), error=(answer.get('error') or {}).get('code'),
                          message=str((answer.get('error') or {}).get('message')).replace(folder, 'THE FOLDER'))
            ctx.expect(code != 0 and answer.get('ok') is False and bool((answer.get('error') or {}).get('message')), refused)
            ctx.expect(albums.writes(ctx, scope, service) == before, 'nothing is sent for a file that is not there')

        def away_again():
            if now.get('begun'):        # the upload of the red run: what it still sends would count against the next look
                history._settle(ctx, now['begun'])
            _script(ctx, 'import os; os.unlink(sys.argv[1])', folder + '/n.txt')
        in_turn.look(ctx, lambda: _files(ctx, 'typed', n__txt=5), not_there, away_again, shows=refused)
    in_turn.end(ctx)


# --- Settings, Capture, Scrolling capture: Maximum height

TYPED = 2340        # no height that put.gd or another check uses


@recipe('capture.scroll-height', needs=('scroll',), timeout=600, red=in_turn.red)
@in_turn.check
def scroll_height(ctx):
    """A maximum height typed in Settings is where the next scrolling capture ends. Red: put.gd goes on with the height it had."""
    known = ctx.profile.get('settings', {}).get('live_controls')
    if known is not None:       # the field's own name doesn't reach accessibility there
        known['scrollCaptureMaxHeight'] = {'name': 'Maximum height (px)', 'role': 'spin button'}
    settings.opened(ctx, 1)
    ctx.expect(settings.get(ctx)['document']['preferences'].get('scrollCaptureMaxHeight') != TYPED, 'another maximum height is set before')
    settings.replace(ctx, 'scrollCaptureMaxHeight', str(TYPED))
    settings.saved(ctx, 'preferences.scrollCaptureMaxHeight', TYPED, 1)
    settings.frame(ctx, 'typed', 1)
    s = ctx.fixture('scroll')
    s.open()
    ends = 'the saved picture is as tall as the height that was typed'

    def seen_height():
        s.again()
        s.begin('putgd')
        s.by_itself()
        picture = s.saved()
        in_turn.picture(ctx, 'the-capture', picture)
        in_turn.found(ctx, typed_in_settings=TYPED, height_of_the_saved_picture=picture.height)
        ctx.expect(picture.height == TYPED, ends)
        s.expect_rows(height=TYPED)
    in_turn.setting(ctx, {'preferences': {'scrollCaptureMaxHeight': 30000}}, seen_height, shows=ends)
    in_turn.end(ctx)


# --- Show on the notification that private text was found

FOUND_TEXT = 'Review before uploading'


@recipe('notification.show-sensitive', desktop_drawn=True, timeout=420, red=in_turn.red)
@in_turn.check
def show_sensitive(ctx):
    """The question about private text lies under another window; Show on the notification brings it to the front.
    Red: looked at before anybody clicked Show."""
    tray._banners_on(ctx)
    with text.lane(ctx, notifications=True, sensitiveTextCheck=albums.CHECK) as scope:
        service = albums.server(ctx, scope, 'region')
        text.bind(ctx, scope, 'region', text.CHORD)
        page = ctx.fixture('proof-page')
        page.up()
        rect = page.show(lines=albums.private_lines(), font='Sans 24')
        # GNOME, Plasma and mako hold a banner back, or draw the window over it, while this page has the whole screen.
        if text._hyprland(ctx):
            # A second and a half after up() the page makes itself full screen once more, if it isn't. Under one Omarchy never shows a
            # card: it closes the notification at once (Omarchy, 2026-12-24).
            time.sleep(2)
            text._leaves_full_screen(ctx, page.role)
            rect = page.now(rect)
        else:
            rect = _over_the_panel(ctx, page, page.beside_panel())
        tray._earlier_banners_away(ctx)
        known = [n['id'] for n in ctx.notifications() if isinstance(n.get('id'), int)]
        before = albums.writes(ctx, scope, service)
        text.click_page(ctx, page, rect)
        ctx.keys(text.CHORD)
        text.select(ctx, rect, page)
        notice = tray._notice(ctx, FOUND_TEXT, exclude=known, timeout=45)
        albums.appears(ctx, 'sensitive', 'the question about the private text')
        offered = notice.get('actions', [])
        ctx.expect(offered[:2] == ['show-sensitive', 'Show'], 'the notification offers Show')
        if ctx.profile.get('notification_server') == 'mako' and 'default' not in offered[::2]:
            in_turn.found(ctx, buttons_drawn_here=False, a_click_on_the_notification_does='nothing: put.gd offers no action for it')
            ctx.click('text:Cancel', window='sensitive')
            ctx.blocked('does not apply here: mako draws no buttons, and put.gd gives this notification nothing to do on a click (#3828)')

        def in_front():
            try:
                ctx.focus('sensitive', looks_only=True)
            except (DriverFailed, RecipeBlocked) as error:
                # put.gd takes the window off the screen for a moment to bring it to the front. On labwc a covered window can't be placed.
                if not (str(error).startswith("input target 'sensitive' is obscured by ") or ctx.covered(error)
                        or 'is missing or ambiguous (0 matches)' in str(error)):
                    raise
                ctx.note('not in front: ' + str(error)[:200])
                return False
            return True

        cinnamon = ctx.profile.get('notification_server') == 'cinnamon'
        # At once: a banner stays for some seconds only. GNOME, Cinnamon and Budgie keep it while the pointer rests on it (Fedora and Mint, 2026-12-24).
        omarchy = tray._cut_short(ctx)
        if omarchy:     # it keeps a card for eight seconds, and longer only while the pointer rests on it
            _cover_full_screen(ctx, page)
            scope.defer('the pointer off the notification, and the notification closed', lambda: _off_the_card(ctx), guest_only=True)
            title = _on_the_card(ctx, notice)
        else:
            _cover(ctx, page)
        if tray._gnome_shell(ctx):
            title = {**ctx.profile['notifications']['accessible'], 'name': FOUND_TEXT, 'visible': True, 'showing': True}
            drawn = ctx.wait(lambda: [n for n in ctx.accessible(title) if n.get('rect') and min(n['rect'][2:]) > 0], 'the notification is on the screen', timeout=4)
            ctx._accessible_pointer(None, None, node=drawn[0])      # with the node it leaves the banners alone, as before a click on one
        elif cinnamon:
            title = tray._click_title(ctx, FOUND_TEXT, button=None, beside=True)
            _moved_to(ctx, *title)
        elif tray._budgie(ctx):     # after six seconds it is gone, but not while the pointer rests on it
            title = tray._click_title(ctx, FOUND_TEXT, button=None, beside=True)
        ctx.wait(lambda: not in_front(), 'the other window covers the question')
        if omarchy:     # in_front() says there only which window has the keyboard
            ctx.wait(lambda: _over_the_middle(ctx, 'sensitive') not in (None, NOWHERE), 'the other window lies over the middle of the question')
        ctx.frame('covered')
        shows = 'the question about the private text is in front of the other window'

        def shown():
            ctx.wait(lambda: in_front() and not (omarchy and _over_the_middle(ctx, 'sensitive')), shows, timeout=8, known=lambda: 3822 if tray._gnome_shell(ctx) and not ctx.broken else None)
            ctx.expect(albums.writes(ctx, scope, service) == before, 'nothing has been sent meanwhile')
        in_turn.act(ctx, lambda: _show_below(ctx, notice, title) if cinnamon or omarchy or tray._budgie(ctx) else tray._action(ctx, notice, 'show-sensitive'), shown, shows=shows, kept=in_turn.SCREEN)
        ctx.click('text:Cancel', window='sensitive')
        albums.gone(ctx, 'sensitive', 'the question to close')
    in_turn.end(ctx)


def _over_the_panel(ctx, page, rect):
    """RECT where the text really is. The page takes it that the desktop's panel is at the top, and Cinnamon has it at the bottom: the
    selection lay a panel's height too low (Mint, 2026-12-24)."""
    if ctx.profile.get('notification_server') != 'cinnamon':
        return rect
    window = ctx.geometry(page.role)
    below = seen.screen(ctx).height - window['y'] - window['height']
    if not 0 <= below < 100:
        ctx.blocked('the page does not end at the panel or at the bottom of the screen')
    return [rect[0], rect[1] - below, *rect[2:]]


def _moved_to(ctx, x, y):
    """Cinnamon takes no notice of a pointer that only came in, neither to keep the banner nor for a click (Mint, 2026-12-24). A hand makes many moves."""
    for beside in 8, 4, 0:
        ctx.click_drawn(x + beside, y, 0, lambda image: True, button=None)


def _button_below(ctx, image, title):
    """The middle of Show on Cinnamon's, Budgie's or Omarchy's banner, read in the part of it below the TITLE only, or None. In the strip that
    tray._click_title reads, the white page around the dark banner cost the reader the button (Mint and Budgie, 2026-12-24)."""
    width, beside, height = (388, 12, 72) if tray._budgie(ctx) else (380, 8, 58) if tray._cut_short(ctx) else (500, 20, 82)
    left, top = image.width - width, title[1] + 4
    lines = tray._ocr(ctx, image.crop((left, top, image.width - beside, top + height)), layout=6)
    place = tray._place_of(lines, 'Show', alone=True)
    return place and (left + place[0] + place[2] // 2, top + place[1] + place[3] // 2)


def _show_below(ctx, notice, title):
    """The click on Show, and the desktop's word that it was this button of this notification."""
    place = ctx.wait(lambda: _button_below(ctx, seen.screen(ctx), title), 'the notification has the button Show on the screen', timeout=8)
    _moved_to(ctx, *place)
    time.sleep(.25)
    ctx.click_drawn(*place, 0, lambda image: tray._banner_open(ctx, notice))
    ctx.wait(lambda: any(event['action'] == 'show-sensitive' for n in ctx.notifications() if n['id'] == notice['id']
                         for event in n.get('action_events', [])), 'the desktop reports the click on Show', timeout=5)


def _card(image):
    """[x, y, width, height] of Omarchy's one card in IMAGE, or None. Over the white page it is all there is in that corner. Its title couldn't
    be read there in six seconds, with the card on the screen all the time (2026-12-24)."""
    left = image.width - 400
    dark = image.crop((left, 0, image.width, image.height // 2)).convert('L').point(lambda value: 255 * (value < 200)).getbbox()
    if not dark or not (300 < dark[2] - dark[0] < 400 and 80 < dark[3] - dark[1] < 160):
        return None     # still the desktop beside the page, or not one card
    return [left + dark[0], dark[1], dark[2] - dark[0], dark[3] - dark[1]]


def _on_the_card(ctx, notice):
    """Rest the pointer on Omarchy's card, just below its title: the place."""
    places = []

    def settled():
        tray._banner_open(ctx, notice)      # one that Omarchy closed by itself says nothing against put.gd
        places.append(_card(seen.screen(ctx)))
        return len(places) > 1 and places[-1] == places[-2] and places[-1]
    x, y, width, _ = ctx.wait(settled, 'the notification is on the screen', timeout=5)
    place = x + width // 2, y + 32
    ctx.click_drawn(*place, 0, lambda image: tray._banner_open(ctx, notice), button=None)
    return place


NOWHERE = '(it is not on the screen at all)'


def _off_the_card(ctx):
    """Omarchy keeps a card for as long as the pointer rests on it: it would lie over the next check's screen."""
    try:
        tray._pointer_away(ctx)
    finally:
        ctx.clear_screen()


def _over_the_middle(ctx, role):
    """The title of the window that Hyprland draws over the middle of ROLE's window, NOWHERE if it doesn't show that one, or None. Its layers don't count: the one for the
    notifications is as large as the screen and nearly all of it is empty. The driver's own look at a point isn't used: without a card
    it takes a window that shows nowhere for a see-through one, and one under a page in full screen would be in front."""
    box = ctx.geometry(role)
    x, y = box['x'] + box['width'] / 2, box['y'] + box['height'] / 2
    windows = [w for w in ctx._layout() if not w['layer'] and not w['minimized']]
    mine = [w for w in windows if w['id'] == str(box['window_id'])]
    if len(mine) != 1:
        return NOWHERE
    over = [w for w in windows if w['stack'] > mine[0]['stack'] and w['rect'][0] <= x < w['rect'][0] + w['rect'][2] and w['rect'][1] <= y < w['rect'][1] + w['rect'][3]]
    return max(over, key=lambda w: w['stack'])['title'] or 'a window without a title' if over else None


def _cover_full_screen(ctx, page):
    """Hyprland draws the question, a floating window, over the page beside it even while the page has the focus. Only a page in full screen
    covers it, and Omarchy leaves a card that is there already above that. The focus takes the pointer to the middle of the page."""
    window = 'window="address:%s"' % ctx.geometry(page.role)['window_id']
    for call in 'focus({%s})' % window, 'window.fullscreen({%s, action="set", mode="fullscreen"})' % window:
        reply = ctx.shell('hyprctl -i 0 dispatch ' + shlex.quote('hl.dsp.' + call))['stdout'].strip()
        if reply != 'ok':
            ctx.blocked('Hyprland did not put the page over the question: ' + reply)


def _cover(ctx, page):
    """A click on the page beside the question: the page, which is as large as the screen, comes over it."""
    box, window = ctx.geometry('sensitive'), ctx.geometry(page.role)
    left = window['x'] + 24
    if box['x'] - 12 <= left:
        ctx.blocked('the question leaves no part of the page free on its left')
    ctx.click_drawn(*framebuffer(window, (left, window['y'] + window['height'] * 2 // 3)), 0, lambda image: True)
