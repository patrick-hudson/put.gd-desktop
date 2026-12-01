"""The CI summary reports each cache actions/cache failed to save or restore (#2161)."""
import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('ci_cache_report', ROOT / 'tools/ci/cache_report.py')
cache_report = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cache_report)

TAR = 'Failed to save: "/usr/sbin/tar" failed with error: The process \'/usr/sbin/tar\' failed with exit code 2'


class Failures(unittest.TestCase):
    def test_only_actions_cache_save_and_restore_warnings_count(self):
        annotations = {
            1: [{'annotation_level': 'warning', 'message': TAR},
                {'annotation_level': 'warning', 'message': 'Node.js 20 actions are deprecated.'},
                {'annotation_level': 'failure', 'message': 'Process completed with exit code 1.'}],
            2: [{'annotation_level': 'warning', 'message': 'Failed to restore: Cache service responded with 503'}],
            3: [{'annotation_level': 'warning', 'message': TAR}],
        }
        jobs = [{'id': 1, 'name': 'packages / native (fedora44)', 'conclusion': 'success'},
                {'id': 2, 'name': 'linux (24.04)', 'conclusion': 'success'},
                {'id': 3, 'name': 'never ran', 'conclusion': 'skipped'}]
        found = cache_report.failures(jobs, annotations.__getitem__)
        self.assertEqual(found, [('packages / native (fedora44)', TAR),
                                 ('linux (24.04)', 'Failed to restore: Cache service responded with 503')])
        self.assertIn('| packages / native (fedora44) |', cache_report.summary(found))
        self.assertIn('worked', cache_report.summary([]))


if __name__ == '__main__':
    unittest.main()
