"""Settings > General > Updates: the button that opens the system's own updater, and the one that goes back to an older version."""
from __future__ import annotations

import json
from pathlib import Path
import re
import shlex
import time

from tools.lab.surface_driver import updater_processes
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures import privileges
from . import history, in_turn, settings, settings_input, tray
from .breaks import write_clipboard
from .settings_updates import NEEDS, _feed, _offered, _status, _text

PROCESSES = Path(updater_processes.__file__)


def _processes(ctx, action, updater, **more):
    """updater_processes.py on this desktop. UPDATER is put.gd's id of it, which is also the name of its program."""
    said = ctx.shell("python3 - %s %s <<'UPDATER_PY'\n%s\nUPDATER_PY" % (action, shlex.quote(updater), PROCESSES.read_text()), **more)
    if said['returncode']:
        ctx.blocked("the processes of the system's updater could not be " + ('read' if action == 'list' else 'ended'))
    return json.loads(said['stdout'])


def _windows(ctx, updater):
    """The updater's windows that a person can see on this desktop: [(process, title)]. It may also run without one."""
    pids = _processes(ctx, 'list', updater)
    shown = {'visible': True, 'showing': True}
    if ctx.profile['session'] == 'x11':
        rows = ctx.windows({'owned': False, **shown}) if pids else []
    else:
        # On Wayland 'owned' is compared exactly: an updater that put.gd started is owned, one from the login is not. Asked by
        # process, the read also leaves every other program on the desktop alone.
        rows = [row for pid in pids for owned in (True, False) for row in ctx.windows({'pid': int(pid), 'owned': owned, **shown})]
    return [(int(row['pid']), row.get('name') or '') for row in rows if row.get('pid') and int(row['pid']) in pids]


# A normal desktop of these has no program that put.gd could open: desktop -> what a person types in a terminal instead.
IN_A_TERMINAL = {'omarchy-hyprland-wayland': 'sudo pacman -Syu'}
# Every button under Updates that installs or opens something. None of them could do anything there.
NOT_THERE = ('openSoftwareUpdates', 'installUpdate', 'downloadUpdate', 'restartAfterUpdate')
STAND_IN = '/usr/local/bin/gnome-software'      # only in a red run in the virtual machine, for a moment


def _there(ctx, names):
    """Those of the buttons NAMES that the page shows, also below its visible part."""
    pid = ctx.geometry('settings')['pid']
    return [name for name in names if ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': pid, 'objectName': name})]


def _as_root(ctx, command):
    if ctx.shell(privileges.WITH_PASSWORD + 'sh -c ' + shlex.quote(command) + ' 2>/dev/null')['returncode']:
        ctx.blocked('the red run could not change the programs of this virtual machine')


def _stand_in(ctx):
    """A program with the name of an updater, until the check ends at the latest. One that is there already is somebody else's."""
    if ctx.shell('test ! -e %s && test ! -L %s' % (STAND_IN, STAND_IN))['returncode']:
        ctx.blocked('the red run would write over a program that is there already: ' + STAND_IN)
    ctx._fixture_manager.scope.defer('the stand-in for an updater is gone', lambda: ctx.shell(
        privileges.WITH_PASSWORD + 'rm -f -- ' + STAND_IN, cleanup=True), guest_only=True)
    _as_root(ctx, "printf '#!/bin/sh\\n' > %s && chmod 755 %s" % (STAND_IN, STAND_IN))


def _in_a_terminal(ctx, feed, command):
    """The page names COMMAND, has no button that could do nothing here, and Copy puts exactly COMMAND on the clipboard."""
    def check_now():
        asked = len(feed.ledger())
        settings.live_click(ctx, 'checkForUpdatesNow')
        ctx.wait(lambda: len(feed.ledger()) > asked and not _status(ctx)['checking'], 'the check finishes', timeout=60)
        ctx.wait(follows, 'the page shows what the check found')

    def follows():
        """The command is there when there is something newer, and the button for an updater when put.gd found one."""
        status = _status(ctx)
        newer, updater = bool((status.get('result') or {}).get('updateAvailable')), bool((status.get('action') or {}).get('updater'))
        return bool(_text(ctx, 'updateCommand')) == newer and (not newer or bool(_there(ctx, ('openSoftwareUpdates',))) == updater)

    def server_has(version):
        feed.publish({'schema': 1, 'channel': feed.channel, 'release': {'version': version, 'tag': 'v' + version, 'assets': {}}})
    named, bare = 'the page names the command for the terminal', 'the page has no button that installs or opens something'

    def names_it():
        check_now()
        text = _text(ctx, 'updateCommand')
        drawn = history._drawn_words(ctx, 'settings', 'updateCommand', 7) if text else ''
        in_turn.found(ctx, the_page_names=text, as_it_is_drawn=drawn)
        ctx.frame('command', window='settings')
        ctx.expect(text == command and ''.join(drawn.split()) == ''.join(command.split()), named)
    # Red: nothing is newer, so there is nothing to type.
    in_turn.look(ctx, lambda: server_has(_status(ctx)['build']['version']), names_it, lambda: server_has(feed.version), shows=named)

    def no_button():
        check_now()
        known, others = _there(ctx, ('checkForUpdatesNow', 'updateReleaseNotes', 'copyUpdateCommand')), _there(ctx, NOT_THERE)
        in_turn.found(ctx, the_page_has=known, that_install_or_open=others)
        if 'checkForUpdatesNow' not in known:
            ctx.blocked("the page's buttons could not be told apart")
        ctx.expect('updateReleaseNotes' in known, 'the page has Release notes')
        ctx.expect('copyUpdateCommand' in known, 'the page has Copy beside the command')
        ctx.expect(not others, bare)
    # Red: a program with the name of an updater is there, and put.gd offers it.
    in_turn.look(ctx, lambda: _stand_in(ctx), no_button, lambda: _as_root(ctx, 'rm -- ' + STAND_IN), shows=bare)
    write_clipboard(ctx, 'text from before')
    copies = 'Copy puts exactly this command on the clipboard'

    def copied():
        try:
            in_turn.stays(ctx, lambda: ctx.clipboard_text() == command, copies)
        finally:
            in_turn.found(ctx, the_clipboard_has=ctx.clipboard_text())
    in_turn.act(ctx, lambda: settings.live_click(ctx, 'copyUpdateCommand'), copied, shows=copies)
    in_turn.end(ctx)


# Without NEEDS: that would start the server and put.gd anew before the check can refuse a real desktop.
@recipe('settings.open-software-updates', timeout=600, red=in_turn.red)
@in_turn.check
def open_updater(ctx):
    """With put.gd from its package repository, Open software updates opens the program that this desktop updates itself with.

    Only in a disposable virtual machine: it needs put.gd's package and its package source, which no real machine gets from a test.
    A normal Omarchy has no such program: there the page names the command for the terminal, with Copy, and has no such button."""
    if ctx.placement != 'guest':
        ctx.blocked("this needs put.gd's package source and opens the system's updater, so it runs only in a disposable virtual machine")
    settings.opened(ctx, 0, fixture='settings-update-feed')
    feed = _feed(ctx)
    settings.call(ctx, 'update.check')
    action = ctx.wait(lambda: _status(ctx).get('action'), 'the update says how to install it')
    _offered(ctx)
    ctx.frame('settings', window='settings')
    updater = action.get('updater')
    in_turn.found(ctx, put_gd_is_updated_by=action['kind'], repository=action.get('repository'), updater=updater and updater['name'])
    if not updater and action['kind'] == 'software-updates' and ctx.desktop in IN_A_TERMINAL:
        return _in_a_terminal(ctx, feed, IN_A_TERMINAL[ctx.desktop])
    if not updater:
        asked = len(feed.ledger())
        settings.live_click(ctx, 'checkForUpdatesNow')      # as a person would: it brings the place of the button into view
        ctx.wait(lambda: len(feed.ledger()) > asked and not _status(ctx)['checking'], 'the check finishes', timeout=60)
        _offered(ctx)
        ctx.frame('no-button', window='settings')
        shown = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'name': 'Open software updates'})
        ctx.expect(not shown, 'without an updater that it knows, put.gd offers no button for one')
        ctx.blocked('the button is not there: ' + ('put.gd found none of the updaters that it can open' if action['kind'] == 'software-updates'
                                                  else 'this put.gd is not updated by the system'))
    if _windows(ctx, updater['id']):
        ctx.blocked("the system's updater was open already")
    # Every one of them, also one that comes up only now, or the next check finds its window.
    ctx._fixture_manager.scope.defer("the system's updater is closed", lambda: _processes(ctx, 'stop', updater['id'], timeout=60, cleanup=True), guest_only=True)
    shows = "a click on the button opens the system's updater"

    def there():
        rows = []
        try:
            # The first start of an updater in a new virtual machine is slow. A red run looks for the same time.
            rows = ctx.wait(lambda: _windows(ctx, updater['id']), shows, timeout=45)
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

        def says():
            """The line as it is drawn. For a moment it still says that the switch starts."""
            words = history._drawn_words(ctx, 'settings', 'updateInstallStatus', 6)
            in_turn.found(ctx, the_page_says=words)
            return re.search(r"update wasn.?.?t installed", words, re.I)
        ctx.wait(says, 'the page says that nothing was installed', interval=1)
        ctx.frame('refused', window='settings')
    finally:
        now = _digest(ctx, image)
        in_turn.found(ctx, put_gd_s_own_file='the same, byte for byte' if now == before else 'CHANGED', sha256=now)
        ctx.expect(now == before, "put.gd's own file is the same, byte for byte")
    in_turn.end(ctx)
