"""Verify live admission against the app commit. The full suite runs in the pinned harness."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.maintenance import harness  # noqa: E402
from tools.ci import catalog_policy  # noqa: E402


class GatePinProvenance(unittest.TestCase):
    """Only the exact clean app build can supply the classifier used for admission."""
    @classmethod
    def setUpClass(cls):
        pin = Path(os.environ['PUTGD_MAP_HARNESS'])
        commit = catalog_policy.verify(ROOT, pin)
        script = Path(__file__).resolve().parent / 'fixtures/gate_provenance.py'
        # Give a disposable, verified checkout access to the actual build
        # object. Keep the inventory checkout pristine and its history separate.
        with tempfile.TemporaryDirectory() as folder:
            copy = Path(folder) / 'harness'
            harness.checkout(copy, pin)
            cls.result = json.loads(subprocess.check_output(
                [sys.executable, '-I', '-B', '-S', script, ROOT, commit], cwd=copy,
                env={'PATH': os.environ['PATH'], 'GIT_ALLOW_PROTOCOL': 'file',
                     'GIT_CONFIG_GLOBAL': os.devnull, 'GIT_CONFIG_NOSYSTEM': '1'}, timeout=120))
            harness.verify(copy)
        harness.verify(pin)

    def test_the_build_commits_own_pin_and_classifier_are_read(self):
        self.assertEqual(self.result['app'], [self.result['loaded'][0], []])
        self.assertEqual(self.result['explicit'], self.result['app'])
        self.assertEqual(self.result['committed'], self.result['loaded'])

    def test_historical_admission_requires_the_original_sources(self):
        expected = self.result['app'] if (ROOT / catalog_policy.DRIVER).is_dir() else [None, ['catalog-pin-unavailable']]
        self.assertEqual(self.result['legacy'], expected)

    def test_invalid_policy_cannot_use_the_checkout_or_legacy_sources(self):
        for key in ('no-policy', 'no-checker', 'bad-json', 'duplicate', 'symlink', 'executable', 'not-a-commit', 'replaced'):
            with self.subTest(key=key):
                self.assertEqual(self.result[key], [None, ['catalog-pin-unavailable']])
        for key in ('gate.py', 'redact.py', 'policy-pattern', 'policy-flags', 'policy-excludedClasses'):
            with self.subTest(key=key):
                self.assertEqual(self.result[key][1], ['driver-classifier-differs-from-build'])
        for key in ('secret-states.json', 'policy-states'):
            with self.subTest(key=key):
                self.assertEqual(self.result[key][1], ['driver-pin-differs-from-build'])

    def test_an_edited_local_pin_is_refused(self):
        self.assertEqual(self.result['reduced'][1], ['driver-pin-differs-from-build'])

    def test_one_control_removed_from_one_state_is_refused(self):
        states, blockers = self.result['removed']
        self.assertEqual(blockers, ['driver-pin-differs-from-build'])
        self.assertIn('credentialAccessKey', states['09-stored-credential-hint'])

    def test_a_loaded_classifier_that_differs_from_the_build_is_refused(self):
        for key in ('pattern', 'flags', 'classes'):
            with self.subTest(key=key):
                self.assertEqual(self.result[key][1], ['driver-classifier-differs-from-build'])

    def test_an_unknown_build_commit_has_no_pin(self):
        for key in ('standalone', 'unknown', 'missing'):
            self.assertEqual(self.result[key], [None, ['catalog-pin-unavailable']])

    def test_the_catalog_must_be_complete_and_from_the_same_clean_build(self):
        self.assertEqual(self.result['wrong'], ['catalog-build-mismatch'])
        self.assertEqual(self.result['dirty'], ['catalog-build-mismatch'])
        self.assertEqual(self.result['wrong-tree'], ['catalog-build-mismatch'])
        self.assertEqual(self.result['harness'], ['catalog-build-mismatch'])
        self.assertEqual(self.result['clean'], [])
        self.assertEqual(self.result['explicit-clean'], [])
        self.assertEqual(self.result['incomplete'], ['catalog-secret-states-differ-from-pin'])


if __name__ == '__main__':
    unittest.main()
