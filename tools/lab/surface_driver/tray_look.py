"""What put.gd's tray icon looks like on the bar, read from the screen only: its colours, how full it is, its badge."""
from __future__ import annotations

from collections import Counter

from tools.lab.surface_driver import tray_pixels

NEIGHBOURS = 400       # pixels to either side of the icon that count as its neighbours on the bar


def hue(pixel):
    red, green, blue = pixel
    if max(pixel) - min(pixel) <= 48:
        return 'plain'
    if green == max(pixel) and green - red >= 30 and green - blue >= 12:
        return 'green'
    if blue == max(pixel) and blue - red >= 30:
        return 'blue'
    if red == max(pixel) and red - max(green, blue) >= 50:
        return 'red'
    return 'other'


def _without_edges(crop):
    """CROP without the bar's own border: rows of one colour above and below the icon. NixOS draws such a line under its bar."""
    one_colour = lambda y: crop.crop((0, y, crop.width, y + 1)).getcolors(1) is not None
    drawn = [y for y in range(crop.height) if not one_colour(y)]
    return crop.crop((0, drawn[0], crop.width, drawn[-1] + 1)) if drawn else crop


class Look:
    """The icon inside BOX of a screenshot: RECT is where it is drawn, None when nothing is."""

    def __init__(self, image, box):
        crop = image.convert('RGB').crop(box)
        self.panel = tray_pixels.background(crop)
        crop = _without_edges(crop)
        contrast = tray_pixels.contrast(crop, self.panel)
        self.rect = contrast.point(lambda v: 255 if v >= tray_pixels.CONTRAST else 0).getbbox()
        if not self.rect:
            self.image, self.contrast, self.solid = crop, contrast, {}
            return
        self.image, self.contrast = crop.crop(self.rect), contrast.crop(self.rect)
        strong = self.contrast.getextrema()[1] / 2      # a bar can be dimmed as a whole
        pixels, seen = self.image.load(), self.contrast.load()
        self.solid = {(x, y): hue(pixels[x, y]) for x in range(self.image.width) for y in range(self.image.height)
                      if seen[x, y] >= strong}

    def colours(self):
        return Counter(self.solid.values())

    def share(self, name):
        return self.colours()[name] / max(1, len(self.solid))

    def tinted(self):
        """The share of green and blue. Pixels of the outline that are neither, being half the bar's colour, don't count, as long
        as green and blue are most of the icon: on Omarchy it is 8 x 11 pixels, and 6 of its 36 were such."""
        tint = self.colours()['green'] + self.colours()['blue']
        outline = [(x, y) for (x, y), name in self.solid.items() if name == 'other' and
                   any(p not in self.solid for p in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)))]
        return tint / (len(self.solid) - len(outline)) if tint > len(self.solid) / 2 else tint / max(1, len(self.solid))

    def main_colour(self):
        return Counter(self.image.getpixel(p) for p in self.solid).most_common(1)[0][0]

    def filled(self):
        """How far the green has climbed from the bottom, 0 to 1; None when blue lies under green.

        By its height and not by counting rows: between the star's points some rows are too thin to have a colour."""
        rows = {}
        for (x, y), name in self.solid.items():
            if name in ('green', 'blue'):
                rows.setdefault(y, Counter())[name] += 1
        order = ['green' if rows[y]['green'] >= rows[y]['blue'] else 'blue' for y in sorted(rows)]
        if not order:
            return 0
        green = order.count('green')
        if order != ['blue'] * (len(order) - green) + ['green'] * green:
            return None
        return 1 - sorted(rows)[-green] / self.image.height if green else 0

    def dot(self):
        """The red dot in the top right corner as [x, y, w, h] of the drawn icon, or None."""
        red = [p for p, name in self.solid.items() if name == 'red']
        if not red:
            return None
        xs, ys = [x for x, _ in red], [y for _, y in red]
        x, y, w, h = min(xs), min(ys), max(xs) - min(xs) + 1, max(ys) - min(ys) + 1
        round_ = abs(w - h) <= 2 and len(red) >= .6 * w * h
        corner = y <= 1 and x + w >= self.image.width - 1
        return [x, y, w, h] if round_ and corner and .2 * self.image.height <= h <= .65 * self.image.height else None

    def badge(self):
        """The red disc of a failure in the top right corner, as dot() has the one of a recording, or None.

        The mark below it is as red as the disc is (IconArt::liftTrayAtSize), so dot() can't tell them apart. The disc has 10.5 of the icon's 24
        rows, and the mark begins under the seventh: in the top quarter the disc stands alone, as wide as it gets."""
        red, height = [p for p, name in self.solid.items() if name == 'red'], self.image.height
        top = [x for x, y in red if y < .25 * height]
        if not top:
            return None
        x = min(top)
        size = self.image.width - x
        disc = [p for p in red if p[0] >= x and p[1] < size]
        return [x, 0, size, size] if .3 * height <= size <= .55 * height and len(disc) >= .6 * size * size else None

    def mark_is_red(self, badge):
        """Whether the mark below and beside BADGE is as red as that, too. Its edges, blended with the bar and a dark line, needn't be."""
        x, _, w, h = badge
        mark = [name for (a, b), name in self.solid.items() if a < x or b >= h]
        return mark.count('red') > len(mark) / 2

    def bars(self, dot):
        """How many dark bars stand in the badge where DOT was, on its middle rows.

        A bar scaled down has no clean edges: on NixOS's bar the light between the two reached only two thirds of the ring's (#3401). So the next
        bar begins where it has got clearly lighter and then clearly darker again, by a seventh of the brightest."""
        x, y, w, h = dot
        middle = [y + h // 2 - 1, y + h // 2]
        seen = self.contrast.load()
        row = [sum(seen[a, b] for b in middle if b < self.image.height) / 2 for a in range(x, min(x + w, self.image.width))]
        top = max(row)
        light = [v >= .8 * top for v in row]
        if True not in light:
            return 0
        inner = row[light.index(True):len(light) - light[::-1].index(True)]
        dips, inside, turn = 0, False, inner[0]     # TURN: the darkest of this bar, or the lightest since the last one
        for value in inner:
            if inside:
                turn = min(turn, value)
                if value >= turn + top / 7:
                    inside, turn = False, value
            else:
                turn = max(turn, value)
                if value < .7 * top and value <= turn - top / 7:
                    dips, inside, turn = dips + 1, True, value
        return dips


def neighbours_colour(image, panel, box):
    """The commonest colour that something else is drawn in on the bar beside the icon. Where nothing is near it, as on a bar with nothing but a
    clock in the middle, the whole bar counts."""
    strip = image.convert('RGB')
    for near in (NEIGHBOURS, strip.width):
        drawn = Counter()
        for left, right in ((max(panel[0], box[0] - near), box[0]), (box[2], min(panel[2], box[2] + near))):
            if right - left < 4:
                continue
            part = strip.crop((left, panel[1], right, panel[3]))
            bare = tray_pixels.background(part)
            for count, colour in part.getcolors(part.width * part.height):
                if max(abs(a - b) for a, b in zip(colour, bare)) >= 100:
                    drawn[colour] += count
        if drawn:
            return drawn.most_common(1)[0][0]
    return None
