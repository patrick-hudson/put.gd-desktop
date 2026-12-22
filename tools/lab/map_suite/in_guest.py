#!/usr/bin/env python3
"""Runs inside a test guest, as its desktop user: in_guest.py COMMAND [JSON]. Prints one JSON object.

put.gd is used the way its owner uses it: the default folders, the real desktop session, no private
profile. Standard library only, because the guest may have nothing else. Exit status 3 with
{"error": ...} means this script could not look or act; it never decides whether put.gd is right.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import socket
import sqlite3
import struct
import subprocess
import sys
import time
import urllib.request
import zlib

HOME = Path.home()
RUNTIME = Path('/run/user') / str(os.getuid())
SOCKET = RUNTIME / 'putgd/session.sock'
CONFIG, DATA = HOME / '.config/putgd', HOME / '.local/share/putgd'
STATE, CACHE = HOME / '.local/state/putgd', HOME / '.cache/putgd'
AUTOSTART, LOGIN_SCRIPT = HOME / '.config/autostart/putgd.desktop', DATA / 'login/start.sh'
WORK = HOME / 'map-check'
ACCESS, SECRET = 'SYNTHETICMAPSUITE', 'synthetic-map-suite-secret'
PROFILE = 'map-suite'


class CannotLook(RuntimeError):
    pass


def digest(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def wait(look, what, seconds):
    end = time.monotonic() + seconds
    while True:
        found = look()
        if found:
            return found
        if time.monotonic() > end:
            raise CannotLook(what + ' did not happen in %d s' % seconds)
        time.sleep(.25)


def call(method, params=None, timeout=60):
    """One request to the running put.gd, over its own socket."""
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(timeout)
        connection.connect(str(SOCKET))
        connection.sendall(json.dumps(dict(schemaVersion=1, requestId='map-suite', session=str(SOCKET), method=method,
                                           params=params or {})).encode() + b'\n')
        reply = json.loads(connection.makefile('rb').readline())
    if not reply['ok']:
        raise CannotLook('%s was refused: %s' % (method, reply['error']['code']))
    return reply['result']


def processes():
    """Every process of put.gd that this user runs, by its program file."""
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


def start(program='/usr/bin/putgd', arguments=('--background',)):
    """Start put.gd in the desktop session, as a menu entry would, and wait until it answers."""
    if processes():
        raise CannotLook('put.gd is running already')
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=map-app-%d' % time.time(),
                    '--setenv=PUTGD_VERSION_COUNT=0', program, *arguments], check=True, capture_output=True)
    return ready()


def ready(seconds=60):
    def answers():
        try:
            return SOCKET.exists() and call('diagnostics').get('journalReady')
        except (OSError, ValueError, CannotLook):
            return False
    wait(answers, 'put.gd answering after its start', seconds)
    return dict(build=call('update.status')['build'], processes=processes())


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


def finished(operation, seconds=60):
    def state():
        found = call('operation.inspect', dict(id=operation))
        return found if found['state'] in ('completed', 'failed', 'cancelled') else None
    found = wait(state, 'the operation ending', seconds)
    if found['state'] != 'completed':
        raise CannotLook('the operation ended %s: %s' % (found['state'], (found.get('error') or {}).get('code')))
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
    revision = call('settings.get')['metadata']['acceptedRevision']
    setup = call('setup.storeCredentials', dict(profileId=PROFILE, expectedRevision=revision,
                                                credentials=dict(accessKey=ACCESS, secretKey=SECRET)))['setupId']
    state = wait(lambda: (s := call('setup.inspect', dict(id=setup))['state']) != 'running' and s, 'saving the test key', 30)
    if state != 'completed':
        raise CannotLook('the test destination was refused')
    picture(WORK / 'synthetic.png')
    reply = call('upload.files', dict(paths=[str(WORK / 'synthetic.png')], profileId=PROFILE), timeout=120)
    finished(reply.get('operationId') or reply['operations'][0]['operationId'])
    if capture:
        finished(call('action.invoke', dict(action='desktop'))['operationId'])
    return state_of_user()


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
            if path.is_file() and not path.is_symlink() and LOGIN_SCRIPT.parent not in path.parents:
                found[str(path.relative_to(HOME))] = digest(path)
    return found


def link_opens(url):
    with urllib.request.urlopen(url, timeout=10) as reply:
        return dict(sha256=hashlib.sha256(reply.read()).hexdigest())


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


def left_behind():
    """Files anywhere a package or put.gd may put one, except the user's own data."""
    places = ['/usr', '/etc', '/opt', '/var/lib/swcatalog', '/var/cache/swcatalog', str(HOME / '.local/share/applications'),
              str(HOME / '.local/share/icons'), str(HOME / '.config/autostart'), str(HOME / '.config/systemd')]
    reply = subprocess.run(['find', *[p for p in places if os.path.exists(p)], '-iname', '*putgd*', '-print'],
                           capture_output=True, text=True, check=False)
    return sorted(line for line in reply.stdout.splitlines() if '/putgd-lab-witness' not in line)


COMMANDS = dict(call=call, processes=processes, start=start, ready=ready, quit=quit_app, seed=seed, state=state_of_user,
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
    except (CannotLook, OSError, KeyError, ValueError, subprocess.SubprocessError, sqlite3.Error) as error:
        print(json.dumps(dict(error='%s: %s' % (type(error).__name__, error) if type(error) is not CannotLook else str(error))))
        return 3


if __name__ == '__main__':
    raise SystemExit(main())
