"""The lab group must never run against a partial copy in the app."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.ci import contracts, harness_tree  # noqa: E402


class LabPin(unittest.TestCase):
    def setUp(self):
        self.checkout = self.enterContext(patch.object(harness_tree.harness, 'checkout'))
        self.stage = self.enterContext(patch.object(harness_tree, 'prepare'))
        self.run_group = self.enterContext(patch.object(contracts, 'run_group', return_value=7))
        inventory = (contracts.ROOT / 'tests/ci/lab-suites.txt').read_text().splitlines()
        self.assertTrue(inventory)
        self.suites = self.enterContext(patch.object(contracts, 'suites', return_value=inventory))

    def test_default_uses_a_temporary_pin_and_propagates_errors(self):
        with patch.object(sys, 'argv', ['contracts.py', 'lab']), self.assertRaises(SystemExit) as stop:
            contracts.main()
        self.assertEqual(stop.exception.code, 7)
        pin, tree = self.stage.call_args.args
        self.checkout.assert_called_once_with(pin)
        self.stage.assert_called_once_with(pin, tree, contracts=True)
        self.run_group.assert_called_once_with('lab', contracts.ROOT / 'build/contracts', tree)
        self.assertNotEqual(tree, contracts.ROOT)
        self.assertFalse(tree.parent.exists())

    def test_missing_suite_blocks_an_explicit_pin_without_fetching(self):
        self.suites.return_value = self.suites.return_value[1:]
        with self.assertRaisesRegex(ValueError, 'pinned lab suites'):
            contracts.run_pinned('lab', Path('output'), Path('pin'))
        self.checkout.assert_not_called()
        self.run_group.assert_not_called()
