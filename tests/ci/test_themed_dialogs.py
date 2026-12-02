"""Every confirmation, error, warning, help and short question is a put.gd dialog.

A stock QMessageBox, QInputDialog or QColorDialog opens with the desktop's title bar and frame and
Qt's own layout, so it looked like another program beside put.gd's windows (the recording
review's Discard recording confirmation among them). src/ui/Dialog.cpp is the one place that
builds them, as put.gd's own panel. A dialog built by hand from QDialog goes through
Ui::frameDialog; a window that is not a question (a viewer, About) says why with a
`dialog-frame:` comment on its line or the line above. File choosers are FileDialog's: a
QFileDialog built anywhere else is found too. A construction split over several lines counts.
"""
from pathlib import Path
import bisect
import re
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPONENT = {'ui/Dialog.cpp', 'ui/Dialog.h'}
# Stock dialogs that only the component may use.
STOCK = re.compile(r'\b(QInputDialog|QColorDialog|QErrorMessage|QProgressDialog|QFontDialog)\b')
# A QMessageBox built anywhere else: new, on the stack, a subclass, or a static helper.
MESSAGE_BOX = re.compile(r'new\s+QMessageBox\b|\bQMessageBox\s+\w+\s*[({;]|public\s+QMessageBox\b|make_(?:unique|shared)\s*<\s*QMessageBox\s*>'
                         r'|QMessageBox::(?:warning|information|critical|question|about|aboutQt)\s*\(')
# A dialog built by hand: framed with Ui::frameDialog in the same .h/.cpp pair, or opted out.
HAND_BUILT = re.compile(r'new\s+QDialog\s*\(|public\s+QDialog\b|(?<![:\w])QDialog\s+\w+\s*[({;]|make_(?:unique|shared)\s*<\s*QDialog\s*>')
FRAMED = re.compile(r'\bframeDialog\s*\(')
OPT_OUT = 'dialog-frame:'
FILE_CHOOSER = {'ui/FileDialog.cpp', 'ui/FileDialog.h'}
# A file chooser built outside FileDialog: new, on the stack, a temporary, a subclass, or a static helper.
FILE_DIALOG = re.compile(r'new\s+QFileDialog\b|(?<![:\w])QFileDialog\s+\w+\s*[({;]|public\s+QFileDialog\b'
                         r'|(?<![:\w])QFileDialog\s*[({]'  # a temporary, or copy-initialized
                         r'|make_(?:unique|shared)\s*<\s*QFileDialog\s*>|QFileDialog\s*::\s*get\w+\s*\(')


def code(line):
    """line without its // comment; a // inside a string literal is not a comment."""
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
    """Every dialog in src built outside the component, as (file, line, why)."""
    problems = []
    hand_built, framed = {}, {}
    for path in sorted(src.rglob('*')):
        if path.suffix not in {'.cpp', '.h', '.hpp'} or not path.is_file():
            continue
        relative = path.relative_to(src).as_posix()
        if relative in FILE_CHOOSER:
            continue
        name = path.relative_to(src.parent).as_posix()
        stem = path.with_suffix('').relative_to(src).as_posix()
        raw = path.read_text().splitlines()
        # Matched over the whole file without comments, so a construction split over lines counts;
        # each match is reported on the line it starts.
        text = '\n'.join(code(line) for line in raw)
        starts = [0]
        for line in raw:
            starts.append(starts[-1] + len(code(line)) + 1)

        def lines(pattern):
            return {bisect.bisect_right(starts, match.start()): match for match in pattern.finditer(text)}

        # The component builds the stock dialogs; only the file chooser check applies to it.
        component = relative in COMPONENT
        stock, message_box, file_dialog = ({}, {}, lines(FILE_DIALOG)) if component else (
            lines(STOCK), lines(MESSAGE_BOX), lines(FILE_DIALOG))
        for number in sorted(set(stock) | set(message_box) | set(file_dialog)):
            if number in stock:
                problems.append((name, number, f'{stock[number].group(1)} is a stock dialog; use Ui::askText or '
                                                'Ui::chooseColor (src/ui/Dialog.h)'))
            elif number in message_box:
                problems.append((name, number, 'a stock QMessageBox; use Ui::confirm, Ui::notice or '
                                                'Ui::showHelp (src/ui/Dialog.h)'))
            else:
                problems.append((name, number, 'a QFileDialog outside FileDialog; use FileDialog (src/ui/FileDialog.h)'))
        for match in ([] if component else HAND_BUILT.finditer(text)):
            number = bisect.bisect_right(starts, match.start())
            # Every construction counts, so a second dialog can't hide behind a framed one.
            if OPT_OUT not in raw[number - 1] and (number < 2 or OPT_OUT not in raw[number - 2]):
                hand_built.setdefault(stem, []).append((name, number))
        framed[stem] = framed.get(stem, 0) + len(FRAMED.findall(text))
    for stem, sites in hand_built.items():
        if len(sites) > framed.get(stem, 0):
            for name, number in sites:
                problems.append((name, number, 'a hand-built QDialog without Ui::frameDialog; frame it, or say '
                                                'why not with a dialog-frame: comment'))
    return problems


class RealTree(unittest.TestCase):
    def test_every_dialog_in_src_is_a_putgd_dialog(self):
        self.assertEqual(check(ROOT / 'src'), [])

    def test_the_component_exists(self):
        text = (ROOT / 'src' / 'ui' / 'Dialog.cpp').read_text()
        for name in ('frameDialog(', 'confirm(', 'notice(', 'showHelp(', 'askText(', 'chooseColor('):
            self.assertIn(name, text)


class Detection(unittest.TestCase):
    def tree(self, **files):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        src = Path(directory.name) / 'src'
        for name, text in files.items():
            (src / name).parent.mkdir(parents=True, exist_ok=True)
            (src / name).write_text(text)
        return src

    def test_stock_message_boxes_are_found(self):
        src = self.tree(**{'ui/A.cpp': 'auto* b=new QMessageBox(QMessageBox::Warning,"t","x",QMessageBox::Ok,this);\n'
                                       'QMessageBox box(QMessageBox::Warning,"t","x");\n'
                                       'QMessageBox::warning(this,"t","x");\n'
                                       'class B final : public QMessageBox {};\n'
                                       'QMessageBox msg;\n'
                                       'auto box=std::make_unique<QMessageBox>();\n'})
        self.assertEqual([line for _, line, _ in check(src)], [1, 2, 3, 4, 5, 6])

    def test_enum_use_and_casts_are_allowed(self):
        src = self.tree(**{'ui/A.cpp': 'box->button(QMessageBox::Cancel)->click();\n'
                                       'QPointer<QMessageBox> confirm_;\n'
                                       'if(result==QMessageBox::Yes)return;\n'
                                       'auto* m=qobject_cast<QMessageBox*>(w);\n'})
        self.assertEqual(check(src), [])

    def test_other_stock_dialogs_are_found(self):
        src = self.tree(**{'ui/A.cpp': 'QInputDialog::getText(this,"t","l");\n'
                                       'const auto c=QColorDialog::getColor(Qt::red,this);\n'
                                       'QProgressDialog p;\n'
                                       '// QFontDialog in a comment is fine\n'})
        self.assertEqual([line for _, line, _ in check(src)], [1, 2, 3])

    def test_the_component_and_the_file_chooser_may_use_them(self):
        src = self.tree(**{'ui/Dialog.cpp': 'auto* b=new QMessageBox(QMessageBox::NoIcon,"t","x",{},p);\nQInputDialog d;\n',
                           'ui/FileDialog.cpp': 'auto* d=new QDialog(this);\n'})
        self.assertEqual(check(src), [])

    def test_hand_built_dialogs_need_the_frame(self):
        src = self.tree(**{'ui/A.cpp': 'auto* d=new QDialog(this);\n',
                           'ui/B.cpp': 'auto* d=new QDialog(this);Ui::frameDialog(d);\n',
                           'ui/C.h': 'class C final : public QDialog {\n',
                           'ui/C.cpp': 'C::C(QWidget* p):QDialog(p){Ui::frameDialog(this);}\n',
                           'ui/D.cpp': '// dialog-frame: a viewer\nauto* d=new QDialog(this);\n'
                                       'auto* e=new QDialog(this); // dialog-frame: another viewer\n',
                           'ui/E.cpp': 'auto* d=new QDialog(this);Ui::frameDialog(d);\nauto* e=new QDialog(this);\n',
                           'ui/F.cpp': 'QDialog dialog(this);dialog.exec();\n',
                           'ui/G.cpp': 'auto d=std::make_unique<QDialog>(this);\n',
                           'ui/H.cpp': 'QDialog first(p);QDialog second(p);Ui::frameDialog(&first);\n'})
        self.assertEqual(sorted({name for name, _, _ in check(src)}),
                         ['src/ui/A.cpp', 'src/ui/E.cpp', 'src/ui/F.cpp', 'src/ui/G.cpp', 'src/ui/H.cpp'])

    def test_a_construction_split_over_lines_is_found(self):
        src = self.tree(**{'ui/A.cpp': 'auto* d=new\n    QDialog(this);\n',
                           'ui/B.cpp': 'auto* b=new\n    QMessageBox(QMessageBox::Warning,"t","x");\n',
                           'ui/C.h': 'class C final:\n public\n QDialog {\n',
                           'ui/D.cpp': '// dialog-frame: a viewer\nauto* d=new\n    QDialog(this);\n',
                           'ui/E.cpp': 'auto d=std::make_unique<\n    QDialog>(this);\n'})
        self.assertEqual(sorted((name, line) for name, line, _ in check(src)),
                         [('src/ui/A.cpp', 1), ('src/ui/B.cpp', 1), ('src/ui/C.h', 2), ('src/ui/E.cpp', 1)])

    def test_a_file_chooser_outside_file_dialog_is_found(self):
        src = self.tree(**{'ui/A.cpp': 'auto* d=new QFileDialog(this);\n'
                                       'QFileDialog chooser(this);\n'
                                       'const auto f=QFileDialog::getOpenFileName(this);\n'
                                       'class B : public QFileDialog {};\n'
                                       '#include <QFileDialog>\n'
                                       'auto o=QFileDialog::DontUseNativeDialog;\n'
                                       'QPointer<QFileDialog> fallback_;\n'
                                       'QFileDialog chooser2 = QFileDialog(this);\n'
                                       'QFileDialog(this).exec();\n'
                                       'auto* f=qobject_cast<QFileDialog*>(w);\n'
                                       'const auto g=QFileDialog::\n    getSaveFileName(this);\n'
                                       'auto u=std::make_unique<QFileDialog>(this);\n'
                                       'auto s=std::make_shared<QFileDialog>(this);\n'})
        self.assertEqual([line for _, line, _ in check(src)], [1, 2, 3, 4, 8, 9, 11, 13, 14])
        # Only FileDialog builds one; the dialog component doesn't either.
        self.assertEqual(check(self.tree(**{'ui/Dialog.cpp': 'QFileDialog chooser(this);\n'})),
                         [('src/ui/Dialog.cpp', 1, 'a QFileDialog outside FileDialog; use FileDialog (src/ui/FileDialog.h)')])


if __name__ == '__main__':
    unittest.main()
