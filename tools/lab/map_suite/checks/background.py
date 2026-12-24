"""put.gd after a login: its icon and no window. Where the desktop shows no icons, its window comes up by itself instead."""
import time

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import ready_to_use, start
from tools.lab.map_suite.checks.lifecycle import EVERY, came_up, hidden_entry
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.proof import proves

ACTION, WINDOW, SHOWN = 'cli.launcher-background', 'put.gd', 'login.json'
QUIET = 25              # seconds put.gd gets for a window that must not come; it waits ten for a tray
SOON, LATE = 8, 40      # what still is "after about ten seconds" in a virtual machine

# Whether the desktop has a place for icons, whether put.gd's is in it, and put.gd's programs: [name, seconds since the system started].
LOOK = r'''python3 - <<'MAP_LOOK'
import json, os, re, subprocess
from pathlib import Path
def bus(*words):
    said = subprocess.run(['busctl', '--user', '--json=short', '--timeout=5', *words], capture_output=True, text=True)
    return json.loads(said.stdout)['data'] if said.returncode == 0 and said.stdout.strip() else None
ours = {}
for entry in Path('/proc').glob('[0-9]*'):
    try:
        name = os.path.basename(os.readlink(entry / 'exe')).removesuffix(' (deleted)')
        if entry.stat().st_uid == os.getuid() and name.startswith('putgd'):
            ours[int(entry.name)] = [name, int((entry / 'stat').read_text().rpartition(')')[2].split()[19]) / os.sysconf('SC_CLK_TCK')]
    except OSError:
        pass
watcher = ['org.kde.StatusNotifierWatcher', '/StatusNotifierWatcher', 'org.kde.StatusNotifierWatcher']
owner = lambda service: (bus('call', 'org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetConnectionUnixProcessID', 's', service) or [0])[0]
icons = bus('get-property', *watcher, 'RegisteredStatusNotifierItems') or []
print(json.dumps(dict(tray=bus('get-property', *watcher, 'IsStatusNotifierHostRegistered') is True, now=float(open('/proc/uptime').read().split()[0]),
                      icon=any(owner(re.split('[/@]', name)[0]) in ours for name in icons), programs=sorted(ours.values(), key=lambda p: p[1]))))
MAP_LOOK'''

# When put.gd's two start-up files were written (y) and got their names (z), by the guest's clock.
FILES = '''date '+now %T.%N'
stat -c '%n written %y named %z' "$HOME/.config/autostart/"*putgd* "$HOME/.local/share/putgd/login/"*'''

# What a person does who wants no icons in the bar, and for Fedora what one does who wants them.
FEDORA = r'''python3 - <<'MAP_SET'
import ast, subprocess
key = ['org.gnome.shell', 'enabled-extensions']
now = ast.literal_eval(subprocess.check_output(['gsettings', 'get', *key], text=True).strip().removeprefix('@as '))
subprocess.check_call(['gsettings', 'set', *key, repr([*now, 'appindicatorsupport@rgcjonas.gmail.com'])])
MAP_SET'''
# Ubuntu's is on without standing in enabled-extensions, so only the desktop itself can switch it off.
GNOME = 'set -e; for one in $(gnome-extensions list --enabled | grep indicator); do gnome-extensions disable "$one"; done'
# Plasma goes on telling every program that it shows icons, so there the second half can't run (Kubuntu 26.04, 2026-12-24). It says so
# with the tray taken out of its panel, with Status Notifier Manager switched off in its settings as well, and after that service started
# anew with no program having told it that it shows icons. Should a later Plasma tell the truth, this is what a person does there.
PLASMA = '''busctl --user call org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell evaluateScript s \\
 "panels().forEach(p => p.widgets('org.kde.plasma.systemtray').forEach(w => w.remove()))" && sleep 12'''     # it saves its panel only after ten seconds
CINNAMON = r'''python3 - <<'MAP_SET'
import ast, subprocess
key = ['org.cinnamon', 'enabled-applets']
now = ast.literal_eval(subprocess.check_output(['gsettings', 'get', *key], text=True))
subprocess.check_call(['gsettings', 'set', *key, repr([one for one in now if ':xapp-status@' not in one and ':systray@' not in one])])
MAP_SET'''
BUDGIE = r'''python3 - <<'MAP_SET'
import ast, re, subprocess
root, part, trays, panels = '/com/solus-project/budgie-panel/', '', set(), {}
for line in subprocess.check_output(['dconf', 'dump', root], text=True).splitlines():
    if line.startswith('['):
        part = line.strip('[]')
    elif part.startswith('applets/') and re.match(r"name='.*[Tt]ray", line):
        trays.add(part.split('/', 1)[1].strip('{}'))
    elif part.startswith('panels/') and line.startswith('applets='):
        panels[part] = ast.literal_eval(line.partition('=')[2])
for part, applets in panels.items():
    subprocess.check_call(['dconf', 'write', root + part + '/applets', repr([one for one in applets if one.strip('{}') not in trays])])
MAP_SET'''
WAYBAR = r'''mkdir -p "$HOME/.config/waybar"
[ -e "$HOME/.config/waybar/config.jsonc" ] || cat /etc/xdg/waybar/config.jsonc > "$HOME/.config/waybar/config.jsonc"
sed -i --follow-symlinks -E 's/"tray"( *([],]|$))/"custom\/none"\1/' "$HOME/.config/waybar/config.jsonc"'''

OMARCHY = r'''python3 - <<'MAP_SET'
import json, os
from pathlib import Path
mine = Path.home() / '.config/omarchy/shell.json'
found = json.loads((mine if mine.exists() else Path(os.environ.get('OMARCHY_PATH', '/usr/share/omarchy'), 'config/omarchy/shell.json')).read_text())
layout = found['bar']['layout']
for side, parts in layout.items():
    if isinstance(parts, list):
        layout[side] = [part for part in parts if 'omarchy.tray' not in (part, isinstance(part, dict) and part.get('id'))]
mine.parent.mkdir(parents=True, exist_ok=True)
mine.write_text(json.dumps(found, indent=2))
MAP_SET'''


def icons_shown(g):
    """Fedora's GNOME shows no icons until its owner adds the extension for them; everywhere else they are there."""
    if g.desktop == 'fedora-gnome-wayland':
        g.ssh('sudo -n dnf --color=never install -y gnome-shell-extension-appindicator', 300)
        g.ssh(FEDORA)


def icons_gone(g):
    ways = {'gnome': GNOME, 'kde': PLASMA, 'cinnamon': CINNAMON, 'budgie': BUDGIE, 'nixos': WAYBAR, 'omarchy': OMARCHY}
    g.ssh(next(way for name, way in ways.items() if name in g.desktop))
    time.sleep(2)


def entry(g, change):
    g.ssh('sed -i -E %s "$HOME/.config/autostart/putgd.desktop"' % change)


def starts_at_login(g):
    """Once (Kubuntu, 2026-12-24) the start-up files were not there after 15 s, and nothing kept told why. Now the run keeps it."""
    try:
        g.ask('launch_at_login')
    except CouldntRun:
        g.ssh(FILES, check=False)
        g.keep('start-up', g.ask('call', method='diagnostics').get('loginStartup'))
        raise


def without_its_icon(g):
    """put.gd starts on a bus of its own, so the desktop never hears of its icon."""
    entry(g, "'s/^Exec=/Exec=dbus-run-session -- /'")


def with_a_window(g):
    """The login starts put.gd as a click on it does."""
    entry(g, "'s/^(Exec=.*) --background/\\1/'")


def stays_silent(g):
    """put.gd is told that somebody else started it, so it doesn't open its window for a missing tray."""
    entry(g, "'s/^Exec=/Exec=env PUTGD_STARTED_FOR_UPLOAD=1 /'")


def looked(g):
    """What LOOK says, with put.gd's windows, and how long put.gd runs. The windows first: one that is there has its program running.

    A window that opened before anybody asked for windows may be missing in their list (Mint, 2026-12-24); its program never is."""
    windows, seen = g.ask('titles'), g.json(LOOK)
    first = next((at for name, at in seen['programs'] if name == 'putgd'), None)
    return dict(seen, runs=round(seen.pop('now') - first, 1) if first else None, windows=windows,
                window_after=next((round(at - first, 1) for name, at in seen['programs'] if first and name == 'putgd-ui'), None))


@guest_check('background.start', packages=EVERY, timeout=1500, red=(hidden_entry, without_its_icon, with_a_window, stays_silent),
             interactions=('cli.launcher-background',), checks=())
def after_login(g):
    """A restart of the guest is the login here: every desktop signs in by itself then."""
    ready_to_use(g)
    start(g)
    icons_shown(g)
    starts_at_login(g)
    g.ask('quit')
    g.break_here(hidden_entry, without_its_icon, with_a_window)
    g.reboot()
    running = g.ask('processes', wait=30)
    if running:
        came_up(g)
        while (seen := looked(g))['runs'] and seen['runs'] < QUIET:
            time.sleep(2)
    else:
        seen = looked(g)
    g.keep('login', dict(seen, processes=running))
    g.frame('after-login')
    g.expect_lab(seen['tray'], 'this desktop shows no icons')
    with proves(g, ACTION, 'after a login put.gd runs by itself', SHOWN):
        g.expect(running and seen['runs'], 'put.gd did not start at login')
    with proves(g, ACTION, 'after a login its icon is in the bar', 'after-login.png'):
        g.expect(seen['icon'], 'put.gd started at login and its icon is not in the bar')
    with proves(g, ACTION, 'after a login it shows no window', 'after-login.png'):
        g.expect(not seen['windows'] and seen['window_after'] is None, 'put.gd started at login and opened ' + (', '.join(seen['windows']) or 'a window'))

    icons_gone(g)
    g.break_here(stays_silent)
    g.reboot()
    g.expect(g.ask('processes', wait=30), 'put.gd did not start at the second login')
    came_up(g)
    while WINDOW not in (seen := looked(g))['windows'] and (seen['runs'] or LATE) < LATE:
        time.sleep(1)
    g.keep('no-tray', seen)
    g.frame('no-tray')
    g.expect_lab(not seen['tray'], 'the desktop still shows icons')
    with proves(g, ACTION, 'where the desktop shows no icons its window comes up by itself after about ten seconds', 'no-tray.png'):
        g.expect_lab(WINDOW in seen['windows'] or seen['window_after'] is None, "the program of put.gd's window runs, and nothing tells whether the window is there")
        g.expect(WINDOW in seen['windows'], 'the desktop shows no icons, and no window of put.gd came up')
        g.expect(SOON <= (seen['window_after'] or 0) <= LATE, 'its window came %s s after its start' % seen['window_after'])
    return ('After a login put.gd ran with its icon in the bar and no window; without a place for icons its window came up by itself, %.0f s after the start.'
            % seen['window_after'])
