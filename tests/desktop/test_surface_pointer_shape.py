"""The pointer on a guest's screen: read from the display beside the picture, or found in the picture."""
import socket
import struct
import sys
import threading
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import rfb  # noqa: E402
from tools.lab.map_suite import suite  # noqa: E402
from tools.lab.surface_driver import pointer_shape  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked  # noqa: E402

WHITE, BLACK = (240, 240, 240), (0, 0, 0)
BLUE, GREEN, RED = (35, 70, 220), (20, 180, 70), (220, 30, 40)       # of the test picture; a highlight only tints them
WAYLAND = ('aurora-kde-wayland', 'debian-kde-wayland', 'fedora-budgie-wayland', 'fedora-gnome-wayland', 'kubuntu-kde-wayland',
           'neon-kde-wayland', 'nixos-hyprland-wayland', 'omarchy-hyprland-wayland', 'ubuntu-gnome-wayland')


def update(*rects):
    return struct.pack('>BxH', 0, len(rects)) + b''.join(rects)


def cursor(width, height, bgra):
    return struct.pack('>HHHHii', 1, 2, width, height, pointer_shape.ALPHA_CURSOR, 0) + bgra


PICTURE = update(struct.pack('>HHHHi', 0, 0, 16, 1, 0) + bytes(64))


class Sent(unittest.TestCase):
    def viewer(self, answer):
        near, far = socket.socketpair()
        near.settimeout(5)
        self.addCleanup(near.close)
        self.encodings = None

        def serve():
            with far, far.makefile('rb') as stream:
                far.sendall(b'RFB 003.008\n')
                stream.read(12)
                far.sendall(b'\x01\x01')
                stream.read(1)
                far.sendall(struct.pack('>I', 0))
                stream.read(1)
                far.sendall(struct.pack('>HH16xI', 640, 480, 1) + b'x')
                stream.read(20 + 8)
                self.encodings = struct.unpack('>BxHii', stream.read(12))[2:]
                stream.read(10)
                far.sendall(answer)
                stream.read()
        threading.Thread(target=serve, daemon=True).start()
        with patch.object(rfb.socket, 'create_connection', return_value=near):
            return pointer_shape.Viewer(5900)

    def test_the_pointer_comes_before_the_picture(self):
        viewer = self.viewer(update(cursor(2, 1, bytes([1, 2, 3, 255, 4, 5, 6, 0]))) + b'\2' + PICTURE)
        self.assertEqual(viewer.shape(), (2, 1, bytes([3, 2, 1, 255, 6, 5, 4, 0])))
        self.assertIn(pointer_shape.ALPHA_CURSOR, self.encodings)

    def test_a_display_without_one_of_its_own(self):
        self.assertIsNone(self.viewer(PICTURE).shape())
        self.assertIsNone(self.viewer(update(cursor(1, 1, bytes(4))) + PICTURE).shape())       # nothing to see in it


def pointer(name, colour):
    """A place of the screen in COLOUR, with a pointer that has a white rim."""
    picture = Image.new('RGB', (64, 64), colour)
    draw = ImageDraw.Draw(picture)
    lines = {'cross': [(32, 20, 32, 44), (20, 32, 44, 32)], 'move': [(32, 16, 32, 48), (16, 32, 48, 32), (26, 22, 38, 22), (26, 42, 38, 42), (22, 26, 22, 38), (42, 26, 42, 38)]}[name]
    for width, ink in ((5, (255, 255, 255)), (2, BLACK)):
        for line in lines:
            draw.line(line, ink, width)
    return pointer_shape.Look(None, picture, Image.new('RGB', (64, 64), colour))


class Drawn(unittest.TestCase):
    def test_the_same_pointer_over_another_colour(self):
        for one, other in ((BLUE, GREEN), (GREEN, RED), (RED, BLUE)):
            for name in ('cross', 'move'):
                with self.subTest(name, one=one, other=other):
                    self.assertTrue(pointer_shape.same(pointer(name, one), pointer(name, other)))

    def test_another_pointer(self):
        for one in (BLUE, GREEN, RED):
            for other in (BLUE, GREEN, RED):
                with self.subTest(one=one, other=other):
                    self.assertFalse(pointer_shape.same(pointer('cross', one), pointer('move', other)))

    def test_an_old_pointer_of_the_graphics_card_does_not_count_when_one_is_drawn(self):
        old = (1, 1, b'\xff' * 4)
        cross, move = (pointer(name, RED)._replace(sent=old) for name in ('cross', 'move'))
        self.assertFalse(pointer_shape.same(cross, move))

    def test_without_one_in_the_picture_the_sent_one_counts(self):
        bare = Image.new('RGB', (64, 64), WHITE)
        look = lambda sent: pointer_shape.Look(sent, bare, bare)
        self.assertTrue(pointer_shape.same(look((1, 1, b'\xff' * 4)), look((1, 1, b'\xff' * 4))))
        self.assertFalse(pointer_shape.same(look((1, 1, b'\xff' * 4)), look((1, 1, b'\0\0\0\xff'))))


class Looking(unittest.TestCase):
    def desktop(self, physical=None):
        def blocked(reason, issue=None):
            raise RecipeBlocked(reason)
        return SimpleNamespace(blocked=blocked, hover=lambda x, y: None, target=SimpleNamespace(
            physical=physical, info={'vnc_display': 7}, capture_image=lambda head: Image.new('RGB', (200, 200), WHITE)))

    def look(self, sent):
        viewer = SimpleNamespace(shape=lambda: sent, close=lambda: None)
        with patch.object(pointer_shape.time, 'sleep'), patch.object(pointer_shape, 'Viewer', return_value=viewer) as opened:
            found = pointer_shape.Pointer(self.desktop(), (0, 0)).look((100, 100))
        opened.assert_called_once_with(5907)
        return found

    def test_a_pointer_that_nothing_shows_is_no_answer(self):
        with self.assertRaisesRegex(RecipeBlocked, 'neither'):
            self.look(None)

    def test_the_sent_one_is_kept_for_a_person(self):
        found, picture = self.look((2, 1, bytes([0, 0, 0, 255, 0, 0, 0, 0])))
        self.assertEqual(picture.size, (8, 4))
        self.assertEqual([picture.getpixel((x, 0)) for x in (0, 7)], [BLACK, (128, 128, 128)])

    def test_a_real_screen_is_no_guest(self):
        with self.assertRaisesRegex(RecipeBlocked, 'virtual machine'):
            pointer_shape.Pointer(self.desktop(physical=object()), (0, 0))

    def test_the_check_runs_in_the_guest_of_every_wayland_desktop(self):
        for desktop in WAYLAND:
            self.assertFalse(suite.parked('editor.ctrl_cursor', desktop, 'guest'), desktop)


if __name__ == '__main__':
    unittest.main()
