"""The clean-up of the Proton checks in a real guest, without a session: `proton.py rehearse`.

The guest, put.gd, the cut in the network and every step of the clean-up are the real ones. Made up are only the links and Proton's answers;
the stand-in still needs the network for each of them. Each part is one way in which a check can end, with something made to fail on purpose."""
import json
from pathlib import Path
import tempfile

from tools.lab.map_suite import guest, proton
from tools.lab.map_suite.api import utc

STAND_IN = '''#!/usr/bin/env python3
import json, socket, time
import in_guest
import proton_real as real

PLACE = in_guest.WORK / 'made-up-links.json'
links = json.loads(PLACE.read_text()) if PLACE.exists() else {}


def make(stuck=False):
    PLACE.write_text(json.dumps(dict(one='stuck' if stuck else 'shared', two='shared')))
    return {}


def call(method, params=None):
    return dict(operations=[]) if method == 'operation.recent' else dict(shareStatus='revoked' if links[params['id']] == 'revoked' else 'shared')


def sharing(method, id):
    while links[id] == 'stuck':
        time.sleep(100)
    socket.create_connection(('put.gd', 443), 5).close()
    links[id] = 'revoked'
    PLACE.write_text(json.dumps(links))
    return 'revoked'


real.__file__, real.LINK_SECONDS = __file__, 10
real.call, real.sharing, real.link_of = call, sharing, lambda id: id
real.rows = lambda: [dict(id=id, operationId=id, profileId=real.MINE, uploadStatus='uploaded') for id in links]
real.asked = lambda id: dict(opens=links[id] != 'revoked')
in_guest.COMMANDS = dict(make=make, tidy=real.quiet(real.tidy))
raise SystemExit(in_guest.main())
'''
# In front of the guest's own programs for root.
BREAK = 'mkdir -p /usr/local/sbin && for t in iptables ip6tables nft; do printf "#!/bin/sh\\n%s\\n" > /usr/local/sbin/$t && chmod 755 /usr/local/sbin/$t || exit 1; done'
REPAIR = 'rm -f /usr/local/sbin/iptables /usr/local/sbin/ip6tables /usr/local/sbin/nft'
# name: what is wrong when the check ends, and whether a link has to be left and an error of the network step written down
PARTS = {
    'nothing is wrong': dict(),
    'the network is still cut': dict(cut=True),
    'the network is up, and the step that mends it fails': dict(broken='exit 2', error=True),
    'the network is up, and the step that mends it hangs': dict(broken='exec sleep 200', error=True),
    'the first link can not be taken back': dict(stuck=True, left=1),
    'the network is cut, and the step that mends it fails': dict(cut=True, broken='exit 2', error=True, left=2),
}


def part(g, out, name, number, cut=False, broken=None, stuck=False, error=False, left=0):
    """What went otherwise than it has to, as a list."""
    (out / 'afterwards/clean-up.txt').unlink(missing_ok=True)
    folder = out / ('rehearsal-%d' % number)
    folder.mkdir()
    proton.tell(g, 'make', stuck=stuck)
    at = utc()
    (folder / proton.SENT).write_text(at + '\n')
    if cut:
        g.root(proton.CUT)
    if broken:
        g.root(BREAK % broken)
    before, proton.TIDYING = proton.TIDYING, 40 if left else proton.TIDYING
    try:
        proton.take_back(out)
    finally:
        proton.TIDYING = before
    answer = json.loads((folder / 'links-left.json').read_text()) if (folder / 'links-left.json').exists() else {}
    said = (out / 'afterwards/clean-up.txt').read_text() if (out / 'afterwards/clean-up.txt').exists() else ''
    words = proton.open_words(out).get(folder, '')
    (folder / 'said.txt').write_text('%s\n%s\n%s' % (name, words or 'no link is open', said))
    wrong = ['%s links were left, not %d' % (answer.get('left'), left)] * (answer.get('left') != left)
    wrong += ['the open link is not in the result with its time'] * (bool(left) != (at in words))
    wrong += ['an error of the network step was ' + ('not written down' if error else 'written down: ' + said)] * (error != ('online:' in said))
    guest.nightly.save(folder / 'links-left.json', dict(taken=0, left=0, rehearsal=answer))    # nothing of it was ever at Proton
    g.root(REPAIR)
    if cut and broken:
        proton.online(g)
    if (found := proton.look_outside(g)) != 'reached':
        wrong.append('afterwards the network was ' + (found or 'not there'))
    return wrong


def run(g, out):
    """name -> what went wrong in it."""
    g.put(Path(__file__).with_name('proton_guest.py'), 'proton_real.py')
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder) / 'proton_guest.py').write_text(STAND_IN)
        g.put(Path(folder) / 'proton_guest.py')
    found = {}
    for number, (name, more) in enumerate(PARTS.items()):
        found[name] = part(g, out, name, number, **more)
        print('%s %s: %s' % (utc(), name, '; '.join(found[name]) or 'as it has to be'), flush=True)
    return found
