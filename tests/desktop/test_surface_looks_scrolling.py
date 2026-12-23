"""Checks that looked at the wrong thing on one desktop: where they look now (selectors and scrolling, 2026-12-23)."""
import sys
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.recipes import scroll, tray  # noqa: E402


class Places(unittest.TestCase):
    def test_gnomes_menu_rows_are_text(self):
        for menu, role in (({'role': 'label'}, 'label'), ({}, 'menu item')):
            s = mock.Mock(left_out=False)
            with mock.patch.multiple(tray, _menu=mock.DEFAULT, _press=mock.DEFAULT, _by_pixels=mock.Mock(return_value=False),
                                     _profile=mock.Mock(return_value={'icon': {'application': 'shell'}, 'menu': menu})):
                scroll.tray_row(mock.Mock(fixture=lambda name: s), 'other-captures', 'Capture scrolling region')
            s.click_row.assert_called_once_with('Capture scrolling region', application='shell', role=role)


if __name__ == '__main__':
    unittest.main()
