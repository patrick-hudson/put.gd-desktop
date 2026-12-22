"""The AppImage may only need libraries that a fresh Ubuntu desktop has (#2823)."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/releases"))
import appimage_host_libraries as host

VAAPI = "usr/lib/gstreamer-1.0/libgstvaapi.so"
GL = "libOpenGL.so.0"


class AppImageHostLibraries(unittest.TestCase):
    def audit(self, needs, runpath="", outside=""):
        """needs: each file in the image with the libraries it lists, as readelf prints them.
        outside: a link in the image to a file of the build machine."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name).resolve()
        (root / "usr/lib").mkdir(parents=True)
        if outside:
            (root / outside).symlink_to(sys.executable)
        for name in needs:
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"\x7fELF")

        def readelf(argv, **kwargs):
            lines = [" 0x0000000000000001 (NEEDED)             Shared library: [%s]" % library
                     for library in needs[str(Path(argv[-1]).relative_to(root))]]
            if runpath:
                lines.append(" 0x000000000000001d (RUNPATH)            Library runpath: [%s]" % runpath)
            return subprocess.CompletedProcess(argv, 0, stdout="\n".join(lines))
        with patch.object(host.subprocess, "run", side_effect=readelf):
            return host.audit(root, json.loads(host.ALLOWED.read_text()))

    def test_a_library_missing_on_a_fresh_desktop_fails_wherever_it_is_needed(self):
        for name in ("usr/bin/putgd-ui", "usr/lib/libLayerShellQtInterface.so.6", "usr/plugins/platforms/libqxcb.so"):
            with self.subTest(name), self.assertRaisesRegex(ValueError, GL + ", needed by " + name):
                self.audit({"usr/bin/putgd": ["libc.so.6"], name: ["libGL.so.1", GL]})

    def test_bundled_and_fresh_desktop_libraries_pass(self):
        result = self.audit({"usr/bin/putgd-ui": ["libQt6Gui.so.6", "libc.so.6"], "usr/lib/libQt6Gui.so.6": ["libGL.so.1"]})
        self.assertEqual(result, {"checkedFiles": 2, "systemLibraries": {"libGL.so.1": "libgl1", "libc.so.6": "libc6"}})

    def test_a_copy_the_loader_does_not_look_for_is_no_help(self):
        for place in ("usr/plugins/platforms/", "usr/lib/nested/", "usr/lib/putgd-host-fallback/"):
            with self.subTest(place), self.assertRaisesRegex(ValueError, GL):
                self.audit({"usr/bin/putgd-ui": [GL], place + GL: []})
        with self.assertRaisesRegex(ValueError, GL):
            self.audit({"usr/bin/putgd-ui": [GL]}, outside="usr/lib/" + GL)
        self.audit({"usr/bin/putgd-ui": [GL], "usr/lib/nested/" + GL: []}, runpath="/elsewhere:$ORIGIN/../lib/nested")

    def test_only_the_fallback_and_the_optional_plugin_are_excused(self):
        self.audit({VAAPI: ["libva-x11.so.2", "libva.so.2"], "usr/lib/putgd-host-fallback/libva.so.2": []})
        with self.assertRaisesRegex(ValueError, "libva-x11.so.2, needed by usr/bin/putgd-record"):
            self.audit({VAAPI: ["libva-x11.so.2"], "usr/bin/putgd-record": ["libva-x11.so.2"]})

    @unittest.skipUnless(shutil.which("readelf"), "requires readelf")
    def test_it_reads_a_program_of_this_system(self):
        needed, _ = host.dynamic_section(Path(shutil.which("readelf")).resolve())
        self.assertIn("libc.so.6", needed)


if __name__ == "__main__":
    unittest.main()
