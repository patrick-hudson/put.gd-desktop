"""Where the lab's own two windows have to be shown anew to come to the front."""
import importlib.util
import os
from pathlib import Path
import sys
import unittest
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.fixtures import proof  # noqa: E402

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
        for front, width in ((True, 1920), (False, 1920), (True, 930)):     # 930: in front, but beside another window
            page = SimpleNamespace(window=mock.Mock(), area=mock.Mock(), monitor=mock.Mock())
            page.window.is_active.return_value = front
            page.monitor.get_geometry.return_value = SimpleNamespace(width=1920, height=1080)
            page.area.get_allocated_width.return_value, page.area.get_allocated_height.return_value = width, 1080
            self.assertFalse(windows.Page.still_behind(page))       # once is enough: GTK asks again after True
            anew = not front or width != 1920
            self.assertEqual((page.window.hide.called, page.window.fullscreen_on_monitor.called), (anew, anew))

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


class WhereThePageIs(unittest.TestCase):
    """NixOS and Omarchy, 2026-12-23: put.gd's window opened beside the page, and the check selected where the picture had been."""
    BESIDE = {'x': 10, 'y': 50, 'width': 930, 'height': 1004}

    def now(self, boxes, drawn, kind='hyprctl', wanted=(780, 194, 360, 120)):
        boxes = list(boxes)

        def wait(look, words, timeout=10):
            for _ in range(6):
                if answer := look():
                    return answer
            raise RecipeFailed(words)

        def geometry(_role):
            box = boxes.pop(0) if len(boxes) > 1 else boxes[0]
            if box is None:
                raise RecipeBlocked('no place yet')
            return box
        rows = [dict(state='drawn', serial=1, rect=list(rect), window=size, monitor=[0, 0, 1920, 1080]) for rect, size in drawn]
        ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, wait=wait, geometry=geometry)
        with mock.patch.object(proof, '_window', return_value=('/r', lambda state=None: rows, lambda **_: None)):
            page = proof.page(SimpleNamespace(ctx=ctx, write=mock.Mock()))
            page.show(png=b'')
            return page.now(list(wanted))
    FULL = ((780, 194, 360, 120), [1920, 1080])
    HALF = ((285, 180, 360, 120), [930, 1004])

    def test_it_is_where_the_compositor_has_the_page(self):
        self.assertEqual(self.now([None, self.BESIDE], [self.FULL, self.HALF]), [295, 230, 360, 120])
        self.assertEqual(self.now([{'x': 0, 'y': 0, 'width': 1920, 'height': 1080}], [self.FULL]), [780, 194, 360, 120])

    def test_other_desktops_keep_the_place_they_had(self):
        self.assertEqual(self.now([None], [self.FULL], kind='kwin-script'), [780, 194, 360, 120])

    def test_without_one_certain_place_the_check_cannot_run(self):
        moving = [dict(self.BESIDE, x=n) for n in range(9)]
        for words, boxes, drawn in (('did not keep one place', [self.BESIDE], [self.FULL]),        # not drawn in its new size
                                    ('did not keep one place', moving, [self.FULL, self.HALF]),
                                    ('too small for its content', [dict(self.BESIDE, width=300)], [self.FULL, ((-30, 180, 360, 120), [300, 1004])])):
            with self.subTest(words=words), self.assertRaisesRegex(RecipeBlocked, words):
                self.now(boxes, drawn)


if __name__ == '__main__':
    unittest.main()
