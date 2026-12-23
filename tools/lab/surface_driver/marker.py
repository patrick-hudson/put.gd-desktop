"""A marker in the test page that tells a new picture from an older one.

The page shows a random number as a pattern of blocks, repeated all over. It changes just before every capture, and
the check reads it from the saved picture:

    with marker.window(ctx, full=True) as page:            # or marker.wall(ctx, wall): the two-monitor pictures
        with marker.fresh(ctx, page) as mark:              # a new number is on the screen now
            ... capture ...
            mark.check(picture)                            # has this number and no other, or the check stops here

With a delay, call ``mark.change()`` during the countdown: the picture must have the number from its end. For
"Screenshot first" keep ``frozen = mark.value`` from the moment the screen was frozen, change it again with
``mark.change(on_screen=False)`` while the selector shows the frozen picture, and use ``mark.check(picture, frozen)``.

Three things to mind. ``change()`` waits until the screen shows the number, about half a second in a guest, and otherwise
says that the lab is at fault: where the check is about what the screen shows, such as a selector that must stay live,
use ``on_screen=False`` and compare the screen yourself. And test your own behaviour before ``check()``: a picture of the
wrong place has no marker either, so the check would stop there and never try your test. And a text reader
takes the blocks for letters: look for words beside a ``window`` inside ``with marker.plain(ctx, page):``.

The deliberate failure needs nothing in the check: suite.py runs every check that uses a marker once more with
PUTGD_MAP_OLDER set. The page then changes again after the capture, so the check holds a picture that is older than the
page, and must stop with IS_NEW. ``marker.older(ctx)`` does the same inside a red run that breaks several things in turn.

A recording of the counter pattern (fixtures/counter_pattern.py) has its marker already: the counter. Say what the
screen shows when the recording starts and stops, and compare both ends of the clip with that:

    with marker.recording(ctx, lambda: marker.counter(ctx.target.capture_image(0), rect)) as clock:
        ... start ...;  clock.started();  ... stop ...;  clock.stopped()
        clock.check(rows[0][2], rows[-1][2])                # the counters of clips.frames(), before any edit

The pattern is the lab's own and read by its blocks, not by text recognition. A stamp is 9 by 9 blocks: a white edge,
a black frame and 25 bits, 12 for the number and 13 to check it. Only a whole stamp counts. Blocks of 3 to 30 pixels
can be read. Any part of a page of at least 117 by 117 (on the two-monitor pictures 181 by 181) shows a whole one.
"""
from binascii import crc_hqx
from collections import Counter
from contextlib import contextmanager
import json
from pathlib import Path
import random
import re
import time

from tools.lab.map_suite.proof import MARKER, older_wanted, proves

from . import clips
from .api import RecipeFailed
from .fixtures import marker_window
from .fixtures.base import Fixture, Scope

IS_NEW = 'the picture is new'
COUNTS = 1 << clips.BITS
VALUES = range(1, 1 << 12)
FRAME = 7                       # blocks, without the white edge
SMALLEST, LARGEST = 3, 30       # pixels to a block
RUN = re.compile(rb'(?<=\x01)\x00{%d,%d}(?=\x01)' % (SMALLEST * FRAME - 1, LARGEST * FRAME + 1))


def _bits(value):
    return value << 13 | crc_hqx(value.to_bytes(2, 'big'), 0xACED) & 0x1FFF


def stamp(value):
    """The black runs of VALUE's stamp as [column, row, blocks], counted from the corner of its white edge."""
    if value not in VALUES:
        raise ValueError('a marker is a number from 1 to %d' % VALUES[-1])
    inside = format(_bits(value), '025b')
    rows = ['1' * FRAME, *('1' + inside[n:n + 5] + '1' for n in range(0, 25, 5)), '1' * FRAME]
    return [[run.start() + 1, y + 1, len(run[0])] for y, row in enumerate(rows) for run in re.finditer('1+', row)]


def picture(value, width, height):
    """A white image full of VALUE's stamps, for a page that shows a picture."""
    from PIL import Image, ImageDraw
    image = Image.new('RGB', (width, height), 'white')
    draw = ImageDraw.Draw(image)
    for x, y, w, h in marker_window.blocks(stamp(value), width, height):
        draw.rectangle((x, y, x + w - 1, y + h - 1), fill='black')
    return image


def read(image):
    """Every number that IMAGE shows in a whole stamp, with how often: a Counter, empty when there is none."""
    grey = image.convert('L')
    for level in (128, 88, 48):     # the lower ones: a page that a selector has dimmed
        found = _read(grey.point([0] * level + [1] * (256 - level)))
        if found:
            return found
    return Counter()


def _read(image):
    (width, height), pixels, found, seen = image.size, image.tobytes(), Counter(), set()
    for y in range(0, height, SMALLEST - 1):
        for run in RUN.finditer(pixels, y * width, (y + 1) * width):
            left, right = run.start() - y * width, run.end() - y * width
            block, middle, top = (right - left) / FRAME, (left + right) // 2, y
            while top and y - top <= 1.5 * block and not pixels[(top - 1) * width + middle]:
                top -= 1
            if y - top > 1.5 * block or (left, top) in seen:
                continue
            seen.add((left, top))
            value = _stamp_at(pixels, width, height, left, top, block)
            if value:
                found[value] += 1
    return found


def _stamp_at(pixels, width, height, left, top, block):
    """The number of the stamp whose black frame begins at LEFT, TOP, or None."""
    if (left - block / 2 < 0 or top - block / 2 < 0
            or left + (FRAME + .5) * block >= width or top + (FRAME + .5) * block >= height):
        return None     # its white edge is cut off
    def black(column, row):
        return not pixels[int(top + (row + .5) * block) * width + int(left + (column + .5) * block)]
    for n in range(-1, FRAME + 1):
        if black(n, -1) or black(n, FRAME) or black(-1, n) or black(FRAME, n):
            return None
    if not all(black(n, 0) and black(n, FRAME - 1) and black(0, n) and black(FRAME - 1, n) for n in range(FRAME)):
        return None
    bits = 0
    for row in range(1, FRAME - 1):
        for column in range(1, FRAME - 1):
            bits = bits << 1 | black(column, row)
    value = bits >> 13
    return value if value in VALUES and _bits(value) == bits else None


def older(ctx, on=True):
    """The deliberate failure: from here on every check() gets a picture from before the page's last change."""
    ctx.older_pictures = ctx.recipe if on else None


class Mark:
    """The number that PAGE shows now, and the test of a picture against it."""

    def __init__(self, ctx, page):
        self.ctx, self.page, self.value, self.used, self.checked, self.unseen = ctx, page, None, set(), False, False

    def change(self, on_screen=True):
        """Show a number that this check hasn't used yet. ON_SCREEN False: something covers the page, so look for it later."""
        self.value = random.choice([v for v in VALUES if v not in self.used])
        self.used.add(self.value)
        proved = list(self.ctx.proved)      # what the lab does with its own page proves nothing about put.gd
        self.page.show(stamp(self.value))
        self.ctx.proved, self.unseen = proved, True
        if on_screen:
            self._see()
        return self.value

    def _see(self):
        """The lab's own look at the screen: the page shows the new number. If not, the lab is at fault, not put.gd."""
        ctx, proved = self.ctx, list(self.ctx.proved)
        try:
            ctx.wait(lambda: all(self.value in read(ctx.target.capture_image(head)) for head in self.page.heads),
                     'the page shows its new marker', interval=.1)
        except RecipeFailed:
            ctx.blocked('the test page never showed its new marker on the screen')
        finally:
            ctx.proved = proved
        self.unseen = False

    def check(self, image, value=None, what='it'):
        """IMAGE shows VALUE (the page's last number, unless given) in whole stamps, and no other number."""
        ctx, wanted, self.checked = self.ctx, self.value if value is None else value, True
        if self.unseen:
            self._see()
        if older_wanted(ctx):
            wanted = self.change()
        shown = sorted(read(image))
        with proves(ctx, MARKER, IS_NEW):
            ctx.expect(shown == [wanted], IS_NEW + ('' if shown == [wanted] else ': %s shows %s, but the page showed %d when it was due' % (
                what, 'marker ' + ' and '.join(map(str, shown)) if shown else 'no whole marker', wanted)))


@contextmanager
def fresh(ctx, page):
    """Puts a new number on PAGE and gives its Mark. A check that never compares a picture with it can't pass."""
    mark = Mark(ctx, page)
    mark.change()
    yield mark
    if not mark.checked:
        ctx.blocked('the check never compared a picture with the marker')


def counter(image, rect):
    """The number of the counter pattern that lies in RECT (x, y, width, height in pixels) of IMAGE."""
    x, y, width, height = map(round, rect)
    return clips.Picture(image.crop((x, y, x + width, y + height)).convert('L').tobytes(), width, height).counter()


class Clock:
    """The counter on the screen, read by NOW, when a recording started and stopped, and the test of the clip against it."""

    def __init__(self, ctx, now, slack):
        self.ctx, self.now, self.slack, self.ends, self.checked = ctx, now, round(slack * clips.RATE), [], False

    def _read(self):
        for _ in range(5):
            if (number := self.now()) is not None:
                return number
        self.ctx.blocked('the counter pattern cannot be read from the screen')

    def started(self):
        self.ends = [self._read()]

    def stopped(self):
        self.ends = self.ends[:1] + [self._read()]

    def check(self, first, last):
        """The clip begins and ends with the numbers FIRST and LAST: those of the screen then, give or take SLACK."""
        ctx, self.checked = self.ctx, True
        if len(self.ends) < 2:
            ctx.blocked('the check never read the counter when the recording started and stopped')
        ends, proved = self.ends, list(ctx.proved)
        if ends[0] == ends[1]:
            ctx.blocked('the counter pattern on the screen stood still while the recording ran')
        if older_wanted(ctx):
            # As if the clip were from before: the page has gone on for longer than SLACK, and so has a new recording.
            length = _after(*ends)
            try:
                ctx.wait(lambda: _after(ends[1], self._read()) > 2 * self.slack, 'the counter goes on')
            except RecipeFailed:
                ctx.blocked('the counter pattern on the screen stands still')
            ctx.proved, begins = proved, self._read()
            ends = [begins, (begins + length) % COUNTS]
        right = None not in (first, last) and all(
            min(_after(a, b), _after(b, a)) <= self.slack for a, b in zip((first, last), ends))
        with proves(ctx, MARKER, IS_NEW):
            ctx.expect(right, IS_NEW + ('' if right else ': the clip runs from %s to %s, but the screen went from %d to %d' % (first, last, *ends)))


def _after(one, two):
    """How many steps after ONE the counter shows TWO. It begins again after 65536."""
    return (two - one) % COUNTS


@contextmanager
def recording(ctx, now, slack=1.0):
    """The Clock of a recording of the counter pattern. SLACK: how many seconds a start or a stop may take."""
    clock = Clock(ctx, now, slack)
    yield clock
    if not clock.checked:
        ctx.blocked('the check never compared the recording with the counter')


def wall(ctx, scene, heads=(0, 1)):
    """The page of the two-monitor fixture SCENE, whose pictures are on the monitors HEADS.

    Compare a picture with ``scene.expected(rect, stamp=marker.stamp(mark.value))``.
    """
    return Fixture(show=lambda blocks: scene.set(settled=False, stamp=blocks), heads=heads)


@contextmanager
def plain(ctx, page):
    """PAGE, a window() or None, is white meanwhile: a text reader takes its blocks for letters and misses the words beside them."""
    def show(blocks):
        proved = list(ctx.proved)       # as in Mark.change()
        page.show(blocks)
        ctx.proved = proved
    blocks = page and list(page.shown)
    if not blocks:
        yield
        return
    show([])
    try:
        yield
    finally:
        show(blocks)
        # The page has drawn them, and the screen shows them a moment later. Whoever compares the screen with a picture from in between takes
        # the whole page for something new: a menu beside it was not read (NixOS in a VM, 2026-12-23). A page that is covered shows none.
        until = time.monotonic() + 2
        while not any(read(ctx.target.capture_image(head)) for head in page.heads) and time.monotonic() < until:
            time.sleep(.1)


def _full(ctx, head, seconds=8):
    """Wait until the page, still white, reaches the left and the top edge of the screen. Hyprland lets a window grow to its full size,
    and the marker can be read before the last pixels are covered (#3431)."""
    until = time.monotonic() + seconds
    while True:
        image = ctx.target.capture_image(head).convert('L')
        width, height = image.size
        if all(image.crop(box).getextrema()[0] >= 250 for box in ((0, height // 4, 1, height * 3 // 4), (width // 4, 0, width * 3 // 4, 1))):
            return
        if time.monotonic() > until:
            ctx.note('after %d s the test page did not reach the left and the top edge of the screen' % seconds)
            return
        time.sleep(.1)


@contextmanager
def window(ctx, head=0, full=False, size=(400, 280), at=None):
    """A page of its own on monitor HEAD: all of it (FULL), or a small window that stays on top of the others.

    Only X11 lets it choose its place. Elsewhere the desktop puts it where the pointer or the active window is.
    AT: the monitor's corner on the desktop. A check that changes the main monitor gives it, because GTK's numbers change with that.
    """
    scope = Scope(ctx)
    script, wanted, drawn = (scope.root + '/' + name for name in ('marker_window.py', 'marker.json', 'marker-drawn.json'))
    serial, shown = [0], []

    def show(blocks):
        serial[0] += 1
        scope.python('import os\nfrom pathlib import Path\np=Path(%r)\nt=p.with_suffix(".new")\nt.write_text(%r)\nos.replace(t,p)\n'
                     % (wanted, json.dumps([serial[0], blocks])))
        try:
            ctx.wait(lambda: ctx.shell('cat ' + drawn)['stdout'].strip() == str(serial[0]), 'the marker window drew', interval=.1)
        except RecipeFailed:
            ctx.blocked('the marker window did not draw')
        shown[:] = blocks
    try:
        scope.initialize()
        scope.write(script, Path(marker_window.__file__).read_bytes())
        scope.launch(['python3', script, wanted, drawn, '%d,%d' % at if at else str(head), *(['full'] if full else map(str, size))], name='marker',
                     environment={'GDK_BACKEND': 'x11' if ctx.profile['session'] == 'x11' else 'wayland'})
        if full:
            _full(ctx, head)
        yield Fixture(show=show, heads=(head,), shown=shown)
    finally:
        errors = scope.close()
        if errors:
            ctx.review('the marker window left something behind: ' + '; '.join(errors))
