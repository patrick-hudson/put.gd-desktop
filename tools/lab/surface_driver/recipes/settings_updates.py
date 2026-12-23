"""Settings > General > Updates and the menu entries that lead there, against an update server on this computer."""
from __future__ import annotations

import re
import shlex

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.browser import default_browser, open_and_verify
from . import history, in_turn, settings, settings_effects, settings_pages
from .breaks import write_clipboard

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
        {'owned': True, 'visible': True, 'showing': True, 'pid': ctx.geometry('settings')['pid'], 'objectName': name})]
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


@recipe('settings.theme', 'settings.update-status', needs=NEEDS, checks=('settings.theme-updates',), timeout=600, red=in_turn.red)
@in_turn.check
def theme_and_updates(ctx):
    """Each theme colours the open window, Match the desktop follows the desktop, and Check now asks for the newest version and shows the answer."""
    feed = _feed(ctx)
    settings_effects.themes(ctx, 'settings-update-feed', ['settings.theme', 'settings.theme-updates'])
    updates = ['settings.update-status', 'settings.theme-updates']
    up_to_date, newer = 'with nothing newer the page says that put.gd is up to date', 'the page says that the newest version is available'

    def says():
        """What the page says beside Status, as it is drawn."""
        words = history._drawn_words(ctx, 'settings', 'updateStatus', 6).replace('- ', '-')     # a version may break at its hyphen
        in_turn.found(ctx, the_page_says=words)
        return words

    def check_now(wanted=r'\b%s is available' % re.escape(feed.version), what=newer):
        asked = len(feed.ledger())
        settings.live_click(ctx, 'checkForUpdatesNow')
        ctx.wait(lambda: len(feed.ledger()) > asked and not _status(ctx)['checking'], 'the update server is asked', timeout=60)
        in_turn.stays(ctx, lambda: re.search(wanted, says()), what)
    server_has = lambda version: feed.publish({'schema': 1, 'channel': feed.channel, 'release': {'version': version, 'tag': 'v' + version, 'assets': {}}})
    # First the version that runs is the newest, so the page offers nothing. Red: the server has a newer one.
    runs = settings.call(ctx, 'ui.snapshot')['build']['version']
    server_has(runs)
    in_turn.look(ctx, lambda: server_has(feed.version),
                 lambda: check_now('Up to date: %s is the newest' % re.escape(runs), up_to_date),
                 lambda: server_has(runs), shows=up_to_date, names=updates)
    ctx.frame('up-to-date', window='settings')
    # Then there is a newer one. Red: the server has no answer; then it names another version, and the page says that one.
    server_has(feed.version)
    in_turn.look(ctx, lambda: feed_gone(ctx), check_now, lambda: server_has(feed.version), shows=newer, names=updates)
    in_turn.look(ctx, lambda: server_has(feed.version.replace('99.', '98.', 1)), check_now, lambda: server_has(feed.version), shows=newer, names=updates)
    ctx.frame('checked', window='settings')
    in_turn.end(ctx)


def _heard(ctx, name):
    """All that a screen reader can say for one label of the page."""
    nodes = ctx.accessible({'owned': True, 'visible': True, 'pid': ctx.geometry('settings')['pid']})
    if any(node.get('objectName') for node in nodes):
        nodes = [node for node in nodes if node.get('objectName') == name]
        ctx.expect(len(nodes) == 1, 'the page has the label ' + name)
    else:   # Mint's Qt gives no control an id: the sentence is looked for in every label of the page
        nodes = [node for node in nodes if node.get('role') == 'label']
        ctx.expect(nodes, 'the page has labels')
    return ' '.join(' '.join(str(node.get(key) or '') for node in nodes for key in ('name', 'text')).replace('\u2011', '-').split())


@recipe('settings.update-status', 'advanced.unclean-exit', needs=NEEDS, timeout=400, red=in_turn.red)
@in_turn.check
def read_aloud(ctx):
    """A screen reader gets the sentences on screen: the update result and the last unclean exit. The summary of the logs is only compared."""
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    server_has = lambda version: feed.publish({'schema': 1, 'channel': feed.channel, 'release': {'version': version, 'tag': 'v' + version, 'assets': {}}})

    def heard(name, right, what):
        """What a screen reader can say for this label has the sentence in it."""
        said = _heard(ctx, name)
        in_turn.found(ctx, **{name + ' is heard as': said})
        ctx.expect(right(said), 'a screen reader can read ' + what, issue=2862)

    def update_result():
        asked = len(feed.ledger())
        settings.live_click(ctx, 'checkForUpdatesNow')
        ctx.wait(lambda: len(feed.ledger()) > asked and not _status(ctx)['checking'], 'the check finishes', timeout=60)
        _offered(ctx)
        heard('updateStatus', lambda said: 'put.gd ' + feed.version + ' is available' in said, 'that the newest version is available')
    # Red: the server names another version, so the sentence is a different one.
    in_turn.look(ctx, lambda: server_has(feed.version.replace('99.', '98.', 1)), update_result, lambda: server_has(feed.version),
                 shows='a screen reader can read that the newest version is available', names=['settings.update-status'])
    ctx.frame('update-result', window='settings')

    def diagnostics():
        settings.opened(ctx, 3, fixture='settings-update-feed')
        settings_pages.unclean_exit_shows(ctx)
    # put.gd reports here the text that these two labels draw.
    drawn = lambda key: ' '.join(settings.call(ctx, 'ui.diagnostics', {'action': 'inspect'})[key]['text'].replace('\u2011', '-').split())
    diagnostics()

    def stop_and_start():
        resident = ctx.fixture('resident-lifecycle')
        settings_pages.killed(ctx, resident)
        resident.launch()
        diagnostics()
    # Red: before put.gd was killed the sentence is a different one.
    in_turn.act(ctx, stop_and_start, lambda: heard('uncleanExit', lambda said: 'stopped unexpectedly' in said and drawn('uncleanExit') in said,
                                                   'that put.gd stopped unexpectedly'),
                shows='a screen reader can read that put.gd stopped unexpectedly', names=['advanced.unclean-exit'])
    ctx.frame('diagnostics', window='settings')

    def same():
        now = drawn('logs')
        return bool(now) and now in _heard(ctx, 'logSummary')
    ctx.expect(same() or same(), 'a screen reader can read the summary of the logs', issue=2862)   # a new log line can change the size between the two looks
    in_turn.end(ctx)


TELLS_MORE = '''import sys, urllib.request
urllib.request.urlopen(urllib.request.Request(sys.argv[1] + '?who=1', headers={'User-Agent': 'put.gd-update-check/1', 'Cookie': 'who=1'}), timeout=5).read()
'''


@recipe('settings.update-privacy', needs=NEEDS, timeout=240, red=in_turn.red)
@in_turn.check
def update_privacy(ctx):
    """What the check sends opens the list, and the check sends nothing else."""
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    ctx.expect(not _text(ctx, 'updatePrivacyFields'), 'the list is closed at first')
    shows = 'the list of what is sent shows'
    in_turn.act(ctx, lambda: settings.live_click(ctx, 'updatePrivacyDetails'),
                lambda: ctx.wait(lambda: 'No query string or cookies' in _text(ctx, 'updatePrivacyFields'), shows), shows=shows, kept=in_turn.SCREEN)
    ctx.frame('list', window='settings')
    asked = len(feed.ledger())
    settings.live_click(ctx, 'checkForUpdatesNow')
    _finds(ctx, feed, asked)
    only = 'the request carries only what the list says'

    def nothing_else():
        requests = [(request['route'], [name for name, right in request['privacy'].items() if right != (0 if name == 'unexpectedHeaderCount' else True)])
                    for request in feed.ledger()[asked:]]
        in_turn.found(ctx, requests=[{'for': route, 'not as the list says': wrong} for route, wrong in requests])
        ctx.expect(requests and all(route == 'feed' and not wrong for route, wrong in requests), only)
    # Red: a request with a query string and a cookie goes to the server too.
    in_turn.look(ctx, lambda: settings_effects._script(ctx, TELLS_MORE, feed.url + feed.channel + '.json'), nothing_else, shows=only)
    in_turn.end(ctx)


GUIDE = """import urllib.request
print(urllib.request.urlopen(%r, timeout=15).status)
"""


@recipe('settings.update-commands', needs=NEEDS, timeout=480, red=in_turn.red)
@in_turn.check
def update_commands(ctx):
    """The Copy buttons beside the terminal command and the other channel's commands; How switching channels works opens the page about it."""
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
        shows = control + ' copies exactly the commands shown'

        def copied():
            try:
                in_turn.stays(ctx, lambda: ctx.clipboard_text().strip() == command.strip(), shows)
            finally:
                in_turn.found(ctx, the_page_shows=command.strip(), the_clipboard_has=ctx.clipboard_text().strip())
        in_turn.act(ctx, lambda: settings.live_click(ctx, control), copied, shows=shows)
        ctx.frame(control, window='settings')
    guide = (action.get('otherChannel') or {}).get('docs')
    if guide:
        if ctx.shell('python3 -c ' + shlex.quote(GUIDE % guide), timeout=30)['stdout'].strip() != '200':
            ctx.blocked('the page about channels can\'t be reached from this machine')
        clicking = [True]

        def click():
            settings.result(ctx, ctx.view('ui.show', {'view': 'settings'}))
            ctx.focus('settings', raise_window=True)    # Debian leaves it behind the check's Firefox, so a person goes back to it first
            settings.opened(ctx, 0, fixture='settings-update-feed')
            settings.live_click(ctx, 'otherChannelDocs')
        with default_browser(ctx, 'firefox'):
            # Red: nobody presses the button.
            in_turn.look(ctx, clicking.clear, lambda: open_and_verify(ctx, lambda: clicking and click(), {
                'kind': 'local', 'name': guide.rpartition('/')[2].partition('#')[0], 'preview': False, 'url_host': 'github.com'}),
                lambda: clicking.append(True), shows='default Firefox loaded the expected page content', kept='browser-content')
    in_turn.end(ctx)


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


@recipe('shell.update-available-link', needs=('app-profile', *NEEDS), red=in_turn.red)
@in_turn.check
def menu_available(ctx):
    """With a new version found, the application menu says Update available and leads to it."""
    feed = _feed(ctx)
    settings.call(ctx, 'update.check')
    ctx.wait(lambda: (_status(ctx).get('result') or {}).get('updateAvailable'), 'an update is available')
    history._open(ctx)
    ctx.click('applicationMenu', window='history')
    history._wait_menu(ctx, 'Update available')
    ctx.frame('menu')
    in_turn.act(ctx, lambda: ctx.click('text:Update available', window='applicationMenuPopup'), lambda: _offered(ctx),
                shows='Updates offers the new version', kept=in_turn.SCREEN)
    ctx.expect(settings.page(ctx) == settings.SECTIONS[0], 'Settings opens on the page with Updates')
    ctx.frame('updates', window='settings')
    in_turn.end(ctx)
