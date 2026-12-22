import io
from pathlib import Path
import sys
import unittest
import zlib

from PIL import Image, PngImagePlugin

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver import hidden_data


def clean():
    picture = Image.new('RGB', (64, 32), (220, 30, 40))
    picture.putpixel((5, 5), (1, 2, 3))
    return picture


def saved(picture, **more):
    data = io.BytesIO()
    picture.save(data, 'PNG', **more)
    return data.getvalue()


class HiddenDataTest(unittest.TestCase):
    def test_a_clean_picture_has_nothing(self):
        self.assertEqual(hidden_data.left(saved(clean())), [])

    def test_each_place_is_found_by_its_own_words(self):
        for place in hidden_data.WORDS:
            found = hidden_data.left(hidden_data.hide(clean(), (place,)))
            self.assertIn('the words of the ' + place, found)
            self.assertEqual(len([f for f in found if f.startswith('the words')]), 1, found)
            self.assertTrue(any(f.startswith('a block') for f in found), found)

    def test_the_original_as_it_is_has_all_of_them(self):
        found = hidden_data.left(hidden_data.hide(clean()))
        self.assertEqual([f for f in found if f.startswith('the words')], ['the words of the ' + p for p in hidden_data.WORDS])

    def test_the_picture_itself_stays_and_everyone_can_read_what_is_hidden(self):
        picture = Image.open(io.BytesIO(hidden_data.hide(clean())))
        self.assertEqual(picture.convert('RGB').tobytes(), clean().tobytes())
        self.assertEqual(picture.text['Comment'], hidden_data.WORDS['comment'])
        self.assertEqual(picture.getexif()[0x013b], hidden_data.WORDS['EXIF'])
        self.assertIn(hidden_data.WORDS['place'].encode(), picture.getexif().get_ifd(0x8825)[28])
        self.assertIn(hidden_data.WORDS['XMP'], picture.text['XML:com.adobe.xmp'])
        self.assertIn('profile', ''.join(picture.info))

    def test_words_in_a_packed_text_are_found(self):
        text = PngImagePlugin.PngInfo()
        text.add_text('Comment', hidden_data.WORDS['EXIF'], zip=True)
        data = saved(clean(), pnginfo=text)
        self.assertNotIn(hidden_data.WORDS['EXIF'].encode(), data)
        self.assertIn('the words of the EXIF', hidden_data.left(data))

    def test_an_unknown_text_is_found_by_its_block_alone(self):
        text = PngImagePlugin.PngInfo()
        text.add_text('Software', 'something else')
        self.assertEqual(hidden_data.left(saved(clean(), pnginfo=text)), ['a block tEXt'])

    def test_something_behind_the_picture_is_found(self):
        self.assertEqual(hidden_data.left(saved(clean()) + b'more'), ['something after the picture, or no end'])
        self.assertEqual(hidden_data.left(saved(clean()) + zlib.compress(hidden_data.WORDS['place'].encode())),
                         ['the words of the place', 'something after the picture, or no end'])

    def test_a_file_cut_short_or_of_another_kind_is_not_clean(self):
        self.assertTrue(hidden_data.left(saved(clean())[:-12]))
        data = io.BytesIO()
        clean().save(data, 'JPEG', comment=hidden_data.WORDS['comment'].encode())
        self.assertEqual(hidden_data.left(data.getvalue()), ['the words of the comment', 'not a PNG'])


if __name__ == '__main__':
    unittest.main()
