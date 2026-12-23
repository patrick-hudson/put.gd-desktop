"""Checks that looked at the wrong thing on one desktop: where they look now (Settings, 2026-12-23)."""
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import RecipeBlocked  # noqa: E402
from tools.lab.surface_driver.fixtures.s3_server import Server  # noqa: E402
from tools.lab.surface_driver.recipes import about_website, destinations, keyring, settings, settings_effects, settings_pages, settings_updates  # noqa: E402


class Wallets(unittest.TestCase):
    def test_debians_plasma_uses_gnomes_keyring(self):
        for provider, kwallet in (('gnome-keyring-d', False), ('ksecretd', True), ('kwalletd6', True), (None, True)):
            scope, ctx = mock.Mock(), SimpleNamespace(environment={'desktop': 'debian-kde-wayland'})
            scope.json.return_value = {'provider': provider}
            self.assertEqual([keyring._plasma(ctx, scope) for _ in range(2)], [kwallet] * 2, provider)
            scope.json.assert_called_once()     # it does not change during a check


class QuestionThatIsStillOpening(unittest.TestCase):
    def test_the_click_waits_for_it(self):
        # Mint: the second question was asked for and clicked at once, and had no window yet.
        geometry, clicked = mock.Mock(side_effect=[RecipeBlocked('0 matches'), {'x': 1}]), []

        def wait(look, words):
            return look() or look()
        ctx = SimpleNamespace(profile={}, geometry=geometry, wait=wait, click=lambda control, window: clicked.append((geometry.call_count, window)))
        destinations._click(ctx, 'confirmDiscard', window='confirmDestinationReload')
        self.assertEqual(clicked, [(2, 'confirmDestinationReload')])

    def test_a_menu_has_no_window_to_wait_for(self):
        # Mint and Kubuntu, 2026-12-23: the open menu of a destination was waited for as if it were a question.
        ctx = SimpleNamespace(profile={'windows': {'destinationActionsMenu': {'owner': 'destinations', 'popup': True}}}, click=mock.Mock(), wait=mock.Mock(side_effect=AssertionError))
        destinations._click(ctx, 'text:Rename destination', window='destinationActionsMenu')
        ctx.click.assert_called_once_with('text:Rename destination', window='destinationActionsMenu')


class ShownSecretField(unittest.TestCase):
    def test_after_show_it_is_an_ordinary_field(self):
        # Mint, 2026-12-23: the names of the fields aren't told there, so it is looked for by its words and role.
        for control, there, found in (('secret', 'text', True), ('secret', 'password text', True), ('secret', 'label', False), ('other', 'text', False)):
            rows = lambda query: [{'role': there}] if query.get('role') == there and query.get('name') == 'Secret key' else []
            ctx = SimpleNamespace(profile={'live_controls': {'secret': {'name': 'Secret key', 'role': 'password text'}, 'other': {'name': 'Secret key', 'role': 'check box'}}},
                                  accessible=rows, blocked=mock.Mock(side_effect=RecipeBlocked('not found')))
            if found:
                self.assertEqual(destinations._accessible(ctx, control), {'role': there})
            else:
                self.assertRaises(RecipeBlocked, destinations._accessible, ctx, control)


class NothingOpensLinks(unittest.TestCase):
    def test_put_gd_itself_is_still_found(self):
        # Aurora: the AppImage is started by a program in the home folder of the guest, which the changed PATH left out.
        for ours in ('/home/a user/lab/bin/putgd-launcher', '/usr/bin/putgd', ''):
            scope = mock.Mock(root='/r')
            ctx = SimpleNamespace(_fixture_manager=SimpleNamespace(scope=scope), target=SimpleNamespace(app_executable='putgd'), wait=mock.Mock(), expect=mock.Mock(),
                                  shell=lambda *_, **__: {'returncode': 0, 'stdout': ours + '\n'}, blocked=mock.Mock(side_effect=RecipeBlocked('not found')))
            with mock.patch.object(about_website, '_script', return_value='7') as script, mock.patch.object(about_website, 'settings'):
                if not ours:
                    self.assertRaises(RecipeBlocked, about_website._nothing_opens_links, ctx)
                    continue
                about_website._nothing_opens_links(ctx)
            script.assert_any_call(ctx, about_website.NO_OPENER, '/r/programs', ours)
            scope.restart.assert_called_once_with({'PATH': '/r/programs'})

    def test_the_folder_has_put_gd_but_nothing_that_opens_links(self):
        with tempfile.TemporaryDirectory() as root:
            for number, ours in enumerate(('/elsewhere/putgd-launcher', '/usr/bin/sh', '/bin/sh')):
                folder = Path(root, str(number))
                subprocess.run([sys.executable, '-c', about_website.NO_OPENER, str(folder), ours], check=True)
                self.assertEqual((os.readlink(folder / Path(ours).name), (folder / 'gio').is_symlink(), (folder / 'xdg-open').is_symlink()), (ours, False, False))

    def test_programs_come_from_every_folder_of_the_path(self):
        # NixOS, 2026-12-23: /usr/bin has only env there, so put.gd's own starter found no program and put.gd never came back.
        with tempfile.TemporaryDirectory() as root:
            first, second, folder = Path(root, 'wrappers'), Path(root, 'system'), Path(root, 'programs')
            for place, names in ((first, ('fusermount3',)), (second, ('fusermount3', 'only-here', 'gio', 'xdg-open'))):
                place.mkdir()
                for name in names:
                    (place / name).touch(mode=0o755)
            subprocess.run([sys.executable, '-c', about_website.NO_OPENER, str(folder), '/elsewhere/putgd'], check=True,
                           env={'PATH': '%s:%s:%s/missing::here' % (first, second, root)})
            self.assertEqual([os.readlink(folder / name) for name in ('fusermount3', 'only-here')], [str(first / 'fusermount3'), str(second / 'only-here')])
            self.assertEqual([(folder / name).is_symlink() for name in ('gio', 'xdg-open', 'env')], [False, False, True])


class CommandsOfTheUser(unittest.TestCase):
    def test_they_run_outside_the_checks_own_folders_and_say_what_went_wrong(self):
        names = {'os': os, 'subprocess': subprocess}
        code = keyring.WALLET[keyring.WALLET.index('def as_user'):keyring.WALLET.index('def login')]
        exec(code, names)
        private = {'XDG_CONFIG_HOME': '/check/config', 'XDG_RUNTIME_DIR': '/check/runtime', 'PIPEWIRE_RUNTIME_DIR': '/run/user/1000'}
        with mock.patch.dict(os.environ, private):
            names['as_user']('sh', '-c', 'test "$XDG_RUNTIME_DIR$XDG_CONFIG_HOME" = /run/user/1000')
            with self.assertRaisesRegex(SystemExit, 'sh ended with 3: no way'):
                names['as_user']('sh', '-c', 'echo no way >&2; exit 3')


class Rail(unittest.TestCase):
    def test_without_a_box_of_its_own_it_is_what_is_left_of_the_heading(self):
        row = lambda name, x, y, role='list item', known='': {'name': name, 'role': role, 'objectName': known, 'rect': [x, y, 184, 38]}
        nodes = [row('General', 488, 157, 'label', 'settingsPageHeadingGeneral'), row('Capture', 256, 195), row('General', 256, 157),
                 row('another', 256, 500), row('in the page', 500, 300)]
        self.assertEqual([n['name'] for n in settings._rail(None, nodes)], ['General', 'Capture', 'another'])
        self.assertEqual(settings._rail(None, nodes[1:]), [])
        nodes.append({'name': '', 'role': 'list', 'objectName': 'settingsNavigation', 'rect': [250, 150, 200, 100]})
        self.assertEqual([n['name'] for n in settings._rail(None, nodes)], ['General', 'Capture'])


class HistoryDaysOnMint(unittest.TestCase):
    def test_the_field_is_found_in_the_row_of_its_label(self):
        node = lambda name, role, y, text='': {'name': name, 'role': role, 'rect': [300, y, 200, 30], 'description': text}
        for text_, wrong in (('Days', None), ('Days\nChoose 1 to 36500 days', "the field isn't marked wrong")):
            nodes = [node('Keep history for', 'label', 402), node('30', 'combo box', 400, 'Days'), node('30', 'text', 400, text_), node('7 days', 'combo box', 440, 'Retry\nmore')]
            seen = []
            ctx = SimpleNamespace(profile={'at_spi': {'object_names': False}}, expect=lambda ok, words, issue=None: ok or seen.append(words))
            checks = {}

            def turn(ctx_, *steps, **_):
                for step in steps:
                    checks[getattr(step, '__name__', '')] = step
            with mock.patch.multiple(settings_pages, opened=mock.Mock(), patch=mock.Mock(), call=mock.Mock(), _nodes=lambda _: nodes), \
                    mock.patch.multiple(settings_pages.in_turn, look=turn, act=turn, found=mock.Mock(), end=mock.Mock(), stays=mock.Mock(), create=True):
                ctx._fixture_manager = mock.Mock()
                try:
                    getattr(settings_pages.history_kept_30_days, '__wrapped__', settings_pages.history_kept_30_days)(ctx)
                except Exception:       # what follows needs a desktop
                    pass
                self.assertIn('not_marked', checks)
                checks['not_marked']()
            self.assertEqual(seen, [wrong] if wrong else [])


class NamedOtherwiseOnMint(unittest.TestCase):
    """Mint, 2026-12-23: the window that asks is an alert there, and the list in the package's window has no id."""

    def test_the_list_of_what_is_in_the_package(self):
        node = lambda name, identity='', role='label': {'name': name, 'objectName': identity, 'role': role}
        listed = node('manifest.json: contents and checksums\nlogs/putgd.jsonl: 22 log records')
        self.assertEqual(settings_effects._contents_list([node('Covers'), listed]), [listed])
        self.assertEqual(settings_effects._contents_list([node('Covers')]), [])
        self.assertEqual(settings_effects._contents_list([node('Cancel', 'closePackage'), listed]), [])
        named = node('manifest.json: contents', 'packageContents')
        self.assertEqual(settings_effects._contents_list([named, listed]), [named])

    def test_a_sentence_that_a_screen_reader_can_say(self):
        def heard(*nodes):
            ctx = SimpleNamespace(accessible=lambda query: list(nodes), geometry=lambda window: {'pid': 7}, expect=lambda ok, words: self.assertTrue(ok, words))
            return settings_updates._heard(ctx, 'updateStatus')
        node = lambda name, identity='', role='label': {'name': name, 'objectName': identity, 'role': role}
        self.assertEqual(heard(node('General'), node('Check now', role='push button'), node('put.gd 99.1 is\navailable')), 'General put.gd 99.1 is available')
        self.assertEqual(heard(node('General', 'title'), node('Up to date', 'updateStatus')), 'Up to date')
        for nodes in ([node('Up to date', 'title')], [node('Check now', role='push button')]):
            with self.assertRaises(AssertionError):
                heard(*nodes)


class AboutBehindTheWindow(unittest.TestCase):
    def away(self, kind, error):
        keys = []
        ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, focus=mock.Mock(side_effect=error), note=mock.Mock(), keys=keys.append)
        settings._about_away(ctx)
        return keys

    def test_only_budgie_leaves_it_open_and_only_when_it_is_covered(self):
        covered = RecipeBlocked('About put.gd: the window has no distinctive pixels on the outputs (occluded, moving or flat)')
        self.assertEqual(self.away('toplevel-pixels', covered), [])
        self.assertEqual(self.away('toplevel-pixels', None), ['Esc'])
        for kind, error in (('kwin-script', covered), ('toplevel-pixels', RecipeBlocked('the window is missing'))):
            with self.assertRaises(RecipeBlocked):
                self.away(kind, error)


class Apart(unittest.TestCase):
    def test_two_uploads_end_one_after_the_other(self):
        with tempfile.TemporaryDirectory() as root:
            (Path(root) / 'control.json').write_text(json.dumps({'apart': .5}))
            server = Server(root)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            ends = []
            def put(name):
                urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:%d/bucket/%s' % (server.server_address[1], name), data=b'x', method='PUT'), timeout=10).read()
                ends.append(time.monotonic())
            both = [threading.Thread(target=put, args=(name,)) for name in 'ab']
            [one.start() for one in both]
            [one.join() for one in both]
            server.shutdown()
            server.server_close()
        self.assertGreater(abs(ends[1] - ends[0]), .4)


class DeafWatcher(unittest.TestCase):
    def run_reader(self, desktop, session='wayland'):
        scope = mock.Mock()
        ctx = SimpleNamespace(desktop=desktop, profile={'session': session}, _fixture_manager=SimpleNamespace(scope=scope),
                              _clipboard_reader=lambda: (['cat', 'board'], b''))
        with mock.patch.object(settings_effects.time, 'sleep'), settings_effects._read_again_and_again(ctx, 3):
            pass
        return scope

    def test_the_clipboard_is_read_again_and_again_where_it_cannot_be_watched(self):
        for desktop in ('fedora-gnome-wayland', 'kubuntu-kde-wayland'):
            scope = self.run_reader(desktop)
            self.assertEqual(scope.launch.call_args.kwargs, {'name': 'clipboard-read-3'})
            scope.stop.assert_called_once_with(scope.launch.return_value)
        for desktop, session in (('debian-kde-wayland', 'wayland'), ('mint-cinnamon-x11', 'x11')):
            self.run_reader(desktop, session).launch.assert_not_called()

    def test_each_text_is_told_once(self):
        with tempfile.TemporaryDirectory() as root:
            board, out = Path(root) / 'board', Path(root) / 'out'
            board.write_text('one')
            argv = self.run_reader('fedora-gnome-wayland').launch.call_args.args[0]
            with out.open('w') as log:
                reading = subprocess.Popen(argv, cwd=root, stdout=log)
                try:
                    for text in ('one', 'two\nthree'):
                        # Written elsewhere and renamed, so the reader never finds the file empty (#3408).
                        fresh = Path(root) / 'fresh'
                        fresh.write_text(text)
                        fresh.replace(board)
                        time.sleep(1)
                finally:
                    reading.kill()
                    reading.wait()
            self.assertEqual(out.read_text().split()[::2], [settings_effects._digest(text) for text in ('one', 'two\nthree')])


if __name__ == '__main__':
    unittest.main()
