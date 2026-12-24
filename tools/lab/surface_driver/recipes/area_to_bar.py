"""An area is chosen for a recording: the control bar comes, ready to start, for exactly that area."""
from __future__ import annotations

import re

from tools.lab.surface_driver.fixtures.recordings import real_size, whole_again

from . import selectors, tray
from .selectors import BAR, RECORDS, _cancel_record, _frame, _in_turn, _local, _open_record, _proof, _state, _tell, _without, recipe

NAME = 'recsel.to-bar'


def words_on(ctx, picture):
    """What a person reads on the bar, from its PICTURE."""
    from PIL import ImageOps
    grey = picture.convert('L')
    if sum(grey.histogram()[:128]) > grey.width * grey.height / 2:
        grey = ImageOps.invert(grey)
    return ' '.join(line['text'] for line in tray._ocr(ctx, ImageOps.expand(ImageOps.autocontrast(grey), 20, 255), 11))


def ready(words):
    """WORDS say that the bar is ready to record. The gap between two of its words is read as none now and then (Aurora, 2026-12-24)."""
    return 'readytorecord' in ''.join(words.lower().split())


def sizes(words):
    """Every WIDTH×HEIGHT in WORDS. The sign between them is read as an x now and then."""
    return [[int(w), int(h)] for w, h in re.findall(r'(\d{2,5})\s*[×xX*]\s*(\d{2,5})', words)]


def pixels(ctx, screen, x, y):
    """The point X, Y of the desktop in pixels of its first SCREEN: put.gd and the desktop count in larger units where it is scaled."""
    scale = real_size(ctx, [0, 0, 1000, 1000])[0] / 1000
    return round((x - screen[0]) * scale), round((y - screen[1]) * scale)


def right_size(ctx, words, area):
    """WORDS say the size of AREA. Half pixels are rounded, and a video has even sides. GNOME gives its own units there, not pixels."""
    wanted = [real_size(ctx, area)] + ([area[2:]] if 'gnome' in ctx.desktop else [])
    return any(abs(w - width) <= 2 and abs(h - height) <= 2 for w, h in sizes(words) for width, height in wanted)


@recipe(NAME, needs=RECORDS, timeout=360, red=_in_turn)
def area_to_bar(ctx):
    """No bar before the choice. After a drag it is there, says Ready to record and the size of that area; Start on it records that area.
    15 pictures a second are enough for that: a virtual machine with Hyprland draws only 22 while it records."""
    with _local(ctx):
        screen = selectors._screen(ctx)
        x, y, w, h = map(int, selectors._half(screen))
        area, other = [x, y, w, h], [x + 40, y, w - 80, h]

        def there():
            def on_the_screen():
                start = {'owned': True, 'name': 'Start recording', 'visible': True, 'showing': True, 'enabled': True}
                ctx.wait(lambda: ctx.accessible(start) and selectors._visible(ctx, 'Start recording'), 'Start recording can be pressed')
                ctx.expect(selectors._on_screen(ctx, ctx.geometry('bar')), 'the whole bar is on the screen')
            _proof(ctx, NAME, 'the control bar is there and Start recording can be pressed', on_the_screen)

        def says():
            def read():
                from PIL import Image
                frame = _frame(ctx, 'ready', window='bar', reference=BAR)
                with Image.open(ctx.out / frame.path) as picture:
                    words = words_on(ctx, picture)
                ctx.note('read on the bar: ' + words)
                ctx.expect(ready(words), 'the bar says that it is ready')
                ctx.expect(right_size(ctx, words, area), 'the bar says %d × %d' % tuple(real_size(ctx, area)))
            _proof(ctx, NAME, 'the bar says that it is ready, and the size of the chosen area', read)

        def recorded():
            _proof(ctx, NAME, 'Start on that bar records exactly the chosen area', lambda: selectors._recorded(ctx, rid, area=area, fps=15))

        def choose(rect):
            ctx.drag(pixels(ctx, screen, *rect[:2]), pixels(ctx, screen, rect[0] + rect[2], rect[1] + rect[3]))
            _state(ctx, rid, 'ready')       # also answers the desktop's question about sharing the screen

        def record():
            selectors._start(ctx, rid)
            ctx.shell('sleep 1')
            selectors._stopped(ctx, rid)
        ctx.break_here()
        if getattr(ctx, '_missed', None) is not None:       # another area is chosen than the one that is looked for
            rid = _open_record(ctx, fps=15)
            try:
                choose(other)
                _without(ctx, says, 'the right area')
                record()
                _without(ctx, recorded, 'the right area')
            finally:
                _cancel_record(ctx, rid)
            whole_again(ctx)
        rid = _open_record(ctx, fps=15)
        try:
            _without(ctx, there, 'a chosen area')
            choose(area)
            there()
            says()
            record()
            recorded()
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)
