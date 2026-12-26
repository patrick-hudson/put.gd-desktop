"""A pass goes out with its check, its commit and nothing wrong with the check. A signature needs everything that proves the pass."""
import contextlib
import datetime as dt
import hashlib
import html
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import types
import unittest
from unittest import mock
from urllib.parse import quote

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import plain, proof, results, round as rounds, suite  # noqa: E402
from tools.lab.map_suite.api import ROOT, recipe_version  # noqa: E402
from tools.lab.map_suite.guest import Failed  # noqa: E402
from tools.lab.surface_driver.api import REGISTRY, Frame, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_map import automated, evidence_results, link_keys, proven, surface_map  # noqa: E402

ACTION = json.loads((ROOT / 'tools/lab/surface_map/model.json').read_text())['interactions'][0]['id']
OTHER = json.loads((ROOT / 'tools/lab/surface_map/model.json').read_text())['interactions'][1]['id']
PICTURE, WORDS = b'a picture', 'the screen shows it'
DIGEST = hashlib.sha256(PICTURE).hexdigest()
CODE = recipe_version('review.trim')
PLACE = dict(recipe='review.trim', desktop='kubuntu-kde-wayland', package='appimage', placement='physical')
LOOK = dict(PLACE, tests={ACTION: [WORDS]}, by='the second agent', at='2026-12-22T05:00:00Z', tried='nothing found: another monitor, an old picture')
BUILD, NOW = 'v26.1222.9030-nightly', dt.datetime(2026, 12, 25, tzinfo=dt.timezone.utc)
SOURCE, ELSE = (dict(commit=one * 40, changed=False, files='0' * 64) for one in 'ab')
FAULT = dict(recipe='review.trim', fault=7, by='the lead')


def run(**change):
    """The three results of one check that is fully proven: its pass, its own failure and the one with an older picture."""
    row = dict(PLACE, interactions=[ACTION], result='passed', build=BUILD, commit='0a1b2c3d4e5f',
               at='2026-12-22T04:00:00Z', sentence='It works.', code=CODE, source=SOURCE)
    row.update(change)
    own, new = dict(name=ACTION, shown_by=WORDS), dict(name=proof.MARKER, shown_by='the picture is new')
    failed = dict(row, result='failed', red=True)
    return [dict(row, failedAt=[], proof=[dict(own, sha256=DIGEST), new]), dict(failed, proof=[own]), dict(failed, proof=[new])]


def document(*rows):
    return json.dumps(dict(schemaVersion=2, campaign='x', checks=rows))


@contextlib.contextmanager
def lab(*agreements):
    """A folder with the kept picture and these agreements, where everything looks for them. No check was wrong yet, and the check of
    these tests claims everything that they name."""
    claims = {name: {ACTION, OTHER, *automated.public_names()['key'], *automated.public_names()['interactions']} for name in ('review.trim', 'review.play')}
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        (folder / 'kept').mkdir()
        (folder / 'kept' / (DIGEST + '.png')).write_bytes(PICTURE)
        (folder / 'agreed.json').write_text(json.dumps(agreements))
        (folder / 'voided.json').write_text('[]')
        with mock.patch.multiple(proven, AGREED=folder / 'agreed.json', VOIDED=folder / 'voided.json'), \
                mock.patch.object(automated, 'claims', lambda: claims), mock.patch.dict('os.environ', PUTGD_MAP_KEPT=str(folder / 'kept')):
            yield folder


def signed(rows):
    """(what goes out, [(row, why not)]) where every pass still needs its signature, as `proven.py agree` asks for it."""
    out, held = [], []
    for row in rows:
        beside = [other for other in rows if proven._same(other, row, proven.SAME)]
        judge = lambda one, by: by(one, beside, proven.kept_folder(), proven.agreed(), proven.required())
        why = judge(row, proven.unsigned if row['result'] == 'passed' else proven.lacks)
        if row.get('red') and not why and all(judge(other, proven.unsigned) for other in beside if other['result'] == 'passed'):
            why = 'its pass is not signed'
        out.append(row) if why is None else held.append((row, why))
    return out, held


class RecordingTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.out = Path(folder.name) / 'run/recipes/review.trim'
        (self.out / 'frames').mkdir(parents=True)
        (self.out / 'frames/1.png').write_bytes(PICTURE)
        self.ctx = types.SimpleNamespace(out=self.out, recipe=types.SimpleNamespace(interactions=('a', 'b'), checks=('c',)),
                                         frames=[Frame('saved', 'frames/0.png'), Frame('saved', 'frames/1.png')], blocked=self.blocked, red=False, broken=False)

    def blocked(self, why):
        raise RecipeBlocked(why)

    def test_what_was_shown_names_the_newest_picture_of_that_label(self):
        with proof.proves(self.ctx, ['a', 'c'], WORDS, 'saved'):
            pass
        self.assertEqual(proof.read(self.out), dict(shown=[dict(name=n, shown_by=WORDS, file='frames/1.png') for n in 'ac'], missed=[]))
        kept = self.out.parents[1] / 'kept'
        self.assertEqual(proof.for_row(self.out, False, kept), [dict(name=n, shown_by=WORDS, sha256=DIGEST) for n in 'ac'])
        self.assertEqual((kept / (DIGEST + '.png')).read_bytes(), PICTURE)

    def test_the_same_test_on_two_monitors_keeps_both_pictures(self):
        (self.out / 'frames/0.png').write_bytes(b'monitor 1')
        for name in ('frames/0.png', 'frames/1.png', 'frames/1.png'):
            with proof.proves(self.ctx, 'a', WORDS, name):
                pass
        self.assertEqual([p['file'] for p in proof.read(self.out)['shown']], ['frames/0.png', 'frames/1.png'])

    def test_only_the_test_that_said_no_has_missed(self):
        for error in (RecipeFailed('no'), Failed('no')):
            error.expected = True
            proof.forget(self.out)
            with self.assertRaises(type(error)), proof.proves(self.ctx, 'a', 'the outer test'), proof.proves(self.ctx, 'b', 'the inner test'):
                raise error
            self.assertEqual(proof.read(self.out), dict(shown=[], missed=[dict(name='b', shown_by='the inner test')]))

    def test_trouble_in_the_lab_is_no_answer(self):
        for error in (RecipeBlocked('no guest'), RecipeFailed('the driver broke'), OSError()):
            with self.assertRaises(type(error)), proof.proves(self.ctx, 'a', WORDS):
                raise error
        self.assertEqual(proof.read(self.out), dict(shown=[], missed=[]))

    def test_a_failure_counts_only_for_what_was_done_on_purpose(self):
        for red, broken, turn, older, name, counts in (
                (True, False, False, '', 'a', False), (True, True, False, '', 'a', True), (True, True, False, '', proof.MARKER, False),
                (True, True, True, '', proof.MARKER, True), (True, True, True, '', 'a', False),
                (False, False, False, '1', proof.MARKER, True), (False, False, False, '1', 'a', False)):
            proof.forget(self.out)
            self.ctx.red, self.ctx.broken, self.ctx.older_pictures = red, broken, self.ctx.recipe if turn else None
            error = RecipeFailed('no')
            error.expected = True
            with mock.patch.dict('os.environ', {proof.OLDER: older}), self.assertRaises(RecipeFailed), proof.proves(self.ctx, 'c', 'outer'), \
                    proof.proves(self.ctx, name, WORDS):
                raise error
            self.assertEqual(proof.read(self.out)['missed'], [dict(name=name, shown_by=WORDS)] * counts, (red, broken, turn, older, name))

    def test_one_test_cannot_prove_two_actions(self):
        for names in (['a', 'b'], ['a', proof.MARKER]):
            with self.assertRaisesRegex(RecipeBlocked, 'cannot prove several'), proof.proves(self.ctx, names, WORDS):
                pass

    def test_a_check_cannot_prove_what_it_does_not_promise(self):
        with self.assertRaisesRegex(RecipeBlocked, 'does not promise: other'), proof.proves(self.ctx, 'other', WORDS):
            pass

    def test_a_run_becomes_rows_with_its_proof(self):
        folder = self.out.parents[1]
        with proof.proves(self.ctx, 'a', WORDS, 'saved'):
            pass
        done = dict(recipe='review.trim', checks=[], reason='x', at='2026-12-22T04:00:00Z', code='x')
        (folder / 'run.json').write_text(json.dumps(dict(red=False, desktop='x', package='deb', mode='guest', tag='v1', commit='c')))
        (folder / 'results.json').write_text(json.dumps(dict(results=[
            dict(done, interactions=['a'], result='passed', evidence='review.trim'), dict(done, interactions=['a'], result='couldnt-run', evidence='review.trim')])))
        with lab():
            shown, couldnt = results.rows(folder)
            (self.out / 'frames/1.png').unlink()
            self.assertEqual(next(results.rows(folder))['proof'], [dict(name='a', shown_by=WORDS)])
        self.assertEqual((shown['proof'], shown['run']), ([dict(name='a', shown_by=WORDS, sha256=DIGEST)], 'run'))
        self.assertNotIn('proof', couldnt)

    def test_every_break_of_a_check_becomes_a_row_with_what_it_missed(self):
        folder = self.out.parents[1]
        folder.joinpath('run.json').write_text(json.dumps(dict(red=True, desktop='x', package='deb', mode='guest', tag='v1', commit='c')))
        breaks, error = [], RecipeFailed('gone')
        error.expected = True
        for name in ('some.check-red', 'some.check-red-2'):
            ctx = types.SimpleNamespace(check_out=folder / name, recipe=self.ctx.recipe, red=True, broken=True)
            with self.assertRaises(RecipeFailed), proof.proves(ctx, 'c', name):
                error.noted = False
                raise error
            breaks.append(dict(recipe='some.check', interactions=[], checks=['c'], reason='x', at='2026-12-22T04:00:00Z', result='failed', evidence=name))
        for last, missed in (('failed', ['some.check-red', 'some.check-red-2']), ('passed', [])):
            breaks[1]['result'] = last
            folder.joinpath('results.json').write_text(json.dumps(dict(results=[dict(breaks[1], breaks=breaks)])))
            with lab():
                self.assertEqual([row['proof'][0]['shown_by'] for row in results.rows(folder)], missed)


    def test_a_results_file_keeps_every_failure_that_missed_something_else(self):
        rows = [run()[1], run()[2], run()[1], dict(run()[1], proof=[dict(name=ACTION, shown_by='another test')])]
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(results, 'rows', return_value=rows):
            self.assertEqual(len(results.write(['one'], Path(folder) / '2026-12-22-x.json')), 3)
            rows += [dict(row, placement='guest') for row in rows]
            self.assertEqual(len(results.write(['one'], Path(folder) / '2026-12-22-x.json')), 6, 'a guest says nothing about a real computer')

    def test_a_later_pass_does_not_replace_a_failure_and_says_that_there_was_one(self):
        done = dict(recipe='review.trim', interactions=[ACTION], checks=[], reason='x')
        tries = [dict(done, result=result, at='2026-12-22T0%d:00:00Z' % at) for at, result in
                 enumerate(('failed', 'couldnt-run', 'failed', 'passed', 'couldnt-run', 'passed'), 1)]
        with tempfile.TemporaryDirectory() as folder, lab():
            folder = Path(folder)
            (folder / 'run.json').write_text(json.dumps(dict(red=False, desktop='kubuntu-kde-wayland', package='deb', mode='guest', tag=BUILD, commit='0a1b2c3d4e5f')))
            (folder / 'results.json').write_text(json.dumps(dict(results=tries)))
            rows = sorted(results.write([folder], folder / '2026-12-22-x.json'), key=lambda r: r['at'])
        self.assertEqual([(r['result'], r['at'][12], r.get('failedAt')) for r in rows],
                         [('failed', '1', None), ('failed', '3', None), ('passed', '6', [tries[0]['at'], tries[2]['at']])])


class ByHandTests(unittest.TestCase):
    """A check without proves() blocks, which a second agent signs from its two run folders."""

    @contextlib.contextmanager
    def runs(self, *agreements, proved='it is ready; the first is there; the second is there', missed=('the first is there',), frame=PICTURE, checks=(), note=proof.BROKE + '; it is ready', **change):
        """A pass and its failure on purpose; CHANGE: something of the failure alone."""
        with lab(*agreements) as folder:
            for name, red, said in (('pass', False, dict(proved=proved)), ('red', True, dict(reason='Expected: ' + (
                    '%d left out or broken in turn, each one missed: ' % len(missed) if len(missed) > 1 else '') + '; '.join(missed)))):
                out = folder / name / 'recipes' / 'review.trim'
                out.mkdir(parents=True)
                (out / 'saved.png').write_bytes(b'broken' if red else frame)
                (out / 'receipt.json').write_text(json.dumps(dict(interactions=[dict(said, note=note if red else None, frames=[dict(label='saved', path='saved.png')])])))
                own = change if red else {}
                done = dict(recipe='review.trim', interactions=[ACTION, OTHER], checks=[*checks], code=own.get('code', CODE), source=own.get('source', SOURCE), evidence='review.trim',
                            result='failed' if red else 'passed', reason=said.get('reason', proved), at='2026-12-22T04:0%d:00Z' % red)
                (folder / name / 'run.json').write_text(json.dumps(dict(dict(red=red, desktop='kubuntu-kde-wayland', package='appimage', mode='physical', tag=BUILD, commit='0a1b2c3d4e5f'),
                                                                        **{k: v for k, v in own.items() if k not in ('code', 'source')})))
                (folder / name / 'results.json').write_text(json.dumps(dict(results=[done])))
            yield folder

    def agree(self, folder, *more, tests=((ACTION, 'the first is there', 'saved'),), pictures=('--no-pictures',)):
        """What the command says no to, or None."""
        words = [w for test in tests for w in ('--test', *test)]
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as said:
            try:
                proven.main(['agree', str(folder / 'pass'), str(folder / 'red'), '--recipe', 'review.trim', '--by', 'x', '--tried', 'nothing found: y', *words, *pictures, *more])
            except SystemExit:
                return said.getvalue()

    def out(self, folder):
        return [row for row in signed([row for name in ('pass', 'red') for row in results.rows(folder / name)])[0] if row['result'] == 'passed']

    def test_the_pass_goes_out_with_the_signed_actions_only_and_says_what_it_shows(self):
        with self.runs() as folder:
            self.assertEqual(self.out(folder), [])
            self.assertIsNone(self.agree(folder, '--shows', 'Only the first.'))
            row, = self.out(folder)
            self.assertEqual((row['interactions'], row['shows'], row['proof']), ([ACTION], 'Only the first.', [dict(name=ACTION, shown_by='the first is there', sha256=DIGEST)]))
            entry, = proven.agreed()
            self.assertEqual((entry['run'], entry['missedBy'], entry['sha256'], entry['code']),
                             ('pass', {'the first is there': ['red', '2026-12-22T04:01:00Z']}, {'the first is there': DIGEST}, CODE))
            self.assertEqual(automated.malformed(proven.public(row)), [])
            self.assertEqual(self.agree(folder), None)
            self.assertEqual(len(proven.agreed()), 1, 'the second time replaces the first')

    def test_a_pass_does_not_go_out_without_the_sentence_that_it_was_signed_with(self):
        only, file = 'Only the first.', ((ACTION, 'the first is seen', 'saved'), (OTHER, 'the second is seen', 'saved'))
        with self.runs() as folder:
            # The words stand in what proves() noted, and not in the receipt of the run.
            for name, kind in (('pass', 'shown'), ('red', 'missed')):
                proof._file(folder / name / 'recipes/review.trim').write_text(json.dumps(
                    dict({'shown': [], 'missed': []}, **{kind: [dict(name=n, shown_by=w, file='saved.png') for n, w, _ in file]})))
            self.assertIsNone(self.agree(folder, '--shows', only, tests=file))
            self.assertEqual([(r['interactions'], r['shows']) for r in self.out(folder)], [([ACTION, OTHER], only)])
            # Signed twice, once without the sentence: the row takes the newest entry, and then it does not have it.
            entry, = proven.agreed()
            proven.AGREED.write_text(json.dumps([entry, dict({k: v for k, v in entry.items() if k != 'shows'}, at='2026-12-23T00:00:00Z')]))
            self.assertEqual(self.out(folder), [])
            row, *failure = [r for name in ('pass', 'red') for r in results.rows(folder / name)]
            self.assertEqual(len(signed([dict(row, shows=only), *failure])[0]), 2)
            self.assertEqual(signed([dict(row, shows='It shows it all.'), *failure])[0], [], 'an older sentence')

    def test_what_the_command_fills_in_by_itself_is_looked_at_for_private_text_too(self):
        with self.runs() as folder:
            (folder / 'red').rename(folder / 'red-on-k72')
            (folder / 'red').symlink_to(folder / 'red-on-k72')
            before = proven.AGREED.read_text()
            with mock.patch.object(results, 'rows', lambda path, *more, real=results.rows: real(Path(path).resolve(), *more)):
                self.assertIn('this file is public, so leave out: k72', self.agree(folder) or '')
            self.assertEqual(proven.AGREED.read_text(), before)

    def test_no_sentence_goes_out_with_a_link_that_gives_access(self):
        value, name = 'made' + 'up0' * 7, 'x-amz-%s'.replace('x', 'X').replace('a', 'A')     # put together here, for the secret scan
        old = 'AWSAccess' + 'KeyId', 'Signa' + 'ture'
        forms = {'the signature of an S3 link': name % 'Signature' + '=' + value, 'the credential of an S3 link': name % 'Credential' + '=' + value,
                 'the session token of an S3 link': name % 'Security-Token' + '=' + value,
                 'a signed S3 link of the older kind': '%s=%s&Expires=1&%s=%s' % (old[0], value, old[1], value),
                 'a Proton link with its key': 'https://drive.proton.me/urls/' + value + '#' + value,
                 'an Imgur delete link': 'https://imgur.com/delete/' + value, 'an Imgur delete key': 'delete' + 'hash=' + value}
        self.assertEqual(set(forms), set(link_keys.FORMS))
        escaped = lambda s: ''.join('\\u%04x' % ord(c) if c in '=&#-' else c for c in s)
        spellings = (str, str.lower, str.upper, lambda s: quote(s, safe=''), lambda s: quote(quote(s, safe=''), safe=''), escaped, html.escape,
                     lambda s: s.replace('=', '&#61;').replace('#', '&#x23;'), lambda s: json.dumps({'a': json.dumps({'b': s})}),
                     lambda s: json.dumps(json.dumps(dict(p.split('=') for p in s.split('&')))) if '=' in s else s)
        for kind, form in forms.items():
            for number, spelled in enumerate(spellings):
                self.assertIn(kind, link_keys.find('see ' + spelled(form) + ' here'), (kind, number))
            row = dict(run()[0], sentence='It opened ' + form)
            self.assertIn(kind, automated.private_text(row))
            with self.assertRaisesRegex(automated.ResultError, 'private text'):
                evidence_results.parse(document(row).encode())
            with self.runs(proved='it is ready; the first is there; it opened ' + form) as folder:
                refused = []
                self.assertEqual((results.write([folder / 'pass'], folder / 'out.json', refused), refused), ([], ['review.trim']))
            with self.runs() as folder:
                said = self.agree(folder, '--shows', 'Only ' + form)
                self.assertTrue('this file is public' in said and value not in said.lower(), kind)
        for hidden in ('delete' + '-hash: ' + value, 'delete' + r'hash\x3d' + value, name % 'Signature' + r'\x3D' + value):
            self.assertTrue(link_keys.find(hidden), hidden)
        for harmless in (*('{"delete' + 'hash": %s}' % word for word in ('false', 'null')), name % 'Signature', name % 'Signature' + '=[redacted]', name % 'Signature' + '=<value>', '"delete' + 'hash": "[redacted]"',
                         'https://drive.proton.me/urls/' + value, 'https://imgur.com/a/' + value, 'the signature = checked; the key is gone'):
            self.assertEqual(link_keys.find(harmless), [], harmless)
        self.assertEqual(link_keys.find((ROOT / 'tools/lab/surface_map/agreed.json').read_text(encoding='utf-8')), [])

    def test_a_check_of_the_release_list_claims_no_action_that_nobody_signed(self):
        key = next(r['key'] for r in automated.read('release/checks.json')['checks'] if r.get('on'))
        with self.runs(checks=[key], missed=('the first is there', 'the second is there')) as folder:
            self.assertIsNone(self.agree(folder, tests=((key, 'the first is there', 'saved'),)))
            row, = self.out(folder)
            self.assertEqual((row['key'], row['interactions'], proven.names_of(row, proven.required())), (key, [], [key]))

    def test_each_action_needs_its_own_words_in_the_pass_and_in_a_failure_of_the_same_kind(self):
        both = ((ACTION, 'the first is there', 'saved'), (OTHER, 'the second is there', 'saved'))
        for why, change, tests in (
                (None, dict(missed=('the first is there', 'the second is there')), both),
                ('no failure on purpose missed', {}, both),
                ('has no proof', dict(proved='it is ready'), both[:1]),
                ('has no proof', {}, ((ACTION, 'first is there', 'saved'),)),      # no beginning of a sentence
                ('has no proof', {}, ((ACTION, 'the first', 'saved'),)),      # it would fit nearly every test
                (None, dict(proved='closed; the end', missed=('closed (it is open)', 'the end')), ((ACTION, 'closed', 'saved'),)),      # short, but all of it
                ('one test for both', dict(missed=('the first is there',)), (both[0], (OTHER, 'the first is there', 'saved'))),
                ('has no proof', {}, ((ACTION, 'the first is th', 'saved'),)),      # the middle of a word
                ('has no proof', {}, ((ACTION, 'Expected', 'saved'),)), ('has no proof', dict(proved='1: the first is there'), both[:1]),
                ('is not kept', {}, ((ACTION, 'the first is there', 'another'),)),
                ('does not say that it shows', {}, (('no.such', 'the first is there', 'saved'),)),
                ('on purpose', dict(source=ELSE), both[:1]), ('on purpose', dict(source=dict(SOURCE, changed=True)), both[:1]),
                ('on purpose', dict(code='tools/lab/x.py@' + 'c' * 40), both[:1]),
                *(('no failure on purpose', change, both[:1]) for change in (dict(tag='v26.1223.1-nightly'), dict(package='deb'), dict(mode='guest'), dict(scale=125), dict(desktop='debian-kde-wayland')))):
            with self.subTest(why=why, change=change), self.runs(**change) as folder:
                said = self.agree(folder, tests=tests)
                self.assertTrue(said is None if why is None else why in (said or '').replace('\n', ' '), said)
                self.assertEqual(len(proven.agreed()), why is None, 'a refused entry is not written')

    def pictures(self, folder, *paths, noted=None, frame='after'):
        """Give the pass these pictures, all labelled FRAME, and the failure one of its own."""
        for name, own in (('pass', True), ('red', False)):
            out = folder / name / 'recipes/review.trim'
            receipt = json.loads((out / 'receipt.json').read_text())
            for path in paths:
                (out / path).parent.mkdir(parents=True, exist_ok=True)
                (out / path).write_bytes(path.encode() if own else b'broken')
            receipt['interactions'][0]['frames'] += [dict(label=frame, path=path) for path in paths]
            (out / 'receipt.json').write_text(json.dumps(receipt))
            if noted:
                proof._file(out).write_text(json.dumps(dict(shown=[], missed=[]) | {'shown' if own else 'missed': [dict(name=ACTION, shown_by='the first is there', file=noted)]}))

    def test_a_label_of_several_different_pictures_is_refused_and_a_path_is_not(self):
        sha = lambda text: hashlib.sha256(text.encode()).hexdigest()
        with self.runs() as folder:
            self.pictures(folder, 'frames/02-after.png', 'frames/03-after.png')
            said = ' '.join(self.agree(folder, tests=((ACTION, 'the first is there', 'after'),)).split())
            self.assertIn("the label 'after' has several different pictures, so name the path of the right one: frames/02-after.png, frames/03-after.png", said)
            self.assertEqual(proven.agreed(), [])
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the first is there', 'frames/02-after.png'),)))
            self.assertEqual(self.out(folder)[0]['proof'][0]['sha256'], sha('frames/02-after.png'))
            (folder / 'agreed.json').write_text(json.dumps([dict(entry, files={'the first is there': 'after'}) for entry in proven.agreed()]))
            self.assertEqual(self.out(folder), [], 'nor does an entry from before count')
            for name in 'pass', 'red':
                (folder / name / 'recipes/review.trim/frames/02-after.png').write_bytes((folder / name / 'recipes/review.trim/frames/03-after.png').read_bytes())
            self.assertEqual(len(self.out(folder)), 1, 'one picture kept twice says one thing')

    def test_no_path_leads_out_of_the_folder_of_the_check(self):
        with self.runs() as folder:
            for path in '../review.trim/saved.png', '../../run.json', str(folder / 'pass/run.json'), 'frames/../saved.png':
                self.assertIn('leads out of the folder', ' '.join(self.agree(folder, tests=((ACTION, 'the first is there', path),)).split()))
            for name in 'pass', 'red':
                beside = folder / name / 'recipes/review.trim-compared'
                beside.mkdir()
                (beside / '00.png').write_bytes(name.encode())
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the first is there', 'compared/00.png'),)))
            entry, = proven.agreed()
            for file in 'compared/00.png', '../review.trim-compared/00.png':      # the second is how entries from before name it
                proven.AGREED.write_text(json.dumps([dict(entry, files={'the first is there': file})]))
                passed, failure = [row for name in ('pass', 'red') for row in results.rows(folder / name)]
                self.assertEqual([r['proof'][0]['sha256'] for r in (passed, failure)], [hashlib.sha256(name).hexdigest() for name in (b'pass', b'red')], 'each its own')
            for file in '../review.play-compared/00.png', '../review.trim-compared/../00.png':
                self.assertIn('leads out of the folder', ' '.join(self.agree(folder, tests=((ACTION, 'the first is there', file),)).split()))

    def test_no_link_leads_out_of_the_folder_of_the_check(self):
        with self.runs() as folder:
            out = folder / 'pass/recipes/review.trim'
            (folder / 'elsewhere.png').write_bytes(b'of another run')
            (out / 'link.png').symlink_to(folder / 'elsewhere.png')
            (out / 'inside.png').symlink_to(out / 'saved.png')
            beside = out.with_name('review.trim-compared')
            beside.mkdir()
            (beside / '00.png').symlink_to(folder / 'elsewhere.png')
            for path in 'link.png', 'compared/00.png':
                self.assertIn('leads out of the folder', ' '.join(self.agree(folder, tests=((ACTION, 'the first is there', path),)).split()))
            self.assertIsNone(proof.signed_file(out, [dict(label='a', path='link.png'), dict(label='a', path='saved.png')], 'a')[0])
            self.assertEqual(proof.signed_file(out, [], 'inside.png'), ('inside.png', None))

    def test_a_folder_without_a_receipt_is_refused_and_not_an_error(self):
        with self.runs() as folder:
            self.pictures(folder, 'one.png', noted='one.png')
            for name in 'pass', 'red':
                (folder / name / 'recipes/review.trim/receipt.json').unlink()
            self.assertIsNotNone(self.agree(folder, tests=((ACTION, 'the second is there', 'one.png'),)))

    def test_the_signed_file_counts_in_every_run_and_nothing_takes_its_place(self):
        """The check notes one.png, which is the same in the pass and in the failure; the reader names two.png."""
        sha = lambda text: hashlib.sha256(text.encode()).hexdigest()
        with self.runs() as folder:
            self.pictures(folder, 'one.png', 'two.png', noted='one.png')
            for name in 'pass', 'red':
                (folder / name / 'recipes/review.trim/one.png').write_bytes(b'the same')
            self.assertIn('the same in its failure on purpose', ' '.join(self.agree(folder, tests=((ACTION, 'the first is there', 'one.png'),)).split()))
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the first is there', 'two.png'),)))
            self.assertEqual([p['sha256'] for p in self.out(folder)[0]['proof']], [sha('two.png')])
            entry, = proven.agreed()
            proven.AGREED.write_text(json.dumps([dict(entry, run='another')]))
            self.assertEqual([p['sha256'] for p in self.out(folder)[0]['proof']], [sha('two.png')], 'also in a run that nobody has opened')
            for file in 'gone.png', '../two.png':
                proven.AGREED.write_text(json.dumps([dict(entry, files={'the first is there': file})]))
                self.assertEqual(self.out(folder), [], 'the one that the check noted does not take the place of ' + file)
            # An entry for less, whose tests this pass has too, does not bring the other file back.
            more = dict(entry, tests={ACTION: ['the first is there'], OTHER: ['the fourth is there']}, files={'the first is there': 'two.png', 'the fourth is there': 'two.png'})
            proven.AGREED.write_text(json.dumps([more]))
            passed, failure = [row for name in ('pass', 'red') for row in results.rows(folder / name)]
            self.assertEqual([[p['sha256'] for p in r['proof']] for r in (passed, failure)], [[sha('two.png')], [hashlib.sha256(b'broken').hexdigest()]])

    def note(self, folder, **noted):
        """What the pass and the failure each noted in a proves() block: words that the driver's receipt does not have."""
        for name, (half, test) in noted.items():
            proof._file(folder / name / 'recipes/review.trim').write_text(json.dumps(dict(shown=[], missed=[]) | {half: [dict(name=test, shown_by='the third is there')]}))

    def test_words_that_the_check_noted_itself_can_be_signed(self):
        with self.runs() as folder:
            self.assertIsNotNone(self.agree(folder, tests=((ACTION, 'the third is there', 'saved'),)))
            self.note(folder, **{'pass': ('shown', ACTION), 'red': ('missed', ACTION)})
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the third is there', 'saved'),)))
            self.assertEqual(self.out(folder)[0]['proof'], [dict(name=ACTION, shown_by='the third is there', sha256=DIGEST)])

    def test_words_noted_by_the_other_half_or_for_another_test_cannot_be_signed(self):
        good = {'pass': ('shown', ACTION), 'red': ('missed', ACTION)}
        with self.runs() as folder:
            self.note(folder, **good)
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the third is there', 'saved'),)))
            for change in {'pass': ('missed', ACTION)}, {'pass': ('shown', OTHER)}, {'red': ('shown', ACTION)}, {'red': ('missed', OTHER)}:
                with self.subTest(change=change):
                    self.note(folder, **(good | change))
                    self.assertIsNotNone(self.agree(folder, tests=((ACTION, 'the third is there', 'saved'),)))
                    self.assertEqual(self.out(folder), [], 'nor for the entry that is there already')

    def test_a_file_that_is_the_same_in_the_failure_proves_nothing(self):
        with self.runs() as folder:
            (folder / 'red/recipes/review.trim/saved.png').write_bytes(PICTURE)
            self.assertIn('the same in its failure on purpose', ' '.join(self.agree(folder).split()))
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the first is there', 'receipt.json'),)))
            passed, failure = [row for name in ('pass', 'red') for row in results.rows(folder / name)]
            older = dict(failure, proof=[dict(p, sha256=passed['proof'][0]['sha256']) for p in failure['proof']])
            self.assertEqual(len(signed([passed, older, failure])[0]), 3, 'one of the failures left another file')
            self.assertEqual(signed([passed, older])[0], [])
            for change in dict(source=dict(failure['source'], changed=True)), dict(result='couldnt-run'):
                self.assertEqual([r for r in signed([passed, older, dict(failure, **change)])[0] if r['result'] == 'passed'], [], 'a failure that does not count saves no pass')

    def test_every_miss_of_a_check_that_tells_them_at_its_end_counts_and_nothing_else(self):
        for joint in '; and: ', '; and: timeout: ':
            with self.subTest(joint=joint), self.runs(missed=('the first is there' + joint + 'the second is there: 2 of 3',)) as folder:
                self.assertIsNone(self.agree(folder, tests=((ACTION, 'the first is there', 'saved'), (OTHER, 'the second is there', 'saved'))))
        for said in 'the first is there; and: this shows that the second is there', 'the first is there, and: the second is there':
            with self.subTest(said=said), self.runs(missed=(said,)) as folder:
                self.assertIn('no failure on purpose missed ' + OTHER, ' '.join(self.agree(folder, tests=((OTHER, 'the second is there', 'saved'),)).split()))

    def test_a_failure_before_anything_was_broken_counts_for_nothing(self):
        self.assertIn("self.note('%s')" % proof.BROKE, (ROOT / 'tools/lab/surface_driver/context.py').read_text(), 'the driver writes this note')
        with self.runs() as folder:
            self.assertIsNone(self.agree(folder))
            entries = proven.agreed()
        for note in None, 'it is ready':
            with self.subTest(note=note), self.runs(note=note) as folder:
                self.assertIn('no failure on purpose missed ' + ACTION, ' '.join(self.agree(folder).split()))
            with self.subTest(note=note, signed=True), self.runs(*entries, note=note) as folder:
                self.assertEqual(self.out(folder), [], 'nor for an entry that is there already')

    def test_a_new_picture_needs_its_reason_and_the_test_that_refused_an_older_one(self):
        with self.runs(missed=('the first is there', 'the words are those of this run')) as folder:
            self.assertIn('nothing shows that its picture is new', self.agree(folder, pictures=()))
        with self.runs(proved='the first is there; the words are those of this run', missed=('the first is there', 'the words are those of this run')) as folder:
            self.assertIsNone(self.agree(folder, '--new', 'Every run has other words.', 'the words are those of this run', pictures=()))
            self.assertEqual((proven.agreed()[0]['new'], len(self.out(folder))), ('Every run has other words.', 1))
        with self.runs() as folder:
            self.assertIsNone(self.agree(folder, '--new', 'The first is another in every run.', 'the first is there', pictures=()), 'one test may see both')

    def missed_in(self, recipe, reason, *words, note=proof.BROKE, red=True, **receipt):
        """Which of WORDS, each signed for an action, a run of RECIPE counts for."""
        with tempfile.TemporaryDirectory() as out:
            (Path(out) / 'receipt.json').write_text(json.dumps(dict(interactions=[dict(dict(reason=reason, note=note), **receipt)])))
            entry, parts = proof.by_hand(out, red, [dict(tests={ACTION: [*words]}, files=dict.fromkeys(words, 'saved'))], recipe)
            return [p['shown_by'] for p in parts]

    def test_a_scrolling_check_that_breaks_things_in_turn_counts_only_once_it_has_told_what_it_missed(self):
        words, told = 'the saved picture is right', 'Expected: 2 broken in turn, each one missed: state is done (it is ready); the saved picture is right: 3 rows missing'
        early = 'Expected: the saved picture is right: 3 rows missing'       # with the note, but nothing was broken yet
        self.assertEqual(self.missed_in('scroll.by_itself', told, words), [words])
        for said in early, 'Expected: 0 broken in turn, each one missed: ' + words, 'Expected: state is done; and: 2 broken in turn, each one missed: ' + words:
            with self.subTest(said=said):
                self.assertEqual(self.missed_in('scroll.by_itself', said, words), [])
        self.assertEqual(self.missed_in('scroll.a_new_one', early, words), [], 'one that nobody has put on the list')
        self.assertEqual(self.missed_in('scroll.memory', early, words), [words], 'its one break comes before the note')
        self.assertEqual(self.missed_in('review.trim', early, words), [words])

    def test_the_list_of_scrolling_checks_with_one_break_is_that_of_the_code(self):
        automated.recipes()
        breaks = {r.name: r.red.__name__ for r in REGISTRY if r.name.startswith('scroll.') and r.red}
        self.assertLessEqual(proof.SCROLLS_WITH_ONE_BREAK, set(breaks))
        self.assertEqual({name for name, red in breaks.items() if red != 'in_turn'} - proof.SCROLLS_WITH_ONE_BREAK, {'scroll.no_notices'}, 'this one tells its misses too')
        self.assertFalse({name for name, red in breaks.items() if red == 'in_turn'} & proof.SCROLLS_WITH_ONE_BREAK)

    def test_the_words_between_two_misses_are_no_miss(self):
        said = 'Expected: the first is there; and: timeout: the second is there'
        self.assertEqual(self.missed_in('review.trim', said, 'the first is there', 'the second is there'), ['the first is there', 'the second is there'])
        for words, reason in (('and', said), ('timeout', said), ('and: timeout', said), ('timeout: the second is there', said),
                              ('the second is there', 'Expected: the first is there; timeout: the second is there')):
            with self.subTest(words=words, reason=reason):
                self.assertEqual(self.missed_in('review.trim', reason, words), [])
        proved = 'the first is there; and: the second is there'
        self.assertEqual(self.missed_in('review.trim', '', 'the second is there', red=False, proved=proved), [], 'a pass has no such joint')

    def refused_elsewhere(self, folder, said='the file was written during this capture', result='failed', source=SOURCE, words='the file was written during this capture', same='Both use written_now.', note=proof.BROKE):
        """Sign with the failure of another check, review.play, in which an older picture was refused: what the command says no to, or None."""
        shutil.copytree(folder / 'red', folder / 'other')
        run = json.loads((folder / 'other/results.json').read_text())
        run['results'][0].update(recipe='review.play', result=result, source=source, code=recipe_version('review.play'))
        (folder / 'other/results.json').write_text(json.dumps(run))
        (folder / 'other/recipes/review.trim/receipt.json').write_text(json.dumps(dict(interactions=[dict(reason='Expected: ' + said, note=note)])))
        return self.agree(folder, '--new', 'Its file is from this capture.', words, '--refused-by', 'review.play', str(folder / 'other'), same, pictures=())

    def test_another_check_s_failure_may_have_refused_the_older_picture(self):
        both = 'the first is there; the file was written during this capture'
        with self.runs(proved=both) as folder:
            self.assertIn('no failure on purpose missed marker', self.agree(folder, '--new', 'x', 'the file was written during this capture', pictures=()))
            self.assertIsNone(self.refused_elsewhere(folder))
            entry, = proven.agreed()
            self.assertEqual(entry['refusedBy'], dict(recipe='review.play', run='other', at='2026-12-22T04:01:00Z', commit=SOURCE['commit'],
                                                      words='the file was written during this capture', same='Both use written_now.'))
            self.assertEqual(entry['missedBy']['the file was written during this capture'], ['other', '2026-12-22T04:01:00Z'])
            self.assertEqual(len(self.out(folder)), 1)
            (folder / 'voided.json').write_text(json.dumps([dict(check='review.play', before='2026-12-23T00:00:00Z', commit='c', reason='it was wrong')]))
            self.assertEqual(self.out(folder), [], 'the check that refused it was wrong itself')
        for why, change, more in (
                ('has no proof', {}, {}),       # the pass itself does not say it
                ('no failure on purpose of review.play', dict(proved=both), dict(said='something else')),
                ('no failure on purpose of review.play', dict(proved=both), dict(result='couldnt-run')),
                ('no failure on purpose of review.play', dict(proved=both), dict(note=None)),       # before anything was broken
                ('no failure on purpose of review.play', dict(proved=both), dict(note='it is ready')),
                ('no failure on purpose of review.play', dict(proved=both), dict(source=ELSE)),
                ('no failure on purpose of review.play', dict(proved=both), dict(source=dict(SOURCE, changed=True))),
                ('which function both checks use', dict(proved=both), dict(same=' ')),
                ('no failure on purpose missed ' + ACTION, dict(proved=both, missed=('something else',)), {})):      # only the picture's age comes from elsewhere
            with self.subTest(why=why, more=more), self.runs(**change) as folder:
                self.assertIn(why, ' '.join((self.refused_elsewhere(folder, **more) or '').split()))
                self.assertEqual(proven.agreed(), [])

    def test_a_refusal_by_another_check_counts_for_one_commit(self):
        both = 'the first is there; the file was written during this capture'
        with self.runs(proved=both) as folder:
            self.assertIsNone(self.refused_elsewhere(folder))
            entries = proven.agreed()
        with self.runs(*entries, proved=both) as folder:
            for name in ('pass', 'red'):
                path = folder / name / 'results.json'
                path.write_text(path.read_text().replace(SOURCE['commit'], ELSE['commit']))
            self.assertEqual(self.out(folder), [], 'the function may be another one there')
            entry, = entries        # and nor does it where the action has the same test
            (folder / 'agreed.json').write_text(json.dumps([dict(entry, tests={ACTION: ['the first is there'], proof.MARKER: ['the first is there']})]))
            self.assertEqual(self.out(folder), [])
            (folder / 'agreed.json').write_text(json.dumps(entries))
            self.assertIsNone(self.refused_elsewhere(folder, source=ELSE))
            self.assertEqual(([e['refusedBy']['commit'] for e in proven.agreed()], len(self.out(folder))), ([SOURCE['commit'], ELSE['commit']], 1), 'the earlier entry stays')

    def test_it_counts_for_later_runs_of_the_same_version_with_the_same_words(self):
        with self.runs() as folder:
            self.agree(folder)
            entries = proven.agreed()
        for count, change in ((1, dict(frame=b'another picture')), (0, dict(proved='the first is not there')), (0, dict(missed=('something else',)))):
            with self.subTest(change=change), self.runs(*entries, **change) as folder:
                self.assertEqual(len(self.out(folder)), count)
        with self.runs(dict(entries[0], code='tools/lab/x.py@' + 'c' * 40)) as folder:
            self.assertEqual(self.out(folder), [], 'another version of the check')

    def test_an_entry_can_be_signed_again_for_less_or_in_other_words(self):
        with self.runs(missed=('the first is there', 'the second is there')) as folder:
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the first is there', 'saved'), (OTHER, 'the second is there', 'saved'))))
            self.assertIsNone(self.agree(folder))
            self.assertEqual(self.out(folder)[0]['interactions'], [ACTION])
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the second is there', 'saved'),)))
            self.assertEqual(self.out(folder)[0]['proof'][0]['shown_by'], 'the second is there')

    def test_an_action_that_the_release_list_adds_is_signed_like_any_other(self):
        rule = next(r for r in automated.read('release/checks.json')['checks'] if r.get('on') and not {ACTION, OTHER} & set(r['on']))
        key, action = rule['key'], rule['on'][0]
        first, second = (key, 'the first is there', 'saved'), (action, 'the second is there', 'saved')
        with self.runs(checks=[key]) as folder:
            self.assertIn('no failure on purpose missed ' + action, ' '.join(self.agree(folder, tests=(first, second)).split()))
            self.assertIn('names no check and no action', ' '.join(self.agree(folder, '--new', 'x', 'the first is there', tests=(), pictures=()).split()))
        with self.runs(checks=[key], missed=('the first is there', 'the second is there')) as folder:
            self.assertIsNone(self.agree(folder, tests=(first, second)))
            self.assertEqual([(r.get('key'), r['interactions']) for r in self.out(folder)], [(key, [action])])
            self.assertIsNone(self.agree(folder, tests=(second,)))
            row, = self.out(folder)
            self.assertEqual((row.get('key'), row['interactions'], automated.malformed(proven.public(row))), (None, [action], []))

    def test_what_judges_a_recording_needs_more_than_the_word_that_it_looks_at_no_picture(self):
        with self.runs(proved='the mp4 h264 file: every frame is right', missed=('the mp4 h264 file: 59 frames from a cut',)) as folder:
            for words in 'the mp4 h264 file:', 'the mp4 h264 file':
                self.assertIn('nothing shows that its picture is new', ' '.join(self.agree(folder, tests=((ACTION, words, 'saved'),)).split()))

    def test_a_test_that_looks_at_no_picture_keeps_its_words(self):
        with self.runs() as folder:
            self.assertIsNone(self.agree(folder, tests=((ACTION, 'the first is there', '-'),)))
            self.assertEqual(proven.agreed()[0]['sha256']['the first is there'], hashlib.sha256((folder / 'pass/recipes/review.trim/receipt.json').read_bytes()).hexdigest())


class GateTests(unittest.TestCase):
    def lacks(self, rows, *agreements):
        with lab(*agreements):
            return [why for _, why in proven.sift(rows)[1]]

    def unsigned(self, rows, *agreements):
        with lab(*agreements):
            return [why for _, why in signed(rows)[1]]

    def test_a_plain_pass_counts_and_is_shown_and_a_voided_or_undated_one_is_not(self):
        passed = {k: v for k, v in run()[0].items() if k != 'proof'}
        wrong = dict(check='review.trim', before='2026-12-22T06:00:00Z', commit='c' * 40, reason='it read the old picture')
        undated = [{k: v for k, v in passed.items() if k != 'source'}, {k: v for k, v in passed.items() if k != 'code'}, dict(passed, source=dict(SOURCE, changed=True))]
        for row, voided, counts in ((passed, [], True), (passed, [wrong], False), *((row, [], False) for row in undated)):
            with self.subTest(row=row, voided=voided):
                with lab() as folder:
                    (folder / 'voided.json').write_text(json.dumps(voided))
                    self.assertEqual(len(proven.sift([row])[0]), counts, 'published')
                shown, = self.page([row], voided=voided)
                data = surface_map.build_page_data(automated.read('model.json'), None, '.', rows=[shown])
                item = next(i for i in data['interactions'] if i['id'] == ACTION)
                self.assertEqual((shown['result'], data['counts']['passed'], item['functional']), ('passed', 1, 'passed') if counts else ('no-proof', 0, 'untested'))

    def test_a_plain_file_has_the_newest_pass_and_none_of_the_words_of_the_run(self):
        row = {k: v for k, v in run(run='20261222T040000Z-x', sentence='the words of the run')[0].items() if k != 'proof'}
        later = dict(row, at='2026-12-22T06:00:00Z')
        failed, stuck = dict(row, result='failed', at='2026-12-22T05:00:00Z'), dict(row, result='couldnt-run', at='2026-12-22T07:00:00Z', sentence='firefox is not installed on this desktop')
        title = plain.titles()[ACTION]
        with lab() as folder:
            fell = lambda one: ('failed', one['at'], title)
            for rows, wanted in (([row, failed, later, stuck], [fell(failed), ('passed', later['at'], title)]), ([row, failed], [('passed', row['at'], title), ('failed', failed['at'], title)]),
                                 ([stuck], [('couldnt-run', stuck['at'], plain.reason('chrome is not installed'))]),
                                 ([dict(row, source=dict(SOURCE, changed=True)), dict(row, result='failed', red=True), dict(row, build='test-3111'), dict(row, build='v26.1222.9030-pr3222')], []),
                                 ([row, dict(failed, issue=7), later], [fell(failed), ('passed', later['at'], title)]),
                                 ([row, dict(failed, source=dict(SOURCE, changed=True))], [('passed', row['at'], title), fell(failed)]),
                                 ([row, failed, dict(later, build='v26.1223.1-nightly')], [('passed', row['at'], title), fell(failed), ('passed', later['at'], title)]),
                                 ([row, dict(later, build='v26.1223.1-nightly')], [('passed', row['at'], title), ('passed', later['at'], title)])):
                found, private = plain.plain(rows)
                self.assertEqual(([(r['result'], r['at'], r['sentence']) for r in found], private), (wanted, []))
            self.assertEqual([r['sentence'] for r in plain.plain([dict(row, interactions=['destinations.add-credentials'])])[0]], ['The check passed.'], 'its title has a word that stops the file')
            told = dict(failed, run='20261222-k72', shows='the words of the run', proof=[{'name': ACTION, 'shown_by': 'its words', 'sha256': 'd' * 64}])
            found, = plain.plain([told])[0]
            self.assertFalse({'run', 'shows', 'proof'} & set(found), 'what the run says and shows stays here')
            with self.assertRaisesRegex(automated.ResultError, 'a failure is never left out'):
                plain.plain([dict(told, desktop='k72')])
            output = folder / 'plain.json'
            for rows, says in (([], 1), ([dict(row, at='2099-01-01T00:00:00Z')], 'ResultError')):      # nothing at all, and a file that would be refused
                with mock.patch.object(results, 'rows', lambda *_: rows), contextlib.redirect_stdout(io.StringIO()):
                    try:
                        said = plain.main([str(folder), '--output', str(output)])
                    except automated.ResultError as error:
                        said = type(error).__name__
                self.assertEqual((said, output.exists()), (says, False))

    def test_a_log_that_could_not_be_read_is_not_told_as_a_reset(self):
        for kwin, answer, told in (((7, 1.0), dict(returncode=0, stdout='1798000000.1 a kwin_wayland[7]: x', stderr=''), True), ((7, 1.0), dict(returncode=-9, stdout='', stderr=''), False)):
            with mock.patch.object(suite.guard, 'kwin_started', return_value=kwin), mock.patch.object(suite.guard.subprocess, 'run', return_value=mock.Mock(**answer)):
                try:
                    words = suite.guard.graphics_reset()
                except suite.CouldntRun as error:
                    words = str(error)
            self.assertIn('graphics chip', words)
            self.assertEqual('was reset' in plain.reason(words), told, words)
            self.assertEqual(plain.reason(words) == plain.OTHER, not told, words)

    def test_a_proven_pass_goes_out_with_its_failures(self):
        self.assertEqual(self.unsigned(run(), LOOK), [])

    def test_whatever_is_missing_keeps_it_here(self):
        passed, own, older = run()
        less = lambda row, **change: {k: v for k, v in dict(row, **change).items() if v is not None}
        for why, rows, agreements in (
                ('it has no proof', [less(passed, proof=None), own, older], [LOOK]),
                ('does not say which commit', [less(passed, source=None), own, older], [LOOK]),
                ('did not run from a clean copy', [dict(passed, source=dict(SOURCE, changed=True)), own, older], [LOOK]),
                ('does not say which commit', [less(passed, code=None), own, older], [LOOK]),
                ('ran from another commit', [passed, dict(own, source=ELSE), older], [LOOK]),
                ('ran from another commit', [passed, own, dict(older, source=ELSE)], [LOOK]),
                ('no test of its own for scroll.sticky', [dict(r, key='scroll.sticky') for r in run()], [dict(LOOK, tests={ACTION: [WORDS], 'scroll.sticky': []})]),
                ('nothing shows that its picture is new', [dict(passed, proof=passed['proof'][:1]), own, older], [LOOK]),
                ('no failure on purpose missed ' + ACTION, [passed, older], [LOOK]),
                ('no failure on purpose missed marker', [passed, own], [LOOK]),
                ('no failure on purpose missed ' + ACTION, [passed, dict(own, proof=[dict(own['proof'][0], shown_by='another test')]), older], [LOOK]),
                ('is not kept', [dict(passed, proof=[dict(passed['proof'][0], sha256='0' * 64), passed['proof'][1]]), own, older], [LOOK]),
                ('is not kept', [dict(passed, proof=[own['proof'][0], passed['proof'][1]]), own, older], [LOOK]),
                ('no second agent', run(), []), ('no second agent', run(), [dict(LOOK, tests={'another': [WORDS]})]),
                ('no second agent', run(), [dict(LOOK, tried='looks fine')]), ('no second agent', run(), [dict(LOOK, tests={ACTION: ['other words']})]),
                ('no second agent', run(), [dict(LOOK, tests={ACTION: [WORDS, 'one more test']})]), ('no second agent', run(), [dict(LOOK, scale=125)]),
                ('no second agent', run(), [dict(LOOK, desktop='mint-cinnamon-x11')]), ('no second agent', run(), [dict(LOOK, package='deb')]),
                ('no second agent', run(), [dict(LOOK, placement='guest')])):
            self.assertIn(why, self.unsigned(rows, *agreements)[0])

    def test_every_picture_of_a_test_must_be_kept_not_only_the_last(self):
        passed, *failures = run()
        passed['proof'].insert(0, dict(passed['proof'][0], sha256='0' * 64))
        with lab(LOOK):
            self.assertEqual(signed([passed, *failures])[1][0][1], 'the file that shows %s is not kept' % ACTION)

    def test_a_failure_from_anywhere_else_proves_nothing(self):
        passed, own, older = run()
        for change in (dict(recipe='review.play'), dict(code='tools/lab/x.py@' + '0' * 40), dict(code=recipe_version('tray.x')), dict(source=ELSE), dict(source=dict(SOURCE, changed=True)), dict(build='v26.1222.9031-nightly'),
                       dict(desktop='mint-cinnamon-x11'), dict(package='deb'), dict(scale=125), dict(placement='guest'), dict(result='passed')):
            self.assertIn('on purpose', self.unsigned([passed, dict(own, **change), older], LOOK)[0], change)

    def test_what_the_page_would_add_by_itself_needs_proof_too(self):
        rule = next(r for r in automated.read('release/checks.json')['checks'] if r.get('on'))
        rows = [{k: v for k, v in dict(r, key=rule['key'], proof=[dict(p, name=rule['key']) if p['name'] == ACTION else p for p in r['proof']]).items()
                 if k != 'interactions'} for r in run()]
        self.assertIn('no test of its own for ' + rule['on'][0], self.unsigned(rows, dict(LOOK, tests={n: [WORDS] for n in (rule['key'], *rule['on'])}))[0])
        self.assertEqual(self.unsigned([dict(r, interactions=[]) for r in rows], dict(LOOK, tests={rule['key']: [WORDS]})), [])

    def test_a_check_without_pictures_needs_no_marker(self):
        passed, own, _ = run()
        rows = [dict(passed, proof=passed['proof'][:1]), own]
        self.assertEqual(self.unsigned(rows, dict(LOOK, pictures=False)), [])
        self.assertEqual(len(self.unsigned(rows, LOOK)), 2)
        for other in (dict(LOOK, pictures=False, tests={'another': [WORDS]}), dict(LOOK, pictures=False, tried='looks fine')):
            self.assertEqual(self.unsigned(rows, LOOK, other)[0], 'nothing shows that its picture is new', 'an agreement that is none')

    def test_the_marker_shares_the_test_of_an_action_only_where_somebody_signed_that_by_hand(self):
        rows = [dict(r, proof=[dict(p, shown_by=WORDS) for p in r['proof']]) for r in run()]
        look = dict(LOOK, tests={ACTION: [WORDS], proof.MARKER: [WORDS]})
        self.assertIn('one test for both', self.unsigned(rows, look)[0])
        self.assertEqual(self.unsigned(rows, dict(look, files={WORDS: 'saved'}, code=CODE, new='Every run has other words.')), [])

    def test_the_marker_shares_no_test_with_the_check_itself_and_is_the_one_that_was_signed(self):
        key = 'scroll.sticky'
        rows = [dict(r, key=key, interactions=[], proof=[dict(p, name=key if p['name'] == ACTION else p['name'], shown_by=WORDS) for p in r['proof']]) for r in run()]
        self.assertIn('one test for both scroll.sticky and marker', self.unsigned(rows, dict(LOOK, tests={key: [WORDS]}))[0])
        self.assertIn('no second agent', self.unsigned(run(), dict(LOOK, tests={ACTION: [WORDS], proof.MARKER: ['another test']}))[0])

    def test_a_failure_that_missed_nothing_of_the_pass_stays_here(self):
        idle = dict(run()[1], proof=[dict(name=ACTION, shown_by='another test')])
        self.assertEqual(self.lacks([*run(), idle, dict(idle, proof=[])], LOOK), ['it missed no test of a proven pass'] * 2)

    def test_two_actions_with_the_same_words_are_not_proven(self):
        rows = [dict(r, interactions=[ACTION, 'another'], proof=[*r['proof'], *(dict(p, name='another') for p in r['proof'] if p['name'] == ACTION)])
                for r in run()]
        self.assertIn('one test for both', self.unsigned(rows, dict(LOOK, tests={ACTION: [WORDS], 'another': [WORDS]}))[0])

    def test_the_page_shows_apart_what_may_not_be_published(self):
        model = automated.read('model.json')
        proven_ = run(code=automated.now(CODE.partition('@')[0]))
        with lab(LOOK) as folder, contextlib.redirect_stderr(io.StringIO()) as said, contextlib.redirect_stdout(said):
            (folder / 'kept' / (DIGEST + '.png')).unlink()      # the page doesn't have these files
            old = {k: v for k, v in dict(proven_[0], recipe='review.play').items() if k not in ('proof', 'source')}
            newer = {**old, 'recipe': 'review.trim', 'at': '2026-12-22T05:00:00Z'}    # it doesn't take the place of the proven pass
            unseen = dict(old, result='failed', issue=8)
            real = dict(old, result='failed', issue=7, recipe='review.save')
            (folder / 'agreed.json').write_text(json.dumps([LOOK, dict(FAULT, recipe='review.save')]))
            (folder / 'a.json').write_text(document(*proven_, old, newer, dict(unseen, desktop='mint-cinnamon-x11'), real,
                                                    dict(old, recipe='review.x', result='failed', red=True)))
            apart = [dict(old, result='no-proof', was='passed'), dict(unseen, desktop='mint-cinnamon-x11', result='no-proof', was='failed')]
            (folder / 'source.json').write_text(json.dumps(dict(commit='a' * 40, files=['a.json'])))
            shown, _, open_ = evidence_results.load(folder, model)
            self.assertEqual([(f['recipe'], f['issue'], f['desktop']) for f in open_], [('review.play', 8, 'mint-cinnamon-x11')])
            self.assertEqual(shown, [*proven_, real, apart[0], dict(newer, result='no-proof', was='passed'), apart[1]])
            rows, again = surface_map.load_runs([folder / 'a.json'], model)
            self.assertEqual((len(rows), again), (7, open_))
        self.assertEqual(said.getvalue().count('4 results are not shown, such as review.play'), 2)

    def test_a_confirmed_failure_stays_red_only_on_the_builds_and_for_the_actions_of_its_issue(self):
        failed = {k: v for k, v in run()[0].items() if k != 'proof'} | dict(result='failed', issue=7)
        repaired = dict(FAULT, fixed=8, builds=[failed['build']])

        def page(entry, row):
            with lab(entry), contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                return [(r['result'], r.get('was'), r.get('fixed'), r['interactions']) for r in evidence_results.set_apart([row])]
        self.assertEqual(page(FAULT, failed), [('failed', None, None, [ACTION])])
        self.assertEqual(page(repaired, failed), [('failed', None, 8, [ACTION])])
        self.assertEqual(page(repaired, dict(failed, build='v26.1230.1-nightly')), [('no-proof', 'failed', None, [ACTION])], 'it is back: a new look')
        self.assertEqual(page(repaired, dict(failed, issue=9)), [('no-proof', 'failed', None, [ACTION])])
        both = dict(failed, interactions=[ACTION, OTHER])
        self.assertEqual(page(dict(repaired, names=[ACTION]), both), [('failed', None, 8, [ACTION]), ('no-proof', 'failed', None, [OTHER])])
        for entry, row, goes in ((repaired, failed, True), (repaired, dict(failed, build='v26.1230.1-nightly'), False), (dict(repaired, names=[ACTION]), both, False)):
            self.assertEqual(len(proven.sift([row], proven.ELSEWHERE, [entry])[0]), goes)

    def page(self, rows, *agreements, facts=(), now=NOW, voided=(), claims=None):
        with lab(*agreements) as folder, contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            (folder / 'voided.json').write_text(json.dumps(voided))
            with mock.patch.object(automated, 'claims', (lambda: claims) if claims else automated.claims):
                return automated.load([], automated.read('model.json'), evidence_results.current(evidence_results.set_apart(rows), facts, now))

    def newest(self, *rows, agreements=(LOOK,), **more):
        found = automated.newest(self.page([*run(), *rows], *agreements, **more), lambda r: r['recipe']).get('review.trim')
        return found and (found['result'], found['build'], found.get('newerFailure', {}).get('build'))

    def test_a_pass_stays_when_the_code_changes_and_ends_by_age(self):
        self.assertEqual(self.newest(), ('passed', BUILD, None))
        matching = run(code=automated.now(CODE.partition('@')[0]))
        with mock.patch.object(automated, 'now', lambda path: path + '@' + 'c' * 40):
            row, *_ = self.page(matching, LOOK)
            self.assertEqual((row['result'], row['olderCheck']), ('passed', True), 'the page only says it')
        self.assertNotIn('olderCheck', self.page(matching, LOOK)[0])
        at = dt.datetime(2026, 12, 22, 4, tzinfo=dt.timezone.utc)
        self.assertEqual(self.newest(now=at + dt.timedelta(days=14)), ('passed', BUILD, None))
        self.assertEqual(self.page(run(), LOOK, now=at + dt.timedelta(days=14, seconds=1)), [], 'nor do its failures stay')
        failed = {k: v for k, v in run()[0].items() if k != 'proof'} | dict(result='failed', issue=7)
        self.assertEqual([r['result'] for r in self.page([failed], FAULT, now=at + dt.timedelta(days=99))], ['failed'], 'a fault does not go away by itself')
        self.assertEqual(self.page([dict(failed, build='v26.1221.1-nightly'), *run()], LOOK, FAULT, now=at + dt.timedelta(days=99)), [], 'nor come back')

    def test_an_unexplained_failure_takes_the_pass_out_of_the_numbers_until_somebody_explains_it(self):
        later = dict(PLACE, build='v26.1223.1-nightly', at='2026-12-23T04:00:00Z')
        ours = dict(recipe='review.trim', desktop=PLACE['desktop'], build=later['build'], at=later['at'], ours='the test clicked too early', by='x')
        self.assertEqual(self.newest(facts=[later]), ('no-proof', BUILD, later['build']))
        row, *_ = self.page(run(), LOOK, facts=[later])
        self.assertEqual((row['was'], row['newerFailure']), ('passed', dict(at=later['at'], build=later['build'])))
        self.assertEqual(self.newest(facts=[later], agreements=(LOOK, ours)), ('passed', BUILD, None), 'it was ours: the pass is back')
        for change in (dict(at='2026-12-23T04:00:01Z'), dict(at='2026-12-23T03:59:59Z'), dict(build='v26.1223.2-nightly'), dict(desktop='mint-cinnamon-x11'), dict(recipe='review.play')):
            entry = dict(ours, **change) if 'at' not in change else ours
            self.assertEqual(self.newest(facts=[dict(later, **change) if 'at' in change else later], agreements=(LOOK, entry))[0], 'no-proof', change)
        for change in (dict(recipe='review.play'), dict(desktop='mint-cinnamon-x11'), dict(package='deb'), dict(scale=125), dict(placement='guest'),
                       dict(build='v26.1222.999-nightly')):
            self.assertEqual(self.newest(facts=[dict(later, **change)]), ('passed', BUILD, None), change)
        for at, wanted in ((later['at'], ('no-proof', BUILD, BUILD)), ('2026-12-22T03:00:00Z', ('passed', BUILD, None))):
            self.assertEqual(self.newest(facts=[dict(later, build=BUILD, at=at)]), wanted, 'on one build the newest result counts')
        again = run(build='v26.1224.1-nightly', at='2026-12-24T04:00:00Z')
        self.assertEqual(self.newest(*again, facts=[later]), ('passed', 'v26.1224.1-nightly', None))
        bare = {k: v for k, v in run()[0].items() if k != 'proof'}
        self.assertEqual(self.newest(dict(bare, at='2026-12-24T04:00:00Z'), facts=[later]), ('no-proof', BUILD, later['build']), 'a pass on an older build changes nothing')
        self.assertEqual(self.newest(dict(bare, result='failed', at=later['at'], build=later['build'])), ('no-proof', BUILD, later['build']), 'one that was published whole')
        self.assertEqual(self.newest(dict(bare, result='failed', at=later['at'], build=later['build'], issue=7), facts=[later], agreements=(LOOK, FAULT))[0], 'failed')
        # A repair that doesn't hold is said beside the fault. The fault is back too: no pass that counts has ended it.
        old = dict(bare, result='failed', issue=7, at='2026-12-21T04:00:00Z', build='v26.1221.1-nightly')
        self.assertEqual(self.newest(old, agreements=(LOOK, FAULT))[0], 'passed')
        self.assertEqual([(r['result'], r['newerFailure']['build']) for r in self.page([old], FAULT, facts=[later])], [('failed', later['build'])])
        self.assertEqual(sorted(r['result'] for r in self.page([old, *run()], LOOK, FAULT, facts=[later]) if not r.get('red')), ['failed', 'no-proof'])
        # Somebody has confirmed since that the known failure is put.gd's: it isn't in doubt any more.
        self.assertNotIn('newerFailure', self.page([dict(old, **{k: later[k] for k in ('at', 'build')})], FAULT, facts=[later])[0])

    def test_a_failure_is_open_until_somebody_explains_or_confirms_exactly_that_one_or_a_later_pass_ends_it(self):
        """The list is worked out from the record alone, so nothing that stands beside a failure can hide it."""
        def build(n):
            return 'v26.1222.%d-nightly' % n

        def failure(n, hour, **more):
            return dict(PLACE, build=build(n), at='2026-12-22T%s:00Z' % hour, **more)

        def confirmed(n, hour, **more):
            bare = {k: v for k, v in run()[0].items() if k != 'proof'}
            return dict(bare, result='failed', issue=7, build=build(n), at='2026-12-22T%s:00Z' % hour, **more)

        def passed(n, hour, **more):
            return run(build=build(n), at='2026-12-22T%s:00Z' % hour, **more)
        ours = dict(recipe='review.trim', desktop=PLACE['desktop'], build=build(9030), at='2026-12-22T09:00:00Z', ours='the test clicked too early', by='x')
        both, narrow = {'review.trim': {ACTION, OTHER}}, dict(FAULT, names=[ACTION])
        one, two = failure(9030, '10:00'), failure(9031, '11:00')
        cases = {
            'alone': ([], [one], (), [(one, [ACTION])]),
            'beside a pass of an older build': (passed(9020, '09:00'), [one], (), [(one, [ACTION])]),
            'beside a pass of an older build that ran later': (passed(9020, '12:00'), [one], (), [(one, [ACTION])]),
            'beside a pass of its own build that ran later': (passed(9030, '12:00'), [one], (), []),
            'beside a newer pass': (passed(9031, '12:00'), [one], (), []),
            'beside a newer pass in another place': (passed(9031, '12:00', placement='guest'), [one], (), [(one, [ACTION])]),
            'beside a newer build\'s pass that ran before': (passed(9031, '09:00'), [one], (), [(one, [ACTION])]),
            'beside a newer pass for one of two actions': (passed(9031, '12:00'), [one], (both,), [(one, [OTHER])]),
            'beside an older confirmed one': ([confirmed(9020, '09:00')], [one], (), [(one, [ACTION])]),
            'beside an older confirmed one that ran later': ([confirmed(9020, '12:00')], [one], (), [(one, [ACTION])]),
            'beside an older one that ran later, and a pass': (passed(9020, '09:00'), [one, failure(9025, '11:00')], (), [(one, [ACTION]), (failure(9025, '11:00'), [ACTION])]),
            'beside one of ours on its build': ([], [failure(9030, '09:00'), one], (ours,), [(one, [ACTION])]),
            'beside one of ours that was published whole': ([{k: v for k, v in confirmed(9030, '09:00').items() if k != 'issue'}], [one], (ours,), [(one, [ACTION])]),
            'ours': ([], [failure(9030, '09:00')], (ours,), []),
            'confirmed': ([confirmed(9030, '10:00')], [one], (), []),
            'confirmed for one of two actions': ([confirmed(9030, '10:00', interactions=[ACTION, OTHER])], [], (both, narrow), []),
            'confirmed for one of two, and repaired': ([confirmed(9030, '10:00', interactions=[ACTION, OTHER]), *passed(9031, '12:00')], [], (both, narrow), []),
            'after one that is confirmed for one of two': ([confirmed(9030, '10:00', interactions=[ACTION, OTHER])], [two], (both, narrow), [(two, [ACTION, OTHER])]),
            'two': ([], [one, two], (), [(one, [ACTION]), (two, [ACTION])]),
            'two, the first of them followed by a pass': (passed(9031, '10:30'), [one, two], (), [(two, [ACTION])]),
            'with an issue that nobody has confirmed': ([confirmed(9030, '10:00', interactions=[ACTION]) | dict(issue=9)], [], (), [(dict(one, issue=9), [ACTION])])}
        for name, (rows, facts, more, wanted) in cases.items():
            claims = next((m for m in more if 'review.trim' in m), {'review.trim': {ACTION}})
            fault = narrow if narrow in more else FAULT
            looks = [LOOK, dict(LOOK, placement='guest'), fault, *(m for m in more if 'ours' in m)]
            with self.subTest(name), lab(*looks), contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()), \
                    mock.patch.object(automated, 'claims', lambda: claims):
                apart = evidence_results.set_apart(rows)
                self.assertEqual(sum(r['result'] == 'passed' for r in apart), sum(r['result'] == 'passed' for r in rows), 'every pass is a proven one')
                found = evidence_results.open_failures(apart, facts)
                self.assertCountEqual(found, [dict(f, interactions=sorted(names)) for f, names in wanted])

    def test_a_failure_of_one_part_of_a_check_ends_with_a_later_pass_of_that_part(self):
        """tray.idle and tray.context_menu show one action each of the check start.tray."""
        place = dict(PLACE, recipe='tray.idle')
        failed = dict(place, build='v26.1222.9030-nightly', at='2026-12-22T10:00:00Z')
        passes = [{**place, 'key': 'start.tray', 'recipe': recipe, 'interactions': [action], 'result': 'passed',
                   'build': 'v26.1222.9031-nightly', 'at': '2026-12-22T12:00:00Z'}
                  for recipe, action in (('tray.idle', 'tray.icon-idle'), ('tray.context_menu', 'tray.context-menu'))]
        self.assertEqual([f['interactions'] for f in evidence_results.open_failures(passes[1:], [failed])], [['start.tray', 'tray.icon-idle']])
        self.assertEqual(evidence_results.open_failures(passes, [failed]), [])

    def test_a_fault_stays_red_on_its_build_and_ends_with_a_pass_on_a_newer_one(self):
        failed = {k: v for k, v in run()[0].items() if k != 'proof'} | dict(result='failed', issue=7, build='v26.1222.9000-nightly')

        def shown(*rows, fault=FAULT, **change):
            return sorted((r['result'], r['interactions']) for r in self.page(
                [dict(failed, **change), *rows], dict(LOOK, tests={ACTION: [WORDS], OTHER: ['another test']}), dict(LOOK, placement='guest'), fault) if not r.get('red'))
        red, green = ('failed', [ACTION]), ('passed', [ACTION])
        self.assertEqual(shown(), [red])
        for at in ('2026-12-20T04:00:00Z', '2026-12-23T04:00:00Z'):       # whichever ran first
            self.assertEqual(shown(*run(at=at)), [green])
            self.assertEqual(shown(*run(at=at), build=BUILD), [red], 'a bug that shows only sometimes is a bug')
            self.assertEqual(shown(*run(at=at), build='v26.1223.1-nightly'), [red])
        self.assertEqual(shown(*run(), dict(failed, build=BUILD)), [red, red], 'that pass ends nothing')
        self.assertEqual(shown(*run(placement='guest')), [red, green], 'a guest says nothing about a real computer')
        both = [dict(r, interactions=[ACTION, OTHER]) for r in run()]
        more = [dict(name=OTHER, shown_by='another test', sha256=DIGEST), dict(name=OTHER, shown_by='another test')]
        both = [dict(both[0], proof=both[0]['proof'] + more[:1]), dict(both[1], proof=both[1]['proof'] + more[1:]), both[2]]
        self.assertEqual(shown(*both, build=BUILD), [red, ('passed', [OTHER])], 'the fault is not about the other action')
        self.assertEqual([r['result'] for r in self.page([failed], LOOK)], ['no-proof'], 'no fault of put.gd after all')

    def test_a_fault_of_an_action_that_its_check_no_longer_shows_needs_a_repair_or_another_check(self):
        failed = {k: v for k, v in run()[0].items() if k != 'proof'} | dict(result='failed', issue=7, build='v26.1222.9000-nightly', interactions=[ACTION, OTHER])
        fixed, play = dict(FAULT, fixed=8), dict(LOOK, recipe='review.play', tests={OTHER: ['another test']})
        other = [dict(r, recipe='review.play', interactions=[OTHER], proof=[dict(p, name=OTHER, shown_by='another test') for p in r['proof'] if p['name'] == ACTION]
                      + [p for p in r['proof'] if p['name'] == proof.MARKER]) for r in run()]

        def shown(*rows, fault=FAULT, claimed=(ACTION,), **change):
            return sorted((r['result'], r['interactions']) for r in self.page([dict(failed, **change), *rows], LOOK, dict(play, tests=dict(LOOK['tests'], **play['tests'])), fault,
                                                                              claims={'review.trim': set(claimed), 'review.play': {OTHER}}) if not r.get('red'))
        green, red, both = ('passed', [ACTION]), ('failed', [OTHER]), ('failed', [ACTION, OTHER])
        self.assertEqual(shown(*run()), [red, green], 'nobody has repaired it, and nothing shows that it works')
        self.assertEqual(shown(*run(), fault=fixed), [green])
        self.assertEqual(shown(*run(), *other), [green, ('passed', [OTHER])], 'another check shows that it works')
        self.assertEqual(shown(*other), [('failed', [ACTION]), ('passed', [OTHER])])
        self.assertEqual(shown(*run(), fault=fixed, claimed=(ACTION, OTHER)), [red, green], 'a run of it may still prove that one')
        self.assertEqual(shown(fault=fixed), [both], 'no pass, no end')
        narrow = dict(fixed, names=[OTHER])
        self.assertIn(red, shown(*run(), *other, fault=narrow, build=BUILD), 'nor on the same build')
        self.assertNotIn(red, shown(*run(), fault=narrow))
        self.assertEqual(shown(*run(), fault=fixed, desktop='mint-cinnamon-x11'), [both, green], 'nor in another place')
        self.assertEqual(shown(*other, desktop='mint-cinnamon-x11'), [both, ('passed', [OTHER])])

    def test_a_check_that_was_wrong_loses_the_passes_from_before_its_repair(self):
        wrong = dict(check='review.trim', before='2026-12-22T06:00:00Z', commit='c' * 40, reason='it read the old picture')
        row, = self.page(run(), LOOK, voided=[wrong])
        self.assertEqual((row['result'], row['was'], row['voided']), ('no-proof', 'passed', wrong['reason']))
        self.assertEqual(self.page(run(), LOOK, voided=[dict(wrong, check='review.play')])[0]['result'], 'passed')
        self.assertEqual(self.page(run(), LOOK, voided=[dict(wrong, before=run()[0]['at'])])[0]['result'], 'passed')
        new = dict(LOOK, at='2026-12-22T07:00:00Z')
        for row_at, look, result in (('07:00', LOOK, 'passed'), ('07:00', new, 'passed'), ('05:00', new, 'no-proof')):
            self.assertEqual(self.page(run(at='2026-12-22T%s:00Z' % row_at), look, voided=[wrong])[0]['result'], result, (row_at, look['at']))
        with lab(LOOK) as folder:
            (folder / 'voided.json').write_text(json.dumps([wrong]))
            self.assertIn('its check was wrong then: it read the old picture', proven.sift(run())[1][0][1], 'nor is it published')

    def test_a_pass_ends_with_its_check_and_with_the_action_that_the_check_claims(self):
        self.assertEqual(self.page(run(), LOOK, claims={'review.play': {ACTION}}), [])
        self.assertEqual(self.page(run(), LOOK, claims={'review.trim': {OTHER}}), [])
        both = [dict(r, interactions=[ACTION, OTHER], proof=[*r['proof'], *(dict(p, name=OTHER, shown_by='b') for p in r['proof'] if p['name'] == ACTION)]) for r in run()]
        look = dict(LOOK, tests={ACTION: [WORDS], OTHER: ['b']})
        for claimed in ({ACTION, OTHER}, {OTHER}):
            self.assertEqual([set(r['interactions']) for r in self.page(both, look, claims={'review.trim': claimed}) if not r.get('red')], [claimed])
        both = [dict(r, key='scroll.sticky', interactions=[ACTION], proof=[dict(p, name='scroll.sticky') if p['name'] == OTHER else p for p in r['proof']]) for r in both]
        row, = [r for r in self.page(both, dict(LOOK, tests={ACTION: [WORDS], 'scroll.sticky': ['b']}), claims={'review.trim': {ACTION}}) if not r.get('red')]
        self.assertEqual((row['result'], row.get('key'), row['interactions']), ('passed', None, [ACTION]), 'it is no longer that check')

    def test_the_build_names_every_pass_that_this_version_of_the_code_does_not_show(self):
        for claims, said in (({'review.play': {ACTION}}, True), ({'review.trim': {OTHER}}, True), ({'review.trim': {ACTION}}, False)):
            with mock.patch.object(evidence_results, 'warn') as warned:
                self.page(run(), LOOK, claims=claims)
            self.assertEqual('1 passes are not shown, or not in full, because their check or action is not in this version of the code: review.trim on %s (%s)' % (
                PLACE['desktop'], ACTION) in [call.args[0] for call in warned.call_args_list], said, claims)

    def test_an_action_that_the_release_list_adds_later_does_not_turn_green_nor_end_the_pass(self):
        rule = next(r for r in automated.read('release/checks.json')['checks'] if r.get('on'))
        rows = [{k: v for k, v in dict(r, key=rule['key'], proof=[dict(p, name=rule['key']) if p['name'] == ACTION else p for p in r['proof']]).items()
                 if k != 'interactions'} for r in run()]
        with mock.patch.object(automated, 'join', lambda rows, _: rows):
            row, = [r for r in self.page(rows, dict(LOOK, tests={rule['key']: [WORDS]})) if not r.get('red')]
        self.assertEqual((row['result'], row['interactions']), ('passed', []))

    def test_what_a_check_claims_is_read_from_the_code(self):
        from tools.lab.map_suite import guest
        guest.choose('*', '', '')
        claims, always = automated.claims(), proven.required()
        self.assertEqual({name: claims[name] for name in guest.CHECKS if name.startswith(('update.', 'nixos.', 'package'))},
                         {name: {name, *check.interactions, *always.get(name, [])} for name, check in guest.CHECKS.items() if name.startswith(('update.', 'nixos.', 'package'))})
        self.assertTrue(guest.CHECKS and set(guest.CHECKS) <= set(claims))
        self.assertIn('history.search', claims['history.search'])
        self.assertIn('update.feeds-agree', claims)

    def test_a_confirmed_failure_of_a_check_without_a_version_stays_red_and_says_so_and_a_pass_does_not_go_out(self):
        bare = {k: v for k, v in run()[0].items() if k not in ('proof', 'code', 'source')}
        failed = dict(bare, result='failed', issue=7)

        def shown(row, *agreements):
            return [(r['result'], r.get('unrecorded')) for r in self.page([row], *agreements)]
        self.assertEqual(shown(failed, FAULT), [('failed', True)])
        self.assertEqual(shown(dict(failed, code=CODE), FAULT), [('failed', None)])
        self.assertEqual(shown(failed), [('no-proof', None)], 'nobody confirmed it')
        self.assertEqual(shown({k: v for k, v in failed.items() if k != 'issue'}, FAULT), [('no-proof', None)], 'it names no issue')
        self.assertEqual(shown(bare, LOOK, FAULT), [('no-proof', None)])
        self.assertEqual(self.lacks([bare, dict(failed, build='v26.1222.9000-nightly')], LOOK, FAULT), ['it does not say which commit of ours it ran from, so it has to run again'], 'only the pass is held back')
        # The part of a check that failed names its version, and the other part doesn't.
        file, names = 'tools/lab/surface_driver/recipes/hyprland.py', ('hyprland.record_window', 'hyprland.record_region')
        parts = [dict(bare, key='hypr.record', recipe=name) for name in names]
        parts[0].update(result='failed', issue=7, code=automated.now(file))
        rows = self.page(parts, dict(FAULT, recipe=names[0]))
        self.assertEqual([r.get('unrecorded') for r in rows if r['result'] == 'failed'], [None, None], 'the part, and the check')

    def test_the_issue_of_one_action_leaves_the_check_and_its_other_actions_open(self):
        rule = next(r for r in automated.read('release/checks.json')['checks'] if len(r.get('on', ())) > 1)
        first, *rest = rule['on']
        row = {k: v for k, v in run()[0].items() if k not in ('proof', 'interactions')} | dict(result='failed', issue=7, key=rule['key'])
        with mock.patch.object(automated, 'join', lambda rows, _: rows):
            for names, red, bare in (([first], (None, [first]), (rule['key'], rest)), ([rule['key'], *rule['on']], (rule['key'], rule['on']), None),
                                     ([rule['key'], first], (rule['key'], [first]), (None, rest)), (['another'], None, (rule['key'], rule['on']))):
                found = {r['result']: r for r in self.page([row], dict(FAULT, names=names))}
                for state, wanted in (('failed', red), ('no-proof', bare)):
                    self.assertEqual(state in found and (found[state].get('key'), found[state]['interactions']), wanted or False, (names, state))
                self.assertFalse(red and bare and 'issue' in found['no-proof'], names)

    def test_every_result_kept_in_this_repository_may_be_shown(self):
        files = [json.loads(path.read_text()) for path in (surface_map.HERE / 'coverage').glob('[0-9]*.json')]
        self.assertEqual(proven.sift([row for f in files if automated.is_automated(f) for row in f['checks']], proven.ELSEWHERE)[1], [])

    def test_no_more_automated_results_come_in_the_old_form(self):
        """Its rows have no room for a proof, so the page can't tell a proven pass from another. Those of October are known."""
        for path in (surface_map.HERE / 'coverage').glob('[0-9]*.json'):
            if not path.name.startswith('2026-10-30-surface-driver-'):
                self.assertEqual([e for e in json.loads(path.read_text()).get('entries', []) if e.get('recipe')], [], path.name)

    def test_a_failure_needs_a_fault_that_somebody_confirmed(self):
        failed = dict(run()[0], result='failed', issue=7)
        self.assertEqual(self.lacks([failed], FAULT), [])
        for row, agreement in ((failed, LOOK), (dict(failed, issue=8), FAULT), ({k: v for k, v in failed.items() if k != 'issue'}, FAULT)):
            self.assertIn('nobody has confirmed', self.lacks([row], agreement)[0])

    def test_the_evidence_repository_is_not_reached_around_it(self):
        with lab(LOOK) as folder:
            record = folder / 'record'
            record.mkdir()
            (record / 'a.json').write_text(document(*map(proven.public, run())))
            self.assertEqual(len(evidence_results.check_record(record)['a.json']), 3)
            for rows, why in (([proven.public(dict(run()[0], source=dict(SOURCE, changed=True)))], 'may not be published'), ([dict(r, run='x') for r in run()], 'only for our own list')):
                (record / 'a.json').write_text(document(*rows))
                with self.assertRaisesRegex(automated.ResultError, why):
                    evidence_results.check_record(record)

    def test_publishing_by_hand_leaves_the_rest_on_the_list_and_says_so(self):
        sent, held = [], dict(run(recipe='review.play')[0], run='20261222T040000Z-x', source=dict(SOURCE, changed=True))

        def publish(command, **_):
            sent.extend(json.loads((Path(command[3]) / 'a.json').read_text())['checks'])
            return subprocess.CompletedProcess(command, 0)
        with lab(LOOK) as folder, mock.patch.object(evidence_results.subprocess, 'run', publish), contextlib.redirect_stdout(io.StringIO()) as said:
            (folder / 'a.json').write_text(document(*(dict(r, run='x') for r in run()), held))
            self.assertEqual(evidence_results.publish([folder / 'a.json'], redraw=False), 0)
            listed, = json.loads((folder / 'kept/held.json').read_text())
        self.assertEqual(sent, [proven.public(r) for r in run()])
        self.assertEqual((listed['run'], listed['proof'][0]['sha256'], 'clean copy' in listed['why']), (held['run'], DIGEST, True))
        self.assertIn('1 results are held back: 1 passed, 0 failed', said.getvalue())

    def test_a_later_failure_on_the_same_build_keeps_the_earlier_passes_here_and_is_remembered(self):
        failed = dict({k: v for k, v in run()[0].items() if k not in ('proof', 'failedAt')}, result='failed', at='2026-12-22T05:00:00Z')
        ours = dict(PLACE, build=BUILD, at=failed['at'], ours='the lab', by='x')
        with lab(LOOK) as folder:
            out, held = proven.sift([*run(), failed])
            self.assertEqual((out, len(held)), ([], 4))
            self.assertIn('failed on this build afterwards', held[0][1])
            self.assertEqual(len(proven.sift([*run(), dict(failed, at='2026-12-22T03:00:00Z')])[0]), 3, 'it has passed since')
            self.assertEqual(len(proven.sift([*run(), dict(failed, issue=7)], None, [LOOK, FAULT])[0]), 1, 'a confirmed fault goes out alone')
            self.assertEqual(len(proven.sift([*run(), failed], None, [LOOK, ours])[0]), 3, 'it was ours')
            self.assertEqual(len(proven.sift([*run(), dict(failed, build='v26.1222.999-nightly')])[0]), 3)
            self.assertEqual(proven.sift(run(), beside=[failed])[0], [])
            proven.hold(proven.sift([failed])[1])
            self.assertEqual(proven.sift(run())[0], [], 'the next batch knows it from the list')
            proven.hold(proven.sift(run())[1])
            self.assertEqual(sum(map(proven.failed, json.loads((folder / 'kept/held.json').read_text()))), 1, 'and the one after it')
            (folder / 'agreed.json').write_text(json.dumps([LOOK, ours]))
            self.assertEqual(len(proven.sift(run())[0]), 3)
            proven.hold([])
            self.assertEqual(json.loads((folder / 'kept/held.json').read_text()), [])

    def test_a_published_failure_holds_back_nothing_more_and_a_dry_run_changes_no_list(self):
        failed = dict({k: v for k, v in run()[0].items() if k not in ('proof', 'failedAt')}, result='failed', issue=7, at='2026-12-22T05:00:00Z')
        with lab(LOOK) as folder:
            proven.hold(proven.sift([failed])[1], dry_run=True)
            self.assertEqual((len(proven.sift(run())[0]), (folder / 'kept/held.json').exists()), (3, False))
            proven.hold(proven.sift([failed])[1])
            proven.published(run())
            self.assertEqual(proven.sift(run())[0], [])
            (folder / 'agreed.json').write_text(json.dumps([LOOK, FAULT]))
            (folder / 'a.json').write_text(document(failed))
            for code, dry_run, out in (1, False, 0), (0, True, 0), (0, False, 3):      # only once it is really out there
                with mock.patch.object(evidence_results.subprocess, 'run', lambda c, **_: subprocess.CompletedProcess(c, code)), contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(evidence_results.publish([folder / 'a.json'], dry_run=dry_run, redraw=False), code)
                self.assertEqual(len(proven.sift(run())[0]), out, (code, dry_run))
            proven.hold([])
            self.assertEqual(len(proven.sift(run())[0]), 3, 'the page weighs it')
            self.assertIsNone(proven.left_out([dict(run()[0], failedAt=[failed['at']])]), 'the list still knows it')
            self.assertIn('failed in the same run', proven.left_out([dict(run()[0], recipe='review.cut', failedAt=[run()[0]['at']])]), 'in the same second it counts against the pass')

    def test_a_fault_of_one_action_leaves_the_others_as_they_are(self):
        other = dict(run()[0], interactions=[ACTION, OTHER], build='v26.1221.1-nightly', proof=[*run()[0]['proof'], dict(name=OTHER, shown_by='another test', sha256=DIGEST)])
        both = dict({k: v for k, v in other.items() if k not in ('proof', 'failedAt')}, result='failed', issue=7, build=BUILD, at='2026-12-22T06:00:00Z')
        confirmed, rest = dict(both, interactions=[ACTION]), dict(both, interactions=[OTHER], result='no-proof', was='failed')
        with lab(LOOK, dict(FAULT, names=[ACTION])):
            passed = [r for r in evidence_results.current([other, confirmed, rest], now=NOW) if 'proof' in r]
        self.assertEqual([(r['result'], r['interactions']) for r in passed], [('passed', [OTHER])])

    def test_a_failed_part_of_a_check_turns_only_its_own_actions_red(self):
        parts = [dict(PLACE, recipe=name, key='start.tray', interactions=[action], result=result, build=BUILD, at='2026-12-22T04:00:00Z', sentence='x')
                 for name, action, result in (('tray.idle', 'tray.icon-idle', 'failed'), ('tray.context_menu', 'tray.context-menu', 'passed'))]
        not_run = {k: v for k, v in dict(parts[1], result='couldnt-run').items() if k != 'interactions'}
        for other in parts[1], not_run:
            whole = next(r for r in automated.join([parts[0], other], {'start.tray': ['tray.idle', 'tray.context_menu']}) if r.get('key'))
            self.assertEqual((whole['result'], whole.get('interactions')), ('failed', ['tray.icon-idle']))

    def test_a_pass_of_a_check_that_was_wrong_runs_again_on_the_same_build(self):
        passed = dict(run()[0], at='2026-12-22T04:00:00Z')
        ask = lambda: rounds.wanted({'review.trim': {}}, [passed], passed['desktop'], BUILD)[0]
        with lab(LOOK) as folder:
            self.assertEqual(ask(), [])
            (folder / 'voided.json').write_text(json.dumps([dict(check='review.trim', before='2026-12-22T05:00:00Z', commit='c', reason='it was wrong')]))
            self.assertEqual([name for name, _ in ask()], ['review.trim'])

    def test_a_confirmed_failure_goes_out_for_the_actions_of_its_issue(self):
        sent, failed = [], dict({k: v for k, v in run()[0].items() if k != 'proof'}, result='failed', issue=7, interactions=[ACTION, OTHER])

        def publish(command, **_):
            sent.append(json.loads((Path(command[3]) / 'a.json').read_text()))
            return subprocess.CompletedProcess(command, 0)
        for names, red, open_ in (([ACTION], [[ACTION]], False), ([ACTION, OTHER], [[ACTION, OTHER]], False), (['another'], [], True)):
            with lab(dict(FAULT, names=names)) as folder, mock.patch.object(evidence_results.subprocess, 'run', publish), contextlib.redirect_stdout(io.StringIO()):
                (folder / 'a.json').write_text(document(failed))
                self.assertEqual(evidence_results.publish([folder / 'a.json'], redraw=False), 0)
                self.assertEqual(([r['interactions'] for r in sent[-1]['checks']], 'unexplained' in sent[-1]), (red, open_), names)
                if len(names) == 1:
                    (folder / 'record').mkdir()
                    (folder / 'record/a.json').write_text(document(proven.public(failed)))
                    with self.assertRaisesRegex(automated.ResultError, 'its issue is not about'):
                        evidence_results.check_record(folder / 'record')      # evidence.py asks again, and narrows nothing

    def test_a_failure_on_a_newer_build_outweighs_a_later_pass_of_another_check_for_the_same_key(self):
        key, day = 'start.tray', '2026-12-2%d'
        row = dict(PLACE, key=key, interactions=[ACTION], commit='0a1b2c3d4e5f', sentence='x')
        failed = dict(row, result='failed', issue=7, build='v26.1223.1-nightly', at=day % 3 + 'T04:00:00Z')
        passed = dict(row, recipe='review.play', result='passed', build=BUILD, at=day % 3 + 'T05:00:00Z')
        for change, wanted in ((dict(), 'failed'), (dict(build=failed['build']), 'failed'), (dict(build='v26.1224.1-nightly'), 'passed'),
                               (dict(build='v26.1224.1-nightly', at=day % 3 + 'T03:00:00Z'), 'passed'), (dict(at=day % 3 + 'T03:00:00Z'), 'failed')):
            rows = sorted([failed, dict(passed, **change)], key=lambda r: r['at'])
            shown, = automated.newest(rows, lambda r: r['key']).values()
            self.assertEqual(shown['result'], wanted, change)
        tried = dict(passed, result='couldnt-run', build='v26.1224.1-nightly', at=day % 4 + 'T05:00:00Z')
        shown, = automated.newest([failed, tried], lambda r: r['key']).values()
        self.assertEqual((shown['result'], shown['lastTry']['at']), ('failed', tried['at']))

    def test_a_batch_with_a_pass_that_the_page_would_not_show_is_refused(self):
        sent = []
        with lab(LOOK) as folder, contextlib.redirect_stdout(io.StringIO()), mock.patch.object(
                evidence_results.subprocess, 'run', lambda c, **_: sent.append(c) or subprocess.CompletedProcess(c, 0)):
            (folder / 'a.json').write_text(document(*run()))
            for claims in ({'review.play': {ACTION}}, {'review.trim': {OTHER}}):
                for dry_run in (True, False):
                    with mock.patch.object(automated, 'claims', lambda: claims), self.assertRaisesRegex(automated.ResultError, r'would not show 1 .*: review\.trim on .*%s' % ACTION):
                        evidence_results.publish([folder / 'a.json'], dry_run=dry_run, redraw=False)
            self.assertEqual(sent, [])
            self.assertEqual(evidence_results.publish([folder / 'a.json'], redraw=False), 0)

    def test_a_batch_without_a_later_failure_of_the_same_run_is_refused(self):
        passed, *red = run()
        failed = dict({k: v for k, v in passed.items() if k not in ('proof', 'failedAt')}, result='failed', at='2026-12-22T05:00:00Z')
        passed['failedAt'] = [failed['at']]
        ours = dict(PLACE, build=BUILD, at=failed['at'], ours='the lab', by='x')
        with lab(LOOK) as folder, contextlib.redirect_stdout(io.StringIO()):
            def refused(*rows):
                (folder / 'a.json').write_text(document(*rows))
                try:
                    with mock.patch.object(evidence_results.subprocess, 'run', lambda c, **_: subprocess.CompletedProcess(c, 0)):
                        evidence_results.publish([folder / 'a.json'], redraw=False)
                except automated.ResultError as error:
                    return str(error)
            self.assertIn('failed in the same run at 2026-12-22T05:00:00Z', refused(passed, *red))
            self.assertIn('failed in the same run', refused(passed, *red, dict(failed, desktop='mint-cinnamon-x11')))
            self.assertIn('does not say whether', refused({k: v for k, v in passed.items() if k != 'failedAt'}, *red))
            self.assertIsNone(refused(dict(passed, failedAt=['2026-12-22T03:00:00Z']), *red), 'it has passed since')
            self.assertIsNone(refused(passed, *red, failed))
            self.assertIsNone(refused(passed, *red), 'now it is on the list')
            (folder / 'kept/held.json').unlink()
            (folder / 'agreed.json').write_text(json.dumps([LOOK, ours]))
            self.assertIsNone(refused(passed, *red), 'somebody has explained it')

    def test_the_agreements_of_this_repository_are_whole_and_public(self):
        for entry in proven.agreed():
            self.assertTrue('builds' in entry or 'fixed' not in entry, entry)
            self.assertTrue('fixed' in entry or 'builds' not in entry or 'No repair is known' in entry['by'], entry)
            self.assertTrue('fault' in entry or {'notHere', 'desktop'} <= set(entry) or {'shows', 'desktop'} <= set(entry) and 'tests' not in entry or 'ours' in entry and {'desktop', 'build', 'at'} <= set(entry)
                            or {*proven.SUBJECT, 'tests', 'at'} - {'scale'} <= set(entry) and entry['tried'].startswith('nothing found:'), entry)
            self.assertTrue('files' not in entry or {'code', 'run', 'sha256', 'missedBy'} <= set(entry), 'proven.py agree writes it')
            self.assertFalse(entry.get('pictures') is False and 'marker' in entry.get('tests', {}), 'the check does test that its picture is new')
            self.assertTrue(entry['recipe'] and entry['by'])
            self.assertEqual(automated.private_text({k: v for k, v in entry.items() if k != 'names'}), [], entry)
        for entry in json.loads(proven.VOIDED.read_text()):
            self.assertEqual(set(entry), {'check', 'before', 'commit', 'reason'})
            self.assertEqual(dt.datetime.strptime(entry['before'], automated.TIME).strftime(automated.TIME), entry['before'])
            self.assertFalse(automated.PRIVATE.search(entry['reason']), entry)

    def test_the_page_does_not_get_the_proof(self):
        for row in automated.load([], automated.read('model.json'), run()):
            self.assertFalse({'proof', 'run', 'source'} & set(row))

    def test_an_agreement_is_for_the_words_of_the_tests_and_leaves_the_older_ones(self):
        other = [dict(r, proof=[dict(p, shown_by='new words') if p['name'] == ACTION else p for p in r['proof']]) for r in run()]
        with lab(LOOK) as folder, contextlib.redirect_stdout(io.StringIO()):
            (folder / 'a.json').write_text(document(*other))
            words = ['agree', str(folder / 'a.json'), '--recipe', 'review.trim', '--desktop', 'kubuntu-kde-wayland', '--by', 'x', '--tried']
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                proven.main([*words, 'it looks fine'])
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()) as said:
                proven.main([*words, 'nothing found: see /home/someone/run'])
            self.assertIn('this file is public', said.getvalue())
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()) as said:
                proven.main([*words, 'nothing found: anything', '--shows', 'Only the first.'])
            self.assertIn('--shows is kept only with the actions signed by hand', said.getvalue(), 'nothing is dropped in silence')
            # The words of the tests go into that public file too.
            (folder / 'b.json').write_text(document(*[dict(r, proof=[dict(p, shown_by='it runs on k72') if p['name'] == ACTION else p for p in r['proof']]) for r in run()]))
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()) as said:
                proven.main(['agree', str(folder / 'b.json'), *words[2:], 'nothing found: anything'])
            self.assertIn('this file is public, so leave out: k72', said.getvalue())
            # And so do the names of what was tested, which a file written by hand can give freely.
            link = 'https://drive.proton.me/urls/' + 'made' + 'up0' * 7 + '#' + 'made' + 'up0' * 7
            for name, private in ((link, 'a Proton link with its key'), ('k72-action', 'k72')):
                (folder / 'c.json').write_text(document(*[dict(r, interactions=[name], proof=[dict(p, name=name) if p['name'] == ACTION else p for p in r['proof']]) for r in run()]))
                with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()) as said:
                    proven.main(['agree', str(folder / 'c.json'), *words[2:], 'nothing found: anything'])
                self.assertIn('this file is public, so leave out: ' + private, said.getvalue())
            self.assertEqual([automated.private_text(dict(LOOK, tests={'destinations.add-credentials': [words]})) for words in ('it is there', 'a credential')], [[], ['credential']])
            old = 'Signature=' + 'made' * 3 + '&AWSAccessKeyId=' + 'made' * 3
            for gap in '\n\t\r ':
                for private, kind in (('k72', 'k72'), ('192.168.1.2', '192.168.1.2'), (old, 'a signed S3 link of the older kind')):
                    for entry in (dict(LOOK, tried='nothing found:' + gap + private), dict(LOOK, tests={'x' + gap + private: ['it is there']}), dict(LOOK, tests={ACTION: ['x' + gap + private]})):
                        self.assertEqual(automated.private_text(entry), [kind])
            # Two strings that say nothing make no link together.
            self.assertEqual(automated.private_text(dict(LOOK, tests={ACTION: ['it opens proton.me/urls/ABC', '#2857 is repaired']})), [])
            self.assertEqual(proven.agreed(), [LOOK])
            for _ in range(2):      # the second time replaces the first
                proven.main([*words, 'nothing found: a frozen screen'])
            self.assertEqual([a['tests'] for a in proven.agreed()], [{ACTION: [WORDS]}, {ACTION: ['new words'], proof.MARKER: ['the picture is new']}], 'also what refused an older picture')
            self.assertEqual(proven.sift([*run(), *(dict(r, at='2026-12-22T05:00:00Z', build='v26.1223.1-nightly') for r in other)])[1], [], 'both passes stand')

    def test_the_check_command_narrows_a_partly_confirmed_failure_as_publishing_does(self):
        failed = dict(run()[0], result='failed', interactions=[ACTION, OTHER], issue=7)
        with lab(dict(FAULT, names=[ACTION])) as folder, contextlib.redirect_stdout(io.StringIO()) as said:
            (folder / 'a.json').write_text(document(failed))
            self.assertEqual(proven.main(['check', str(folder / 'a.json')]), 0)
        self.assertEqual(said.getvalue(), '1 of 1 results may go out\n')

    def test_a_failure_that_nobody_has_explained_is_published_only_as_a_fact(self):
        sent, failed = [], dict(run()[0], result='failed', run='20261222T040000Z-x', sentence='It stood still.')
        fact = dict(PLACE, build=BUILD, at=failed['at'])

        def publish(command, **_):
            sent.append(json.loads((Path(command[3]) / 'a.json').read_text()))
            return subprocess.CompletedProcess(command, 0)
        for agreements, wanted in (((LOOK,), [fact]), ((dict(PLACE, build=BUILD, at=failed['at'], ours='the lab', by='x'),), None)):
            with lab(*agreements) as folder, mock.patch.object(evidence_results.subprocess, 'run', publish), contextlib.redirect_stdout(io.StringIO()):
                (folder / 'a.json').write_text(document(failed))
                self.assertEqual(evidence_results.publish([folder / 'a.json'], redraw=False), 0)
            self.assertEqual([(d['checks'], d['unexplained']) for d in sent], [([], wanted)] if wanted else [])
            sent.clear()
        for bad in (dict(fact, sentence='It stood still.'), dict(fact, at='yesterday'), {k: v for k, v in fact.items() if k != 'recipe'}, dict(fact, build='mine')):
            with self.assertRaises(automated.ResultError):
                evidence_results.parse(json.dumps(dict(schemaVersion=2, campaign='x', checks=[], unexplained=[bad])).encode())


class RunningTests(unittest.TestCase):
    def test_both_failures_follow_a_pass_before_anything_else(self):
        first = dict(name='a.one', breaks=True, prove=True)
        plan = types.SimpleNamespace(plan=dict(recipes=[first, dict(name='a.two', breaks=False)]), results=[dict(recipe='a.one', result='passed')])
        kinds = lambda: [(r['name'], r.get('red', False), r.get('older', False)) for r in suite.Run.left(plan)]
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(suite, 'BASE', Path(folder)):
            self.assertEqual(kinds(), [('a.one', True, False), ('a.two', False, False)], 'it looked at no picture')
            recipes = Path(folder) / 'runs/x/recipes'
            recipes.mkdir(parents=True)
            (recipes / 'a.one-proof.json').write_text(json.dumps(dict(shown=[dict(name=proof.MARKER, shown_by='x')], missed=[])))
            self.assertEqual(kinds(), [('a.one', True, False), ('a.one', True, True), ('a.two', False, False)])
            plan.results.append(dict(recipe='a.one', result='failed', red=True))
            self.assertEqual(kinds(), [('a.one', True, True), ('a.two', False, False)])

    def test_a_round_takes_only_files_whose_content_has_their_name(self):
        other = 'f' * 64
        with tempfile.TemporaryDirectory() as folder:
            round_ = types.SimpleNamespace(state=Path(folder), ask=mock.Mock())
            buffer = io.BytesIO()
            with tarfile.open(fileobj=buffer, mode='w') as archive:
                for name in (DIGEST + '.png', other + '.png', '../' + DIGEST):
                    entry = tarfile.TarInfo(name)
                    entry.size = len(PICTURE)
                    archive.addfile(entry, io.BytesIO(PICTURE))
            round_.ask.return_value = buffer.getvalue()
            rows = [dict(proof=[dict(sha256=DIGEST), dict(sha256=other), dict(sha256='$(true)'), dict(name='x')])]
            rounds.Round.fetch_kept(round_, 'k72', rows)
            self.assertEqual([p.name for p in (Path(folder) / 'kept').iterdir()], [DIGEST + '.png'])
            self.assertNotIn('$(true)', round_.ask.call_args.args[1])
            # What it runs there: a file that is gone costs only itself.
            there = Path(folder) / rounds.THERE / 'kept'
            there.mkdir(parents=True)
            (there / (DIGEST + '.png')).write_bytes(PICTURE)
            sent = subprocess.run(['sh', '-c', round_.ask.call_args.args[1]], cwd=folder, capture_output=True, check=True).stdout
            with tarfile.open(fileobj=io.BytesIO(sent)) as archive:
                self.assertEqual(archive.getnames(), [DIGEST + '.png'])
            rounds.Round.fetch_kept(round_, 'k72', [dict(proof=[dict(sha256=DIGEST)])])
            self.assertEqual(round_.ask.call_count, 1, 'nothing is fetched twice')


if __name__ == '__main__':
    unittest.main()
