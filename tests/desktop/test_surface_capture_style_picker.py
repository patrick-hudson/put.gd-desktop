"""The window for a gradient's second colour has a title of its own."""
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.recipes import capture_style  # noqa: E402


class Picker(unittest.TestCase):
    def test_each_button_waits_for_its_own_window(self):
        for control, title in (('captureStyleColor', 'Backdrop color'), ('captureStyleColorEnd', 'Gradient end color')):
            shown, used = [None], []
            ctx = SimpleNamespace(profile={'windows': {}}, keys=mock.Mock(), type_text=mock.Mock(), frame=mock.Mock(),
                                  wait=lambda ready, what: self.assertTrue(ready(), what))

            def click(what, window):
                used.append(ctx.profile['windows'].get(window, {}).get('title'))
                if what == 'text:Use color':
                    shown[0] = None
            ctx.click = click
            opens = lambda ctx, name: shown.__setitem__(0, '^' + title + ' — put.gd$')
            with self.subTest(control), mock.patch.object(capture_style, 'live_click', side_effect=opens), \
                    mock.patch.object(capture_style, 'visible', side_effect=lambda ctx, wanted: wanted == shown[0]):
                capture_style._pick(ctx, control, '#2244cc')
            self.assertEqual(set(used), {'^' + title})
            self.assertEqual(ctx.profile, {'windows': {}})


if __name__ == '__main__':
    unittest.main()
