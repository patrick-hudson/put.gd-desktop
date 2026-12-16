#!/usr/bin/env python3
"""Wait until a resident keeps no Proton Drive helper, before an idle or settled window starts.

A signed-in Proton Drive helper (putgd-proton-runtime) is kept for 90 seconds after the last
Proton action when no other operation waits for its account (ProtonProvider::KeptHelperMs), so
the next action skips a cold start. While it waits it is a second process of about 83 MiB PSS.
A window that is meant to describe the resident after its work has drained (an idle window, a
settled post-use window) must not begin while one is kept: it would fail a one-process or
no-helper check, or measure the previous upload's helper as idle cost.

This step reads the resident's own diagnostics through putgd-cli until storage["proton-drive"]
reports keptHelpers 0 and activeHelpers 0, and then until no putgd-proton-runtime process of this
user is left: a helper that has left the count may still be ending, and a helper started ahead
for an operation is in neither count. It fails with a clear message when that does not happen
within the timeout (120 seconds by default: the 90-second keep plus a margin). What the helpers
held while it waited (peak RSS and PSS) is in its result, so the post-upload cost is reported
rather than counted as idle or hidden.

It only reads. It never ends a helper itself: a helper killed while it refreshes the account's
session loses the account. It is not part of the frozen measurement harness
(bench_ui_process.py) and does not change it: run it as its own step, then start the window.
"""

import argparse
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time

PROVIDER = 'proton-drive'
HELPER = 'putgd-proton-runtime'
# Linux truncates comm to 15 bytes.
HELPER_COMM = HELPER[:15]
KEPT_HELPER_SECONDS = 90  # ProtonProvider::KeptHelperMs
DEFAULT_TIMEOUT = 120


class WaitError(RuntimeError):
    """The wait could not be made: the resident or its diagnostics are not what this step reads."""


class HelperStillKept(WaitError):
    """A Proton helper was still kept, in use or running when the timeout passed."""


def proton_counts(diagnostics):
    """(activeHelpers, keptHelpers, keptHelpersReported) from the resident's diagnostics.

    A build from before kept helpers (before ProtonProvider::KeptHelperMs) does not report
    keptHelpers; it counts as 0 there, and the process check still applies."""
    storage = diagnostics.get('storage') if isinstance(diagnostics, dict) else None
    proton = storage.get(PROVIDER) if isinstance(storage, dict) else None
    if not isinstance(proton, dict):
        raise WaitError('The resident\'s diagnostics have no storage["proton-drive"] entry')
    active = proton.get('activeHelpers')
    if not isinstance(active, int) or isinstance(active, bool) or active < 0:
        raise WaitError('storage["proton-drive"].activeHelpers is not a count')
    if 'keptHelpers' not in proton:
        return active, 0, False
    kept = proton['keptHelpers']
    if not isinstance(kept, int) or isinstance(kept, bool) or kept < 0:
        raise WaitError('storage["proton-drive"].keptHelpers is not a count')
    return active, kept, True


def helper_processes(proc=Path('/proc'), uid=None):
    """PIDs of this user's running putgd-proton-runtime processes, whoever started them."""
    uid = os.getuid() if uid is None else uid
    found = []
    for entry in Path(proc).iterdir():
        if not entry.name.isdecimal():
            continue
        try:
            if entry.stat().st_uid != uid:
                continue
            try:
                name = Path(os.readlink(entry / 'exe').removesuffix(' (deleted)')).name
            except PermissionError:
                name = None
            if name == HELPER or (name is None and (entry / 'comm').read_text().strip() == HELPER_COMM):
                found.append(int(entry.name))
        except (FileNotFoundError, ProcessLookupError):
            continue  # It exited while being read.
    return sorted(found)


def helper_memory(pids, proc=Path('/proc')):
    """Summed RSS and PSS bytes of the given helper processes; one that has exited counts nothing."""
    total = {'rssBytes': 0, 'pssBytes': 0}
    for pid in pids:
        try:
            for line in (Path(proc) / str(pid) / 'smaps_rollup').read_text().splitlines():
                fields = line.split()
                if len(fields) == 3 and fields[0] in ('Rss:', 'Pss:') and fields[2] == 'kB':
                    total[fields[0].rstrip(':').lower() + 'Bytes'] += int(fields[1]) * 1024
        except (FileNotFoundError, ProcessLookupError, PermissionError):
            continue
    return total


def wait_for_no_kept_helper(read_diagnostics, list_helpers, timeout=DEFAULT_TIMEOUT, interval=1.0,
                            clock=time.monotonic, sleep=time.sleep, measure=None):
    """Poll until no Proton helper is kept, in use or running; return what was seen.

    The result keeps what the helpers held while this waited (`heldWhileWaiting`, from `measure`
    when given): that is what put.gd holds after an upload, reported, not counted as idle.
    Raises HelperStillKept, naming what was still there, when the timeout passes first."""
    started = clock()
    deadline = started + timeout
    polls, first, reported, seen = 0, None, True, set()
    held = {'peakRssBytes': 0, 'peakPssBytes': 0}
    while True:
        active, kept, reported = proton_counts(read_diagnostics())
        processes = list_helpers()
        polls += 1
        seen.update(processes)
        if measure and processes:
            memory = measure(processes)
            held['peakRssBytes'] = max(held['peakRssBytes'], memory['rssBytes'])
            held['peakPssBytes'] = max(held['peakPssBytes'], memory['pssBytes'])
        state = {'activeHelpers': active, 'keptHelpers': kept, 'helperProcesses': processes}
        if first is None:
            first = state
        if active == 0 and kept == 0 and not processes:
            return {'passed': True, 'waitedSeconds': clock() - started, 'polls': polls,
                    'keptHelpersReported': reported, 'first': first, 'last': state,
                    'heldWhileWaiting': dict(held, helperProcesses=len(seen))}
        now = clock()
        if now >= deadline:
            running = (' and putgd-proton-runtime PIDs ' + ' '.join(map(str, processes))
                       if processes else '')
            raise HelperStillKept(
                f'A Proton helper was still there after {now - started:.0f} s (keptHelpers={kept}, '
                f'activeHelpers={active}{running}). A kept helper ends {KEPT_HELPER_SECONDS} s after '
                'the last Proton action unless an operation for its account is still registered or '
                'running. Do not start the idle or settled window, and do not kill the helper (one '
                'killed while it refreshes the session loses the account): find what is still using '
                'Proton, let it finish, and run this step again.')
        sleep(max(0.0, min(interval, deadline - now)))


def verify_socket_owner(path, pid):
    """The session socket at PATH belongs to the resident PID, before its diagnostics are read."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
        connection.settimeout(3)
        connection.connect(path)
        peer, uid, _ = struct.unpack('3i', connection.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
    if peer != pid or uid != os.getuid():
        raise WaitError('session_socket_owner_mismatch')


def cli_diagnostics(cli, socket_path=None):
    """The resident's `diagnostics` through putgd-cli (the session method; it takes no parameters)."""
    command = [str(cli)] + (['--socket', socket_path] if socket_path else []) + ['diagnostics', '{}']
    completed = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=25)
    if len(completed.stdout) > 16 * 1024 * 1024:
        raise WaitError('putgd-cli diagnostics reply is too large')
    try:
        reply = json.loads(completed.stdout)
    except ValueError:
        raise WaitError(f'putgd-cli diagnostics gave no JSON reply (exit {completed.returncode})') from None
    if completed.returncode or not isinstance(reply, dict) or reply.get('ok') is not True:
        code = (reply.get('error') or {}).get('code', 'failed') if isinstance(reply, dict) else 'failed'
        raise WaitError(f'putgd-cli diagnostics failed: {code}')
    return reply.get('result')


def parser():
    result = argparse.ArgumentParser(description=__doc__.split('\n\n', 1)[0])
    result.add_argument('--cli', default='putgd-cli', help='The resident\'s own putgd-cli')
    result.add_argument('--socket', help='Explicit resident session socket')
    result.add_argument('--pid', type=int, help='With --socket: the resident PID the socket must belong to')
    result.add_argument('--timeout', type=float, default=DEFAULT_TIMEOUT,
                        help=f'Seconds before failing (default {DEFAULT_TIMEOUT}: the '
                             f'{KEPT_HELPER_SECONDS}-second keep plus a margin)')
    result.add_argument('--interval', type=float, default=1.0, help='Seconds between polls')
    result.add_argument('--output', type=Path, help='Also write the result as JSON to this new file')
    return result


def main(argv=None):
    arguments = parser()
    args = arguments.parse_args(argv)
    if args.pid is not None and not args.socket:
        arguments.error('--pid needs --socket, whose owner it checks')
    if not (1 <= args.timeout <= 600 and .1 <= args.interval <= 10):
        arguments.error('--timeout must be 1..600 s and --interval .1..10 s')
    try:
        if args.pid is not None:
            verify_socket_owner(args.socket, args.pid)
        result = wait_for_no_kept_helper(lambda: cli_diagnostics(args.cli, args.socket), helper_processes,
                                         args.timeout, args.interval, measure=helper_memory)
        code = 0
    except (WaitError, OSError, subprocess.SubprocessError) as error:
        message = str(error) if isinstance(error, WaitError) else type(error).__name__
        result, code = {'passed': False, 'error': message}, 2
        print('No idle or settled window may start: ' + message, file=sys.stderr)
    if args.output:
        with args.output.open('x') as stream:
            json.dump(result, stream, indent=2)
            stream.write('\n')
    print(json.dumps(result, sort_keys=True), flush=True)
    return code


if __name__ == '__main__':
    raise SystemExit(main())
