#!/usr/bin/env python3
"""Runs inside a test guest, as its desktop user: in_guest.py COMMAND [JSON]. Prints one JSON object.

put.gd is used the way its owner uses it: the default folders, the real desktop session, no private
profile. Standard library only, because the guest may have nothing else. Exit status 3 with
{"error": ...} means this script could not look or act; it never decides whether put.gd is right.
"""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import socket
import sqlite3
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zlib

HOME = Path.home()
RUNTIME = Path('/run/user') / str(os.getuid())
SOCKET = RUNTIME / 'putgd/session.sock'
CONFIG, DATA = HOME / '.config/putgd', HOME / '.local/share/putgd'
STATE, CACHE = HOME / '.local/state/putgd', HOME / '.cache/putgd'
AUTOSTART, LOGIN_SCRIPT = HOME / '.config/autostart/putgd.desktop', DATA / 'login/start.sh'
MENU = DATA / 'file-manager'     # what put.gd's entries in the file managers' menus need; no data of the user
WORK = HOME / 'map-check'
ACCESS, SECRET = 'SYNTHETICMAPSUITE', 'synthetic-map-suite-secret'
PROFILE = 'map-suite'


class CannotLook(RuntimeError):
    pass


class Covered(CannotLook):
    """Another program's window is over a control; OVER says which program's, and where."""
    over = None


class Ended(CannotLook):
    """put.gd itself ended the work, but not well."""


class Gone(CannotLook):
    """A program, a window or a part of one that was there a moment ago."""


class Refused(CannotLook):
    def __init__(self, method, error):
        super().__init__('%s was refused: %s' % (method, error['code']))
        self.code, self.message = error['code'], error['message']


def digest(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def wait(look, what, seconds):
    end = time.monotonic() + seconds
    while True:
        try:
            found = look()
        except Gone:
            found = None
        if found:
            return found
        if time.monotonic() > end:
            raise CannotLook(what + ' did not happen in %d s' % seconds)
        time.sleep(.25)


def call(method, params=None, timeout=60):
    """One request to the running put.gd. While it is still starting up it says so; its own client asks again as well."""
    end = time.monotonic() + 30
    while True:
        try:
            return ask(method, params, timeout)
        except Refused as error:
            if error.code != 'initializing' or time.monotonic() > end:
                raise
        time.sleep(.5)


def ask(method, params, timeout):
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(timeout)
        connection.connect(str(SOCKET))
        connection.sendall(json.dumps(dict(schemaVersion=1, requestId='map-suite', session=str(SOCKET), method=method,
                                           params=params or {})).encode() + b'\n')
        reply = json.loads(connection.makefile('rb').readline())
    if not reply['ok']:
        raise Refused(method, reply['error'])
    return reply['result']


def processes(wait=0, gone=0):
    """Every process of put.gd that this user runs, by its program file: at once, or up to WAIT s for one, or GONE s for none."""
    end = time.monotonic() + (wait or gone)
    while True:
        found = running_now()
        if time.monotonic() > end or (found and wait) or (not found and gone):
            return found
        time.sleep(.25)


def running_now():
    found = []
    for entry in Path('/proc').glob('[0-9]*'):
        try:
            if entry.stat().st_uid != os.getuid():
                continue
            program = os.readlink(entry / 'exe')
            if not re.match(r'putgd', os.path.basename(program)):
                continue
            environment = (entry / 'environ').read_bytes().split(b'\0')
            image = next((os.fsdecode(v[9:]) for v in environment if v.startswith(b'APPIMAGE=')), None)
            found.append(dict(pid=int(entry.name), program=program.removesuffix(' (deleted)'), appimage=image,
                              deleted=program.endswith(' (deleted)'), sha256=digest(entry / 'exe'),
                              arguments=[os.fsdecode(a) for a in (entry / 'cmdline').read_bytes().split(b'\0')[1:] if a]))
        except OSError:
            continue  # it ended meanwhile
    return sorted(found, key=lambda p: p['pid'])


def user_units(*arguments):
    return subprocess.run(['systemctl', '--user', *arguments], capture_output=True, text=True, check=False).stdout


def start(program='/usr/bin/putgd', arguments=('--background',), environment=None):
    """Start put.gd in the desktop session, as a menu entry would, and wait until it answers."""
    if processes():
        raise CannotLook('put.gd is running already')
    # ExitType: as for a program from the menu, what it leaves running when it restarts itself is not killed with it.
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--property=ExitType=cgroup', '--unit=map-app-%d' % time.time(),
                    '--setenv=PUTGD_VERSION_COUNT=0', *['--setenv=%s=%s' % pair for pair in (environment or {}).items()], program,
                    *arguments], check=True, capture_output=True)
    return ready()


def ready(seconds=60):
    def answers():
        try:
            return SOCKET.exists() and call('diagnostics').get('journalReady')
        except (OSError, ValueError, CannotLook):
            return False
    wait(answers, 'put.gd answering after its start', seconds)
    return dict(build=call('update.status')['build'], processes=processes())


def comes_up(seconds=60):
    """ready() for a put.gd that something else started: that it doesn't answer is what was looked for, not trouble in looking."""
    try:
        return ready(seconds)
    except (OSError, ValueError, CannotLook) as error:
        return dict(trouble=str(error) or type(error).__name__)


def mounts():
    """The running AppImages' own mounts of this user."""
    return sorted(line.split()[4] for line in Path('/proc/self/mountinfo').read_text().splitlines() if '/.mount_' in line)


def install_update(**parameters):
    """Download and install, followed to its end; put.gd's own account of it."""
    call('update.install', dict(confirm=True, **parameters))
    return wait(lambda: (s := call('update.status')['install']) and not s['running'] and s, 'the update ending', 900)


def refusal(show=False, **parameters):
    """The code and words put.gd refuses an update with, at once or at its end; None when it installed it."""
    try:
        done = install_update(**parameters)
    except Refused as error:
        return dict(code=error.code, message=error.message)
    if done['state'] == 'installed':
        return None
    found = dict(code=done['error']['code'], message=done['error']['message'], details=done['error'].get('details'))
    if show:
        call('ui.show', dict(view='updates'))
        found['shown'] = window('put.gd')
    return found


def slow_upload(seconds):
    """An upload that is still running: the test server keeps it waiting."""
    s3()
    (WORK / 's3/control.json').write_text(json.dumps(dict(stallSeconds=seconds)))
    if seconds:
        call('upload.files', dict(paths=[str(WORK / 'synthetic.png')], profileId=PROFILE))
        time.sleep(2)
    return {}


def restart_update():
    """Restart put.gd after an update: the new program answers and the old one is gone."""
    old = [p['pid'] for p in processes()]
    call('update.restart', dict(confirm=True))
    return restarted(old)


def restarted(old):
    """Wait until none of the processes OLD is left and a new put.gd answers."""
    old = set(old)
    wait(lambda: (now := {p['pid'] for p in processes()}) and not now & old, 'the old put.gd ending', 40)
    return ready()


def mirror(folder, mode):
    """The loopback mirror's address, serving FOLDER in MODE."""
    folder = WORK / folder
    (folder / 'mode').write_text(mode)
    unit = 'map-mirror-%s.service' % folder.name
    if 'active' not in user_units('is-active', unit).split():
        (folder / 'port').unlink(missing_ok=True)
        subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit, 'python3', str(WORK / 'mirror.py'),
                        str(folder)], check=True, capture_output=True)
    wait(lambda: (folder / 'port').exists() and (folder / 'port').read_text(), 'the test mirror starting', 15)
    return 'http://127.0.0.1:' + (folder / 'port').read_text()


def requests(folder):
    path = WORK / folder / 'requests.jsonl'
    return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []


def quit_app():
    call('ui.quit')
    wait(lambda: not processes(), 'put.gd ending after Quit', 25)
    return {}


def patch(change):
    revision = call('settings.get')['metadata']['observedRevision']
    call('settings.patch', dict(expectedRevision=revision, patch=change))
    if not call('settings.get')['metadata']['validation']['ok']:
        raise CannotLook('the settings are invalid after the change')


def picture(path, width=320, height=200):
    rows = b''.join(b'\0' + b''.join(bytes((x * 255 // width, y * 255 // height, 160)) for x in range(width))
                    for y in range(height))
    chunk = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                     + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


def ended(operation, what='the operation ending', seconds=60):
    return wait(lambda: (s := call('operation.inspect', dict(id=operation)))['state'] in
                ('completed', 'failed', 'cancelled', 'partial', 'interrupted') and s, what, seconds)


def finished(operation, seconds=60):
    found = ended(operation, seconds=seconds)
    if found['state'] != 'completed':
        raise Ended('the operation ended %s: %s' % (found['state'], (found.get('error') or {}).get('code')))
    return found


def s3():
    """The loopback S3 server's address, started when it does not run."""
    port = WORK / 's3/port'
    if 'active' not in user_units('is-active', 'map-s3.service').split():
        port.unlink(missing_ok=True)
        (WORK / 's3').mkdir(parents=True, exist_ok=True)
        (WORK / 's3/control.json').write_text('{}')
        subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=map-s3', 'python3',
                        str(WORK / 's3_server.py'), str(WORK / 's3')], check=True, capture_output=True)
    wait(lambda: port.exists() and port.read_text().strip(), 'the test server starting', 15)
    return 'http://127.0.0.1:' + port.read_text().strip()


def seed(capture=True):
    """Use put.gd a little: settings that are not the defaults, one upload and one capture kept locally."""
    endpoint = s3()
    destination = dict(id=PROFILE, label='Test server', provider='s3', credentials=dict(mode='session', reference=None),
                       settings=dict(aclMode='public-read', addressing='path', bucket='fixture', connectTimeoutMs=5000,
                                     endpoint=endpoint, lowSpeedBytesPerSecond=1, lowSpeedTimeSeconds=60,
                                     objectPrefix='map/', publicUrlBase=endpoint + '/fixture', region='us-east-1',
                                     requestTimeoutMs=60000, storageClass='STANDARD'))
    patch(dict(profiles=[destination], archive=dict(keepUploads=True, root=str(WORK / 'archive')),
               actions=dict(desktop=dict(destination='local', profileId=None)),
               preferences=dict(appearance=dict(theme='dark'), uploadClipboardBehavior='list')))
    store_key()
    picture(WORK / 'synthetic.png')
    reply = call('upload.files', dict(paths=[str(WORK / 'synthetic.png')], profileId=PROFILE), timeout=120)
    finished(reply.get('operationId') or reply['operations'][0]['operationId'])
    if capture:
        finished(call('action.invoke', dict(action='desktop'))['operationId'])
    return state_of_user()


OLD_CONFIG, OLD_DATA = CONFIG / 'putgd', DATA / 'putgd'     # where put.gd kept its files until October 2026


def october(program, rows):
    """Use put.gd of October 2026: its own settings, an upload cleared from History, one that failed, two kept; ROWS entries; one deleted."""
    def begin():
        subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=map-old-%d' % time.time(), program], check=True, capture_output=True)

        def answers():
            try:
                return SOCKET.exists() and call('settings.get')
            except (OSError, ValueError, CannotLook):
                return None
        try:
            return wait(answers, 'the old put.gd answering', 60)
        except CannotLook:      # whether that was this system or put.gd: what both say, into the run's log, before the answer
            for command in (['journalctl', '--user', '--no-pager', '-b', '-n', '80', '-u', 'map-old-*'], ['systemctl', '--user', '--no-pager', 'status', 'map-old-*'],
                            ['ps', '-eo', 'pid,etimes,stat,wchan:20,args'], ['ls', '-laR', str(OLD_CONFIG), str(OLD_DATA), str(RUNTIME / 'putgd'), '/var/crash'],
                            ['coredumpctl', '--no-pager', 'list'], ['uptime']):
                with contextlib.suppress(OSError, subprocess.SubprocessError):
                    done = subprocess.run(command, capture_output=True, text=True, check=False, timeout=10)
                    print('$', *command, '\n' + done.stdout[-12000:] + done.stderr[-500:])
            raise

    def credentials():
        setup = call('setup.storeCredentials', dict(profileId=PROFILE, expectedRevision=call('settings.get')['metadata']['acceptedRevision'],
                                                    credentials=dict(accessKey=ACCESS, secretKey=SECRET)))['setupId']
        wait(lambda: call('setup.inspect', dict(id=setup))['state'] == 'completed', 'saving the test key', 30)

    def end():
        call('ui.quit')
        wait(lambda: not SOCKET.exists() and program not in {p['appimage'] for p in processes()}, 'the old put.gd ending', 25)

    def upload(action, expected=('completed',)):
        operation = call('action.invoke', dict(action=action))['operationId']
        found = wait(lambda: (s := call('operation.inspect', dict(id=operation)))['state'] in ('completed', 'failed', 'partial', 'cancelled') and s,
                     'the old upload ending', 40)
        if found['state'] not in expected:
            raise CannotLook('the old upload ended %s: %s' % (found['state'], (found.get('error') or {}).get('code')))

    settings = begin()
    endpoint, actions = s3(), settings['document']['actions']
    for action in actions.values():
        action.update(destination='upload', profileId=PROFILE)
    actions['region']['shortcut'] = 'Ctrl+Shift+9'
    destination = dict(id=PROFILE, label='Test server', provider='s3', credentials=dict(mode='session', reference=None),
                       settings=dict(aclMode='public-read', addressing='path', bucket='fixture', connectTimeoutMs=5000, endpoint=endpoint,
                                     lowSpeedBytesPerSecond=1, lowSpeedTimeSeconds=60, objectPrefix='october/',
                                     publicUrlBase=endpoint + '/fixture', region='us-east-1', requestTimeoutMs=60000, storageClass='STANDARD'))
    call('settings.patch', dict(expectedRevision=settings['metadata']['acceptedRevision'], patch=dict(
        profiles=[destination], actions=actions, archive=dict(keepUploads=True, root=str(WORK / 'archive')),
        preferences=dict(notifications=False))))
    credentials()
    try:
        source = 'desktop'
        upload(source)
    except CannotLook:              # a desktop where October's AppImage has no way to take a picture
        source = 'clipboard'
        image_on_clipboard()
        upload(source)
    call('history.clear')
    upload(source)
    upload(source)
    (WORK / 's3/control.json').write_text(json.dumps(dict(failWrites=True)))
    upload(source, ('failed', 'partial'))
    (WORK / 's3/control.json').write_text('{}')
    end()
    sys.path.insert(0, str(WORK))
    import native_acceptance
    native_acceptance.grow_database(OLD_DATA / 'history.sqlite', rows)
    begin()
    credentials()
    row = next(r['id'] for r in call('history.list', dict(limit=100))['records'] if r['uploadStatus'] == 'uploaded')
    prepared = call('delete.prepare', dict(ids=[row]))
    call('delete.confirm', dict(ids=[row], acknowledgement=prepared['acknowledgement']))
    time.sleep(4)
    end()
    return dict(source=source, deleted=row)


def image_on_clipboard():
    picture(WORK / 'synthetic.png')
    tool = ['xclip', '-selection', 'clipboard', '-t', 'image/png', '-i', str(WORK / 'synthetic.png')] if os.environ.get('DISPLAY') and \
        subprocess.run(['which', 'xclip'], capture_output=True).returncode == 0 else ['wl-copy', '--type', 'image/png']
    with open(WORK / 'synthetic.png', 'rb') as stream:
        # Both leave a copy of themselves behind that serves the picture: with a pipe this would wait for it.
        done = subprocess.run(tool, stdin=stream, check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)
    if done.returncode:
        raise CannotLook('no picture could be put on the clipboard')


def counted(old=False):
    """What History holds, counted in its own file while put.gd is not running."""
    data, config = (OLD_DATA, OLD_CONFIG) if old else (DATA, CONFIG)
    path = data / 'history.sqlite'
    with sqlite3.connect(path.as_uri() + '?mode=ro', uri=True) as connection:
        columns = {row[1] for row in connection.execute('PRAGMA table_info(history)')}
        return dict(version=connection.execute('PRAGMA user_version').fetchone()[0],
                    integrity=connection.execute('PRAGMA integrity_check').fetchone()[0],
                    rows=connection.execute('SELECT count(*) FROM history').fetchone()[0],
                    ids=hashlib.sha256('\n'.join(r[0] for r in connection.execute('SELECT id FROM history ORDER BY id')).encode()).hexdigest(),
                    states={c: dict(connection.execute('SELECT %s, count(*) FROM history GROUP BY 1' % c))
                            for c in ('upload_status', 'local_status', 'remote_status') if c in columns},
                    settings=digest(config / 'config.json'), document=json.loads((config / 'config.json').read_text()),
                    outputs={p.name: digest(p) for p in sorted((WORK / 'archive').rglob('*')) if p.is_file()},
                    oldFolders=[str(p.relative_to(HOME)) for p in (OLD_CONFIG, OLD_DATA) if p.exists()])


def database():
    path = DATA / 'history.sqlite'
    if not path.exists():
        return None
    with sqlite3.connect(path.as_uri() + '?mode=ro', uri=True) as connection:
        tables = [r[0] for r in connection.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name")]
        return dict(version=connection.execute('PRAGMA user_version').fetchone()[0],
                    integrity=connection.execute('PRAGMA integrity_check').fetchone()[0],
                    rows={t: connection.execute('SELECT count(*) FROM "%s"' % t).fetchone()[0] for t in tables})


def state_of_user():
    """What must survive: settings.json byte for byte, and History with its links, files and previews as shown."""
    history = call('history.list', dict(limit=100))
    rows = []
    for record in history['records']:
        preview = call('history.preview', dict(id=record['id']))
        local = (record.get('local') or {}).get('path')
        link = (record.get('receipt') or {}).get('directUrl')
        rows.append(dict(id=record['id'], sha256=record['sha256'], upload=record['uploadStatus'], link=link,
                         local=(record.get('local') or {}).get('status'),
                         file=digest(local) if local and Path(local).is_file() else None,
                         preview=digest(preview['previewPath']) if preview.get('previewPath') else None))
    return dict(settings=digest(CONFIG / 'config.json'), total=history['total'], history=rows)


def files_of_user():
    """Every file in put.gd's own folders and the captures it saved, read without put.gd running."""
    found = {}
    for root in (CONFIG, DATA, WORK / 'archive'):
        for path in sorted(root.rglob('*')) if root.exists() else []:
            if path.is_file() and not path.is_symlink() and not {LOGIN_SCRIPT.parent, MENU} & set(path.parents):
                found[str(path.relative_to(HOME))] = digest(path)
    return found


def upload(path):
    """Upload one file; its link."""
    known = {r['id'] for r in call('history.list', dict(limit=100))['records']}
    reply = call('upload.files', dict(paths=[path], profileId=PROFILE), timeout=120)
    finished(reply.get('operationId') or reply['operations'][0]['operationId'])
    return next(r['receipt']['directUrl'] for r in call('history.list', dict(limit=100))['records'] if r['id'] not in known)


def newest():
    """The file of the newest capture in History."""
    path = call('history.list', dict(limit=1))['records'][0]['local']['path']
    return dict(path=path, sha256=digest(path))


def link_opens(url):
    try:
        with urllib.request.urlopen(url, timeout=10) as reply:
            return dict(status=reply.status, sha256=hashlib.sha256(reply.read()).hexdigest())
    except urllib.error.HTTPError as error:
        return dict(status=error.code, sha256=None)


def store_key():
    """Give put.gd the test server's key, which it keeps for the session only."""
    revision = call('settings.get')['metadata']['acceptedRevision']
    setup = call('setup.storeCredentials', dict(profileId=PROFILE, expectedRevision=revision,
                                                credentials=dict(accessKey=ACCESS, secretKey=SECRET)))['setupId']
    state = wait(lambda: (s := call('setup.inspect', dict(id=setup))['state']) != 'running' and s, 'saving the test key', 30)
    if state != 'completed':
        raise CannotLook('the test destination was refused')


def delete(id):
    """Delete from destination, with the acknowledgement its window asks for; what History says about the upload afterwards."""
    prepared = call('delete.prepare', dict(ids=[id]))
    call('delete.confirm', dict(ids=[id], acknowledgement=prepared['acknowledgement']))
    row = lambda: next(r for r in call('history.list', dict(limit=100))['records'] if r['id'] == id)
    end = time.monotonic() + 30
    while row().get('remoteStatus') not in ('removed', 'failed', 'unknown') and time.monotonic() < end:
        time.sleep(.5)
    return dict(remoteStatus=row().get('remoteStatus'))


def try_capture(action='desktop'):
    """Take a picture of the desktop; how it ended, whatever that is."""
    try:
        operation = call('action.invoke', dict(action=action))['operationId']
        found = ended(operation, 'the capture ending', 40)
        return dict(state=found['state'], **{k: (found.get('error') or {}).get(k) for k in ('code', 'message')})
    except Refused as error:
        return dict(state='refused', code=error.code, message=error.message)


def record(seconds=3, save=None, **target):
    """A short recording; how it ended and how long it is. SAVE is the file its clip goes to: a name in map-check, or a path from the home folder."""
    try:
        identity = call('recording.prepare', dict(target=target or dict(kind='desktop'), format='mp4', fps=30, audio=dict(system=False)))['recordingId']
        look = lambda *states: wait(lambda: (s := call('recording.inspect', dict(id=identity)))['state'] in states + ('failed', 'cancelled', 'interrupted') and s,
                                    'the recording reaching ' + states[0], 40)
        found = look('ready')
        if found['state'] == 'ready':
            call('recording.start', dict(id=identity))
            look('recording')
            time.sleep(seconds)
            call('recording.stop', dict(id=identity))
            found = look('reviewing')
        if save and found['state'] == 'reviewing':
            call('recording.saveCopy', dict(id=identity, path=str(HOME / save if '/' in save else WORK / save), overwrite=True))
            export = wait(lambda: (s := call('recording.inspect', dict(id=identity)))['state'] == 'reviewing' and s.get('lastExport'), 'saving the clip', 60)
            if export.get('status') != 'saved':
                return dict(state='not saved', error=export.get('error'))
        if found['state'] not in ('failed', 'cancelled', 'interrupted'):
            call('recording.cancel', dict(id=identity))
        return dict(state=found['state'], error=found.get('error'), found={k: v for k, v in found.items() if isinstance(v, (str, int, float, bool))})
    except Refused as error:
        return dict(state='refused', error=dict(code=error.code, message=error.message))


def memory(settle=30, seconds=180):
    """What the resident holds while nothing happens, in MiB, read once a second as the kernel counts it."""
    def closed():
        if found := sorted(our_windows()):
            raise CannotLook('it is not idle: the window %s is open' % ', '.join(found))
    closed()
    time.sleep(settle)
    closed()
    resident = next((p for p in processes() if os.path.basename(p['program']) == 'putgd'), None)
    if resident is None:
        raise CannotLook('put.gd does not run')
    seen = []
    for _ in range(seconds):
        rollup = dict(re.findall(r'^(Rss|Pss):\s+(\d+) kB', Path('/proc/%d/smaps_rollup' % resident['pid']).read_text(), re.M))
        seen.append((int(rollup['Rss']) / 1024, int(rollup['Pss']) / 1024))
        time.sleep(1)
    closed()
    middle = lambda values: round(sorted(values)[len(values) // 2], 2)
    return dict(pid=resident['pid'], program=resident['program'], samples=len(seen), rss=middle([r for r, _ in seen]),
                pss=middle([p for _, p in seen]), highest=round(max(r for r, _ in seen), 2))


def checked(seconds):
    """Wait for put.gd's own next check of the update server; the status after it."""
    before = call('update.status')['attemptedAt']
    return wait(lambda: (s := call('update.status')) and not s['checking'] and s['attemptedAt'] != before and s, "put.gd's own check", seconds)


def day_passes():
    """put.gd's last look at the update server was a day and a half ago. It must not run."""
    path = STATE / 'update-check.json'
    if path.exists():
        found = json.loads(path.read_text())
        for key in ('attemptedAt', 'checkedAt'):
            if found.get(key):
                found[key] = time.strftime('%Y-%m-%dT%H:%M:%S.000Z', time.gmtime(time.time() - 36 * 3600))
        path.write_text(json.dumps(found))
    return {}


def listen():
    """Write down every notification the desktop is asked to show, from now on."""
    subprocess.run(['systemctl', '--user', 'stop', 'map-notify.service'], check=False, capture_output=True)
    (WORK / 'notifications').unlink(missing_ok=True)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=map-notify', '--property=StandardOutput=append:%s' % (WORK / 'notifications'),
                    'dbus-monitor', '--session', "interface='org.freedesktop.Notifications',member='Notify'",
                    "interface='org.gtk.Notifications',member='AddNotification'"], check=True, capture_output=True)
    time.sleep(1)
    return {}


def notifications():
    """The words of each notification since listen()."""
    path = WORK / 'notifications'
    text = path.read_text(errors='replace') if path.exists() else ''
    if 'active' not in user_units('is-active', 'map-notify.service').split():
        raise CannotLook('nothing listened to the notifications')
    return [re.findall(r'string "(.*)"', part) for part in re.split(r'(?m)^method call ', text)[1:]
            if 'member=Notify' in part.partition('\n')[0] or 'member=AddNotification' in part.partition('\n')[0]]


def programs():
    """The names of every program this user runs."""
    found = set()
    for entry in Path('/proc').glob('[0-9]*'):
        try:
            if entry.stat().st_uid == os.getuid():
                found.add(' '.join(os.path.basename(os.fsdecode(a)) for a in (entry / 'cmdline').read_bytes().split(b'\0')[:2]))
        except OSError:
            continue
    return sorted(found)


def startup():
    """Launch at login as the files say it, and what the session's start-up list would run."""
    entry = AUTOSTART.read_text() if AUTOSTART.exists() else None
    script = LOGIN_SCRIPT.read_text() if LOGIN_SCRIPT.exists() else None
    keys = lambda text: dict(re.findall(r'^#?\s?(X-putgd-\w+|Exec)=(.*)$', text or '', re.M))
    return dict(entry=entry is not None, script=script is not None, entryKeys=keys(entry), scriptKeys=keys(script),
                other=sorted(p.name for p in AUTOSTART.parent.glob('*putgd*') if p != AUTOSTART),
                units=[line.split()[0] for line in user_units('list-units', '--all', '--plain', '--no-legend', '*putgd*').splitlines()])


def launch_at_login(on=True):
    patch(dict(preferences=dict(launchAtLogin=on)))
    wait(lambda: AUTOSTART.exists() == on and LOGIN_SCRIPT.exists() == on, 'the start-up files changing', 15)
    return startup()


def saved_preference():
    return json.loads((CONFIG / 'config.json').read_text())['preferences'].get('launchAtLogin')


def left_behind(own=False):
    """Files anywhere a package or put.gd may put one, except the user's own data. OWN: also the menu entries and
    commands an AppImage makes for the user, which go when it is deleted."""
    places = ['/usr', '/etc', '/opt', '/var/lib/swcatalog', '/var/cache/swcatalog', str(HOME / '.local/share/applications'),
              str(HOME / '.local/share/icons'), str(HOME / '.config/autostart'), str(HOME / '.config/systemd')]
    reply = subprocess.run(['find', *[p for p in places if os.path.exists(p)], '-iname', '*putgd*', '-print'],
                           capture_output=True, text=True, check=False)
    found = {line for line in reply.stdout.splitlines() if '/putgd-lab-witness' not in line}
    for top in (HOME / '.local/share', HOME / '.local/bin') if own else ():
        for path in top.rglob('*'):
            if DATA in path.parents:
                ours = (path.is_file() and {LOGIN_SCRIPT.parent, MENU} & set(path.parents)
                        and path.suffix != '.stamp' and path.name != 'encrypted-entry-hidden')       # its own notes
            else:
                ours = path != DATA and 'putgd-lab' not in str(path) and re.search(r'putgd|put\.gd', path.name, re.I)
            if ours:
                found.add(str(path))
    return sorted(found)


def says_gone(name, message):
    """Whether a D-Bus error says that the thing or its program no longer exists. No answer in time, a refusal and all
    else is not that: a check that something is not there must not pass because nobody could look."""
    name = (name or '').rpartition('.')[2]
    return (name in ('UnknownObject', 'ServiceUnknown', 'NameHasNoOwner')
            or name == 'UnknownMethod' and 'Object does not exist' in message      # how GTK says it
            or name == 'NoReply' and 'disconnected' in message)                    # it ended while it was asked


class Item:
    """Something a program shows, asked for by plain D-Bus calls to that program alone. libatspi asks every program on
    the desktop for all it has, and Cinnamon can crash on that (#814, #2999)."""
    CHECKED, ENABLED, SENSITIVE, SHOWING = 4, 8, 24, 25     # AtspiStateType
    PUSH_BUTTON = 43     # AtspiRole

    def __init__(self, bus, owner, path='/org/a11y/atspi/accessible/root'):
        self.bus, self.owner, self.path = bus, owner, path

    def call(self, interface, method, arguments=None, reply=None, owner=None, path=None):
        from gi.repository import Gio, GLib
        try:
            return self.bus.call_sync(owner or self.owner, path or self.path, interface, method, arguments,
                                      reply and GLib.VariantType(reply), 0, 10_000, None).unpack()
        except GLib.Error as error:
            # Qt also says "no such object" to a question that a living object doesn't know, so ask it one that all know.
            gone = says_gone(Gio.DBusError.get_remote_error(error), error.message) and (owner or method == 'GetState' or not self.exists())
            raise (Gone if gone else CannotLook)('%s was not answered: %s' % (method, error.message)) from None

    def ask(self, method, interface='Accessible', arguments=None):
        return self.call('org.a11y.atspi.' + interface, method, arguments)[0]

    def property(self, name, interface='Accessible'):
        from gi.repository import GLib
        return self.call('org.freedesktop.DBus.Properties', 'Get', GLib.Variant('(ss)', ('org.a11y.atspi.' + interface, name)), '(v)')[0]

    def pid(self):
        """Which process it is, as the bus knows it: the program itself is not asked. None when it has just ended."""
        from gi.repository import GLib
        try:
            return self.call('org.freedesktop.DBus', 'GetConnectionUnixProcessID', GLib.Variant('(s)', (self.owner,)), '(u)',
                             'org.freedesktop.DBus', '/org/freedesktop/DBus')[0]
        except Gone:
            return None

    def items(self):
        return [Item(self.bus, owner, path) for owner, path in self.ask('GetChildren') if not path.endswith('/null')]

    def exists(self):
        try:
            return bool(self.ask('GetState'))
        except Gone:
            return False

    def has(self, state):
        """Whether it is in that state; something that is gone by now is in none."""
        try:
            return bool(self.ask('GetState')[state // 32] >> state % 32 & 1)
        except Gone:
            return False

    def can(self, interface):
        return 'org.a11y.atspi.' + interface in self.ask('GetInterfaces')

    def name(self):
        return self.property('Name')

    def role(self):
        """What it is. put.gd's own name for a button with a menu is another one than libatspi's, so buttons go by their number."""
        return 'push button' if self.ask('GetRole') == self.PUSH_BUTTON else self.ask('GetRoleName')

    def words(self):
        from gi.repository import GLib
        return self.can('Text') and self.ask('GetText', 'Text', GLib.Variant('(ii)', (0, -1))) or self.name()

    def use(self):
        """Its first action, as a screen reader does it; whether it took it."""
        from gi.repository import GLib
        return self.ask('DoAction', 'Action', GLib.Variant('(i)', (0,)))

    def box(self):
        """Its place in its window: x, y, width, height."""
        from gi.repository import GLib
        return self.ask('GetExtents', 'Component', GLib.Variant('(u)', (1,)))


def programs_shown():
    """Everything on the desktop that can be read, with its process. Asking turns accessibility on, without the switch that starts a screen reader."""
    subprocess.run(['busctl', '--user', 'set-property', 'org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Status', 'IsEnabled', 'b', 'true'],
                   check=False, capture_output=True)
    try:
        from gi.repository import Gio, GLib
    except ImportError:
        raise CannotLook('this guest has nothing to read windows with') from None
    try:
        session = Gio.bus_get_sync(Gio.BusType.SESSION, None)
        address = session.call_sync('org.a11y.Bus', '/org/a11y/bus', 'org.a11y.Bus', 'GetAddress', None, None, 0, 10_000, None).unpack()[0]
        bus = A11Y.get(address)
        if bus is None or bus.is_closed():
            flags = Gio.DBusConnectionFlags
            bus = A11Y[address] = Gio.DBusConnection.new_for_address_sync(address, flags.AUTHENTICATION_CLIENT | flags.MESSAGE_BUS_CONNECTION, None, None)
            bus.set_exit_on_close(False)
    except GLib.Error as error:
        raise CannotLook('the desktop gave no way to read windows: ' + error.message) from None
    return [(item, item.pid()) for item in Item(bus, 'org.a11y.atspi.Registry').items()]


A11Y = {}       # address -> this process's connection to it


def our_windows():
    """title -> every window put.gd shows."""
    ours = {p['pid'] for p in processes()}
    found = {}
    for window in windows_in(program for program, pid in programs_shown() if pid in ours):
        try:
            if window.has(Item.SHOWING):
                found[window.name()] = window
        except Gone:
            pass        # it closed meanwhile
    return found


def windows_in(programs):
    """The windows of these programs; one that ends meanwhile has none."""
    found = []
    for program in programs:
        try:
            found += program.items()
        except Gone:
            pass
    return found


def parts(window):
    """Everything showing in a window: (item, role, words)."""
    waiting, found = [window], []
    while waiting and len(found) < 3000:
        item = waiting.pop(0)
        try:
            if item.has(Item.SHOWING):
                found.append((item, item.role(), item.words()))
                waiting += item.items()
        except Gone:
            pass        # it closed or changed meanwhile
    return found


def window(title, seconds=20):
    """The words a window of put.gd shows, top to bottom."""
    found = wait(lambda: our_windows().get(title), 'the window %r opening' % title, seconds)
    time.sleep(1)   # its contents are filled after it opens
    return [words for _, _, words in parts(found) if words.strip()]


def buttons(title):
    found = wait(lambda: our_windows().get(title), 'the window %r opening' % title, 20)
    time.sleep(1)
    return [item.name() for item, role, _ in parts(found) if role in ('push button', 'button')]


def press(title, button):
    """Press a button by its name, through the same action a screen reader uses."""
    def look():
        opened = our_windows().get(title)
        return opened is not None and next((item for item, role, words in parts(opened) if role in ('push button', 'button')
                                            and item.name() == button), None)
    item = wait(look, 'the button %r in %r' % (button, title), 20)
    if not item.use():
        raise CannotLook('the button %r did not take the press' % button)
    return {}


def on_plasma():
    return subprocess.run(['pgrep', '-u', str(os.getuid()), '-x', 'kwin_wayland'], capture_output=True, check=False).returncode == 0


def kwin_witness(method, *arguments):
    """The same answers from KWin's own list of windows: what a panel's own rows say it can not tell."""
    sys.path.insert(0, str(WORK))
    import probe
    found = probe.kwin_windows()['windows']
    screens = [w['frame'] for w in found if w['desktop']]
    if not screens:
        raise CannotLook('Plasma shows no desktop at the moment')
    if method == 'Windows':
        return dict(windows=[w for w in found if not w['desktop']], monitors=[dict(rect=screen) for screen in screens])
    if method == 'Pick':
        return dict(probe.kwin_pick((int(arguments[1]), int(arguments[2]))), shell_nodes=[])
    ours = {p['pid'] for p in processes()}      # the selector: put.gd's own surface over a whole screen, which no window of it is
    return next((w for w in found if w['pid'] in ours and w['surface_class'] == 'KWin::LayerShellV1Window' and not w['title']
                 and w['frame'] in screens), None)


def lab_witness(method, *arguments):
    """What the lab's extension in GNOME's shell knows, or KWin: no Wayland window knows where it is on the screen."""
    if on_plasma():
        return kwin_witness(method, *arguments)
    reply = subprocess.run(['busctl', '--user', '--json=short', '--timeout=5', 'call', 'org.gnome.Shell', '/org/putgd/LabWitness',
                            'org.putgd.LabWitness', method, *arguments], capture_output=True, text=True, check=False)
    if reply.returncode:
        raise CannotLook('nothing here knows where windows are on the screen')
    return json.loads(json.loads(reply.stdout)['data'][0])


def x11_witness(method, *arguments):
    """The same two answers from the X server: its named windows with their frames, and which of them is on top at a point."""
    sys.path.insert(0, str(WORK))
    import probe
    os.environ.setdefault('DISPLAY', ':0')
    try:
        found = probe.x11_windows({'owned': False})
        if method == 'Pick':
            hit = probe.x11_hit((int(arguments[1]), int(arguments[2])))
            on_top = {*hit['path'], hit['client']}
            return dict(window=next((dict(id=w['window_id']) for w in found if w['window_id'] in on_top), None))
        screen = re.search(r'\s(\d+)/\d+x(\d+)/\d+\+(\d+)\+(\d+)', probe.run('xrandr', '--listactivemonitors'))
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        raise CannotLook('the X server did not say where windows are: %s' % error) from None
    if not screen:
        raise CannotLook('the X server names no screen')
    width, height, x, y = map(int, screen.groups())
    return dict(monitors=[dict(rect=[x, y, width, height])], windows=[
        dict(id=w['window_id'], pid=w['pid'], title=w['name'], minimized=w['states']['minimized'],
             frame=[(w['frame'] or w)[side] for side in ('x', 'y', 'width', 'height')]) for w in found])


def overlap(one, other):
    """The part that two places [x, y, width, height] share; without width or height when there is none."""
    x, y = max(one[0], other[0]), max(one[1], other[1])
    return [x, y, max(0, min(one[0] + one[2], other[0] + other[2]) - x), max(0, min(one[1] + one[3], other[1] + other[3]) - y)]


def visible_part(item, frame, screen, across, down):
    """Where a control can be seen at all: in its window, on the screen, and in every page around it that shows only a part of itself.

    ACROSS and DOWN lead from a place in the window to one on the screen."""
    part, around = overlap(frame, screen), item
    for _ in range(40):
        try:
            around = type(item)(item.bus, *around.property('Parent'))
            if around.path.endswith('/null') or around.role() == 'application':
                break
            x, y, width, height = around.box()
        except CannotLook:
            break       # what is around it doesn't say more
        if width > 0 and height > 0:
            part = overlap(part, [x + across, y + down, width, height])
    return part


def program_of(window):
    try:
        return window and window.get('pid') and Path('/proc/%d/comm' % window['pid']).read_text().strip()
    except OSError:
        return None


def no_free_place(name, x, y, frame, visible, under):
    """Why a click at X, Y would not reach the control NAME: it is out of sight, or this window is over it. Numbers, a program and no title."""
    words = 'its middle is at %d, %d, the window at %s, its visible part at %s' % (x, y, list(frame), list(visible))
    if overlap([x, y, 1, 1], visible)[2:] != [1, 1]:
        return CannotLook('%r is outside the visible part of the window: %s' % (name, words))
    program = program_of(under)
    error = Covered('something covers %r: %s, %s; %s' % (
        name, 'a window of ' + (program or 'a program that is not known') if under else "no window, so the desktop's own", list((under or {}).get('frame') or []), words))
    if program and not program.startswith('putgd') and under.get('frame'):
        error.over = dict(program=program, frame=list(under['frame']))
    return error


def desktop_witness():
    return lab_witness if os.environ.get('WAYLAND_DISPLAY') or any(RUNTIME.glob('wayland-*')) else x11_witness


def placed_window(witness, title):
    """(all that the desktop says of its windows, put.gd's only window with this TITLE there)."""
    ours, seen = {p['pid'] for p in processes()}, witness('Windows')
    placed = [w for w in seen['windows'] if w['pid'] in ours and w['title'] == title and not w['minimized']]
    if len(placed) != 1:
        raise CannotLook('%d windows are called %r' % (len(placed), title))
    return seen, placed[0]


def reached(title, x, y, seconds=0):
    """Whether the mouse at X, Y would be over put.gd's window TITLE, waited for that long."""
    witness = desktop_witness()
    (seen, window), end = placed_window(witness, title), time.monotonic() + seconds
    while (under := witness('Pick', 'ii', str(x), str(y))['window'] or {}).get('id') != window['id']:
        if time.monotonic() > end:
            return dict(reached=False, program=program_of(next((w for w in seen['windows'] if w['id'] == under.get('id')), under)))
        time.sleep(.5)
    return dict(reached=True)


def spot(title, name, roles=('push button', 'button'), seconds=20):
    """Where to point the mouse for a control of put.gd, when it is really there: {x, y, width, height}, the last two of the screen.

    Only where the desktop itself has put.gd's window at that place: GNOME's shell, KWin or an X server."""
    found, witness = None, desktop_witness()

    def look():
        nonlocal found
        opened = our_windows().get(title)
        found = opened and next((item for item, role, words in parts(opened) if role in roles and name in (item.name(), words)
                                 and item.has(Item.ENABLED)), None)
        return found
    wait(look, '%r in %r' % (name, title), seconds)
    left, up, width, height = found.box()
    seen, placed = placed_window(witness, title)
    top_x, top_y, top_width, top_height = our_windows()[title].box()
    frame, side = placed['frame'], (placed['frame'][2] - top_width) // 2
    x = frame[0] + side + left - top_x + width // 2
    y = frame[1] + (frame[3] - top_height - side) + up - top_y + height // 2
    under, screen = witness('Pick', 'ii', str(x), str(y))['window'], seen['monitors'][0]['rect']
    if not under or under['id'] != placed['id']:
        under = under and next((w for w in seen['windows'] if w['id'] == under['id']), under)      # an X server names only its number
        across, down = frame[0] + side - top_x, frame[1] + frame[3] - top_height - side - top_y
        raise no_free_place(name, x, y, frame, visible_part(found, frame, screen, across, down), under)
    return dict(x=x, y=y, width=screen[2], height=screen[3])


def tray(label=None):
    """put.gd's tray menu as its host asks for it; with LABEL, choose that entry the way the host does."""
    def bus(*arguments):
        reply = subprocess.run(['busctl', '--user', '--json=short', '--timeout=10', *arguments], capture_output=True, text=True, check=False)
        return json.loads(reply.stdout)['data'] if reply.returncode == 0 and reply.stdout.strip() else None

    def item():
        for name in bus('get-property', 'org.kde.StatusNotifierWatcher', '/StatusNotifierWatcher', 'org.kde.StatusNotifierWatcher',
                        'RegisteredStatusNotifierItems') or []:
            service, _, path = name.partition('/')
            service, path = service.rstrip('@'), '/' + path if path else '/StatusNotifierItem'
            owner = bus('call', 'org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetConnectionUnixProcessID', 's', service)
            if owner and owner[0] in {p['pid'] for p in processes()}:
                return service, bus('get-property', service, path, 'org.kde.StatusNotifierItem', 'Menu')
        return None
    service, menu = wait(item, 'the tray icon showing', 20)
    entries, waiting = {}, [bus('call', service, menu, 'com.canonical.dbusmenu', 'GetLayout', 'iias', '--', '0', '-1', '0')[1]]
    while waiting:
        number, properties, children = waiting.pop(0)
        value = lambda key, default: properties.get(key, {}).get('data', default)
        if value('visible', True) and value('label', ''):
            entries[value('label', '').replace('_', '')] = dict(id=number, enabled=value('enabled', True))
        waiting += [child['data'] for child in children]
    if label:
        if not entries.get(label, {}).get('enabled'):
            raise CannotLook('the tray menu has no usable %r' % label)
        bus('call', service, menu, 'com.canonical.dbusmenu', 'Event', 'isvu', str(entries[label]['id']), 'clicked', 's', '', '0')
    return sorted(entries)


def open_program(line):
    """Start another program in the desktop session, as its menu entry would."""
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=map-open-%d' % time.time(), *line.split()],
                   check=True, capture_output=True)
    return {}


def entries():
    """The menu entries that start an AppImage of put.gd, whoever wrote them."""
    found = []
    for path in sorted((HOME / '.local/share/applications').glob('*.desktop')):
        text = path.read_text(errors='replace')
        image = re.search(r'^Exec=(?:env (?:\S+=\S* )*)?"?(/[^"\n]*?\.[Aa]pp[Ii]mage)', text, re.M)
        if image and re.search(r'^Name=.*put\.?gd', text, re.M | re.I) and not re.search(r'^NoDisplay=true', text, re.M):
            found.append(dict(file=str(path), sha256=digest(path), appimage=image[1]))
    return found


def launch(file):
    """Start a menu entry, as choosing it in the menu does; what answered."""
    if processes():
        raise CannotLook('put.gd is running already')
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--property=KillMode=process', '--unit=map-entry-%d' % time.time(),
                    '--setenv=PUTGD_VERSION_COUNT=0', 'gio', 'launch', file], check=True, capture_output=True)
    return ready()


def windows_of(program):
    """The windows of another program; only the programs with that name are asked for theirs."""
    found = []
    for item, pid in programs_shown():
        try:
            name = Path('/proc/%s/cmdline' % pid).read_bytes().replace(b'\0', b' ').decode()
        except OSError:
            continue
        if program in name:
            found.append(item)
    return windows_in(found)


def shown_by(program):
    """The words every window of another program shows."""
    return [words for window in windows_of(program) for _, _, words in parts(window) if words.strip()]


def press_in(program, name):
    """Use the first control with this name in another program, through the action a screen reader uses."""
    def look():
        return next((item for window in windows_of(program) for item, _, words in parts(window) if words == name
                     and item.can('Action') and item.property('NActions', 'Action')), None)
    if not wait(look, '%r in %s' % (name, program), 60).use():
        raise CannotLook('%r in %s did not take the press' % (name, program))
    return {}


def spot_in(program, name, seconds=60):
    """Where to point the mouse for the last button with this name in another program's only window: {x, y, width, height}."""
    def look():
        return next((item for window in reversed(windows_of(program)) for item, role, words in reversed(parts(window)) if words == name
                     and role in ('push button', 'button') and item.has(Item.SENSITIVE)), None)
    left, up, width, height = wait(look, '%r in %s' % (name, program), seconds).box()
    seen, number = lab_witness('Windows'), subprocess.run(['pgrep', '-x', program], capture_output=True, text=True, check=False).stdout.split()
    placed = [w for w in seen['windows'] if str(w['pid']) in number and not w['minimized']]
    if len(placed) != 1:
        raise CannotLook('%s has %d windows' % (program, len(placed)))
    x, y = placed[0]['frame'][0] + left + width // 2, placed[0]['frame'][1] + up + height // 2
    if (lab_witness('Pick', 'ii', str(x), str(y))['window'] or {}).get('id') != placed[0]['id']:
        raise CannotLook('something covers %r' % name)
    return dict(x=x, y=y, width=seen['monitors'][0]['rect'][2], height=seen['monitors'][0]['rect'][3])


def updater_rows():
    """What Ubuntu's Software Updater lists: every row's name, whether it is ticked, and its height on the screen.

    SHOWN says that the window shows all of the row now: the list is unfolded and scrolled to it."""
    opened = windows_of('update-manager')
    seen = lab_witness('Windows')
    placed = [w for w in seen['windows'] if w['title'] == 'Software Updater' and not w['minimized']]
    if len(opened) != 1 or len(placed) != 1:
        raise CannotLook('Software Updater has %d windows' % len(placed))
    waiting, rows, view, showing = [opened[0]], [], None, False
    while waiting:
        item = waiting.pop(0)
        try:
            children, role = item.items(), item.role()
            if role == 'table cell':
                if len(children) == 3:
                    _, top, _, height = children[0].box()
                    rows.append(dict(name=children[2].name(), ticked=children[0].has(Item.CHECKED),
                                     y=placed[0]['frame'][1] + top + height // 2, top=top, bottom=top + height))
                continue
            if role in ('table', 'tree table') and view is None:
                view, showing = Item(item.bus, *item.property('Parent')).box(), item.has(Item.SHOWING)      # not when folded away
        except Gone:
            continue        # the list has changed meanwhile
        waiting[:0] = children
    if not rows or view is None:
        raise CannotLook('Software Updater shows no list')
    left, top, _, height = view
    for row in rows:        # one that is scrolled away has no place; it says a number far below zero
        row['shown'] = showing and max(0, top) <= row['top'] < row['bottom'] <= top + height
    screen = seen['monitors'][0]['rect']
    return dict(rows=rows, middle=placed[0]['frame'][1] + top + height // 2,
                left=placed[0]['frame'][0] + left,
                width=screen[2], height=screen[3])


def packagekit(action):
    """PackageKit, the back end of the desktops' software programs: refresh, updates, update or install (putgd alone)."""
    import gi
    gi.require_version('PackageKitGlib', '1.0')
    from gi.repository import PackageKitGlib as Pk
    client, quiet = Pk.Client(), (lambda *_: None, None)
    if action == 'refresh':
        client.refresh_cache(True, None, *quiet)
        return []
    if action == 'updates':
        found = client.get_updates(0, None, *quiet).get_package_array()
    else:
        wanted = [p for p in client.resolve(0, ['putgd'], None, *quiet).get_package_array() if p.get_info() != Pk.InfoEnum.INSTALLED] \
            if action == 'install' else [p for p in client.get_updates(0, None, *quiet).get_package_array() if p.get_name() == 'putgd']
        if not wanted:
            raise CannotLook('PackageKit has no putgd to ' + action)
        run = client.update_packages if action == 'update' else client.install_packages
        found = run(1 << Pk.TransactionFlagEnum.ONLY_TRUSTED, [wanted[0].get_id()], None, *quiet).get_package_array()
    return [dict(name=p.get_name(), version=p.get_version(), source=p.get_data()) for p in found]


def clipboard(text=None):
    """The words on the clipboard, as another program reads them; with TEXT, put that there first."""
    wayland = bool(os.environ.get('WAYLAND_DISPLAY')) or any(RUNTIME.glob('wayland-*'))
    if wayland:
        os.environ.setdefault('WAYLAND_DISPLAY', next(p.name for p in sorted(RUNTIME.glob('wayland-*')) if not p.name.endswith('.lock')))
    else:
        os.environ.setdefault('DISPLAY', ':0')
    if text is not None:
        subprocess.run(['wl-copy'] if wayland else ['xclip', '-selection', 'clipboard', '-in'], input=text, text=True, check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
    reply = subprocess.run(['wl-paste', '--no-newline', '--type', 'text'] if wayland else ['xclip', '-selection', 'clipboard', '-out'],
                           capture_output=True, text=True, check=False, timeout=20)
    return reply.stdout


OURS = re.compile(r'putgd|put\.gd|/\.mount_[^/]*/AppRun$', re.I)
SHELLS = {'sh', 'bash', 'dash', 'zsh', 'ksh', 'busybox'}


def own_script(program, arguments):
    """The script of put.gd that a shell runs, or the name it gave to a line of its own (putgd-watch); None for any other. The text
    of such a line only speaks of files, and this look itself is started by one."""
    if os.path.basename(program) not in SHELLS:
        return None
    for before, argument in zip(arguments, arguments[1:]):
        if not re.fullmatch(r'-\w*c', before) and not argument.startswith(str(WORK)) and OURS.search(argument):
            return argument
    return None


def remains(everyone=False):
    """Everything of put.gd that still runs for this user, its shell scripts, an AppImage's own process and its mount included: [name,
    number]. EVERYONE, asked as root: for any user, as somebody has to be when nobody is logged in."""
    if everyone and os.getuid():
        raise CannotLook('only root sees the programs of every user')
    found = [[mount, 0] for mount in mounts()]
    images = tuple(mount + '/' for mount, _ in found)
    for entry in Path('/proc').glob('[0-9]*'):
        try:
            if not everyone and entry.stat().st_uid != os.getuid():
                continue
            program = os.readlink(entry / 'exe')
            script = own_script(program, [os.fsdecode(a) for a in (entry / 'cmdline').read_bytes().split(b'\0')])
            if script or OURS.search(program.replace(str(WORK), '')) or program.startswith(images):
                found.append([(script or program).rpartition('/')[2], int(entry.name)])
        except OSError:
            continue        # it ended meanwhile, or is a part of the system's core
    return found


def freeze():
    """Stop put.gd itself in its tracks, as a program that hangs would be; its helpers and its menu stay."""
    ours = [p for p in processes() if os.path.basename(p['program']) == 'putgd']
    for process in ours:
        os.kill(process['pid'], signal.SIGSTOP)
    return len(ours)


def go_on():
    """Let what freeze() stopped run again."""
    ours = [p for p in processes() if os.path.basename(p['program']) == 'putgd']
    for process in ours:
        os.kill(process['pid'], signal.SIGCONT)
    return len(ours)


def logged(message, wait=0):
    """The fields of every line in put.gd's log that says MESSAGE; up to WAIT s for the first."""
    end = time.monotonic() + wait
    while True:
        found = []
        for log in sorted((STATE / 'logs').glob('*.jsonl')):
            for line in log.read_text(errors='replace').splitlines():
                if message not in line:
                    continue
                try:
                    said = json.loads(line)
                except ValueError:
                    continue        # put.gd is still writing it: the next look has it whole
                if said.get('message') == message:
                    found.append(said.get('fields', {}))
        if found or time.monotonic() > end:
            return found
        time.sleep(.5)


def selecting():
    """Whether the desktop shows put.gd's own region selector."""
    return bool(lab_witness('Selector', 's', '{}'))


def newest_upload(before, seconds=60):
    """The History entry that came after the BEFORE that were there, once its upload is through; its file at the link too."""
    def look():
        listed = call('history.list', dict(limit=5))
        return listed['total'] > before and listed['records'][0].get('uploadStatus') == 'uploaded' and listed['records'][0]
    row = wait(look, 'the upload', seconds)
    link = row.get('link') or row.get('directUrl')
    link = link or next((r['link'] for r in state_of_user()['history'] if r['id'] == row['id']), None)
    with urllib.request.urlopen(link, timeout=10) as reply:
        (WORK / 'received.png').write_bytes(reply.read())
    return dict(link=link, id=row['id'])


def saved_picture():
    """The newest capture in the folder for captures."""
    files = sorted((p for p in (WORK / 'archive').rglob('*.png')), key=lambda p: p.stat().st_mtime)
    if not files:
        raise CannotLook('no capture was saved')
    return str(files[-1])


def plasma_spots():
    """What Plasma's panel and its open menus say they show, each at its place on the screen: {words, x, y, width, height}."""
    seen, found = lab_witness('Windows'), []
    screen = seen['monitors'][0]['rect']
    for window in windows_of('plasmashell'):
        _, _, width, height = window.box()
        # KWin alone knows where the panel is: its window of that size.
        placed = [w['frame'] for w in seen['windows'] if w['wm_class'] == 'plasmashell' and not w['minimized'] and w['frame'][2:] == [width, height]]
        if len(placed) == 1:
            for item, _, words in parts(window):
                try:
                    if item.can('Component'):
                        left, up, width, height = item.box()
                        found.append(dict(words=words, x=placed[0][0] + left + width // 2, y=placed[0][1] + up + height // 2,
                                          width=screen[2], height=screen[3]))
                except Gone:
                    pass        # a menu that closed meanwhile
    return found


def panel_spots():
    """What the desktop itself says is in its panel: {words, x, y, width, height}."""
    if on_plasma():
        return plasma_spots()
    seen = lab_witness('Windows')
    screen, found = seen['monitors'][0]['rect'], {}
    for x in range(screen[2] - 4, 0, -6):
        for node in lab_witness('Pick', 'ii', str(x), '12').get('shell_nodes', []):
            words = node['text'] or node['accessible']
            if words and node['rect'][2] < 300:
                found.setdefault(words, dict(words=words, x=node['rect'][0] + node['rect'][2] // 2, y=12, width=screen[2], height=screen[3]))
    return list(found.values())


def menu_spot(words, x):
    """The row of the open menu at X that says WORDS: {x, y, width, height}."""
    if on_plasma():
        return wait(lambda: next((spot for spot in plasma_spots() if spot['words'] == words), None), 'the menu row %r' % words, 10)
    screen = lab_witness('Windows')['monitors'][0]['rect']
    for y in range(30, screen[3], 8):
        for left in (x, x - 60, x + 60):
            if 0 < left < screen[2]:
                nodes = lab_witness('Pick', 'ii', str(left), str(y)).get('shell_nodes', [])
                if any(words in (node['text'], node['accessible']) for node in nodes):
                    return dict(x=left, y=y + 4, width=screen[2], height=screen[3])
    raise CannotLook('no open menu shows %r' % words)


def shell_spot(words, top, bottom):
    """Where in GNOME's own notification with WORDS to click, in the middle of the screen from TOP to BOTTOM: {x, y, width, height}."""
    screen = lab_witness('Windows')['monitors'][0]['rect']
    for x in (screen[2] // 2, screen[2] // 2 - 150):
        for y in range(top, bottom, 12):
            nodes = lab_witness('Pick', 'ii', str(x), str(y)).get('shell_nodes', [])
            if any(words in node['text'] or words in node['accessible'] for node in nodes):
                return dict(x=x, y=y, width=screen[2], height=screen[3])
    raise CannotLook('no notification with %r is on the screen' % words)


def close_window(title, appears=0):
    """Close it if it is open. With APPEARS it is still to come: waited for that long, and there must be one."""
    if appears:
        wait(lambda: title in our_windows(), 'the window %r opening' % title, appears)
    if title in our_windows():
        press(title, 'Close window')
        wait(lambda: title not in our_windows(), 'the window closing', 10)
    return {}


COMMANDS = dict(reached=reached, upload=upload, newest=newest, clipboard=clipboard, remains=remains, comes_up=comes_up, freeze=freeze, go_on=go_on, logged=logged, saved_picture=saved_picture, selecting=selecting, newest_upload=newest_upload, panel_spots=panel_spots,
                menu_spot=menu_spot, spot=spot, spot_in=spot_in, shell_spot=shell_spot, day_passes=day_passes, entries=entries, launch=launch, press_in=press_in, store_key=store_key, open=open_program, shown=shown_by, packagekit=packagekit, updater_rows=updater_rows, patch=patch, october=october, counted=counted, try_capture=try_capture, record=record, memory=memory, checked=checked, listen=listen, notifications=notifications, delete=delete, programs=programs, buttons=buttons, mounts=mounts, install_update=install_update, restart_update=restart_update, restarted=restarted, refusal=refusal,
                slow_upload=slow_upload, mirror=mirror, requests=requests,
                tray=tray, window=window, press=press, close_window=close_window, titles=lambda: sorted(our_windows()), call=call, processes=processes, start=start, ready=ready, quit=quit_app, seed=seed, state=state_of_user,
                files=files_of_user, link=link_opens, startup=startup, launch_at_login=launch_at_login, left=left_behind,
                preference=saved_preference, database=database, capture=lambda: finished(call('action.invoke', dict(action='desktop'))['operationId']))


def main():
    os.umask(0o077)
    os.environ.setdefault('XDG_RUNTIME_DIR', str(RUNTIME))
    os.environ.setdefault('DBUS_SESSION_BUS_ADDRESS', 'unix:path=%s/bus' % RUNTIME)
    WORK.mkdir(exist_ok=True)
    arguments = json.loads(sys.argv[2]) if len(sys.argv) > 2 else {}
    try:
        print(json.dumps(dict(result=COMMANDS[sys.argv[1]](**arguments))))
    except Ended as error:
        print(json.dumps(dict(error=str(error), by=call('update.status')['build']['version'])))
        return 3
    except (CannotLook, OSError, KeyError, ValueError, subprocess.SubprocessError, sqlite3.Error, ImportError, RuntimeError) as error:
        print(json.dumps(dict(error='%s: %s' % (type(error).__name__, error) if not isinstance(error, CannotLook) else str(error), **(
            dict(over=error.over) if getattr(error, 'over', None) else {}))))
        return 3


if __name__ == '__main__':
    raise SystemExit(main())
