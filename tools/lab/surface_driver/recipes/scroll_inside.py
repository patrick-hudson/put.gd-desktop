"""A scrolling capture with no room beside it: put.gd's bar lies inside the captured area, and must not get into the picture.

A file of its own: scroll.full_screen says no to every picture with the stripe of #2821, and that stripe has nothing to do with the bar's
own pixels. Here the stripe is told in a note, and everything else in the picture has to be the page's."""
from __future__ import annotations

import json

from tools.lab.surface_driver.api import RecipeBlocked
from tools.lab.surface_driver.fixtures.scroll import BURSTS
from tools.lab.surface_driver.fixtures.scroll_ruler import cell, paint, score
from tools.lab.surface_driver.recipes import scroll

ROUND = 48      # px round the bar that put.gd may leave out with it: its shadow on X11 (24), and the cells it compares pictures by
SHADOW = 28     # farther from the bar than this nothing of it is drawn
CORNER = 64     # the bar is no farther than this from the right and the lower edge of the screen, a panel there included
SHIFT = 12      # by how much a desktop may show a colour otherwise than the page has it: Debian's Plasma does by 6
BUTTONS = ("autoScroll", "done", "cancel")


def off(one, other, limit=16):
    """A mask of where two pictures of one size differ."""
    from PIL import ImageChops
    red, green, blue = ImageChops.difference(one.convert("RGB"), other.convert("RGB")).split()
    return ImageChops.lighter(ImageChops.lighter(red, green), blue).point(lambda v: 255 * (v > limit))


def share(mask):
    return mask.histogram()[255] / (mask.width * mask.height)


def around(place, by, size):
    """PLACE (x, y, width, height) with BY px more on each side, as far as SIZE goes, as a box."""
    x, y, w, h = place
    return max(0, x - by), max(0, y - by), min(size[0], x + w + by), min(size[1], y + h + by)


def bar_wrong(places, screen, page):
    """What is wrong with the bar on SCREEN, a picture of the whole screen with PAGE under it; empty when it lies whole in the lower
    right corner, where put.gd puts it (user-guide.md)."""
    from PIL import Image
    x, y, w, h = place = places["bar"]
    if x < 0 or y < 0 or x + w > screen.width or y + h > screen.height:
        return f"it is at {x},{y}, {w} by {h} px, and the screen has {screen.width} by {screen.height}"
    if screen.width - x - w > CORNER or screen.height - y - h > CORNER:
        return f"it is at {x},{y}, {w} by {h} px, and not in the lower right corner"
    over, inner = off(screen, page), around(place, -8, screen.size)      # its own corners may be round
    if (seen := share(over.crop(inner))) < .97:
        return f"only {seen:.0%} of its place is covered"
    bar = screen.crop(inner)
    count, colour = max(bar.getcolors(bar.width * bar.height))
    if count < bar.width * bar.height * .4 or max(colour) - min(colour) > 40:
        return "its place does not have the one flat colour of the bar"
    for name in BUTTONS:
        button = screen.crop(around(places[name], 0, screen.size))
        if share(off(button, Image.new("RGB", button.size, colour))) < .02:
            return f"nothing is drawn where its button {name} is"
    # The page goes on beside it: the bar is no larger than put.gd says, and what is left out of the picture is no more than that.
    over.paste(0, around(place, SHADOW, screen.size))
    beside = over.crop(around(place, ROUND, screen.size))
    return "something else lies beside it" if share(beside) > .02 else ""


def steady(layout, place, rows):
    """The columns above the bar whose colour hardly changes from one row to the next, and their colours: #2821 needs both."""
    x, _, w, _ = place
    for column in range(int((layout.width - layout.cells_x) // layout.cell)):
        left, colours = round(layout.cells_x + column * layout.cell), [cell(row, column) for row in range(rows)]
        small = sum(abs(a[0] - b[0]) <= 4 for a, b in zip(colours, colours[1:]))
        if x - ROUND < left + layout.cell and left < x + w + ROUND and small > rows * .9:
            yield left, colours


def without_stripe(picture, page, layout, place, rows):
    """PICTURE with the stripe of #2821 made right, and how many px of it there were.

    Only a colour that the page itself has in this very column is taken for the stripe. The bar has none of those, so it stays."""
    from PIL import Image
    picture, wrong = picture.convert("RGB"), 0
    if picture.size != page.size:
        return picture, 0
    for left, colours in steady(layout, place, rows):
        box, known = (left, 0, left + round(layout.cell), picture.height), {}
        have, want = picture.crop(box), page.crop(box)

        def of_page(one):
            if one not in known:
                known[one] = any(max(abs(a - b) for a, b in zip(one, colour)) <= SHIFT for colour in colours)
            return known[one]
        pixels = [right if one != right and of_page(one) else one for one, right in zip(have.getdata(), want.getdata())]
        mended = Image.new("RGB", have.size)
        mended.putdata(pixels)
        wrong += off(have, mended).histogram()[255]
        picture.paste(mended, box[:2])
    return picture, wrong


def picture_wrong(picture, layout, place, rows, tall):
    """(what is wrong, px of the stripe): the saved PICTURE has every row of the page once, and nothing of the bar that lay at PLACE.

    TALL is the height of the screen. The page's last rows behind the bar were never seen, and put.gd fills them in with the page's
    colours from above. Only there, and as far round the bar as put.gd leaves out, may the picture differ from the page."""
    page, end = paint(layout, range(rows)), rows * round(layout.row) - tall
    mended, stripe = without_stripe(picture, page, layout, place, rows)
    left, top, right, bottom = around((place[0], end + place[1], *place[2:]), ROUND, page.size)
    result = score(mended, layout, height=page.height, ignore=(left, top, right - left, bottom - top))
    wrong = list(result.problems)
    if mended.size == page.size:
        # All the page's colours here are a red and a green that make 255 together, with the same little blue. The bar, its words and
        # its shadow are not.
        corner = mended.crop((max(left, round(layout.cells_x)), top, right, bottom))
        strange = sum(abs(b - 79) > SHIFT or abs(r + g - 255) > SHIFT for r, g, b in corner.getdata())
        if strange > 40:
            wrong.append(f"{strange} px in the last corner are not the page's colours: the bar is in the picture")
    return "; ".join(wrong), stripe


def at_the_end(s):
    """The page rests at its end, the bar over it: the picture of the screen now, and the page there without the bar."""
    def rests():
        now = s.state()
        return now["still"] and abs(now["y"] - now["max"]) < 1
    s.ctx.wait(rests, "the page rests at its end", timeout=20)
    screen, layout, width, height = s.ctx.target.capture_image().convert("RGB"), s.layout(), s.spec["width"], s.spec["height"]
    page = paint(layout, range(s.spec["rows"]))
    page = page.crop((0, page.height - height, width, page.height))
    return screen, page


def wlr_displays(ctx):
    """The displays that are on, as labwc tells them. The run has a private runtime folder, and labwc's socket is in the desktop's."""
    reply = ctx.shell('XDG_RUNTIME_DIR="${PIPEWIRE_RUNTIME_DIR:-$XDG_RUNTIME_DIR}" wlr-randr --json')
    try:
        return [{"scale": float(one["scale"])} for one in json.loads(reply["stdout"]) if one["enabled"]]
    except (ValueError, KeyError, TypeError):
        ctx.blocked("this desktop did not say how many displays it has and at which scale")


def at_100(s):
    """Stops the check on a scaled screen before the page is opened: a page as large as the picture of such a screen never fits on it."""
    words = "this check reads one screen at 100 %, and "
    try:
        displays = s._display("read")["displays"]
    except RecipeBlocked as error:
        if "knows no way" not in str(error):
            raise
        displays = wlr_displays(s.ctx)      # Budgie
    if len(displays) != 1:
        s.ctx.blocked(words + f"there are {len(displays)}")
    if abs(displays[0]["scale"] - 1) > .001:
        s.ctx.blocked(words + f"this one is at {displays[0]['scale']:.0%}")


@scroll.recipe("scrollbar.inside", needs=("scroll",), red=scroll.in_turn, timeout=300)
def no_room(ctx):
    """The captured area is the whole screen, as with a window that fills it."""
    s = ctx.fixture("scroll")
    at_100(s)
    width, height = s.screen()
    s.open(left=0, top=0, width=width, height=height, bare=True)
    if s.state()["dpr"] != 1:
        ctx.blocked("this check reads the screen at 100 %, and this one is scaled")

    def capture():
        s.hand(["to", 700, 480])
        s.begin("user")
        s.hand(["scroll", "end", BURSTS])

    def shown(screen):
        wrong = bar_wrong(places, screen, page)
        s.expect(not wrong, "the bar lies whole inside the lower right corner of the captured area", wrong)

    def clean(picture):
        wrong, stripe = picture_wrong(picture, s.layout(), places["bar"], s.spec["rows"], height)
        if stripe:
            ctx.note(f"the stripe of #2821 is in the picture, {stripe} px, in the page's own colours")
        s.expect(not wrong, "the picture has every row of the page and nothing of the bar", wrong)
    capture()
    screen, page = at_the_end(s)
    places = s.buttons()
    s.keep("the bar inside the corner", screen)
    shown(screen)
    s.finish("done")
    s.expect_end(state="done", endReason="done", truncated=False)
    picture = s.saved()
    clean(picture)
    ctx.break_here()
    if s.missed is None:
        return
    x, y, w, h = places["bar"]
    bar, end = screen.crop((x, y, x + w, y + h)), picture.height - height

    # The bar is not on the screen any more, and then half of it is gone.
    s.misses(lambda: shown(at_the_end(s)[0]))
    half = screen.copy()
    half.paste(page.crop((x + w // 2, y, x + w, y + h)), (x + w // 2, y))
    s.misses(lambda: shown(half))
    # What the screen showed of the bar gets into the picture: half-way down, and in the corner that put.gd fills in, there only a strip.
    for part, top in ((bar, end // 2), (bar, end + y), (bar.crop((0, 0, w, 4)), end + y)):
        worn = picture.copy()
        worn.paste(part, (x, top))
        s.keep("a picture with the bar in it", worn)
        s.misses(lambda: clean(worn))
    # Three rows go, and put.gd captures the page once more.
    s.again()
    s.page("drop", rows=[60, 61, 62])
    capture()
    s.finish("done")
    s.called = "saved-without-three-rows"
    again = s.saved()
    s.misses(lambda: clean(again))
    s.tell()
