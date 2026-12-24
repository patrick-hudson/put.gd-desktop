"""What the mouse pointer looks like on a virtual machine's screen, for desktops where no program may ask.

A desktop either hands the pointer to the graphics card, or draws it into its own picture. QEMU's display sends the first kind to a
viewer that asks for it, apart from the picture. The second kind is in the picture, and shows against one without the pointer there.
"""
from __future__ import annotations

import struct
import time
from typing import NamedTuple

from tools.lab import rfb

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


class Look(NamedTuple):
    sent: tuple | None      # as the graphics card has it
    drawn: object           # the screen around the pointer
    bare: object            # the same place without it


def _far(one, other, by=40):
    return max(abs(a - b) for a, b in zip(one, other)) > by


def drawn(look):
    """The pixels that the pointer covers in the picture: {place: colour}."""
    width = look.drawn.width
    return {(i % width, i // width): now for i, (now, was) in enumerate(zip(look.drawn.getdata(), look.bare.getdata())) if _far(now, was)}


def same(one, other):
    """Both looks show the same pointer. In the picture its edge mixes with what lies behind, and a part of it that has the colour of what
    lies behind can't be seen, so a few pixels may differ and such a part counts for neither. Look at it over a colour, not black or white."""
    first, second = drawn(one), drawn(other)
    if len(first) < DRAWN and len(second) < DRAWN:
        return one.sent == other.sent
    wrong = 0
    for place in first.keys() | second.keys():
        a, b = first.get(place), second.get(place)
        if a and b:
            wrong += _far(a, b, 90)
        else:
            seen, behind = (a, other.bare) if a else (b, one.bare)
            wrong += _far(seen, behind.getpixel(place), 90)
    return wrong <= max(len(first), len(second)) * .15


class Pointer:
    """Looks at the pointer of a guest's first screen. AWAY: a point far from every place that is looked at."""

    def __init__(self, ctx, away):
        self.ctx = ctx
        if ctx.target.physical:
            ctx.blocked('the pointer can only be seen on the screen of a virtual machine')
        ctx.hover(*away)
        time.sleep(.5)
        self.bare = ctx.target.capture_image(0).convert('RGB')

    def look(self, at):
        """The pointer as it is now at the point AT, and a large picture of it for a person."""
        from tools.lab.surface_driver.catalog import image_modules
        Image = image_modules()[0]
        ctx = self.ctx
        time.sleep(.5)
        x, y = map(round, at)
        box = (max(0, x - REACH), max(0, y - REACH), min(self.bare.width, x + REACH), min(self.bare.height, y + REACH))
        viewer = Viewer(5900 + ctx.target.info['vnc_display'])
        try:
            sent = viewer.shape()
        finally:
            viewer.close()
        found = Look(sent, ctx.target.capture_image(0).convert('RGB').crop(box), self.bare.crop(box))
        shown = found.drawn
        if len(drawn(found)) < DRAWN:
            if sent is None:
                ctx.blocked('the pointer is neither in the picture of the screen nor sent beside it')
            shape = Image.frombytes('RGBA', sent[:2], sent[2])
            shown = Image.new('RGB', shape.size, (128, 128, 128))
            shown.paste(shape, (0, 0), shape)
        return found, shown.resize((shown.width * 4, shown.height * 4), Image.NEAREST)
