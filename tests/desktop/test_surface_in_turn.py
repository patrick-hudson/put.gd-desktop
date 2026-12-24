"""Checks that break several things in turn: each miss is the proof of the test that showed it, and of no other."""
import contextlib
import importlib
import inspect
import json
from pathlib import Path
import pkgutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof  # noqa: E402
from tools.lab.surface_driver.api import REGISTRY, DriverFailed, Frame, RecipeBlocked, RecipeFailed, Stopped  # noqa: E402
from tools.lab.surface_driver.fixtures.s3_server import Server  # noqa: E402
from tools.lab.surface_driver.recipes import breaks, history, in_turn, tray, tray_rows  # noqa: E402

PROFILE = {'id': 's3', 'provider': 's3', 'settings': {'bucket': 'lab', 'requestTimeoutMs': 30000, 'lowSpeedTimeSeconds': 25}}


def clean_up(ctx):
    """What the driver runs after a check, however that ended, with time of its own."""
    if hook := getattr(tray_rows.tooltip, 'cleanup', None):
        hook(ctx)


class Context:
    """The few parts of the driver's context that in_turn uses."""

    def __init__(self, out, red, names=('page.lamp',)):
        out.mkdir()
        plain = SimpleNamespace(text=str, value=lambda value: value)
        self.out, self.red, self.broken, self.proved, self.frames = out, red, False, [], []
        self.notes = []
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
        self.notes.append(text)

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
        app = {'row': wrong.get('before'), 'page': 'Settings', 'list': 'all', 'files': [], 'icon': ['idle']}
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        ctx = Context(Path(folder.name) / 'run', red, names=('tray.menu-failed-uploads',))

        def timeout(what):
            error = RecipeFailed('timeout: ' + what)
            error.expected = True
            return error

        def sent(ctx, server, name, *, refused):
            app['files'].append(name)
            if refused:     # the icon says it a moment later, and for some seconds
                app['icon'] = ['uploading', *(['failed'] * 2 if not wrong.get('unseen') else []), 'idle']
            if refused and not wrong.get('no_row'):
                app['row'] = tray.FAILED_ROW

        def press(ctx, name, role):
            self.assertEqual(app['row'], name, 'only a row that is there can be pressed')
            app.update(row=wrong.get('stays'), page=wrong.get('page', 'History'), list=wrong.get('list', 'failed'))

        def page(ctx, name):
            if app['page'] != name:
                raise timeout('selected main page: ' + name)

        def wait(look, what, **more):
            if not any(look() for _ in range(4)):
                raise timeout(what)
            ctx.proved.append(what)

        def call(method, options=None):
            if method == 'ui.snapshot':
                return {'diagnostics': {'trayIcon': {'activity': app['icon'].pop(0) if app['icon'][1:] else app['icon'][0]}}}
            return {'busy': wrong.get('busy', False), 'query': {'uploadStatus': app['list'].replace('all', '')}}

        def menu(ctx):
            self.assertEqual(app['icon'], ['idle'], 'the icon is looked for only when it no longer changes')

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
        ctx.wait, ctx.fixture, ctx.view, ctx.call = wait, lambda name: None, view, call
        with mock.patch.multiple(tray, _begin=mock.Mock(), _patch=mock.Mock(), _earlier_banners_away=mock.Mock(), _menu=menu, _dismiss_menu=mock.Mock(),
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

    def test_a_failure_that_the_icon_never_showed_ends_the_run(self):
        with self.assertRaisesRegex(RecipeBlocked, 'did not show the failed upload'):
            self.run_it(False, unseen=True)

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
        late = list(wrong.get('late', ()))      # one number for each failure
        app = {'row': None, 'page': 'Settings', 'banner': False, 'badge': False, 'clipboard': 'text', 'kind': 'files', 'late': 0, 'asked': False, 'saved': [{'id': 'old'}]}
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        ctx = Context(Path(folder.name) / 'run', red, names=('tray.icon-attention', 'tray.menu-attention'))
        self.ctx = ctx

        def timeout(what):
            error = RecipeFailed('timeout: ' + what)
            error.expected = True
            return error

        def wait(look, what, **more):
            value = next((value for _ in range(4) if (value := look())), None)
            if not value and 'badge of the last' not in what and 'shown long enough' not in what:
                raise timeout(what)
            if not value:
                app['badge'] = bool(wrong.get('badge_stays'))      # the eight seconds are over
            return value

        def keys(chord):
            if app['kind'] == wrong.get('saves'):
                app['saved'].append({'id': 'op1'})
            if app['kind'] in (wrong.get('saves'), wrong.get('sleeps')):
                return
            app['badge'], app['late'] = True, late.pop(0) if late else 0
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
            self.assertTrue(app['asked'], 'the slow question about the accessibility tree comes before the failure')
            app['late'] -= 1        # the bar draws the new icon some looks after put.gd has changed it
            shown = app['badge'] and not wrong.get('no_badge') if app['late'] < 0 else not app['badge']
            return SimpleNamespace(badge=lambda: [9, 0, wrong.get('wide', 9), 9] if shown else None, bars=lambda dot: wrong.get('bars', 1), share=lambda name: .7 if shown else 1,
                                   mark_is_red=lambda disc: not wrong.get('grey_mark'))

        def patch(ctx, settings):
            archive = settings.get('archive', {})
            if 'a-file' in archive.get('root', ''):
                app['kind'] = 'blocked'
            if archive.get('keepUploads') is False:
                self.assertEqual(settings['captureDefaults'], {'destination': 'upload', 'profileId': 's3', 'publicationMode': 'default'}, 'else Settings hides the banner (#2151)')
                app['kind'] = 'nowhere'

        def fixture(name):
            return SimpleNamespace(output_dir='/run/out', profile_id='s3')
        ctx.wait, ctx.keys, ctx.view, ctx.fixture = wait, keys, view, fixture
        ctx._fixture_manager, ctx.target = SimpleNamespace(scope=None), SimpleNamespace(root='/run')
        answers = {'ui.snapshot': lambda: {'diagnostics': {'trayIcon': {'activity': 'failed' if app['badge'] else 'idle'}}}, 'operation.recent': lambda: {'operations': list(app['saved'])},
                   'operation.inspect': lambda: {'action': 'clipboard', 'state': 'failed' if wrong.get('fails') else 'completed', 'phase': 'completed', 'items': [{'local': {'status': 'saved'}}]}}
        ctx.call = lambda method, options=None: answers[method]()
        with mock.patch.multiple(tray, _begin=mock.DEFAULT, _earlier_banners_away=mock.DEFAULT, _dismiss_menu=mock.DEFAULT,
                                 _menu=lambda ctx: self.assertFalse(app['badge'], 'the icon is looked for only when it no longer changes'),
                                 _shell=mock.DEFAULT, _clipboard=mock.DEFAULT, _bound=mock.DEFAULT, _published_glyphs=mock.DEFAULT,
                                 _on_bar=mock.Mock(return_value=([0, 0, 20, 20], None, None)), _moved=lambda ctx, box: box, _patch=patch, _press=press, _page=page, _row_read=read, _look=look,
                                 _by_pixels=lambda ctx: app.update(asked=True), _nodes=lambda ctx, name: [name] if app['banner'] else [], _frame=lambda ctx, label: ctx.frame(label),
                                 _menu_frame=lambda ctx, label: ctx.frame(label)), \
                mock.patch('tools.lab.surface_driver.fixtures.uploads.clipboard_files'), mock.patch.object(tray_rows.time, 'sleep'):
            tray_rows.attention(ctx)

    def test_it_passes_when_putgd_is_right_and_says_what_is_wrong_when_it_is_not(self):
        self.run_it(False)
        cases = [({'no_badge': True}, 'badge with an exclamation'), ({'bars': 2}, 'badge with an exclamation'), ({'grey_mark': True}, 'the icon is red'), ({'badge_stays': True}, 'plain again')]
        for kind, row in self.ROWS.items():
            cases += [({'no_row': kind}, 'the menu has the row ' + row), ({'leads_nowhere': row}, 'the row %s opens' % row), ({'stays': row}, 'the row %s is gone' % row)]
        cases[4] = cases[4][0], 'only a row that is there'      # the first press comes before its row is judged
        for wrong, words in cases:
            with self.subTest(wrong), self.assertRaisesRegex((RecipeFailed, AssertionError), words):
                self.run_it(False, **wrong)

    def test_a_bar_that_draws_the_icon_late_changes_nothing(self):
        self.run_it(False, late=(2, 2))
        with self.assertRaisesRegex(RecipeFailed, '^11 broken in turn'):
            self.run_it(True, late=(2, 2))
        with self.assertRaisesRegex(RecipeBlocked, 'did not draw the icon of the failure in time'):
            self.run_it(True, late=(0, 30))

    def test_a_press_that_ends_in_no_failure_says_what_putgd_did(self):
        for wrong in {'saves': 'blocked'}, {'sleeps': 'blocked'}, {'saves': 'blocked', 'fails': True}:
            with self.subTest(wrong), self.assertRaises((RecipeBlocked, RecipeFailed)):
                self.run_it(False, **wrong)
            self.assertIn('no-failure', [frame.label for frame in self.ctx.frames])
        with self.assertRaisesRegex(RecipeFailed, 'the icon shows the failure with no folder for local copies; put.gd shows idle; clipboard is failed'):
            self.run_it(False, saves='blocked', fails=True)
        with self.assertRaisesRegex(RecipeBlocked, r"with no folder for local copies; put.gd shows idle; clipboard is completed, completed, local copies: \['saved'\]$"):
            self.run_it(False, saves='blocked')
        with self.assertRaisesRegex(RecipeBlocked, 'with nowhere to save or upload to; put.gd shows idle and started nothing$'):
            self.run_it(False, sleeps='nowhere')

    def test_a_badge_too_small_to_read_is_no_missing_one(self):
        with self.assertRaisesRegex(RecipeBlocked, 'the badge is 4 pixels wide'):
            self.run_it(False, wide=4)

    def test_each_of_the_eleven_is_broken_and_missed(self):
        with self.assertRaisesRegex(RecipeFailed, '^11 broken in turn, each one missed: the icon is red and has a badge .*; the icon is plain again .*the row Destination error is gone'):
            self.run_it(True)


class WordsBesideTheIcon(unittest.TestCase):
    """tray_rows.tooltip, against a small model of what put.gd does and the real storage server of the checks, which counts over all uploads.
    Where the words are drawn is looked for in a picture."""
    BIG = 4 * 1024 * 1024

    def run_it(self, red, desktop='nixos-hyprland-wayland', **wrong):
        app, held, self.patches = {'does': 'idle', 'uploads': 0, 'history': []}, [], []
        folder, away, real = tempfile.TemporaryDirectory(), [], time
        self.addCleanup(folder.cleanup)
        ctx = Context(Path(folder.name) / 'run', red, names=('tray.tooltip',))
        ctx.desktop = desktop

        Path(folder.name, 'control.json').write_text('{}')
        server = Server(folder.name)
        threading.Thread(target=server.serve_forever, args=(.02,), daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        self.addCleanup(lambda: app['sent'] and app['sent'].close())
        app.update(sent=None, before=0)

        def control(**what):
            part = Path(folder.name, 'control.part')
            part.write_text(json.dumps(what))
            part.replace(Path(folder.name, 'control.json'))

        def upload():
            """A new file on its way, in a connection of its own."""
            sent = app['sent'] = socket.create_connection(server.server_address)
            sent.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 65536)
            app.update(does='uploading', before=server.received, uploads=app['uploads'] + 1)

            def send():
                with contextlib.suppress(OSError):
                    sent.sendall(b'PUT /bucket/big.bin HTTP/1.1\r\nHost: lab\r\nContent-Length: %d\r\n\r\n' % self.BIG + bytes(self.BIG))
                    if sent.recv(99) and app['sent'] is sent and not wrong.get('slow'):
                        if not wrong.get('never_complete'):
                            app['history'] += [{'activity': 'complete', 'at': '2026-12-24T16:0%d:01.000Z' % app['uploads']},
                                               {'activity': 'idle', 'at': '2026-12-24T16:0%d:0%sZ' % (app['uploads'], wrong.get('until', '2.500'))}]
                        app['does'] = 'complete'
            threading.Thread(target=send, daemon=True).start()

        def over(ctx=None):
            app['sent'].shutdown(socket.SHUT_RDWR)
            app['does'] = 'idle'

        def words():
            percent = round(100 * (server.received - app['before']) / self.BIG)
            says = {'idle': 'put.gd - Happy Holidays!',
                    'uploading': 'P Uploading|Uploading: %.2f MB of 4 MB (%d%%)|put.gd - Happy Holidays!' % (percent * .04, percent),
                    'failed': 'Last action failed|Failed uploads. Open the tray|menu to review.|put.gd - Happy Holidays!', 'complete': 'Upload complete|put.gd', 'failing': 'Uploading'}
            return wrong.get(app['does'], says[app['does']])

        class Tip(tray_rows._Tooltip):
            def __init__(self, ctx):
                self.ctx, ctx._tray_tip = ctx, self

            resting = False

            def hold(self):
                held.append(app['does'])
                self.resting = True

            def away(self):
                self.resting = False
                away.append(True)

            def read(self, label):
                if wrong.get('nothing'):
                    self.nothing()
                ctx.frame(label)
                return words().split('|')

            def watch(self, label, title):
                self.ctx.frame(label)
                for _ in range(300 if not self.ctx.broken and app['does'] == 'uploading' else 0):
                    if app['does'] == 'complete':
                        break
                    real.sleep(.01)
                if wrong.get('driver'):
                    raise DriverFailed('the deadline')
                self.resting = False
                if not self.ctx.broken and wrong.get('bar_misses', 0) > 0:
                    wrong['bar_misses'] -= 1
                    return False
                return tray_rows._titled(words().split('|'), title)

        class TitleTip(Tip):
            """Omarchy's bar: only the first line, as put.gd has it when the pointer comes. LATE: so many pointers come too late for the last one.
            BAR_MISSES: so often the bar still has the title from before."""
            def prepare(self):
                held.append(app['does'])

            def read(self, label):
                super().read(label)
                if app['does'] == 'complete' and wrong.get('late', 0) > 0:
                    wrong['late'] -= 1
                    app['does'] = 'idle'
                self.does, lines = app['does'], words().split('|')[:wrong.get('lines', 1)]
                if app['does'] == 'complete':
                    app['does'] = 'idle'        # by the time the pointer is gone
                    if wrong.get('bar_misses', 0) > 0:
                        wrong['bar_misses'] -= 1
                        return ['Uploading']
                return lines
        def wait(look, what, **more):
            for _ in range(200):
                if value := look():
                    return value
                real.sleep(.01)
            error = RecipeFailed('timeout: ' + what)
            error.expected = True
            raise error
        ctx.wait = wait
        ctx.fixture = lambda name: SimpleNamespace(control=control, profile_id='s3', profile=PROFILE)
        ctx.target = SimpleNamespace(root='/run')

        def call(method, options=None):
            if method == 'upload.files':
                upload()
            if app['does'] == 'failing' and not wrong.get('never_shown'):
                app['asked'] = app.get('asked', 0) + 1
                if app['asked'] > 3:        # the tray follows a moment after the operation
                    app.update(does='failed', asked=0)
            return {'diagnostics': {'trayIcon': {'activity': app['does'], 'history': list(app['history'])}}, 'id': 'one'}
        ctx.call = call
        ctx.tray = lambda: [{'title': 'put.gd', 'tooltip': {'title': wrong.get('title', 'put.gd - Happy Holidays!') if app['does'] == 'idle' else words().split('|')[0]}}
                            ] * wrong.get('icons', 1)
        with mock.patch.multiple(tray, _begin=mock.DEFAULT, _patch=lambda ctx, what: self.patches.append(what), _earlier_banners_away=mock.DEFAULT, _shell=mock.DEFAULT,
                                 _uploads_over=over, _sent=lambda *args, **more: app.update(does='failing'), BIG=self.BIG,
                                 _clipboard=mock.DEFAULT, _received=lambda ctx, _server: server.received, _frame=lambda ctx, label: ctx.frame(label)), \
                mock.patch.multiple(tray_rows, _Tooltip=Tip, _TitleTooltip=TitleTip), mock.patch.object(tray_rows, 'time', SimpleNamespace(sleep=lambda seconds: None)):
            try:
                tray_rows.tooltip(ctx)
            finally:
                clean_up(ctx)
                self.assertEqual(set(held) - {'uploading'}, set(), 'the pointer is there before the upload goes on')
                self.assertEqual(bool(away), bool(wrong.get('driver')))
                self.uploads, self.notes = app['uploads'], ctx.notes

    def test_it_passes_when_the_words_are_right_and_says_which_are_not(self):
        self.run_it(False)
        for wrong, words in (({'idle': 'Uploading'}, "put.gd's name"), ({'uploading': 'put.gd'}, 'title of the tooltip is Uploading'),
                             ({'uploading': 'Uploading: 18 MB of 60 MB (30%)'}, 'title of the tooltip is Uploading'),
                             ({'uploading': 'Uploading|Uploading: 1.2 MB of 4 MB (30%)'}, 'the 70 %'), ({'uploading': 'Uploading'}, 'the 70 %'),
                             ({'uploading': 'Uploading|Uploading: 28 MB of 40 MB (70%)'}, 'the size of the upload'), ({'uploading': 'Uploading|2.8 MB of 4 MB (70%)'}, 'the 70 %'),
                             ({'idle': 'put.gd|Failed uploads. Open the tray menu to review.'}, "put.gd's name"),
                             ({'failed': 'Last action failed|Action failed. Open the tray menu to review.'}, 'what to do'),
                             ({'failed': 'Last action failed'}, 'what to do'), ({'failed': 'Failed uploads. Open the tray menu to review.'}, 'what to do'), ({'complete': 'Uploading'}, 'says Upload complete'),
                             ({'nothing': True}, 'a tooltip is drawn')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                self.run_it(False, **wrong)

    def test_each_of_the_five_is_broken_and_missed(self):
        with self.assertRaisesRegex(RecipeFailed, "^5 broken in turn, each one missed: the tooltip has put.gd's name .*says Upload complete$"):
            self.run_it(True)

    def test_a_bar_that_leaves_the_last_words_out_gets_two_more_uploads_and_no_more(self):
        self.run_it(False)
        once = self.uploads
        for misses, uploads in ((1, 1), (2, 2)):
            self.run_it(False, bar_misses=misses)
            self.assertEqual(self.uploads, once + uploads)
            self.assertEqual([note for note in self.notes if note.startswith('upload ')], ['upload %d: put.gd was at complete for 1.50 seconds, and the bar %s it'
                             % (number + 1, 'did not draw' if number < misses else 'drew') for number in range(misses + 1)])
        with self.assertRaisesRegex(RecipeFailed, 'says Upload complete'):
            self.run_it(False, bar_misses=3)
        self.assertEqual(self.uploads, once + 2)
        with self.assertRaisesRegex(RecipeFailed, '^5 broken in turn'):
            self.run_it(True, bar_misses=1)
        with self.assertRaisesRegex(RecipeFailed, 'says Upload complete'):      # put.gd itself never got there
            self.run_it(False, bar_misses=1, never_complete=True)
        self.assertEqual(self.uploads, once)
        with self.assertRaisesRegex(RecipeFailed, 'says Upload complete'):      # or it rushed past
            self.run_it(False, bar_misses=1, until='1.900')
        self.assertEqual(self.uploads, once)

    def test_on_omarchy_each_of_the_four_titles_is_judged_and_the_text_is_not(self):
        omarchy = dict(desktop='omarchy-hyprland-wayland')
        self.run_it(False, **omarchy)
        self.assertIn("Omarchy's bar shows only a tooltip's title, for every program, so the words of the text are not judged here", self.notes)
        with self.assertRaisesRegex(RecipeFailed, "^4 broken in turn, each one missed: the title of the tooltip is put.gd's own while it is idle; .* is Uploading; "
                                                  ".* is Last action failed; .* is Upload complete$"):
            self.run_it(True, **omarchy)
        # The bar draws nothing, or only the name of the icon while the title is another one.
        for wrong, words in (({'idle': 'put.gd'}, "put.gd's own while it is idle"), ({'uploading': 'put.gd'}, 'is Uploading'), ({'failed': 'put.gd'}, 'is Last action failed'),
                             ({'complete': 'put.gd'}, 'is Upload complete'), ({'complete': 'Uploading'}, 'is Upload complete'), ({'nothing': True}, 'a tooltip is drawn')):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, words):
                self.run_it(False, **omarchy, **wrong)

    def test_on_omarchy_a_bar_that_shows_the_text_too_stops_the_check(self):
        with self.assertRaisesRegex(RecipeBlocked, 'more than the title now'):
            self.run_it(False, desktop='omarchy-hyprland-wayland', lines=3)

    def test_on_omarchy_a_title_that_is_missing_is_a_failure_and_a_missing_icon_is_none(self):
        for wrong in ({'title': '', 'idle': 'put.gd'}, {'title': None, 'idle': 'put.gd'}, {'title': '', 'idle': 'put.gd - Happy Holidays!'}):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, "put.gd's own while it is idle"):
                self.run_it(False, desktop='omarchy-hyprland-wayland', **wrong)
        for icons in (0, 2):
            with self.subTest(icons), self.assertRaisesRegex(RecipeBlocked, 'no single icon'):
                self.run_it(False, desktop='omarchy-hyprland-wayland', icons=icons)

    def test_on_omarchy_a_bar_that_draws_late_gets_two_more_uploads_and_a_wrong_title_fails_after_them(self):
        omarchy = dict(desktop='omarchy-hyprland-wayland')
        self.run_it(False, **omarchy)
        once = self.uploads
        for misses in (1, 2):
            self.run_it(False, **omarchy, bar_misses=misses)
            self.assertEqual(self.uploads, once + misses)
        self.run_it(False, **omarchy, bar_misses=1, late=1)
        self.assertEqual(self.uploads, once + 2)
        for wrong in ({'bar_misses': 3}, {'complete': 'put.gd'}, {'complete': 'put.gd', 'late': 2}):
            with self.subTest(wrong), self.assertRaisesRegex(RecipeFailed, 'is Upload complete'):
                self.run_it(False, **omarchy, **wrong)
            self.assertEqual(self.uploads, once + 2)

    def test_on_omarchy_a_pointer_that_comes_too_late_gets_two_more_uploads_and_no_more(self):
        self.run_it(False, desktop='omarchy-hyprland-wayland')
        once = self.uploads
        for late in (1, 2):
            self.run_it(False, desktop='omarchy-hyprland-wayland', late=late)
            self.assertEqual(self.uploads, once + late)
        with self.assertRaisesRegex(RecipeBlocked, 'the pointer never came'):
            self.run_it(False, desktop='omarchy-hyprland-wayland', late=3)
        self.assertEqual(self.uploads, once + 2)
        for wrong in ({'until': '1.900'}, {'never_complete': True}):      # put.gd itself rushed past, or never got there
            with self.assertRaisesRegex(RecipeFailed, 'is Upload complete'):
                self.run_it(False, desktop='omarchy-hyprland-wayland', late=1, **wrong)
            self.assertEqual(self.uploads, once)

    def test_the_pointer_leaves_the_bar_when_the_check_breaks_off(self):
        with self.assertRaisesRegex(DriverFailed, 'the deadline'):
            self.run_it(False, driver=True)

    def test_a_failure_that_the_tray_never_shows_stops_the_check(self):
        with self.assertRaisesRegex(RecipeBlocked, 'did not show the failure'):
            self.run_it(False, never_shown=True)

    def test_nothing_drawn_is_no_failure_where_nobody_has_seen_a_tooltip(self):
        for red in (False, True):
            with self.assertRaisesRegex(RecipeBlocked, 'not known whether this desktop'):
                self.run_it(red, desktop='ubuntu-gnome-wayland', nothing=True)

    def test_the_storage_waits_as_long_as_the_upload_is_held(self):
        self.run_it(False)
        changed = [what['profiles'] for what in self.patches if 'profiles' in what]
        self.assertEqual(changed, [[{**PROFILE, 'settings': {'bucket': 'lab', 'requestTimeoutMs': 600000, 'lowSpeedTimeSeconds': 600}}]])
        self.assertEqual(PROFILE['settings']['lowSpeedTimeSeconds'], 25)

    def test_the_progress_has_to_agree_with_itself(self):
        self.assertEqual(tray_rows._progress(['Uploading', 'Uploading: 18 MB of', '60 MB (30%)', 'put.gd - Happy Holidays!']), .3)
        self.assertEqual(tray_rows._progress(['Uploading: 41.9MB of 60MB (70 %)']), .7)
        for stroke in '1lI|[':       # a bracket read as an upright stroke, as on Fedora
            self.assertEqual(tray_rows._progress(['Uploading: 41.44 MB of 60 MB %s69%%)' % stroke]), .69)
        for text in ('Uploading: 18 MB of 60 MB', 'Uploading: 18 MB of 60 MB (70%)', 'Uploading: . MB of 60 MB (1%)', '', '42 MB of 60 MB (70%)',
                     'Uploading: 4.2 MB of 6 MB (70%)', 'Uploading: 420 MB of 600 MB (70%)', 'Uploading: 41.44 MB of 60 MB 130%)',
                     'Uploading: 41.44 MB of 60 MB 69%)', 'Uploading: 42 MB of 60 MB 170%', 'Uploading: 42 MB of 60 MB 1 70%)',
                     'Uploading: 0 MB of 60 MB 100%)', 'Uploading: 3 MB of 60 MB 105%)', 'Uploading: 42 MB of 60 MB 170% 1',
                     'Uploading: 42 MB of 60 MB 170% l put.gd - Happy Holidays!', 'Uploading: 42 MB of 60 MB (070%)', 'Uploading: 60 MB of 60 MB (102%)'):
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
    ICON_NODE = staticmethod(tray._icon_node)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.at, self.pointer, self.read, self.moves, self.says, self.sleeps, self.guest = 1000, (640, 400), [], [], (20, 20, 20), [], False
        ctx = self.ctx = Context(Path(folder.name) / 'run', False)
        ctx.desktop, ctx.profile = 'nixos-hyprland-wayland', {'screens': [{'scale': 1}]}
        self.title = 'put.gd'
        ctx.tray = lambda pixels=False: [{'icon_pixmaps': [1], 'title': 'put.gd', 'tooltip': {'title': self.title}}]
        ctx.wait, ctx.click_drawn = self.wait, self.click
        ctx.target = SimpleNamespace(capture_image=lambda head: self.screen())
        ctx._fixture_manager = SimpleNamespace(scope=None)
        ctx.evidence.frame = lambda image, path: path.write_bytes(b'')
        self.activity = 'idle'
        ctx.call = lambda method: {'diagnostics': {'trayIcon': {'activity': self.activity}}}
        self.tree = {'pixels': {'edge': 'top', 'thickness': 26}}

        def ocr(ctx, image, layout):
            self.read.append(image)
            return [{'text': ' put.gd ', 'sure': 200}]
        clock = SimpleNamespace(sleep=self.sleep, monotonic=time.monotonic)
        for patch in (mock.patch.multiple(tray, _glyphs_of=lambda ctx, item: [self.icon()], _profile=lambda ctx: self.tree, _icon_node=lambda ctx, timeout=10: self.node(), _ocr=ocr,
                                          _frame=lambda ctx, label: ctx.frame(label)), mock.patch.object(tray_rows, 'time', clock),
                      mock.patch.object(in_turn, 'write_json')):
            patch.start()
            self.addCleanup(patch.stop)

    @staticmethod
    def icon(other=False):
        """put.gd's mark, roughly, or another program's icon."""
        from PIL import Image, ImageDraw
        image = Image.new('RGBA', (20, 20))
        draw = ImageDraw.Draw(image)
        if other:
            draw.ellipse((0, 0, 19, 19), fill=(200, 60, 200, 255))
            draw.ellipse((5, 5, 14, 14), fill=(0, 0, 0, 0))
        else:
            draw.polygon([(0, 19), (0, 6), (6, 0), (19, 0), (19, 10), (12, 15), (8, 15), (8, 11), (14, 9), (14, 4), (5, 4), (5, 16)], fill=(220, 220, 220, 255))
        return image

    def node(self):
        return None if 'pixels' in self.tree else {'rect': [self.at - 2, 1, 24, 24]}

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
        self.guest = self.guest and y < 26
        self.moves.append((x, y))

    def sleep(self, seconds):
        """SLEEPS: what happens on the bar during the next pauses that the pointer rests on it."""
        if self.pointer[1] < 26 and self.sleeps:
            self.sleeps.pop(0)()

    def moves_by(self, pixels):
        self.at += pixels

    def screen(self):
        from PIL import Image
        image = Image.new('RGB', (1280, 800), self.PAPER)
        image.paste(self.BAR, (0, 0, 1280, 26))
        for icon, at in ((self.icon(), self.at), (self.icon(other=True), self.at + 24)):
            image.paste(icon, (at, 3), icon)
        if self.guest:      # another program's icon stands there for a moment
            image.paste(self.BAR, (self.at, 0, self.at + 20, 26))
            image.paste(self.icon(other=True), (self.at, 3), self.icon(other=True))
        if self.pointer[1] < 26:
            x, y = self.pointer
            image.paste((90, 90, 110), (x - 14, 23, x + 14, 26))      # the bar lights up around the icon
            if self.says:
                image.paste(self.says, (x - 60, 36, x + 60, 64))
                image.paste((240, 240, 240), (x - 20, 44, x + 20, 50))
            image.paste((255, 255, 255), (x, y, x + 9, y + 9))        # the arrow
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

    def test_the_slow_question_about_the_accessibility_tree_is_asked_once(self):
        asked = []
        with mock.patch.object(tray, '_icon_node', lambda ctx, timeout=10: asked.append(timeout)):
            tip = tray_rows._Tooltip(self.ctx)
            tip.read('idle')
            tip.read('failed')
        self.assertEqual(asked, [5])

    def test_what_another_program_may_have_shown_is_neither_kept_nor_read(self):
        # Moved for good, by a whole place or by half an icon, so that the point lies in the icon's padding; or there only while the pointer is.
        for sleeps in ([lambda: self.moves_by(-24)], [lambda: self.moves_by(-12)], [lambda: setattr(self, 'guest', True)]):
            for look in (lambda tip: tip.read('idle'), lambda tip: tip.hold()):
                with self.subTest():
                    self.at, self.guest, self.sleeps = 1000, False, []
                    tip, self.sleeps = tray_rows._Tooltip(self.ctx), list(sleeps)
                    with self.assertRaisesRegex(RecipeBlocked, "can be another program's"):
                        look(tip)
                        tip.leave()
                    self.assertEqual((self.read, self.ctx.frames, self.pointer), ([], [], (640, 400)))

    def test_an_icon_that_comes_and_goes_while_the_upload_ends_is_noticed(self):
        tip, looks, screen = tray_rows._Tooltip(self.ctx), [], self.screen
        tip.hold()

        def pictures(head):
            looks.append(True)
            self.guest = len(looks) == 3
            return screen()
        self.ctx.target.capture_image = pictures
        with self.assertRaisesRegex(RecipeBlocked, "can be another program's"):
            tip.watch('complete', 'Upload complete', seconds=.5)
        self.assertGreater(len(looks), 4)
        self.assertEqual((self.read, self.ctx.frames), ([], []))

    def test_a_place_that_was_looked_for_before_is_used_once_and_the_pointer_comes_anew(self):
        tip, looks = tray_rows._TitleTooltip(self.ctx), []
        tip.prepare()
        with mock.patch.object(tray, '_on_bar', side_effect=AssertionError('looked for again')):
            self.activity = 'complete'
            tip.rest()
        self.assertEqual((self.pointer, tip.does), ((1010, 13), 'complete'))
        self.assertIsNotNone(tip.now())
        with mock.patch.object(tray, '_on_bar', side_effect=lambda *args: looks.append(True) or (_ for _ in ()).throw(DriverFailed('looked'))), \
                self.assertRaisesRegex(DriverFailed, 'looked'):
            tip.rest()
        self.assertEqual((looks, self.pointer), ([True], (640, 400)))

    def test_the_name_of_the_icon_is_not_the_title_of_its_tooltip(self):
        greeting = 'put.gd - Happy Holidays!'
        self.assertTrue(tray_rows._has_title([greeting], greeting))
        self.assertTrue(tray_rows._has_title(['put.gd'], 'put.gd'))
        self.assertFalse(tray_rows._has_title(['put.gd'], greeting))
        self.assertFalse(tray_rows._has_title(['Uploading'], 'Uploading'))

    def test_the_icon_is_known_again_in_other_colours_and_with_a_badge(self):
        from PIL import Image
        tip = tray_rows._Tooltip(self.ctx)
        tip.rest()
        image = self.screen()
        green = Image.new('RGB', (20, 20), (98, 214, 155))
        image.paste(green, (self.at, 3), self.icon())
        image.paste((98, 214, 155), (self.at + 11, 14, self.at + 20, 23))
        self.assertTrue(tip.ours(image))
        image.paste(self.BAR, (self.at, 0, self.at + 20, 26))
        self.assertFalse(tip.ours(image))
        self.assertEqual(tip.strange, 0, 'a bar that draws the icon again')

    def test_soft_edges_that_stand_out_more_in_another_colour_are_no_other_icon(self):
        from PIL import Image, ImageDraw, ImageFilter
        tip = tray_rows._Tooltip(self.ctx)
        tip.rest()
        large = Image.new('L', (160, 160))
        for top, half in ((0, 24), (40, 44), (88, 72)):        # a tree
            ImageDraw.Draw(large).polygon([(80, top), (80 - half, top + 64), (80 + half, top + 64)], fill=255)
        edges = large.filter(ImageFilter.GaussianBlur(8)).resize((20, 20), Image.BILINEAR)

        def drawn(colour):
            image = Image.new('RGB', (1280, 800), self.PAPER)
            image.paste(self.BAR, (0, 0, 1280, 26))
            image.paste(colour, (self.at, 3), edges)
            return image
        tip.before = drawn((80, 90, 110))
        self.assertTrue(tip.ours(drawn((150, 235, 200))))
        self.assertEqual(tip.strange, 0)
        self.guest = True
        self.assertFalse(tip.ours(self.screen()))
        self.assertEqual(tip.strange, 1, 'another icon')

    def test_the_whole_bar_is_left_out_also_where_only_the_icons_place_is_known(self):
        self.tree = {'icon': {}}
        tip = tray_rows._Tooltip(self.ctx)
        self.assertEqual(tip.read('idle'), ['put.gd'])
        self.assertEqual(tip.panel, (0, 0, 1280, 26))
        self.assertEqual(self.read[0].height, 52)       # without the light on the bar
        self.PAPER = self.BAR
        with self.assertRaisesRegex(RecipeBlocked, 'where the bar ends'):
            tip.read('idle')

    def test_a_bar_at_the_bottom(self):
        from PIL import Image
        image = Image.new('RGB', (1280, 800), self.PAPER)
        image.paste(self.BAR, (0, 760, 1280, 800))
        self.tree = {'icon': {}}
        self.assertEqual(tray_rows._whole_bar(self.ctx, image, [1000, 770, 1020, 790]), (0, 760, 1280, 800))

    def test_an_upload_that_is_not_over_is_no_wrong_word(self):
        tip, self.activity = tray_rows._Tooltip(self.ctx), 'uploading'
        tip.hold()
        with self.assertRaisesRegex(RecipeBlocked, 'the upload was not over'):
            tip.watch('complete', 'Upload complete', seconds=.2)

    def test_an_icon_that_is_not_found_gets_no_pointer(self):
        tip = tray_rows._Tooltip(self.ctx)
        with mock.patch.object(self, 'icon', return_value=self.icon(other=True).rotate(90).resize((9, 20))), self.assertRaisesRegex(RecipeBlocked, 'no place to rest'):
            tip.read('idle')
        self.assertEqual(self.moves, [(640, 400)])

    def in_the_tree(self, role, *others):
        """The profile's selector. The accessibility tree has the icon under the title of the tooltip, and OTHERS as (name, role)."""
        def accessible(query):
            rows = [(self.title, role, [self.at - 2, 1, 24, 24]), *((*other, [900, 60, 200, 20]) for other in others)]
            return [{'rect': rect, 'visible': True, 'showing': True} for name, kind, rect in rows if (name, kind) == (query['name'], query['role'])]
        self.ctx.accessible = accessible
        patch = mock.patch.object(tray, '_icon_node', self.ICON_NODE)
        patch.start()
        self.addCleanup(patch.stop)
        return self.tree['icon']

    def reads_under(self, *titles):
        tip = tray_rows._Tooltip(self.ctx)
        for self.title in titles:
            with self.subTest(self.title):
                self.moves.clear()
                self.assertEqual(tip.read('idle'), ['put.gd'])
                self.assertEqual(self.moves, [(1010, 13), (640, 400)])

    def test_plasmas_icon_is_found_beside_a_notification_with_the_same_words(self):
        for role in ('label', 'button'):
            self.tree = {'icon': {'name': 'put.gd', 'role': role, 'application': 'plasmashell*'}}
            selector = self.in_the_tree('button', ('put.gd', 'label'), ('Upload complete', 'label'))
            before = dict(selector)
            self.reads_under('Uploading', 'Upload complete', 'Last action failed', 'put.gd', 'put.gd - Happy Holidays!')
            self.assertEqual(selector, before)

    def test_plasmas_slow_tree_is_asked_again_only_when_the_icon_is_not_where_it_stood(self):
        """Kubuntu, 2026-12-24: the eight seconds of a failure were over before the pointer had come and gone."""
        self.tree = {'icon': {'name': 'put.gd', 'role': 'button', 'application': 'plasmashell*'}}
        self.in_the_tree('button')
        slow, asked = self.ctx.accessible, []
        self.ctx.accessible = lambda query: asked.append(query['name']) or slow(query)
        tip = tray_rows._Tooltip(self.ctx)
        tip.read('idle')
        first = len(asked)
        self.assertGreater(first, 0)
        tip.read('failed')
        self.assertEqual(len(asked), first)
        self.at = 940
        tip.read('uploading')
        self.assertGreater(len(asked), first)
        self.assertEqual(self.moves[-2], (950, 13))

    def test_a_badge_that_goes_is_no_icon_that_moved(self):
        tip = tray_rows._Tooltip(self.ctx)
        self.sleeps = [lambda: setattr(self, 'guest', True)]
        with self.assertRaisesRegex(RecipeBlocked, 'lost the badge of its failure'):
            tip.read('failed')

    def test_gnomes_icon_is_found_whatever_putgd_does(self):
        self.tree = {'icon': {'name': 'put.gd', 'role': 'menu', 'application': 'gnome-shell*'}}
        selector = self.in_the_tree('menu', ('put.gd', 'label'), ('Upload complete', 'label'))
        before = dict(selector)
        self.reads_under('Uploading', 'Last action failed', 'Upload complete', 'put.gd')
        self.assertEqual(selector, before)

    def test_two_of_the_same_name_stop_the_check(self):
        self.tree = {'icon': {'name': 'put.gd', 'role': 'button', 'application': 'plasmashell*'}}
        self.in_the_tree('button', ('Uploading', 'button'))
        self.title = 'Uploading'
        with self.assertRaisesRegex(RecipeBlocked, 'more than one thing'):
            tray_rows._Tooltip(self.ctx).read('idle')

    def test_an_icon_that_is_missing_stops_the_check(self):
        self.tree = {'icon': {}}
        with mock.patch.object(self, 'node', return_value=None), self.assertRaisesRegex(RecipeBlocked, 'has no icon of put.gd'):
            tray_rows._Tooltip(self.ctx).read('idle')

    def test_an_icon_that_is_gone_at_the_second_look_stops_the_check(self):
        self.tree = {'icon': {}, 'pixels': {'edge': 'top', 'thickness': 26}}
        tip, locate, looks = tray_rows._Tooltip(self.ctx), tray_rows.tray_pixels.locate, []

        def once(*args):
            looks.append(True)
            if len(looks) == 2:
                raise tray_rows.tray_pixels.NoMatch('two of them')
            return locate(*args)
        with mock.patch.object(tray_rows.tray_pixels, 'locate', once), self.assertRaisesRegex(RecipeBlocked, 'no place to rest: two of them'):
            tip.read('idle')

    def test_after_the_checks_time_the_pointer_leaves_or_no_picture_is_taken(self):
        for refused in (False, True):
            with self.subTest(refused=refused):
                self.pointer = 640, 400
                tip = tray_rows._Tooltip(self.ctx)
                tip.hold()
                self.assertTrue(getattr(self.ctx, '_frames_withheld', None))
                with mock.patch.object(self.ctx, 'click_drawn', side_effect=Stopped('recipe deadline exceeded')):
                    with self.assertRaises(Stopped):
                        tip.leave()
                    if refused:
                        with self.assertRaises(Stopped):
                            clean_up(self.ctx)
                if not refused:
                    clean_up(self.ctx)
                on_the_bar = self.pointer[1] < 26
                self.assertEqual((on_the_bar, bool(self.ctx._frames_withheld)), (refused, refused))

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

    @staticmethod
    def tooltip(ground, words, border=None, beside=None):
        """A tooltip with a round border and one line in the middle, as a bar where words would be. BESIDE: an icon before the words."""
        from PIL import Image, ImageDraw
        image = Image.new('RGB', (172, 44), border or ground)
        draw = ImageDraw.Draw(image)
        draw.rounded_rectangle((1, 1, 169, 40), 4, fill=ground)
        draw.rectangle((40, 16, 140, 26), fill=words)
        if beside:
            draw.rectangle((8, 8, 34, 34), fill=beside)
        return image

    def reads(self, *readings):
        """The answer where tesseract says these READINGS in turn, each as (how sure, lines)."""
        left = iter(readings)
        with mock.patch.object(tray, '_ocr', lambda *_: [{'text': text, 'sure': sure / len(lines)} for sure, lines in [next(left)] for text in lines]):
            answer = tray_rows._lines(self.ctx, self.tooltip((20, 20, 20), (240, 240, 240)))
        self.assertEqual(list(left), [], 'read in all three ways, whatever the first one says')
        return answer

    def test_the_surest_reading_counts_whether_it_is_right_or_not(self):
        stale = ['put.gd', '42 MB of 60 MB (70%)']
        self.assertEqual(self.reads((900, stale), (230, ['put.gd']), (235, ['put.gd'])), stale)
        self.assertEqual(self.reads((-40, ['ee)']), (230, ['put.gd']), (900, stale)), stale)
        self.assertFalse(tray_rows._named(stale))
        self.assertEqual(self.reads((120, ['Up1oading']), (420, ['Uploading']), (410, ['Uploading'])), ['Uploading'])
        self.assertEqual(self.reads((-40, ['ee)']), (-9, ['x']), (0, [])), [])

    def test_words_that_cannot_be_read_are_no_wrong_words(self):
        with mock.patch.object(tray, '_ocr', lambda *_: [{'text': 'ee)', 'sure': -40}]):
            with self.assertRaisesRegex(RecipeBlocked, 'could not be read for certain'):
                tray_rows._Tooltip(self.ctx).read('idle')
            tip = tray_rows._Tooltip(self.ctx)
            tip.hold()
            with self.assertRaisesRegex(RecipeBlocked, 'could not be read for certain'):
                tip.watch('complete', 'Upload complete', seconds=.2)

    def test_nothing_in_a_tooltip_is_cut_away_or_erased_because_of_its_colour(self):
        from PIL import Image
        half = self.tooltip((40, 40, 48), (250, 250, 250))       # what is behind shows through one half
        half.paste(Image.blend(half, Image.new('RGB', half.size, (255, 255, 255)), .25).crop((86, 0, 172, 44)), (86, 0))
        for image in (half, self.tooltip((29, 144, 203), (255, 255, 255), (37, 38, 40), beside=(10, 10, 10)), self.tooltip((239, 240, 241), (35, 38, 41), beside=(200, 60, 60))):
            seen, colours = [], len(image.convert('L').getcolors())
            with mock.patch.object(tray, '_ocr', lambda ctx, clean, layout: seen.append(clean) or []):
                tray_rows._lines(self.ctx, image)
            edge = 2 * tray_rows.BORDER
            self.assertEqual([clean.size for clean in seen], [(172 + 24, 44 + 24)] + [(172 - edge + 24, 44 - edge + 24)] * 2)
            self.assertEqual(len(seen[0].getcolors()), colours)
            inside = len(image.crop((5, 5, 167, 39)).convert('L').getcolors())
            self.assertEqual([len(clean.getcolors()) for clean in seen[1:]], [inside] * 2)
            words, ground = [[clean.getpixel(at) for clean in seen[1:]] for at in ((60 + 7, 20 + 7), (60 + 7, 32 + 7))]
            self.assertNotEqual(words[0] < ground[0], words[1] < ground[1], 'dark words in one of the two')

    def test_mints_white_words_on_blue_are_dark_on_light_once_the_border_is_gone(self):
        image, seen = self.tooltip((29, 144, 203), (255, 255, 255), (37, 38, 40)), []
        with mock.patch.object(tray, '_ocr', lambda ctx, clean, layout: seen.append((clean.getpixel((67, 39)), clean.getpixel((67, 27)))) or []):
            tray_rows._lines(self.ctx, image)
        self.assertEqual(seen[1], (255, 0))
        self.assertLess(seen[0][0], 200)        # as it is: grey, because the border is lighter then

    def test_the_title_is_a_line_of_its_own(self):
        self.assertTrue(tray_rows._titled(['P Uploading', 'Uploading: 18 MB of 60 MB (30%)'], 'Uploading'))
        self.assertFalse(tray_rows._titled(['Uploading: 18 MB of 60 MB (30%)', 'put.gd'], 'Uploading'))
        self.assertTrue(tray_rows._titled(['Last action Failed', 'put.gd'], 'Last action failed'))
        self.assertFalse(tray_rows._titled(['The last action failed'], 'Last action failed'))
        self.assertTrue(tray_rows._titled(['v Uploading N', 'Uploading: 20 MB of 60 MB (33%)', '~ put.gd - Happy Holidays! A'], 'Uploading'))
        self.assertFalse(tray_rows._titled(['Uploading failed'], 'Uploading'))
        self.assertTrue(tray_rows._named(['~ put.gd - Happy Holidays! A']))
        self.assertTrue(tray_rows._named(['P put. gd - Happy Holidays!']))
        self.assertTrue(tray_rows._named(['put.gd - Happy', 'Holidays!']))
        self.assertTrue(tray_rows._named(['put.gd']))
        self.assertFalse(tray_rows._named(['Uploading', 'put.gd - Happy Holidays!']))
        for under in 'Failed uploads. Open the tray menu to review.', '42 MB of 60 MB (70%)', 'Finalizing', 'Checking destination':
            self.assertFalse(tray_rows._named(['put.gd', under]), under)


if __name__ == '__main__':
    unittest.main()
