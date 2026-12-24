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
         'the put.gd of the new login answers, and what its hotkey captures is kept']


class Desktop(guest.Guest):
    """A desktop that ends put.gd with the login, but for its TROUBLE. A second passes with every look."""
    trouble, session = None, dict(watched=False, reason='outside_session')

    def __init__(self, out, red=None):
        self.check_out = self.out = out
        self.desktop, self.package, self.recipe = 'kubuntu-kde-wayland', 'deb', guest.CHECKS['next_login.one_putgd']
        self.red, self.broken = red, False
        self.now, self.number, self.saved, self.running = 100, 10, 3, {}
        self.second = self.hung = self.selector = False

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
        return dict(now=self.now, running=sorted(([n, at] for n, at in self.running.items()), key=lambda p: p[1]))

    def sign_out(self):
        stays = self.trouble == 'stays'
        self.running = {n: at for place, (n, at) in enumerate(self.running.items()) if stays or place == 1 and self.second}

    def sign_in(self):
        self.now += 5
        if self.trouble != 'stays':
            self.one()
        if self.trouble == 'twice':
            self.one()

    def sign_in_again(self):
        self.running = {}
        self.one()

    def ask(self, command, timeout=120, **more):
        if command == 'call':
            return dict(total=self.saved) if more['method'] == 'history.list' else dict(diagnostics=dict(loginSession=self.session))
        if command == 'freeze':
            self.hung = True
        return dict(processes=[dict(program='/usr/bin/putgd', appimage=None)] * len(self.running), selecting=self.selector, freeze=1,
                    comes_up=dict(trouble='no answer in 60 s') if self.hung else {}).get(command)

    def key(self, *names):
        assert names == ('ctrl', 'shift', '9')
        self.selector = self.trouble != 'no hotkey'

    def drag(self, box):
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


@pytest.mark.parametrize('number', range(2))
def test_each_deliberate_failure_is_noticed_where_it_belongs(tmp_path, number):
    with pytest.raises(guest.Failed, match=['2 of put.gd run', 'does not answer'][number]):
        next_login.one_putgd(Desktop(tmp_path, guest.CHECKS['next_login.one_putgd'].red[number]))
    found = proof.read(tmp_path)
    assert [p['shown_by'] for p in found['missed']] == SHOWN[number:number + 1]
    assert [p['shown_by'] for p in found['shown']] == SHOWN[:number]


@pytest.mark.parametrize('trouble, said', [('stays', 'the one from before the logout'), ('twice', '2 of put.gd run'),
                                           ('no hotkey', 'did not start a capture'), ('nothing kept', 'was not kept')])
def test_what_a_person_would_notice_fails(tmp_path, monkeypatch, trouble, said):
    monkeypatch.setattr(Desktop, 'trouble', trouble)
    with pytest.raises(guest.Failed, match=said):
        next_login.one_putgd(Desktop(tmp_path))


def test_where_the_login_holds_put_gd_the_other_check_counts(tmp_path, monkeypatch):
    monkeypatch.setattr(Desktop, 'session', dict(watched=True, id='c3'))
    with pytest.raises(CouldntRun, match='lifecycle.left_over'):
        next_login.one_putgd(Desktop(tmp_path))


def test_every_desktop_but_cinnamon_has_it():
    assert sorted({*guest.ASSETS} - {*next_login.ELSEWHERE}) == ['mint-cinnamon-x11']


def test_there_is_a_way_to_log_out_of_every_desktop():
    for desktop in guest.ASSETS:
        assert len([kind for kind in guest.LOG_OUT if kind in desktop]) == 1, desktop


def test_the_look_counts_put_gd_itself_and_not_its_helpers(tmp_path):
    started = []
    try:
        for name in ('putgd', 'putgd-ui'):
            shutil.copy(shutil.which('sleep'), tmp_path / name)
            started.append(subprocess.Popen([tmp_path / name, '20'], env={'PATH': os.environ['PATH']}))
        for _ in range(100):
            if os.readlink('/proc/%d/exe' % started[1].pid).endswith('putgd-ui'):
                break
            time.sleep(.01)
        seen = json.loads(subprocess.run(['sh', '-c', next_login.OURS], capture_output=True, text=True, check=True, timeout=20).stdout)
    finally:
        for one in started:
            one.kill()
            one.wait()
    numbers = [number for number, _ in seen['running']]
    assert started[0].pid in numbers and started[1].pid not in numbers
    assert all(at <= seen['now'] for _, at in seen['running'])
