"""Where the lab's own two windows have to be shown anew to come to the front."""
import importlib.util
import os
from pathlib import Path
import sys
import unittest
from types import SimpleNamespace
from unittest import mock

SCRIPT = Path(__file__).resolve().parents[2] / 'tools/lab/surface_driver/fixtures/proof_windows.py'


class Raising(unittest.TestCase):
    def test_a_window_is_shown_anew_where_no_program_may_raise_its_own(self):
        """Kubuntu, 2026-12-23: the paste window stayed in front of the page that the check wanted to click."""
        with mock.patch.dict(sys.modules, {'gi': mock.MagicMock(), 'gi.repository': mock.MagicMock()}):
            spec = importlib.util.spec_from_file_location('proof_windows_under_test', SCRIPT)
            windows = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(windows)
        for desktop, display, anew in (('KDE', 'GdkWaylandDisplay', True), ('ubuntu:GNOME', 'GdkWaylandDisplay', True), ('Budgie:GNOME', 'GdkWaylandDisplay', True),
                                       ('Hyprland', 'GdkWaylandDisplay', False), ('KDE', 'GdkX11Display', False), ('X-Cinnamon', 'GdkX11Display', False)):
            window = mock.Mock()
            windows.Gdk.Display.get_default.return_value = type(display, (), {})()
            with self.subTest(desktop=desktop, display=display), mock.patch.dict(os.environ, XDG_CURRENT_DESKTOP=desktop):
                windows.bring_up(window)
            self.assertEqual((window.hide.called, window.present.called), (anew, True))

    def test_on_hyprland_a_page_that_stays_behind_comes_as_a_new_window(self):
        """Omarchy, 2026-12-23: the paste window had taken the whole screen, and the page never came back."""
        with mock.patch.dict(sys.modules, {'gi': mock.MagicMock(), 'gi.repository': mock.MagicMock()}):
            spec = importlib.util.spec_from_file_location('proof_windows_under_test', SCRIPT)
            windows = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(windows)
        for front in (True, False):
            page = SimpleNamespace(window=mock.Mock())
            page.window.is_active.return_value = front
            self.assertFalse(windows.Page.still_behind(page))       # once is enough: GTK asks again after True
            self.assertEqual((page.window.hide.called, page.window.fullscreen_on_monitor.called), (not front, not front))

    def test_beside_the_panel_the_page_is_shown_anew_and_maximized_before_it_is_on_the_screen(self):
        """GNOME left a page that was still full screen as high as the monitor, and the check waited for a smaller one."""
        with mock.patch.dict(sys.modules, {'gi': mock.MagicMock(), 'gi.repository': mock.MagicMock()}):
            spec = importlib.util.spec_from_file_location('proof_windows_under_test', SCRIPT)
            windows = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(windows)
        page = SimpleNamespace(window=mock.Mock(), area=mock.Mock(), serial=4, beside=False)
        windows.Page.do(page, {'do': 'beside panel'})
        self.assertEqual([call[0] for call in page.window.method_calls], ['hide', 'unfullscreen', 'maximize', 'show', 'present'])
        self.assertEqual((page.serial, page.beside), (5, True))


if __name__ == '__main__':
    unittest.main()
