"""The guest checks of the map: what counts as passed, failed and couldn't run, and what they are called."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import subprocess
from unittest import mock

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab import lab, multi_output_checks
from tools.lab.map_suite import feeds, guest, login, machine, proof, results, suite
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED, recipe_version, version
from tools.lab.map_suite.checks import lifecycle, updates

TAG = 'v26.1221.9027'


class FakeGuest(guest.Guest):
    """A guest without a machine: snapshots and pictures do nothing."""

    def __init__(self, out):
        super().__init__(out, {'desktop': 'ubuntu-gnome-wayland', 'package': 'deb', 'asset': 'x.deb'}, TAG, out, None)

    def go_back(self, name):
        self.at = name

    def frame(self, name):
        pass


def attempt(tmp_path, run, red=None, broken=False, needs=None):
    check = argparse.Namespace(name='some.check', run=run, red=red, needs=needs, timeout=5, lent=False, interactions=['cli.version'], checks=['some.check'], code='x@1')
    g = FakeGuest(tmp_path)
    return guest.every_break(g, check) if broken else guest.attempt(g, check)


def looked(g):
    g.keep('seen', {'version': 1})
    g.break_here()
    g.expect(not getattr(g, 'wrong', False), 'the version is wrong')
    return 'It has the version.'


def spoil(g):
    g.wrong = True


def test_a_busy_disk_may_take_five_minutes_to_save_a_guest(tmp_path, monkeypatch):
    class SlowDisk:
        def __init__(self, _path, timeout=5):
            self.timeout, self.said = timeout, saved

        def __enter__(self):
            return self

        def __exit__(self, *_):
            pass

        def execute(self, _name, arguments):
            if self.timeout < 300:
                raise TimeoutError('timed out')
            self.said.append(arguments['command-line'])
            return ''

    saved = []
    monkeypatch.setattr(lab, 'QMP', SlowDisk)
    guest.Guest.machine(FakeGuest(tmp_path), 'savevm clean')
    machine.monitor(tmp_path, 'savevm ready')
    assert saved == ['savevm clean', 'savevm ready']


def test_a_pass_needs_evidence(tmp_path):
    assert attempt(tmp_path, looked)['result'] == PASSED
    (tmp_path / 'other').mkdir()
    done = attempt(tmp_path / 'other', lambda g: 'Fine.')
    assert (done['result'], done['reason']) == (COULDNT_RUN, 'it left no evidence')


def test_only_a_virtual_machine_is_ever_logged_out(tmp_path):
    g = FakeGuest(tmp_path)
    said = []
    g.ssh = lambda script, **_: said.append(script) or ''
    done = attempt(tmp_path, lambda _: g.sign_out())
    assert (done['result'], done['reason']) == (COULDNT_RUN, 'only a virtual machine of the lab may be logged out or in')
    g.login_screen = 'systemctl restart gdm.service'
    (tmp_path / 'in').mkdir()
    done = attempt(tmp_path / 'in', lambda _: g.sign_in())
    assert (done['result'], done['reason']) == (COULDNT_RUN, 'only a virtual machine of the lab may be logged out or in')
    assert not said


@pytest.mark.parametrize('looks', [['41', '', '57'], ['41', '57', '57'], ['41', '41', '', '', '57']])
def test_a_desktop_that_signs_in_again_by_itself_is_no_logout(tmp_path, monkeypatch, looks):
    """Its session is gone for a moment, or too short for anybody to see, and back before the login screen's turn."""
    monkeypatch.setattr(guest.time, 'sleep', lambda seconds: None)
    g, looks, asked = FakeGuest(tmp_path), list(looks), []
    g.desktop, g.only_virtual, g.root = 'ubuntu-gnome-wayland', lambda: None, asked.append
    g.ssh = lambda script, **_: looks.pop(0) if 'pgrep' in script else ''
    done = attempt(tmp_path, lambda _: (g.sign_out(), g.sign_in()))
    assert (done['result'], done['reason']) == (COULDNT_RUN, 'the desktop signed in again before anybody asked it to')
    assert not asked and not looks


class Listing(FakeGuest):
    """A desktop whose systemd lists the start-up programs once. When nobody was connected for STAYS seconds the manager of the ended
    login goes, and with it every program that it had started: LEFT is a put.gd that wrongly outlived the logout."""
    stays = 15

    def __init__(self, out, monkeypatch, desktop='omarchy-hyprland-wayland', left=()):
        super().__init__(out)
        self.desktop, self.only_virtual, self.left = desktop, lambda: None, list(left)
        self.manager, self.shared, self.away, self.shells, self.found = 'old', False, [], ['41', ''], None
        monkeypatch.setattr(guest.time, 'sleep', self.sleep)

    def sleep(self, seconds):
        self.away.append(seconds)
        if seconds > self.stays and not self.shared:
            self.manager, self.left = 'new', []

    def ssh(self, script, **_):
        if 'pgrep' in script:
            return self.shells.pop(0) if self.shells else ''
        return self.manager + '\n' if script == guest.MANAGER else ''

    def ask(self, command, **more):
        assert command == 'processes'
        return list(self.left)

    def root(self, script, **_):
        self.found = (self.manager, list(self.left))        # what the next login meets

    def wait_for_desktop(self):
        pass


@pytest.mark.parametrize('desktop', ['omarchy-hyprland-wayland', 'nixos-hyprland-wayland'])
@pytest.mark.parametrize('stays, away', [(15, [20]), (30, [20, 40]), (50, [20, 40, 60])])
def test_nobody_is_connected_until_the_ended_login_is_gone(tmp_path, monkeypatch, desktop, stays, away):
    g = Listing(tmp_path, monkeypatch, desktop)
    g.stays = stays
    g.sign_out()
    assert (g.manager, g.away) == ('old', [3])      # a check looks now, before anything can end what is left
    g.sign_in()
    assert (g.found, g.away) == (('new', []), [3, *away])


def test_a_login_that_never_goes_away_shows_nothing_about_put_gd(tmp_path, monkeypatch):
    g = Listing(tmp_path, monkeypatch)
    g.stays = 1000
    g.sign_out()
    with pytest.raises(CouldntRun, match='did not go away'):
        g.sign_in()
    assert g.found is None


def test_a_put_gd_that_outlives_the_logout_is_seen_and_still_there_at_the_next_login(tmp_path, monkeypatch):
    g = Listing(tmp_path, monkeypatch, left=[{'pid': 7}])
    assert g.sign_in_again() == [{'pid': 7}]
    assert (g.found, g.away) == (('old', [{'pid': 7}]), [3])


def test_a_shared_connection_does_not_hold_the_ended_login(tmp_path, monkeypatch):
    g = Listing(tmp_path, monkeypatch)
    g.run, g.shared = tmp_path, True
    (tmp_path / 'ssh.sock').touch()
    monkeypatch.setattr(guest.lab, 'ssh_args', lambda run: ['ssh', 'guest'])

    def close(words, **_):
        assert words == ['ssh', 'guest', '-O', 'exit', '-S', str(tmp_path / 'ssh.sock')]
        g.shared = False
    monkeypatch.setattr(guest.lab, 'command', close)
    g.sign_in_again()
    assert g.found == ('new', [])


def test_on_other_desktops_nobody_waits_for_that(tmp_path, monkeypatch):
    g = Listing(tmp_path, monkeypatch, 'ubuntu-gnome-wayland')
    g.sign_in_again()
    assert (g.found, g.away) == (('old', []), [3])


def test_budgie_is_told_not_to_sign_in_again_before_it_logs_out(tmp_path):
    """The words as a shell takes them: the settings of the login screen first, and no logout where they can't be written."""
    bin, etc = tmp_path / 'bin', tmp_path / 'sddm.conf.d'
    for folder in (bin, etc):
        folder.mkdir()
    for name, body in (('sudo', 'shift; exec "$@"'), ('systemd-run', 'cat %s/* > %s/seen; echo "$*" >> %s/seen' % (etc, tmp_path, tmp_path))):
        (bin / name).write_text('#!/bin/sh\n%s\n' % body)
        (bin / name).chmod(0o755)
    leave = guest.LOG_OUT['budgie'][1].replace('/etc/sddm.conf.d', str(etc))
    run = lambda: subprocess.run(['sh', '-c', leave], env=dict(os.environ, PATH='%s:%s' % (bin, os.environ['PATH']))).returncode
    assert run() == 0
    assert (tmp_path / 'seen').read_text().splitlines() == ['[Autologin]', 'Relogin=false',
                                                            '--user --quiet --collect budgie-session-quit --logout --no-prompt --force']
    (tmp_path / 'seen').unlink()
    (bin / 'sudo').write_text('#!/bin/sh\nexit 1\n')
    assert run() and not (tmp_path / 'seen').exists()


class LoggedOut(FakeGuest):
    """A guest of which only put.gd's part of a logout is told: what still runs at each look, and what the next put.gd says."""
    looks, next_one = [[]], {'build': {}}

    def ask(self, command, **more):
        if command == 'remains' and more:
            assert more == {'as_root': True, 'everyone': True}      # nobody is logged in then
            self.asked = getattr(self, 'asked', 0) + 1
            return self.looks[min(self.asked, len(self.looks)) - 1]
        return {'processes': [{'pid': 7}], 'remains': [['putgd', 7]], 'comes_up': self.next_one,
                'call': {'diagnostics': {'loginSession': {}}, 'uncleanExit': {}}}.get(command)

    def sign_out(self):
        pass

    sign_in = sign_in_again = sign_out


@pytest.mark.parametrize('looks, next_one, result, reason', [
    ([[['.mount_put.gdab', 0], ['AppRun', 5]]] * 5 + [[]], {'build': {}}, PASSED, 'Logging out ended all 1 processes'),
    ([[], [['putgd', 9]]], {'build': {}}, FAILED, 'after the logout this still runs: putgd'),
    ([[['start.sh', 9]]], {'build': {}}, FAILED, 'after the logout this still runs: start.sh'),
    ([[]], {'trouble': 'no answer in 60 s'}, FAILED, 'the put.gd that the login started does not answer: no answer in 60 s'),
])
def test_a_logout_gives_time_to_end_and_looks_again(tmp_path, monkeypatch, looks, next_one, result, reason):
    now = [0]
    clock = argparse.Namespace(monotonic=lambda: now[0], sleep=lambda seconds: now.__setitem__(0, now[0] + seconds))
    monkeypatch.setattr(lifecycle, 'time', clock)
    monkeypatch.setattr(lifecycle, 'ready_to_use', lambda g: None)
    monkeypatch.setattr(lifecycle, 'start', lambda g: None)
    g = LoggedOut(tmp_path)
    g.looks, g.next_one = looks, next_one
    done = guest.attempt(g, guest.CHECKS['lifecycle.logout'])
    assert done['result'] == result and done['reason'].startswith(reason), done['reason']
    assert now[0] < 30


def test_a_putgd_that_never_answers_after_the_login_has_failed(tmp_path, monkeypatch):
    monkeypatch.setattr(lifecycle, 'ready_to_use', lambda g: None)
    monkeypatch.setattr(lifecycle, 'start', lambda g: None)
    keys = {'X-putgd-Managed': 'true', 'X-putgd-StartupId': 'a', 'Exec': '/bin/sh start.sh --background'}

    class Hanging(LoggedOut):
        def ask(self, command, **more):
            return {'entryKeys': keys, 'scriptKeys': keys} if command == 'launch_at_login' else super().ask(command, **more)

        def sign_in_again(self):
            return []
    g = Hanging(tmp_path)
    g.next_one = {'trouble': 'no answer in 60 s'}
    done = guest.attempt(g, guest.CHECKS['lifecycle.login'])
    assert (done['result'], done['reason']) == (FAILED, 'the put.gd that the login started does not answer: no answer in 60 s')


def test_every_deliberate_failure_must_be_noticed(tmp_path):
    def two_things(g):
        g.keep('seen', {})
        g.wrong = g.other = False
        g.break_here(spoil)
        g.expect(not g.wrong, 'the version is wrong')
        g.break_here(other)
        return 'It has the version.'

    def other(g):
        g.other = True
    done = attempt(tmp_path, two_things, (spoil, other), broken=True)
    assert done['result'] == PASSED and [b['result'] for b in done['breaks']] == [FAILED, PASSED]
    (tmp_path / 'again').mkdir()
    done = attempt(tmp_path / 'again', two_things, (spoil, spoil), broken=True)
    assert (done['result'], done['reason']) == (FAILED, 'the version is wrong; the version is wrong')


def test_a_red_run_fails_only_after_the_thing_was_broken(tmp_path):
    assert attempt(tmp_path, looked, spoil, broken=True)['result'] == FAILED

    def never_there(g):
        g.keep('seen', {})
        return 'Fine.'

    def early(g):
        g.expect(False, 'something else is wrong')
    for number, run in enumerate((never_there, early)):
        (tmp_path / str(number)).mkdir()
        assert attempt(tmp_path / str(number), run, spoil, broken=True)['result'] == COULDNT_RUN


def test_only_the_test_of_a_promise_notices_a_break(tmp_path, monkeypatch):
    def run(g):
        g.keep('seen', {})
        g.break_here()
        if g.gives:
            with contextlib.suppress(guest.Failed), proof.proves(g, 'some.check', 'the first thing works'):
                g.expect(False, 'the first thing is broken')
        g.expect(not g.trouble, 'something else did not come in time')
        g.all_noticed('the second break was noticed too')
    for number, (gives, trouble, result) in enumerate(((True, True, COULDNT_RUN), (True, False, FAILED), (False, True, FAILED))):
        monkeypatch.setattr(FakeGuest, 'gives', gives, raising=False)
        (tmp_path / str(number)).mkdir()
        monkeypatch.setattr(FakeGuest, 'trouble', trouble, raising=False)
        assert attempt(tmp_path / str(number), run, spoil, broken=True)['result'] == result


@pytest.mark.parametrize('trouble, result, missed', [(None, FAILED, ['one', 'two']), ('installed', COULDNT_RUN, ['one']), ('silent', COULDNT_RUN, ['one'])])
def test_a_failure_with_several_obstacles_counts_only_what_it_broke(tmp_path, monkeypatch, trouble, result, missed):
    """At the second obstacle put.gd itself goes wrong before anything was broken there: that is no deliberate miss."""
    def says_nothing(g):
        g.shown = ''

    def pressed(g):
        second = g.obstacle == 'two' and trouble
        g.file = 'new' if second == 'installed' else 'old'
        g.shown = '' if second == 'silent' else 'the reason is told'
        return dict(error=dict(message='the reason is told'), restartRequired=False)

    def run(g):
        g.silent, g.file = {}, 'old'
        for g.obstacle in ('one', 'two'):
            updates.refused(g, g.obstacle, g.obstacle, 'code', 'reason', None)
        g.all_noticed('Settings gave no reason')
    ticks = iter(range(0, 10000, 10))
    for name, new in dict(says_nothing=says_nothing, pressed=pressed, image=lambda g: (g.file,), updates_page=lambda g: None, checksums=lambda g: {'x.deb': 'new'},
                          backups=lambda g: ['put.gd.AppImage'], time=argparse.Namespace(monotonic=lambda: next(ticks), sleep=lambda _: None)).items():
        monkeypatch.setattr(updates, name, new)
    g = FakeGuest(tmp_path)
    g.read = lambda name: g.shown
    g.artifact = lambda: Path('x.deb')
    g.ask = lambda command, **_: [] if command == 'requests' else dict(code='code', message='the reason is told')
    check = argparse.Namespace(name='update.refusals', run=run, red=says_nothing, needs=None, timeout=5, lent=False, interactions=[], checks=['update.refusals'], code='x@1')
    done = guest.every_break(g, check)
    assert done['result'] == result, done['reason']
    assert [m['shown_by'].rpartition(' ')[2] for m in proof.read(tmp_path / done['evidence'])['missed']] == missed


@pytest.mark.parametrize('error', [CouldntRun('no network'), lab.LabError('ssh failed'), OSError('gone'), KeyError('Exec')])
def test_trouble_in_the_lab_is_never_a_failure_of_the_app(tmp_path, error):
    def run(g):
        raise error
    assert attempt(tmp_path, run)['result'] == COULDNT_RUN


def test_a_build_the_check_does_not_fit_is_not_run(tmp_path):
    done = attempt(tmp_path, looked, needs=lambda tag: 'needs a nightly')
    assert (done['result'], done['reason']) == (COULDNT_RUN, 'needs a nightly')


def test_every_check_is_one_of_the_map_and_can_be_broken():
    found = [c for d in guest.ASSETS for p in guest.ASSETS[d] for c in guest.choose('*', d, p)]
    keys = {row['key'] for row in json.loads((guest.ROOT / 'tools/lab/surface_map/release/checks.json').read_text())['checks']}
    assert found and all(c.red for c in found)
    assert {k for c in found for k in c.checks} <= keys and all(c.checks or c.interactions for c in found)
    model = json.loads((guest.ROOT / 'tools/lab/surface_map/model.json').read_text())
    assert {i for c in found for i in c.interactions} <= {i['id'] for i in model['interactions']}


def test_a_result_names_the_version_of_its_check_and_the_actions_it_shows(tmp_path, monkeypatch):
    source = guest.ROOT / 'tools/lab/map_suite/checks/packages.py'
    blob = subprocess.run(['git', 'hash-object', str(source)], capture_output=True, text=True, check=True).stdout.strip()
    guest.choose('*', 'ubuntu-gnome-wayland', 'deb')
    assert guest.CHECKS['package.identity'].code == 'tools/lab/map_suite/checks/packages.py@' + blob
    monkeypatch.setattr(guest, 'CHECKS', {})
    guest.guest_check('some.check', packages=['deb'], interactions=('cli.version',))(looked)
    assert guest.CHECKS['some.check'].interactions == ['cli.version']
    done = attempt(tmp_path, looked)
    assert (done['code'], done['interactions'], done['checks']) == ('x@1', ['cli.version'], ['some.check'])


def test_the_debian_guest_gets_the_package_that_the_installer_picks_there(tmp_path):
    release = tmp_path / 'os-release'
    release.write_text('ID=debian\nVERSION_ID="13"\nVERSION_CODENAME=trixie\n')
    picked = {kind: suite.asset_name(kind, release, tmp_path / 'ostree') for kind in guest.ASSETS['debian-kde-wayland']}
    assert guest.ASSETS['debian-kde-wayland'] == picked and set(picked) == {'deb', 'appimage'}


def test_a_key_typed_on_the_nixos_console_arrives_as_it_is(monkeypatch, tmp_path):
    typed = []

    class Console:
        def __init__(self, *_, **__):
            self.held = set()

        def __enter__(self):
            return self

        def __exit__(self, *_):
            pass

        def execute(self, _, arguments):
            for event in arguments['events']:
                key, down = event['data']['key']['data'], event['data']['down']
                (self.held.add if down else self.held.discard)(key)
                if down and key != 'shift' and 'ctrl' not in self.held:
                    typed.append(({v: k for k, v in login.SHIFTED.items()}.get(key) or key.upper()) if 'shift' in self.held
                                 else {v: k for k, v in login.PLAIN.items()}.get(key, key))
    monkeypatch.setattr(login.lab, 'QMP', Console)
    monkeypatch.setattr(login.time, 'sleep', lambda _: None)
    login.on_console(tmp_path, 'ssh-ed25519 AAAAC3Nz+a/B')
    lines = ''.join(typed).split('\n')
    assert lines[0] == 'lab'
    assert lines[2] == "printf '\\nssh-ed25519 AAAAC3Nz+a/B\\n' | sudo tee -a /etc/ssh/authorized_keys.d/lab; exit"


@pytest.mark.parametrize('desktop, first', [('aurora-kde-wayland', 120), ('kubuntu-kde-wayland', 40), ('nixos-hyprland-wayland', 40), ('omarchy-hyprland-wayland', 40)])
@pytest.mark.parametrize('refused', [False, True])
def test_the_login_key_waits_for_the_desktop_and_a_picture_shows_what_was_there(monkeypatch, tmp_path, desktop, first, refused):
    done = []

    class Ended:
        def wait(self, seconds):
            done.append(seconds)
            return done.count(30) == 2

        def set(self):
            pass

    def picture(run, name):
        done.append((run, name))
        if refused:
            raise lab.LabError('no picture')
    (tmp_path / 'qmp.sock').touch()
    (tmp_path / 'login.pub').write_text('ssh-ed25519 AAAA map-suite')
    monkeypatch.setattr(login, 'threading', argparse.Namespace(Event=Ended, Thread=login.threading.Thread))
    monkeypatch.setattr(login.lab, 'screenshot', picture)
    for name in ('write', 'on_console'):
        monkeypatch.setattr(login, name, lambda *_: done.append('typed'))
    with login.typed_in(tmp_path, desktop, tmp_path / 'login'):
        pass
    assert done == [first, (tmp_path, 'before-typing'), 'typed', 30, 'typed', 30]


def test_a_result_of_the_update_servers_names_no_desktop(tmp_path):
    (tmp_path / 'run.json').write_text(json.dumps(dict(tag=TAG, commit='0dddb5d091ae', mode='guest', red=False)))
    (tmp_path / 'results.json').write_text(json.dumps({'results': [dict(
        recipe='update.feeds-agree', checks=['update.feeds-agree'], interactions=[], result=PASSED, reason='All agree.', at='2026-12-22T00:00:00Z')]}))
    row, = results.rows(tmp_path)
    assert row['key'] == 'update.feeds-agree' and not {'desktop', 'package', 'interactions'} & set(row)


def test_the_update_servers_check_leaves_no_folder_without_its_release(tmp_path, monkeypatch):
    def unreachable(*_):
        raise CouldntRun('GitHub does not answer')
    monkeypatch.setattr(feeds, 'published', unreachable)
    monkeypatch.setattr(feeds, 'BASE', tmp_path)
    assert feeds.main([TAG]) == 75 and not list(tmp_path.iterdir())


def test_the_update_servers_check_names_its_version(tmp_path, monkeypatch, capsys):
    for name, value in dict(BASE=tmp_path, published=lambda *_: (None, '0dddb5d091ae'), check=lambda servers: {}).items():
        monkeypatch.setattr(feeds, name, value)
    assert feeds.main([TAG]) == 0
    done, = json.loads(next(tmp_path.glob('runs/*/results.json')).read_text())['results']
    assert (done['result'], done['code']) == (PASSED, version(feeds.__file__))


def test_a_result_of_a_two_monitor_guest_has_the_version_that_ran(tmp_path, monkeypatch, capsys):
    (tmp_path / 'guest.json').write_text(json.dumps(dict(desktop='kubuntu-kde-wayland', profile='kubuntu', package='deb')))

    def driver(command, env=None, **_):
        assert bool(env.get(multi_output_checks.proof.OLDER)) == args.older and env['PUTGD_PROBE_WALK_SECONDS'] == '25'
        folder = Path(command[command.index('--out') + 1])
        folder.mkdir()
        row = dict(recipe='monitors.menus', functional='passed', at='2026-12-22T00:00:00Z')
        (folder / 'receipt.json').write_text(json.dumps(dict(interactions=[row])))
        (folder / 'coverage.json').write_text(json.dumps(dict(entries=[row])))
        (folder / 'menu.png').write_bytes(b'x')
        Path(str(folder) + '-proof.json').write_text(json.dumps(dict(shown=[dict(name='two.menus', shown_by='the menu is there', file='menu.png')], missed=[])))
    made_by = dict(commit='a' * 40, changed=[], files='b' * 64)
    monkeypatch.setattr(multi_output_checks.subprocess, 'run', driver)
    monkeypatch.setattr(multi_output_checks.source, 'now', lambda: made_by)
    monkeypatch.setattr(multi_output_checks.results, 'verdict', lambda *_: (PASSED, 'Fine.'))
    monkeypatch.setattr(multi_output_checks.results, 'write', lambda *_: [])
    args = argparse.Namespace(recipes='monitors.menus', red=False, older=False, catalog='c', build='b')
    assert multi_output_checks.check(args, 'run', tmp_path) == 0
    args.older = True
    assert multi_output_checks.check(args, 'run', tmp_path) == 1, 'an older picture must be refused'
    ran = recipe_version('monitors.menus')
    monkeypatch.setattr(multi_output_checks.api, 'recipe_version', lambda name: 'a newer one')
    multi_output_checks.collect(argparse.Namespace(recipes='monitors', issue=[], build='b', tag=TAG, output='x'), [tmp_path])
    done, = json.loads((tmp_path / 'results/results.json').read_text())['results']
    assert (done['code'], done['source']) == (ran, made_by)
    monkeypatch.setenv('PUTGD_MAP_KEPT', str(tmp_path / 'kept'))
    row = next(results.rows(tmp_path / 'results'))
    assert [(p['name'], len(p['sha256'])) for p in row['proof']] == [('two.menus', 64)]
    assert len(json.loads((tmp_path / 'results-red/results.json').read_text())['results']) == 1


def test_a_two_monitor_guest_keeps_the_failure_before_a_pass(tmp_path, monkeypatch, capsys):
    (tmp_path / 'guest.json').write_text(json.dumps(dict(desktop='kubuntu-kde-wayland', package='deb')))
    for number in range(3):
        folder = tmp_path / ('monitors.menus-%d' % number)
        folder.mkdir()
        (folder / 'receipt.json').write_text(json.dumps(dict(interactions=[dict(recipe='monitors.menus', at='2026-12-22T0%d:00:00Z' % number)])))
    monkeypatch.setattr(multi_output_checks.results, 'verdict', lambda out, *_: (FAILED, 'Gone.') if out.name.endswith('0') else (PASSED, 'Fine.'))
    args = argparse.Namespace(recipes='monitors', issue=[], build='0a1b2c3d4e5f', tag=TAG, output=tmp_path / '2026-12-22-x.json')
    multi_output_checks.collect(args, [tmp_path])
    rows = {(r['result'], r['at'], tuple(r.get('failedAt', ()))) for r in json.loads(args.output.read_text())['checks']}
    first = '2026-12-22T00:00:00Z'
    assert rows == {('failed', first, ()), ('passed', '2026-12-22T02:00:00Z', (first,))}


def test_root_in_a_guest_that_allows_only_dnf(monkeypatch, tmp_path):
    """Fedora's image lets its account run only dnf as root, so its checks had no mouse of their own."""
    tools = tmp_path / 'tools'
    tools.mkdir()
    calls, installed = tmp_path / 'calls', tmp_path / 'installed'
    programs = {
        'sudo': f'echo "$*" >> {calls}; [ "$1 $2" = "-n dnf" ] || {{ echo "sudo: a password is required" >&2; exit 1; }}; shift 2; AS_ROOT=yes exec dnf "$@"',
        'rpm': f'case "$*" in *--qf*) printf 5.4.1.0-1.fc44 ;; *) [ -e {installed} ] ;; esac',
        # As dnf 5.4.1: with the plugin, the actions beside the plugin's own settings run, and nothing of the rest of our script is read.
        'dnf': f"""cat > /dev/null
case "$*" in
"install -y libdnf5-plugin-actions-5.4.1.0-1.fc44") touch {installed} ;;
--setopt=pluginconfpath=*" --version") [ -e {installed} ] || exit 0
 d=${{1#*=*=}}; grep -q "name = actions" "$d/actions.conf" && sed -n "s/^post_base_setup:::://p" "$d"/actions.d/*.actions | sh ;;
*) exit 2 ;;
esac"""}
    for name, text in programs.items():
        (tools / name).write_text('#!/bin/sh\n' + text + '\n')
        (tools / name).chmod(0o755)
    monkeypatch.setenv('PATH', f'{tools}:/usr/bin:/bin')
    monkeypatch.setenv('TMPDIR', str(tmp_path))
    monkeypatch.setattr(guest.lab, 'state', lambda _: {'profile': 'fedora-gnome-wayland'})
    monkeypatch.setattr(guest.lab, 'ssh_args', lambda _: [])
    g = FakeGuest(tmp_path)
    g.job, g.password = argparse.Namespace(check=lambda: None), False

    assert g.root("printf '%s ' \"$AS_ROOT\" 100%; echo it\\'s") == "yes 100% it's\n"
    assert g.root('echo no such module; exit 3', check=False) == (3, 'no such module\n')
    with pytest.raises(CouldntRun, match='no such module'):
        g.root('echo no such module; exit 3')
    assert calls.read_text().count('install') == 1
    assert not list(tmp_path.glob('tmp.*'))
    (tools / 'sudo').write_text('#!/bin/sh\necho "sudo: a password is required" >&2; exit 1\n')
    with pytest.raises(CouldntRun, match='a password is required'):
        g.root('true')


def test_the_driver_takes_every_package_that_a_guest_can_have():
    from tools.lab.surface_driver import run
    kinds = {kind for files in guest.ASSETS.values() for kind in files}
    assert 'arch' in kinds and kinds <= set(next(a for a in run.parser()._actions if a.dest == 'package').choices)


@pytest.mark.parametrize('desktop, asks', [('aurora-kde-wayland', True), ('kubuntu-kde-wayland', True), ('omarchy-hyprland-wayland', False)])
def test_plasmas_request_for_a_donation_is_gone_before_a_check_reads_the_screen(monkeypatch, desktop, asks):
    """It stays on the screen in December, and it lay over what Settings says of an installed update."""
    ran, g = [], mock.MagicMock(desktop=desktop, package_manager='dnf', row={'package': 'appimage'}, run='r')
    monkeypatch.setattr(guest.lab, 'guest_session', lambda run, script, **_: ran.append((run, script)))
    guest.clean(g)
    assert ran == ([('r', guest.NO_DONATION)] if asks else [])
