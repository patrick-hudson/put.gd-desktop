"""A page of numbered rows, and the reader that proves a saved capture holds it.

Every row carries its own number as black and white bars that fill the whole
row height, so each line of pixels in a saved image names the row it came from.
Reading a capture back needs no text recognition and no copy of the page.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
from itertools import groupby
import math

try:
    from PIL import Image, ImageChops, ImageDraw
except ImportError:  # the machine that only shows the page needs no pictures
    Image = ImageChops = ImageDraw = None

BITS = 13
HEADER, FOOTER = 8001, 8002  # rows stop well below these
BACKGROUND = ((0xc2, 0xd4, 0xf7), (0xeb, 0xd4, 0xf7))
BAR_COLOUR = {HEADER: (41, 64, 99), FOOTER: (43, 99, 64)}


def code(row):
    """Gray code: neighbours differ in one bar, and no row is all white."""
    value = row + 1
    return value ^ (value >> 1)


def uncode(value):
    number = 0
    while value:
        number ^= value
        value >>= 1
    return number - 1


def cell(row, column):
    value = ((row * 571 + column * 941 + row * column * 47) % 997) / 997
    return round(value * 255), round((1 - value) * 255), 79


@dataclass(frozen=True)
class Layout:
    """Where a row keeps its bars, in image pixels."""
    width: int
    row: float = 40
    code_x: float = 208
    pitch: float = 24
    cells_x: float = 528
    cell: float = 16
    header: float = 0
    footer: float = 0

    def scaled(self, factor):
        return replace(self, **{name: getattr(self, name) * factor for name in self.__dataclass_fields__})


def paint(layout, rows):
    """The page itself, without the row labels: ``rows`` are the ids top to bottom."""
    height = {HEADER: layout.header, FOOTER: layout.footer}
    tops, total = [], 0
    for row in rows:
        tops.append(total)
        total += height.get(row, layout.row)
    image = Image.new("RGB", (round(layout.width), round(total)), "white")
    draw = ImageDraw.Draw(image)
    for row, top in zip(rows, tops):
        bottom = top + height.get(row, layout.row)
        box = lambda left, right: (round(left), round(top), round(right) - 1, round(bottom) - 1)
        draw.rectangle(box(0, layout.width), BAR_COLOUR.get(row, BACKGROUND[row % 2]))
        for bit in range(BITS):
            left = layout.code_x + bit * layout.pitch
            draw.rectangle(box(left, left + layout.pitch), "black" if code(row) >> bit & 1 else "white")
        column, left = 0, layout.cells_x
        while row not in BAR_COLOUR and left < layout.width:
            draw.rectangle(box(left, min(left + layout.cell, layout.width)), cell(row, column))
            column, left = column + 1, left + layout.cell
    return image


def read(image, layout):
    """The row each line of pixels came from; None where the bars are covered."""
    grey = image.convert("L")
    columns = []
    for bit in range(BITS):
        x = int(layout.code_x + (bit + .5) * layout.pitch)
        columns.append(grey.crop((x, 0, x + 1, grey.height)).tobytes())
    lines = []
    for levels in zip(*columns):
        if any(70 < level < 185 for level in levels):
            lines.append(None)
            continue
        value = uncode(sum(1 << bit for bit, level in enumerate(levels) if level <= 70))
        lines.append(value if value >= 0 else None)
    return lines


def _span(rows):
    rows = sorted(set(rows))
    parts, start = [], None
    for index, row in enumerate(rows):
        if start is None:
            start = row
        if index + 1 == len(rows) or rows[index + 1] != row + 1:
            parts.append(str(start) if start == row else f"{start}-{row}")
            start = None
    if len(parts) > 3:
        return f"{len(rows)} rows (first {rows[0]})"
    return ("row " if len(rows) == 1 else "rows ") + ", ".join(parts)


@dataclass
class Score:
    problems: list
    height: int = 0
    first: int | None = None
    last: int | None = None

    @property
    def ok(self):
        return not self.problems

    def __str__(self):
        if self.problems:
            return "; ".join(self.problems)
        return f"rows {self.first}-{self.last} are there once, in order, in an image {self.height} px tall"


def score_lines(lines, layout, *, height, start=0, slack=0):
    """Judge the row under every line of pixels.

    The page is wanted from ``start`` px down, in an image ``height`` px tall:
    that fixes which rows must be there and where the first and last are cut.
    ``slack`` is for rows whose real height is not a whole number of pixels.
    """
    problems = []
    if abs(len(lines) - height) > slack:
        problems.append(f"it is {len(lines)} px tall instead of {round(height)}")
    end = start + height - layout.header - layout.footer
    first, last = math.floor(start / layout.row), math.ceil(end / layout.row) - 1
    runs, y = [], 0
    for row, group in groupby(lines):
        size = len(list(group))
        runs.append((row, y, size))
        y += size
    hidden = [(top, size) for row, top, size in runs if row is None]
    # Rows that are left out leave whole bars behind. Pieces shorter than a row mean that the bars
    # themselves are torn, and then they no longer tell which rows are in the picture.
    pieces = [top for row, top, size in runs[1:-1] if row is not None and size < layout.row / 2]
    bars = "the bars of " if len(pieces) > 2 else ""
    if bars:
        problems.append(f"the bars it reads are torn, in {len(pieces)} pieces shorter than a row, first at {pieces[0]} px")
    if hidden:
        problems.append(f"{sum(size for _, size in hidden)} px cannot be read, first at {hidden[0][0]} px")
    for bar, tall, name, place in ((HEADER, layout.header, "header", 0), (FOOTER, layout.footer, "footer", -1)):
        seen = [run for run in runs if run[0] == bar]
        if not tall and not seen:
            continue
        if len(seen) != 1:
            problems.append(f"{bars}the {name} {'are' if bars else 'is'} there {len(seen)} times")
        elif runs[place] != seen[0]:
            problems.append(f"the {name} is in the middle of the picture, at {seen[0][1]} px")
        elif abs(seen[0][2] - tall) > slack:
            problems.append(f"the {name} is {seen[0][2]} px tall instead of {round(tall)}")
    body = [run for run in runs if run[0] not in (None, HEADER, FOOTER)]
    if not body:
        return Score(problems + ["no row can be read"], len(lines))
    ids = [row for row, _, _ in body]
    if ids[0] != first:
        problems.append(f"it does not start with {bars}row {first}")
    if ids[-1] != last:
        problems.append(f"it does not end with {bars}row {last}")
    if missing := set(range(first, last + 1)) - set(ids):
        problems.append(bars + _span(missing) + (" not found" if bars else " missing"))
    # A row split by a covered band is one row, not a repeat.
    joined = [run for index, run in enumerate(body) if not index or body[index - 1][0] != run[0]
              or not any(body[index - 1][1] < gap < run[1] for gap, _ in hidden)]
    if twice := {row for row in ids if sum(run[0] == row for run in joined) > 1}:
        problems.append(bars + _span(twice) + " there more than once")
    if any(b < a for a, b in zip(ids, ids[1:])):
        problems.append("the bars are out of order" if bars else "rows are out of order")
    if not hidden and not bars:
        wrong = [row for row, _, size in body
                 if abs(size - (min(end, (row + 1) * layout.row) - max(start, row * layout.row))) > slack]
        if wrong:
            problems.append(_span(wrong) + " not the height of a row")
    return Score(problems, len(lines), ids[0], ids[-1])


def score(image, layout, *, height, start=0, slack=0, pixels=True, ignore=None):
    """Read a saved capture back row by row, then compare it with the page."""
    if image.width != round(layout.width):
        return Score([f"it is {image.width} px wide instead of {round(layout.width)}"], image.height)
    result = score_lines(read(image, layout), layout, height=height, start=start, slack=slack)
    if not pixels or not result.ok:
        return result
    page = paint(layout, range(result.first, result.last + 1))
    cut, header, footer = start - result.first * layout.row, round(layout.header), round(layout.footer)
    wanted = Image.new("RGB", image.size)
    wanted.paste(page, (0, round(header - cut)))
    if header:
        wanted.paste(paint(layout, [HEADER]), (0, 0))
    if footer:
        wanted.paste(paint(layout, [FOOTER]), (0, image.height - footer))
    difference = ImageChops.difference(image.convert("RGB"), wanted).convert("L").point(lambda v: 255 * (v > 16))
    if ignore:
        x, y, w, h = map(round, ignore)
        # What put.gd filled in there is the page's own colours, never the grey of its bar.
        there = image.crop((x, y, min(x + w, image.width), min(y + h, image.height))).convert("RGB").getdata()
        grey = sum(max(c) - min(c) < 12 and 20 < c[0] < 252 for c in there)
        if grey > len(there) * .02:
            result.problems.append("the bar is in the picture")
        difference.paste(0, (x, y, min(x + w, image.width), min(y + h, image.height)))
    # The label's font is the machine's, so only its presence is checked.
    difference.paste(0, (0, 0, round(layout.code_x), image.height))
    if box := difference.getbbox():
        result.problems.append(f"something else is painted at {box[0]},{box[1]} to {box[2]},{box[3]} px")
    blank = []
    for row in range(result.first, result.last + 1):
        y = header + row * layout.row - start
        if y < header or y + layout.row > image.height - footer:   # cut off at the end of the picture
            continue
        label = image.crop((round(layout.row * .4), round(y) + 2, round(layout.code_x) - 2, round(y + layout.row) - 2)).convert("RGB")
        far = ImageChops.difference(label, Image.new("RGB", label.size, BACKGROUND[row % 2])).convert("L").histogram()
        # Dark letters on the row's own light colour: neither an empty label nor something laid over it.
        if sum(far[:9]) < label.width * label.height * .4 or sum(label.convert("L").histogram()[:130]) < 40:
            blank.append(row)
    if blank:
        result.problems.append("the text is gone from " + _span(blank))
    return result
