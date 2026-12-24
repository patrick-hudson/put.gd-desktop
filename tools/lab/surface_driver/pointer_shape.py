"""What the mouse pointer looks like on a virtual machine's screen, for desktops where no program may ask.

A desktop either hands the pointer to the graphics card, or draws it into its own picture. QEMU's display sends the first kind to a
viewer that asks for it, apart from the picture. The second kind is in the picture, and shows against one without the pointer there.
"""
from __future__ import annotations

import struct
import time
from typing import NamedTuple

from tools.lab import rfb
from tools.lab.surface_driver.api import RecipeBlocked
from tools.lab.surface_driver.target import desktop_transport

ALPHA_CURSOR = -314
REACH = 32          # pixels around the pointer's tip; a pointer is 24 to 32 large
DRAWN = 20          # so many changed pixels are a pointer


class Viewer(rfb.RFB):
    """A viewer that only asks for the pointer and sends no input."""

    def shape(self):
        """(width, height, its pixels as RGBA bytes with premultiplied colours), or None if the display has none of its own."""
        self.sock.sendall(struct.pack('>BxHii', 2, 2, 0, ALPHA_CURSOR))
        self.sock.sendall(struct.pack('>BBHHHH', 3, 0, 0, 0, 1, 1))     # the answer comes after the pointer
        found, answered = None, False
        while not answered:
            kind = self._read(1)[0]
            if kind == 0:
                for _ in range(struct.unpack('>xH', self._read(3))[0]):
                    _, _, w, h, encoding = struct.unpack('>HHHHi', self._read(12))
                    if encoding == ALPHA_CURSOR:
                        if struct.unpack('>i', self._read(4))[0] != 0:
                            raise RuntimeError('the pointer comes in an unknown form')
                        data = self._read(w * h * 4)
                        rgba = bytearray(data)
                        rgba[0::4], rgba[2::4] = data[2::4], data[0::4]
                        found = (w, h, bytes(rgba)) if any(data[3::4]) else None
                    elif encoding == 0:
                        self._read(w * h * 4)
                        answered = True
                    else:
                        raise RuntimeError('unexpected encoding %d' % encoding)
            elif kind == 1:
                self._read(3)
                self._read(struct.unpack('>H', self._read(2))[0] * 6)
            elif kind == 3:
                self._read(3)
                self._read(struct.unpack('>I', self._read(4))[0])
            elif kind != 2:
                raise RuntimeError('unexpected server message %d' % kind)
        return found


class NotSeen(RecipeBlocked):
    """The pointer isn't there, or not in the same way as before. The desktop may only not have drawn it yet."""


class Look(NamedTuple):
    sent: tuple | None      # as the graphics card has it
    drawn: object           # the screen around the pointer
    bare: object            # the same place without it


@desktop_transport
def _sent(target):
    viewer = Viewer(5900 + target.info['vnc_display'])
    try:
        return viewer.shape()
    finally:
        viewer.close()


def _apart(one, other, by):
    """How many pixels of two pictures differ."""
    return sum(max(abs(a - b) for a, b in zip(p, q)) > by for p, q in zip(one.getdata(), other.getdata()))


def covered(look):
    """How many pixels the pointer covers in the picture."""
    return _apart(look.drawn, look.bare, 40)


def way(look):
    """How this look saw the pointer: drawn into the picture, or else sent beside it."""
    if covered(look) >= DRAWN:
        return 'drawn'
    if look.sent is None:
        raise NotSeen('the pointer is neither in the picture of the screen nor sent beside it')
    return 'sent'


def same(one, other):
    """Both looks show the same pointer. They are looks at one spot with the same colours behind it, and saw the pointer the same way.
    A drawn one may be a pixel off, since a desktop rounds the place of its pointer."""
    if way(one) != way(other):
        raise NotSeen('the pointer was in one picture of the screen and not in the other, so the two can not be compared')
    if way(one) == 'sent':
        return one.sent == other.sent
    if one.bare.size != other.bare.size or _apart(one.bare, other.bare, 16) >= DRAWN:
        raise RecipeBlocked('what lies behind the pointer has changed, so the two pointers can not be compared')
    width, height = one.drawn.size
    inner = one.drawn.crop((1, 1, width - 1, height - 1))
    wrong = min(_apart(inner, other.drawn.crop((1 + x, 1 + y, width - 1 + x, height - 1 + y)), 60) for x in (-1, 0, 1) for y in (-1, 0, 1))
    return wrong <= max(covered(one), covered(other)) * .15


class Pointer:
    """Looks at the pointer of a guest's first screen at the point AT. AWAY: a point far from it."""

    def __init__(self, ctx, at, away):
        self.ctx, self.at, self.away = ctx, tuple(map(round, at)), away
        if ctx.target.physical:
            ctx.blocked('the pointer can only be seen on the screen of a virtual machine')

    def _around(self):
        picture = self.ctx.target.capture_image(0).convert('RGB')
        x, y = self.at
        return picture.crop((max(0, x - REACH), max(0, y - REACH), min(picture.width, x + REACH), min(picture.height, y + REACH)))

    def go(self):
        """See the place without the pointer, then move the pointer there."""
        self.ctx.hover(*self.away)
        time.sleep(.5)
        self.bare = self._around()
        self.ctx.hover(*self.at)
        time.sleep(.5)

    def look(self):
        """The pointer as it is now, and a large picture of it for a person."""
        from tools.lab.surface_driver.catalog import image_modules
        Image = image_modules()[0]
        found = Look(_sent(self.ctx.target), self._around(), self.bare)
        shown = found.drawn
        if way(found) == 'sent':
            shape = Image.frombytes('RGBA', found.sent[:2], found.sent[2])
            shown = Image.new('RGB', shape.size, (128, 128, 128))
            shown.paste(shape, (0, 0), shape)
        return found, shown.resize((shown.width * 4, shown.height * 4), Image.NEAREST)


def settles(look, wanted, seconds=5, later=1):
    """Whether a look becomes the WANTED one within so many SECONDS, and still is a moment LATER. A pointer that can't be seen in all that
    time is no answer."""
    end = time.monotonic() + seconds
    while True:
        late = time.monotonic() >= end
        try:
            if wanted(look()):
                break
            if late:
                return False
        except NotSeen:
            if late:
                raise
        time.sleep(.2)
    time.sleep(later)
    return wanted(look())
