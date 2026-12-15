"""The two Noble packages keep their identities. Only the parser is rebuilt."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/releases"))
import appimage_gst as gst


class AppImageGStreamer(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.library = self.root / gst.LIBRARY
        self.library.parent.mkdir(parents=True)
        self.library.write_bytes(b"original")
        self.components = [
            {"name": name, "source": {"sourcePackage": "gst-plugins-bad1.0", "sourceVersion": gst.VERSION},
             "files": files}
            for name, files in (("gstreamer1.0-plugins-bad", ["usr/lib/gstreamer-1.0/libgstvideoparsersbad.so"]),
                                ("libgstreamer-plugins-bad1.0-0", [gst.LIBRARY]))
        ]

    def test_wrong_source_or_ownership_stops_before_build(self):
        with patch.object(gst, "build") as build:
            self.components[0]["source"]["sourceVersion"] = "new"
            with self.assertRaisesRegex(ValueError, "changed Noble"):
                gst.install(self.root, self.components)
            self.components[0]["source"]["sourceVersion"] = gst.VERSION
            self.components[1]["files"].clear()
            with self.assertRaisesRegex(ValueError, "deployment"):
                gst.install(self.root, self.components)
            build.assert_not_called()

    def test_bind_backport_to_extracted_bytes(self):
        gst.check(gst.PATCH, gst.PATCH_SHA)
        with patch.object(gst, "build"):
            with self.assertRaisesRegex(ValueError, "reference check"):
                gst.install(self.root, self.components)
            self.library.write_bytes(b"Invalid stream, too many reference pictures")
            gst.install(self.root, self.components)
        self.assertNotIn("backport", self.components[0]["source"])
        gst.audit(self.root, self.components)
        self.library.write_bytes(self.library.read_bytes() + b"changed")
        with self.assertRaisesRegex(ValueError, "provenance"):
            gst.audit(self.root, self.components)
