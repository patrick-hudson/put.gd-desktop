"""Every rounded box in the interface goes through Ui::paintRoundedBox and Ui::roundedPath (#2150).

QPainter draws a pen of 1 device pixel or less with its cosmetic line stroker, which gives a
corner's diagonal about 70% of the ink of a straight edge, so 1 px outlines thinned and stepped
around every corner. src/ui/RoundedBox.cpp draws outlines as filled rings snapped to device
pixels with one corner profile. A raw QPainter rounded rectangle or a stylesheet border-radius
brings the old corners back. Code that must keep Qt's own corners (the exported picture's style,
which the editor previews) says why with a `rounded-box:` comment on the line.
"""
from pathlib import Path
import re
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HELPER = 'ui/RoundedBox.cpp'
RAW = re.compile(r'\b(drawRoundedRect|addRoundedRect|drawRoundRect)\s*\(')
STYLESHEET = re.compile(r'border(?:-(?:top|bottom)-(?:left|right))?-radius\s*:')
OPT_IN = 'rounded-box:'


def code(line):
    """line without its // comment, so a call that is only mentioned doesn't count. A // inside
    a string literal (a stylesheet's url(https://...)) is not a comment."""
    quote, escaped = None, False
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
            return line[:index]
    return line


def check(src):
    """Every rounded box in src drawn without the helper, as (file, line, why)."""
    problems = []
    for path in sorted(src.rglob('*')):
        if path.suffix not in {'.cpp', '.h', '.hpp'} or not path.is_file():
            continue
        relative = path.relative_to(src).as_posix()
        if relative == HELPER:
            continue
        name = path.relative_to(src.parent).as_posix()
        for number, line in enumerate(path.read_text().splitlines(), 1):
            if OPT_IN in line:
                continue
            match = RAW.search(code(line))
            if match:
                problems.append((name, number, f'{match.group(1)} draws Qt corners; use Ui::paintRoundedBox, '
                                                'Ui::roundedClip or Ui::roundedPath'))
            elif STYLESHEET.search(code(line)):
                problems.append((name, number, 'stylesheet border-radius draws Qt corners; paint the box '
                                                'with Ui::paintRoundedBox (Ui::Dot for a status dot)'))
    return problems


class RealTree(unittest.TestCase):
    def test_every_rounded_box_in_src_uses_the_helper(self):
        self.assertEqual(check(ROOT / 'src'), [])

    def test_the_helper_exists(self):
        text = (ROOT / 'src' / HELPER).read_text()
        for name in ('roundedPath(', 'paintRoundedBox(', 'roundedClip(', 'pixelSnapped('):
            self.assertIn(name, text)


class Detection(unittest.TestCase):
    def tree(self, **files):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        src = Path(directory.name) / 'src'
        for name, text in files.items():
            (src / name).parent.mkdir(parents=True, exist_ok=True)
            (src / name).write_text(text)
        return [(file, line) for file, line, _ in check(src)]

    def test_raw_corners_fail(self):
        self.assertEqual(self.tree(**{'ui/A.cpp': 'p.drawRoundedRect(r,4,4);\n'
                                                  'path.addRoundedRect(r, 6, 6);\n'
                                                  'p->drawRoundRect(r);\n'
                                                  'w->setStyleSheet("background: red; border-radius: 6px;");\n'
                                                  'w->setStyleSheet("border-top-left-radius: 3px");\n'
                                                  'w->setStyleSheet("image: url(https://x/a.png); border-radius: 4px");\n',
                                      'core/D.hpp': 'inline void f(QPainter& p){p.drawRoundedRect(r,2,2);}\n'}),
                         [('src/core/D.hpp', 1), ('src/ui/A.cpp', 1), ('src/ui/A.cpp', 2), ('src/ui/A.cpp', 3),
                          ('src/ui/A.cpp', 4), ('src/ui/A.cpp', 5), ('src/ui/A.cpp', 6)])

    def test_the_helper_opt_in_and_comments_pass(self):
        self.assertEqual(self.tree(**{'ui/RoundedBox.cpp': 'path.addRoundedRect(r,1,1);\n',
                                      'core/B.cpp': 'path.addRoundedRect(r,1,1); // rounded-box: exported corners\n',
                                      'ui/C.cpp': 'Ui::paintRoundedBox(&p,r,fill,stroke,6); // not drawRoundedRect(\n'
                                                  '// a stylesheet border-radius: is not used\n'}),
                         [])


if __name__ == '__main__':
    unittest.main()
