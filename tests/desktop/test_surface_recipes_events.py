"""Settings of a real desktop that a check changes for a moment."""
import json
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import events, in_turn, settings_effects, tray  # noqa: E402
from tools.lab.surface_driver.tray_look import Look  # noqa: E402


class OmarchysThemes(unittest.TestCase):
    """Omarchy's bar gets its colours from its theme, which it names "Tokyo Night" and is told as tokyo-night."""
    def spec(self, source='omarchy-theme'):
        def blocked(words):
            raise RecipeBlocked(words)
        return events._omarchy_themes(SimpleNamespace(blocked=blocked, call=lambda *_: {'diagnostics': {'trayTint': {'source': source}}}))

    def test_the_theme_is_read_changed_and_put_back_with_omarchys_own_commands(self):
        spec = self.spec()
        self.assertEqual((spec['light'], spec['dark']), ('catppuccin-latte', 'tokyo-night'))
        with tempfile.TemporaryDirectory() as folder:
            folder, programs = Path(folder), {
                # Only a session's own variables may reach Omarchy: put.gd's private folders would give it a theme nobody sees.
                'omarchy-theme-set': 'test -z "$XDG_CONFIG_HOME" && test "$OMARCHY_PATH" = /omarchy && test -d "$HOME/themes/$1" && echo "$1" > "$HOME/now"',
                'omarchy-theme-current': 'sed "s/-/ /g;s/\\b./\\U&/g" "$HOME/now"'}
            session = subprocess.Popen(['sleep', '60'], env={'PATH': os.environ['PATH'], 'OMARCHY_PATH': '/omarchy'})
            try:
                programs['pidof'] = 'echo %d' % session.pid
                for name, script in programs.items():
                    (folder / name).write_text('#!/bin/bash\n' + script + '\n')
                    (folder / name).chmod(0o755)
                for name in ('catppuccin-latte', 'tokyo-night'):
                    (folder / 'themes' / name).mkdir(parents=True)
                (folder / 'now').write_text('tokyo-night\n')

                def run(arguments):
                    return subprocess.run(arguments, capture_output=True, text=True, timeout=30, env={
                        'PATH': '%s:%s' % (folder, os.environ['PATH']), 'HOME': str(folder), 'WAYLAND_DISPLAY': '/run/user/1/wayland-1', 'XDG_CONFIG_HOME': '/private'})
                self.assertEqual(run(spec['read']).stdout.split(), ['tokyo-night'])
                for name in (spec['light'], spec['dark']):
                    self.assertEqual(run([*spec['write'], name]).returncode, 0)
                    self.assertEqual(run(spec['read']).stdout.split(), [name])
                self.assertNotEqual(run([*spec['write'], 'no-such-theme']).returncode, 0)
                self.assertEqual(run(spec['read']).stdout.split(), ['tokyo-night'])
            finally:
                session.kill()
                session.wait()

    def test_a_panel_whose_colours_come_from_elsewhere_is_left_alone(self):
        with self.assertRaisesRegex(RecipeBlocked, 'from default'):
            self.spec('default')


class OmarchysLightAndDark(unittest.TestCase):
    """The check of put.gd's own theme turns Omarchy light and dark with its themes, and believes only what every program is told."""
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.home, self.cleanup = Path(folder.name), []
        session = subprocess.Popen(['sleep', '60'], env={'PATH': os.environ['PATH'], 'OMARCHY_PATH': '/omarchy'})
        self.addCleanup(session.wait)
        self.addCleanup(session.kill)
        for name, script in {'pidof': 'echo %d' % session.pid, 'omarchy-theme-current': 'cat "$HOME/now"',
                             'omarchy-theme-set': 'echo "$1" > "$HOME/now"; test -e "$HOME/deaf" || { case "$1" in *latte) echo 2;; *) echo 1;; esac; } > "$HOME/told"',
                             'busctl': 'test "$XDG_RUNTIME_DIR" = /run/user/$(id -u) && echo "v v u $(cat "$HOME/told")"'}.items():
            (self.home / name).write_text('#!/bin/bash\n' + script + '\n')
            (self.home / name).chmod(0o755)
        (self.home / 'now').write_text('nord\n')
        (self.home / 'told').write_text('1\n')

    def desktop(self):
        def shell(script, cleanup=False, **_):
            self.cleanup.append(cleanup)
            done = subprocess.run(['bash', '-c', script], capture_output=True, text=True, timeout=30, env={
                'PATH': '%s:%s' % (self.home, os.environ['PATH']), 'HOME': str(self.home), 'WAYLAND_DISPLAY': 'wayland-1', 'XDG_RUNTIME_DIR': '/private'})
            return {'returncode': done.returncode, 'stdout': done.stdout}

        def blocked(words):
            raise RecipeBlocked(words)
        return settings_effects._omarchys_colours(SimpleNamespace(shell=shell, blocked=blocked))

    def test_there_and_back(self):
        desktop = self.desktop()
        own = desktop('now'), desktop('says')
        self.assertEqual(own, ('nord', 'dark'))
        for colour, theme in (('light', 'catppuccin-latte'), ('dark', 'tokyo-night'), ('light', 'catppuccin-latte')):
            desktop(colour)
            self.assertEqual((desktop('now'), desktop('says')), (theme, colour))
        self.assertFalse(any(self.cleanup))
        self.cleanup.clear()
        desktop('back', *own)
        self.assertTrue(all(self.cleanup))      # its own time, after the check's
        self.assertEqual((desktop('now'), desktop('says')), own)

    def test_a_theme_that_programs_never_hear_of_is_not_put_back(self):
        desktop = self.desktop()
        desktop('light')
        (self.home / 'deaf').touch()
        with patch.object(settings_effects.time, 'sleep'), self.assertRaisesRegex(RecipeFailed, 'own theme back'):
            desktop('back', 'nord', 'dark')
        (self.home / 'omarchy-theme-set').write_text('#!/bin/bash\nexit 1\n')
        with self.assertRaisesRegex(RecipeBlocked, "Omarchy's own commands"):
            desktop('dark')


class LightAndDarkOnBudgieAndNixos(unittest.TestCase):
    """STYLE of settings_effects.py: Budgie has a switch of its own, and its daemon then tells the programs; NixOS's Hyprland has only the word for them."""
    WORD, SWITCH = '/org/gnome/desktop/interface/color-scheme', '/com/solus-project/budgie-panel/dark-theme'
    DCONF = '''#!%s
import json, os, sys
from pathlib import Path
file = Path(os.environ['HOME']) / 'keys.json'
keys, (what, key, *value) = json.loads(file.read_text()), sys.argv[1:]
if what == 'read':
    print(keys.get(key, ''))
elif what == 'write':
    keys[key] = value[0]
elif what == 'reset':
    keys.pop(key, None)
file.write_text(json.dumps(keys))
''' % sys.executable
    # Settings of Gio over the same file. A changed switch makes Budgie's daemon write the word for the programs.
    GI = '''import json, os
from pathlib import Path
from types import SimpleNamespace
file = Path(os.environ['HOME']) / 'keys.json'
class Variant:
    def __init__(self, kind, value): self.value = value
    def print_(self, _): return repr(self.value) if isinstance(self.value, str) else str(self.value).lower()
    @staticmethod
    def parse(_, text): return Variant('', {'true': True, 'false': False}.get(text, text.strip("'")))
class Settings:
    new = classmethod(lambda cls, schema: cls('/' + schema.replace('.', '/') + '/'))
    sync = staticmethod(lambda: None)
    def __init__(self, path): self.path = path
    def get_user_value(self, key):
        text = json.loads(file.read_text()).get(self.path + key)
        return Variant.parse(None, text) if text else None
    def set_value(self, key, value):
        keys = json.loads(file.read_text())
        keys[self.path + key] = value.print_(True)
        if key == 'dark-theme': keys['/org/gnome/desktop/interface/color-scheme'] = "'prefer-dark'" if value.value else "'prefer-light'"
        file.write_text(json.dumps(keys))
        return True
    def set_boolean(self, key, value): return self.set_value(key, Variant('b', value))
    def set_string(self, key, value): return self.set_value(key, Variant('s', value))
    def reset(self, key):
        keys = json.loads(file.read_text())
        keys.pop(self.path + key, None)
        if key == 'dark-theme': keys['/org/gnome/desktop/interface/color-scheme'] = "'prefer-dark'"
        file.write_text(json.dumps(keys))
Gio, GLib = SimpleNamespace(Settings=Settings), SimpleNamespace(Variant=Variant)
'''

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.home = Path(folder.name)
        (self.home / 'gi').mkdir()
        (self.home / 'gi/__init__.py').write_text('')
        (self.home / 'gi/repository.py').write_text(self.GI)
        told = 'case "$(cat "$HOME/keys.json")" in *prefer-dark*) echo "v v u 1";; *prefer-light*) echo "v v u 2";; *) echo "v v u 0";; esac'
        for name, text in {'dconf': self.DCONF, 'busctl': '#!/bin/bash\n' + told + '\n', 'systemctl': '#!/bin/sh\n'}.items():
            (self.home / name).write_text(text)
            (self.home / name).chmod(0o755)

    def run_it(self, *arguments):
        done = subprocess.run([sys.executable, '-', *arguments], input=settings_effects.STYLE, capture_output=True, text=True, timeout=60, env={
            'PATH': '%s:%s' % (self.home, os.environ['PATH']), 'HOME': str(self.home), 'PYTHONPATH': str(self.home), 'XDG_CONFIG_HOME': '/private',
            'XDG_RUNTIME_DIR': str(self.home), 'DBUS_SESSION_BUS_ADDRESS': 'unix:path=%s/none' % self.home})
        self.assertEqual(done.returncode, 0, done.stderr)
        return done.stdout.strip()

    def keys(self):
        return json.loads((self.home / 'keys.json').read_text())

    def test_there_and_back(self):
        for desktop, before in (('nixos', {}), ('nixos', {self.WORD: "'prefer-light'"}),
                                ('budgie', {self.WORD: "'prefer-dark'"}), ('budgie', {self.SWITCH: 'false', self.WORD: "'prefer-light'"}), ('budgie', {self.SWITCH: 'true'})):
            with self.subTest(desktop=desktop, before=before):
                (self.home / 'keys.json').write_text(json.dumps(before))
                own = self.run_it('now', desktop), self.run_it('says', desktop)
                for colour in ('dark', 'light'):
                    self.run_it(colour, desktop)
                    self.assertEqual(self.run_it('says', desktop), colour)
                    self.assertEqual(self.keys().get(self.SWITCH), {'nixos': None, 'budgie': str(colour == 'dark').lower()}[desktop])
                self.run_it('back', desktop, *own)
                self.assertEqual(self.keys(), before)

    def test_the_check_knows_a_switch_for_every_desktop_it_runs_on(self):
        class Far(Exception):
            pass

        def far():
            raise Far
        for desktop in ('ubuntu-gnome-wayland', 'mint-cinnamon-x11', 'omarchy-hyprland-wayland', 'fedora-budgie-wayland', 'nixos-hyprland-wayland'):
            for physical in (False, True):
                with self.subTest(desktop=desktop, physical=physical), self.assertRaises(RecipeBlocked if physical else Far):
                    settings_effects.themes(Mock(profile={}, desktop=desktop, placement='physical' if physical else 'guest', target=Mock(physical=physical),
                                                 clear_screen=far, blocked=Mock(side_effect=RecipeBlocked('only in a guest'))))


class WaybarsStyle(unittest.TestCase):
    """A person gives Waybar a style of their own and a signal. Afterwards nothing of it is left."""
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.home = Path(folder.name)
        self.style = self.home / '.config/waybar/style.css'
        (self.home / '.config').mkdir()

    def waybar(self):
        """Its name is all that counts. At each signal it writes down the style it would take."""
        program = self.home / '.waybar-wrapped'
        program.write_text('#!/bin/bash\ntrap \'cat "$HOME/.config/waybar/style.css" > "$HOME/new" 2>/dev/null || echo system > "$HOME/new"; mv "$HOME/new" "$HOME/taken"\' USR2\n'
                           'touch "$HOME/ready"\nwhile true; do sleep .02; done\n')
        program.chmod(0o755)
        process = subprocess.Popen([program], env={'HOME': str(self.home), 'PATH': os.environ['PATH']})
        self.addCleanup(process.wait)
        self.addCleanup(process.kill)
        while not (self.home / 'ready').exists():
            time.sleep(.01)

    def taken(self):
        deadline = time.monotonic() + 5
        while not (self.home / 'taken').exists() and time.monotonic() < deadline:
            time.sleep(.01)
        text = (self.home / 'taken').read_text()
        (self.home / 'taken').unlink()
        return text

    def run_it(self, arguments):
        arguments = [word.replace('time.sleep(2)', 'pass') for word in arguments]
        return subprocess.run(arguments, capture_output=True, text=True, timeout=20, env={'HOME': str(self.home), 'PATH': os.environ['PATH']})

    def spec(self):
        def blocked(words):
            raise RecipeBlocked(words)

        def shell(script, **_):
            done = self.run_it(['bash', '-c', script])
            return {'returncode': done.returncode, 'stdout': done.stdout}

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)
        return events._waybar_styles(SimpleNamespace(shell=shell, blocked=blocked, expect=expect))

    def test_the_light_style_is_taken_and_the_old_one_comes_back(self):
        self.waybar()
        spec = self.spec()
        self.assertTrue(spec['prove_light'])
        self.assertEqual(self.taken(), 'system\n')      # a new bar in the old colours comes first
        now = lambda: self.run_it(spec['read']).stdout.split()
        self.assertEqual(now(), [spec['dark']])
        self.assertEqual(self.run_it([*spec['write'], spec['light']]).returncode, 0)
        self.assertIn('window#waybar { background: #eff1f5;', self.taken())
        self.assertEqual(now(), [spec['light']])
        self.assertEqual(self.run_it([*spec['write'], spec['dark']]).returncode, 0)
        self.assertEqual(self.taken(), 'system\n')
        self.assertFalse(self.style.parent.exists())
        # The cleanup asks for the same once more: nothing to do.
        self.assertEqual(self.run_it([*spec['write'], spec['dark']]).returncode, 0)
        self.assertFalse((self.home / 'taken').exists())

    def test_a_users_own_configuration_is_never_touched(self):
        self.waybar()
        self.style.parent.mkdir()
        self.style.write_text('mine')
        with self.assertRaisesRegex(RecipeBlocked, 'a configuration of its user'):
            self.spec()
        for what in ('light', 'own'):
            self.assertNotEqual(self.run_it(['python3', '-c', events.WAYBAR, what]).returncode, 0)
        self.assertEqual(self.style.read_text(), 'mine')

    def test_without_one_single_waybar_nothing_is_written(self):
        reply = self.run_it(['python3', '-c', events.WAYBAR, 'light'])
        self.assertIn('0 Waybars run here', reply.stderr)
        self.assertFalse(self.style.parent.exists())


class BudgiesPanel(unittest.TestCase):
    """Budgie's own style draws a #161616 panel, and a white one with the theme HighContrast. put.gd's icon has to be seen on both."""
    WHITE, BLACK = (223, 223, 223), (35, 38, 41)

    def run_it(self, follows=True, turns=True, own_style='true', gone=False):
        self.theme, self.notes, self.found, cleanup, waited = 'Pocillo-dark', [], [], [], []
        light = lambda: turns and self.theme == 'HighContrast'
        tint = lambda: {'panel': 'light', 'color': '#ff232629'} if follows and light() else {'panel': 'dark', 'color': '#ffdfdfdf'}

        def shell(script, timeout=60, cleanup=False):
            self.assertIn('XDG_CONFIG_HOME="$HOME/.config"', script)       # the desktop's settings, not the run's
            if 'builtin-theme' in script:
                return {'returncode': 0, 'stdout': own_style + '\n'}
            if 'gsettings set' in script:
                self.theme = script.split()[-1]
                return {'returncode': 0, 'stdout': ''}
            return {'returncode': 0, 'stdout': "'%s'\n" % self.theme}

        def bar():
            image = Image.new('RGB', (60, 35), (255, 255, 255) if light() else (22, 22, 22))
            image.paste(tuple(int(tint()['color'][i:i + 2], 16) for i in (3, 5, 7)), (20, 8, 38, 26))
            return image

        def on_bar(ctx, glyphs):
            if gone and waited:
                raise RecipeBlocked('the guest does not answer')
            if not Look(bar(), (10, 0, 50, 35)).solid:
                raise RecipeFailed("timeout: put.gd's own icon is drawn on the bar")
            return [(10, 0, 50, 35)]

        def wait(ready, words, timeout=5):
            return ready() or waited.append(words) or self.fail_with(words)

        def blocked(words):
            raise RecipeBlocked(words)

        def expect(right, words):
            return right or self.fail_with(words)
        ctx = SimpleNamespace(profile={'notification_server': 'budgie-daemon'}, shell=shell, wait=wait, blocked=blocked, expect=expect, note=self.notes.append,
                              frame=lambda label: None, call=lambda *_: {'diagnostics': {'trayTint': tint()}},
                              _fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda what, do, **_: cleanup.append(do))))
        with patch.multiple(tray, _published_glyphs=lambda ctx: [['shape']], _on_bar=on_bar, _look=lambda ctx, box: Look(bar(), box)), \
                patch.multiple(events, _show_window=lambda *_: None, _failure_frame=lambda ctx: None), \
                patch.multiple(in_turn, act=lambda ctx, do, seen, **_: (do(), seen()), found=lambda ctx, **what: self.found.append(what)):
            try:
                spec = events._budgie_styles(ctx)
                events._panel_theme_event(ctx, spec, spec['read'], spec['write'])
            finally:
                for undo in cleanup:
                    undo()
                self.assertEqual(self.theme, 'Pocillo-dark')        # also when the check stops halfway

    def fail_with(self, words):
        raise RecipeFailed(words)

    def test_an_icon_that_follows_the_panel_is_right(self):
        self.run_it()
        self.assertEqual(self.found[-1]['the_panel'], '#ffffff')
        self.assertGreater(float(self.found[-1]['contrast'].split()[0]), 10)
        self.assertTrue(any('panel #161616' in note for note in self.notes))

    def test_a_white_icon_on_the_white_panel_is_wrong_and_its_contrast_is_told(self):
        with self.assertRaisesRegex(RecipeFailed, 'the tray icon has the colour for the new panel'):
            self.run_it(follows=False)
        self.assertLess(float(self.found[-1]['contrast'].split()[0]), 1.5)

    def test_a_panel_that_stays_dark_asks_nothing_of_putgd(self):
        with self.assertRaisesRegex(RecipeBlocked, 'the panel did not become light with HighContrast; it is #161616'):
            self.run_it(follows=False, turns=False)
        # The guest is gone when the check asks for the colour: what it knows already stays the answer.
        with self.assertRaisesRegex(RecipeBlocked, '^the panel did not become light with HighContrast$'):
            self.run_it(follows=False, turns=False, gone=True)
        self.assertIn('which colour the panel has is not known: RecipeBlocked', self.notes)
        with self.assertRaisesRegex(RecipeBlocked, "own style is off"):
            self.run_it(own_style='false')

    def test_contrast_is_counted_as_everybody_does(self):
        self.assertAlmostEqual(events._contrast((0, 0, 0), (255, 255, 255)), 21, places=3)
        self.assertAlmostEqual(events._contrast((9, 9, 9), (9, 9, 9)), 1)
        self.assertAlmostEqual(events._contrast((118, 118, 118), (255, 255, 255)), 4.54, places=2)


if __name__ == '__main__':
    unittest.main()
