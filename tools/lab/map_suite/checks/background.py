"""put.gd after a login: its icon and no window. Where the desktop shows no icons, its window comes up by itself instead."""
import time

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import ready_to_use, start
from tools.lab.map_suite.checks.lifecycle import EVERY, came_up, hidden_entry
from tools.lab.map_suite.guest import NotHere, guest_check
from tools.lab.map_suite.proof import proves

ACTION, WINDOW, SHOWN = 'cli.launcher-background', 'put.gd', 'login.json'
# All in seconds after put.gd was ready, as its log says: only then does it begin to wait ten seconds for a tray.
QUIET = 25              # what it gets for a window that must not come
SOON, LATE = 8, 20      # what still is "after about ten seconds" in a virtual machine
PROMPT = 10             # it is ready at most so long after its start; anything else is a clock that was set in between
LONG = 120              # after its start: by then it was ready, or its log never says so

# These tell every program that they show icons, even without the tray, so nobody can get there what the second half is about. The first
# half alone passes there, by the Sr Manager's word of 2026-12-24, and the result says so. agreed.json has the same sentence for the page.
# On any other desktop that goes on showing icons the check couldn't run. Each run asks anew: one that says no gets the second half too.
ALWAYS_ICONS = {'kubuntu-kde-wayland': 'Plasma', 'debian-kde-wayland': 'Plasma', 'aurora-kde-wayland': 'Plasma', 'fedora-budgie-wayland': 'Budgie'}
CANT_OCCUR = "What happens on a desktop without icons can't occur here: %s tells every program that it shows icons, even with the tray taken out of the bar."

# Whether the desktop has a place for icons, whether put.gd's is in it, put.gd's programs: [name, seconds since the system started], and
# when the one that runs was ready, by the same clock. SILENT names the questions that got no answer: that is neither yes nor no.
# CLOCK is the time of day less the time since the system started: it stays the same unless somebody sets the clock.
LOOK = r'''python3 - <<'MAP_LOOK'
import datetime, json, os, re, subprocess, time
from pathlib import Path
silent = []
def bus(*words):
    said = subprocess.run(['busctl', '--user', '--json=short', '--timeout=5', *words], capture_output=True, text=True)
    if said.returncode == 0 and said.stdout.strip():
        return json.loads(said.stdout)['data']
    silent.append(' '.join([*words[-2:], said.stderr.strip()]))
def desk(method, name):
    return (bus('call', 'org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', method, 's', name) or [None])[0]
ours = {}
for entry in Path('/proc').glob('[0-9]*'):
    try:
        name = os.path.basename(os.readlink(entry / 'exe')).removesuffix(' (deleted)')
        if entry.stat().st_uid == os.getuid() and name.startswith('putgd'):
            ours[int(entry.name)] = [name, int((entry / 'stat').read_text().rpartition(')')[2].split()[19]) / os.sysconf('SC_CLK_TCK')]
    except OSError:
        pass
watcher = ['org.kde.StatusNotifierWatcher', '/StatusNotifierWatcher', 'org.kde.StatusNotifierWatcher']
there = desk('NameHasOwner', watcher[0])
icons = there and bus('get-property', *watcher, 'RegisteredStatusNotifierItems') or []
owners = [desk('GetConnectionUnixProcessID', name) for name in (re.split('[/@]', icon)[0] for icon in icons) if name and desk('NameHasOwner', name)]
uptime = lambda: float(open('/proc/uptime').read().split()[0])
clock, ready = min(-uptime() + time.time() for _ in range(5)), None
now = uptime()
for log in sorted(Path(os.environ.get('XDG_STATE_HOME') or Path.home() / '.local/state', 'putgd/logs').glob('putgd-*.jsonl')):
    for line in log.read_text(errors='replace').splitlines():
        if '"Resident started"' in line and line.endswith('}'):
            said = json.loads(line)
            name, start = ours.get(said['pid'], ['', 0])
            at = datetime.datetime.fromisoformat(said['time'].replace('Z', '+00:00')).timestamp() - clock
            if said['message'] == 'Resident started' and name == 'putgd' and start - .5 <= at <= now + .5:     # not of an earlier one with its number
                ready = at
print(json.dumps(dict(tray=bool(there and bus('get-property', *watcher, 'IsStatusNotifierHostRegistered')), icon=any(one in ours for one in owners),
                      silent=silent, now=now, clock=clock, ready=ready, programs=sorted(ours.values(), key=lambda p: p[1]))))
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


def said_by_put_gd(g):
    """Its diagnostics as its windows get them: what the method diagnostics answers leaves out its windows and the start-up files."""
    return g.ask('call', method='ui.snapshot')['diagnostics']


def starts_at_login(g):
    """Once (Kubuntu, 2026-12-24) the start-up files were not there after 15 s, and nothing kept told why. Now the run keeps it."""
    try:
        g.ask('launch_at_login')
    except CouldntRun:
        g.ssh(FILES, check=False)
        g.keep('start-up', said_by_put_gd(g).get('loginStartup'))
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


def looked(g, before=None):
    """What LOOK says, with put.gd's windows, now and in any look since BEFORE, and how long put.gd runs and is ready.

    The windows first: one that is there has its program running. A window that opened before anybody asked for windows may be
    missing in their list (Mint, 2026-12-24); its program never is."""
    ever, window_at, ready = (set(before['ever']), before['window_at'], before['ready_at']) if before else (set(), None, None)
    for _ in range(3):
        windows, seen = g.ask('titles'), g.json(LOOK)
        ever |= set(windows)
        window_at = min((at for at in (window_at, *(at for name, at in seen['programs'] if name == 'putgd-ui')) if at is not None), default=None)
        if not seen['silent']:
            break
        time.sleep(2)
    now, found, first = seen.pop('now'), seen.pop('ready'), next((at for name, at in seen['programs'] if name == 'putgd'), None)
    ready = found if ready is None else ready       # the first look that has it counts: a clock that is set later would move it
    clocks = [*(before['clocks'] if before else ()), seen.pop('clock')]
    return dict(seen, windows=windows, ever=sorted(ever), window_at=window_at, ready_at=ready, clocks=[min(clocks), max(clocks)],
                runs=None if first is None else round(now - first, 1), prompt=None if None in (ready, first) else ready - first <= PROMPT,
                ready=None if ready is None else round(now - ready, 1),
                window_after=None if None in (ready, window_at) else round(window_at - ready, 1))


def watched(g, enough):
    """Look until ENOUGH says so of what was seen, or put.gd has ended, or its log never says that it was ready. Then ask put.gd itself
    about the program of its windows: it knows one that came and went where nobody looked."""
    seen = looked(g)
    while seen['runs'] is not None and not enough(seen) and (seen['ready'] is not None or seen['runs'] < LONG):
        time.sleep(1)
        seen = looked(g, seen)
    if seen['runs'] is not None:
        came_up(g)
        seen['ui'] = said_by_put_gd(g)['ui']
    return seen


def can_tell(g, seen):
    g.expect_lab(not seen['silent'], 'the desktop did not answer: %s' % '; '.join(seen['silent']))
    g.expect_lab(seen['ready'] is not None, 'the log of put.gd does not say when it was ready')
    g.expect_lab(seen['prompt'] and seen['clocks'][1] - seen['clocks'][0] <= .5, "the guest's clock was set while put.gd started or was watched")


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
    seen = watched(g, lambda seen: (seen['ready'] or 0) >= QUIET)
    g.keep('login', dict(seen, processes=running))
    g.frame('after-login')
    with proves(g, ACTION, 'after a login put.gd runs by itself', SHOWN):
        g.expect(running and seen['runs'] is not None, 'put.gd did not start at login')
    can_tell(g, seen)
    g.expect_lab(seen['tray'], 'this desktop shows no icons')
    with proves(g, ACTION, 'after a login its icon is in the bar', 'after-login.png'):
        g.expect(seen['icon'], 'put.gd started at login and its icon is not in the bar')
    with proves(g, ACTION, 'after a login it shows no window', 'after-login.png'):
        g.expect(not seen['ever'] and seen['window_at'] is None and not seen['ui']['pid'] and not seen['ui']['lastExit'],
                 'put.gd started at login and opened ' + (', '.join(seen['ever']) or 'a window'))

    icons_gone(g)
    g.break_here(stays_silent)
    g.reboot()
    g.expect(g.ask('processes', wait=30), 'put.gd did not start at the second login')
    came_up(g)
    seen = watched(g, lambda seen: seen['ready'] is not None and (WINDOW in seen['windows'] or seen['ready'] >= LATE + 5))
    g.keep('no-tray', seen)
    g.frame('no-tray')
    g.expect(seen['runs'] is not None, 'put.gd ended after the second login')
    can_tell(g, seen)
    if seen['tray'] and g.desktop in ALWAYS_ICONS:
        why = CANT_OCCUR % ALWAYS_ICONS[g.desktop]
        if g.red is stays_silent:       # any other break should have been noticed by now, and passes here if it wasn't
            raise NotHere(why)
        return 'After a login put.gd ran with its icon in the bar and no window. ' + why
    g.expect_lab(not seen['tray'], 'the desktop still shows icons')
    with proves(g, ACTION, 'where the desktop shows no icons its window comes up by itself after about ten seconds', 'no-tray.png'):
        g.expect(not seen['ui']['lastExit'], 'a window of put.gd came and went')
        g.expect_lab(seen['windows'] or seen['window_at'] is None, "the program of put.gd's window runs, and nothing tells whether the window is there")
        g.expect(WINDOW in seen['windows'], 'the desktop shows no icons, and no window of put.gd came up')
        g.expect(seen['window_after'] is not None and SOON <= seen['window_after'] <= LATE, 'its window came %s s after put.gd was ready' % seen['window_after'])
    return ('After a login put.gd ran with its icon in the bar and no window; without a place for icons its window came up by itself, %.0f s after put.gd was ready.'
            % seen['window_after'])
