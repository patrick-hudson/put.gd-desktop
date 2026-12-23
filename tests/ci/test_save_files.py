"""Every QSaveFile in src/ is finished with commitSaved() (src/core/SaveFile.h), never a bare commit() (#2809)."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
HELPER = ROOT / "src/core/SaveFile.h"
DECLARED = re.compile(r"\bQSaveFile\s*[&*]?\s*(\w+)")


def bare_commits(source):
    """The line of each commit() called on a QSaveFile that source names."""
    names = set(DECLARED.findall(source))
    return [source.count("\n", 0, m.start()) + 1 for m in re.finditer(r"\b(\w+)\s*(?:\.|->)\s*commit\s*\(\s*\)", source) if m.group(1) in names]


class SaveFiles(unittest.TestCase):
    def test_no_save_can_report_success_for_a_file_cut_short(self):
        self.assertEqual(bare_commits("QSaveFile file(path);\nfile.write(b);file.commit();db_.commit();"), [2])
        found = [f"{path.relative_to(ROOT)}:{line}" for path in sorted((ROOT / "src").rglob("*"))
                 if path.suffix in {".cpp", ".h"} and path != HELPER for line in bare_commits(path.read_text())]
        self.assertEqual(found, [], "On Qt 6.4 commit() puts a file a full disk cut short in place and returns true. "
                                    "Use putgd::commitSaved(file) from core/SaveFile.h.")


if __name__ == "__main__":
    unittest.main()
