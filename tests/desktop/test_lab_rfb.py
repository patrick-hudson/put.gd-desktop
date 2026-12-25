"""The lab's VNC reader against a small server that answers with the updates it is given."""
import socket
import struct
import sys
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import rfb

WIDTH, HEIGHT = 8, 4


def update(*rects):
    """A framebuffer update in which every rectangle has one colour."""
    body = b''.join(struct.pack('>HHHHi', x, y, w, h, 0) + bytes([colour]) * (w * h * 4) for x, y, w, h, colour in rects)
    return struct.pack('>BxH', 0, len(rects)) + body


class Frame(unittest.TestCase):
    def client(self, updates, **options):
        """A reader connected to a server that sends UPDATES, one for each request; and the count of requests."""
        near, far = socket.socketpair()
        near.settimeout(5)
        self.addCleanup(near.close)
        asked = []

        def serve():
            with far, far.makefile('rb') as stream:
                far.sendall(b'RFB 003.008\n')
                stream.read(12)
                far.sendall(b'\x01\x01')
                stream.read(1)
                far.sendall(struct.pack('>I', 0))
                stream.read(1)
                far.sendall(struct.pack('>HH16xI', WIDTH, HEIGHT, 1) + b'x')
                stream.read(20 + 4 + 4 * (1 if options.get('pointer', True) else 2))
                for answer in updates:
                    if len(stream.read(10)) < 10:
                        return
                    asked.append(1)
                    far.sendall(answer)
        server = threading.Thread(target=serve, daemon=True)
        server.start()
        with patch.object(rfb.socket, 'create_connection', return_value=near):
            return rfb.RFB(5900, **options), asked

    def test_the_first_picture_of_a_connection_is_whole(self):
        changed, whole = (2, 1, 3, 2, 7), (0, 0, WIDTH, HEIGHT, 9)
        client, asked = self.client([update(changed), update(whole)])
        self.assertEqual(client.frame(), (WIDTH, HEIGHT, bytes([9]) * (WIDTH * HEIGHT * 4)))
        self.assertEqual(len(asked), 2)

    def test_the_pointer_that_comes_apart_is_not_taken_for_the_picture(self):
        def pointer(size):
            return struct.pack('>BxHHHHHi', 0, 1, 0, 0, size, size, rfb.POINTER_APART) + bytes([5]) * (size * size * 4 + (size + 7) // 8 * size)
        client, asked = self.client([pointer(9) + update((0, 0, WIDTH, HEIGHT, 9)), pointer(3) + update((0, 0, WIDTH, HEIGHT, 7))], pointer=False)
        for colour in (9, 7):
            self.assertEqual(client.frame(), (WIDTH, HEIGHT, bytes([colour]) * (WIDTH * HEIGHT * 4)))
        self.assertEqual(len(asked), 2)

    def test_an_answer_in_two_parts_is_not_asked_for_again(self):
        def halves(colour):
            return update((0, 0, WIDTH, 2, colour)) + update((0, 2, WIDTH, 2, colour))
        client, asked = self.client([halves(9), halves(7)])
        self.assertEqual(client.frame()[2], bytes([9]) * (WIDTH * HEIGHT * 4))
        self.assertEqual(len(asked), 1)
        # Nothing of the first answer is left: the next picture starts with the second one.
        self.assertEqual(client.frame()[2][:WIDTH * 4], bytes([7]) * (WIDTH * 4))

    def test_another_message_after_a_part_does_not_stop_the_next_request(self):
        bell = b'\2'
        client, asked = self.client([update((0, 0, 1, 1, 7)) + bell, update((0, 0, WIDTH, HEIGHT, 9))])
        self.assertEqual(client.frame()[2], bytes([9]) * (WIDTH * HEIGHT * 4))
        self.assertEqual(len(asked), 2)

    def test_later_pictures_take_one_answer_and_keep_the_rest(self):
        client, asked = self.client([update((0, 0, WIDTH, HEIGHT, 9)), update((0, 0, 1, 1, 7))])
        client.frame()
        self.assertEqual(client.frame()[2], bytes([7]) * 4 + bytes([9]) * ((WIDTH * HEIGHT - 1) * 4))
        self.assertEqual(len(asked), 2)

    def test_a_server_that_never_sends_the_whole_screen_does_not_hold_the_reader(self):
        client, asked = self.client([update((0, 0, 1, 1, 7))] * 20)
        self.assertEqual(client.frame()[2][:8], bytes([7]) * 4 + bytes(4))
        self.assertEqual(len(asked), 10)


if __name__ == '__main__':
    unittest.main()
