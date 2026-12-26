"""Exercise the same synthetic evidence in the offline desktop archive and the verified pin."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

offline = sys.argv[1:] == ['archive']
if not offline and sys.argv[1:] != ['pin']:
    raise SystemExit('Expected archive or pin')
sys.path.insert(0, str(Path.cwd()))
if offline:
    # A namespace import must never borrow a driver beside the archive.
    other = tempfile.TemporaryDirectory()
    unittest.addModuleCleanup(other.cleanup)
    driver = Path(other.name) / 'tools/lab/surface_driver'
    driver.mkdir(parents=True)
    (driver / '__init__.py').write_text("raise AssertionError('foreign driver imported')\n")
    sys.path.append(other.name)
from tools.lab import lab, nightly_desktops as nightly  # noqa: E402
from tools.lab.map_suite import results  # noqa: E402

if offline:
    from tools.lab import terminal_evidence as auditor
else:
    from tools.lab.surface_driver import collect as auditor

RECIPE = 'history.search'
BUILD = 'a' * 40


class Receipts(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.out = self.root / 'row'
        self.attempt = self.out / 'attempt'
        self.archive = self.out / 'attachments.tgz'
        self.manifest = self.out / 'completion-manifest.json'
        self.export = dict(published=True, scanned_before_copy=True, copy_scan_passed=True)
        self.row = dict(recipe=RECIPE, functional='passed', frames=[dict(path='frame.png')])
        self.environment = dict(coverage_export=self.export, build=BUILD,
                                observed_build=dict(gitCommit=BUILD, dirty=False))
        self.receipt = dict(environment=self.environment, interactions=[self.row], secret_scan=dict(passed=True))
        self.write_attempt()

    def write_attempt(self, **changes):
        nightly.save(self.attempt / 'receipt.json', self.receipt)
        nightly.save(self.attempt / 'coverage.json', {})
        (self.attempt / 'frame.png').write_bytes(b'synthetic')
        proof = dict(schemaVersion=1, exit_code=0, secret_scan=True, coverage_export=True,
                     files={name: nightly.digest(self.attempt / name) for name in ('receipt.json', 'coverage.json')})
        nightly.save(self.attempt / 'terminal.json', {**proof, **changes})

    def test_verdicts(self):
        cell = nightly.verdict(self.attempt, RECIPE)
        self.assertEqual(cell['status'], 'green')
        self.assertEqual(cell['terminal'], json.loads((self.attempt / 'terminal.json').read_bytes()))
        self.assertEqual(results.verdict(self.attempt, RECIPE, BUILD)[0], 'passed')
        self.assertEqual(results.verdict(self.attempt, RECIPE, 'b' * 40)[0], 'couldnt-run')
        (self.attempt / 'frame.png').unlink()
        self.assertEqual(results.verdict(self.attempt, RECIPE, BUILD)[0], 'couldnt-run')
        self.row.update(functional='failed', cause='outcome', note='synthetic failure')
        self.write_attempt(exit_code=1)
        self.assertEqual(nightly.verdict(self.attempt, RECIPE)['status'], 'red')
        (self.attempt / 'terminal.json').unlink()
        self.assertEqual(nightly.verdict(self.attempt, RECIPE)['status'], 'not_run')
        # A missing proof must not erase an outcome failure from the map.
        self.assertEqual(results.verdict(self.attempt, RECIPE, BUILD), ('failed', 'synthetic failure'))

    def assert_refused(self):
        self.assertEqual(nightly.verdict(self.attempt, RECIPE)['status'], 'not_run')
        self.assertEqual(results.verdict(self.attempt, RECIPE, BUILD)[0], 'couldnt-run')
        with self.assertRaisesRegex(RuntimeError, 'collection refused'):
            nightly.earlier_archive(self.out, [self.attempt])

    def test_refusals(self):
        for change in (dict(exit_code=True), dict(exit_code=3), dict(secret_scan=False),
                       dict(coverage_export=False), dict(schemaVersion=2), dict(files={})):
            with self.subTest(change):
                self.write_attempt(**change)
                self.assert_refused()
        # Even matching hashes cannot excuse a missing scan or export.
        for flags in (self.export, self.receipt['secret_scan']):
            for name in flags:
                with self.subTest(name):
                    flags[name] = False
                    self.write_attempt()
                    self.assert_refused()
                    flags[name] = True
        for name in ('receipt.json', 'coverage.json'):
            self.write_attempt()
            path = self.attempt / name
            path.write_bytes(path.read_bytes() + b' ')
            self.assert_refused()

    def test_collect_checks_every_attempt_before_exclusive_creation(self):
        second = self.out / 'second'
        second.mkdir()
        with self.assertRaises(ValueError):
            auditor.collect([self.attempt, self.attempt], self.archive)
        with self.assertRaisesRegex(RuntimeError, 'collection refused'):
            auditor.collect([self.attempt, second], self.archive)
        self.assertFalse(self.archive.exists())
        self.archive.write_bytes(b'earlier')
        with self.assertRaises(FileExistsError):
            auditor.collect([self.attempt], self.archive)
        self.assertEqual(self.archive.read_bytes(), b'earlier')

    def test_recovery(self):
        run = self.root / 'run'
        with (patch.object(lab, 'state', return_value=dict(id='fixture')),
              patch.object(lab, 'reset') as reset, patch.object(nightly, 'finish_retirement') as finish):
            (self.attempt / 'terminal.json').unlink()
            with self.assertRaisesRegex(RuntimeError, 'collection refused'):
                nightly.retire(run, self.out, {})
            reset.assert_not_called()
            finish.assert_not_called()
            self.assertFalse(self.archive.exists() or self.manifest.exists())
            self.write_attempt(exit_code=2)
            nightly.retire(run, self.out, {})
            finish.assert_called_once_with(run, self.out)
            manifest = json.loads(self.manifest.read_bytes())
            self.assertEqual(manifest['outcome'], 'failed')
            self.assertEqual(manifest['files'][self.archive.name], nightly.digest(self.archive))
            self.assertEqual(nightly.earlier_archive(self.out, [self.attempt]), self.archive)
            # A reusable archive never excuses changed loose evidence.
            (self.attempt / 'coverage.json').write_text('[]')
            self.assert_refused()
            self.write_attempt(exit_code=2)
            self.archive.write_bytes(self.archive.read_bytes()[:-4])
            self.assertIsNone(nightly.earlier_archive(self.out, [self.attempt]))
            original = self.archive.read_bytes()
            nightly.retire(run, self.out, {})
            self.assertEqual(self.archive.read_bytes(), original)
            replacement, = self.out.glob('attachments-recovery-*.tgz')
            self.assertEqual(nightly.earlier_archive(self.out, [self.attempt]), replacement)

    if offline:
        def test_archived_monitor_runs_keep_failures_and_original_source(self):
            from types import SimpleNamespace
            from tools.lab import multi_output_checks as monitors

            nightly.save(self.out / 'guest.json', dict(desktop='kubuntu-kde-wayland', package='deb'))
            recipe = 'monitors.menus'
            self.row.update(recipe=recipe, at='2026-12-22T01:00:00Z')
            self.write_attempt()
            code = 'tools/lab/surface_driver/recipes/monitors.py@' + 'b' * 40
            self.attempt.with_suffix('.code').write_text(code)
            nightly.save(self.attempt.with_suffix('.source'), dict(commit='c' * 40, changed=[]))
            self.attempt = self.out / 'later'
            self.row.update(at='2026-12-22T02:00:00Z')
            self.write_attempt(secret_scan=False)
            self.attempt = self.out / 'earlier'
            self.row.update(at='2026-12-22T00:00:00Z', functional='failed', cause='outcome', note='Wrong screen')
            self.write_attempt(exit_code=1)
            self.attempt = self.out / 'deliberate-older'
            self.write_attempt(exit_code=1)

            args = SimpleNamespace(recipes='monitors', issue=[recipe + '=7'], build=BUILD,
                                   tag='v26.1222.9030-nightly', output=self.root / '2026-12-22-monitor.json')
            self.assertEqual(monitors.collect(args, [self.out]), 0)
            rows = json.loads(args.output.read_text())['checks']
            self.assertEqual(len(rows), 3)
            self.assertTrue(all(r['key'] == 'two.menus' and r['placement'] == 'guest' for r in rows))
            passed, = (r for r in rows if r['result'] == 'passed')
            self.assertEqual(passed['failedAt'], [self.row['at']])
            self.assertEqual(passed['at'], '2026-12-22T01:00:00Z')
            self.assertEqual(passed['code'], code)
            self.assertEqual(passed['source'], dict(commit='c' * 40, changed=False))
            self.assertTrue(passed['sentence'].startswith('Capture delay, Capture monitor and Repeat last region'))
            failed, = (r for r in rows if r['result'] == 'failed' and not r.get('red'))
            self.assertEqual(failed['issue'], 7)
            self.assertNotIn('code', failed)
            red, = (r for r in rows if r.get('red'))
            self.assertNotIn('issue', red)

        def test_retired_desktops_still_appear_in_archive_summaries(self):
            from tools.lab import nightly_archive

            row = dict(desktop='test', host='example', cells=dict(long_recording=nightly.cell('green'),
                                                                 idle_memory=nightly.cell(assertion='no receipt')))
            result = dict(desktops=[row], build=BUILD)
            identity = dict(driver=BUILD, catalog=dict(manifestSha256='d' * 64))
            saved = nightly_archive.summary(result, identity, [{}])
            self.assertEqual(saved['rows'][0]['cells']['long_recording']['status'], 'green')
            self.assertIn('Two-minute recording', nightly.table(result))
            self.assertIn('no receipt', nightly.table(result))

        def test_retired_loan_marker_still_blocks_the_host(self):
            from unittest.mock import Mock
            from tools.lab import proton_lab

            lock = Mock()
            lock.status.return_value = dict(state='held', lock=dict(session='fixture'),
                                            blocked='lent copy outstanding, run proton_lab.py recover')
            with self.assertRaises(proton_lab.LabFailure):
                with proton_lab.holding(lock, 'fixture', 'test', 'check', heartbeat=False):
                    self.fail('The host must not use a session with an unresolved loan')
            lock.heartbeat.assert_not_called()
            lock.release.assert_not_called()


def tearDownModule():
    if offline:
        assert 'tools.lab.surface_driver' not in sys.modules


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])
