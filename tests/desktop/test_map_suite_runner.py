"""The map suite's runner: what counts as failed, what a stopped run keeps, and what may be published."""
import contextlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import traceback
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import results, suite  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED  # noqa: E402
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.context import DriverContext  # noqa: E402
from tools.lab.surface_driver.run import failure_cause, result_sentence  # noqa: E402
from tools.lab.surface_map import automated  # noqa: E402

COMMIT = 'b1a45d2eb0b22da9b4b5c2067f5098c54309cdd2'


class ContainerLogin(unittest.TestCase):
    def test_cinnamon_restarts_between_discovery_and_reading_its_environment(self):
        env = {'DISPLAY': ':0'}
        with mock.patch.object(suite, 'desktop_environment', side_effect=[
                ProcessLookupError(), CouldntRun('no session'), (env, 'cinnamon')]), \
                mock.patch.object(suite.time, 'sleep'), \
                mock.patch.object(suite.subprocess, 'run', return_value=types.SimpleNamespace(returncode=1)) as run:
            suite.stop_login_resident()
        self.assertEqual(run.call_args_list[0].kwargs['env'], env)
        self.assertEqual(run.call_args_list[0].args[0][-1], 'ui.quit')
        self.assertEqual(run.call_args_list[1].args[0][0], 'pgrep')

    def test_no_session_blocks_input_after_the_deadline(self):
        with mock.patch.object(suite, 'desktop_environment', side_effect=FileNotFoundError()), \
                mock.patch.object(suite.time, 'monotonic', side_effect=[0, 10]), \
                mock.patch.object(suite.subprocess, 'run') as run, self.assertRaises(CouldntRun):
            suite.stop_login_resident()
        run.assert_not_called()


class Waiting(unittest.TestCase):
    """Several sessions share a desktop, so a run may wait for it, but only for as long as it was told."""

    def enter(self, wait, *replies):
        lock, clock = suite.Lock('aurora-amd', 'map-x', 'test', wait), [0.0]
        replies = iter(replies)
        with mock.patch.object(lock, 'ask', side_effect=lambda *_, **__: next(replies)), \
                mock.patch.object(lock, 'renew'), mock.patch.dict(suite.os.environ), \
                mock.patch.object(suite.time, 'monotonic', side_effect=lambda: clock[0]), \
                mock.patch.object(suite.time, 'sleep', side_effect=lambda s: clock.__setitem__(0, clock[0] + s)):
            lock.__enter__()
        return clock[0]

    def test_it_waits_only_for_a_held_lock_and_only_so_long(self):
        held, free = {'ok': False, 'message': 'aurora-amd is already locked by x'}, {'ok': True}
        self.assertEqual(self.enter(60, held, held, free), 40)
        for wait, replies in ((0, [held]), (30, [held] * 3), (60, [{'ok': False, 'message': 'the desktop is not clean'}])):
            with self.assertRaises(CouldntRun):
                self.enter(wait, *replies)


    def test_a_release_excuses_only_processes_of_another_guarded_job(self):
        lock, asked = suite.Lock('aurora-amd', 'map-x', 'test'), []
        def ask(_action, verified_clean, not_mine):
            asked.append(not_mine)
            return {'ok': False, 'message': 'x', 'check': {'left': [
                {'kind': 'process', 'id': '7', 'detail': 'putgd --background'}, {'kind': 'process', 'id': '8'}, {'kind': 'file', 'id': '9'}]}}
        with mock.patch.object(lock, 'ask', side_effect=ask), mock.patch.object(suite.time, 'sleep'), \
                mock.patch.object(suite.guard, 'records', return_value=[{'id': 'theirs', 'owner': [1, 1]},
                                                                        {'id': 'mine', 'owner': [suite.os.getpid(), 1]}]), \
                mock.patch.object(suite.guard, 'job_processes', side_effect=lambda i: {'theirs': [(7, 1), (9, 1)],
                                                                                       'mine': [(8, 1)]}[i]), \
                contextlib.redirect_stderr(io.StringIO()) as log:
            lock.release()
        self.assertEqual((asked[0], asked[-1]), ([], ['7']))
        self.assertIn('process 7: putgd --background', log.getvalue())

    def test_a_recipe_waits_out_the_load_but_no_other_limit(self):
        job, clock = contextlib.nullcontext('job'), [0.0]
        run, lock = types.SimpleNamespace(folder='x', told=threading.Event()), types.SimpleNamespace(lost=None)
        def start(*outcomes):
            with mock.patch.object(suite.guard, 'job', side_effect=list(outcomes)), \
                    mock.patch.object(suite.time, 'monotonic', side_effect=lambda: clock[0]), \
                    mock.patch.object(suite.time, 'sleep', side_effect=lambda s: clock.__setitem__(0, clock[0] + s)), \
                    contextlib.ExitStack() as stack:
                return suite.enter_job(stack, run, {'timeout': 60}, lock)
        busy, full = CouldntRun('the load is 4.2 on 4 CPUs'), CouldntRun('too little memory: 5 GiB free')
        self.assertEqual(start(busy, full, job), 'job')
        for refusals in ([CouldntRun('too little disk: 31 GiB free')], [busy] * 200):
            with self.assertRaises(CouldntRun):
                start(*refusals)
        run.told.set()      # nor does it wait once it was stopped
        with self.assertRaises(CouldntRun):
            start(busy, job)


class Verdict(unittest.TestCase):
    """`failed` says the app is wrong, so only an outcome the recipe saw may say it."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.out = Path(temporary.name)
        (self.out / 'frame.png').touch()

    def judge(self, functional='passed', environment=None, finished=True, **row):
        environment = {'observed_build': {'gitCommit': COMMIT}, **(environment or {})}
        row = {'recipe': 'a.one', 'functional': functional, 'frames': [{'path': 'frame.png'}], **row}
        (self.out / 'receipt.json').write_text(json.dumps({'environment': environment, 'interactions': [row]}))
        with mock.patch('tools.lab.surface_driver.collect.require_terminal', side_effect=None if finished else RuntimeError):
            return results.verdict(self.out, 'a.one', COMMIT)

    def test_only_a_seen_outcome_fails(self):
        self.assertEqual(self.judge('failed', cause='outcome', reason='the file is empty'), (FAILED, 'the file is empty'))
        for cause in ('driver', 'blocked', 'shell', 'cleanup', None):
            self.assertEqual(self.judge('failed', cause=cause)[0], COULDNT_RUN, cause)

    def test_a_pass_needs_the_published_build_a_picture_and_a_finished_audit(self):
        self.assertEqual(self.judge(proved='the link opens'), (PASSED, 'the link opens'))
        self.assertEqual(self.judge(environment={'observed_build': {'gitCommit': 'f' * 40}})[0], COULDNT_RUN)
        self.assertEqual(self.judge(environment={'cleanup_errors': ['x']})[0], COULDNT_RUN)
        self.assertEqual(self.judge(environment={'blocked': 'x'})[0], COULDNT_RUN)
        self.assertEqual(self.judge(finished=False)[0], COULDNT_RUN)
        self.assertEqual(self.judge(frames=[])[0], COULDNT_RUN)
        (self.out / 'receipt.json').unlink()
        self.assertEqual(results.verdict(self.out, 'a.one', COMMIT)[0], COULDNT_RUN)

    def test_a_failure_keeps_the_number_of_its_open_issue(self):
        self.judge('failed', cause='outcome', issue=2844)
        self.assertEqual(results.known_issue(self.out, 'a.one'), 2844)
        self.judge('passed', issue=2844)
        self.assertIsNone(results.known_issue(self.out, 'a.one'))

    def test_the_drivers_own_faults_are_not_outcomes(self):
        fixture = RecipeFailed('the server never started')
        fixture.in_setup = True
        for error in (DriverFailed('recipe deadline exceeded'), fixture, KeyError('x'), OSError(), KeyboardInterrupt()):
            self.assertEqual(failure_cause(error), 'driver', repr(error))
        self.assertEqual(failure_cause(RecipeFailed('the clipboard holds another link')), 'outcome')


class Chosen(unittest.TestCase):
    def test_each_package_checks_its_own_recording_engine(self):
        for desktop, package, wanted in (('debian-kde-wayland', 'deb', ['debian13']), ('kubuntu-kde-wayland', 'deb', ['ubuntu26']),
                                         ('mint-cinnamon-x11', 'deb', ['ubuntu24']), ('fedora-gnome-wayland', 'rpm', ['fedora44']),
                                         ('mint-cinnamon-x11', 'appimage', ['appimage']), ('omarchy-hyprland-wayland', 'arch', [])):
            with self.subTest(desktop, package=package):
                self.assertEqual([r.name for r in suite.choose('recording.engine_*', desktop, package=package)],
                                 ['recording.engine_' + name for name in wanted])


class Parked(unittest.TestCase):
    def test_fedora_container_can_run_nightly_checks_without_unparking_everything(self):
        desktop = 'fedora-gnome-wayland'
        with mock.patch.object(suite.desktop_lock, 'in_container', return_value=False):
            self.assertEqual(suite.choose('outcomes.*', desktop), [])
        with mock.patch.object(suite.desktop_lock, 'in_container', return_value=True):
            recipes = suite.choose('outcomes.*', desktop)
            self.assertTrue(recipes)
            for recipe in recipes:
                self.assertIsNone(suite.parked(recipe.name, desktop, 'physical'), recipe.name)
            self.assertTrue(suite.parked('editor.held_modifiers', desktop, 'physical'))

    def test_every_parked_name_is_a_recipe(self):
        """A renamed recipe would silently start again where it can't run, or never start where it can."""
        from tools.lab.surface_driver.run import discover
        names = [recipe.name for recipe in discover('*')]
        for entry in suite.read(suite.PARKED):
            for pattern in (entry['recipe'], *entry.get('except', ())):
                self.assertTrue(suite.fnmatch.filter(names, pattern), pattern)


class Published(unittest.TestCase):
    def write(self, *done, refused=None, **plan):
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            plan = dict(dict(desktop='aurora-kde-wayland', package='appimage', mode='physical', tag='v26.1221.9025-nightly',
                             commit=COMMIT, red=False), **plan)
            (folder / 'run.json').write_text(json.dumps(plan))
            (folder / 'results.json').write_text(json.dumps({'results': [
                dict(dict(recipe='a.one', interactions=['editor.crop'], checks=[], result=PASSED, reason='seen',
                          at='2026-12-22T00:00:00Z'), **row) for row in done]}))
            output = folder / '2026-12-22-aurora.json'
            results.write([folder], output, refused)
            return json.loads(output.read_text())['checks']

    def test_a_result_names_the_version_of_its_check_in_public(self):
        code = 'tools/lab/surface_driver/recipes/keyring.py@' + 'a' * 40
        self.assertEqual([r.get('code') for r in self.write({'recipe': 'a.one', 'code': code}, {'recipe': 'a.two'})], [code, None])

    def test_a_result_says_which_code_made_it_without_naming_its_changed_files(self):
        made_by = dict(commit='a' * 40, changed=['tools/lab/x.py'], files='b' * 64)
        row, copy = self.write({'recipe': 'a.one', 'source': made_by}, {'recipe': 'a.two', 'source': dict(files='b' * 64)})
        self.assertEqual((row['source'], 'source' in copy), (dict(made_by, changed=True), False))
        self.assertEqual(automated.malformed(row), [])
        for wrong in (dict(commit='a' * 40), dict(made_by, changed=['x']), dict(made_by, changed=True, commit='a' * 9), dict(made_by, changed=True, commit=10 ** 39)):
            self.assertTrue(automated.malformed(dict(row, source=wrong)))
        self.assertNotIn('source', automated.load([], automated.read('model.json'), [row])[0])

    def test_private_text_costs_one_result_and_not_the_file(self):
        rows, refused = [dict(recipe='a.one'), dict(recipe='a.two', reason='seen', interactions=['x@example.invalid'])], []
        self.assertEqual([r['recipe'] for r in self.write(*rows, refused=refused)], ['a.one'])
        self.assertEqual(refused, ['a.two'])
        with self.assertRaisesRegex(ValueError, 'private text'):
            self.write(*rows)

    def test_each_check_gets_a_row_and_the_interactions_are_counted_once(self):
        first, second = self.write({'checks': ['editor.crop', 'editor.save']})
        self.assertEqual((first['key'], second['key']), ('editor.crop', 'editor.save'))
        self.assertIn('interactions', first)
        self.assertNotIn('interactions', second)
        # Without the field the map would count the actions that each check requires.
        self.assertEqual([r['interactions'] for r in self.write({'interactions': [], 'checks': ['start.tray', 'editor.crop']})], [[], []])

    def test_a_checks_own_name_may_hold_a_word_that_its_reason_may_not(self):
        named = dict(recipe='destinations.add_credentials', interactions=['destinations.add-credentials'])
        self.assertEqual(len(self.write(named)), 1)
        refused = []
        self.assertEqual(len(self.write(named, dict(recipe='a.two', reason='it shows the credential'), refused=refused)), 1)
        self.assertEqual(refused, ['a.two'])
        for more in (dict(reason='it shows the credential'), dict(recipe='destinations.lost_credentials'),
                     dict(interactions='credential'), dict(interactions={'x': 'credential'})):
            with self.assertRaisesRegex(ValueError, 'private text: credential'):
                self.write(dict(named, **more))

    def test_a_red_run_keeps_only_what_failed(self):
        rows = self.write({}, {'recipe': 'a.two', 'result': FAILED}, {'recipe': 'a.three', 'result': COULDNT_RUN}, red=True)
        self.assertEqual([(r['recipe'], r['red']) for r in rows], [('a.two', True)])

    def test_a_failure_made_right_after_the_pass_stands_beside_it(self):
        rows = self.write({}, {'red': True, 'result': FAILED}, {'recipe': 'a.two'}, {'recipe': 'a.two', 'red': True})
        self.assertEqual([(r['recipe'], r['result'], r.get('red')) for r in rows],
                         [('a.one', PASSED, None), ('a.one', FAILED, True), ('a.two', PASSED, None)])

    def test_the_display_scale_is_part_of_the_result(self):
        self.assertEqual(self.write({}, scale=125)[0]['scale'], 125)
        self.assertNotIn('scale', self.write({}, scale=100)[0])

    def test_sentences_name_no_folder_or_address(self):
        text = results.sentence('wrote /home/someone/work/x.png from 192.168.68.71\n twice')
        self.assertNotRegex(text, r'someone|192\.168|\n')
        with self.assertRaises(ValueError):
            self.write({'reason': 'read /home/someone/x'})


class Batch(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name).resolve()
        recipes = [dict(name=name, interactions=[], checks=[], timeout=1) for name in ('a.one', 'a.two', 'a.three', 'a.four')]
        plan = dict(tag='v1', commit=COMMIT, desktop='aurora-kde-wayland', mode='physical', host='aurora-amd', package='appimage',
                    asset='x', red=False, parked=False, recipes=recipes)
        with mock.patch.object(suite, 'BASE', self.base):
            self.run_ = suite.Run.create(plan)

    def reset(self):
        return None

    def execute(self, answers, parked=(), guarded=False, most=None):
        """Run the batch with these recipe results; returns (exit code, recipes started)."""
        started = []

        def attempt(run, recipe, *_):
            name = recipe['name'] + (' broken' if recipe.get('red') else '')
            started.append(name)
            answer = answers[name]
            if isinstance(answer, BaseException):
                raise answer
            return suite.finished(recipe, *answer, seconds=1)

        class Desktop:
            lost, session = None, 's'
            def __init__(self, *_): pass
            def __enter__(self): return self
            def __exit__(self, *_): pass

        with contextlib.ExitStack() as stack:
            for name, value in dict(attempt=attempt, Lock=Desktop, published=lambda *_: (None, COMMIT), programs=lambda *_: (None, {}),
                                    tidy_desktop=lambda *_: None, parked=lambda name, *_: name in parked).items():
                stack.enter_context(mock.patch.object(suite, name, value))
            if not guarded:
                stack.enter_context(mock.patch.object(suite.guard, 'job', lambda *_, **__: contextlib.nullcontext(mock.Mock())))
            stack.enter_context(mock.patch.object(suite.guard, 'graphics_reset', self.reset))
            stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
            return suite.execute(suite.Run(self.run_.folder), most=most), started

    def test_a_result_names_the_version_of_its_recipe(self):
        place = mock.Mock()
        place.session.side_effect = suite.CouldntRun('no room')
        done = suite.attempt(self.run_, dict(name='editor.undo', interactions=['editor.undo'], checks=[], timeout=1), place, None)
        self.assertEqual((done['result'], done['reason']), (COULDNT_RUN, 'no room'))
        self.assertRegex(done['code'], r'^tools/lab/surface_driver/recipes/editor\.py@[0-9a-f]{40}$')
        self.assertRegex(done['source']['files'], '^[0-9a-f]{64}$')
        # A run may be resumed by code that no longer has the recipe; the others still get their turn.
        done = suite.attempt(self.run_, dict(name='gone.away', interactions=[], checks=['x.y'], timeout=1), place, None)
        self.assertEqual((done['result'], 'code' in done), (COULDNT_RUN, False))

    def test_the_library_for_encrypted_albums_does_not_push_out_what_the_driver_was_lent(self):
        for mode, lent, wanted in (('guest', {'PYTHONPATH': '/qt'}, '/qt:/mcp'), ('guest', {}, '/mcp'), ('physical', {'PYTHONPATH': '/qt'}, '/qt')):
            place, job = mock.Mock(), mock.Mock()
            place.session.return_value = contextlib.nullcontext(([], lent))
            self.run_.plan.update(mode=mode, catalog='c')
            with mock.patch.object(suite, 'reads_albums', lambda: {'PYTHONPATH': Path('/mcp')}):
                suite.attempt(self.run_, dict(name='editor.undo', interactions=['editor.undo'], checks=[], timeout=1), place, job)
            self.assertEqual(job.run.call_args.kwargs['env']['PYTHONPATH'], wanted, (mode, lent))
            # On a real desktop put.gd runs as it does for a person, not under nice.
            self.assertEqual(job.run.call_args.kwargs['lowered'], mode == 'guest')
        # Nor in a round: d69's own worker is a child of that service.
        self.assertNotRegex((ROOT / 'tools/lab/putgd-map-round.service').read_text(), '(?m)^Nice=')

    def test_one_broken_recipe_does_not_stop_the_others(self):
        good, bad = (PASSED, 'seen'), (COULDNT_RUN, 'its window never opened')
        code, started = self.execute({'a.one': bad, 'a.two': good, 'a.three': (FAILED, 'x'), 'a.four': good}, parked=('a.two',))
        self.assertEqual((code, started), (0, ['a.one', 'a.three', 'a.four']))

    def test_two_in_a_row_with_one_cause_stop_the_batch_and_run_again(self):
        same = {name: (COULDNT_RUN, "control '%s' is missing" % name) for name in ('a.two', 'a.three')}
        good = (PASSED, 'seen')
        code, started = self.execute({'a.one': good, **same})
        self.assertEqual((code, started), (75, ['a.one', 'a.two', 'a.three']))
        code, started = self.execute(dict.fromkeys(('a.two', 'a.three', 'a.four'), good))
        self.assertEqual((code, started), (0, ['a.two', 'a.three', 'a.four']))

    def test_no_check_starts_after_a_reset_of_the_graphics_chip(self):
        self.reset = lambda: next(resets)
        resets, good = iter([None, 'the graphics chip was reset']), (PASSED, 'seen')
        self.assertEqual(self.execute({'a.one': good, 'a.two': good}), (75, ['a.one']))
        self.assertEqual([r['recipe'] for r in suite.Run(self.run_.folder).results], ['a.one'])
        resets = iter([None] * 3)      # KWin was started again
        self.assertEqual(self.execute({'a.two': good, 'a.three': good, 'a.four': good}), (0, ['a.two', 'a.three', 'a.four']))

    def test_a_check_has_no_result_if_the_graphics_chip_was_reset_meanwhile(self):
        recipe = dict(name='editor.undo', interactions=['editor.undo'], checks=[], timeout=1)
        run, lock = mock.Mock(folder=self.run_.folder, plan=dict(self.run_.plan, catalog='c')), mock.Mock(session='s')
        run.session.side_effect = lambda: contextlib.nullcontext(self.base / 'root')
        for reset, result in ((None, (PASSED, 'seen')), ('the graphics chip was reset', (COULDNT_RUN, 'the graphics chip was reset'))):
            with mock.patch.object(suite.guard, 'graphics_reset', return_value=reset), mock.patch.object(suite.results, 'verdict', return_value=(PASSED, 'seen')), \
                    mock.patch.object(suite.results, 'known_issue', return_value=None):
                done = suite.attempt(run, recipe, suite.Here(run, lock, self.base), mock.Mock())
            self.assertEqual((done['result'], done['reason']), result)

    def test_a_run_can_give_others_a_turn(self):
        good = (PASSED, 'x')
        self.assertEqual(self.execute({'a.one': good}, most=1), (75, ['a.one']))
        self.assertEqual(self.execute({'a.two': good, 'a.three': good}, most=2), (75, ['a.two', 'a.three']))
        self.assertEqual(self.execute({'a.four': good}, most=1), (0, ['a.four']))

    def test_a_stopped_run_carries_on_with_the_recipe_it_was_in(self):
        good = (PASSED, 'seen')
        with self.assertRaises(KeyboardInterrupt):
            self.execute({'a.one': good, 'a.two': KeyboardInterrupt()})
        self.assertEqual(self.execute(dict.fromkeys(('a.two', 'a.three', 'a.four'), good))[1], ['a.two', 'a.three', 'a.four'])

    def test_a_stop_wins_over_a_clean_up_that_fails(self):
        """SIGTERM arrives in the second recipe, and the clean-up on the way out raises its own error."""
        script = '''if True:
            import contextlib, os, signal, subprocess, sys
            from pathlib import Path
            from unittest import mock
            from tools.lab.map_suite import suite

            class Desktop:
                lost = None
                def passed(self): pass
                @contextlib.contextmanager
                def job(self, recipe): yield mock.Mock(run=lambda *_, **__: self.started(recipe['name']))
                @contextlib.contextmanager
                def session(self, run):
                    try: yield [], {}
                    finally: raise subprocess.TimeoutExpired('wl-copy', 10)
                def started(self, name):
                    print('started', name, flush=True)
                    if name == 'a.two': os.kill(os.getpid(), getattr(signal, sys.argv[2]))

            with mock.patch.multiple(suite, published=lambda *_: (None, sys.argv[3]), parked=lambda *_: None, BASE=Path(sys.argv[1]),
                                     this_desktop=lambda *_: contextlib.nullcontext(Desktop()), recipe_version=lambda name: name), \\
                    mock.patch.object(suite.guard, 'machine'):
                sys.exit(suite.main(['run', '--resume', sys.argv[1], '--in-a-row', '9']))
        '''
        suite.nightly.save(self.run_.folder / 'run.json', dict(self.run_.plan, catalog='x'))
        for number in ('SIGTERM', 'SIGINT'):
            (self.run_.folder / 'results.json').unlink(missing_ok=True)
            done = subprocess.run([sys.executable, '-c', script, str(self.run_.folder), number, COMMIT], cwd=ROOT, capture_output=True,
                                  text=True, timeout=60)
            self.assertEqual([line for line in done.stdout.splitlines() if line.startswith('started')], ['started a.one', 'started a.two'],
                             done.stdout + done.stderr)
            self.assertIn('stopped; carry on with --resume', done.stdout)
            self.assertEqual(done.returncode, 75)
            # The first one keeps its result; the one that was stopped has none, so it runs again.
            self.assertEqual([r['recipe'] for r in suite.Run(self.run_.folder).results], ['a.one'])

    def test_a_pass_that_needs_its_failure_is_broken_on_purpose_right_after_it(self):
        plan = self.run_.plan
        for recipe in plan['recipes']:
            recipe['prove'] = recipe['name'] != 'a.four'
        suite.nightly.save(self.run_.folder / 'run.json', plan)
        answers = {'a.one': (PASSED, 'x'), 'a.one broken': (FAILED, 'x'), 'a.two': (FAILED, 'x'), 'a.three': (PASSED, 'x'),
                   'a.three broken': KeyboardInterrupt(), 'a.four': (PASSED, 'x')}
        # Not even the end of a turn comes between the two.
        self.assertEqual(self.execute(answers, most=1), (75, ['a.one', 'a.one broken']))
        with self.assertRaises(KeyboardInterrupt):
            self.execute(answers)
        answers['a.three broken'] = (PASSED, 'x')   # it is not tried again
        self.assertEqual(self.execute(answers), (0, ['a.three broken', 'a.four']))
        done = suite.Run(self.run_.folder)
        self.assertEqual([(r['recipe'], r['result'], r.get('red')) for r in done.results], [
            ('a.one', PASSED, None), ('a.one', FAILED, True), ('a.two', FAILED, None), ('a.three', PASSED, None),
            ('a.three', PASSED, True), ('a.four', PASSED, None)])
        self.assertEqual(done.left(), [])

    def test_a_machine_without_room_is_no_result(self):
        with mock.patch.object(suite.guard, 'job', side_effect=CouldntRun('too little disk')):
            code, started = self.execute({}, guarded=True)
        self.assertEqual((code, started, suite.Run(self.run_.folder).results), (75, [], []))


class Package(unittest.TestCase):
    def test_each_builder_takes_the_package_that_the_installer_picks(self):
        """The lab machines' own /etc/os-release, against the files of the release v26.1221.9027."""
        released = {'debian13-x86_64.deb', 'ubuntu24.04-x86_64.deb', 'ubuntu26.04-x86_64.deb', 'fedora44-x86_64.rpm',
                    'fedora45-x86_64.rpm', 'archlinux-x86_64.pkg.tar.zst', 'x86_64.AppImage'}
        with tempfile.TemporaryDirectory() as base:
            release, ostree = Path(base) / 'os-release', Path(base) / 'ostree-booted'
            def pick(package, *lines):
                release.write_text('\n'.join(lines) + '\n')
                return suite.asset_name(package, release, ostree)
            mint = ('ID=linuxmint', 'ID_LIKE="ubuntu debian"', 'VERSION_ID="22.3"', 'UBUNTU_CODENAME=noble')
            found = [pick('deb', *mint),
                     pick('deb', 'VERSION_ID="13"', 'ID=debian'),
                     pick('deb', 'VERSION_ID="26.04"', 'ID=ubuntu', 'ID_LIKE=debian', 'UBUNTU_CODENAME=resolute'),
                     pick('rpm', 'ID=fedora', 'VERSION_ID=45', 'VARIANT_ID=workstation'),
                     pick('arch', 'ID=omarchy', 'ID_LIKE=arch')]
            self.assertEqual(found, ['ubuntu24.04-x86_64.deb', 'debian13-x86_64.deb', 'ubuntu26.04-x86_64.deb',
                                     'fedora45-x86_64.rpm', 'archlinux-x86_64.pkg.tar.zst'])
            self.assertLessEqual(set(found), released)
            with self.assertRaisesRegex(CouldntRun, 'no rpm package'):
                pick('rpm', *mint)
            aurora = ('ID=aurora', 'ID_LIKE="fedora"', 'VERSION_ID=45')
            with self.assertRaisesRegex(CouldntRun, 'no rpm package'):
                pick('rpm', *aurora)
            self.assertEqual(pick('appimage', *aurora), 'x86_64.AppImage')
            ostree.touch()   # an image-based Fedora takes the AppImage, as the installer decides
            with self.assertRaisesRegex(CouldntRun, 'no rpm package'):
                pick('rpm', 'ID=fedora', 'VERSION_ID=45')

    def test_a_package_that_is_not_the_released_one_is_refused(self):
        with tempfile.TemporaryDirectory() as base, mock.patch.object(suite, 'BASE', Path(base)):
            kept = Path(base) / 'builds/v1/x86_64.AppImage'
            kept.mkdir(parents=True)
            (kept / 'putgd-1-x86_64.AppImage').write_bytes(b'other bytes')
            (kept / 'SHA256SUMS').write_text('0' * 64 + '  putgd-1-x86_64.AppImage\n')
            (kept / 'release-builds.json').write_text('{}')
            with self.assertRaises(CouldntRun):
                suite.published('v1', 'x86_64.AppImage')


class LentKeyring(unittest.TestCase):
    """A desktop without gnome-keyring gets its own system's package, unpacked and not installed."""

    def lent(self, base, **programs):
        folder = base / 'bin'
        folder.mkdir()
        for name in ('sh', 'mkdir', 'touch', 'cat'):
            (folder / name).symlink_to(shutil.which(name))
        for name, text in programs.items():
            (folder / name.replace('_', '-')).write_text('#!/bin/sh\n' + text)
            (folder / name.replace('_', '-')).chmod(0o755)
        with mock.patch.dict(os.environ, PATH=str(folder)), mock.patch.object(suite, 'BASE', base):
            return suite.keyring()

    def test_kubuntu_takes_ubuntus_packages(self):
        fetch = 'echo "$@" >>%s/asked\nshift 2\nfor p; do touch "$p.deb"; done\n'
        unpack = '[ "$1 $3" = "-x ." ] && mkdir -p usr/bin && printf "#!/bin/sh\\necho \\$LD_LIBRARY_PATH \\$@\\n" >usr/bin/gnome-keyring-daemon\n'
        with tempfile.TemporaryDirectory() as base:
            base = Path(base)
            shim = self.lent(base, apt_get=fetch % base, dpkg_deb=unpack)['gnome-keyring-daemon']
            self.assertEqual((base / 'asked').read_text(), 'download -q gnome-keyring libgck-1-0 libgcr-base-3-1\n')
            root = base / 'borrowed/keyring'
            self.assertEqual(shim, '#!/bin/sh\nLD_LIBRARY_PATH=%s/usr/lib/x86_64-linux-gnu exec %s/usr/bin/gnome-keyring-daemon "$@"\n' % (root, root))
            self.assertTrue((root / 'usr/bin/gnome-keyring-daemon').is_file())

    def test_a_desktop_that_has_one_or_no_such_packages_is_left_alone(self):
        for programs in (dict(apt_get='exit 1', gnome_keyring_daemon=''), dict(dnf='exit 1', gnome_keyring_daemon=''), {}):
            with self.subTest(programs), tempfile.TemporaryDirectory() as base:
                self.assertEqual(self.lent(Path(base), **programs), {})

    def test_packages_that_cannot_be_fetched_are_named(self):
        with tempfile.TemporaryDirectory() as base, self.assertRaisesRegex(CouldntRun, 'gnome-keyring and libgck-1-0'):
            self.lent(Path(base), apt_get='exit 100')


class McpLibraries(unittest.TestCase):
    def test_no_shim_needs_a_program_that_nixos_does_not_have(self):
        first_lines = re.findall(r"#!([^\\\n]+)", Path(suite.__file__).read_text())
        self.assertLessEqual(set(first_lines), {'/bin/sh', '/usr/bin/env python3', '/usr/bin/env bash'})

    def test_the_lock_file_has_a_wheel_of_everything_for_each_desktops_python(self):
        packages = tomllib.loads((ROOT / 'tools/mcp/uv.lock').read_text())['package']
        names = {p['name']: p for p in packages}
        for version in (312, 313, 314, 315):
            for name, package in names.items():
                if name not in ('putgd-mcp', 'pywin32'):
                    self.assertIsNotNone(suite.wheel_for(package, version), (name, version))
            self.assertIn('-cp%d-cp%d-manylinux' % (version, version), suite.wheel_for(names['pydantic-core'], version)['url'])


class Sweep(unittest.TestCase):
    def test_only_this_runs_private_folder_is_removed(self):
        with tempfile.TemporaryDirectory() as base:
            base = Path(base).resolve()
            mine, other = base / 's/1234', base / 'keep'
            for folder in (mine, other):
                folder.mkdir(parents=True)
            settings = mine / 'config/putgd'
            settings.mkdir(parents=True)
            (settings / 'config.json').write_text('{}')
            (settings / 'elsewhere').symlink_to(other)
            settings.chmod(0o500)  # as a check of settings that can't be saved leaves it
            other.chmod(0o500)
            with mock.patch.multiple(suite, BASE=base, clear_clipboard=lambda: None, path_units=set):
                before = {'units': []}
                with self.assertRaises(CouldntRun):
                    suite.sweep(other, before)
                (base / 's/link').symlink_to(other)
                with self.assertRaises(CouldntRun):
                    suite.sweep(base / 's/link', before)
                suite.sweep(mine, before)
            self.assertEqual(other.stat().st_mode & 0o777, 0o500)
            self.assertFalse(mine.exists())


    def test_a_screen_reader_that_a_check_switched_on_is_off_again_even_after_a_crash(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder).resolve()
            settings, tool = folder / 'settings', folder / 'bin/gsettings'
            settings.mkdir()
            tool.parent.mkdir()
            # A desktop with GNOME's settings and without Cinnamon's; its own file stands for each setting.
            # A read-only one can't be changed, and like the real tool this one still says it went well.
            tool.write_text('#!/bin/sh\nf="%s/$2.$3"\n[ -f "$f" ] || exit 1\n[ $1 = get ] && cat "$f" || [ ! -w "$f" ] || echo "$4" >"$f"\n'
                            % settings)
            tool.chmod(0o755)
            reader, toolkit = (settings / ('org.gnome.desktop' + name) for name in ('.a11y.applications.screen-reader-enabled',
                                                                                '.interface.toolkit-accessibility'))
            reader.write_text('false\n')
            toolkit.write_text('true\n')
            (folder / 'run').mkdir()
            (folder / 'run/run.json').write_text('{}')
            environment = dict(os.environ, PATH='%s:%s' % (tool.parent, os.environ['PATH']))
            with mock.patch.dict(os.environ, environment), mock.patch.multiple(
                    suite, BASE=folder, READER_KEPT=folder / 'kept.json', clear_clipboard=lambda: None, path_units=set,
                    desktop_environment=lambda: (environment, None)):
                for crashes in (False, True):
                    run = suite.Run(folder / 'run')
                    session = run.session()
                    session.__enter__()
                    reader.write_text('true\n')
                    if crashes:   # another process clears up after it
                        suite.Run(folder / 'run').clear()
                    session.__exit__(None, None, None)
                    self.assertEqual([p.read_text() for p in (reader, toolkit)], ['false\n', 'true\n'])
                    self.assertEqual(sorted(settings.iterdir()), sorted([reader, toolkit]))
                # Something else in the clearing up fails: the next start clears up again, but the reader is off already.
                session = run.session()
                session.__enter__()
                reader.write_text('true\n')
                with mock.patch.object(suite, 'sweep', side_effect=subprocess.TimeoutExpired('wl-copy', 10)):
                    self.assertRaises(subprocess.TimeoutExpired, session.__exit__, None, None, None)
                self.assertEqual(reader.read_text(), 'false\n')
                self.assertTrue((run.folder / 'current.json').exists())
                run.clear()
                # One setting can't be put back: the others are, and the next run knows what is left, wherever it keeps its files.
                session = run.session()
                session.__enter__()
                reader.write_text('true\n')
                toolkit.write_text('false\n')
                reader.chmod(0o400)
                with self.assertRaisesRegex(CouldntRun, 'screen reader: org.gnome.desktop.a11y.applications screen-reader-enabled$'):
                    session.__exit__(None, None, None)
                self.assertEqual([p.read_text() for p in (reader, toolkit)], ['true\n', 'true\n'])
                reader.chmod(0o600)
                with mock.patch.object(suite, 'BASE', folder / 'round'):
                    with suite.Run.create({'desktop': 'x'}).session():
                        self.assertEqual(reader.read_text(), 'false\n')
                        reader.write_text('true\n')
                self.assertEqual(reader.read_text(), 'false\n')
                self.assertFalse((folder / 'kept.json').exists())

    def test_the_clean_up_gives_the_desktop_back_only_when_its_run_is_gone(self):
        gone = subprocess.Popen(['true'])
        gone.wait()
        alive = [os.getpid(), suite.guard.processes()[os.getpid()][0]]
        with tempfile.TemporaryDirectory() as folder:
            suite.nightly.save(Path(folder) / 'run.json', {'host': 'k72'})
            for owner, error, released in ((alive, None, False), ([gone.pid, '1'], None, True), ([gone.pid, '1'], CouldntRun('x'), True)):
                suite.nightly.save(Path(folder) / 'current.json', {'root': '/nowhere', 'units': [], 'owner': owner})
                with (mock.patch.object(suite, 'Lock') as lock, mock.patch.object(suite, 'sweep', side_effect=error),
                      mock.patch.object(suite, 'put_reader_back'),
                      contextlib.nullcontext() if error is None else self.assertRaises(CouldntRun)):
                    suite.main(['clear', folder])
                self.assertEqual(lock.return_value.release.called, released)

    def test_a_process_whose_environment_may_not_be_read_is_known_by_its_command_line(self):
        """NixOS starts the keyring service with a capability, and five of them outlived their checks (#3438)."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve() / '1c83'
            started = []
            for argument in ('--control-directory=%s/fx-1/control' % root, '--control-directory=%s0/fx-1/control' % root, 'nothing'):
                started.append(subprocess.Popen([sys.executable, '-c', 'import time; print(flush=True); time.sleep(60)', argument], stdout=subprocess.PIPE))
                self.addCleanup(started[-1].stdout.close)
                self.addCleanup(started[-1].wait)
                self.addCleanup(started[-1].kill)
                started[-1].stdout.readline()
            read, refused = Path.read_bytes, {'/proc/%d/environ' % p.pid for p in started}

            def read_bytes(path):
                if str(path) in refused:
                    raise PermissionError(path)
                return read(path)
            with mock.patch.object(Path, 'read_bytes', read_bytes):
                self.assertEqual(suite.session_processes(root), [started[0].pid])
            self.assertEqual(suite.session_processes(root), [], 'one whose environment can be read is known by that alone')

    def test_podmans_shared_processes_are_never_stopped(self):
        """Other people's containers live in them, even when a check happened to start them."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            running = {}
            for name in ('catatonit', 'conmon', 'podman', 'putgd'):
                # It names itself: a renamed copy of a system program may refuse to start (Ubuntu 26.04's sleep does).
                running[name] = subprocess.Popen([sys.executable, '-c', 'import sys, time\n'
                                                  'open("/proc/self/comm", "w").write(sys.argv[1])\ntime.sleep(60)', name],
                                                 env=dict(os.environ, XDG_RUNTIME_DIR='%s/runtime' % root))
                self.addCleanup(running[name].wait)
                self.addCleanup(running[name].kill)
            deadline = time.monotonic() + 5
            while any(Path('/proc/%d/comm' % p.pid).read_text().strip() != n for n, p in running.items()):
                self.assertLess(time.monotonic(), deadline)
            self.assertEqual(suite.session_processes(root), [running['putgd'].pid])
            table = suite.guard.processes()
            everyone = [(p.pid, table[p.pid][0]) for p in running.values()]
            self.assertEqual(suite.guard.stop(lambda: [row for row in everyone if suite.guard.alive(*row)]), [])
            self.assertEqual({n for n, p in running.items() if p.poll() is None}, {'catatonit', 'conmon', 'podman'})


class LeftNotifications(unittest.TestCase):
    """What an earlier run left on a real desktop's screen, before the first check of the next one."""

    def clear(self, shown, stays=(), server='mako', takes=0.0, slow=(), breaks=None, caps=()):
        """(what is left, what the run says, why it stops) after the clean-up of a desktop that shows SHOWN: {number: program}.
        SERVER shows its notifications, and makoctl is installed whoever that is. Each call TAKES seconds; one of the SLOW words doesn't
        answer in time; list BREAKS: what it prints and its exit status."""
        clock, said, self.looks = [0.0], io.StringIO(), []

        def run(command, timeout=None, check=False, **_):
            if command[0] == suite.PYTHON or command[0] == 'sudo':
                if '-c' in command and command[0] == suite.PYTHON:
                    self.looks.append(command[2])
                    return types.SimpleNamespace(stdout=caps[len(self.looks) - 1] if caps else 'plain')
                return types.SimpleNamespace(stdout='')
            if command[0] == 'busctl':
                self.assertIn('org.freedesktop.Notifications', command)
                return types.SimpleNamespace(returncode=0 if server else 1, stdout='u 4100\n' if server else '')
            self.assertLessEqual(timeout, 10)
            clock[0] += takes
            if command[1] in slow:
                clock[0] += timeout
                raise subprocess.TimeoutExpired(command, timeout, output=b'private words')
            if command[1] == 'list':
                out, status = breaks or (json.dumps([{'id': n, 'app_name': who, 'summary': 'private words'} for n, who in shown.items()]), 0)
                if status and check:
                    raise subprocess.CalledProcessError(status, command, output=out)
                return types.SimpleNamespace(stdout=out, returncode=status)
            self.assertEqual(command[1:3], ['dismiss', '-n'])
            if int(command[3]) not in stays:
                del shown[int(command[3])]
            return types.SimpleNamespace(stdout='', returncode=0)
        with (mock.patch.object(suite, 'desktop_environment', lambda: ({'HYPRLAND_INSTANCE_SIGNATURE': 'x'}, None)), mock.patch.object(suite.shutil, 'which', lambda name: '/bin/' + name),
              mock.patch.object(suite, 'program_of', lambda pid: {4100: server}[pid], create=True), mock.patch.object(suite.subprocess, 'run', run),
              mock.patch.object(suite.time, 'monotonic', lambda: clock[0]), mock.patch.object(suite.time, 'sleep', lambda s: clock.__setitem__(0, clock[0] + s)),
              contextlib.redirect_stdout(said)):
            try:
                suite.tidy_desktop()
            except CouldntRun as error:
                self.assertNotIn('private words', ''.join(traceback.format_exception(error)))
                self.seconds = clock[0]
                return shown, said.getvalue(), str(error)
        self.seconds = clock[0]
        return shown, said.getvalue(), None

    def test_put_gds_own_are_closed_and_counted_however_high_their_number(self):
        # NixOS, 2026-12-23: numbers 3937 to 3947 lay over the review window, and only 1 to 1999 were ever closed.
        left, said, problem = self.clear({3937: 'put.gd', 3939: 'putgd', 3947: 'put.gd'})      # putgd: what Qt calls the tray's
        self.assertEqual((left, problem), ({}, None))
        self.assertIn("closed 3 of put.gd's notifications", said)

    def test_another_programs_is_never_closed_and_the_run_says_whose_is_in_the_way(self):
        left, said, problem = self.clear({7: 'put.gd', 8: 'Backup'})
        self.assertEqual((left, problem), ({8: 'Backup'}, 'a notification stays on the screen, from Backup'))
        self.assertIn('closed 1 of', said)

    def test_one_of_put_gds_that_stays_stops_the_run(self):
        left, said, problem = self.clear({7: 'put.gd'}, stays=(7,))
        self.assertEqual((left, problem), ({7: 'put.gd'}, 'a notification stays on the screen, from put.gd'))
        self.assertIn('closed 0 of', said)

    def test_only_a_desktop_whose_notifications_are_makos_asks_it(self):
        # makoctl is installed there too. With another server, or none, it prints nothing.
        for server in ('dunst', 'quickshell', None):
            self.assertEqual(self.clear({7: 'put.gd'}, server=server, breaks=('', 1)), ({7: 'put.gd'}, '', None))
            self.assertIn('CloseNotification', self.looks[0])

    def test_after_mako_nothing_is_closed_by_its_number(self):
        # It would close another program's too. Caps Lock is looked at once more after it was turned off.
        self.assertEqual(self.clear({7: 'put.gd'}, caps=('caps', 'plain'))[2], None)
        self.assertEqual(len(self.looks), 2)
        for script in self.looks:
            self.assertNotIn('CloseNotification', script)
            self.assertNotIn("'Notify'", script)
            self.assertIn('get_caps_lock_state', script)

    def test_a_mako_that_does_not_answer_stops_the_run_with_words_of_its_own(self):
        for how in ({'slow': ('list',)}, {'breaks': ('', 0)}, {'breaks': ('[]', 1)}, {'breaks': ('{"private words"', 0)}, {'breaks': ('["private words"]', 0)}):
            self.assertEqual(self.clear({7: 'put.gd'}, **how)[2], 'the desktop did not say which notifications are on the screen')
        self.assertEqual(self.clear({7: 'put.gd'}, slow=('dismiss',))[2], 'the desktop did not close an old notification in time')

    def test_many_old_ones_do_not_hold_the_run_up(self):
        problem = self.clear({number: 'put.gd' for number in range(500)}, takes=.5)[2]
        self.assertEqual(problem, 'a notification stays on the screen, from put.gd')
        self.assertLess(self.seconds, 15)

    def test_the_other_desktops_close_back_from_the_newest_number(self):
        # Nothing there says whose a notification is, so each is closed by its number, also after the desktop has counted past 2000.
        for newest, closed in ((3947, (3947, 1948)), (12, (12, 1)), (None, (2000, 1))):
            asked = []
            class Bus:
                def call_sync(self, *arguments):
                    if newest is None:
                        raise OSError
                    return types.SimpleNamespace(unpack=lambda: (newest,))

                def call(self, *arguments):
                    asked.append(arguments[4][0])
                def flush_sync(self):
                    asked.append('sent')
            # The script imports its library itself. Without these two it would clear the desktop of whoever runs this test.
            fake = types.SimpleNamespace(GLib=types.SimpleNamespace(Variant=lambda kind, value: value, Error=OSError),
                                         Gio=mock.Mock(bus_get_sync=lambda kind: Bus()), Gtk=None)
            with mock.patch.dict(sys.modules, {'gi': types.SimpleNamespace(repository=fake, require_version=lambda *_: None), 'gi.repository': fake}):
                exec(suite.CLOSE_OLD, {})
            self.assertEqual(asked.pop(), 'sent')
            self.assertEqual((asked[0], asked[-1]), closed)


class DesktopEntries(unittest.TestCase):
    def test_a_machines_own_entry_is_neither_replaced_nor_removed(self):
        with tempfile.TemporaryDirectory() as home:
            home = Path(home).resolve()
            sessions, applications = home / 'work/map-suite/s', home / '.local/share/applications'
            private, tools = sessions / '1234/fx-1/data/applications', home / 'tools'
            for folder in (applications, private, tools):
                folder.mkdir(parents=True)
            (applications / 'putgd-own.desktop').write_text('own')
            for name in ('putgd-own.desktop', 'putgd-new.desktop'):
                (private / name).write_text('copy')
            (tools / 'systemd-run').write_text('#!/bin/sh\n')
            (tools / 'systemd-run').chmod(0o755)
            wrapper = suite.KWIN_ENTRIES.replace('SESSIONS', str(sessions))
            environment = dict(HOME=str(home), XDG_DATA_HOME=str(private.parent), PATH='%s:/usr/bin:/bin' % tools)
            for _ in range(2):   # the app may ask again
                subprocess.run(['sh', '-c', wrapper], env=environment, check=True)
            self.assertEqual((applications / 'putgd-own.desktop').read_text(), 'own')
            self.assertEqual((applications / 'putgd-new.desktop').read_text(), 'copy')
            self.assertTrue((sessions / '1234.refused').exists())
            with (mock.patch.multiple(suite, BASE=home / 'work/map-suite', HOME=home, clear_clipboard=lambda: None, path_units=set),
                  mock.patch.object(suite.subprocess, 'run')):
                suite.sweep(sessions / '1234', {'units': []})
            self.assertEqual([p.name for p in applications.iterdir()], ['putgd-own.desktop'])
            self.assertEqual(list(sessions.iterdir()), [])


class Driver(unittest.TestCase):
    def context(self, red, action):
        context = object.__new__(DriverContext)
        context.red, context.broken = red, False
        context.recipe = types.SimpleNamespace(name='a.one', red=action)
        context.notes = []
        context.evidence = types.SimpleNamespace(redactor=types.SimpleNamespace(exception=str))
        context.note = context.notes.append
        return context

    def test_the_real_thing_is_broken_once_and_only_when_asked(self):
        broken = []
        context = self.context(True, lambda ctx: broken.append(1))
        context.break_here()
        context.break_here()
        self.context(False, lambda ctx: broken.append(2)).break_here()
        self.assertEqual(broken, [1])

    def test_a_break_that_did_not_work_is_no_red_run(self):
        def action(ctx):
            raise RecipeFailed('nothing to break')
        with self.assertRaises(RecipeBlocked):
            self.context(True, action).break_here()

    def test_a_known_app_bug_fails_as_an_outcome_and_keeps_its_issue(self):
        context = self.context(False, None)
        context.proved, context.evidence.redactor.text = [], str
        context.expect(True, 'the window opens', issue=2844)
        with self.assertRaises(RecipeFailed) as caught:
            context.expect(False, 'the window closes', issue=2844)
        self.assertEqual((failure_cause(caught.exception), caught.exception.issue), ('outcome', 2844))
        self.assertEqual(context.proved, ['the window opens'])
        self.assertEqual(result_sentence(str(caught.exception), caught.exception), 'Expected: the window closes')

    def test_a_failure_that_says_what_went_wrong_keeps_its_words(self):
        context = self.context(False, None)
        context._deadline, context._recipe_ends, context._check_time = float('inf'), None, lambda: None
        with self.assertRaises(RecipeFailed) as caught:
            context.wait(lambda: False, 'the file is saved', timeout=0)
        self.assertEqual(result_sentence(str(caught.exception), caught.exception), 'Expected: the file is saved')
        self.assertEqual(result_sentence('the picture is empty', RecipeFailed('the picture is empty')), 'the picture is empty')
        self.assertIsNone(result_sentence(None, None))

    def test_a_control_below_the_visible_part_of_its_panel_is_wheeled_into_view(self):
        def find(*rects):
            answers, wheel = iter(rects), []
            def live(*_):
                rect = next(answers)
                if not (100 <= rect[1] and rect[1] + rect[3] <= 500 and rect[0] >= 0):
                    raise RecipeBlocked("control: RuntimeError: owned live control is clipped by ancestor 'split pane' "
                                        'at [0, 100, 900, 400], itself at %s' % rect)
                return rect
            context = self.context(False, None)
            context._live_control = live
            context._map_geometry = lambda geometry: dict(geometry, head=0, scale=2)
            context.scroll = lambda x, y, clicks, head: wheel.append((x, y, clicks))
            with mock.patch('tools.lab.surface_driver.context.time.sleep'):
                return context._scrolled_control('applyCrop', 'editor', {}, []), wheel
        self.assertEqual(find([600, 550, 200, 30], [600, 450, 200, 30]), ([600, 450, 200, 30], [(1624, 600, -1)]))
        self.assertEqual(find([600, 50, 200, 30], [600, 120, 200, 30])[1], [(1624, 600, 1)])
        with self.assertRaises(RecipeBlocked):   # cut off sideways: no wheel helps
            find([-20, 200, 200, 30])

    def test_a_click_scrolls_only_when_the_run_asked_for_it(self):
        """Tier 1 clicks through the same driver, and a cut-off control must go on failing there."""
        for profile, scrolls in (({}, False), ({'scroll_into_view': False}, False), ({'scroll_into_view': True}, True)):
            context = self.context(False, None)
            context.profile = dict(profile, at_spi={'available': True})
            context.catalog, context._captures = mock.Mock(), {}
            context.geometry = lambda owner: {'x': 0, 'y': 0}
            context._map_geometry = lambda geometry: dict(geometry, head=0, scale=1)
            context.scroll = mock.Mock(side_effect=RuntimeError('scrolled'))
            context._live_control = mock.Mock(side_effect=RecipeBlocked(
                "control: RuntimeError: owned live control is clipped by ancestor 'split pane' "
                'at [0, 100, 900, 400], itself at [600, 550, 200, 30]'))
            with self.assertRaisesRegex(Exception, 'scrolled' if scrolls else 'clipped by ancestor'):
                context.click('applyCrop', 'editor')
            self.assertEqual(context.scroll.called, scrolls)

    def test_a_local_command_can_be_told_to_stop(self):
        """The driver blocks SIGTERM in critical steps; the app it starts must not inherit that."""
        from tools.lab.physical_host import PhysicalHost
        host = PhysicalHost({'transport': 'local', 'host': '127.0.0.1', 'user': 'x', 'run': '/nonexistent'})
        previous = signal.pthread_sigmask(signal.SIG_BLOCK, [signal.SIGTERM])
        try:
            shown = subprocess.run(host.ssh_arguments + [host.endpoint, 'grep SigBlk /proc/self/status'],
                                   capture_output=True, text=True, check=True).stdout
        finally:
            signal.pthread_sigmask(signal.SIG_SETMASK, previous)
        self.assertEqual(int(shown.split()[1], 16), 0)

    def test_a_second_stop_signal_does_not_interrupt_the_clean_up(self):
        script = '''
import contextlib, pathlib, sys, time
sys.path.insert(0, %r)
from tools.lab.map_suite import suite
def execute(*_):
    try:
        print('running', flush=True); time.sleep(20)
    finally:
        print('cleaning up', flush=True); time.sleep(1); print('lock given back', flush=True)
suite.execute, suite.guard.machine = execute, lambda: None
suite.BASE = pathlib.Path(sys.argv[1])
suite.Run = lambda folder: suite.argparse.Namespace(folder=folder)
raise SystemExit(suite.main(['run', '--resume', sys.argv[1]]))
''' % str(ROOT)
        with tempfile.TemporaryDirectory() as folder, subprocess.Popen(
                [sys.executable, '-c', script, folder], stdout=subprocess.PIPE, text=True) as process:
            for line in ('running', 'cleaning up'):
                while (seen := process.stdout.readline().strip()) != line:
                    self.assertTrue(seen, 'ended before ' + line)
                process.terminate()
            rest = process.stdout.read()
        self.assertIn('lock given back', rest)
        self.assertEqual(process.returncode, 75)


class Catalog(unittest.TestCase):
    def test_a_named_one_is_the_only_one_and_must_be_of_this_build(self):
        with tempfile.TemporaryDirectory() as folder:
            place = Path(folder)
            (place / 'manifest.json').write_text(json.dumps({'build': {'gitCommit': 'a' * 40, 'dirty': False}}))
            self.assertEqual(suite.catalog('v1', 'a' * 40, place), place)
            with self.assertRaises(suite.CouldntRun):
                suite.catalog('v1', 'b' * 40, place)


class MediaPrograms(unittest.TestCase):
    def test_only_a_debian_kind_of_system_without_them_borrows_its_own(self):
        def lent(*there):
            with mock.patch.object(suite.shutil, 'which', side_effect=lambda name: name in there), \
                    mock.patch.object(suite, 'borrowed', return_value=Path('/b')) as borrowed:
                return suite.media_programs(), borrowed.call_args
        self.assertEqual(lent('apt-get', 'ffmpeg', 'ffprobe'), ({}, None))
        self.assertEqual(lent(), ({}, None))
        programs, asked = lent('apt-get')
        self.assertEqual((sorted(programs), asked), (['ffmpeg', 'ffprobe'], mock.call('ffmpeg', ['ffmpeg'])))
        self.assertIn('exec /b/usr/bin/ffprobe "$@"', programs['ffprobe'])


class Clipboard(unittest.TestCase):
    def test_only_gnome_gets_a_text_first_because_it_brings_a_picture_back(self):
        for desktop, wanted in (('GNOME', [['wl-copy', 'put.gd'], ['wl-copy', '--clear']]), ('Hyprland', [['wl-copy', '--clear']])):
            with self.subTest(desktop), mock.patch.object(suite.time, 'sleep'), mock.patch.object(suite.subprocess, 'run') as run, \
                    mock.patch.object(suite, 'desktop_environment', return_value=({'XDG_CURRENT_DESKTOP': desktop, 'XDG_SESSION_TYPE': 'wayland'}, None)):
                suite.clear_clipboard()
                self.assertEqual([c.args[0] for c in run.call_args_list if c.args[0][0] == 'wl-copy'], wanted)


if __name__ == '__main__':
    unittest.main()
