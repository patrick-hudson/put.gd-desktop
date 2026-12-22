"""What the text recipes compare: known content against what put.gd gave back. No desktop needed.

The fixed pictures and their transcripts are published in putgd/put.gd-evidence at the commit in
RECORDS. A commit's files can't change, so its name is the integrity check.
"""
from collections import Counter
import importlib.util
from pathlib import Path
import re
import unicodedata

RECORDS = ('https://raw.githubusercontent.com/putgd/put.gd-evidence/'
           'dc524bf1619c851ddf96ff2af75afc5ddf840ef8/records/')
SYNTHETIC = '2026-11-13-issue-1428-synthetic/'
CORPUS = '2026-11-13-issue-1428-corpus-index/'
REDACT = '2026-11-13-issue-1428-final-357210d2-measurement/quick-28/sources/'
PAGES = '2026-11-13-issue-1428-final-357210d2-measurement/quick-28/receipt.json'
COLUMNS = '2026-11-13-issue-1428-final-357210d2-measurement/columns/'

BODY_LIMIT, SMALL_LIMIT, EXACT_LIMIT = .02, .05, .90
FORMATS = {'qr': 'QRCode', 'micro': 'MicroQRCode', 'datamatrix': 'DataMatrix', 'aztec': 'Aztec'}


def _scorer():
    path = Path(__file__).resolve().parents[4] / 'tests/performance/text/score.py'
    spec = importlib.util.spec_from_file_location('putgd_text_score', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


score = _scorer()


def corpus_captures(manifest):
    """The fixed corpus with its files named from the records folder."""
    captures = []
    for capture in manifest['captures']:
        captures.append({**capture, **{key: _resolved(CORPUS + capture[key]) for key in ('image', 'transcript')}})
    return captures


def _resolved(name):
    parts = []
    for part in name.split('/'):
        if part == '..':
            parts.pop()
        else:
            parts.append(part)
    return '/'.join(parts)


def accuracy(captures, transcripts, results):
    """Each kind of text on its own against its limit: (rows for the record, what is wrong)."""
    scored, wrong = [], []
    for capture in captures:
        result = results.get(capture['id']) or {'state': 'missing'}
        if result.get('state') != 'completed':
            wrong.append(capture['id'] + ' was not read: ' + str(result.get('error') or result.get('state')))
            continue
        scored.append(score.score(capture, transcripts[capture['id']], result['text']))
    classes = score.aggregate(scored)
    for name, row in classes.items():
        smallest = min(c['font_pixels'] for c in captures if c['class'] == name)
        limit = BODY_LIMIT if smallest >= 11 else SMALL_LIMIT
        row['limit'] = limit
        if row['median_cer'] is None or row['median_cer'] > limit:
            wrong.append('%s: half of the pictures have more than %.2f%% wrong characters (limit %.0f%%)'
                         % (name, 100 * (row['median_cer'] or 1), 100 * limit))
    for kind in ('urls', 'emails'):
        total = sum(row[kind]['total'] for row in scored)
        exact = sum(row[kind]['exact'] for row in scored)
        classes[kind] = {'exact': exact, 'total': total}
        if total and exact / total < EXACT_LIMIT:
            wrong.append('%d of %d %s are exact (limit %.0f%%)' % (exact, total, kind, 100 * EXACT_LIMIT))
    return classes, wrong


def forbidden(text):
    """Control and invisible formatting characters that must never reach a clipboard."""
    return sorted({'U+%04X' % ord(c) for c in text if unicodedata.category(c) in ('Cc', 'Cf') and c not in '\n\t'})


def code_wrong(case, result):
    """None when the picture's code was read as it must be: exact text, or no text for a secret or raw bytes."""
    if result.get('state') != 'completed':
        return 'not read: ' + str(result.get('error') or result.get('state'))
    payload = bytes.fromhex(case['payload_hex'])
    codes = [c for c in result.get('codes') or [] if c.get('format') == FORMATS[case['format']]]
    if len(codes) != 1:
        return 'found %d codes of its format' % len(codes)
    code = codes[0]
    text = payload.decode() if case['kind'] == 'text' else None
    if text is not None and text.startswith('WIFI:'):
        # A Wi-Fi code holds a password: reported by kind, its content withheld.
        return None if code.get('kind') == 'withheld' and 'text' not in code else 'a Wi-Fi password was given out'
    if text is None or forbidden(text):
        good = code.get('kind') == 'binary' and code.get('length') == len(payload) and 'text' not in code
        return None if good else 'raw bytes were given out as text'
    return None if code.get('kind') == 'text' and code.get('text') == text else 'its text differs'


def numbered_rows(text, words, first, last):
    """Every numbered row once and in order."""
    found = [int(n) for n in re.findall(words + r'\s+(\d+)', text)]
    wanted = list(range(first, last + 1))
    if found == wanted:
        return None
    counts = Counter(found)
    return 'missing %s, twice %s' % (sorted(set(wanted) - set(found))[:8], sorted(n for n, c in counts.items() if c > 1)[:8])


def two_columns(words, truth):
    """Each column's lines whole, the left column before the right one."""
    lines, order = {}, []
    for word in words or []:
        x, y, _, h = word['rect']
        key = ('LEFT' if x < 600 else 'RIGHT', round((y + h / 2 - 29) / 400))
        if key not in lines:
            order.append(key[0])
        lines.setdefault(key, []).append((x, word['text']))
    wrong = [t['row'] for t in truth
             if ' '.join(w for _, w in sorted(lines.get((t['column'], t['row']), []))) != t['text']]
    if wrong:
        return '%d of %d lines differ' % (len(wrong), len(truth))
    return None if order == sorted(order) else 'the columns are mixed'


def blackened(saved, marks):
    """Marks whose pixels in the saved copy are not all solid black."""
    left = []
    for mark in marks:
        x, y, w, h = mark['rect']
        box = (max(0, int(x + .999)), max(0, int(y + .999)), min(saved.width, int(x + w)), min(saved.height, int(y + h)))
        if box[0] < box[2] and box[1] < box[3] and saved.crop(box).getextrema() != ((0, 0),) * 3:
            left.append(mark['kind'])
    return left


def visible(saved, original, items):
    """Items with any of their original pixels left in the saved copy.

    BOX is the item's place in the picture. Pixels of the page's own background give nothing away,
    so an item counts as covered when no letter pixel inside its box survives.
    """
    left = []
    for item in items:
        x0, y0, x1, y1 = item['box']
        box = (x0, y0, x1 + 1, y1 + 1)
        before, after = original.crop(box), saved.crop(box)
        ground = original.getpixel((0, 0))
        shown = 0
        for b, a in zip(before.getdata(), after.getdata()):
            letter = max(abs(b[i] - ground[i]) for i in range(3)) > 48
            if letter and max(abs(b[i] - a[i]) for i in range(3)) <= 16 and max(a) > 24:
                shown += 1
        if shown:
            left.append({'kind': item['category'], 'box': item['box'], 'pixels': shown})
    return left


def outside_changed(saved, original, marks, margin=1):
    """True when anything beyond the marks differs from the original."""
    from PIL import ImageChops, ImageDraw
    difference = ImageChops.difference(saved, original)
    draw = ImageDraw.Draw(difference)
    for mark in marks:
        x, y, w, h = mark['rect']
        draw.rectangle((x - margin, y - margin, x + w + margin, y + h + margin), fill=(0, 0, 0))
    return difference.getbbox() is not None


def only_white_around(got, at, size):
    """Whether everything outside the picture at AT is the page's own white."""
    rest = got.convert('RGB')
    rest.paste((255, 255, 255), (*at, at[0] + size[0], at[1] + size[1]))
    return rest.getcolors(1) == [(rest.width * rest.height, (255, 255, 255))]


def found_in(piece, whole, near, reach=3):
    """Where PIECE sits in WHOLE pixel for pixel, within REACH of NEAR; None when nowhere."""
    from PIL import ImageChops
    for dy in sorted(range(-reach, reach + 1), key=abs):
        for dx in sorted(range(-reach, reach + 1), key=abs):
            x, y = near[0] + dx, near[1] + dy
            if x < 0 or y < 0 or x + piece.width > whole.width or y + piece.height > whole.height:
                continue
            if ImageChops.difference(piece, whole.crop((x, y, x + piece.width, y + piece.height))).getbbox() is None:
                return x, y
    return None


def swap_character(text):
    """TEXT with one letter or digit changed to another that looks nothing like it."""
    for index, char in enumerate(text):
        if char.isdigit():
            return text[:index] + ('1' if char in '04689' else '8') + text[index + 1:]
    raise ValueError('nothing to change')
