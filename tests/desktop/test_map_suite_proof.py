"""A pass is published only with everything that proves it, and no step before the evidence repository lets another one out."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof, results, round as rounds, suite  # noqa: E402
from tools.lab.map_suite.api import recipe_version  # noqa: E402
from tools.lab.map_suite.guest import Failed  # noqa: E402
from tools.lab.surface_driver.api import Frame, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_map import automated, evidence_results, proven, surface_map  # noqa: E402

ACTION = json.loads((proof.ROOT / 'tools/lab/surface_map/model.json').read_text())['interactions'][0]['id']
PICTURE, WORDS = b'a picture', 'the screen shows it'
DIGEST = hashlib.sha256(PICTURE).hexdigest()
CODE = recipe_version('review.trim')
VERSION = dict(recipe='review.trim', depends=proof.depends(CODE, 'trim'), desktop='kubuntu-kde-wayland', package='appimage', placement='physical')
LOOK = dict(VERSION, names=[ACTION], by='the second agent', tried='nothing found: another monitor, an old picture')
FAULT = dict(recipe='review.trim', fault=7, by='the lead')


def run(**change):
    """The three results of one check that is fully proven: its pass, its own failure and the one with an older picture."""
    row = dict(VERSION, interactions=[ACTION], result='passed', build='v26.1222.9030-nightly', commit='0a1b2c3d4e5f',
               at='2026-12-22T04:00:00Z', sentence='It works.', code=CODE)
    row.update(change)
    own, new = dict(name=ACTION, shown_by=WORDS), dict(name=proof.MARKER, shown_by='the picture is new')
    failed = dict(row, result='failed', red=True)
    return [dict(row, proof=[dict(own, sha256=DIGEST), new]), dict(failed, proof=[own]), dict(failed, proof=[new])]


def document(*rows):
    return json.dumps(dict(schemaVersion=2, campaign='x', checks=rows))


@contextlib.contextmanager
def lab(*agreements):
    """A folder with the kept picture and these agreements, where everything looks for them."""
    with tempfile.TemporaryDirectory() as folder:
        folder = Path(folder)
        (folder / 'kept').mkdir()
        (folder / 'kept' / (DIGEST + '.png')).write_bytes(PICTURE)
        (folder / 'agreed.json').write_text(json.dumps(agreements))
        with mock.patch.object(proven, 'AGREED', folder / 'agreed.json'), mock.patch.dict('os.environ', PUTGD_MAP_KEPT=str(folder / 'kept')):
            yield folder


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
        done = dict(recipe='review.trim', checks=[], reason='x', at='2026-12-22T04:00:00Z', code='x', depends='d' * 40)
        (folder / 'run.json').write_text(json.dumps(dict(red=False, desktop='x', package='deb', mode='guest', tag='v1', commit='c')))
        (folder / 'results.json').write_text(json.dumps(dict(results=[
            dict(done, interactions=['a'], result='passed', evidence='review.trim'), dict(done, interactions=['a'], result='couldnt-run', evidence='review.trim')])))
        with lab():
            shown, couldnt = results.rows(folder)
            (self.out / 'frames/1.png').unlink()
            self.assertEqual(next(results.rows(folder))['proof'], [dict(name='a', shown_by=WORDS)])
        self.assertEqual((shown['proof'], shown['depends'], shown['run']), ([dict(name='a', shown_by=WORDS, sha256=DIGEST)], 'd' * 40, 'run'))
        self.assertNotIn('proof', couldnt)


    def test_a_results_file_keeps_every_failure_that_missed_something_else(self):
        rows = [run()[1], run()[2], run()[1], dict(run()[1], proof=[dict(name=ACTION, shown_by='another test')])]
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(results, 'rows', return_value=rows):
            self.assertEqual(len(results.write(['one'], Path(folder) / '2026-12-22-x.json')), 3)
            rows += [dict(row, placement='guest') for row in rows]
            self.assertEqual(len(results.write(['one'], Path(folder) / '2026-12-22-x.json')), 6, 'a guest says nothing about a real computer')


class DependsTests(unittest.TestCase):
    FILES = {
        'tools/lab/surface_driver/recipes/one.py': 'from . import two\nfrom ..fixtures import pages\nLIMIT = 3\n\n\ndef _red(ctx):\n    pass\n\n\n'
            '@recipe(red=_red, needs=("page",))\ndef check(ctx):\n    two.helper(ctx, LIMIT)\n    ctx.look()\n\n\ndef other(ctx):\n    pass\n',
        'tools/lab/surface_driver/recipes/two.py': 'def helper(ctx, n):\n    return _deeper(n)\n\n\ndef _deeper(n):\n    return n\n\n\ndef unused():\n    pass\n',
        'tools/lab/surface_driver/fixtures/__init__.py': 'from . import pages\nFACTORIES = {"page": pages.page, "far": pages.far}\n',
        'tools/lab/surface_driver/fixtures/pages.py': 'def page(scope):\n    return "window.py"\n\n\ndef far(scope):\n    pass\n',
        'tools/lab/surface_driver/fixtures/window.py': 'print(1)\n',
        'tests/score.py': 'print(2)\n',
        'tools/lab/surface_driver/context.py': 'class DriverContext:\n    def look(self):\n        return self.deep()\n\n    def deep(self):\n        pass\n',
        'tools/lab/surface_driver/api.py': 'class Context:\n    pass\n', 'tools/lab/surface_driver/target.py': 'class Target:\n    pass\n'}

    def depends(self, path=None, old=None, new=None, ask=None):
        with tempfile.TemporaryDirectory() as folder:
            for name, text in self.FILES.items():
                (Path(folder) / name).parent.mkdir(parents=True, exist_ok=True)
                if name.endswith(path or '?'):
                    self.assertIn(old, text)
                    text = text.replace(old, new)
                (Path(folder) / name).write_text(text)
            with mock.patch.object(proof, 'ROOT', Path(folder)):
                proof._module.cache_clear()
                proof._parts.cache_clear()
                try:
                    return (ask or proof.depends)('tools/lab/surface_driver/recipes/one.py@0', 'check')
                finally:
                    proof._module.cache_clear()
                    proof._parts.cache_clear()

    def test_it_changes_with_everything_the_check_uses_and_with_nothing_else(self):
        before = self.depends()
        for used in (('one.py', 'LIMIT = 3', 'LIMIT = 4'), ('one.py', 'ctx.look()', 'ctx.look(1)'), ('one.py', '    pass\n\n\n@', '    return\n\n\n@'),
                     ('two.py', 'return n', 'return -n'), ('pages.py', 'return "window.py"', 'return ["window.py"]'), ('window.py', '1', '2'),
                     ('context.py', 'return self.deep()', 'return 1'), ('one.py', 'needs=("page",)', 'needs=("far",)')):
            self.assertNotEqual(self.depends(*used), before, used)
        for unused in (('one.py', 'def other(ctx):\n    pass', 'def other(ctx):\n    return'), ('two.py', 'def unused():\n    pass', ''),
                       ('pages.py', 'def far(scope):\n    pass', 'def far(scope):\n    return'), ('two.py', 'def helper', '# a remark\ndef helper'),
                       ('context.py', 'def deep(self):\n        pass', 'def deep(self):\n        return')):
            self.assertEqual(self.depends(*unused), before, unused)

    def test_a_file_that_is_sent_or_loaded_counts_as_a_whole(self):
        top = 'from pathlib import Path\nfrom . import two\nfrom .. import three\nHERE = Path(__file__).resolve()\n'
        for used, name in (('HERE.parents[4] / "tests/score.py"', 'score.py'), ('HERE.parent.with_name("fixtures") / "window.py"', 'window.py'),
                           ('Path(two.__file__).read_bytes(), two.helper', 'two.py'), ('three.ROOT / "tests" / "score.py"', 'score.py'),
                           ('str(Path(two.__file__))', 'two.py')):
            for body in ('return %s' % used, 'here = %s\n    return here' % used, 'here = HERE.parents[4]\n    return here / "tests/score.py"'):
                more = {'tools/lab/surface_driver/three.py': 'from pathlib import Path\nROOT = Path(__file__).parents[3]\n',
                        'tools/lab/surface_driver/recipes/one.py': top + 'def check(ctx):\n    %s\n' % body}
                changed = 'score.py' if 'here /' in body else name
                with mock.patch.dict(self.FILES, more):
                    old = 'def unused' if changed == 'two.py' else 'print('
                    self.assertNotEqual(self.depends(changed, old, '# changed\n' + old), self.depends(), body)

    def test_a_name_that_another_file_passes_on_is_followed(self):
        more = {'tools/lab/surface_driver/recipes/three.py': 'from .two import helper\n'}
        for start in ('from .three import helper\n\ndef check(ctx):\n    helper()\n',
                      'import tools.lab.surface_driver.recipes.two\n\ndef check(ctx):\n    tools.lab.surface_driver.recipes.two.helper()\n'):
            with mock.patch.dict(self.FILES, {**more, 'tools/lab/surface_driver/recipes/one.py': start}):
                self.assertNotEqual(self.depends('two.py', 'return n', 'return -n'), self.depends(), start)

    def test_a_guest_check_depends_on_the_command_that_it_runs_in_the_guest(self):
        suite = 'tools/lab/map_suite/'
        files = {suite + 'guest.py': 'class Guest:\n    def ask(self):\n        pass\n',
                 suite + 'in_guest.py': 'def titles():\n    return 1\n\n\ndef quiet():\n    return 2\n\n\nCOMMANDS = dict(titles=titles, quiet=quiet)\n',
                 suite + 'app.py': 'def about(g):\n    return g.ask("titles")\n',
                 suite + 'checks/x.py': 'from tools.lab.map_suite.app import about\n\n\ndef check(g):\n    about(g)\n'}
        ask = lambda _, name: proof.depends(suite + 'checks/x.py@0', name)
        with mock.patch.dict(self.FILES, files):
            before = self.depends(ask=ask)
            self.assertNotEqual(self.depends('in_guest.py', 'return 1', 'return 3', ask), before)
            self.assertEqual(self.depends('in_guest.py', 'return 2', 'return 3', ask), before)

    def test_what_checks_of_this_repository_send_or_load_is_among_their_parts(self):
        recipes, checks = proof.DRIVER + 'recipes/', proof.CHECKS
        for path, name, wanted in (('marker.py', 'window', proof.DRIVER + 'fixtures/marker_window.py'), ('fixtures/text_truth.py', 'accuracy', 'tests/performance/text/score.py')):
            self.assertIn((wanted, ''), proof.parts(proof.DRIVER + path, name))
        for path, wanted in ((recipes + 'recording.py', proof.DRIVER + 'clips.py'),
                             (recipes + 'scroll.py', proof.DRIVER + 'fixtures/scroll_host.py'),
                             (recipes + 'shorteners.py', 'tests/fixtures/http_uploader_server.py'), (checks + 'updates.py', proof.SUITE + 'mirror.py'),
                             (checks + 'packages.py', 'tools/lab/native_acceptance.py'), (recipes + 'links.py', proof.DRIVER + 'browser.py')):
            self.assertIn((wanted, ''), proof.parts(path, 'every check of it'), path)
        for path, name, wanted in ((recipes + 'tray.py', 'menu_open', (proof.DRIVER + 'tray_pixels.py', 'MIN_SCORE')),
                                   (proof.DRIVER + 'marker.py', 'fresh', (proof.SUITE + 'proof.py', '_on_purpose')),
                                   (checks + 'lifecycle.py', 'lifecycle.quit', (proof.DRIVER + 'fixtures/s3_server.py', '')),
                                   (checks + 'nixos.py', 'nixos.appimage', ('tools/lab/nixos66/nightly-image.nix', '')),
                                   (checks + 'nixos.py', 'nixos.appimage', ('packaging/nix/appimage-run.nix', ''))):
            self.assertIn(wanted, proof.parts(path, name), name)

    def test_a_new_helper_of_the_driver_is_followed_without_being_listed(self):
        more = {'tools/lab/surface_driver/scores.py': 'LEAST = 0.8\n\n\ndef good(score):\n    return score > LEAST\n',
                'tools/lab/surface_driver/recipes/one.py': 'from .. import scores\n\n\ndef check(ctx):\n    return scores.good(1)\n'}
        with mock.patch.dict(self.FILES, more):
            self.assertNotEqual(self.depends('scores.py', '0.8', '0.0'), self.depends())

    def test_both_kinds_of_marker_are_seen(self):
        marker = {'tools/lab/surface_driver/marker.py': 'def fresh():\n    pass\n\n\ndef recording():\n    pass\n\n\ndef counter():\n    pass\n'}
        with mock.patch.dict(self.FILES, marker):
            for used, has in (('fresh', True), ('recording', True), ('counter', False)):
                self.assertIs(self.depends('one.py', 'ctx.look()', 'from .. import marker\n    marker.%s()' % used, proof.has_marker), has, used)

    def test_every_check_of_this_repository_has_one(self):
        automated.recipes()
        from tools.lab.surface_driver.api import REGISTRY
        found = {r.name: proof.depends(recipe_version(r.name), r.name.partition('.')[2]) for r in REGISTRY}
        self.assertGreater(len(set(found.values())), len(found) / 2)


class GateTests(unittest.TestCase):
    def lacks(self, rows, *agreements):
        with lab(*agreements):
            return [why for _, why in proven.sift(rows)[1]]

    def test_a_proven_pass_goes_out_with_its_failures(self):
        self.assertEqual(self.lacks(run(), LOOK), [])

    def test_whatever_is_missing_keeps_it_here(self):
        passed, own, older = run()
        less = lambda row, **change: {k: v for k, v in dict(row, **change).items() if v is not None}
        for why, rows, agreements in (
                ('it has no proof', [less(passed, proof=None), own, older], [LOOK]),
                ('it has no proof', [less(passed, depends=None), own, older], [LOOK]),
                ('no test of its own for scroll.sticky', [dict(r, key='scroll.sticky') for r in run()], [dict(LOOK, names=[ACTION, 'scroll.sticky'])]),
                ('nothing shows that its picture is new', [dict(passed, proof=passed['proof'][:1]), own, older], [LOOK]),
                ('no failure on purpose missed ' + ACTION, [passed, older], [LOOK]),
                ('no failure on purpose missed marker', [passed, own], [LOOK]),
                ('no failure on purpose missed ' + ACTION, [passed, dict(own, proof=[dict(own['proof'][0], shown_by='another test')]), older], [LOOK]),
                ('is not kept', [dict(passed, proof=[dict(passed['proof'][0], sha256='0' * 64), passed['proof'][1]]), own, older], [LOOK]),
                ('is not kept', [dict(passed, proof=[own['proof'][0], passed['proof'][1]]), own, older], [LOOK]),
                ('no second agent', run(), []), ('no second agent', run(), [dict(LOOK, names=['another'])]),
                ('no second agent', run(), [dict(LOOK, tried='looks fine')]), ('no second agent', run(), [dict(LOOK, depends='e' * 40)]),
                ('no second agent', run(), [dict(LOOK, desktop='mint-cinnamon-x11')]), ('no second agent', run(), [dict(LOOK, package='deb')]),
                ('no second agent', run(), [dict(LOOK, placement='guest')])):
            held = self.lacks(rows, *agreements)
            self.assertIn(why, held[0])
            self.assertEqual(len(held), len(rows), 'its failures wait with it')

    def test_every_picture_of_a_test_must_be_kept_not_only_the_last(self):
        passed, *failures = run()
        passed['proof'].insert(0, dict(passed['proof'][0], sha256='0' * 64))
        with lab(LOOK):
            self.assertEqual(proven.sift([passed, *failures])[1][0][1], 'the file that shows %s is not kept' % ACTION)

    def test_a_failure_from_anywhere_else_proves_nothing(self):
        passed, own, older = run()
        for change in (dict(recipe='review.play'), dict(code='tools/lab/x.py@' + '0' * 40), dict(depends='e' * 40), dict(build='v26.1222.9031-nightly'),
                       dict(desktop='mint-cinnamon-x11'), dict(package='deb'), dict(scale=125), dict(placement='guest'), dict(key='scroll.sticky'), dict(result='passed')):
            self.assertEqual(len(self.lacks([passed, dict(own, **change), older], LOOK)), 3, change)

    def test_what_the_page_would_add_by_itself_needs_proof_too(self):
        rule = next(r for r in automated.read('release/checks.json')['checks'] if r.get('on'))
        rows = [{k: v for k, v in dict(r, key=rule['key'], proof=[dict(p, name=rule['key']) if p['name'] == ACTION else p for p in r['proof']]).items()
                 if k != 'interactions'} for r in run()]
        self.assertIn('no test of its own for ' + rule['on'][0], self.lacks(rows, dict(LOOK, names=[rule['key'], *rule['on']]))[0])
        self.assertEqual(self.lacks([dict(r, interactions=[]) for r in rows], dict(LOOK, names=[rule['key']])), [])

    def test_a_check_without_pictures_needs_no_marker(self):
        passed, own, _ = run()
        rows = [dict(passed, proof=passed['proof'][:1]), own]
        self.assertEqual(self.lacks(rows, dict(LOOK, pictures=False)), [])
        self.assertEqual(len(self.lacks(rows, LOOK)), 2)
        for other in (dict(LOOK, pictures=False, names=['another']), dict(LOOK, pictures=False, tried='looks fine')):
            self.assertEqual(self.lacks(rows, LOOK, other)[0], 'nothing shows that its picture is new', 'an agreement that is none')

    def test_a_failure_that_missed_nothing_of_the_pass_stays_here(self):
        idle = dict(run()[1], proof=[dict(name=ACTION, shown_by='another test')])
        self.assertEqual(self.lacks([*run(), idle, dict(idle, proof=[])], LOOK), ['it missed no test of a proven pass'] * 2)

    def test_two_actions_with_the_same_words_are_not_proven(self):
        rows = [dict(r, interactions=[ACTION, 'another'], proof=[*r['proof'], *(dict(p, name='another') for p in r['proof'] if p['name'] == ACTION)])
                for r in run()]
        self.assertIn('one test for both', self.lacks(rows, dict(LOOK, names=[ACTION, 'another']))[0])

    def test_the_page_shows_apart_what_was_published_without_a_proof(self):
        model = automated.read('model.json')
        proven_ = run()
        with lab(LOOK) as folder, contextlib.redirect_stderr(io.StringIO()) as said, contextlib.redirect_stdout(said):
            (folder / 'kept' / (DIGEST + '.png')).unlink()      # the page doesn't have these files
            old = {k: v for k, v in dict(proven_[0], recipe='review.play').items() if k not in ('proof', 'depends')}
            newer = {**old, 'recipe': 'review.trim', 'at': '2026-12-22T05:00:00Z'}    # it doesn't take the place of the proven pass
            unseen = dict(old, result='failed', issue=8)
            real = dict(old, result='failed', issue=7, recipe='review.save')
            (folder / 'agreed.json').write_text(json.dumps([LOOK, dict(FAULT, recipe='review.save')]))
            (folder / 'a.json').write_text(document(*proven_, old, newer, dict(unseen, desktop='mint-cinnamon-x11'), real,
                                                    dict(old, recipe='review.x', result='failed', red=True)))
            apart = [dict(old, result='no-proof', was='passed'), dict(unseen, desktop='mint-cinnamon-x11', result='no-proof', was='failed')]
            (folder / 'source.json').write_text(json.dumps(dict(commit='a' * 40, files=['a.json'])))
            shown, _ = evidence_results.load(folder, model)
            self.assertEqual(shown, [*proven_, real, apart[0], dict(newer, result='no-proof', was='passed'), apart[1]])
            self.assertEqual(len(surface_map.load_runs([folder / 'a.json'], model)), 7)
            with mock.patch.object(automated, 'depends_now', return_value='e' * 40):
                left = surface_map.load_runs([folder / 'a.json'], model)
            self.assertEqual([r['result'] for r in left], ['failed', 'no-proof', 'no-proof', 'no-proof'], 'only the proven pass is of a check that changed')
        self.assertEqual(said.getvalue().count('4 results have no kept proof, such as review.play'), 3)

    def test_a_confirmed_failure_stays_red_only_on_the_builds_and_for_the_actions_of_its_issue(self):
        other = automated.read('model.json')['interactions'][1]['id']
        failed = {k: v for k, v in run()[0].items() if k not in ('proof', 'depends')} | dict(result='failed', issue=7)
        repaired = dict(FAULT, fixed=8, builds=[failed['build']])

        def page(entry, row):
            with lab(entry), contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                return [(r['result'], r.get('was'), r.get('fixed'), r['interactions']) for r in evidence_results.set_apart([row])]
        self.assertEqual(page(FAULT, failed), [('failed', None, None, [ACTION])])
        self.assertEqual(page(repaired, failed), [('failed', None, 8, [ACTION])])
        self.assertEqual(page(repaired, dict(failed, build='v26.1230.1-nightly')), [('no-proof', 'failed', None, [ACTION])], 'it is back: a new look')
        self.assertEqual(page(repaired, dict(failed, issue=9)), [('no-proof', 'failed', None, [ACTION])])
        both = dict(failed, interactions=[ACTION, other])
        self.assertEqual(page(dict(repaired, names=[ACTION]), both), [('failed', None, 8, [ACTION]), ('no-proof', 'failed', None, [other])])
        for entry, row, goes in ((repaired, failed, True), (repaired, dict(failed, build='v26.1230.1-nightly'), False), (dict(repaired, names=[ACTION]), both, False)):
            self.assertEqual(len(proven.sift([row], proven.ELSEWHERE, [entry])[0]), goes)

    def page(self, rows, *agreements):
        with lab(*agreements), contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            return automated.load([], automated.read('model.json'), evidence_results.current(evidence_results.set_apart(rows)))

    def test_a_newer_failure_without_a_look_stands_beside_the_proven_pass_until_a_newer_one(self):
        build, at = 'v26.1223.9031-nightly', '2026-12-23T04:00:00Z'
        bare = {k: v for k, v in run()[0].items() if k != 'proof'} | dict(build=build, at=at)
        failed, passed = dict(bare, result='failed'), dict(bare, at='2026-12-23T05:00:00Z')

        def shown(*rows, agreements=(LOOK,)):
            row, = automated.newest(self.page([*run(), *rows], *agreements), lambda r: r['recipe']).values()
            return row['result'], row['build'], row.get('newerFailure')
        first = run()[0]['build']
        self.assertEqual(shown(), ('passed', first, None))
        self.assertEqual(shown(failed), ('passed', first, dict(at=at, build=build)))
        self.assertEqual(shown(failed, passed), ('passed', first, dict(at=at, build=build)), 'a pass without a proof takes nothing back')
        self.assertEqual(shown(passed), ('passed', first, None), 'and needs no word')
        self.assertEqual(shown(dict(failed, at='2026-12-21T04:00:00Z')), ('passed', first, None), 'it is older')
        self.assertEqual(shown(dict(failed, issue=7), agreements=(LOOK, FAULT)), ('failed', build, None), 'somebody confirmed it')
        self.assertEqual(shown(failed, *run(build='v26.1224.1-nightly', at='2026-12-24T04:00:00Z')), ('passed', 'v26.1224.1-nightly', None))
        repaired = dict(bare, build=first, at='2026-12-22T03:00:00Z', result='failed', issue=7), dict(failed, issue=7)
        with_fix = automated.newest(self.page(repaired, dict(FAULT, fixed=8, builds=[first])), lambda r: r['recipe'])['review.trim']
        self.assertEqual((with_fix['result'], with_fix['fixed'], with_fix['newerFailure']['build']), ('failed', 8, build), 'the repair did not hold')

    def test_a_confirmed_failure_outlives_a_change_of_its_check_but_no_newer_proven_pass(self):
        failed = {k: v for k, v in run()[0].items() if k != 'proof'} | dict(result='failed', issue=7, at='2026-12-21T04:00:00Z')

        def shown(*rows):
            return [(r['result'], r.get('olderCheck')) for r in self.page([failed, *rows], LOOK, FAULT) if not r.get('red')]
        self.assertEqual(shown(), [('failed', None)])
        self.assertEqual(shown(*run()), [('passed', None)])
        with mock.patch.object(automated, 'depends_now', return_value='e' * 40):
            self.assertEqual(shown(), [('failed', True)])
            self.assertEqual(shown(*run()), [], 'it was repaired, although that pass is of an older check too')
            self.assertEqual(shown(*run(at='2026-12-20T04:00:00Z')), [('failed', True)], 'that pass came before it')
        self.assertEqual([r['result'] for r in self.page([failed], LOOK)], ['no-proof'], 'no fault of put.gd after all')

    def test_a_confirmed_failure_of_a_check_without_a_version_stays_red_and_says_so_and_a_pass_does_not_go_out(self):
        bare = {k: v for k, v in run()[0].items() if k not in ('proof', 'depends', 'code')}
        failed = dict(bare, result='failed', issue=7)

        def shown(row, *agreements):
            return [(r['result'], r.get('unrecorded')) for r in self.page([row], *agreements)]
        self.assertEqual(shown(failed, FAULT), [('failed', True)])
        for known in 'code', 'depends':
            self.assertEqual(shown(dict(failed, **{known: run()[0][known]}), FAULT), [('failed', None)], known)
        self.assertEqual(shown(failed), [('no-proof', None)], 'nobody confirmed it')
        self.assertEqual(shown({k: v for k, v in failed.items() if k != 'issue'}, FAULT), [('no-proof', None)], 'it names no issue')
        self.assertEqual(shown(bare, LOOK, FAULT), [('no-proof', None)])
        self.assertEqual(self.lacks([bare, failed], LOOK, FAULT), ['it has no proof'], 'only the pass is held back')
        # The part of a check that failed names its version, and the other part doesn't.
        file, names = 'tools/lab/surface_driver/recipes/hyprland.py', ('hyprland.record_window', 'hyprland.record_region')
        parts = [dict(bare, key='hypr.record', recipe=name) for name in names]
        parts[0].update(result='failed', issue=7, code=automated.now(file))
        rows = self.page(parts, dict(FAULT, recipe=names[0]))
        self.assertEqual([r.get('unrecorded') for r in rows if r['result'] == 'failed'], [None, None], 'the part, and the check')

    def test_the_issue_of_one_action_leaves_the_check_and_its_other_actions_open(self):
        rule = next(r for r in automated.read('release/checks.json')['checks'] if len(r.get('on', ())) > 1)
        first, *rest = rule['on']
        row = {k: v for k, v in run()[0].items() if k not in ('proof', 'depends', 'interactions')} | dict(result='failed', issue=7, key=rule['key'])
        with mock.patch.object(automated, 'join', lambda rows, _: rows):
            for names, red, bare in (([first], (None, [first]), (rule['key'], rest)), ([rule['key'], *rule['on']], (rule['key'], rule['on']), None),
                                     ([rule['key'], first], (rule['key'], [first]), (None, rest)), (['another'], None, (rule['key'], rule['on']))):
                found = {r['result']: r for r in self.page([row], dict(FAULT, names=names))}
                for state, wanted in (('failed', red), ('no-proof', bare)):
                    self.assertEqual(state in found and (found[state].get('key'), found[state]['interactions']), wanted or False, (names, state))
                self.assertFalse(red and bare and 'issue' in found['no-proof'], names)

    def test_every_result_kept_in_this_repository_is_proven(self):
        """The page would show the others apart, as results without a kept proof."""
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
            (record / 'a.json').write_text(document(*run()))
            self.assertEqual(len(evidence_results.check_record(record)['a.json']), 3)
            for rows, why in ((run()[:1], 'may not be published'), ([dict(r, run='x') for r in run()], 'only for our own list')):
                (record / 'a.json').write_text(document(*rows))
                with self.assertRaisesRegex(automated.ResultError, why):
                    evidence_results.check_record(record)

    def test_publishing_by_hand_leaves_the_rest_on_the_list_and_says_so(self):
        sent, held = [], dict(run(recipe='review.play')[0], run='20261222T040000Z-x')

        def publish(command, **_):
            sent.extend(json.loads((Path(command[3]) / 'a.json').read_text())['checks'])
            return subprocess.CompletedProcess(command, 0)
        with lab(LOOK) as folder, mock.patch.object(evidence_results.subprocess, 'run', publish), contextlib.redirect_stdout(io.StringIO()) as said:
            (folder / 'a.json').write_text(document(*(dict(r, run='x') for r in run()), held))
            self.assertEqual(evidence_results.publish([folder / 'a.json'], redraw=False), 0)
            listed, = json.loads((folder / 'kept/held.json').read_text())
        self.assertEqual(sent, run())
        self.assertEqual((listed['run'], listed['proof'][0]['sha256'], 'no failure on purpose' in listed['why']), (held['run'], DIGEST, True))
        self.assertIn('1 results are held back: 1 passed, 0 failed', said.getvalue())

    def test_the_agreements_of_this_repository_are_whole_and_public(self):
        for entry in proven.agreed():
            self.assertEqual('fixed' in entry, 'builds' in entry, entry)
            self.assertTrue('fault' in entry or {'depends', 'names'} <= set(entry) and entry['tried'].startswith('nothing found:'), entry)
            self.assertTrue(entry['recipe'] and entry['by'])
            self.assertFalse(automated.PRIVATE.search(' '.join(str(v) for k, v in entry.items() if k not in ('recipe', 'names'))), entry)

    def test_the_page_does_not_get_the_proof(self):
        for row in automated.load([], automated.read('model.json'), run()):
            self.assertFalse({'proof', 'depends', 'run'} & set(row))

    def test_an_agreement_is_for_one_version(self):
        with lab(LOOK) as folder, contextlib.redirect_stdout(io.StringIO()):
            (folder / 'a.json').write_text(document(*run(depends='e' * 40)))
            words = ['agree', str(folder / 'a.json'), '--recipe', 'review.trim', '--desktop', 'kubuntu-kde-wayland', '--by', 'x', '--tried']
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                proven.main([*words, 'it looks fine'])
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()) as said:
                proven.main([*words, 'nothing found: see /home/someone/run'])
            self.assertIn('this file is public', said.getvalue())
            for _ in range(2):      # the second time replaces the first
                proven.main([*words, 'nothing found: a frozen screen'])
            self.assertEqual([(a['depends'], a['names']) for a in proven.agreed()], [(LOOK['depends'], [ACTION]), ('e' * 40, [ACTION])])


class RunningTests(unittest.TestCase):
    def test_both_failures_follow_a_pass_before_anything_else(self):
        first = dict(name='a.one', breaks=True, marker=True, prove=True)
        plan = types.SimpleNamespace(plan=dict(recipes=[first, dict(name='a.two', breaks=False)]), results=[dict(recipe='a.one', result='passed')])
        kinds = lambda: [(r['name'], r.get('red', False), r.get('older', False)) for r in suite.Run.left(plan)]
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
