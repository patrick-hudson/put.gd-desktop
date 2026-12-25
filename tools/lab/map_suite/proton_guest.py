#!/usr/bin/env python3
"""Runs inside a test guest that has a Proton session on loan: proton_guest.py COMMAND [JSON]. Prints one JSON object, as in_guest.py does.

It answers with yes, no, numbers and put.gd's own sentences, because every answer stays in the evidence: never with a link, with
anything of the account, or with the name of a folder that these checks did not make themselves.
"""
import contextlib
import datetime as dt
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

import in_guest
from in_guest import WORK, CannotLook, call, ended, patch, picture, wait

MINE = 'map-proton'
# The lab's sweep takes back every link left in a folder with such a name (tools/lab/proton_lab.py, LAB_FOLDERS).
OWN = re.compile(r'putgd-lab-map-\d{8}T\d{6}Z')


def profiles():
    return call('settings.get')['document']['profiles']


def change(**settings):
    """Other settings for the Proton destination."""
    patch(dict(profiles=[dict(p, settings=dict(p['settings'], **settings)) if p['id'] == MINE else p for p in profiles()]))
    return {}


def setup(kind, **more):
    """One of the destination's setup steps, to its end; what Proton answered."""
    revision = call('settings.get')['metadata']['observedRevision']
    job = call('setup.' + kind, dict(profileId=MINE, expectedRevision=revision, **more))['setupId']
    done = wait(lambda: (s := call('setup.inspect', dict(id=job)))['state'] != 'running' and s, 'Proton answering ' + kind, 200)
    if done['state'] != 'completed':
        raise CannotLook('Proton did not do %s: %s' % (kind, (done.get('error') or {}).get('code')))
    return done.get('result') or {}


def own_folders():
    """name -> id of the folders that these checks made, as Proton lists them now. Just after a cut in the network it may need asking again."""
    for left in (2, 1, 0):
        try:
            return {f['name']: f['uid'] for f in setup('inspectAccount')['folders'] if OWN.fullmatch(f.get('name') or '')}
        except CannotLook:
            if not left:
                raise
            time.sleep(3)


def names(**more):
    """The names of keyring entries that these checks need: in a private file here, and not on a command line or in an answer."""
    path = WORK / 'proton-names.json'
    found = dict(json.loads(path.read_text()), **more)
    if more:
        path.write_text(json.dumps(found))
    return found


def forget():
    """put.gd as a new user finds it. The keyring stays as it is: the session is in it."""
    if in_guest.processes():
        try:
            in_guest.quit_app()
        except (CannotLook, OSError, ValueError):
            for process in in_guest.processes():
                os.kill(process['pid'], signal.SIGTERM)
            wait(lambda: not in_guest.processes(), 'put.gd ending', 30)
    for path in (in_guest.CONFIG, in_guest.DATA, in_guest.STATE, in_guest.CACHE):
        if path.exists():
            shutil.rmtree(path)
    return {}


def connect(deadline=60000, folder=False, share=False):
    """A Proton destination with the session on loan. With FOLDER, one of the checks' own is selected already.

    put.gd can delete nothing at Proton, so the folders of earlier runs are used again; two are made when they are missing."""
    fresh = dict(id=MINE, label='Proton test', provider='proton-drive', credentials=dict(mode='keychain', reference=names()['session']),
                 settings=dict(accountRootUid='', folderUid='', shareByDefault=share, linkExpirationDays=0, sharePasswordReference=None,
                               requestTimeoutMs=deadline))
    patch(dict(profiles=[p for p in profiles() if p['id'] != MINE] + [fresh]))
    change(accountRootUid=setup('inspectAccount')['accountRootUid'])
    found = own_folders()
    while len(found) < 2:
        name = dt.datetime.now(dt.timezone.utc).strftime('putgd-lab-map-%Y%m%dT%H%M%SZ')
        found[name] = setup('createFolder', input=dict(name=name))['uid']
        time.sleep(1.1)
    ours = sorted(found)[:2]
    if folder:
        change(folderUid=found[ours[0]], folderName=ours[0])
    return dict(folders=ours)


def select(name):
    """Select a folder without Settings."""
    return change(folderUid=own_folders()[name], folderName=name)


def saved():
    """What put.gd keeps for the destination."""
    found = next(p for p in profiles() if p['id'] == MINE)['settings']
    name = found.get('folderName') or ''
    return dict(folder=name if OWN.fullmatch(name) else 'another folder' if found['folderUid'] else '', share=found['shareByDefault'],
                days=found['linkExpirationDays'], password=bool(found['sharePasswordReference']), deadline=found['requestTimeoutMs'] / 1000)


def keep_password():
    """Remember which keyring entry has the stored link password."""
    names(password=next(p for p in profiles() if p['id'] == MINE)['settings']['sharePasswordReference'])
    return {}


def old_password():
    return change(sharePasswordReference=names()['password'])


def at_proton(name):
    """Whether Proton itself has a folder of that name, and put.gd's destination points to that very one."""
    uid = own_folders().get(name)
    return dict(there=bool(uid), selected=bool(uid) and next(p for p in profiles() if p['id'] == MINE)['settings']['folderUid'] == uid)


def shown():
    """What Settings shows of the destination."""
    found = call('ui.protonDestination', dict(action='inspect'))
    return dict(connected=found['connected'], busy=found['setupRunning'], folder=found['folder'] if OWN.fullmatch(found['folder']) else 'another line',
                status=re.sub(r'\S+@\S+', 'the account', found['status']))


def rows():
    return call('history.list', dict(limit=100))['records']


def upload(label):
    """Upload one small made-up picture; how it ended, and what History says of it. Its name stays here."""
    path = WORK / ('putgd-picture-%s.png' % secrets.token_hex(6))
    picture(path, 160 + sum(label.encode()) % 200, 90 + len(label))
    reply = call('upload.files', dict(paths=[str(path)], profileId=MINE), timeout=120)
    operation = reply.get('operationId') or reply['operations'][0]['operationId']
    found = ended(operation, 'the upload ending', 180)
    row = next((r for r in rows() if r.get('operationId') == operation), None)
    if found['state'] != 'completed' or not row:
        raise CannotLook('the upload ended %s: %s' % (found['state'], (found.get('error') or {}).get('code')))
    detail = call('history.detail', dict(id=row['id']))
    ends = detail.get('shareExpiresAt')
    days = ends and (dt.datetime.fromisoformat(ends.replace('Z', '+00:00')) - dt.datetime.now(dt.timezone.utc)).total_seconds() / 86400
    return dict(id=row['id'], share=detail.get('shareStatus'), link=bool(link_of(row['id'])), days=days and round(days, 2))


def send(mebibytes):
    """Start the upload of one file of random bytes, without a link, and answer at once. put.gd never sends it again under another name."""
    if next(p for p in profiles() if p['id'] == MINE)['settings'].get('shareByDefault'):
        raise CannotLook('the destination makes a link for every upload')
    path = WORK / ('putgd-picture-%s.bin' % secrets.token_hex(6))
    with path.open('wb') as file:
        for _ in range(mebibytes):
            file.write(os.urandom(1 << 20))
    patch(dict(naming=dict(collisionPolicy='skip')))
    names(began=time.time())
    reply = call('upload.files', dict(paths=[str(path)], profileId=MINE), timeout=120)
    operation = reply.get('operationId') or reply['operations'][0]['operationId']
    names(without_link=operation)
    return dict(operation=operation, bytes=mebibytes << 20)


def moving(operation):
    """How far that upload is: the seconds since its start, the bytes that put.gd counts as sent, and once it has ended, how."""
    found = call('operation.inspect', dict(id=operation))
    item = found['items'][0] if found.get('items') else {}
    over = found['state'] in ('completed', 'failed', 'cancelled', 'partial', 'interrupted')
    row = next((r for r in rows() if r.get('operationId') == operation), None) if over else None
    share = call('history.detail', dict(id=row['id'])).get('shareStatus') if row else None
    return dict(seconds=round(time.time() - names()['began'], 1), sent=(item.get('uploadProgress') or {}).get('bytesTransferred') or 0, state=found['state'], over=over,
                error=(item.get('error') or {}).get('code') or (found.get('error') or {}).get('code'),
                **(dict(id=row['id'], share=share, link=bool(link_of(row['id']))) if row else {}))


def clipboard(put=None):
    """Whether these words are still on the clipboard. What else is there may be a link, and stays here."""
    if put:
        in_guest.clipboard(put)
        names(clipboard=put)
    return dict(same=in_guest.clipboard() == names()['clipboard'])


def link_of(id):
    row = next(r for r in rows() if r['id'] == id)
    return (row.get('receipt') or {}).get('directUrl') or ''


def sharing(method, id):
    job = call(method, dict(id=id))['shareOperationId']
    return wait(lambda: (s := call('share.inspect', dict(id=job))).get('status', s.get('state')) not in ('pending', 'running') and s,
                'Proton answering about the link', 120).get('status')


def in_history(id):
    """Open History on this upload, with its details beside the list."""
    call('ui.show', dict(view='history'))
    wait(lambda: (page := call('ui.history', dict(action='inspect')))['rows'] and not page['busy'], 'History showing its rows', 30)
    chosen = call('ui.history', dict(action='select', ids=[id]))['selectedIds']
    call('ui.history', dict(action='openDetails'))
    if chosen != [id]:
        raise CannotLook('History did not select the upload')
    return mark(id)


def mark(id):
    """Remember the last change of this upload's link, so that the next one can be told from it."""
    names(change=call('history.detail', dict(id=id)).get('shareOperationId') or '')
    return {}


def outcome(id, seconds=90):
    """What History says of the link after the button that was just pressed; `new` is no when nothing came of it."""
    def look():
        detail = call('history.detail', dict(id=id))
        return (detail.get('shareOperationId') or '') != names()['change'] and detail.get('shareStatus') != 'pending' and detail
    end, found = time.monotonic() + seconds, look()
    while not found and time.monotonic() < end:
        time.sleep(.5)
        found = look()
    state = found or call('history.detail', dict(id=id))
    mark(id)
    return dict(new=bool(found), share=state.get('shareStatus'))


def keep_link(id):
    """Remember the link itself, here: once it is revoked, History has it no more, and what Proton says of it is what counts."""
    names(link=link_of(id))
    return {}


def kept_link():
    return asked(names()['link'])


def revoke(id):
    """Take the link back without History's button."""
    return dict(share=sharing('history.revokeLink', id))


def landed(id, name):
    """Whether Proton has this upload in the folder NAME. put.gd's helper asks Proton for the file, its folder and its content each time."""
    receipt = next(r for r in rows() if r['id'] == id)['receipt']
    return dict(there=receipt['objectReference']['folderUid'] == own_folders()[name] and sharing('history.inspectLink', id) in ('private', 'shared'))


def asked(url):
    """What Proton tells somebody without an account who has the link. What follows the # is the key, and stays here."""
    token = urllib.parse.urlsplit(url).path.rpartition('/')[2]
    request = urllib.request.Request('https://drive.proton.me/api/drive/urls/%s/info' % token,
                                     headers={'x-pm-appversion': 'web-drive@5.2.0', 'Accept': 'application/vnd.protonmail.v1+json'})
    try:
        with urllib.request.urlopen(request, timeout=20) as reply:
            return dict(opens=True, password=bool(json.load(reply)['Flags'] & 1))
    except urllib.error.HTTPError as error:
        try:
            code = json.load(error)['Code']
        except (ValueError, KeyError):
            code = None
        if code != 2501:        # Proton's "This file was not found"
            raise CannotLook('Proton did not say whether the link is there: %s, %s' % (error.code, code)) from None
        return dict(opens=False, password=False)


def stranger(id):
    url = link_of(id)
    if urllib.parse.urlsplit(url).hostname != 'drive.proton.me':
        return dict(opens=False, password=False)
    return asked(url)


def others():
    """command -> the PIDs of this script's other commands that still run: the connection to them may have ended before they did."""
    found = {}
    for path in Path('/proc').glob('[0-9]*/cmdline'):
        try:
            words = path.read_bytes().split(b'\0')
        except OSError:
            continue
        at = next((n for n, word in enumerate(words[1:3], 1) if word.endswith(b'/' + Path(__file__).name.encode())), None)
        if at and int(path.parent.name) not in (os.getpid(), os.getppid()):
            found.setdefault(os.fsdecode(words[at + 1]) if len(words) > at + 1 else '', []).append(int(path.parent.name))
    return found


def end_them(processes):
    for process in processes:
        with contextlib.suppress(ProcessLookupError):
            os.kill(process, signal.SIGTERM)


def settled(operation, natural, last):
    """Whether this upload has ended: by itself until NATURAL, or else, because it was cancelled, until LAST."""
    for end in (natural, last):
        if end == last:
            with contextlib.suppress(CannotLook, OSError, ValueError):      # refused when it has ended just now, so look once more
                call('operation.cancel', dict(id=operation))
        with contextlib.suppress(CannotLook, OSError, ValueError, KeyError):
            return bool(ended(operation, 'the upload ending', max(0, end - time.monotonic())))
    return False


def closed(url):
    """Whether Proton says that the link is gone, asked again after an answer that says neither."""
    for _ in range(3):
        with contextlib.suppress(CannotLook, OSError, ValueError):
            return not asked(url)['opens']
        time.sleep(2)
    return False


UPLOAD_SECONDS, LINK_SECONDS = 100, 90      # at most, for uploads to end by themselves and to take one link back


class TooLong(Exception):
    """No OSError, so that nothing on the way takes it for an answer."""


@contextlib.contextmanager
def at_most(seconds):
    """What is in this block ends after SECONDS, and is told so again every 5 seconds if it goes on."""
    def ring(*_):
        raise TooLong
    before = signal.signal(signal.SIGALRM, ring)
    signal.setitimer(signal.ITIMER_REAL, seconds, 5)
    try:
        yield
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
        signal.signal(signal.SIGALRM, before)


def taken_back(row, seconds):
    """None when this upload has no link, True when its link is gone now, and False for anything that can't be told."""
    try:
        with at_most(seconds):     # one that hangs must not use up the time of the others
            if row.get('uploadStatus') != 'uploaded':
                return None if row.get('uploadStatus') in ('failed', 'cancelled', 'skipped', 'conflict', 'local_only') else False
            id = row['id']
            state = wait(lambda: (s := call('history.detail', dict(id=id)).get('shareStatus')) != 'pending' and (s or 'none'), 'the link settling', 60)
            if state in ('unknown', 'failed'):      # also a link that could not be revoked is still there
                state = sharing('history.inspectLink', id)
            if state != 'shared':
                return None if state in ('private', 'revoked', 'none', 'not_requested') else False
            url = link_of(id)
            return sharing('history.revokeLink', id) == 'revoked' and closed(url)
    except Exception:       # one odd answer must not keep the next link open
        return False


def tidy(seconds=300):
    """Take back every link that this put.gd made at Proton; how many were taken back, and how many may be left. It answers within SECONDS.

    An upload can still be on its way, and make its link later. It gets a part of that time to end, and is cancelled then. What is left is
    shared by the links: one that hangs uses up its own share, and what the others don't need goes to those after them."""
    begun, unsure = time.monotonic(), 0
    never = set()
    with contextlib.suppress(OSError, ValueError, KeyError):    # nobody asked for a link of this one, so it leaves none, also when it was broken off
        never.add(names()['without_link'])
    natural, last, grace = begun + min(UPLOAD_SECONDS, seconds * .4), begun + seconds, min(15, seconds * .1)
    try:
        end_them(others().pop('tidy', ()))      # an earlier one of these, which nobody listens to any more
        with at_most(natural + grace - begun):
            while (running := others()) and time.monotonic() < natural:
                time.sleep(.5)
            if running:
                end_them(process for found in running.values() for process in found)
                time.sleep(grace / 8)      # what it has just asked for gets its entry
            lost = {o['id'] for o in call('operation.recent')['operations'] if (o.get('destination') or {}).get('profileId') == MINE
                    and not settled(o['id'], natural, natural + grace * .8)} - never
    except Exception:       # nobody knows whether an upload still runs; the links that are there go all the same
        lost, unsure = set(), 1
    with at_most(min(20, seconds * .1)):
        mine = [row for row in rows() if row.get('profileId') == MINE and row.get('operationId') not in lost | never]
    found = []
    for left in range(len(mine), 0, -1):
        share = min(LINK_SECONDS, (last - time.monotonic()) / left)
        found.append(share > 0 and taken_back(mine[-left], share))      # without time for it, it may still be open
    return dict(taken=found.count(True), left=len(lost) + found.count(False) + unsure)


COMMANDS = dict(connect=connect, change=change, select=select, saved=saved, keep_password=keep_password, old_password=old_password, forget=forget, clipboard=clipboard, at_proton=at_proton, shown=shown, upload=upload, landed=landed, send=send, moving=moving,
                in_history=in_history, outcome=outcome, keep_link=keep_link, kept_link=kept_link, revoke=revoke,
                stranger=stranger, tidy=tidy)


def quiet(command):
    """COMMAND, which may fail only in our own words: an error of any other kind can repeat what put.gd, Proton or a program said."""
    def run(**arguments):
        try:
            return command(**arguments)
        except CannotLook:      # also a refusal by put.gd, which gives its code and not its sentence
            raise
        except Exception as error:
            trace = error.__traceback__
            while trace.tb_next:
                trace = trace.tb_next
            raise CannotLook('%s ended with %s at %s:%d' % (command.__name__, type(error).__name__, Path(trace.tb_frame.f_code.co_filename).name,
                                                            trace.tb_lineno)) from None
    return run


if __name__ == '__main__':
    in_guest.COMMANDS = {name: quiet(command) for name, command in COMMANDS.items()}
    raise SystemExit(in_guest.main())
