#!/usr/bin/env python3
"""The published redaction pages with random tokens in place of the five that repeat one letter: AWS, GitHub, GitLab, Slack, Stripe.

  python3 token_pages.py JOB.json     {"seed": 2825, "pages": [{"name", "image", "truth", "out"}, ...], "out": FILE}

No provider issues tokens like the published ones, and the text engines read them as noise or in pieces. Every page gets tokens of
its own, in the same places, font and size. A machine without that font draws them in the one it uses instead, which FILE names.
The tokens are made here, on the machine under test, because no repository may hold them. The same seed gives the same tokens.
Runs alone: only Python and Pillow.
"""
import json
from pathlib import Path
import random
import re
import string
import subprocess
import sys

WORD, DIGITS = string.ascii_letters + string.digits, string.digits
# What each kind starts with, and the runs after it: how long and of what. The heads are split, so that no scan takes them for tokens.
KINDS = {'gh' + 'p_': [(36, WORD)], 'AK' + 'IA': [(16, string.ascii_uppercase + '234567')], 'glp' + 'at-': [(20, WORD)],
         'xo' + 'xb-': [(12, DIGITS), (12, DIGITS), (24, WORD)], 'sk_' + 'test_': [(24, WORD)]}
ONE_LETTER = {head: re.compile(re.escape(head) + '-'.join(r'(.)\%d{%d}' % (n, size - 1) for n, (size, _) in enumerate(runs, 1)))
              for head, runs in KINDS.items()}
FAMILIES = {'DejaVuSans.ttf': 'DejaVu Sans', 'DejaVuSerif.ttf': 'DejaVu Serif', 'DejaVuSansMono.ttf': 'DejaVu Sans Mono',
            'LiberationSans-Regular.ttf': 'Liberation Sans'}


def token(seed, name, head):
    pick = random.Random('%d %s' % (seed, name) + ('' if head == 'gh' + 'p_' else ' ' + head))
    return head + '-'.join(''.join(pick.choice(letters) for _ in range(size)) for size, letters in KINDS[head])


def font_file(name):
    return subprocess.run(['fc-match', '-f', '%{file}', FAMILIES[name] + ':style=' + ('Book' if name.startswith('DejaVu') else 'Regular')],
                          capture_output=True, text=True, check=True).stdout


def replaced(image, truth, name, seed, font):
    """(the picture, its words) with the tokens swapped. The published pages start at 12 x 12 and step by the text size and 7."""
    from PIL import ImageDraw
    image, words = image.convert('RGB'), [dict(w) for w in truth['words']]
    draw, paper = ImageDraw.Draw(image), image.getpixel((0, 0))
    for head, one_letter in ONE_LETTER.items():
        found = [n for n, w in enumerate(words) if one_letter.fullmatch(''.join(map(chr, w['text_codepoints'])))]
        if len(found) != 1:
            sys.exit('%s has %d tokens %s of one letter, not 1' % (name, len(found), head))
        row, text = found[0], token(seed, name, head)
        x0, y0, x1, y1 = map(int, words[row]['box'])
        place = 12, 12 + row * (truth['font_pixels'] + 7)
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
