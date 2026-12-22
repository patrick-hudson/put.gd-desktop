"""Starting at login and ending with Quit, for every package."""
import time

from tools.lab.map_suite.app import program, ready_to_use, start
from tools.lab.map_suite.guest import guest_check

EVERY = ('deb', 'rpm', 'arch', 'appimage')


def hidden_entry(g):
    """The desktop is told to leave the start-up entry out, as its own start-up settings would."""
    g.ssh('printf "Hidden=true\\n" >> "$HOME/.config/autostart/putgd.desktop"')


@guest_check('lifecycle.login', packages=EVERY, red=hidden_entry)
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
    g.break_here()
    g.reboot()
    running = g.ask('processes', wait=30)
    g.keep('login', dict(startup=made, processes=running))
    g.expect(running, 'put.gd did not start at login')
    said = g.ask('ready')
    main = running[0]
    path = main['appimage'] or main['program']
    g.expect(path == program(g), 'another put.gd than the installed one started')
    g.expect('--background' in main['arguments'], 'put.gd did not start in the background')
    g.expect(said['build']['version'] == g.version, 'put.gd says it is %s' % said['build']['version'])
    g.frame('after-login')
    return 'After a real restart and login the installed put.gd %s was running in the background.' % g.version


def comes_back(g):
    """Something in the session starts put.gd again whenever it ends."""
    g.ssh("systemd-run --user --quiet --collect --unit=map-again sh -c 'while [ -S \"$XDG_RUNTIME_DIR/putgd/session.sock\" ]; do sleep .2; done; "
          "exec \"%s\" --background'" % program(g))


@guest_check('lifecycle.quit', packages=EVERY, red=comes_back)
def quit_from_the_tray(g):
    ready_to_use(g)
    start(g)
    g.ask('seed', timeout=180)
    g.ask('call', method='ui.show', params={'view': 'history'})
    before = g.ask('processes')
    g.expect_lab(len(before) >= 2, 'only one process of put.gd was running')
    g.frame('before')
    g.break_here()
    g.ask('tray', label='Quit put.gd')
    after = g.ask('processes', gone=20)
    if not after:
        time.sleep(4)
        after = g.ask('processes')
    g.keep('quit', dict(before=before, after=after))
    g.expect(not after, 'after Quit this still runs: ' + ', '.join(sorted({p['program'].rpartition('/')[2] for p in after})))
    return 'Quit in the tray menu ended put.gd and its %d helpers.' % (len(before) - 1)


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
