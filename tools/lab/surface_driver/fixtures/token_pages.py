#!/usr/bin/env python3
"""The published redaction pages with a random GitHub token in place of the one that is 36 times the same letter.

  python3 token_pages.py JOB.json     {"seed": 2825, "pages": [{"name", "image", "truth", "out"}, ...], "out": FILE}

No provider issues a token like the published one, and Tesseract returns it as noise. Every page gets a token of its own, in the
same place, font and size. A machine without that font draws it in the one it uses instead, which FILE names. The tokens are made here, on the machine under test, because no repository may hold them. The same seed
gives the same tokens. Runs alone: only Python and Pillow.
"""
import json
from pathlib import Path
import random
import re
import string
import subprocess
import sys

HEAD = 'gh' + 'p_'
ONE_LETTER = re.compile(HEAD + r'(.)\1{35}')
FAMILIES = {'DejaVuSans.ttf': 'DejaVu Sans', 'DejaVuSerif.ttf': 'DejaVu Serif', 'DejaVuSansMono.ttf': 'DejaVu Sans Mono',
            'LiberationSans-Regular.ttf': 'Liberation Sans'}


def token(seed, name):
    pick = random.Random('%d %s' % (seed, name))
    return HEAD + ''.join(pick.choice(string.ascii_letters + string.digits) for _ in range(36))


def font_file(name):
    return subprocess.run(['fc-match', '-f', '%{file}', FAMILIES[name] + ':style=' + ('Book' if name.startswith('DejaVu') else 'Regular')],
                          capture_output=True, text=True, check=True).stdout


def replaced(image, truth, name, seed, font):
    """(the picture, its words) with the token swapped. The published pages start at 12 x 12 and step by the text size and 7."""
    from PIL import ImageDraw
    image, words = image.convert('RGB'), [dict(w) for w in truth['words']]
    found = [n for n, w in enumerate(words) if ONE_LETTER.fullmatch(''.join(map(chr, w['text_codepoints'])))]
    if len(found) != 1:
        sys.exit('%s has %d tokens of one letter, not 1' % (name, len(found)))
    row, text = found[0], token(seed, name)
    x0, y0, x1, y1 = map(int, words[row]['box'])
    draw, place = ImageDraw.Draw(image), (12, 12 + row * (truth['font_pixels'] + 7))
    paper = image.getpixel((0, 0))
    draw.rectangle((x0 - 1, y0 - 1, x1 + 1, y1 + 1), fill=paper)
    draw.text(place, text, font=font, fill='white' if sum(paper) < 384 else 'black')
    box = draw.textbbox(place, text, font=font)
    words[row].update(text_codepoints=list(map(ord, text)), box=[int(box[0]), int(box[1]), round(box[2]), round(box[3])])
    return image, words


def main():
    from PIL import Image, ImageFont
    job = json.loads(Path(sys.argv[1]).read_text())
    made, instead = {}, {}
    for page in job['pages']:
        truth = json.loads(Path(page['truth']).read_text())
        file = font_file(truth['font'])
        if Path(file).name != truth['font']:
            instead[truth['font']] = Path(file).name
        font = ImageFont.truetype(file, truth['font_pixels'])
        image, made[page['name']] = replaced(Image.open(page['image']), truth, page['name'], job['seed'], font)
        image.save(page['out'])
    Path(job['out']).write_text(json.dumps(dict(words=made, instead=instead)))


if __name__ == '__main__':
    main()
