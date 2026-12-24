"""Settings > General > Updates: the button that opens the system's own updater, and the one that goes back to an older version."""
from __future__ import annotations

import re
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import history, in_turn, settings, settings_input, tray
from .settings_updates import NEEDS, _feed, _offered, _status

# put.gd's id of each updater -> a word that only its command line has. Mint's is a Python program.
UPDATERS = {'mintupdate': 'mintupdate', 'plasma-discover': 'plasma-discover', 'gnome-software': 'gnome-software'}


def is_updater(command, updater):
    """Whether COMMAND, a command line, is that of UPDATER itself: not of something that only has its name among its arguments."""
    word = UPDATERS[updater]
    return any(word == part.rsplit('/', 1)[-1].lower().removesuffix('.py') for part in command.split()[:2])


def _windows(ctx, updater):
    """The updater's windows on this desktop: [(process, title)]."""
    rows = [row for row in ctx.windows({'owned': False}) if row.get('pid')]
    pids = sorted({int(row['pid']) for row in rows})
    said = ctx.shell('for p in %s; do echo "$p $(tr "\\0" " " </proc/$p/cmdline 2>/dev/null)"; done' % ' '.join(map(str, pids)))['stdout'] if pids else ''
    commands = {int(pid): command for pid, _, command in (line.partition(' ') for line in said.splitlines())}
    return [(int(row['pid']), row.get('name') or '') for row in rows if is_updater(commands.get(int(row['pid']), ''), updater)]


@recipe('settings.open-software-updates', needs=NEEDS, timeout=300, red=in_turn.red)
@in_turn.check
def open_updater(ctx):
    """With put.gd from its package repository, Open software updates opens the program that this desktop updates itself with.

    Only in a disposable virtual machine: it needs put.gd's package and its package source, which no real machine gets from a test."""
    if ctx.placement != 'guest':
        ctx.blocked("this needs put.gd's package source and opens the system's updater, so it runs only in a disposable virtual machine")
    settings.opened(ctx, 0, fixture='settings-update-feed')
    _feed(ctx)
    settings.call(ctx, 'update.check')
    action = ctx.wait(lambda: _status(ctx).get('action'), 'the update says how to install it')
    _offered(ctx)
    ctx.frame('settings', window='settings')
    updater = action.get('updater')
    in_turn.found(ctx, put_gd_is_updated_by=action['kind'], repository=action.get('repository'), updater=updater and updater['name'])
    if not updater:
        shown = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'name': 'Open software updates'})
        ctx.expect(not shown, 'without an updater that it knows, put.gd offers no button for one')
        ctx.blocked('the button is not there: ' + ('put.gd found none of the updaters that it can open' if action['kind'] == 'software-updates'
                                                  else 'this put.gd is not updated by the system'))
    if _windows(ctx, updater['id']):
        ctx.blocked("the system's updater was open already")
    opened = set()

    def close():
        """Only a process that had no window before the click."""
        if opened:
            ctx.shell('kill %s; true' % ' '.join(map(str, sorted(opened))), cleanup=True)
    ctx._fixture_manager.scope.defer("the system's updater is closed", close, guest_only=True)
    shows = "a click on the button opens the system's updater"

    def there():
        def look():
            rows = _windows(ctx, updater['id'])
            opened.update(pid for pid, _ in rows)
            return rows
        rows = []
        try:
            # The first start of an updater in a new virtual machine is slow. A red run looks for the same time.
            rows = ctx.wait(look, shows, timeout=45)
            time.sleep(3)       # it draws its page
        finally:
            in_turn.found(ctx, updater=updater['name'], windows=[title for _, title in rows])
    in_turn.act(ctx, lambda: settings.live_click(ctx, 'openSoftwareUpdates'), there, shows=shows, kept=in_turn.SCREEN)
    in_turn.end(ctx)


OLDER, TITLE = '26.101.1', '^Switch to an older version — put.gd$'       # there never was such a release


def asks_about(words, channel, current):
    """WORDS, read off the question, name the version that would come and the one that runs. A hyphen at the end of a line may be lost."""
    flat = lambda text: ''.join(text.split()).replace('‑', '-').casefold()
    return flat('Switch to %s (older than %s)?' % (channel, current)) in flat(words)


def _digest(ctx, path):
    said = ctx.shell('sha256sum -- ' + shlex.quote(path), timeout=60)
    if said['returncode']:
        ctx.blocked("put.gd's own file could not be read")
    return said['stdout'].split()[0].lstrip('\\')


@recipe('confirm.switch-older', needs=NEEDS, timeout=420, red=in_turn.red)
@in_turn.check
def switch_older(ctx):
    """The other channel has an older version: put.gd asks before it goes there, Cancel means no, and only the button in the question starts the switch.

    The switch is never completed: the server is the test's own and has no file of that version, which never existed."""
    from PIL import Image, ImageOps
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    status = _status(ctx)
    if status['build']['packageTarget'] != 'appimage':
        ctx.blocked('only the AppImage changes its version by itself')
    current, other = status['build']['version'], 'stable' if feed.channel == 'nightly' else 'nightly'
    version = OLDER + ('-nightly' if other == 'nightly' else '')
    name = 'put.gd-%s-x86_64.AppImage' % version
    feed.publish({'schema': 1, 'channel': other, 'release': {'version': version, 'tag': 'v' + version, 'assets': {'appimage': {
        'name': name, 'size': 100_000_000, 'sha256': '0' * 64, 'url': 'https://github.com/putgd/put.gd-desktop/releases/download/v%s/%s' % (version, name)}}}})
    settings.choose(ctx, 'updateChannel', 1 if other == 'nightly' else 0)
    settings.saved(ctx, 'preferences.updates.channel', other, 0)
    settings.live_click(ctx, 'checkForUpdatesNow')
    install = lambda: _status(ctx)['install']
    offer = ctx.wait(lambda: install().get('switch'), 'put.gd offers the version of the other channel', timeout=60)
    ctx.expect(offer['version'] == version and offer['older'], 'put.gd knows that this version is older')
    image = install()['image']
    before = _digest(ctx, image)
    fetched = lambda: sum(request['route'] in ('release', 'mirror') for request in feed.ledger())
    target = other + ' ' + version
    try:
        def asked(answer, meanwhile=None):
            """A click on the button, the question, and a click on its ANSWER."""
            settings.live_click(ctx, 'installUpdate', after_window='settingsConfirm')
            ctx.wait(lambda: settings.visible(ctx, TITLE), 'put.gd asks before it goes to an older version')
            ctx.use_catalog('settingsConfirm', 'confirm-switch-older')
            ctx.focus('settingsConfirm')
            frame = ctx.frame('question', window='settingsConfirm', reference='confirm-switch-older')
            if meanwhile:
                meanwhile()
            with Image.open(ctx.out / frame.path) as picture:
                grey = picture.convert('L')
            if sum(grey.histogram()[:128]) > grey.width * grey.height / 2:
                grey = ImageOps.invert(grey)
            words = ' '.join(line['text'] for line in tray._ocr(ctx, ImageOps.autocontrast(grey), 6))
            in_turn.found(ctx, the_question_says=words)
            ctx.expect(asks_about(words, target, current), 'the question names the older version and the one that runs')
            ctx.click(answer, window='settingsConfirm')
            ctx.wait(lambda: not settings.visible(ctx, TITLE), 'the question closes')

        def goes_on():
            """The switch begins although the question is still open."""
            settings.call(ctx, 'update.install', {'confirm': True, 'channel': other, 'allowOlder': True})
        early, stops = [], 'Cancel starts no switch'

        def cancelled():
            count = fetched()
            asked('text:Cancel', *early)
            time.sleep(3)
            tried, now = fetched() - count, install()
            in_turn.found(ctx, after='Cancel', files_asked_for=tried, the_switch=now['state'])
            ctx.expect(not tried and now['state'] == 'idle' and not now['running'], stops)

        def forgotten():
            """The switch that was started ends by itself. A new put.gd knows nothing of it."""
            early.clear()
            ctx.wait(lambda: not install()['running'], 'the switch that was started has ended', timeout=60)
            ctx._fixture_manager.scope.restart({})
            settings.opened(ctx, 0, fixture='settings-update-feed')
            settings.live_click(ctx, 'checkForUpdatesNow')
            ctx.wait(lambda: install().get('switch') and install()['state'] == 'idle', 'put.gd offers the older version again', timeout=60)
        in_turn.look(ctx, lambda: early.append(goes_on), cancelled, forgotten, shows=stops)

        count, starts = fetched(), 'the button in the question starts the switch'

        def started():
            try:
                ctx.wait(lambda: fetched() > count and not install()['running'], starts, timeout=5 if ctx.broken else 60)
            finally:
                now = install()
                in_turn.found(ctx, after='Switch', files_asked_for=fetched() - count, the_switch=now['state'], error=(now.get('error') or {}).get('code'))
        in_turn.act(ctx, lambda: asked('confirmDiscard'), started, shows=starts)
        ctx.expect(install()['state'] == 'failed' and not install()['restartRequired'], 'without the files of that version nothing is installed')
        settings_input.native_wheel(ctx, settings_input.live_geometry(ctx), -60)     # the line stands below the button, at the page's end
        words = history._drawn_words(ctx, 'settings', 'updateInstallStatus', 6)
        in_turn.found(ctx, the_page_says=words)
        ctx.expect(re.search(r"update wasn.?.?t installed", words, re.I), 'the page says that nothing was installed')
        ctx.frame('refused', window='settings')
    finally:
        now = _digest(ctx, image)
        in_turn.found(ctx, put_gd_s_own_file='the same, byte for byte' if now == before else 'CHANGED', sha256=now)
        ctx.expect(now == before, "put.gd's own file is the same, byte for byte")
    in_turn.end(ctx)
