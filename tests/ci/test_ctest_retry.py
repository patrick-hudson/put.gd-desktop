"""An unrelated retry must leave CTest skips alone and still run fixture dependents."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/ci'))
import ctest_retry  # noqa: E402


class Retry(unittest.TestCase):
    def test_only_blocked_tests_must_pass_with_the_retry(self):
        first = '''<testsuite>
            <testcase name="setup" status="fail"><failure message="Failed"/></testcase>
            <testcase name="dependent" status="notrun"><skipped message="Fixture dependency failed"/>
              <system-out>Failed test dependencies: setup</system-out></testcase>
            <testcase name="optional" status="notrun"><skipped message="SKIP_REGULAR_EXPRESSION_MATCHED"/></testcase>
            <testcase name="optional_rc" status="notrun"><skipped message="SKIP_RETURN_CODE=77"/></testcase>
        </testsuite>'''
        labels = {name: ['integration'] for name in ('setup', 'dependent', 'optional', 'optional_rc')}
        for dependent, expected in [
            ('<testcase name="dependent" status="run"/>', 0),
            ('<testcase name="dependent" status="fail"><failure message="Failed"/></testcase>', 1),
            ('<testcase name="dependent" status="notrun"><skipped message="Fixture dependency failed"/></testcase>', 1),
            ('', 1),
        ]:
            with self.subTest(dependent=dependent), tempfile.TemporaryDirectory() as tmp:
                def run(args, junit, selection=None):
                    if selection is None:
                        junit.write_text(first)
                        return 8, 1, ['ctest']
                    self.assertEqual(selection, ['setup', 'dependent'])
                    junit.write_text(f'<testsuite><testcase name="setup" status="run"/>{dependent}</testsuite>')
                    return 0, 1, ['ctest']

                ledger = Path(tmp) / 'ledger.json'
                with patch.object(ctest_retry, 'registered', return_value=labels), patch.object(ctest_retry, 'run_ctest', run):
                    code = ctest_retry.main(['--ledger', str(ledger), '--junit', str(Path(tmp) / 'first.xml')])
                self.assertEqual(code, expected)
                result = json.loads(ledger.read_text())
                self.assertEqual(result['summary']['passedOnRetry'], ['setup'])
                self.assertEqual(result['summary']['failed'], ['dependent'] if expected else [])
                for name in ('optional', 'optional_rc'):
                    self.assertEqual(result['tests'][name]['outcome'], 'skipped')
                    self.assertEqual(len(result['tests'][name]['attempts']), 1)


if __name__ == '__main__':
    unittest.main()
