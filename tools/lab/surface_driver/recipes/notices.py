"""What put.gd tells a person beside its own windows, and three things only a person starts: an upload typed in a shell,
the maximum height of a scrolling capture typed in Settings, and Show on the notification about private text."""
from __future__ import annotations

import re
import shlex
import time

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import recipe
from . import in_turn, shell_menus, tray
from .history import _open, _wait_window, _window_buttons_ready
from .shell_menus import OFFERED, PICTURE

COPIED = 'Copy image'
SIZE = re.compile(r'\(?\s*(\d{2,5})\s*[^\d\s]{1,2}\s*(\d{2,5})\s*px')
# Two areas of the first screen, as shares of its width and height. Neither has a side in common with the other.
AREAS = ((.25, .3, .75, .8), (.3, .35, .62, .67))


def _banner_places(image):
    """The parts of the screen where one of the desktops puts its banners: the top right, the top middle, the bottom right."""
    width, height = image.size
    side, third = min(520, width), width // 3
    return ((width - side, 0, width, min(300, height)), (width // 4, 0, width - width // 4, min(200, height)), (width - side, height // 2, width, height),
            (third, height // 2, 2 * third, height))


def _size_drawn(ctx):
    """The size in the banner about the copied picture, as it stands on the screen, or None. Keeps the part of the screen it was read from."""
    screen = seen.screen(ctx)
    for place in _banner_places(screen):
        part = screen.crop(place)
        for layout, uneven in ((6, False), (11, True)):
            words = ' '.join(line['text'] for line in tray._ocr(ctx, part, layout=layout, uneven=uneven))
            if 'clipboard' in words and (size := SIZE.search(words)):
                in_turn.picture(ctx, 'the-banner', part)
                return [int(size[1]), int(size[2])]
    return None


@recipe('notification.image-copied', needs=('app-profile',), desktop_drawn=True, timeout=600, red=in_turn.red)
@in_turn.check
def image_copied(ctx):
    """After Copy image from region the desktop shows a notification with the size of the picture that other programs now get.
    Twice, with two areas of different sizes, so that the words are those of this copy. Red: no banner, and another picture."""
    tray._banners_on(ctx)
    _open(ctx)
    _window_buttons_ready(ctx)
    session, folder = ctx.profile['session'], ctx.fixture('app-profile').output_dir
    copy, other = folder + '/from-the-clipboard.png', folder + '/another.png'
    told = 'the desktop shows the notification that the picture was copied'
    right = 'the size in the notification is that of the picture on the clipboard'
    now = {}

    def copies():
        tray._earlier_banners_away(ctx)
        known = [n['id'] for n in ctx.notifications() if isinstance(n.get('id'), int)]
        ctx.view('ui.show', {'view': 'history'})
        shell_menus._pick(ctx, shell_menus.COPY, 'Copy image from region')
        _wait_window(ctx, 'region')
        width, height = ctx._dimensions(0)
        left, top, end, bottom = now['area']
        ctx.focus('region', raise_window=False)
        ctx.drag((round(width * left), round(height * top)), (round(width * end), round(height * bottom)))
        now.update(notice=tray._notice(ctx, COPIED, exclude=known, timeout=20), size=None)

    def on_the_screen():
        size = {}

        def read():
            size['read'] = _size_drawn(ctx)
            return size['read']
        try:
            ctx.wait(read, told, timeout=8)
        finally:
            in_turn.found(ctx, size_read_in_the_notification=size.get('read'), words_sent_to_the_desktop=now['notice'].get('body'))
        now['size'] = size['read']

    def same_size():
        ctx.wait(lambda: 'image/png' in ctx.shell(OFFERED[session])['stdout'], 'the clipboard holds a picture')
        ctx.expect(ctx.shell(PICTURE[session] + ' > ' + shlex.quote(copy))['returncode'] == 0, 'another program gets the picture')
        size = list(seen.picture(ctx, copy).size)
        in_turn.found(ctx, size_read_in_the_notification=now['size'], size_of_the_picture_on_the_clipboard=size)
        ctx.expect(now['size'] == size, right)
        return size

    sizes = []
    for area in AREAS:
        now['area'] = area
        copies()
        in_turn.look(ctx, lambda: tray._banners_gone(ctx), on_the_screen, copies, shows=told)
        ctx.frame('copied')
        if ctx.red:
            _small_picture(ctx, other)
        sizes.append(now['size'])
        in_turn.look(ctx, lambda: shell_menus._copied(ctx, other), same_size, shows=right)
        tray._next_banner_can_come(ctx, now['notice'])
    ctx.expect(sizes[0] != sizes[1], 'the two copies have different sizes')
    in_turn.end(ctx)


def _small_picture(ctx, path):
    """A picture of 33 × 21 pixels in the file PATH, for another program to copy."""
    from .breaks import python
    ctx.expect(python(ctx, """import struct, zlib
part = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
open(sys.argv[1], 'wb').write(b'\\x89PNG\\r\\n\\x1a\\n' + part(b'IHDR', struct.pack('>2I5B', 33, 21, 8, 2, 0, 0, 0))
                             + part(b'IDAT', zlib.compress((b'\\0' + b'\\x30\\x60\\x90' * 33) * 21)) + part(b'IEND', b''))""", path)['returncode'] == 0,
               'another picture is made')
