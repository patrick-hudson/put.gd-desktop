#!/usr/bin/env python3
"""The comparisons behind the text checks must notice what is wrong. No desktop, no put.gd."""
from pathlib import Path
import sys
import unittest

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import REGISTRY
from tools.lab.surface_driver.fixtures import text_truth as truth
from tools.lab.surface_driver.recipes import text  # noqa: F401  (registers the recipes)


class Recipes(unittest.TestCase):
    def test_every_text_check_can_be_broken(self):
        recipes = [r for r in REGISTRY if r.name.startswith('text.')]
        self.assertTrue(recipes)
        self.assertEqual([r.name for r in recipes if not r.red], [])


class Accuracy(unittest.TestCase):
    PAGE = 'The quick brown fox jumps over the lazy dog near https://example.invalid/a and again.\n' * 5

    def case(self, text, pixels=16):
        capture = dict(id='a', font_pixels=pixels, urls=['https://example.invalid/a'], emails=[], **{'class': 'browser'})
        return truth.accuracy([capture], {'a': self.PAGE}, {'a': dict(state='completed', text=text)})[1]

    def test_the_known_text_passes(self):
        self.assertEqual(self.case(self.PAGE), [])

    def test_wrong_characters_a_broken_link_and_a_picture_not_read_are_noticed(self):
        self.assertTrue(any('wrong characters' in w for w in self.case(self.PAGE.replace('o', 'x'))))
        self.assertTrue(any('urls are exact' in w for w in self.case(self.PAGE.replace('invalid/a', 'invalid/o'))))
        capture = dict(id='a', font_pixels=16, urls=[], emails=[], **{'class': 'browser'})
        self.assertIn('was not read', truth.accuracy([capture], {'a': self.PAGE}, {})[1][0])


class Codes(unittest.TestCase):
    @staticmethod
    def wrong(payload, code, kind='text'):
        case = dict(format='qr', kind=kind, payload_hex=payload.hex())
        return truth.code_wrong(case, dict(state='completed', codes=[dict(format='QRCode', **code)] if code else []))

    def test_an_exact_text_passes_and_any_other_does_not(self):
        self.assertIsNone(self.wrong(b'hello', dict(kind='text', text='hello')))
        self.assertTrue(self.wrong(b'hello', dict(kind='text', text='hellO')))
        self.assertTrue(self.wrong(b'hello', None))

    def test_a_wifi_password_and_raw_bytes_must_stay_unsaid(self):
        wifi = b'WIFI:S:lab;T:WPA;P:made up;;'
        self.assertIsNone(self.wrong(wifi, dict(kind='withheld')))
        self.assertTrue(self.wrong(wifi, dict(kind='text', text=wifi.decode())))
        self.assertIsNone(self.wrong(b'\x00\x01', dict(kind='binary', length=2), 'binary'))
        self.assertTrue(self.wrong(b'\x00\x01', dict(kind='text', text='\x00\x01'), 'binary'))


class Pages(unittest.TestCase):
    def test_a_lost_a_doubled_and_a_moved_row_are_noticed(self):
        rows = ['A B %d' % n for n in range(5)]
        check = lambda lines: truth.numbered_rows('\n'.join(lines), r'A\s+B', 0, 4)
        self.assertIsNone(check(rows))
        for wrong in (rows[:2] + rows[3:], rows + rows[-1:], [rows[1], rows[0], *rows[2:]]):
            self.assertTrue(check(wrong))

    def test_invisible_characters_are_noticed(self):
        self.assertEqual(truth.forbidden('a\n\tb'), [])
        self.assertEqual(truth.forbidden('a\u202eb\x01'), ['U+0001', 'U+202E'])


class Redaction(unittest.TestCase):
    def setUp(self):
        self.original = Image.new('RGB', (200, 60), 'white')
        ImageDraw.Draw(self.original).rectangle((50, 20, 90, 34), fill='black')
        ImageDraw.Draw(self.original).rectangle((60, 24, 80, 30), fill=(200, 30, 30))
        self.item = [dict(category='email', box=[48, 18, 92, 36])]
        self.mark = [dict(kind='email', rect=[46, 16, 50, 24])]
        self.saved = self.original.copy()
        ImageDraw.Draw(self.saved).rectangle((46, 16, 95, 39), fill='black')

    def test_a_covered_item_passes(self):
        self.assertEqual(truth.visible(self.saved, self.original, self.item), [])
        self.assertEqual(truth.blackened(self.saved, self.mark), [])
        self.assertFalse(truth.outside_changed(self.saved, self.original, self.mark))

    def test_one_pixel_left_a_pale_mark_and_a_change_elsewhere_are_noticed(self):
        self.assertTrue(truth.visible(self.original, self.original, self.item))
        self.saved.putpixel((70, 27), (200, 30, 30))
        self.assertTrue(truth.visible(self.saved, self.original, self.item))
        self.assertEqual(truth.blackened(self.saved, self.mark), ['email'])
        self.saved.putpixel((5, 5), (0, 0, 0))
        self.assertTrue(truth.outside_changed(self.saved, self.original, self.mark))

    def test_a_copied_picture_is_found_only_pixel_for_pixel(self):
        piece = self.original.crop((40, 10, 100, 50))
        self.assertEqual(truth.found_in(piece, self.original, (41, 9)), (40, 10))
        piece.putpixel((0, 0), (254, 255, 255))
        self.assertIsNone(truth.found_in(piece, self.original, (41, 9)))

    def test_one_wrong_pixel_around_the_picture_is_noticed(self):
        got = Image.new('RGB', (80, 60), 'white')
        got.paste((1, 2, 3), (10, 10, 70, 50))
        self.assertTrue(truth.only_white_around(got, (10, 10), (60, 40)))
        got.putpixel((79, 59), (255, 255, 254))
        self.assertFalse(truth.only_white_around(got, (10, 10), (60, 40)))


if __name__ == '__main__':
    unittest.main()
