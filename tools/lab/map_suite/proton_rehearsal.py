"""The clean-up of the Proton checks in a real guest, without a session: `proton.py rehearse`.

The guest, put.gd, the cut in the network and every step of the clean-up are the real ones. Made up are only the links and Proton's answers;
the stand-in still needs the network for each of them. Each part is one way in which a check can end, with something made to fail on purpose."""
import json
from pathlib import Path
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


def run(g, out):
    """name -> what went wrong in it."""
    g.put(Path(__file__).with_name('proton_guest.py'), 'proton_real.py')
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / 'proton_guest.py').write_text(STAND_IN)
        g.put(Path(folder) / 'proton_guest.py')
    print('%s root has the PATH %s, and `sudo` in the session gives %s' % (utc(), g.root('echo "$PATH"').strip(), g.ssh('sudo -n -l 2>/dev/null | grep -o "secure_path=[^,]*" || echo no secure_path').strip()), flush=True)
    found = {}
    for number, (name, more) in enumerate(PARTS.items()):
        found[name], took, limit = part(g, out, name, number, **more)
        print('%s %s: %s (%d of %d seconds)' % (utc(), name, '; '.join(found[name]) or 'as it has to be', took, limit), flush=True)
    return found
