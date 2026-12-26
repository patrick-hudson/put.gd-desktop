"""Run the complete lab and surface inventories from the staged pin."""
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

    def test_missing_proof_suite_blocks_an_explicit_pin_without_fetching(self):
        self.suites.return_value.remove('tests/desktop/test_map_suite_proof.py')
        with self.assertRaisesRegex(ValueError, 'pinned lab suites'):
            contracts.run_pinned('lab', Path('output'), Path('pin'))
        self.checkout.assert_not_called()
        self.run_group.assert_not_called()


class SurfacePin(unittest.TestCase):
    def setUp(self):
        self.inventory = (contracts.ROOT / 'tests/ci/surface-suites.txt').read_text().splitlines()
        self.files = self.inventory.copy()
        self.enterContext(patch.object(harness_tree, 'prepare', side_effect=self.stage))
        self.pytest = self.enterContext(patch.object(contracts.subprocess, 'run'))

    def stage(self, pin, tree, *, contracts):
        self.assertTrue(contracts)
        (tree / 'tests/desktop').mkdir(parents=True)
        for name in self.files:
            (tree / name).touch()

    def test_pytest_gets_the_whole_inventory_in_order(self):
        self.pytest.return_value.returncode = 7
        self.assertEqual(contracts.run_pinned('surface', Path('output'), Path('pin')), 7)
        self.pytest.assert_called_once()
        command, = self.pytest.call_args.args
        self.assertEqual([arg for arg in command if arg.startswith('tests/')], self.inventory)

    def test_missing_or_extra_suite_blocks_pytest(self):
        for missing in ('test_surface_editor_input.py', 'test_surface_inflight.py'):
            with self.subTest(missing=missing):
                self.files = self.inventory.copy()
                self.files.remove('tests/desktop/' + missing)
                with self.assertRaisesRegex(ValueError, 'pinned surface suites'):
                    contracts.run_pinned('surface', Path('output'), Path('pin'))
        self.files = [*self.inventory, 'tests/desktop/test_surface_extra.py']
        with self.assertRaisesRegex(ValueError, 'pinned surface suites'):
            contracts.run_pinned('surface', Path('output'), Path('pin'))
        self.pytest.assert_not_called()
