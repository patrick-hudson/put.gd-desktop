"""Rows of a menu and of the submenu beside it, as tesseract reports them."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver.tray_pixels import ocr_lines


def tsv(*words):
    head = 'level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext'
    return '\n'.join([head] + ['5\t1\t1\t1\t1\t%d\t%d\t10\t%d\t12\t95\t%s' % (n, x, w, text) for n, (x, w, text) in enumerate(words, 1)])


class MenuRows(unittest.TestCase):
    ROW = tsv((10, 50, 'Upload'), (66, 70, 'clipboard'), (260, 8, '3'), (274, 60, 'seconds'))

    def test_a_submenus_row_is_read_apart_from_the_menu_beside_it(self):
        lines = ocr_lines(self.ROW, gap=48)
        self.assertEqual([line['text'] for line in lines], ['Upload clipboard', '3 seconds'])
        self.assertEqual(lines[1]['rect'], [260, 10, 74, 12])

    def test_without_a_gap_one_line_stays_one_line(self):
        self.assertEqual([line['text'] for line in ocr_lines(self.ROW)], ['Upload clipboard 3 seconds'])
        self.assertEqual([word for word, _ in ocr_lines(self.ROW)[0]['words']], ['Upload', 'clipboard', '3', 'seconds'])
        self.assertGreater(ocr_lines(self.ROW)[0]['sure'], 0)
        doubtful = '\n'.join('\t'.join([*row.split('\t')[:10], '20', row.split('\t')[11]]) if row.startswith('5\t') else row for row in self.ROW.splitlines())
        self.assertLess(ocr_lines(doubtful)[0]['sure'], 0)
        self.assertTrue(all(len(rect) == 4 for _, rect in ocr_lines(self.ROW)[0]['words']))


if __name__ == '__main__':
    unittest.main()
