#!/usr/bin/env python3
"""Controller for the raw evidence prefix. Workers never see storage credentials."""
import argparse
import base64
import collections
import contextlib
import fcntl
import io
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import nightly_archive as archive, nightly_media as media


def remote(builder, **job):
    job['controller'] = not builder.get('ssh')
    command = ['python3', '-I', '-c', Path(media.__file__).read_text()]
    ssh = builder.get('ssh')
    proc = subprocess.run([*ssh, shlex.join(command)] if ssh else command, input=archive.encode(job),
                          capture_output=True, timeout=240, check=True)
    return json.loads(proc.stdout)


def request(result, row):
    receipts = {}
    for flow, cell in row['cells'].items():
        for attempt in cell.get('attempts', []):
            if attempt.get('receiptSha256'):
                receipts[flow+'-'+str(attempt['attempt'])] = archive.hex_id(attempt['receiptSha256'])
    return dict(path=row['evidence'], id=row['runId'], release=result['release'],
                build=result['build'], receipts=receipts)


def inventory(config, runs, refs):
    grouped = collections.defaultdict(dict)
    counts = collections.defaultdict(collections.Counter)
    items = []
    for run in runs:
        result = archive.read(run/'results.json')
        for host in archive.nightly.HOSTS:
            path = run/(host+'.log')
            if os.path.lexists(path):
                key = 'quarantine'
                try:
                    before = media.identity(path)
                    archive.require(before[-1] in (0o600, 0o400))
                    data = media.load(path)
                    media.log(data)
                    archive.require(media.identity(path) == before)
                    key = 'eligible'
                    items.append(dict(run=run.name, host='controller', entry=dict(name=path.name,
                                     fingerprint=before, sha256=media.digest(data))))
                except Exception:
                    pass
                st = path.lstat()
                add(counts['controller'], '.log-'+key, [1, st.st_size, st.st_blocks*512])
        for row in result['desktops']:
            if row.get('runId'):
                grouped[row['host']].setdefault(row['runId'], (run.name, request(result, row)))
    for host, jobs in grouped.items():
        reports = remote(config['builders'][host], action='plan',
                         rows=[job for _, job in jobs.values()], references=refs)
        for (name, job), report in zip(jobs.values(), reports, strict=True):
            counts[host]['held-rows'] += int(report.get('held', False))
            counts[host]['overlapping-frames'] += report['overlap'][0]
            counts[host]['overlapping-bytes'] += report['overlap'][1]
            for label, values in report['counts'].items():
                add(counts[host], label, values)
            for entry in report['accepted']:
                items.append(dict(run=name, host=host, request=job, entry=entry))
    return counts, items


def add(counts, label, values):
    for key, value in zip(('files','bytes','allocated'), values, strict=True):
        counts[label+'-'+key] += value


def pinned(store, prefix, pin):
    checksum = archive.hex_id(pin['sha256'])
    _, stream = store.get('v1/raw/'+prefix+'/'+checksum, pin['version'])
    with contextlib.closing(stream):
        data = stream.read()
    archive.require(media.digest(data) == checksum)
    return data


def save(store, prefix, data):
    key = media.digest(data)
    version = store.put('v1/raw/'+prefix+'/'+key, io.BytesIO(data), key)
    return dict(sha256=key, version=version)


def controller_path(run, entry):
    archive.require(entry['name'] in {host+'.log' for host in archive.nightly.HOSTS})
    return run/entry['name']


def transfer(store, index, state, config, item, refs, restore=False):
    entry = item['entry']
    key = media.digest(archive.encode(item))
    receipt = index/(key+'.json')
    run = archive.directory(state/item['run'])
    controller = item['host'] == 'controller'
    if controller:
        path = controller_path(run, entry)
    else:
        builder = config['builders'][item['host']]
        job = dict(rows=[item['request']], entry=entry, references=refs)
    if os.path.lexists(receipt) and not restore:
        record = archive.read(receipt)
        archive.require(record['item'] == item)
        archive.hex_id(record['pin']['sha256'])
        archive.require(record['pin']['version'])
        return key
    if not os.path.lexists(receipt):
        archive.require(not restore)
        if controller:
            archive.require(media.identity(path) == entry['fingerprint'])
            data = media.load(path)
            media.log(data)
        else:
            data = base64.b64decode(remote(builder, action='fetch', **job), validate=True)
        archive.require(media.digest(data) == entry['sha256'])
        if not controller and data != media.fixture():
            media.approved(refs[entry['sha256']])
        obj = save(store, 'objects', data)
        manifest = dict(schema=1, locationDigest=key, object=obj, size=len(data))
        pin = save(store, 'manifests', archive.encode(manifest))
        archive.commit(receipt, dict(item=item, pin=pin))
    if restore:
        record = archive.read(receipt)
        archive.require(record['item'] == item)
        manifest = json.loads(pinned(store, 'manifests', record['pin']))
        archive.require(manifest['locationDigest'] == key and manifest['object']['sha256'] == entry['sha256'])
        data = pinned(store, 'objects', manifest['object'])
        archive.require(len(data) == manifest['size'])
        if controller:
            media.log(data)
            media.restore(path, entry, data, archive.check_lease)
        else:
            archive.check_lease()
            remote(builder, action='restore', data=base64.b64encode(data).decode(), **job)
    return key


def main():
    os.umask(0o077)
    import signal
    signal.signal(signal.SIGTERM, archive.terminate)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['plan', 'archive', 'restore'], default='plan', nargs='?')
    parser.add_argument('--receipt')
    parser.add_argument('--run')
    args = parser.parse_args()
    archive.require(bool(args.receipt) == (args.action == 'restore'))
    archive.require(args.run is None or archive.RUN.fullmatch(args.run))
    config = archive.read(archive.nightly.private_file(archive.CONFIG/'config.json'))
    state = archive.directory(Path(config['state']))
    private = archive.directory(archive.CONFIG/'archive')
    policy = archive.nightly.private_file(private/'policy.json')
    rules = archive.read(policy)
    refs_path = archive.nightly.private_file(private/'references.json')
    refs = archive.read(refs_path)
    index = state/'raw-index'
    archive.regular(state/'controller.lock')
    with (state/'controller.lock').open('r') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        with archive.quiet() as renew:
            if args.action != 'plan':
                store = archive.Store(private)
                index.mkdir(mode=0o700, exist_ok=True)
                archive.directory(index)
                archive.sync(state)
            if args.action == 'restore':
                key = archive.hex_id(args.receipt)
                item = archive.read(index/(key+'.json'))['item']
                archive.require(archive.RUN.fullmatch(item['run']) and media.digest(archive.encode(item)) == key)
                transfer(store, index, state, config, item, refs, restore=True)
                renew()
                print('Verified restoration')
                return
            runs = []
            for run in sorted(state.iterdir()):
                if not archive.RUN.fullmatch(run.name) or args.run and args.run != run.name:
                    continue
                try:
                    status = archive.process(run, config, policy, state/'archive-index', None, 'plan',
                                             Path(rules['recovery']), renew)['status']
                    if status in ('expired', 'restored'):
                        checks = archive.worker_checks(archive.read(run/'results.json')['desktops'], config['builders'])
                        if not all(c.get('postcheckClean', True) for c in checks):
                            continue
                except archive.Retained:
                    continue
                if status in ('candidate', 'expired', 'restored'):
                    runs.append(run)
            counts, items = inventory(config, runs, refs)
            print(json.dumps(dict(runs=len(runs), counts=counts, expirableBytes=0)), flush=True)
            if args.action == 'archive':
                for item in items:
                    renew()
                    run = state/item['run']
                    archive.require(archive.read(policy) == rules and archive.read(refs_path) == refs
                                    and not os.path.lexists(run/'retain'))
                    key = transfer(store, index, state, config, item, refs)
                    print(json.dumps(dict(receipt=key)), flush=True)


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        sys.exit('Raw retention stopped: '+type(error).__name__)
