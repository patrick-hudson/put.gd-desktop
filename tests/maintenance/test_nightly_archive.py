"""Synthetic controller filesystem and object storage tests, no desktop or AWS access."""
import gzip
import io
import os
from pathlib import Path
import signal
import sys
import threading
import tarfile
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import nightly_archive as a


class Memory:
    def __init__(self):
        self.data = {}

    def put(self, key, stream, digest):
        value = self.data.setdefault(key, stream.read())
        a.require(a.sha(value) == digest)
        return 'version'

    def get(self, key, version):
        a.require(version == 'version')
        return version, io.BytesIO(self.data[key])


class Retention(unittest.TestCase):
    def setUp(self):
        self.addCleanup(os.umask, os.umask(0o077))
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name).resolve()
        self.root = root
        home = patch.dict(os.environ, HOME=str(root))
        home.start()
        self.addCleanup(home.stop)
        self.index = root/'index'
        self.index.mkdir()
        self.tag = 'v26.1111.4567-nightly'
        self.run = root/(self.tag+'-aabbccdd')
        self.folder = self.run/'artifacts/packages'
        self.folder.mkdir(parents=True)
        self.pkg = self.folder/('putgd-'+self.tag[1:]+'-fedora44-x86_64.rpm')
        self.pkg.write_bytes(b'package')
        self.hash = a.nightly.digest(self.pkg)
        release = dict(tag=self.tag, gitCommit='a'*40, channel='nightly')
        builds = self.folder/'release-builds.json'
        a.commit(builds, dict(release=release))
        (self.folder/'SHA256SUMS').write_text(self.hash+' '+self.pkg.name+'\n'+a.nightly.digest(builds)+' '+builds.name)
        a.commit(self.folder.parent/'identity.json', dict(release, driver='b'*40,
                 catalog=dict(manifestSha256='c'*64), packages={self.pkg.name:self.hash}))
        self.cell = dict(status='green', assertion='PRIVATE', attempts=[dict(status='red', receipt='PRIVATE')])
        row = dict(host='d69', driver='b'*40, cells=dict(copy_text=self.cell))
        a.commit(self.run/'results.json', dict(release=self.tag, stableDraft=False, build='a'*40,
                 desktops=[row], issueUrl='PRIVATE'))
        (self.run/'results.md').write_text('PRIVATE')
        a.commit(self.run/'published.json', a.publication(self.run))
        last = root/'v26.1112.4568-nightly-12345678'
        last.mkdir()
        a.commit(last/'results.json', dict(release=last.name[:-9], stableDraft=False, build='d'*40))
        (last/'artifacts').mkdir()
        a.commit(last/'artifacts/identity.json', {})
        a.commit(last/'published.json', a.publication(last))
        self.last = last
        a.commit(root/'last-run.json', dict(results=str(last/'results.json')))
        self.policy = root/'policy'
        a.commit(self.policy, dict(history={}, holds=[]))
        self.store = Memory()
        self.legacy = root/'legacy'
        self.legacy.mkdir()
        self.legacy_index()
        self.age()

    def age(self):
        old = time.time()-a.WEEK-60
        for path in self.run.rglob('*'):
            os.utime(path, (old, old))

    def legacy_index(self, record=None):
        archives = {str(i):{} for i in range(38)}
        if record:
            del archives['0']
            archives[self.run.name] = record
        data = gzip.compress(a.encode(dict(archives=archives)))
        (self.legacy/'index.json.gz').write_bytes(data)
        (self.legacy/'index.sha256').write_text(a.sha(data))

    def act(self, action):
        return a.process(self.run, dict(builders={'d69': {}}), self.policy, self.index,
                         self.store, action, self.legacy, lambda: None)

    def test_roundtrip_and_retry(self):
        self.assertEqual(self.act('plan')['bytes'], 7)
        self.assertFalse(self.store.data)
        self.act('archive')
        self.assertTrue(self.pkg.exists())
        manifest = next(v for k, v in self.store.data.items() if 'manifest' in k)
        self.assertNotIn(b'PRIVATE', manifest)
        self.assertIn(b'"red"', manifest)
        self.act('expire')
        self.assertFalse(self.pkg.exists())
        self.assertEqual(self.act('expire')['status'], 'expired')
        self.act('restore')
        self.assertEqual(self.pkg.read_bytes(), b'package')
        self.assertEqual(self.act('expire')['status'], 'restored')

    def test_legacy_reconstruction(self):
        tar = self.run/'inputs.tar'
        with tarfile.open(tar, 'w') as stream:
            stream.add(self.folder.parent, arcname='artifacts')
        record = a.capture_transfer(self.run, self.root)
        self.legacy_index(record)
        tar.unlink()
        self.act('expire')
        self.act('restore-transfer')
        self.assertEqual(a.nightly.digest(tar), record['sha256'])
        with self.assertRaises(ValueError):
            self.act('restore-transfer')

    def test_corrupt_remote_blocks_expiry(self):
        self.act('archive')
        self.store.data['v1/packages/'+self.hash] = b'corrupt'
        with self.assertRaisesRegex(ValueError, 'readback'):
            self.act('archive')
        with self.assertRaises(ValueError):
            self.act('expire')
        self.assertTrue(self.pkg.exists())

    def test_interrupted_expiry_rechecks_identity(self):
        with patch.object(a, 'unused', side_effect=InterruptedError), self.assertRaises(InterruptedError):
            self.act('expire')
        self.pkg.write_bytes(b'package')
        self.age()
        with self.assertRaises(ValueError):
            self.act('expire')
        self.assertTrue(self.pkg.exists())

    def test_open_and_linked_files(self):
        with self.pkg.open('rb'), self.assertRaisesRegex(ValueError, 'busy'):
            self.act('expire')
        os.link(self.pkg, self.root/'shared')
        with self.assertRaisesRegex(ValueError, 'unsafe'):
            self.act('expire')

    def test_restore_refuses_overwrite_and_bad_readback(self):
        self.act('expire')
        self.store.data['v1/packages/'+self.hash] = b'bad'
        with self.assertRaises(ValueError):
            self.act('restore')
        self.assertFalse(self.pkg.exists())
        self.pkg.write_bytes(b'new')
        with self.assertRaises(ValueError):
            self.act('restore')
        self.assertEqual(self.pkg.read_bytes(), b'new')

    def test_hold_recent_and_baseline(self):
        (self.run/'retain').touch()
        with self.assertRaisesRegex(ValueError, 'held'):
            self.act('expire')
        (self.run/'retain').unlink()
        self.pkg.touch()
        with self.assertRaisesRegex(ValueError, 'recent'):
            self.act('expire')
        self.age()
        (self.root/'last-run.json').write_bytes(a.encode(dict(results=str(self.run/'results.json'))))
        with self.assertRaisesRegex(ValueError, 'baseline'):
            self.act('expire')
        self.assertFalse(self.store.data)

    def test_worker_cleanup_and_incomplete(self):
        row = dict(host='d69')
        builders = {'d69': {}}
        with self.assertRaisesRegex(ValueError, 'cleanup'):
            a.worker_checks([row], builders)
        row['driver'] = 'b'*40
        slot = self.root/'putgd-lab/locks/tier1-guest.lock.d'
        slot.mkdir(parents=True)
        with self.assertRaisesRegex(ValueError, 'cleanup'):
            a.worker_checks([row], builders)
        slot.rmdir()
        row.update(runId='id', evidence=str(self.root/'ne/01234567/test'))
        with self.assertRaisesRegex(ValueError, 'cleanup'):
            a.worker_checks([row], builders)
        (self.folder.parent/'identity.json').unlink()
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            self.act('expire')

    def test_sealed_baseline_and_no_transfer(self):
        self.act('expire')
        with self.assertRaisesRegex(ValueError, 'no-transfer'):
            self.act('restore-transfer')
        self.assertFalse(self.pkg.exists())
        (self.last/'published.json').unlink()
        with self.assertRaisesRegex(ValueError, 'baseline'):
            self.act('plan')

    def test_partial_restoration(self):
        name = 'putgd-'+self.tag[1:]+'-x86_64.AppImage'
        identity = self.folder.parent/'identity.json'
        value = a.read(identity)
        value['packages'][name] = self.hash
        identity.write_bytes(a.encode(value))
        (self.run/'published.json').write_bytes(a.encode(a.publication(self.run)))
        with (self.folder/'SHA256SUMS').open('a') as out:
            out.write('\n'+self.hash+' '+name)
        (self.folder/name).write_bytes(b'package')
        self.age()
        self.act('expire')
        self.pkg.write_bytes(b'package')
        self.assertEqual(self.act('plan')['status'], 'partial')
        self.act('restore')
        self.assertEqual(self.act('plan')['status'], 'restored')

    def test_lease_renewal_and_shutdown(self):
        with patch.object(a.desktop_lock, 'Desktop') as factory:
            lease = factory.return_value
            lease.extend.return_value = {'wasExpired': False}
            with self.assertRaises(SystemExit), a.quiet() as renew:
                renew()
                lease.extend.assert_called_once()
                a.terminate()
            lease.release.assert_called_once()
            lease.extend.side_effect = RuntimeError
            with self.assertRaises(SystemExit), a.quiet() as renew:
                renew()
            self.assertEqual(lease.release.call_count, 2)

    def test_background_loss_prevents_install(self):
        self.act('expire')
        failed = threading.Event()
        def extension(*args):
            if threading.current_thread() is not threading.main_thread():
                failed.set()
                raise OSError
            return {'wasExpired': False}
        with patch.object(a.desktop_lock, 'Desktop') as factory:
            lease = factory.return_value
            lease.extend.side_effect = extension
            with self.assertRaisesRegex(SystemExit, 'Quiet lease lost'), a.quiet(interval=0.01):
                self.assertTrue(failed.wait(2))
                self.act('restore')
            lease.release.assert_called_once()
        self.assertFalse(self.pkg.exists())

    def test_termination_windows_and_refusal_to_take_over(self):
        previous = signal.signal(signal.SIGTERM, a.terminate)
        self.addCleanup(signal.signal, signal.SIGTERM, previous)
        for phase in ('acquire', 'release'):
            with patch.object(a.desktop_lock, 'Desktop') as factory:
                lease = factory.return_value
                lease.extend.return_value = {'wasExpired': False}
                finished = []
                def interrupt(*_):
                    signal.raise_signal(signal.SIGTERM)
                    finished.append(phase)
                getattr(lease, phase).side_effect = interrupt
                with self.assertRaises(SystemExit), a.quiet():
                    pass
                self.assertEqual(finished, [phase])
                lease.release.assert_called_once()
        with patch.object(a.desktop_lock, 'LOCK_DIR', str(self.root/'locks')):
            other = a.desktop_lock.Desktop(self.root/'locks', 'd69', resource='quiet')
            other.acquire('operator', 'other', 'unconfirmed exit', 1)
            state = a.desktop_lock.parse_lock(other.lock.read_text())
            state['expires'] = '2000-01-01T00:00:00Z'
            other.lock.write_text(a.desktop_lock.render_lock(state))
            before = other.lock.read_bytes()
            with self.assertRaises(a.desktop_lock.LockError), a.quiet():
                self.fail('took over an expired lease')
            self.assertEqual(other.lock.read_bytes(), before)

    def test_conflicting_recovery(self):
        self.legacy_index(dict(sha256='a'*64))
        with self.assertRaisesRegex(ValueError, 'transfer'):
            a.reconstruct(self.run, self.folder, self.legacy, dict(sha256='b'*64))

    def test_delivery_independent_of_outcome(self):
        nightly = a.nightly
        for delivered, stable in [(False, False), (True, True), (True, False)]:
            with tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp)
                def dispatch(*args, **kwargs):
                    if delivered:
                        self.assertTrue((out/'inputs.tar').read_bytes())
                        kwargs['delivered'].set()
                    return [dict(status='red')]
                with patch.object(nightly, 'run_host', dispatch):
                    nightly.run_hosts({'worker':{}}, self.tag, self.folder.parent, out,
                                      dict(stableDraft=stable), dispatch)
                self.assertEqual((out/'inputs.tar').exists(), stable or not delivered)
