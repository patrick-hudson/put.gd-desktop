"""What put.gd's update opens in the person's own browser: the release's page and its file, from Settings and from the notification."""
from __future__ import annotations

import time

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.browser import default_browser, download_arrives, open_and_verify
from . import in_turn, links, outcomes, settings, settings_effects, tray
from .settings_updates import _feed, _status, _text

# Releases that are really on GitHub, one of each channel. The test's own server names the one of the channel that this
# put.gd isn't from, so its page and its file can be opened, and the put.gd that is tested is still the one that runs.
PUBLISHED = {'stable': '26.1221.9027', 'nightly': '26.1224.11411-nightly'}
RELEASES = 'https://github.com/putgd/put.gd-desktop/releases/'
TITLE = 'Update available'


def release(channel, version, name=None):
    """The update file that names this version, with its AppImage if there is a NAME."""
    tag = 'v' + version
    assets = {'appimage': {'name': name, 'size': 200_000_000, 'sha256': '0' * 64, 'url': RELEASES + 'download/%s/%s' % (tag, name)}} if name else {}
    return {'schema': 1, 'channel': channel, 'release': {'version': version, 'tag': tag, 'notesUrl': RELEASES + 'tag/' + tag, 'assets': assets}}


def page_of(version, missing=False):
    """What the browser must show: the page of exactly this release."""
    return {'kind': 'local', 'name': 'v' + version, 'preview': False, 'url_host': 'github.com',
            'url_path': '/putgd/put.gd-desktop/releases/tag/v' + version, 'missing': missing}


# Neither names its server among its needs: that would start it before the check can refuse a real desktop.
@recipe('settings.update-links', timeout=600, red=in_turn.red)
@in_turn.check
def update_links(ctx):
    """Release notes opens the page of the offered release in the person's browser, and Download gets its file."""
    links._guest(ctx)
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    build = _status(ctx)['build']
    if build['packageTarget'] != 'appimage':
        ctx.blocked('only the AppImage offers Download: a package is updated by the system')
    other = 'stable' if feed.channel == 'nightly' else 'nightly'
    version = PUBLISHED[other]
    name = 'putgd-%s-x86_64.AppImage' % version
    feed.publish(release(other, version, name))
    settings.choose(ctx, 'updateChannel', 1 if other == 'nightly' else 0)
    settings.saved(ctx, 'preferences.updates.channel', other, 0)
    settings.live_click(ctx, 'checkForUpdatesNow')
    ctx.wait(lambda: _text(ctx, 'downloadUpdate') and (_status(ctx).get('result') or {}).get('latest') == version, 'the page offers the release', timeout=60)
    ctx.frame('settings', window='settings')
    in_turn.found(ctx, the_put_gd_that_runs=build['version'], the_release_that_it_offers=version, the_button_says=_text(ctx, 'downloadUpdate'))
    clicking = [True]

    def click(button):
        if clicking:
            settings.result(ctx, ctx.view('ui.show', {'view': 'settings'}))
            ctx.focus('settings', raise_window=True)    # some desktops leave it behind the check's Firefox, so a person goes back to it first
            settings.live_click(ctx, button)
    again = lambda: clicking.append(True)
    with default_browser(ctx, 'firefox'):
        # Red, both times: nobody presses the button.
        in_turn.look(ctx, clicking.clear, lambda: open_and_verify(ctx, lambda: click('updateReleaseNotes'), page_of(version)), again,
                     shows=links.PAGE, kept='browser-content')
        gets = "the person's browser gets the file of the release"

        def file():
            files = {}
            try:
                files.update(download_arrives(ctx, lambda: click('downloadUpdate'), name, gets))
            finally:
                in_turn.found(ctx, the_browser_gets=sorted(files), bytes_so_far=sum(files.values()))
        in_turn.look(ctx, clicking.clear, file, again, shows=gets)
    in_turn.end(ctx)


@recipe('notification.update-available', timeout=2400, desktop_drawn=True, red=in_turn.red)
@in_turn.check
def update_notification(ctx):
    """put.gd's own daily check finds a newer version and the desktop shows it. A click on the banner opens that release's page.

    The version is made up, so GitHub has no page for it: what counts is that the browser went to its address."""
    links._guest(ctx)
    scope = ctx._fixture_manager.scope
    outcomes._show_banners(ctx, scope)
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    version = feed.version.removesuffix('-nightly')
    # Only stable versions are announced, and one that was shown in Settings is not. A new put.gd never looked.
    feed.publish(release('stable', version))
    updates = lambda **what: settings.patch(ctx, {'preferences': {'updates': what}})
    updates(channel='stable', check=False)
    left = lambda: float(settings_effects._script(ctx, settings_effects.NEXT, _status(ctx)['nextCheckAt']))
    forget = 'find "${XDG_STATE_HOME:?}" -name update-check.json -delete'

    def ready():
        """The time of put.gd's first own check has come, but the check is off, so it waits until that is on again."""
        updates(check=False)
        scope.restart({}, before=lambda: ctx.shell(forget))
        updates(check=True)
        for _ in range(12):
            ctx.wait(lambda: _status(ctx)['nextCheckAt'], 'the time of the next check is set')
            if left() < 420:        # put.gd checks 5 to 15 minutes after a start, at random; take an early one
                break
            scope.restart({})
        ctx.expect(left() < 960, 'the first own check comes soon after the start')
        ctx.expect(_status(ctx)['notifies'], 'put.gd announces a new version of this channel')
        due = time.monotonic() + left()
        updates(check=False)
        asked = len(feed.ledger())
        while time.monotonic() < due + 5:
            time.sleep(5)
        ctx.expect(len(feed.ledger()) == asked, 'the server was not asked yet')
    clicking = [True]

    def told():
        """The banner comes and somebody clicks it."""
        links._desktop_forward(ctx)
        tray._earlier_banners_away(ctx)
        known = {n['id'] for n in ctx.notifications()}
        updates(check=True)
        notice = tray._notice(ctx, TITLE, exclude=known)
        in_turn.found(ctx, the_notification_says=[notice.get('summary'), notice.get('body')])
        ctx.expect(version in notice.get('body', ''), 'the notification names the new version')
        if clicking:
            tray._action(ctx, notice, 'default')
    ready()
    with default_browser(ctx, 'firefox', comes_forward=True):
        # Red: the notification comes, and nobody clicks it.
        in_turn.look(ctx, clicking.clear, lambda: open_and_verify(ctx, told, page_of(version, missing=True)),
                     lambda: (clicking.append(True), ready()), shows=links.PAGE, kept='browser-content')
    in_turn.end(ctx)
