"""The limit that a clip may be over before its export: which words count, what a click on Upload has to do, and the small server that stands for Catbox."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tests.desktop.test_surface_in_turn import Context  # noqa: E402
from tests.desktop.test_surface_limits_and_menus import said  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import in_turn, upload_estimate, upload_limit  # noqa: E402

SIZE = 222_822_400      # 212.5 MB


def words(size='212.5 MB', limit='200 MB', how='subject_may_be'):
    return (said('core', 'core.destination_rules.' + how, subject=said('record', 'record.review_window.clip'), size=size) + ' '
            + said('core', 'core.destination_rules.accepts', destination='Catbox', limit=limit) + ' Trim it or use a smaller format.')


def lines(*texts):
    return [{'text': text, 'rect': [0, 20 * n, 90, 12]} for n, text in enumerate(texts)]


class TheWords(unittest.TestCase):
    def test_about_this_size_and_the_limit(self):
        self.assertTrue(upload_estimate.says_about(words(), SIZE))
        for wrong in (words(size='212.6 MB'), words(limit='20 MB'), words(how='subject_is'), ''):
            with self.subTest(wrong):
                self.assertFalse(upload_estimate.says_about(wrong, SIZE))

    def test_after_the_export_the_size_is_exact(self):
        self.assertTrue(upload_estimate.says_exactly(words(how='subject_is'), SIZE))
        for wrong in (words(), words(size='212.6 MB', how='subject_is'), words(limit='20 MB', how='subject_is')):
            with self.subTest(wrong):
                self.assertFalse(upload_estimate.says_exactly(wrong, SIZE))

    def test_a_window_that_says_nothing_about_a_limit(self):
        self.assertTrue(upload_estimate.nothing_said(lines('Review recording', 'Upload'))[0])
        for wrong in (lines('Upload', words()), lines(words(), 'Upload'), lines(words(how='subject_is'), 'Upload'), lines('Review recording')):
            with self.subTest(wrong):
                self.assertFalse(upload_estimate.nothing_said(wrong)[0])

    def test_the_picture_is_drawn_twice_as_often(self):
        self.assertIn('timeout_add(66,', upload_limit.NOISE)


class TheClick(unittest.TestCase):
    def click(self, *, arrived=None, failed=None, exported=SIZE, says=None, broken=False):
        def wait(right, what, timeout=0):
            if not (seen := right()):
                Context.expect(ctx, False, what)
            return seen
        with (tempfile.TemporaryDirectory() as folder, patch.object(in_turn, 'write_json', lambda path, value, redactor: None),
              patch.multiple(upload_estimate.review, _inspect=lambda ctx, rid: {'lastExport': failed}, _state=lambda ctx, rid: {'upload': {'warning': 'yes'}},
                             _video=lambda ctx, rid: (1, 1)),
              patch.object(upload_estimate, '_read', lambda ctx, rid, label: lines(says or '', 'Upload'))):
            ctx = Context(Path(folder) / 'out', False)
            ctx.broken, ctx.wait, ctx.hover, ctx.target = broken, wait, lambda x, y: None, SimpleNamespace(root='/r')
            ctx.shell = lambda command: {'stdout': json.dumps(arrived) if arrived and command.startswith('cat') else '%d\n' % exported if exported and command.startswith('find') else ''}
            upload_estimate._clicked(ctx, SimpleNamespace(root='/r'), 'one')

    refused = {'status': 'failed', 'error': {'code': 'destination_object_too_large'}}

    def test_the_clip_arrives(self):
        self.click(arrived={'bytes': 1000, 'mp4': True})

    def test_the_exact_limit_speaks(self):
        self.click(failed=self.refused, says=words(how='subject_is'))

    def test_anything_else_is_noticed(self):
        for how in ({}, {'arrived': {'bytes': 1000, 'mp4': False}}, {'failed': {'status': 'failed', 'error': {'code': 'disk_space'}}, 'says': words(how='subject_is')},
                    {'failed': self.refused, 'says': words()}, {'failed': self.refused, 'says': words(size='1 MB', how='subject_is'), 'exported': 1 << 20}):
            with self.subTest(how), self.assertRaisesRegex(RecipeFailed, '^' + upload_estimate.CLICKED):
                self.click(**how)

    def test_without_the_exported_file_there_is_no_answer(self):
        with self.assertRaisesRegex(RecipeBlocked, '0 exported videos'):
            self.click(failed=self.refused, says=words(how='subject_is'), exported=None)


class TheServer(unittest.TestCase):
    def test_it_measures_the_file_and_answers_with_a_link(self):
        with tempfile.TemporaryDirectory() as folder:
            server = subprocess.Popen([sys.executable, '-c', upload_estimate.SERVER, folder])
            try:
                until = time.monotonic() + 10
                while not (Path(folder) / 'port.json').exists() and time.monotonic() < until:
                    time.sleep(.05)
                port = json.loads((Path(folder) / 'port.json').read_text())
                for clip, mp4 in ((b'\0\0\0\x20ftypisom' + b'\r\n--x' * 9, True), (b'GIF89a' * 5, False)):
                    body = (b'--b\r\nContent-Disposition: form-data; name="reqtype"\r\n\r\nfileupload\r\n--b\r\nContent-Disposition: form-data; name="fileToUpload"; '
                            b'filename="a.mp4"\r\nContent-Type: video/mp4\r\n\r\n' + clip + b'\r\n--b--\r\n')
                    request = urllib.request.Request('http://127.0.0.1:%d/user/api.php' % port, body, {'Content-Type': 'multipart/form-data; boundary=b'})
                    with urllib.request.urlopen(request, timeout=10) as reply:
                        self.assertEqual(reply.read().decode(), 'http://127.0.0.1:%d/abc123.mp4' % port)
                    self.assertEqual(json.loads((Path(folder) / 'arrived.json').read_text()), {'bytes': len(clip), 'mp4': mp4})
            finally:
                server.kill()
                server.wait()


if __name__ == '__main__':
    unittest.main()
