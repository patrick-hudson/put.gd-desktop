#!/usr/bin/env python3
"""Tier 1's two-minute recording on a builder's own desktop.

  nightly_own_desktop.py TAG HOST CATALOG RESULT

Tier 1's other checks run in virtual machines and record for a few seconds. A real desktop's picture has stopped only after
8 to 169 seconds, while the sound went on (#3745). So nightly_desktops.py starts this on every builder once its virtual
machines are done: one run of the map suite's recording_long.whole_monitor, from the release's AppImage, under the
desktop's lock. CATALOG is the folder with the release's UI catalog that Tier 1 has fetched. RESULT gets one JSON object: status (green, red or not_run), assertion, seconds and the suite's run folder.

It runs once. The picture stops by chance, so a second try would hide what the first one found. Only the check itself makes
it red; whatever keeps it from running leaves it not run.

It works in BASE, where nobody else writes, and clears that up as a round of the map does: a build takes 650 MB every night.
"""
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab import desktop_lock  # noqa: E402
from tools.lab.map_suite import guard  # noqa: E402

RECIPE = 'recording_long.whole_monitor'
BASE = Path.home().resolve()/'work/map-suite/tier1'
OURS = {guard.TIER1_VARIABLE: '1', 'PUTGD_MAP_SUITE_BASE': str(BASE)}
SECONDS = 1800        # about five minutes, and up to twenty in which a busy machine calms down
GRACE = 300           # to give the desktop back after a stop
WAIT_LOCK = 600       # somebody else may still be on the desktop
# As in putgd-map-round.service: Plasma imports its session into the user manager, and the suite finds the desktop itself.
SESSION = ('DISPLAY WAYLAND_DISPLAY XAUTHORITY XDG_SESSION_TYPE XDG_SESSION_DESKTOP XDG_SESSION_CLASS XDG_SESSION_ID '
           'XDG_SESSION_PATH XDG_CURRENT_DESKTOP DESKTOP_SESSION KDE_FULL_SESSION KDE_SESSION_UID KDE_SESSION_VERSION '
           'SESSION_MANAGER ICEAUTHORITY')


def suite_command(tag, desktop, catalog):
    return [sys.executable, str(ROOT/'tools/lab/map_suite/suite.py'), 'run', tag, '--desktop', desktop,
            '--package', 'appimage', '--recipes', RECIPE, '--catalog', catalog, '--wait-lock', str(WAIT_LOCK)]


def at_normal_priority(command, unit, seconds):
    """COMMAND as a unit of the user manager. d69's controller is under nice, which a process can't leave by itself, and
    put.gd would run lower than it does for a person."""
    return ['systemd-run', '--user', '--wait', '--pipe', '--collect', '--quiet', '--unit', unit,
            '-p', 'WorkingDirectory='+str(ROOT), '-p', 'UnsetEnvironment='+SESSION, '-p', 'UMask=0077',
            '-p', 'KillMode=mixed', '-p', f'RuntimeMaxSec={seconds}', '-p', f'TimeoutStopSec={GRACE}',
            *[word for name, value in OURS.items() for word in ('--setenv', name+'='+value)], *command]


def nixos_tools(environment, timeout):
    """The programs NixOS leaves out, first on PATH; the system stays as it is."""
    link = BASE/'nixos-tools'
    link.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(['nix', 'build', '--impure', '--file', str(ROOT/'tools/lab/map_suite/nixos_tools.nix'),
                    '--out-link', str(link)], check=True, stdin=subprocess.DEVNULL, timeout=timeout)
    return dict(environment, PATH=f'{link}/bin:{environment["PATH"]}')


def finish(command, environment, seconds, stop):
    """COMMAND's output. After SECONDS, or when this process is told to end, STOP it and wait until it gave the desktop back."""
    process = subprocess.Popen(command, cwd=ROOT, env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True)
    try:
        return process.communicate(timeout=seconds)[0]
    except BaseException as error:
        stop(process)
        try:
            output = process.communicate(timeout=GRACE)[0]
        except subprocess.TimeoutExpired:
            process.kill()
            try:
                output = process.communicate(timeout=10)[0]
            except subprocess.TimeoutExpired:   # something it started still holds its output
                output = ''
        if isinstance(error, subprocess.TimeoutExpired):
            return output
        raise


def reading(output):
    """What the suite's own result makes of the cell. OUTPUT: what it printed, its run folder first."""
    from tools.lab.map_suite.api import FAILED, PASSED
    from tools.lab.surface_map import automated
    lines = [line for line in output.splitlines() if line.strip()]
    run, found = None, None
    if lines and Path(lines[0]).is_absolute():
        run = lines[0]
        try:
            found = next(r for r in json.loads((Path(run)/'results.json').read_text())['results'] if r['recipe'] == RECIPE)
        except (OSError, ValueError, KeyError, TypeError, StopIteration):
            found = None
    if found:
        status, said = {PASSED: 'green', FAILED: 'red'}.get(found['result'], 'not_run'), found['reason']
    else:
        status, said = 'not_run', lines[-1] if lines and lines[-1] != run else 'the check ended without a result'
        try:
            said = json.loads(said)['reason']
        except (ValueError, KeyError, TypeError):
            pass
        if str(said).startswith('stopped; carry on'):
            said = 'it was stopped before it ended'
    # The desktop lock names its machine in every refusal. The row names it too, but the word alone counts as private.
    said = re.sub(r'\b(%s)\b' % '|'.join(desktop_lock.HOSTS), 'this machine', str(said or ''))
    if automated.private_text({'reason': said}):     # it goes into a public issue
        said = 'the reason looks private; it is in the run folder'
    return dict(status=status, assertion=said, run=run)


def main(argv=None):
    tag, host, catalog, result = argv or sys.argv[1:]
    result, started = Path(result), time.monotonic()
    os.umask(0o077)
    result.parent.mkdir(mode=0o700, parents=True, exist_ok=True)

    def told(*_):
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        raise SystemExit(128+signal.SIGTERM)
    signal.signal(signal.SIGTERM, told)
    with result.with_suffix('.log').open('ab') as log:     # nothing on this program's own output: that log has a fixed form
        os.dup2(log.fileno(), 1)
        os.dup2(log.fileno(), 2)
    try:
        from tools.lab.map_suite.round import MACHINES, prune
        prune(BASE, tag)
        command = suite_command(tag, MACHINES[host], catalog)
        environment, stop = dict(os.environ, **OURS), subprocess.Popen.terminate
        if host == 'nixos66':
            environment = nixos_tools(environment, SECONDS/2)
        seconds = max(1, round(SECONDS-(time.monotonic()-started)))
        if os.getpriority(os.PRIO_PROCESS, 0) > 0:
            unit = 'putgd-own-desktop-'+uuid.uuid4().hex[:8]
            command = at_normal_priority(command, unit, seconds)
            seconds += GRACE + 30     # the unit keeps the time by itself
            def stop(_process):       # ending systemd-run would leave the unit running
                subprocess.run(['systemctl', '--user', 'stop', '--no-block', unit+'.service'], timeout=30)
        output = finish(command, environment, seconds, stop)
        print(output, flush=True)
        found = reading(output)
    except Exception as error:
        import traceback
        traceback.print_exc()
        found = dict(status='not_run', assertion='the check could not be started: '+type(error).__name__, run=None)
    fresh = result.with_suffix('.new')
    fresh.write_text(json.dumps(dict(found, seconds=round(time.monotonic()-started, 1)))+'\n')
    fresh.rename(result)


if __name__ == '__main__':
    main()
