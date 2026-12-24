"""Controller policy tests; these do not claim graphical desktop acceptance."""
import json
import os
import re
from pathlib import Path
import shlex
import signal
import subprocess
import sys
import tempfile
import threading
import unittest
import uuid
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import nightly_desktops as nightly
from tools.lab.surface_driver.collect import mark_terminal

BUILD = 'a'*40


class FakeGitHub:
    repo = 'owner/repo'
    pinned = dict(number=1, title='Nightly desktop results', node_id='PIN', html_url='https://example.test/1')

    def __init__(self, failure=None):
        self.failure, self.writes = failure, []

    def issues(self): return [self.pinned]+([self.failure] if self.failure else [])

    def issue(self, title, body, existing=None):
        self.writes.append(('issue', title, existing, body))
        return dict(existing or self.pinned, html_url='https://example.test/issue')

    def api(self, path, method='GET', body=None):
        self.writes.append((method, path, body))
        if method == 'GET': return dict(node_id='REPO')
        return dict(html_url='https://example.test/receipt')

    def gh(self, *args):
        return json.dumps(dict(data=dict(node=dict(pinnedIssues=dict(nodes=[dict(issue=dict(id='PIN'))])))))


class NightlyTests(unittest.TestCase):
    def test_hyprlands_event_socket_can_be_reached_below_the_session_root(self):
        # Without it put.gd never hears a reload, and its hotkeys stay gone after an Omarchy theme change.
        instance = '%s_%d_%d' % ('0' * 40, 1797913095, 2**31 - 1)   # commit, start time, random number
        path = nightly.session_root()+'/runtime/hypr/'+instance+'/.socket2.sock'
        self.assertLessEqual(len(path), 107)

    def test_controller_ssh_proof_requires_parent_start_exact_argv_and_executable(self):
        with tempfile.TemporaryDirectory() as tmp:
            proc = Path(tmp)
            def process(pid, parent, start, argv, executable='ssh'):
                path = proc/str(pid)
                path.mkdir()
                (path/'stat').write_text(f'{pid} (name with spaces) S {parent} '+ '0 '*17 + str(start))
                (path/'cmdline').write_bytes(os.fsencode('\0'.join(argv)+'\0'))
                (path/'exe').symlink_to('/usr/bin/'+executable)
                return path
            prefix = ['ssh', '-i', '/private/f44-identity', 'other-host']
            parent = process(10, 1, 90, ['python3', 'nightly_desktops.py'])
            # SSH clients are spawned in controller dispatch threads, not its main thread.
            task = parent/'task/11'
            task.mkdir(parents=True)
            process(31, 10, 100, prefix+['putgd worker'])
            process(32, 20, 101, prefix+['putgd worker'])  # Own worker/unrelated parent.
            process(33, 10, 102, ['ssh', 'unrelated-host', 'putgd'])
            process(34, 10, 103, prefix+['putgd worker'], executable='putgd-ui')
            (task/'children').write_text('31 32 33 34 35')  # 35 exited.
            context = dict(pid=10, start='90', ssh=[prefix])
            with patch.dict(os.environ, PUTGD_NIGHTLY_CONTROLLER=json.dumps(context)), \
                    patch.object(nightly.os, 'getppid', return_value=10):
                self.assertEqual(nightly.controller_ssh_identities(proc=proc), ['process:31:100'])
                (parent/'stat').write_text('10 (reused) S 1 '+ '0 '*17 + '91')
                self.assertEqual(nightly.controller_ssh_identities(proc=proc), [])
            with patch.dict(os.environ, PUTGD_NIGHTLY_CONTROLLER=json.dumps(context)), \
                    patch.object(nightly.os, 'getppid', return_value=20):
                self.assertEqual(nightly.controller_ssh_identities(proc=proc), [])

    def test_controller_ssh_churn_releases_only_other_rows_exact_identities(self):
        from tools.lab import desktop_lock as locks
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            items = []
            desktop = locks.Desktop(root/'putgd-lab/locks', 'd69', inventory=lambda:(list(items), []))
            def item(pid, command, start=100):
                return dict(kind='process', id=str(pid), key=f'process:{pid}:{start}', detail=command)
            # Controller SSH clients inherit DISPLAY and are consequently inventoried.
            with patch.object(locks, 'process_start', return_value='100'):
                observed, _ = locks.collect_inventory(root,
                    run=lambda argv:(0, '31 ssh -i /private/f44-identity remote putgd')
                        if argv[0] == 'pgrep' else (None, ''),
                    environment=lambda pid:{'DISPLAY'}, own=set(), tmp=lambda: None)
            self.assertEqual(observed, [item(31, 'ssh -i /private/f44-identity remote putgd')])
            items.extend(observed)
            with patch.object(nightly.Path, 'home', return_value=root), \
                    patch('tools.lab.desktop_lock.Desktop', return_value=desktop), \
                    patch.object(nightly, 'controller_ssh_identities', return_value=['process:32:100']):
                with nightly.lease('d69', 'owned-session', root):
                    items[:] = [item(32, 'ssh -i /private/f44-identity remote putgd')]
                release = json.loads((root/'lock-release.json').read_text())
                self.assertEqual([i['key'] for i in release['check']['notMine']], ['process:32:100'])
                self.assertFalse(desktop.lock.exists())
                # Own guest, input helper, app, unrelated SSH and a reused PID all block release.
                for leftover in (item(40, 'qemu-system-x86_64 putgd'), item(41, 'host_input.py'),
                                 item(42, 'putgd-ui'), item(43, 'ssh unrelated putgd'),
                                 item(32, 'putgd-ui', start=101)):
                    with self.subTest(leftover=leftover['detail']):
                        items.clear()
                        with self.assertRaises(locks.LockError) as refused:
                            with nightly.lease('d69', 'owned-session', root):
                                items[:] = [leftover]
                        evidence = root/'lock-release-error.json'
                        error = json.loads(evidence.read_text())
                        self.assertEqual(error['message'], str(refused.exception))
                        self.assertEqual(error['details']['check']['left'], [leftover])
                        self.assertEqual(evidence.stat().st_mode & 0o777, 0o600)
                        self.assertTrue(desktop.lock.exists())
                        items.clear()
                        desktop.release('owned-session', verified_clean=True)
                        slot = root/'putgd-lab/locks/tier1-guest.lock.d'
                        self.assertTrue((slot/'retained.json').exists())
                        for name in ('session', 'owner.json', 'retained.json'):
                            (slot/name).unlink()
                        slot.rmdir()

    def test_worker_identity_refuses_live_pid_and_detects_exit_reuse_and_reboot(self):
        owner = dict(worker=nightly.worker_identity())
        self.assertFalse(nightly.previous_worker_gone(owner))
        with patch('tools.lab.desktop_lock.process_start', return_value='different-start'):
            self.assertTrue(nightly.previous_worker_gone(owner))
        with patch('tools.lab.desktop_lock.process_start', return_value=''):
            self.assertFalse(nightly.previous_worker_gone(owner))
        owner['worker']['boot'] = 'previous-boot'
        self.assertTrue(nightly.previous_worker_gone(owner))

    def stale_fixture(self, root, *, live=False, legacy=False, lend=None, missing=True):
        from tools.lab.desktop_lock import Desktop, now_utc
        locks = root/'putgd-lab/locks'
        locks.mkdir(parents=True)
        slot = locks/'tier1-guest.lock.d'
        slot.mkdir(mode=0o700)
        run = root/'work/lab-runs/n12345678'
        evidence = root/'old/row'
        evidence.mkdir(parents=True)
        out = root/'new'
        out.mkdir()
        owner = dict(run=str(run), session='old-nightly', evidence=str(evidence),
                     worker=dict(nightly.worker_identity(), boot='old-boot'))
        if legacy:
            owner.pop('worker')
            nightly.save(evidence/'result.json', dict(session=owner['session'], finishedAt='yesterday'))
        nightly.save(slot/'retained.json', owner)
        (slot/'session').write_text(owner['session'])
        desktop = Desktop(locks, 'd69', inventory=lambda:([], []))
        desktop.acquire('nightly-desktops', owner['session'], 'test', 45)
        if not live:
            record = desktop.state(now_utc())['lock']
            record.update(heartbeat='2020-01-01T00:00:00Z', expires='2020-01-01T00:45:00Z')
            from tools.lab.desktop_lock import render_lock
            desktop.replace(desktop.lock, render_lock(record))
        proton = Desktop(locks, 'd69', inventory=lambda:([], []), resource='proton')
        if lend:
            proton.acquire('nightly-desktops', owner['session'], 'test', 45)
            folder = root/'putgd-lab/proton/receipts/test'
            nightly.save(folder/'lend.json', dict(run=str(run), session=owner['session'], step=lend))
            nightly.save(folder/'provision.json', dict(schema=1, provider='proton', target='guest',
                run=str(run), kind='chain_guest', credentialReference=dict(mode='keychain',
                reference='putgd-lab-11111111-1111-4111-8111-111111111111'), state='cleanup_pending', cleanupAllowed=True))
        if not missing:
            run.mkdir(parents=True)
            (run/'state.json').write_text('{}')
        return slot, out, owner, desktop, proton

    def test_dead_slot_missing_run_recovers_checked_leases_and_archives_owner(self):
        for legacy in (False, True):
            with self.subTest(legacy=legacy), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                slot, out, owner, desktop, proton = self.stale_fixture(root, legacy=legacy, lend='carried_back')
                with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                        patch('tools.lab.desktop_lock.Desktop', side_effect=lambda *a, **kw:
                              proton if kw.get('resource') == 'proton' else desktop):
                    nightly.recover_stale_guest(dict(host='d69'), out)
                self.assertFalse(slot.exists())
                self.assertEqual(desktop.status()['state'], 'free')
                self.assertEqual(proton.status()['state'], 'free')
                archived = list((root/'putgd-lab/locks/history/recovered').glob('*-n12345678-*.json'))
                record = json.loads(archived[0].read_text())
                # The record keeps the slot's own files and says why the slot could go.
                self.assertEqual((record['owner'], record['recoveredBy']), (owner, 'nightly'))
                # Names only: file contents never reach history, only the validated owner.
                self.assertEqual(record['slotFiles'], ['session', 'retained.json'])
                self.assertEqual((record['cleared']['guest'], record['cleared']['protonLend']),
                                 ('run directory already gone', 'carried_back'))
                self.assertTrue(record['desktopRelease'])

    def test_live_foreign_and_unresolved_baton_are_never_released(self):
        for mode in ('live', 'foreign', 'unresolved', 'worker-live'):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                slot, out, owner, desktop, proton = self.stale_fixture(root, live=mode == 'live',
                    lend='provisioned' if mode == 'unresolved' else None)
                if mode == 'foreign':
                    from tools.lab.desktop_lock import render_lock, now_utc
                    record = desktop.state(now_utc())['lock']
                    desktop.replace(desktop.lock, render_lock(dict(record, session='other-session')))
                if mode == 'worker-live':
                    nightly.save(slot/'retained.json', dict(owner, worker=nightly.worker_identity()))
                with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                        patch('tools.lab.desktop_lock.Desktop', side_effect=lambda *a, **kw:
                              proton if kw.get('resource') == 'proton' else desktop), \
                        patch.object(nightly, 'retire') as retire, patch.object(nightly, 'command') as command:
                    with self.assertRaises(nightly.NotRun):
                        nightly.recover_stale_guest(dict(host='d69'), out)
                retire.assert_not_called()
                command.assert_not_called()
                self.assertTrue(slot.exists())
                self.assertNotEqual(desktop.status()['state'], 'free')

    def test_owned_recovery_calls_bounded_proton_recover_then_guarded_retirement(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.stale_fixture(root, lend='carried_back', missing=False)
            folder = root/'putgd-lab/proton/receipts/test'
            def recovered(*args, **kwargs):
                self.assertEqual(kwargs['timeout'], 120)
                self.assertIn('recover', args[0])
                nightly.save(folder/'lend.json', dict(run=owner['run'], session=owner['session'], step='recovered'))
            with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                    patch('tools.lab.desktop_lock.Desktop', side_effect=lambda *a, **kw:
                          proton if kw.get('resource') == 'proton' else desktop), \
                    patch.object(nightly, 'retire') as retire, patch.object(nightly, 'command', side_effect=recovered):
                nightly.recover_stale_guest(dict(host='d69'), out)
            retire.assert_called_once_with(Path(owner['run']), Path(owner['evidence']), {})
            self.assertFalse(slot.exists())


    def test_recovery_retires_only_when_every_cleanup_error_is_guest_local(self):
        """The receipt says which errors only the guest holds; the wording of a message decides nothing."""
        four = ['notification monitor cleanup unavailable',
                'resident quit transport unavailable; private session retained',
                'previous clipboard restoration unavailable; private session retained',
                'exact mirrored KWin entry cleanup refused; private session retained']
        cases = {
            'one guest-unreachable error': (four[1:2], four[1:2], {}, True),
            'four errors, the whole close unreachable': (four, four, {}, True),
            'one error the guest answered': (four, four[:3], {}, False),
            'unknown cleanup': (['fixture cleanup failed; publication outstanding'], four, {}, False),
            'no structured record': (four[1:2], None, {}, False),
            'unresolved live cleanup': (four, four, {'unresolved_live_cleanup': True}, False),
            'live cleanup flag without errors': ([], [], {'unresolved_live_cleanup': True}, False),
        }
        for name, (errors, local, extra, safe) in cases.items():
            with self.subTest(name), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                slot, out, owner, desktop, proton = self.stale_fixture(root, missing=False)
                environment = dict(cleanup_errors=errors, private_cleanup='not-owned-or-retained', **extra)
                if local is not None:
                    environment['guest_local_cleanup'] = local
                nightly.save(Path(owner['evidence'])/'flow/receipt.json', dict(environment=environment))
                with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                        patch('tools.lab.desktop_lock.Desktop', side_effect=lambda *a, **kw:
                              proton if kw.get('resource') == 'proton' else desktop), \
                        patch.object(nightly, 'retire') as retire:
                    if safe:
                        nightly.recover_stale_guest(dict(host='d69'), out)
                        retire.assert_called_once()
                        self.assertFalse(slot.exists())
                    else:
                        with self.assertRaisesRegex(nightly.NotRun, 'retained'):
                            nightly.recover_stale_guest(dict(host='d69'), out)
                        retire.assert_not_called()
                        self.assertTrue(slot.exists())

    def test_exact_active_guest_client_prevents_recovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.stale_fixture(root)
            with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                    patch('tools.lab.desktop_lock.Desktop', return_value=desktop), \
                    patch.object(nightly, 'guest_clients_live', return_value=True), \
                    patch.object(nightly, 'retire') as retire:
                with self.assertRaisesRegex(nightly.NotRun, 'still live'):
                    nightly.recover_stale_guest(dict(host='d69'), out)
            retire.assert_not_called()
            self.assertTrue(slot.exists())

    def test_retained_guest_keeps_durable_reservation_and_blocks_lease(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root/'putgd-lab/locks').mkdir(parents=True)
            reservation = dict(run='/owned/run', retained=True, reason='cleanup recovery required')
            with patch.object(nightly.Path, 'home', return_value=root), \
                    patch('tools.lab.desktop_lock.Desktop') as lock:
                lock.return_value.acquire.return_value = {}
                lock.return_value.heartbeat.return_value = {}
                with nightly.lease('d69', 'owned-session', root, reservation=reservation):
                    pass
                lock.return_value.release.assert_not_called()
                lock.return_value.heartbeat.assert_called_once_with('owned-session', blocked=reservation['reason'])
            slot = root/'putgd-lab/locks/tier1-guest.lock.d'
            self.assertEqual((slot/'session').read_text().strip(), 'owned-session')
            self.assertEqual(json.loads((slot/'retained.json').read_text())['run'], '/owned/run')

    def test_corrupt_cleanup_receipt_keeps_reservation_for_recovery(self):
        self.worker_timeout_cleanup(corrupt_receipt=True)

    def test_completed_flows_retire_only_after_cleanup_state_is_checked(self):
        for environment in ({}, {'cleanup_errors':['synthetic retained process']},
                            {'private_cleanup':'retained for explicit recovery'}):
            with self.subTest(environment=environment):
                self.worker_timeout_cleanup(finished=True, environment=environment)

    def worker_timeout_cleanup(self, *, corrupt_receipt=False, finished=False, environment=None):
        from tools.lab import lab, nightly_desktop_guest as guest
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root/'putgd-lab/locks').mkdir(parents=True)
            pins = root/'pins'
            pins.write_text('localhost ssh-ed25519 synthetic-public-pin\n')
            artifacts = root/'artifacts'
            (artifacts/'packages').mkdir(parents=True)
            package = artifacts/'packages/putgd-test-test.deb'
            package.write_bytes(b'synthetic package')
            identity = dict(driver=BUILD, gitCommit=BUILD,
                            packages={package.name:nightly.digest(package)})
            row = dict(name='Test', profile='test', knownHosts=str(pins), bootstrapKey='unused',
                       package='deb', asset='test.deb', desktop='test', golden='/unused/golden')
            clock = [0]
            attempts = []
            runs = []
            def wait(*args, **kwargs):
                self.assertEqual(kwargs['worker_deadline'], 100)
                clock[0] += 40
                return 40
            def prepare(*args):
                clock[0] += 20
                return root/'profiles'
            def command(argv, **kwargs):
                if argv[:2] == ['git', 'rev-parse']:
                    return BUILD
                if 'launch' in argv:
                    run = Path(argv[argv.index('--run')+1])
                    run.mkdir(parents=True)
                    (run/'state.json').write_text('{}')
                    (run/'disk.qcow2').touch()
                    runs.append(run)
                if '-m' in argv:
                    attempts.append(kwargs['timeout'])
                    if finished:
                        target = Path(argv[argv.index('--out')+1])
                        target.mkdir()
                        (target/'receipt.json').write_text(json.dumps(dict(environment=environment)))
                        return
                    clock[0] += kwargs['timeout']
                    if corrupt_receipt:
                        target = Path(argv[argv.index('--out')+1])
                        target.mkdir()
                        (target/'receipt.json').write_text('invalid receipt')
                    raise subprocess.TimeoutExpired('synthetic attempt', kwargs['timeout'])
            verdict_patch = (patch.object(nightly, 'verdict', return_value=nightly.cell('green'))
                             if finished else patch.object(nightly, 'verdict', wraps=nightly.verdict))
            with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                    patch.object(nightly.time, 'monotonic', side_effect=lambda:clock[0]), \
                    patch.object(nightly, 'await_host', side_effect=wait), \
                    patch.object(nightly, 'preflight', return_value={}), \
                    patch.object(nightly, 'command', side_effect=command), \
                    patch.object(guest, 'prepare', side_effect=prepare), \
                    patch.object(guest, 'before_install') as before_install, \
                    patch.object(lab, 'state', return_value=dict(id='test', golden_sha256='a'*64)), \
                    patch.object(lab, 'reset') as reset, \
                    patch.object(nightly, 'retire', side_effect=lambda run, *_:(run/'disk.qcow2').unlink()) as retire, \
                    patch.object(nightly, 'LOCAL', ['region_upload'] if finished else nightly.LOCAL), \
                    verdict_patch, \
                    patch('tools.lab.desktop_lock.Desktop') as lock:
                lock.return_value.acquire.return_value = {}
                lock.return_value.release.return_value = {}
                lock.return_value.heartbeat.return_value = {}
                records = nightly.worker_run(dict(host='d69', rows=[row]), 'vtest', identity,
                                             artifacts, root/'output', 100)
            self.assertEqual(attempts, [40], records[0].get('notRunReason'))
            self.assertEqual(before_install.call_args.args[0], runs[0])
            if not finished:
                self.assertEqual(records[0]['cells']['window_desktop']['status'], 'not_run')
            slot = root/'putgd-lab/locks/tier1-guest.lock.d'
            if corrupt_receipt or environment:
                retire.assert_not_called()
                reset.assert_not_called()
                lock.return_value.release.assert_not_called()
                self.assertTrue((slot/'retained.json').exists())
                self.assertTrue((runs[0]/'disk.qcow2').exists())
                self.assertTrue(records[0]['cleanupBlocked'])
                self.assertTrue(all(c['status'] == 'not_run' for c in records[0]['cells'].values()))
                self.assertIn(records[0]['notRunReason'][:80], nightly.table(dict(desktops=records)))
            else:
                if not finished:
                    self.assertIn('deadline exhausted', records[0]['notRunReason'])
                retire.assert_called_once()
                reset.assert_called_once()
                lock.return_value.release.assert_called_once()
                self.assertFalse(slot.exists())

    def lost_session_row(self, errors, rows=({'functional': 'blocked', 'note': 'target session command unavailable: LabError exit 255'},),
                         local=None, marker=False, **extra):
        """Run a row whose first cell fails with the given cleanup errors (#1214)."""
        from tools.lab import lab, nightly_desktop_guest as guest
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root/'putgd-lab/locks').mkdir(parents=True)
            pins = root/'pins'
            pins.write_text('localhost ssh-ed25519 synthetic-public-pin\n')
            artifacts = root/'artifacts'
            (artifacts/'packages').mkdir(parents=True)
            package = artifacts/'packages/putgd-test-test.deb'
            package.write_bytes(b'synthetic package')
            identity = dict(driver=BUILD, gitCommit=BUILD, packages={package.name:nightly.digest(package)})
            row = dict(name='Test', profile='test', knownHosts=str(pins), bootstrapKey='unused',
                       package='deb', asset='test.deb', desktop='test', golden='/unused/golden')
            cells = []
            def command(argv, **kwargs):
                if argv[:2] == ['git', 'rev-parse']:
                    return BUILD
                if 'launch' in argv:
                    run = Path(argv[argv.index('--run')+1])
                    run.mkdir(parents=True)
                    (run/'state.json').write_text('{}')
                    if marker:
                        (run/lab.LIVE_CLEANUP_MARKER).write_text('{}')
                if '-m' in argv:
                    cells.append(Path(argv[argv.index('--out')+1]).name)
                    target = Path(argv[argv.index('--out')+1])
                    target.mkdir()
                    (target/'receipt.json').write_text(json.dumps(dict(environment=dict(
                        cleanup_errors=errors, guest_local_cleanup=errors if local is None else local, **extra),
                        interactions=list(rows))))
            observed = dict(nightly.cell(assertion='private target cleanup failed'),
                            observations=['target session command unavailable: LabError exit 255'])
            with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                    patch.object(nightly, 'await_host', return_value=0), patch.object(nightly, 'preflight', return_value={}), \
                    patch.object(nightly, 'command', side_effect=command), patch.object(nightly, 'verdict', return_value=observed), \
                    patch.object(guest, 'prepare', return_value=root/'profiles'), \
                    patch.object(guest, 'before_install'), \
                    patch.object(lab, 'state', return_value=dict(id='test', golden_sha256='a'*64)), \
                    patch.object(lab, 'reset') as reset, patch.object(nightly, 'guest_clients_live', return_value=False), \
                    patch.object(nightly, 'retire') as retire, patch('tools.lab.desktop_lock.Desktop') as lock:
                lock.return_value.acquire.return_value = {}
                lock.return_value.release.return_value = {}
                lock.return_value.heartbeat.return_value = {}
                lock.return_value.status.return_value = dict(state='free')
                records = nightly.worker_run(dict(host='d69', rows=[row]), 'vtest', identity, artifacts, root/'output',
                                             nightly.time.monotonic() + 10**6)
            self.reset = reset
            return records[0], cells, retire, (root/'putgd-lab/locks/tier1-guest.lock.d').exists()


    def appimage_row(self, looked):
        """Run a row that installs an AppImage, in a guest where fresh_guest.look() found LOOKED."""
        from tools.lab import fresh_guest, lab, nightly_desktop_guest as guest
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root/'putgd-lab/locks').mkdir(parents=True)
            pins = root/'pins'
            pins.write_text('localhost ssh-ed25519 synthetic-public-pin\n')
            artifacts = root/'artifacts'
            (artifacts/'packages').mkdir(parents=True)
            package = artifacts/'packages/putgd-test-test.AppImage'
            package.write_bytes(b'synthetic package')
            identity = dict(driver=BUILD, gitCommit=BUILD, packages={package.name:nightly.digest(package)})
            row = dict(name='Test', profile='test', knownHosts=str(pins), bootstrapKey='unused',
                       package='appimage', asset='test.AppImage', desktop='test', golden='/unused/golden')
            did = []
            def command(argv, **kwargs):
                if argv[:2] == ['git', 'rev-parse']:
                    return BUILD
                did.extend(word for word in ('launch', 'install', '-m') if word in argv)
                if 'launch' in argv:
                    run = Path(argv[argv.index('--run')+1])
                    run.mkdir(parents=True)
                    (run/'state.json').write_text('{}')
                    (run/'disk.qcow2').touch()
            def prepare(run, row, out):
                (out/'lab-libraries.json').write_text('{"libraries": ["libOpenGL.so.0"]}')
                return root/'profiles'
            with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                    patch.object(nightly, 'await_host', return_value=0), patch.object(nightly, 'preflight', return_value={}), \
                    patch.object(nightly, 'command', side_effect=command), patch.object(nightly, 'verdict', return_value=nightly.cell('green')), \
                    patch.object(guest, 'prepare', side_effect=prepare), patch.object(guest, 'before_install'), \
                    patch.object(fresh_guest, 'look', return_value=looked), \
                    patch.object(lab, 'state', return_value=dict(id='test', golden_sha256='a'*64)), patch.object(lab, 'reset'), \
                    patch.object(nightly, 'retire') as retire, patch('tools.lab.desktop_lock.Desktop') as lock:
                for name in ('acquire', 'release', 'heartbeat'):
                    getattr(lock.return_value, name).return_value = {}
                records = nightly.worker_run(dict(host='d69', rows=[row]), 'vtest', identity, artifacts, root/'output',
                                             nightly.time.monotonic() + 10**6)
            retire.assert_called_once()
            return records[0], did

    def test_a_library_that_a_new_ubuntu_lacks_is_red_and_named(self):
        record, did = self.appimage_row(dict(missing={'libOpenGL.so.0': ['usr/bin/putgd']}))
        self.assertEqual(did, ['launch'])       # neither put.gd nor the lab's tools were installed
        statuses = [value['status'] for value in record['cells'].values()]
        self.assertEqual((statuses[0], set(statuses[1:])), ('red', {'not_run'}))
        for words in (record['notRunReason'], *(value['assertion'] for value in record['cells'].values()), nightly.table(dict(desktops=[record]))):
            self.assertIn('libOpenGL.so.0 (needed by usr/bin/putgd)', words)
        self.assertIsNone(nightly.host_blocked(record))
        self.assertNotIn('cleanupBlocked', record)

    def test_an_image_that_lacks_nothing_runs_and_its_row_says_what_the_lab_added(self):
        for looked in (dict(missing={}), None):
            record, did = self.appimage_row(looked)
            self.assertEqual(did[:3], ['launch', 'install', '-m'])
            self.assertEqual({value['status'] for value in record['cells'].values()}, {'green'})
            self.assertEqual(record['labLibraries'], {'libraries': ['libOpenGL.so.0']})

    def proton_lend_row(self, lends, provision_state='cleanup_confirmed', provider='ksecretd'):
        """Run a live Proton-only row whose lends play LENDS in turn: 'clean' stops before the test with
        its import cleaned up, 'green' and 'red' carry back after a passed or failed test (#2105)."""
        from tools.lab import lab, nightly_desktop_guest as guest, provision_live_credentials as credentials
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            locks = root/'putgd-lab/locks'
            locks.mkdir(parents=True)
            (locks/'proton-registry.json').write_text('{}')
            pins = root/'pins'
            pins.write_text('localhost ssh-ed25519 synthetic-public-pin\n')
            artifacts = root/'artifacts'
            (artifacts/'packages').mkdir(parents=True)
            package = artifacts/'packages/putgd-test-test.deb'
            package.write_bytes(b'synthetic package')
            identity = dict(driver=BUILD, gitCommit=BUILD, packages={package.name:nightly.digest(package)})
            row = dict(name='Test', profile='test', knownHosts=str(pins), bootstrapKey='unused', live=True,
                       package='deb', asset='test.deb', desktop='test', golden='/unused/golden')
            plays = list(lends)
            attempts, results = [], []
            def private(path, value):
                path.write_text(json.dumps(value))
                path.chmod(0o600)
            def command(argv, **kwargs):
                if argv[:2] == ['git', 'rev-parse']:
                    return BUILD
                if 'launch' in argv:
                    run = Path(argv[argv.index('--run')+1])
                    run.mkdir(parents=True)
                    (run/'state.json').write_text('{}')
                if 'lend' in argv:
                    run = argv[argv.index('lend')+1]
                    attempts.append(Path(argv[argv.index('--out')+1]).name)
                    folder = root/f'putgd-lab/proton/receipts/2026-11-26T12-59-0{len(attempts)}Z-run'
                    folder.mkdir(parents=True)
                    play = plays.pop(0)
                    results.append(play)
                    if play in ('green', 'red'):
                        private(folder/'lend.json', dict(run=run, step='cleaned', reference='putgd-lab-x'))
                        (locks/'proton-registry.json').write_text(json.dumps(dict(lastLend=dict(
                            run=run, carriedBack='carry-back-1.json', receipts=str(folder)))))
                        return
                    for name in ('provision-1.json', 'provision.json'):
                        private(folder/name, dict(state=provision_state))
                    private(folder/'lend.json', dict(
                        run=run, step='provision_failed_abandoned', failedStep='import', reference=None,
                        failure='synthetic private text', guestKeyring=dict(provider=provider, restarted=True),
                        provisionTries=[dict(attempt=1), dict(attempt=2)]))
                    raise RuntimeError('lend failed (exit 1); private log retained')
            verdict = nightly.verdict
            def observed(target, recipe):
                last = results[-1] if results else None
                return (nightly.cell('green') if last == 'green' else
                        nightly.cell('red', 'synthetic functional failure') if last == 'red' else verdict(target, recipe))
            loaded = lambda path: (path, json.loads(Path(path).read_text()))
            with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                    patch.object(nightly, 'await_host', return_value=0), patch.object(nightly, 'preflight', return_value={}), \
                    patch.object(nightly, 'command', side_effect=command), patch.object(nightly, 'verdict', side_effect=observed), \
                    patch.object(nightly, 'LOCAL', []), patch.object(nightly, 'LIVE', ['proton_region_upload']), \
                    patch.object(credentials, '_load_receipt', side_effect=loaded), \
                    patch.object(guest, 'prepare', return_value=root/'profiles'), \
                    patch.object(guest, 'before_install'), \
                    patch.object(lab, 'state', return_value=dict(id='test', golden_sha256='a'*64)), \
                    patch.object(lab, 'reset'), patch.object(nightly, 'guest_clients_live', return_value=False), \
                    patch.object(nightly, 'retire'), patch('tools.lab.desktop_lock.Desktop') as lock:
                lock.return_value.acquire.return_value = {}
                lock.return_value.release.return_value = {}
                lock.return_value.heartbeat.return_value = {}
                lock.return_value.status.return_value = dict(state='free')
                records = nightly.worker_run(dict(host='d69', rows=[row]), 'vtest', identity, artifacts, root/'output',
                                             nightly.time.monotonic() + 10**6)
            return records[0], attempts


    def test_a_proton_lend_whose_import_is_not_proven_clean_still_stops_the_row(self):
        record, attempts = self.proton_lend_row(['clean', 'green'], provision_state='import_pending')
        self.assertEqual(attempts, ['proton_region_upload-1'])
        self.assertIn('Proton guest provisioning did not complete', record['notRunReason'])


    def test_lost_session_that_also_left_unsafe_cleanup_stays_retained(self):
        errors = ['resident quit transport unavailable; private session retained',
                  'previous clipboard restoration unavailable; private session retained']
        # The clipboard failure was an answer from the reachable guest, so the receipt does not call it guest-local.
        record, cells, retire, slot = self.lost_session_row(errors, local=errors[:1])
        self.assertEqual(len(cells), 1)
        retire.assert_not_called()
        self.assertTrue(slot and record['cleanupBlocked'])
        self.assertTrue(record['notRunReason'].startswith('guest session lost in idle_memory attempt 1'))


    def test_unresolved_live_cleanup_keeps_the_guest_even_when_the_session_was_lost(self):
        errors = ['notification monitor cleanup unavailable',
                  'resident quit transport unavailable; private session retained']
        record, cells, retire, slot = self.lost_session_row(errors, unresolved_live_cleanup=True)
        retire.assert_not_called()
        self.assertTrue(slot and record['cleanupBlocked'])
        self.assertIn('live remote cleanup unresolved', record['notRunReason'])


    def test_an_unresolved_live_cleanup_stops_the_row_before_any_retry_or_later_flow(self):
        record, cells, retire, slot = self.lost_session_row([], marker=True)
        self.assertEqual(cells, ['idle_memory-1'])
        self.assertTrue(record['notRunReason'].startswith('live remote cleanup unresolved in idle_memory attempt 1'))
        self.assertEqual(record['stoppedEarly']['flow'], 'idle_memory')
        retire.assert_not_called()
        self.reset.assert_not_called()
        self.assertTrue(slot and record['cleanupBlocked'])

    def test_a_live_cleanup_marker_keeps_the_guest_without_any_receipt_flag(self):
        """A runner killed after publishing writes no receipt flag; the marker file in the run directory is enough."""
        errors = ['notification monitor cleanup unavailable',
                  'resident quit transport unavailable; private session retained']
        record, cells, retire, slot = self.lost_session_row(errors, marker=True)
        retire.assert_not_called()
        self.reset.assert_not_called()
        self.assertTrue(slot and record['cleanupBlocked'])
        self.assertIn('live remote cleanup unresolved', record['notRunReason'])

    def test_recovery_and_lab_reset_refuse_a_run_with_a_live_cleanup_marker(self):
        from tools.lab import lab
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.stale_fixture(root, missing=False)
            run = Path(owner['run'])
            (run/lab.LIVE_CLEANUP_MARKER).write_text('{}')
            with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                    patch('tools.lab.desktop_lock.Desktop', side_effect=lambda *a, **kw:
                          proton if kw.get('resource') == 'proton' else desktop), \
                    patch.object(nightly, 'retire') as retire:
                with self.assertRaisesRegex(nightly.NotRun, 'live remote cleanup unresolved'):
                    nightly.recover_stale_guest(dict(host='d69'), out)
            retire.assert_not_called()
            self.assertTrue(slot.exists())
            # The lowest layer refuses too, so no caller can stop or delete the guest by another path.
            with self.assertRaisesRegex(lab.LabError, 'live remote cleanup unresolved'):
                lab.reset(run)
            with self.assertRaisesRegex(lab.LabError, 'live remote cleanup unresolved'):
                lab.cleanup_overlay(run)
            (run/lab.LIVE_CLEANUP_MARKER).unlink()
            self.assertIn(lab.reset(run)['status'], ('stopped', 'already-stopped'))

    def kept_live_row(self, root, *, errors=(), guest_local=()):
        """A retained slot whose row receipt and run marker record an unresolved live publication (#1660)."""
        from tools.lab import lab
        slot, out, owner, desktop, proton = self.stale_fixture(root, missing=False)
        run, evidence = Path(owner['run']), Path(owner['evidence'])
        (evidence/'idle-1').mkdir()
        (evidence/'idle-1/receipt.json').write_text(json.dumps(dict(environment=dict(
            unresolved_live_cleanup=True, cleanup_errors=list(errors), guest_local_cleanup=list(guest_local)))))
        nightly.save(run/lab.LIVE_CLEANUP_MARKER, dict(schemaVersion=1, destination='s3', prefix='acceptance/tier1-live/x/',
                     objectKey='acceptance/tier1-live/x/shot.png', runId='n12345678'))
        return slot, out, owner, desktop, proton

    def recover_kept(self, root, out, desktop, proton):
        from tools.lab import lab
        with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                patch('tools.lab.desktop_lock.Desktop', side_effect=lambda *a, **kw:
                      proton if kw.get('resource') == 'proton' else desktop), \
                patch.object(lab, 'state', return_value=dict(id='n12345678')), \
                patch.object(nightly, 'retire') as retire:
            # Each nightly run recovers into its own new output directory.
            attempt = out/uuid.uuid4().hex
            attempt.mkdir()
            try:
                nightly.recover_stale_guest(dict(host='d69'), attempt)
            except nightly.NotRun as error:
                return retire, str(error)
        return retire, None

    def resolve(self, root, **kwargs):
        from tools.lab import lab
        with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                patch.object(lab, 'state', return_value=dict(id=kwargs.pop('run_id', 'n12345678'))), \
                patch.object(nightly, 'guest_paused', return_value=kwargs.pop('paused', 0)):
            return nightly.resolve_live_cleanup(nightly.retained_owner(), kwargs.pop('checked', 'n12345678'), **kwargs)

    def test_a_confirmed_live_cleanup_record_lets_recovery_retire_the_kept_guest(self):
        from tools.lab import lab
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.kept_live_row(root)
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIn('live remote cleanup unresolved', error)
            record = self.resolve(root)
            self.assertFalse((Path(owner['run'])/lab.LIVE_CLEANUP_MARKER).exists())
            self.assertEqual(record['publication'], dict(destination='s3', prefix='acceptance/tier1-live/x/',
                             objectKey='acceptance/tier1-live/x/shot.png'))
            self.assertTrue(record['markerPresent'] and record['objectConfirmedGone'])
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIsNone(error)
            retire.assert_called_once()
            self.assertFalse(slot.exists())

    def test_a_live_cleanup_record_speaks_only_for_the_receipts_it_hashed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.kept_live_row(root)
            self.resolve(root)
            # A later attempt (or a changed receipt) the person never saw keeps the guest.
            evidence = Path(owner['evidence'])
            (evidence/'idle-2').mkdir()
            (evidence/'idle-2/receipt.json').write_text(json.dumps(dict(environment=dict(unresolved_live_cleanup=True))))
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIn('idle-2', error)
            retire.assert_not_called()
            self.assertTrue(slot.exists())

    def test_a_live_cleanup_record_clears_no_other_cleanup_error_unless_named(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.kept_live_row(root, errors=['private session root cleanup refused'])
            self.resolve(root)
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIn('inspect private cleanup', error)
            retire.assert_not_called()
            with self.assertRaisesRegex(nightly.NotRun, 'exact cleanup error'):
                self.resolve(root, guest_only_errors=['some other error'],
                             publication=dict(destination='s3', prefix='acceptance/tier1-live/x/',
                                              objectKey='acceptance/tier1-live/x/shot.png'))
            self.resolve(root, guest_only_errors=['private session root cleanup refused'],
                         publication=dict(destination='s3', prefix='acceptance/tier1-live/x/',
                                          objectKey='acceptance/tier1-live/x/shot.png'))
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIsNone(error)
            retire.assert_called_once()

    def test_resolving_live_cleanup_refuses_a_marker_or_publication_of_another_run(self):
        from tools.lab import lab
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.kept_live_row(root)
            marker = Path(owner['run'])/lab.LIVE_CLEANUP_MARKER
            with self.assertRaisesRegex(nightly.NotRun, 'does not belong to this run'):
                self.resolve(root, run_id='n87654321')
            # The person names the run they checked; a different guest in the slot is refused.
            with self.assertRaisesRegex(nightly.NotRun, 'not the run you checked'):
                self.resolve(root, checked='n87654321')
            # An orphaned recipe or lend may still be publishing.
            with patch.object(nightly, 'guest_clients_live', return_value=True), \
                    self.assertRaisesRegex(nightly.NotRun, 'still live'):
                self.resolve(root)
            # put.gd in a running guest can still finish an upload; only a check made while the VM is paused counts.
            with self.assertRaisesRegex(nightly.NotRun, 'VM is running'):
                self.resolve(root, paused=None)
            # A pause too recent for an already-sent upload to have committed does not count yet.
            with self.assertRaisesRegex(nightly.NotRun, 'paused under'):
                self.resolve(root, paused=nightly.time.time()-10)
            with self.assertRaisesRegex(nightly.NotRun, 'differs from the marker'):
                self.resolve(root, publication=dict(destination='s3', prefix='p/', objectKey='p/other.png'))
            self.assertTrue(marker.exists())
            self.assertFalse((Path(owner['evidence'])/nightly.LIVE_RESOLUTION).exists())
            marker.unlink()
            with self.assertRaisesRegex(nightly.NotRun, 'give --destination'):
                self.resolve(root)
            with self.assertRaisesRegex(nightly.NotRun, 'outside its prefix'):
                self.resolve(root, publication=dict(destination='s3', prefix='p/', objectKey='q/shot.png'))
            # A record for another session or run id is refused, never ignored.
            self.resolve(root, publication=dict(destination='s3', prefix='p/', objectKey='p/shot.png'))
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIsNone(error)
            path = Path(owner['evidence'])/nightly.LIVE_RESOLUTION
            nightly.save(path, dict(json.loads(path.read_text()), session='other'))
            with self.assertRaisesRegex(nightly.NotRun, 'does not record a confirmed cleanup'):
                nightly.live_resolution(Path(owner['run']), Path(owner['evidence']), owner['session'])

    def test_operator_commands_refuse_before_writing_or_checking_anything(self):
        from tools.lab import lab
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.kept_live_row(root)
            evidence = Path(owner['evidence'])
            def main(*argv):
                with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                        patch.object(lab, 'state', return_value=dict(id='n12345678')), \
                        patch.object(sys, 'argv', ['nightly_desktops.py', *argv]):
                    with self.assertRaises(SystemExit) as caught:
                        nightly.main()
                return str(caught.exception)
            # A wrong run is refused before the unaudited record is written.
            self.assertIn('not the run you checked', main('--unaudited-attempt', 'idle-1', '--resolve-live-cleanup', 'n87654321'))
            self.assertFalse((evidence/'idle-1'/nightly.UNAUDITED_ATTEMPT).exists())
            # No absence check while an orphaned recipe or lend may still publish.
            with patch.object(nightly, 'guest_clients_live', return_value=True), \
                    patch.object(nightly, 'guest_paused') as paused, patch.object(nightly, 'check_s3_absent') as check:
                self.assertIn('still live', main('--check-live-cleanup'))
            check.assert_not_called()
            paused.assert_not_called()
            # The VM is paused before the destination is read, and a guest that won't pause is never checked.
            order = []
            with patch.object(nightly, 'guest_paused', side_effect=lambda run, pause=False: order.append('pause')), \
                    patch.object(nightly, 'check_s3_absent', side_effect=lambda p: order.append('check')):
                self.assertIn('could not pause', main('--check-live-cleanup'))
            self.assertEqual(order, ['pause'])
            # After a pause, the destination is read only once the settle period has passed.
            paused_at = nightly.time.time()
            with patch.object(nightly, 'guest_paused', return_value=paused_at), \
                    patch.object(nightly.time, 'sleep', side_effect=lambda seconds: order.append(round(seconds, -1))), \
                    patch.object(nightly, 'check_s3_absent', side_effect=lambda p: order.append('check') or {}):
                main('--check-live-cleanup')
            self.assertEqual(order[1:], [nightly.PAUSE_SETTLE_SECONDS, 'check'])
            # A resume during the wait voids the pause; the destination is never read.
            del order[:]
            with patch.object(nightly, 'guest_paused', side_effect=lambda run, pause=False: paused_at if pause else None), \
                    patch.object(nightly.time, 'sleep'), \
                    patch.object(nightly, 'check_s3_absent', side_effect=lambda p: order.append('check')):
                self.assertIn('resumed during the wait', main('--check-live-cleanup'))
            self.assertEqual(order, [])
            self.assertTrue((Path(owner['run'])/lab.LIVE_CLEANUP_MARKER).exists())

    def lost_ssh_row(self, root, errors=('fixture cleanup failed: ssh connection lost',)):
        """A slot kept only because a fixture cleanup lost the guest connection: no live publication (2026-11-20, d69)."""
        slot, out, owner, desktop, proton = self.stale_fixture(root, missing=False)
        evidence = Path(owner['evidence'])
        (evidence/'region_upload-1').mkdir()
        nightly.save(evidence/'region_upload-1/receipt.json', dict(environment=dict(
            cleanup_errors=list(errors), guest_local_cleanup=[])))
        return slot, out, owner, desktop, proton

    def operator(self, root, desktop, proton, *argv, host='d69'):
        """Run an operator command as on the builder; returns (exit text or None, printed JSON or None)."""
        from tools.lab import lab
        import contextlib, io
        config = root/'config.json'
        if not config.exists():
            config.write_text(json.dumps(dict(builders={host: dict(hostnames=['builder-'+host])})))
            config.chmod(0o600)
        printed = io.StringIO()
        with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                patch('tools.lab.desktop_lock.Desktop', side_effect=lambda *a, **kw:
                      proton if kw.get('resource') == 'proton' else desktop), \
                patch.object(lab, 'state', return_value=dict(id='n12345678')), \
                patch.object(nightly.socket, 'gethostname', return_value='builder-'+host), \
                patch.object(sys, 'argv', ['nightly_desktops.py', '--config', str(config), *argv]), \
                contextlib.redirect_stdout(printed):
            try:
                nightly.main()
                error = None
            except SystemExit as caught:
                error = str(caught)
        text = printed.getvalue()
        return error, json.loads(text) if text.strip() else None


    def test_a_record_of_no_live_publication_never_clears_a_live_cleanup_flag(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.kept_live_row(root, errors=['private session root cleanup refused'])
            run, evidence = Path(owner['run']), Path(owner['evidence'])
            # Without the marker, a receipt's flag still means a publication is pending.
            (run/'live-cleanup-pending.json').unlink()
            with self.assertRaisesRegex(nightly.NotRun, 'give --destination'):
                self.resolve(root, guest_only_errors=['private session root cleanup refused'])
            with self.assertRaisesRegex(nightly.NotRun, 'live publication is pending'):
                self.resolve(root, guest_only_errors=['private session root cleanup refused'], no_live_publication=True)
            self.assertFalse((evidence/nightly.LIVE_RESOLUTION).exists())
            # A hand-made record claiming nothing was pending clears only the errors it names.
            nightly.save(evidence/nightly.LIVE_RESOLUTION, dict(
                schemaVersion=1, kind='live-cleanup-resolution', run=str(run), runId='n12345678',
                session=owner['session'], publication=None, objectConfirmedGone=False, livePublicationPending=False,
                markerPresent=False, receipts={'idle-1': nightly.digest(evidence/'idle-1/receipt.json')},
                guestOnlyErrors={'idle-1': ['private session root cleanup refused']}))
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIn('live remote cleanup unresolved', error)
            retire.assert_not_called()
            # A record mixing the two forms is refused, never read as either.
            nightly.save(evidence/nightly.LIVE_RESOLUTION, dict(json.loads((evidence/nightly.LIVE_RESOLUTION).read_text()),
                                                                 objectConfirmedGone=True))
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIn('does not record a confirmed cleanup', error)
            self.assertTrue(slot.exists())


    def test_recover_retained_never_takes_a_live_lease_or_an_unreturned_proton_lend(self):
        for mode in ('live lease', 'unreturned lend', 'not this builder'):
            with self.subTest(mode), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                slot, out, owner, desktop, proton = self.stale_fixture(
                    root, missing=False, live=mode == 'live lease', lend='provisioned' if mode == 'unreturned lend' else None)
                with patch.object(nightly, 'retire') as retire, patch.object(nightly, 'command',
                        side_effect=RuntimeError('proton recover failed')):
                    if mode == 'not this builder':
                        (root/'config.json').write_text(json.dumps(dict(builders={'f44': dict(hostnames=['elsewhere'])})))
                        (root/'config.json').chmod(0o600)
                    error, _ = self.operator(root, desktop, proton, '--recover-retained', 'n12345678')
                self.assertIn({'live lease': 'desktop lease is live', 'unreturned lend': 'recovery incomplete',
                               'not this builder': 'not exactly one configured nightly builder'}[mode], error)
                retire.assert_not_called()
                self.assertTrue(slot.exists())
                self.assertNotEqual(desktop.status()['state'], 'free')


    def test_a_no_publication_record_leaves_a_marker_that_appeared_after_its_check(self):
        from tools.lab import lab
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.lost_ssh_row(root)
            marker = Path(owner['run'])/lab.LIVE_CLEANUP_MARKER
            real = nightly.resolution_overlay
            def raced(*args):
                value = real(*args)
                nightly.save(marker, dict(schemaVersion=1, destination='s3', prefix='p/', objectKey='p/x.png', runId='n12345678'))
                return value
            with patch.object(nightly, 'resolution_overlay', side_effect=raced):
                self.resolve(root, guest_only_errors=['fixture cleanup failed: ssh connection lost'], no_live_publication=True)
            self.assertTrue(marker.exists())
            retire, error = self.recover_kept(root, out, desktop, proton)
            self.assertIn('live remote cleanup unresolved', error)
            retire.assert_not_called()


    def test_the_s3_cleanup_check_reads_only_the_marker_key_and_prefix(self):
        class NoSuchKey(Exception):
            pass
        def client(listing=None, versioning=None, versions=None):
            value = Mock()
            value.exceptions.NoSuchKey = NoSuchKey
            value.get_object.side_effect = NoSuchKey()
            value.list_objects_v2.return_value = {'KeyCount': 0, 'IsTruncated': False} if listing is None else listing
            value.get_bucket_versioning.return_value = versioning or {}
            value.list_object_versions.return_value = versions or {'IsTruncated': False}
            return value
        prefix = 'acceptance/tier1-live/'+'a'*32+'/'
        publication = dict(destination='s3', prefix=prefix, objectKey=prefix+'shot.png')
        quiet = client()
        self.assertEqual(nightly.check_s3_absent(publication, client=quiet),
                         dict(objectKeyAbsent=True, prefixEmpty=True, versionsGone=True))
        quiet.get_object.assert_called_once_with(Bucket='put.gd', Key=prefix+'shot.png')
        quiet.list_objects_v2.assert_called_once_with(Bucket='put.gd', Prefix=prefix, MaxKeys=1)
        quiet.list_object_versions.assert_not_called()
        present = client(listing={'KeyCount': 1, 'IsTruncated': False, 'Contents': [{}]})
        present.get_object.side_effect = None
        present.get_object.return_value = {'Body': Mock()}
        self.assertEqual(nightly.check_s3_absent(publication, client=present),
                         dict(objectKeyAbsent=False, prefixEmpty=False, versionsGone=True))
        # Only an explicit, complete, empty listing counts.
        for listing in ({}, {'KeyCount': 0, 'IsTruncated': True}, {'KeyCount': 0}):
            self.assertFalse(nightly.check_s3_absent(publication, client=client(listing=listing))['prefixEmpty'])
        # A versioned bucket can keep the upload behind a delete marker.
        kept = client(versioning={'Status': 'Suspended'}, versions={'IsTruncated': False, 'Versions': [{}]})
        self.assertFalse(nightly.check_s3_absent(publication, client=kept)['versionsGone'])
        kept.list_object_versions.assert_called_once_with(Bucket='put.gd', Prefix=prefix, MaxKeys=1000)
        # Pages of delete markers alone do not hide a version: follow every page.
        paged = client(versioning={'Status': 'Enabled'})
        paged.list_object_versions.side_effect = [
            {'IsTruncated': True, 'DeleteMarkers': [{}], 'NextKeyMarker': 'k', 'NextVersionIdMarker': 'v'},
            {'IsTruncated': False, 'DeleteMarkers': [{}]}]
        self.assertTrue(nightly.check_s3_absent(publication, client=paged)['versionsGone'])
        self.assertEqual(paged.list_object_versions.call_args.kwargs['KeyMarker'], 'k')
        # A key marker without its version marker could skip that key's remaining versions.
        cursor = client(versioning={'Status': 'Enabled'})
        cursor.list_object_versions.side_effect = [
            {'IsTruncated': True, 'DeleteMarkers': [{}], 'NextKeyMarker': 'k'}, {'IsTruncated': False}]
        self.assertFalse(nightly.check_s3_absent(publication, client=cursor)['versionsGone'])
        cursor.list_object_versions.assert_called_once()
        broken = client()
        broken.get_bucket_versioning.side_effect = RuntimeError('secret-looking detail')
        with self.assertRaises(nightly.NotRun) as caught:
            nightly.check_s3_absent(publication, client=broken)
        self.assertNotIn('secret', str(caught.exception))
        self.assertIsNone(caught.exception.__cause__)
        for bad in (dict(publication, destination='proton'), dict(publication, prefix='acceptance/'),
                    dict(publication, objectKey='other/shot.png')):
            with self.assertRaises(nightly.NotRun):
                nightly.check_s3_absent(bad, client=quiet)
        for value in (quiet, present, kept):
            self.assertFalse(value.delete_object.called or value.put_object.called)

    def test_an_attempt_killed_before_its_terminal_proof_retires_only_once_recorded_unaudited(self):
        from tools.lab import lab
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            slot, out, owner, desktop, proton = self.stale_fixture(root, missing=False)
            run, evidence = Path(owner['run']), Path(owner['evidence'])
            (evidence/'idle-1').mkdir()
            (evidence/'idle-1/receipt.json').write_text('{"environment": {}}')
            with patch.object(lab, 'state', return_value=dict(id='n12345678', golden=str(root/'g/a/b/golden'))), \
                    patch.object(lab, 'reset') as reset, patch.object(lab, 'cleanup_overlay', return_value={}) as cleanup:
                with self.assertRaisesRegex(RuntimeError, 'collection refused'):
                    nightly.retire(run, evidence, {})
                cleanup.assert_not_called()
                with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root):
                    record = nightly.record_unaudited_attempt(nightly.retained_owner(), 'idle-1')
                    with self.assertRaisesRegex(nightly.NotRun, 'directory of this row'):
                        nightly.record_unaudited_attempt(owner, '../idle-1')
                self.assertEqual(record['receiptSha256'], nightly.digest(evidence/'idle-1/receipt.json'))
                # A terminal proof that exists but fails its checks is a refusal, never an interruption.
                (evidence/'idle-2').mkdir()
                (evidence/'idle-2/receipt.json').write_text('{}')
                (evidence/'idle-2/terminal.json').write_text('{}')
                with patch.object(nightly, 'ROOT', root), patch.object(nightly.Path, 'home', return_value=root), \
                        self.assertRaisesRegex(nightly.NotRun, 'has a terminal.json'):
                    nightly.record_unaudited_attempt(owner, 'idle-2')
                (evidence/'idle-2/terminal.json').unlink()
                # A dangling terminal.json symlink is not an absent proof, at record or retirement time.
                (evidence/'idle-1/terminal.json').symlink_to(evidence/'missing')
                with self.assertRaisesRegex(nightly.NotRun, 'does not match'):
                    nightly.unaudited_attempt(evidence/'idle-1')
                (evidence/'idle-1/terminal.json').unlink()
                (evidence/'idle-2/receipt.json').unlink()
                (evidence/'idle-2').rmdir()
                nightly.retire(run, evidence, {})
                cleanup.assert_called_once()
            manifest = json.loads((evidence/'completion-manifest.json').read_text())
            self.assertEqual(manifest['outcome'], 'failed')
            self.assertEqual(manifest['unauditedAttempts'], ['idle-1'])
            self.assertEqual(sorted(manifest['files']), ['completion.json', 'idle-1/receipt.json', 'idle-1/unaudited-attempt.json'])
            self.assertTrue((evidence/'idle-1/receipt.json').exists())
            # A receipt changed after the record is no longer the one the person saw.
            (evidence/'idle-1/receipt.json').write_text('{"environment": {"changed": true}}')
            with self.assertRaisesRegex(nightly.NotRun, 'does not match'):
                nightly.unaudited_attempt(evidence/'idle-1')

    def retirement_fixture(self, root):
        """A real guarded cleanup over one stopped overlay and one terminal attempt; only QEMU probes are faked."""
        from contextlib import ExitStack, contextmanager
        from tools.lab import lab
        # The module lab.py itself calls (it may be imported under its plain name).
        overlay_cleanup = lab.overlay_cleanup
        golden = root/'work/lab-images/golden/disk.qcow2'
        golden.parent.mkdir(parents=True)
        golden.write_text('golden')
        run = root/'work/lab-runs/n12345678'
        run.mkdir(parents=True)
        (run/'disk.qcow2').write_text('overlay')
        nightly.save(run/'state.json', dict(schemaVersion=1, overlay=str(run/'disk.qcow2'), golden=str(golden), id='n12345678'))
        out = root/'row'
        attempt = out/'idle_memory-1'
        attempt.mkdir(parents=True)
        (attempt/'receipt.json').write_text(json.dumps(dict(secret_scan=dict(passed=True), environment=dict(
            coverage_export=dict(published=True, scanned_before_copy=True, copy_scan_passed=True)))))
        (attempt/'coverage.json').write_text('{}')
        mark_terminal(attempt, 0)
        @contextmanager
        def image_lock(_disk):
            yield None
        stack = ExitStack()
        stack.enter_context(patch.object(overlay_cleanup, 'ROOT', root))
        stack.enter_context(patch.object(overlay_cleanup, '_image_lock', image_lock))
        stack.enter_context(patch.object(overlay_cleanup, '_check_chains'))
        stack.enter_context(patch.object(overlay_cleanup, '_lock_alive'))
        stack.enter_context(patch.object(lab, 'reset'))
        processes = stack.enter_context(patch.object(overlay_cleanup, '_check_processes'))
        return stack, run, out, processes

    def interrupt_after_prepared(self, run, out, processes):
        # The recovery deadline fires between the prepared receipt and the unlink.
        processes.side_effect = [None, nightly.NotRun('guest recovery deadline exhausted; explicit recovery required')]
        with self.assertRaisesRegex(nightly.NotRun, 'deadline'):
            nightly.retire(run, out, {'idle_memory-1': {'status': 'green'}})
        processes.side_effect = None
        receipt = json.loads((run/'overlay-cleanup.json').read_text())
        self.assertEqual(receipt['status'], 'prepared')
        self.assertTrue((run/'disk.qcow2').exists())
        return receipt


    def test_a_retry_never_puts_evidence_back_over_a_symlink(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            stack, run, out, processes = self.retirement_fixture(root)
            with stack:
                self.interrupt_after_prepared(run, out, processes)
                nightly.keep_aside(out/'completion-manifest.json')
                (out/'completion-manifest.json').unlink()
                (out/'completion-manifest.json').symlink_to(root/'elsewhere.json')
                with self.assertRaisesRegex(nightly.NotRun, 'not an owned single-link regular file'):
                    nightly.retire(run, out, {})
                self.assertTrue((out/'completion-manifest.json').is_symlink())
                self.assertTrue((run/'disk.qcow2').exists())

    def test_a_retry_refuses_a_manifest_or_member_changed_by_anything_else(self):
        from tools.lab import lab
        for change in ('manifest', 'member'):
            with self.subTest(change=change), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp).resolve()
                stack, run, out, processes = self.retirement_fixture(root)
                with stack:
                    receipt = self.interrupt_after_prepared(run, out, processes)
                    if change == 'manifest':
                        # Bytes no earlier attempt wrote: nothing in the evidence matches the receipt.
                        value = json.loads((out/'completion-manifest.json').read_text())
                        nightly.save(out/'completion-manifest.json', dict(value, outcome='passed', extra=True))
                        expected = (nightly.NotRun, 'names a completion manifest that is not in the evidence')
                    else:
                        with (out/'attachments.tgz').open('ab') as stream:
                            stream.write(b'tampered')
                        expected = (lab.LabError, 'Evidence member checksum mismatch')
                    before = sorted(p.name for p in out.iterdir())
                    with self.assertRaisesRegex(*expected):
                        nightly.retire(run, out, {})
                    with self.assertRaisesRegex(*expected):
                        nightly.finish_retirement(run, out)
                    self.assertTrue((run/'disk.qcow2').exists())
                    self.assertEqual(json.loads((run/'overlay-cleanup.json').read_text()), receipt)
                    self.assertEqual(sorted(p.name for p in out.iterdir()), before)


    @staticmethod
    def remote_inputs(root):
        (root/'identity.json').write_text(json.dumps(dict(driver=BUILD)))
        artifacts = root/'stage/artifacts'
        (artifacts/'packages').mkdir(parents=True)
        (artifacts/'packages/put gd.deb').touch()
        with nightly.tarfile.open(root/'inputs.tar', 'w') as stream:
            stream.add(artifacts, arcname='artifacts')
        return root/'inputs.tar'


    def remote_line(self, root, archive):
        with patch.object(nightly, 'command', side_effect=[None, None, None, None, '[]', None]) as command, \
                patch.object(nightly.subprocess, 'run', return_value=SimpleNamespace(returncode=0)):
            nightly.run_host('d69', dict(ssh=['ssh', 'builder'], root=str(root/'repo'), config='/private'),
                             'vtest', root, archive, root, local_workers=Mock())
        self.assertFalse(any(c.args[0][-1].startswith('rm ') for c in command.call_args_list))
        return next(c.args[0][-1] for c in command.call_args_list if '--worker' in c.args[0][-1])

    def test_finished_run_deletes_only_its_own_unpacked_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = self.remote_inputs(root)
            # A catalog of thousands of files once pushed the single SSH argument past Linux's 128 KiB
            # per-argument limit (E2BIG): every row on every remote host went grey.
            with nightly.tarfile.open(archive, 'a') as stream:
                for index in range(5000):
                    stream.addfile(nightly.tarfile.TarInfo(f'artifacts/catalog/{index:04d}/strings-{index}.json'))
            line = self.remote_line(root, archive)
            self.assertLess(len(line.encode()), 4096)
            # The remote shell removes the unpacked inputs once its worker exits, keeping its status.
            prefix, cleanup = line.split('; status=$?; ')
            self.assertTrue(cleanup.endswith('; exit $status'))
            cleanup = cleanup.removesuffix('; exit $status')
            self.assertNotIn('-r', cleanup.split())
            # Run it for real against this run's unpacked folder, with a neighbour run beside it.
            inputs = root/'repo/inputs'/root.name
            neighbour = root/'repo/inputs/other-run/artifacts'
            for folder in (inputs, neighbour):
                folder.mkdir(parents=True)
            with nightly.tarfile.open(archive) as stream:
                stream.extractall(inputs, filter='data')
            (inputs/'artifacts/link').symlink_to('/nonexistent')
            (neighbour/'keep.deb').touch()
            subprocess.run(['sh', '-c', cleanup], check=True)
            self.assertFalse(inputs.exists())
            self.assertTrue((neighbour/'keep.deb').exists())


    def own_desktop_run(self, root, *, own, host='k72', ssh=('ssh', 'builder')):
        """run_host() with a worker that reports one green row. OWN: what the check on the own desktop wrote, or None."""
        archive = self.remote_inputs(root)
        artifacts = root/'stage/artifacts'
        nightly.save(artifacts/'identity.json', dict(driver=BUILD, gitCommit=BUILD))
        calls = []
        def command(argv, **options):
            calls.append((argv, options))
            if argv[-1].startswith('cat '):
                if 'own-desktop.json' not in argv[-1]:
                    return json.dumps([dict(desktop='guest', host=host, evidence='/e', cells=dict(region_upload=nightly.cell('green')))])
                if own is None:
                    raise RuntimeError('cat failed (exit 1); private log retained')
                return json.dumps(own)
        with patch.object(nightly, 'command', side_effect=command), \
                patch.dict(os.environ, DISPLAY=':0', WAYLAND_DISPLAY='wayland-0'), \
                patch.object(nightly.subprocess, 'run', return_value=SimpleNamespace(returncode=0)):
            rows = nightly.run_host(host, dict(ssh=list(ssh), root=str(root/'repo'), config='/private',
                                               rows=[dict(name='guest', desktop='kubuntu-kde-wayland')]),
                                    'vtest', artifacts, archive, root, own_desktop=True)
        return rows, calls

    def test_the_own_desktop_comes_after_the_guests_at_normal_priority_and_before_the_inputs_go(self):
        with tempfile.TemporaryDirectory() as tmp:
            rows, calls = self.own_desktop_run(Path(tmp), own=dict(status='green', assertion='it goes on', seconds=300, run='/runs/1'))
            line, options = next((argv[-1], options) for argv, options in calls if '--worker' in argv[-1])
            worker, own, removal = line.split('; ', 1)[0], line.index('nightly_own_desktop.py'), line.index('find ')
            self.assertIn('nice -n 10', worker)
            self.assertNotIn('nice', line[len(worker):])
            self.assertLess(line.index('status=$?'), own)
            self.assertLess(own, removal)
            self.assertTrue(line.endswith('; exit $status'))
            self.assertIn(f'timeout --foreground --signal=TERM --kill-after=300 {nightly.OWN_DESKTOP_TIMEOUT} python3 ', line[len(worker):own])
            self.assertGreater(options['timeout'], nightly.HOST_TIMEOUT+nightly.OWN_DESKTOP_TIMEOUT+2*nightly.TERMINATE_GRACE)
            self.assertFalse({'DISPLAY', 'WAYLAND_DISPLAY'} & options['env'].keys())   # d69's desktop lock counts those that have one
            self.assertIn('PATH', options['env'])
            # The catalog is where this run unpacked it; the controller has it with its results, wherever those are.
            self.assertIn(f' vtest k72 {tmp}/repo/inputs/{Path(tmp).name}/artifacts/catalog ', line)
            _, calls = self.own_desktop_run(Path(tempfile.mkdtemp(dir=tmp)), own=None, host='d69', ssh=())
            local = next(argv for argv, _ in calls if 'nightly_own_desktop.py' in argv[1])
            self.assertRegex(local[4], '/stage/artifacts/catalog$')
            self.assertEqual([r['desktop'] for r in rows], ['guest', 'kubuntu-kde-wayland (own desktop)'])
            self.assertEqual((rows[1]['evidence'], rows[1]['build'], rows[1]['driver']), ('/runs/1', BUILD, BUILD))
            self.assertEqual(list(rows[1]['cells']), ['long_recording'])
            self.assertEqual(rows[1]['cells']['long_recording']['status'], 'green')

    def test_an_own_desktop_without_a_result_is_not_run_and_costs_no_other_row(self):
        for own in (None, [], dict(status='passed')):
            with self.subTest(own=own), tempfile.TemporaryDirectory() as tmp:
                rows, _ = self.own_desktop_run(Path(tmp), own=own)
                self.assertEqual([next(iter(r['cells'].values()))['status'] for r in rows], ['green', 'not_run'])
                self.assertIn('left no result', rows[1]['cells']['long_recording']['assertion'])

    def test_a_mistake_in_the_own_desktops_row_costs_no_other_row(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict(sys.modules, {'tools.lab.map_suite.round': None}):
            rows, _ = self.own_desktop_run(Path(tmp), own=dict(status='green', assertion='it goes on'))
            self.assertEqual([next(iter(r['cells'].values()))['status'] for r in rows], ['green', 'not_run'])
            self.assertEqual(rows[1]['cells']['long_recording']['assertion'], 'the check on the own desktop could not be reported: ModuleNotFoundError')

    def test_a_builder_that_is_not_reached_has_a_row_for_its_own_desktop_too(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            nightly.save(root/'identity.json', dict(driver=BUILD, gitCommit=BUILD))
            with patch.object(nightly, 'command', side_effect=OSError(5, 'broken')):
                rows = nightly.run_host('m74', dict(ssh=['ssh', 'b'], root=str(root/'repo'), config='/private',
                                                    rows=[dict(name='guest', desktop='mint-cinnamon-x11')]),
                                        'vtest', root, root/'inputs.tar', root, own_desktop=True)
            self.assertEqual({c['status'] for r in rows for c in r['cells'].values()}, {'not_run'})
            self.assertEqual(rows[-1]['desktop'], 'mint-cinnamon-x11 (own desktop)')

    def test_a_frozen_recording_is_reported_as_red_and_one_that_could_not_run_is_not(self):
        for status in ('red', 'not_run'):
            with self.subTest(status), tempfile.TemporaryDirectory() as tmp:
                row = nightly.own_desktop_row('k72', dict(gitCommit=BUILD, driver=BUILD),
                                              dict(status=status, assertion='the picture stopped at 16.3 s', seconds=309), '/e')
                result = dict(release='v26.1224.1-nightly', build=BUILD, date='2026-12-24T13:00:00Z', desktops=[row])
                self.assertEqual(nightly.eligible_desktops(result), 0)   # it says nothing about the virtual machines' runs
                github = FakeGitHub()
                nightly.publish(github, result, Path(tmp))
                issues = [w for w in github.writes if w[0] == 'issue' and w[1] == 'nightly: kubuntu-kde-wayland (own desktop) failing']
                self.assertEqual(len(issues), status == 'red')
                if issues:
                    self.assertIn('**Two-minute recording**: the picture stopped at 16.3 s', issues[0][3])
                text = (Path(tmp)/'results.md').read_text()
                self.assertIn('Two-minute recording', text)
                self.assertIn('🔴' if status == 'red' else 'the picture stopped at 16.3 s |', text)

    def test_fedora_activation_still_refuses_a_covered_target(self):
        from test_surface_input_guards import context
        from tools.lab.surface_driver.api import RecipeFailed
        ctx, directory = context({'session':'wayland', 'compositor':{'kind':'gnome-lab-witness'},
                                  'focus':{'raise_before_input':True}})
        self.addCleanup(directory.cleanup)
        ctx._probe = Mock(return_value={'ok':False, 'obscuring_window':'Foreign confirmation', 'active':42})
        with self.assertRaisesRegex(RecipeFailed, 'Foreign confirmation'):
            ctx.click_at(25,35)
        self.assertTrue(ctx._probe.call_args.args[1]['raise'])
        ctx.target.pointer.assert_not_called()

    def catalog_run(self, *, staged, conclusion, ci, status_filter, ui_catalog=None, workflow_path=None):
        class Runs:
            repo = 'owner/repo'
            def __init__(self):
                self.downloaded = False
            def api(self, path):
                if '/jobs' in path:
                    jobs = [dict(name='ci / packages / sbom', conclusion='success'),
                            dict(name='ci / CI', conclusion=ci)]
                    if ui_catalog is not None:
                        jobs.append(dict(name='UI catalog', conclusion=ui_catalog))
                    return dict(jobs=jobs)
                if '/artifacts' in path:
                    return dict(artifacts=[dict(name='ui-catalog', expired=False)])
                status_filter.append('status=success' in path)
                run = dict(id=7, conclusion=conclusion)
                if workflow_path is not None:
                    run['path'] = workflow_path
                return dict(workflow_runs=[run])
            def gh(self, *args):
                self.downloaded = True
                (Path(args[args.index('--dir')+1])/'manifest.json').write_text(
                    json.dumps(dict(build=dict(gitCommit=BUILD, dirty=False))))
        with tempfile.TemporaryDirectory() as tmp:
            github = Runs()
            return nightly.catalog(github, BUILD, Path(tmp), staged=staged)['runId'], github.downloaded

    def test_stable_draft_catalog_accepts_a_failed_release_run_only_when_its_ci_passed(self):
        filters = []
        self.assertEqual(self.catalog_run(staged=True, conclusion='failure', ci='success', status_filter=filters), (7, True))
        self.assertEqual(filters, [False])
        with self.assertRaisesRegex(RuntimeError, 'no exact-build UI catalog'):
            self.catalog_run(staged=True, conclusion='failure', ci='failure', status_filter=[])
        with self.assertRaisesRegex(RuntimeError, 'no exact-build UI catalog'):
            self.catalog_run(staged=True, conclusion=None, ci='cancelled', status_filter=[])

    def test_nightly_catalog_accepts_a_failed_nightly_run_only_when_ui_catalog_passed(self):
        filters = []
        self.assertEqual(self.catalog_run(staged=False, conclusion='success', ci='success', status_filter=filters), (7, True))
        self.assertEqual(filters, [False])
        self.assertEqual(self.catalog_run(staged=False, conclusion='failure', ci='success',
                                          ui_catalog='success', workflow_path='.github/workflows/nightly.yml',
                                          status_filter=[]), (7, True))
        with self.assertRaisesRegex(RuntimeError, 'no exact-build UI catalog'):
            self.catalog_run(staged=False, conclusion='failure', ci='success', status_filter=[])
        with self.assertRaisesRegex(RuntimeError, 'no exact-build UI catalog'):
            self.catalog_run(staged=False, conclusion='failure', ci='success',
                             ui_catalog='failure', workflow_path='.github/workflows/nightly.yml', status_filter=[])
        with self.assertRaisesRegex(RuntimeError, 'no exact-build UI catalog'):
            self.catalog_run(staged=False, conclusion='failure', ci='success',
                             ui_catalog='success', workflow_path='.github/workflows/ci.yml', status_filter=[])

    def test_budgie_installs_dolphin_runtime_providers_with_the_probes(self):
        for profile in ('fedora45-budgie', 'fedora-gnome-wayland'):
            with self.subTest(profile=profile), tempfile.TemporaryDirectory() as tmp:
                self.rpm_install(Path(tmp), profile=profile)

    def rpm_install(self, root, *, profile, failure=False, desktop_changed=False, verify_failure=False):
        from tools.lab import nightly_desktop_guest as guest
        run, out, package = root/'run', root/'out', root/'published.rpm'
        run.mkdir(); out.mkdir(); package.write_bytes(b'published RPM test input')
        (run/'package.json').write_text('{"stale":true}')
        before = ('gnome-shell.x86_64 0:50.0-1.fc44\nqt6-qtbase.x86_64 0:6.10.2-2.fc44\n'
                  'kernel-core.x86_64 0:6.19.0-1.fc44\nkernel-core.x86_64 0:6.19.1-1.fc44\n')
        after = before.replace('6.10.2-2', '6.11.2-3')+'putgd.x86_64 0:26.1031.3384~nightly-1.fc44\n'
        if desktop_changed:
            after = after.replace('50.0-1', '50.5-1')
        with patch.object(guest.lab, 'verify_owned_guest', return_value={'profile': profile}), \
                patch.object(guest.lab, 'ssh', side_effect=[before, after]), \
                patch.object(guest.lab, 'put'), patch.object(guest.lab, 'ssh_args', return_value=['ssh']), \
                patch.object(guest.lab, 'command', return_value=SimpleNamespace(
                    returncode=1 if failure else 0, stdout='private transaction', stderr='solver diagnostic')) as command, \
                patch.object(guest.lab, 'verify_installed_binaries', side_effect=RuntimeError('binary mismatch')
                             if verify_failure else None, return_value={'/usr/bin/putgd': 'a'*64}) as verify:
            if failure or desktop_changed or verify_failure:
                with self.assertRaises(RuntimeError):
                    guest.install_rpm(run, package, out)
                self.assertFalse((run/'package.json').exists())
                if not verify_failure:
                    verify.assert_not_called()
            else:
                receipt = guest.install_rpm(run, package, out)
                self.assertEqual(receipt['installedBinarySha256'], {'/usr/bin/putgd': 'a'*64})
                self.assertEqual(json.loads((run/'package.json').read_text()), receipt)
                self.assertEqual([v['package'] for v in receipt['rpmTransaction']['packagesChanged']],
                                 ['putgd.x86_64', 'qt6-qtbase.x86_64'])
            script = command.call_args.kwargs['input']
            self.assertIn('sudo -n dnf ', script)
            self.assertNotIn('sudo -n rpm', script)
            budgie = profile == 'fedora45-budgie'
            for package in ('kf6-kconfig', 'kf6-kcoreaddons'):
                self.assertEqual(package + ' >= 6.33' in shlex.split(script), budgie)
            for protected in (guest.BUDGIE_DESKTOP if budgie else guest.FEDORA_DESKTOP):
                self.assertIn(protected, script)
            for probe in guest.FEDORA_TOOLS.split():
                self.assertIn(probe, script)
            inventory = json.loads((out/'rpm-before.json').read_text())
            self.assertEqual(len(inventory['kernel-core.x86_64']), 2)
            self.assertIn('solver diagnostic', (out/'rpm-install.txt').read_text())


    def arch_install(self, plan, after):
        """install_arch() with its real shell script, and a pacman that answers PLAN and then has AFTER installed."""
        from tools.lab import nightly_desktop_guest as guest
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            run, out, programs, package = root/'run', root/'out', root/'bin', root/'published.pkg.tar.zst'
            for folder in (run, out, programs):
                folder.mkdir()
            package.write_bytes(b'published package test input')
            (run/'package.json').write_text('{"stale":true}')
            (root/'now').write_text('hyprland 0.55-1\nqt6-base 6.11-1\n')
            (root/'plan').write_text(plan)
            (root/'after').write_text(after)
            (programs/'sudo').write_text('#!/bin/sh\nshift\nexec "$@"\n')
            (programs/'pacman').write_text('#!/bin/sh\ncd %s\necho "$*" >> asked\ncase "$*" in\n-Q) cat now;;\n*--print-format*) cat plan;;\n'
                                           '-U*) cp after now;;\nesac\n' % shlex.quote(str(root)))
            for program in programs.iterdir():
                program.chmod(0o755)
            real, ssh = guest.lab.command, Mock(return_value='')
            shell = lambda words, **more: real(['env', 'HOME=' + tmp, 'PATH=%s:%s' % (programs, os.environ['PATH']), *words], **more)
            with patch.object(guest.lab, 'verify_owned_guest'), patch.object(guest.lab, 'put'), patch.object(guest.lab, 'ssh', ssh), \
                    patch.object(guest.lab, 'ssh_args', return_value=[]), patch.object(guest.lab, 'command', shell), \
                    patch.object(guest.lab, 'verify_installed_binaries', return_value={'/usr/bin/putgd': 'a'*64}):
                try:
                    guest.install_arch(run, package, out, 'nightly')
                    error = None
                except RuntimeError as refused:
                    error = str(refused)
            receipt = json.loads((run/'package.json').read_text()) if (run/'package.json').exists() else None
            return error, receipt, (root/'asked').read_text().splitlines(), [call.args[1] for call in ssh.call_args_list]

    def test_the_pacman_package_comes_with_putgds_repository(self):
        old = 'hyprland 0.55-1\nqt6-base 6.11-1\n'
        error, receipt, asked, commands = self.arch_install('putgd 26.1-1\n', old + 'putgd 26.1-1\n')
        self.assertIsNone(error)
        self.assertEqual((receipt['format'], receipt['installedBinarySha256']), ('arch', {'/usr/bin/putgd': 'a'*64}))
        self.assertRegex(asked[-2], r'^-U --needed --noconfirm /.*/putgd-nightly\.pkg\.tar\.zst$')
        self.assertEqual(commands, ["printf '%s\\n' putgd-lab | sudo -S -p '' install -m 644 /usr/share/putgd/repo/putgd-nightly.conf /etc/pacman.d/putgd.conf\n"])

    def test_the_pacman_package_moves_nothing_that_is_installed(self):
        old = 'hyprland 0.55-1\nqt6-base 6.11-1\n'
        for plan, after, installs in (('putgd 26.1-1\nqt6-base 6.12-1\n', old, False),
                                      ('putgd 26.1-1\n', old.replace('0.55', '0.56') + 'putgd 26.1-1\n', True)):
            error, receipt, asked, commands = self.arch_install(plan, after)
            self.assertIn('without changing an installed package', error)
            self.assertEqual((receipt, commands), (None, []))
            self.assertEqual(any('-U --needed --noconfirm' in line for line in asked), installs)

    def test_guest_service_selection_is_explicit_and_never_changes_host_default(self):
        from tools.lab import lab, lab_keyring
        self.assertEqual(lab.guest_secret_prefix({}), '')
        prefix = lab.guest_secret_prefix({'secret_service': ':1.123'})
        self.assertIn('SECRET_SERVICE_BUS_NAME=:1.123', prefix)
        self.assertIn('QTKEYCHAIN_BACKEND=libsecret', prefix)
        for name in ('org.freedesktop.secrets', ':1.2\nexec bad', 123):
            with self.assertRaises(lab.LabError):
                lab.guest_secret_prefix({'secret_service': name})
        from types import SimpleNamespace
        calls = []
        def run(argv, **kwargs):
            calls.append(argv)
            return SimpleNamespace(returncode=0, stdout='o "/"' if 'ReadAlias' in argv else '')
        with patch.dict('os.environ', {'SECRET_SERVICE_BUS_NAME': ':1.123'}):
            lab_keyring.secret_service(run)
        self.assertTrue(all(':1.123' in call for call in calls))


    def receipt(self, root, *, functional='passed', review=True, cleanup=None, note='pixel oracle mismatch', recipe='outcomes.region_upload'):
        value = dict(environment=dict(build=BUILD, observed_build=dict(gitCommit=BUILD,dirty=False),
                coverage_export=dict(published=True,scanned_before_copy=True,copy_scan_passed=True),
                cleanup_errors=cleanup), secret_scan=dict(passed=True),
            interactions=[dict(recipe=recipe,functional=functional,review=review,visual='frames',note=note)])
        (root/'receipt.json').write_text(json.dumps(value))
        (root/'coverage.json').write_text('{}')
        mark_terminal(root, 0 if functional == 'passed' else 2)


    def test_secret_file_permissions(self):
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'token';path.write_text('synthetic-only');path.chmod(0o644)
            with self.assertRaises(RuntimeError):nightly.private_file(path)
            path.chmod(0o600);self.assertEqual(nightly.private_file(path),path)
            link=Path(tmp)/'link';link.symlink_to(path)
            with self.assertRaises(RuntimeError):nightly.private_file(link)


    def test_an_earlier_lend_is_not_this_attempts_carry_back_through_a_home_alias(self):
        with tempfile.TemporaryDirectory() as tmp:
            real = Path(tmp)/'var/home'
            folder = real/'putgd-lab/proton/receipts/2026-11-26T12-59-01Z-run'
            folder.mkdir(parents=True)
            (folder/'lend.json').write_text('{}')
            (real/'putgd-lab/locks').mkdir(parents=True)
            alias = Path(tmp)/'home'
            alias.symlink_to(real)
            (real/'putgd-lab/locks/proton-registry.json').write_text(json.dumps(dict(lastLend=dict(
                run='/current', carriedBack='carry-back-1.json', receipts=str(folder)))))
            with patch.object(nightly.Path, 'home', return_value=alias):
                before = nightly.lend_receipts()  # read through the alias, as the worker does
                self.assertFalse(nightly.baton_returned('/current', before))
                self.assertTrue(nightly.baton_returned('/current', set()))
            # A linked lend.json keeps its own name, so private_file still sees and refuses the link.
            linked = real/'putgd-lab/proton/receipts/2026-11-26T13-00-00Z-run'
            linked.mkdir()
            (linked/'lend.json').symlink_to(folder/'lend.json')
            with patch.object(nightly.Path, 'home', return_value=alias):
                self.assertIn(linked/'lend.json', nightly.lend_receipts())
                with self.assertRaises(RuntimeError):
                    nightly.private_file(linked/'lend.json')

    def test_stable_draft_requires_explicit_named_opt_in_and_timer_ignores_it(self):
        draft = dict(tag_name='v26.1104.3870', draft=True, published_at=None)
        published = dict(tag_name='v26.1104.3869-nightly', draft=False, published_at='today')
        nightly.validate_release(draft, draft['tag_name'], True)
        for release, tag, opt_in in ((draft, draft['tag_name'], False),
                                     (published, published['tag_name'], True),
                                     (dict(draft, draft=False), draft['tag_name'], True),
                                     (dict(draft, prerelease=True), draft['tag_name'], True),
                                     (draft, 'v26.1104.9999', True)):
            with self.subTest(tag=tag, opt_in=opt_in), self.assertRaises(RuntimeError):
                nightly.validate_release(release, tag, opt_in)
        self.assertIs(nightly.select_release([draft, published]), published)


    def draft_assets(self, root, *, corrupt=False, build=BUILD):
        import hashlib
        tag = 'v26.1104.3870'
        package = f'putgd-{tag[1:]}-ubuntu26.04-x86_64.deb'
        payloads = {package: b'synthetic package', 'release-builds.json': json.dumps(
            dict(release=dict(tag=tag, gitCommit=build))).encode()}
        payloads['SHA256SUMS'] = ''.join(hashlib.sha256(data).hexdigest()+'  '+name+'\n'
                                       for name, data in payloads.items()).encode()
        names = list(payloads)
        github = Mock(repo='owner/repo')
        github.api.side_effect = [dict(object=dict(type='tag', sha='b'*40)),
                                  dict(object=dict(type='commit', sha=BUILD))]
        def asset(asset_id, target):
            target.write_bytes(b'corrupted' if corrupt and asset_id == 0 else payloads[names[asset_id]])
        github.asset.side_effect = asset
        release = dict(assets=[dict(id=i, name=name) for i, name in enumerate(names)])
        identity = nightly.release_assets(github, tag, root/'packages',
            [dict(asset='ubuntu26.04-x86_64.deb')], release=release)
        github.gh.assert_not_called()
        self.assertEqual(github.asset.call_count, 3)
        self.assertEqual(identity['gitCommit'], BUILD)


    def test_stable_draft_controller_isolates_state_and_has_no_github_writes(self):
        tag = 'v26.1104.3870'
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            state = root/'state'
            state.mkdir()
            (state/'last-run.json').write_text('nightly sentinel')
            github = Mock(repo='owner/repo')
            github.api.return_value = [dict(tag_name=tag, draft=True),
                                       dict(tag_name=tag+'-nightly', draft=False)]
            config = dict(state=str(state), repository='owner/repo', builders={
                h: dict(rows=[dict(name=h, desktop=h, asset='ubuntu26.04-x86_64.deb')])
                for h in nightly.HOSTS})
            args = SimpleNamespace(stable_draft=True, tag=tag, now=False, desktops=['d69'],
                                   config=root/'config.json', draft_token_file=root/'draft-token')
            def assets(_github, _tag, out, rows, **kwargs):
                self.assertTrue(kwargs['release']['draft'])
                self.assertEqual(len(rows), 1)
                out.mkdir()
                (out/'SHA256SUMS').write_text('synthetic checksums')
                return dict(gitCommit=BUILD)
            def run(_builders, _tag, _artifacts, out, result, **kwargs):
                self.assertEqual(list(_builders), ['d69'])
                result['desktops'] = nightly.not_run_rows('d69', config['builders']['d69'], 'dry run', out)
            with patch.object(nightly, 'GitHub', return_value=github) as client, \
                 patch.object(nightly, 'release_assets', side_effect=assets), \
                 patch.object(nightly, 'catalog', return_value={}), \
                 patch.object(nightly, 'command', return_value=BUILD), \
                 patch.object(nightly, 'run_hosts', side_effect=run), \
                 patch.object(nightly, 'follow_nightly') as follow:
                nightly.controller(args, config)
                client.assert_called_with('owner/repo', root/'draft-token')
                prior = json.loads((state/'stable-drafts'/tag/'last-run.json').read_text())
                # Draft snapshots are independent: a later run never reads an
                # earlier snapshot's results.
                Path(prior['results']).write_text('obsolete draft snapshot')
                nightly.controller(args, config)
            follow.assert_not_called()
            github.issues.assert_not_called()
            github.issue.assert_not_called()
            self.assertEqual(github.api.call_count, 2)  # Only read the named release per snapshot.
            self.assertNotIn('releases/tags/', str(github.api.call_args_list))
            self.assertEqual((state/'last-run.json').read_text(), 'nightly sentinel')
            self.assertFalse((state/(tag+'.json')).exists())
            marker = json.loads((state/'stable-drafts'/tag/'last-run.json').read_text())
            out = Path(marker['results']).parent
            self.assertTrue((out/'results.md').is_file())
            self.assertEqual(len(list(out.glob('d69-d69-*-receipt.json'))), 1)  # One receipt per builder and row.
            self.assertIn('dry run', (out/'results.md').read_text())

    def test_checksum_failure_blocks_before_guest_launch(self):
        class GitHub:
            repo='owner/repo'
            def gh(self,*args):
                target=Path(args[args.index('--dir')+1]);name=args[args.index('--pattern')+1]
                (target/name).write_text('0'*64+'  package.deb\n' if name=='SHA256SUMS' else '{}')
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(RuntimeError,'checksum mismatch'):
                nightly.release_assets(GitHub(),'v26.1031.3384-nightly',Path(tmp)/'packages',[dict(asset='ubuntu26.04-x86_64.deb')])


if __name__=='__main__':unittest.main()
