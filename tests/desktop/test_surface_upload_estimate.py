"""The limit that a clip may be over before its export: which words count, what a click on Upload has to do, and the small server that stands for Catbox."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from contextlib import nullcontext
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tests.desktop.test_surface_in_turn import Context  # noqa: E402
from tests.desktop.test_surface_limits_and_menus import said  # noqa: E402
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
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

    def test_a_clip_of_a_gigabyte_or_more(self):
        """The export of a noisy picture on Aurora had 1,492,444,999 bytes, and put.gd wrote 1.39 GB."""
        large = 1_492_444_999
        self.assertTrue(upload_estimate.says_exactly(words(size='1.39 GB', how='subject_is'), large))
        self.assertTrue(upload_estimate.says_about(words(size='1.39 GB'), large))
        for wrong in ('1.39 MB', '1.4 GB', '1423.31 MB'):
            with self.subTest(wrong):
                self.assertFalse(upload_estimate.says_exactly(words(size=wrong, how='subject_is'), large))
        self.assertFalse(upload_estimate.says_about(words(size='212.5 GB'), SIZE))

    def test_a_full_stop_that_was_read_stands_in_its_place(self):
        large, MB = 1_492_444_999, 1024 * 1024
        for right, size in (('139 GB', large), ('1 39 GB', large), ('1,39 GB', large), ('1. 39 GB', large), ('2125 MB', SIZE),
                            ('1024 MB', 1024 * MB - 1), ('1 GB', 1024 * MB)):
            with self.subTest(right):
                self.assertTrue(upload_estimate.says_exactly(words(size=right, how='subject_is'), size))
                self.assertTrue(upload_estimate.says_about(words(size=right), size))
        for wrong, size in (('13.9 GB', large), ('.139 GB', large), ('21.25 MB', SIZE), ('2.125 MB', SIZE), ('102.4 MB', 1024 * MB - 1)):
            with self.subTest(wrong):
                self.assertFalse(upload_estimate.says_exactly(words(size=wrong, how='subject_is'), size))
                self.assertFalse(upload_estimate.says_about(words(size=wrong), size))
        self.assertFalse(upload_estimate.says_about(words(limit='20.0 MB'), SIZE))

    def test_a_window_that_says_nothing_about_a_limit(self):
        around = ('Review recording', 'Not uploaded - ~27.16 MB')
        self.assertTrue(upload_estimate.nothing_said(lines(*around, 'Upload'))[0])
        for wrong in (lines(around[0], words(), around[1], 'Upload'), lines(*around, words(how='subject_is'), 'Upload'), lines(*around, 'Discard')):
            with self.subTest(wrong):
                self.assertFalse(upload_estimate.nothing_said(wrong)[0])

    def test_a_window_that_was_not_read_says_nothing_at_all(self):
        """The button is read by itself, so its word does not show that the rest was read."""
        for unread in (lines('Upload'), lines('Review recording', 'Upload'), lines('Not uploaded', 'Upload')):
            with self.subTest(unread):
                self.assertFalse(upload_estimate.nothing_said(unread)[0])

    def test_a_half_is_rounded_up_as_put_gd_does(self):
        MB = 1024 * 1024
        self.assertEqual([upload_estimate.amount(size) for size in (SIZE, 200 * MB + MB // 8, 200 * MB + MB * 5 // 8, 201 * MB)], ['212.5', '200.13', '200.63', '201'])

    def test_the_picture_is_drawn_twice_as_often(self):
        self.assertIn('timeout_add(66,', upload_limit.NOISE)


def wait(ctx):
    def waits(right, what, timeout=0):
        if not (seen := right()):
            Context.expect(ctx, False, what)
        return seen
    return waits


class TheSentence(unittest.TestCase):
    """What stands above Upload, and what put.gd says about it, have to be right together."""
    around = ('Review recording', 'Not uploaded')

    def above(self, wanted, read, state=None, broken=False):
        found = []
        with (tempfile.TemporaryDirectory() as folder, patch.object(in_turn, 'write_json', lambda path, value, redactor: found.append(value)),
              patch.multiple(upload_estimate.review, _state=lambda ctx, rid: {'upload': {'estimated': True, 'blocked': False, 'uploadEnabled': True, **(state or {})}},
                             _video=lambda ctx, rid: (1, 1)),
              patch.object(upload_estimate, '_read', lambda ctx, rid, label: lines(self.around[0], *read, self.around[1], 'Upload'))):
            ctx = Context(Path(folder) / 'out', False)
            ctx.broken, ctx.wait, ctx.hover = broken, wait(ctx), lambda x, y: None
            may_be = lambda seen: upload_limit.above_upload(seen, lambda text: upload_estimate.says_about(text, SIZE))
            try:
                upload_estimate._above(ctx, 'one', wanted, may_be if wanted else upload_estimate.nothing_said, 'THE WORDS', 'a-label')
            finally:
                self.found = found

    def test_both_ways(self):
        self.above(True, [words()], {'warning': 'yes'})
        self.above(False, [])

    def test_what_is_read_decides_and_not_only_what_put_gd_says(self):
        for wanted, read, state in ((True, [], {'warning': 'yes'}), (True, [words()], {}), (False, [words()], {}), (False, [], {'warning': 'yes'}),
                                    (True, [words()], {'warning': 'yes', 'uploadEnabled': False}), (True, [words()], {'warning': 'yes', 'blocked': True}),
                                    (True, [words()], {'warning': 'yes', 'estimated': False}), (False, [], {'uploadEnabled': False})):
            with self.subTest(wanted=wanted, read=read, state=state), self.assertRaisesRegex(RecipeFailed, '^THE WORDS$'):
                self.above(wanted, read, state)
            self.assertEqual(len(self.found), 1)

    def test_a_deliberate_failure_reads_the_window_too(self):
        for wanted, read, state in ((True, [], {}), (False, [words()], {'warning': 'yes'})):
            with self.subTest(wanted), self.assertRaisesRegex(RecipeFailed, '^THE WORDS$'):
                self.above(wanted, read, state, broken=True)
            self.assertIn('Review recording', str(self.found))

    def test_the_button_is_read_on_and_off(self):
        """The words of a dark button are only read when it is turned around."""
        from PIL import Image
        for dark in (False, True):
            with (self.subTest(dark=dark), tempfile.TemporaryDirectory() as folder,
                  patch.object(upload_limit, '_button', lambda ctx, grey: {'text': 'Upload' if (grey.getpixel((90, 90)) > 128) else '', 'rect': [80, 80, 20, 20]}),
                  patch.object(upload_estimate.tray, '_ocr', lambda ctx, grey, layout: lines('Review recording'))):
                window = Image.new('RGB', (100, 100), (240, 240, 240))
                window.paste((20, 20, 20) if dark else (240, 240, 240), (80, 80, 100, 100))
                window.save(Path(folder) / 'a.png')
                read = upload_estimate._read(SimpleNamespace(out=Path(folder), frame=lambda label, **_: SimpleNamespace(path='a.png')), 'one', 'a')
            self.assertEqual([line['text'] for line in read], ['Review recording', 'Upload'])


class TheClick(unittest.TestCase):
    exact = {'warning': 'yes', 'estimated': False, 'blocked': True, 'uploadEnabled': False}

    def click(self, *, arrived=None, failed=None, exported=SIZE, says=None, broken=False, state=None, upload=None):
        def inspect(ctx, rid):
            if upload:
                raise DriverFailed('resident recording.inspect: ' + upload.get('code', 'recording_unavailable'))
            return {'lastExport': failed}
        states = iter([*(state or [self.exact])])
        last = {}
        def now(ctx, rid):
            last.update(next(states, last))
            return {'upload': dict(last)}
        with (tempfile.TemporaryDirectory() as folder, patch.object(in_turn, 'write_json', lambda path, value, redactor: None),
              patch.multiple(upload_estimate.review, _inspect=inspect, _state=now, _video=lambda ctx, rid: (1, 1)),
              patch.object(upload_estimate, '_read', lambda ctx, rid, label: lines(says or '', 'Upload'))):
            ctx = Context(Path(folder) / 'out', False)
            ctx.broken, ctx.wait, ctx.hover, ctx.target = broken, wait(ctx), lambda x, y: None, SimpleNamespace(root='/r')
            ctx.call = lambda method, params: {'state': upload['state']}
            ctx.shell = lambda command: {'stdout': json.dumps(arrived) if arrived and command.startswith('cat') else '%d\n' % exported if exported and command.startswith('find') else ''}
            upload_estimate._clicked(ctx, SimpleNamespace(root='/r'), 'one')

    refused = {'status': 'failed', 'error': {'code': 'destination_object_too_large'}}

    def test_the_clip_arrives(self):
        self.click(arrived={'bytes': 1000, 'mp4': True})

    def test_the_exact_limit_speaks(self):
        self.click(failed=self.refused, says=words(how='subject_is'))

    def test_a_clip_on_its_way_is_no_failure_of_the_driver(self):
        """The recording is gone as soon as the upload has begun. Here the time is up before the clip arrives, or the upload fails."""
        for state in ('running', 'failed', 'interrupted'):
            with self.subTest(state), self.assertRaisesRegex(RecipeFailed, '^' + upload_estimate.CLICKED):
                self.click(upload={'state': state})
        with self.assertRaisesRegex(DriverFailed, 'something_else'):
            self.click(upload={'state': 'running', 'code': 'something_else'})

    def test_the_estimate_is_not_the_exact_limit(self):
        for wrong in ({'estimated': True}, {'blocked': False}, {'uploadEnabled': True}, {'warning': None}):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, '^' + upload_estimate.CLICKED):
                self.click(failed=self.refused, says=words(how='subject_is'), state=[{**self.exact, **wrong}])

    def test_anything_else_is_noticed(self):
        for how in ({}, {'arrived': {'bytes': 1000, 'mp4': False}}, {'arrived': {'bytes': upload_estimate.LIMIT + 1, 'mp4': True}},
                    {'failed': {'status': 'failed', 'error': {'code': 'disk_space'}}, 'says': words(how='subject_is'), 'exported': None},
                    {'failed': self.refused, 'says': words()}, {'failed': self.refused, 'says': words(size='1 MB', how='subject_is'), 'exported': 1 << 20}):
            with self.subTest(how), self.assertRaisesRegex(RecipeFailed, '^' + upload_estimate.CLICKED):
                self.click(**how)

    def test_without_the_exported_file_there_is_no_answer(self):
        with self.assertRaisesRegex(RecipeBlocked, '0 exported videos'):
            self.click(failed=self.refused, says=words(how='subject_is'), exported=None)


class TheRecording(unittest.TestCase):
    def test_one_that_ends_by_itself_is_noticed_at_once(self):
        blocked = lambda reason: Context.blocked(None, reason)
        ctx = SimpleNamespace(fixture=lambda name: upload_estimate.Fixture(prepare={}), shell=lambda command: {'stdout': '1048576'}, blocked=blocked)
        with (patch.object(upload_estimate, '_noisy', lambda ctx: nullcontext()), patch.object(upload_estimate, 'started', lambda scope, scene: 'one'),
              patch.object(upload_estimate, 'actual_working', lambda scope, rid: '/r/working.mkv'), patch.object(upload_estimate.selectors, '_screen', lambda ctx: [0, 0, 9, 9]),
              patch.object(upload_estimate.review, '_inspect', lambda ctx, rid: {'state': 'reviewing', 'stopReason': 'budget'}),
              self.assertRaisesRegex(RecipeBlocked, 'ended by itself at 1 MB: reviewing, budget')):
            upload_estimate._recorded(ctx, None)


class TheServer(unittest.TestCase):
    def test_it_measures_the_file_and_answers_with_a_link(self):
        with tempfile.TemporaryDirectory() as folder:
            server = subprocess.Popen([sys.executable, '-c', upload_estimate.SERVER, folder])
            try:
                until = time.monotonic() + 10
                while not (Path(folder) / 'port.json').exists() and time.monotonic() < until:
                    time.sleep(.05)
                port = json.loads((Path(folder) / 'port.json').read_text())
                for clip, mp4 in ((b'\0\0\0\x20ftypisom' + b'\r\n--x' * 9, True), (b'\0\0\0\x20ftypisom' + bytes(3 << 20), True), (b'GIF89a' * 5, False)):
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
