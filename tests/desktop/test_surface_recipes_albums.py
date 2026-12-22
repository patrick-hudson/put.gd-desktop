#!/usr/bin/env python3
"""The comparisons behind the album and sensitive text checks must notice what is wrong. No desktop, no put.gd."""
import base64
import hashlib
import json
from pathlib import Path
import struct
import sys
import unittest

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import REGISTRY
from tools.lab.surface_driver.fixtures import album_truth
from tools.lab.surface_driver.recipes import albums, text


def album(title, items):
    """An album file in the published plain format."""
    counted = lambda value: (lambda raw: struct.pack('>I', len(raw)) + raw)(json.dumps(value).encode())
    bundle = counted(dict(title=title, items=[dict(name=i['name'], type='image/png', caption=i['caption'], size=len(i['data'])) for i in items]))
    bundle += b''.join(i['data'] for i in items)
    whole = counted(dict(type='application/vnd.putgd.page', size=len(bundle))) + bundle
    return (b'<html><script id="putgd-sealed" type="application/octet-stream" data-form="plain">' + base64.b64encode(whole)
            + b'</script></html>')


def item(name, data, caption=''):
    return dict(name=name, data=data, caption=caption, sha256=hashlib.sha256(data).hexdigest())


class Recipes(unittest.TestCase):
    def test_every_album_check_can_be_broken(self):
        recipes = [r for r in REGISTRY if r.name.startswith('albums.')]
        self.assertTrue(recipes)
        self.assertEqual([r.name for r in recipes if not r.red], [])


class Albums(unittest.TestCase):
    ITEMS = [item('one.png', b'first', 'a caption'), item('two.png', b'second')]

    def test_what_was_shared_is_read_back(self):
        page = album_truth.read(album('Trip', self.ITEMS))
        self.assertEqual(album_truth.differences(page, 'Trip', self.ITEMS), [])
        self.assertFalse(page['encrypted'])

    def test_a_title_a_caption_the_order_and_one_byte_are_noticed(self):
        page = album_truth.read(album('Trip', self.ITEMS))
        self.assertTrue(album_truth.differences(page, 'Trap', self.ITEMS))
        self.assertTrue(album_truth.differences(page, 'Trip', self.ITEMS[::-1]))
        self.assertTrue(album_truth.differences(page, 'Trip', self.ITEMS[:1]))
        self.assertTrue(album_truth.differences(page, 'Trip', [self.ITEMS[0] | {'caption': 'other'}, self.ITEMS[1]]))
        changed = album_truth.read(album_truth.flip(album('Trip', self.ITEMS)))
        self.assertEqual(album_truth.differences(changed, 'Trip', self.ITEMS), ['item 2: its content'])

    def test_a_page_that_is_no_album_is_refused(self):
        for html in (b'<html></html>', album('Trip', self.ITEMS).replace(b'data-form="plain"', b'data-form="inline"')):
            with self.assertRaises(album_truth.NotAnAlbum):
                album_truth.read(html)


class Panel(unittest.TestCase):
    """Three lines on screen; the middle one is private."""

    def setUp(self):
        self.shown = Image.new('RGB', (300, 3 * 40 + 2 * text.EDGE), 'white')
        draw = ImageDraw.Draw(self.shown)
        for number in range(3):
            draw.rectangle((30, text.EDGE + 40 * number + 12, 200, text.EDGE + 40 * number + 26), fill='black')
            draw.rectangle((40, text.EDGE + 40 * number + 14, 60, text.EDGE + 40 * number + 20), fill='white')
        self.saved = self.shown.copy()
        ImageDraw.Draw(self.saved).rectangle((28, text.EDGE + 40, 204, text.EDGE + 79), fill='black')

    def test_a_covered_line_passes(self):
        self.assertEqual(albums.judged(self.shown, self.saved), [])

    def test_one_pixel_left_and_a_changed_line_are_noticed(self):
        self.saved.putpixel((50, text.EDGE + 56), (255, 255, 255))
        self.assertEqual(albums.judged(self.shown, self.saved), ['the address is not fully covered'])
        self.saved.putpixel((50, text.EDGE + 100), (0, 0, 0))
        self.assertEqual(len(albums.judged(self.shown, self.saved)), 2)
        self.assertIn('the address is not fully covered', albums.judged(self.shown, self.shown))


class Style(unittest.TestCase):
    PAPER = (0xef, 0xee, 0xe9, 255)

    def test_the_frame_the_backdrop_and_the_capture_are_checked(self):
        shown = Image.new('RGB', (400, 400), (10, 120, 60))
        framed = Image.new('RGBA', (456, 456), self.PAPER)
        framed.paste(shown, (28, 28))
        self.assertEqual(albums.framed(shown, framed, .07, 24, 160, self.PAPER), [])
        self.assertTrue(albums.framed(shown, framed.resize((450, 450)), .07, 24, 160, self.PAPER))
        self.assertTrue(albums.framed(shown, framed, .07, 24, 160, (0, 0, 0, 0)))
        framed.putpixel((200, 200), (0, 0, 0, 255))
        self.assertTrue(albums.framed(shown, framed, .07, 24, 160, self.PAPER))


if __name__ == '__main__':
    unittest.main()
