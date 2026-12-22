"""The AppImage may only need libraries that a fresh Ubuntu desktop has (#2823)."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/releases"))
import appimage_host_libraries as host

VAAPI = "usr/lib/gstreamer-1.0/libgstvaapi.so"


class AppImageHostLibraries(unittest.TestCase):
    def audit(self, needs):
        """needs: each file in the image with the libraries it lists."""
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in needs:
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"\x7fELF")
            (root / "AppRun").write_text("#!/bin/sh\n")
            with patch.object(host, "needed_libraries", side_effect=lambda path: needs[str(path.relative_to(root))]):
                return host.audit(root, json.loads(host.ALLOWED.read_text()))

    def test_a_library_missing_on_a_fresh_desktop_fails_wherever_it_is_needed(self):
        for name in ("usr/bin/putgd-ui", "usr/lib/libLayerShellQtInterface.so.6", "usr/plugins/platforms/libqxcb.so"):
            with self.subTest(name), self.assertRaisesRegex(ValueError, "libOpenGL.so.0, needed by " + name):
                self.audit({"usr/bin/putgd": ["libc.so.6"], name: ["libGL.so.1", "libOpenGL.so.0"]})

    def test_bundled_and_fresh_desktop_libraries_pass(self):
        result = self.audit({"usr/bin/putgd-ui": ["libQt6Gui.so.6", "libc.so.6"], "usr/lib/libQt6Gui.so.6": ["libGL.so.1"]})
        self.assertEqual(result, {"checkedFiles": 2, "systemLibraries": {"libGL.so.1": "libgl1", "libc.so.6": "libc6"}})

    def test_only_the_optional_plugin_may_lack_its_libraries(self):
        self.audit({VAAPI: ["libva-x11.so.2"]})
        with self.assertRaisesRegex(ValueError, "libva-x11.so.2, needed by usr/bin/putgd-record"):
            self.audit({VAAPI: ["libva-x11.so.2"], "usr/bin/putgd-record": ["libva-x11.so.2"]})


if __name__ == "__main__":
    unittest.main()
