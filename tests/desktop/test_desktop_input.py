"""The container lab's keyboard and mouse: what every desktop's class shares, without a desktop."""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import desktop_input  # noqa: E402
from tools.lab.gui_fuzz import uinput  # noqa: E402
from tools.lab.surface_driver.fixtures import scroll_host  # noqa: E402


class Recorder(desktop_input._Devices):
    def __init__(self):
        super().__init__()
        self.did = []

    def __getattr__(self, name):
        if name not in ('_key', '_button', '_rel', '_notch', '_smooth', '_lift'):
            raise AttributeError(name)
        return lambda *values: self.did.append((name, *values))


class Devices(unittest.TestCase):
    def setUp(self):
        patch = mock.patch.object(desktop_input.time, 'sleep')
        patch.start()
        self.addCleanup(patch.stop)
        self.devices = Recorder()

    def test_what_is_still_held_is_let_go_at_the_end(self):
        self.devices.key('ctrl', True)
        self.devices.key('home', True)
        self.devices.key('home', False)
        self.devices.button('left', True)
        self.devices.did.clear()
        self.devices.close()
        self.assertEqual(self.devices.did, [('_key', uinput.KEYS['ctrl'], False), ('_button', uinput.BTN['left'], False)])

    def test_the_wheel_turns_the_way_the_kernels_does(self):
        self.devices.wheel(2)
        self.devices.wheel(-1)
        self.assertEqual(self.devices.did, [('_notch', -1), ('_notch', -1), ('_notch', 1)])

    def test_a_swipe_goes_its_whole_way_and_ends_once(self):
        self.devices.swipe(400)
        *moves, last = self.devices.did
        self.assertEqual(last, ('_lift',))
        self.assertAlmostEqual(sum(step for _, step in moves), 400 * desktop_input.SWIPE_PIXELS)

    def test_a_move_of_nothing_is_not_sent(self):
        self.devices.rel(.4, -.4)
        self.assertEqual(self.devices.did, [])


class Names(unittest.TestCase):
    def test_an_unmapped_key_never_reaches_xtest(self):
        with mock.patch.object(desktop_input.ctypes, 'CDLL') as lib:
            lib.return_value.XOpenDisplay.return_value = 1
            lib.return_value.XStringToKeysym.return_value = 0
            lib.return_value.XKeysymToKeycode.return_value = 0
            with self.assertRaises(desktop_input.NoInput):
                desktop_input.X11().key('down', True)
            lib.return_value.XTestFakeKeyEvent.assert_not_called()

    def test_x11_has_a_name_for_every_key(self):
        its_own = {'space', 'minus', 'equal', 'comma', 'slash'}      # X calls these the same
        self.assertEqual({name for name in uinput.KEYS if len(name) > 1} - set(desktop_input.X11.NAMES), its_own)

    def test_each_desktop_gets_its_own_way(self):
        for kind, session, names in (('X11', 'x11', 'X-Cinnamon'), ('Plasma', 'wayland', 'KDE'), ('Gnome', 'wayland', 'ubuntu:GNOME'),
                                     ('Wlroots', 'wayland', 'Hyprland'), ('Wlroots', 'wayland', 'Budgie:GNOME')):
            with self.subTest(names), mock.patch.dict(desktop_input.os.environ, XDG_SESSION_TYPE=session, XDG_CURRENT_DESKTOP=names), \
                    mock.patch.object(desktop_input, kind) as made:
                self.assertIs(desktop_input.devices(), made.return_value)


class Hand(unittest.TestCase):
    def held_mouse(self):
        plasma = desktop_input.Plasma.__new__(desktop_input.Plasma)
        plasma.down = {uinput.BTN['left']: plasma._button}
        plasma.context = 1
        plasma.ei = {'event_get_type': lambda event: plasma.DISCONNECT, 'get_event': mock.Mock(side_effect=[1]),
                     'dispatch': mock.Mock(), 'event_unref': mock.Mock()}
        return plasma

    def test_disconnect_during_cleanup_needs_no_more_releases(self):
        plasma = self.held_mouse()
        plasma.close()
        self.assertEqual(plasma.down, {})
        plasma.ei['event_unref'].assert_called_once_with(1)

    def test_a_disconnected_mouse_reports_the_stuck_step(self):
        plasma = self.held_mouse()
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(scroll_host, 'CONTAINER', Path(__file__)), \
                mock.patch.dict(sys.modules, desktop_input=desktop_input), mock.patch.object(desktop_input, 'devices', return_value=plasma):
            hand = scroll_host.Hand(Path(folder))
            scroll_host.put(hand.folder / 'hand.json', {'id': 1, 'steps': [['click']]})
            plasma.ei['dispatch'].side_effect = lambda _: (hand.folder / 'stop').touch()
            hand.run()
            self.assertIn('disconnected', scroll_host.get(hand.folder / 'hand-done.json')['stuck'])
            with self.assertRaises(desktop_input.NoInput):
                plasma.button('left', False)  # a drag always tries to let go
            plasma.close()
            plasma.ei['dispatch'].assert_called_once()

    def test_in_a_container_one_remote_control_is_mouse_and_touchpad(self):
        with mock.patch.object(scroll_host, 'CONTAINER', Path(__file__)), mock.patch.dict(sys.modules, desktop_input=desktop_input), \
                mock.patch.object(desktop_input, 'devices', Recorder):
            hand = scroll_host.Hand(Path('/nowhere'))
        self.assertIs(hand.devices, hand.pad)


if __name__ == '__main__':
    unittest.main()
