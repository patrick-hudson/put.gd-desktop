"""Settings > General > Updates and the menu entries that lead there, against an update server on this computer."""
from __future__ import annotations

import json
import shlex

from tools.lab.surface_driver.api import recipe
from . import history, settings
from .breaks import other_clipboard, write_clipboard

NEEDS = ('settings-update-feed',)


def feed_gone(ctx):
    """Red run: the server no longer has the file that names the newest version."""
    feed = ctx.fixture('settings-update-feed')
    if ctx.shell('rm -- ' + shlex.quote(feed.root + '/' + feed.channel + '.json'))['returncode']:
        ctx.blocked('the red run could not remove the update file')


def _status(ctx):
    return settings.call(ctx, 'update.status')


def _text(ctx, name):
    """What one label or field of the open Settings page says."""
    texts = [node.get('text') or node.get('name') or '' for node in ctx.accessible(
        {'owned': True, 'visible': True, 'showing': True, 'pid': ctx.geometry('settings')['pid']}) if node.get('objectName') == name]
    return texts[0].replace('‑', '-') if len(texts) == 1 else ''


def _feed(ctx):
    feed = ctx.fixture('settings-update-feed')
    if not feed.supported:
        ctx.blocked('this build does not check for updates')
    return feed


def _offered(ctx):
    """The page offers the new version. The sentence itself has no accessible text (#2862), so read a button that only then shows."""
    ctx.wait(lambda: _text(ctx, 'updateReleaseNotes'), 'Updates offers the new version')


def _finds(ctx, feed, asked):
    """A check reaches the server, finds its version and the open page says so."""
    ctx.wait(lambda: len(feed.ledger()) > asked and not _status(ctx)['checking'], 'the check finishes', timeout=60)
    status = _status(ctx)
    ctx.expect((status.get('result') or {}).get('latest') == feed.version and not status.get('error'), 'the check finds the newest version')
    _offered(ctx)


@recipe('settings.theme', 'settings.update-status', needs=NEEDS, checks=('settings.theme-updates',), timeout=300, red=feed_gone)
def theme_and_updates(ctx):
    """Each theme repaints the open window, and Check now asks for the newest version and shows the answer."""
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    for theme in ('light', 'dark', 'system'):
        settings.live_click(ctx, 'schemeCard_' + theme)
        settings.saved(ctx, 'preferences.appearance.theme', theme, 0)
        look = ctx.wait(lambda: (a if (a := settings.state(ctx)['appearance'])['theme'] == theme else None), theme + ' shows at once')
        if theme != 'system':
            ctx.expect(look['scheme'] == theme, 'the window is ' + theme)
        ctx.frame(theme, window='settings')
    ctx.break_here()
    asked = len(feed.ledger())
    settings.live_click(ctx, 'checkForUpdatesNow')
    _finds(ctx, feed, asked)
    ctx.frame('checked', window='settings')


def _heard(ctx, name):
    """All that a screen reader can say for one label of the page."""
    nodes = [node for node in ctx.accessible({'owned': True, 'visible': True, 'pid': ctx.geometry('settings')['pid']})
             if node.get('objectName') == name]
    ctx.expect(len(nodes) == 1, 'the page has the label ' + name)
    return ' '.join(' '.join(str(nodes[0].get(key) or '') for key in ('name', 'text')).replace('\u2011', '-').split())


@recipe('settings.update-status', 'advanced.unclean-exit', 'advanced.clear-logs', needs=NEEDS, timeout=240, red=feed_gone)
def read_aloud(ctx):
    """A screen reader gets the sentences on screen: the update result, the last unclean exit and the summary of the logs."""
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    asked = len(feed.ledger())
    ctx.break_here()
    settings.live_click(ctx, 'checkForUpdatesNow')
    _finds(ctx, feed, asked)
    ctx.frame('update-result', window='settings')
    heard = {'the update result': (_heard(ctx, 'updateStatus'), 'put.gd ' + feed.version + ' is available')}
    settings.live_click(ctx, 'settingsSection3')
    ctx.wait(lambda: settings.page(ctx) == settings.SECTIONS[3], 'Advanced opens')
    settings.live_click(ctx, 'debugLogging')   # brings the Diagnostics rows into view
    ctx.frame('diagnostics', window='settings')
    # put.gd reports here the text that these two labels draw.
    for label, name, key in (('Last unclean exit', 'uncleanExit', 'uncleanExit'), ('the summary of the logs', 'logSummary', 'logs')):
        drawn = lambda: ' '.join(settings.call(ctx, 'ui.diagnostics', {'action': 'inspect'})[key]['text'].replace('\u2011', '-').split())
        said = _heard(ctx, name)
        now = drawn()
        if now not in said:   # a new log line can change the size between the two looks
            said, now = _heard(ctx, name), drawn()
        ctx.expect(bool(now), label + ' says something on screen')
        heard[label] = (said, now)
    ctx.note('heard: ' + json.dumps({label: said for label, (said, _) in heard.items()}))
    silent = [label for label, (said, drawn) in heard.items() if drawn not in said]
    ctx.expect(not silent, 'a screen reader can read ' + (', '.join(silent) or 'all three'), issue=2862)


@recipe('settings.update-privacy', needs=NEEDS, red=lambda ctx: settings.live_click(ctx, 'updatePrivacyDetails'))
def update_privacy(ctx):
    """What the check sends opens the list, and the check sends nothing else."""
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    ctx.expect(not _text(ctx, 'updatePrivacyFields'), 'the list is closed at first')
    settings.live_click(ctx, 'updatePrivacyDetails')
    ctx.break_here()
    ctx.wait(lambda: 'No query string or cookies' in _text(ctx, 'updatePrivacyFields'), 'the list of what is sent shows')
    ctx.frame('list', window='settings')
    asked = len(feed.ledger())
    settings.live_click(ctx, 'checkForUpdatesNow')
    _finds(ctx, feed, asked)
    for request in feed.ledger()[asked:]:
        sent = request['privacy']
        ctx.expect(request['route'] == 'feed' and sent.pop('unexpectedHeaderCount') == 0 and all(sent.values()), 'the request carries only what the list says')


@recipe('settings.update-commands', needs=NEEDS, timeout=180, red=other_clipboard)
def update_commands(ctx):
    """The Copy buttons beside the terminal command and the other channel's commands."""
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    settings.call(ctx, 'update.check')
    action = ctx.wait(lambda: _status(ctx).get('action'), 'the update says how to install it')
    if action['kind'] != 'software-updates':
        ctx.blocked('this package is not updated by the system')
    _offered(ctx)
    copies = [('copyUpdateCommand', action['command'])]
    if action.get('otherChannel'):
        copies.append(('copyOtherChannelCommands', ' &&\n'.join(action['otherChannel']['commands'])))
    for control, command in copies:
        write_clipboard(ctx, 'text from before')
        settings.live_click(ctx, control)
        ctx.wait(lambda: ctx.clipboard_text().strip() == command.strip(), control + ' copies exactly the commands shown')
        ctx.frame(control, window='settings')
    ctx.break_here()
    ctx.expect(ctx.clipboard_text().strip() == copies[-1][1].strip(), 'the commands stay on the clipboard')


@recipe('shell.app-menu-check-updates', needs=('app-profile', *NEEDS), red=feed_gone)
def menu_check(ctx):
    """Check for updates in the application menu opens Updates and checks."""
    feed = _feed(ctx)
    history._open(ctx)
    ctx.click('applicationMenu', window='history')
    history._wait_menu(ctx, 'Check for updates')
    ctx.frame('menu')
    asked = len(feed.ledger())
    ctx.break_here()
    ctx.click('text:Check for updates', window='applicationMenuPopup')
    ctx.wait(lambda: settings.page(ctx) == settings.SECTIONS[0], 'Settings opens on the page with Updates')
    _finds(ctx, feed, asked)
    ctx.frame('checked', window='settings')


@recipe('shell.update-available-link', needs=('app-profile', *NEEDS), red=lambda ctx: ctx.view('ui.show', {'view': 'history'}))
def menu_available(ctx):
    """With a new version found, the application menu says Update available and leads to it."""
    feed = _feed(ctx)
    settings.call(ctx, 'update.check')
    ctx.wait(lambda: (_status(ctx).get('result') or {}).get('updateAvailable'), 'an update is available')
    history._open(ctx)
    ctx.click('applicationMenu', window='history')
    history._wait_menu(ctx, 'Update available')
    ctx.frame('menu')
    ctx.click('text:Update available', window='applicationMenuPopup')
    ctx.wait(lambda: settings.page(ctx) == settings.SECTIONS[0], 'Settings opens on the page with Updates')
    ctx.break_here()
    _offered(ctx)
    ctx.frame('updates', window='settings')
