"""Code finds, dispatches and compares by stable keys, never by the interface's own English words.

Every visible string is to come from an English string catalog. Before that, nothing may look a
thing up, choose an action or rewrite a sentence by the words it shows: rewording a label would
then break the mechanism behind it. The GUI and unit suites prove each mechanism still works with
its words changed; this guard keeps the text-reading forms from coming back.
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]


def code(path):
    """The file's text without // comments, so a form that is only mentioned doesn't count."""
    lines = []
    for line in (ROOT / path).read_text(encoding='utf-8').splitlines():
        quote, escaped, cut = None, False, len(line)
        for index, char in enumerate(line):
            if quote:
                if escaped:
                    escaped = False
                elif char == '\\':
                    escaped = True
                elif char == quote:
                    quote = None
            elif char in '"\'':
                quote = char
            elif line.startswith('//', index):
                cut = index
                break
        lines.append(line[:cut])
    return '\n'.join(lines)


# (file, forbidden pattern, what it would mean)
FORBIDDEN = [
    ('src/ui/SettingsWindow.cpp', r'tabText\s*\(', 'Settings pages found by tab text'),
    ('src/ui/MainWindow.cpp', r'tabText\s*\(', 'Settings pages found by tab text'),
    ('src/ui/HistoryWindow.cpp', r'PrimaryActionRole\)\s*(?:\.toString\(\))?\s*(?:==|!=|\.startsWith|\.contains)',
     'a History row action chosen by its button text'),
    ('src/ui/HistoryWindow.cpp', r'is(?:RetryUpload|CopyResult)Label', 'a History row action chosen by its button text'),
    ('src/ui/HistoryWindow.cpp', r'pageRecovery\([^)]*\)\s*(?:==|!=)', 'an album recovery chosen by its button text'),
    ('src/ui/HistoryWindow.cpp', r'remaining\((?!(?:RetryUpload|EditAlbum|FinishShareLink|RetryLocalSave|CopyLink|CopyResult)\))', 'a History menu entry matched to the row action by its text'),
    ('src/ui/HistoryWindow.cpp', r'failureLabel\([^)]*\)\s*==', 'a History failure kind read from its label'),
    ('src/ui/HistoryWindow.cpp', r'status_->text\(\)\s*(?:==\s*"|\.startsWith|\.section)', 'the History status line read back'),
    ('src/ui/HistoryModel.cpp', r'is(?:RetryUpload|CopyResult)Label|QRegularExpression', 'a History label parsed back'),
    ('src/ui/HistoryModel.cpp', r'label\s*==\s*"', 'a History failure kind read from its label'),
    ('src/platform/hyprland/HyprlandShortcuts.cpp', r'Settings::actionLabel', "a Hyprland bind identity built from Settings' visible label"),
    ('integrations/gnome/extension.js', r'get_title\(\)\s*===\s*[A-Z_]+', 'the recording bar found by a title the extension knows'),
    ('src/ui/TrayController.cpp', r'copied\.replace\(', 'a tray notification rewritten after it was built'),
    ('src/ui/TrayController.cpp', r'attentionLabel_', 'the tray attention kind read from its label'),
    ('src/ui/TrayController.cpp', r'activity\.contains\(', 'tray tooltip lines de-duplicated by their words'),
    ('src/ui/EditorWindow.cpp', r'mode\s*==\s*"', "the editor's upload description chosen by the sharing label"),
    ('src/ui/TrayMenu.cpp', r'recording\s*==\s*QLatin1String', 'the recording row word chosen by the phase words'),
    ('src/ui/OtherUploadsCard.cpp', r'(?:typePhrase\([^)]*\)|\btypes)\s*(?:==|!=)', "the Other uploads help chosen by the type phrase's words"),
]


class StableKeys(unittest.TestCase):
    def test_no_mechanism_reads_its_own_words(self):
        found = []
        for path, pattern, meaning in FORBIDDEN:
            for number, line in enumerate(code(path).splitlines(), 1):
                if re.search(pattern, line):
                    found.append(f'{path}:{number}: {meaning}')
        self.assertEqual(found, [], 'Find by a stable key, not by visible text:\n' + '\n'.join(found))

    def test_the_guard_sees_a_text_lookup(self):
        """The guard's own check: a line that dispatches by button text is caught; a comment isn't."""
        pattern = dict((p[1], p) for p in FORBIDDEN)[
            r'PrimaryActionRole\)\s*(?:\.toString\(\))?\s*(?:==|!=|\.startsWith|\.contains)']
        self.assertTrue(re.search(pattern[1], 'if(i.data(HistoryModel::PrimaryActionRole).toString()=="Copy link")'))
        self.assertTrue(re.search(r'copied\.replace\(', 'copied.replace("a","b");'))
        line = 'x(); // copied.replace( is gone'
        self.assertFalse(re.search(r'copied\.replace\(', line[:line.index('//')]))


if __name__ == '__main__':
    unittest.main()
