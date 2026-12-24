"""What put.gd's update opens in the person's own browser: the release's page and its file, from Settings and from the notification.

put.gd builds both addresses itself, and they are always on GitHub. So the check's own Firefox asks the test's server for whatever
is on GitHub: the page that comes shows the address that put.gd opened, and nothing leaves this computer."""
from __future__ import annotations

import shlex
import time

from tools.lab.surface_driver.api import RecipeFailed, recipe
from tools.lab.surface_driver.browser import default_browser, open_and_verify, private_window
from . import editor, in_turn, links, outcomes, settings, settings_effects, tray
from .settings_updates import _feed, _offered, _status, _text

GITHUB = 'https://github.com/'
RELEASES = 'putgd/put.gd-desktop/releases/'
TITLE = 'Update available'
# put.gd checks 5 to 15 minutes after a start, at random; the test starts it again until that is one of the early ones. Three starts
# of ten are, so twenty in a row that aren't come once in 1200 times.
SOON, STARTS, STARTING = 480, 20, 480


def release(channel, version):
    """The update file that names this version, with its AppImage."""
    tag, name = 'v' + version, 'putgd-%s-x86_64.AppImage' % version
    return {'schema': 1, 'channel': channel, 'release': {'version': version, 'tag': tag, 'notesUrl': GITHUB + notes(version), 'assets': {
        'appimage': {'name': name, 'size': 200_000_000, 'sha256': '0' * 64, 'url': GITHUB + download(version)}}}}


def notes(version):
    return RELEASES + 'tag/v' + version


def download(version):
    return RELEASES + 'download/v%s/putgd-%s-x86_64.AppImage' % (version, version)


def _pages(ctx, feed, version):
    """The test's server has a page at both addresses, each of which says what it is. The browser for it, still to be started."""
    for address, says in ((notes(version), 'The release notes of put.gd '), (download(version), 'In place of the AppImage of put.gd ')):
        text = '<!DOCTYPE html><html><head><title>put.gd %s</title></head><body><h1>%s%s</h1></body></html>' % (version, says, version)
        file = shlex.quote(feed.root + '/github.com/' + address)
        ctx.expect(not ctx.shell('mkdir -p -m 700 "$(dirname %s)" && printf %%s %s > %s' % (file, shlex.quote(text), file))['returncode'],
                   "the test's server has its page")
    return default_browser(ctx, 'firefox', comes_forward=True, stand_in={GITHUB: feed.url + 'github.com/'})


def page(version, address):
    """What the browser must show: the test server's page for exactly this address."""
    return {'kind': 'local', 'name': version, 'preview': False, 'url_host': '127.0.0.1', 'url_path': '/github.com/' + address}


# Neither names its server among its needs: that would start it before the check can refuse a real desktop.
@recipe('settings.update-links', timeout=600, red=in_turn.red)
@in_turn.check
def update_links(ctx):
    """Release notes opens the page of the offered release in the person's browser, and Download the address of its AppImage."""
    links._guest(ctx)
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    version = feed.version
    feed.publish(release(feed.channel, version))
    if _status(ctx)['build']['packageTarget'] != 'appimage':
        ctx.blocked('only the AppImage offers Download: a package is updated by the system')
    settings.live_click(ctx, 'checkForUpdatesNow')
    _offered(ctx)
    ctx.wait(lambda: version in _text(ctx, 'downloadUpdate'), 'the button Download names the new version')
    ctx.frame('settings', window='settings')
    clicking, instead = [True], {}

    def click(button):
        button = instead.get(button, button)
        if clicking:
            settings.result(ctx, ctx.view('ui.show', {'view': 'settings'}))
            ctx.focus('settings', raise_window=True)    # some desktops leave it behind the check's Firefox, so a person goes back to it first
            settings.live_click(ctx, button)
    with _pages(ctx, feed, version):
        for button, other, address, shows in (('updateReleaseNotes', 'downloadUpdate', notes(version), 'Release notes opens the page of the offered release'),
                                              ('downloadUpdate', 'updateReleaseNotes', download(version), "Download opens the address of the offered release's AppImage")):
            in_turn.found(ctx, the_button_says=_text(ctx, button), its_page_is='github.com/' + address)
            opens = lambda: open_and_verify(ctx, lambda: click(button), page(version, address), shows)
            if ctx.red:
                # Red: the browser opens the page of the other button.
                in_turn.look(ctx, lambda: instead.update({button: other}), opens, instead.clear, shows=shows, kept='browser-content')
            # Red, both times: nobody presses the button.
            in_turn.look(ctx, clicking.clear, opens, lambda: clicking.append(True), shows=shows, kept='browser-content')
    in_turn.end(ctx)


@recipe('notification.update-available', timeout=3600, desktop_drawn=True, red=in_turn.red)
@in_turn.check
def update_notification(ctx):
    """put.gd's daily look for a new version finds one, and a notification names it. A click on the banner opens that release's page.

    The check waits until that look is due and then turns it off and on in the settings, so put.gd looks at once. That it also looks
    when nobody touches the settings is not shown here."""
    links._guest(ctx)
    settings.opened(ctx, 0, fixture='settings-update-feed')
    if _status(ctx)['build']['packageTarget'] != 'appimage':
        ctx.blocked("only the AppImage sends this notification: with a package from put.gd's repository the system's updater tells people")
    outcomes._show_banners(ctx, ctx._fixture_manager.scope)
    feed = _feed(ctx)
    version = feed.version.removesuffix('-nightly')
    # Only stable versions are announced, and one that was shown in Settings is not. A new put.gd never looked.
    newer, older = release('stable', version), release('stable', '26.101.1')
    names_it, opens = 'a notification names the new version', "a click on it opens the new version's release page"

    def announced():
        """put.gd looks and the notification comes; the notification."""
        _uncovered(ctx)
        tray._earlier_banners_away(ctx)
        time.sleep(1)       # what went leaves the screen
        screen['without'] = ctx.target.capture_image(0).convert('RGB')
        known, asked = {n['id'] for n in ctx.notifications()}, len(feed.ledger())
        _updates(ctx, check=True)
        ctx.wait(lambda: len(feed.ledger()) > asked, "put.gd's daily look asks the server", timeout=60)

        def comes():
            new = [n for n in ctx.notifications() if isinstance(n.get('id'), int) and n['id'] not in known and n.get('summary') == TITLE]
            in_turn.found(ctx, the_notification_says=[[n['summary'], n.get('body', '')] for n in new])
            return next((n for n in new if version in n.get('body', '')), None)
        return ctx.wait(comes, names_it, timeout=20)
    feed.publish(newer)
    _updates(ctx, channel='stable', check=False)
    clicking, screen = [True], {}

    def told():
        # A normal run has one notification for both: the first test looks at it, and then it is clicked.
        notice = announced() if ctx.red else in_turn.look(ctx, None, announced, shows=names_it)
        screen['with'], screen['notice'] = _as_drawn(ctx, screen['without'])
        try:
            if clicking:
                tray._action(ctx, notice, 'default')
        finally:
            in_turn.picture(ctx, 'notification', screen['with'])

    def opened():
        open_and_verify(ctx, told, page(version, notes(version)), opens)
        _names_drawn(ctx, screen['notice'], version)

    def again():
        clicking.append(True)
        _due(ctx, feed)
    with _pages(ctx, feed, version):
        _due(ctx, feed)
        if ctx.red:
            # Red: the newest version is older than this put.gd, so there is nothing to tell.
            in_turn.look(ctx, lambda: feed.publish(older), announced, shows=names_it)
            feed.publish(newer)
            _due(ctx, feed)
        # Red: the notification comes, and nobody clicks it.
        in_turn.look(ctx, clicking.clear, opened, again, shows=opens, kept='browser-content')
    in_turn.end(ctx)


def _uncovered(ctx):
    """No window fills the screen, because most desktops show no notification then.

    Hyprland has no key that hides Firefox, so it goes on as an ordinary window. It also keeps the keyboard: NixOS's Hyprland doesn't
    let a program come to the front by itself, and so the page would open behind another window."""
    if (ctx.profile.get('compositor') or {}).get('kind') != 'hyprctl':
        links._desktop_forward(ctx)
        return
    firefox = lambda: [w for w in ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows'] if private_window(ctx, w)]
    there = firefox()
    if len(there) != 1:
        ctx.blocked('the desktop shows %d windows of the private Firefox' % len(there))
    if there[0]['fullscreen']:
        editor._hyprland(ctx, 'fullscreen({action="unset",mode="fullscreen",window="address:%s"})' % there[0]['id'], 'fullscreenstate 0 0')
    try:
        ctx.wait(lambda: len(now := firefox()) == 1 and not now[0]['fullscreen'] and now[0]['focus'], 'Firefox is an ordinary window with the keyboard')
    except RecipeFailed as error:
        ctx.blocked(str(error))


def _changed(before, now):
    """The part of the screen that has another colour than BEFORE: left, top, right, bottom; or None."""
    from PIL import ImageChops
    return ImageChops.difference(before, now).convert('L').point(lambda v: 255 if v > 16 else 0).getbbox()


def _as_drawn(ctx, without):
    """The screen with the notification on it, and the part that was other WITHOUT it. It is taken once the banner has come and stands
    still, and read after the click: a banner stays for some seconds only."""
    last, until = None, time.monotonic() + 2
    while True:
        image = ctx.target.capture_image(0).convert('RGB')
        box = _changed(without, image)
        if box and last and not _changed(last, image) or time.monotonic() > until:
            break
        last = image
        time.sleep(.15)
    left, top, right, bottom = box or (0, 0, *image.size)
    return image, image.crop((max(0, left - 20), max(0, top - 20), min(image.width, right + 20), min(image.height, bottom + 20)))


def _names_drawn(ctx, image, version):
    """The notification names VERSION on the screen, and not only in what put.gd sent to the desktop."""
    read = []
    for picture in image, tray._dark_on_light(image):
        for how in {'layout': 6}, {'layout': 11}, {'layout': 11, 'uneven': True}:
            read.append(' '.join(line['text'] for line in tray._ocr(ctx, picture, **how)))
            if version in ''.join(read[-1].split()):
                in_turn.found(ctx, on_the_screen=read[-1])
                return
    in_turn.found(ctx, on_the_screen=read)
    ctx.blocked('the new version could not be read in the picture of the notification')


def _updates(ctx, **what):
    settings.patch(ctx, {'preferences': {'updates': what}})


def _due(ctx, feed):
    """The time of put.gd's first daily look has come, but that look is off, so it waits until it is on again."""
    scope = ctx._fixture_manager.scope
    _updates(ctx, check=False)
    scope.restart({}, before=lambda: ctx.shell('find "${XDG_STATE_HOME:?}" -name update-check.json -delete'))
    _updates(ctx, check=True)
    began, left = time.monotonic(), None
    for start in range(STARTS):
        if start:
            scope.restart({})
        at = ctx.wait(lambda: _status(ctx)['nextCheckAt'], 'the time of the next look is set')
        left = float(settings_effects._script(ctx, settings_effects.NEXT, at))
        ctx.expect(left < 960, 'the first look comes soon after the start')
        if left < SOON or time.monotonic() - began > STARTING:
            break
    if left >= SOON:
        ctx.blocked('put.gd was started %d times, and each time its first look was to come later than %d minutes after the start' % (start + 1, SOON // 60))
    ctx.expect(_status(ctx)['notifies'], 'put.gd announces a new version of this channel')
    due = time.monotonic() + left
    _updates(ctx, check=False)
    asked = len(feed.ledger())
    while time.monotonic() < due + 5:
        time.sleep(5)
    ctx.expect(len(feed.ledger()) == asked, 'the server was not asked yet')
