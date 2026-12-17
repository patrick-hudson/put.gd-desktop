"""The two non-Qt size formatters must use the same catalog labels as ByteSize."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/strings"))
import generate  # noqa: E402


class SizeLabels(unittest.TestCase):
    sizes = [-1, 0, 102, 103, 1024, 10752, 1048576, 1073741824]
    expected = ["empty", "empty", "small", "K 0.1", "K 1.0", "K 11", "M 1", "G 1"]

    def setUp(self):
        self.entries = generate.load(ROOT / "src/strings/en")
        # Put the unit first to catch formatters that append a hard-coded suffix.
        labels = dict(zero_kb="empty", under_tenth_kb="small", kb="K %{amount}",
                      mb="M %{amount}", gb="G %{amount}")
        for entry in self.entries:
            if entry.id.startswith("core.byte_size.") and entry.segments[-1] in labels:
                entry.text = labels[entry.segments[-1]]

    def test_mcp_size(self):
        module = {}
        exec(generate.py_module(self.entries), module)
        self.assertEqual([module["size"](n) for n in self.sizes], self.expected)

    @unittest.skipUnless(shutil.which("node"), "Node.js unavailable")
    def test_extension_size(self):
        source = generate.js_module(self.entries)
        source += f"console.log(JSON.stringify({json.dumps(self.sizes)}.map(size)));"
        output = subprocess.check_output(["node", "--input-type=module"], input=source, text=True)
        self.assertEqual(json.loads(output), self.expected)


if __name__ == "__main__":
    unittest.main()
