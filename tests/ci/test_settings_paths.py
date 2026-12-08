"""Settings paths name the page that now shows the setting (#2151).

Settings → Capture was split into Capture, Save & share and Text & redaction. A message, tooltip
or comment that still sends someone to "Settings → Capture" for a setting that moved points at
the wrong page. Capture keeps Region selection, Capture delay, Scrolling capture, Screen recording
and Capture style; every other "Settings → Capture" path is a leftover.

There is no Settings → Destinations (#2420): the main window has History, Destinations and Settings
tabs, and a destination's own page, Test upload and link, Encrypted links and Add destination are all
on the Destinations tab. A message or document says "Destinations → <destination name>" instead.
"""
from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
# Where in-app strings, tests, tools and documentation live. docs/history keeps retired designs as
# they were written, so it is not scanned.
SCANNED = ('src', 'tests', 'tools', 'packaging', 'docs', 'README.md')
PATH = 'Settings → Capture'
# The path as text has it: Markdown may wrap a line between its parts.
PATH_RE = re.compile(r'Settings\s*→\s*Capture\b')
# A blank line (spaces or tabs allowed) ends a paragraph, and so a sentence.
BLANK_LINE = re.compile(r'\n[ \t]*\n')
# Cards and settings still on the Capture page: a path may go on to name one of them.
STAYS = ('Region selection', 'While selecting', 'Capture delay', 'Wait before capturing',
         'Scrolling capture', 'Screen recording', 'Frame rate', 'Microphone', 'Click highlights',
         'Capture style')
# Words that place a bare "Settings → Capture" in a sentence about a Capture-page setting.
CAPTURE_WORDS = re.compile(r'microphone|frame rate|click ring|click highlight|capture delay|'
                           r'region selection|scrolling capture|capture style|while selecting', re.I)
# Sentences that name a setting which moved, wherever the path sits in the sentence.
MOVED_WORDS = re.compile(r'destination|sharing|share link|after uploading|local cop|keep a local|'
                         r'file name|name exists|unique suffix|duplicate|template|output|'
                         r'text recognition|redact|sensitive|language', re.I)
# "Settings → Destinations" in any spelling: an arrow, ->, >, ›, a spaced dash, a slash, HTML's
# arrow or > entities, bold or code Markdown or a line break between the parts. A bare hyphen is a
# file name (settings-destinations.png), not a path.
DESTINATIONS_RE = re.compile(r'\bSettings[*`]*\s*(?:→|->|&rarr;|&#8594;|&#x2192;|&gt;|>|›|/|\\u2192|\s[-–—]\s)\s*[*`]*\s*Destinations\b')
# Where in-app strings and documentation live (#2420). Tests keep fixed encryption vectors with
# old captions.
DESTINATIONS_SCANNED = ('src', 'docs', 'README.md')


def destination_paths(text):
    """Each "Settings → Destinations" in text."""
    return [text[m.start():m.end()] for m in DESTINATIONS_RE.finditer(text)]


def leftovers(text):
    """Each "Settings → Capture" in text that names a page it no longer is."""
    found = []
    for match in PATH_RE.finditer(text):
        # Markdown wraps lines and bolds names: compare the words alone.
        after = re.sub(r'\s+', ' ', text[match.end():match.end() + 80]).replace('*', '')
        if after.startswith(' → '):
            if not after[3:].startswith(STAYS):
                found.append(text[match.start():match.end() + 40])
            continue
        # A sentence ends at a full stop, a quote or a blank line; Markdown's soft line breaks don't end it.
        blank_before = [b.end() - 1 for b in BLANK_LINE.finditer(text, 0, match.start())]
        blank_after = BLANK_LINE.search(text, match.end())
        start = max(text.rfind('.', 0, match.start()), text.rfind('"', 0, match.start()),
                    blank_before[-1] if blank_before else -1) + 1
        ends = [i for i in (text.find('.', match.end()), text.find('"', match.end()),
                            blank_after.start() if blank_after else -1) if i >= 0]
        sentence = text[start:min(ends) if ends else len(text)]
        if MOVED_WORDS.search(sentence) or not CAPTURE_WORDS.search(sentence):
            found.append(sentence.strip())
    return found


class SettingsPathTests(unittest.TestCase):
    def test_moved_settings_name_their_new_page(self):
        tracked = subprocess.run(['git', 'ls-files', '-z', '--', *SCANNED], cwd=ROOT, check=True,
                                 capture_output=True).stdout.decode().split('\0')
        problems = []
        for name in filter(None, tracked):
            path = ROOT / name
            if name.startswith('docs/history/'):
                continue
            if path.suffix not in ('.cpp', '.h', '.py', '.js', '.json', '.md', '.sh', '.desktop', '.txt') \
                    or path == Path(__file__).resolve() or not path.is_file():
                continue
            text = path.read_text(encoding='utf-8', errors='replace')
            if not PATH_RE.search(text):
                continue
            problems += ['%s: %s' % (name, found) for found in leftovers(text)]
        self.assertEqual(problems, [], 'paths to settings that left Settings → Capture:\n' + '\n'.join(problems))

    def test_the_check_tells_moved_paths_from_capture_paths(self):
        for moved in ('Change Sharing in Settings → Capture, or turn off Encrypt.',
                      'Change When a name exists in Settings → Capture to Add a unique suffix.',
                      'Turn on Keep a local copy in Settings → Capture for future captures.',
                      'Add words in Settings → Capture → Text recognition.',
                      'Open Settings → Capture.',
                      'Change Sharing in Settings →\n  Capture, or select Upload with put.gd instead.',
                      'Open Settings → Capture\n \t\nChoose a microphone there.'):
            self.assertTrue(leftovers(moved), moved)
        for kept in ('The microphone chosen in Settings → Capture isn\'t connected.',
                     'The look saved in Settings → Capture → Capture style.',
                     'Settings → Capture → **Screen recording → Frame rate** chooses 30.',
                     'Choose a microphone in\nSettings →\nCapture.',
                     'the device (**Settings → Capture →\nScreen recording → Microphone**).',
                     'Choose one in Settings → Save & share.'):
            self.assertEqual(leftovers(kept), [], kept)

    def test_destinations_are_not_under_settings(self):
        tracked = subprocess.run(['git', 'ls-files', '-z', '--', *DESTINATIONS_SCANNED], cwd=ROOT,
                                 check=True, capture_output=True).stdout.decode().split('\0')
        problems = []
        for name in filter(None, tracked):
            path = ROOT / name
            if name.startswith('docs/history/') or not path.is_file():
                continue
            text = path.read_text(encoding='utf-8', errors='replace')
            for match in DESTINATIONS_RE.finditer(text):
                line = text.count('\n', 0, match.start()) + 1
                problems.append('%s:%d: %r' % (name, line, match.group()))
        self.assertEqual(problems, [], 'Destinations is its own tab, not part of Settings; write '
                         '"Destinations → <destination name>" or "Destinations":\n' + '\n'.join(problems))

    def test_the_check_finds_every_spelling_of_settings_destinations(self):
        for path in ('Settings → Destinations', 'Settings -> Destinations', 'Settings > Destinations',
                     'Settings &gt; Destinations', 'Settings - Destinations', 'Settings — Destinations',
                     'Settings›Destinations', 'Settings / Destinations', '**Settings → Destinations**',
                     '**Settings** → **Destinations**', '`Settings` → `Destinations`',
                     'Settings →\n  Destinations',
                     'Settings \\u2192 Destinations', 'Settings &#8594; Destinations'):
            self.assertTrue(destination_paths(path), path)
        for fine in ('Destinations → Team bucket', 'settings-destinations.png', 'Settings → Save & share',
                     'the Destinations tab, beside Settings', 'Settings and Destinations', 'Settings → DestinationsBackup'):
            self.assertEqual(destination_paths(fine), [], fine)


if __name__ == '__main__':
    unittest.main()
