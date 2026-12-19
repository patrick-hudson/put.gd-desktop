#!/usr/bin/env python3
"""Controller-only nightly archive. The default action never contacts object storage."""
import argparse
import base64
import contextlib
import contextvars
import fcntl
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import signal
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import desktop_lock, nightly_desktops as nightly

RUN = re.compile(r'(v[0-9]{2}\.[0-9]{3,4}\.[0-9]+-nightly)-[a-f0-9]{8}')
PACKAGE = re.compile(r'(?:ubuntu[0-9]{2}\.[0-9]{2}-x86_64\.deb|fedora[0-9]{2}-x86_64\.rpm|x86_64\.AppImage)')
WEEK = 7 * 86400
CONFIG = Path.home()/'.config/putgd-nightly'
PROFILES = {'aurora-kde-wayland', 'fedora-gnome-wayland', 'fedora45-budgie',
            'nixos-hyprland', 'omarchy-hyprland', 'kde-wayland', 'cinnamon-x11', 'gnome-wayland'}


class Retained(ValueError):
    pass


def require(ok, reason='invalid'):
    if not ok:
        raise Retained(reason)


def regular(path):
    s = path.lstat()
    require(path.resolve(strict=True) == path and stat.S_ISREG(s.st_mode)
            and s.st_uid == os.getuid() and s.st_nlink == 1 and not s.st_mode & 0o6022, 'unsafe')
    return s


def directory(path):
    require(path.resolve(strict=True) == path and path.is_dir() and path.stat().st_uid == os.getuid()
            and not path.stat().st_mode & 0o022, 'unsafe-directory')
    return path


def fingerprint(p):
    s = regular(p)
    return [s.st_dev, s.st_ino, s.st_ctime_ns, s.st_mtime_ns, s.st_size, s.st_mode]


def read(p):
    regular(p)
    return json.loads(p.read_bytes())


def encode(obj):
    return json.dumps(obj, sort_keys=True, allow_nan=False, separators=(',', ':')).encode()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def hex_id(value, size=64):
    require(isinstance(value, str) and re.fullmatch('[0-9a-f]{%d}' % size, value))
    return value


def sync(path):
    fd = os.open(path, os.O_DIRECTORY | os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


# Only foreground mutations use this context. The renewal thread reports
# failure through the lease's event, including during long network reads.
lease_check = contextvars.ContextVar('lease_check', default=lambda: None)


def check_lease():
    lease_check.get()()


def install(path, stream, checksum, mode=0o600, mtime=None):
    directory(path.parent)
    with tempfile.NamedTemporaryFile(dir=path.parent) as tmp:
        while chunk := stream.read(1024*1024):
            tmp.write(chunk)
        tmp.flush()
        require(nightly.digest(tmp.name) == checksum, 'checksum')
        os.fchmod(tmp.fileno(), mode)
        if mtime is not None:
            os.utime(tmp.fileno(), ns=(mtime, mtime))
        os.fsync(tmp.fileno())
        check_lease()
        os.link(tmp.name, path)
    sync(path.parent)


def commit(path, value):
    data = encode(value)
    if os.path.lexists(path):
        require(read(path) == value, 'receipt-conflict')
    else:
        install(path, io.BytesIO(data), sha(data))


class Store:
    def __init__(self, folder):
        import boto3
        from botocore.config import Config
        credentials = nightly.private_file(directory(folder)/'credentials')
        regular(credentials)
        os.environ['AWS_SHARED_CREDENTIALS_FILE'] = str(credentials)
        regular(folder/'bucket')
        self.bucket = (folder/'bucket').read_text().strip()
        session = boto3.Session(profile_name='default', region_name='us-west-2')
        require(session.get_credentials().method == 'shared-credentials-file')
        self.client = session.client('s3', config=Config(ignore_configured_endpoint_urls=True))

    def get(self, key, version=None):
        response = self.client.get_object(Bucket=self.bucket, Key=key,
                                          **({'VersionId': version} if version else {}))
        require(response['ServerSideEncryption'] == 'AES256' and response.get('VersionId')
                and response['VersionId'] != 'null' and (not version or response['VersionId'] == version))
        return response['VersionId'], response['Body']

    def put(self, key, source, checksum):
        from botocore.exceptions import ClientError
        version = None
        try:
            check_lease()
            response = self.client.put_object(Bucket=self.bucket, Key=key, Body=source, IfNoneMatch='*',
                ServerSideEncryption='AES256', ChecksumSHA256=base64.b64encode(bytes.fromhex(checksum)).decode())
            version = response['VersionId']
        except ClientError as error:
            if error.response['Error']['Code'] != 'PreconditionFailed':
                raise
        version, stream = self.get(key, version)
        with contextlib.closing(stream):
            verify(stream, checksum)
        return version


def verify(stream, checksum):
    h = hashlib.sha256()
    while data := stream.read(1024*1024):
        h.update(data)
    require(h.hexdigest() == checksum, 'readback')


def outcome(cell):
    require(cell['status'] in nightly.STATUS_MARK)
    out = dict(status=cell['status'])
    if isinstance(cell.get('terminal'), dict) and type(cell['terminal'].get('exit_code')) is int:
        out['exitCode'] = cell['terminal']['exit_code']
    if 'green' in cell:
        require(type(cell['green']) is bool)
        out['green'] = cell['green']
    if cell.get('receiptSha256'):
        out['receiptSha256'] = hex_id(cell['receiptSha256'])
    for key in ('attempt', 'seconds'):
        if key in cell:
            require(type(cell[key]) in (int, float) and math.isfinite(cell[key]) and cell[key] >= 0)
            out[key] = cell[key]
    return out


def summary(result, identity, checks):
    rows = []
    for row, check in zip(result['desktops'], checks, strict=True):
        profile = row.get('profile')
        require(profile is None or profile in PROFILES)
        item = dict(profile=profile, cells={}, cleanupBlocked=bool(row.get('cleanupBlocked')),
                    stoppedEarly=bool(row.get('stoppedEarly')), **check)
        for name in ('seconds', 'totalSeconds', 'setupSeconds', 'waitSeconds'):
            if name in row:
                require(type(row[name]) in (int, float) and 0 <= row[name] < 864000)
                item[name] = row[name]
        for name, size in [('driver', 40), ('build', 40), ('packageSha256', 64), ('goldenSha256', 64)]:
            if name in row:
                item[name] = hex_id(row[name], size)
        for flow, cell in row['cells'].items():
            require(flow in nightly.FLOWS)
            item['cells'][flow] = dict(outcome(cell), attempts=[outcome(a) for a in cell.get('attempts', [])])
        rows.append(item)
    return dict(schema=1, build=hex_id(result['build'], 40), driver=hex_id(identity['driver'], 40),
                catalog=hex_id(identity['catalog']['manifestSha256']), rows=rows)


# Execute only this fixed read-only probe through the controller's pinned worker SSH.
PROBE = """
import hashlib, json, os, pathlib, sys
home = pathlib.Path.home().resolve(strict=True)
if os.path.lexists(home/'putgd-lab/locks/tier1-guest.lock.d'):
    sys.exit(42)
def inspect(path, run, blocked):
    p = pathlib.Path(path)
    assert p.parent.parent == home/'ne' and len(p.parent.name) == 8 and p.resolve(strict=True) == p
    def load(name):
        f = p/name
        assert f.resolve(strict=True) == f and f.is_file()
        return json.loads(f.read_bytes())
    c = load('completion.json')
    r = load('retirement.json')
    assert c['runId'] == run and c['run'] == r['run'] and c['completed'] is True
    assert r['status'] == 'completed' and c['evidenceExportVerified'] is True
    if blocked:
        matches = []
        for f in (home/'putgd-lab/locks/history/recovered').glob('*.json'):
            assert f.resolve(strict=True) == f
            a = json.loads(f.read_bytes())
            if a.get('kind') == 'tier1-slot-recovered' and a['owner']['evidence'] == path and a['owner']['run'] == c['run']:
                matches.append(a)
        if len(matches) != 1:
            sys.exit(42)
        a = matches[0]
        proof = a['cleared'].get('resolution')
        resolution = p/'live-cleanup-resolution.json'
        if proof is not None or os.path.lexists(resolution):
            assert resolution.resolve(strict=True) == resolution
            assert proof['sha256'] == hashlib.sha256(resolution.read_bytes()).hexdigest()
        release = pathlib.Path(a['desktopRelease'])
        assert release.resolve(strict=True) == release and release.name == 'desktop-release.json'
        assert release.is_relative_to(home/'ne')
        check = json.loads(release.read_bytes())['check']
    else:
        check = load('lock-release.json')['check']
    print(json.dumps([c['outcome'] == 'passed', not bool(check['left'])]))
try:
    for request in json.loads(sys.stdin.readline()):
        inspect(*request)
except (OSError, AssertionError, ValueError, TypeError, KeyError):
    sys.exit(42)
"""


def worker_checks(rows, builders):
    checks = [{} for _ in rows]
    for host in {row['host'] for row in rows}:
        indices = [i for i, row in enumerate(rows) if row['host'] == host and row.get('runId')]
        requests = [[rows[i]['evidence'], rows[i]['runId'], bool(rows[i].get('cleanupBlocked'))] for i in indices]
        ssh = builders[host].get('ssh', [])
        require(bool(ssh) == (host != 'd69'))
        import shlex
        cmd = ['python3', '-I', '-c', PROBE]
        proc = subprocess.run([*ssh, shlex.join(cmd)] if ssh else cmd, input=encode(requests),
                              capture_output=True, timeout=30)
        require(proc.returncode != 42, 'cleanup')
        proc.check_returncode()
        require(all(row.get('driver') for row in rows if row['host'] == host), 'cleanup')
        for i, line in zip(indices, proc.stdout.splitlines(), strict=True):
            passed, clean = json.loads(line)
            require(type(passed) is bool and type(clean) is bool)
            checks[i] = dict(retired=True, passed=passed, postcheckClean=clean)
    return checks


def packages(run, tag, result):
    root = directory(run/'artifacts')
    identity = read(root/'identity.json')
    folder = directory(root/'packages')
    sums = {}
    regular(folder/'SHA256SUMS')
    for line in (folder/'SHA256SUMS').read_text().splitlines():
        digest, name = line.split(maxsplit=1)
        name = name.lstrip('*')
        require(name not in sums)
        sums[name] = hex_id(digest)
    builds = folder/'release-builds.json'
    release = read(builds)['release']
    require(sums[builds.name] == nightly.digest(builds) and release['tag'] == identity['tag'] == tag
            and release['gitCommit'] == identity['gitCommit'] == result['build']
            and identity['channel'] == 'nightly' and identity['packages'])
    prefix = 'putgd-'+tag[1:]+'-'
    for name, digest in identity['packages'].items():
        require(name.startswith(prefix) and PACKAGE.fullmatch(name[len(prefix):]) and sums[name] == digest)
    require({p.name for p in folder.iterdir()} <= set(identity['packages']) | {'SHA256SUMS', builds.name})
    return identity, folder


def hydrate(store, folder, files):
    directory(folder)
    for name, meta in files.items():
        target = folder/name
        if os.path.lexists(target):
            regular(target)
            require(nightly.digest(target) == meta['sha256'], 'restore-conflict')
            continue
        _, stream = store.get('v1/packages/'+meta['sha256'], meta['version'])
        with contextlib.closing(stream):
            install(target, stream, meta['sha256'], meta['mode'], meta['mtime'])


def backup(store, index, run, identity, folder, evidence):
    pin = index/(run.name+'.json')
    if not os.path.lexists(pin):
        files = {}
        for name, digest in identity['packages'].items():
            path = folder/name
            before = fingerprint(path)
            require(nightly.digest(path) == digest, 'package-hash')
            with path.open('rb') as stream:
                version = store.put('v1/packages/'+digest, stream, digest)
            require(fingerprint(path) == before, 'changed')
            files[name] = dict(sha256=digest, version=version, size=before[4],
                               mode=stat.S_IMODE(before[5]), mtime=before[3])
        data = encode(dict(run=run.name, files=files, evidence=evidence))
        checksum = sha(data)
        version = store.put('v1/manifests/'+checksum, io.BytesIO(data), checksum)
        commit(pin, dict(sha256=checksum, version=version, manifest=json.loads(data)))
    receipt = read(pin)
    digest = hex_id(receipt['sha256'])
    _, stream = store.get('v1/manifests/'+digest, receipt['version'])
    with contextlib.closing(stream):
        data = stream.read()
    require(sha(data) == digest and data == encode(receipt['manifest']), 'manifest')
    manifest = receipt['manifest']
    require(manifest['run'] == run.name and manifest['evidence'] == evidence)
    files = manifest['files']
    require({name: meta['sha256'] for name, meta in files.items()} == identity['packages'])
    return files


def capture_transfer(run, index):
    path = run/'inputs.tar'
    pin = index/(run.name+'.transfer')
    if os.path.lexists(pin):
        return read(pin)
    before = fingerprint(path)
    members, offset = [], 0
    with tarfile.open(path, 'r:') as archive, path.open('rb') as raw:
        for item in archive:
            require(item.offset == offset and (item.isdir() or item.isfile()) and not item.sparse)
            raw.seek(offset)
            header = raw.read(item.offset_data-offset)
            members.append(dict(name=item.name, kind='dir' if item.isdir() else 'file',
                                size=item.size, header=base64.b64encode(header).decode()))
            offset = (item.offset_data+item.size+511)//512*512
    require(1024 <= before[4]-offset <= 11264)
    record = dict(path=str(path), members=members, tail=before[4]-offset,
                  sha256=nightly.digest(path), original=before)
    require(fingerprint(path) == before)
    commit(pin, record)
    return record


def reconstruct(run, staged, legacy, extra=None, output=None):
    """Exercise the old header index against restored packages, including original tar padding."""
    import gzip
    directory(legacy)
    index = legacy/'index.json.gz'
    regular(index)
    regular(legacy/'index.sha256')
    require(nightly.digest(index) == (legacy/'index.sha256').read_text().strip())
    archives = json.loads(gzip.decompress(index.read_bytes()))['archives']
    require(len(archives) == 38)
    if extra is not None and run.name in archives:
        require(archives[run.name]['sha256'] == extra['sha256'], 'transfer')
    record = archives.get(run.name, extra)
    if not record:
        require(output is None and (run/'published.json').exists(), 'no-transfer')
        return
    def emit(data):
        h.update(data)
        if output is not None:
            output.write(data)
    require(record['path'] == str(run/'inputs.tar'))
    h = hashlib.sha256()
    members = set()
    for entry in record['members']:
        path = run/entry['name']
        require(path.is_relative_to(run/'artifacts') and '..' not in path.parts and path not in members)
        members.add(path)
        emit(base64.b64decode(entry['header'], validate=True))
        if entry['kind'] == 'dir':
            directory(path)
            continue
        if path.parent == run/'artifacts/packages' and (staged/path.name).exists():
            path = staged/path.name
        require(regular(path).st_size == entry['size'])
        with path.open('rb') as stream:
            while chunk := stream.read(1024*1024):
                emit(chunk)
        emit(bytes(-entry['size'] % 512))
    emit(bytes(record['tail']))
    require(h.hexdigest() == record['sha256'], 'reconstruction')
    actual = {run/'artifacts', *(run/'artifacts').rglob('*')}
    require(actual | {run/'artifacts/packages'/p.name for p in staged.iterdir()} == members, 'tree')


def unused(paths):
    # A successful query with no matches returns 1. Missing fuser, warnings
    # or partial results cannot establish an idle file.
    proc = subprocess.run(['fuser', *paths], capture_output=True, timeout=30)
    require(proc.returncode == 1 and not proc.stdout and not proc.stderr, 'busy')


def expire(index, run, folder, files, store, legacy, guard):
    receipt = index/(run.name+'.expired')
    if os.path.lexists(receipt):
        require(read(receipt)['files'] == files)
        return 0
    plan = index/(run.name+'.plan')
    if not os.path.lexists(plan):
        for name, meta in files.items():
            st = regular(folder/name)
            require(st.st_mtime_ns == meta['mtime'] and stat.S_IMODE(st.st_mode) == meta['mode']
                    and set(os.listxattr(folder/name)) <= {'security.selinux'}, 'metadata')
        commit(plan, {name: fingerprint(folder/name) for name in files})
    original = read(plan)
    require(set(original) == set(files))
    transfer = run/'inputs.tar'
    extra = capture_transfer(run, index) if os.path.lexists(transfer) or os.path.lexists(index/(run.name+'.transfer')) else None
    with tempfile.TemporaryDirectory(dir=index) as scratch:
        staged = Path(scratch)
        hydrate(store, staged, files)
        reconstruct(run, staged, legacy, extra)
    pending = [folder/name for name in files if os.path.lexists(folder/name)]
    for path in pending:
        require(fingerprint(path) == original[path.name] and
                nightly.digest(path) == files[path.name]['sha256'], 'changed')
    if os.path.lexists(transfer):
        require(extra and nightly.digest(transfer) == extra['sha256'])
        original[transfer.name] = extra['original']
        pending.insert(0, transfer)
    saved = 0
    for path in pending:
        guard()
        unused([path])
        require(fingerprint(path) == original[path.name], 'changed')
        saved += path.stat().st_blocks*512
        check_lease()
        require(fingerprint(path) == original[path.name], 'changed')
        path.unlink()
        sync(path.parent)
    commit(receipt, dict(files=files, completed=time.time()))
    return saved


def publication(run):
    return dict(resultsSha256=nightly.digest(run/'results.json'),
                identitySha256=nightly.digest(run/'artifacts/identity.json'))


def process(run, config, policy_path, index, store, action, legacy, heartbeat):
    require(RUN.fullmatch(run.name))
    tag = RUN.fullmatch(run.name)[1]
    directory(run)
    if not action.startswith('restore'):
        policy = read(policy_path)
        require(isinstance(policy['holds'], list) and all(isinstance(x, str) for x in policy['holds']))
        require(run.name not in policy['holds'] and tag not in policy['holds']
                and not os.path.lexists(run/'retain'), 'held')
    require(os.path.lexists(run/'results.json'), 'incomplete')
    result = read(run/'results.json')
    require(result['release'] == tag and result['stableDraft'] is False and result['desktops']
            and result.get('issueUrl') and result.get('build') != 'unverified'
            and os.path.lexists(run/'artifacts/identity.json') and os.path.lexists(run/'results.md')
            and regular(run/'results.md').st_size, 'incomplete')
    identity, folder = packages(run, tag, result)
    if action in ('restore', 'restore-transfer'):
        pin = read(index/(run.name+'.json'))
        files = backup(store, index, run, identity, folder, pin['manifest']['evidence'])
        pin = index/(run.name+'.transfer')
        extra = read(pin) if os.path.lexists(pin) else None
        if action == 'restore-transfer':
            target = run/'inputs.tar'
            require(not os.path.lexists(target))
        with tempfile.TemporaryDirectory(dir=index) as scratch, contextlib.ExitStack() as stack:
            staged = Path(scratch)
            hydrate(store, staged, files)
            tmp = stack.enter_context(tempfile.NamedTemporaryFile(dir=run)) if action == 'restore-transfer' else None
            reconstruct(run, staged, legacy, extra, tmp)
            for name, meta in files.items():
                path = folder/name
                if os.path.lexists(path):
                    regular(path)
                    require(nightly.digest(path) == meta['sha256'], 'restore-conflict')
            for name, meta in files.items():
                if not os.path.lexists(folder/name):
                    with (staged/name).open('rb') as stream:
                        heartbeat()
                        install(folder/name, stream, meta['sha256'], meta['mode'], meta['mtime'])
            if tmp is not None:
                tmp.flush()
                os.fsync(tmp.fileno())
                heartbeat()
                os.link(tmp.name, target)
                sync(run)
        heartbeat()
        return dict(status='restored')
    seal = publication(run)
    historical = policy['history'].get(run.name)
    require(historical == seal if historical else read(run/'published.json') == seal, 'unpublished')
    rows = result['desktops']
    require(all(row['host'] in nightly.HOSTS and row.get('release', tag) == tag and row['cells']
                and row.get('build', result['build']) == result['build'] for row in rows))
    def guard():
        heartbeat()
        require(read(policy_path) == policy and publication(run) == seal, 'changed')
        require(run.name not in policy['holds'] and tag not in policy['holds']
                and not os.path.lexists(run/'retain'), 'held')
        last = Path(read(run.parent/'last-run.json')['results'])
        require(last.parent.parent == run.parent and last.name == 'results.json'
                and RUN.fullmatch(last.parent.name), 'baseline')
        baseline = read(last)
        require(baseline['release'] == RUN.fullmatch(last.parent.name)[1] and baseline['release'] != tag
                and baseline.get('build') != 'unverified' and baseline.get('stableDraft') is False, 'baseline')
        marker = last.parent/'published.json'
        proof = policy['history'].get(last.parent.name) or (read(marker) if os.path.lexists(marker) else None)
        require(proof and proof == publication(last.parent), 'baseline')
        require((run/'results.json').stat().st_mtime < last.stat().st_mtime, 'newer')
    guard()
    require(all(row.get('runId') or not row.get('cleanupBlocked') for row in rows), 'cleanup')
    transfer = run/'inputs.tar'
    tar_bytes = 0
    if os.path.lexists(transfer):
        require(historical and all(row.get('driver') for row in rows), 'transfer')
        tar_bytes = regular(transfer).st_size
        logs = [run/(host+'.log') for host in nightly.HOSTS]
        require(all(os.path.lexists(log) and regular(log).st_size for log in logs), 'distribution')
        require(all(regular(path).st_mtime < time.time()-WEEK for path in [transfer, *logs]), 'recent')
    paths = [folder/name for name in identity['packages']]
    present = [p for p in paths if os.path.lexists(p)]
    size = sum(regular(p).st_size for p in present)
    allocated = sum(regular(p).st_blocks*512 for p in present)
    if os.path.lexists(index/(run.name+'.expired')):
        require(read(index/(run.name+'.json'))['manifest']['run'] == run.name)
        status = 'expired' if not present else 'restored' if len(present) == len(paths) else 'partial'
        return dict(status=status, retained=size)
    completed = run/('results.md' if historical else 'published.json')
    require(all(regular(p).st_mtime < time.time()-WEEK for p in [*present, run/'results.json', completed]), 'recent')
    checks = worker_checks(rows, config['builders'])
    evidence = summary(result, identity, checks)
    require(all(c.get('postcheckClean', True) for c in checks), 'cleanup')
    if action == 'plan':
        require(len(present) == len(paths) or os.path.lexists(index/(run.name+'.plan')))
        return dict(status='candidate', bytes=size, allocated=allocated, packages=len(present), transfer=tar_bytes)
    guard()
    pinned = os.path.lexists(index/(run.name+'.json'))
    files = backup(store, index, run, identity, folder, evidence)
    if action == 'archive':
        if pinned:
            for meta in files.values():
                _, stream = store.get('v1/packages/'+meta['sha256'], meta['version'])
                with contextlib.closing(stream):
                    verify(stream, meta['sha256'])
        return dict(status='archived', bytes=size)
    require(action == 'expire')
    require(worker_checks(rows, config['builders']) == checks, 'worker-changed')
    return dict(status='expired', freed=expire(index, run, folder, files, store, legacy, guard))


@contextlib.contextmanager
def quiet(interval=180):
    lease = desktop_lock.Desktop(Path(desktop_lock.LOCK_DIR).expanduser(), 'd69', resource='quiet')
    session = 'archive-'+uuid.uuid4().hex
    stop = threading.Event()
    lost = threading.Event()
    renewing = threading.Lock()
    def renew():
        with renewing:
            try:
                require(not lost.is_set() and not lease.extend(session, 45)['wasExpired'])
            except Exception:
                lost.set()
                raise SystemExit('Quiet lease lost') from None
    def beat():
        while not stop.wait(interval):
            try:
                renew()
            except SystemExit:
                return
    thread = threading.Thread(target=beat, daemon=True)
    # The renewal thread inherits the mask. Only the main thread runs
    # shutdown handlers, after acquisition and before release.
    mask = {signal.SIGTERM, signal.SIGINT}
    previous = signal.pthread_sigmask(signal.SIG_BLOCK, mask)
    acquired = False
    token = lease_check.set(renew)
    try:
        lease.acquire('nightly-archive', session, 'verified nightly retention', 45)
        acquired = True
        thread.start()
        signal.pthread_sigmask(signal.SIG_SETMASK, previous)
        yield renew
        renew()
    finally:
        signal.pthread_sigmask(signal.SIG_BLOCK, mask)
        try:
            stop.set()
            if thread.ident is not None:
                thread.join()
            if acquired:
                lease.release(session)
        finally:
            lease_check.reset(token)
            signal.pthread_sigmask(signal.SIG_SETMASK, previous)


def terminate(*_):
    sys.exit(143)


def main():
    os.umask(0o077)
    signal.signal(signal.SIGTERM, terminate)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['plan', 'archive', 'expire', 'restore', 'restore-transfer'], nargs='?', default='plan')
    parser.add_argument('--run')
    args = parser.parse_args()
    require(args.run is None or RUN.fullmatch(args.run))
    require(args.run or not args.action.startswith('restore'))
    config = read(nightly.private_file(CONFIG/'config.json'))
    state = directory(Path(config['state']))
    private = directory(CONFIG/'archive')
    policy = nightly.private_file(private/'policy.json')
    legacy = Path(read(policy)['recovery'])
    index = state/'archive-index'
    regular(state/'controller.lock')
    failed = False
    with (state/'controller.lock').open('r') as lock, contextlib.ExitStack() as stack:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        store, heartbeat = None, lambda: None
        if args.action != 'plan':
            heartbeat = stack.enter_context(quiet())
            store = Store(private)
            heartbeat()
            index.mkdir(mode=0o700, exist_ok=True)
            sync(state)
        if os.path.lexists(index):
            directory(index)
        for run in [state/args.run] if args.run else sorted(state.iterdir()):
            if not RUN.fullmatch(run.name):
                continue
            try:
                report = process(run, config, policy, index, store, args.action, legacy, heartbeat)
            except Exception as error:
                code = str(error) if isinstance(error, Retained) else type(error).__name__
                report = dict(status='keep', reason=code)
                failed |= args.action.startswith('restore') or code not in ('recent', 'held', 'cleanup', 'baseline', 'newer', 'transfer', 'incomplete', 'distribution')
            heartbeat()
            print(json.dumps(dict(run=run.name, **report)), flush=True)
    return int(failed)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Exception as error:
        sys.exit('Retention stopped: '+type(error).__name__)
