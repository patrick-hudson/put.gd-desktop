#!/usr/bin/env python3
"""What each desktop says about the hotkeys it holds for put.gd, read from its own answer."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.fixtures import hotkeys, tray
from tools.lab.surface_driver.probe import matches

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
                f'<keybind key="C-S-1"><action name="Execute" command="{command}region"/></keybind>'
                f'<keybind key="undefined"><action name="Execute" command="{command}window"/></keybind>'
                '<keybind key="C-S-2"><action name="Execute" command="other"/></keybind></keyboard></labwc_config>')
            said = subprocess.run([sys.executable, '-c', hotkeys.LABWC.replace('/proc', root + '/proc')],
                                  capture_output=True, text=True, timeout=10)
        self.assertEqual((said.stdout, said.returncode), ('region\n', 0), said.stderr)
        self.assertEqual(asked('labwc-bridge', said.stdout), {'region'})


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
