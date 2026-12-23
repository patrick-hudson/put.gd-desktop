#!/usr/bin/env python3
"""Pages of ordinary text with exactly one made-up private item each, and where it is.

  python3 text_pages.py FOLDER [--seed 2851]

Writes FOLDER/<kind>-<text size>px-<light|dark>-<width>x<height>.png and FOLDER/pages.json. The same seed
gives the same text; the same font files give the same pixels. Runs alone: only Python and Pillow.
"""
import argparse
import json
from pathlib import Path
import random
import string
import subprocess

KINDS = ('email', 'phone', 'ip', 'card', 'key')
TEXT_SIZES = (11, 14)
PAGE_SIZES = ((1920, 1080), (2200, 1400))
WORDS = ('the a of and to in we our this that with from for on at by it as was were will can may some every small large early late '
         'morning evening garden river window table letter meeting report picture colour number station market bridge corner paper '
         'kitchen holiday weather summer winter music story question answer reason moment village teacher driver doctor neighbour '
         'open close write read bring carry follow answer wait start finish build paint clean mend visit travel listen remember').split()
SENTENCE = {'email': 'Please write to %s about it.', 'phone': 'You can call %s in the morning.', 'ip': 'The printer is at %s for now.',
            'card': 'They paid with %s last week.', 'key': 'The script still uses %s somewhere.'}


def value(kind, pick):
    """Nothing here belongs to anyone: reserved names, numbers and address ranges, and a random token."""
    if kind == 'email':
        return '%s.%s%d@mail.example.net' % (pick.choice(('jane', 'omar', 'lena')), pick.choice(('doe', 'roe')), pick.randrange(10, 99))
    if kind == 'phone':
        return '+1 202 555 01%02d' % pick.randrange(100)
    if kind == 'ip':
        return '%s.%d' % (pick.choice(('192.0.2', '198.51.100', '203.0.113')), pick.randrange(10, 250))
    if kind == 'card':
        digits = [9] * 6 + [pick.randrange(10) for _ in range(9)]
        total = sum(d if i % 2 else (2 * d - 9 if d > 4 else 2 * d) for i, d in enumerate(digits))
        return ''.join(map(str, digits)) + str(-total % 10)
    return 'gh' + 'p_' + ''.join(pick.choice(string.ascii_letters + string.digits) for _ in range(36))


def sentence(pick):
    return ' '.join(pick.choice(WORDS) for _ in range(pick.randrange(6, 14))).capitalize() + '.'


def page(kind, pixels, dark, size, font, seed):
    """(the picture, the item's text, its box)"""
    from PIL import Image, ImageDraw       # value() is also used where only the standard library is
    pick = random.Random('%d %s %d %s' % (seed, kind, pixels, dark))
    item = value(kind, pick)
    paper, ink = ((32, 33, 36), (232, 232, 232)) if dark else ((255, 255, 255), (20, 20, 20))
    image = Image.new('RGB', size, paper)
    draw = ImageDraw.Draw(image)
    step = round(pixels * 1.7)
    rows = (size[1] - 80) // step
    chosen, box = pick.randrange(rows // 4, 3 * rows // 4), None
    for row in range(rows):
        x, y = 40, 40 + row * step
        for part in range(2):
            if row == chosen and part == 0:
                before, after = SENTENCE[kind].split('%s')
                draw.text((x, y), before + item + after, font=font, fill=ink)
                left = x + draw.textlength(before, font=font)
                bounds = draw.textbbox((left, y), item, font=font)
                box = [int(bounds[0]), int(bounds[1]), round(bounds[2]), round(bounds[3])]
                x += round(draw.textlength(before + item + after + ' ', font=font))
            else:
                text = sentence(pick) + ' '
                draw.text((x, y), text, font=font, fill=ink)
                x += round(draw.textlength(text, font=font))
    return image, item, box


def main():
    from PIL import ImageFont
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('folder', type=Path)
    parser.add_argument('--seed', type=int, default=2851)
    args = parser.parse_args()
    args.folder.mkdir(parents=True, exist_ok=True)
    name = subprocess.run(['fc-match', '-f', '%{file}', 'DejaVu Sans'], capture_output=True, text=True, check=True).stdout
    made = []
    for kind in KINDS:
        for pixels in TEXT_SIZES:
            font = ImageFont.truetype(name, pixels)
            for dark in (False, True):
                for size in PAGE_SIZES:
                    image, _, box = page(kind, pixels, dark, size, font, args.seed)
                    file = '%s-%dpx-%s-%dx%d' % (kind, pixels, 'dark' if dark else 'light', *size)
                    image.save(args.folder / (file + '.png'))
                    made.append(dict(name=file, kind=kind, pixels=pixels, dark=dark, size=list(size), box=box))
    (args.folder / 'pages.json').write_text(json.dumps(dict(seed=args.seed, font=Path(name).name, pages=made), indent=1) + '\n')


if __name__ == '__main__':
    main()
