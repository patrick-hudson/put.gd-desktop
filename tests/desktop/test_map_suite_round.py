"""Rounds of the map suite: what runs first, when nothing may run, and what a break or a busy machine costs."""
import argparse
import contextlib
import datetime as dt
import io
import json
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import round as rounds, suite  # noqa: E402
from tools.lab.surface_map import automated, evidence_results, proven  # noqa: E402
from tests.desktop.test_map_suite_proof import ACTION, DIGEST, FAULT, LOOK, PICTURE, run  # noqa: E402

TAG = 'v26.1222.9030-nightly'


def row(recipe, result, at, build='v26.1220.8990-nightly', **more):
    return dict(recipe=recipe, result=result, at=at, build=build, desktop='kubuntu-kde-wayland', package='appimage', **{'placement': 'physical', **more})


class Order(unittest.TestCase):
    def test_what_has_no_pass_on_this_build_runs_and_the_oldest_comes_first(self):
        source, other = dict(commit='a' * 40), dict(commit='b' * 40)
        rows = [row('old', 'passed', '2026-12-01T00:00:00Z'), row('older', 'failed', '2026-11-01T00:00:00Z'), row('fresh', 'passed', '2026-12-21T00:00:00Z'),
                row('blocked', 'couldnt-run', '2026-12-20T00:00:00Z'), row('failed-here', 'failed', '2026-12-22T00:00:00Z', TAG),
                row('here', 'passed', '2026-12-22T00:00:00Z', TAG), row('unproven', 'passed', '2026-12-22T01:00:00Z', TAG, source=source),
                row('unproven', 'failed', '2026-12-22T02:00:00Z', TAG, source=other, red=True), row('proven', 'passed', '2026-12-22T00:00:00Z', TAG, source=source),
                row('proven', 'failed', '2026-12-22T00:00:00Z', TAG, source=source, red=True),
                row('new', 'failed', '2026-12-21T00:00:00Z', red=True), row('new', 'passed', '2026-12-21T00:00:00Z', TAG, scale=125),
                dict(row('new', 'passed', '2026-12-21T00:00:00Z', TAG), desktop='debian-kde-wayland'), dict(row('new', 'passed', '2026-12-21T00:00:00Z', TAG), package='deb')]
        rows.append(row('new', 'passed', '2026-12-21T00:00:00Z', TAG, placement='guest'))
        names = ['fresh', 'old', 'here', 'new', 'older', 'blocked', 'failed-here', 'unproven', 'proven', 'never']
        recipes = {name: dict(breaks=name in ('unproven', 'proven')) for name in names}
        self.assertEqual(rounds.wanted(recipes, rows, 'kubuntu-kde-wayland', TAG),
                         ([('new', False), ('never', False), ('older', False), ('old', False), ('blocked', True), ('fresh', False), ('unproven', False)], ['failed-here']))

    def test_nobody_repeats_until_green(self):
        failed, passed = row('a', 'failed', '2026-12-22T01:00:00Z', TAG), row('a', 'passed', '2026-12-22T02:00:00Z', TAG)
        ours = dict(recipe='a', desktop='kubuntu-kde-wayland', build=TAG, at=failed['at'], ours='the lab', by='x')
        cannot = [row('a', 'couldnt-run', '2026-12-22T0%d:00:00Z' % at, TAG, key=key) for at in (3, 4) for key in 'xy']

        def wanted(*rows, agreements=()):
            run, look = rounds.wanted({'a': dict(breaks=False)}, rows, 'kubuntu-kde-wayland', TAG, agreements)
            return bool(run), look
        for rows in ([failed], [failed, passed], [failed, dict(passed, at='2026-12-22T00:00:00Z')]):
            self.assertEqual(wanted(*rows), (False, ['a']))
        self.assertEqual(wanted(failed, agreements=[ours]), (True, []), 'it was ours, so it may run again')
        self.assertEqual(wanted(dict(failed, at='2026-12-22T01:00:01Z'), agreements=[ours]), (False, ['a']))
        self.assertEqual(wanted(dict(failed, issue=7), agreements=[dict(FAULT, recipe='a')]), (False, []), 'everybody knows what it is')
        self.assertEqual(wanted(dict(failed, build='v26.1220.1-nightly')), (True, []), 'on the next build it runs anyway')
        self.assertEqual(wanted(*cannot[:2]), (True, []), 'one try with two names')
        self.assertEqual(wanted(*cannot), (False, ['a']))
        self.assertEqual(wanted(*cannot, passed), (False, []))
        self.assertEqual(wanted(*cannot, agreements=[dict(ours, at=cannot[-1]['at'])]), (True, []))


class Tier1(unittest.TestCase):
    def ask(self, at, active='inactive', ended=None, loaded='loaded'):
        args = argparse.Namespace(state=Path('/nowhere'), at=dt.datetime.fromisoformat(at), ssh_key=None, known_hosts=None)
        round_ = rounds.Round(args)
        stamp = '@%d' % dt.datetime.fromisoformat(ended).timestamp() if ended else ''
        shown = 'LoadState=%s\nActiveState=%s\nExecMainExitTimestamp=%s\n' % (loaded, active, stamp)
        with mock.patch.object(round_, 'ask', return_value=shown.encode()):
            return round_.tier1(), round_.seconds_left()

    def test_only_its_real_end_frees_the_desktops(self):
        yesterday = '2026-12-21T14:00:00+00:00'
        self.assertIsNone(self.ask('2026-12-22T11:00:00+00:00', ended=yesterday)[0])
        for at in ('2026-12-22T11:50:00+00:00', '2026-12-22T12:29:00+00:00', '2026-12-22T17:00:00+00:00', '2026-12-22T23:00:00+00:00'):
            self.assertIn('until Tier 1 has ended', self.ask(at, ended=yesterday)[0])
        # A run started by hand in the morning is not the day's run.
        self.assertIn('until Tier 1', self.ask('2026-12-22T11:50:00+00:00', ended='2026-12-22T06:33:00+00:00')[0])
        for state in ('inactive', 'failed'):
            self.assertIsNone(self.ask('2026-12-22T12:31:00+00:00', state, '2026-12-22T12:30:03+00:00')[0])
        for state in ('activating', 'active', 'deactivating'):
            self.assertEqual(self.ask('2026-12-22T05:00:00+00:00', state, yesterday)[0], 'Tier 1 is running')
        self.assertIn("can't be seen", self.ask('2026-12-22T05:00:00+00:00', loaded='not-found')[0])

    def test_a_round_ends_before_the_window(self):
        self.assertAlmostEqual(self.ask('2026-12-22T11:00:00+00:00')[1], 45 * 60 - rounds.STOPPING, delta=2)
        self.assertAlmostEqual(self.ask('2026-12-22T12:45:00+00:00')[1], 23 * 3600 - rounds.STOPPING, delta=2)


class Machines(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.state = Path(folder.name)
        self.downloads = 0
        self.agreed = [FAULT, dict(FAULT, recipe='destinations.add_credentials')]
        self.round = rounds.Round(argparse.Namespace(state=self.state, at=None, ssh_key='/x/key', known_hosts='/x/MACHINE', machines=['k72', 'd69'],
                                                     now=False, days=7, hours=3, wait=30, recipes='*'))

    def finish(self, **outcomes):
        round_ = dict(id='20261222T040000Z', started='2026-12-22T04:00:00+00:00', tag=TAG, closed=False, machines=outcomes)
        self.round.close(round_)
        return rounds.summary(round_)

    def test_the_second_round_without_a_result_switches_a_machine_off_once(self):
        busy, ran = dict(outcome='skipped', reason='in use'), dict(outcome='time', reason=None, left_behind=[],
                                                                    results=[dict(recipe='a', result='failed', reason='x', seconds=3)])
        self.assertNotIn('switched off', self.finish(k72=dict(busy), d69=dict(busy)))
        self.assertNotIn('switched off', self.finish(k72=dict(outcome='interrupted', reason='Tier 1'), d69=ran))
        text = self.finish(k72=dict(busy), d69=dict(busy))
        self.assertEqual(text.count('switched off'), 1)
        with mock.patch.object(rounds.subprocess, 'run', return_value=types.SimpleNamespace(stdout='c\n')):
            self.assertEqual(list(self.round.current('v26.1223.1-nightly')['machines']), ['d69'])

    def test_a_machine_that_is_off_costs_only_itself(self):
        round_ = dict(id='20261222T040000Z', started='2026-12-22T04:00:00+00:00', tag=TAG, driver='c', closed=False, machines={})
        gone = subprocess.CalledProcessError(255, 'ssh', stderr=b'ssh: No route to host\n')
        with mock.patch.object(self.round, 'prepare', side_effect=gone), mock.patch.object(rounds, 'say'):
            self.round.machine('k72', round_, None, {})
        self.assertEqual(round_['machines']['k72']['outcome'], 'skipped')
        self.assertIn('No route to host', round_['machines']['k72']['reason'])

    def test_ssh_uses_only_the_given_key_and_pin_and_keeps_their_paths_out_of_the_log(self):
        self.round.here = None   # on a builder the test would otherwise ask for this machine, which needs no ssh
        self.round.args.ssh_key, self.round.args.known_hosts = '/private/key', '/private/MACHINE-pins'
        command = ' '.join(self.round.command('k72', 'true'))
        for option in ('-i /private/key ', 'BatchMode=yes', 'IdentitiesOnly=yes', 'StrictHostKeyChecking=yes', 'UpdateHostKeys=no',
                       'ForwardAgent=no', 'AddKeysToAgent=no', 'UserKnownHostsFile=/private/k72-pins'):
            self.assertIn(option, command)
        said = self.round.plain('k72', 'Offending key in /private/k72-pins:3; /private/key refused')
        self.assertNotIn('/private', said)

    def test_no_ssh_can_ever_ask_for_a_password(self):
        with mock.patch.dict(os.environ, SSH_ASKPASS='/usr/bin/ask', SSH_ASKPASS_REQUIRE='force'), mock.patch('sys.stdout'):
            rounds.main(['--state', str(self.state), 'status'])
            self.assertEqual((os.environ['SSH_ASKPASS_REQUIRE'], os.environ.get('SSH_ASKPASS')), ('never', None))
        (self.state / 'evidence_deploy_key').touch()
        self.round.here = None   # as from the workstation; a builder reaches itself without ssh
        self.round.args.ssh_key, self.round.args.known_hosts = '/private/key', '/private/MACHINE-pins'
        with mock.patch.object(rounds, 'DEPLOY', self.state):
            calls = [rounds.deploy_environment(self.state)['GIT_SSH_COMMAND'], *(' '.join(self.round.command(m, 'true')) for m in rounds.MACHINES)]
        for call in calls:
            for option in ('-F /dev/null', '-i /', 'IdentitiesOnly=yes', 'BatchMode=yes', 'StrictHostKeyChecking=yes', 'UserKnownHostsFile=/',
                           'ConnectTimeout='):
                self.assertIn(option, call)
        # Nothing else in the round builds an ssh call, or copies in another way.
        source = Path(rounds.__file__).read_text(encoding='utf-8')
        self.assertEqual(len(re.findall(r"\['ssh'", source)), 2)
        self.assertNotRegex(source, r"'(scp|sftp|rsync)'")

    def test_a_broken_round_goes_on_until_a_newer_nightly_unless_results_are_still_out(self):
        kept = dict(id='20261222T040000Z', started='2026-12-22T04:00:00+00:00', tag=TAG, closed=False,
                    machines={'k72': dict(outcome='interrupted', reason='x', results=[], left_behind=[])})
        def current(tag):
            (self.state / 'round.json').write_text(json.dumps(kept))
            with mock.patch('sys.stdout', io.StringIO()):
                return self.round.current(tag)['tag']
        self.assertEqual(current(TAG), TAG)
        self.assertEqual(current('v26.1223.1-nightly'), 'v26.1223.1-nightly')
        kept['machines']['k72'] = None
        self.assertEqual(current('v26.1223.1-nightly'), TAG)

    def test_an_older_round_is_carried_on_with_its_own_catalog_or_ends(self):
        newer = 'v26.1223.1-nightly'
        for own, ran, used in ((Path('/old'), TAG, Path('/old')), (None, newer, Path('/new'))):
            (self.state / 'round.json').write_text(json.dumps(dict(
                id='20261222T040000Z', started='2026-12-22T04:00:00+00:00', tag=TAG, driver='c', closed=False, machines={'k72': None})))
            there = {TAG: own, newer: Path('/new')}
            with mock.patch.multiple(self.round, newest=lambda: (newer, Path('/new')), tier1=lambda: None, known_results=lambda: None,
                                     catalog=there.get, seconds_left=lambda: 9999), \
                    mock.patch.object(self.round, 'machine', side_effect=lambda host, round_, catalog, _: (
                        seen.append((round_['tag'], catalog)), round_['machines'].update({host: dict(outcome='finished', reason=None)}))), \
                    mock.patch('sys.stdout', io.StringIO()) as said:
                seen = []
                self.round.args.machines, self.round.args.now, self.round.args.tag = ['k72'], False, None
                self.round.run()
            self.assertEqual(seen, [(ran, used)])
            self.assertEqual('no longer here' in said.getvalue(), own is None)

    def results(self, **files):
        (self.state / 'results').mkdir(exist_ok=True)
        good = dict(row('review.trim', 'failed', '2026-12-21T04:00:00Z', TAG), placement='physical', commit='0a1b2c3d4e5f', sentence='x', issue=7)
        good['interactions'] = [json.loads((ROOT / 'tools/lab/surface_map/model.json').read_text())['interactions'][0]['id']]
        for name, change in files.items():
            (self.state / 'results' / ('2026-12-22-round-%s-x.json' % name)).write_text(
                json.dumps(dict(schemaVersion=2, campaign='x', checks=[{k: v for k, v in dict(good, **change).items() if v is not None}])))

    def publish(self, really, code=0, scan=0, refuses=None, tag=TAG):
        """What evidence.py is asked to do with files that went through the real checks, and the answer."""
        (self.state / 'kept').mkdir(exist_ok=True)
        (self.state / 'kept' / (DIGEST + '.png')).write_bytes(PICTURE)
        (self.state / 'agreed.json').write_text(json.dumps(self.agreed))
        gitleaks = self.state / 'gitleaks'
        gitleaks.write_text('#!/bin/sh\nexit %d\n' % scan)
        gitleaks.chmod(0o755)
        real, asked = subprocess.run, []
        def run(command, *args, **kwargs):
            if str(command[0]) == str(gitleaks) or '-c' in command:   # the scan, and the nightly's reader
                return real(command, *args, **kwargs)
            self.assertIn('publish', command)   # nothing else may start, least of all a real redraw of the map
            asked.append((sorted(p.name for p in Path(command[3]).glob('2*.json')), '--dry-run' in command))
            asked[-1][0].extend(r['recipe'] for p in Path(command[3]).glob('2*.json') for r in json.loads(p.read_text())['checks'] if refuses)
            return types.SimpleNamespace(returncode=code)
        def nightly(tag, _):
            """This checkout, or the code of a nightly that refuses a file with the word REFUSES in it."""
            self.downloads += 1
            if not refuses:
                return ROOT
            package = self.state / 'nightly/tools/lab/surface_map'
            package.mkdir(parents=True, exist_ok=True)
            (package / 'automated.py').write_text('class ResultError(ValueError):\n    pass\n')
            (package / 'evidence_results.py').write_text(
                'from tools.lab.surface_map import automated\ndef parse(data):\n    if %r in data:\n'
                "        raise automated.ResultError('holds private text')\n    return [1]\n" % refuses.encode())
            return self.state / 'nightly'
        with mock.patch.object(rounds, 'code_of', nightly), mock.patch.object(rounds, 'newest_nightly', return_value=tag), \
                mock.patch('tools.lab.surface_map.evidence_results.subprocess.run', run), mock.patch.object(rounds, 'DEPLOY', ROOT / 'none'), \
                mock.patch.object(rounds, 'scanner', return_value=gitleaks), mock.patch.dict(os.environ), \
                mock.patch.object(proven, 'AGREED', self.state / 'agreed.json'), \
                mock.patch.object(automated, 'claims', lambda: {'review.trim': {ACTION}}), \
                mock.patch('sys.stdout'):
            return (*rounds.publish(self.state, really), asked)

    def test_a_batch_is_published_once_and_kept_when_the_network_fails(self):
        self.results(**{'010000': {}, '040000': {}})
        (self.state / 'round.json').write_text(json.dumps(dict(id='20261222T040000Z', started='2026-12-22T04:00:00+00:00', closed=False)))
        first = ['2026-12-22-round-010000-x.json']   # the round of 04:00 goes on
        self.assertEqual(self.publish(False)[2], [(first, True)])
        self.assertEqual(self.publish(True, code=1)[0], 1)
        self.assertEqual(self.publish(True)[2], [(first, False)])
        self.assertEqual(self.publish(True), (0, 'Nothing new to publish.', []))

    def test_one_private_name_stops_the_batch_and_all_later_ones(self):
        self.results(**{'010000': {}, '020000': dict(sentence='the file is on lab-host-7 at 192.0.2.17')})
        code, text, asked = self.publish(True)
        self.assertEqual((code, asked), (rounds.REFUSED, []))
        self.assertIn('PUBLISHING IS NOW SWITCHED OFF', text)
        (self.state / 'results/2026-12-22-round-020000-x.json').unlink()
        self.assertEqual(self.publish(True)[0], rounds.REFUSED)
        (self.state / 'publishing-off').unlink()
        self.assertEqual(self.publish(True)[0], 0)

    def test_a_possible_secret_stops_it_and_a_scan_that_fails_only_waits(self):
        self.results(**{'010000': {}})
        self.assertEqual(self.publish(True, scan=1)[::2], (1, []))
        self.assertFalse((self.state / 'publishing-off').exists())
        self.assertEqual(self.publish(True, scan=rounds.FOUND)[::2], (rounds.REFUSED, []))
        self.assertTrue((self.state / 'publishing-off').exists())

    def test_a_result_with_an_unknown_name_is_left_out_and_counted(self):
        self.results(**{'010000': {}, '020000': dict(key='no-such-check')})
        code, text, asked = self.publish(True)
        self.assertEqual((code, asked), (0, [(['2026-12-22-round-010000-x.json'], False)]))
        self.assertIn("1 results are left out, because the map has no such name: unknown check 'no-such-check'", text)
        self.assertEqual(self.publish(True)[1], 'Nothing new to publish.')

    def test_a_result_the_newest_nightly_would_refuse_waits_for_the_next_one(self):
        name = '2026-12-22-round-010000-x.json'
        self.results(**{'010000': {}})
        path = self.state / 'results' / name
        document = json.loads(path.read_text())
        document['checks'].append(dict(document['checks'][0], recipe='destinations.add_credentials'))
        path.write_text(json.dumps(document))
        code, text, asked = self.publish(True, refuses='credential')
        self.assertEqual((code, asked), (0, [([name, 'review.trim'], False)]))
        self.assertIn('1 results wait for a nightly newer than ' + TAG, text)
        code, text, asked = self.publish(True, refuses='credential')   # the same nightly isn't asked again
        self.assertEqual((code, asked, self.downloads), (0, [], 1))
        self.assertIn('1 results wait', text)
        self.assertEqual(self.publish(True, refuses='credential', tag='v26.1222.9031-nightly')[2], [])   # nor does that one accept it
        self.results(**{'020000': dict(recipe='destinations.add_credentials')})   # a file of which nothing can go out yet
        for _ in range(2):
            code, text, asked = self.publish(True, refuses='credential', tag='v26.1222.9031-nightly')
            self.assertEqual((code, asked, self.downloads), (0, [], 3))
            self.assertIn('2 results wait', text)
        code, text, asked = self.publish(True, refuses='another word', tag='v26.1222.9032-nightly')
        both = [name, name.replace('010000', '020000'), *['destinations.add_credentials'] * 2]
        self.assertEqual((code, asked), (0, [(both, False)]))
        self.assertNotIn('wait', text)
        self.assertEqual(self.publish(True)[1], 'Nothing new to publish.')

    def test_what_is_held_back_is_listed_and_looked_at_again_until_it_can_go_out(self):
        name = '2026-12-22-round-%s-x.json'
        passed, own, older = run()
        self.results(**{'010000': passed, '020000': dict(passed, at='2026-01-01T00:00:00Z', issue=None),
                        '030000': dict(issue=9, build='v26.1222.9000-nightly')})
        code, text, asked = self.publish(True)
        self.assertEqual((code, asked), (0, [([name % '030000'], False)]), 'only that this one failed')
        self.assertIn('3 results are held back: 2 passed, 1 failed', text)
        self.assertIn('1 of them are not looked at again', text)
        self.assertEqual(len(json.loads((self.state / 'kept/held.json').read_text())), 3)
        code, text, asked = self.publish(True)
        self.assertIn('2 results are held back: 1 passed, 1 failed', text)
        self.assertEqual(asked, [], 'the failure is known')
        self.results(**{'040000': own, '050000': older})      # its failures come later
        self.agreed.append(LOOK)
        three = [name % at for at in ('010000', '040000', '050000')]
        self.assertEqual(self.publish(False)[2], [(three, True)])
        self.assertEqual(self.publish(True)[2], [(three, False)])
        self.assertIn('1 results are held back: 0 passed, 1 failed', self.publish(True)[1])
        failed = json.loads((self.state / 'results' / (name % '030000')).read_text())['checks'][0]
        self.agreed.append({**{f: failed[f] for f in ('recipe', 'desktop', 'build', 'at')}, 'ours': 'the lab', 'by': 'x'})
        self.assertIn('1 of them are not looked at again', self.publish(True)[1])
        self.assertEqual(self.publish(True)[1], 'Nothing new to publish.')

    def test_a_confirmed_failure_goes_out_for_the_actions_of_its_issue(self):
        self.agreed = [dict(FAULT, names=[ACTION])]
        self.results(**{'030000': dict(interactions=[ACTION, 'history.search'])})
        code, text, asked = self.publish(True, refuses='another word')     # so that the recipes of what goes out are named
        self.assertEqual((code, asked), (0, [(['2026-12-22-round-030000-x.json', 'review.trim'], False)]))
        self.assertNotIn('held back', text)
        self.assertEqual(self.publish(True)[1], 'Nothing new to publish.')

    def test_the_fact_of_a_failure_waits_for_a_nightly_that_can_read_it_and_is_sent_again_when_that_failed(self):
        self.results(**{'030000': dict(issue=9)})
        self.assertIn('1 results wait for a nightly', self.publish(True, refuses='unexplained')[1])
        self.assertEqual(self.publish(True, code=1, tag='v26.1222.9031-nightly')[0], 1)
        self.assertEqual(len(self.publish(True, tag='v26.1222.9031-nightly')[2]), 1)
        self.assertEqual(self.publish(True, tag='v26.1222.9031-nightly')[2], [])

    def test_a_pass_from_a_changed_copy_is_not_looked_at_again(self):
        passed = run()[0]
        self.results(**{'010000': dict(passed, source=dict(passed['source'], changed=True)), '020000': dict(passed, source=None)})
        self.assertIn('2 of them are not looked at again', self.publish(True)[1])

    def test_a_pass_waits_with_a_failure_that_the_nightly_refuses(self):
        passed, own, older = run()
        self.agreed.append(LOOK)
        self.results(**{'010000': passed, '020000': dict(own, sentence='a new word'), '040000': older})
        for _ in range(2):
            code, text, asked = self.publish(True, refuses='a new word')
            self.assertEqual((code, asked), (0, []))
            self.assertIn('1 results wait for a nightly', text)
        self.assertEqual(len(self.publish(True, tag='v26.1222.9031-nightly')[2][0][0]), 3)
        self.assertEqual(self.publish(True, tag='v26.1222.9031-nightly')[1], 'Nothing new to publish.')

    def test_a_failure_on_the_same_build_keeps_the_pass_here_also_when_it_can_not_go_out_itself(self):
        passed, own, older = run()
        self.agreed.append(LOOK)
        failed = dict(issue=9, sentence='a new word', at='2026-12-22T03:00:00Z')
        self.results(**{'010000': passed, '020000': own, '030000': older, '040000': failed})
        code, text, asked = self.publish(True, refuses='a new word')
        self.assertEqual((code, asked), (0, []))
        self.assertIn('3 results are held back: 1 passed', text)
        self.agreed.append(dict(recipe='review.trim', desktop='kubuntu-kde-wayland', build=TAG, at=failed['at'], ours='the lab', by='x'))
        self.assertEqual(len(self.publish(True, refuses='a new word')[2][0][0]), 6)

    def test_a_batch_that_leaves_out_a_failure_of_the_same_run_switches_publishing_off(self):
        self.results(**{'010000': dict(run()[0], failedAt=['2026-12-22T03:00:00Z'])})
        code, text, asked = self.publish(True)
        self.assertEqual((code, asked), (rounds.REFUSED, []))
        self.assertIn('review.trim failed in the same run', text)

    def test_a_failure_of_a_round_that_goes_on_proves_nothing_yet(self):
        passed, own, older = run()
        self.agreed.append(LOOK)
        self.results(**{'010000': passed, '020000': older, '040000': own})
        (self.state / 'round.json').write_text(json.dumps(dict(id='20261222T040000Z', started='2026-12-22T04:00:00+00:00', closed=False)))
        self.assertEqual(self.publish(True)[2], [])

    def test_the_summary_starts_with_a_check_that_cannot_fail(self):
        rows = [dict(recipe='a', result='passed', reason=''), dict(recipe='a', result='passed', reason='', red=True),
                dict(recipe='b', result='passed', reason=''), dict(recipe='b', result='failed', reason='gone', red=True)]
        text = self.finish(k72=dict(outcome='finished', reason=None, results=rows, left_behind=[], look=['c', 'd']))
        self.assertIn('needs a look before it runs again on this build: c, d', text)
        self.assertIn('BROKEN ON PURPOSE, so its pass says nothing: a on kubuntu-kde-wayland', text.splitlines()[1])
        self.assertIn('2 ran, 2 passed, 0 failed', text)
        self.assertIn('broken on purpose right after it passed, 2: 1 failed as they must', text)
        self.assertNotIn('failed: b', text)

    def test_without_the_nightlys_reader_the_batch_is_kept(self):
        self.results(**{'010000': {}})
        for answer in (dict(side_effect=OSError('no network')), *(dict(side_effect=lambda *_, reply=reply, **__: io.BytesIO(reply)) for reply in (b'<html>', b'null', b'{"message": "no"}'))):
            with mock.patch.object(rounds.urllib.request, 'urlopen', **answer):
                self.assertEqual(rounds.publish(self.state, True)[0], 1)
        self.assertEqual(self.publish(True)[0], 0)

    def test_the_nightlys_whole_code_reads_results_from_its_archive(self):
        archive = subprocess.run(['git', '-C', str(ROOT), 'archive', '--format=tar.gz', '--prefix=put.gd-desktop-x/', 'HEAD'],
                                 check=True, capture_output=True).stdout
        self.results(**{'010000': {}})
        good = json.loads((self.state / 'results/2026-12-22-round-010000-x.json').read_text())
        named, private = (dict(good, checks=[dict(good['checks'][0], recipe=name)]) for name in ('destinations.add_credentials', 'k72'))

        class Broken(io.BytesIO):
            def read(self, *_):
                raise rounds.http.client.IncompleteRead(b'')
        for answer, whole in ((archive[:len(archive) // 2], False), (b'<html>', False), (b'', False), (None, False), (archive, True)):
            with mock.patch.object(rounds.urllib.request, 'urlopen', return_value=Broken() if answer is None else io.BytesIO(answer)), \
                    tempfile.TemporaryDirectory() as folder:
                if whole:
                    self.assertEqual(rounds.readable([good, named, private], rounds.code_of(TAG, folder)), [True, True, False])
                else:
                    self.assertRaises(OSError, rounds.code_of, TAG, folder)


class Stopping(unittest.TestCase):
    def worker(self, folder, **job):
        read, write = os.pipe()
        lines, self.write, others = os.fdopen(read), os.fdopen(write, 'wb', buffering=0), set(threading.enumerate())
        with mock.patch.object(suite, 'BASE', Path(folder)), mock.patch.object(rounds.guard, 'machine', return_value='k72'):
            worker = rounds.Worker(dict(round='r', seconds=3600, hours=3, wait=1, **job), lines)
        self.addCleanup(self.end, worker, lines, self.write, set(threading.enumerate()) - others)
        return worker

    def end(self, worker, lines, write, threads):
        """No thread outlives its test: one that does can take a signal that a later test sends to itself."""
        write.close()
        worker.stopped.set()
        for thread in threads:
            thread.join(5)
        self.assertFalse([thread for thread in threads if thread.is_alive()])
        lines.close()

    def test_a_worker_stops_when_told_and_when_the_round_is_gone(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = self.worker(folder)
            self.write.write(b'\n')
            self.assertFalse(worker.stopped.wait(.3))
            self.write.write(b'Tier 1 is running\n')
            self.assertTrue(worker.stopped.wait(5))
            self.assertEqual(worker.why, 'Tier 1 is running')
            worker = self.worker(folder)
            self.write.close()
            self.assertTrue(worker.stopped.wait(5))

    def test_every_check_that_can_be_broken_is_marked_for_it(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = self.worker(folder, tag=TAG, recipes='*', file='x-%s')
            (Path(folder) / 'results').mkdir()
            (Path(folder) / 'results/2026-12-21-other-desktop.json').write_text(json.dumps({'checks': [
                row('editor.shown', 'passed', '2026-12-21T00:00:00Z'), row('editor.plain', 'passed', '2026-12-21T00:00:00Z', TAG)],
                'unexplained': [{k: v for k, v in row('editor.' + name, '', '2026-12-21T00:00:00Z', TAG).items() if k != 'result'} for name in ('seen', 'gone')]}))
            recipes = [dict(name='editor.' + name, breaks=name != 'plain') for name in ('shown', 'old', 'plain', 'seen')]
            plan = dict(recipes=recipes, desktop='kubuntu-kde-wayland', mode='physical')
            with mock.patch.multiple(suite, BASE=Path(folder), COVERAGE=Path(folder) / 'none', plan_run=lambda _: plan, parked=lambda *_: None):
                run = worker.plan()
            self.assertEqual([(r['name'], r['prove']) for r in run.plan['recipes']], [('editor.old', True), ('editor.shown', True)])
            self.assertEqual(worker.report('finished', None)['look'], ['editor.seen'], 'its failure is known only from the public files')

    def test_what_differs_on_a_desktop_stays_in_the_local_summary(self):
        with tempfile.TemporaryDirectory() as folder:
            run, difference = Path(folder, 'run'), 'new file:/home/someone/.config/kwinrc'
            run.mkdir()
            (run / 'run.json').write_text(json.dumps(dict(
                desktop='kubuntu-kde-wayland', package='appimage', mode='physical', tag=TAG, commit='0a1b2c3d4e5f', red=False,
                recipes=[dict(name='history.search')])))
            (run / 'results.json').write_text(json.dumps({'results': [dict(
                recipe='history.search', interactions=['history.search'], checks=[], result='passed', reason='seen', seconds=1,
                at='2026-12-21T04:00:00Z')]}))
            worker = self.worker(folder, file='2026-12-22-round-010000-%s.json')
            worker.kept.update(run=str(run), left_behind=[difference])
            report = worker.report('finished', None)
            self.assertEqual(report['left_behind'], [difference])
            self.assertIn('history.search', report['document'])
            self.assertNotIn('someone', report['document'])
            # And if a path ever got into a result, its row would be refused.
            for change in (dict(sentence=difference), dict(left_behind=[difference])):
                document = json.loads(report['document'])
                document['checks'][0].update(change)
                with self.assertRaises(automated.ResultError):
                    evidence_results.parse(json.dumps(document).encode())

    def test_it_makes_way_for_a_holder_and_for_tier_1_at_once(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = self.worker(folder)
            worker.job['wait'] = 0
            with mock.patch.object(rounds.guard, 'desktop_holder', return_value='someone'):
                self.assertIn('in use by someone', worker.wait())
            self.assertFalse(worker.stopped.is_set())
            with mock.patch.object(rounds.guard, 'desktop_holder', return_value='nightly-desktops'):
                worker.wait()
            self.assertEqual(worker.why, 'Tier 1 has the desktop')

    @contextlib.contextmanager
    def hours(self, worker, holder, run):
        """A round whose waits cost no time here: `now` holds its seconds. The worker's own watch keeps the real clock."""
        now, real = [0], worker.stopped.wait
        def wait(seconds):
            if threading.current_thread() is not threading.main_thread():
                return real(seconds)
            now[0] += seconds
        with contextlib.ExitStack() as stack:
            for target, name, value in ((worker.stopped, 'wait', wait), (worker, 'used', lambda: now[0]), (worker, 'plan', lambda: run),
                                        (worker.suite, 'Run', lambda _: run), (rounds.guard, 'desktop_holder', holder), (rounds.guard, 'look', mock.Mock()),
                                        (rounds.guard, 'mutex', contextlib.nullcontext), (rounds.guard, 'refusal', lambda *_: None)):
                stack.enter_context(mock.patch.object(target, name, value))
            worker.job['wait'] = None
            yield now

    def test_a_desktop_that_is_taken_is_waited_for_and_the_round_goes_on(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = self.worker(folder)
            left = ['a', 'b']
            run = types.SimpleNamespace(folder=folder, results=[], left=lambda: left)
            def turn(_):
                run.results.append((left.pop(), now[0]))
                return 'done'
            # Another agent has the desktop from the first minute until after two hours.
            with self.hours(worker, lambda _: 'a lane' if 0 < now[0] < 7200 else None, run) as now, \
                    mock.patch.object(worker, 'turn', side_effect=turn):
                worker.kept['turns'] = 1
                self.assertEqual(worker.go(), ('finished', None))
            self.assertEqual(run.results, [('b', 7210), ('a', 7210 + rounds.GAP)])
            self.assertFalse(worker.busy)

    def test_a_desktop_that_stays_taken_costs_the_time_and_says_so(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = self.worker(folder)
            with self.hours(worker, lambda _: 'a lane', types.SimpleNamespace(left=lambda: ['a'])) as now:
                self.assertEqual(worker.go(), ('time', 'its 3 hours are over, and at the end the desktop is in use by a lane'))
                self.assertTrue(10800 < now[0] < 10900, now)
                self.assertTrue(worker.report('time', '')['busy'])

    def test_nobody_is_waited_for_once_the_hours_are_over(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = self.worker(folder)
            def turn(_):
                now[0] = 10815
                worker.kept['turns'] = 1
                return 'done'
            run = types.SimpleNamespace(folder=folder, results=[], left=lambda: ['a'])
            with self.hours(worker, lambda _: 'a lane' if now[0] else None, run) as now, mock.patch.object(worker, 'turn', side_effect=turn):
                self.assertEqual(worker.go(), ('time', 'its 3 hours are over'))
                self.assertEqual((now, worker.busy), ([10815], False))

    def test_a_round_waits_unless_told_how_long(self):
        for words, wait in (([], None), (['--wait', '0'], 0)):
            with tempfile.TemporaryDirectory() as folder, mock.patch.object(rounds, 'Round') as made:
                made.return_value.run.return_value = 0
                self.assertEqual(rounds.main(['--state', folder, 'run', *words]), 0)
                self.assertEqual(made.call_args.args[0].wait, wait)

    def test_only_a_broken_machine_is_switched_off(self):
        with tempfile.TemporaryDirectory() as folder:
            round_ = rounds.Round(argparse.Namespace(state=Path(folder), at=None, ssh_key=None, known_hosts=None))
            broken = dict(outcome='skipped', reason='it did not answer', results=[])
            busy = dict(outcome='time', reason='in use', busy=True, results=[])
            for number, other in enumerate((dict(broken, outcome='time', busy=False), busy, broken)):
                done = dict(id='20261222T01000%dZ' % number, tag=TAG, started='2026-12-22T01:00:00Z',
                            machines=dict(k72=dict(busy), m74=dict(other)))
                with mock.patch.object(rounds, 'summary', return_value=''):
                    round_.close(done)
            machines = json.loads((Path(folder) / 'machines.json').read_text())
            self.assertNotIn('off', machines['k72'])
            self.assertEqual(machines['m74']['off'], 'it did not answer')


class Turns(unittest.TestCase):
    """suite.py's part: a run with nobody watching gives up on a broken machine, not on known gaps."""

    def test_only_new_trouble_in_a_row_counts(self):
        def result(name, reason=None):
            return dict(recipe=name, result='couldnt-run' if reason else 'passed', reason=reason or '')
        run = types.SimpleNamespace(plan={'recipes': [dict(name='k', again=True)]}, results=[])
        for name, reason, expected in (('a', 'no session', 1), ('k', 'no tool', 1), ('b', 'no session', 2), ('c', None, 0), ('d', 'no session', 1)):
            run.results.append(result(name, reason))
            self.assertEqual(suite.streak(run), expected, name)
        # One that couldn't run last time and now does shows that the machine works.
        run.results = [result('a', 'no session'), result('k'), result('b', 'no session')]
        self.assertEqual(suite.streak(run), 1)

    def test_one_result_is_no_row(self):
        with mock.patch('sys.stderr', io.StringIO()) as said, self.assertRaises(SystemExit):
            suite.main(['run', 'v26.1222.1-nightly', '--in-a-row', '1'])
        self.assertIn('use 2 or more', said.getvalue())


if __name__ == '__main__':
    unittest.main()
