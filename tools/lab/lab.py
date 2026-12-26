#!/usr/bin/env python3
"""Read historical desktop profiles and retire existing runs with their evidence intact."""
import argparse
from functools import wraps
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import signal
import socket
import sys
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import overlay_cleanup


class LabError(RuntimeError):
    pass


def lifecycle_operation(function):
    @wraps(function)
    def locked(*args, **kwargs):
        try:
            with overlay_cleanup.lifecycle_lock():
                return function(*args, **kwargs)
        except overlay_cleanup.CleanupError as error:
            raise LabError(str(error)) from error
    return locked


# A live fixture writes this file in the run directory before it publishes to a real destination and
# removes it once the remote cleanup is confirmed. While it exists the guest holds the only History row
# and credential reference that can remove the remote object, so nothing may stop or retire the guest.
LIVE_CLEANUP_MARKER = 'live-cleanup-pending.json'


def require_no_live_cleanup(run):
    if (Path(run) / LIVE_CLEANUP_MARKER).exists():
        raise LabError('live remote cleanup unresolved; the guest is kept with its History and credential reference')


def cleanup_overlay(run, *, evidence_manifest=None, dry_run=False, images_root=None):
    if not dry_run:
        require_no_live_cleanup(run)
    try:
        return overlay_cleanup.cleanup(run, evidence_manifest=evidence_manifest, dry_run=dry_run,
                                       images_root=images_root)
    except overlay_cleanup.CleanupError as error:
        raise LabError(str(error)) from error


def read_json(path):
    return json.loads(Path(path).read_text())


def write_json(path, value):
    target = Path(path)
    temporary = target.with_suffix(target.suffix + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(target)


def load_profile(name):
    if not re.fullmatch(r'[a-z][a-z0-9-]+', name):
        raise LabError('Invalid profile name')
    path = HERE / 'profiles' / (name + '.yaml')
    if not path.exists():
        raise LabError('Profile unavailable; see tools/lab/profiles')
    return read_json(path)  # JSON is a YAML subset; avoids a host package dependency.


def connect_unix(path, timeout):
    """Connect within one deadline, including Linux AF_UNIX backlog pressure.

    Python timeout sockets use O_NONBLOCK. Unlike TCP's EINPROGRESS, a full
    Unix listener queue returns EAGAIN immediately, without waiting for the
    configured timeout. Retry only this pre-connection failure, never a QMP
    write or reply: the command may already have taken effect in those cases.
    """
    deadline = time.monotonic() + timeout
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError('Unix socket connection timed out')
        peer = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            peer.settimeout(remaining)
            peer.connect(str(path))
            peer.settimeout(timeout)
            return peer
        except BlockingIOError:
            peer.close()
            time.sleep(min(.01, max(0, deadline - time.monotonic())))
        except BaseException:
            peer.close()
            raise


class QMP:
    def __init__(self, path, timeout=10, deadline=None):
        # deadline (time.monotonic()): one budget for connect, greeting and
        # every reply, instead of ``timeout`` per step.
        self.deadline = deadline
        self.socket = connect_unix(path, timeout if deadline is None else min(timeout, deadline - time.monotonic()))
        self.stream = None
        try:
            self.stream = self.socket.makefile('rwb')
            self.events = []
            self.sequence = 0
            greeting = self._read()
            if 'QMP' not in greeting:
                raise LabError('Missing QMP greeting')
            self.version = greeting['QMP']['version']
            self.execute('qmp_capabilities')
        except BaseException:
            self.close()
            raise

    def _budget(self):
        if self.deadline is not None:
            remaining = self.deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError('QMP deadline exceeded')
            self.socket.settimeout(remaining)

    def _read(self):
        self._budget()
        line = self.stream.readline(1024 * 1024)
        if not line or not line.endswith(b'\n'):
            raise LabError('QMP closed or oversized reply')
        return json.loads(line)

    def execute(self, name, arguments=None):
        self.sequence += 1
        request = {'execute': name, 'id': self.sequence}
        if arguments is not None:
            request['arguments'] = arguments
        self._budget()
        self.stream.write(json.dumps(request).encode() + b'\n')
        self.stream.flush()
        while True:
            reply = self._read()
            if 'event' in reply:
                self.events.append(reply)
                continue
            if reply.get('id') != self.sequence:
                raise LabError('QMP response ID mismatch')
            if 'error' in reply:
                raise LabError('QMP: ' + reply['error'].get('desc', 'command failed'))
            return reply['return']

    def close(self):
        try:
            if self.stream is not None:
                self.stream.close()
        finally:
            self.socket.close()

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        self.close()


def state(run):
    return read_json(Path(run) / 'state.json')


def ssh_args(run):
    info = state(run)
    # The credential bridge can reuse the connection for an existing run.
    share = (['-o', 'ControlMaster=auto', '-o', 'ControlPersist=60', '-o', 'ControlPath=' + str(Path(run) / 'ssh.sock')]
             if os.environ.get('PUTGD_LAB_SSH_SHARE') else [])
    return ['ssh', *share, '-o', 'BatchMode=yes', '-o', 'IdentitiesOnly=yes',
            '-o', 'StrictHostKeyChecking=yes', '-o', 'ConnectTimeout=5',
            '-o', 'UserKnownHostsFile=' + info['known_hosts'],
            '-i', str(Path(run) / 'identity'),
            '-p', str(info['ssh_port']), info['guest_user'] + '@127.0.0.1']


def guest_secret_prefix(info):
    """Select an overlay-owned service for the credential bridge.

    Never apply this selection to the builder's own keychain.
    """
    name = info.get('secret_service')
    if name is None:
        return ''
    if not isinstance(name, str) or not re.fullmatch(r':[0-9]+\.[0-9]+', name):
        raise LabError('Invalid guest Secret Service connection')
    return ('export SECRET_SERVICE_BUS_NAME='+shlex.quote(name)+'\n'
            'export QTKEYCHAIN_BACKEND=libsecret\nexport KDE_SESSION_VERSION=\n')


def hash_file(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


@lifecycle_operation
def reset(run):
    run = Path(run)
    require_no_live_cleanup(run)
    info = state(run)
    pid = info.get('pid')
    # Never kill a reused PID: verify both executable and owned disk argument.
    try:
        cmdline = Path(f'/proc/{pid}/cmdline').read_bytes().split(b'\0')
        owned = any(str(run / 'disk.qcow2').encode() in value for value in cmdline)
        if not owned or not Path(cmdline[0].decode()).name.startswith('qemu-system'):
            return {'status': 'already-stopped'}
        try:
            with QMP(run / 'qmp.sock', timeout=2) as qmp:
                qmp.execute('quit')
        except (OSError, LabError):
            os.kill(pid, signal.SIGTERM)
        deadline = time.monotonic() + 5
        while Path(f'/proc/{pid}').exists() and time.monotonic() < deadline:
            time.sleep(.1)
        if Path(f'/proc/{pid}').exists():
            os.kill(pid, signal.SIGKILL)
    except FileNotFoundError:
        pass
    return {'status': 'stopped', 'evidence': str(run)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='action', required=True)
    sub.add_parser('profiles')
    for name in ('reset', 'cleanup'):
        child = sub.add_parser(name)
        child.add_argument('--run', required=True)
        if name == 'cleanup':
            child.add_argument('--evidence-manifest', help='Verified completion manifest for a custom or reviewed failed run')
            child.add_argument('--dry-run', action='store_true', help='Validate retirement without removing the disk')
            child.add_argument('--images-root', help="Absolute work/lab-images holding the run's golden, when it is not this checkout's")
    args = parser.parse_args()
    try:
        if args.action == 'profiles':
            value = [read_json(path) for path in sorted((HERE / 'profiles').glob('*.yaml'))]
        elif args.action == 'reset':
            value = reset(args.run)
        elif args.action == 'cleanup':
            value = cleanup_overlay(args.run, evidence_manifest=args.evidence_manifest, dry_run=args.dry_run,
                                    images_root=args.images_root)
        print(json.dumps(value))
        return 1 if isinstance(value, dict) and value.get('ok') is False else 0
    except (LabError, OSError, ValueError) as error:
        print(json.dumps({'ok': False, 'error': str(error)}))
        return 1


if __name__ == '__main__':
    sys.exit(main())
