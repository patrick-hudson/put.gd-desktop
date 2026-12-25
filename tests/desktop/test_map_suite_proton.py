"""The builder's Proton session on loan to a guest: however the run ends, the guest goes only when the session is home."""
import contextlib
import datetime as dt
import fcntl
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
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
    guard.machine, guard.EVERY = lambda: os.environ.get('BUILDER', 'd69'), .1
    proton.ME, proton.TOOL, proton.WAITING = Path(__file__), home / 'stand_in.py', 3
    proton.LIFE, proton.TIDYING, proton.HANDING_BACK, proton.SHORTEST = float(os.environ.get('LIFE', 60)), 1, 0, float(os.environ.get('SHORTEST', 0))
    proton.alone = proton.online = lambda *_: None
    proton.time_for_links = lambda g: {}

    def try_the_cut(g):
        if 'uncut' in os.environ.get('BAD', ''):
            raise proton.CouldntRun('the network of this guest can not be cut and mended')
    proton.try_the_cut = try_the_cut
    guest.Guest.ssh = lambda self, script, *_, **__: 'busctl' if 'less' in os.environ.get('BAD', '') and 'command -v' in script and 'busctl' in script else ''
    guest.Guest.ask = lambda self, command, *_, **__: [1]

    def tell(g, command, **_):
        (home / 'order').open('a').write(command + ' ')
        return dict(taken=1, left=int('open' in os.environ.get('BAD', '')))
    proton.tell = tell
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
    from tools.lab.map_suite import proton_rehearsal

    def clicks(g, out):
        if 'broken off' in os.environ.get('BAD', ''):
            (out / 'rehearsal-0').mkdir()
            (out / 'rehearsal-0' / proton.SENT).touch()
            raise proton.CouldntRun('the guest did not answer')
        return ["something covers 'Inspect link'"] if 'covered' in os.environ.get('BAD', '') else []
    proton_rehearsal.clicks = clicks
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
        folder = g.out / (check.name + ('-red' if more else ''))
        folder.mkdir()
        (folder / proton.SENT).touch()
        (home / 'checking').touch()
        time.sleep(float(os.environ.get('CHECK', 0)))       # an end from outside comes here, with a link open
        if 'died' in os.environ.get('BAD', ''):
            os.kill(os.getpid(), 9)
        (folder / 'links-left.json').write_text('{"taken": 1, "left": 0}')
        return dict(recipe=check.name, result='failed' if more else 'passed', seconds=1, at='now', reason='it says so of putgd-lab-map-20261223T010203Z')
    guest.attempt = attempt

    def every_break(g, check, only):
        (home / 'only').write_text(repr(only))
        return attempt(g, check, 'red')
    guest.every_break = every_break
    if sys.argv[1] == 'go-home':
        (home / 'went').open('a').write('x')
        if 'gone' in os.environ.get('BAD', ''):
            raise SystemExit(1)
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
    while 'patient' in bad and not (home / 'go on').exists():
        time.sleep(.1)
    if 'recover' not in bad:
        place.write_text(json.dumps(dict(json.loads(place.read_text()), step='recovered')))
    raise SystemExit('recover' in bad)
place = home / 'putgd-lab/proton/receipts' / ('now-' + Path(words[1]).name) / 'lend.json'
place.parent.mkdir(parents=True)
def step(name):
    place.touch(0o600)
    place.write_text(json.dumps(dict(run=words[1], session=at('--session'), step=name, updated='1')))
(home / 'purpose').write_text(at('--purpose'))
step('provisioned')
subprocess.call(words[words.index('--') + 1:], env=dict(os.environ, PUTGD_LAB_PROTON_REFERENCE='putgd-lab-secret'))
(home / 'order').open('a').write('back ')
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
    assert 'NOBODY MAY START A GUEST' in (tmp_path / 'purpose').read_text()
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
    more = dict(BAD=bad, CHECK='0' if end == 'by itself' else '40', LIFE='6' if end == 'time' else '60')
    if end in ('by itself', 'time'):
        said, code = start(**more)
    else:
        process = start(wait=False, **more)
        process.send_signal(signal.SIGTERM if end == 'stop' else signal.SIGKILL)
        said, code = process.communicate(timeout=50)[0], process.returncode
        if end == 'killed':     # on a builder the guard's own watcher does this
            assert start('reap', **more)[1] == 0
            homeward(tmp_path)
    up, disk, asked, out = state(tmp_path)
    lost = 'recover' in bad or bad == 'receipt'
    assert (up, disk) == (lost, lost), said
    # What the check left open is taken back before the session goes home, and nothing else is.
    assert (tmp_path / 'order').read_text().split() == (['back'] if end == 'by itself' else ['tidy', 'back']), said
    assert asked.count('recover') == (bad in ('stop', 'stop recover', 'return recover'))
    assert asked[-1] == ('check' if not lost else 'lend' if bad == 'receipt' else 'recover')      # never a look with the session away
    assert (out / proton.KEPT).exists() == lost
    assert end != 'killed' or 'the guest is gone' in (out / 'way-home.txt').read_text() or lost
    if lost:
        words = (out / proton.KEPT).read_text()
        assert 'VNC 71' in words and 'disk.qcow2' in words and not (out / 'results.json').exists()
        assert end == 'killed' or code == 1 and 'THE GUEST STAYS UP' in said


def homeward(home):
    """Wait for the process that brings the session home after its runner was killed."""
    end, out = time.monotonic() + 40, next(p.parent for p in home.glob('runs/*/loan.json'))
    while any(b'go-home' in guard.read_proc(pid, 'cmdline') for pid in guard.using(out)):
        assert time.monotonic() < end
        time.sleep(.05)


def killed(start, check='40'):
    """A run whose runner was killed during the check. `lend` goes on until there is a file `go on`."""
    process = start(wait=False, BAD='slow', CHECK=check)
    process.kill()
    process.wait()


def test_a_killed_runner_keeps_no_other_job_waiting_and_one_process_goes_home(start, tmp_path):
    killed(start)
    began = time.monotonic()
    assert start('reap', BAD='slow')[1] == 0
    out = state(tmp_path)[3]
    # `lend` is not back yet: the guard is done, and the way home goes on by itself. Without it each of the five steps would wait 3 seconds.
    assert state(tmp_path)[:2] == (True, True) and time.monotonic() - began < 12
    end = time.monotonic() + 20
    while 'bring-home' not in (out / 'way-home.txt').read_text() or 'go-home, PID' not in (out / proton.KEPT).read_text():
        assert time.monotonic() < end
        time.sleep(.05)
    assert (tmp_path / 'went').read_text() == 'x'
    before = (out / proton.LOAN).read_bytes()
    for other in ('bring-home', 'go-home'):
        said, code = start(other, str(out))
        assert code == 1 and 'Nothing was changed: go-home, PID' in said and (out / proton.LOAN).read_bytes() == before
    (tmp_path / 'go on').touch()
    homeward(tmp_path)
    assert state(tmp_path)[:3] == (False, False, ['check', 'lend', 'check']) and 'lock is free' in (out / 'way-home.txt').read_text()
    assert not (out / proton.KEPT).exists()


def test_two_that_go_home_at_once_are_one(start, tmp_path):
    killed(start, check='3')
    out = state(tmp_path)[3]
    two = [start('go-home', str(out), wait=False, until='pid', BAD='slow') for _ in range(2)]
    end = time.monotonic() + 20
    while all(process.poll() is None for process in two):
        assert time.monotonic() < end, 'both work on the loan'
        time.sleep(.05)
    (tmp_path / 'go on').touch()
    said = sorted(process.communicate(timeout=50)[0].count('Nothing was changed') for process in two)
    assert said == [0, 1] and state(tmp_path)[:3] == (False, False, ['check', 'lend', 'check'])


def test_nobody_brings_home_what_a_living_runner_has(start, tmp_path):
    process = start(wait=False, CHECK='15')
    out = state(tmp_path)[3]
    before = (out / proton.LOAN).read_bytes()
    said, code = start('bring-home', str(out))
    assert code == 1 and 'Nothing was changed: the runner, PID %d' % process.pid in said
    assert process.poll() is None and state(tmp_path)[:3] == (True, True, ['check', 'lend']) and (out / proton.LOAN).read_bytes() == before
    assert not (out / proton.KEPT).exists() and not (out / proton.OVER).exists()
    process.terminate()
    process.communicate(timeout=50)
    assert state(tmp_path)[:2] == (False, False)


@pytest.mark.parametrize('bad', ['gone', 'slow'])
def test_when_the_process_that_goes_home_dies_a_person_is_told(start, tmp_path, bad):
    killed(start)
    assert start('reap', BAD=bad)[1] == 0
    out = state(tmp_path)[3]
    if bad == 'slow':
        end = time.monotonic() + 20
        while 'go-home, PID' not in (out / proton.KEPT).read_text():
            assert time.monotonic() < end
            time.sleep(.05)
        os.kill(int(re.search(r'go-home, PID (\d+)', (out / proton.KEPT).read_text())[1]), signal.SIGKILL)
    homeward(tmp_path)
    assert (tmp_path / 'went').read_text() == 'x', 'one for all five steps'
    assert state(tmp_path)[:2] == (True, True) and 'bring-home %s' % out in (out / proton.KEPT).read_text()
    (tmp_path / 'go on').touch()
    said, code = start('bring-home', str(out))
    assert code == 0 and 'lock is free' in said and state(tmp_path)[:3] == (False, False, ['check', 'lend', 'check']) and not (out / proton.KEPT).exists()


def test_a_loan_with_too_little_time_is_not_begun(start, tmp_path):
    said, code = start(SHORTEST='100')
    assert code == 75 and 'too little time was left for a loan' in said and 'lock is free' in said
    assert state(tmp_path)[:3] == (False, False, ['check'])


def test_what_two_processes_note_is_kept(tmp_path):
    guest.nightly.save(tmp_path / proton.LOAN, dict(run='r'))
    words = 'import sys\nfrom pathlib import Path\nfrom tools.lab.map_suite import proton\nproton.until((Path(sys.argv[1]) / "go").exists, 40)\nfor n in range(400): proton.note(Path(sys.argv[1]), **{sys.argv[2] + str(n): n})'
    both = [subprocess.Popen([sys.executable, '-c', words, str(tmp_path), name], cwd=guest.ROOT) for name in 'ab']
    time.sleep(2)       # both have begun, and go within half a second of each other
    (tmp_path / 'go').touch()
    assert [process.wait(timeout=50) for process in both] == [0, 0]
    assert len(proton.note(tmp_path)[1]) == 801 and not list(tmp_path.glob('*.new'))


def test_a_step_of_a_killed_runner_ends_before_anybody_else_does_one(tmp_path, monkeypatch):
    guest.nightly.save(tmp_path / proton.LOAN, dict(run=str(tmp_path / 'm1234567'), runner=[os.getpid(), guard.processes()[os.getpid()][0]]))
    words = """if True:
        import sys, time
        from pathlib import Path
        from tools.lab.map_suite import proton
        def slow(out, seconds):
            (out / 'began').touch()
            time.sleep(2)
            (out / 'ended').touch()
        proton.WAY_BACK['retire'] = slow
        proton.step(Path(sys.argv[1]), 'retire')"""
    left = subprocess.Popen([sys.executable, '-c', words, str(tmp_path)], cwd=guest.ROOT)
    proton.until((tmp_path / 'began').exists, 20)
    seen, handed_on = [], []
    monkeypatch.setattr(proton, 'WAY_BACK', {'retire': lambda out, seconds: seen.append((out / 'ended').exists())})
    monkeypatch.setattr(proton, 'go_on_alone', lambda out: handed_on.append(out) or 0)
    assert proton.step(tmp_path, 'retire') == 0 and handed_on == [tmp_path] and not seen       # the guard's next command does not wait
    proton.bring_home(tmp_path, 'go-home')
    assert left.wait(timeout=20) == 0 and seen == [True]


def test_word_is_left_before_go_home_is_noted(tmp_path, monkeypatch):
    guest.nightly.save(tmp_path / proton.LOAN, dict(run=str(tmp_path / 'm1234567')))
    note = proton.note

    def killed_there(out, **more):
        if 'alone' in more:
            raise KeyboardInterrupt
        return note(out, **more)
    monkeypatch.setattr(proton, 'note', killed_there)
    with pytest.raises(KeyboardInterrupt):
        proton.go_on_alone(tmp_path)
    assert 'go-home has to bring the session home' in (tmp_path / proton.KEPT).read_text()


def test_a_tool_that_nobody_noted_is_waited_for_and_not_started_twice(tmp_path, monkeypatch):
    """Whoever started it died before it could write that down."""
    guest.nightly.save(tmp_path / proton.LOAN, dict(run=str(tmp_path / 'm1234567'), session='map-suite-1'))
    script = tmp_path / proton.TOOL.name
    script.write_text(SLEEP % 2)
    begun = []
    monkeypatch.setattr(proton, 'lending', lambda *_: False)
    for action, do in (('check', lambda: proton.look(tmp_path, 'after', None)), ('recover', lambda: proton.recover(tmp_path, None))):
        with runs(str(script), action, '--session', 'map-suite-1') as tool, monkeypatch.context() as patch:
            (tmp_path / 'looked-after').write_text('0')
            patch.setattr(proton, 'home', lambda *_: tool.poll() is not None)
            patch.setattr(proton.subprocess, 'Popen', lambda *_, **__: begun.append(action))
            answer = do()
            assert tool.poll() is not None and not begun and answer in (True, None)


def goes_on(home, process):
    """The runner waits longer than the guard would, and with it the guest; then what it waits for ends."""
    out = next(p.parent for p in home.glob('runs/*/loan.json'))
    end = time.monotonic() + 40
    while not (out / proton.KEPT).exists():     # the guard's own commands are through
        assert time.monotonic() < end and process.poll() is None, 'it did not wait'
        time.sleep(.05)
    time.sleep(1)
    assert process.poll() is None and state(home)[:2] == (True, True)
    assert 'the runner, PID %d' % process.pid in (out / proton.KEPT).read_text()       # should it die now
    (home / 'go on').touch()
    return process.communicate(timeout=50)[0], process.returncode


@pytest.mark.parametrize('bad, asked', [('slow', ['check', 'lend', 'check']), ('stop patient', ['check', 'lend', 'recover', 'check'])])
def test_the_way_home_has_no_limit(start, tmp_path, bad, asked):
    said, code = goes_on(tmp_path, start(wait=False, until='order', BAD=bad, LIFE='8'))
    assert (code, *state(tmp_path)[:3]) == (0, False, False, asked), said
    assert 'Do not stop this' in said and not (state(tmp_path)[3] / proton.KEPT).exists()


def test_a_person_can_bring_it_home_later(start, tmp_path):
    assert start(BAD='stop recover')[1] == 1 and state(tmp_path)[:2] == (True, True)
    assert start('bring-home', str(state(tmp_path)[3]))[1] == 0
    assert state(tmp_path)[:3] == (False, False, ['check', 'lend', 'recover', 'recover', 'check'])


def test_a_check_that_dies_has_its_links_taken_back_and_a_link_that_stays_is_no_success(start, tmp_path):
    said, code = start(BAD='died')
    assert code == 0 and (tmp_path / 'order').read_text() == 'tidy back ' and 'no link of this run is open' in said
    (tmp_path / 'order').unlink()
    said, code = start(BAD='died open')
    assert code == 1 and 'A SHARE LINK MAY STILL BE OPEN' in said and (tmp_path / 'order').read_text().startswith('tidy ')


def test_a_builder_whose_session_no_longer_works_gives_no_results(start, tmp_path):
    said, code = start(BAD='check')
    up, disk, asked, out = state(tmp_path)
    assert (code, up, disk) == (1, False, False) and 'DID NOT PASS' in said and not (out / 'results.json').exists()


def test_the_look_after_the_loan_is_waited_for(start, tmp_path):
    process = start(wait=False, BAD='long')
    end = time.monotonic() + 30
    while (tmp_path / 'asked').read_text().split() != ['check', 'lend', 'check'] or state(tmp_path)[0]:
        assert time.monotonic() < end
        time.sleep(.05)
    time.sleep(4)       # longer than one step of the guard may wait
    assert process.poll() is None
    (tmp_path / 'go on').touch()
    said = process.communicate(timeout=50)[0]
    assert process.returncode == 0 and 'passed' in said and state(tmp_path)[2] == ['check', 'lend', 'check']


def test_a_run_that_is_stopped_during_the_first_look_leaves_it_alone_and_says_so(start, tmp_path):
    process = start(wait=False, until='asked', BAD='early')
    process.send_signal(signal.SIGTERM)
    end = time.monotonic() + 30
    while state(tmp_path)[0]:       # the guest never had the session, so it goes at once
        assert time.monotonic() < end
        time.sleep(.05)
    assert process.poll() is None and not (state(tmp_path)[3] / 'looked-before').exists()
    (tmp_path / 'go on').touch()
    said = process.communicate(timeout=50)[0]
    up, disk, asked, out = state(tmp_path)
    assert (up, disk, asked) == (False, False, ['check']) and (out / 'looked-before').exists() and 'lock is free' in said


# --- its rules

def test_home_is_what_tier_1_calls_home():
    text = (guest.ROOT / 'tools/lab/nightly_desktops.py').read_text()
    steps, = re.findall(r"safe_steps = \((.*?)\)", text)
    assert proton.SAFE == tuple(re.findall(r"'(\w+)'", steps))
    noted = set(re.findall(r"step='(\w+)'", Path(proton_lab.__file__).read_text()))
    assert set(proton.SAFE) <= noted and not noted & {'returned', 'home'}


def test_a_receipt_that_says_nothing_is_not_an_answer(tmp_path, monkeypatch):
    monkeypatch.setattr(Path, 'home', lambda: tmp_path)
    monkeypatch.setattr(proton, 'lending', lambda *_: False)
    run = tmp_path / 'm1234567'
    assert proton.home(run, 's')        # nothing was lent
    (tmp_path / 'putgd-lab/proton/receipts/now-m1234567').mkdir(parents=True)
    with pytest.raises(ValueError):
        proton.home(run, 's')


@pytest.mark.parametrize('hour, minute, late', [(8, 34, False), (8, 36, True), (10, 0, True), (11, 30, True), (15, 59, True), (16, 0, False), (23, 0, False)])
def test_a_loan_ends_before_tier_1_needs_the_session(hour, minute, late):
    assert bool(proton.too_late(dt.datetime(2026, 12, 23, hour, minute, tzinfo=dt.timezone.utc), proton.LIFE + proton.RETURNING)) == late


def test_the_guest_with_the_session_is_never_loaded_restarted_or_shown(tmp_path, monkeypatch):
    g = proton.Lent(tmp_path, dict(desktop='kubuntu-kde-wayland', package='deb', asset='x'), 'v26.1222.9658-nightly', tmp_path, proton.Watched(tmp_path))
    g.recipe, asked = SimpleNamespace(name='proton.folder'), []
    monkeypatch.setattr(proton, 'tell', lambda g, command, **_: asked.append(command))
    (tmp_path / proton.LOAN).write_text(json.dumps(dict(run='r', red=str(tmp_path / 'red'), until=time.time() + 3600)))
    g.end = time.monotonic() + 900
    g.go_back('clean')
    g.frame('end')
    for act in (lambda: g.go_back('with-x'), lambda: g.machine('loadvm clean'), lambda: g.remember('x'), g.reboot, g.sign_in_again, g.sign_in, g.sign_out, lambda: g.fetch('x', 'y'), lambda: g.frame('x')):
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
        (tmp_path / proton.LOAN).write_text(json.dumps(dict(run='r', red=str(tmp_path / 'red'), until=time.time() + left)))
        g.end = time.monotonic() + 900
        g.go_back('clean')
        return g.end - time.monotonic()
    assert 890 < begin(3600) <= 900                                     # its own limit comes first
    assert 390 < begin(400) <= 400                     # the loan ends before that
    with pytest.raises(CouldntRun, match='too little time'):
        begin(proton.SHORTEST - 5)
    (tmp_path / 'proton.sharing').mkdir()
    (tmp_path / 'proton.sharing' / proton.SENT).touch()
    with pytest.raises(CouldntRun, match='may still be open'):          # its History is the only one that knows the link
        begin(3600)
    limits = []
    monkeypatch.setattr(g, 'root', lambda script, timeout: limits.append((g.end, timeout, '-D' in script)))
    g.end = time.monotonic() - 1        # the check used up all of its time
    monkeypatch.setattr(g, 'ssh', lambda script, timeout: 'reached')
    g.check_out = tmp_path
    g.tidying(lambda: None)
    assert g.end - time.monotonic() > proton.TIDYING - 5 and limits == [(None, 60, True)]


# A program that keeps its rules in a file, called as the scripts call iptables or nft.
CUTTERS = dict(tables='''#!/bin/sh
rules=$0.rules
case "$*" in
  *" -I "*) echo rule >> $rules;;
  *" -D "*) [ -s $rules ] && sed -i 1d $rules;;
  *" -C "*) [ -s $rules ];;
esac''', nft='''#!/bin/sh
rules=$0.rules
case "$1 $2" in
  "add table") echo "table inet $4" > $rules;;
  "add chain") [ "$5" = out ] && [ "$6" = "{ type filter hook output priority 0; }" ];;
  "add rule") [ "$*" = "add rule inet putgd_map_cut out oifname != lo tcp dport 443 drop" ] && echo rule >> $rules;;
  "delete table") rm $rules;;
  "list tables") [ ! -e $rules ] || cat $rules;;
esac''')


@pytest.mark.parametrize('there', [('iptables', 'ip6tables', 'nft'), ('iptables', 'ip6tables'), ('nft',), ()])
def test_the_network_is_cut_with_what_the_guest_has(tmp_path, there):
    for name in there:
        (tmp_path / name).write_text(CUTTERS['nft' if name == 'nft' else 'tables'])
        (tmp_path / name).chmod(0o700)
    for name in ('sh', 'sed', 'rm', 'cat'):
        (tmp_path / name).symlink_to(shutil.which(name))
    run = lambda script: subprocess.run(['/bin/sh', '-c', script], env=dict(PATH=str(tmp_path)), capture_output=True, text=True)
    rules = lambda: sum(len(p.read_text().splitlines()) for p in tmp_path.glob('*.rules'))
    assert run(proton.CUT).returncode == (0 if there else 1) and rules() == (2 if there else 0)
    assert run(proton.CUT).returncode == (0 if there else 1)       # once more, as after a first try that was cut short
    done = run(proton.MEND)
    assert done.returncode == 0 and not rules(), done.stdout
    assert run(proton.MEND).returncode == 0
    if there == ('nft',):
        run(proton.CUT)
        (tmp_path / 'rm').unlink()
        done = run(proton.MEND)
        assert done.returncode == 1 and 'still cut' in done.stdout


@pytest.mark.parametrize('answers, fine', [(['reached', 'lost', 'reached'], True), (['reached', 'reached', 'reached'], False), (['lost', 'lost', 'lost'], False),
                                           (['reached', 'lost', 'lost'], False), (['reached', '', 'reached'], False)])
def test_the_cut_is_tried_before_the_session_goes_out(answers, fine):
    done = []
    g = SimpleNamespace(end=None, ssh=lambda script, timeout: done.append('look') or answers.pop(0) + '\n', root=lambda script, timeout=0: done.append({proton.CUT: 'cut', proton.MEND: 'mend'}[script]))
    with contextlib.nullcontext() if fine else pytest.raises(CouldntRun, match='can not be cut'):
        proton.try_the_cut(g)
    assert done == ['look', 'cut', 'look', 'mend', 'look']


@pytest.mark.parametrize('bad, why', [('uncut', 'can not be cut'), ('less', 'this guest has no busctl')])
def test_nothing_is_lent_to_a_guest_that_lacks_something(start, tmp_path, bad, why):
    (tmp_path / 'asked').touch()
    said, code = start(BAD=bad)
    assert code == 75 and why in said and state(tmp_path)[:3] == (False, False, []) and 'lock is free' in said


def test_one_deliberate_failure_can_be_chosen(monkeypatch):
    def one(g):
        pass

    def two(g):
        pass
    tried = []
    monkeypatch.setattr(guest, 'attempt', lambda g, check, red, number: tried.append((red.__name__, number)) or dict(result=guest.FAILED, seconds=1, reason=red.__name__))
    check = SimpleNamespace(red=(one, two))
    done = guest.every_break(None, check, 'two')
    assert [part['name'] for part in done['breaks']] == ['two'] and tried == [('two', '')] and done['reason'] == 'only two, 1 of 2 deliberate failures: two'
    assert [part['name'] for part in guest.every_break(None, check)['breaks']] == ['one', 'two']
    for name in ('three', ''):
        with pytest.raises(CouldntRun, match='no deliberate failure called %r' % name):
            guest.every_break(None, check, name)


@pytest.mark.parametrize('names, reds, fine', [('proton.history-link', ['link_stays'], True), ('proton.history-link', ['no_end'], False), ('proton.history-link', [''], False),
                                               ('proton.history-link', ['link_stays', 'never_asked'], False), ('proton.history-link', ['link_stays', 'link_stays'], False),
                                               ('proton.history-link,proton.sharing', ['link_stays'], False)])
def test_a_loan_with_one_deliberate_failure(start, tmp_path, names, reds, fine):
    for name in ('asked', 'pid'):
        (tmp_path / name).touch()
    said, code = start('run', 'v26.1222.9658-nightly', '--check', names, *(word for red in reds for word in ('--break', red)), '--desktop', 'kubuntu-kde-wayland', '--package', 'deb')
    if fine:
        assert code == 0 and (tmp_path / 'only').read_text() == "'link_stays'" and 'broken on purpose' in said
        assert 'This run is not for the map: only link_stays was tried.' in said
        assert [json.loads(plan.read_text())['break'] for plan in tmp_path.glob('**/runs/*/run.json')] == ['link_stays'] * 2
    else:       # neither a guest nor a loan
        assert code == 75 and 'one deliberate failure of a single check' in said and not (tmp_path / 'asked').read_text() and not (tmp_path / 'pid').read_text()
        assert not list(tmp_path.glob('**/runs/*'))


def test_a_loan_does_every_deliberate_failure(start, tmp_path):
    said, code = start()
    assert code == 0 and (tmp_path / 'only').read_text() == 'None' and 'not for the map' not in said


def test_no_other_builder_lends(start, tmp_path):
    for name in ('asked', 'pid'):
        (tmp_path / name).touch()
    said, code = start(BUILDER='k72')
    assert code == 75 and 'the session is only on d69' in said and not (tmp_path / 'asked').read_text() and not (tmp_path / 'pid').read_text()


@pytest.mark.parametrize('builder', ['d69', 'k72'])
def test_a_rehearsal_lends_nothing(start, tmp_path, builder):
    (tmp_path / 'asked').touch()
    said, code = start('rehearse', 'v26.1222.9658-nightly', '--desktop', 'kubuntu-kde-wayland', '--package', 'deb', '--short', BUILDER=builder)
    assert code == 0 and 'nothing was lent' in said and state(tmp_path)[:3] == (False, False, []) and 'lock is free' in said


def test_a_rehearsal_fails_when_a_button_in_history_can_not_be_clicked(start, tmp_path):
    (tmp_path / 'asked').touch()
    said, code = start('rehearse', 'v26.1222.9658-nightly', '--desktop', 'kubuntu-kde-wayland', '--package', 'deb', '--short', BAD='covered')
    assert code == 1 and "something covers 'Inspect link'" in said and 'THE REHEARSAL FAILED' in said and state(tmp_path)[2] == []


def test_a_rehearsal_that_was_broken_off_leaves_no_link(start, tmp_path):
    (tmp_path / 'asked').touch()
    said, code = start('rehearse', 'v26.1222.9658-nightly', '--desktop', 'kubuntu-kde-wayland', '--package', 'deb', '--short', BAD='broken off')
    out = state(tmp_path)[3]
    assert (out / 'rehearsal-0' / proton.SENT).exists() and code == 75 and 'did not get to its end' in said
    assert 'MAY STILL BE OPEN' not in said and not (out / proton.OPEN).exists()


@pytest.mark.parametrize('when', ['cutting', 'inside'])
def test_the_network_comes_back_when_the_time_runs_out(when):
    asked, g = [], SimpleNamespace(end=time.monotonic() - 1)

    def root(script, timeout=300):
        asked.append((script == proton.CUT, g.end is None))
        if when == 'cutting' and script == proton.CUT:
            raise CouldntRun('a step in the guest did not end in time')
    g.root, before = root, g.end
    with pytest.raises(CouldntRun, match='in time'):
        with proton.offline(g):
            raise CouldntRun('a step in the guest did not end in time')
    assert asked == [(True, False), (False, True)] and g.end == before


def test_every_check_takes_its_links_back_and_its_reason_has_no_name(monkeypatch, tmp_path):
    from tools.lab.map_suite.checks import proton as checks
    order, running, left, cut = [], [True], [0], [None]
    monkeypatch.setattr(checks, 'tell', lambda g, command, **_: order.append(command) or dict(taken=0, left=left[0]))
    monkeypatch.setattr(checks, 'start', lambda g: order.append('start'))
    (tmp_path / proton.SENT).touch()

    def online(g, seconds):
        order.append('mend')
        if cut[0]:
            raise cut[0]
    monkeypatch.setattr(proton, 'online', online)
    monkeypatch.setattr(proton, 'look_outside', lambda g: 'reached')
    g = SimpleNamespace(check_out=tmp_path, end=time.monotonic() + 300, ask=lambda command: running[0], keep=lambda name, value: order.append(name))
    g.tidying = lambda links: proton.clean_up(g, links)

    @checks.tidied
    def steps(g):
        order.clear()
        raise guest.Failed('Settings says: %s for %s' % (LINK, FOLDER))
    with pytest.raises(guest.Failed, match=r'^Settings says: \[left out\] for \[left out\]$'):
        steps(g)
    assert order == ['tidy', 'links-left', 'mend']
    running[0] = False
    with pytest.raises(guest.Failed):
        steps(g)
    assert order == ['start', 'tidy', 'links-left', 'mend']      # put.gd had ended by itself
    cut[0] = CouldntRun('the network is still cut')
    with pytest.raises(CouldntRun, match='still cut'):
        steps(g)
    monkeypatch.setattr(proton, 'look_outside', lambda g: 'lost')
    with pytest.raises(CouldntRun, match='still cut'):
        steps(g)
    assert order == ['mend', 'start', 'tidy', 'links-left']      # the links all the same
    assert (tmp_path / 'clean-up.txt').read_text().count('mend: the network is still cut') == 2
    left[0], cut[0] = 1, None
    with pytest.raises(CouldntRun, match='may still be open'):
        steps(g)
    left[0] = 0
    monkeypatch.setattr(checks, 'start', lambda g: 1 / 0)
    with pytest.raises(CouldntRun, match='may still be open'):
        steps(g)
    assert order == ['mend']
    (tmp_path / proton.SENT).unlink()
    with pytest.raises(guest.Failed):
        steps(g)
    assert order == ['mend']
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
    assert proton.search(tmp_path, lent=False)[0] == {tmp_path / 'late': 2}     # the guest of a rehearsal shows no account


def test_a_run_that_kept_a_name_gives_no_results(tmp_path, monkeypatch, capsys):
    out, red = tmp_path / 'r', tmp_path / 'r-red'
    red.mkdir()
    guest.nightly.save(out / proton.LOAN, dict(run='r', red=str(red), home=True, lock='free', began='now', works=True))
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
    guest.nightly.save(out / proton.LOAN, dict(run='r', red=str(red), home=True))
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


@pytest.fixture
def lock(tmp_path, monkeypatch):
    """The Proton lock as this run holds it, and the run's note."""
    from tools.lab import desktop_lock
    held = dict(lock=dict(session='map-suite-1'), blocked='', released=[])
    monkeypatch.setattr(desktop_lock, 'Desktop', lambda *_, **__: SimpleNamespace(
        status=lambda: held, release=lambda session, verified_clean: held['released'].append(session) or held.update(lock=None)))
    monkeypatch.setattr(guard, 'machine', lambda: 'd69')
    monkeypatch.setattr(proton, 'home', lambda *_: True)
    guest.nightly.save(tmp_path / proton.LOAN, dict(run=str(tmp_path / 'm1234567'), red=str(tmp_path / 'red'), session='map-suite-1'))
    return held


@contextlib.contextmanager
def runs(*words):
    process = subprocess.Popen([sys.executable, *words])
    try:
        yield process
    finally:
        process.kill()
        process.wait()


def says(process):
    return '%s: The link sweep did not finish; its PID %d may' % (proton_lab.SWEEP_RUNNING, process.pid)


SLEEP = 'import time; time.sleep(%s)'


@pytest.mark.parametrize('taken', [True, False])
def test_the_lock_waits_for_every_tool_of_this_run(tmp_path, lock, taken):
    script = tmp_path / proton.TOOL.name
    script.write_text(SLEEP % 60)
    if not taken:       # the tool has only just begun
        lock['lock'] = None
    with runs(str(script), 'check', '--session', 'map-suite-1'):
        proton.free_lock(tmp_path, .3)
        assert not lock['released'] and 'still works' in proton.note(tmp_path)[1]['lock']
    script.write_text(SLEEP % 2)
    with runs(str(script), 'check', '--session', 'map-suite-1') as tool:
        proton.free_lock(tmp_path, None)        # however long that takes
        assert tool.poll() is not None and lock['released'] == ['map-suite-1'] * taken and proton.note(tmp_path)[1]['lock'] == 'free'


@pytest.mark.parametrize('ours', [True, False])
def test_a_sweep_that_hangs_keeps_our_lock_and_nothing_else(tmp_path, lock, ours, capsys):
    if not ours:
        lock['lock'] = dict(session='proton-keepalive')
    with runs('-c', SLEEP % 60) as sweep:
        for lock['blocked'] in (says(sweep), proton_lab.SWEEP_RUNNING + ': nobody knows which'):
            began = time.monotonic()
            assert proton.bring_home(tmp_path, 'go-home') == 0 and time.monotonic() - began < 5
            loan = proton.note(tmp_path)[1]
            assert not lock['released'] and loan['home'] and loan['lock'] == ('a sweep of old links still runs' if ours else 'free')
            assert proton.finish(tmp_path, tmp_path / 'red') == (1 if ours else 75)
            assert ('a sweep of old links still runs' in capsys.readouterr().out) == ours
        lock['blocked'] = says(sweep)
    proton.bring_home(tmp_path, 'go-home')     # the sweep has ended
    assert lock['released'] == ['map-suite-1'] * ours and proton.note(tmp_path)[1]['lock'] == 'free'


# How the network is when the clean-up begins, and what the step that mends it does.
@pytest.mark.parametrize('network, mending', [('up', 'works'), ('cut', 'works'), ('up', 'fails'), ('cut', 'fails'), ('up', 'hangs'), ('cut', 'hangs')])
def test_links_are_taken_back_although_the_run_was_stopped(tmp_path, monkeypatch, network, mending):
    guest.nightly.save(tmp_path / proton.LOAN, dict(run='r', red=str(tmp_path / 'red')))
    (tmp_path / proton.OVER).touch()
    (tmp_path / 'proton.sharing').mkdir()
    (tmp_path / 'proton.sharing' / proton.SENT).touch()
    monkeypatch.setattr(proton, 'planned', lambda out: (dict(tag='v26.1222.9658-nightly'), dict(desktop='kubuntu-kde-wayland', package='deb', asset='x')))
    monkeypatch.setattr(guest.lab, 'ssh_args', lambda run: [])
    done = []

    def command(*_, input, timeout, **__):
        kind = 'mend' if 'iptables' in input else 'look' if 'socket' in input else 'tidy' if ' tidy ' in input else 'ask'
        done.append(kind)
        if kind == 'mend' and mending == 'hangs':
            assert timeout <= 60
            raise subprocess.TimeoutExpired('ssh', timeout)
        said = {'look': 'lost' if network == 'cut' else 'reached', 'tidy': '{"result": {"taken": 1, "left": 0}}', 'ask': '{"result": [1]}'}.get(kind, '')
        return SimpleNamespace(returncode=int(kind == 'mend' and mending == 'fails'), stderr='', stdout=said)
    monkeypatch.setattr(guest.lab, 'command', command)
    monkeypatch.setattr(guest.lab, 'ssh', lambda *_, **__: 'yes')
    proton.take_back(tmp_path)
    assert [kind for kind in done if kind != 'ask'] == (['look', 'tidy', 'mend'] if network == 'up' else ['look', 'mend', 'tidy'])
    assert not proton.open_links(tmp_path) and (tmp_path / 'afterwards/clean-up.txt').exists() == (mending != 'works')


@pytest.mark.parametrize('network', ['reached', 'lost'])
@pytest.mark.parametrize('taking', ['answers', 'hangs'])
def test_the_clean_up_ends_in_its_time_although_everything_hangs(tmp_path, monkeypatch, network, taking):
    guest.nightly.save(tmp_path / proton.LOAN, dict(run='r', red=str(tmp_path / 'red')))
    (tmp_path / 'proton.sharing').mkdir()
    (tmp_path / 'proton.sharing' / proton.SENT).touch()
    monkeypatch.setattr(proton, 'planned', lambda out: (dict(tag='v26.1222.9658-nightly'), dict(desktop='kubuntu-kde-wayland', package='deb', asset='x')))
    monkeypatch.setattr(guest.lab, 'ssh_args', lambda run: [])
    monkeypatch.setattr(guest.lab, 'ssh', lambda *_, **__: 'yes')
    clock, done = [1000.], []

    def spend(seconds):
        clock[0] += seconds

    def command(*_, input, timeout, **__):
        kind = 'mend' if 'iptables' in input else 'look' if 'socket' in input else 'tidy' if ' tidy ' in input else 'ask'
        done.append((kind, clock[0]))
        if kind == 'tidy':      # it answers 10 seconds before it is cut, and leaves time for the network
            assert '"seconds": %d' % (timeout - 10) in input and clock[0] + timeout <= 1000 + proton.TIDYING - 30
        if kind == 'mend' or kind == 'tidy' and taking == 'hangs':
            spend(timeout)
            raise subprocess.TimeoutExpired('ssh', timeout)
        spend({'look': 19, 'tidy': timeout - 10}.get(kind, 0))
        return SimpleNamespace(returncode=0, stderr='', stdout={'look': network, 'tidy': '{"result": {"taken": 1, "left": 1}}'}.get(kind, '{"result": [1]}'))
    monkeypatch.setattr(guest.lab, 'command', command)
    monkeypatch.setattr(proton, 'time', SimpleNamespace(monotonic=lambda: clock[0], sleep=spend, time=time.time))
    monkeypatch.setattr(guest, 'time', proton.time)
    proton.take_back(tmp_path)
    assert clock[0] <= 1000 + proton.TIDYING and [kind for kind, _ in done].count('tidy') == 1
    assert json.loads((tmp_path / 'proton.sharing/links-left.json').read_text())['left'] == 1 if taking == 'answers' else proton.open_links(tmp_path)


def test_links_that_stay_are_tried_again_while_there_is_time_for_it(tmp_path, monkeypatch):
    clock, tried = [0.], []
    monkeypatch.setattr(proton, 'time', SimpleNamespace(monotonic=lambda: clock[0], sleep=lambda _: None, time=time.time))
    monkeypatch.setattr(proton, 'planned', lambda out: (dict(tag='v1'), dict(desktop='kubuntu-kde-wayland', package='deb', asset='x')))
    monkeypatch.setattr(proton, 'note', lambda *_: ({}, dict(run='r', red='red')))
    monkeypatch.setattr(proton, 'open_links', lambda out: [out])

    def clean_up(g, links):
        tried.append(g.end - clock[0])
        clock[0] += 100
    monkeypatch.setattr(proton, 'clean_up', clean_up)
    proton.take_back(tmp_path)
    assert tried == [360, 260, 160]


@pytest.mark.parametrize('left, gets', [(300, 60), (30, 29), (0, None)])
def test_the_network_step_has_only_what_is_left(tmp_path, monkeypatch, left, gets):
    asked, g = [], SimpleNamespace(check_out=tmp_path, job=SimpleNamespace(out=tmp_path), end=time.monotonic() + 300)
    monkeypatch.setattr(proton, 'look_outside', lambda g: 'reached')
    monkeypatch.setattr(proton, 'online', lambda g, seconds: asked.append(seconds))

    def links():
        g.end = time.monotonic() + left
    error = proton.clean_up(g, links)
    assert asked == [gets] * (gets is not None) and (error is None) == (gets is not None)
    assert gets or 'no time left for the network' in (tmp_path / 'clean-up.txt').read_text()


@pytest.mark.parametrize('desktop', ['kubuntu-kde-wayland', 'mint-cinnamon-x11'])
def test_a_program_that_a_guest_lacks_is_named(tmp_path, monkeypatch, desktop):
    monkeypatch.setattr(proton, 'try_the_cut', lambda g: None)
    needed = ['python3', 'systemctl', 'systemd-run', 'busctl', 'pgrep', *(['xclip', 'xdotool', 'xwininfo', 'xprop', 'xrandr'] if 'x11' in desktop else ['wl-copy', 'wl-paste'])]
    g = SimpleNamespace(desktop=desktop, ssh=lambda script: subprocess.run(['/bin/sh', '-c', script], env=dict(PATH=str(tmp_path)), capture_output=True, text=True).stdout)
    for name in needed:
        (tmp_path / name).write_text('')
        (tmp_path / name).chmod(0o700)
    proton.ready(g)
    for name in needed:
        (tmp_path / name).rename(tmp_path / 'away')
        with pytest.raises(CouldntRun, match='^this guest has no %s$' % name):
            proton.ready(g)
        (tmp_path / 'away').rename(tmp_path / name)


# The package that has each program, on the systems with apt.
PACKAGES = dict(xclip='xclip', xdotool='xdotool', xwininfo='x11-utils', xprop='x11-utils', xrandr='x11-xserver-utils')


@pytest.mark.parametrize('works', [True, False])
@pytest.mark.parametrize('lacks', PACKAGES)
def test_a_program_that_an_x11_image_lacks_is_installed_before_anything_is_lent(tmp_path, monkeypatch, lacks, works):
    monkeypatch.setattr(proton, 'try_the_cut', lambda g: None)

    def program(name, text=''):
        (tmp_path / name).write_text(text)
        (tmp_path / name).chmod(0o700)
    for name in {'python3', 'systemctl', 'systemd-run', 'busctl', 'pgrep', *PACKAGES} - {lacks}:
        program(name)
    program('sudo', '#!/bin/sh\necho "$*" >> %s/asked\n' % tmp_path)

    def ssh(script, timeout=60, check=True):
        said = subprocess.run(['/bin/sh', '-c', script], env=dict(PATH=str(tmp_path)), capture_output=True, text=True).stdout
        asked = (tmp_path / 'asked').read_text() if (tmp_path / 'asked').exists() else ''
        if works and 'install' in asked and PACKAGES[lacks] in asked.split():
            program(lacks)
        return said
    g = SimpleNamespace(desktop='mint-cinnamon-x11', package_manager='apt', ssh=ssh)
    guest.add_programs(g)
    with contextlib.nullcontext() if works else pytest.raises(CouldntRun, match='^this guest has no %s$' % lacks):
        proton.ready(g)


def test_an_open_link_is_told_also_when_the_session_is_not_home(tmp_path, monkeypatch, capsys):
    guest.nightly.save(tmp_path / proton.LOAN, dict(run='r', red=str(tmp_path / 'red'), home=False))
    (tmp_path / 'proton.sharing').mkdir()
    (tmp_path / 'proton.sharing' / proton.SENT).write_text('2026-12-24T19:55:59Z\n')
    assert proton.finish(tmp_path, tmp_path / 'red') == 1
    said = capsys.readouterr().out
    assert 'OPEN, of an upload at 2026-12-24T19:55:59Z' in said and 'GUEST MAY STILL BE UP' in said
    assert '19:55:59Z' in (tmp_path / proton.OPEN).read_text()


def test_only_the_break_that_left_a_link_open_says_so(tmp_path, lock, monkeypatch):
    red = tmp_path / 'red'
    proton.note(tmp_path, began='x', works=True, home=True, lock='free')
    parts = [dict(recipe='proton.sharing', name=name, evidence='proton.sharing-red' + end, result='failed', reason='it was noticed', at='now', seconds=1)
             for name, end in (('one', ''), ('two', '-2'), ('three', '-3'))]
    (tmp_path / 'proton.folder').mkdir()
    guest.nightly.save(tmp_path / 'proton.folder' / proton.SEEN, dict(results=[]))
    (red / 'proton.sharing-red-2').mkdir(parents=True)
    (red / 'proton.sharing-red-2' / proton.SENT).write_text('2026-12-24T19:55:59Z\n')
    whole = dict({k: v for k, v in parts[0].items() if k != 'name'}, breaks=parts)
    guest.nightly.save(red / proton.SEEN, dict(results=[whole]))
    guest.nightly.save(tmp_path / proton.SEEN, dict(results=[]))
    monkeypatch.setattr(proton.results, 'write', lambda *_: None)
    assert proton.finish(tmp_path, red) == 1
    row, = json.loads((red / 'results.json').read_text())['results']
    assert ['OPEN, of an upload at 2026-12-24T19:55:59Z' in part['reason'] for part in (row, *row['breaks'])] == [True, False, True, False]
    assert 'red' in (tmp_path / proton.OPEN).read_text()


def test_an_open_link_is_in_the_result_with_its_time(tmp_path, lock, monkeypatch, capsys):
    red, at = tmp_path / 'red', '2026-12-24T19:55:59Z'
    proton.note(tmp_path, began='x', works=True, home=True, lock='free')
    for folder in (tmp_path, red):
        (folder / 'proton.sharing').mkdir(parents=True)
        guest.nightly.save(folder / proton.SEEN, dict(results=[dict(recipe=name, evidence=name, result='couldnt-run', reason='a step failed', at='now', seconds=1)
                                                              for name in ('proton.folder', 'proton.sharing')]))
    g = proton.Lent(tmp_path, dict(desktop='kubuntu-kde-wayland', package='deb', asset='x'), 'v1', tmp_path, None)
    g.check_out = tmp_path / 'proton.sharing'
    monkeypatch.setattr(guest.Guest, 'ask', lambda *_, **__: {})
    monkeypatch.setattr(proton, 'utc', lambda: at)
    monkeypatch.setattr(proton.results, 'write', lambda *_: None)
    g.ask('upload', script='proton_guest.py')
    assert proton.finish(tmp_path, red) == 1
    words = 'A SHARE LINK MAY STILL BE OPEN, of an upload at ' + at
    folder, sharing = json.loads((tmp_path / 'results.json').read_text())['results']
    assert folder['reason'] == 'a step failed' and sharing['reason'] == words + '. a step failed'
    truth = ', from %s. Nothing takes it back by itself: `proton_lab.py sweep-links` does, by hand or in a check of Tier 1, and only once it is 12 hours old.' % g.check_out
    assert words + truth in capsys.readouterr().out and (tmp_path / proton.OPEN).read_text() == words + truth + '\n' and 'SHARE LINK' not in (red / 'results.json').read_text()


def test_no_check_starts_without_time_and_the_links_are_seen_to_all_the_same(tmp_path, monkeypatch):
    began = []
    monkeypatch.setattr(proton.subprocess, 'run', lambda words, **_: began.append(words))
    monkeypatch.setattr(proton.signal, 'signal', lambda *_: None)
    monkeypatch.setattr(proton, 'take_back', lambda out: began.append('taken back'))
    for left, first in ((.5, None), (-5, None), (100, ['timeout', '--kill-after=20', '99'])):
        began.clear()
        guest.nightly.save(tmp_path / proton.LOAN, dict(run='r', red='r', job='j', until=time.time() + left))
        proton.lent(tmp_path)
        assert began[-1] == 'taken back' and (began[0][:3] == first if first else len(began) == 1)


def test_a_guest_that_is_still_being_started_is_not_called_gone(tmp_path, monkeypatch):
    run = tmp_path / 'm1234567'
    monkeypatch.setattr(proton, 'home', lambda *_: True)
    guest.nightly.save(tmp_path / proton.LOAN, dict(run=str(run), red='r', session='map-suite-1'))
    running = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)', 'launch', '--run', str(run)])
    try:
        assert proton.retire(tmp_path, .3) == 1 and (tmp_path / proton.KEPT).exists() and not proton.note(tmp_path)[1]['home']
    finally:
        running.kill()
        running.wait()
    assert proton.retire(tmp_path, .3) == 0 and not (tmp_path / proton.KEPT).exists() and proton.note(tmp_path)[1]['home']


def test_a_loan_is_refused_where_another_guest_is_or_has_a_place(tmp_path, monkeypatch):
    monkeypatch.setattr(guard, 'using', lambda run: {7})
    for here, fine in (({7}, True), ({7, 8}, False), ({8}, False), (set(), False)):
        monkeypatch.setattr(guard, 'guests', lambda: here)
        with contextlib.nullcontext() if fine else pytest.raises(CouldntRun, match='only one'):
            proton.alone(tmp_path)
    monkeypatch.setattr(guard, 'STATE', tmp_path)
    monkeypatch.setattr(proton, 'PLACES', [])
    proton.take_places(72)
    others = lambda: [n for n in guest.DISPLAYS if guest_place(tmp_path, n)]
    assert others() == [72]
    for place in proton.PLACES:
        place.close()
    assert others() == list(guest.DISPLAYS)
    with (tmp_path / 'display-74.lock').open('a') as other:
        fcntl.flock(other, fcntl.LOCK_EX)
        with pytest.raises(CouldntRun, match='another guest has a place'):
            proton.take_places(72)
    for place in proton.PLACES:
        place.close()


def guest_place(folder, number):
    """Whether another runner could take this display now."""
    with (folder / ('display-%d.lock' % number)).open('a') as place, contextlib.suppress(OSError):
        fcntl.flock(place, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    return False


def test_the_ordinary_runner_does_not_know_these_checks():
    lent = guest.choose('*', 'kubuntu-kde-wayland', 'deb', lent=True)
    assert [c.name for c in lent] == ['proton.folder', 'proton.sharing', 'proton.history-link', 'proton.slow-upload']
    assert all(isinstance(c.red, tuple) for c in lent[:3]) and lent[3].red is None and not lent[3].interactions + lent[3].checks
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


@pytest.mark.parametrize('first', ['fails', 'hangs'])
def test_a_link_that_can_not_be_taken_back_keeps_no_other_open(inside, monkeypatch, first):
    asked = []

    def revoked(method, id):
        asked.append(id)
        if id == 'one' and first == 'fails':
            raise RuntimeError
        while id == 'one':
            with contextlib.suppress(OSError, ValueError):
                time.sleep(20)
        return 'revoked'

    def call(method, params=None):
        if method == 'operation.recent':
            raise inside.CannotLook('put.gd did not answer')
        return dict(shareStatus='shared')
    records = [dict(profileId=inside.MINE, uploadStatus='uploaded', id=id, operationId=id) for id in ('one', 'two')]
    for name, stand_in in dict(call=call, asked=lambda url: dict(opens=False), rows=lambda: records, link_of=lambda id: id, others=lambda: {}, sharing=revoked, LINK_SECONDS=1).items():
        monkeypatch.setattr(inside, name, stand_in)
    # Left: the first, and whatever upload put.gd did not tell of.
    assert inside.tidy() == dict(taken=1, left=2) and asked == ['one', 'two']


@pytest.mark.parametrize('silent', [False, True])
def test_an_upload_and_a_link_that_hang_leave_time_for_the_next_link(inside, monkeypatch, silent):
    began, seen = time.monotonic(), []
    running = {name: subprocess.Popen(['sleep', '60']) for name in ('tidy', 'upload')}

    def others():
        there = {name: [process.pid] for name, process in running.items() if process.poll() is None}
        seen.append((time.monotonic() - began, set(there)))
        return there

    def hang(*_):
        while True:
            with contextlib.suppress(OSError, ValueError):
                time.sleep(20)

    def ended(operation, what, seconds):
        time.sleep(seconds)
        raise inside.CannotLook(what + ' did not happen')
    records = [dict(profileId=inside.MINE, uploadStatus='uploaded', id=id, operationId=id) for id in ('one', 'two')]

    def call(method, params=None):
        if silent and method == 'operation.recent':     # put.gd doesn't even tell which uploads there are
            hang()
        return dict(operations=[dict(id='on its way', destination=dict(profileId=inside.MINE))], shareStatus='shared')
    for name, stand_in in dict(call=call, ended=ended, others=others, asked=lambda url: dict(opens=False), rows=lambda: records, link_of=lambda id: id,
                               sharing=lambda method, id: hang() if id == 'one' else 'revoked').items():
        monkeypatch.setattr(inside, name, stand_in)
    try:
        assert inside.tidy(10) == dict(taken=1, left=2) and time.monotonic() - began < 10
        assert running['tidy'].wait(5) == running['upload'].wait(5) == -signal.SIGTERM
        assert 'tidy' in seen[0][1] and all('tidy' not in there for at, there in seen if at > 1)     # nobody waits for an old `tidy`
        assert any('upload' in there for at, there in seen if at > 2)                               # but for an upload, a while
    finally:
        for process in running.values():
            process.kill()
            process.wait()


def test_an_upload_gets_no_time_beyond_its_end(inside, monkeypatch):
    given = []

    def ended(operation, what, seconds):
        given.append(round(seconds))
        raise inside.CannotLook(what + ' did not happen')
    monkeypatch.setattr(inside, 'ended', ended)
    monkeypatch.setattr(inside, 'call', lambda *_: {})
    now = time.monotonic()
    assert not inside.settled('x', now + 6, now + 9) and not inside.settled('x', now - 5, now - 1) and given == [6, 9, 0, 0]


def test_a_link_for_which_no_time_is_left_counts_as_open(inside, monkeypatch):
    clock, tried = [0.], []

    def taken_back(row, seconds):
        tried.append((row['id'], seconds))
        clock[0] += 150
        return True
    monkeypatch.setattr(inside, 'time', SimpleNamespace(monotonic=lambda: clock[0], sleep=lambda _: None))
    for name, stand_in in dict(others=lambda: {}, call=lambda method: dict(operations=[]), taken_back=taken_back,
                               rows=lambda: [dict(id=id, operationId=id, profileId=inside.MINE) for id in ('one', 'two', 'three')]).items():
        monkeypatch.setattr(inside, name, stand_in)
    assert inside.tidy(300) == dict(taken=2, left=1) and tried == [('one', 90), ('two', 75)]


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
    for name, stand_in in dict(call=call, ended=ended, asked=asked, rows=lambda: records, link_of=lambda id: id, others=lambda: {},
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
    assert inside.taken_back(dict(id='mine', uploadStatus='uploaded'), 5) is taken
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


def test_an_upload_is_selected_only_once_history_shows_its_rows(inside, monkeypatch):
    pages, asked = [dict(rows=0, busy=True), dict(rows=1, busy=True), dict(rows=0, busy=False), dict(rows=1, busy=False)], []

    def call(method, params=None):
        asked.append(params.get('action'))
        return pages.pop(0) if params.get('action') == 'inspect' else dict(selectedIds=['x'])
    monkeypatch.setattr(inside, 'call', call)
    monkeypatch.setattr(inside.in_guest.time, 'sleep', lambda _: None)
    monkeypatch.setattr(inside, 'mark', lambda id: {})
    inside.in_history('x')
    assert not pages and asked == [None, *['inspect'] * 4, 'select', 'openDetails']


class Drive:
    """The guest, put.gd's History and Proton, as far as proton.history-link sees them."""

    def __init__(self):
        self.share, self.there, self.away, self.changes = 'private', False, False, 0

    def change(self, share, there):
        self.share, self.there, self.changes = share, there, self.changes + 1

    def press(self, name):
        if self.away:
            self.change('unknown', self.there)
        elif name == 'Create share link':
            self.change('shared', True)
        elif name == 'Inspect link':
            self.change('shared' if self.there else 'private', self.there)
        elif name == 'Revoke link':
            self.change('revoked', False)

    def tell(self, g, command, **_):
        if command == 'upload':
            (g.check_out / proton.SENT).touch()
            self.__init__()
        if command == 'revoke':
            self.change('revoked', False)
        return dict(upload=dict(id='x', share='private', link=False), outcome=dict(new=True, share=self.share), stranger=dict(opens=self.there),
                    kept_link=dict(opens=self.there), tidy=dict(taken=1, left=0)).get(command, {})

    @contextlib.contextmanager
    def offline(self, g):
        self.away = True
        yield
        self.away = False


@pytest.mark.parametrize('only', [None, 'link_stays'])
def test_every_test_of_the_history_check_stands_alone_and_has_its_own_failure(tmp_path, monkeypatch, only):
    from tools.lab.map_suite import plain, results
    from tools.lab.map_suite.checks import proton as checks
    from tools.lab.surface_map import proven
    drive, sent = Drive(), dict(tag='v26.1224.11523-nightly', commit='a' * 40, desktop='kubuntu-kde-wayland', package='deb', check='proton.history-link', mode='guest', started='2026-12-24T18:00:00Z')
    monkeypatch.setattr(guest.source, 'now', lambda: dict(files='f' * 64, commit='c' * 40, changed=[]))
    monkeypatch.setattr(checks, 'start', lambda g: None)
    monkeypatch.setattr(checks, 'tell', drive.tell)
    monkeypatch.setattr(checks, 'offline', drive.offline)
    monkeypatch.setattr(checks, 'under_history', lambda g, name: drive.press(name))
    monkeypatch.setattr(checks.time, 'sleep', lambda _: None)
    check, = proton.chosen('proton.history-link', 'kubuntu-kde-wayland', 'deb')
    monkeypatch.setenv('PUTGD_MAP_KEPT', str(tmp_path / 'kept'))
    folders = [tmp_path / 'r', tmp_path / 'r-red']
    for folder in folders:
        folder.mkdir()
        g = proton.Lent(tmp_path, dict(desktop='kubuntu-kde-wayland', package='deb', asset='x'), sent['tag'], folder, None)
        g.go_back, g.tidying, g.ask, g.click = lambda name: None, lambda links: links(), lambda *_, **__: [1], lambda window, name, **_: drive.press(name)
        done = guest.attempt(g, check) if folder == folders[0] else guest.every_break(g, check, only)
        assert done['result'] == ('passed' if folder == folders[0] else 'failed'), done
        guest.nightly.save(folder / 'run.json', dict(sent, red=folder == folders[1], **({'break': only} if only else {})))
        guest.nightly.save(folder / 'results.json', dict(results=[done]))
    rows = results.write(folders, tmp_path / 'coverage.json')
    published = plain.main([*map(str, folders), '--output', str(tmp_path / 'plain.json')])
    if only:        # nothing of it is for the map, by no way there, and not with a second such run either
        again = [Path(shutil.copytree(folder, tmp_path / ('again-' + folder.name))) for folder in folders]
        assert rows == results.write([*folders, *again], tmp_path / 'both.json') == [] and proven.sift(rows, proven.ELSEWHERE, []) == ([], [])
        assert json.loads((tmp_path / 'coverage.json').read_text())['checks'] == [] and published == 1 and not (tmp_path / 'plain.json').exists()
        return
    assert published == 0 and [row['result'] for row in json.loads((tmp_path / 'plain.json').read_text())['checks']] == ['passed']
    passed, = [row for row in rows if row['result'] == 'passed']
    tests = {name: sorted({p['shown_by'] for p in passed['proof'] if p['name'] == name}) for name in check.interactions}
    look = dict({k: passed[k] for k in ('recipe', 'desktop', 'package', 'placement')}, tests=tests, pictures=False, by='the second agent',
                at='2026-12-24T18:00:00Z', tried='nothing found: a link that stays')
    assert proven.unsigned(passed, rows, proven.ELSEWHERE, [look], {}) is None
    assert passed in proven.sift(rows, proven.ELSEWHERE, [look])[0]
    assert {p['name'] for p in passed['proof']} == set(check.interactions)


def test_only_another_command_of_the_same_script_is_waited_for(inside, tmp_path):
    script = tmp_path / 'proton_guest.py'
    script.write_text('import time; time.sleep(60)')
    running = subprocess.Popen([sys.executable, str(script), 'upload', '{}'])
    try:
        end = time.monotonic() + 10
        while running.pid not in (found := inside.others()).get('upload', []) and time.monotonic() < end:
            time.sleep(.1)
        assert running.pid in found['upload'] and os.getpid() not in sum(found.values(), [])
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


@pytest.mark.parametrize('answers, first, turned', [
    ([True], (1152, 640), True),                    # nothing is there: the wheel turns at once
    ([False, True], (384, 400), True),              # the mouse goes away first, so that a notification can go
    ([False, False], (384, 400), False),            # it stays: no wheel, and the reason
])
def test_the_wheel_turns_only_over_putgd(monkeypatch, answers, first, turned):
    from tools.lab.map_suite.checks import proton as checks
    did, asked = [], []

    def ask(command, **more):
        asked.append(more)
        return dict(reached=answers[len(asked) - 1])

    def expect_lab(right, why):
        if not right:
            raise CouldntRun(why)
    monkeypatch.setattr(checks.lab, 'pointer', lambda run, *place, **more: did.append((place[:2], more.get('button'))))
    monkeypatch.setattr(checks.time, 'sleep', lambda _: None)
    g = SimpleNamespace(run=None, screen=lambda: SimpleNamespace(size=(1280, 800)), ask=ask, expect_lab=expect_lab)
    with contextlib.nullcontext() if turned else pytest.raises(CouldntRun, match='stays over the place'):
        checks.wheel(g, 'down', down_to=80)
    assert did[0] == (first, None) and [place for place, button in did if button] == [(1152, 640)] * 4 * turned
    assert [more.get('seconds', 0) for more in asked] == [0, 30][:len(answers)]


def test_nothing_takes_a_picture_during_a_loan(monkeypatch, tmp_path):
    (tmp_path / proton.LOAN).write_text(json.dumps(dict(run=str(tmp_path / 'guest'), red=str(tmp_path / 'red'), screen=[1280, 800], until=0)))
    g = proton.Lent(tmp_path, dict(desktop='debian-kde-wayland', package='deb', asset='x'), 'v26.1222.9658-nightly', tmp_path, proton.Watched(tmp_path))
    g.check_out, taken, tried = tmp_path, [], []

    def screenshot(*_):
        taken.append(1)
        raise OSError
    monkeypatch.setattr(proton.lab, 'screenshot', screenshot)

    def attempt(*_):
        assert g.screen().size == (1280, 800)
        g.frame('end')
        for take in (lambda: guest.Guest.screen(g), lambda: proton.lab.screenshot('x', 'y')):
            with pytest.raises(CouldntRun, match='no picture is taken'):
                take()
            tried.append(1)
    monkeypatch.setattr(proton, 'planned', attempt)       # the first thing that both of them do in a loan
    monkeypatch.setattr(proton, 'take_back', attempt)
    monkeypatch.setenv('PUTGD_LAB_PROTON_REFERENCE', 'putgd-lab-secret')
    before = signal.getsignal(signal.SIGTERM), signal.getsignal(signal.SIGHUP)
    try:
        proton.lent(tmp_path)
    finally:
        signal.signal(signal.SIGTERM, before[0])
        signal.signal(signal.SIGHUP, before[1])
    monkeypatch.setenv('PUTGD_LAB_PROTON_REFERENCE', 'putgd-lab-secret')
    with pytest.raises(TypeError):      # there is no plan
        proton.checks(tmp_path)
    assert len(tried) == 4 and not taken and proton.lab.screenshot is screenshot and not list(tmp_path.glob('*.p*'))


# --- one big upload over a slow connection

TC = '''#!/bin/sh
rules=$0.rules
case "$*" in
  "qdisc show") echo "qdisc fq_codel 0: dev other root refcnt 2"; [ ! -e $rules ] || cat $rules;;
  "qdisc replace dev net0 root handle 5a: tbf rate 2000000bit burst 16kb latency 400ms") echo "qdisc tbf 5a: dev net0 root refcnt 2 rate 2Mbit burst 16Kb lat 400ms" > $rules;;
  "qdisc del dev net0 root") rm $rules;;
  *) exit 2;;
esac'''


def test_the_connection_is_slow_and_then_not_any_more(tmp_path):
    for name, text in dict(tc=TC, ip='#!/bin/sh\n[ "$*" = "-4 route show default" ] && echo "default via 10.0.2.2 dev net0 proto dhcp metric 100"').items():
        (tmp_path / name).write_text(text)
        (tmp_path / name).chmod(0o700)
    for name in ('sh', 'sed', 'rm', 'cat', 'head'):
        (tmp_path / name).symlink_to(shutil.which(name))
    run = lambda script: subprocess.run(['/bin/sh', '-c', script], env=dict(PATH=str(tmp_path)), capture_output=True, text=True)
    held = tmp_path / 'tc.rules'
    assert run(proton.FAST).returncode == 0 and not held.exists()       # nothing was slow
    assert run(proton.SLOW).returncode == 0 and run(proton.SLOW).returncode == 0 and held.exists()
    assert run(proton.FAST).returncode == 0 and not held.exists()
    run(proton.SLOW)
    (tmp_path / 'rm').unlink()
    done = run(proton.FAST)
    assert done.returncode == 1 and 'may still be slow' in done.stdout
    (tmp_path / 'ip').write_text('#!/bin/sh\n')
    assert run(proton.SLOW).returncode != 0


@pytest.mark.parametrize('slow', [True, False])
def test_the_clean_up_makes_the_connection_fast_before_anything_else(tmp_path, monkeypatch, slow):
    done = []
    monkeypatch.setattr(proton, 'look_outside', lambda g: done.append('look') or 'reached')
    g = SimpleNamespace(check_out=tmp_path, job=SimpleNamespace(out=tmp_path), end=time.monotonic() + 300,
                        root=lambda script, timeout=0: done.append({proton.SLOW: 'slow', proton.FAST: 'fast', proton.MEND: 'mend'}[script]))
    if slow:
        with pytest.raises(ZeroDivisionError), proton.slowed(g):
            raise ZeroDivisionError
        assert done == ['slow', 'fast']
    done.clear()
    assert proton.clean_up(g, lambda: done.append('links')) is None and done == ['fast'] * slow + ['look', 'links', 'mend']

    def fails(script, timeout=0):
        raise CouldntRun('no answer')
    g.root = fails
    proton.clean_up(g, lambda: done.append('all the same'))
    assert done[-1] == 'all the same' and ('lift: no answer' in (tmp_path / 'clean-up.txt').read_text()) == slow


@pytest.mark.parametrize('rehearsal', [True, False])
def test_a_second_big_file_is_never_sent(tmp_path, monkeypatch, rehearsal):
    monkeypatch.setattr(guard, 'STATE', tmp_path / 'state')
    guard.STATE.mkdir()
    sent = []
    monkeypatch.setattr(guest.Guest, 'ask', lambda self, command, *_, **__: sent.append(command))

    def lent(name):
        out = tmp_path / name
        out.mkdir()
        (out / proton.LOAN).write_text(json.dumps(dict(run='r', **({'rehearsal': None} if rehearsal else {}))))
        g = proton.Lent(tmp_path, dict(desktop='debian-kde-wayland', package='deb', asset='x'), 'v1', out, proton.Watched(out))
        g.check_out = out
        return g
    first = lent('first')
    first.ask('send', script='proton_guest.py')
    assert sent == ['send'] and (first.check_out / proton.SENT).exists() and (guard.STATE / proton.BIG).exists() != rehearsal
    with pytest.raises(CouldntRun, match='by first at .* needs a new yes'):
        first.ask('send', script='proton_guest.py')
    if not rehearsal:       # nor does a later run, also when nobody knows how the first one ended
        with pytest.raises(CouldntRun, match='needs a new yes'):
            lent('second').ask('send', script='proton_guest.py')
    assert sent == ['send']


def test_no_guest_starts_for_a_second_big_file(start, tmp_path):
    (tmp_path / 'asked').touch()
    (tmp_path / 'pid').touch()
    said, code = start('run', 'v26.1222.9658-nightly', '--check', 'proton.slow-upload', '--desktop', 'kubuntu-kde-wayland', '--package', 'deb')
    assert code == 0, said      # this check has no deliberate failure, and that is no trouble
    assert not (tmp_path / 'only').exists()
    (tmp_path / 'state' / proton.BIG).write_text('the first at noon')
    (tmp_path / 'asked').write_text('')
    said, code = start('run', 'v26.1222.9658-nightly', '--check', 'proton.slow-upload', '--desktop', 'kubuntu-kde-wayland', '--package', 'deb')
    assert code == 75 and 'the first at noon' in said and not (tmp_path / 'asked').read_text()


def test_the_helper_has_to_be_the_wanted_one():
    g = SimpleNamespace(ssh=lambda script: 'abc\n')
    proton.right_helper(g, 'abc')
    for g.ssh in (lambda script: 'abd\n', lambda script: ''):
        with pytest.raises(CouldntRun, match='another one'):
            proton.right_helper(g, 'abc')


STEPS = [dict(seconds=s, sent=s * 250_000, state='running', over=False, error=None) for s in range(10, 260, 10)]
DONE = dict(seconds=265, sent=62914560, state='completed', over=True, error=None, id='x', share='private', link=False)


@pytest.mark.parametrize('seen, result, words', [
    ([*STEPS, DONE], 'passed', 'took 265 seconds'),
    ([*STEPS[:12], dict(DONE, seconds=121, state='failed', error='proton_request_timeout')], 'failed', 'after 121 seconds the slow upload is failed: proton_request_timeout'),
    ([*STEPS[:3], dict(DONE, seconds=31)], "couldn't run", 'took only 31 seconds'),
    ([*[dict(step, sent=min(step['sent'], 20_000_000)) for step in STEPS], DONE], 'failed', 'did not go on'),
    ([dict(STEPS[0], seconds=600)], 'failed', 'after 600 seconds the slow upload is running'),
    ([*STEPS, dict(DONE, link=True)], 'failed', 'not a private one')])
def test_the_slow_upload_is_judged_by_what_putgd_counts(tmp_path, monkeypatch, seen, result, words):
    from tools.lab.map_suite.checks import proton as checks
    seen, asked = list(seen), []

    def tell(g, command, **_):
        asked.append(command)
        if command in ('upload', 'send'):
            (g.check_out / proton.SENT).touch()
        return dict(connect=dict(folders=[FOLDER, FOLDER]), upload=dict(id='s', share='private', link=False), send=dict(operation='o', bytes=60 << 20),
                    landed=dict(there=True), tidy=dict(taken=0, left=0)).get(command) or dict(seen.pop(0))
    monkeypatch.setattr(guest.source, 'now', lambda: dict(files='f' * 64, commit='c' * 40, changed=[]))
    monkeypatch.setattr(checks, 'start', lambda g: None)
    monkeypatch.setattr(checks, 'tell', tell)
    monkeypatch.setattr(checks.time, 'sleep', lambda _: None)
    g = proton.Lent(tmp_path, dict(desktop='debian-kde-wayland', package='deb', asset='x'), 'v1', tmp_path, SimpleNamespace(out=tmp_path, check=lambda: None))
    g.go_back, g.tidying, g.ask, g.root = lambda name: None, lambda links: links(), lambda *_, **__: [1], lambda *_, **__: asked.append('root')
    monkeypatch.setattr(checks, 'time_for_links', lambda g: {})
    done = guest.attempt(g, proton.chosen('proton.slow-upload', 'debian-kde-wayland', 'deb')[0])
    assert done['result'] == {"couldn't run": guest.COULDNT_RUN}.get(result, result) and words in done['reason'], done
    assert asked.count('send') == 1
    assert asked.index('root') < asked.index('send') < len(asked) - 1 - asked[::-1].index('root')
    if result == 'passed':
        (tmp_path / 'run.json').write_text(json.dumps(dict(tag='pr-3986', commit='a' * 40, desktop='debian-kde-wayland', package='deb', mode='guest', red=False)))
        (tmp_path / 'results.json').write_text(json.dumps(dict(results=[done])))
        proton.results.write([tmp_path], tmp_path / 'coverage.json')
        assert not json.loads((tmp_path / 'coverage.json').read_text())['checks'][0]['interactions']


def test_a_big_upload_without_a_link_leaves_none(inside, monkeypatch, tmp_path):
    monkeypatch.setattr(inside, 'WORK', tmp_path)
    (tmp_path / 'proton-names.json').write_text('{"without_link": "big"}')
    records = [dict(profileId=inside.MINE, id='b', operationId='big', uploadStatus='unknown'), dict(profileId=inside.MINE, id='u', operationId='1', uploadStatus='unknown'),
               dict(profileId=inside.MINE, id='n', uploadStatus='unknown')]
    monkeypatch.setattr(inside, 'rows', lambda: records)
    monkeypatch.setattr(inside, 'others', lambda: {})
    monkeypatch.setattr(inside, 'settled', lambda operation, *_: False)
    monkeypatch.setattr(inside, 'call', lambda method, params=None: dict(operations=[dict(id='big', destination=dict(profileId=inside.MINE))]))
    assert inside.tidy(20) == dict(taken=0, left=2)
    (tmp_path / 'proton-names.json').unlink()
    assert inside.tidy(20) == dict(taken=0, left=3)       # the upload that nobody knows about, and two rows


def test_the_big_file_is_random_private_and_never_renamed(inside, monkeypatch, tmp_path):
    asked, patched = [], []
    monkeypatch.setattr(inside, 'WORK', tmp_path)
    (tmp_path / 'proton-names.json').write_text('{}')
    monkeypatch.setattr(inside, 'patch', patched.append)
    monkeypatch.setattr(inside, 'profiles', lambda: [dict(id=inside.MINE, settings=dict(shareByDefault=False))])
    monkeypatch.setattr(inside, 'call', lambda method, params=None, timeout=0: asked.append((method, params)) or dict(operationId='o'))
    assert inside.send(2) == dict(operation='o', bytes=2 << 20) and patched == [dict(naming=dict(collisionPolicy='skip'))]
    (method, params), = asked
    file = Path(params['paths'][0])
    assert method == 'upload.files' and file.stat().st_size == 2 << 20 and proton.clean(file.name) == '[left out].bin' and inside.names()['without_link'] == 'o'
    monkeypatch.setattr(inside, 'profiles', lambda: [dict(id=inside.MINE, settings=dict(shareByDefault=True))])
    with pytest.raises(inside.CannotLook, match='a link for every upload'):
        inside.send(2)
    assert len(asked) == 1
