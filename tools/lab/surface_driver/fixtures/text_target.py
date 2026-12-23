"""Runs on the target, beside the resident: many small jobs without a network round trip for each.

``python3 text_target.py JOB.json`` reads one job and writes its answer to the job's ``out`` file;
standard output only says how many items were handled. It decides nothing: the recipe compares.
"""
import base64
import concurrent.futures
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time
import urllib.error
import urllib.request

ENDED = ('completed', 'failed', 'cancelled')


class Refused(Exception):
    """The resident's own error code; ``said`` also has what was asked and the resident's words."""

    def __init__(self, code, method='', message=''):
        super().__init__(code)
        self.said = ' '.join(filter(None, (code, method and 'to ' + method, message and '(' + message + ')')))


def call(method, params=None, timeout=60):
    reply = subprocess.run(['putgd-cli', '--params-stdin', method], input=json.dumps(params or {}).encode(),
                           capture_output=True, timeout=timeout)
    answer = json.loads(reply.stdout)
    if not answer.get('ok'):
        error = answer.get('error', {})
        raise Refused(error.get('code', 'unknown'), method, error.get('message', ''))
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
            params = {'source': item.get('source', 'file'), 'copy': bool(item.get('copy'))}
            if params['source'] == 'file':
                params['path'] = item['path']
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
    try:
        until(ready, 20, .1)
    except (Refused, TimeoutError):
        close_editor(identity)  # only one can be open: left there, it would stop every later page
        raise
    return identity


def close_editor(identity):
    """Cancel it, waiting for a save or a copy to end; what the resident says when it stays open."""
    def cancelled():
        try:
            call('editor.cancel', {'id': identity})
        except Refused as error:
            if str(error) == 'editor_busy':
                said.append(error.said)
                return False
        return True  # any other refusal: it is ending or has ended
    said = []
    try:
        until(cancelled, 15, .1)
    except TimeoutError:
        return said[-1]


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
            row = {'error': error.said}
        except TimeoutError:
            row = {'error': 'never ended'}
        if identity and (stuck := close_editor(identity)):
            row['error'] = '; '.join(filter(None, (row.get('error'), 'the editor stayed open: ' + stuck)))
        rows[item['id']] = row
    return rows


def suggestions(job):
    """Delete one suggested mark, run Quick redact again, undo, then remove all suggestions."""
    identity = open_editor(job['path'])
    command = {'op': 'redactText', 'categories': job['categories']}
    apply = lambda **c: call('editor.apply', {'id': identity, 'commands': [c]})
    marks = lambda: [s for s in call('editor.inspect', {'id': identity})['shapes'] if s['kind'] == 'redact']
    suggested = lambda: [s for s in marks() if s.get('suggested')]
    try:
        apply(**command)
        first = suggested()
        apply(op='remove', shapeId=first[0]['id'])
        apply(**command)
        again = len(suggested())
        apply(op='undo')
        undone = len(suggested())
        apply(op='add', shape={'kind': 'redact', 'rect': [700, 500, 60, 30]})
        call('editor.view', {'id': identity, 'action': 'removeSuggestions'})
        kept = ['suggested' if s.get('suggested') else 'drawn' for s in marks()]
        return {'first': len(first), 'again': again, 'undone': undone, 'kept': kept}
    finally:
        call('editor.cancel', {'id': identity})


def resident(job):
    """The process that owns this run's private socket."""
    import socket
    import struct
    with socket.socket(socket.AF_UNIX) as peer:
        peer.connect(job['socket'])
        return struct.unpack('3i', peer.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))[0]


def listening(job):
    """That process, or None when put.gd is gone, with its socket left behind or not."""
    try:
        return {'pid': resident(job)}
    except (ConnectionRefusedError, FileNotFoundError):
        return {'pid': None}


def helpers(parent):
    """The resident's recognition helpers. Name and parent stay readable when the helper has locked itself away."""
    found = set()
    for entry in Path('/proc').glob('[0-9]*'):
        try:
            head, tail = (entry / 'stat').read_text().rsplit(') ', 1)
        except (FileNotFoundError, ProcessLookupError):
            continue
        fields = tail.split()
        if head.split('(', 1)[1] == 'putgd-ocr' and int(fields[1]) == parent and fields[0] != 'Z':
            found.add(int(entry.name))
    return found


def worked(pid):
    """Processor time PID has used, in clock ticks."""
    return sum(map(int, (Path('/proc') / str(pid) / 'stat').read_text().rsplit(') ', 1)[1].split()[11:13]))


# What stands where put.gd looks for its text helper. It becomes the real one, once the fault asked for is in place,
# or answers in the helper's own protocol (one JSON object per line) with something the real one never says.
# Visible words with one of each kind of character nobody can see between them: control characters, the two ways to turn
# text around, zero-width characters, a byte order mark, a soft hyphen, a hidden tag letter.
INVISIBLE = 'pre\x01fix\x7f \x85\u202eev\u200bil\u202c \u2066su\u2060ff\ufeffix\u2069\xad\U000e0041 stays'
INVISIBLE_CODE = 'co\x02de\u202e in\u200b the\u200d pic\u2067ture\U000e0042'

STAND_IN = r"""#!/usr/bin/python3 -I
import ctypes,hashlib,json,os,struct,sys
# helpers() finds it by this name. NixOS's Python is started by a wrapper, which leaves its own name here (#3429).
open('/proc/self/comm','w').write('putgd-ocr')
real,data,mode=REAL,DATA,open(MODE).read()
arguments=sys.argv[1:]
if '--version-json' in arguments or '--ort-probe' in arguments or '--verify-model' in arguments:
    mode='none'
def say(kind,number,payload):
    os.write(1,json.dumps(dict(version=1,type=kind,sequence=str(number),payload=payload)).encode()+b'\n')
if mode in ('wrong build','junk result','too much','invisible characters'):
    asked=json.loads(sys.stdin.buffer.readline())['payload']
    who={k:asked[k] for k in ('role','nonce','generation')}
    build=dict(asked['build'])
    if mode=='wrong build':
        name=next(k for k in sorted(build) if isinstance(build[k],str) and build[k])
        build[name]=build[name][:-1]+('0' if build[name][-1]!='0' else '1')
    say('ready',1,dict(who,build=build))
    if json.loads(sys.stdin.buffer.readline() or b'{}').get('type')!='activate':
        sys.exit(0)
    out=b'{"text":7}' if mode=='junk result' else b'x'*(8*1024*1024+1)
    if mode=='invisible characters':
        code=dict(format='QRCode',kind='text',length=40,quad=[[1,9],[9,9],[9,19],[1,19]],text=ANSWER[1])
        out=json.dumps(dict(text=ANSWER[0],lineTops=[2],words=[],candidates=[],codes=[code],truncated=False,banded=False,
                            languagesUsed=['eng'],languagesSkipped=[],timings=dict(engineStartMs=1,recognizeMs=1))).encode()
    os.ftruncate(4,len(out)) if mode=='too much' else os.write(4,out)
    say('checkpoint',2,dict(who,ok=True,bytes=str(len(out)),sha256=hashlib.sha256(out).hexdigest()))
    sys.stdin.buffer.readline()
    sys.exit(0)
if mode=='junk line':
    os.write(1,b'\xff\xff\xff\xff\n')
if mode in ('missing data','corrupt data'):
    os.environ['PUTGD_TEXT_DATA']=data+'/'+mode.split()[0]
    arguments=['--engine','tesseract']
if mode=='no confinement':
    # The three Landlock calls (444 to 446) answer "not permitted", as on a system that forbids them.
    rows=[(0x20,0,0,0),(0x35,0,2,444),(0x25,1,0,446),(0x06,0,0,0x00050001),(0x06,0,0,0x7fff0000)]
    program=ctypes.create_string_buffer(b''.join(struct.pack('HBBI',*r) for r in rows))
    class Filter(ctypes.Structure):
        _fields_=[('length',ctypes.c_ushort),('rows',ctypes.c_void_p)]
    libc=ctypes.CDLL(None,use_errno=True)
    libc.prctl.argtypes=[ctypes.c_int]+[ctypes.c_ulong]*4
    if libc.prctl(38,1,0,0,0) or libc.prctl(22,2,ctypes.addressof(Filter(len(rows),ctypes.addressof(program))),0,0):
        sys.exit(9)
os.execv(real,[real,*arguments])
"""


def filters(pid):
    return int(next(line.split()[1] for line in (Path('/proc') / str(pid) / 'status').read_text().splitlines()
                    if line.startswith('Seccomp_filters:')))


# Where an AppImage lies unpacked: beside its start script on a builder's own screen (map_suite/suite.py), under the home folder in a guest (lab.py).
BESIDE, UNPACKED = 'image/squashfs-root', 'putgd-lab/appimage/squashfs-root'
# What the image's own AppRun sets for every program in it.
FROM_IMAGE = """#!/bin/sh
root=ROOT
export LD_LIBRARY_PATH="$root/usr/lib:$root/usr/lib/putgd${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$root/usr/plugins:$root/usr/lib/qt6/plugins${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
exec "$root/usr/bin/putgd" "$@"
"""


def stand_in(job):
    """A copy of put.gd whose text helper can be told to misbehave: only the resident's file is copied, the rest are links."""
    import shutil
    import shlex
    root, mode = Path(job['root']), Path(job['mode'])
    # An AppImage is started by a script and brings its helper in a mount of its own, where nothing can be put in its place.
    # The same files are unpacked beside it, so the copy is made of those.
    started = Path(job['resident'])
    from_image = started.name == 'putgd-launcher' and started.read_bytes()[:2] == b'#!'
    if from_image:
        image = next((i for i in (started.parent / BESIDE / 'usr/bin/putgd', Path.home() / UNPACKED / 'usr/bin/putgd') if i.is_file()), None)
        if not image:   # a copy of the script would start put.gd with its own helper, and nothing would go wrong
            raise SystemExit('the unpacked files of the AppImage are not on this machine')
        job = dict(job, resident=str(image))
    bin_dir = Path(job['resident']).resolve().parent
    (root / 'usr/bin').mkdir(parents=True)
    for entry in bin_dir.parent.iterdir():
        if entry.name != 'bin':
            (root / 'usr' / entry.name).symlink_to(entry)
    resident_file = Path(job['resident']).resolve()
    for entry in bin_dir.iterdir():
        if entry.name not in (resident_file.name, 'putgd-ocr'):
            (root / 'usr/bin' / entry.name).symlink_to(entry)
    shutil.copy2(resident_file, root / 'usr/bin' / resident_file.name)
    for kind in ('missing', 'corrupt'):
        (root / 'data' / kind).mkdir(parents=True)
    (root / 'data/corrupt/eng.traineddata').write_bytes(b'not a Tesseract language file')
    mode.write_text('none')
    helper = root / 'usr/bin/putgd-ocr'
    # NixOS has no /usr/bin/python3 (#3189): the Python that runs this.
    helper.write_text(STAND_IN.replace('/usr/bin/python3', sys.executable, 1).replace('REAL', repr(str(bin_dir / 'putgd-ocr')), 1).replace('DATA', repr(str(root / 'data')), 1)
                      .replace('MODE', repr(str(mode)), 1)
                      .replace('=ANSWER[1]', '=' + repr(INVISIBLE_CODE), 1).replace('=ANSWER[0]', '=' + repr(INVISIBLE), 1))
    helper.chmod(0o700)
    if from_image:
        start = root / 'start'
        start.write_text(FROM_IMAGE.replace('ROOT', shlex.quote(str(root)), 1))
        start.chmod(0o700)
        return {'resident': str(start)}
    return {'resident': str(root / 'usr/bin' / resident_file.name)}


# Faults put into the real helper while it works; every other name is told to the stand-in before the job starts.
RUNNING = {'crash', 'hang', 'memory', 'processor time', 'file size', 'open files', 'cancel', 'put.gd killed'}


def helper_faults(job):
    """Break the running helper in several ways; record how the job ended and whether anything stayed."""
    import resource
    import select
    rows, parent = {}, resident(job)
    for fault in job['faults']:
        before = helpers(parent)
        Path(job['mode']).write_text('none' if fault in RUNNING else fault)
        started = time.monotonic()
        identity = call('text.recognize', {'source': 'file', 'path': job['path'], 'copy': False})['operationId']
        row = {}
        try:
            pid = until(lambda: next(iter(helpers(parent) - before), None), 10, .002)
            descriptor = os.pidfd_open(pid)
            gone = lambda: bool(select.select([descriptor], [], [], 0)[0])
            limit = lambda which, value: resource.prlimit(pid, which, (value, value))
            if fault in RUNNING:
                # Confined first: its own start sets its limits. Then it has read the picture and is working.
                until(lambda: filters(pid) > filters(parent), 10, .002)
                if fault not in ('memory', 'open files'):
                    until(lambda: worked(pid) >= (110 if fault == 'processor time' else 15), 10, .01)
                row['reached'] = True
            if fault == 'crash':
                signal.pidfd_send_signal(descriptor, signal.SIGKILL)
            elif fault == 'hang':
                signal.pidfd_send_signal(descriptor, signal.SIGSTOP)
            elif fault == 'memory':
                limit(resource.RLIMIT_DATA, 32 << 20)
            elif fault == 'processor time':
                limit(resource.RLIMIT_CPU, 1)
            elif fault == 'file size':
                limit(resource.RLIMIT_FSIZE, 1)
            elif fault == 'open files':
                limit(resource.RLIMIT_NOFILE, 5)
            elif fault == 'cancel':
                call('text.cancel', {'id': identity})
            elif fault == 'put.gd killed':
                owner = os.pidfd_open(parent)
                signal.pidfd_send_signal(owner, signal.SIGKILL)
                until(lambda: bool(select.select([owner], [], [], 0)[0]), 10, .05)
                until(gone, 10, .02)
                rows[fault] = dict(row, state='failed', error='put.gd is gone', text=False, left_running=0,
                                   seconds=round(time.monotonic() - started, 2))
                return rows
            result = finished(identity, 40)
            row.update(state=result['state'], error=(result.get('error') or {}).get('code'),
                       text=bool(result.get('text')), seconds=round(time.monotonic() - started, 2))
            until(gone, 5, .05)
            row['left_running'] = len(helpers(parent) - before)
        except (TimeoutError, FileNotFoundError, ProcessLookupError, PermissionError) as error:
            row['lab'] = type(error).__name__
        except Refused as error:
            row['error'] = str(error)
        rows[fault] = row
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
                if item.get('saved'):
                    call('editor.saveCopy', {'id': identity, 'path': item['saved'], 'overwrite': False})
                    until(lambda: os.path.exists(item['saved']) and os.path.getsize(item['saved']), 15)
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
    """A person copies something else while recognition is still running (or, for the red run, just before)."""
    newer = Path(job['newer']).read_bytes()

    def copy():
        return subprocess.Popen(job['owner'], stdin=open(job['newer'], 'rb'), stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL, start_new_session=True)

    def holds():
        read = subprocess.run(job['reader'], capture_output=True, timeout=3)
        return read.returncode == 0 and read.stdout == newer
    owner = None
    if job['first']:
        owner = copy()
        until(holds, 5, .02)
    identity = call('text.recognize', {'source': 'file', 'path': job['path'], 'copy': True})['operationId']
    if not owner:
        owner = copy()
        until(holds, 5, .02)
    in_time = call('text.inspect', {'id': identity})['state'] not in ENDED
    done = finished(identity)
    time.sleep(.5)
    return {'copied_while_reading': in_time, 'state': done['state'], 'copyStatus': done.get('copyStatus'),
            'text': bool(done.get('text')), 'owner': owner.pid}


def covered_word(job):
    """Read a page in the editor, cover WORD (add, move or redo a mark), read again and copy everything."""
    identity = open_editor(job['path'])

    def apply(**command):
        return call('editor.apply', {'id': identity, 'commands': [command]})

    def read(before=None):
        call('editor.recognize', {'id': identity})
        return until(lambda: (t if (t := call('editor.inspect', {'id': identity}).get('text') or {}).get('result')
                              and t['result'] != before else None), 30)

    def refused(method, result):
        try:
            call(method, {'id': identity, 'result': result, 'all': True})
            return 'accepted'
        except Refused as error:
            return str(error)
    has = lambda state: any(job['word'] in w['text'] for w in state.get('words') or [])
    try:
        first = read()
        word = next((w for w in first.get('words') or [] if job['word'] in w['text']), None)
        if not word:
            return {'before': False}
        x, y, w, h = word['rect']
        # Without a mark at all the editor has no reason to read again, so a broken run covers an empty corner instead.
        over = [x - 3, y - 3, w + 6, h + 6] if job['mark'] else [1000, 10, 60, 30]
        if job['moment'] == 'moved':
            apply(op='add', shape={'kind': 'redact', 'rect': [1100, 10, 60, 30]})
            mark = next(s['id'] for s in call('editor.inspect', {'id': identity})['shapes'] if s['kind'] == 'redact')
            first = read(first['result'])
            apply(op='update', shapeId=mark, shape={'rect': over})
        else:
            apply(op='add', shape={'kind': 'redact', 'rect': over})
            if job['moment'] == 'redone':
                apply(op='undo')
                first = read(first['result'])
                apply(op='redo')
        old = first['result']
        now = read(old)
        call('editor.selectText', {'id': identity, 'result': now['result'], 'all': True})
        call('editor.copyText', {'id': identity, 'result': now['result'], 'all': True})
        time.sleep(.5)
        everything = json.dumps(call('editor.inspect', {'id': identity}))
        return {'before': True, 'inspect': has(now) or job['word'] in everything,
                'stale_select': refused('editor.selectText', old), 'stale_copy': refused('editor.copyText', old)}
    finally:
        call('editor.cancel', {'id': identity})


PICTURES = (b'\x89PNG\r\n\x1a\n', b'\xff\xd8\xff', b'BM', b'PGTJ')


def scan(job):
    """Which files hold any of the needles. Nothing but counts and paths inside this run leaves this function."""
    import io
    import zipfile
    needles = [bytes.fromhex(value) for value in job['needles']]
    skip, own = {Path(p) for p in job['skip']}, os.getuid()

    def open_folder(path):
        try:
            return path not in skip and not path.is_symlink()
        except OSError:     # Another program's dead mount in /tmp; nothing can be read there.
            return False
    rows = {'read': 0, 'unread': 0, 'holding': [], 'databases': 0, 'logs': 0, 'pictures': 0}
    for root in job['roots']:
        for folder, names, files in os.walk(root, followlinks=False):
            here = Path(folder)
            names[:] = [n for n in names if open_folder(here / n)]
            for name in files:
                path = here / name
                try:
                    info = path.lstat()
                    if path in skip or info.st_uid != own or (info.st_mode & 0o170000) != 0o100000:
                        continue
                    if root != job['roots'][0] and info.st_mtime < job['since']:
                        continue
                    if info.st_size > 256 << 20:
                        rows['unread'] += 1
                        continue
                    data = path.read_bytes()
                except FileNotFoundError:
                    continue
                except OSError:
                    rows['unread'] += 1
                    continue
                rows['read'] += 1
                ours = root == job['roots'][0] and not any(part.startswith('fx-') for part in path.parts)
                rows['databases'] += ours and data.startswith(b'SQLite format 3')
                rows['logs'] += ours and path.suffix == '.jsonl'
                rows['pictures'] += ours and data.startswith(PICTURES)
                if str(path) == job['bundle']:
                    with zipfile.ZipFile(io.BytesIO(data)) as bundle:
                        data = b'\0'.join(bundle.read(n) for n in bundle.namelist())
                if any(needle in data for needle in needles):
                    rows['holding'].append(path.name)
    journal = subprocess.run(['journalctl', '--no-pager', '--since', '@%d' % int(job['since']), '--output=cat', '_UID=%d' % own],
                             capture_output=True, timeout=30)
    rows.update(journal_read=journal.returncode == 0, journal_bytes=len(journal.stdout),
                journal_holding=any(needle in journal.stdout for needle in needles))
    return rows


def download(job):
    """What a visitor gets from the local server, in base64."""
    try:
        with urllib.request.urlopen(job['url'], timeout=30) as reply:
            return {'status': reply.status, 'data': base64.b64encode(reply.read()).decode()}
    except urllib.error.HTTPError as error:
        return {'status': error.code, 'data': ''}


def replace(job):
    """Put other bytes at an address of the local server, for a run that must fail."""
    if not job['url'].startswith('http://127.0.0.1:'):
        raise ValueError('only the local server')
    request = urllib.request.Request(job['url'], data=base64.b64decode(job['data']), method='PUT', headers={'Content-Type': 'text/html'})
    with urllib.request.urlopen(request, timeout=30) as reply:
        return {'status': reply.status}


JOBS = dict(download=download, replace=replace, fetch=fetch, recognize=recognize, redact=redact, listening=listening, helper_faults=helper_faults, runaway=runaway, stand_in=stand_in,
            newer_copy=newer_copy, scan=scan, suggestions=suggestions,
            covered_word=covered_word)


def main():
    job = json.loads(Path(sys.argv[1]).read_text())
    answer = JOBS[job['do']](job)
    with open(job['out'], 'x') as out:
        json.dump(answer, out)
    print(json.dumps({'done': job['do'], 'items': len(answer)}))


if __name__ == '__main__':
    main()
