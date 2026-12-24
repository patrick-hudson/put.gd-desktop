"""Starting at login and ending with Quit, for every package."""
import time

from tools.lab.map_suite.app import program, ready_to_use, start
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.proof import proves

EVERY = ('deb', 'rpm', 'arch', 'appimage')


def hidden_entry(g):
    """The desktop is told to leave the start-up entry out, as its own start-up settings would."""
    g.ssh('printf "Hidden=true\\n" >> "$HOME/.config/autostart/putgd.desktop"')


def all_gone(g, **who):
    """What of put.gd still runs: it has 20 s to end, and nothing may start it again in the 4 s after that."""
    end = time.monotonic() + 20
    while (after := g.ask('remains', **who)) and time.monotonic() < end:
        time.sleep(1)
    if not after:
        time.sleep(4)
        after = g.ask('remains', **who)
    return after


def named(left):
    return ', '.join(sorted({name.rpartition('/')[2] for name, _ in left}))


def came_up(g):
    """The put.gd that a login started has to answer: one that ends or hangs before that is put.gd's own failure."""
    said = g.ask('comes_up')
    g.expect('trouble' not in said, 'the put.gd that the login started does not answer: %s' % said.get('trouble'))
    return said


@guest_check('lifecycle.login', packages=EVERY, red=hidden_entry, interactions=('event.autostart-login',))
def login(g):
    ready_to_use(g)
    start(g)
    made = g.ask('launch_at_login')
    entry, script = made['entryKeys'], made['scriptKeys']
    g.expect(entry.get('X-putgd-Managed') == script.get('X-putgd-Managed') == 'true', 'the start-up files are not marked as managed')
    names = [k for k in entry if k.startswith('X-putgd-') and k != 'X-putgd-Managed' and k in script]
    g.expect(names and all(entry[k] == script[k] for k in names), 'the start-up entry and its script do not belong together')
    command = entry.get('Exec', '')
    g.expect('--background' in command and '/bin/sh' in command, 'the start-up entry does not start put.gd in the background')
    g.ask('quit')
    g.break_here()
    left = g.sign_in_again()
    g.expect_lab(not left, 'put.gd ran between the two sessions')
    running = g.ask('processes', wait=30)
    g.keep('login', dict(startup=made, processes=running))
    with proves(g, ['event.autostart-login', 'lifecycle.login'], 'after a logout and a login put.gd runs by itself', 'login.json'):
        g.expect(running, 'put.gd did not start at login')
        said = came_up(g)
    g.keep('session', g.ask('call', method='ui.snapshot')['diagnostics']['loginSession'])
    main = running[0]
    path = main['appimage'] or main['program']
    g.expect(path == program(g), 'another put.gd than the installed one started')
    g.expect('--background' in main['arguments'], 'put.gd did not start in the background')
    g.expect(said['build']['version'] == g.version, 'put.gd says it is %s' % said['build']['version'])
    g.frame('after-login')
    return 'After logging out and in again the installed put.gd %s was running in the background.' % g.version


def outlives(g):
    """put.gd doesn't notice that its session ends: it has no window on the desktop and belongs to no part of the session."""
    g.ask('quit')
    start(g, environment={'QT_QPA_PLATFORM': 'offscreen'})


@guest_check('lifecycle.logout', packages=EVERY, red=outlives, interactions=('event.session-logout',), checks=())
def logout(g):
    """put.gd, started by the login, ends with the logout; nothing of it stays, and it ends in order, not by a crash."""
    ready_to_use(g)
    start(g)
    g.ask('launch_at_login')
    g.ask('quit')
    g.sign_in_again()
    g.expect_lab(g.ask('processes', wait=30), 'put.gd did not start at login')
    g.ask('ready')
    session = g.ask('call', method='ui.snapshot')['diagnostics']['loginSession']
    g.break_here()
    before = g.ask('remains')
    g.sign_out()
    left = all_gone(g, as_root=True, everyone=True)     # one on the login screen would be another user's
    g.frame('signed-out')
    g.keep('logout', dict(session=session, before=before, after=left))
    with proves(g, 'event.session-logout', 'after the logout nothing of put.gd runs any more', 'logout.json'):
        g.expect(not left, 'after the logout this still runs: ' + named(left))
    g.sign_in()
    g.expect(g.ask('processes', wait=30), 'put.gd did not start at the next login')
    came_up(g)
    ended = g.keep('ended', g.ask('call', method='diagnostics')['uncleanExit'])
    how = (ended.get('last') or {}).get('cause') if ended.get('detected') else 'in order'
    g.expect(how in ('in order', 'signal'), 'put.gd says that it did not end in order at the logout: %s' % how)
    return 'Logging out ended all %d processes of put.gd, and the next login started it anew.' % len([1 for _, number in before if number])


def goes_on(g):
    """put.gd doesn't hang after all, so it ends with its login and leaves nothing to replace."""
    g.expect_lab(g.ask('go_on'), 'put.gd was not running')


@guest_check('lifecycle.left_over', packages=EVERY, red=goes_on, interactions=('event.resident-retired',), checks=())
def left_over(g):
    """put.gd hangs, so it stays behind when its login ends. The put.gd of the next login ends it and takes its place, instead of
    handing over to a process that can't see the new desktop. Only Cinnamon starts put.gd inside the login itself; elsewhere the
    system ends it with the login, and put.gd says so: outside_session."""
    ready_to_use(g)
    start(g)
    g.ask('launch_at_login')
    g.ask('quit')
    g.sign_in_again()
    g.expect_lab(g.ask('processes', wait=30), 'put.gd did not start at login')
    g.ask('ready')
    session = g.keep('session', g.ask('call', method='ui.snapshot')['diagnostics']['loginSession'])
    if not session.get('watched'):
        g.blocked('put.gd does not belong to the login here, so none can be left over: %s' % session.get('reason'))
    replaced = 'Replaced a resident from an ended login session'
    g.expect_lab(not g.ask('logged', message=replaced), 'put.gd had replaced one before')
    old = [p['pid'] for p in g.ask('processes') if p['program'].endswith('/putgd')]
    g.expect_lab(len(old) == 1, '%d processes of put.gd itself were running, not one' % len(old))
    g.ask('freeze')
    g.break_here()
    g.sign_out()
    if not g.broken:
        g.expect_lab(set(old) & {number for _, number in g.ask('remains')}, 'the hanging put.gd did not stay behind')
    g.sign_in()
    said = g.ask('logged', message=replaced, wait=90)     # put.gd gives the old one up to 28 s, and a slow guest starts it late
    now = g.ask('processes', wait=30)
    g.keep('left-over', dict(hanging=old, replaced=said, now=now))
    with proves(g, 'event.resident-retired', 'the next login replaced the put.gd that was left over', 'left-over.json'):
        g.expect([line.get('pid') for line in said] == old, 'put.gd did not replace the one that was left over')
    g.expect(now and not set(old) & {p['pid'] for p in now}, 'the left-over put.gd still runs')
    came_up(g)
    now = g.ask('call', method='ui.snapshot')['diagnostics']['loginSession']
    g.expect(now['watched'] and now['id'] != session['id'], 'the new put.gd does not belong to the new login')
    g.frame('next-login')
    return 'A put.gd that hung at the logout was ended (%s) and replaced at the next login.' % said[0].get('how')


def hangs(g):
    """put.gd hangs, so a click on Quit does nothing."""
    g.expect_lab(g.ask('freeze'), 'put.gd was not running')


def choose_in_tray(g, words):
    """Open put.gd's menu in the desktop's bar and choose an entry, both with the mouse."""
    if 'gnome' not in g.desktop and 'kde' not in g.desktop:
        g.blocked('no way yet to find the tray icon on this desktop')
    # Its open window has a button of the same name in Plasma's list of windows, further to the left.
    icon = max((spot for spot in g.ask('panel_spots') if spot['words'].startswith('put.gd')), key=lambda spot: spot['x'], default=None)
    g.expect(icon, 'there is no icon of put.gd in the panel')
    g.click_at(icon['x'], icon['y'], icon['width'], icon['height'], button='right' if 'kde' in g.desktop else 'left')
    time.sleep(1.5)
    g.frame('menu')
    row = g.ask('menu_spot', words=words, x=icon['x'])
    g.click_at(row['x'], row['y'], row['width'], row['height'])


@guest_check('lifecycle.quit', packages=EVERY, red=hangs, interactions=('tray.menu-quit',))
def quit_from_the_tray(g):
    ready_to_use(g)
    start(g)
    g.ask('seed', timeout=180)
    g.ask('call', method='ui.show', params={'view': 'history'})
    before = g.ask('remains')
    g.expect_lab(len(g.ask('processes')) >= 2, 'only one process of put.gd was running')
    g.break_here()
    choose_in_tray(g, 'Quit put.gd')
    after = all_gone(g)
    g.keep('quit', dict(before=before, after=after))
    g.expect(not after, 'after Quit this still runs: ' + named(after))
    return 'Quit put.gd, clicked in the menu of its icon in the panel, ended all %d processes of put.gd.' % len([1 for _, number in before if number])


BUDGET = 40     # MiB, docs/design/memory-strategy.md


def full(g):
    """The resident carries libraries it does not need, as a wrongly linked build would: a browser engine, or in an AppImage,
    which does not start with the system's, everything the AppImage brings for its other programs."""
    if g.package == 'appimage':
        found = g.ssh("cd '%s/usr/lib' && find . -maxdepth 1 -name '*.so*' -printf '%%f\\n'" % g.ask('mounts')[0]).split()
    else:
        found = g.ssh("ls /usr/lib*/libwebkit*gtk-*.so.? /usr/lib/*/libwebkit*gtk-*.so.? /usr/lib*/libLLVM*.so.* /usr/lib/*/libLLVM*.so.* "
                      "/usr/lib*/libQt6WebEngineCore.so.6 2>/dev/null || true").split()
    g.expect_lab(found, 'this guest has no large library to load')
    g.ask('quit')
    start(g, environment={'LD_PRELOAD': ':'.join(found), 'LD_BIND_NOW': '1'})
    g.ask('close_window', title='put.gd', appears=40)       # without a destination it opens Settings again


def idle(g, settle, seconds):
    if g.broken:        # far over the budget at once
        settle, seconds = 20, 20
    used = g.keep('memory', g.ask('memory', timeout=settle + seconds + 60, settle=settle, seconds=seconds))
    g.frame('idle')
    g.expect(used['rss'] < BUDGET and used['pss'] < BUDGET, 'idle, it holds %.1f MiB, more than %d' % (used['rss'], BUDGET))
    return used


@guest_check('idle.memory', packages=EVERY, timeout=1200, red=full)
def idle_memory(g):
    ready_to_use(g)
    start(g)
    g.ask('close_window', title='put.gd', appears=40)       # put.gd opens Settings by itself at its first start
    g.break_here()
    used = idle(g, 180, 60)
    return 'Idle for 180 s, it held %.1f MiB (its own share %.1f), under %d MiB.' % (used['rss'], used['pss'], BUDGET)
