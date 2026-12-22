"""Compare a file put.gd wrote with what the screen showed, for recipes that capture something."""
from __future__ import annotations

import base64
import io
import json
import shlex

NEAR = 6          # largest channel difference that still counts as the same pixel
SHARE = .995      # of the compared pixels that must match: a caret or a clock may move


def picture(ctx, path):
    from tools.lab.surface_driver.catalog import image_modules
    read = ctx.shell('base64 -w0 -- ' + shlex.quote(path))
    ctx.expect(read['returncode'] == 0, 'the picture is on disk')
    return image_modules()[0].open(io.BytesIO(base64.b64decode(read['stdout']))).convert('RGB')


def keep(ctx, image, label, scale=1):
    """Keep a compared picture beside the run's evidence, so it can be looked at later."""
    folder = ctx.out.with_name(ctx.out.name + '-compared')
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    if scale > 1:
        image = image.resize((image.width * scale, image.height * scale), 0)
    image.save(folder / ('%02d-%s.png' % (len(list(folder.iterdir())), label)))


def screen(ctx, head=0):
    return ctx.target.capture_image(head).convert('RGB')


def alike(first, second):
    """The share of pixels two pictures of one size have in common."""
    from PIL import ImageChops
    red, green, blue = ImageChops.difference(first, second).split()
    worst = ImageChops.lighter(ImageChops.lighter(red, green), blue).histogram()
    return sum(worst[:NEAR + 1]) / max(1, first.width * first.height)


def shows(ctx, saved, shown, origin, what, inside=None):
    """SAVED (a picture) is what SHOWN had at ORIGIN; INSIDE limits it to a part [x, y, w, h] of the screen."""
    x, y = (round(v) for v in origin)
    box = [x, y, saved.width, saved.height] if inside is None else [round(v) for v in inside]
    left, top = max(box[0], x, 0), max(box[1], y, 0)
    right = min(box[0] + box[2], x + saved.width, shown.width)
    bottom = min(box[1] + box[3], y + saved.height, shown.height)
    ctx.expect(right - left >= 20 and bottom - top >= 20, 'the picture covers the compared part of the screen')
    share = alike(saved.crop((left - x, top - y, right - x, bottom - y)), shown.crop((left, top, right, bottom)))
    ctx.note(what + ': %.2f%% of the pixels match' % (share * 100))
    ctx.expect(share >= SHARE, what)


SPOIL = '''import sys
from PIL import Image,ImageOps
for path in json.loads(sys.argv[1]):
    image=Image.open(path).convert('RGB');ImageOps.invert(image).save(path,'PNG')'''


def spoil(ctx, *paths):
    """Red run: the pictures on disk are no longer what was captured."""
    done = ctx.shell('python3 -c ' + shlex.quote('import json\n' + SPOIL) + ' ' + shlex.quote(json.dumps(list(paths))))
    ctx.expect(done['returncode'] == 0, 'the saved pictures were changed')
