"""What put.gd's update opens in the person's own browser: the release's page and its file, from Settings and from the notification.

put.gd builds both addresses itself, and they are always on GitHub. So the check's own Firefox asks the test's server for whatever
is on GitHub: the page that comes shows the address that put.gd opened, and nothing leaves this computer."""
from __future__ import annotations

import shlex
import time

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.browser import default_browser, open_and_verify
from . import in_turn, links, outcomes, settings, settings_effects, tray
from .settings_updates import _feed, _offered, _status, _text

GITHUB = 'https://github.com/'
RELEASES = 'putgd/put.gd-desktop/releases/'
TITLE = 'Update available'
SOON = 420      # put.gd checks 5 to 15 minutes after a start, at random; the test takes one of the early ones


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
    clicking = [True]

    def click(button):
        if clicking:
            settings.result(ctx, ctx.view('ui.show', {'view': 'settings'}))
            ctx.focus('settings', raise_window=True)    # some desktops leave it behind the check's Firefox, so a person goes back to it first
            settings.live_click(ctx, button)
    with _pages(ctx, feed, version):
        for button, address, shows in (('updateReleaseNotes', notes(version), 'Release notes opens the page of the offered release'),
                                       ('downloadUpdate', download(version), "Download opens the address of the offered release's AppImage")):
            in_turn.found(ctx, the_button_says=_text(ctx, button), its_page_is='github.com/' + address)
            # Red, both times: nobody presses the button.
            in_turn.look(ctx, clicking.clear, lambda: open_and_verify(ctx, lambda: click(button), page(version, address), shows),
                         lambda: clicking.append(True), shows=shows, kept='browser-content')
    in_turn.end(ctx)


@recipe('notification.update-available', timeout=3600, desktop_drawn=True, red=in_turn.red)
@in_turn.check
def update_notification(ctx):
    """put.gd's own daily check finds a newer version, and a notification names it. A click on the banner opens that release's page."""
    links._guest(ctx)
    settings.opened(ctx, 0, fixture='settings-update-feed')
    if _status(ctx)['build']['packageTarget'] != 'appimage':
        ctx.blocked("only the AppImage sends this notification: with a package from put.gd's repository the system's updater tells people")
    outcomes._show_banners(ctx, ctx._fixture_manager.scope)
    feed = _feed(ctx)
    version = feed.version.removesuffix('-nightly')
    # Only stable versions are announced, and one that was shown in Settings is not. A new put.gd never looked.
    newer, older = release('stable', version), release('stable', '26.101.1')
    names_it, opens = 'a notification comes by itself and names the new version', "a click on it opens the new version's release page"

    def announced():
        """The check runs and the notification comes; the notification."""
        links._desktop_forward(ctx)
        tray._earlier_banners_away(ctx)
        known, asked = {n['id'] for n in ctx.notifications()}, len(feed.ledger())
        _updates(ctx, check=True)
        ctx.wait(lambda: len(feed.ledger()) > asked, "put.gd's own check asks the server", timeout=60)

        def comes():
            new = [n for n in ctx.notifications() if n['id'] not in known and n.get('summary') == TITLE]
            in_turn.found(ctx, the_notification_says=[[n['summary'], n.get('body', '')] for n in new])
            return next((n for n in new if version in n.get('body', '')), None)
        return ctx.wait(comes, names_it, timeout=20)
    feed.publish(newer)
    _updates(ctx, channel='stable', check=False)
    clicking = [True]

    def told():
        # A normal run has one notification for both: the first test looks at it, and then it is clicked.
        notice = announced() if ctx.red else in_turn.look(ctx, None, announced, shows=names_it)
        if clicking:
            tray._action(ctx, notice, 'default')
        else:
            ctx.frame('notification')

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
        in_turn.look(ctx, clicking.clear, lambda: open_and_verify(ctx, told, page(version, notes(version)), opens), again,
                     shows=opens, kept='browser-content')
    in_turn.end(ctx)


def _updates(ctx, **what):
    settings.patch(ctx, {'preferences': {'updates': what}})


def _due(ctx, feed):
    """The time of put.gd's first own check has come, but the check is off, so it waits until that is on again."""
    scope = ctx._fixture_manager.scope
    left = lambda: float(settings_effects._script(ctx, settings_effects.NEXT, _status(ctx)['nextCheckAt']))
    _updates(ctx, check=False)
    scope.restart({}, before=lambda: ctx.shell('find "${XDG_STATE_HOME:?}" -name update-check.json -delete'))
    _updates(ctx, check=True)
    for _ in range(12):
        ctx.wait(lambda: _status(ctx)['nextCheckAt'], 'the time of the next check is set')
        if left() < SOON:
            break
        scope.restart({})
    ctx.expect(left() < 960, 'the first own check comes soon after the start')
    ctx.expect(_status(ctx)['notifies'], 'put.gd announces a new version of this channel')
    due = time.monotonic() + left()
    _updates(ctx, check=False)
    asked = len(feed.ledger())
    while time.monotonic() < due + 5:
        time.sleep(5)
    ctx.expect(len(feed.ledger()) == asked, 'the server was not asked yet')
