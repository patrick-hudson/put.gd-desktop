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
from tools.lab.surface_driver.api import REGISTRY, DriverFailed, Frame, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import breaks, history, in_turn, tray, tray_rows  # noqa: E402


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
        app = {'row': wrong.get('before'), 'page': 'Settings', 'list': 'all', 'files': []}
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        ctx = Context(Path(folder.name) / 'run', red, names=('tray.menu-failed-uploads',))

        def timeout(what):
            error = RecipeFailed('timeout: ' + what)
            error.expected = True
            return error

        def sent(ctx, server, name, *, refused):
            app['files'].append(name)
            if refused and not wrong.get('no_row'):
                app['row'] = tray.FAILED_ROW

        def press(ctx, name, role):
            self.assertEqual(app['row'], name, 'only a row that is there can be pressed')
            app.update(row=wrong.get('stays'), page=wrong.get('page', 'History'), list=wrong.get('list', 'failed'))

        def page(ctx, name):
            if app['page'] != name:
                raise timeout('selected main page: ' + name)

        def wait(look, what):
            if not look():
                raise timeout(what)
            ctx.proved.append(what)

        def read(ctx, name):
            if wrong.get('driver'):
                raise DriverFailed('recipe deadline exceeded')
            rows = [] if wrong.get('shut') else ['Capture region', app['row']]
            if not any(row and (row.startswith(name[:-1]) if name.endswith('*') else row == name) for row in rows):
                raise timeout('visible desktop node: ' + name)

        def names(ctx):
            return wrong.get('rows', [name for name in app['files'] if app['list'] == 'all' or name == 'refused.txt'])

        def view(method, options):
            if method == 'ui.show':
                app['page'] = 'Settings'
            else:
                app['list'] = options['category']
        ctx.wait, ctx.fixture, ctx.view = wait, lambda name: None, view
        ctx.call = lambda method, options: {'busy': wrong.get('busy', False), 'query': {'uploadStatus': app['list'].replace('all', '')}}
        with mock.patch.multiple(tray, _begin=mock.Mock(), _patch=mock.Mock(), _earlier_banners_away=mock.Mock(), _menu=mock.Mock(), _dismiss_menu=mock.Mock(),
                                 _press=press, _page=page, _row_read=read, _sent=sent, _frame=lambda ctx, label: ctx.frame(label),
                                 _menu_frame=lambda ctx, label: ctx.frame(label)), \
                mock.patch.object(history, '_listed_names', names), mock.patch.object(tray.time, 'sleep'):
            tray.failed_uploads_row(ctx)

    def test_it_passes_when_putgd_is_right_and_says_what_is_wrong_when_it_is_not(self):
        self.run_it(False)
        listed = 'the list has the failed upload and no other'
        for wrong, words in (({'no_row': True}, 'the menu has the row'), ({'page': 'Settings'}, 'the row opens History'), ({'list': 'all'}, listed),
                             ({'rows': []}, listed), ({'rows': ['taken.txt']}, listed), ({'busy': True}, listed),
                             ({'stays': tray.FAILED_ROW}, 'the row is gone'), ({'stays': 'Failed uploads (0)'}, 'the row is gone')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                self.run_it(False, **wrong)

    def test_each_of_the_four_is_broken_and_missed(self):
        with self.assertRaisesRegex(RecipeFailed, '^4 broken in turn, each one missed: the menu has the row .*; the row opens History; the list has .*; the row is gone'):
            self.run_it(True)

    def test_a_row_from_before_the_upload_proves_nothing(self):
        with self.assertRaisesRegex(RecipeBlocked, 'yes to something broken'):
            self.run_it(True, before=tray.FAILED_ROW)

    def test_a_driver_that_gave_up_or_a_menu_that_closed_is_no_missing_row(self):
        with self.assertRaisesRegex(DriverFailed, 'deadline'):
            self.run_it(False, driver=True)
        for red in (False, True):
            with self.assertRaisesRegex(RecipeBlocked, 'the menu closed'):
                self.run_it(red, shut=True)


class TheRowsOfFailedActions(unittest.TestCase):
    """tray_rows.attention, against a small model of put.gd's icon, its menu and its window."""
    ROWS = {'files': 'Action failed', 'blocked': 'Local save failed', 'nowhere': 'Destination error'}

    def run_it(self, red, **wrong):
        app = {'row': None, 'page': 'Settings', 'banner': False, 'badge': False, 'clipboard': 'text', 'kind': 'files'}
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        ctx = Context(Path(folder.name) / 'run', red, names=('tray.icon-attention', 'tray.menu-attention'))

        def timeout(what):
            error = RecipeFailed('timeout: ' + what)
            error.expected = True
            return error

        def wait(look, what, **more):
            value = look()
            if not value and 'badge of the last' not in what and 'shown long enough' not in what:
                raise timeout(what)
            if not value:
                app['badge'] = bool(wrong.get('badge_stays'))      # the eight seconds are over
            return value

        def keys(chord):
            app['badge'] = True
            app['row'] = None if wrong.get('no_row') == app['kind'] else self.ROWS[app['kind']]

        def view(method, options):
            app.update(page=options['view'].capitalize(), banner=False)

        def press(ctx, row, role):
            self.assertEqual(app['row'], row, 'only a row that is there can be pressed')
            app['row'] = row if wrong.get('stays') == row else None
            app['badge'] = False
            if wrong.get('leads_nowhere') != row:
                app.update({'page': 'History'} if row == 'Action failed' else {'banner': True})

        def page(ctx, name):
            if app['page'] != name:
                raise timeout('selected main page: ' + name)

        def read(ctx, name):
            if name not in ('Capture region', app['row']):
                raise timeout('visible desktop node: ' + name)

        def look(ctx, box, label=None):
            shown = app['badge'] and not wrong.get('no_badge')
            return SimpleNamespace(badge=lambda: [9, 0, wrong.get('wide', 9), 9] if shown else None, bars=lambda dot: wrong.get('bars', 1), share=lambda name: .7 if shown else 1)

        def patch(ctx, settings):
            archive = settings.get('archive', {})
            if 'a-file' in archive.get('root', ''):
                app['kind'] = 'blocked'
            if archive.get('keepUploads') is False:
                self.assertEqual(settings['captureDefaults'], {'destination': 'upload', 'profileId': 's3'}, 'else Settings hides the banner (#2151)')
                app['kind'] = 'nowhere'

        def fixture(name):
            return SimpleNamespace(output_dir='/run/out', profile_id='s3')
        ctx.wait, ctx.keys, ctx.view, ctx.fixture = wait, keys, view, fixture
        ctx._fixture_manager, ctx.target = SimpleNamespace(scope=None), SimpleNamespace(root='/run')
        ctx.call = lambda method: {'diagnostics': {'trayIcon': {'activity': 'failed' if app['badge'] else 'idle'}}}
        with mock.patch.multiple(tray, _begin=mock.DEFAULT, _earlier_banners_away=mock.DEFAULT, _menu=mock.DEFAULT, _dismiss_menu=mock.DEFAULT,
                                 _shell=mock.DEFAULT, _clipboard=mock.DEFAULT, _bound=mock.DEFAULT, _published_glyphs=mock.DEFAULT,
                                 _on_bar=mock.Mock(return_value=([0, 0, 20, 20], None, None)), _moved=lambda ctx, box: box, _patch=patch, _press=press, _page=page, _row_read=read, _look=look,
                                 _nodes=lambda ctx, name: [name] if app['banner'] else [], _frame=lambda ctx, label: ctx.frame(label),
                                 _menu_frame=lambda ctx, label: ctx.frame(label)), \
                mock.patch('tools.lab.surface_driver.fixtures.uploads.clipboard_files'), mock.patch.object(tray_rows.time, 'sleep'):
            tray_rows.attention(ctx)

    def test_it_passes_when_putgd_is_right_and_says_what_is_wrong_when_it_is_not(self):
        self.run_it(False)
        cases = [({'no_badge': True}, 'red badge'), ({'bars': 2}, 'red badge'), ({'badge_stays': True}, 'plain again')]
        for kind, row in self.ROWS.items():
            cases += [({'no_row': kind}, 'the menu has the row ' + row), ({'leads_nowhere': row}, 'the row %s opens' % row), ({'stays': row}, 'the row %s is gone' % row)]
        cases[3] = cases[3][0], 'only a row that is there'      # the first press comes before its row is judged
        for wrong, words in cases:
            with self.subTest(wrong), self.assertRaisesRegex((RecipeFailed, AssertionError), words):
                self.run_it(False, **wrong)

    def test_a_badge_too_small_to_read_is_no_missing_one(self):
        with self.assertRaisesRegex(RecipeBlocked, 'the badge is 4 pixels wide'):
            self.run_it(False, wide=4)

    def test_each_of_the_eleven_is_broken_and_missed(self):
        with self.assertRaisesRegex(RecipeFailed, '^11 broken in turn, each one missed: the icon has a red badge .*; the icon is plain again .*the row Destination error is gone'):
            self.run_it(True)


class WordsBesideTheIcon(unittest.TestCase):
    """tray_rows.tooltip, against a small model of what put.gd does. Where the words are drawn is looked for in a picture."""

    def run_it(self, red, desktop='nixos-hyprland-wayland', **wrong):
        app, held = {'does': 'idle', 'percent': 30}, []
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        ctx = Context(Path(folder.name) / 'run', red, names=('tray.tooltip',))
        ctx.desktop = desktop

        def control(holdBytes=None):
            if holdBytes is None:
                app['does'] = 'complete'
            else:
                app['percent'] = round(100 * holdBytes / tray.BIG)

        def words():
            says = {'idle': 'put.gd - Happy Holidays!',
                    'uploading': 'P Uploading|Uploading: %d MB of 60 MB (%d%%)|put.gd - Happy Holidays!' % (app['percent'] * .6, app['percent']),
                    'failed': 'Last action failed|Failed uploads. Open the tray|menu to review.|put.gd - Happy Holidays!', 'complete': 'Upload complete|put.gd'}
            return wrong.get(app['does'], says[app['does']])

        class Tip(tray_rows._Tooltip):
            def __init__(self, ctx):
                self.ctx = ctx

            def hold(self):
                held.append(app['does'])

            def read(self, label):
                if wrong.get('nothing'):
                    self.nothing()
                ctx.frame(label)
                return words().split('|')

            def watch(self, label, title):
                self.ctx.frame(label)
                return tray_rows._titled(words().split('|'), title)
        ctx.wait = lambda look, what, **more: self.assertTrue(look(), what)
        ctx.fixture = lambda name: SimpleNamespace(control=control, profile_id='s3')
        ctx.target = SimpleNamespace(root='/run')

        def call(method, options=None):
            if method == 'upload.files':
                app['does'] = 'uploading'
            return {'diagnostics': {'trayIcon': {'activity': app['does']}}, 'id': 'one'}
        ctx.call = call
        with mock.patch.multiple(tray, _begin=mock.DEFAULT, _patch=mock.DEFAULT, _earlier_banners_away=mock.DEFAULT, _shell=mock.DEFAULT,
                                 _uploads_over=lambda ctx: app.update(does='idle'), _sent=lambda *args, **more: app.update(does='failed'),
                                 _clipboard=mock.DEFAULT, _received=lambda ctx, server: app['percent'] * tray.BIG // 100, _frame=lambda ctx, label: ctx.frame(label)), \
                mock.patch.object(tray_rows, '_Tooltip', Tip), mock.patch.object(tray_rows.time, 'sleep'):
            try:
                tray_rows.tooltip(ctx)
            finally:
                self.assertEqual(set(held) - {'uploading'}, set(), 'the pointer is there before the upload goes on')

    def test_it_passes_when_the_words_are_right_and_says_which_are_not(self):
        self.run_it(False)
        for wrong, words in (({'idle': 'Uploading'}, "put.gd's name"), ({'uploading': 'put.gd'}, 'title of the tooltip is Uploading'),
                             ({'uploading': 'Uploading: 18 MB of 60 MB (30%)'}, 'title of the tooltip is Uploading'),
                             ({'uploading': 'Uploading|Uploading: 18 MB of 60 MB (30%)'}, 'has the 70 %'), ({'uploading': 'Uploading'}, 'has the 70 %'),
                             ({'failed': 'Last action failed'}, 'what to do'), ({'failed': 'Failed uploads. Open the tray menu to review.'}, 'what to do'), ({'complete': 'Uploading'}, 'says Upload complete'),
                             ({'nothing': True}, 'a tooltip is drawn')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                self.run_it(False, **wrong)

    def test_each_of_the_five_is_broken_and_missed(self):
        with self.assertRaisesRegex(RecipeFailed, "^5 broken in turn, each one missed: the tooltip has put.gd's name .*says Upload complete$"):
            self.run_it(True)

    def test_where_only_the_name_is_drawn_it_neither_passes_nor_fails(self):
        for red in (False, True):
            with self.assertRaisesRegex(RecipeBlocked, "Omarchy's bar draws put.gd's name"):
                self.run_it(red, desktop='omarchy-hyprland-wayland')

    def test_nothing_drawn_is_no_failure_where_nobody_has_seen_a_tooltip(self):
        for red in (False, True):
            with self.assertRaisesRegex(RecipeBlocked, 'not known whether this desktop'):
                self.run_it(red, desktop='ubuntu-gnome-wayland', nothing=True)

    def test_the_progress_has_to_agree_with_itself(self):
        self.assertEqual(tray_rows._progress(['Uploading', 'Uploading: 18 MB of', '60 MB (30%)', 'put.gd - Happy Holidays!']), .3)
        self.assertEqual(tray_rows._progress(['Uploading: 41.9MB of 60MB (70 %)']), .7)
        for text in ('Uploading: 18 MB of 60 MB', 'Uploading: 18 MB of 60 MB (70%)', 'Uploading: . MB of 60 MB (1%)', ''):
            self.assertIsNone(tray_rows._progress([text]), text)

    def test_the_tooltip_is_what_came_up_beside_the_icon_and_the_bar(self):
        from PIL import Image
        for panel, icon, near, far in (((0, 0, 1280, 26), [1100, 3, 1120, 23], (1040, 34, 1200, 60), (300, 300, 500, 400)),
                                       ((0, 760, 1280, 800), [1100, 768, 1124, 792], (1040, 720, 1200, 750), (1040, 300, 1200, 400))):
            before = Image.new('RGB', (1280, 800), (40, 60, 90))
            now = before.copy()
            now.paste((255, 255, 255), far)         # something else on the screen
            now.paste((255, 255, 255), (600, panel[1] + 4, 660, panel[1] + 20))      # the clock on the bar
            self.assertIsNone(tray_rows._tooltip_box(before, now, panel, icon))
            now.paste((20, 20, 20), near)
            x0, y0, x1, y1 = tray_rows._tooltip_box(before, now, panel, icon)
            self.assertTrue(x0 <= near[0] and y0 <= near[1] and x1 >= near[2] and y1 >= near[3] and x1 - x0 < 200 and y1 - y0 < 50, (x0, y0, x1, y1))


class ThePointerOnTheIcon(unittest.TestCase):
    """tray_rows._Tooltip on a drawn screen: put.gd's icon and another program's on a bar, each with its own tooltip under a resting pointer."""
    PAPER, BAR = (230, 235, 240), (30, 30, 36)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.at, self.pointer, self.read, self.moves, self.says = 1000, (0, 0), [], [], (20, 20, 20)
        ctx = self.ctx = Context(Path(folder.name) / 'run', False)
        ctx.desktop, ctx.profile = 'nixos-hyprland-wayland', {'screens': [{'scale': 1}]}
        ctx.tray = lambda pixels: [{'icon_pixmaps': [1]}]
        ctx.wait = self.wait
        ctx.click_drawn = self.click
        ctx.target = SimpleNamespace(capture_image=lambda head: self.screen())
        ctx.evidence.frame = lambda image, path: path.write_bytes(b'')

        def ocr(ctx, image, layout):
            self.read.append(image)
            return [{'text': ' put.gd '}]
        for patch in (mock.patch.multiple(tray, _glyphs_of=mock.DEFAULT, _on_bar=lambda ctx, glyphs, item: (self.box(), (0, 0, 1280, 26), self.screen()), _ocr=ocr,
                                          _frame=lambda ctx, label: ctx.frame(label)), mock.patch.object(tray_rows.time, 'sleep', self.sleep),
                      mock.patch.object(in_turn, 'write_json')):
            patch.start()
            self.addCleanup(patch.stop)

    def box(self):
        return [self.at, 3, self.at + 20, 23]

    def wait(self, look, what, **more):
        if not (value := look()):
            error = RecipeFailed('timeout: ' + what)
            error.expected = True
            raise error
        return value

    def click(self, x, y, head, still, button):
        if not still(self.screen()):
            raise RecipeBlocked('the drawn target moved')
        self.pointer = x, y
        self.moves.append((x, y))

    def sleep(self, seconds):
        if self.pointer[1] < 26 and self.moves_away:
            self.at -= 40       # another program's icon has come between
            self.moves_away = False
    moves_away = False

    def screen(self):
        from PIL import Image
        image = Image.new('RGB', (1280, 800), self.PAPER)
        image.paste(self.BAR, (0, 0, 1280, 26))
        image.paste((220, 220, 220), tuple(self.box()))
        image.paste((200, 60, 200), (self.at + 40, 3, self.at + 60, 23))
        if self.pointer[1] < 26 and self.says:
            image.paste(self.says, (self.pointer[0] - 60, 36, self.pointer[0] + 60, 64))
            image.paste((240, 240, 240), (self.pointer[0] - 20, 44, self.pointer[0] + 20, 50))
        return image

    def test_it_reads_what_comes_up_beside_its_own_icon(self):
        self.assertEqual(tray_rows._Tooltip(self.ctx).read('idle'), ['put.gd'])
        self.assertEqual(self.moves, [(640, 400), (1010, 13), (640, 400)])
        self.assertEqual([frame.label for frame in self.ctx.frames], ['idle'])

    def test_an_icon_that_moved_before_is_found_where_it_is(self):
        tip = tray_rows._Tooltip(self.ctx)
        tip.read('idle')
        self.at = 940
        tip.read('uploading')
        self.assertEqual(self.moves[-2], (950, 13))

    def test_what_another_program_may_have_shown_is_neither_kept_nor_read(self):
        for look in (lambda tip: tip.read('idle'), lambda tip: (tip.hold(), tip.watch('complete', 'Upload complete', seconds=.05))):
            tip, self.moves_away = tray_rows._Tooltip(self.ctx), True
            with self.assertRaisesRegex(RecipeBlocked, "can be another program's"):
                look(tip)
            self.assertEqual((self.read, self.ctx.frames, self.pointer), ([], [], (640, 400)))

    def test_an_icon_that_is_not_found_gets_no_pointer(self):
        tip = tray_rows._Tooltip(self.ctx)
        with mock.patch.object(tray, '_on_bar', side_effect=RecipeFailed('gone')), self.assertRaisesRegex(RecipeBlocked, 'no place to rest'):
            tip.read('idle')
        self.assertEqual(self.moves, [(640, 400)])

    def test_nothing_drawn(self):
        self.says = None
        with self.assertRaisesRegex(RecipeFailed, 'a tooltip is drawn'):
            tray_rows._Tooltip(self.ctx).read('idle')
        self.ctx.desktop = 'ubuntu-gnome-wayland'
        with self.assertRaisesRegex(RecipeBlocked, 'not known whether'):
            tray_rows._Tooltip(self.ctx).hold()

    def test_a_tooltip_that_never_changes_is_no_wrong_word(self):
        tip = tray_rows._Tooltip(self.ctx)
        tip.hold()
        with self.assertRaisesRegex(RecipeBlocked, 'may not change one that is already open'):
            tip.watch('complete', 'Upload complete', seconds=.2)
        self.ctx.broken = True
        tip.hold()
        self.assertFalse(tip.watch('complete', 'Upload complete', seconds=.2))

    def test_a_larger_screen_stops(self):
        self.ctx.profile = {'screens': [{'scale': 1.5}]}
        with self.assertRaisesRegex(RecipeBlocked, '100 %'):
            tray_rows._Tooltip(self.ctx)

    def test_the_reader_gets_dark_words_on_a_light_ground_whatever_is_around_it(self):
        from PIL import Image
        for ground, words in (((20, 20, 20), (240, 240, 240)), ((245, 245, 245), (30, 30, 30))):
            image = Image.new('RGB', (120, 28), ground)
            image.paste(words, (40, 8, 80, 14))
            clean = tray._dark_on_light(image)
            self.assertEqual((clean.size, clean.getpixel((2, 2)), clean.getpixel((12 + 60, 12 + 10))), ((144, 52), 255, 0))

    def test_the_title_is_a_line_of_its_own(self):
        self.assertTrue(tray_rows._titled(['P Uploading', 'Uploading: 18 MB of 60 MB (30%)'], 'Uploading'))
        self.assertFalse(tray_rows._titled(['Uploading: 18 MB of 60 MB (30%)', 'put.gd'], 'Uploading'))
        self.assertTrue(tray_rows._named(['P put. gd - Happy Holidays!']))
        self.assertFalse(tray_rows._named(['Uploading', 'put.gd - Happy Holidays!']))


if __name__ == '__main__':
    unittest.main()
