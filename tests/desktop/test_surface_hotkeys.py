#!/usr/bin/env python3
"""What each desktop says about the hotkeys it holds for put.gd, read from its own answer."""
import ast
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.fixtures import desktop, hotkeys, tray
from tools.lab.surface_driver.probe import matches
from tools.lab.map_suite import suite
from tools.lab.surface_driver.recipes import hotkey_back, settings

CHORDS = {'region': 'Ctrl+Shift+1', 'window': 'Ctrl+Shift+2'}


def asked(channel, stdout='', returncode=0):
    ctx = SimpleNamespace(profile={'tray': {'shortcut_channel': channel}},
                          shell=lambda script: {'returncode': returncode, 'stdout': stdout, 'stderr': ''})
    return hotkeys.held(ctx, CHORDS)


class Held(unittest.TestCase):
    def test_hyprland(self):
        ours = {'description': 'put.gd: Capture region', 'modmask': 5, 'key': '1'}
        rows = [ours, {**ours, 'description': 'Workspace 2', 'key': '2'}, {**ours, 'modmask': 64, 'key': '2'}]
        self.assertEqual(asked('hyprland-global-shortcuts', json.dumps(rows)), {'region'})
        self.assertEqual(asked('hyprland-global-shortcuts', '[]'), set())

    def test_x11_and_gnome_name_the_keys_nobody_else_can_take(self):
        self.assertEqual(asked('x11', '2\n'), {'window'})
        taken = json.dumps({'type': 's', 'data': [json.dumps(['<Control><Shift>1'])]})
        self.assertEqual(asked('gnome-extension', taken), {'region'})

    def test_kde_answers_for_the_whole_program(self):
        self.assertEqual(asked('kglobalaccel', 'b true\n'), set(CHORDS))
        self.assertEqual(asked('kglobalaccel', 'b false\n'), set())

    def test_no_answer_is_never_read_as_no_hotkey(self):
        for channel in ('x11', 'gnome-extension', 'kglobalaccel', 'labwc-bridge', 'hyprland-global-shortcuts'):
            with self.assertRaises(RecipeBlocked):
                asked(channel, returncode=1)
        with self.assertRaises(RecipeBlocked):
            asked('kglobalaccel', '')
        with self.assertRaises(RecipeBlocked):
            asked('something-new')

    def test_labwc_keys_come_from_the_file_labwc_reads(self):
        with tempfile.TemporaryDirectory() as root:
            process = Path(root, 'proc/41')
            process.mkdir(parents=True)
            Path(root, 'proc/42').mkdir()       # a process that ended meanwhile
            process.joinpath('cmdline').write_bytes(b'/usr/bin/labwc\0-C\0' + root.encode() + b'/conf\0')
            process.joinpath('environ').write_bytes(b'HOME=/nowhere\0')
            os.mkdir(root + '/conf')
            command = 'dbus-send --session org.putgd.App.Budgie.Trigger string:'
            Path(root, 'conf/rc.xml').write_text(
                '<labwc_config xmlns="http://openbox.org/3.4/rc"><keyboard>'
                f'<keybind key="C-S-1" bridge="customputgd-region"><action name="Execute" command="{command}region"/></keybind>'
                f'<keybind key="undefined" bridge="customputgd-window"><action name="Execute" command="{command}window"/></keybind>'
                '<keybind key="C-S-2" bridge="custom-putgd-lab"><action name="Execute" command="other"/></keybind></keyboard></labwc_config>')
            said = subprocess.run([sys.executable, '-c', hotkeys.LABWC.replace('/proc', root + '/proc')],
                                  capture_output=True, text=True, timeout=10)
            named = subprocess.run([sys.executable, '-c', hotkeys.BRIDGE.replace('/proc', root + '/proc')],
                                   capture_output=True, text=True, timeout=10)
        self.assertEqual((said.stdout, said.returncode), ('region\n', 0), said.stderr)
        self.assertEqual((named.stdout.split(), named.returncode), (['customputgd-region', 'custom-putgd-lab'], 0), named.stderr)
        self.assertEqual(asked('labwc-bridge', said.stdout), {'region'})


class Desktop:
    """One key, whoever has it first, and put.gd, which asks for it when its settings change or when Check again is clicked."""

    latest = None

    def __init__(self, channel, saved='@as []'):
        Desktop.latest, self.late, self.checking, self.in_front = self, 0, 0, True
        self.channel, self.owner, self.asked, self.ran, self.finalizers = channel, None, '', [], []
        self.settings, self.entry, self.refused = saved, {}, False
        self.path = None
        self.coming = None      # Budgie's bridge rewrites labwc's file some time after the shortcuts changed
        self.watches = channel == 'labwc-bridge'      # put.gd reads Budgie's file whenever it changes
        self.ctx = SimpleNamespace(profile={'tray': {'shortcut_channel': channel}, 'guest': True, 'session': 'wayland', 'compositor': {}}, placement='guest',
                                   fixture=self.fixture, shell=self.shell, call=self.call, wait=self.wait,
                                   blocked=self.stop, expect=self.assert_, focus=self.focus,
                                   geometry=lambda window: {'window_id': 7}, windows=lambda: [{'window_id': 7, 'states': {'active': self.in_front}}],
                                   _probe=lambda name, query: {'windows': [{'id': 7, 'focus': self.in_front}, {'id': 8, 'focus': not self.in_front}]})
        self.scope = SimpleNamespace(ctx=self.ctx, patch=self.patch, defer=lambda label, function, **more: self.finalizers.append(function))

    def assert_(self, right, words):
        if not right:
            raise RecipeFailed(words)

    def stop(self, words):
        raise RecipeBlocked(words)

    def wait(self, seen, words, timeout=0):
        for _ in range(5):
            if seen():
                return
            self.passes()
        raise RecipeFailed(words)

    def passes(self):
        """A moment later. The desktop lets go of put.gd's key some time after put.gd said that it wants none."""
        if self.late:
            self.late -= 1
            if not self.late:
                self.owner = None
        if self.coming:
            left, wants = self.coming
            self.coming = (left - 1, wants) if left > 1 else None
            if not self.coming:
                self.other(wants)
        if self.watches and self.refused and not self.owner:
            self.check_again()
        if self.checking:
            self.checking -= 1
            if not self.checking:
                self.check_again()

    def focus(self, window):
        """As the driver does it: this may bring the window to the front, and then put.gd checks by itself, on a slow desktop for some time."""
        if not self.in_front:
            self.in_front, self.checking = True, 3

    def call(self, name, params=None):
        return {'status': {'checking': bool(self.checking)}} if name == 'ui.hotkeys' else self.status()

    def fixture(self, name):
        return desktop.binding(self.scope) if name == 'settings-binding-conflict' else None

    def patch(self, patch):
        self.asked = patch['actions']['region']['shortcut']
        if not self.asked and self.owner == 'put.gd':
            self.late, self.refused = 1 if self.channel == 'gnome-extension' else 3, False
        else:
            self.check_again()

    def check_again(self):
        if self.owner == 'put.gd':
            self.owner = None
        self.refused = bool(self.asked and self.owner)
        if self.asked and not self.owner:
            self.owner = 'put.gd'

    def status(self):
        region = {'requested': self.asked, 'bound': self.owner == 'put.gd' and not self.late}
        if self.channel == 'gnome-extension':       # it never says that it isn't done yet
            region.update({'error': 'shortcut_conflict'} if self.refused else {} if self.asked else {'error': 'disabled'})
        else:
            region['state'] = 'shortcut_conflict' if self.refused else 'pending' if self.late else 'bound' if self.asked else 'unbound'
            if self.channel == 'hyprland-global-shortcuts':
                region['actual'] = [hotkeys.TAKEN] if self.owner == 'put.gd' else []
        return {'diagnostics': {'shortcuts': {'available': True, 'bindings': {'region': region}}}}

    def other(self, wants):
        if wants and not self.owner:
            self.owner = 'other'
        elif not wants and self.owner == 'other':
            self.owner = None
        return self.owner == 'other'

    def shell(self, script):
        self.ran.append(script)
        words, answer = shlex.split(script), ''
        if 'setShortcutKeys' in words:      # as KDE answers: the keys it gave
            has = self.other('117440571' in words)
            answer = 'a(ai) 1 4 117440571 0 0 0' if has else 'a(ai) 0'
        elif 'eval' in words:
            self.other(words[-1].startswith('hl.bind('))
            answer = 'ok'
        elif 'gsettings' in words:
            verb, schema, *rest = words[words.index('gsettings') + 1:]
            budgie = self.channel == 'labwc-bridge'
            own = 'org.%s.settings-daemon.plugins.media-keys' % ('buddiesofbudgie' if budgie else 'gnome')
            base = '/' + own.replace('.', '/') + '/custom-keybindings/'
            if ':' in schema or schema != own:
                entry = re.fullmatch(re.escape(own + '.custom-keybinding:' + base) + '([^/]+)/', schema)
                # The bridge clears away only what has "custom" in its name, and put.gd takes "customputgd" for its own.
                if not entry or budgie and ('custom' not in entry[1] or entry[1].startswith('customputgd')):
                    raise AssertionError('not a shortcut of the person\'s own here: ' + schema)
                self.path = base + entry[1] + '/'
            if verb == 'get':
                answer = self.settings
            elif verb == 'reset-recursively':
                self.entry = {}
            elif ':' in schema:
                self.entry[rest[0]] = ast.literal_eval(rest[1])
            else:
                self.settings = rest[1]
                wants = self.path in rest[1] and self.entry.get('binding') == '<Control><Shift>F12'
                if budgie:
                    self.coming = 9, wants
                else:
                    self.other(wants)
        elif words[-1] == hotkeys.LABWC:
            answer = 'region' if self.owner == 'put.gd' else ''
        elif words[-1] == hotkeys.BRIDGE:
            answer = self.path.split('/')[-2] if self.owner == 'other' else ''
        return {'returncode': 0, 'stdout': answer + '\n', 'stderr': ''}


CHANNELS = ('kglobalaccel', 'gnome-extension', 'hyprland-global-shortcuts')


@mock.patch('time.sleep', lambda seconds: Desktop.latest.passes())
class AnotherProgram(unittest.TestCase):
    def test_the_desktop_refuses_putgd_the_hotkey_until_the_other_program_is_gone(self):
        for channel in CHANNELS:
            with self.subTest(channel):
                seen = Desktop(channel)
                held = desktop.binding(seen.scope)
                self.assertEqual((held.state, seen.owner, seen.refused), ('conflict', 'other', True))
                held.release()
                self.assertEqual((seen.owner, seen.refused), (None, True))      # free, but put.gd hasn't asked again
                ran = len(seen.ran)
                for function in seen.finalizers:
                    function()
                self.assertEqual(len(seen.ran), ran)        # given back once

    def test_the_other_program_comes_only_when_the_desktop_has_let_go_of_the_key(self):
        for channel in CHANNELS:
            with self.subTest(channel):
                seen, late = Desktop(channel), []
                other = seen.other
                seen.other = lambda wants: (late.append(seen.late) if wants else None) or other(wants)
                desktop.binding(seen.scope)
                self.assertEqual(late, [0])

    def test_the_other_program_goes_too_when_the_check_stops_early(self):
        for channel in CHANNELS:
            with self.subTest(channel):
                seen = Desktop(channel)
                desktop.binding(seen.scope)
                for function in seen.finalizers:
                    function()
                self.assertIsNone(seen.owner)

    def test_gnome_keeps_the_shortcuts_a_person_already_had(self):
        for saved in ('@as []', "['/org/gnome/x/custom0/']"):
            seen = Desktop('gnome-extension', saved)
            held = desktop.binding(seen.scope)
            self.assertEqual(len(ast.literal_eval(seen.settings)), saved.count('/org') + 1)
            held.release()
            self.assertEqual((seen.settings, seen.entry), (saved, {}))

    def test_a_desktop_that_says_no_to_the_other_program_stops_the_check(self):
        for channel, answer in (('kglobalaccel', 'a(ai) 1 4 0 0 0 0'), ('hyprland-global-shortcuts', 'error: no lua here')):
            ctx = SimpleNamespace(profile={'tray': {'shortcut_channel': channel}}, shell=lambda script: {'returncode': 0, 'stdout': answer})
            with self.assertRaises(RecipeBlocked):
                hotkeys.another_program(ctx)[0]()

    def test_other_desktops_have_no_such_program_here(self):
        for channel in ('x11', None):
            self.assertIsNone(hotkeys.another_program(SimpleNamespace(profile={'tray': {'shortcut_channel': channel}})))

    def checked(self, seen, click):
        def act(ctx, do, right, **words):       # as a red run does it: first without the click
            with self.assertRaises(RecipeFailed):
                right()
            do()
            right()

        seen.ctx.red, clicked = False, mock.Mock(side_effect=click)
        with mock.patch.multiple(settings, opened=mock.Mock(), frame=mock.Mock(), live_click=clicked,
                                 get=lambda ctx: {'document': {'actions': seen.asked}}), \
                mock.patch.multiple(settings.in_turn, act=act, found=mock.Mock(), end=mock.Mock()):
            settings.shortcut_refresh(seen.ctx)
        return clicked.call_args.args[1]

    def test_check_again_and_nothing_else_brings_the_hotkey_back(self):
        for channel in CHANNELS:
            with self.subTest(channel):
                seen = Desktop(channel)
                self.assertEqual(self.checked(seen, lambda *a: seen.check_again()), 'refreshShortcutSupport')
                with self.assertRaises(RecipeFailed):
                    self.checked(Desktop(channel), lambda *a: None)

    def test_a_window_that_comes_to_the_front_is_never_the_click(self):
        for channel in CHANNELS:
            for button in ('works', 'dead'):
                with self.subTest(channel, button=button):
                    seen, clicked = Desktop(channel), []
                    seen.in_front = False
                    with self.assertRaisesRegex(RecipeBlocked, 'before anyone can click'):
                        self.checked(seen, lambda *a: clicked.append(a) or button == 'works' and seen.check_again())
                    self.assertEqual((clicked, seen.owner), ([], 'put.gd'))

    def test_no_click_when_another_window_has_the_focus(self):
        for session in ('wayland', 'x11'):
            with self.subTest(session):
                seen, clicked = Desktop('kglobalaccel'), []
                seen.ctx.profile['session'] = session
                seen.in_front, seen.ctx.focus = False, lambda window: None      # it comes after focus()
                with self.assertRaisesRegex(RecipeBlocked, 'another window has the focus'):
                    self.checked(seen, lambda *a: clicked.append(a))
                self.assertEqual(clicked, [])

    def test_a_key_that_this_check_cannot_free_stops_it(self):
        seen = Desktop('x11')
        seen.owner = 'other'
        seen.patch({'actions': {'region': {'shortcut': hotkeys.TAKEN}}})
        with self.assertRaises(RecipeBlocked):
            self.checked(seen, lambda *a: seen.check_again())

    def test_a_putgd_that_notices_by_itself_is_no_pass(self):
        seen = Desktop('kglobalaccel')
        gone = seen.other
        seen.other = lambda wants: gone(wants) or (not wants and seen.check_again()) or False
        with self.assertRaises(RecipeBlocked):
            self.checked(seen, lambda *a: None)


@mock.patch('time.sleep', lambda seconds: Desktop.latest.passes())
class BackByItself(unittest.TestCase):
    """Budgie: put.gd has a freed hotkey again before anyone can click."""

    def run_check(self, seen, red=False, starts=True, saved=None, ends=True, phase='acquiring'):
        self.kept, self.frames, self.pressed, self.cancelled, captures = [], [], [], [], []

        def act(ctx, do, right, **words):
            self.assertEqual(words['shows'], hotkey_back.SHOWS)
            if red:
                with self.assertRaises(RecipeFailed) as missed:
                    right()
                self.assertEqual(str(missed.exception), hotkey_back.SHOWS)
            do()
            right()

        def call(name, params=None):
            if name == 'operation.recent':
                return {'operations': [{'id': 'old', 'action': 'region', 'state': 'completed'}, *captures]}
            if name == 'operation.cancel':
                self.cancelled.append(params['id'])
                if ends:
                    captures[0]['state'] = 'cancelled'
                return {}
            return ordinary(name, params)

        def press(chord, head, drawn):
            self.pressed.append(chord)
            if starts and seen.owner == 'put.gd':
                # As put.gd answers since #3685: the state stays, the phase tells.
                captures.append({'id': 'new', 'action': 'region', 'state': 'accepted', 'phase': phase})
        ordinary, seen.ctx.call = seen.ctx.call, call
        seen.ctx.red, seen.ctx.key_drawn = False, press
        seen.ctx.frame = lambda label, window=None: self.frames.append((label, seen.owner))
        with mock.patch.multiple(hotkey_back, opened=mock.Mock(), get=lambda ctx: {'document': {'actions': saved.pop(0) if saved else 'same'}}), \
                mock.patch.multiple(hotkey_back.in_turn, act=act, found=lambda ctx, **what: self.kept.append(what), end=mock.Mock()):
            hotkey_back.by_itself(seen.ctx)

    def test_it_comes_back_without_a_click_and_starts_a_capture(self):
        for red in (False, True):
            with self.subTest(red=red):
                seen = Desktop('labwc-bridge')
                seen.focus = seen.ctx.focus = lambda window: self.fail('nobody touches the window')
                self.run_check(seen, red)
                self.assertEqual(self.frames, [('refused', 'other'), ('back', 'put.gd'), ('the-capture-the-hotkey-started', 'put.gd')])
                self.assertEqual((self.pressed, self.cancelled), ([hotkeys.TAKEN], ['new']))
                self.assertEqual([(k['put_gd_has_the_hotkey'], k['the_desktop_has_it_for_put_gd']) for k in self.kept],
                                 [(False, False)] * (2 if red else 1) + [(True, True)])
                self.assertIsNone(self.kept[0]['seconds_since_the_other_program_let_go'])
                self.assertIsNotNone(self.kept[-1]['seconds_since_the_other_program_let_go'])

    def test_a_putgd_that_never_looks_again_fails(self):
        seen = Desktop('labwc-bridge')
        seen.watches = False
        with self.assertRaisesRegex(RecipeFailed, hotkey_back.SHOWS):
            self.run_check(seen)
        self.assertFalse(self.kept[-1]['put_gd_has_the_hotkey'])

    def test_a_hotkey_that_only_putgd_believes_in_fails(self):
        seen = Desktop('labwc-bridge')
        shell = seen.ctx.shell
        seen.ctx.shell = lambda script: {'returncode': 0, 'stdout': '', 'stderr': ''} if script.endswith(shlex.quote(hotkeys.LABWC)) else shell(script)
        with self.assertRaisesRegex(RecipeFailed, hotkey_back.SHOWS):
            self.run_check(seen)

    def test_a_hotkey_that_starts_nothing_or_changed_settings_fail(self):
        with self.assertRaisesRegex(RecipeFailed, 'the hotkey starts a capture'):
            self.run_check(Desktop('labwc-bridge'), starts=False)
        with self.assertRaisesRegex(RecipeFailed, 'the saved hotkeys are unchanged'):
            self.run_check(Desktop('labwc-bridge'), saved=['one', 'another'])

    def test_a_capture_that_never_gets_to_its_selector_fails_and_is_cancelled(self):
        with self.assertRaisesRegex(RecipeFailed, 'the hotkey starts a capture'):
            self.run_check(Desktop('labwc-bridge'), phase='')
        self.assertEqual(self.cancelled, ['new'])

    def test_a_cancelled_capture_that_goes_on_fails(self):
        with self.assertRaisesRegex(RecipeFailed, 'the capture is over once it is cancelled'):
            self.run_check(Desktop('labwc-bridge'), ends=False)

    def test_the_other_programs_shortcut_is_budgies_own_and_not_putgds(self):
        gnome = hotkeys._gnome
        for wrong in (lambda ctx: gnome(ctx), lambda ctx: gnome(ctx, 'buddiesofbudgie'), lambda ctx: gnome(ctx, 'buddiesofbudgie', 'customputgd-lab')):
            with mock.patch.object(hotkeys, '_budgie', wrong), self.assertRaisesRegex(AssertionError, "not a shortcut of the person's own"):
                self.run_check(Desktop('labwc-bridge'))

    def test_it_waits_for_labwcs_file_and_gives_up_when_that_never_changes(self):
        seen = Desktop('labwc-bridge')
        take, give_back = hotkeys.another_program(seen.ctx)
        take()
        self.assertEqual((seen.owner, seen.coming), ('other', None))
        give_back()
        self.assertEqual((seen.owner, seen.coming), (None, None))
        seen.passes = lambda: None      # the bridge is not running
        with self.assertRaisesRegex(RecipeBlocked, 'Budgie did not give'):
            take()

    def test_the_other_programs_keys_are_cleared_even_when_the_desktop_never_lets_go(self):
        seen = Desktop('labwc-bridge')
        take, give_back = hotkeys.another_program(seen.ctx)
        take()
        self.assertTrue(seen.entry)
        seen.passes = lambda: None      # the bridge stopped
        with self.assertRaisesRegex(RecipeBlocked, 'Budgie did not take'):
            give_back()
        self.assertEqual(seen.entry, {})

    def test_putgds_own_hotkeys_in_budgies_list_stay(self):
        seen = Desktop('labwc-bridge')
        take, give_back = hotkeys.another_program(seen.ctx)
        take()
        seen.settings = seen.settings[:-1] + ", '/org/customputgd-window/']"      # put.gd binds another one meanwhile
        give_back()
        self.assertEqual(seen.settings, "['/org/customputgd-window/']")

    def test_each_desktop_starts_only_the_check_meant_for_it(self):
        for desktop_id in ('aurora-kde-wayland', 'debian-kde-wayland', 'fedora-budgie-wayland', 'fedora-gnome-wayland', 'kubuntu-kde-wayland', 'mint-cinnamon-x11',
                           'nixos-hyprland-wayland', 'omarchy-hyprland-wayland', 'ubuntu-gnome-wayland'):
            started = [name for name in ('settings.shortcut_refresh', 'hotkey_back.by_itself') if not suite.parked(name, desktop_id, 'guest')]
            self.assertEqual(started, ['hotkey_back.by_itself' if 'budgie' in desktop_id else 'settings.shortcut_refresh'], desktop_id)

    def test_it_is_not_for_other_desktops(self):
        with self.assertRaisesRegex(RecipeBlocked, 'about Budgie'):
            self.run_check(Desktop('kglobalaccel'))


class Row(unittest.TestCase):
    def test_the_button_is_found_by_either_name_of_its_role(self):
        for role in ('push button', 'button'):
            rows = [{'name': 'Capture region hotkey: Not set', 'role': role}, {'name': 'Capture region hotkey: Not set', 'role': 'label'},
                    {'name': 'Recording Capture region hotkey', 'role': role}]
            clicked = []

            def wait(check, words, timeout=0):
                value = check()
                if not value:
                    raise RecipeFailed(words)
                return value

            def accessible(query):
                return [row for row in rows if matches(row, {k: v for k, v in query.items() if k in ('name', 'role')})]

            ctx = SimpleNamespace(fixture=lambda name: None, view=lambda *a: None, use_catalog=lambda *a: None, wait=wait, accessible=accessible,
                                  profile={}, click=lambda target, window: clicked.append(target), call=lambda *a: {'settings': {'section': 'Shortcuts'}})
            recorder = tray.shortcut_recorder(SimpleNamespace(ctx=ctx, defer=lambda *a, **k: None))
            self.assertEqual(len(recorder.start('region')), 1, role)
            self.assertEqual(clicked[-1], 'text-glob:Capture region hotkey: *')

    def test_where_the_profile_names_the_button_the_settings_way_of_clicking_presses_it(self):
        from tools.lab.surface_driver.recipes import settings_input
        rows = [{'name': 'Capture region hotkey: Not set', 'role': 'push button'}]
        ctx = SimpleNamespace(fixture=lambda name: None, view=lambda *a: None, use_catalog=lambda *a: None, wait=lambda seen, *a, **k: seen(),
                              accessible=lambda query: rows, click=mock.Mock(), call=lambda *a: {'settings': {'section': 'Shortcuts'}},
                              profile={'settings': {'live_controls': {'recordRegionShortcut': {'name': 'x', 'role': 'push button'}}}})
        recorder = tray.shortcut_recorder(SimpleNamespace(ctx=ctx, defer=lambda *a, **k: None))
        with mock.patch.object(settings_input, 'click') as click:
            recorder.start('region')
        click.assert_called_once_with(ctx, 'recordRegionShortcut')
        ctx.click.assert_called_once_with('settingsSection2', window='settings')


if __name__ == '__main__':
    unittest.main()
