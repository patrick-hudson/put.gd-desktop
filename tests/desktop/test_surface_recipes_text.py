#!/usr/bin/env python3
"""The comparisons behind the text checks must notice what is wrong. No desktop, no put.gd."""
import base64
import contextlib
import json
import os
from pathlib import Path
import shlex
import sqlite3
import subprocess
import sys
import tempfile
import time
import types
import unittest
import zipfile
from unittest import mock

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import REGISTRY, RecipeBlocked
from tools.lab.surface_driver.fixtures import text_truth as truth, token_pages
from tools.lab.surface_driver.recipes import text  # noqa: F401  (registers the recipes)


class Recipes(unittest.TestCase):
    def test_every_text_check_can_be_broken(self):
        recipes = [r for r in REGISTRY if r.name.startswith('text.')]
        self.assertTrue(recipes)
        self.assertEqual([r.name for r in recipes if not r.red], [])


class Lane(unittest.TestCase):
    def test_what_was_begun_is_put_back_when_the_settings_cannot_be_saved(self):
        for step in ('initialize', 'patch'):
            scope, ctx = mock.Mock(), mock.Mock(red=False, text='before')
            scope.close.return_value = []
            getattr(scope, step).side_effect = RecipeBlocked('no answer')
            with mock.patch.multiple(text, require_owned_session=mock.DEFAULT, keep_screen_reader=mock.DEFAULT, Scope=lambda _ctx: scope):
                with self.assertRaisesRegex(RecipeBlocked, 'no answer'), text.lane(ctx):
                    self.fail('the check must not start')
            scope.close.assert_called_once_with()
            self.assertEqual(ctx.text, 'before')


class Failures(unittest.TestCase):
    """put.gd is running again whatever stops the check, and only the clean-up of the real lane is asked for that. The fake
    put.gd dies at the last fault and leaves its socket behind."""
    def after(self, stop):
        now, finalizers, files = dict(alive=True, socket=True), [], {}
        ctx, scope = mock.Mock(red=False, text='before'), mock.Mock(root='/r')
        ctx.target.socket, ctx.target.app_executable = '/s', 'putgd'

        def blocked(reason, **_):
            raise RecipeBlocked(reason)
        ctx.blocked.side_effect = blocked

        def shell(command, **_):
            words = shlex.split(command)
            if command == 'rm -f -- /s':
                now.update(socket=False)
            if words[:2] == ['python3', '-I']:
                job = json.loads(files[words[3]])
                try:
                    files[job['out']] = json.dumps(answer(job.pop('do'), **job)).encode()
                except RecipeBlocked as error:
                    return dict(stdout='', stderr=str(error), returncode=1)
            return dict(stdout='/usr/bin/putgd', returncode=0)
        ctx.shell.side_effect = shell
        ctx.target.execute.side_effect = lambda command, **_: dict(stdout=base64.b64encode(files[shlex.split(command)[-1]]).decode(), returncode=0)
        scope.write.side_effect = files.__setitem__

        def restart(_environment):
            if not now['alive']:
                raise RecipeBlocked('nobody answers')

        def relaunch():
            self.assertFalse(now['alive'] or now['socket'], 'a second put.gd, or one that cannot take the socket')
            now.update(alive=True, socket=True)
        scope.restart.side_effect, scope._relaunch.side_effect = restart, relaunch
        scope.defer.side_effect = lambda label, function, **_: finalizers.append((label, function))

        def close():
            """As Scope.close: a clean-up that crashes is named, and the others go on."""
            left = []
            for label, function in reversed(finalizers):
                try:
                    function()
                except Exception as error:
                    left.append(label + ': ' + type(error).__name__)
            return left
        scope.close.side_effect = close

        def answer(do, **job):
            if do == 'stand_in':
                return dict(resident='/r/copy')
            if do == 'listening':
                return dict(pid=7 if now['alive'] else None)
            if do == 'recognize':
                return {i['id']: dict(state='completed', text='WORD ' * 200) for i in job['items']}
            if job['faults'] != ['put.gd killed']:
                return {}
            if stop == 'before':
                raise RecipeBlocked('stopped before it was killed')
            now.update(alive=False)
            raise RecipeBlocked('stopped after it was killed')

        with mock.patch.multiple(text, require_owned_session=mock.DEFAULT, keep_screen_reader=mock.DEFAULT, Scope=lambda _ctx: scope,
                                 text_available=mock.DEFAULT, ordinary_lines=lambda _ctx, _scope, name, *_: '/r/' + name), \
                mock.patch.object(text, 'made_up_word', lambda: ''):
            with self.assertRaisesRegex(RecipeBlocked, stop):
                text.failures(ctx)
        self.assertEqual([c.args for c in ctx.expect.call_args_list if c.args[1] == 'the check put back what it changed'], [(True, 'the check put back what it changed')])
        self.assertEqual((now, ctx.target.app_executable, ctx.text), (dict(alive=True, socket=True), 'putgd', 'before'))
        self.assertEqual(scope._relaunch.call_count, stop == 'after')

    def test_put_gd_runs_again_when_the_check_stops_after_killing_it(self):
        self.after('after')

    def test_a_put_gd_that_was_not_killed_is_restarted_as_before(self):
        self.after('before')

    def test_the_target_tells_a_gone_put_gd_from_one_that_listens(self):
        import socket
        from tools.lab.surface_driver.fixtures import text_target
        with tempfile.TemporaryDirectory() as folder:
            job = {'socket': folder + '/s'}
            self.assertIsNone(text_target.listening(job)['pid'])
            with socket.socket(socket.AF_UNIX) as put_gd:
                put_gd.bind(job['socket'])
                put_gd.listen()
                self.assertEqual(text_target.listening(job)['pid'], os.getpid())
            self.assertIsNone(text_target.listening(job)['pid'], 'its socket is still there and nobody listens')


class MadeUpWord(unittest.TestCase):
    def test_no_letter_comes_twice(self):
        """VV would be read as W, and the check would stop before it had looked at anything."""
        for _ in range(200):
            word = text.made_up_word()
            self.assertEqual((len(word), len(set(word))), (14, 14), word)


class OnlyTheReadableLines(unittest.TestCase):
    """text.hidden on Budgie, 2026-12-23: the readable WILLOW VIOLET 1938 came without its space, and the check called it text that nobody could see."""
    LINES = ['ORCHARD MESA 4721', 'WILLOW VIOLET 1938']

    def wrong(self, copied):
        spaced = []
        return text.only_two_lines('paddle', copied.encode(), self.LINES, spaced), spaced

    def test_a_wrong_space_fails_with_its_own_words(self):
        self.assertEqual(self.wrong('ORCHARD MESA 4721\n\nWILLOW VIOLET 1938'), ([], []))
        for copied in 'ORCHARD MESA 4721\n\nWILLOWVIOLET 1938', 'ORCHARD MESA 4721\nWILLO W VIOLET 1938':
            wrong, spaced = self.wrong(copied)
            self.assertEqual((len(wrong), wrong), (1, spaced))
            self.assertIn('the spaces are wrong', wrong[0])

    def test_anything_more_is_still_text_that_nobody_could_see(self):
        for copied in ('ORCHARD MESA 4721\nmuT\nWILLOWVIOLET 1938', 'ORCHARD MESA 4721\nALMOST WHITE 5512\nWILLOW VIOLET 1938',
                       'ORCHARD MESA 4721', 'ORCHARD MESA 4721 WILLOW VIOLET 1938', 'WILLOW VIOLET 1938\nORCHARD MESA 4721', ''):
            wrong, spaced = self.wrong(copied)
            self.assertEqual((len(wrong), spaced), (1, []), copied)
            self.assertIn('not only its two readable lines', wrong[0])


class NothingOnDisk(unittest.TestCase):
    """The failure run leaves a word in each place that is searched. The search has to find it there, and only there."""
    def run_in(self, root, code):
        env = {**os.environ, 'XDG_STATE_HOME': str(root / 'state'), 'XDG_DATA_HOME': str(root / 'data')}
        return subprocess.run([sys.executable, '-'], input=code, text=True, env=env, timeout=60)

    def test_a_word_left_in_each_place_is_found(self):
        from tools.lab.surface_driver.fixtures import text_target
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'state/putgd/logs').mkdir(parents=True)
            (root / 'state/putgd/logs/1.jsonl').write_text('{}\n')
            (root / 'data/putgd').mkdir(parents=True)
            with contextlib.closing(sqlite3.connect(root / 'data/putgd/history.sqlite')) as db, db:
                db.execute('create table operations (id text)')
            bundle = root / 'after.zip'
            with zipfile.ZipFile(bundle, 'w') as z:
                z.writestr('about.txt', 'nothing')
            deferred = []
            scope = mock.Mock(defer=lambda label, function: deferred.append(function))
            scope.python = lambda code: self.assertEqual(self.run_in(root, code).returncode, 0)
            ctx = mock.Mock(shell=lambda command: subprocess.run(command, shell=True, check=True, timeout=10))

            def search(word):
                journal = types.SimpleNamespace(returncode=0, stdout=b'')
                with mock.patch.object(text_target.subprocess, 'run', return_value=journal):
                    return text_target.scan(dict(roots=[str(root), '/tmp'], since=since, bundle=str(bundle), skip=[],
                                                 needles=[word.encode().hex(), word.encode('utf-16-le').hex()]))
            since, places = time.time() - 5, [p for p in text.PLACES if p != 'the system log']
            self.assertEqual(len(places), 4)
            for place in places:
                word = text.made_up_word()
                self.assertEqual(search(word)['holding'], [], place)
                text._leave(ctx, scope, place, word, str(bundle))
                self.assertTrue(search(word)['holding'], place)
            left = search(word)     # the last one is still there; the file in /tmp goes with the clean-up
            self.assertTrue(left['holding'])
            self.assertEqual(len(deferred), 1)
            deferred[0]()

    def test_every_place_is_python(self):
        for place, code in text.PLACES.items():
            compile(code, place, 'exec')


class OwnName(unittest.TestCase):
    def test_on_a_real_machine_it_stops_before_anything_is_opened(self):
        ctx = mock.Mock(red=False, placement='native')
        ctx.target.physical = True

        def blocked(reason, **_):
            raise RecipeBlocked(reason)
        ctx.blocked.side_effect = blocked
        with mock.patch.multiple(text, lane=mock.DEFAULT, on_target=mock.DEFAULT) as used, self.assertRaisesRegex(RecipeBlocked, 'only runs in a virtual machine'):
            text.redact_own(ctx)
        self.assertEqual([m.called for m in (used['lane'], used['on_target'], ctx.shell, ctx.call, ctx.fixture, ctx.frame)], [False] * 6)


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


class PageOfNumbers(unittest.TestCase):
    """The whole check of the accuracy, with made-up readings of its page of 90 numbers."""
    NUMBERS = [str(n) for n in range(110, 200)]

    def run_with(self, **row):
        """(the lines of error-rates.txt, what the check says is wrong)"""
        ctx, said, kept = mock.Mock(), [], []
        ctx.text = types.SimpleNamespace()
        documents = {'captures': [{'id': 'g', 'class': 'german', 'image': 'g.png', 'transcript_codepoints': 'g.json'}]}

        @contextlib.contextmanager
        def lane(_ctx):
            yield mock.Mock(root='/r')
        with mock.patch.multiple(text, lane=lane, lend_german=mock.DEFAULT, public_files=lambda *a: lambda name: name, documents=lambda *a: {},
                                 document=lambda _ctx, path: self.NUMBERS if path.endswith('truth.json') else [] if path.endswith('g.json') else json.loads(json.dumps(documents)),
                                 use_engine=lambda *a: {'languages': [{'id': 'deu'}]}, evidence_frame=mock.DEFAULT,
                                 on_target=lambda _ctx, _scope, _do, items, timeout: {i['id']: row for i in items},
                                 keep=lambda _ctx, name, data: kept.append(data.decode()),
                                 one_proof=lambda _ctx, wrong, *a, **k: said.extend(wrong)), \
                mock.patch.multiple(truth, corpus_captures=lambda _: [], accuracy=lambda *a: ({}, [])):
            text.accuracy(ctx)
        noted = [call.args[0] for call in ctx.note.call_args_list]
        self.assertEqual(kept, ['\n'.join(noted)])
        return noted, said

    def test_a_page_that_ran_out_of_time_says_how_much_was_read_and_how_long_it_took(self):
        noted, said = self.run_with(state='completed', truncated=True, timings={'totalMs': 16400}, text=' '.join(self.NUMBERS[:80]))
        for engine in text.ENGINES:
            end = '80 of 90%s; completed, truncated True, 16.4 s in all (put.gd stops reading after 16 s)'
            self.assertIn(engine + ': the page of numbers: ' + end % ' read as three digits', noted)
            self.assertIn(engine + ': the page of numbers was not read: ' + end % '', said)
        self.assertEqual(len(said), 2)

    def test_a_reading_that_failed_says_so(self):
        for row, end in ((dict(state='failed', error='helper_timeout', timings=None), 'failed (helper_timeout), truncated None, no time given'),
                         (dict(state='never ended', error='never ended'), 'never ended (never ended), truncated None, no time given')):
            with self.subTest(row=row):
                self.assertTrue(all('was not read: 0 of 90; ' + end in s for s in self.run_with(**row)[1]))

    def test_as_many_numbers_are_wanted_as_ever(self):
        good = dict(state='completed', truncated=False, timings={'totalMs': 900})
        self.assertEqual(self.run_with(text=' '.join(self.NUMBERS[:81]), **good)[1], [])
        noted, said = self.run_with(text=' '.join(['1O0', *self.NUMBERS[1:]]), **good)
        self.assertEqual([s.split(': ', 1)[1] for s in said], ['1 of 90 numbers have the letter O for a zero: 1O0'] * 2)
        self.assertIn('paddle: the page of numbers: 89 of 90 read as three digits; completed, truncated False, 0.9 s in all (put.gd stops reading after 16 s)', noted)

    def test_the_limit_is_put_gds_own(self):
        source = (Path(__file__).resolve().parents[2] / 'src/ocr/main.cpp').read_text()
        self.assertIn('budgetMs=%d;' % (text.READING_LIMIT * 1000), source)


class GermanOnNixOS(unittest.TestCase):
    """#3436: put.gd doesn't look inside NixOS's Tesseract, so the check copies the German data to the person's own folder."""

    def lend(self, home, store):
        """What the check leaves in HOME while it runs, and after it."""
        def python(code, **_):
            code = code.replace("'/nix/store/'", repr(str(store) + '/'))
            return subprocess.run([sys.executable, '-c', code], env={'HOME': str(home), 'PATH': str(store / 'tesseract/bin')},
                                  capture_output=True, text=True, check=True).stdout
        scope, deferred = mock.Mock(), []
        scope.python.side_effect, scope.json.side_effect = python, lambda code: json.loads(python(code))
        scope.defer.side_effect = lambda _label, function: deferred.append(function)
        text.lend_german(mock.Mock(), scope)
        files = lambda: sorted(str(p.relative_to(home)) for p in home.rglob('*'))
        during = files()
        for function in deferred:
            function()
        return during, files()

    def test_it_is_there_during_the_check_and_what_was_there_stays(self):
        with tempfile.TemporaryDirectory() as folder:
            store, home = Path(folder).resolve() / 'store', Path(folder) / 'home'
            home.mkdir()
            for name in ('bin/tesseract', 'share/tessdata/deu.traineddata'):
                (store / 'tesseract' / name).parent.mkdir(parents=True)
                (store / 'tesseract' / name).write_text(name)
            (store / 'tesseract/bin/tesseract').chmod(0o755)
            own = '.local/share/putgd/tessdata'
            during, after = self.lend(home, store)
            self.assertIn(own + '/deu.traineddata', during)
            self.assertEqual(after, [])
            (home / own).mkdir(parents=True)
            (home / own / 'fra.traineddata').write_text('own')
            before = sorted(str(p.relative_to(home)) for p in home.rglob('*'))
            during, after = self.lend(home, store)
            self.assertEqual((len(during), after), (len(before) + 1, before))
            (home / own / 'deu.traineddata').write_text('own')
            during, after = self.lend(home, store)
            self.assertEqual(during, after)
            self.assertEqual((home / own / 'deu.traineddata').read_text(), 'own')

    def test_any_other_tesseract_changes_nothing(self):
        with tempfile.TemporaryDirectory() as folder:
            (home := Path(folder)).joinpath('usr').mkdir()
            self.assertEqual(self.lend(home, home / 'nothing'), (['usr'], ['usr']))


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


class LargePage(unittest.TestCase):
    """The whole check of the unusual pictures, with made-up readings in the place of put.gd's."""
    WORDS = [{'text': 'Row %05d column %06d synthetic text.' % (y, x), 'box': [x, y, x + 330, y + 14]} for y in range(10, 3980, 40) for x in range(8, 5300, 440)]

    def run_with(self, reads, red=False, truncated=False, languages=('eng', 'deu', 'fra')):
        """What the check says is wrong. READS: (engine, page name, its pieces) -> the lines that were read."""
        def blocked(why):
            raise RecipeBlocked(why)
        ctx, said, now = mock.Mock(red=red), [], {}
        ctx.text = types.SimpleNamespace()
        ctx.blocked.side_effect = blocked
        ctx.break_here.side_effect = lambda: red and not now.get('broken') and (now.update(broken=True), text._other_and_less(ctx))
        made = []
        scope = mock.Mock(root='/r')
        scope.python.side_effect = made.append
        parts = truth.patches(self.WORDS)

        def answer(_ctx, _scope, _job, items, timeout):
            rows = {}
            for item in items:
                name = item['id'].split(' in three')[0]
                row = rows[item['id']] = {'state': 'completed'}
                if name in ('wide', 'over'):
                    row.update(state='failed', error='input_excessive')
                elif name == 'tall-code':
                    row['codes'] = [{'text': text.CODE_TEXT}]
                elif name == 'large' or name.startswith('part'):
                    inside = range(len(self.WORDS)) if name == 'large' else parts[int(name[5:])][1]
                    row.update(text='\n'.join(reads(now['engine'], name, [self.WORDS[n]['text'] for n in inside], len(made) > 2)), truncated=truncated and name == 'large')
            return rows

        @contextlib.contextmanager
        def lane(_ctx):
            yield scope
        with mock.patch.multiple(text, lane=lane, public_files=lambda *a: lambda name: '/p/' + name, generated=lambda *a: '/m', on_target=answer,
                                 document=lambda _ctx, path: {'words': self.WORDS}, evidence_frame=mock.DEFAULT, keep=mock.DEFAULT,
                                 use_engine=lambda _c, _s, engine: now.update(engine=engine) or {'languages': [{'id': i} for i in languages]},
                                 one_proof=lambda _ctx, wrong, *a, **k: said.extend(wrong)), \
                mock.patch.multiple(truth, numbered_rows=lambda *a: None, two_columns=lambda *a: None):
            text.unusual_pictures(ctx)
        self.assertEqual(len(made), 3 if red else 2)
        compile(made[1], 'pages', 'exec')
        return said

    def test_a_page_with_a_few_wrong_letters_everywhere_is_as_good_as_the_ordinary_ones(self):
        self.assertEqual(self.run_with(lambda engine, name, lines, broken: [l.replace('text', 'tcxt') if n % 30 == 7 else l for n, l in enumerate(lines)]), [])

    def test_a_machine_with_one_language_is_tried_with_that_one(self):
        half = lambda engine, name, lines, broken: lines[:600] if name == 'large' else lines
        self.assertEqual(sum('neighbouring pieces are missing' in s for s in self.run_with(half, languages=('eng',))), 2)

    def test_the_large_page_may_not_be_read_clearly_worse(self):
        said = self.run_with(lambda engine, name, lines, broken: [l.replace('text', 'tcxt') if name == 'large' and n % 10 == 7 else l for n, l in enumerate(lines)])
        self.assertEqual(len(said), 3)
        self.assertTrue(all('24-megapixel page' in s and 'in ordinary pictures' in s for s in said), said)

    def test_a_missing_part_of_the_large_page_is_wrong_unless_it_says_that_it_was_cut_short(self):
        half = lambda engine, name, lines, broken: lines[:600] if name == 'large' else lines
        self.assertTrue(any('700 neighbouring pieces are missing' in s for s in self.run_with(half)))
        self.assertEqual(self.run_with(half, truncated=True), [])
        self.assertTrue(all('cut short after 9 pieces' in s for s in self.run_with(lambda e, name, lines, b: lines[:9] if name == 'large' else lines, truncated=True)))

    def test_the_failure_run_leaves_a_part_out_and_has_to_notice(self):
        words = [w['text'] for w in self.WORDS]
        empty = {words[n] for n in truth.patches(self.WORDS)[0][1] if n % 13 in (1, 2) and 10 <= n // 13 < 20}
        for truncated in (False, True):
            said = self.run_with(lambda engine, name, lines, broken: [l for l in lines if not broken or l not in empty], red=True, truncated=truncated)
            self.assertEqual(sum('20 neighbouring pieces are missing' in s for s in said), 3 if truncated else 6, said)
        with self.assertRaisesRegex(RecipeBlocked, 'left out a part of a page'):
            self.run_with(lambda engine, name, lines, broken: lines, red=True)


class Pages(unittest.TestCase):
    def test_a_lost_a_doubled_and_a_moved_row_are_noticed(self):
        rows = ['A B %d' % n for n in range(5)]
        check = lambda lines: truth.numbered_rows('\n'.join(lines), r'A\s+B', 0, 4)
        self.assertIsNone(check(rows))
        for wrong in (rows[:2] + rows[3:], rows + rows[-1:], [rows[1], rows[0], *rows[2:]]):
            self.assertTrue(check(wrong))

    WORDS = [{'text': 'Row %05d column %06d synthetic text.' % (y, x), 'box': [x, y, x + 330, y + 14]} for y in range(8, 1008, 20) for x in range(8, 5300, 440)]

    def read(self, change=lambda n, piece: piece, words=None):
        words = words or self.WORDS
        lines = [line for n, w in enumerate(words) if (line := change(n, w['text'])) is not None]
        return truth.every_piece('\n'.join(lines), words)

    def test_a_large_page_read_whole(self):
        seen = self.read()
        self.assertEqual((len(seen['right']), seen['alike'], seen['misread'], seen['gone'], seen['twice']), (len(self.WORDS), 0, [], [], []))
        run_together = truth.every_piece(' '.join(w['text'] for w in self.WORDS), self.WORDS)
        self.assertEqual(run_together, seen)

    def test_an_o_for_a_zero_is_right_and_counted_and_other_letters_are_misread(self):
        seen = self.read(lambda n, piece: piece.replace('Row 0', 'Row O') if n == 5 else piece.replace('column', 'co1umn') if n % 30 == 7 else piece)
        wrong = [n for n in range(len(self.WORDS)) if n % 30 == 7]
        self.assertEqual((len(seen['right']), seen['alike']), (len(self.WORDS) - len(wrong), 1))
        self.assertEqual([piece for piece, _ in seen['misread']], [self.WORDS[n]['text'] for n in wrong])
        self.assertTrue(all('co1umn' in became for _, became in seen['misread']))
        self.assertEqual((seen['gone'], seen['twice']), ([], []))

    def test_misread_neighbours_that_run_together_are_not_missing(self):
        text = ' '.join(w['text'].replace('text', 'tcxt') if n in (20, 21, 22, 23) else w['text'] for n, w in enumerate(self.WORDS))
        seen = truth.every_piece(text, self.WORDS)
        self.assertEqual((len(seen['misread']), seen['gone']), (4, []))

    def test_a_part_that_is_missing_is_noticed_beside_scattered_wrong_letters(self):
        part = {n for n in range(len(self.WORDS)) if 3 <= n % 13 < 6 and 10 <= n // 13 < 14}
        seen = self.read(lambda n, piece: None if n in part else piece.replace('synthetic', 'synthctic') if n % 30 == 7 else piece)
        self.assertEqual(seen['gone'], [sorted(part)])
        single = self.read(lambda n, piece: None if n in (50, 200, 201) else piece)
        self.assertEqual((single['gone'], len(single['right'])), ([], len(self.WORDS) - 3))

    def test_a_part_that_comes_out_twice_is_noticed_and_a_number_read_as_a_neighbours_is_not(self):
        twice = {30, 31, 43, 44}
        self.assertEqual(self.read(lambda n, piece: piece + '\n' + piece if n in twice else piece)['twice'], [sorted(twice)])
        seen = self.read(lambda n, piece: self.WORDS[n + 13]['text'] if n == 60 else piece)
        self.assertEqual((seen['gone'], seen['twice'], len(seen['misread'])), ([], [], 1))

    def test_the_ordinary_parts_of_a_large_page(self):
        words = [{'text': 'x', 'box': [x, y, x + 330, y + 14]} for y in range(10, 3980, 20) for x in range(8, 5300, 440)]
        for (left, top, right, bottom), inside in truth.patches(words):
            self.assertEqual(len(inside), 200)
            self.assertLess(right - left, 1921)
            self.assertLess(bottom - top, 1081)
            self.assertTrue(left >= 0 and top >= 0 and right <= 6000 and bottom <= 4000)
            whole = [n for n, w in enumerate(words) if left <= w['box'][0] and w['box'][2] <= right and top <= w['box'][1] and w['box'][3] <= bottom]
            self.assertEqual(whole, inside)

    def test_the_numbers_with_an_o(self):
        self.assertEqual(truth.numbers_with_o('LEFT LINE O08\nRIGHT LINE 01O\nLEFT LINE OOO\nORCHARD LOOP 100 SO2'), ['O08', '01O', 'OOO'])

    def test_two_columns_are_about_lost_and_swapped_lines_not_about_a_letter_read_for_a_digit(self):
        page = [{'column': c, 'row': r, 'text': '%s LINE %03d' % (c, r)} for c in ('LEFT', 'RIGHT') for r in range(8, 12)]

        def words(rows):
            return [{'text': w, 'rect': [(24 if c == 'LEFT' else 680) + 60 * i, 16 + 400 * r, 40, 26]}
                    for c, r, text in rows for i, w in enumerate(text.split())]
        rows = [(t['column'], t['row'], t['text']) for t in page]
        alike = []
        self.assertIsNone(truth.two_columns(words(rows), page, alike))
        self.assertEqual(alike, [])
        misread = [(c, r, 'LEFT LINE O08' if (c, r) == ('LEFT', 8) else 'RIGHT LINE 01O' if (c, r) == ('RIGHT', 10) else text) for c, r, text in rows]
        self.assertIsNone(truth.two_columns(words(misread), page, alike))
        self.assertEqual(alike, ['LEFT LINE O08', 'RIGHT LINE 01O'])
        self.assertEqual(truth.two_columns(words(rows[1:]), page), '1 of 8 lines differ')
        self.assertEqual(truth.two_columns(words([('LEFT', 8, rows[1][2]), ('LEFT', 9, rows[0][2]), *rows[2:]]), page), '2 of 8 lines differ')
        self.assertEqual(truth.two_columns(words([('LEFT', 8, 'LEFT LINE 003'), *rows[1:]]), page), '1 of 8 lines differ')
        self.assertEqual(truth.two_columns(words(rows + rows[:1]), page), '1 of 8 lines differ')
        self.assertEqual(truth.two_columns(words(sorted(rows, key=lambda r: r[1])), page), 'the columns are mixed')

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

    def test_a_page_gets_tokens_of_its_own_and_one_that_stays_readable_is_noticed(self):
        lines = ['corpus@example.invalid'] + [
            head + '-'.join(('0' if letters == token_pages.DIGITS else 'A') * size for size, letters in runs)
            for head, runs in token_pages.KINDS.items()]
        image, font, words = Image.new('RGB', (700, 120), '#202124'), ImageFont.load_default(), []
        for row, line in enumerate(lines):
            place = (12, 12 + row * 17)
            ImageDraw.Draw(image).text(place, line, font=font, fill='white')
            words.append(dict(category='token' if row else 'email', text_codepoints=list(map(ord, line)),
                              box=[round(v) for v in ImageDraw.Draw(image).textbbox(place, line, font=font)]))
        page, made = token_pages.replaced(image, dict(words=words, font_pixels=10), 'one', 2825, font)
        self.assertEqual(made[0], words[0])
        for word, (head, runs) in zip(made[1:], token_pages.KINDS.items(), strict=True):
            text = ''.join(map(chr, word['text_codepoints']))
            self.assertTrue(text.startswith(head))
            self.assertEqual([len(run) for run in text[len(head):].split('-')], [size for size, _ in runs])
            self.assertGreater(len(set(text[len(head):])), 7)
            self.assertEqual(text, token_pages.token(2825, 'one', head))
            self.assertNotEqual(text, token_pages.token(2825, 'two', head))
        self.assertEqual(page.crop((0, 0, 700, 26)).tobytes(), image.crop((0, 0, 700, 26)).tobytes())
        self.assertEqual([i['kind'] for i in truth.visible(page, page, made)], ['email'] + ['token'] * 5)
        covered = page.copy()
        for item in made:
            ImageDraw.Draw(covered).rectangle([item['box'][0] - 1, item['box'][1] - 1, item['box'][2] + 1, item['box'][3] + 1], fill='black')
        self.assertEqual(truth.visible(covered, page, made), [])

    def test_a_name_that_was_missed_is_a_failure_and_not_in_the_kept_picture(self):
        name = [dict(letters=[50, 20, 90, 34], room=[46, 14, 95, 40])]
        self.assertEqual(text.without_name(self.saved, name).tobytes(), self.saved.tobytes(), "put.gd's own mark stays in sight")
        half = self.original.copy()
        ImageDraw.Draw(half).rectangle((46, 16, 70, 39), fill='black')
        for saved in (self.original, half):
            before = saved.copy()
            kept = text.without_name(saved, name)
            self.assertEqual(kept.crop((46, 14, 96, 41)).getcolors(), [(50 * 27, (150, 150, 150))])
            self.assertEqual(kept.crop((0, 0, 46, 60)).tobytes(), saved.crop((0, 0, 46, 60)).tobytes())
            self.assertEqual(saved.tobytes(), before.tobytes(), 'the comparison still sees what put.gd saved')
            self.assertTrue(truth.visible(saved, self.original, self.item))

    def test_what_was_read_is_noted_only_below_the_name(self):
        word = lambda said, y: dict(text=said, rect=[20, y, 60, 20])
        row = dict(text='j4ne@lab', words=[word('j4ne@lab', 20), word('jane2z', 101), word('Zephyr', 141), word('corp.', 300), word('invalid', 300)])
        names = [dict(room=[0, y - 6, 90, y + 32]) for y in (20, 60, 100)]
        self.assertEqual(text.words_below(row, names), 'Zephyr corp. invalid')
        self.assertEqual(text.words_below({}, names), '')

    def test_the_page_tells_where_every_name_stands(self):
        import json
        import pwd
        if subprocess.run(['sh', '-c', 'command -v fc-match'], capture_output=True).returncode:
            self.skipTest('no fc-match')
        with tempfile.TemporaryDirectory() as folder:
            page = folder + '/own.png'
            ran = subprocess.run([sys.executable, '-c', text.OWN_PAGE.replace('OUT', repr(page))], capture_output=True, text=True, check=True)
            places, image = json.loads(ran.stdout), Image.open(page).convert('RGB')
        self.assertNotIn(pwd.getpwuid(os.getuid()).pw_name, ran.stdout)
        self.assertEqual(len(places['names']), 3)
        kept = text.without_name(image, places['names'])
        for name in places['names']:
            x0, y0, x1, y1 = map(int, name['room'])
            self.assertEqual(len(kept.crop((x0 + 1, y0 + 1, x1 - 1, y1 - 1)).getcolors()), 1)
        self.assertEqual({i['kind'] for i in truth.visible(kept, image, places['cover'])}, {'name', 'list', 'pattern'})
        self.assertEqual(len(truth.visible(kept, image, places['leave'])), len(places['leave']))
        self.assertEqual(kept.crop((0, 134, *image.size)).tobytes(), image.crop((0, 134, *image.size)).tobytes())

    def test_the_dashes_of_a_key_header_may_stay_and_its_letters_may_not(self):
        image = Image.new('RGB', (100, 40), 'white')
        draw, ink = ImageDraw.Draw(image), (60, 60, 60)
        for x in (5, 11, 17, 23, 29, 60, 66, 72, 78, 84):
            draw.rectangle((x, 20, x + 3, 21), fill=ink)
        draw.rectangle((35, 12, 56, 28), fill=ink)      # the letters, the last with an arm over the first dash behind it
        draw.rectangle((57, 12, 60, 13), fill=ink)
        item = lambda text: [dict(category='token', box=[5, 12, 87, 28], text_codepoints=[*map(ord, text)])]
        covered = image.copy()
        ImageDraw.Draw(covered).rectangle((35, 0, 60, 39), fill='black')
        header = '-----BEGIN PRIVATE KEY-----'
        self.assertEqual(truth.visible(covered, image, item(header)), [])
        self.assertTrue(truth.visible(covered, image, item('a-b-c')), 'dashes inside other text count')
        for x, y in ((35, 12), (56, 28), (60, 12)):
            one = covered.copy()
            one.putpixel((x, y), ink)
            self.assertEqual([i['pixels'] for i in truth.visible(one, image, item(header))], [1], (x, y))

    def test_the_stand_in_of_an_appimage_is_made_of_the_unpacked_image(self):
        """In a guest it lies under the home folder, on a builder's own screen beside the script; without it nothing is tried."""
        from tools.lab.surface_driver.fixtures import text_target
        for where in (text_target.UNPACKED, 'tag.bin/' + text_target.BESIDE, None):
            with self.subTest(where), tempfile.TemporaryDirectory() as folder, mock.patch.object(text_target.Path, 'home', lambda: Path(folder)):
                started = Path(folder) / 'tag.bin/putgd-launcher'
                started.parent.mkdir()
                files = [(started, 'exec image')]
                if where:
                    unpacked = Path(folder) / where / 'usr/bin'
                    unpacked.mkdir(parents=True)
                    (unpacked.parent / 'lib').mkdir()
                    files += [(unpacked / 'putgd', 'echo "$0 $1 $LD_LIBRARY_PATH"'), (unpacked / 'putgd-ocr', 'echo real')]
                for path, body in files:
                    path.write_text('#!/bin/sh\n' + body + '\n')
                    path.chmod(0o700)
                root = Path(folder) / 'copy'
                job = dict(resident=str(started), root=str(root), mode=str(Path(folder) / 'mode'))
                if not where:
                    with self.assertRaisesRegex(SystemExit, 'unpacked files'):
                        text_target.stand_in(job)
                    continue
                made = text_target.stand_in(job)
                said = subprocess.run([made['resident'], '--background'], capture_output=True, text=True, env={'PATH': os.environ['PATH']}).stdout.split()
                self.assertEqual(said, [str(root / 'usr/bin/putgd'), '--background', '%s/usr/lib:%s/usr/lib/putgd' % (root, root)])
                self.assertFalse((root / 'usr/bin/putgd').is_symlink())
                self.assertIn(str(unpacked / 'putgd-ocr'), (root / 'usr/bin/putgd-ocr').read_text())
                self.assertTrue((root / 'usr/lib').is_symlink())

    def test_the_stand_in_has_the_helpers_name_under_a_python_that_is_started_by_a_wrapper(self):
        """NixOS's Python is. The process then had the name of the wrapped Python, and the check never found it (#3429)."""
        from tools.lab.surface_driver.fixtures import text_target
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            (folder / 'mode').write_text('wrong build')
            helper = folder / 'another-name'
            helper.write_text(text_target.STAND_IN.replace('/usr/bin/python3', sys.executable, 1).replace('REAL', repr('/bin/true'), 1)
                              .replace('DATA', repr(str(folder)), 1).replace('MODE', repr(str(folder / 'mode')), 1)
                              .replace('=ANSWER[1]', "=''", 1).replace('=ANSWER[0]', "=''", 1))
            with subprocess.Popen([sys.executable, str(helper)], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as process:
                process.stdin.write(json.dumps({'payload': dict(role='r', nonce='n', generation=1, build={'version': '12'})}).encode() + b'\n')
                process.stdin.flush()
                self.assertEqual(json.loads(process.stdout.readline())['payload']['build'], {'version': '10'})
                self.assertIn(process.pid, text_target.helpers(os.getpid()))
                process.stdin.close()

    def test_a_mark_beside_the_word_is_read_again_and_noticed(self):
        """The editor gives a new result only after its marks changed, so a broken run still needs a mark."""
        from tools.lab.surface_driver.fixtures import text_target
        for mark in (True, False):
            for moment in ('added', 'moved', 'redone'):
                marks, gone, count = [], [], [1]

                def call(method, params=None):
                    if method == 'editor.apply':
                        command, = params['commands']
                        if command['op'] == 'add':
                            marks.append({'id': 'm', **command['shape']})
                        elif command['op'] == 'update':
                            marks[0].update(command['shape'])
                        else:
                            marks[:], gone[:] = gone[:], marks[:]
                        count[0] += 1
                    elif method in ('editor.selectText', 'editor.copyText') and params['result'] != count[0]:
                        raise text_target.Refused('edit_stale')
                    covered = any(x < 300 < x + w and y < 200 < y + h for x, y, w, h in (m['rect'] for m in marks))
                    words = [{'text': 'kettle', 'rect': [500, 190, 90, 20]}] + [{'text': 'ORANGE1', 'rect': [250, 190, 100, 20]}] * (not covered)
                    return {'shapes': marks, 'text': {'result': count[0], 'words': words}}
                with mock.patch.multiple(text_target, call=call, open_editor=lambda path: 'e'), mock.patch.object(text_target.time, 'sleep'):
                    row = text_target.covered_word({'path': 'p', 'word': 'ORANGE1', 'moment': moment, 'mark': mark})
                self.assertEqual(row, {'before': True, 'inspect': not mark, 'stale_select': 'edit_stale', 'stale_copy': 'edit_stale'}, (mark, moment))

    def test_a_page_the_editor_refuses_does_not_spoil_the_next_one(self):
        """#3407: only one editor can be open, so one that never gets ready has to go before the next page."""
        from tools.lab.surface_driver.fixtures import text_target
        with tempfile.TemporaryDirectory() as folder:
            def run(refuse, busy=0):
                is_open, opened, waits = [], [], [busy]

                def call(method, params=None):
                    if method == 'editor.open':
                        if is_open:
                            raise text_target.Refused('editor_active')
                        opened.append(params['path'])
                        is_open.append(params['path'])
                        return {'operationId': params['path']}
                    if is_open == ['one'] and method == refuse:
                        raise text_target.Refused('editor_busy', method, 'Too many commands')
                    if method == 'editor.cancel':
                        if waits[0]:
                            waits[0] -= 1
                            raise text_target.Refused('editor_busy', method, 'A copy is still being saved')
                        is_open.clear()
                    if method == 'editor.saveCopy':
                        Path(params['path']).write_bytes(b'x')
                    return {'shapes': [], 'counts': {}}
                clock = iter(range(10 ** 6))
                items = [dict(id=n, path=n, categories=['email'], saved=folder + '/' + n) for n in ('one', 'two')]
                with mock.patch.object(text_target, 'call', call), mock.patch.object(text_target.time, 'sleep'), \
                        mock.patch.object(text_target.time, 'monotonic', lambda: next(clock)):
                    return text_target.redact({'items': items}), opened
            for refuse in ('editor.inspect', 'editor.apply', 'editor.saveCopy'):
                rows, opened = run(refuse)
                self.assertEqual(rows['one'], {'error': 'editor_busy to %s (Too many commands)' % refuse})
                self.assertNotIn('error', rows['two'], refuse)
                self.assertEqual(opened, ['one', 'two'])
            rows, _ = run(None, busy=3)
            self.assertFalse(any('error' in row for row in rows.values()), 'a cancel is asked again while a copy is being saved')
            rows, _ = run('editor.cancel')
            self.assertEqual(rows['one']['error'], 'the editor stayed open: editor_busy to editor.cancel (Too many commands)')
            self.assertEqual(rows['two'], {'error': 'never ended'})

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


class CodeReaders(unittest.TestCase):
    def test_the_second_reader_can_be_the_python_module(self):
        """Fedora has no ZXingReader. The program goes first where there is one."""
        with tempfile.TemporaryDirectory() as folder:
            programs = Path(folder, 'bin')
            programs.mkdir()
            Image.new('RGBA', (9, 9)).save(folder + '/code.png')
            Path(folder, 'zxingcpp.py').write_text(
                'import types\nBarcodeFormat = types.SimpleNamespace(QRCode=7)\n'
                'def read_barcodes(image, formats): return [types.SimpleNamespace(text="%s %s" % (image.mode, formats))]\n')

            def program(name, said):
                (programs / name).write_text("#!/bin/sh\necho '%s'\n" % said)
                (programs / name).chmod(0o755)

            def read():
                return json.loads(subprocess.run([sys.executable, '-c', text.DECODERS, folder + '/code.png'], check=True, capture_output=True,
                                                 env=dict(os.environ, PATH=str(programs), PYTHONPATH=folder)).stdout)
            program('zbarimg', 'a link')
            self.assertEqual(read(), {'zbar': ['a link'], 'zxing': ['L 7']})
            program('ZXingReader', 'Text: "its link"')
            self.assertEqual(read(), {'zbar': ['a link'], 'zxing': ['its link']})


if __name__ == '__main__':
    unittest.main()
