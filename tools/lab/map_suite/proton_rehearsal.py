"""The clean-up of the Proton checks and their clicks in History in a real guest, without a session: `proton.py rehearse`.

The guest, put.gd, the cut in the network and every step of the clean-up are the real ones. Made up are only the links and Proton's answers;
the stand-in still needs the network for each of them. Each part is one way in which a check can end, with something made to fail on purpose."""
import contextlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from tools.lab.map_suite import guest, proton
from tools.lab.map_suite.api import utc

STAND_IN = '''#!/usr/bin/env python3
import json, socket, time
import in_guest
import proton_real as real

PLACE = in_guest.WORK / 'made-up-links.json'
made = json.loads(PLACE.read_text()) if PLACE.exists() else dict(links={})
links = made['links']


def make(stuck=False, upload=False, seconds=90):
    PLACE.write_text(json.dumps(dict(links=dict(one='stuck' if stuck else 'shared', two='shared'), upload=upload, seconds=seconds)))
    return {}


def upload():
    time.sleep(1000)


def call(method, params=None):
    if method == 'operation.recent':
        return dict(operations=[dict(id='upload', destination=dict(profileId=real.MINE))] * made['upload'])
    return {} if method == 'operation.cancel' else dict(shareStatus='revoked' if links[params['id']] == 'revoked' else 'shared')


def ended(operation, what, seconds):
    time.sleep(seconds)
    raise in_guest.CannotLook(what + ' did not happen')


def sharing(method, id):
    while links[id] == 'stuck':
        time.sleep(100)
    socket.create_connection(('put.gd', 443), 5).close()
    links[id] = 'revoked'
    PLACE.write_text(json.dumps(made))
    return 'revoked'


real.__file__, real.LINK_SECONDS = __file__, made.get('seconds')
real.call, real.ended, real.sharing, real.link_of = call, ended, sharing, lambda id: id
real.rows = lambda: [dict(id=id, operationId=id, profileId=real.MINE, uploadStatus='uploaded') for id in links]
real.asked = lambda id: dict(opens=links[id] != 'revoked')
in_guest.COMMANDS = dict(make=make, upload=upload, tidy=real.quiet(real.tidy))
raise SystemExit(in_guest.main())
'''
# Made up: that an upload to the lab's own S3 server went to Proton, and its link. History, its buttons and what they start are the real ones.
MADE_UP = '''#!/usr/bin/env python3
import json, sqlite3, sys
import in_guest
import proton_guest as real

FILE = in_guest.DATA / 'history.sqlite'


def changed(value, link):
    if isinstance(value, list):
        return [changed(more, link) for more in value]
    if not isinstance(value, dict):
        return value
    value = {key: changed(more, link) for key, more in value.items()}
    if 'providerId' in value and 'profileId' in value:
        value.update(providerId='proton-drive', profileId=real.MINE, settings=dict(accountRootUid='made-up-root', folderUid='made-up-folder', folderName='made-up-folder-20261224T010203Z'))
    if 'objectReference' in value and 'destination' in value:
        value.update(objectReference=dict(nodeUid='made-up-file', folderUid='made-up-folder'), directUrl=link)
    if 'uploadStatus' in value:
        value['shareStatus'] = 'shared' if link else 'private'
    return value


def write(link):
    with sqlite3.connect(FILE, timeout=20) as connection:
        for table in ('history', 'operations', 'item_state'):
            for id, data in connection.execute('SELECT id, data FROM ' + table).fetchall():
                connection.execute('UPDATE %s SET data = ? WHERE id = ?' % table, (json.dumps(changed(json.loads(data), link)).encode(), id))
        connection.execute('UPDATE history SET profile_id = ?', (real.MINE,))


def upload():
    """One upload in History as the check leaves it, in the same put.gd that made it: private, without a link."""
    (in_guest.WORK / 'proton-names.json').write_text('{}')      # a loan brings its own
    endpoint, in_guest.PROFILE = in_guest.s3(), real.MINE
    in_guest.patch(dict(profiles=[dict(
        id=real.MINE, label='Proton test', provider='s3', credentials=dict(mode='session', reference=None),
        settings=dict(aclMode='public-read', addressing='path', bucket='fixture', connectTimeoutMs=5000, endpoint=endpoint, lowSpeedBytesPerSecond=1,
                      lowSpeedTimeSeconds=60, objectPrefix='map/', publicUrlBase=endpoint + '/fixture', region='us-east-1', requestTimeoutMs=60000, storageClass='STANDARD'))]))
    in_guest.store_key()
    id = real.upload('history')['id']
    write('')
    return dict(id=id)


def share():
    """As after Create share link: the link is there, and History shows the upload again."""
    write('https://drive.proton.me/urls/' + 'MADEUP0000#madeupmadeup')
    row = real.rows()[0]['id']
    in_guest.call('ui.history', dict(action='clearSelection'))
    real.in_history(row)
    return state()


def state():
    row = real.rows()[0]
    detail = in_guest.call('history.detail', dict(id=row['id']))
    return dict(id=row['id'], share=detail.get('shareStatus'), link=bool(real.link_of(row['id'])))


in_guest.COMMANDS = dict(upload=upload, share=share, state=state)
raise SystemExit(in_guest.main())
'''
# Made up: that the destination is Proton. put.gd, its uploads, how it counts them and the slow connection are the real ones; the server is on the
# builder, at the other end of the guest's own ssh, so that what is sent there leaves the guest by its network card.
OVER_THERE = '''#!/usr/bin/env python3
import in_guest
import proton_real as real

real.__file__ = __file__
small = real.upload


def connect(deadline, folder):
    endpoint, in_guest.PROFILE = real.names()['endpoint'], real.MINE
    in_guest.patch(dict(profiles=[dict(
        id=real.MINE, label='Proton test', provider='s3', credentials=dict(mode='session', reference=None),
        settings=dict(aclMode='public-read', addressing='path', bucket='fixture', connectTimeoutMs=5000, endpoint=endpoint, lowSpeedBytesPerSecond=1,
                      lowSpeedTimeSeconds=60, objectPrefix='map/', publicUrlBase=endpoint + '/fixture', region='us-east-1', requestTimeoutMs=600000, storageClass='STANDARD'))]))
    in_guest.store_key()
    return dict(folders=['made-up'])


def moving(operation):
    found = real.moving(operation)
    return dict(found, share='private', link=False) if found['over'] else found


in_guest.COMMANDS = dict(real.COMMANDS, connect=connect, moving=moving, upload=lambda label: dict(small(label), share='private', link=False),
                         landed=lambda id, name: dict(there=True))
in_guest.COMMANDS = {name: real.quiet(command) for name, command in in_guest.COMMANDS.items()}
raise SystemExit(in_guest.main())
'''
BROKEN = '/var/tmp/putgd-map-broken'        # in front of the guest's own programs, for the step that mends the network
BREAK = 'mkdir -p %s && for t in iptables ip6tables nft; do printf "#!/bin/sh\\n%%s\\n" > %s/$t && chmod 755 %s/$t || exit 1; done' % (BROKEN, BROKEN, BROKEN)
FIRST = 'PATH=%s:$PATH; export PATH\n' % BROKEN
# name: what is wrong when the check ends, and whether a link has to be left and an error of the network step written down.
# WHOLE: with the clean-up's real limits, to see that it ends within them; the others get less time where a link has to stay open.
PARTS = {
    'nothing is wrong': dict(),
    'the network is still cut': dict(cut=True),
    'the network is up, and the step that mends it fails': dict(broken='exit 2', error=True),
    'the network is up, and the step that mends it hangs': dict(broken='exec sleep 1000', error=True),
    'the first link can not be taken back': dict(stuck=True, left=1),
    'the network is cut, and the step that mends it fails': dict(cut=True, broken='exit 2', error=True, left=2),
    'an upload was interrupted, the first link hangs, and so does the step that mends the network':
        dict(upload=True, stuck=True, broken='exec sleep 1000', error=True, left=2, whole=True),
    'the same with the network cut': dict(upload=True, stuck=True, cut=True, broken='exec sleep 1000', error=True, left=3, whole=True),
}


def part(g, out, name, number, cut=False, broken=None, stuck=False, upload=False, error=False, left=0, whole=False):
    """(what went otherwise than it has to, as a list; the seconds of the clean-up; its limit)."""
    (out / 'afterwards/clean-up.txt').unlink(missing_ok=True)
    folder = out / ('rehearsal-%d' % number)
    folder.mkdir()
    proton.tell(g, 'make', stuck=stuck, upload=upload, seconds=90 if whole else 10)
    if upload:
        g.ssh('setsid -f python3 "$HOME/map-check/proton_guest.py" upload "{}" > /dev/null 2>&1 < /dev/null')
    at = utc()
    (folder / proton.SENT).write_text(at + '\n')
    before = proton.TIDYING, proton.MEND
    proton.TIDYING = 100 if left and not whole else proton.TIDYING
    limit = proton.TIDYING
    try:
        if cut:
            g.root(proton.CUT)
        if broken:
            g.root(BREAK % broken)
            proton.MEND = FIRST + proton.MEND
        begun = time.monotonic()
        proton.take_back(out)
        took = round(time.monotonic() - begun)
    finally:
        proton.TIDYING, proton.MEND = before
        try:
            g.root('rm -f %s/iptables %s/ip6tables %s/nft' % (BROKEN, BROKEN, BROKEN))
        finally:
            proton.online(g)
    answer = json.loads((folder / 'links-left.json').read_text()) if (folder / 'links-left.json').exists() else {}
    said = (out / 'afterwards/clean-up.txt').read_text() if (out / 'afterwards/clean-up.txt').exists() else ''
    words = proton.open_words(out).get(folder, '')
    (folder / 'said.txt').write_text('%s\n%d of %d seconds\n%s\n%s' % (name, took, limit, words or 'no link is open', said))
    wrong = ['%s links or uploads were left, not %d' % (answer.get('left'), left)] * (answer.get('left') != left)
    wrong += ['it took %d seconds, and has %d' % (took, limit)] * (took > limit + 3)
    wrong += ['the open link is not in the result with its time'] * (bool(left) != (at in words))
    wrong += ['an error of the network step was ' + ('not written down' if error else 'written down: ' + said)] * (error != ('mend:' in said))
    wrong += ['the step for the links ended without an answer'] * ('links:' in said)
    guest.nightly.save(folder / 'links-left.json', dict(taken=0, left=0, rehearsal=answer))    # nothing of it was ever at Proton
    if (found := proton.look_outside(g)) != 'reached':
        wrong.append('afterwards the network was ' + (found or 'not there'))
    return wrong, took, limit


def clicks(g, out):
    """What went otherwise than it has to when the buttons of an upload's details in History are clicked without a network, as a list."""
    from tools.lab.map_suite.app import start
    from tools.lab.map_suite.checks import proton as checks
    folder = out / 'rehearsal-clicks'
    folder.mkdir()
    before, g.check_out = g.check_out, folder
    wrong = []
    try:
        g.put(Path(__file__).parents[1] / 'surface_driver/fixtures/s3_server.py')
        with tempfile.TemporaryDirectory() as place:
            (Path(place) / 'made_up.py').write_text(MADE_UP)
            g.put(Path(place) / 'made_up.py')
        proton.tell(g, 'forget')
        start(g)
        row = g.ask('upload', 240, script='made_up.py')
        proton.tell(g, 'in_history', id=row['id'])
        for name in ('Create share link', 'Inspect link', 'Revoke link…'):
            if name != 'Create share link':
                g.ask('share', script='made_up.py')
            picture = name.replace(' ', '-').strip('…').lower()
            guest.Guest.frame(g, 'before-' + picture)
            with proton.offline(g):
                try:
                    checks.under_history(g, name)
                    if name == 'Revoke link…':
                        g.click(checks.QUESTION, 'Revoke link')
                    if not proton.tell(g, 'outcome', id=row['id'])['new']:
                        wrong.append('a click on %s did nothing' % name)
                except guest.CouldntRun as error:
                    wrong.append(str(error))
                    guest.Guest.frame(g, picture)      # nothing of an account is on this screen
    finally:
        g.check_out = before
    guest.nightly.save(folder / 'clicks.json', dict(wrong=wrong))
    return wrong


def speed(g, count):
    """Megabits per second that leave the guest, over COUNT random bytes."""
    begun = time.monotonic()
    took = proton.lab.command(proton.lab.ssh_args(g.run) + ['head -c %d /dev/urandom | base64 -w 0' % count], timeout=120)
    return round(len(took.stdout) * 8 / (time.monotonic() - begun) / 1e6, 2)


@contextlib.contextmanager
def far_server(g, place):
    """The lab's test server on this builder, and the address by which the guest gets to it."""
    (place / 'control.json').write_text('{}')
    server = subprocess.Popen([sys.executable, str(Path(__file__).parents[1] / 'surface_driver/fixtures/s3_server.py'), str(place)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    way = None
    try:
        end = time.monotonic() + 15
        while not (place / 'port').exists() or not (place / 'port').read_text():
            g.expect_lab(time.monotonic() < end and server.poll() is None, 'the test server did not start')
            time.sleep(.1)
        words = proton.lab.ssh_args(g.run)
        way = subprocess.Popen([*words[:-1], '-N', '-o', 'ExitOnForwardFailure=yes', '-R', '18080:127.0.0.1:' + (place / 'port').read_text(), words[-1]],
                               stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(2)
        g.expect_lab(way.poll() is None, 'the guest has no way to the test server')
        yield 'http://127.0.0.1:18080'
    finally:
        for process in (way, server):
            if process:
                process.terminate()
                process.wait(20)


def slowly(g, out):
    """What went otherwise than it has to with a big upload over a slow connection, as a list: the check itself, and one that was broken off."""
    from tools.lab.map_suite.checks import proton as checks
    wrong, speeds, limit = [], {}, proton.RATE / 1e6

    def measured(when, slow=False, shared=False):
        speeds[when] = speed(g, 300_000 if shared else 1_500_000 if slow else 20_000_000)
        if not ((shared or .75 * limit < speeds[when]) and speeds[when] < 1.1 * limit if slow else speeds[when] > 10 * limit):
            wrong.append('%s the guest sent %s Mbit/s' % (when, speeds[when]))
    g.put(Path(__file__).with_name('proton_guest.py'), 'proton_real.py')
    loan = proton.Lent(g.run, g.row, g.tag, out, proton.Watched(out))
    loan.check_out = out
    proton.note(out, until=time.time() + g.job.remaining() - 60)
    with tempfile.TemporaryDirectory() as folder:
        place = Path(folder)
        (place / 'proton_guest.py').write_text(OVER_THERE)
        g.put(place / 'proton_guest.py')
        with far_server(g, place) as endpoint:
            proton.whisper(g, 'proton-names.json', json.dumps(dict(endpoint=endpoint)))
            measured('before')
            with proton.slowed(loan):
                measured('slowed', slow=True)
            measured('after it was lifted')
            check = guest.choose('proton.slow-upload', g.desktop, g.package, lent=True)[0]
            done = guest.attempt(loan, check)
            print('%s the check with a made-up Proton: %s: %s' % (utc(), done['result'], done['reason']), flush=True)
            if done['result'] != guest.PASSED:
                wrong.append('the check with a made-up Proton: ' + done['reason'])
            measured('after the check')
            try:
                loan.ask('send', script='proton_guest.py', mebibytes=checks.BIG_FILE)
                wrong.append('a second big file was sent')
            except guest.CouldntRun as error:
                print('%s a second big file: %s' % (utc(), error), flush=True)
                if 'needs a new yes' not in str(error):
                    wrong.append('a second big file was refused for another reason: %s' % error)
            # The checks were killed in the middle of the upload: nothing in them lifts anything, and `lent` has to.
            broken = out / 'rehearsal-broken-off'
            broken.mkdir()
            (broken / proton.SENT).write_text(utc() + '\n')
            g.root(proton.SLOW)
            sent = proton.tell(g, 'send', mebibytes=checks.BIG_FILE)
            time.sleep(20)
            if proton.tell(g, 'moving', operation=sent['operation'])['over']:
                wrong.append('the upload ended before it could be broken off')
            measured('in the middle of an upload that is broken off', slow=True, shared=True)
            begun = time.monotonic()
            proton.take_back(out)
            took = round(time.monotonic() - begun)
            measured('after the clean-up')
            if not proton.tell(g, 'moving', operation=sent['operation'])['over']:
                wrong.append('the upload still ran after the clean-up')
            if proton.open_links(out) or (out / 'afterwards/clean-up.txt').exists():
                wrong.append('the clean-up of the upload that was broken off did not do all it has to')
            print('%s the clean-up of an upload that was broken off took %d seconds' % (utc(), took), flush=True)
    print('%s Mbit/s that the guest sent: %s' % (utc(), json.dumps(speeds)), flush=True)
    guest.nightly.save(out / 'speeds.json', dict(speeds=speeds, wrong=wrong))
    return wrong


def run(g, out, short=False, slow=False):
    """name -> what went wrong in it."""
    if slow:
        found = {'a big upload over a slow connection': slowly(g, out)}
        print('%s a big upload over a slow connection: %s' % (utc(), '; '.join(*found.values()) or 'as it has to be'), flush=True)
        return found
    found = {'the buttons in History without a network': clicks(g, out)}
    print('%s the buttons in History without a network: %s' % (utc(), '; '.join(found['the buttons in History without a network']) or 'as it has to be'), flush=True)
    if short:
        return found
    g.put(Path(__file__).with_name('proton_guest.py'), 'proton_real.py')
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / 'proton_guest.py').write_text(STAND_IN)
        g.put(Path(folder) / 'proton_guest.py')
    print('%s root has the PATH %s, and `sudo` in the session gives %s' % (utc(), g.root('echo "$PATH"').strip(), g.ssh('sudo -n -l 2>/dev/null | grep -o "secure_path=[^,]*" || echo no secure_path').strip()), flush=True)
    for number, (name, more) in enumerate(PARTS.items()):
        found[name], took, limit = part(g, out, name, number, **more)
        print('%s %s: %s (%d of %d seconds)' % (utc(), name, '; '.join(found[name]) or 'as it has to be', took, limit), flush=True)
    return found
