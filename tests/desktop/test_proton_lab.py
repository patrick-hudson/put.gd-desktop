"""Proton lab lending contracts with synthetic values; no builder, VM, keychain or Proton service."""
import datetime
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('proton_lab', ROOT / 'tools/lab/proton_lab.py')
proton = importlib.util.module_from_spec(spec)
spec.loader.exec_module(proton)

START = datetime.datetime(2026, 10, 23, 22, 0, tzinfo=datetime.timezone.utc)
BASELINE, ROTATED = 'synthetic-baseline', 'synthetic-rotated'
BORROWED = 'putgd-lab-4bf87900-9e10-4cb0-8f32-0ce7f7f56f44'


class Chain:
    """Records the ProtonSessionChain calls a lend makes; holds only synthetic strings."""

    def __init__(self, calls, fail=None, reconcile=True):
        self.calls, self.fail, self.reconcile = calls, fail or {}, reconcile
        self.baseline = self.current = BASELINE
        self.active = self.pending_source = None

    def __call__(self, host_broker, reference):
        self.calls.append(('export', reference))
        self.step('export')
        return self

    def step(self, name):
        if self.fail.get(name):
            self.fail[name] -= 1
            raise proton.bridge.ProvisionError('credential_provisioning_failed')

    def provision(self, run, broker, receipt):
        self.calls.append(('provision', Path(receipt).name))
        Path(receipt).open('x').close()
        self.active = BORROWED
        self.step('provision')
        self.active = None
        return BORROWED

    def abandon(self, run, broker, reference):
        self.calls.append(('abandon', reference))
        self.step('abandon')
        self.active = None

    def collect(self, run, broker, reference):
        self.calls.append(('collect', reference))
        self.step('collect')
        self.current = ROTATED

    def carry_back(self, receipt):
        self.calls.append(('carry_back', Path(receipt).name))
        Path(receipt).open('x').close()  # receipts are created exclusively, like the bridge's
        self.pending_source = {'receipt': receipt}
        self.step('carry_back')
        self.baseline, self.pending_source = self.current, None

    def reconcile_carry_back(self, receipt):
        self.calls.append(('reconcile', Path(receipt).name))
        self.pending_source = None
        if self.reconcile is None:
            raise proton.bridge.ProvisionError('credential_provisioning_failed')
        if self.reconcile:
            self.baseline = self.current
        return self.reconcile

    def cleanup(self, run, broker, reference):
        self.calls.append(('cleanup', reference))
        self.step('cleanup')

    def recover(self, receipt, reference, run, broker):
        self.calls.append(('recover', reference))
        self.step('recover')
        self.current = ROTATED


class Guest:
    def __init__(self, calls, run):
        self.calls, self.run, self.directory = calls, Path(run), None

    def place_brokers(self, source):
        self.calls.append(('place_brokers',))
        self.directory = '/home/lab/putgd-lab-bridge'
        return {'qt': self.directory + '/putgd-lab-secret-bridge', 'proton': self.directory + '/putgd-lab-proton-secrets'}

    def prepare_keyring(self):
        self.calls.append(('prepare_keyring',))
        return {'provider': 'ksecretd', 'default': '/org/freedesktop/secrets/collection/putgd_5flab',
                'locked': False, 'restarted': True}

    def keyring_status(self):
        self.calls.append(('keyring_status',))
        return {'provider': 'ksecretd', 'default': '/org/freedesktop/secrets/collection/putgd_5flab', 'locked': False}

    def stop_app(self):
        self.calls.append(('stop_app',))

    def remove_brokers(self):
        self.calls.append(('remove_brokers',))


class LendTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        base = Path(folder.name)
        self.layout = proton.Layout(base / 'proton', base / 'locks')
        self.layout.prepare()
        for directory in (self.layout.host_bridge, self.layout.guest_bridge):
            directory.mkdir(mode=0o700)
            for name in proton.BROKERS:
                (directory / name).write_text('#!/bin/sh\n')
                (directory / name).chmod(0o700)
        proton.write_registry(self.layout, {'schema': 1, 'host': 'd69', 'reference': 'putgd/proton/lab-d69',
                                            'signedIn': '2026-10-23T21:00:00Z'})
        self.run_dir = base / 'run'
        self.calls = []
        self.environments = []
        patcher = mock.patch.object(proton, 'lab_app_processes', lambda layout: [])
        patcher.start()
        self.addCleanup(patcher.stop)
        pause = mock.patch.object(proton, 'PROVISION_RETRY_PAUSE', 0)
        pause.start()
        self.addCleanup(pause.stop)

    def clock(self):
        return START

    def lock(self):
        return proton.proton_lock(self.layout, 'd69', self.clock)

    def runner(self, exit_code=0):
        def run(command, env):
            self.calls.append(('test', tuple(command)))
            self.environments.append(env)
            return exit_code
        return run

    def lend(self, chain=None, exit_code=0, session='local_lender'):
        return proton.lend(self.layout, self.run_dir, session, 'lender', 'lend to d69 kde run',
                           ['python3', 'smoke.py'], chain_factory=chain or Chain(self.calls),
                           guest_factory=lambda run: Guest(self.calls, run), runner=self.runner(exit_code),
                           clock=self.clock, heartbeat=False)


class LendOrder(LendTest):
    def test_lends_tests_collects_carries_back_and_cleans_up_in_order_under_the_lock(self):
        result = self.lend()
        self.assertEqual([call[0] for call in self.calls], [
            'place_brokers', 'prepare_keyring', 'export', 'provision', 'test', 'stop_app', 'collect', 'carry_back', 'cleanup',
            'remove_brokers'])
        self.assertEqual(self.calls[2], ('export', 'putgd/proton/lab-d69'))
        self.assertEqual((result['testExit'], result['rotated'], result['reference']), (0, True, BORROWED))
        environment = self.environments[0]
        self.assertEqual(environment['PUTGD_LAB_PROTON_REFERENCE'], BORROWED)
        self.assertEqual(environment['PUTGD_LAB_RUN'], str(self.run_dir.resolve()))
        self.assertEqual(self.lock().status()['state'], 'free')
        self.assertEqual(self.lock().status()['last']['event'], 'release')
        progress = json.loads((Path(result['receipts']) / 'lend.json').read_text())
        self.assertEqual((progress['step'], progress['reference'], progress['source']),
                         ('cleaned', BORROWED, 'putgd/proton/lab-d69'))

    def test_receipts_and_progress_hold_no_session_material(self):
        result = self.lend()
        folder = Path(result['receipts'])
        self.assertEqual(folder.stat().st_mode & 0o777, 0o700)
        for path in folder.iterdir():
            self.assertNotIn(BASELINE, path.read_text())
            self.assertNotIn(ROTATED, path.read_text())
        self.assertNotIn(ROTATED, json.dumps(result))

    def test_the_registry_records_the_last_lend_without_session_material(self):
        result = self.lend()
        last = proton.read_registry(self.layout)['lastLend']
        self.assertEqual((last['run'], last['by'], last['testExit'], last['rotated'], last['carriedBack']),
                         (str(self.run_dir.resolve()), 'lender', 0, True, 'carry-back-1.json'))
        self.assertEqual(last['receipts'], result['receipts'])
        text = self.layout.registry.read_text()
        self.assertNotIn(BASELINE, text)
        self.assertNotIn(ROTATED, text)

    def test_a_failed_test_still_collects_and_carries_back(self):
        result = self.lend(exit_code=3)
        self.assertEqual(result['testExit'], 3)
        self.assertIn(('carry_back', 'carry-back-1.json'), self.calls)
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_reuses_a_lock_this_session_already_holds_and_leaves_it_held(self):
        self.lock().acquire('lender', 'local_lender', 'campaign', 30)
        self.lend()
        state = self.lock().status()
        self.assertEqual((state['state'], state['lock']['session']), ('held', 'local_lender'))

    def test_refuses_while_another_session_holds_the_session(self):
        self.lock().acquire('other', 'local_other', 'host app check', 30)
        with self.assertRaises(proton.LabFailure) as refused:
            self.lend()
        self.assertIn('held by other (local_other)', str(refused.exception))
        self.assertNotIn('export', [call[0] for call in self.calls])

    def test_refuses_while_the_lab_profile_app_runs(self):
        with mock.patch.object(proton, 'lab_app_processes', lambda layout: [4242]):
            with self.assertRaises(proton.LabFailure):
                self.lend()
        self.assertEqual(self.calls, [])
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_needs_a_verified_sign_in(self):
        proton.write_registry(self.layout, {'schema': 1, 'host': 'd69', 'reference': 'putgd/proton/lab-d69',
                                            'signedIn': None})
        with self.assertRaises(proton.LabFailure):
            self.lend()


class LendFailures(LendTest):
    def lent(self):
        return json.loads((next(self.layout.receipts.iterdir()) / 'lend.json').read_text())

    def test_an_import_refused_once_is_cleaned_up_then_tried_again_and_the_lend_completes(self):
        result = self.lend(Chain(self.calls, fail={'provision': 1}))
        self.assertEqual([call[0] for call in self.calls], [
            'place_brokers', 'prepare_keyring', 'export', 'provision', 'abandon', 'keyring_status', 'provision',
            'test', 'stop_app', 'collect', 'carry_back', 'cleanup', 'remove_brokers'])
        self.assertEqual(self.calls.count(('export', 'putgd/proton/lab-d69')), 1)  # one baseline, kept in memory
        folder = Path(result['receipts'])
        # The cleaned-up try keeps its receipt; the second try has a fresh one under the usual name.
        self.assertTrue((folder / 'provision-1.json').exists() and (folder / 'provision.json').exists())
        lent = self.lent()
        self.assertEqual(lent['step'], 'cleaned')
        self.assertEqual([(t['attempt'], t.get('failedStep'), t.get('cleanup'), t.get('imported'))
                          for t in lent['provisionTries']],
                         [(1, 'import', 'confirmed', None), (2, None, None, True)])
        self.assertEqual(lent['provisionTries'][0]['keyringAfter']['provider'], 'ksecretd')
        self.assertEqual((lent['guestKeyring']['provider'], lent['guestKeyring']['restarted']), ('ksecretd', True))
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_an_import_refused_twice_names_the_import_and_releases_the_lock(self):
        with self.assertRaises(proton.LabFailure) as failed:
            self.lend(Chain(self.calls, fail={'provision': 2}))
        self.assertIn('keychain import (2 tries)', str(failed.exception))
        self.assertEqual([call[0] for call in self.calls].count('abandon'), 2)
        self.assertNotIn('test', [call[0] for call in self.calls])
        lent = self.lent()
        self.assertEqual((lent['step'], lent['failedStep'], lent['reference']),
                         ('provision_failed_abandoned', 'import', None))
        self.assertEqual(lent['failure'], str(failed.exception))
        self.assertEqual([t['cleanup'] for t in lent['provisionTries']], ['confirmed', 'confirmed'])
        self.assertEqual(self.lock().status()['state'], 'free')
        for path in next(self.layout.receipts.iterdir()).iterdir():
            self.assertNotIn(BASELINE, path.read_text())

    def test_an_import_whose_cleanup_is_not_confirmed_is_not_retried_and_keeps_the_lock_blocked(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.lend(Chain(self.calls, fail={'provision': 1, 'abandon': 1}))
        self.assertEqual([call[0] for call in self.calls].count('provision'), 1)
        self.assertEqual(self.lent()['reference'], BORROWED)  # the exact name recover cleans up
        state = self.lock().status()
        self.assertEqual(state['state'], 'blocked')
        self.assertIn('run proton_lab.py recover', state['blocked'])

    def test_a_missing_host_broker_is_named_as_the_builders_step(self):
        (self.layout.host_bridge / proton.BROKERS[1]).unlink()
        with self.assertRaises(proton.LabFailure):
            self.lend()
        self.assertEqual(self.lent()['failedStep'], 'host_brokers')
        self.assertNotIn('place_brokers', [call[0] for call in self.calls])

    def test_a_first_try_import_is_recorded_too(self):
        self.lend()
        self.assertEqual([(t['attempt'], t.get('imported')) for t in self.lent()['provisionTries']], [(1, True)])

    def test_a_failed_cleanup_is_recorded_as_pending_on_its_try(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.lend(Chain(self.calls, fail={'provision': 1, 'abandon': 1}))
        self.assertEqual([t['cleanup'] for t in self.lent()['provisionTries']], ['pending'])

    def test_a_collect_refused_once_is_made_again_and_the_lend_completes(self):
        result = self.lend(Chain(self.calls, fail={'collect': 1}))
        self.assertEqual([call[0] for call in self.calls].count('collect'), 2)
        self.assertIn(('cleanup', BORROWED), self.calls)
        self.assertEqual(result['carriedBack'].rsplit('/', 1)[-1], 'carry-back-1.json')
        tries = self.lent()['collectTries']
        self.assertEqual([(t['attempt'], t.get('failedStep'), t.get('collected')) for t in tries],
                         [(1, 'collect', None), (2, None, True)])
        self.assertEqual(tries[0]['keyringAfter']['provider'], 'ksecretd')
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_a_collect_refused_twice_keeps_the_copy_outstanding_and_the_lock_blocked(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.lend(Chain(self.calls, fail={'collect': 2}))
        self.assertNotIn('carry_back', [call[0] for call in self.calls])
        self.assertNotIn('cleanup', [call[0] for call in self.calls])
        self.assertEqual(self.lent()['step'], 'tested')
        state = self.lock().status()
        self.assertEqual(state['state'], 'blocked')
        self.assertIn('run proton_lab.py recover', state['blocked'])

    def test_a_refused_export_names_its_step_and_lends_nothing(self):
        with self.assertRaises(proton.LabFailure) as failed:
            self.lend(Chain(self.calls, fail={'export': 1}))
        self.assertIn('nothing was lent', str(failed.exception))
        lent = self.lent()
        self.assertEqual((lent['step'], lent['failedStep']), ('lend_failed', 'export'))
        self.assertNotIn('provision', [call[0] for call in self.calls])
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_a_failed_keyring_preparation_names_its_step(self):
        class Refusing(Guest):
            def prepare_keyring(self):
                raise proton.LabFailure('Could not prepare the guest keyring: synthetic')
        with self.assertRaises(proton.LabFailure):
            proton.lend(self.layout, self.run_dir, 'local_lender', 'lender', 'p', ['smoke'],
                        chain_factory=Chain(self.calls), guest_factory=lambda run: Refusing(self.calls, run),
                        runner=self.runner(), clock=self.clock, heartbeat=False)
        self.assertEqual((self.lent()['step'], self.lent()['failedStep']), ('lend_failed', 'prepare_keyring'))
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_an_ambiguous_carry_back_that_applied_is_confirmed_by_reconciliation(self):
        self.lend(Chain(self.calls, fail={'carry_back': 1}, reconcile=True))
        names = [call for call in self.calls if call[0] in ('carry_back', 'reconcile', 'cleanup')]
        self.assertEqual(names, [('carry_back', 'carry-back-1.json'), ('reconcile', 'carry-back-1.json'),
                                 ('cleanup', BORROWED)])

    def test_a_carry_back_that_did_not_apply_is_retried_with_a_fresh_receipt(self):
        self.lend(Chain(self.calls, fail={'carry_back': 1}, reconcile=False))
        names = [call for call in self.calls if call[0] in ('carry_back', 'reconcile', 'cleanup')]
        self.assertEqual(names, [('carry_back', 'carry-back-1.json'), ('reconcile', 'carry-back-1.json'),
                                 ('carry_back', 'carry-back-2.json'), ('cleanup', BORROWED)])

    def test_a_conflict_keeps_the_guest_copy_and_leaves_the_lock_blocked(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.lend(Chain(self.calls, fail={'carry_back': 1}, reconcile=None))
        self.assertNotIn('cleanup', [call[0] for call in self.calls])
        self.assertNotIn('remove_brokers', [call[0] for call in self.calls])
        state = self.lock().status()
        self.assertEqual((state['state'], state['lock']['session']), ('blocked', 'local_lender'))
        self.assertIn('run proton_lab.py recover', state['blocked'])

    def test_a_crashing_test_command_is_still_collected(self):
        def missing(command, env):
            raise FileNotFoundError(command[0])
        result = proton.lend(self.layout, self.run_dir, 'local_lender', 'lender', 'p', ['absent'],
                             chain_factory=Chain(self.calls), guest_factory=lambda run: Guest(self.calls, run),
                             runner=missing, clock=self.clock, heartbeat=False)
        self.assertEqual(result['testExit'], 127)
        self.assertIn(('cleanup', BORROWED), self.calls)


class GuestReference(LendTest):
    def test_lend_can_reuse_an_earlier_guest_name_to_finish_its_operations(self):
        given = {}
        chain = Chain(self.calls)
        original = chain.provision
        def provision(run, broker, receipt, reference=None):
            given['reference'] = reference
            return original(run, broker, receipt)
        chain.provision = provision
        proton.lend(self.layout, self.run_dir, 'local_lender', 'lender', 'revoke the earlier link', ['smoke'],
                    chain_factory=chain, guest_factory=lambda run: Guest(self.calls, run), runner=self.runner(),
                    clock=self.clock, heartbeat=False, guest_reference=BORROWED)
        self.assertEqual(given['reference'], BORROWED)
        self.assertIn(('cleanup', BORROWED), self.calls)


class Recovery(LendTest):
    def interrupted(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.lend(Chain(self.calls, fail={'carry_back': 1}, reconcile=None))
        folder = next(self.layout.receipts.iterdir())
        (folder / 'provision.json').write_text(json.dumps({'state': 'collected', 'cleanupAllowed': False}))
        self.calls.clear()
        return folder

    def test_recover_carries_the_guest_copy_back_with_a_fresh_receipt_then_cleans_up(self):
        folder = self.interrupted()
        loaded = lambda path: (str(path), json.loads(Path(path).read_text()))
        with mock.patch.object(proton.bridge, '_load_receipt', loaded):
            result = proton.recover(self.layout, folder, 'local_lender', 'lender', chain_factory=Chain(self.calls),
                                    guest_factory=lambda run: Guest(self.calls, run), clock=self.clock)
        self.assertEqual([call[0] for call in self.calls], ['stop_app', 'export', 'recover', 'carry_back', 'cleanup',
                                                          'remove_brokers'])
        self.assertIn(('carry_back', 'carry-back-2.json'), self.calls)
        self.assertTrue(result['recovered'])
        self.assertEqual(self.lock().status()['state'], 'free')  # the failed lend's lock, now released

    def test_recover_leaves_a_lock_that_was_not_left_blocked_by_a_lend(self):
        folder = self.interrupted()
        self.lock().heartbeat('local_lender')  # the holder cleared the blocked reason by hand
        loaded = lambda path: (str(path), json.loads(Path(path).read_text()))
        with mock.patch.object(proton.bridge, '_load_receipt', loaded):
            proton.recover(self.layout, folder, 'local_lender', 'lender', chain_factory=Chain(self.calls),
                           guest_factory=lambda run: Guest(self.calls, run), clock=self.clock)
        self.assertEqual(self.lock().status()['state'], 'held')

    def test_an_import_left_unfinished_by_a_killed_lend_is_found_from_its_receipt(self):
        folder = self.interrupted()
        lent = json.loads((folder / 'lend.json').read_text())
        lent.update(reference=None, step='exported')  # killed during the import: lend.json has no name yet
        (folder / 'lend.json').write_text(json.dumps(lent))
        (folder / 'provision.json').write_text(json.dumps({'state': 'import_pending', 'cleanupAllowed': True,
                                                           'credentialReference': {'reference': BORROWED}}))
        loaded = lambda path: (str(path), json.loads(Path(path).read_text()))
        cleaned = []
        with mock.patch.object(proton.bridge, '_load_receipt', loaded), \
                mock.patch.object(proton.bridge, 'cleanup', cleaned.append):
            proton.recover(self.layout, folder, 'local_lender', 'lender', chain_factory=Chain(self.calls),
                           guest_factory=lambda run: Guest(self.calls, run), clock=self.clock)
        self.assertEqual([request['reference'] for request in cleaned], [BORROWED])
        self.assertEqual(json.loads((folder / 'lend.json').read_text())['step'], 'recovered')

    def test_a_cleaned_up_import_with_no_name_in_lend_json_is_nothing_lent(self):
        folder = self.interrupted()
        lent = json.loads((folder / 'lend.json').read_text())
        lent.update(reference=None)
        (folder / 'lend.json').write_text(json.dumps(lent))
        (folder / 'provision.json').write_text(json.dumps({'state': 'cleanup_confirmed', 'cleanupAllowed': True}))
        loaded = lambda path: (str(path), json.loads(Path(path).read_text()))
        with mock.patch.object(proton.bridge, '_load_receipt', loaded):
            result = proton.recover(self.layout, folder, 'local_lender', 'lender', chain_factory=Chain(self.calls),
                                    guest_factory=lambda run: Guest(self.calls, run), clock=self.clock)
        self.assertFalse(result['recovered'])
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_a_pending_import_is_only_cleaned_up(self):
        folder = self.interrupted()
        (folder / 'provision.json').write_text(json.dumps({'state': 'import_pending', 'cleanupAllowed': True}))
        loaded = lambda path: (str(path), json.loads(Path(path).read_text()))
        cleaned = []
        with mock.patch.object(proton.bridge, '_load_receipt', loaded), \
                mock.patch.object(proton.bridge, 'cleanup', cleaned.append):
            result = proton.recover(self.layout, folder, 'local_lender', 'lender', chain_factory=Chain(self.calls),
                                    guest_factory=lambda run: Guest(self.calls, run), clock=self.clock)
        self.assertEqual(result['carriedBack'], None)
        self.assertEqual([request['reference'] for request in cleaned], [BORROWED])
        self.assertNotIn('export', [call[0] for call in self.calls])



class KeyringGuest(Guest):
    """A guest whose live keyring daemon died; restart_keyring answers with a synthetic record."""

    def __init__(self, calls, run, record):
        super().__init__(calls, run)
        self.record = record

    def restart_keyring(self):
        self.calls.append(('restart_keyring',))
        if isinstance(self.record, Exception):
            raise self.record
        return self.record


RESTARTED = {'restarted': True, 'previousBusName': ':1.40', 'busName': ':1.77', 'pid': 4242, 'start': '991',
             'collection': {'label': 'putgd lab', 'locked': False}}


class DeadGuestKeyring(Recovery):
    def recover(self, record, fail, chain=None):
        folder = self.interrupted()
        loaded = lambda path: (str(path), json.loads(Path(path).read_text()))
        with mock.patch.object(proton.bridge, '_load_receipt', loaded):
            result = proton.recover(self.layout, folder, 'local_lender', 'lender',
                                    chain_factory=chain or Chain(self.calls, fail={'recover': fail}),
                                    guest_factory=lambda run: KeyringGuest(self.calls, run, record), clock=self.clock)
        return folder, result

    def lent(self, folder):
        return json.loads((folder / 'lend.json').read_text())

    def restarts(self, folder):
        return self.lent(folder).get('keyringRestarts', [])

    def test_a_dead_daemon_is_started_again_and_the_return_is_tried_once_more(self):
        folder, result = self.recover(RESTARTED, fail=1)
        self.assertEqual([call[0] for call in self.calls],
                         ['stop_app', 'export', 'recover', 'restart_keyring',
                          'stop_app', 'recover', 'carry_back', 'cleanup', 'remove_brokers'])
        self.assertEqual(result['keyringRestarted'], RESTARTED)
        recorded = self.lent(folder)
        self.assertEqual((recorded['step'], [r['busName'] for r in recorded['keyringRestarts']]), ('recovered', [':1.77']))
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_the_return_is_retried_only_once(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.recover(RESTARTED, fail=2)
        self.assertEqual([call[0] for call in self.calls].count('restart_keyring'), 1)
        self.assertEqual([call[0] for call in self.calls].count('recover'), 2)
        self.assertEqual(self.lock().status()['state'], 'blocked')

    def test_a_daemon_that_still_answers_is_left_alone_and_the_failure_stands(self):
        answering = {'restarted': False, 'busName': ':1.40', 'reason': 'the live keyring daemon still answers'}
        with self.assertRaises(proton.bridge.ProvisionError):
            self.recover(answering, fail=1)
        folder = next(self.layout.receipts.iterdir())
        self.assertEqual([r['reason'] for r in self.restarts(folder)], [answering['reason']])
        self.assertEqual([call[0] for call in self.calls].count('recover'), 1)
        self.assertEqual(self.lock().status()['state'], 'blocked')

    def failed_restart(self, error, reason):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.recover(error, fail=1)
        folder = next(self.layout.receipts.iterdir())
        self.assertEqual([r['reason'] for r in self.restarts(folder)], [reason])
        self.assertNotIn('synthetic-secret-output', (folder / 'lend.json').read_text())

    def test_a_failed_restart_check_records_only_its_kind(self):
        self.failed_restart(RuntimeError('ssh said: synthetic-secret-output'), 'check failed: RuntimeError')

    def test_a_refused_restart_records_its_fixed_reason(self):
        refused = type('KeyringRestartRefused', (RuntimeError,), {})
        reason = 'the live keyring files are missing from the guest'
        self.failed_restart(refused(reason), reason)

    def test_a_guest_on_its_desktop_secret_service_is_not_restarted(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.recover(None, fail=1)
        folder = next(self.layout.receipts.iterdir())
        self.assertEqual(self.restarts(folder), [])

    def test_a_failed_carry_back_is_never_retried_with_a_fresh_baseline(self):
        # A conflict with the builder's entry keeps the guest copy and the lock blocked, as before.
        with self.assertRaises(proton.bridge.ProvisionError):
            self.recover(RESTARTED, fail=0, chain=Chain(self.calls, fail={'carry_back': 1}, reconcile=None))
        names = [call[0] for call in self.calls]
        self.assertNotIn('restart_keyring', names)
        self.assertEqual((names.count('carry_back'), names.count('cleanup')), (1, 0))
        self.assertEqual(self.lock().status()['state'], 'blocked')

    def test_a_builder_entry_changed_between_attempts_is_a_conflict_not_an_overwrite(self):
        builder = {'entry': BASELINE}
        calls = self.calls

        class Cas(Chain):
            # Exports the builder's entry as its baseline; carry-back is a compare-and-swap on it.
            def __call__(self, host_broker, reference):
                calls.append(('export', reference))
                self.baseline = self.current = builder['entry']
                return self

            def carry_back(self, receipt):
                calls.append(('carry_back', Path(receipt).name))
                Path(receipt).open('x').close()
                if builder['entry'] != self.baseline:
                    raise proton.bridge.ProvisionError('credential_provisioning_failed')
                builder['entry'] = self.current

        class Updating(KeyringGuest):
            def restart_keyring(self):
                builder['entry'] = 'synthetic-same-session-update'  # lands while the daemon restarts
                return super().restart_keyring()

        folder = self.interrupted()
        loaded = lambda path: (str(path), json.loads(Path(path).read_text()))
        with mock.patch.object(proton.bridge, '_load_receipt', loaded), self.assertRaises(proton.bridge.ProvisionError):
            proton.recover(self.layout, folder, 'local_lender', 'lender', chain_factory=Cas(calls, fail={'recover': 1}),
                           guest_factory=lambda run: Updating(calls, run, RESTARTED), clock=self.clock)
        self.assertEqual(builder['entry'], 'synthetic-same-session-update')
        self.assertEqual([call[0] for call in calls].count('export'), 1)
        self.assertNotIn('cleanup', [call[0] for call in calls])
        self.assertEqual(self.lock().status()['state'], 'blocked')

    def test_a_failed_builder_step_is_never_retried(self):
        with self.assertRaises(proton.bridge.ProvisionError):
            self.recover(RESTARTED, fail=0, chain=Chain(self.calls, fail={'export': 1}))
        self.assertNotIn('restart_keyring', [call[0] for call in self.calls])

    def test_after_a_carry_back_the_retry_only_cleans_up(self):
        folder, result = self.recover(RESTARTED, fail=0, chain=Chain(self.calls, fail={'cleanup': 1}))
        names = [call[0] for call in self.calls]
        self.assertEqual(names, ['stop_app', 'export', 'recover', 'carry_back', 'cleanup', 'restart_keyring',
                                 'cleanup', 'remove_brokers'])
        self.assertTrue(result['recovered'])

    def test_a_later_check_never_hides_an_earlier_restart(self):
        folder, _ = self.recover(RESTARTED, fail=1)
        answering = {'restarted': False, 'busName': ':1.77', 'reason': 'the live keyring daemon still answers'}
        proton.restart_dead_keyring(KeyringGuest(self.calls, self.run_dir, answering), folder)
        self.assertEqual([r['restarted'] for r in self.restarts(folder)], [True, False])



class LiveKeyringRestart(unittest.TestCase):
    """nightly_desktop_guest.restart_live_keyring against a scripted guest; no VM or keyring."""

    DESKTOP = {'owner': ':1.9', 'pid': 900, 'provider': 'ksecretd'}

    def restart(self, found, secret_service=':1.40', status=None, owners=None):
        sys.path.insert(0, str(ROOT))
        from tools.lab import nightly_desktop_guest as guest
        info = {'secret_service': secret_service} if secret_service else {}
        scripts, written = [], []
        owners = iter(owners or [self.DESKTOP, self.DESKTOP])
        def session(run, body, timeout=60):
            scripts.append(body)
            if 'control-directory' in body and 'NameHasOwner' in body:
                return json.dumps(found)
            if 'GetNameOwner' in body:
                return json.dumps(next(owners))
            if 'gnome-keyring-daemon' in body:
                return json.dumps({'pid': 4242, 'start': '991'})
            if 'ListNames' in body:
                return json.dumps([':1.77'])
            return json.dumps(status or {'provider': 'gnome-keyring-d', 'label': 'putgd lab', 'locked': False,
                                         'default': '/org/freedesktop/secrets/collection/putgd_5flab'})
        run = tempfile.TemporaryDirectory()
        self.addCleanup(run.cleanup)
        with mock.patch.object(guest.lab, 'verify_owned_guest'), mock.patch.object(guest.lab, 'put'), \
                mock.patch.object(guest.lab, 'state', return_value=info), \
                mock.patch.object(guest.lab, 'write_json', lambda path, value: written.append(dict(value))), \
                mock.patch.object(guest.lab, 'guest_session', session):
            try:
                return guest.restart_live_keyring(run.name), scripts, written
            except guest.KeyringRestartRefused as error:
                return error, scripts, written

    def started(self, scripts):
        return [body for body in scripts if 'gnome-keyring-daemon' in body]

    def test_a_dead_daemon_starts_again_on_its_own_files_and_the_run_names_its_new_connection(self):
        record, scripts, written = self.restart({'owned': False, 'daemons': [], 'data': True})
        self.assertEqual((record['restarted'], record['previousBusName'], record['busName']), (True, ':1.40', ':1.77'))
        start = self.started(scripts)
        self.assertEqual(len(start), 1)
        self.assertIn('if False:', start[0])  # the existing folders are reused, never made afresh
        # The new daemon loads the blank collection locked; it is opened on its new connection.
        unlock = [body for body in scripts if body.endswith('lab_keyring.py --unlock')]
        self.assertEqual(len(unlock), 1)
        self.assertIn("SECRET_SERVICE_BUS_NAME=:1.77", unlock[0])
        self.assertEqual(written, [{'secret_service': ':1.77'}])

    def test_a_daemon_that_answers_or_still_serves_the_folder_is_never_replaced(self):
        record, scripts, written = self.restart({'owned': True, 'daemons': [4100], 'data': True})
        self.assertFalse(record['restarted'])
        record, scripts, written = self.restart({'owned': False, 'daemons': [4100], 'data': True})
        self.assertIsInstance(record, RuntimeError)
        record, scripts, more = self.restart({'owned': False, 'daemons': [], 'data': False})
        self.assertIsInstance(record, RuntimeError)
        self.assertEqual((self.started(scripts), written, more), ([], [], []))

    def test_the_run_names_the_new_connection_only_after_it_is_the_unlocked_lab_collection(self):
        record, _, written = self.restart({'owned': False, 'daemons': [], 'data': True},
                                          status={'label': 'Login', 'locked': True})
        self.assertIsInstance(record, RuntimeError)
        self.assertEqual(written, [])

    def test_the_desktop_secret_service_must_be_up_before_and_unchanged_after(self):
        dead = {'owner': None, 'pid': None, 'provider': None}
        record, scripts, written = self.restart({'owned': False, 'daemons': [], 'data': True}, owners=[dead])
        self.assertIsInstance(record, RuntimeError)
        self.assertEqual((self.started(scripts), written), ([], []))
        taken = {'owner': ':1.77', 'pid': 4242, 'provider': 'gnome-keyring-d'}
        record, scripts, written = self.restart({'owned': False, 'daemons': [], 'data': True}, owners=[self.DESKTOP, taken])
        self.assertIsInstance(record, RuntimeError)
        self.assertEqual(written, [])
        # The daemon this restart started is ended, by its pid and start time.
        self.assertIn('kill -TERM 4242', scripts[-1])
        self.assertIn('= 991 ]', scripts[-1])

    def test_a_daemon_whose_connection_never_shows_is_ended(self):
        sys.path.insert(0, str(ROOT))
        from tools.lab import nightly_desktop_guest as guest
        scripts = []
        def session(run, body, timeout=60):
            scripts.append(body)
            return json.dumps({'pid': 4242, 'start': '991'} if 'gnome-keyring-daemon' in body else [])
        with mock.patch.object(guest.lab, 'guest_session', session), mock.patch('time.monotonic', side_effect=[0, 0, 99]):
            with self.assertRaises(RuntimeError):
                guest._start_live_keyring('/synthetic/run', fresh=False)
        self.assertIn('kill -TERM 4242', scripts[-1])

    def test_a_guest_on_its_desktop_secret_service_has_nothing_to_restart(self):
        record, scripts, _ = self.restart({}, secret_service=None)
        self.assertIsNone(record)
        self.assertEqual(scripts, [])


class Resident:
    """A headless lab resident whose setup jobs end with synthetic outcomes."""

    def __init__(self, outcomes, folder='folder-uid'):
        self.outcomes, self.patches = outcomes, []
        self.settings = {'accountRootUid': '', 'folderUid': folder, 'folderName': 'putgd-lab-d69-check'}

    def setup(self, kind, params):
        return self.outcomes.get(kind, {'state': 'completed', 'result': {}})

    def patch_profile(self, changes):
        self.patches.append(changes)
        self.settings.update(changes)

    def profile(self):
        return {}, {'settings': self.settings}


class Checks(LendTest):
    keyring = {'provider': 'gnome-keyring-d', 'default': '/org/freedesktop/secrets/collection/putgd_lab',
               'label': 'putgd lab', 'locked': False}

    def check(self, outcomes, **options):
        resident = Resident(outcomes)
        with mock.patch.object(proton, 'headless', lambda layout, registry, keychain: _context(resident)), \
                mock.patch.object(proton.keyrings, 'secret_service', lambda: self.keyring):
            return proton.check(self.layout, 'local_checker', 'checker', clock=self.clock, heartbeat=False,
                                **options), resident

    def test_a_passing_check_records_the_account_and_releases_the_lock(self):
        outcome, resident = self.check({'inspectAccount': {'state': 'completed', 'result': {
            'accountRootUid': 'synthetic-root', 'accountEmail': 'lab@example.invalid'}}})
        self.assertEqual((outcome['state'], outcome['passed']), ('ok', True))
        registry = proton.read_registry(self.layout)
        self.assertEqual((registry['session'], registry['account']), ('ok', 'lab@example.invalid'))
        self.assertEqual(resident.patches, [{'accountRootUid': 'synthetic-root'}])
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_a_passing_check_of_an_old_app_carries_the_warning_in_its_json_only(self):
        registry = proton.read_registry(self.layout)
        registry['app'] = {'version': {'version': '26.1001.1-nightly', 'baseVersion': '26.1001.1'}}  # 22 days before the clock
        proton.write_registry(self.layout, registry)
        with mock.patch('sys.stderr') as stderr:
            outcome, _ = self.check({'inspectAccount': {'state': 'completed', 'result': {}}})
        self.assertTrue(outcome['passed'])
        self.assertIn('install-app FILE', outcome['warning'])
        self.assertEqual(proton.read_registry(self.layout)['lastCheck']['warning'], outcome['warning'])
        stderr.write.assert_not_called()

    def test_a_lost_session_is_reported_with_the_sign_in_again_action(self):
        failed = {'inspectAccount': {'state': 'failed', 'error': {'code': 'authentication_required'}}}
        with self.assertRaises(proton.SessionFailure) as raised:
            self.check(failed)
        self.assertIn('signs in again on this builder only', str(raised.exception))
        registry = proton.read_registry(self.layout)
        self.assertEqual((registry['session'], registry['lastCheck']['passed']), ('signed_out', False))
        status = proton.status(self.layout)['session']
        self.assertEqual(status['state'], 'signed_out')
        self.assertIn('signs in again', status['action'])
        self.assertEqual(self.lock().status()['state'], 'free')

    def test_a_locked_keyring_is_not_reported_as_a_lost_session(self):
        failed = {'testDestination': {'state': 'failed', 'error': {'code': 'keychain_unavailable'}}}
        with self.assertRaises(proton.SessionFailure):
            self.check(failed)
        self.assertEqual(proton.read_registry(self.layout)['session'], 'keychain_unavailable')
        self.assertEqual(proton.diagnose('rate_limited')['state'], 'service_error')

    def test_a_session_hidden_by_oo7s_locked_login_names_the_keyring_unit_not_a_sign_in(self):
        # oo7 restarted (a gdm re-login) and putgd-lab-keyring.service didn't move the default back.
        self.keyring = {'provider': 'oo7-daemon', 'default': '/org/freedesktop/secrets/collection/login',
                        'label': 'Login', 'locked': True}
        failed = {'inspectAccount': {'state': 'failed', 'error': {'code': 'authentication_required'}}}
        with self.assertRaises(proton.SessionFailure) as raised:
            self.check(failed)
        self.assertIn('putgd-lab-keyring.service did not run', str(raised.exception))
        self.assertNotIn('signs in again', str(raised.exception))
        last = proton.read_registry(self.layout)['lastCheck']
        self.assertEqual((last['state'], last['error']), ('keychain_unavailable', 'keychain_unavailable'))
        self.assertIn('Login', last['reason'])

    def test_keepalive_skips_while_the_session_is_lent(self):
        self.lock().acquire('lender', 'local_lender', 'lend', 30)
        self.assertIn('held by lender', proton.keepalive(self.layout, clock=self.clock)['skipped'])
        self.lock().release('local_lender', verified_clean=True)
        with mock.patch.object(proton, 'headless', lambda layout, registry, keychain: _context(Resident({}))):
            later = lambda: START + datetime.timedelta(minutes=5)
            self.assertEqual(proton.keepalive(self.layout, clock=later)['state'], 'ok')
        self.assertEqual(proton.proton_lock(self.layout, 'd69', later).status()['last']['owner'], 'proton-keepalive')


def _context(value):
    import contextlib
    return contextlib.nullcontext(value)


class Sweep:
    """Stands in for proton_links.ts: answers the listing, then revokes the indexes it is sent."""

    def __init__(self, test, links, account=True, complete=True):
        self.test, self.requests = test, []
        self.replies = [{'ok': True, 'accountMatches': account, 'complete': complete, 'sharedNodes': len(links),
                         'unreadable': 0 if complete else 1, 'links': links}]
        self.pid = 4242
        self.stdin, self.stdout = self, self

    def __call__(self, command, **options):
        # While the sweep runs it holds the application's account lock, naming its own process.
        lock = list(proton.ACCOUNT_LOCKS.glob('*.lock'))
        self.test.assertEqual(len(lock), 1)
        self.test.assertIn(self.pid, options['pass_fds'] and [self.pid])
        return self

    def write(self, text):
        request = json.loads(text)
        self.requests.append(request)
        if 'revoke' in request:
            self.replies.append({'ok': True, 'results': [{'index': index, 'revoke': 'revoked'} for index in request['revoke']]})

    def flush(self):
        pass

    def close(self):
        if None not in self.requests:  # input closed without a revoke list: the script answers no results
            self.replies.append({'ok': True, 'results': []})
        self.requests.append(None)

    def readline(self):
        return json.dumps(self.replies.pop(0)) + '\n' if self.replies else ''

    def poll(self):
        return 0

    def wait(self, timeout=None):
        return 0


class LinkSweep(LendTest):
    """The stale-link sweep (#2412). The account is also Patrick's own put.gd destination: only links
    in lab folders, old enough not to be a running lab's, are revoked, and nothing it keeps holds a link."""

    OLD, YOUNG = '2026-10-01T00:00:00.000Z', (START - datetime.timedelta(hours=11, minutes=58)).isoformat()

    def setUp(self):
        super().setUp()
        self.tree = Path(self.layout.root) / 'helper-source'
        (self.tree / Path(proton.BUN).parent).mkdir(parents=True)
        (self.tree / 'account.ts').write_text('')
        (self.tree / proton.BUN).write_text('')
        locks = mock.patch.object(proton, 'ACCOUNT_LOCKS', Path(self.layout.root) / 'account-locks')
        locks.start()
        self.addCleanup(locks.stop)
        # What really runs on this machine says nothing about the sweep: a session may be lent beside the tests.
        lent = mock.patch.object(proton, 'lend_processes', lambda: [])
        lent.start()
        self.addCleanup(lent.stop)
        registry = proton.read_registry(self.layout)
        # Even a profile that selected `put.gd` never makes it a lab folder.
        registry.update(account='lab@example.invalid', lastCheck={'folderName': 'put.gd'})
        proton.write_registry(self.layout, registry)

    def sweep(self, fake, **options):
        return proton.sweep_links(self.layout, 'local_sweeper', 'sweeper', str(self.tree), clock=self.clock,
                                  heartbeat=False, start=fake, **options)

    def link(self, index, folder, created=OLD, top=True, **extra):
        return dict(index=index, name=f'file{index}.png', folder=folder, topFolder=top, created=created, **extra)

    def test_nothing_is_swept_while_a_session_is_lent(self):
        fake = Sweep(self, [self.link(0, 'putgd-tier1-' + 'a' * 32)])
        with mock.patch.object(proton, 'lend_processes', lambda: [4242]), self.assertRaisesRegex(proton.LabFailure, 'The session is lent'):
            self.sweep(fake)
        self.assertEqual(fake.requests, [])

    def test_only_old_links_in_lab_folders_are_revoked_and_none_is_kept_as_a_link(self):
        links = [self.link(0, 'put.gd'),                                             # Patrick's own folder
                 self.link(1, 'putgd-lab-d69-check-2026-10-23T213912Z', url='https://drive.proton.me/urls/SYNTHETIC#key'),
                 self.link(2, 'putgd-tier1-' + 'a' * 32),
                 self.link(3, 'putgd-lab-m74-20261029T101500Z', created=self.YOUNG),  # maybe a running lab's
                 self.link(4, 'putgd-tier1-' + 'b' * 32, top=False),                  # not directly in My files
                 self.link(5, 'deps1130-20261130064852')]
        fake = Sweep(self, links)
        record = self.sweep(fake)
        self.assertEqual(fake.requests[0], {'reference': 'putgd/proton/lab-d69', 'account': 'lab@example.invalid'})
        self.assertEqual(fake.requests[1], {'revoke': [1, 2]})
        self.assertEqual([(link['name'], link['revoke']) for link in record['links']],
                         [('file1.png', 'revoked'), ('file2.png', 'revoked'), ('file3.png', 'kept')])
        self.assertEqual((record['revoked'], record['outsideLabFolders'], record['failed']), (2, 3, 0))
        self.assertEqual(record['labFolders'], list(proton.LAB_FOLDERS))
        text = self.layout.registry.read_text()
        self.assertNotIn('https://', text)
        self.assertEqual(list(proton.ACCOUNT_LOCKS.iterdir()), [])
        self.assertEqual(sorted(path.name for path in self.tree.iterdir()), ['account.ts', 'node_modules'])
        self.assertEqual(self.lock().status()['state'], 'free')
        self.assertFalse(proton.sweep_due(proton.read_registry(self.layout), self.clock))
        with self.assertRaises(proton.LabFailure):
            self.sweep(Sweep(self, links), older_than=1)

    def test_another_account_revokes_nothing_and_an_incomplete_list_is_not_a_clean_sweep(self):
        other = Sweep(self, [self.link(0, 'putgd-lab-d69-check-2026-10-23T213912Z')], account=False)
        with self.assertRaises(proton.LabFailure):
            self.sweep(other)
        self.assertFalse([request for request in other.requests if request and 'revoke' in request])
        self.assertTrue(proton.sweep_due(proton.read_registry(self.layout), self.clock))
        # What could be read is still swept, but a list with unreadable items never counts as clean.
        with self.assertRaises(proton.LabFailure):
            self.sweep(Sweep(self, [self.link(0, 'putgd-lab-d69-check-2026-10-23T213912Z')], complete=False))
        self.assertTrue(proton.sweep_due(proton.read_registry(self.layout), self.clock))
        listed = Sweep(self, [self.link(0, 'putgd-lab-d69-check-2026-10-23T213912Z')])
        self.sweep(listed, revoke=False)
        self.assertFalse([request for request in listed.requests if request and 'revoke' in request])
        self.assertTrue(proton.sweep_due(proton.read_registry(self.layout), self.clock))

    def test_a_sweep_process_that_does_not_exit_keeps_the_lock_held_and_blocked(self):
        hung = Sweep(self, [])
        hung.pid = os.getpid()  # a process that is still alive
        hung.wait = mock.Mock(side_effect=subprocess.TimeoutExpired('bun', proton.SWEEP_SECONDS))
        with self.assertRaises(proton.SweepLeftRunning):
            self.sweep(hung)
        state = self.lock().status()
        self.assertEqual(state['lock']['session'], 'local_sweeper')
        self.assertIn(proton.SWEEP_RUNNING, state['blocked'])
        self.assertEqual(len(list(proton.ACCOUNT_LOCKS.glob('*.lock'))), 1)  # still naming that process
        # Not even the same session may use the session again while that process lives.
        with self.assertRaisesRegex(proton.LabFailure, 'still running'):
            self.lend(session='local_sweeper')


class CommandLine(LendTest):
    def test_lend_takes_its_options_anywhere_and_the_test_command_after_the_separator(self):
        seen = {}
        def lend(layout, run, session, owner, purpose, command, guest_reference=None):
            seen.update(run=run, session=session, owner=owner, purpose=purpose, command=command)
            return {}
        with mock.patch.object(proton, 'lend', lend), mock.patch('sys.stdout'):
            self.assertEqual(proton.main(['lend', '/runs/r1', '--session', 'local_a', '--owner', 'o', '--purpose',
                                          'p', '--', 'python3', 'smoke.py', '--flag']), 0)
        self.assertEqual(seen, {'run': '/runs/r1', 'session': 'local_a', 'owner': 'o', 'purpose': 'p',
                                'command': ['python3', 'smoke.py', '--flag']})


class Registry(unittest.TestCase):
    def test_reference_is_per_builder_and_the_registry_is_private_nonsecret_json(self):
        self.assertEqual(proton.reference_for('m74'), 'putgd/proton/lab-m74')
        with self.assertRaises(proton.LabFailure):
            proton.reference_for('workstation')
        with tempfile.TemporaryDirectory() as folder:
            layout = proton.Layout(Path(folder) / 'proton', Path(folder) / 'locks')
            self.assertIsNone(proton.read_registry(layout))
            proton.write_registry(layout, {'schema': 1, 'host': 'f44', 'reference': 'putgd/proton/lab-f44'})
            self.assertEqual(proton.read_registry(layout)['reference'], 'putgd/proton/lab-f44')
            self.assertEqual(layout.registry, Path(folder) / 'locks' / 'proton-registry.json')
            self.assertEqual(layout.locks.stat().st_mode & 0o777, 0o700)
            layout.registry.write_text('{"schema": 2}')
            with self.assertRaises(proton.LabFailure):
                proton.read_registry(layout)

    def test_profile_environment_is_the_documented_lab_profile(self):
        layout = proton.Layout(Path('/home/patrick/putgd-lab/proton'), Path('/home/patrick/putgd-lab/locks'))
        self.assertEqual(layout.environment(), {'XDG_CONFIG_HOME': '/home/patrick/putgd-lab/proton/config',
                                                'XDG_DATA_HOME': '/home/patrick/putgd-lab/proton/data',
                                                'XDG_STATE_HOME': '/home/patrick/putgd-lab/proton/state'})

    def test_brokers_must_be_owned_and_not_writable_by_others(self):
        with tempfile.TemporaryDirectory() as folder:
            directory = Path(folder)
            for name in proton.BROKERS:
                (directory / name).write_text('#!/bin/sh\n')
                (directory / name).chmod(0o700)
            self.assertEqual(proton.brokers(directory)['qt'], str(directory / 'putgd-lab-secret-bridge'))
            (directory / proton.BROKERS[1]).chmod(0o722)
            with self.assertRaises(proton.LabFailure):
                proton.brokers(directory)
            (directory / proton.BROKERS[1]).unlink()
            (directory / proton.BROKERS[1]).symlink_to(directory / proton.BROKERS[0])
            with self.assertRaises(proton.LabFailure):
                proton.brokers(directory)

    def test_register_guests_records_the_bridge_and_goldens_by_path_and_hash(self):
        with tempfile.TemporaryDirectory() as folder:
            base = Path(folder)
            layout = proton.Layout(base / 'proton', base / 'locks')
            layout.prepare()
            proton.write_registry(layout, {'schema': 1, 'host': 'm74', 'reference': 'putgd/proton/lab-m74'})
            layout.guest_bridge.mkdir(mode=0o700)
            for name in proton.BROKERS:
                (layout.guest_bridge / name).write_text('#!/bin/sh\n')
                (layout.guest_bridge / name).chmod(0o700)
            golden, pins, key = base / 'image.qcow2', base / 'known_hosts', base / 'identity'
            golden.write_bytes(b'synthetic golden')
            pins.write_text('[127.0.0.1]:22220 ssh-ed25519 AAAA\n')
            key.write_text('synthetic key')
            guests = proton.register_guests(layout, key, [('gnome-wayland', golden, pins)], 'lender')
            self.assertEqual(proton.read_registry(layout)['guests'], guests)
            self.assertEqual(guests['bootstrapKey'], str(key))
            self.assertEqual(sorted(guests['bridge']), sorted(proton.BROKERS))
            self.assertEqual(guests['goldens'], [{'path': str(golden), 'bytes': 16, 'profile': 'gnome-wayland',
                                                  'sha256': proton.lab.hash_file(golden), 'knownHosts': str(pins)}])
            self.assertNotIn('synthetic key', layout.registry.read_text())
            with self.assertRaises(proton.LabFailure):
                proton.register_guests(layout, key, [('gnome-wayland', base / 'missing.qcow2', pins)])
            (layout.guest_bridge / proton.BROKERS[0]).chmod(0o722)
            with self.assertRaises(proton.LabFailure):
                proton.register_guests(layout, key, [('gnome-wayland', golden, pins)])

    def test_processes_are_matched_by_exact_environment_value(self):
        pids = proton.processes_with('PUTGD_SYNTHETIC_UNUSED', 'value-that-no-process-has')
        self.assertEqual(pids, [])


smoke_spec = importlib.util.spec_from_file_location('proton_lend_smoke', ROOT / 'tools/lab/proton_lend_smoke.py')
smoke = importlib.util.module_from_spec(smoke_spec)
smoke_spec.loader.exec_module(smoke)


class SmokeCheck(unittest.TestCase):
    def smoke(self, scope):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        test = smoke.Smoke(folder.name, BORROWED)
        test.setup = mock.Mock(return_value={'testScope': scope})
        return test

    def test_check_account_and_folder_runs_test_connection_and_records_its_scope(self):
        test = self.smoke('account-folder')
        with mock.patch('sys.stdout'):
            test.check()
        test.setup.assert_called_once_with('testDestination')
        self.assertEqual(test.result['testScope'], 'account-folder')
        self.assertEqual(test.result['steps'][-1]['step'], 'checked')

    def test_an_account_only_check_does_not_pass(self):
        test = self.smoke('account')
        with mock.patch('sys.stdout'), self.assertRaises(smoke.lab.LabError):
            test.check()


def standin_process(path, **kwargs):
    """A live process whose executable is `path` and whose name is its basename.

    Not a copy of `sleep`: where coreutils is one multicall binary (uutils, the default on
    Ubuntu 26.04) a copy under another name exits with "unknown program", and the test would
    then inspect a dead process. A copy of the shell blocks on its stdin and ignores argv[0].
    """
    shutil.copy(shutil.which('sh'), path)
    process = subprocess.Popen([str(path), '-c', 'read line'], stdin=subprocess.PIPE, **kwargs)
    deadline = time.monotonic() + 5
    # Its environment can be read a moment later than its executable: until then the file is empty.
    while ((Path(f'/proc/{process.pid}/exe').resolve() != Path(path).resolve() or not Path(f'/proc/{process.pid}/environ').read_bytes())
           and time.monotonic() < deadline):
        time.sleep(.01)
    if process.poll() is not None or Path(f'/proc/{process.pid}/exe').resolve() != Path(path).resolve():
        process.kill()
        process.wait()
        raise AssertionError('stand-in process did not start as ' + str(path))
    return process


class LabAppAge(unittest.TestCase):
    """A lab app whose helper has no keychain retry is never started; an old one is named (#2313)."""

    def resident(self, base_version):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root)
        (root / 'AppRun').touch()
        registry = {'app': {'root': str(root), 'version': {'baseVersion': base_version}}}
        return proton.Resident(proton.Layout(root / 'lab', root / 'locks'), registry, {}, root)

    def test_an_app_from_before_the_keychain_retry_is_not_started_and_the_refresh_is_named(self):
        for old in ('26.1023.1058', '26.1112.9999', '', 'dev'):
            resident = self.resident(old)
            with self.subTest(old=old), mock.patch.object(proton.subprocess, 'Popen') as popen, \
                    self.assertRaisesRegex(proton.LabFailure, 'install-app FILE'):
                resident.start('headless')
            popen.assert_not_called()

    def test_an_old_app_can_still_be_reached_to_quit_it(self):
        resident = self.resident('26.1023.1058')
        with mock.patch.object(resident, 'cli') as cli:
            self.assertEqual(resident.quit([]), [])
        cli.assert_called_once_with('ui.quit', timeout=15)

    def test_an_app_with_the_keychain_retry_is_accepted(self):
        for current in ('26.1113.4757', '26.1203.8061', '27.101.1'):
            with self.subTest(current=current):
                proton.require_current_app({'baseVersion': current})

    def test_an_app_more_than_two_weeks_old_is_warned_about(self):
        today = datetime.date(2026, 12, 3)
        self.assertIsNone(proton.stale_app_warning({'baseVersion': '26.1119.1'}, today))
        self.assertIn('15 days', proton.stale_app_warning({'baseVersion': '26.1118.1'}, today))
        self.assertIsNone(proton.stale_app_warning({'baseVersion': 'dev'}, today))


class QuitResidents(unittest.TestCase):
    def test_collection_waits_for_provider_processes_but_not_a_clipboard_keeper(self):
        """A resident or provider helper delays collection; a keeper does not."""
        for name, remains in [('putgd', True), ('putgd-proton', True), ('putgd-clipboard-keeper', False)]:
            with self.subTest(name=name), tempfile.TemporaryDirectory(prefix='pg-w-') as temp:
                root = Path(temp)
                child = standin_process(root/name)
                try:
                    (root/'pid').write_text(str(child.pid))
                    # Restrict real pgrep to our child, preserving its actual name matching.
                    (root/'pgrep').write_text('#!/bin/sh\nexec '+shutil.which('pgrep')+' "$@" -F "$FIXTURE_PID"\n')
                    (root/'pgrep').chmod(0o755)
                    def ssh(run, command):
                        """Execute process probes against this fixture PID only."""
                        if command == proton.QUIT_RESIDENTS:
                            return ''  # An unresponsive resident must still prevent collection.
                        return subprocess.check_output(['sh', '-c', command], text=True,
                            env=dict(os.environ, PATH=f"{root}:{os.environ['PATH']}", FIXTURE_PID=str(root/'pid')))
                    with mock.patch.object(proton.lab, 'state', return_value={}), mock.patch.object(proton.lab, 'cli'), mock.patch.object(proton.lab, 'ssh', side_effect=ssh):
                        guest = proton.Guest(root)
                        if remains:
                            with self.assertRaises(proton.LabFailure):
                                guest.stop_app(timeout=.05)
                        else:
                            guest.stop_app(timeout=.05)
                finally:
                    child.kill()
                    child.wait()
                    child.stdin.close()

    def test_a_private_resident_is_quit_with_its_own_environment(self):
        with tempfile.TemporaryDirectory(prefix='pg-q-') as temp:
            root = Path(temp)
            (root/'bin').mkdir()
            (root/'bin/putgd-cli').write_text('#!/bin/sh\necho "$XDG_RUNTIME_DIR $1" > "$MARK"\n')
            (root/'bin/putgd-cli').chmod(0o755)
            resident = standin_process(root/'bin/putgd', env={'XDG_RUNTIME_DIR': str(root/'private dir')})
            self.addCleanup(resident.stdin.close)
            self.addCleanup(resident.wait)
            self.addCleanup(resident.kill)
            # A stand-in pgrep: only this test's process, never a real resident on this machine.
            (root/'pgrep').write_text(f'#!/bin/sh\necho {resident.pid}\n')
            (root/'pgrep').chmod(0o755)
            subprocess.run(['sh', '-c', proton.QUIT_RESIDENTS], check=True,
                           env=dict(os.environ, PATH=f"{root}:{os.environ['PATH']}", MARK=str(root/'mark')))
            self.assertEqual((root/'mark').read_text().strip(), f"{root/'private dir'} ui.quit")



class Oo7LabKeyring(unittest.TestCase):
    """oo7's lab collection: only `putgdlab` is touched, and an unknown daemon gets none of the calls."""
    LOGIN = '/org/freedesktop/secrets/collection/login'

    class GLib:
        @staticmethod
        def Variant(signature, value):
            return (signature, value)

    def daemon(self, refuse=None):
        calls = []

        def call(path, interface, method, parameters, reply):
            calls.append(repr((path, method, parameters)))
            if method == refuse:
                raise RuntimeError('Incorrect secret')
            if method == 'OpenSession':
                return (('s', ''), '/org/freedesktop/secrets/session/s1')
            if method == 'Get':
                prop = parameters[1][1]
                return ([proton.keyrings.OO7_LAB_PATH, self.LOGIN],) if prop == 'Collections' else (True,)
            return ()
        return calls, call

    def test_only_the_lab_collection_is_opened_and_a_refused_step_is_named(self):
        calls, call = self.daemon()
        opened = lambda: {'default': proton.keyrings.OO7_LAB_PATH, 'locked': False}
        reply = proton.keyrings.oo7_lab_collection(call, self.GLib, self.LOGIN, opened)
        self.assertEqual((reply['collection'], reply['previousDefault']), (proton.keyrings.OO7_LAB_PATH, self.LOGIN))
        self.assertTrue(any('UnlockWithMasterPassword' in c for c in calls))
        self.assertFalse([c for c in calls if '/collection/login' in c])
        _, refusing = self.daemon(refuse='UnlockWithMasterPassword')
        with self.assertRaisesRegex(proton.keyrings.KeyringFailure, 'oo7 UnlockWithMasterPassword failed: Incorrect'):
            proton.keyrings.oo7_lab_collection(refusing, self.GLib, self.LOGIN, opened)

    def test_an_unknown_secret_service_stops_before_any_call(self):
        # busctl status failed: provider unknown must never fall through to gnome-keyring's empty password.
        with mock.patch.object(proton.keyrings, 'secret_service', lambda: {'provider': None}), \
                mock.patch.dict(sys.modules, {'gi': None}):
            with self.assertRaisesRegex(proton.keyrings.KeyringFailure, 'unknown'):
                proton.keyrings.lab_keyring()

    def test_read_alias_activates_the_daemon_before_the_owner_is_read(self):
        # busctl status never activates a service; a daemon not yet running answers only after ReadAlias.
        running = []

        def run(command, **_):
            if 'ReadAlias' in command:
                running.append(True)
                return subprocess.CompletedProcess(command, 0, 'o "/"\n', '')
            if command[2] == 'status':
                return subprocess.CompletedProcess(command, 0, 'Comm=oo7-daemon\n' if running else '', '')
            return subprocess.CompletedProcess(command, 1, '', '')
        self.assertEqual(proton.keyrings.secret_service(run)['provider'], 'oo7-daemon')

    def test_nixpkgs_wrapped_gnome_keyring_is_gnome_keyring(self):
        # v26.1220.8981-nightly: both NixOS rows' Proton lends stopped at prepare_keyring, because
        # NixOS runs bin/.gnome-keyring-daemon-wrapped, whose process name is .gnome-keyring-.
        def status(comm, exe):
            def run(command, **_):
                if command[2] == 'status':
                    return subprocess.CompletedProcess(command, 0, f'PID=766\nComm={comm}\nExe={exe}\n', '')
                return subprocess.CompletedProcess(command, 0, 'o "/"\n', '')
            return proton.keyrings.secret_service(run)['provider']
        store = '/nix/store/zv5xc1qja367iz7f09vs08xbqin3h6w3-gnome-keyring-50.0/bin/'
        self.assertEqual(status('.gnome-keyring-', store+'.gnome-keyring-daemon-wrapped'), 'gnome-keyring-d')
        self.assertEqual(status('gnome-keyring-d', '/usr/bin/gnome-keyring-daemon'), 'gnome-keyring-d')
        # A shorter program keeps part of -wrapped in its process name.
        self.assertEqual(status('.oo7-daemon-wra', '/nix/store/x-oo7/bin/.oo7-daemon-wrapped'), 'oo7-daemon')
        self.assertEqual(status('.ksecretd-wrapp', '/nix/store/x-kwallet/bin/.ksecretd-wrapped'), 'ksecretd')
        # Only a wrapper whose own name matches is renamed; anything else stays unknown.
        self.assertEqual(status('.gnome-keyring-', '/usr/bin/other'), '.gnome-keyring-')
        self.assertEqual(status('.evil-wrapped', store+'.gnome-keyring-daemon-wrapped'), '.evil-wrapped')


if __name__ == '__main__':
    unittest.main()
