"""Runs on the target, beside the resident: many small jobs without a network round trip for each.

``python3 text_target.py JOB.json`` reads one job and writes its answer to the job's ``out`` file;
standard output only says how many items were handled. It decides nothing: the recipe compares.
"""
import concurrent.futures
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time
import urllib.request

ENDED = ('completed', 'failed', 'cancelled')


class Refused(Exception):
    """The resident's own error code."""


def call(method, params=None, timeout=60):
    reply = subprocess.run(['putgd-cli', '--params-stdin', method], input=json.dumps(params or {}).encode(),
                           capture_output=True, timeout=timeout)
    answer = json.loads(reply.stdout)
    if not answer.get('ok'):
        raise Refused(answer.get('error', {}).get('code', 'unknown'))
    return answer['result']


def until(predicate, seconds, step=.05):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = predicate()
        if value:
            return value
        time.sleep(step)
    raise TimeoutError()


def fetch(job):
    """Download pinned files into the cache once. A file is complete once it has its final name."""
    cache = Path(job['cache'])

    def one(name):
        target = cache / name
        if target.is_file():
            return 0
        target.parent.mkdir(parents=True, exist_ok=True)
        part = target.with_name(target.name + '.part-%d' % os.getpid())
        for attempt in range(3):
            try:
                with urllib.request.urlopen(job['base'] + name, timeout=30) as source:
                    part.write_bytes(source.read())
                part.rename(target)
                return 1
            except OSError:
                if attempt == 2:
                    raise
                time.sleep(1 + attempt)
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        return {'downloaded': sum(pool.map(one, job['names']))}


def finished(identity, seconds=45):
    return until(lambda: (r if (r := call('text.inspect', {'id': identity}))['state'] in ENDED else None), seconds)


def recognize(job):
    rows = {}
    for item in job['items']:
        row = {}
        try:
            params = {'source': 'file', 'path': item['path'], 'copy': False}
            if item.get('languages'):
                params['languages'] = item['languages']
            result = finished(call('text.recognize', params)['operationId'])
            row = {k: result.get(k) for k in ('state', 'text', 'codes', 'truncated', 'banded', 'timings',
                                              'characterCount', 'languagesUsed', 'languagesSkipped')}
            if item.get('words'):
                row['words'] = result.get('words')
            row['error'] = (result.get('error') or {}).get('code')
        except Refused as error:
            row = {'state': 'refused', 'error': str(error)}
        except TimeoutError:
            row = {'state': 'never ended', 'error': 'never ended'}
        rows[item['id']] = row
    return rows


def open_editor(path):
    def opened():
        try:
            return call('editor.open', {'source': 'file', 'path': path})['operationId']
        except Refused as error:
            if str(error) != 'editor_active':
                raise
    identity = until(opened, 15, .1)

    def ready():
        try:
            return call('editor.inspect', {'id': identity})
        except Refused as error:
            if str(error) != 'editor_starting':
                raise
    until(ready, 20, .1)
    return identity


def redact(job):
    """Quick redact each picture in the real editor and save a copy of it."""
    rows = {}
    for item in job['items']:
        identity = None
        try:
            identity = open_editor(item['path'])
            command = {'op': 'redactText', 'categories': item['categories'],
                       **{k: item[k] for k in ('terms', 'patterns') if item.get(k)}}
            applied = call('editor.apply', {'id': identity, 'commands': [command]})
            shapes = [s for s in call('editor.inspect', {'id': identity})['shapes'] if s.get('suggested')]
            call('editor.saveCopy', {'id': identity, 'path': item['saved'], 'overwrite': False})
            until(lambda: os.path.exists(item['saved']) and os.path.getsize(item['saved']), 15)
            row = {'marks': [{'kind': s['suggested'], 'rect': s['rect']} for s in shapes], 'counts': applied.get('counts'),
                   'skippedPatterns': applied.get('skippedPatterns', []), 'nameUnchecked': applied.get('nameUnchecked')}
        except Refused as error:
            row = {'error': str(error)}
        except TimeoutError:
            row = {'error': 'never ended'}
        finally:
            if identity:
                try:
                    call('editor.cancel', {'id': identity})
                except Refused:
                    pass
        rows[item['id']] = row
    return rows


def helpers():
    """put.gd's recognition helpers running now, by the exact file they were started from."""
    found = {}
    for entry in Path('/proc').glob('[0-9]*'):
        try:
            if (entry / 'exe').readlink().name == 'putgd-ocr' and entry.stat().st_uid == os.getuid():
                found[int(entry.name)] = (entry / 'stat').read_text().rsplit(') ', 1)[1].split()[19]
        except (FileNotFoundError, PermissionError, ProcessLookupError):
            continue
    return found


def helper_faults(job):
    """Break the running helper in several ways; record how the job ended and whether anything stayed."""
    import resource
    rows = {}
    for fault in job['faults']:
        before = set(helpers())
        started = time.monotonic()
        identity = call('text.recognize', {'source': 'file', 'path': job['path'], 'copy': False})['operationId']
        row = {}
        try:
            pid = until(lambda: next(iter(set(helpers()) - before), None), 10, .005)
            descriptor = os.pidfd_open(pid)
            # Past its own start: it has read the picture and is working.
            until(lambda: float((Path('/proc') / str(pid) / 'schedstat').read_text().split()[0]) > 150e6, 10, .01)
            row['reached'] = True
            if fault == 'crash':
                signal.pidfd_send_signal(descriptor, signal.SIGKILL)
            elif fault == 'hang':
                signal.pidfd_send_signal(descriptor, signal.SIGSTOP)
            elif fault == 'memory':
                resource.prlimit(pid, resource.RLIMIT_DATA, (1 << 20, 1 << 20))
            elif fault == 'cpu':
                resource.prlimit(pid, resource.RLIMIT_CPU, (1, 1))
            elif fault == 'cancel':
                call('text.cancel', {'id': identity})
            result = finished(identity, 40)
            row.update(state=result['state'], error=(result.get('error') or {}).get('code'),
                       text=bool(result.get('text')), seconds=round(time.monotonic() - started, 2))
            time.sleep(.5)
            row['left_running'] = len(set(helpers()) - before)
        except (TimeoutError, FileNotFoundError, ProcessLookupError) as error:
            row['lab'] = type(error).__name__
        except Refused as error:
            row['error'] = str(error)
        rows[fault] = row
    # The next ordinary job must work: a fault may not leave the service stuck.
    after = finished(call('text.recognize', {'source': 'file', 'path': job['good'], 'copy': False})['operationId'])
    rows['afterwards'] = {'state': after['state'], 'text': after.get('text')}
    return rows


def matchers():
    found = set()
    for entry in Path('/proc').glob('[0-9]*'):
        try:
            if entry.stat().st_uid == os.getuid() and b'--match-patterns' in (entry / 'cmdline').read_bytes().split(b'\0'):
                found.add(int(entry.name))
        except (FileNotFoundError, PermissionError, ProcessLookupError):
            continue
    return found


def runaway(job):
    """Quick redact with patterns that never finish, watching the matcher process the whole time."""
    import threading
    rows = {}
    for item in job['items']:
        identity, seen, stop = open_editor(item['path']), set(), threading.Event()

        def watch():
            while not stop.wait(.004):
                seen.update(matchers())
        watcher = threading.Thread(target=watch)
        watcher.start()
        row, started = {}, time.monotonic()
        try:
            command = {'op': 'redactText', 'categories': item['categories'],
                       **{k: item[k] for k in ('terms', 'patterns') if item.get(k)}}
            if item.get('close_early'):
                with subprocess.Popen(['putgd-cli', '--params-stdin', 'editor.apply'], stdin=subprocess.PIPE,
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as process:
                    process.stdin.write(json.dumps({'id': identity, 'commands': [command]}).encode())
                    process.stdin.close()
                    try:
                        until(matchers, 15, .003)
                        row['closed_while_matching'] = True
                    except TimeoutError:
                        row['closed_while_matching'] = False
                    call('editor.cancel', {'id': identity})
                    process.wait(timeout=30)
                time.sleep(1)
            else:
                applied = call('editor.apply', {'id': identity, 'commands': [command]})
                row.update(skipped=applied.get('skippedPatterns', []), seconds=round(time.monotonic() - started, 2),
                           counts=applied.get('counts'))
                row['kinds'] = sorted({s['suggested'] for s in call('editor.inspect', {'id': identity})['shapes']
                                       if s.get('suggested')})
        except Refused as error:
            row['error'] = str(error)
        finally:
            stop.set()
            watcher.join()
            if not item.get('close_early'):
                try:
                    call('editor.cancel', {'id': identity})
                except Refused:
                    pass
        row.update(matchers=len(seen), left_running=len(matchers()))
        rows[item['id']] = row
    return rows


def newer_copy(job):
    """A person copies something else while recognition is still running."""
    identity = call('text.recognize', {'source': 'file', 'path': job['path'], 'copy': True})['operationId']
    owner = subprocess.Popen(job['owner'], stdin=open(job['newer'], 'rb'), stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, start_new_session=True)
    newer = Path(job['newer']).read_bytes()

    def holds():
        read = subprocess.run(job['reader'], capture_output=True, timeout=3)
        return read.returncode == 0 and read.stdout == newer
    try:
        until(holds, 5, .02)
        in_time = call('text.inspect', {'id': identity})['state'] not in ENDED
        done = finished(identity)
        return {'copied_while_reading': in_time, 'state': done['state'], 'copyStatus': done.get('copyStatus'),
                'text': bool(done.get('text')), 'owner': owner.pid}
    except TimeoutError:
        return {'copied_while_reading': False, 'state': 'the other copy was not taken', 'owner': owner.pid}


def scan(job):
    """Which files hold any of the needles. Nothing but paths and counts leaves this function."""
    needles = [bytes.fromhex(value) for value in job['needles']]
    skip, own = [Path(p) for p in job['skip']], os.getuid()
    rows = {'read': 0, 'unread': [], 'holding': []}
    for root in job['roots']:
        for folder, names, files in os.walk(root, followlinks=False):
            here = Path(folder)
            names[:] = [n for n in names if here / n not in skip and not (here / n).is_symlink()]
            for name in files:
                path = here / name
                try:
                    info = path.lstat()
                    if path in skip or info.st_uid != own or (info.st_mode & 0o170000) != 0o100000:
                        continue
                    if root == '/tmp' and info.st_mtime < job['since']:
                        continue
                    if info.st_size > 256 << 20:
                        rows['unread'].append(str(path))
                        continue
                    data = path.read_bytes()
                except FileNotFoundError:
                    continue
                except OSError:
                    rows['unread'].append(str(path))
                    continue
                rows['read'] += 1
                if path.suffix == '.zip':
                    import io
                    import zipfile
                    with zipfile.ZipFile(io.BytesIO(data)) as bundle:
                        data = b'\0'.join([data] + [bundle.read(n) for n in bundle.namelist()])
                if any(needle in data for needle in needles):
                    rows['holding'].append(str(path))
    journal = subprocess.run(['journalctl', '--user', '--no-pager', '--since', '@%d' % int(job['since']), '--output=cat',
                              '_UID=%d' % own], capture_output=True, timeout=30)
    rows.update(journal_read=journal.returncode == 0, journal_bytes=len(journal.stdout),
                journal_holding=any(needle in journal.stdout for needle in needles))
    return rows


JOBS = dict(fetch=fetch, recognize=recognize, redact=redact, helper_faults=helper_faults, runaway=runaway,
            newer_copy=newer_copy, scan=scan)


def main():
    job = json.loads(Path(sys.argv[1]).read_text())
    answer = JOBS[job['do']](job)
    with open(job['out'], 'x') as out:
        json.dump(answer, out)
    print(json.dumps({'done': job['do'], 'items': len(answer)}))


if __name__ == '__main__':
    main()
