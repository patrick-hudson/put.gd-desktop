"""A notification with a button, once its popup is gone: a person finds it in the desktop's own list.

GNOME and Plasma keep notifications in a list, so put.gd lets the popup go there after ten seconds (NativeTray::notificationTimeoutMs).
Everywhere else it stays until it is used, and notification.resident-close checks that. This check does what the person does, with
the mouse, and judges what the screen shows: the popup, the list behind the clock or the bell, and the button in it.
"""
from __future__ import annotations

import contextlib
import shlex
import time

from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.recipes import in_turn, tray
from tools.lab.surface_driver.target import qcodes

TITLE, BUTTON, SAVED = 'Local save failed', 'Save diagnostics for this upload', 'Diagnostics saved'
REDRAWN = 'Plasma actor changed or disappeared before input'
# Dark popups on dark wallpapers are read only one way or the other (tray._click_title has the cases).
WAYS = {'layout': 11}, {'layout': 11, 'uneven': True}, {}


def _gnome(ctx):
    return ctx.profile.get('notification_server') == 'gnome-shell'


def _where(ctx, image, listed=False):
    """The part of the screen with the popups, or with the open list: at the top in the middle on GNOME, else at the bottom right."""
    width, height = image.size
    if _gnome(ctx):
        return width // 2 - 460, 32, width // 2 + 460, height * 3 // 4 if listed else 260
    return width - (560 if listed else 500), height // 4 if listed else height // 2, width, height


def _lines(ctx, image, box, swapped):
    """What tesseract makes of BOX in IMAGE, one way after the other, with places on the screen. SWAPPED: once more as dark words on a light
    ground. The light word on the blue row that Plasma marks among its hidden icons is read only like that."""
    part = image.crop(box)
    for turned in (False, True) if swapped else (False,):
        picture, margin = (tray._dark_on_light(part), 12) if turned else (part, 0)
        at = lambda rect: [rect[0] - margin + box[0], rect[1] - margin + box[1], *rect[2:]]
        for way in WAYS:
            yield [{**line, 'rect': at(line['rect']), 'words': [(word, at(rect)) for word, rect in line['words']]} for line in tray._ocr(ctx, picture, **way)]


def _read(ctx, image, words, listed=False):
    """{word: its rectangle on the screen} for each of WORDS that stands in that part of IMAGE, in a line of its own."""
    places = {}
    for lines in _lines(ctx, image, _where(ctx, image, listed), listed):
        for word in words:
            if word not in places and (place := tray._place_of(lines, word, alone=True)):
                places[word] = place
        if len(places) == len(words):
            break
    return places


def _on_screen(ctx, *words, listed=False):
    return _read(ctx, ctx.target.capture_image(0), words, listed)


def _popup(ctx):
    """Whether the popup with TITLE is on the screen, the list being closed. Plasma's own windows and GNOME's tree are asked too:
    words that can't be read are no proof that it has gone."""
    if TITLE in _on_screen(ctx, TITLE):
        return True
    if _gnome(ctx):
        return bool(ctx.accessible({'application': 'gnome-shell*', 'name': '*%s*' % TITLE, 'visible': True, 'showing': True}))
    windows = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows'] if ctx.profile.get('compositor') else []
    return any(w.get('notification') and not w.get('hidden') for w in windows)


def _send(ctx):
    """An ordinary upload that can't be saved: its folder is a file. put.gd says so in a notification with a button."""
    known, before = {n['id'] for n in ctx.notifications()}, {o['id'] for o in tray._recent(ctx)}
    ctx.call('action.invoke', {'action': 'clipboard'})
    ctx._notice = tray._notice(ctx, TITLE, exclude=known)
    ctx._failed = lambda: tray._settled(ctx, tray._new_operation(ctx, before, 'clipboard'))['id']


def _record(ctx):
    """What passed between put.gd and the desktop about this notification. It is noted, and nothing is judged by it."""
    now = next((n for n in ctx.notifications() if n['id'] == ctx._notice['id']), {})
    return {key: now.get(key) for key in ('timeout', 'actions', 'closed', 'action_events')}


def _pointer_rests(ctx):
    """In the middle of the screen, away from popup and list. It moves a little each time: GNOME lets a popup go only once somebody is there."""
    width, height = ctx.target.capture_image(0).size
    ctx._beside = 20 - getattr(ctx, '_beside', 0)
    ctx.click_drawn(width // 2 + ctx._beside, height - 200, 0, lambda image: True, button=None)


def _bell(ctx):
    """Plasma's bell in the tray. It is there while its list has something unread in it."""
    _, height = ctx.target.capture_image(0).size
    nodes = [n for n in ctx.accessible({'application': 'plasmashell*', 'name': '*otification*', 'visible': True, 'showing': True})
             if n.get('rect') and 0 < min(n['rect'][2:]) <= 80 and n['rect'][1] > height - 100]
    places = {tuple(n['rect']): n for n in nodes}
    if len(places) > 1:
        ctx.blocked('several things in the tray are called notifications: ' + str(sorted((n['name'], n['role'], n['rect']) for n in places.values())))
    return next(iter(places.values()), None)


def _click_in_tray(ctx, find):
    """A click on what FIND sees in Plasma's tray. Plasma draws its tray anew just as a popup goes, and then the driver withholds the
    click: nothing was pressed, so the thing is looked for once more, as a person would."""
    for left in (2, 1, 0):
        there = find()
        if not there:
            return False
        try:
            ctx.click_accessible({key: there[key] for key in ('application', 'name', 'role')} | {'within': there['rect']})
            return True
        except DriverFailed as error:
            if REDRAWN not in str(error) or not left:
                raise
            ctx.note('Plasma drew its tray anew before the click')
            time.sleep(1)


def _drawn_bell(ctx, image):
    """The word Notifications among the hidden icons. Their window is called Status and Notifications, so it is the lowest one that counts."""
    for lines in _lines(ctx, image, _where(ctx, image, listed=True), True):
        places = [rect for line in lines for word, rect in line['words'] if word == 'Notifications' and 'Status' not in line['text']]
        if places:
            return max(places, key=lambda rect: rect[1])


def _open_hidden_bell(ctx):
    """With nothing unread Plasma keeps the bell among the hidden icons: a person clicks the arrow in the tray, and then Notifications there.
    What is in that window tells AT-SPI nothing useful on Kubuntu 26.04, so the word is read off the screen."""
    _, height = ctx.target.capture_image(0).size
    query = {'application': 'plasmashell*', 'name': 'Show hidden icons', 'visible': True, 'showing': True}
    arrow = lambda: next((n for n in ctx.accessible(query) if n.get('rect') and 0 < min(n['rect'][2:]) <= 80 and n['rect'][1] > height - 100), None)
    try:
        _click_in_tray(ctx, lambda: ctx.wait(arrow, 'the arrow to the hidden icons is in the tray', timeout=10))
        ctx._list_open = True
        x, y, w, h = ctx.wait(lambda: _drawn_bell(ctx, ctx.target.capture_image(0)), 'the bell is among the hidden icons', timeout=10)
    except DriverFailed:
        raise
    except RecipeFailed:
        tray._frame(ctx, 'no-bell')
        ctx.blocked("the desktop's bell was found neither in its tray nor among the hidden icons")
    ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: True)
    ctx.note('nothing was unread, so the bell was among the hidden icons; it was opened from there')


def _clock(ctx, image):
    """GNOME's clock, in the middle of the bar at the top."""
    left = image.width // 2 - 150
    lines = tray._ocr(ctx, image.crop((left, 0, left + 300, 32)), layout=11)
    at = next((line['rect'] for line in lines if any(':' in word and any(c.isdigit() for c in word) for word, _ in line['words'])), None)
    return at and [at[0] + left, *at[1:]]


def _open_list(ctx):
    """A click on the clock or the bell, as a person opens the list."""
    if _gnome(ctx):
        place = ctx.wait(lambda: _clock(ctx, ctx.target.capture_image(0)), 'the clock is in the bar', timeout=10)
        ctx.click_drawn(place[0] + place[2] / 2, place[1] + place[3] / 2, 0, lambda image: bool(_clock(ctx, image)))
    else:
        if not _click_in_tray(ctx, lambda: _bell(ctx)):
            _open_hidden_bell(ctx)
    ctx._list_open = True
    time.sleep(1)
    _pointer_rests(ctx)
    tray._frame(ctx, 'list-opened')
    if _gnome(ctx) and BUTTON not in _on_screen(ctx, BUTTON, listed=True):
        _unfold(ctx)


def _unfold(ctx):
    """GNOME folds each notification of the list: its buttons come with a click on the arrow in the line above its title."""
    title = _on_screen(ctx, TITLE, listed=True).get(TITLE)
    if not title:
        return
    shell = {'application': 'gnome-shell*', 'visible': True, 'showing': True}
    nodes = [n for n in ctx.accessible({**shell, 'name': '*%s*' % TITLE}) if n.get('rect')]
    card = next((a['rect'] for n in nodes for a in reversed(n.get('ancestors', [])) if a.get('role') == 'notification' and a.get('rect')), None)
    x, y, w, h = card or (title[0] - 70, title[1] - 50, 420, 120)
    buttons = sorted((n['rect'], n.get('name')) for n in ctx.accessible({**shell, 'role': 'push button', 'within': [x, y, w, h]})
                     if n.get('rect') and 0 < min(n['rect'][2:]) and n['rect'][2] <= 60 and n['rect'][1] < title[1])
    in_turn.found(ctx, buttons_above_the_title=buttons)
    if len(buttons) < 2:        # the arrow and the x
        return
    a, b, c, d = buttons[-2][0]
    ctx.click_drawn(a + c / 2, b + d / 2, 0, lambda image: TITLE in _read(ctx, image, [TITLE], listed=True))
    ctx.note("the notification lay folded in GNOME's list; its arrow was clicked")
    time.sleep(1)
    _pointer_rests(ctx)


def _close_list(ctx):
    if getattr(ctx, '_list_open', False):
        ctx._list_open = False
        ctx.target.key(qcodes('Esc'))
        time.sleep(1)


def _taken_out(ctx):
    """Red run: somebody closed the notification before the person looks for it in the open list."""
    ctx.shell('busctl --user call org.freedesktop.Notifications /org/freedesktop/Notifications org.freedesktop.Notifications CloseNotification u %d'
              % ctx._notice['id'])
    time.sleep(1)
    if TITLE in _on_screen(ctx, TITLE, listed=True):
        ctx.blocked('this desktop lets nobody but put.gd take the notification out of its list')


def _wait(ctx, right, shows, timeout, known=None):
    """RIGHT comes true. The red run looks at something broken only for a moment, while it still is."""
    return ctx.wait(right, shows, timeout=2 if getattr(ctx, 'broken', False) else timeout, known=known)


@recipe('notification.kept-in-list', desktop_drawn=True, timeout=420, red=in_turn.red)
@in_turn.check
def kept_in_the_list(ctx):
    """The popup of a notification with a button goes by itself; the desktop's list still has it, and its button works there."""
    if not (_gnome(ctx) or tray._plasma(ctx)):
        ctx.blocked('here the popup stays until it is used, and notification.resident-close checks that')
    ctx._list_open = False
    tray._earlier_banners_away(ctx)
    with tray._local(ctx, failure=True, notification_only=True) as root:
        folder = root + '/diagnostics'
        tray._shell(ctx, 'mkdir -m 700 -- ' + shlex.quote(folder))
        tray._patch(ctx, {'preferences': {'diagnostics': {'debugLogging': False, 'packageFolder': folder}}})
        tray._clipboard(ctx)
        try:
            _steps(ctx, folder)
        finally:
            with contextlib.suppress(RecipeBlocked):
                _close_list(ctx)
    in_turn.end(ctx)


def _steps(ctx, folder):
    comes, goes = 'the notification comes up on the screen', 'its popup goes by itself'
    listed, says, saved = "the desktop's list has the notification with its button", 'put.gd says Diagnostics saved', 'the package about this upload is in the folder'

    def up():
        try:
            _wait(ctx, lambda: TITLE in _on_screen(ctx, TITLE), comes, 8)
        finally:
            tray._frame(ctx, 'popup')

    def gone():
        def away():
            if not getattr(ctx, 'broken', False):
                _pointer_rests(ctx)
            return not _popup(ctx)
        try:
            _wait(ctx, away, goes, 60)
        finally:
            tray._frame(ctx, 'popup-gone')

    def kept():
        read = {}

        def there():
            read.clear()
            read.update(_on_screen(ctx, TITLE, BUTTON, listed=True))
            return len(read) == 2 and 0 < read[BUTTON][1] - read[TITLE][1] < 260
        try:
            _wait(ctx, there, listed, 10, known=lambda: 3941 if tray._plasma(ctx) and ctx.package == 'appimage' and not read else None)
        finally:
            in_turn.found(ctx, read_in_the_list=dict(read), between_putgd_and_the_desktop=_record(ctx))
            tray._frame(ctx, 'list')

    def again():
        _close_list(ctx)
        _send(ctx)
        up()
        gone()
        _open_list(ctx)

    def pressed():
        place = _on_screen(ctx, BUTTON, listed=True).get(BUTTON)
        ctx.expect(bool(place), 'the button is there to be clicked')
        x, y = place[0] + place[2] / 2, place[1] + place[3] / 2
        # The pointer hides a letter once it lies there, so the words are read before it moves; the button must not have moved since.
        def still(image):
            now = _read(ctx, image, [BUTTON], listed=True).get(BUTTON)
            return bool(now) and all(abs(a - b) <= 4 for a, b in zip(now, place))
        ctx.click_drawn(x, y, 0, still, button=None)
        time.sleep(.3)
        ctx.click_drawn(x, y, 0, lambda image: True)

    def answered():
        try:
            _wait(ctx, lambda: SAVED in _on_screen(ctx, SAVED, listed=False) or SAVED in _on_screen(ctx, SAVED, listed=True), says, 12)
        finally:
            tray._frame(ctx, 'answer')

    def package():
        said = ctx.shell('python3 - %s %s <<\'PY\'\nimport sys, zipfile\nfrom pathlib import Path\nfiles = list(Path(sys.argv[1]).glob("*.zip"))\n'
                         'tells = [f.name for f in files for z in [zipfile.ZipFile(f)] if z.testzip() is None and any(sys.argv[2].encode() in z.read(n) for n in z.namelist())]\n'
                         'print(len(files), *tells)\nPY' % (shlex.quote(folder), shlex.quote(ctx._operation)))
        in_turn.found(ctx, packages=said['stdout'].strip(), between_putgd_and_the_desktop=_record(ctx))
        ctx.expect(said['returncode'] == 0 and said['stdout'].split()[:1] == ['1'] and len(said['stdout'].split()) == 2, saved)

    away = folder + '-away'
    move = lambda a, b: tray._shell(ctx, 'mv -- %s %s' % (shlex.quote(a), shlex.quote(b)))
    in_turn.act(ctx, lambda: _send(ctx), up, shows=comes, kept='popup')
    in_turn.act(ctx, lambda: None, gone, shows=goes, kept='popup-gone')
    _open_list(ctx)
    in_turn.look(ctx, lambda: _taken_out(ctx), kept, again, shows=listed, kept='list')
    ctx._operation = ctx._failed()
    in_turn.act(ctx, pressed, answered, shows=says, kept='answer')
    in_turn.look(ctx, lambda: move(folder, away), package, lambda: move(away, folder), shows=saved)
