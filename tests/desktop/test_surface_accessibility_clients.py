"""The lab never asks a whole desktop for its accessibility list: on Mint that crashes Cinnamon (#814, #2999)."""
import ast
import json
from pathlib import Path
import re
import unittest

LAB = Path(__file__).resolve().parents[2] / 'tools/lab'
# probe.py takes numbers and names from the bindings and reads over plain D-Bus; test_surface_shell_health.py watches its calls.
# in_guest.py still walks the desktop, inside disposable guests only.
ALLOWED = {'surface_driver/probe.py', 'map_suite/in_guest.py'}
CLIENT = re.compile(r'\bimport\s+pyatspi\b|\bfrom\s+pyatspi\b|\bimport\s+.*\bAtspi\b|require_version\(\s*[\'"]Atspi')


def clients(source):
    """The lines of SOURCE, and of the programs it holds in strings, that load libatspi."""
    texts = [source] + [node.value for node in ast.walk(ast.parse(source)) if isinstance(node, ast.Constant) and isinstance(node.value, str)]
    return sorted({line.strip() for text in texts for line in text.splitlines() if CLIENT.search(line) and ' -c ' not in line})


class AccessibilityClients(unittest.TestCase):
    def test_no_other_lab_file_loads_libatspi(self):
        found = {str(path.relative_to(LAB)): lines for path in LAB.rglob('*.py') if (lines := clients(path.read_text()))}
        self.assertEqual(set(found) - ALLOWED, set(), found)
        self.assertEqual(ALLOWED - set(found), set(), 'this file no longer needs its exception')

    def test_the_old_scan_would_be_found(self):
        self.assertTrue(clients("SCAN = r'''import json\nimport pyatspi\nfor app in pyatspi.Registry.getDesktop(0):\n    pass\n'''"))
        self.assertTrue(clients('def look():\n    from gi.repository import Atspi\n'))

    def test_no_profile_turns_the_screen_reader_on(self):
        for path in (LAB / 'surface_driver/profiles').rglob('*.json'):
            with self.subTest(path.name):
                self.assertNotIn('ScreenReaderEnabled', json.dumps(json.loads(path.read_text())))


if __name__ == '__main__':
    unittest.main()
