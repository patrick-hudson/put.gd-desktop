"""Checks that break several things in turn: each miss is the proof of the test that showed it, and of no other."""
import importlib
import inspect
from pathlib import Path
import pkgutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof  # noqa: E402
from tools.lab.surface_driver.api import REGISTRY, Frame, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import breaks, in_turn, tray  # noqa: E402


class Context:
    """The few parts of the driver's context that in_turn uses."""

    def __init__(self, out, red, names=('page.lamp',)):
        out.mkdir()
        plain = SimpleNamespace(text=str, value=lambda value: value)
        self.out, self.red, self.broken, self.proved, self.frames = out, red, False, [], []
        self.recipe = SimpleNamespace(name='page.lamp', interactions=names, checks=(), red=in_turn.red)
        self.evidence = SimpleNamespace(out=out, redactor=plain)

    def break_here(self):
        if self.red and not self.broken:
            self.recipe.red(self)
            self.broken = True

    def expect(self, right, what):
        if not right:
            error = RecipeFailed(what)
            error.expected = True
            raise error
        self.proved.append(what)

    def frame(self, label, window=None):
        (self.out / (label + '.png')).write_bytes(b'')
        self.frames.append(Frame(label, label + '.png'))

    def note(self, text):
        pass

    def blocked(self, reason):
        raise RecipeBlocked(reason)


class InTurn(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        write, in_turn.write_json = in_turn.write_json, lambda path, value, redactor: path.write_text(str(value))
        self.addCleanup(setattr, in_turn, 'write_json', write)

    def run_check(self, red, shows='the lamp is lit', keeps=True, **more):
        """A lamp that is on, and that the red run turns off. The check looks at its plug first."""
        ctx, lamp = Context(self.folder / ('red' if red else 'pass'), red), {'on': True, 'plug': True}

        def seen():
            if keeps:
                in_turn.found(ctx, lamp=dict(lamp))
            ctx.expect(lamp['plug'], 'the lamp has a plug')
            ctx.expect(lamp['on'], 'the lamp is lit')
        in_turn.look(ctx, lambda: lamp.update({more.get('breaks', 'on'): False}), seen, lambda: lamp.update(on=True, plug=True), shows=shows,
                     **{k: v for k, v in more.items() if k != 'breaks'})
        return ctx, proof.read(ctx.out)

    def test_what_was_broken_is_mended_when_the_red_run_stops(self):
        ctx, lamp = Context(self.folder / 'stopped', True), {'on': True}

        def seen():
            in_turn.found(ctx, lamp=dict(lamp))
            ctx.blocked('nobody can see the lamp')
        with self.assertRaisesRegex(RecipeBlocked, 'nobody can see the lamp'):
            in_turn.look(ctx, lambda: lamp.update(on=False), seen, lambda: lamp.update(on=True), shows='the lamp is lit')
        self.assertTrue(lamp['on'])

    def test_a_signed_link_is_not_in_the_list_of_processes(self):
        link = "https://server.example/it's?X-Amz-Signature=1"
        shell = lambda script, timeout: subprocess.run(['sh', '-s'], input=script, text=True, capture_output=True, timeout=timeout).stdout
        said = breaks.python(SimpleNamespace(shell=shell), 'print(sys.argv[1] in open("/proc/self/cmdline").read(), sys.argv[1])', link)
        self.assertEqual(said.strip(), 'False ' + link)

    def test_both_runs_note_the_same_test(self):
        told = {'name': 'page.lamp', 'shown_by': 'the lamp is lit', 'file': 'found.json'}
        ctx, noted = self.run_check(False)
        self.assertEqual((noted, ctx.proved), ({'shown': [told], 'missed': []}, ['the lamp has a plug', 'the lamp is lit']))
        ctx, noted = self.run_check(True)
        self.assertEqual((noted['missed'], ctx.missed), ([told], ['the lamp is lit']))
        with self.assertRaisesRegex(RecipeFailed, '1 broken in turn, each one missed: the lamp is lit'):
            in_turn.end(ctx)

    def test_a_miss_of_another_test_is_no_proof(self):
        with self.assertRaisesRegex(RecipeBlocked, 'another test missed it.*: the lamp has a plug'):
            self.run_check(True, breaks='plug')
        self.assertEqual(proof.read(self.folder / 'red')['missed'], [])

    def test_a_step_that_is_not_broken_proves_nothing_when_it_fails(self):
        ctx, _ = self.run_check(True)
        before = proof.read(ctx.out)
        self.assertFalse(ctx.broken)
        with self.assertRaisesRegex(RecipeFailed, 'the fan turns'), proof.proves(ctx, 'page.lamp', 'the fan turns'):
            ctx.expect(False, 'the fan turns')
        self.assertEqual(proof.read(ctx.out), before)
        # The next break is still made, and the first miss is not forgotten.
        lamp = {'on': True}
        in_turn.look(ctx, lambda: lamp.update(on=False), lambda: ctx.expect(lamp['on'], 'the lamp is still lit'), lambda: lamp.update(on=True),
                     shows='the lamp is still lit')
        self.assertEqual((ctx.missed, ctx.broken), (['the lamp is lit', 'the lamp is still lit'], False))

    def test_a_failure_before_the_end_of_a_red_run_makes_it_a_run_that_could_not(self):
        def steps(ctx, wrong):
            lamp = {'on': True}
            in_turn.look(ctx, lambda: lamp.update(on=False), lambda: ctx.expect(lamp['on'], 'the lamp is lit'), lambda: lamp.update(on=True),
                         shows='the lamp is lit', kept=in_turn.SCREEN)
            ctx.expect(not wrong, 'the fan turns')
            in_turn.end(ctx)
        run = lambda ctx, wrong: in_turn.check(lambda ctx: steps(ctx, wrong))(ctx)
        with self.assertRaisesRegex(RecipeBlocked, 'stopped before its end: the fan turns'):
            run(Context(self.folder / 'stopped', True), True)
        with self.assertRaisesRegex(RecipeFailed, '1 broken in turn, each one missed: the lamp is lit'):
            run(Context(self.folder / 'whole', True), False)
        with self.assertRaisesRegex(RecipeFailed, '^the fan turns'):       # in an ordinary run it is put.gd's failure
            run(Context(self.folder / 'ordinary', False), True)
        with mock.patch.dict('os.environ', {proof.OLDER: '1'}), self.assertRaisesRegex(RecipeFailed, '^the fan turns'):
            run(Context(self.folder / 'older', True), True)

    def test_a_test_that_says_no_with_nothing_broken_stops_the_run(self):
        for name, step in (('look', lambda ctx, seen: in_turn.look(ctx, lambda: None, seen, lambda: None, shows='the lamp is lit')),
                           ('act', lambda ctx, seen: in_turn.act(ctx, lambda: None, seen, shows='the lamp is lit'))):
            ctx = Context(self.folder / name, True)
            with self.assertRaisesRegex(RecipeBlocked, 'stopped before its end: the lamp is lit'):
                in_turn.check(lambda ctx: step(ctx, lambda: ctx.expect(False, 'the lamp is lit')))(ctx)
            self.assertFalse(ctx.broken)

    def test_a_check_that_says_yes_to_something_broken_stops(self):
        with self.assertRaisesRegex(RecipeBlocked, 'says yes to something broken'):
            self.run_check(True, breaks='colour')

    def test_a_pass_needs_the_test_itself_and_something_to_look_at(self):
        with self.assertRaisesRegex(RecipeBlocked, 'this test did not run: the lamp is warm'):
            self.run_check(False, shows='the lamp is warm')
        self.folder /= 'again'
        self.folder.mkdir()
        with self.assertRaisesRegex(RecipeBlocked, 'nothing was kept that shows'):
            self.run_check(False, keeps=False)
        self.assertEqual(proof.read(self.folder / 'pass')['shown'], [])

    def test_a_picture_of_the_desktop_is_taken_after_the_test(self):
        _, noted = self.run_check(False, keeps=False, kept=in_turn.SCREEN)
        self.assertEqual(noted['shown'][0]['file'], 'shown-0.png')

    def test_act_looks_before_and_after(self):
        for red in (False, True):
            ctx, lamp = Context(self.folder / ('act-red' if red else 'act'), red), []
            in_turn.act(ctx, lambda: lamp.append('on'), lambda: ctx.expect(lamp, 'the switch lights the lamp'), shows='the switch lights the lamp', kept=in_turn.SCREEN)
            self.assertEqual((lamp, len(proof.read(ctx.out)['missed' if red else 'shown'])), (['on'], 1))

    def test_a_check_with_several_names_says_which_and_leaves_none_out(self):
        for red in (False, True):
            names, done = ('page.lamp', 'page.switch'), 'broke' if red else 'showed'
            ctx, lamp = Context(self.folder / ('two-red' if red else 'two'), red, names), {'on': True}
            step = lambda **more: in_turn.look(ctx, lambda: lamp.update(on=False), lambda: ctx.expect(lamp['on'], 'the lamp is lit'), lambda: lamp.update(on=True),
                                               shows='the lamp is lit', kept=in_turn.SCREEN, **more)
            with self.assertRaisesRegex(RecipeBlocked, 'does not say which one'):
                step()
            lamp.update(on=True)
            step(names=['page.lamp'])
            with self.assertRaisesRegex(RecipeBlocked, done + ' what the check promises: page.switch'):
                in_turn.end(ctx)

    def test_every_such_check_ends_with_that_question(self):
        import tools.lab.surface_driver.recipes as recipes
        for module in pkgutil.iter_modules(recipes.__path__):
            importlib.import_module(recipes.__name__ + '.' + module.name)
        found = [r for r in REGISTRY if r.red is in_turn.red]
        self.assertTrue(found)
        for recipe in found:
            self.assertEqual(recipe.function.__code__, in_turn.check(len).__code__, recipe.name + ' has @in_turn.check first')
            self.assertEqual(inspect.getsource(inspect.unwrap(recipe.function)).rstrip().splitlines()[-1].strip(), 'in_turn.end(ctx)', recipe.name)


class TheRowOfAFailedUpload(unittest.TestCase):
    """tray.failed_uploads_row, against a small model of put.gd's menu and History."""

    def run_it(self, red, **wrong):
        app = {'row': False, 'page': 'Settings', 'list': 'all'}
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        ctx = Context(Path(folder.name) / 'run', red, names=('tray.menu-failed-uploads',))
        def press(ctx, name, role):
            self.assertTrue(app['row'], 'only a row that is there can be pressed')
            app.update(row=wrong.get('stays', False), page='History', list=wrong.get('list', 'failed'))
        def page(ctx, name):
            if app['page'] != name:
                raise RecipeFailed('selected main page: ' + name)
        def wait(look, what, timeout=0):
            if not look():
                raise RecipeFailed(what)
        def read(ctx, name):
            if name == tray.FAILED_ROW and not app['row']:
                raise RecipeFailed('visible desktop node: ' + name)
            return {'name': name}
        ctx.wait, ctx.fixture = wait, lambda name: None
        ctx.view = lambda method, options: app.update(page='Settings')
        ctx.call = lambda method, options: {'query': {'uploadStatus': app['list']}}
        with mock.patch.multiple(tray, _begin=mock.Mock(), _menu=mock.Mock(), _dismiss_menu=mock.Mock(), _press=press, _page=page, _row_read=read,
                                 _refused_upload=lambda ctx, server: app.update(row=not wrong.get('no_row')),
                                 _frame=lambda ctx, label: ctx.frame(label), _menu_frame=lambda ctx, label: ctx.frame(label)), \
                mock.patch.object(tray.time, 'sleep'):
            tray.failed_uploads_row(ctx)

    def test_it_passes_when_putgd_is_right_and_says_what_is_wrong_when_it_is_not(self):
        self.run_it(False)
        for wrong, words in (({'no_row': True}, 'the menu has the row'), ({'list': 'all'}, 'the row opens the failed uploads'), ({'stays': True}, 'the row is gone')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                self.run_it(False, **wrong)

    def test_each_of_the_three_is_broken_and_missed(self):
        with self.assertRaisesRegex(RecipeFailed, '^3 broken in turn, each one missed: the menu has the row .*; the row opens .*; the row is gone'):
            self.run_it(True)


if __name__ == '__main__':
    unittest.main()
