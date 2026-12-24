"""The pointer on a guest's screen: read from the display beside the picture, or found in the picture."""
import socket
import struct
import sys
import threading
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import rfb  # noqa: E402
from tools.lab.map_suite import suite  # noqa: E402
from tools.lab.surface_driver import pointer_shape  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked  # noqa: E402

WHITE, BLACK = (240, 240, 240), (0, 0, 0)
BLUE, GREEN, RED = (35, 70, 220), (20, 180, 70), (220, 30, 40)       # of the test picture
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


def pointer(name, colour=GREEN, shift=(0, 0), sent=None):
    """A place of the screen in COLOUR, with a pointer that has a white rim and a soft shadow."""
    bare = Image.new('RGB', (64, 64), colour)
    lines = {'arrow': [(32, 32, 32, 52), (32, 32, 46, 46), (32, 52, 46, 46)], 'cross': [(32, 20, 32, 44), (20, 32, 44, 32)], 'move': [(32, 16, 32, 48), (16, 32, 48, 32), (26, 22, 38, 22), (26, 42, 38, 42), (22, 26, 22, 38), (42, 26, 42, 38)]}[name]
    lines = [tuple(v + shift[i % 2] for i, v in enumerate(line)) for line in lines]
    shadow = Image.new('L', bare.size)
    for line in lines:
        ImageDraw.Draw(shadow).line([v + 2 for v in line], 150, 5)
    picture = Image.composite(Image.new('RGB', bare.size), bare, shadow.filter(ImageFilter.GaussianBlur(2)))
    for width, ink in ((5, (255, 255, 255)), (2, BLACK)):
        for line in lines:
            ImageDraw.Draw(picture).line(line, ink, width)
    return pointer_shape.Look(sent, picture, bare)


OLD, NEW = (1, 1, b'\xff' * 4), (1, 1, b'\0\0\0\xff')


def sent_shape(name):
    """The same pointer as the graphics card gets it: 40 pixels large, its colours multiplied with the alpha."""
    # Seen over black and over white, a pixel's alpha is what the ground still adds.
    black, white = (pointer(name, ground).drawn.crop((14, 14, 54, 54)) for ground in (BLACK, (255, 255, 255)))
    pixels = bytearray()
    for dark, light in zip(black.getdata(), white.getdata()):
        pixels += bytes(dark) + bytes([255 - max(0, light[0] - dark[0])])
    return 40, 40, bytes(pixels)


def beside(sent):
    """A look that found nothing in the picture."""
    bare = Image.new('RGB', (64, 64), GREEN)
    return pointer_shape.Look(sent, bare, bare)


class Compared(unittest.TestCase):
    def test_the_same_pointer_with_a_soft_shadow_may_be_a_pixel_off(self):
        for name in ('cross', 'move'):
            for x in (-1, 0, 1):
                for y in (-1, 0, 1):
                    with self.subTest(name, x=x, y=y):
                        self.assertTrue(pointer_shape.same(pointer(name), pointer(name, shift=(x, y))))

    def test_another_pointer(self):
        for colour in (BLUE, GREEN, RED):
            for shift in ((0, 0), (1, 1)):
                with self.subTest(colour=colour, shift=shift):
                    self.assertFalse(pointer_shape.same(pointer('cross', colour), pointer('move', colour, shift)))

    def test_an_old_pointer_of_the_graphics_card_does_not_count_when_one_is_drawn(self):
        self.assertFalse(pointer_shape.same(pointer('cross', sent=OLD), pointer('move', sent=OLD)))
        self.assertTrue(pointer_shape.same(pointer('cross', sent=OLD), pointer('cross', sent=NEW)))

    def test_without_one_in_the_picture_the_sent_one_counts(self):
        self.assertTrue(pointer_shape.same(beside(OLD), beside(OLD)))
        self.assertFalse(pointer_shape.same(beside(OLD), beside(NEW)))

    def test_a_drawn_one_is_compared_with_a_sent_one(self):
        for name in ('cross', 'move', 'arrow'):
            for shown in ('cross', 'move', 'arrow'):
                for shift in ((0, 0), (1, -1)):
                    with self.subTest(sent=name, drawn=shown, shift=shift):
                        one, other = beside(sent_shape(name)), pointer(shown, shift=shift, sent=OLD)
                        self.assertEqual(pointer_shape.same(one, other), name == shown)
                        self.assertEqual(pointer_shape.same(other, one), name == shown)

    def test_an_empty_sent_one_is_not_the_drawn_one(self):
        self.assertFalse(pointer_shape.same(beside((8, 8, bytes(256))), pointer('cross')))

    def test_another_colour_behind_it_is_no_answer(self):
        with self.assertRaisesRegex(RecipeBlocked, 'behind'):
            pointer_shape.same(pointer('cross', BLUE), pointer('cross', RED))


class Settling(unittest.TestCase):
    def settles(self, *looks):
        clock, looks = [0.0], list(looks)
        with patch.object(pointer_shape.time, 'monotonic', lambda: clock[0]), \
                patch.object(pointer_shape.time, 'sleep', lambda seconds: clock.__setitem__(0, clock[0] + seconds)):
            def look():
                now = looks.pop(0) if len(looks) > 1 else looks[0]
                if isinstance(now, Exception):
                    raise now
                return now
            return pointer_shape.settles(look, lambda look: look == 'cross')

    def test_a_shape_that_comes_late_counts(self):
        self.assertTrue(self.settles('move', 'move', 'move', 'cross'))

    def test_a_shape_that_never_comes_or_does_not_stay_does_not(self):
        self.assertFalse(self.settles('move'))
        self.assertFalse(self.settles('cross', 'move'))

    def test_a_pointer_that_is_not_drawn_yet_is_looked_at_again(self):
        unseen = pointer_shape.NotSeen('not there')
        self.assertTrue(self.settles(unseen, unseen, 'cross'))
        self.assertFalse(self.settles(unseen, 'move'))
        with self.assertRaisesRegex(RecipeBlocked, 'not there'):
            self.settles(unseen)

    def test_any_other_stop_ends_it_at_once(self):
        with self.assertRaisesRegex(RecipeBlocked, 'connection'):
            self.settles(RecipeBlocked('no connection'), 'cross')

    def test_what_can_not_be_seen_is_told_from_a_changed_colour(self):
        for one, other, kind in ((beside(None), beside(None), pointer_shape.NotSeen), (pointer('cross'), beside(None), pointer_shape.NotSeen),
                                 (pointer('cross', BLUE), pointer('cross', RED), RecipeBlocked)):
            with self.assertRaises(RecipeBlocked) as stop:
                pointer_shape.same(one, other)
            self.assertIs(type(stop.exception), kind)


class Looking(unittest.TestCase):
    def desktop(self, physical=None):
        def blocked(reason, issue=None):
            raise RecipeBlocked(reason)
        return SimpleNamespace(blocked=blocked, hover=lambda x, y: None, target=SimpleNamespace(
            physical=physical, info={'vnc_display': 7}, heartbeat=lambda force: None, capture_image=lambda head: Image.new('RGB', (200, 200), WHITE)))

    def look(self, shape):
        viewer = SimpleNamespace(shape=shape, close=lambda: None)
        with patch.object(pointer_shape.time, 'sleep'), patch.object(pointer_shape, 'Viewer', return_value=viewer) as opened:
            pointer = pointer_shape.Pointer(self.desktop(), (100, 100), (0, 0))
            pointer.go()
            found = pointer.look()
        opened.assert_called_once_with(5907)
        return found

    def test_a_pointer_that_nothing_shows_is_no_answer(self):
        with self.assertRaisesRegex(RecipeBlocked, 'neither'):
            self.look(lambda: None)

    def test_a_broken_connection_is_no_answer(self):
        for error in (RuntimeError('connection closed'), ConnectionResetError(), TimeoutError()):
            with self.assertRaisesRegex(RecipeBlocked, 'transport unavailable'):
                self.look(Mock(side_effect=error))

    def test_the_sent_one_is_kept_for_a_person(self):
        found, picture = self.look(lambda: (2, 1, bytes([0, 0, 0, 255, 0, 0, 0, 0])))
        self.assertEqual(picture.size, (8, 4))
        self.assertEqual([picture.getpixel((x, 0)) for x in (0, 7)], [BLACK, (128, 128, 128)])

    def test_a_real_screen_is_no_guest(self):
        with self.assertRaisesRegex(RecipeBlocked, 'virtual machine'):
            pointer_shape.Pointer(self.desktop(physical=object()), (100, 100), (0, 0))

    def test_the_check_runs_in_the_guest_of_every_wayland_desktop(self):
        for desktop in WAYLAND:
            self.assertFalse(suite.parked('editor.ctrl_cursor', desktop, 'guest'), desktop)


if __name__ == '__main__':
    unittest.main()
