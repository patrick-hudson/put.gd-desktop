#!/usr/bin/env python3
"""Lightweight contracts; these do not establish graphical acceptance."""
import contextlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
import unittest.mock
from unittest.mock import MagicMock, Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver import browser, probe
from tools.lab.surface_driver.api import Context, Frame, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.recipes import links

# /proc/PID/stat with a command name containing a space and ')' and starttime 7.
FAKE_STAT = '999999999 (fire fox)) S ' + ' '.join(['0'] * 18) + ' 7 0'


class FakeContext(Context):
    profile = {}
    placement = 'guest'
    destination = 's3'

    def __init__(self):
        self.events = []
        self.link = 'http://127.0.0.1/private-token/fixture.txt'
        self.upload = {'history_id': 'history-1', 'name': 'fixture.txt', 'link': self.link,
                       'expect': {'kind': 's3', 'name': 'fixture.txt', 'preview': True}}

    def fixture(self, name):
        self.events.append(('fixture', name))
        return {'expect': {'kind': 'local', 'name': 'put.gd', 'preview': False}} if name == 'release' else self.upload

    def view(self, method, params=None):
        self.events.append(('view', method, params))
        return {}

    def click(self, control, window, **kwargs):
        self.events.append(('click', control, window))

    def keys(self, *keys):
        self.events.append(('keys', keys))

    def click_at(self, x, y, **kwargs):
        self.events.append(('click_at', x, y))

    def clipboard_text(self):
        return self.link

    def notifications(self):
        return [{'body': 'Uploaded. Link copied to clipboard. Click to open in browser.'}]

    def accessible(self, query):
        return [{'bounds': {'x': 10, 'y': 20, 'width': 100, 'height': 40}}]

    def mcp(self, tool, arguments=None):
        self.events.append(('mcp', tool, arguments))
        return {}

    def wait(self, predicate, what, **kwargs):
        result = predicate()
        self.expect(result, what)
        return result

    def note(self, text):
        self.events.append(('note', text))

    def review(self, reason):
        self.events.append(('review', reason))

    def frame(self, label, window=None, reference=None, *, desktop_safe=None):
        self.events.append(('frame', label, window))
        self.declarations = getattr(self, 'declarations', []) + [desktop_safe]
        return Frame(label, label + '.png', window)


class BrowserContracts(unittest.TestCase):
    def setUp(self):
        self.context = FakeContext()

    def remote(self, ctx, action, values, **kwargs):
        ctx.events.append(('remote', action))
        if action == 'prepare':
            return {'directory': '/private/firefox', 'port': 1234}
        if action == 'restore':
            return {'restored': True}
        if action == 'observe':
            return {'url_host': '127.0.0.1', 'title': 'fixture.txt', 'matched': True}
        return {'blank': True, 'safe': True}


    def test_a_firefox_that_stays_behind_leaves_how_it_was_opened_and_what_kwin_has_of_it(self):
        """Debian, 2026-12-23: Plasma had sent the token, and nothing kept said whether KWin refused Firefox or Firefox never asked."""
        def remote(ctx, action, values, **kwargs):
            return {'pending': 'not in front'} if action == 'observe' else self.remote(ctx, action, values)
        firefox = {'wm_class': 'Firefox', 'title': 'a person', 'focus': False, 'attention': True, 'minimized': True}
        def told(kind, opened='{"route": "portal"}'):
            ctx, notes = FakeContext(), []
            ctx.profile = {'compositor': {'kind': kind}}
            ctx.note, ctx.shell = notes.append, lambda script: {'stdout': opened + '\n'}
            ctx._probe = lambda name, query: {'windows': [dict(firefox, wm_class='editor', attention=False), firefox]}
            def wait(look, *_, **__):
                look()
                raise RecipeFailed('the page is not in front')
            ctx.wait = wait
            with patch.object(browser, '_remote', remote), self.assertRaisesRegex(RecipeFailed, 'last Firefox answer: not in front'):
                with browser.default_browser(ctx):
                    browser.open_and_verify(ctx, lambda: None, ctx.upload['expect'])
            return [note for note in notes if note.startswith(('how put.gd', 'what KWin'))]
        opened = 'how put.gd opened the link: {"route": "portal"}'
        self.assertEqual(told('kwin-script'), [opened, 'what KWin has of Firefox: [{"focus": false, "attention": true, "minimized": true}]'])
        self.assertEqual(told('gnome-lab-witness'), [opened])

    def test_dispatch_to_another_firefox_fails_closed_without_frames(self):
        seen = []
        def remote(ctx, action, values, **kwargs):
            if action == 'observe':
                seen.append(action)
                return {'matched': False, 'foreign': 1}
            if action == 'blank' and seen:
                return {'blank': True, 'safe': False}
            return self.remote(ctx, action, values)
        with patch.object(browser, '_remote', remote):
            with self.assertRaisesRegex(RecipeFailed, 'external dispatch reached the private Marionette Firefox'):
                with browser.default_browser(self.context):
                    browser.open_and_verify(self.context, lambda: None, self.context.upload['expect'])
        self.assertFalse(any(event[0] == 'frame' for event in self.context.events))
        self.assertTrue(any(event[0] == 'review' for event in self.context.events))
        self.assertNotIn(id(self.context), browser._ACTIVE)


class ObservationContracts(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        (self.directory / 'transaction.json').write_text(json.dumps(
            {'directory': str(self.directory), 'since': 100, 'foreign': []}))
        self.values = {'directory': str(self.directory), 'port': 1234}
        mains = patch.object(browser, '_firefox_mains', return_value=[])
        self.mains = mains.start()
        self.addCleanup(mains.stop)


    def test_dispatch_to_firefox_outside_private_profile_is_named_and_recorded(self):
        # #693 root cause: an unguarded MIME profile launched the stock
        # firefox.desktop, a separate default-profile instance Marionette
        # could not see. Pre-existing and own-profile parents are not foreign.
        self.mains.return_value = [
            (10, '50', [b'/usr/lib/firefox/firefox', b'about:blank']),
            (11, '150', [b'/usr/lib/firefox/firefox', b'http://127.0.0.1/private-token/fixture.txt']),
            (12, '160', [b'/usr/lib/firefox/firefox', b'--profile', str(self.directory).encode(), b'--kiosk'])]
        client = SimpleNamespace(broken=False, call=lambda *args: ['tab'] if args[0].endswith('GetWindowHandles') else None,
                                 script=lambda *args: True, close=lambda: None)
        with patch.object(browser, '_Marionette', return_value=client):
            result = browser._target('observe', {**self.values, 'expect': {'name': 'fixture.txt'}})
            self.assertEqual(result, {'matched': False, 'foreign': 1})
            self.assertNotIn('private-token', json.dumps(result))
            stored = json.loads((self.directory / 'transaction.json').read_text())
            self.assertEqual(stored['foreign'], [[11, '150']])
            # Its window may show the link: the failure frame is not safe.
            self.assertFalse(browser._target('blank', self.values)['safe'])


class MimeTransactions(unittest.TestCase):
    def test_symlink_refused_without_mutation(self):
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / 'original'
            target.write_bytes(b'original')
            link = Path(temporary) / 'mimeapps.list'
            link.symlink_to(target)
            with self.assertRaises(RuntimeError):
                browser._snapshot([link])
            self.assertEqual(target.read_bytes(), b'original')


def _real_setup(home, configs, originals, private_data=None):
    """Patches for running the real target helper in-process under a fake home."""
    private_data = private_data or home / 'isolated/data'
    for config, original in zip(configs, originals):
        config.mkdir(parents=True, exist_ok=True)
        (config / 'mimeapps.list').write_bytes(original)
        (config / 'mimeapps.list').chmod(0o640)
    process = SimpleNamespace(pid=999999999, poll=lambda: None)
    real_read = Path.read_text
    def read(path, *args, **kwargs):
        return FAKE_STAT if str(path) == '/proc/999999999/stat' else real_read(path, *args, **kwargs)
    def mime(args, **kwargs):
        config = Path(kwargs['env']['XDG_CONFIG_HOME'])
        data = Path(kwargs['env']['XDG_DATA_HOME'])
        desktop = next((data / 'applications').glob('putgdsurface*.desktop'))
        if args[1] == 'default':
            (config / 'mimeapps.list').write_bytes(b'x-scheme-handler/https=' + desktop.name.encode())
        return subprocess.CompletedProcess(args, 0, desktop.name + '\n', '')
    client = SimpleNamespace(broken=False, close=lambda: None,
                             call=lambda *args: ['tab'] if args[0].endswith('GetWindowHandles') else None,
                             script=lambda *args, **kwargs: True)
    return [patch.dict(browser.os.environ, {'XDG_CONFIG_HOME': str(configs[1]),
                                            'XDG_DATA_HOME': str(private_data)}),
            patch.object(browser.pwd, 'getpwuid', return_value=SimpleNamespace(pw_dir=str(home))),
            patch.object(browser.subprocess, 'Popen', return_value=process),
            patch.object(browser, '_Marionette', return_value=client),
            patch.object(browser, '_firefox_mains', return_value=[]),
            patch.object(browser.subprocess, 'run', side_effect=mime),
            patch.object(Path, 'read_text', read)]


class StartedByTheClick(unittest.TestCase):
    """The real Debian and Kubuntu desktops, 2026-12-23: no browser was chosen there, so the link of a banner opened in the first program that takes http."""

    def setup(self, home, stack):
        originals = [b'a', b'b']
        for item in _real_setup(home, [home / '.config', home / 'isolated/config'], originals):
            stack.enter_context(item)

    def test_nothing_starts_before_it_and_the_handler_is_an_ordinary_firefox_of_the_check(self):
        with tempfile.TemporaryDirectory() as temporary, contextlib.ExitStack() as stack:
            home = Path(temporary)
            self.setup(home, stack)
            stack.enter_context(patch.object(browser.shutil, 'which', return_value='/usr/bin/firefox'))
            ended = stack.enter_context(patch.object(browser, '_terminate'))
            state = browser._prepare({'on_click': True})
            browser.subprocess.Popen.assert_not_called()
            self.assertIsNone(state['pid'])     # #3621 gives the process back too, and here is none
            handlers = list(home.rglob('putgdsurface*.desktop'))
            self.assertEqual(len(handlers), 2)      # the portal reads one profile, gio the other
            for handler in handlers:
                line = next(row for row in handler.read_text().splitlines() if row.startswith('Exec='))
                self.assertIn('"--profile" "%s"' % state['directory'], line)
                self.assertTrue(line.endswith(' %u'))
                # Over the whole screen it would hold back GNOME's next banner.
                self.assertNotIn('--kiosk', line)
                self.assertNotIn('--marionette', line)
            # The Firefox that the click started ends with the check, and one that ran before stays.
            browser._firefox_mains.return_value = [(41, '5', [b'firefox', b'--profile', state['directory'].encode()]), (42, '5', [b'firefox'])]
            self.assertEqual(browser._restore(state), {'restored': True, 'foreign': 0})
            self.assertEqual([call.args for call in ended.call_args_list], [(41, '5')])
            self.assertEqual([(home / name / 'mimeapps.list').read_bytes() for name in ('.config', 'isolated/config')], [b'a', b'b'])
            self.assertFalse(list(home.rglob('putgdsurface*.desktop')))

    def test_without_firefox_nothing_is_changed(self):
        with tempfile.TemporaryDirectory() as temporary, contextlib.ExitStack() as stack:
            home = Path(temporary)
            self.setup(home, stack)
            stack.enter_context(patch.object(browser.shutil, 'which', return_value=None))
            with self.assertRaisesRegex(RuntimeError, 'Firefox is not installed'):
                browser._prepare({'on_click': True})
            self.assertEqual((home / '.config/mimeapps.list').read_bytes(), b'a')
            self.assertFalse(list(home.rglob('putgdsurface*.desktop')))

    def test_its_page_is_not_looked_at(self):
        ctx, asked = FakeContext(), []

        def remote(ctx, action, values, **_):
            asked.append((action, values.get('on_click')))
            return {'directory': '/private/firefox', 'port': 1234, 'restored': True}
        with patch.object(browser, '_remote', remote), browser.default_browser(ctx, on_click=True), self.assertRaisesRegex(RuntimeError, 'on_click'):
            browser.open_and_verify(ctx, lambda: None, {'kind': 'local', 'name': 'a', 'preview': False})
        self.assertEqual(asked, [('prepare', True), ('restore', None)])


class WhatWentWrongThere(unittest.TestCase):
    """The real Debian desktop, 2026-12-23: "driver error: RuntimeError at tray.py:3152" was all that the run said."""

    def test_an_error_nobody_expected_says_its_kind_and_the_line_and_nothing_private(self):
        import base64
        import re
        file = Path(browser.__file__)
        given = base64.b64encode(json.dumps({'private': 'made-up-token'}).encode()).decode()
        done = subprocess.run([sys.executable, '-', 'restore', given], input=file.read_text(), capture_output=True, text=True, timeout=30)
        error = json.loads(done.stdout)['error']
        line = re.fullmatch(r'KeyError at browser\.py:(\d+)', error)
        self.assertTrue(line, error)
        self.assertIn("state['directory']", file.read_text().splitlines()[int(line[1]) - 1])
        self.assertNotIn('made-up-token', done.stdout + done.stderr)

    def test_the_receipt_has_its_words(self):
        from tools.lab.surface_driver.redact import Redactor
        ctx = SimpleNamespace(shell=lambda *_, **__: {'returncode': 0, 'stdout': '{"error": "Firefox is not installed"}'})
        with self.assertRaises(RuntimeError) as raised:
            browser._remote(ctx, 'prepare', {})
        self.assertEqual(Redactor().exception(raised.exception), 'driver error: HelperError: Target browser helper: Firefox is not installed')
        self.assertEqual(Redactor().exception(RuntimeError('made-up-token')), 'driver error: RuntimeError')


class FailurePath(unittest.TestCase):
    def remote(self, events, **overrides):
        def remote(ctx, action, values, timeout=None, cleanup=False):
            events.append((action, cleanup))
            if action in overrides:
                value = overrides[action]
                if isinstance(value, BaseException):
                    raise value
                return value(events) if callable(value) else value
            return {'prepare': {'directory': '/private/firefox', 'port': 1234}, 'restore': {'restored': True},
                    'observe': {'url_host': '127.0.0.1', 'title': 'fixture.txt', 'matched': True},
                    'recover': {'recovered': 0}}.get(action, {'blank': True, 'safe': True})
        return remote

    def test_stray_firefox_found_at_restore_fails_a_passing_run(self):
        # Validator N1: one started after the observation is still stopped and named.
        ctx, events = FakeContext(), []
        with patch.object(browser, '_remote', self.remote(events, restore={'restored': True, 'foreign': 1})):
            with self.assertRaisesRegex(RecipeFailed, 'no Firefox started outside the private profile'):
                with browser.default_browser(ctx):
                    browser.open_and_verify(ctx, lambda: None, ctx.upload['expect'])


class ForeignAfterMatch(unittest.TestCase):
    def test_stray_firefox_beside_a_matching_tab_fails_without_frame_and_is_stopped(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / 'transaction.json').write_text(json.dumps(
                {'directory': str(directory), 'since': 100, 'foreign': [], 'desktops': [], 'backups': [],
                 'pid': None}))
            stray = (11, '150', [b'/usr/lib/firefox/firefox', b'http://127.0.0.1/private-token/f.txt'])
            client = SimpleNamespace(broken=False, close=lambda: None,
                                     call=lambda *args: ['page'] if args[0].endswith('GetWindowHandles') else None,
                                     script=lambda source, args=(), asynchronous=False:
                                         True if asynchronous else {'matched': True, 'url_host': 'h', 'title': 't'})
            with patch.object(browser, '_Marionette', return_value=client), patch.object(browser.time, 'sleep'), \
                 patch.object(browser, '_firefox_mains', return_value=[stray]):
                result = browser._target('observe', {'directory': str(directory), 'port': 1, 'expect': {}})
                self.assertEqual(result, {'matched': False, 'foreign': 1})
                with patch.object(browser, '_terminate') as terminate:
                    self.assertEqual(browser._restore({'directory': str(directory)}), {'restored': True, 'foreign': 1})
                terminate.assert_called_once_with(11, '150')


class CreatedDirectoriesExact(unittest.TestCase):
    def test_restore_never_removes_what_setup_did_not_record(self):
        # Validator N2: an empty directory another program made inside a
        # created directory, and a created ~/snap that now holds other snaps.
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            configs = [home / '.config', home / 'isolated/config']
            with contextlib.ExitStack() as stack:
                for item in _real_setup(home, configs, [b'a', b'b']):
                    stack.enter_context(item)
                stack.enter_context(patch.object(browser, '_terminate'))
                state = browser._prepare({'profile_root': '~/snap/firefox/common'})
                created = json.loads((Path(state['directory']) / 'transaction.json').read_text())['created']
                self.assertEqual(created[:3], [str(home / p) for p in ('snap', 'snap/firefox', 'snap/firefox/common')])
                (home / 'snap/firefox/common/Crash Reports').mkdir()
                (home / 'snap/firefox/1234').mkdir()  # snapd's revision data.
                (home / 'snap/chromium/common').mkdir(parents=True)  # Another snap.
                (home / 'isolated/data/applications/other-empty').mkdir()
                browser._restore(state)
            self.assertFalse((home / 'snap/firefox/common').exists())
            self.assertTrue((home / 'snap/firefox/1234').is_dir())
            self.assertTrue((home / 'snap/chromium/common').is_dir())
            self.assertTrue((home / 'isolated/data/applications/other-empty').is_dir())
            self.assertFalse(list(home.rglob('putgdsurface*.desktop')))


class RecipeContracts(unittest.TestCase):
    def test_physical_desktops_and_boat_heads_rejected(self):
        ctx = FakeContext()
        for placement in ('native', 'boat'):
            ctx.placement = placement
            with self.assertRaises(RecipeBlocked):
                links.history_open_link(ctx)
        self.assertFalse(ctx.events)

    def test_on_nixos_the_row_is_clicked_only_when_history_is_in_front_of_the_browser(self):
        """The page of the first way lay over History, and the click on the row was refused (2026-12-23)."""
        for desktop, raised in (('nixos-hyprland-wayland', True), ('omarchy-hyprland-wayland', False), ('fedora-gnome-wayland', False)):
            ctx = FakeContext()
            ctx.environment = {'desktop': desktop}
            ctx.focus = lambda window, raise_window=False: ctx.events.append(('focus', window, raise_window))
            ctx.note = lambda text: None
            with self.subTest(desktop=desktop), patch.multiple(
                    links, default_browser=MagicMock(), open_and_verify=lambda ctx, opens, expect: opens()), \
                    patch.object(links.in_turn, 'look', side_effect=lambda ctx, breaks, seen, *rest, **more: seen()), patch.object(links.in_turn, 'end'), \
                    patch.multiple(links.history, _wait_menu=Mock(), _click_history_node=lambda ctx, node: ctx.events.append(('row', node['name']))):
                links.history_open_link.__wrapped__(ctx)
                before = ctx.events[:[event[0] for event in ctx.events].index('row')]
                self.assertEqual(before[-1] == ('focus', 'history', True), raised)


class PasteIntoFirefox(unittest.TestCase):
    """The link goes into Firefox while put.gd's window has the keyboard."""

    def setUp(self):
        self.done = []

    @staticmethod
    def desktop(*, history=None, notice=None, x=0):
        """NixOS's Hyprland as its own tools list it, bottom to top: History beside a Firefox that fills the screen, and what else is there."""
        client = lambda address, name, pid, frame, more: {'address': address, 'class': name, 'pid': pid, 'at': frame[:2], 'size': frame[2:], 'workspace': {'id': 1}, **more}
        clients = [client('0x1', 'gd.put.putgd', 7, [x + 960, 30, 960, 1050], {'focusHistoryID': 0, **(history or {})}),
                   client('0x2', 'putgdsurfacek3_x9qab', 5000, [x, 0, 1920, 1080], {'fullscreen': 2, 'focusHistoryID': 1})]
        layers = {'Virtual-1': {'levels': {'0': [{'address': '0x3', 'x': x, 'y': 0, 'w': 1920, 'h': 1080, 'namespace': 'wallpaper', 'pid': 8}],
                                           '3': [{'address': '0x4', 'namespace': 'notifications', 'pid': 9, **notice}] if notice else []}}}
        return probe.hyprland_parse(clients, [{'activeWorkspace': {'id': 1}}], layers, {'address': '0x1'})['windows']

    def paste(self, desktop, windows, box=None, later=()):
        """What was clicked and pressed. The desktop gives a click to what is on top there. LATER comes up once the click is on its way."""
        ctx, done = FakeContext(), self.done
        done.clear()
        ctx.desktop, ctx.profile = desktop, {'compositor': {'kind': 'hyprctl'}}
        ctx.target = SimpleNamespace(key=lambda chord: done.append(chord))
        ctx._probe = lambda name, query: {'windows': windows}

        box = {'x': 960, 'y': 30, 'width': 960, 'height': 1050, **(box or {})}
        ctx.geometry = lambda role: box

        def click(x, y, head, still_drawn):
            windows.extend(later)
            if not still_drawn(None):
                raise RecipeBlocked('the drawn target moved or was covered before the input')
            done.append((x, y))
            at = x / box.get('scale', 1) + box.get('screen_x', 0), y / box.get('scale', 1) + box.get('screen_y', 0)
            hit = probe.hyprland_pick(at, {'windows': windows})['window']
            for w in windows:
                w['focus'] = w is hit
        ctx.click_drawn = click
        running = {id(ctx): {'state': {'directory': '/home/lab/.cache/x/putgd-surface-k3_x9qab', 'port': 1, 'pid': 4100}}}
        with patch.dict(browser._ACTIVE, running), patch.object(links, 'qcodes', lambda chord: chord), patch.object(links, 'input_release', lambda *_, **__: contextlib.nullcontext()), \
                patch.object(links.time, 'sleep'):
            links._paste(ctx, behind=True)
        return done

    def test_nixos_has_no_key_for_it_so_the_browser_is_clicked(self):
        # 2026-12-23: Alt+Tab did nothing there, the link was pasted into History, and Firefox stayed blank.
        # The window's class is the name that default_browser gives its private Firefox, not "firefox". It fills the screen again by then.
        _, mine, firefox = self.desktop()
        clicked = [(960, 540), 'Ctrl+L', 'Ctrl+V', 'Return']
        self.assertEqual(self.paste('nixos-hyprland-wayland', self.desktop()), clicked)
        # A wrapper that gives Firefox another name leaves its process.
        self.assertEqual(self.paste('nixos-hyprland-wayland', [mine, dict(firefox, wm_class='firefox', pid=4100)]), clicked)
        # A Firefox of somebody else never gets the link.
        for windows in ([mine, dict(firefox, minimized=True)], [mine, dict(firefox, wm_class='firefox')]):
            with self.assertRaisesRegex(RecipeBlocked, '0 windows of the private Firefox'):
                self.paste('nixos-hyprland-wayland', windows)

    def test_what_lies_over_firefox_never_gets_the_click(self):
        # History floats over the middle of a Firefox that fills the screen, or a notification or the launcher is there.
        floating = {'floating': True, 'at': [600, 200], 'size': [900, 700]}
        over = {'x': 760, 'y': 400, 'w': 400, 'h': 200}
        cases = ((self.desktop(history={**floating, 'allowedOverFullscreen': True}), 'another window'), (self.desktop(history={**floating, 'pinned': True}), 'another window'),
                 (self.desktop(notice=over), 'a panel or notification'))
        for windows, who in cases:
            with self.assertRaisesRegex(RecipeBlocked, who + ' would get the click'):
                self.paste('nixos-hyprland-wayland', windows)
            self.assertEqual(self.done, [])
        # It came up while the click was on its way.
        with self.assertRaisesRegex(RecipeBlocked, 'a panel or notification would get the click'):
            self.paste('nixos-hyprland-wayland', self.desktop(), later=self.desktop(notice=over)[-1:])
        self.assertEqual(self.done, [])
        # At the corner it is in nobody's way.
        self.assertEqual(self.paste('nixos-hyprland-wayland', self.desktop(notice={'x': 1500, 'y': 20, 'w': 400, 'h': 120}))[0], (960, 540))

    def test_the_click_is_in_the_monitors_own_pixels(self):
        self.assertEqual(self.paste('nixos-hyprland-wayland', self.desktop(), box={'scale': 2})[0], (1920, 1080))
        self.assertEqual(self.paste('nixos-hyprland-wayland', self.desktop(x=1280), box={'screen_x': 1280, 'scale': 1.5})[0], (1440, 810))

    def test_the_others_keep_their_key(self):
        for desktop in ('omarchy-hyprland-wayland', 'fedora-budgie-wayland', 'mint-cinnamon-x11'):
            self.assertEqual(self.paste(desktop, []), ['Alt+Tab', 'Ctrl+L', 'Ctrl+V', 'Return'])


if __name__ == '__main__':
    unittest.main()
