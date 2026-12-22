"""What the text recipes compare: known content against what put.gd gave back. No desktop needed.

The fixed pictures and their transcripts are published in putgd/put.gd-evidence at the commit in
RECORDS. A commit's files can't change, so its name is the integrity check.
"""
from collections import Counter
import difflib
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
CLEARLY = .05     # The share of a page's pieces from which one reading is clearly worse than another of the same ones.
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


# What is left of text_target.INVISIBLE and INVISIBLE_CODE when every character nobody can see is gone.
VISIBLE_PART = 'prefix evil suffix stays\ncode in the picture'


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


ALIKE = str.maketrans('O', '0')      # Only this one letter is forgiven, and only about lost pieces: numbers_with_o counts it (#3098).


def two_columns(words, truth, alike=None):
    """Each column's lines whole, the left column before the right one.

    This is about lines lost, doubled or in the wrong column. A letter O read for a zero is a matter of accuracy, which has a
    check and a limit of its own: such lines are only collected in ALIKE."""
    lines, order = {}, []
    for word in words or []:
        x, y, _, h = word['rect']
        key = ('LEFT' if x < 600 else 'RIGHT', round((y + h / 2 - 29) / 400))
        if key not in lines:
            order.append(key[0])
        lines.setdefault(key, []).append((x, word['text']))
    wrong = []
    for t in truth:
        read = ' '.join(w for _, w in sorted(lines.get((t['column'], t['row']), [])))
        if read.translate(ALIKE) != t['text'].translate(ALIKE):
            wrong.append(t['row'])
        elif read != t['text'] and alike is not None:
            alike.append(read)
    if wrong:
        return '%d of %d lines differ' % (len(wrong), len(truth))
    return None if order == sorted(order) else 'the columns are mixed'


def numbers_with_o(text):
    """Every number in TEXT that was read with the letter O for a zero, one of only zeros too. The page has no such words."""
    return [w for w in re.findall(r'\w+', text) if re.fullmatch('[0-9O]{2,}', w) and 'O' in w]


def every_piece(text, words):
    """How much of a page of many short pieces TEXT has. WORDS: the page's own pieces, each with its box.

    right: the numbers of the pieces read once, letter for letter; an O read for a zero counts as right, as in two_columns.
    alike: how many of those have such an O. misread: (piece, what stands there instead), for a few wrong letters.
    gone, twice: groups of neighbours that left no trace, or that came out twice. Single ones are in the share read right.
    """
    pieces = [w['text'].translate(ALIKE) for w in words]
    plain, counts = text.translate(ALIKE), []
    for piece in pieces:
        counts.append(plain.count(piece))
        plain = plain.replace(piece, '\n')
    right = {n for n, count in enumerate(counts) if count == 1}
    # What is left over, cut into parts as long as a piece, for the engine may run neighbours together.
    long, rest = sum(map(len, pieces)) / len(pieces), []
    for line in filter(None, map(str.strip, plain.splitlines())):
        parts = max(1, round(len(line) / long))
        rest += [line[len(line) * n // parts:len(line) * (n + 1) // parts].strip() for n in range(parts)]
    # A misread number can be another piece's: that one is there twice, and the second one is what became of the lost one.
    again = [n for n, count in enumerate(counts) for _ in range(count - 1)]
    rest = [(line, None) for line in rest] + [(pieces[n], n) for n in again]
    lost = [n for n, count in enumerate(counts) if not count]
    became, used = {}, set()
    if len(lost) * len(rest) <= 200_000:    # beyond that nobody has to ask what became of each one
        like = sorted(((difflib.SequenceMatcher(None, pieces[n], line, False).ratio(), n, at) for n in lost for at, (line, _) in enumerate(rest)), reverse=True)
        for ratio, n, at in like:
            if ratio < .7:
                break
            if n not in became and at not in used:
                became[n] = rest[at][0]
                used.add(at)
    return {'right': right, 'alike': sum(text.count(words[n]['text']) != 1 for n in right),
            'misread': [(words[n]['text'], became[n]) for n in sorted(became)],
            'gone': neighbours(words, [n for n in lost if n not in became]),
            'twice': neighbours(words, [n for at, (_, n) in enumerate(rest) if n is not None and at not in used])}


def patches(words):
    """Three parts of such a page that are pictures of an ordinary size: (box, the numbers of the pieces in it)."""
    across, down = (sorted({w['box'][side] for w in words}) for side in (0, 1))
    parts = []
    for x, y in ((0, 0), (len(across) // 2 - 2, len(down) // 2 - 25), (len(across) - 4, len(down) - 50)):
        inside = [n for n, w in enumerate(words) if w['box'][0] in across[x:x + 4] and w['box'][1] in down[y:y + 50]]
        boxes = [words[n]['box'] for n in inside]
        parts.append(([min(b[0] for b in boxes) - 6, min(b[1] for b in boxes) - 6, max(b[2] for b in boxes) + 6, max(b[3] for b in boxes) + 6], inside))
    return parts


def neighbours(words, some, least=3):
    """The groups of at least LEAST pieces out of SOME that stand beside or below each other on the page."""
    across, down = (sorted({w['box'][side] for w in words}) for side in (0, 1))
    where = {(across.index(words[n]['box'][0]), down.index(words[n]['box'][1])): n for n in some}
    groups = []
    while where:
        group, edge = [], [next(iter(where))]
        while edge:
            x, y = edge.pop()
            if (x, y) in where:
                group.append(where.pop((x, y)))
                edge += [(x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)]
        if len(group) >= least:
            groups.append(sorted(group))
    return groups


def blackened(saved, marks):
    """Marks whose pixels in the saved copy are not all solid black."""
    left = []
    for mark in marks:
        x, y, w, h = mark['rect']
        box = (max(0, int(x + .999)), max(0, int(y + .999)), min(saved.width, int(x + w)), min(saved.height, int(y + h)))
        if box[0] < box[2] and box[1] < box[3] and saved.crop(box).getextrema() != ((0, 0),) * 3:
            left.append(mark['kind'])
    return left


def without_dashes(original, item):
    """The item's box without the dashes round "BEGIN PRIVATE KEY": they are the same on every key and give nothing away.

    From each end that the item's text begins or ends with dashes, columns go as long as all their ink is in the rows of the
    outermost dash. The first column with ink above or below, which every letter has, and all behind it stay.
    """
    x0, y0, x1, y1 = item['box']
    text, ground = ''.join(map(chr, item.get('text_codepoints', ()))), original.getpixel((0, 0))
    ink = lambda x: {y for y in range(y0, y1 + 1) if max(abs(p - g) for p, g in zip(original.getpixel((x, y)), ground)) > 48}

    def end(columns):
        dash = set()
        for x in columns:
            rows = ink(x)
            dash = dash or rows
            if rows - dash:
                return x
        raise ValueError('nothing but dashes')
    if text.startswith('-----'):
        x0 = end(range(x0, x1 + 1))
    if text.endswith('-----'):
        x1 = end(range(x1, x0 - 1, -1))
    return x0, y0, x1, y1


def visible(saved, original, items):
    """Items with any of their original pixels left in the saved copy.

    BOX is the item's place in the picture. Pixels of the page's own background give nothing away,
    so an item counts as covered when no letter pixel inside its box survives.
    """
    left = []
    for item in items:
        x0, y0, x1, y1 = without_dashes(original, item)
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
