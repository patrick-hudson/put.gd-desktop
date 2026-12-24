"""put.gd on Fedora as it is installed: GNOME shows no tray icons there until somebody adds the AppIndicator extension."""
import time

from tools.lab.map_suite.app import ready_to_use
from tools.lab.map_suite.checks.lifecycle import all_gone, hangs, hidden_entry, named
from tools.lab.map_suite.checks.updates import shows
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.proof import proves

KEY, WINDOW = 'start.no-tray', 'put.gd'
MENU_BUTTON = ('push button', 'button', 'push button menu', 'button menu')


def open_from_apps(g):
    """What a click on put.gd in the list of apps does. The entry of the user counts before the one of the package."""
    g.ssh('systemd-run --user --quiet --collect --property=KillMode=process gtk-launch putgd')


def opened(g, seconds):
    """Whether put.gd's window is on the screen within SECONDS."""
    end = time.monotonic() + seconds
    while WINDOW not in g.ask('titles'):
        if time.monotonic() > end:
            return False
        time.sleep(1)
    return True


def pictures_kept(g):
    return g.ask('call', method='history.list', params=dict(limit=1, localStatus='saved'))['total']


def ends_with_its_window(g):
    """put.gd ends when its last window closes, as most programs do."""
    g.ask('quit')


def no_extension(g):
    """put.gd's own extension, through which GNOME tells it about a hotkey, is switched off."""
    g.ssh('gnome-extensions disable putgd@put.gd')
    time.sleep(1)


def dead_entry(g):
    """The entry in the list of apps starts something else."""
    g.ssh('mkdir -p "$HOME/.local/share/applications"; printf "[Desktop Entry]\\nType=Application\\nName=put.gd\\nExec=/usr/bin/true\\n" '
          '> "$HOME/.local/share/applications/putgd.desktop"')


@guest_check('start.no-tray', packages=('rpm',), desktops=('fedora-gnome-wayland',), timeout=1200,
             red=(ends_with_its_window, no_extension, dead_entry, hangs, hidden_entry))
def without_a_tray(g):
    """Everything that put.gd needs from people without its icon. That it tells them about the icon waits for #3921."""
    ready_to_use(g)
    g.expect_lab(not g.ssh('busctl --user list 2>/dev/null | grep StatusNotifierWatcher || true').strip(), 'this desktop shows tray icons')
    open_from_apps(g)
    g.expect(opened(g, 40), 'put.gd was started from the apps and showed no window')
    g.ask('ready')
    g.expect(not g.ask('call', method='ui.snapshot')['diagnostics']['trayAvailable'], 'put.gd says that there is a tray, and there is none')
    # Without an output a capture ends in a message about that, so this person has switched the local copies on.
    g.ask('patch', change=dict(archive=dict(keepUploads=True), actions=dict(region=dict(destination='local'))))

    g.ask('close_window', title=WINDOW)
    g.break_here(ends_with_its_window)
    time.sleep(5)
    running = g.ask('processes')
    g.keep('closed', dict(processes=running, windows=g.ask('titles')))
    g.frame('closed')
    with proves(g, KEY, 'put.gd keeps running when its window is closed', 'closed.json'):
        g.expect(running, 'put.gd ended when its window was closed')

    before = pictures_kept(g)
    g.break_here(no_extension)
    g.key('ctrl', 'shift', '1')
    time.sleep(1)       # its line "Drag to select" is gone again soon
    g.frame('hotkey')
    selecting = g.ask('selecting')
    with proves(g, KEY, 'the hotkey for a region works while the window is closed', 'hotkey.png'):
        g.expect(selecting, 'the hotkey did not start a selection while the window was closed')
    g.drag((400, 400, 700, 560))
    end = time.monotonic() + 20
    while pictures_kept(g) == before:
        g.expect(time.monotonic() < end, 'the capture that the hotkey started was not kept')
        time.sleep(1)

    g.break_here(dead_entry)
    g.expect_lab(WINDOW not in g.ask('titles'), 'a window of put.gd was open already')
    open_from_apps(g)
    back = opened(g, 20)
    g.frame('opened-again')
    with proves(g, KEY, 'put.gd in the list of apps brings the window back', 'opened-again.png'):
        g.expect(back, 'put.gd was opened from the apps again and its window did not come back')

    g.ask('launch_at_login')
    number = len(g.ask('processes'))
    g.click(WINDOW, 'Application menu', roles=MENU_BUTTON)
    time.sleep(1.5)
    shows(g, 'Quit put.gd', 'menu')
    g.break_here(hangs)
    g.key('up')         # its last row
    g.key('ret')
    left = all_gone(g)
    g.keep('quit', dict(before=number, after=left))
    with proves(g, KEY, 'Quit put.gd in the menu of its window ends it', 'quit.json'):
        g.expect(not left, 'after Quit this still runs: ' + named(left))

    g.break_here(hidden_entry)
    g.expect_lab(not g.sign_in_again(), 'put.gd ran between the two sessions')
    came = opened(g, 40)        # it waits 10 s for a tray first
    g.frame('after-login')
    with proves(g, KEY, 'with Launch at login on, its window comes up by itself after a login', 'after-login.png'):
        g.expect(came, 'after a login with Launch at login on, no window of put.gd came up')
    return ('On Fedora without the AppIndicator extension put.gd stayed on after its window was closed; the hotkey, the list of apps, Quit in the '
            "window's menu and Launch at login all worked.")
