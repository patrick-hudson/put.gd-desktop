"""The builder's Proton session on loan to a guest: however the run ends, the guest goes only when the session is home."""
import contextlib
import datetime as dt
import importlib.util
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import textwrap
import time
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tests.desktop.test_map_suite_guard import SETUP
from tools.lab import proton_lab
from tools.lab.map_suite import guard, guest, proton
from tools.lab.map_suite.api import CouldntRun

FOLDER = 'putgd-lab-map-20261223T010203Z'

# proton.py with the real guard and real processes. Pretended are only the machine's numbers, the virtual machine (a program
# that sleeps), what the check does, and proton_lab.py. That one has another name here: Tier 1 looks for its real name among
# all processes of the machine.
STUB = "import os, sys\nsys.argv.insert(1, os.environ['HOME'] + '/state')\n" + SETUP + textwrap.dedent('''
    import json, types
    sys.argv[1:2] = []
    home = Path(os.environ['HOME'])
    from tools.lab.map_suite import guest, proton, source
    guard.machine, guard.EVERY, proton.STEP = lambda: 'd69', .1, 2
    proton.ME, proton.TOOL, proton.WAITING = Path(__file__), home / 'stand_in.py', 4
    proton.lending = lambda run: any(b'stand_in.py' in (line := b' '.join(guard.read_proc(pid, 'cmdline'))) and b' lend ' in line
                                     and os.fsencode(run) in line for pid in guard.processes())
    proton.LIFE = float(os.environ.get('LIFE', 60))
    proton.too_late = lambda *_: None
    proton.outside = lambda out, limit: {k: v for k, v in os.environ.items() if k != guard.VARIABLE}
    guest.rows = lambda: {'kubuntu-kde-wayland': dict(desktop='kubuntu-kde-wayland', golden='x')}
    guest.published = lambda *_: (None, 'c')
    guest.BASE, proton.ROOT = home, home
    guest.clean = lambda g: None
    guest.Guest.put = lambda *_: None
    guest.Guest.screen = lambda self: types.SimpleNamespace(size=(1280, 800))
    from tools.lab.map_suite import app
    app.install_file = app.with_companion = lambda g: None
    proton.whisper = lambda *_: None
    proton.results.write = lambda *_: None

    def boot(row, run, out, job, limit):
        run.mkdir(parents=True)
        (run / 'disk.qcow2').write_text('the only session')
        machine = subprocess.Popen(['sleep', '120'], env=proton.outside(out, limit), start_new_session=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        (run / 'state.json').write_text(json.dumps(dict(pid=machine.pid, vnc_display=71)))
        (home / 'pid').write_text(str(machine.pid))
    proton.boot = boot

    def retire(run, out):
        os.kill(int((home / 'pid').read_text()), 9)
        (run / 'disk.qcow2').unlink()
        (run / 'state.json').unlink()
    guest.retire = retire

    def attempt(g, check, *more):
        (home / 'checking').touch()
        time.sleep(float(os.environ.get('CHECK', 0)))
        return dict(recipe=check.name, result='failed' if more else 'passed', seconds=1, at='now', reason='it says so of putgd-lab-map-20261223T010203Z')
    guest.attempt = attempt
    guest.every_break = lambda g, check: attempt(g, check, 'red')
    if sys.argv[1] == 'reap':
        print(guard.reap())
    else:
        raise SystemExit(proton.main())
''')

# `lend`, `recover` and `check` as they look from outside. BAD: where the way back ends.
TOOL = '''
import json, os, subprocess, sys, time
from pathlib import Path
home, words, bad = Path(os.environ['HOME']), sys.argv[1:], os.environ.get('BAD', '').split()
(home / 'asked').open('a').write(words[0] + '\\n')
at = lambda name: words[words.index(name) + 1]
if words[0] == 'check':
    while ('long' in bad and (home / 'checking').exists() or 'early' in bad) and not (home / 'go on').exists():
        time.sleep(.1)
    raise SystemExit('check' in bad and (home / 'checking').exists())
if words[0] == 'recover':
    place = Path(words[1]) / 'lend.json'
    if 'recover' not in bad:
        place.write_text(json.dumps(dict(json.loads(place.read_text()), step='recovered')))
    raise SystemExit('recover' in bad)
place = home / 'putgd-lab/proton/receipts' / ('now-' + Path(words[1]).name) / 'lend.json'
place.parent.mkdir(parents=True)
def step(name):
    place.touch(0o600)
    place.write_text(json.dumps(dict(run=words[1], session=at('--session'), step=name, updated='1')))
step('provisioned')
subprocess.call(words[words.index('--') + 1:], env=dict(os.environ, PUTGD_LAB_PROTON_REFERENCE='putgd-lab-secret'))
step('tested')
if 'stop' in bad:       # stop_app: subprocess.TimeoutExpired, a traceback, and the session is still in the guest
    raise SystemExit(1)
if 'slow' in bad:
    while not (home / 'go on').exists():
        time.sleep(.1)
step('collected')
if 'return' in bad:
    raise SystemExit(1)
if 'receipt' in bad:
    place.write_text('')
    raise SystemExit(1)
step('cleaned')
'''


@pytest.fixture
def start(tmp_path):
    """Start a run in a home of its own; at the end nothing of it is left."""
    (tmp_path / 'stub.py').write_text(STUB)
    (tmp_path / 'stand_in.py').write_text(TOOL)
    (tmp_path / 'putgd-lab/locks').mkdir(parents=True)
    started = []

    def begin(*words, wait=True, until='checking', **more):
        words = words or ('run', 'v26.1222.9658-nightly', '--check', 'proton.folder', '--desktop', 'kubuntu-kde-wayland', '--package', 'deb')
        process = subprocess.Popen([sys.executable, str(tmp_path / 'stub.py'), *words], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   cwd=guest.ROOT, env={**os.environ, 'HOME': str(tmp_path), 'PYTHONDONTWRITEBYTECODE': '1', **more})
        started.append(process)
        if wait:
            said = process.communicate(timeout=50)[0]
            assert (tmp_path / 'pid').exists() and (tmp_path / 'asked').exists(), said
            return said, process.returncode
        end = time.monotonic() + 20
        while not (tmp_path / until).exists():
            assert time.monotonic() < end and process.poll() is None, 'it did not get as far as ' + until
            time.sleep(.05)
        return process
    (tmp_path / 'state').mkdir()
    yield begin
    mark, ours = os.fsencode('HOME=%s' % tmp_path), lambda: [
        pid for pid, row in guard.processes().items() if row[2] not in 'ZX' and mark in guard.read_proc(pid, 'environ')]
    end = time.monotonic() + 20
    while left := ours():       # whatever the test did, also after it failed: some of these outlive their parents on purpose
        assert time.monotonic() < end, 'processes of the test are still running'
        for pid in left:
            with contextlib.suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
        time.sleep(.05)
    for process in started:
        process.communicate()


def state(home):
    """(whether the guest runs, whether its disk is there, what proton_lab.py was asked, the run's folder)."""
    row = guard.processes().get(int((home / 'pid').read_text()))
    return (bool(row) and row[2] not in 'ZX', any(home.glob('work/lab-runs/m*/disk.qcow2')), (home / 'asked').read_text().split(),
            next(p.parent for p in home.glob('runs/*/loan.json')))


def test_a_run_lends_once_and_the_guest_goes_when_the_session_is_home(start, tmp_path):
    said, code = start()
    up, disk, asked, out = state(tmp_path)
    assert (code, up, disk, asked) == (0, False, False, ['check', 'lend', 'check']), said
    assert 'passed' in said and 'broken on purpose' in said and (Path(str(out) + '-red') / 'results.json').exists()
    kept = said + ''.join(p.read_text() for p in out.parent.rglob('*') if p.is_file())
    assert 'putgd-lab-secret' not in kept and 'receipts' not in kept and said.count('disk.qcow2') == 1
    assert '\n0 names, links, addresses or pictures in the ' in said and FOLDER not in kept


def test_two_checks_share_one_loan(start, tmp_path):
    said, code = start('run', 'v26.1222.9658-nightly', '--check', 'proton.sharing,proton.folder', '--desktop', 'kubuntu-kde-wayland', '--package', 'deb')
    up, disk, asked, out = state(tmp_path)
    assert (code, up, disk, asked) == (0, False, False, ['check', 'lend', 'check']), said
    for folder in (out, Path(str(out) + '-red')):
        assert [r['recipe'] for r in json.loads((folder / 'results.json').read_text())['results']] == ['proton.sharing', 'proton.folder']


# How the check ends: by itself, at the end of its time, by an order to stop, or with its runner killed.
@pytest.mark.parametrize('end, bad', [*((end, bad) for end in ('time', 'stop', 'killed') for bad in ('', 'stop recover')),
                                      *(('by itself', bad) for bad in ('stop', 'stop recover', 'return recover', 'receipt'))])
def test_the_guest_stays_as_it_is_unless_the_session_came_back(start, tmp_path, end, bad):
    more = dict(BAD=bad, CHECK='0' if end == 'by itself' else '40', LIFE='3' if end == 'time' else '60')
    if end in ('by itself', 'time'):
        said, code = start(**more)
    else:
        process = start(wait=False, **more)
        process.send_signal(signal.SIGTERM if end == 'stop' else signal.SIGKILL)
        said, code = process.communicate(timeout=50)[0], process.returncode
        if end == 'killed':     # on a builder the guard's own watcher does this
            assert start('reap', **more)[1] == 0
    up, disk, asked, out = state(tmp_path)
    lost = 'recover' in bad or bad == 'receipt'
    assert (up, disk) == (lost, lost), said
    assert asked.count('recover') == (bad in ('stop', 'stop recover', 'return recover'))
    assert asked[-1] == ('check' if not lost else 'lend' if bad == 'receipt' else 'recover')      # never a look with the session away
    assert (out / proton.KEPT).exists() == lost
    if lost:
        words = (out / proton.KEPT).read_text()
        assert 'VNC 71' in words and 'disk.qcow2' in words and not (out / 'results.json').exists()
        assert end == 'killed' or code == 1 and 'THE GUEST STAYS UP' in said


def test_a_loan_that_ends_late_is_waited_for_and_then_left_alone_until_somebody_looks(start, tmp_path):
    said, code = start(BAD='slow', LIFE='3')
    up, disk, asked, out = state(tmp_path)
    assert (code, up, disk, asked) == (1, True, True, ['check', 'lend'])
    (tmp_path / 'go on').touch()
    assert start('bring-home', str(out))[1] == 0
    up, disk, asked, _ = state(tmp_path)
    assert (up, disk, asked) == (False, False, ['check', 'lend', 'check']) and not (out / proton.KEPT).exists()


def test_a_builder_whose_session_no_longer_works_gives_no_results(start, tmp_path):
    said, code = start(BAD='check')
    up, disk, asked, out = state(tmp_path)
    assert (code, up, disk) == (1, False, False) and 'DID NOT PASS' in said and not (out / 'results.json').exists()


def test_the_look_after_the_loan_is_not_cut_short_and_its_answer_is_not_guessed(start, tmp_path):
    said, code = start(BAD='long')
    up, disk, asked, out = state(tmp_path)
    assert (code, up, disk) == (1, False, False) and 'STILL RUNS' in said and 'DID NOT PASS' not in said and not (out / 'results.json').exists()
    (tmp_path / 'go on').touch()        # it was still there to go on
    said, code = start('bring-home', str(out))
    assert code == 0 and 'passed' in said and (out / 'results.json').exists() and state(tmp_path)[2] == ['check', 'lend', 'check']


def test_a_run_that_is_stopped_during_the_first_look_leaves_it_alone_and_says_so(start, tmp_path):
    process = start(wait=False, until='asked', BAD='early')
    process.send_signal(signal.SIGTERM)
    said = process.communicate(timeout=50)[0]
    up, disk, asked, out = state(tmp_path)
    assert (up, disk, asked) == (False, False, ['check']) and 'STILL RUNS' in said
    (tmp_path / 'go on').touch()
    end = time.monotonic() + 10
    while not (out / 'looked-before').exists():
        assert time.monotonic() < end
        time.sleep(.05)


# --- its rules

def test_home_is_what_tier_1_calls_home():
    text = (guest.ROOT / 'tools/lab/nightly_desktops.py').read_text()
    steps, = re.findall(r"safe_steps = \((.*?)\)", text)
    assert proton.SAFE == tuple(re.findall(r"'(\w+)'", steps))
    noted = set(re.findall(r"step='(\w+)'", Path(proton_lab.__file__).read_text()))
    assert set(proton.SAFE) <= noted and not noted & {'returned', 'home'}


def test_a_receipt_that_says_nothing_is_not_an_answer(tmp_path, monkeypatch):
    monkeypatch.setattr(Path, 'home', lambda: tmp_path)
    monkeypatch.setattr(proton, 'lending', lambda run: False)
    run = tmp_path / 'm1234567'
    assert proton.home(run, 's')        # nothing was lent
    (tmp_path / 'putgd-lab/proton/receipts/now-m1234567').mkdir(parents=True)
    with pytest.raises(ValueError):
        proton.home(run, 's')


@pytest.mark.parametrize('hour, minute, late', [(10, 9, False), (10, 11, True), (11, 30, True), (15, 59, True), (16, 0, False), (23, 0, False)])
def test_a_loan_ends_before_tier_1_needs_the_session(hour, minute, late):
    assert bool(proton.too_late(dt.datetime(2026, 12, 23, hour, minute, tzinfo=dt.timezone.utc), proton.LIFE + proton.RETURNING)) == late


def test_the_guest_with_the_session_is_never_loaded_restarted_or_shown(tmp_path, monkeypatch):
    g = proton.Lent(tmp_path, dict(desktop='kubuntu-kde-wayland', package='deb', asset='x'), 'v26.1222.9658-nightly', tmp_path, proton.Watched(tmp_path))
    g.recipe, asked = SimpleNamespace(name='proton.folder'), []
    monkeypatch.setattr(proton, 'tell', lambda g, command, **_: asked.append(command))
    (tmp_path / proton.LOAN).write_text(json.dumps(dict(run='r', until=time.time() + 3600)))
    g.end = time.monotonic() + 900
    g.go_back('clean')
    g.frame('end')
    for act in (lambda: g.go_back('with-x'), lambda: g.machine('loadvm clean'), lambda: g.remember('x'), g.reboot, g.sign_in_again, lambda: g.frame('x')):
        with pytest.raises(CouldntRun):
            act()
    assert asked == ['forget']
    monkeypatch.setattr(guest.Guest, 'ask', lambda self, command, *_, **more: more.get('method', command))
    (tmp_path / proton.LOAN).write_text(json.dumps(dict(run='r', screen=[1280, 800])))
    assert g.screen().size == (1280, 800) and g.ask('spot', title='x') == 'spot' and g.ask('call', method='ui.show') == 'ui.show'
    for answer in (dict(command='clipboard'), dict(command='window'), dict(command='call', method='history.list')):
        with pytest.raises(CouldntRun):     # these may say a link or the account, and every answer is logged
            g.ask(**answer)
    (tmp_path / proton.OVER).touch()
    with pytest.raises(CouldntRun, match='stopped'):
        g.job.check()


def test_a_check_leaves_time_to_take_its_links_back(tmp_path, monkeypatch):
    g = proton.Lent(tmp_path, dict(desktop='kubuntu-kde-wayland', package='deb', asset='x'), 'v26.1222.9658-nightly', tmp_path, proton.Watched(tmp_path))
    monkeypatch.setattr(proton, 'tell', lambda g, command, **_: None)

    def begin(left):
        (tmp_path / proton.LOAN).write_text(json.dumps(dict(run='r', until=time.time() + left)))
        g.end = time.monotonic() + 900
        g.go_back('clean')
        return g.end - time.monotonic()
    assert 890 < begin(3600) <= 900                                     # its own limit comes first
    assert 390 < begin(400 + proton.TIDYING) <= 400                     # the loan ends before that
    with pytest.raises(CouldntRun, match='too little time'):
        begin(proton.TIDYING + proton.SHORTEST - 5)
    limits = []
    monkeypatch.setattr(g, 'root', lambda script, timeout: limits.append((g.end, timeout, '-D' in script)))
    g.end = time.monotonic() - 1        # the check used up all of its time
    g.tidying()
    assert g.end - time.monotonic() > proton.TIDYING - 5 and limits == [(None, 60, True)]


@pytest.mark.parametrize('when', ['cutting', 'inside'])
def test_the_network_comes_back_when_the_time_runs_out(when):
    asked, g = [], SimpleNamespace(end=time.monotonic() - 1)

    def root(script, timeout=300):
        asked.append((' -I ' in script, g.end is None))
        if when == 'cutting' and ' -I ' in script:
            raise CouldntRun('a step in the guest did not end in time')
    g.root, before = root, g.end
    with pytest.raises(CouldntRun, match='in time'):
        with proton.offline(g):
            raise CouldntRun('a step in the guest did not end in time')
    assert asked == [(True, False), (False, True)] and g.end == before


def test_every_check_takes_its_links_back_and_its_reason_has_no_name(monkeypatch):
    from tools.lab.map_suite.checks import proton as checks
    order, running = [], [True]
    monkeypatch.setattr(checks, 'tell', lambda g, command, **_: order.append(command) or dict(taken=0, left=0))
    g = SimpleNamespace(tidying=lambda: order.append('tidying'), ask=lambda command: running[0], keep=lambda name, value: order.append(name))

    @checks.tidied
    def steps(g):
        raise guest.Failed('Settings says: %s for %s' % (LINK, FOLDER))
    with pytest.raises(guest.Failed, match=r'^Settings says: \[left out\] for \[left out\]$'):
        steps(g)
    assert order == ['tidying', 'tidy', 'links-left']
    running[0] = False
    with pytest.raises(guest.Failed):
        steps(g)
    assert order[3:] == ['tidying']
    assert all(hasattr(c.run, '__wrapped__') for c in guest.choose('*', 'kubuntu-kde-wayland', 'deb', lent=True))


def test_no_name_link_or_address_is_kept(tmp_path, monkeypatch):
    names = (FOLDER, 'putgd-lab-d69-check-2026-12-23T010203Z', 'putgd-picture-0123456789ab.png', LINK, 'somebody@example.org')
    assert [proton.clean('a "%s" b' % name) for name in names] == ['a "[left out]" b'] * len(names)
    for text in ('x\nsomebody@example.org', 'x\ndrive.proton.me/urls/ABCD#the-key', 'x\\nsomebody@example.org'):
        assert proton.clean({'a': [text]})['a'][0].startswith('x') and 'example' not in str(proton.clean({text: text})) and 'the-key' not in str(proton.clean(text))
    ours = 'extensions/putgd@put.gd putgd-lab-visible.service with-password.json map-proton'
    assert proton.clean(ours) == ours and proton.clean({'a': [FOLDER, 1, None]}) == {'a': ['[left out]', 1, None]}
    g = proton.Lent(tmp_path, dict(desktop='kubuntu-kde-wayland', package='deb', asset='x'), 'v26.1222.9658-nightly', tmp_path, proton.Watched(tmp_path))
    g.check_out = tmp_path / 'proton.folder'
    g.check_out.mkdir()
    reply = json.dumps(dict(result=dict(folders=[FOLDER])))
    monkeypatch.setattr(guest.lab, 'ssh_args', lambda run: [])
    monkeypatch.setattr(guest.lab, 'command', lambda *_, **__: SimpleNamespace(returncode=0, stdout=reply, stderr=LINK))
    g.password = ''
    assert g.ssh("do '%s'" % FOLDER) == reply      # the check itself needs the name
    with pytest.raises(CouldntRun, match='has a name in it'):
        g.keep('x', dict(folder=FOLDER))
    g.keep('y', dict(there=True))
    assert proton.search(tmp_path) == ({}, 2) and (g.check_out / 'steps.log').read_text().count('[left out]') == 3
    (tmp_path / 'late').write_text('%s and %s' % (LINK, FOLDER))
    (g.check_out / 'x.png').write_bytes(b'\x89')        # nobody can search a picture, so there may be none
    assert proton.search(tmp_path)[0] == {tmp_path / 'late': 2, g.check_out / 'x.png': 1}


def test_a_run_that_kept_a_name_gives_no_results(tmp_path, monkeypatch, capsys):
    out, red = tmp_path / 'r', tmp_path / 'r-red'
    red.mkdir()
    guest.nightly.save(out / proton.LOAN, dict(run='r', home=True, began='now', works=True))
    guest.nightly.save(out / proton.SEEN, dict(results=[dict(at='now', result='passed', seconds=1, recipe='proton.folder', reason='yes')]))
    monkeypatch.setattr(proton.results, 'write', lambda *_: None)
    (red / 'steps.log').write_text(FOLDER)
    assert proton.finish(out, red) == 1 and not (out / 'results.json').exists()
    said = capsys.readouterr().out
    assert '1 names' in said and 'NO RESULTS' in said and FOLDER not in said
    (red / 'steps.log').write_text('')
    assert proton.finish(out, red) == 0 and (out / 'results.json').exists()


def test_only_a_check_that_sent_something_can_have_left_a_link(tmp_path, capsys):
    out, red = tmp_path / 'r', tmp_path / 'r-red'
    guest.nightly.save(out / proton.LOAN, dict(run='r', home=True))
    for folder, sent, left in (('proton.sharing', True, 0), ('proton.folder', True, 1), ('proton.sharing-red1', True, None), ('proton.sharing-red2', False, None)):
        place = (red if 'red' in folder else out) / folder
        place.mkdir(parents=True)
        if sent:
            (place / proton.SENT).touch()
        if left is not None:
            (place / 'links-left.json').write_text(json.dumps(dict(taken=0, left=left)))
    proton.finish(out, red)
    said = [line for line in capsys.readouterr().out.splitlines() if 'SHARE LINK' in line]
    assert len(said) == 2 and 'proton.folder' in said[0] and 'proton.sharing-red1' in said[1]


def test_the_ordinary_runner_does_not_know_these_checks():
    lent = guest.choose('*', 'kubuntu-kde-wayland', 'deb', lent=True)
    assert [c.name for c in lent] == ['proton.folder', 'proton.sharing', 'proton.history-link'] and all(isinstance(c.red, tuple) for c in lent)
    assert not {c.name for c in guest.choose('*', 'kubuntu-kde-wayland', 'deb')} & {c.name for c in lent}
    names = lambda text: [c.name for c in proton.chosen(text, 'kubuntu-kde-wayland', 'deb')]
    assert names('proton.sharing,proton.folder') == ['proton.sharing', 'proton.folder']
    for wrong in ('proton.folder,proton.folder', 'proton.*', 'proton.folder,', ''):
        with pytest.raises(CouldntRun):
            names(wrong)
    ids = {i['id'] for i in json.loads((guest.ROOT / 'tools/lab/surface_map/model.json').read_text())['interactions']}
    assert {i for c in lent for i in c.interactions} <= ids


# --- in the guest

@pytest.fixture
def inside(monkeypatch):
    folder = Path(proton.__file__).parent
    monkeypatch.syspath_prepend(str(folder))
    spec = importlib.util.spec_from_file_location('proton_guest', folder / 'proton_guest.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    yield module
    sys.modules.pop('in_guest', None)


def test_what_the_guest_says_names_no_account_folder_link_or_keyring_entry(inside, monkeypatch, tmp_path):
    page = dict(connected=True, setupRunning=False, folder='Private things', status='Connected as somebody@example.org.')
    monkeypatch.setattr(inside, 'call', lambda method, params=None: page)
    assert inside.shown() == dict(connected=True, busy=False, folder='another line', status='Connected as the account')
    monkeypatch.setattr(inside, 'profiles', lambda: [dict(id='map-proton', settings=dict(
        folderUid='a~b', folderName='Private things', shareByDefault=True, linkExpirationDays=2, sharePasswordReference='x', requestTimeoutMs=9000))])
    assert inside.saved() == dict(folder='another folder', share=True, days=2, password=True, deadline=9)
    monkeypatch.setattr(inside, 'WORK', tmp_path)
    (tmp_path / 'proton-names.json').write_text('{"session": "s"}')
    monkeypatch.setattr(inside.in_guest, 'clipboard', lambda text=None: 'https://drive.proton.me/urls/X#key')
    assert inside.clipboard('nothing yet') == dict(same=False)
    assert inside.keep_password() == {} and inside.names() == {'session': 's', 'password': 'x', 'clipboard': 'nothing yet'}


LINK = 'https://drive.proton.me/urls/ABCD#the-key'


def test_an_error_in_the_guest_never_repeats_what_somebody_said(inside):
    def broken(error):
        def command():
            raise error
        return inside.quiet(command)
    for error in (RuntimeError(LINK), KeyError(LINK), subprocess.CalledProcessError(1, ['wl-copy', LINK], LINK), ZeroDivisionError(LINK)):
        with pytest.raises(inside.CannotLook) as said:
            broken(error)()
        assert 'drive.proton' not in str(said.value) and str(said.value).startswith('command ended with ' + type(error).__name__)
        assert said.value.__suppress_context__
    refused = inside.in_guest.Refused('page.publish', dict(code='share_failed', message=LINK))
    with pytest.raises(inside.CannotLook, match='^page.publish was refused: share_failed$'):
        broken(refused)()


def test_an_error_of_the_runner_is_kept_without_its_words(tmp_path, monkeypatch):
    def run(g):
        try:
            raise ValueError(LINK)
        except ValueError as error:
            raise RuntimeError(LINK) from error
    monkeypatch.setattr(guest.source, 'now', dict)
    kept = {}
    for lent in (True, False):
        out = tmp_path / str(lent)
        out.mkdir()
        g = SimpleNamespace(out=out, tag='v1', go_back=lambda name: None, frame=lambda name: None)
        check = SimpleNamespace(name='a', needs=None, timeout=9, run=run, lent=lent, interactions=(), checks=[], code='')
        done = guest.attempt(g, check)
        assert done['result'] == 'couldnt-run' and LINK not in json.dumps(done)
        kept[lent] = (out / 'a/error.txt').read_text()
    assert LINK not in kept[True] and 'RuntimeError' in kept[True] and 'in run' in kept[True]
    assert LINK in kept[False]      # the other checks have nothing of an account


def test_the_folders_are_ones_that_the_labs_sweep_knows():
    name = dt.datetime(2026, 12, 23, tzinfo=dt.timezone.utc).strftime('putgd-lab-map-%Y%m%dT%H%M%SZ')
    assert proton_lab.lab_link(dict(topFolder=True, folder=name))


def test_links_are_taken_back_also_from_an_upload_that_is_still_running(inside, monkeypatch):
    mine, share = dict(profileId=inside.MINE, uploadStatus='uploaded'), {}
    records = [dict(mine, id='odd', operationId='1'), dict(mine, id='late', operationId='2', uploadStatus='uploading'), dict(mine, id='mute', operationId='3'),
               dict(mine, id='off', operationId='4'), dict(mine, id='failed', operationId='5', uploadStatus='failed'),
               dict(mine, id='unknown', operationId='6', uploadStatus='unknown'), dict(mine, id='just', operationId='9'), dict(profileId='map-suite', id='other', operationId='7', uploadStatus='uploading')]
    share.update(odd='shared', late='shared', mute='shared', off='private', just='shared')
    cancelled = []

    def call(method, params=None):
        if method == 'operation.recent':
            return dict(operations=[dict(id=r['operationId'], destination=dict(profileId=r['profileId'])) for r in records] + [dict(id='8', destination=dict(profileId=inside.MINE))])
        if method == 'operation.cancel':
            cancelled.append(params['id'])
            raise inside.CannotLook('operation.cancel was refused: operation_inactive')
        return dict(shareStatus=share[params['id']])

    def ended(operation, what, seconds):
        if operation == '8' or operation == '9' and '9' not in cancelled:
            raise inside.CannotLook('the upload ending did not happen')
        if operation == '2':
            records[1]['uploadStatus'] = 'uploaded'     # and only now it has a link
        return dict(state='completed')

    def asked(url):
        if url == 'odd':
            raise inside.CannotLook('Proton did not say whether the link is there')
        return dict(opens=False, password=False)
    for name, stand_in in dict(call=call, ended=ended, asked=asked, rows=lambda: records, link_of=lambda id: id, others=lambda: [],
                               sharing=lambda method, id: 'failed' if id == 'mute' else 'revoked').items():
        monkeypatch.setattr(inside, name, stand_in)
    monkeypatch.setattr(inside.time, 'sleep', lambda _: None)
    # Taken back: late, and the one that ended just before it was cancelled. Left: odd, mute, unknown, and the upload that doesn't end.
    assert inside.tidy() == dict(taken=2, left=4) and cancelled == ['9', '8']


@pytest.mark.parametrize('found, taken', [('shared', True), ('private', None), ('failed', False)])
def test_a_link_that_could_not_be_revoked_is_looked_for_and_taken_back(inside, monkeypatch, found, taken):
    asked = []

    def sharing(method, id):
        asked.append((method, id))
        return found if method == 'history.inspectLink' else 'revoked'
    monkeypatch.setattr(inside, 'call', lambda method, params=None: dict(shareStatus='failed'))
    monkeypatch.setattr(inside, 'sharing', sharing)
    monkeypatch.setattr(inside, 'link_of', lambda id: LINK)
    monkeypatch.setattr(inside, 'closed', lambda url: url == LINK)
    assert inside.taken_back(dict(id='mine', uploadStatus='uploaded')) is taken
    assert asked == [('history.inspectLink', 'mine')] + [('history.revokeLink', 'mine')] * (found == 'shared')


def test_what_became_of_the_link_is_told_from_what_it_was_before(inside, monkeypatch, tmp_path):
    monkeypatch.setattr(inside, 'WORK', tmp_path)
    monkeypatch.setattr(inside.time, 'sleep', lambda _: None)
    (tmp_path / 'proton-names.json').write_text('{"session": "s"}')
    after = [dict(shareStatus='private'), dict(shareStatus='private'), dict(shareStatus='pending', shareOperationId='1'), dict(shareStatus='shared', shareOperationId='1')]
    monkeypatch.setattr(inside, 'call', lambda method, params=None: after.pop(0) if len(after) > 1 else after[0])
    assert inside.mark('x') == {} and inside.outcome('x') == dict(new=True, share='shared')
    assert inside.outcome('x', seconds=.05) == dict(new=False, share='shared')      # nothing came of a second button
    monkeypatch.setattr(inside, 'link_of', lambda id: LINK)
    monkeypatch.setattr(inside, 'asked', lambda url: dict(opens=url == LINK, password=False))
    assert inside.keep_link('x') == {} and inside.kept_link()['opens']


def test_only_another_command_of_the_same_script_is_waited_for(inside, tmp_path):
    script = tmp_path / 'proton_guest.py'
    script.write_text('import time; time.sleep(60)')
    running = subprocess.Popen([sys.executable, str(script), 'upload', '{}'])
    try:
        end = time.monotonic() + 10
        while running.pid not in (found := inside.others()) and time.monotonic() < end:
            time.sleep(.1)
        assert running.pid in found and os.getpid() not in found
    finally:
        running.kill()
        running.wait()


@pytest.mark.parametrize('page, scrolled, clicked', [
    (1500, 0, 1),           # further down: the page is scrolled to it
    (130, 700, 1),          # above the page, where the bar at the top would get the click: back up
    (1900, 1200, 1),        # the end of the page, so it stays low
    (20, 700, 0),           # it can't come out from under the bar
])
def test_a_control_is_clicked_only_where_the_page_shows_it(monkeypatch, page, scrolled, clicked):
    from tools.lab.map_suite.checks import proton as checks
    at, clicks = [scrolled], []

    def expect_lab(right, why):
        if not right:
            raise CouldntRun(why)

    def wheel(g, way):
        at[0] = min(1200, max(0, at[0] + (120 if way == 'down' else -120)))
    monkeypatch.setattr(checks, 'wheel', wheel)
    g = SimpleNamespace(ask=lambda *_, **more: dict(x=600, y=page - at[0], width=1280, height=800), expect_lab=expect_lab,
                        click=lambda *_, **more: clicks.append(page - at[0]))
    try:
        checks.press(g, 'Check account and folder', checks.BUTTON)
    except CouldntRun:
        assert not clicked
    assert len(clicks) == clicked and all(112 <= y <= 700 for y in clicks)
