"""No Python test can reach the desktop of whoever starts it, whichever way it is started (tests/__init__.py).

The desktop here is a socket that takes every connection to its session bus and counts them. Each file below forgot
its stand-in for the notification server."""
import importlib.util
import json
import os
from pathlib import Path
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
NOTIFICATIONS = ('org.freedesktop.Notifications', '/org/freedesktop/Notifications', 'org.freedesktop.Notifications')
ASK = {
    'busctl': ['busctl', '--user', 'call', *NOTIFICATIONS, 'CloseNotification', 'u', '1'],
    'gdbus': ['gdbus', 'call', '--session', '--dest', NOTIFICATIONS[0], '--object-path', NOTIFICATIONS[1],
              '--method', NOTIFICATIONS[2] + '.CloseNotification', '1'],
    'notify_send': ['notify-send', 'a forgotten stand-in'],
    'python_dbus': [sys.executable, '-c', 'import dbus; dbus.SessionBus()'],
    'python_gi': [sys.executable, '-c', 'from gi.repository import Gio; Gio.bus_get_sync(Gio.BusType.SESSION)'],
}
HERE = {name: command for name, command in ASK.items()
        if (importlib.util.find_spec(name[7:]) if name.startswith('python_') else shutil.which(command[0]))}
FILE = '''
import json, os, subprocess, sys, unittest

class Forgotten(unittest.TestCase):
    pass

for name, command in %r.items():
    # Slower than this is a TimeoutExpired, which the test does not take for a failure of the right kind.
    setattr(Forgotten, 'test_' + name, lambda self, command=command: subprocess.run(command, check=True, timeout=20))

class Session(unittest.TestCase):
    def test_what_this_file_sees(self):
        folder = os.environ['XDG_RUNTIME_DIR']
        with open(os.environ['SEEN'], 'w') as seen:
            json.dump([dict(os.environ), os.stat(folder).st_mode, os.listdir(folder)], seen)

    def test_a_bus_of_its_own_stays(self):
        own = dict(os.environ, DBUS_SESSION_BUS_ADDRESS='unix:path=/its/own', WAYLAND_DISPLAY='its-own', PYTHONPATH=%r)
        shown = subprocess.run([sys.executable, '-c', 'import os, tests; print(os.environ["DBUS_SESSION_BUS_ADDRESS"], os.environ["WAYLAND_DISPLAY"])'],
                               env=own, capture_output=True, text=True, check=True).stdout
        self.assertEqual(shown, 'unix:path=/its/own its-own\\n')
'''


class Desktop:
    """The session bus of a desktop, as far as a client gets: it is connected to, and hung up on."""

    def __init__(self, folder):
        self.runtime, self.calls = Path(folder) / 'session', 0
        self.runtime.mkdir(mode=0o700)
        self.bus = socket.socket(socket.AF_UNIX)
        self.bus.bind(str(self.runtime / 'bus'))
        self.bus.listen()
        self.thread = threading.Thread(target=self.serve)
        self.thread.start()
        self.environment = {name: value for name, value in os.environ.items() if name != 'PUTGD_TESTS_WITHOUT_DESKTOP'}
        self.environment.update(XDG_RUNTIME_DIR=str(self.runtime), DBUS_SESSION_BUS_ADDRESS='unix:path=%s/bus' % self.runtime,
                                DISPLAY=':0', WAYLAND_DISPLAY='wayland-0', SWAYSOCK=str(self.runtime / 'sway'), PYTHONDONTWRITEBYTECODE='1')

    def serve(self):
        while True:
            try:
                client, _ = self.bus.accept()
            except OSError:
                return
            self.calls += 1
            client.close()

    def close(self):
        self.bus.shutdown(socket.SHUT_RDWR)
        self.thread.join()
        self.bus.close()


class WithoutDesktop(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.desktop = Desktop(self.folder)
        self.addCleanup(self.desktop.close)
        self.desktop.environment['SEEN'] = str(self.folder / 'seen.json')
        # A repository with only the files that keep the desktop away, and the test file that forgot its stand-in.
        self.root = self.folder / 'repository'
        for name in ('tests/__init__.py', 'conftest.py', 'pytest.ini', 'tools/ci/contracts.py'):
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(ROOT / name, self.root / name)
        (self.root / 'tests/desktop').mkdir()
        (self.root / 'tests/desktop/test_forgotten.py').write_text(FILE % (HERE, str(self.root)))

    def test_without_the_guard_each_of_them_reaches_the_desktop(self):
        # Otherwise the tests below would prove nothing.
        self.assertTrue(HERE.keys() - {'notify_send'})
        for name in HERE.keys() - {'notify_send'}:   # Ubuntu's AppArmor lets notify-send reach only a bus under /run/user
            with self.subTest(name):
                before = self.desktop.calls
                subprocess.run(HERE[name], env=self.desktop.environment, capture_output=True, timeout=60)
                self.assertGreater(self.desktop.calls, before)

    def check(self, *command, folder='.'):
        done = subprocess.run([sys.executable, *command], cwd=self.root / folder, env=self.desktop.environment,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=240)
        self.assertEqual(self.desktop.calls, 0, done.stdout)
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertNotRegex(done.stdout, 'timed out after')
        for name in HERE:
            self.assertRegex(done.stdout, r'(ERROR|FAILED).*test_%s\b' % name)
        self.assertNotRegex(done.stdout, r'(ERROR|FAIL|FAILED)\b.*test_(what|a_bus)')
        seen, mode, held = json.loads((self.folder / 'seen.json').read_text())
        for name in ('DISPLAY', 'WAYLAND_DISPLAY', 'SWAYSOCK'):
            self.assertNotIn(name, seen)
        self.assertNotIn(str(self.desktop.runtime), ' '.join(seen.values()))
        self.assertEqual((stat.S_IMODE(mode), held), (0o700, []))
        self.assertFalse(Path(seen['XDG_RUNTIME_DIR']).exists())

    @unittest.skipUnless(importlib.util.find_spec('pytest'), 'needs pytest')
    def test_the_runner_of_the_contract_groups(self):
        # Exercise the same subprocess runner without fetching the remote lab pin.
        (self.root / 'tests/unit').mkdir()
        shutil.copy(self.root / 'tests/desktop/test_forgotten.py', self.root / 'tests/unit')
        self.check('tools/ci/contracts.py', 'release')

    def test_unittest_by_hand(self):
        self.check('-m', 'unittest', 'tests.desktop.test_forgotten')
        self.check('-m', 'unittest', 'tests/desktop/test_forgotten.py')

    @unittest.skipUnless(importlib.util.find_spec('pytest'), 'needs pytest')
    def test_pytest_by_hand_from_any_folder(self):
        self.check('-m', 'pytest', '-q', 'tests/desktop/test_forgotten.py')
        self.check('-m', 'pytest', '-q', 'test_forgotten.py', folder='tests/desktop')


if __name__ == '__main__':
    unittest.main()
