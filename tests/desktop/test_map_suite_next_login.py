"""The check of the put.gd after a logout and a login: exactly one, started by that login, that takes a capture."""
import json
import os
import shutil
import subprocess
import time

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import guest, proof
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.checks import lifecycle, next_login

SHOWN = ['after a logout and a login exactly one put.gd runs, and the new login started it',
         'the put.gd of the new login answers', 'what the hotkey of the new put.gd captures is kept']


class Desktop(guest.Guest):
    """A desktop that ends put.gd with the login, but for its TROUBLE. A second passes with every look."""
    home = '/home/lab'
    trouble, session, later = None, dict(watched=False, reason='outside_session'), None

    def __init__(self, out, red=None):
        self.check_out = self.out = out
        self.desktop, self.package, self.recipe = 'kubuntu-kde-wayland', 'deb', guest.CHECKS['next_login.one_putgd']
        self.red, self.broken = red, False
        self.coming = 0
        self.now, self.number, self.saved, self.running = 100, 10, 3, {}
        self.second = self.hung = self.selector = self.pressed = self.released = False
        self.hotkey, self.asked = True, 0

    def one(self):
        self.number += 1
        self.running[self.number] = self.now

    def ssh(self, script, timeout=60, check=True):
        assert "'/usr/bin/putgd' --background" in script and 'XDG_RUNTIME_DIR="$d"' in script
        self.second = True
        self.one()
        return ''

    def json(self, script, timeout=60):
        assert script == next_login.OURS
        self.now += 1
        self.coming -= 1
        if not self.coming:
            self.running = {}       # the old one goes when the new one comes
            self.one()
        return dict(now=self.now, running=sorted(([n, at] for n, at in self.running.items()), key=lambda p: p[1]))

    def sign_out(self):
        stays = self.trouble in ('stays', 'late')
        self.running = {n: at for place, (n, at) in enumerate(self.running.items()) if stays or place == 1 and self.second}

    def sign_in(self):
        self.now += 5
        self.session = self.later or self.session
        if self.trouble == 'late':
            self.coming = 4
        elif self.trouble != 'stays':
            self.one()
        if self.trouble == 'twice':
            self.one()

    def sign_in_again(self):
        self.running = {}
        self.one()

    def ask(self, command, timeout=120, **more):
        if self.trouble == 'guest lost' and self.pressed:
            raise CouldntRun('a step in the guest did not end in time')
        if self.pressed and self.trouble == 'dies at the hotkey' or self.released and self.trouble == 'dies at the release':
            if command == 'comes_up':
                assert more == dict(seconds=10)
                return dict(trouble='put.gd answering after its start did not happen in 10 s')
            raise CouldntRun('ConnectionRefusedError: [Errno 111] Connection refused')
        if command == 'call':
            return {'history.list': dict(total=self.saved),
                    'ui.snapshot': dict(diagnostics=dict(loginSession=self.session, shortcuts=self.shortcuts())),
                    'operation.recent': dict(operations=[dict(action='region', state='completed')] + [self.selector] * bool(self.selector))}[more['method']]
        if command == 'patch' and more['change'] == dict(actions=dict(region=dict(shortcut=''))):
            self.hotkey = False
        if command == 'freeze':
            self.hung = True
        return dict(processes=[dict(program='/usr/bin/' + name, appimage=None) for name in ['putgd-ui', *['putgd'] * len(self.running)]], freeze=1,
                    comes_up=dict(trouble='no answer in 60 s') if self.hung else {}).get(command)

    def shortcuts(self):
        return {'no desktop': False, 'no list': dict(available=False)}.get(self.trouble, dict(bindings=dict(region=dict(bound=self.bound()))))

    def bound(self):
        self.asked += 1
        return self.trouble != 'never bound' and self.asked > 5       # the desktop takes its time

    def key(self, *names):
        assert names == ('ctrl', 'shift', '9')
        self.pressed = True
        self.selector = self.hotkey and self.bound() and self.trouble != 'no hotkey' and dict(action='region', state='accepted', phase='acquiring')

    def drag(self, box):
        self.released = True
        self.saved += self.trouble != 'nothing kept'

    def leave_overview(self):
        pass

    def frame(self, name):
        (self.check_out / (name + '.png')).touch()


@pytest.fixture(autouse=True)
def quick(monkeypatch):
    clock = iter(range(100_000))
    for module in (next_login, lifecycle):
        monkeypatch.setattr(module.time, 'sleep', lambda seconds: None)
        monkeypatch.setattr(module.time, 'monotonic', lambda: next(clock))
    for name in ('ready_to_use', 'start'):
        monkeypatch.setattr(next_login, name, lambda g: None)


def test_one_that_works(tmp_path):
    assert 'one put.gd ran' in next_login.one_putgd(Desktop(tmp_path))
    assert [(p['name'], p['shown_by']) for p in proof.read(tmp_path)['shown']] == [('event.resident-retired', words) for words in SHOWN]
    assert all((tmp_path / p['file']).is_file() for p in proof.read(tmp_path)['shown'])
    assert proof.read(tmp_path)['shown'][-1]['file'] == 'kept.json'
    assert json.loads((tmp_path / 'kept.json').read_text()) == dict(before=3, after=4)


@pytest.mark.parametrize('number', range(3))
def test_each_deliberate_failure_is_noticed_where_it_belongs(tmp_path, number):
    with pytest.raises(guest.Failed, match=['2 of put.gd run', 'does not answer', 'did not start a capture'][number]):
        next_login.one_putgd(Desktop(tmp_path, guest.CHECKS['next_login.one_putgd'].red[number]))
    found = proof.read(tmp_path)
    assert [p['shown_by'] for p in found['missed']] == SHOWN[number:number + 1]
    assert [p['shown_by'] for p in found['shown']] == SHOWN[:number]


@pytest.mark.parametrize('trouble, said', [('stays', 'the one from before the logout'), ('twice', '2 of put.gd run'),
                                           ('no hotkey', 'did not start a capture'), ('never bound', 'did not give the new put.gd its hotkey'),
                                           ('no desktop', 'did not give the new put.gd its hotkey'), ('no list', 'did not give the new put.gd its hotkey'),
                                           ('nothing kept', 'was not kept')])
def test_what_a_person_would_notice_fails(tmp_path, monkeypatch, trouble, said):
    monkeypatch.setattr(Desktop, 'trouble', trouble)
    with pytest.raises(guest.Failed, match=said):
        next_login.one_putgd(Desktop(tmp_path))


@pytest.mark.parametrize('trouble', ['dies at the hotkey', 'dies at the release'])
def test_a_put_gd_that_dies_during_the_capture_misses_that_promise(tmp_path, monkeypatch, trouble):
    monkeypatch.setattr(Desktop, 'trouble', trouble)
    with pytest.raises(guest.Failed, match='does not answer any more'):
        next_login.one_putgd(Desktop(tmp_path))
    assert [p['shown_by'] for p in proof.read(tmp_path)['missed']] == SHOWN[2:]


def test_a_lost_guest_is_no_failure_of_put_gd(tmp_path, monkeypatch):
    monkeypatch.setattr(Desktop, 'trouble', 'guest lost')
    with pytest.raises(CouldntRun, match='did not end in time'):
        next_login.one_putgd(Desktop(tmp_path))
    assert not proof.read(tmp_path)['missed']


def test_a_second_put_gd_that_ends_with_the_login_breaks_nothing(tmp_path, monkeypatch):
    monkeypatch.setattr(Desktop, 'sign_out', lambda g: setattr(g, 'running', {}))
    with pytest.raises(CouldntRun, match='did not outlive the logout'):
        next_login.one_putgd(Desktop(tmp_path, next_login.a_second_one))


@pytest.mark.parametrize('number', [0, 1])
def test_a_later_failure_never_stands_in_for_a_break_that_was_not_noticed(tmp_path, monkeypatch, number):
    monkeypatch.setattr(Desktop, 'trouble', 'nothing kept')
    red = guest.CHECKS['next_login.one_putgd'].red[number]
    if number:
        monkeypatch.setattr(next_login, 'came_up', lambda g: {})
    else:                   # the second one is there after the logout and gone after the login
        monkeypatch.setattr(Desktop, 'sign_in', lambda g: (g.running.clear(), setattr(g, 'now', g.now + 5), g.one()))
    assert next_login.one_putgd(Desktop(tmp_path, red)) == next_login.UNNOTICED


def test_where_the_login_holds_put_gd_the_other_check_counts(tmp_path, monkeypatch):
    monkeypatch.setattr(Desktop, 'session', dict(watched=True, id='c3'))
    with pytest.raises(CouldntRun, match='lifecycle.left_over'):
        next_login.one_putgd(Desktop(tmp_path))


@pytest.mark.parametrize('reason', ['logind_unavailable', 'not_graphical', 'monitor_unavailable', None])
@pytest.mark.parametrize('when', ['session', 'later'])
def test_a_put_gd_that_only_cannot_see_its_login_shows_nothing(tmp_path, monkeypatch, reason, when):
    """Before the logout and after the new login: only "outside_session" says that put.gd isn't part of the login."""
    monkeypatch.setattr(Desktop, when, dict(watched=False, reason=reason))
    with pytest.raises(CouldntRun, match='does not say that it is outside'):
        next_login.one_putgd(Desktop(tmp_path))


def test_a_put_gd_that_the_login_starts_late_is_waited_for(tmp_path, monkeypatch):
    """The old one is still there meanwhile, and doesn't count as the new one."""
    monkeypatch.setattr(Desktop, 'trouble', 'late')
    assert 'one put.gd ran' in next_login.one_putgd(Desktop(tmp_path))


def test_every_desktop_that_starts_put_gd_outside_the_login_has_it():
    assert sorted({*guest.ASSETS} - {*next_login.ELSEWHERE}) == ['fedora-budgie-wayland', 'mint-cinnamon-x11']
    assert not guest.CHECKS['lifecycle.left_over'].desktops


def test_there_is_a_way_to_log_out_of_every_desktop():
    for desktop in guest.ASSETS:
        assert len([kind for kind in guest.LOG_OUT if kind in desktop]) == 1, desktop


def test_the_look_counts_put_gd_itself_and_not_its_helpers(tmp_path):
    started = []
    try:
        for name in ('putgd', 'putgd-ui'):
            shutil.copy(os.path.realpath(shutil.which('sh')), tmp_path / name)      # a sleep of another name may refuse to run
            started.append(subprocess.Popen([tmp_path / name, '-c', 'read _'], stdin=subprocess.PIPE, env={'PATH': os.environ['PATH']}))
        for _ in range(100):
            if all(os.readlink('/proc/%d/exe' % one.pid).endswith(name) for one, name in zip(started, ('putgd', 'putgd-ui'))):
                break
            time.sleep(.01)
        seen = json.loads(subprocess.run(['sh', '-c', next_login.OURS], capture_output=True, text=True, check=True, timeout=20).stdout)
    finally:
        for one in started:
            one.kill()
            one.communicate()
    numbers = [number for number, _ in seen['running']]
    assert started[0].pid in numbers and started[1].pid not in numbers
    assert 0 <= seen['now'] - dict(seen['running'])[started[0].pid] < 10
