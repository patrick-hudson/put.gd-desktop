"""Settings on a Wayland desktop that lets no app register hotkeys: Sway, installed into the guest and signed in to there."""
import re
import time

from tools.lab.map_suite.app import NETWORK, program, ready_to_use
from tools.lab.map_suite.checks.updates import reads, shows
from tools.lab.map_suite.guest import LOG_OUT, guest_check
from tools.lab.map_suite.proof import proves

NO_HOTKEYS = ("This desktop doesn't let apps register hotkeys. Uploads still work from this window and the tray. "
              'Your saved keys are kept for sessions that support them.')
SOCKET = 'export SWAYSOCK="$(ls -t "$XDG_RUNTIME_DIR"/sway-ipc.*.sock 2>/dev/null | head -1)"\n'
# What a login screen gives the desktop that it starts, and a drawing method for a graphics card without 3D.
SESSION = dict(XDG_SESSION_TYPE='wayland', XDG_SESSION_DESKTOP='sway', XDG_CURRENT_DESKTOP='sway', WLR_RENDERER='pixman')
CONSOLE = 8


def install_sway(g):
    code, output = g.ssh('export DEBIAN_FRONTEND=noninteractive\nsudo -n apt-get update >/dev/null\n'
                         'sudo -n apt-get install -y --no-install-recommends sway', 600, check=False)
    g.expect_lab(not code, 'the package servers could not be reached' if NETWORK.search(output) else 'Sway could not be installed')


def sign_in_to_sway(g):
    """Log out of the guest's own desktop, and start Sway as a real session on a console of its own."""
    shell, leave, _ = LOG_OUT[next(k for k in LOG_OUT if k in g.desktop)]
    g.ssh(leave)
    end = time.monotonic() + 60
    while g.ssh('pgrep -u "$(id -u)" -x %s; true' % shell).strip():
        g.expect_lab(time.monotonic() < end, 'the desktop did not end its session')
        time.sleep(1)
    user = g.ssh('id -un').strip()
    g.expect_lab(re.fullmatch(r'[a-z][a-z0-9_-]*', user), 'the account has an unexpected name')
    g.root('systemctl stop display-manager.service; systemd-run --quiet --collect --unit=map-sway -p User=%s -p PAMName=login -p TTYPath=/dev/tty%d '
           '-p TTYReset=yes -p StandardInput=tty -p StandardOutput=journal -p StandardError=journal %s /usr/bin/sway && chvt %d'
           % (user, CONSOLE, ' '.join('--setenv=%s=%s' % pair for pair in SESSION.items()), CONSOLE))
    end = time.monotonic() + 60
    while g.ssh(SOCKET + 'swaymsg -r -t get_outputs | grep -c \'"active": true\'', check=False)[0]:
        g.expect_lab(time.monotonic() < end, 'Sway did not start')
        time.sleep(1)
    time.sleep(2)


def start_in_sway(g, name):
    """Start put.gd from Sway itself, so that it has Sway's surroundings and not those of the desktop before."""
    g.expect_lab(not g.ask('processes'), 'put.gd is running already')
    g.ssh(SOCKET + 'swaymsg exec "env PUTGD_VERSION_COUNT=0 XDG_CURRENT_DESKTOP=%s %s"' % (name, program(g)))
    g.ask('ready', seconds=60)


def taken_for_gnome(g):
    """put.gd takes the desktop for GNOME, and gives the advice for that one."""
    g.desktop_name = 'GNOME'


@guest_check('shortcuts.no-support', packages=('deb',), desktops=('kubuntu-kde-wayland', 'ubuntu-gnome-wayland'), timeout=1200, red=taken_for_gnome,
             interactions=('shortcuts-page.unsupported-desktop',), checks=())
def no_support(g):
    ready_to_use(g)
    install_sway(g)
    sign_in_to_sway(g)
    g.desktop_name = 'sway'
    g.break_here()
    start_in_sway(g, g.desktop_name)
    g.ask('call', method='ui.settingsPage', params=dict(action='show', page='Shortcuts'))
    time.sleep(3)
    # What put.gd itself says of captures here is kept beside the picture.
    source = g.ask('call', method='capabilities')['source']
    g.keep('source', dict(adapter=source.get('adapter'), shortcuts=source.get('shortcuts'), capture=source.get('capture')))
    with proves(g, 'shortcuts-page.unsupported-desktop', "Settings says that this desktop doesn't let apps register hotkeys, and offers no second try",
                'sway.png'):
        text = shows(g, NO_HOTKEYS, 'sway')
        g.expect(not re.search(r'\bcaptures\s+and\s+uploads\b', text, re.I), 'Settings says captures still work on Sway')
        # After the change of desktops the service for screen readers no longer lists put.gd, so the buttons are read from the picture too.
        g.expect_lab(reads('Not set', text), 'the buttons of Settings can not be read in the picture')
        g.expect(not reads('Check again', text), 'Settings offers Check again, which can not help here')
    return 'on Sway, Settings says that the desktop lets no app register hotkeys and that saved keys are kept, and offers no second try'
