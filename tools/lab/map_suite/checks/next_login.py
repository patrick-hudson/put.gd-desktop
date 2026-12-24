"""After a logout and a login exactly one put.gd runs, the new login's own, and it works.

Where the system itself ends put.gd with the login, none can be left over from it, and lifecycle.left_over has nothing to show.
This is what a person would notice there."""
import time

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import program, ready_to_use, start
from tools.lab.map_suite.checks.lifecycle import EVERY, came_up, hangs
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.proof import proves

ACTION, SHOWN = 'event.resident-retired', 'next-login.json'
UNNOTICED = 'What was broken on purpose was not noticed.'
# All but Cinnamon and Budgie: those start put.gd inside the login (Budgie: seen on Fedora 45, 2026-12-24).
ELSEWHERE = ('aurora-kde-wayland', 'debian-kde-wayland', 'fedora-gnome-wayland', 'kubuntu-kde-wayland', 'nixos-hyprland-wayland',
             'omarchy-hyprland-wayland', 'ubuntu-gnome-wayland')
# put.gd itself, without its helpers: [number, seconds since the system started].
OURS = r'''python3 - <<'MAP_LOOK'
import json, os
from pathlib import Path
found = []
for entry in Path('/proc').glob('[0-9]*'):
    try:
        if entry.stat().st_uid == os.getuid() and os.path.basename(os.readlink(entry / 'exe')).removesuffix(' (deleted)') == 'putgd':
            found.append([int(entry.name), int((entry / 'stat').read_text().rpartition(')')[2].split()[19]) / os.sysconf('SC_CLK_TCK')])
    except OSError:
        pass
print(json.dumps(dict(now=float(open('/proc/uptime').read().split()[0]), running=sorted(found, key=lambda p: p[1]))))
MAP_LOOK'''


def a_second_one(g):
    """Another put.gd, on its own and away from the desktop, stays when the login ends."""
    g.ssh('''d=$(mktemp -d); chmod 700 "$d"
systemd-run --user --quiet --collect --setenv=XDG_RUNTIME_DIR="$d" --setenv=XDG_CONFIG_HOME="$d/c" --setenv=XDG_DATA_HOME="$d/d" \\
 --setenv=XDG_STATE_HOME="$d/s" --setenv=XDG_CACHE_HOME="$d/k" --setenv=QT_QPA_PLATFORM=offscreen --setenv=PUTGD_VERSION_COUNT=0 '%s' --background'''
          % program(g))
    end = time.monotonic() + 20
    while len(g.json(OURS)['running']) < 2:
        g.expect_lab(time.monotonic() < end, 'no second put.gd could be started')
        time.sleep(1)


def no_hotkey(g):
    """The new put.gd answers, and its hotkey is gone."""
    g.ask('patch', change=dict(actions=dict(region=dict(shortcut=''))))


def started(g, since=0):
    """Every put.gd that runs, as soon as one started later than SINCE is there, or after 30 seconds."""
    end = time.monotonic() + 30
    while True:
        running = g.json(OURS)['running']
        if any(at > since for _, at in running) or time.monotonic() > end:
            return running
        time.sleep(.5)


def told(g, method, **params):
    """What put.gd answers. One that has ended or hangs by now is put.gd's own failure; a guest that is lost is not."""
    try:
        return g.ask('call', method=method, params=params)
    except CouldntRun:
        said = g.ask('comes_up', seconds=10)
        g.expect('trouble' not in said, 'put.gd does not answer any more: %s' % said.get('trouble'))
        raise


def bound(g):
    """Whether the desktop gave put.gd its hotkey. A put.gd that came up without its desktop has no list of them at all."""
    shortcuts = told(g, 'ui.snapshot')['diagnostics'].get('shortcuts') or {}
    return bool((shortcuts.get('bindings') or {}).get('region', {}).get('bound'))


def on_its_own(g):
    """put.gd says itself that it isn't part of the login. Where it is, or can't tell, this check shows nothing."""
    session = told(g, 'ui.snapshot')['diagnostics']['loginSession']
    if session.get('watched'):
        g.blocked('put.gd belongs to the login here, so lifecycle.left_over is the check for this desktop')
    g.expect_lab(session.get('reason') == 'outside_session', 'put.gd does not say that it is outside the login session: %s' % session.get('reason'))
    return session


def selecting(g):
    """put.gd waits for a region, as it tells itself: Hyprland tells nobody what is on the screen."""
    return any(one['action'] == 'region' and 'acquiring' in (one['state'], one.get('phase') if one['state'] == 'accepted' else '')
               for one in told(g, 'operation.recent')['operations'])


def kept(g):
    return told(g, 'history.list', limit=1, localStatus='saved')['total']


@guest_check('next_login.one_putgd', packages=EVERY, desktops=ELSEWHERE, timeout=1200, red=(a_second_one, hangs, no_hotkey),
             interactions=('event.resident-retired',), checks=())
def one_putgd(g):
    ready_to_use(g)
    start(g)
    g.ask('patch', change=dict(archive=dict(keepUploads=True), actions=dict(region=dict(destination='local', shortcut='Ctrl+Shift+9')),
                               preferences=dict(regionSelectionMode='live')))
    g.ask('launch_at_login')
    g.ask('quit')
    g.sign_in_again()       # so that the put.gd that sees the logout is one that a login started
    g.expect_lab(started(g), 'put.gd did not start at login')
    g.ask('ready')
    session, old = on_its_own(g), g.json(OURS)['running']
    g.break_here(a_second_one)
    g.sign_out()
    between = g.json(OURS)
    if g.broken:
        g.expect_lab({number for number, _ in between['running']} - {number for number, _ in old}, 'the second put.gd did not outlive the logout')
    g.sign_in()
    started(g, between['now'])
    time.sleep(10)          # a second one would have started by now
    now = g.json(OURS)['running']
    g.keep('next-login', dict(session=session, old=old, left=between['running'], logged_out=between['now'], now=now))
    g.frame('next-login')
    with proves(g, ACTION, 'after a logout and a login exactly one put.gd runs, and the new login started it', SHOWN):
        g.expect(len(now) == 1, '%d of put.gd run after the login, not one' % len(now))
        g.expect(now[0][0] not in [number for number, _ in old] and now[0][1] > between['now'], 'the put.gd that runs is the one from before the logout')
    if g.broken:            # each break counts only where it belongs: what fails later may not stand in for it
        return UNNOTICED
    g.break_here(hangs)
    with proves(g, ACTION, 'the put.gd of the new login answers', 'answers.json'):
        g.keep('answers', came_up(g))
    if g.broken:
        return UNNOTICED
    g.keep('new-session', on_its_own(g))
    end = time.monotonic() + 30
    while not bound(g):
        g.expect(time.monotonic() < end, 'the desktop did not give the new put.gd its hotkey')
        time.sleep(1)
    g.break_here(no_hotkey)
    with proves(g, ACTION, 'what the hotkey of the new put.gd captures is kept', 'kept.json'):
        before = kept(g)
        g.leave_overview()
        g.key('ctrl', 'shift', '9')
        end = time.monotonic() + 15
        while not selecting(g):
            g.expect(time.monotonic() < end, 'the hotkey did not start a capture after the new login')
            time.sleep(.5)
        time.sleep(2)       # put.gd says so a moment before its selector is on the screen
        g.frame('selecting')
        g.drag((400, 400, 700, 560))
        end = time.monotonic() + 20
        while (more := kept(g)) == before:
            g.expect(time.monotonic() < end, 'the capture after the new login was not kept')
            time.sleep(1)
        g.keep('kept', dict(before=before, after=more))
        g.frame('kept')
    return 'After logging out and in again one put.gd ran, started by the new login, and it took and kept a capture.'
