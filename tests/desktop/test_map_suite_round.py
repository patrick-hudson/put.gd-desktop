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
from tools.lab.surface_map import automated, evidence_results  # noqa: E402

TAG = 'v26.1222.9030-nightly'


def row(recipe, result, at, build='v26.1220.8990-nightly', **more):
    return dict(recipe=recipe, result=result, at=at, build=build, desktop='kubuntu-kde-wayland', package='appimage', **more)


class Order(unittest.TestCase):
    def test_news_first_and_nothing_twice_on_one_build(self):
        with tempfile.TemporaryDirectory() as folder:
            rows = [row('old', 'passed', '2026-12-01T00:00:00Z'), row('older', 'passed', '2026-11-01T00:00:00Z'),
                    row('fresh', 'passed', '2026-12-21T00:00:00Z'), row('red', 'passed', '2026-12-21T00:00:00Z'),
                    row('blocked', 'couldnt-run', '2026-12-21T00:00:00Z'), row('broken', 'passed', '2026-12-01T00:00:00Z'),
                    row('broken', 'failed', '2026-12-21T00:00:00Z'), row('here', 'failed', '2026-12-22T00:00:00Z', TAG),
                    row('new', 'failed', '2026-12-21T00:00:00Z', red=True), row('new', 'passed', '2026-12-21T00:00:00Z', scale=125),
                    dict(row('new', 'passed', '2026-12-21T00:00:00Z'), desktop='debian-kde-wayland')]
            Path(folder, '2026-12-21-x.json').write_text(json.dumps({'checks': rows}))
            found = rounds.newest_rows([folder], 'kubuntu-kde-wayland')
        names = ['fresh', 'old', 'here', 'new', 'older', 'blocked', 'broken']
        versions = dict.fromkeys(names, 'x@1')
        self.assertEqual(rounds.wanted(names, found, TAG, '2026-12-15T00:00:00Z', versions, ()),
                         [('broken', False), ('blocked', True), ('new', False), ('older', False), ('old', False)])

    def test_a_changed_check_runs_again_and_so_does_a_pass_without_its_failure(self):
        day = '2026-12-21T00:00:00Z'
        found = {'same': [row('same', 'passed', day, code='x@2')], 'changed': [row('changed', 'passed', day, code='x@1')],
                 'unproven': [row('unproven', 'passed', day, code='x@2')], 'broken': [row('broken', 'failed', day, code='x@1')],
                 'here': [row('here', 'passed', day, TAG, code='x@2')], 'changed-here': [row('changed-here', 'passed', day, TAG, code='x@1')]}
        names = ['never', 'never-proven', 'same', 'here', 'unproven', 'changed', 'changed-here', 'broken']
        self.assertEqual([name for name, _ in rounds.wanted(names, found, TAG, '2026-12-15T00:00:00Z', dict.fromkeys(names, 'x@2'),
                                                            {'unproven', 'here', 'never-proven'})],
                         ['broken', 'unproven', 'changed', 'changed-here', 'never-proven', 'never'])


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
        good = dict(row('review.trim', 'failed', '2026-12-21T04:00:00Z', TAG), placement='physical', commit='0a1b2c3d4e5f', sentence='x')
        good['interactions'] = [json.loads((ROOT / 'tools/lab/surface_map/model.json').read_text())['interactions'][0]['id']]
        for name, change in files.items():
            (self.state / 'results' / ('2026-12-22-round-%s-x.json' % name)).write_text(
                json.dumps(dict(schemaVersion=2, campaign='x', checks=[dict(good, **change)])))

    def publish(self, really, code=0, scan=0, refuses=None, tag=TAG):
        """What evidence.py is asked to do with files that went through the real checks, and the answer."""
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

    def test_a_pass_goes_out_only_beside_a_failure_of_the_same_version(self):
        name, now = '2026-12-22-round-%s-x.json', rounds.recipe_version('review.trim')
        other = now[:-1] + ('0' if now[-1] != '0' else '1')
        def both(*folders, **change):
            for folder in folders:
                (self.state / folder).mkdir(exist_ok=True)
            self.results(**change)
        passed, red = dict(result='passed', code=now), dict(red=True, code=now)
        both('public', **{'010000': passed, '020000': dict(passed, code=other)})
        code, text, asked = self.publish(True)
        self.assertEqual((code, asked), (0, []))
        self.assertIn('1 passed results are kept back until', text)
        self.assertIn('1 passed results are left out, because their check has changed', text)   # and is not looked at again
        # Neither a failure of another version nor a red run that passed is one; the failure itself always goes out.
        self.results(**{'030000': dict(red, code=other)})
        self.assertEqual(self.publish(True)[2], [([name % '030000'], False)])
        code, text, asked = self.publish(True)
        self.assertEqual((asked, 'kept back' in text, 'left out' in text), ([], True, False))
        self.results(**{'040000': red})   # a later round breaks it on purpose
        self.assertEqual(self.publish(False)[2], [([name % '010000', name % '040000'], True)])
        self.assertEqual(self.publish(True)[2], [([name % '010000', name % '040000'], False)])
        self.assertEqual(self.publish(True)[1], 'Nothing new to publish.')
        # One that is public already, from any machine, is enough.
        (self.state / 'results' / (name % '040000')).rename(self.state / 'public/2026-12-22-map-results-1_x.json')
        self.results(**{'050000': passed})
        self.assertEqual(self.publish(True)[2], [([name % '050000'], False)])

    def test_a_failure_that_is_not_public_itself_proves_nothing(self):
        name, now = '2026-12-22-round-%s-x.json', rounds.recipe_version('review.trim')
        passed, red = dict(result='passed', code=now), dict(red=True, code=now, sentence='a new word')
        # The nightly that draws the map refuses the failure: both wait, also a pass that comes later, until one reads both.
        self.results(**{'010000': passed, '020000': red})
        for more in ({}, {'030000': passed}):
            self.results(**more)
            code, text, asked = self.publish(True, refuses='a new word')
            self.assertEqual((code, asked), (0, []))
            self.assertIn('1 results wait for a nightly', text)
            self.assertIn('%d passed results are kept back' % (1 + len(more)), text)
        # A waiting file that is gone isn't counted any more.
        document = (self.state / 'results' / (name % '020000'))
        away = document.rename(self.state / 'away')
        self.assertNotIn('wait for a nightly', self.publish(False, refuses='a new word')[1])
        away.rename(document)
        self.assertEqual(self.publish(True, tag='v26.1222.9031-nightly')[2], [([name % at for at in ('010000', '020000', '030000')], False)])
        self.assertEqual(self.publish(True, tag='v26.1222.9031-nightly')[1], 'Nothing new to publish.')
        # One that is left out, because the map has no such desktop, never becomes public.
        (self.state / 'published.json').unlink()
        self.results(**{'020000': dict(red, desktop='no-such-desktop')})
        for _ in range(2):
            self.assertEqual(self.publish(True)[2], [])

    def test_a_failure_of_a_round_that_goes_on_proves_nothing_yet(self):
        now = rounds.recipe_version('review.trim')
        self.results(**{'010000': dict(result='passed', code=now), '040000': dict(red=True, code=now)})
        (self.state / 'round.json').write_text(json.dumps(dict(id='20261222T040000Z', started='2026-12-22T04:00:00+00:00', closed=False)))
        self.assertEqual(self.publish(True)[2], [])

    def test_the_summary_starts_with_a_check_that_cannot_fail(self):
        rows = [dict(recipe='a', result='passed', reason=''), dict(recipe='a', result='passed', reason='', red=True),
                dict(recipe='b', result='passed', reason=''), dict(recipe='b', result='failed', reason='gone', red=True)]
        text = self.finish(k72=dict(outcome='finished', reason=None, results=rows, left_behind=[]))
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

    def test_a_check_without_a_failure_of_its_version_is_marked_for_one(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = self.worker(folder, tag=TAG, days=7, recipes='*', file='x-%s')
            now = rounds.recipe_version('editor.undo')
            (Path(folder) / 'results').mkdir()
            (Path(folder) / 'results/2026-12-21-other-desktop.json').write_text(json.dumps({'checks': [
                dict(row('editor.shown', 'failed', '2026-12-21T00:00:00Z', red=True, code=now), desktop='debian-kde-wayland'),
                row('editor.old', 'failed', '2026-12-21T00:00:00Z', red=True, code=now[:-3] + 'abc')]}))
            recipes = [dict(name='editor.' + name, breaks=name != 'plain') for name in ('shown', 'old', 'plain')]
            plan = dict(recipes=recipes, desktop='kubuntu-kde-wayland', mode='physical')
            with mock.patch.multiple(suite, BASE=Path(folder), COVERAGE=Path(folder) / 'none', plan_run=lambda _: plan, parked=lambda *_: None):
                run = worker.plan()
            self.assertEqual([(r['name'], r['prove']) for r in run.plan['recipes']],
                             [('editor.old', True), ('editor.shown', False), ('editor.plain', False)])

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
