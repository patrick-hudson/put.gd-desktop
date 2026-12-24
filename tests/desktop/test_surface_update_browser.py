"""What the update's browser checks ask of the browser: exactly one release's address, and the file that arrives."""
import tempfile
import unittest
from pathlib import Path

from tools.lab.surface_driver import browser
from tools.lab.surface_driver.recipes import update_browser as links


class Address(unittest.TestCase):
    def test_the_page_is_that_of_the_release_that_the_server_named(self):
        named = links.release('stable', '26.1221.9027', 'putgd.AppImage')['release']
        page = links.page_of('26.1221.9027')
        self.assertEqual(named['notesUrl'], 'https://' + page['url_host'] + page['url_path'])
        self.assertFalse(page['missing'])

    def test_a_made_up_release_has_no_file(self):
        self.assertEqual(links.release('stable', '99.1231.999')['release']['assets'], {})


class Arriving(unittest.TestCase):
    def test_only_the_file_and_its_part_count(self):
        with tempfile.TemporaryDirectory() as folder:
            for name, size in (('put-1.AppImage', 0), ('put-1.x7Ab.AppImage.part', 5), ('put-12.AppImage', 9), ('other.AppImage.part', 9)):
                (Path(folder) / name).write_bytes(b'x' * size)
            self.assertEqual(browser._arriving(Path(folder), 'put-1.AppImage'), {'put-1.AppImage': 0, 'put-1.x7Ab.AppImage.part': 5})


if __name__ == '__main__':
    unittest.main()
