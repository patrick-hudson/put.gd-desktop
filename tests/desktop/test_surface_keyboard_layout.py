"""A Wayland desktop's keyboard layout: changed in its own setting, read back from its compositor, put back exactly."""
import contextlib
import json
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.fixtures import keyboard, tray  # noqa: E402
from tools.lab.surface_driver.recipes import settings_effects  # noqa: E402

# As libxkbcommon writes them.
SYMBOLS = {'us': '''xkb_symbols "pc+us+inet(evdev)" {
	name[Group1]="English (US)";
	key <AD06>               {	[               y,               Y ] };
	key <AB01>               {	[               z,               Z ] };
};''', 'de': '''xkb_symbols "pc+de+us:2" {
	name[Group1]="German";
	key <AD06>               {
		type[Group1]= "FOUR_LEVEL",
		symbols[Group1]= [               z,               Z,       leftarrow,             yen ],
		symbols[Group2]= [               y,               Y ]
	};
	key <AB01>               {
		type= "FOUR_LEVEL",
		symbols[1]= [               y,               Y,   guillemotright,          U203A ]
	};
};'''}

# The same from libxkbcommon 1.13.1, which writes numbers (copied from its own output, 2026-12-23).
NUMBERS = {'us': '''	key <AD06> {	[ 0x79, 0x59 ] };
	key <AB01> {	[ 0x7a, 0x5a ] };''', 'de': '''	key <AD06> {
		symbols[1]= [ 0x7a, 0x5a, 0x8fb, 0xa5 ],
		symbols[2]= [ 0x79, 0x59 ]
	};
	key <AB01> {
		symbols[1]= [ 0x79, 0x59, 0xab, 0x100203a ],
		symbols[2]= [ 0x7a, 0x5a ]
	};'''}

# Each desktop's programs, as far as the script uses them. Every one keeps what it was told in $HOME.
PROGRAMS = {
    'kwriteconfig6': '''
import configparser
from pathlib import Path
rc = Path.home() / '.config/kxkbrc'
words = sys.argv[1:]
assert words[:4] == ['--file', 'kxkbrc', '--group', 'Layout'] and words[4] == '--key' and os.environ['XDG_CONFIG_HOME'] == str(rc.parent)
file = configparser.ConfigParser(); file.optionxform = str; file.read(rc)
file.has_section('Layout') or file.add_section('Layout')
file['Layout'][words[5]] = words[6]
with open(rc, 'w') as out: file.write(out, space_around_delimiters=False)
''',
    # KWin reads its file only when it is told to: up to 6.4 by Plasma's own signal, from 6.5 on by KConfig's.
    'gdbus': '''
import re
from pathlib import Path
assert sys.argv[1:4] == ['emit', '--session', '--object-path'] and sys.argv[5] == '--signal'
old = ['/Layouts', 'org.kde.keyboard.reloadConfig']
if sys.argv[4:5] + sys.argv[6:7] != (old if os.environ.get('OLD_KWIN') else ['/kxkbrc', 'org.kde.kconfig.notify.ConfigChanged']):
    sys.exit()
if not os.environ.get('OLD_KWIN'):
    # a{saay}: the group, and the names of its keys as bytes.
    changed = {group: [bytes(name).decode() for name in names] for group, names in eval(sys.argv[7].replace('byte ', '')).items()}
    assert changed == {'Layout': ['LayoutList', 'VariantList', 'Use']}, changed
rc = Path.home() / '.config/kxkbrc'
found = re.search('^LayoutList=(.*)$', rc.read_text() if rc.exists() else '', re.M)
(Path.home() / 'layout').write_text(found[1] if found else 'us')
''',
    'hyprctl': '''
import json, re
from pathlib import Path
state = Path.home() / 'hypr.json'
now = json.loads(state.read_text()) if state.exists() else {'kb_layout': 'us', 'kb_variant': '[[EMPTY]]'}
assert sys.argv[1:3] == ['-i', '0']
words = sys.argv[3:]
if words[:2] == ['-j', 'getoption']:
    print(json.dumps({'option': words[2], 'str': now[words[2].removeprefix('input:')], 'set': True}))
    sys.exit()
elif words[0] == 'eval' and not os.environ.get('OLD_HYPRLAND'):
    now.update((name, json.loads(value)) for name, value in re.findall(r'(kb_\\w+) = ("[^"]*")', words[1]))
elif words[0] == 'keyword':
    now[words[1].removeprefix('input:')] = words[2]
else:
    print('unknown request')
    sys.exit()
state.write_text(json.dumps(now))
(Path.home() / 'layout').write_text(now['kb_layout'])
print('ok')
'''}

GI = '''
import json
from pathlib import Path
state = Path.home() / 'gnome.json'
class Variant:
    def __init__(self, kind, value): self.value = value
    def print_(self, _): return repr(self.value)
    @staticmethod
    def parse(_, text): return Variant('', eval(text))
class Store:
    now = lambda self: json.loads(state.read_text()) if state.exists() else {}
    def list_keys(self): return ['sources', 'mru-sources', 'xkb-options']
    def get_user_value(self, name): return Variant('', self.now()[name]) if name in self.now() else None
    def write(self, now):
        state.write_text(json.dumps(now))
        (Path.home() / 'layout').write_text(now['sources'][0][1] if now.get('sources') else 'us')
    def reset(self, name): self.write({key: value for key, value in self.now().items() if key != name})
    def set_value(self, name, value):
        now = {**self.now(), name: value.value}
        if name == 'sources': now['mru-sources'] = value.value      # GNOME's own doing
        self.write(now)
class Settings:
    @staticmethod
    def new(schema):
        assert schema == 'org.gnome.desktop.input-sources'
        return Store()
    @staticmethod
    def sync(): pass
class Gio: Settings = Settings
class GLib: Variant = Variant
'''


class Compositor(threading.Thread):
    """The few words of the Wayland protocol with which a program gets the keyboard map."""
    def __init__(self, home):
        super().__init__(daemon=True)
        self.home, self.door, self.symbols = home, socket.socket(socket.AF_UNIX, socket.SOCK_STREAM), SYMBOLS
        self.door.bind(str(home / 'w'))
        self.door.listen()

    def run(self):
        while True:
            try:
                link = self.door.accept()[0]
            except OSError:
                return
            with link, contextlib.suppress(OSError):
                self.talk(link)

    def talk(self, link):
        say = lambda who, opcode, body, fds=(): socket.send_fds(link, [struct.pack('<II', who, (8 + len(body)) << 16 | opcode) + body], fds)
        data = b''
        while part := link.recv(4096):
            data += part
            while len(data) >= 8 and len(data) >= (size := struct.unpack_from('<I', data, 4)[0] >> 16):
                who, opcode = struct.unpack_from('<I', data)[0], struct.unpack_from('<I', data, 4)[0] & 0xffff
                body, data = data[8:size], data[size:]
                if (who, opcode) == (1, 1):
                    for name, size, interface in ((5, 7, b'wl_shm\0\0'), (7, 8, b'wl_seat\0')):
                        say(2, 0, struct.pack('<II', name, size) + interface + struct.pack('<I', 7))
                elif (who, opcode) == (2, 0):
                    assert body == struct.pack('<II', 7, 8) + b'wl_seat\0' + struct.pack('<II', 1, 3)
                    say(3, 0, struct.pack('<I', 3))
                elif (who, opcode) == (3, 1):
                    layout = self.home / 'layout'
                    text = self.symbols[layout.read_text() if layout.exists() else 'us'].encode() + b'\0'
                    with tempfile.TemporaryFile() as file:
                        file.write(text)
                        file.flush()
                        say(4, 0, struct.pack('<II', 1, len(text)), [file.fileno()])


class Layout(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix='kb')
        self.addCleanup(folder.cleanup)
        self.home = Path(folder.name)
        (self.home / '.config').mkdir()
        (self.home / 'bin').mkdir()
        for name, text in PROGRAMS.items():
            program = self.home / 'bin' / name
            program.write_text('#!' + sys.executable + '\nimport os, sys\n' + text)
            program.chmod(0o755)
        (self.home / 'bin/python3').symlink_to(sys.executable)
        (self.home / 'gi').mkdir()
        (self.home / 'gi/__init__.py').write_text('')
        (self.home / 'gi/repository.py').write_text(GI)
        self.compositor = Compositor(self.home)
        self.compositor.start()
        self.addCleanup(self.compositor.door.close)
        self.cleanups, self.notes, self.env = [], [], {}

    def scope(self, server):
        def shell(script, cleanup=False, **_):
            # The script's waits are for a real compositor; this one is there at once.
            script = script.replace('time.sleep(.5)', 'time.sleep(.01)')
            env = {'HOME': str(self.home), 'PATH': '%s:/usr/bin:/bin' % (self.home / 'bin'), 'WAYLAND_DISPLAY': str(self.home / 'w'),
                   'PYTHONPATH': str(self.home), 'XDG_CONFIG_HOME': '/nonexistent/private', **self.env}
            done = subprocess.run(['bash', '-c', script], env=env, capture_output=True, text=True, timeout=30)
            self.cleanup = cleanup
            self.said = done.stderr
            return {'returncode': done.returncode, 'stdout': done.stdout, 'stderr': done.stderr}
        ctx = SimpleNamespace(profile={'notification_server': server, 'session': 'wayland', 'guest': {'x': 1}}, shell=shell, note=self.notes.append, placement='guest', fixture=lambda name: None)
        return SimpleNamespace(ctx=ctx, defer=lambda name, fn, **more: self.cleanups.append((fn, more)))

    def change(self, server, layout='de'):
        with mock.patch.object(keyboard.time, 'sleep'):
            return keyboard.wayland(self.scope(server), layout)

    def restore(self, restore):
        with mock.patch.object(keyboard.time, 'sleep'):
            restore()
        self.assertTrue(self.cleanup)

    def files(self):
        return {name: (self.home / name).read_bytes() for name in ('.config/kxkbrc', 'gnome.json', 'hypr.json') if (self.home / name).exists()}

    def test_every_desktop_types_german_and_has_its_own_layout_back(self):
        started = {'plasmashell': ('.config/kxkbrc', b'# mine\n[Layout]\nLayoutList=us\nOptions=compose:caps\nResetOldOptions=true\n\n'),
                   'gnome-shell': ('gnome.json', b'{"sources": [["xkb", "us"]], "mru-sources": [["xkb", "us"], ["xkb", "fr"]]}'),
                   'budgie-daemon': ('gnome.json', b'{}'), 'mako': ('hypr.json', b'{"kb_layout": "us", "kb_variant": "[[EMPTY]]"}'),
                   'quickshell': ('hypr.json', b'{"kb_layout": "us", "kb_variant": ""}')}
        for server, (name, text) in started.items():
            with self.subTest(server):
                (self.home / name).write_bytes(text)
                before, restore = self.change(server)
                self.assertEqual(before['keys'], keyboard.TYPES['us'])
                self.assertEqual((self.home / 'layout').read_text(), 'de')
                self.assertEqual(self.cleanups[-1], (restore, {'priority': 800, 'guest_only': True}))
                self.restore(restore)
                self.assertEqual((self.home / 'layout').read_text(), 'us')
                now = (self.home / name).read_bytes()
                self.assertEqual(*((now, text) if server == 'plasmashell' else (json.loads(now), json.loads(text))))
                self.restore(restore)       # the scope's own turn, after the check's
                (self.home / name).unlink()

    def test_a_keyboard_map_written_in_numbers_is_read_the_same(self):
        self.compositor.symbols = NUMBERS
        for server in ('gnome-shell', 'plasmashell', 'mako'):
            with self.subTest(server):
                before, restore = self.change(server)
                self.assertEqual(before['keys'], keyboard.TYPES['us'])
                self.assertEqual((self.home / 'layout').read_text(), 'de')
                self.restore(restore)
                self.assertEqual((self.home / 'layout').read_text(), 'us')

    def test_a_plasma_without_a_keyboard_file_has_none_afterwards(self):
        restore = self.change('plasmashell')[1]
        self.assertIn(b'LayoutList=de', self.files()['.config/kxkbrc'])
        self.restore(restore)
        self.assertEqual(self.files(), {})

    def test_an_older_plasma_hears_its_own_signal(self):
        self.env['OLD_KWIN'] = '1'
        (self.home / '.config/kxkbrc').write_bytes(b'[Layout]\nLayoutList=us\n')
        restore = self.change('plasmashell')[1]
        self.assertEqual((self.home / 'layout').read_text(), 'de')
        self.restore(restore)
        self.assertEqual((self.home / 'layout').read_text(), 'us')

    def test_an_older_hyprland_takes_keywords(self):
        self.env['OLD_HYPRLAND'] = '1'
        self.restore(self.change('mako')[1])
        self.assertEqual(json.loads(self.files()['hypr.json']), {'kb_layout': 'us', 'kb_variant': '[[EMPTY]]'})

    def test_a_setting_the_compositor_ignores_blocks_and_is_put_back(self):
        (self.home / 'bin/gdbus').write_text('#!/bin/sh\n')
        (self.home / '.config/kxkbrc').write_bytes(b'[Layout]\nLayoutList=us\n')
        # The reason says what was read, so that whoever sees it knows whether the setting or the compositor is behind.
        with self.assertRaisesRegex(RecipeBlocked, r'did not take the keyboard layout de: .*its setting says \["LayoutList=de", "VariantList=", "Use=true"\], and the keys Y and Z type \["y", "z"\]'):
            self.change('plasmashell')
        self.assertIn('still has another keyboard map', self.said)
        self.restore(self.cleanups[-1][0])
        self.assertEqual(self.files()['.config/kxkbrc'], b'[Layout]\nLayoutList=us\n')

    def test_a_layout_that_stays_is_a_failure(self):
        restore = self.change('plasmashell')[1]
        (self.home / 'bin/gdbus').write_text('#!/bin/sh\n')
        with self.assertRaisesRegex(RecipeFailed, 'did not restore'):
            self.restore(restore)

    def test_nothing_is_changed_where_the_layout_is_unknown_or_already_there(self):
        for server, layout, words in (('cinnamon', 'de', 'knows no keyboard setting'), ('mako', 'us', 'already has')):
            with self.assertRaisesRegex(RecipeBlocked, words):
                self.change(server, layout)
        self.compositor.door.close()
        (self.home / 'w').unlink()
        with self.assertRaisesRegex(RecipeBlocked, 'could not be read'):
            self.change('mako')
        self.assertEqual((self.cleanups, self.files()), ([], {}))

    def test_the_fixture_uses_it_on_wayland_and_only_in_a_guest(self):
        scope = self.scope('mako')
        with mock.patch.object(keyboard, 'wayland', return_value=('before', 'restore')) as wayland:
            fixture = tray.keyboard_layout(scope)
            wayland.assert_called_once_with(scope, 'de')
            self.assertEqual((fixture.baseline, fixture.restore), ('before', 'restore'))
            scope.ctx.placement = 'physical'
            with self.assertRaises(RecipeBlocked):
                tray.keyboard_layout(scope)
            wayland.assert_called_once()

    def test_every_wayland_profile_is_known(self):
        folder = ROOT / 'tools/lab/surface_driver/profiles'
        servers = set(re.findall(r'"notification_server":\s*"([^"]+)"', ''.join(p.read_text() for p in folder.rglob('*.json'))))
        self.assertLessEqual(set(keyboard.KINDS), servers)


class AltGr(unittest.TestCase):
    def test_the_layout_is_back_when_the_check_fails_halfway(self):
        german, ctx = mock.Mock(), mock.Mock()
        ctx.fixture.return_value = german
        with self.assertRaises(KeyError), settings_effects._alt_gr(ctx):
            german.restore.assert_not_called()
            raise KeyError
        ctx.fixture.assert_called_once_with('shortcut-keyboard-layout', layout='de')
        german.restore.assert_called_once_with()


if __name__ == '__main__':
    unittest.main()
