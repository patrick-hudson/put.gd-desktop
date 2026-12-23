"""Budgie and Hyprland: the window buttons and the clipboard keeper that lives on beside a stopped put.gd."""
import contextlib
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import native_acceptance  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import editor, hyprland, in_turn, shell_window  # noqa: E402

GI = '''
import os
class Value(str):
    get_string = lambda self: str(self)
class Store:
    def get_user_value(self, key):
        path = os.environ['HOME'] + '/chosen'
        assert key == 'button-layout' and os.environ['XDG_CONFIG_HOME'] == os.environ['HOME'] + '/.config'
        return Value(open(path).read()) if os.path.exists(path) else None
class Gio:
    class Settings:
        @staticmethod
        def new(schema):
            assert schema == 'org.gnome.desktop.wm.preferences'
            return Store()
'''


class ANotificationOverAWindow(unittest.TestCase):
    """NixOS, 2026-12-23: mako draws nothing over a window that fills the screen, so there the window floats, as large as before."""
    def floats(self, moves=True, stops=None):
        window = {'title': 'put.gd geometry head 0', 'address': '0x7', 'fullscreen': 2, 'floating': False, 'at': [0, 0], 'size': [1920, 1080]}
        told, seen = [], []

        def tell(_ctx, call, _old):
            told.append(call.split('(')[0])
            if 'action="unset"' in call:
                window.update(fullscreen=0, at=[22, 52], size=[1876, 1006])
            elif 'action="enable"' in call:
                window.update(floating=True)
            elif call.startswith('resize') and moves:
                window.update(size=[1920, 1080])
            elif call.startswith('move'):
                window.update(at=[0, 0])

        def wait(look, words, **_):
            if not (found := look()):
                raise RecipeFailed(words)
            return found

        def blocked(words, issue=None):
            raise RecipeBlocked(words)

        def shell(command, cleanup=False):
            self.assertTrue(cleanup)
            told.append(command)
        ctx = SimpleNamespace(wait=wait, blocked=blocked, shell=shell)
        wall = SimpleNamespace(monitors=[{'x': 0, 'y': 0, 'width': 1920, 'height': 1080}])
        with patch.object(hyprland, '_ask', lambda *_: [window]), patch.object(editor, '_hyprland', tell), patch.object(hyprland.time, 'sleep'):
            try:
                with hyprland._in_front(ctx, wall):
                    seen.append(dict(window))
                    if stops:
                        raise stops
            finally:
                self.assertIn('disable', told[-2])
                self.assertIn('mode="fullscreen"', told[-1])
        return seen[0]

    def test_it_covers_the_same_pixels_without_full_screen(self):
        now = self.floats()
        self.assertEqual((now['fullscreen'], now['floating'], now['at'], now['size']), (0, True, [0, 0], [1920, 1080]))

    def test_another_size_is_never_compared(self):
        with self.assertRaisesRegex(RecipeBlocked, 'as large as the monitor'):
            self.floats(moves=False)

    def test_a_wrong_picture_stays_the_result(self):
        with self.assertRaisesRegex(RecipeFailed, 'every pixel'):
            self.floats(stops=RecipeFailed('every pixel of the window'))


class ADesktopThatDoesNotLock(unittest.TestCase):
    def test_the_reason_is_the_missing_locker_only_where_there_is_none(self):
        def blocked(words, issue=None):
            raise RecipeBlocked(words)
        for desktop, found, says in (('nixos-hyprland-wayland', 1, 'no screen locker is set up on this machine'), ('nixos-hyprland-wayland', 0, 'did not lock with Super'),
                                     ('omarchy-hyprland-wayland', 1, 'did not lock with Super')):
            ctx = SimpleNamespace(environment={'desktop': desktop}, blocked=blocked, shell=lambda *_: {'returncode': found})
            with self.subTest(desktop=desktop, found=found), self.assertRaisesRegex(RecipeBlocked, says):
                hyprland.m._no_lock(ctx, 'Super+Ctrl+L')


class TheScreenAfterAReload(unittest.TestCase):
    """NixOS's real desktop, 2026-12-23: "preferred" gave its monitor 1024x768 after a reload, and every check after that one ran on it."""
    def after(self, reloaded, takes_it=True, modes=('1024x768@60.00Hz', '640x480@59.94Hz'), fails=None):
        full = dict(name='HDMI-A-2', width=1920, height=1080, refreshRate=60.0, x=0, y=0, scale=1.0, transform=0, availableModes=list(modes))
        now, told, notes = dict(full), [], []

        def shell(command, cleanup=False):
            self.assertTrue(cleanup)
            if command.endswith('reload'):
                now.update(reloaded)
            elif ' eval ' in command:
                told.append(command)
                # As the real desktop did: "ok" to a size that is not in its list, and nothing changed.
                now.update(full if takes_it and ('modeline' in command or '1920x1080@60.00Hz' in modes) else {})
            return {'returncode': 0, 'stdout': json.dumps([now])}

        def expect(ok, words):
            if not ok:
                raise RecipeFailed(words)
        with patch.object(hyprland.time, 'sleep'), hyprland._changed(SimpleNamespace(shell=shell, note=notes.append, expect=expect)):
            if fails:
                raise fails
        return now['width'], told, len(notes)

    def test_it_gets_its_own_size_back(self):
        width, told, notes = self.after({'width': 1024, 'height': 768})
        self.assertEqual((width, len(told), notes), (1920, 1, 1))
        self.assertIn('output = "HDMI-A-2", mode = "modeline 148.5 1920 2008 2052 2200 1080 1084 1089 1125 +hsync +vsync", position = "0x0", scale = 1.0, transform = 0', told[0])
        width, told, _ = self.after({'width': 1024, 'height': 768}, modes=('1920x1080@60.00Hz', '1024x768@60.00Hz'))
        self.assertEqual(width, 1920)
        self.assertIn('mode = "1920x1080@60.00", position', told[0])
        self.assertEqual(self.after({}), (1920, [], 0))

    def test_a_desktop_that_stays_wrong_fails_the_check(self):
        with self.assertRaisesRegex(RecipeFailed, 'size back'):
            self.after({'width': 1024, 'height': 768}, takes_it=False)

    def test_nor_does_that_take_the_place_of_what_went_wrong_before(self):
        with self.assertRaisesRegex(RecipeFailed, 'the check itself'):
            self.after({'width': 1024, 'height': 768}, takes_it=False, fails=RecipeFailed('the check itself'))

    def turned(self, modes, size=(1920, 1080)):
        """What rotated_monitor tells Hyprland on a screen with these MODES, and the size it then has. The check ends after that."""
        one = dict(name='HDMI-A-2', width=size[0], height=size[1], refreshRate=60.0, x=0, y=0, scale=1, transform=0, availableModes=modes)
        told, notes = [], []

        def tell(ctx, lua):
            told.append(lua)
            named = lua.split('mode = "')[1].split('"')[0]
            if not ('modeline' in named or any(named.split('@')[0] == mode.split('@')[0] for mode in modes)):
                one.update(width=1024, height=768)      # as on NixOS's real desktop: "ok", and another size
            one['transform'] = int(lua.split('transform = ')[1].split(' ')[0])

        def blocked(words):
            raise RecipeBlocked(words)
        ctx = SimpleNamespace(call=lambda *_: {'pid': 7}, wait=lambda look, *_, **__: look(), note=notes.append, blocked=blocked, target=SimpleNamespace(root='/r'),
                              shell=lambda *_, **__: self.fail('nothing else is asked'))
        wall = SimpleNamespace(monitors=[one], move=lambda *_: None)
        with patch.object(hyprland, '_tell', tell), patch.object(hyprland, '_ask', lambda *_: [dict(one)]), patch.object(hyprland.m, '_wall', return_value=wall), \
                patch.object(hyprland, '_changed', lambda ctx: contextlib.nullcontext()), patch.object(hyprland, '_no_banners', lambda ctx: contextlib.nullcontext()), \
                patch.object(hyprland.m, '_keys', lambda *_: contextlib.nullcontext(wall)), patch.object(hyprland.time, 'sleep', side_effect=RecipeFailed('far enough')):
            try:
                hyprland.rotated_monitor(ctx)
            except RecipeFailed:
                pass
        return told, (one['width'], one['height'])

    def test_a_screen_without_a_list_of_its_sizes_is_turned_in_the_size_it_has(self):
        for modes, words in ((['1024x768@60.00Hz'], 'mode = "modeline 148.5 '), (['1920x1080@60.00Hz', '1024x768@60.00Hz'], 'mode = "1920x1080@60.00"')):
            with self.subTest(modes=modes):
                told, size = self.turned(modes)
                self.assertEqual(size, (1920, 1080))
                self.assertEqual([lua.count(words) for lua in told], [1, 1])       # turned, and turned back
                self.assertEqual([lua.split('transform = ')[1] for lua in told], ['1 })', '0 })'])
        with self.assertRaisesRegex(RecipeBlocked, 'HDMI-A-2 has 1280x800, which is not among its own sizes .1024x768@60.00Hz.'):
            self.turned(['1024x768@60.00Hz'], (1280, 800))


class ButtonsOnBudgie(unittest.TestCase):
    """Budgie keeps the place of the window buttons in GNOME's key. A layout that nobody chose is nobody's choice afterwards either."""
    def run_it(self, chosen, follows=True):
        with tempfile.TemporaryDirectory() as home:
            home = Path(home)
            (home / 'gi').mkdir()
            (home / 'gi/__init__.py').touch()
            (home / 'gi/repository.py').write_text(GI)
            (home / 'gsettings').write_text('#!/bin/sh\nshift_to="$HOME/chosen"\ntest "$2 $3" = "org.gnome.desktop.wm.preferences button-layout" || exit 1\n'
                                            'case "$1" in get) if test -e "$shift_to"; then echo "\'$(cat "$shift_to")\'"; else echo "\'appmenu:close\'"; fi;;\n'
                                            'set) printf %s "$4" > "$shift_to";; reset) rm -f "$shift_to";; esac\n')
            (home / 'gsettings').chmod(0o755)
            if chosen:
                (home / 'chosen').write_text(chosen)
            cleanup, self.seen = [], []

            def shell(script, **_):
                done = subprocess.run(['bash', '-c', script], capture_output=True, text=True, timeout=20, env={
                    'HOME': str(home), 'PATH': '%s:%s' % (home, os.environ['PATH']), 'PYTHONPATH': str(home), 'PIPEWIRE_RUNTIME_DIR': '/run/user/1', 'XDG_CONFIG_HOME': '/private'})
                return {'returncode': done.returncode, 'stdout': done.stdout}

            def expect(right, words):
                if not right:
                    raise RecipeFailed(words)

            def buttons(_ctx):
                if not follows:
                    return [[], ['Minimize', 'Maximize', 'Close window']]
                names = {'minimize': 'Minimize', 'maximize': 'Maximize', 'close': 'Close window'}
                return [[names[word] for word in side.split(',') if word in names] for side in (home / 'chosen').read_text().split(':')]

            @contextlib.contextmanager
            def guest(_ctx):
                try:
                    yield SimpleNamespace(defer=lambda what, do, **_: cleanup.append(do))
                finally:
                    for undo in cleanup:
                        undo()
            ctx = SimpleNamespace(desktop='fedora-budgie-wayland', shell=shell, expect=expect, wait=lambda ready, words, **_: expect(ready(), words),
                                  view=lambda *_: None, blocked=lambda words: (_ for _ in ()).throw(RecipeBlocked(words)))
            with patch.multiple(shell_window, _guest=guest, _session_settings=lambda *_: contextlib.nullcontext(), _new_window=lambda _: None, _buttons=buttons), \
                    patch.multiple(shell_window.history, _click_history_node=lambda *_: None, _main_windows=lambda _: []), \
                    patch.multiple(in_turn, act=lambda ctx, do, seen, shows, **_: (do(), seen(), self.seen.append(shows)), found=lambda *_, **__: None, end=lambda _: None):
                try:
                    shell_window.button_layout.__wrapped__(ctx)
                finally:
                    self.after = (home / 'chosen').read_text() if (home / 'chosen').exists() else None

    def test_all_three_places_are_looked_at_and_the_choice_is_back(self):
        for chosen in (None, 'close,minimize,maximize:appmenu'):
            with self.subTest(chosen):
                self.run_it(chosen)
                self.assertEqual((len(self.seen), self.after), (3, chosen))

    def test_a_window_that_ignores_budgies_setting_fails_and_the_choice_is_back(self):
        for chosen in (None, 'close,minimize,maximize:appmenu'):
            with self.subTest(chosen), self.assertRaisesRegex(RecipeFailed, 'one button on the right'):
                self.run_it(chosen, follows=False)
            self.assertEqual(self.after, chosen)

    def test_hyprland_still_has_no_such_setting(self):
        for desktop in ('omarchy-hyprland-wayland', 'nixos-hyprland-wayland'):
            ctx = SimpleNamespace(desktop=desktop, blocked=lambda words: (_ for _ in ()).throw(RecipeBlocked(words)))
            with self.assertRaisesRegex(RecipeBlocked, 'knows no setting for the window buttons'):
                shell_window.button_layout.__wrapped__(ctx)


class StoppedButForTheKeeper(unittest.TestCase):
    """The history is only filled while no put.gd runs. The clipboard keeper may live on; nothing else that hides itself may."""
    HIDES = 'import ctypes, sys, time; c = ctypes.CDLL(None); c.prctl(15, sys.argv[1].encode()); c.prctl(4, 0); print(1, flush=True); time.sleep(60)'

    def hidden(self, comm, called):
        """A process that nobody may look into, with this name and this command line."""
        process = subprocess.Popen([called, '-c', self.HIDES, comm], executable=sys.executable, stdout=subprocess.PIPE)
        self.addCleanup(process.stdout.close)
        self.addCleanup(process.wait)
        self.addCleanup(process.kill)
        process.stdout.readline()
        return process

    def ask(self, data_root=True, line=None):
        """LINE: the command line to read, for this stand-in has the interpreter's arguments on its own."""
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / 'history.sqlite').touch()
            read = Path.read_bytes
            short = lambda path: line if line and path.name == 'cmdline' else read(path)
            with patch.object(Path, 'read_bytes', short):
                return native_acceptance.resident_processes(folder, folder if data_root else None)

    def test_the_keeper_is_no_reason_to_stop(self):
        self.hidden('putgd-clipboard', 'putgd-clipboard-keeper')
        self.assertEqual(self.ask(line=b'putgd-clipboard-keeper\0'), [])
        # Whoever asks whether put.gd is gone altogether still hears that this can't be told.
        with self.assertRaisesRegex(native_acceptance.Refused, 'absence is unproven'):
            self.ask(data_root=False, line=b'putgd-clipboard-keeper\0')

    def test_another_hidden_helper_or_a_borrowed_name_still_is(self):
        first = self.hidden('putgd-ocr', 'putgd-ocr')
        with self.assertRaisesRegex(native_acceptance.Refused, 'absence is unproven'):
            self.ask(line=b'putgd-clipboard-keeper\0')
        first.kill()
        first.wait()
        self.hidden('putgd-clipboard', 'putgd')
        with self.assertRaisesRegex(native_acceptance.Refused, 'absence is unproven'):
            self.ask()


if __name__ == '__main__':
    unittest.main()
