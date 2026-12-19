#!/usr/bin/env python3
"""Show every Tier 1 guest on the workstation display wall, and take it off again at retirement.

  wall_registrar.py run          poll the builders and reconcile, forever (the user service)
  wall_registrar.py once         one poll and reconcile, then exit
  wall_registrar.py install      copy this file to a stable path and enable the user service

Runs on the workstation. Builders cannot SSH to the workstation, so the workstation polls them:
one pinned BatchMode ssh per builder per poll lists the running QEMU processes whose run
directory is a Tier 1 controller run (``~/nd/work/lab-runs/n<8 hex>``) and their loopback VNC
ports. For each guest head the registrar keeps one ``putgd-vm-t1-<host>-<remote port>`` tunnel
unit and one view-only ``Tier1 <Desktop> <host>`` entry in the wall's remote-displays.json.

The tunnel and the tile belong to the builder's VNC port, not to a run. When the next row on
the same builder boots on the same port, the tile keeps its workstation port and takes the new
desktop's name. A slot that is missing from two polls in a row (guest gone, or the builder did
not answer) is retired: its unit is stopped and only its entry is removed. Entries and units
the registrar did not create are never touched; it remembers what it created in its state file.
"""
import argparse
import fcntl
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

CHECKOUT = Path('/home/patrick/work/put.gd')
REMOTES = CHECKOUT/'tools/qemu-grid/remote-displays.json'
PINS = CHECKOUT/'work/remote-builders'
KEY = Path('/home/patrick/.ssh/awskey_110724')
STATE = Path.home()/'.local/state/putgd-wall-registrar/state.json'
INSTALL_DIR = Path.home()/'.local/lib/putgd-wall-registrar'
UNIT_FILE = Path.home()/'.config/systemd/user/putgd-wall-registrar.service'
HOSTS = {'aurora-amd': '192.168.68.71', 'f44': '192.168.68.70', 'd69': '192.168.68.69',
         'k72': '192.168.68.72', 'm74': '192.168.68.74', 'nixos66': '192.168.68.66'}
PHYSICAL_PORTS = frozenset({5966, 5970, 5972, 5974, 5976, 5979})
PORTS = range(5980, 6060)
POLL_SECONDS = 30
MISSES_TO_RETIRE = 2
NAME_PREFIX = 'Tier1 '
UNIT_PREFIX = 'putgd-vm-t1-'
# Tier 1 controller runs only (nightly_desktops.py names them n + 8 hex digits).
TIER1_RUN = re.compile(r'/nd/work/lab-runs/n[0-9a-f]{8}$')
DESKTOPS = {
    'aurora-kde-wayland': 'Aurora KDE', 'cinnamon-x11': 'Cinnamon', 'cinnamon-x11-appimage': 'Cinnamon',
    'cinnamon-x11-dual': 'Cinnamon', 'fedora44-budgie': 'Budgie', 'fedora45-budgie': 'Budgie',
    'fedora-gnome-wayland': 'Fedora GNOME', 'gnome-wayland': 'Ubuntu GNOME',
    'gnome-wayland-appimage': 'Ubuntu GNOME', 'kde-wayland': 'Kubuntu KDE', 'neon-kde-wayland': 'KDE neon',
    'nixos-hyprland': 'NixOS Hyprland', 'omarchy-hyprland': 'Omarchy', 'ubuntu-budgie-2404': 'Budgie', 'ubuntu-budgie-2604': 'Budgie',
}

# Runs on the builder: list live QEMU guests with their run directory, profile and VNC heads.
PROBE = r'''
import json, os, re
found = []
for pid in os.listdir('/proc'):
    if not pid.isdigit():
        continue
    try:
        if not open('/proc/%s/comm' % pid).read().lstrip('.').startswith('qemu-system'):
            continue
        args = open('/proc/%s/cmdline' % pid, 'rb').read().decode('utf-8', 'replace').split('\0')
    except OSError:
        continue
    run, heads = None, []
    for flag, value in zip(args, args[1:]):
        if flag == '-pidfile':
            run = os.path.dirname(value)
        elif flag == '-vnc':
            m = re.match(r'127\.0\.0\.1:(\d+)(?:,.*\bhead=(\d+))?', value)
            if m:
                heads.append({'head': int(m.group(2) or 0), 'port': 5900 + int(m.group(1))})
    if not run or not heads:
        continue
    try:
        profile = json.load(open(os.path.join(run, 'state.json'))).get('profile')
    except (OSError, ValueError):
        profile = None
    found.append({'pid': int(pid), 'run': run, 'profile': profile, 'heads': heads})
print(json.dumps(found))
'''


def log(*parts):
    print(time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()), *parts, flush=True)


def ssh_command(host):
    return ['/usr/bin/ssh', '-i', str(KEY), '-o', 'IdentitiesOnly=yes', '-o', 'BatchMode=yes',
            '-o', 'StrictHostKeyChecking=yes', '-o', f'UserKnownHostsFile={PINS/host/"known_hosts"}']


def probe(host, timeout=25):
    """The builder's live guests as a list, or None when it did not answer."""
    command = ssh_command(host) + ['-n', '-o', 'ConnectTimeout=8', f'patrick@{HOSTS[host]}',
                                   'python3 -c ' + shlex.quote(PROBE)]
    try:
        result = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                                timeout=timeout)
        if result.returncode:
            log(host, 'probe failed', result.returncode, result.stderr.strip()[-200:])
            return None
        return json.loads(result.stdout)
    except (subprocess.TimeoutExpired, ValueError) as error:
        log(host, 'probe failed', type(error).__name__)
        return None


def desktop_name(profile):
    if profile in DESKTOPS:
        return DESKTOPS[profile]
    return re.sub(r'[^\w .-]', '_', profile or 'guest')[:40]


def observed_slots(host, guests):
    """Tier 1 guest heads on one builder, keyed by "<host>:<remote port>"."""
    slots = {}
    for guest in guests:
        if not TIER1_RUN.search(guest['run']):
            continue
        run = os.path.basename(guest['run'])
        name = f'{NAME_PREFIX}{desktop_name(guest["profile"])} {host}'
        multi = len(guest['heads']) > 1
        for head in guest['heads']:
            slots[f'{host}:{head["port"]}'] = {
                'host': host, 'remote': head['port'], 'run': run, 'name': name,
                'group': f't1-{host}-{run}' if multi else None, 'head': head['head'] if multi else None}
    return slots


def reconcile(state, observations, port_free):
    """Pure reconcile step.

    state: {"slots": {key: slot}} where a slot also has "local", "unit" and "misses".
    observations: {host: list of probe guests, or None when the builder did not answer}.
    port_free: callable(port) -> bool for a workstation port not otherwise in use.
    Returns (new_state, actions) with actions ("start", slot) and ("stop", slot).
    """
    slots = {k: dict(v) for k, v in state.get('slots', {}).items()}
    actions = []
    seen = {}
    for host, guests in observations.items():
        if guests is not None:
            seen.update(observed_slots(host, guests))
    answered = {host for host, guests in observations.items() if guests is not None}
    for key, slot in list(slots.items()):
        if key in seen:
            continue
        if slot['host'] not in observations:
            continue  # not polled this round: no evidence either way
        slot['misses'] = slot.get('misses', 0) + 1
        if slot['misses'] >= MISSES_TO_RETIRE:
            actions.append(('stop', slot))
            del slots[key]
        log(slot['host'], 'missed' if key in slots else 'retired', slot['name'], slot['local'],
            '' if slot['host'] in answered else '(no answer)')
    taken = {slot['local'] for slot in slots.values()}
    for key, view in sorted(seen.items()):
        slot = slots.get(key)
        if slot is None:
            local = next((p for p in PORTS if p not in PHYSICAL_PORTS and p not in taken and port_free(p)), None)
            if local is None:
                log(view['host'], 'no free workstation port for', view['name'])
                continue
            taken.add(local)
            slot = dict(view, local=local, unit=f'{UNIT_PREFIX}{view["host"]}-{view["remote"]}', misses=0)
            slots[key] = slot
            actions.append(('start', slot))
            log(view['host'], 'added', slot['name'], local, '->', view['remote'], view['run'])
        else:
            if slot['name'] != view['name'] or slot['run'] != view['run']:
                log(view['host'], 'renamed', slot['name'], '->', view['name'], view['run'])
            slot.update(view, misses=0)
    return {'slots': slots}, actions


def entries(state):
    result = []
    for slot in sorted(state['slots'].values(), key=lambda s: s['local']):
        entry = {'name': slot['name'], 'port': slot['local'], 'type': 'vm', 'hostIp': HOSTS[slot['host']]}
        if slot.get('group'):
            entry.update(group=slot['group'], head=slot['head'])
        result.append(entry)
    return result


def merge_entries(current, owned_before, owned_now):
    """Replace only the entries this registrar created; keep everyone else's in place."""
    mine = {(e['name'], e['port']) for e in owned_before}
    kept = [e for e in current if not (isinstance(e, dict) and (e.get('name'), e.get('port')) in mine)]
    return kept + owned_now


class wall_lock:
    """The wall file's lock, which hand edits and other sessions take too."""
    def __init__(self, path):
        self.path = Path(str(path) + '.lock')

    def __enter__(self):
        self.file = open(self.path, 'a')
        fcntl.flock(self.file, fcntl.LOCK_EX)

    def __exit__(self, *_):
        self.file.close()


def write_remotes(path, owned_before, owned_now):
    with wall_lock(path):
        return write_remotes_locked(path, owned_before, owned_now)


def write_remotes_locked(path, owned_before, owned_now):
    current = json.loads(path.read_text())
    if not isinstance(current, list):
        raise ValueError(f'{path} is not a JSON array')
    merged = merge_entries(current, owned_before, owned_now)
    if merged == current:
        return False
    fd, tmp = tempfile.mkstemp(dir=path.parent, prefix='.remote-displays.', suffix='.tmp')
    try:
        with os.fdopen(fd, 'w') as out:
            json.dump(merged, out, indent=2)
            out.write('\n')
        os.chmod(tmp, path.stat().st_mode & 0o777)
        os.replace(tmp, path)
    except BaseException:
        Path(tmp).unlink(missing_ok=True)
        raise
    return True


def port_free(port):
    """Nothing listens on the workstation's loopback port (somebody else's tunnel, say)."""
    with socket.socket() as s:
        try:
            s.bind(('127.0.0.1', port))
        except OSError:
            return False
    return port not in json_ports()


def json_ports():
    try:
        return {e.get('port') for e in json.loads(REMOTES.read_text()) if isinstance(e, dict)}
    except (OSError, ValueError):
        return set()


def systemctl(*args):
    return subprocess.run(['systemctl', '--user', *args], stdin=subprocess.DEVNULL,
                          capture_output=True, text=True)


def tunnel_command(slot):
    return ['systemd-run', '--user', f'--unit={slot["unit"]}', '--collect', '--property=Type=exec',
            '--property=Restart=on-failure', '--property=RestartSec=3s',
            f'--description=put.gd wall tunnel for {slot["name"]} ({slot["host"]}:{slot["remote"]})',
            *ssh_command(slot['host']), '-NT', '-o', 'ExitOnForwardFailure=yes',
            '-o', 'ServerAliveInterval=30', '-o', 'ServerAliveCountMax=3',
            '-L', f'127.0.0.1:{slot["local"]}:127.0.0.1:{slot["remote"]}', f'patrick@{HOSTS[slot["host"]]}']


def ensure_tunnel(slot):
    state = systemctl('is-active', slot['unit'] + '.service').stdout.strip()
    if state in ('active', 'activating', 'reloading'):
        return
    systemctl('reset-failed', slot['unit'] + '.service')
    result = subprocess.run(tunnel_command(slot), stdin=subprocess.DEVNULL, capture_output=True, text=True)
    log(slot['host'], 'tunnel', slot['unit'], 'started' if result.returncode == 0 else
        'failed: ' + result.stderr.strip()[-200:])


def stop_unit(unit):
    """Stop one of the registrar's own tunnel units; True once it is no longer running."""
    if not unit.startswith(UNIT_PREFIX):
        raise ValueError('refusing to stop a unit this registrar does not own: ' + unit)
    systemctl('stop', unit + '.service')
    systemctl('reset-failed', unit + '.service')
    # Only a definite answer counts: a failed query keeps the unit owned and retried.
    stopped = systemctl('is-active', unit + '.service').stdout.strip() in ('inactive', 'failed')
    log('tunnel', unit, 'stopped' if stopped else 'still running; retrying next poll')
    return stopped


def load_state():
    try:
        return json.loads(STATE.read_text())
    except FileNotFoundError:
        return {'slots': {}}


def save_state(state):
    STATE.parent.mkdir(parents=True, exist_ok=True)
    tmp = STATE.with_suffix('.tmp')
    tmp.write_text(json.dumps(state, indent=2) + '\n')
    os.replace(tmp, STATE)


def release_taken_ports(state, written):
    """Give up a slot whose workstation port another writer's entry now uses (after a crash
    between saving the slot and publishing it); the guest gets a fresh port on this poll.
    Entries an earlier, unfinished write may have left on the wall (`written`) stay ours."""
    mine = {(e['name'], e['port']) for e in written}
    try:
        foreign = {e.get('port') for e in json.loads(REMOTES.read_text())
                   if isinstance(e, dict) and (e.get('name'), e.get('port')) not in mine}
    except (OSError, ValueError):
        return state
    slots = {k: v for k, v in state.get('slots', {}).items() if v['local'] not in foreign}
    dropped = [v['unit'] for k, v in state.get('slots', {}).items() if k not in slots]
    for unit in dropped:
        log('tunnel', unit, 'port taken by another entry; reallocating')
    return dict(state, slots=slots, retiring=sorted(set(state.get('retiring', []) + dropped)))


def poll_once(hosts):
    with ThreadPoolExecutor(len(hosts)) as pool:
        observations = dict(zip(hosts, pool.map(probe, hosts)))
    # Allocate ports and publish under the wall file's lock, so no other writer takes a port in between.
    with wall_lock(REMOTES):
        before = load_state()
        written = before.get('owned', []) + before.get('pending', [])
        before = release_taken_ports(before, written)
        after, actions = reconcile(before, observations, port_free)
        now = entries(after)
        retiring = sorted(set(before.get('retiring', []) + [slot['unit'] for verb, slot in actions if verb == 'stop']))
        # Record ownership before starting units or writing the wall, so a crash orphans nothing.
        save_state(dict(after, owned=now, pending=written, retiring=retiring))
        retiring = [unit for unit in retiring if not stop_unit(unit)]
        for slot in after['slots'].values():
            if slot['unit'] not in retiring:  # a returning guest waits until its old unit has stopped
                ensure_tunnel(slot)
        save_state(dict(after, owned=now, pending=written, retiring=retiring))
        if write_remotes_locked(REMOTES, written + now, now):
            log('wall entries now', [e['name'] + ' ' + str(e['port']) for e in now])
        save_state(dict(after, owned=now, retiring=retiring))


def install():
    INSTALL_DIR.mkdir(parents=True, exist_ok=True)
    target = INSTALL_DIR/'wall_registrar.py'
    tmp = target.with_suffix('.tmp')
    shutil.copyfile(__file__, tmp)
    os.replace(tmp, target)
    UNIT_FILE.parent.mkdir(parents=True, exist_ok=True)
    UNIT_FILE.write_text(f'''[Unit]
Description=put.gd display wall registrar for Tier 1 guests (docs/lab/remote-vm-displays.md)
After=putgd-display-wall.service

[Service]
ExecStart=/usr/bin/python3 {target} run
Restart=on-failure
RestartSec=10

[Install]
WantedBy=default.target
''')
    for args in (('daemon-reload',), ('enable', UNIT_FILE.name), ('restart', UNIT_FILE.name)):
        result = systemctl(*args)
        if result.returncode:
            sys.exit(f'systemctl --user {" ".join(args)} failed: {result.stderr.strip()}')
    print(f'installed {target}; unit {UNIT_FILE} enabled and restarted')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('mode', choices=('run', 'once', 'install'))
    parser.add_argument('--host', action='append', choices=sorted(HOSTS), help='poll only these builders')
    args = parser.parse_args(argv)
    if args.mode == 'install':
        return install()
    STATE.parent.mkdir(parents=True, exist_ok=True)
    with open(STATE.parent/'registrar.lock', 'a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            sys.exit('another wall registrar is running')
        hosts = args.host or sorted(HOSTS)
        while True:
            started = time.monotonic()
            try:
                poll_once(hosts)
            except Exception as error:  # keep the service alive through a bad poll
                log('poll failed:', type(error).__name__, error)
                if args.mode == 'once':
                    raise
            if args.mode == 'once':
                return 0
            time.sleep(max(1.0, POLL_SECONDS - (time.monotonic() - started)))


if __name__ == '__main__':
    sys.exit(main())
