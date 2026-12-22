"""The guest checks of the map: what counts as passed, failed and couldn't run, and what they are called."""
import argparse
import json
import subprocess

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab import lab
from tools.lab.map_suite import feeds, guest, results
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED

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
    check = argparse.Namespace(name='some.check', run=run, red=red, needs=needs, timeout=5, interactions=['cli.version'], code='x@1')
    return guest.attempt(FakeGuest(tmp_path), check, broken)


def looked(g):
    g.keep('seen', {'version': 1})
    g.break_here()
    g.expect(not getattr(g, 'wrong', False), 'the version is wrong')
    return 'It has the version.'


def spoil(g):
    g.wrong = True


def test_a_pass_needs_evidence(tmp_path):
    assert attempt(tmp_path, looked)['result'] == PASSED
    (tmp_path / 'other').mkdir()
    done = attempt(tmp_path / 'other', lambda g: 'Fine.')
    assert (done['result'], done['reason']) == (COULDNT_RUN, 'it left no evidence')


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
    assert {c.name for c in found} <= keys
    model = json.loads((guest.ROOT / 'tools/lab/surface_map/model.json').read_text())
    assert {i for c in found for i in c.interactions} <= {i['id'] for i in model['interactions']}


def test_a_result_names_the_version_of_its_check_and_the_actions_it_shows(tmp_path):
    source = guest.ROOT / 'tools/lab/map_suite/checks/packages.py'
    blob = subprocess.run(['git', 'hash-object', str(source)], capture_output=True, text=True, check=True).stdout.strip()
    guest.choose('*', 'ubuntu-gnome-wayland', 'deb')
    assert guest.CHECKS['package.identity'].code == 'tools/lab/map_suite/checks/packages.py@' + blob
    done = attempt(tmp_path, looked)
    assert (done['code'], done['interactions'], done['checks']) == ('x@1', ['cli.version'], ['some.check'])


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
