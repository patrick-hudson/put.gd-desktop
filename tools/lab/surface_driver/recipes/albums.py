"""The sensitive text panel and albums on a real desktop, checked in what the server received.

Uploads go to the lab's own S3 server on this machine. The album is read from its uploaded bytes by the
published format (fixtures/album_truth.py), so put.gd's record of what it shared is never the proof.
"""
from __future__ import annotations

import base64
import contextlib
import hashlib
import io
import json
import random
import re
import shlex
import time
from collections import Counter
from pathlib import Path

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, Stopped, beside_the_failure, recipe
from tools.lab.surface_driver.fixtures import album_truth, text_pages
from tools.lab.surface_driver.fixtures.base import on_physical_desktop
from tools.lab.surface_driver.recipes import history, in_turn, outcomes, settings
from tools.lab.surface_driver.recipes import text

WINDOWS = {'sensitive': r'^(Sensitive text found|Check before)\b', 'album': r'^Album\b', 'tooLarge': r'^Too large to edit\b',
           'backdropFile': '^Choose a backdrop picture'}
CHECK = {'enabled': True, 'kinds': {'email': 'warn', 'phone': 'warn'}}
OFF = {'enabled': False, 'kinds': {'email': 'warn', 'phone': 'warn'}}
DRAG_CRASH = 2931
MARK = 40      # A redaction mark is solid and darker than this everywhere.


# ------------------------------------------------------------------ the shared part

def server(ctx, scope, *actions):
    """The local S3 server as the destination of ACTIONS and of albums."""
    value = ctx.fixture('loopback-s3')
    scope.patch({'actions': {a: {'destination': 'upload', 'profileId': value.profile_id} for a in actions}} if actions else {})
    ctx.profile['scroll_into_view'] = True      # A longer album has rows out of sight.
    ctx.profile['windows'] = {**ctx.profile.get('windows', {}), **{role: {'title': title} for role, title in WINDOWS.items()}}
    return value


def link_of(row):
    """The address of what ROW uploaded. History never tells the key of an encrypted link: see copied_link."""
    return (row.get('receipt') or {}).get('directUrl') or ''


def copied_link(ctx, scope, row):
    """The whole link of ROW with its key, as put.gd's own Copy link gives it to another application."""
    before = text.sentinel(scope)
    ctx.call('history.copyLink', {'id': row['id']})
    link = ctx.wait(lambda: (c if (c := text.clipboard(scope)) not in (None, before) else None), 'the link of the album on the clipboard').decode()
    ctx.expect(link == ctx.call('history.detail', {'id': row['id']})['link'], 'the link copied is the whole link of this album in History')
    return link


def download(ctx, scope, link):
    """The bytes a visitor gets. They never enter the command evidence."""
    got = text.on_target(ctx, scope, 'download', url=link.partition('#')[0], timeout=60)
    ctx.expect(got['status'] == 200, 'the link opens on the server')
    return base64.b64decode(got['data'])


def asked_to_keep(ctx, scope, service):
    """The files the server has been sent so far."""
    got = text.on_target(ctx, scope, 'download', url=service.endpoint + '/__events', timeout=60)
    return [e for e in json.loads(base64.b64decode(got['data'])) if e['method'] in ('PUT', 'POST')]


def writes(ctx, scope, service):
    return len(asked_to_keep(ctx, scope, service))


def newest(ctx, **only):
    return next(iter(ctx.call('history.list', {'limit': 1, **only}).get('records', [])), None)


def album_row(ctx):
    return ctx.wait(lambda: newest(ctx, mime='application/vnd.putgd.page'), 'the album in History', timeout=15)


def uploaded(ctx, previous):
    """The next finished History row after PREVIOUS (an ID or None)."""
    def done():
        row = newest(ctx)
        return row if row and row['id'] != previous and link_of(row) else None
    return ctx.wait(done, 'the upload to finish with a link', timeout=45)


def appears(ctx, role, what, timeout=45):
    ctx.wait(lambda: ctx.windows({'title': WINDOWS[role]}), what, timeout=timeout, interval=.3)


def gone(ctx, role, what):
    ctx.wait(lambda: not ctx.windows({'title': WINDOWS[role]}), what, timeout=15)


# ------------------------------------------------------------------ the sensitive text panel

def private_lines():
    """An ordinary line, a made-up address alone on its line, an ordinary line."""
    first, last = text.fresh_lines(2)
    while 'Q' in first:     # The only capital that reaches below its line, into the edge of what covers the next one: #3101.
        first, = text.fresh_lines(1)
    pick = random.SystemRandom()
    return [first, '%s.%s%d@%s' % (pick.choice(('jane', 'omar', 'lena')), pick.choice(('doe', 'roe')), pick.randrange(10, 99),
                                   'mail.example.net'), last]


def _turn_check_off(ctx):
    """Red: the check is off, so nothing asks and the address goes up as it is."""
    ctx.text.scope.patch({'preferences': {'sensitiveTextCheck': OFF}})


def capture(ctx, scope, page, lines):
    """Drag a region around LINES with the hotkey; (what was on screen inside the drag, the page's place)."""
    rect = page.show(lines=lines, font='Sans 24')
    text.click_page(ctx, page, rect)
    x, y, w, h = rect
    ctx.hover(x + w // 2, max(4, y - 4 * text.EDGE))
    shown = ctx.target.capture_image(0).convert('RGB').crop((x - text.EDGE, y - text.EDGE, x + w + text.EDGE, y + h + text.EDGE))
    ctx.keys(text.CHORD)
    text.select(ctx, rect)
    return shown, rect


def _ink(image, band):
    """The box of everything dark in BAND of IMAGE."""
    part = image.crop(band).convert('L').point(lambda v: 255 if v < 128 else 0)
    box = part.getbbox()
    return None if box is None else (band[0] + box[0], band[1] + box[1], band[0] + box[2], band[1] + box[3])


def bands(size, lines):
    height = (size[1] - 2 * text.EDGE) / lines
    return [(0, round(text.EDGE + i * height), size[0], round(text.EDGE + (i + 1) * height)) for i in range(lines)]


def apart(lines):
    """LINES with an empty one between each two: a cover reaches a little into the lines next to it (#3101), and there it finds nothing."""
    return [shown for line in lines for shown in (line, '')][:-1]


def judged(original, saved, lines=3, private=1):
    """What is wrong with SAVED: every pixel of the private line must be covered and every other line untouched."""
    if saved.size != original.size:
        return ['the uploaded picture has another size']
    wrong = []
    for index, band in enumerate(bands(original.size, lines)):
        ink = _ink(original, band)
        if index == private:
            if max(high for _, high in saved.crop(ink).getextrema()) > MARK:
                wrong.append('the address is not fully covered')
        elif saved.crop(ink).tobytes() != original.crop(ink).tobytes():
            wrong.append('line %d changed' % (index + 1))
    return wrong


def panel(ctx, scope, page, service, name):
    """One capture up to its waiting panel, with nothing sent to the server yet."""
    before, previous = writes(ctx, scope, service), (newest(ctx) or {}).get('id')
    shown, _ = capture(ctx, scope, page, private_lines())
    appears(ctx, 'sensitive', 'the sensitive text panel before uploading')
    ctx.frame(name + '-panel')
    ctx.expect(writes(ctx, scope, service) == before, 'nothing is sent to the server while the panel waits')
    return shown, previous, before


def _panel_lane(ctx, scope):
    service = server(ctx, scope, 'region')
    text.bind(ctx, scope, 'region', text.CHORD)
    page = ctx.fixture('proof-page')
    page.up()
    ctx.break_here()
    return service, page


def _earlier(ctx, scope, page, service, answer):
    """The picture on the server from one capture before the first test, answered with ANSWER. A failure run gives it to the tests."""
    if not ctx.red:
        return None
    _, previous, _ = panel(ctx, scope, page, service, 'earlier')
    ctx.click('text:' + answer, window='sensitive')
    return text.pixels(download(ctx, scope, link_of(uploaded(ctx, previous))))


def _send_it_open(ctx):
    """Red: first the picture goes up without its covers, then the check is off, so nothing asks at all."""
    ctx.text.open = True


@recipe('region.to-sensitive-prompt', 'sensitive.redact', desktop_drawn=True, timeout=420, red=_send_it_open)
def redact_and_upload(ctx):
    """Redact and upload, with the button and with Return: the server gets the picture with the address covered."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        ctx.text.open = False
        service, page = _panel_lane(ctx, scope)
        asked, wrong, more, proofs = [], [], [], text.Proofs(ctx)
        words = 'the picture on the server hides the address and nothing else'
        older = _earlier(ctx, scope, page, service, 'Redact and upload')
        for way in ('button', 'Return'):
            if ctx.text.open and way == 'Return':
                _turn_check_off(ctx)
            try:
                shown, previous, before = panel(ctx, scope, page, service, way)
            except RecipeFailed as error:
                if way == 'button':     # its check is still on
                    text.not_broken(ctx, error)
                asked.append('%s: %s' % (way, error))
                continue
            if way == 'button':
                ctx.click('text:' + ('Upload anyway' if ctx.text.open else 'Redact and upload'), window='sensitive')
            else:
                ctx.focus('sensitive')
                ctx.keys('Return')
            got = text.pixels(download(ctx, scope, link_of(uploaded(ctx, previous))))
            text.keep_picture(ctx, way + '-on-the-server.png', got)
            wrong += [way + ': ' + w for w in judged(shown, got)]
            if ctx.text.open:       # as if the uncovered picture had gone up as well
                text.on_target(ctx, scope, 'replace', url=service.endpoint + '/surface-fixture/uncovered.png', data='', timeout=60)
            sent = asked_to_keep(ctx, scope, service)[before:]
            text.keep(ctx, way + '-sent.json', json.dumps([{k: e[k] for k in ('method', 'bytes')} for e in sent], indent=1).encode())
            if len(sent) != 1:
                more.append('%s: %d files were sent' % (way, len(sent)))
            proofs.refuses(older, lambda picture: judged(shown, picture), 'sensitive.redact')
        proofs.nothing(asked, 'region.to-sensitive-prompt', 'the panel comes up, and nothing is sent before it is answered', 'button-panel')
        proofs.nothing(wrong, 'sensitive.redact', words, 'compared/button-on-the-server.png')
        proofs.nothing(more, 'sensitive.redact', 'the server gets that picture and no other', 'compared/button-sent.json')
        proofs.end()
        ctx.note('by the button and by Return: the address is covered in the bytes on the server, the other lines are as they were')


def _answer_otherwise(ctx):
    """Red: each question gets another answer, and a saved report is thrown away again at once."""
    ctx.text.other = True


@recipe('sensitive.upload', 'sensitive.cancel', desktop_drawn=True, timeout=420, red=_answer_otherwise)
def upload_or_cancel(ctx):
    """Upload anyway sends the picture as it was; Cancel and Esc send nothing."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        ctx.text.other = False
        service, page = _panel_lane(ctx, scope)
        proofs, other, sent, counts, words = text.Proofs(ctx), ctx.text.other, [], [], 'the server has exactly what was on screen'
        older = _earlier(ctx, scope, page, service, 'Upload anyway')
        shown, previous, _ = panel(ctx, scope, page, service, 'upload')
        ctx.click('text:' + ('Redact and upload' if other else 'Upload anyway'), window='sensitive')
        row = uploaded(ctx, previous)
        got = text.pixels(download(ctx, scope, link_of(row)))
        text.keep_picture(ctx, 'on-the-server.png', got)
        test = lambda picture: [] if picture.size == shown.size and picture.tobytes() == shown.tobytes() else ['it is another picture']
        proofs.nothing(test(got), 'sensitive.upload', words, 'compared/on-the-server.png')
        proofs.refuses(older, test, 'sensitive.upload')
        for way in ('button', 'Esc'):
            _, _, before = panel(ctx, scope, page, service, 'cancel-' + way)
            operation = history._recent(ctx)[0]['id']
            if way == 'button' or other:
                ctx.click('text:' + ('Upload anyway' if other else 'Cancel'), window='sensitive')
            else:
                ctx.focus('sensitive')
                ctx.keys('Esc')
            gone(ctx, 'sensitive', 'the panel to close')
            history._settle(ctx, operation)
            after = writes(ctx, scope, service)
            counts.append('%s: the server had been sent %d files before, %d after\n' % (way, before, after))
            if after != before:
                sent.append(way)
        text.keep(ctx, 'after-cancel.txt', ''.join(counts).encode())
        proofs.nothing(sent, 'sensitive.cancel', 'nothing is sent to the server after Cancel or Esc', 'compared/after-cancel.txt')
        proofs.end()


@recipe('sensitive.edit', 'sensitive.false-alarm', 'editor.false-alarm', desktop_drawn=True, timeout=480, red=_answer_otherwise)
def edit_and_false_alarm(ctx):
    """Not sensitive saves a report and keeps waiting; Open in editor shows the suggestions, and Done uploads them covered."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        ctx.text.other = False
        service, page = _panel_lane(ctx, scope)
        proofs, other = text.Proofs(ctx), ctx.text.other

        def reported(name, where, words):
            """One more report, saved from WHERE. A red run throws it away before the look."""
            reports = lambda: [r for r in ctx.call('diagnostics.falseAlarms')['reports'] if r['reportedFrom'] == where]
            if other:
                ctx.wait(reports, 'the report that is thrown away', timeout=30)
                ctx.call('logs.clear')
            file = 'report-from-the-' + where + '.txt'
            with proofs.block(name, words, 'compared/' + file):
                try:
                    ctx.wait(lambda: [r['found'].get('email') for r in reports()] == [1], words, timeout=3 if other else 30)
                finally:
                    there = reports()
                    text.keep(ctx, file, ('%d reports from the %s; addresses found: %s\n' % (len(there), where, [r['found'].get('email', 0) for r in there])).encode())
        _, _, before = panel(ctx, scope, page, service, 'false-alarm')
        ctx.click('text:Not sensitive', window='sensitive')
        ctx.wait(lambda: ctx.call('diagnostics.falseAlarms')['reports'], 'a report', timeout=30)
        ctx.frame('report-saved')
        reported('sensitive.false-alarm', 'prompt', 'put.gd has a report from the panel, with what was found')
        if other:       # The panel is closed, as if the answer had ended the question.
            ctx.click('text:Cancel', window='sensitive')
            gone(ctx, 'sensitive', 'the panel to close')
        ctx.frame('still-asking')
        words = 'the panel stays open after Not sensitive, and nothing is sent'
        still, after = bool(ctx.windows({'title': WINDOWS['sensitive']})), writes(ctx, scope, service)
        text.keep(ctx, 'still-asking.txt', ('the panel is %s; the server had been sent %d files before, %d after\n' % ('open' if still else 'closed', before, after)).encode())
        proofs.nothing([] if still and after == before else ['it went on'], 'sensitive.false-alarm', words, 'compared/still-asking.txt')
        if not other:
            ctx.click('text:Cancel', window='sensitive')
            gone(ctx, 'sensitive', 'the panel to close')

        older = _earlier(ctx, scope, page, service, 'Redact and upload')
        shown, previous, before = panel(ctx, scope, page, service, 'edit')
        ctx.click('text:Open in editor', window='sensitive')
        ctx.wait(lambda: ctx.windows({'title': '^Edit '}), 'the editor to open', timeout=30)
        inspect = lambda identity: json.loads(ctx.cli('editor.inspect', json.dumps({'id': identity}))['stdout'])

        def editing():
            for operation in ctx.call('operation.recent')['operations'][:2]:
                if inspect(operation['id']).get('ok'):
                    return operation['id']
        identity = ctx.wait(editing, 'the picture in the editor', timeout=30)
        ctx.view('editor.view', {'id': identity, 'action': 'inspect'})
        ctx.frame('editor-with-suggestions')
        ctx.click('text:Not sensitive', window='editor')
        reported('editor.false-alarm', 'editor', 'put.gd has a report from the editor, with what was found')
        ctx.expect(writes(ctx, scope, service) == before, 'nothing is sent while the editor is open')
        if other:       # The covers that came with the picture are taken away again.
            ctx.call('editor.apply', {'id': identity, 'commands': [{'op': 'remove', 'shapeId': s['id']} for s in inspect(identity)['result']['shapes']]})
        ctx.focus('editor')
        ctx.keys('Ctrl+Return')
        got = text.pixels(download(ctx, scope, link_of(uploaded(ctx, previous))))
        text.keep_picture(ctx, 'edited-on-the-server.png', got)
        words = 'the picture uploaded from the editor hides the address and nothing else'
        proofs.nothing(judged(shown, got), 'sensitive.edit', words, 'compared/edited-on-the-server.png')
        proofs.refuses(older, lambda picture: judged(shown, picture), 'sensitive.edit')
        proofs.end()


PAGE_SIZES = ((2200, 1400), (1920, 1080))


def left_name(engine, page, number):
    """A kept picture's name says which page it is from, but not by the page's whole file name: links hold that, so the driver takes it for a secret."""
    return '%s-%s-%d.png' % (engine, Path(page).stem.replace('-', '_'), number)


def _checked_upload(ctx, scope, service, page, items, name):
    """Upload PAGE with the check on, answering the panel with Redact and upload: (whether it asked, the ITEMS still readable on the server).

    An item left after that answer is kept as a picture named after NAME, the text engine.
    """
    operation = text.begin(ctx, 'upload.files', {'paths': [page], 'profileId': service.profile_id, 'sensitiveText': 'prompt'})['operationId']

    def checked():
        if ctx.windows({'title': WINDOWS['sensitive']}):
            return 'asked'
        state = ctx.call('operation.inspect', {'id': operation})
        return state if state['state'] in ('completed', 'failed', 'cancelled') else None
    state = ctx.wait(checked, 'the check of one page to finish', timeout=60)
    asked = state == 'asked'
    if asked:
        ctx.click('text:Redact and upload', window='sensitive')
        state = history._settle(ctx, operation)
        gone(ctx, 'sensitive', 'the panel to close')
    ctx.expect(state['state'] == 'completed', 'the page is uploaded')
    row = next(r for r in ctx.call('history.list', {'limit': 5})['records'] if r.get('operationId') == operation)
    saved, original = text.pixels(download(ctx, scope, link_of(row))), text.pixels(text.read_file(ctx, page))
    if not (ctx.out / 'compared' / (name + '-first-on-the-server.png')).exists():
        text.keep_picture(ctx, name + '-first-on-the-server.png', saved)
    left = text.truth.visible(saved, original, items)
    if asked:
        for n, item in enumerate(left):
            text.keep_picture(ctx, left_name(name, page, n), text.before_and_after(original, saved, item['box']))
    return asked, left


@recipe('sensitive.redact', timeout=2400, red=_turn_check_off)
def known_pages(ctx):
    """The published pages of made-up private text, whole and cut to 1920x1080: the check asks, and Redact and upload leaves nothing.

    An item counts as covered when no letter pixel inside its published box survives in the bytes on the server.
    """
    kinds = {'enabled': True, 'kinds': {kind: 'warn' for kind in text.KINDS}}
    with text.lane(ctx, sensitiveTextCheck=kinds) as scope:
        service = server(ctx, scope)
        names, known, path = text.private_pages(ctx, scope, lambda name: name.startswith('redact-'))
        ctx.break_here()
        wrong = []
        for engine in text.ENGINES:
            text.use_engine(ctx, scope, engine)
            for size in PAGE_SIZES:
                covered, present, asked = Counter(), Counter(), 0
                for name in names:
                    page = '%s/page-%dx%d-%s.png' % (scope.root, *size, name)
                    scope.python('from PIL import Image\nImage.open(%r).convert("RGB").crop((0,0,%d,%d)).save(%r)' % (path(name), *size, page))
                    was_asked, left = _checked_upload(ctx, scope, service, page, known[name], engine)
                    asked += was_asked
                    present.update(w['category'] for w in known[name])
                    covered.update(w['category'] for w in known[name])
                    covered.subtract(item['kind'] for item in left)
                    if left:
                        wrong.append('%s %dx%d %s: still readable: %s' % (
                            engine, *size, name, ', '.join('%s (%d px)' % (i['kind'], i['pixels']) for i in left)))
                where = '%s %dx%d' % (engine, *size)
                ctx.note('%s: asked on %d of %d pages; %d of %d private items covered (%s)' % (
                    where, asked, len(names), covered.total(), present.total(),
                    ', '.join('%s %d/%d' % (kind, covered[kind], present[kind]) for kind in sorted(present))))
        text.one_proof(ctx, wrong, 'sensitive.redact', 'Redact and upload leaves nothing private in the picture on the server',
                       'compared/paddle-first-on-the-server.png', issue=text.known_gap(wrong))


@recipe('capture.sensitive-check', timeout=2400, red=_turn_check_off)
def one_private_item(ctx):
    """Pages of ordinary text with one private item each (fixtures/text_pages.py): none goes up without a question or readable."""
    kinds = {'enabled': True, 'kinds': {kind: 'warn' for kind in text.KINDS}}
    with text.lane(ctx, sensitiveTextCheck=kinds) as scope:
        service = server(ctx, scope)
        maker, folder = scope.root + '/text_pages.py', scope.root + '/pages'
        scope.write(maker, (Path(text_pages.__file__)).read_bytes())
        if ctx.shell('python3 -I %s %s' % (shlex.quote(maker), shlex.quote(folder)), timeout=120)['returncode']:
            ctx.blocked('the pages could not be made on this machine')
        made = text.document(ctx, folder + '/pages.json')
        ctx.note('%d pages, seed %d, %s' % (len(made['pages']), made['seed'], made['font']))
        ctx.break_here()
        wrong = []
        for engine in text.ENGINES:
            text.use_engine(ctx, scope, engine)
            ends = {}
            for page in made['pages']:
                item = [dict(category=page['kind'], box=page['box'])]
                asked, left = _checked_upload(ctx, scope, service, folder + '/' + page['name'] + '.png', item, engine)
                end = 'not asked' if not asked else 'asked but still readable' if left else 'asked and covered'
                if not asked and not left:
                    raise RecipeFailed('a page went up changed without a question: ' + page['name'])
                ends.setdefault('%dx%d' % tuple(page['size']), Counter())[end] += 1
                if end != 'asked and covered':
                    wrong.append('%s, %s %d px %s %dx%d: %s, still readable' % (
                        engine, page['kind'], page['pixels'], 'dark' if page['dark'] else 'light', *page['size'], end))
            for size, count in ends.items():
                ctx.note('%s %s: %s' % (engine, size, ', '.join('%s %d of %d' % (end, count[end], count.total())
                                        for end in ('asked and covered', 'asked but still readable', 'not asked'))))
        text.one_proof(ctx, wrong, 'capture.sensitive-check', 'every page with a private item is asked about and covered',
                       'compared/paddle-first-on-the-server.png', issue=text.known_gap(wrong))


# ------------------------------------------------------------------ albums

def picture(number):
    """A picture no other run has, with its number big enough to see in a frame."""
    from PIL import Image, ImageDraw
    pick = random.SystemRandom()
    image = Image.new('RGB', (240, 150), tuple(pick.randrange(90, 230) for _ in range(3)))
    draw = ImageDraw.Draw(image)
    for i in range(number):
        draw.rectangle((16 + 40 * i, 40, 44 + 40 * i, 110), fill=(20, 20, 30))
    for _ in range(24):
        draw.point((pick.randrange(240), pick.randrange(20)), fill=(255, 255, 255))
    out = io.BytesIO()
    image.save(out, 'PNG')
    return out.getvalue()


def files(ctx, scope, count, first=1):
    made = []
    for number in range(first, first + count):
        data, path = picture(number), scope.root + '/album/p%d.png' % number
        scope.write(path, data)
        # The name ends up in the link. From eight letters on the audit would take it for a part of the secret wherever it is written.
        made.append(dict(path=path, name='p%d.png' % number, sha256=hashlib.sha256(data).hexdigest(), caption=''))
    return made


def in_history(ctx, items, service, encrypt=False):
    """Upload each picture on its own, so History has one row each, oldest first."""
    for item in items:
        params = {'paths': [item['path']], 'profileId': service.profile_id}
        if encrypt:
            params['encrypt'] = {'enabled': True}
        reply = text.begin(ctx, 'upload.files', params)
        operation = reply.get('operationId') or reply['operations'][0]['operationId']
        state = history._settle(ctx, operation)
        ctx.expect(state['state'] == 'completed', 'the album picture ' + item['name'] + ' uploaded')
        item['id'] = next(r['id'] for r in ctx.call('history.list', {'limit': 50})['records'] if r.get('operationId') == operation)
    return items


def tested(ctx, service):
    """Albums need a destination that passed Test upload and link."""
    revision = ctx.call('settings.get')['metadata']['observedRevision']
    job = ctx.call('setup.testDestination', {'profileId': service.profile_id, 'expectedRevision': revision})['setupId']
    done = ctx.wait(lambda: (s if (s := ctx.call('setup.inspect', {'id': job}))['state'] != 'running' else None),
                    'Test upload and link to finish', timeout=60)
    ctx.expect(done['state'] == 'completed' and (done['result'].get('encrypt') or {}).get('state') == 'passed',
               'Test upload and link passes for albums')


def composer(ctx, action='inspect', **fields):
    return ctx.call('ui.page', {'action': action, **fields})


def open_album(ctx):
    composer(ctx, 'open')
    appears(ctx, 'album', 'the album window')


def enter(ctx, name, words):
    ctx.click('text:' + name, window='album')
    ctx.keys('Ctrl+A')
    ctx.type_text(words)


def file_names(ctx, scope, words):
    """Paste into the file dialog's name field; typing a long path takes minutes on a slow desktop."""
    text.sentinel(scope, words.encode())
    # The album's own fields lie under the dialog, so the field is asked for by its name.
    history._click_window_node(ctx, 'putgdFileDialog', {'name': 'File name:', 'role': 'text'})
    ctx.keys('Ctrl+A', 'Ctrl+V')


def draft_now(ctx):
    """The unfinished album. put.gd leaves out the title and the rows when there are none."""
    return {'title': '', 'rows': [], **ctx.call('page.draft', {'action': 'get'})['draft']}


def saved_draft(ctx, wanted, what, timeout=15, read=draft_now):
    """The saved album, once WANTED(draft) holds."""
    return ctx.wait(lambda: (d if wanted(d := read(ctx)) else None), what, timeout=timeout)


def names(draft):
    return [r['name'] for r in draft['rows']]


def captions(draft):
    return [(r['name'], r.get('caption', '')) for r in draft['rows']]


def change_draft(ctx, change):
    now = ctx.call('page.draft', {'action': 'get'})
    change(now['draft'])
    ctx.call('page.draft', {'action': 'set', 'draft': now['draft'], 'revision': now['revision']})


def share(ctx, scope):
    """Share album, then the link another application would paste."""
    before = text.sentinel(scope)
    ctx.click('text:Share album', window='album')
    link = ctx.wait(lambda: (c if (c := text.clipboard(scope)) not in (None, before) else None), 'the album link on the clipboard', timeout=45)
    return link.decode()


def described(page):
    return '\n'.join(['Title: ' + page['title'], 'Encrypted: ' + ('yes' if page['encrypted'] else 'no')]
                     + ['%d. %s | %s | %s' % (n, i['name'], i['caption'], i['sha256']) for n, i in enumerate(page['items'], 1)]).encode()


def shared(ctx, scope, link, passphrase=None):
    """The album behind LINK as a visitor gets it, also kept beside the run's frames."""
    try:
        page = album_truth.read(download(ctx, scope, link), album_truth.key_of(link), passphrase)
    except album_truth.NotAnAlbum as error:
        ctx.expect(False, 'the shared link opens as an album: ' + str(error))
    number = len(list((ctx.out / 'compared').glob('*.txt'))) + 1
    text.keep(ctx, 'album-%d.txt' % number, described(page))
    for n, item in enumerate(page['items'], 1):
        try:
            text.keep_picture(ctx, 'album-%d-item-%d.png' % (number, n), text.pixels(item['data']))
        except (OSError, SyntaxError, ValueError):
            pass       # The file one byte was changed in, in a red run, may not open as a picture.
    return page


def select_all(ctx, count):
    history._open(ctx)
    history._focus_items(ctx)      # Home alone does not select a first row that has the focus already.
    ctx.keys('End', 'Home', *('Shift+Down',) * (count - 1))
    ctx.wait(lambda: history._state(ctx)['selectedRows'] == count, 'the pictures are selected in History')


def says(ctx, words, window='history', pid=None):
    """WORDS anywhere in put.gd's WINDOW, as the name or the text of what is shown. With PID no other process is asked."""
    shown = dict(owned=True, visible=True, showing=True, pid=pid or ctx.geometry(window)['pid'])
    return ctx.accessible(dict(shown, name='*' + words + '*')) or ctx.accessible(dict(shown, text='*' + words + '*'))


def lose_copies(ctx, scope, item):
    """Both copies of a History item are gone: the one kept for the person and put.gd's own."""
    kept = ctx.call('history.detail', {'id': item['id']})
    scope.python('from pathlib import Path\nroot=Path(' + repr(ctx.target.root) + ')\n'
                 'own=[f for d in root.rglob("artifacts/"+' + repr(kept['operationId']) + ') for f in d.rglob("*") if f.is_file()]\n'
                 'assert own\nfor f in [Path(' + repr(kept['local']['path']) + ')]+own:f.unlink()')


def throw_away(ctx):
    """Empty the unfinished album, and close its window."""
    if ctx.windows({'title': WINDOWS['album']}):
        composer(ctx, 'close')
        gone(ctx, 'album', 'the album window to close')
    ctx.call('page.draft', {'action': 'discard', 'revision': ctx.call('page.draft', {'action': 'get'})['revision']})


def unreadable(ctx, scope, link, words):
    """Which of WORDS whoever has the server's files but not the link can read."""
    html = download(ctx, scope, link)
    opened = b''.join(base64.b64decode(m, validate=False) for _, m in album_truth.ELEMENT.findall(html))
    return [w for w in words if w.encode() in html or w.encode() in opened]


def terminal(ctx, *words):
    """A putgd-cli command as typed in a terminal. Returns its answer."""
    ran = ctx.shell('putgd-cli ' + shlex.join(words), timeout=60)
    ctx.expect(ran['returncode'] == 0, 'putgd-cli ' + ' '.join(words[:2]) + ' is accepted' + ''.join(
        ': ' + code for code in re.findall(r'"code":\s*"(\w+)"', ran['stdout'] + ran['stderr'])[:1]))
    return json.loads(ran['stdout'])['result']


def album_button(ctx):
    """Make an album in the details beside the list. The command at the top of the window has the same name."""
    box = ctx.geometry('history')
    return {'name': 'Make an album', 'role': 'push button', 'within': [box['x'], box['y'] + 80, box['width'], box['height'] - 80]}


def _undo_each_step(ctx):
    """Red: whatever a step did to the unfinished album is taken back at once, as if put.gd had ignored that step."""
    ctx.text.undo = True


def put(ctx, draft):
    """The unfinished album is DRAFT, and its window shows that too."""
    change_draft(ctx, lambda now: (now.clear(), now.update(draft)))
    if ctx.windows({'title': WINDOWS['album']}):
        ctx.wait(lambda: names(composer(ctx)) == names(draft), 'the window to show the album as it was')


def left_out(ctx, wrong, what, look):
    """In a red run WHAT is undone or left out now, and LOOK has to notice."""
    try:
        look()
    except RecipeFailed:
        wrong.append(what)
    else:
        ctx.blocked('the check says yes without: ' + what)


def looked(ctx, what, album):
    """What was in the ALBUM after WHAT, for a file a person can read: in a failure run what the look got that has to notice."""
    rows = album.get('rows') or []
    ctx.text.looked = [*getattr(ctx.text, 'looked', ()), '%s: %d picture%s, %s title, %s caption' % (
        what, len(rows), '' if len(rows) == 1 else 's', 'a' if album.get('title') else 'no', 'a' if any(r.get('caption') for r in rows) else 'no')]


def step(ctx, wrong, what, act, wanted, read=draft_now):
    """One thing a person does to the album, then the saved album must be as WANTED(draft) says. If it isn't, WHAT is wrong.

    In a red run the step is taken back before the look, so each step has to be missed on its own; then it is done for good."""
    before = read(ctx)
    act()
    try:
        saved_draft(ctx, wanted, what, timeout=10, read=read)
    except RecipeFailed as error:
        if getattr(ctx.text, 'undo', False) and not getattr(ctx.text, 'other', False):      # with OTHER it was another album to begin with
            text.not_broken(ctx, error)
        wrong.append(what)
        looked(ctx, what, read(ctx))
        return
    if not getattr(ctx.text, 'undo', False):
        looked(ctx, what, read(ctx))
    else:
        after = read(ctx)
        put(ctx, before)
        looked(ctx, what, read(ctx))
        left_out(ctx, wrong, what, lambda: saved_draft(ctx, wanted, what, timeout=1, read=read))
        # put.gd deletes its copy of an image from this computer with the row, so such a row can only be added again.
        if any(r.get('copyId') for r in after['rows'] if r not in before['rows']):
            act()
        else:
            put(ctx, after)
        saved_draft(ctx, wanted, what + ', done again', read=read)


def stays(ctx, wrong, what, act):
    """One thing that must leave the album as it is. A red run takes a row out right after it, so that has to be noticed."""
    before = draft_now(ctx)
    act()
    same = lambda now: now['rows'] == before['rows'] and now['title'] == before['title']
    if getattr(ctx.text, 'undo', False):
        if not same(draft_now(ctx)):
            text.not_broken(ctx, what)
        # A row from History: put.gd deletes its copy of an image from this computer with the row, and that can't be put back.
        change_draft(ctx, lambda draft: draft['rows'].remove(next(r for r in draft['rows'] if not r.get('copyId'))))
    now = draft_now(ctx)
    looked(ctx, what, now)
    if not same(now):
        wrong.append(what)
        put(ctx, before)
    elif getattr(ctx.text, 'undo', False):
        ctx.blocked('the check says yes without: ' + what)


def answered(ctx, topic, words, answer, label=None):
    """The question that must come before something is lost; ANSWER is the name of a button or the key Esc."""
    ctx.profile['windows']['albumQuestion'] = {'title': '^(Remove items?|Discard album)'}
    asks = lambda: ctx.windows({'title': '^' + topic + r'\b'})
    ctx.wait(asks, 'the question "' + topic + '"')
    ctx.expect(bool(says(ctx, words, 'albumQuestion')), 'the question says: ' + words)
    if label:
        ctx.frame(label, window='albumQuestion')
    if answer == 'Esc':
        ctx.focus('albumQuestion', raise_window=False)
        ctx.keys('Esc')
    else:
        ctx.click('text:' + answer, window='albumQuestion')
    ctx.wait(lambda: not asks(), 'the question to close')


def album_menu(ctx, number, name, label):
    """The menu of an album row, by a right click on its handle, then LABEL."""
    ctx.profile['windows']['albumMenu'] = {'owner': 'album', 'popup': True}
    ctx.click('text:Drag item %d, %s' % (number, name), window='album', button='right')
    ctx.click('text:' + label, window='albumMenu')


@recipe('page.title', 'page.caption', 'page.reorder', timeout=900, red=_undo_each_step)
def arranged(ctx):
    """Title, captions and every way to move a row; then the album on the server has that title, those captions and that order."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items, titled, captioned, wrong = in_history(ctx, files(ctx, scope, 4), service), [], [], []
        order = [i['name'] for i in items]
        ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in items]})
        open_album(ctx)
        ctx.break_here()

        def typed(name, *words):
            ctx.click('text:' + name, window='album')
            ctx.keys('Ctrl+A')
            for number, word in enumerate(words):
                if number:
                    ctx.keys('Return')
                ctx.type_text(word)
        title = 'Trip %d' % random.SystemRandom().randrange(10, 99)
        step(ctx, titled, 'the title', lambda: (typed('Album title', title), ctx.keys('Return')), lambda d: d['title'] == title)
        # Short lines: from eight letters on what is typed counts as a secret, also in the album this check keeps.
        items[0]['caption'] = 'at sea\nin fog'
        step(ctx, captioned, 'a caption of two lines', lambda: typed('Caption for item 1, ' + order[0], *items[0]['caption'].split('\n')),
             lambda d: d['rows'][0].get('caption') == items[0]['caption'])
        items[1]['caption'] = ('a long walk ' * 80)[:900]

        def paste_long():
            text.sentinel(scope, items[1]['caption'].encode())
            ctx.click('text:Caption for item 2, ' + order[1], window='album')
            ctx.keys('Ctrl+A', 'Ctrl+V')
        ctx.expect(not says(ctx, '900/', 'album'), 'no caption is counted yet')
        step(ctx, captioned, 'a caption of 900 characters', paste_long, lambda d: d['rows'][1].get('caption') == items[1]['caption'])
        try:
            ctx.wait(lambda: says(ctx, '900/', 'album'), 'the long caption is counted', timeout=3)
        except RecipeFailed as error:
            text.not_broken(ctx, error)
            captioned.append('the count of a long caption')
        ctx.frame('title-and-captions', window='album')

        def place(number):
            return history._window_node(ctx, 'album', {'name': 'Drag item %d, %s' % (number, names(draft_now(ctx))[number - 1])})[2]

        def dragged():
            x, y, w, h = (ctx.geometry('album')[k] for k in ('x', 'y', 'width', 'height'))
            ctx.focus('album')
            ctx.scroll(x + w - 60, y + h // 2, 10)
            (x, y), (_, low) = place(1), place(3)
            ctx.focus('album')
            ctx.drag((x, y), (x, low + (low - y) // 4), steps=24)
        button = lambda word, number: ctx.click('text:%s, item %d, %s' % (word, number, names(draft_now(ctx))[number - 1]), window='album')

        def key(chord, number):
            ctx.click('text:Caption for item %d, %s' % (number, names(draft_now(ctx))[number - 1]), window='album')
            ctx.keys(chord)
        menu = lambda number, label: album_menu(ctx, number, names(draft_now(ctx))[number - 1], label)
        moves = [('the Move down button', lambda: button('Move down', 1), 1, 2), ('the Move up button', lambda: button('Move up', 3), 3, 2),
                 ('Alt+Down', lambda: key('Alt+Down', 2), 2, 3), ('Alt+Up', lambda: key('Alt+Up', 4), 4, 3),
                 ('Move to bottom in the row menu', lambda: menu(1, 'Move to bottom'), 1, 4),
                 ('Move to top in the row menu', lambda: menu(3, 'Move to top'), 3, 1)]

        def moved(rows, start, end):
            rows = list(rows)
            rows.insert(end - 1, rows.pop(start - 1))
            return rows
        for what, act, start, end in moves:
            after = moved(names(draft_now(ctx)), start, end)
            step(ctx, wrong, what, act, lambda d: names(d) == after)
            order = moved(order, start, end)
        last = names(draft_now(ctx)).index('p4.png') + 1
        step(ctx, wrong, 'Remove in the row menu', lambda: menu(last, 'Remove'), lambda d: 'p4.png' not in names(d))
        order.remove('p4.png')
        ctx.frame('arranged', window='album')
        after = moved(order, 1, 3)
        try:
            step(ctx, wrong, 'dragging a row by its handle', dragged, lambda d: names(d) == after)
            order = after
        except RecipeBlocked as error:      # Its window is gone; step looks at it in a red run only.
            text.not_broken(ctx, error)
            wrong.append('dragging a row by its handle')
        closed = not ctx.windows({'title': WINDOWS['album']})
        if closed:
            ctx.frame('window-gone-after-the-drag')
            ctx.clear_screen()     # put.gd's message about it stays on the desktop until somebody closes it.
            wrong[-1] += ' closes the album window'
        proofs = text.Proofs(ctx)
        proofs.nothing(titled, 'page.title', 'the unfinished album has the title that was typed', 'title-and-captions')
        proofs.nothing(captioned, 'page.caption', 'the unfinished album has the captions that were typed', 'title-and-captions')
        proofs.nothing(wrong, 'page.reorder', 'the rows of the unfinished album stand where each move put them', 'arranged',
                       issue=DRAG_CRASH if closed and len(wrong) == 1 else None)
        proofs.end()
        items = [next(i for i in items if i['name'] == name) for name in order]
        page = shared(ctx, scope, share(ctx, scope))
        wrong = album_truth.differences(page, title, items)
        ctx.expect(not wrong, 'the album on the server has the title, captions and order given: ' + '; '.join(wrong))
        ctx.note('title, a caption of two lines, one of 900 characters, 7 ways to move a row and Remove, all in the album on the server')


def _alter_each_album(ctx):
    """Red: one byte of every shared album changes on the server before a visitor fetches it."""
    ctx.text.alter = True


@recipe('page.share', timeout=600, red=_alter_each_album)
def shared_each_way(ctx):
    """Share album by click, Ctrl+Return and Ctrl+Enter on the keypad: each link on the clipboard opens that album."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        wrong = []
        ctx.text.alter = False
        ctx.break_here()
        for number, way in enumerate(('a click', 'Ctrl+Return', 'Ctrl+KeypadEnter'), 1):
            item, = files(ctx, scope, 1, first=number)
            ctx.call('page.addToDraft', {'paths': [item['path']]})
            open_album(ctx)
            ctx.wait(lambda: composer(ctx)['shareEnabled'], 'the album can be shared', timeout=15)
            if way == 'a click':
                link = share(ctx, scope)
            else:
                before = text.sentinel(scope)
                ctx.focus('album')
                ctx.keys(way)
                link = ctx.wait(lambda: (c if (c := text.clipboard(scope)) not in (None, before) else None),
                                'the album link on the clipboard after ' + way, timeout=45).decode()
            if ctx.text.alter:
                text.on_target(ctx, scope, 'replace', url=link.partition('#')[0], timeout=60,
                               data=base64.b64encode(album_truth.flip(download(ctx, scope, link))).decode())
            wrong += ['%s: %s' % (way, w) for w in album_truth.differences(shared(ctx, scope, link), '', [item])]
            ctx.expect(link == link_of(album_row(ctx)), 'the link copied is the one History keeps')
            gone(ctx, 'album', 'the album window to close after sharing')
            ctx.frame('shared-by-' + way.split('+')[-1].replace(' ', '-'))
        text.one_proof(ctx, wrong, 'page.share', 'each link opens the album that was shared', 'compared/album-1.txt')
        ctx.note('three albums, shared by a click, Ctrl+Return and Ctrl+Enter on the keypad, each opened from the link on the clipboard')


def select_rows(ctx, rows):
    """Select ROWS of the History list by keys, counted from the newest."""
    keys = ('End', 'Home', *('Down',) * (rows[0] - 1), *('Shift+Down',) * (len(rows) - 1))
    ctx.keys(*keys)
    try:
        ctx.wait(lambda: history._state(ctx)['selectedRows'] == len(rows), 'the rows are selected in History')
    except Stopped:
        raise
    except RecipeFailed:
        # On Omarchy one row was selected instead of two (2026-12-23), and the run didn't say which key had done nothing.
        with beside_the_failure(ctx, 'what each key selects', seconds=20):
            place = {record['id']: n for n, record in enumerate(ctx.call('history.list', {'limit': 50})['records'], 1)}
            chosen = lambda: ' '.join(map(str, sorted(place.get(one, 0) for one in history._state(ctx)['selectedIds']))) or 'none'
            ctx.note('rows selected instead of %s: %s' % (' '.join(map(str, rows)), chosen()))
            for key in keys:
                ctx.keys(key)
                time.sleep(.3)
                ctx.note('the same keys again, one by one: after %s: %s' % (key, chosen()))
        raise


def _undo_and_keep_copy(ctx):
    """Red: pictures put into the album are taken out again at once, and the item that should have no copy keeps it."""
    ctx.text.undo, ctx.text.remove = True, False


@recipe('history.share-page', 'page.unfinished', timeout=900, red=_undo_and_keep_copy)
def into_the_album(ctx):
    """Make an album, then Add to unfinished album; off with the reason; and the line that says the album isn't shared yet."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = in_history(ctx, files(ctx, scope, 4), service)
        shared_before = text.begin(ctx, 'page.share', {'items': [{'historyId': items[0]['id']}], 'title': 'Last year', 'profileId': service.profile_id})
        ctx.expect(history._settle(ctx, shared_before['operationId'])['state'] == 'completed', 'an album was shared before')
        wrong, lines = [], []
        ctx.text.remove = True
        ctx.break_here()

        def line(wanted, what):
            """The words under the title, on screen. A red run looks while the album is empty."""
            whole, undo = draft_now(ctx), getattr(ctx.text, 'undo', False)
            if undo:
                put(ctx, {**whole, 'title': '', 'rows': []})
            try:
                ctx.wait(lambda: says(ctx, 'not shared yet', 'album') and says(ctx, wanted, 'album'), what, timeout=5)
            except RecipeFailed:
                lines.append(what)
            if undo:
                put(ctx, whole)

        def pick(*rows):
            """Select these rows of the History list, counted from the newest."""
            history._open(ctx)
            history._focus_items(ctx)
            select_rows(ctx, rows)
        command = lambda label: {**album_button(ctx), 'name': label}
        open_album(ctx)
        if says(ctx, 'not shared yet', 'album'):
            text.not_broken(ctx, 'an album without anything in it is called unfinished')
            lines.append('an album without anything in it is called unfinished')
        step(ctx, wrong, 'a title alone', lambda: enter(ctx, 'Album title', 'Next'), lambda d: d['title'] == 'Next')
        line('Unfinished album', 'the line once the album has a title')
        change_draft(ctx, lambda d: d.update(title=''))
        ctx.keys('Esc')
        gone(ctx, 'album', 'the album window to close')

        pick(2, 3)     # The newest row is the album shared before.
        ctx.frame('two-selected')
        step(ctx, wrong, 'Make an album', lambda: history._click_history_node(ctx, command('Make an album')),
             lambda d: names(d) == ['p3.png', 'p4.png'])
        appears(ctx, 'album', 'the album window after Make an album')
        line('Unfinished album', 'the line once the album has items')
        ctx.frame('album-of-two', window='album')
        ctx.focus('album')
        ctx.keys('Esc')
        gone(ctx, 'album', 'the album window to close')

        pick(4, 5)      # One picture alone has this in its More file actions (from_the_details_menu).
        step(ctx, wrong, 'Add to unfinished album', lambda: history._click_history_node(ctx, command('Add to unfinished album')),
             lambda d: names(d) == ['p3.png', 'p4.png', 'p1.png', 'p2.png'])
        appears(ctx, 'album', 'the album window after Add to unfinished album')
        ctx.frame('album-of-four', window='album')
        throw_away(ctx)

        # Edit as new album is on the details of the album shared before.
        pick(1)
        step(ctx, wrong, 'Edit as new album', lambda: ctx.click('text:Edit as new album', window='history'), lambda d: names(d) == ['p1.png'])
        appears(ctx, 'album', 'the album window after Edit as new album')
        line('from Last year', 'the line that names the album this one came from')
        ctx.frame('from-an-earlier-album', window='album')
        composer(ctx, 'close')
        ctx.call('page.draft', {'action': 'discard', 'revision': ctx.call('page.draft', {'action': 'get'})['revision']})

        if ctx.text.remove:
            for item in items[:2]:
                lose_copies(ctx, scope, item)
        pick(4, 5)
        # Both have the same reason, so put.gd shows that one: neither has a copy left.
        reason = ctx.call('history.detail', {'id': items[0]['id']}).get('pageAddable', {}).get('reason') or 'no reason'
        if ctx.text.remove and 'copy' not in reason:
            wrong.append('the reason names the missing copy, not: ' + reason)
        try:
            ctx.wait(lambda: any(not n['enabled'] for n in history._nodes(ctx, **command('Make an album'), description=reason)),
                     'Make an album is off and says why', timeout=8)
        except RecipeFailed:
            wrong.append('Make an album is off and says why')
        ctx.frame('off-with-reason', window='history')
        proofs = text.Proofs(ctx)
        proofs.nothing(wrong, 'history.share-page', 'the unfinished album has what each button put into it, and without copies the button is off and says why', 'album-of-four')
        proofs.nothing(lines, 'page.unfinished', 'the line under the title says that the album is not shared yet, and where it came from', 'album-of-two')
        proofs.end()
        ctx.note('Make an album put two pictures in, Add to unfinished album two more; for two pictures without a copy it is off: ' + reason)


def rows_shown(ctx, *words):
    """The rows of the visible list that have all these WORDS, from top to bottom."""
    lists = history._nodes(ctx, name='History items and upload activity')
    within = {'within': lists[0]['rect']} if len(lists) == 1 and lists[0].get('rect') else {}
    rows = [n for n in history._nodes(ctx, role='list item', **within) if n.get('rect') and all(w in n['name'] for w in words)]
    return sorted(rows, key=lambda n: n['rect'][1])


def small_picture(screen, row, colour):
    """Where the row has its small picture, which only one picture gives this COLOUR: the box on the screen, or None."""
    x, y, w, h = map(round, row['rect'])
    part = screen.crop((x, y, x + min(w, 200), y + h))
    data = part.load()
    spots = [(a, b) for a in range(part.width) for b in range(part.height) if max(abs(p - q) for p, q in zip(data[a, b], colour)) <= 8]
    # A few pixels of the text beside it may have the same colour.
    xs, ys = ([at for at, times in Counter(line).items() if times >= 12] for line in (zip(*spots) if spots else ((), ())))
    if not xs or not ys or len(spots) < 200:
        return None
    return x + min(xs), y + min(ys), x + max(xs) + 1, y + max(ys) + 1


def has_sign(screen, row, colour):
    """Whether something lies on the lower right corner of the row's small picture. The picture itself has only its own colour there."""
    box = small_picture(screen, row, colour)
    if not box:
        return False
    x0, y0, x1, y1 = box
    corner = screen.crop((x1 - (x1 - x0) // 3, y1 - (y1 - y0) // 2, x1, y1))
    return sum(max(abs(p - q) for p, q in zip(pixel, colour)) > 40 for pixel in corner.getdata()) >= 100


def has_lock(screen, row, plain, colour):
    """Whether something is drawn before the name in ROW: the same first word as in the row PLAIN, moved to the right."""
    def ink(of):
        box = small_picture(screen, of, colour)
        if not box:
            return set()
        left, top = box[2] + 2, round(of['rect'][1])
        part = screen.crop((left, top, left + 160, top + round(of['rect'][3]))).convert('L')
        ground = max(range(256), key=part.histogram().__getitem__)
        return {(n % part.width, n // part.width) for n, v in enumerate(part.tobytes()) if abs(v - ground) > 48}
    name, other = ink(plain), ink(row)
    if not name:
        return False
    # The first line of the text, up to the first empty line of pixels, and of that the first word.
    lines, first = {y for _, y in name}, min(x for x, _ in name)
    last = min(y for y in range(min(lines), max(lines) + 2) if y not in lines)
    word = {(x, y) for x, y in name if y < last and x < first + 36}
    before = lambda moved: sum(first <= x < first + moved - 1 and y < last for x, y in other)
    return len(word) > 40 and any(len({(x + moved, y) for x, y in word} - other) <= len(word) // 10 and before(moved) >= 20 for moved in range(8, 48))


def _other_album(ctx):
    """Red: the albums shared are not the ones written down, and what Edit as new and Delete do is undone."""
    ctx.text.undo = ctx.text.other = True


def comes_true(ctx, what, wanted, missing, broken=False):
    """WANTED comes true, or MISSING gets WHAT. What the red run has BROKEN must not come true."""
    try:
        # One look can take seconds on a slow desktop, and the first can meet the page while it is still laid out.
        ctx.wait(wanted, what, timeout=20)
    except Stopped:
        raise
    except RecipeFailed:
        missing.append(what)
    else:
        if broken:
            ctx.blocked('the check says yes to something broken: ' + what)


@recipe('history.page-row', 'history.page-inspector', timeout=900, red=_other_album)
def in_the_history(ctx):
    """How a shared album looks in History, as a row, in the gallery and in its details; Edit as new album and Delete."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = in_history(ctx, files(ctx, scope, 7), service)
        for number, item in enumerate(items):
            item['caption'] = random.SystemRandom().choice(text.WORDS).lower() + ' %d' % number
        rows_wrong, wrong, title = [], [], 'Trip %d' % random.SystemRandom().randrange(10, 99)
        ctx.text.other = False
        ctx.break_here()
        other = ctx.text.other

        def shared_now(rows, **more):
            given = [{'historyId': i['id'], **({'caption': 'something else' if other else i['caption']} if i['caption'] else {})} for i in rows]
            operation = text.begin(ctx, 'page.share', {'items': given, 'profileId': service.profile_id, **more})['operationId']
            ctx.expect(history._settle(ctx, operation)['state'] == 'completed', 'the album is shared')
            return album_row(ctx)
        shared_now([dict(i, caption='') for i in items[:2]])     # what the encrypted one is compared with
        shared_now([dict(i, caption='') for i in items[:3 if other else 2]], encrypt={'enabled': not other})
        row = shared_now(items, title='Elsewhere' if other else title)

        def seen(what, wanted, missing=wrong, must_miss=False):
            comes_true(ctx, what, wanted, missing, broken=other and must_miss)
        history._open(ctx)
        colour = text.pixels(text.read_file(ctx, items[0]['path'])).getpixel((2, 140))
        screen = lambda: ctx.target.capture_image(0).convert('RGB')
        if not other:       # in a red run the list stays whole
            history._choose_category(ctx, 'Other files')
        seen('Other files lists the three albums and nothing else', lambda: len(rows_shown(ctx)) == len(rows_shown(ctx, 'put.gd album')) == 3, rows_wrong, True)
        ctx.frame('other-files', window='history')
        pair = lambda: (rows_shown(ctx, 'Album · %d items.' % (3 if other else 2), 'put.gd album', '' if other else 'Encrypted'),
                        [n for n in rows_shown(ctx, 'Album · 2 items.') if 'Encrypted' not in n['name']])
        seen('a lock stands before the name of the encrypted album',
             lambda: (lambda two: all(two) and has_lock(screen(), two[0][0], two[1][0], colour))(pair()), rows_wrong, True)
        if not other:
            seen('the small picture of the album has the sign of an album', lambda: has_sign(screen(), rows_shown(ctx, title + '.')[0], colour), rows_wrong)
        history._choose_category(ctx, 'Images')
        history._focus_items(ctx)
        ctx.keys('End')      # the oldest one is the last row
        ctx.wait(lambda: rows_shown(ctx, items[0]['name']), 'the first picture among the images')
        ctx.frame('images', window='history')
        ordinary = lambda: has_sign(screen(), rows_shown(ctx, items[0]['name'])[0], colour)
        if other:       # an album without the sign looks like the ordinary picture
            seen('the small picture of the album has the sign of an album', ordinary, rows_wrong, True)
        seen('an ordinary picture has no such sign', lambda: small_picture(screen(), rows_shown(ctx, items[0]['name'])[0], colour) and not ordinary(), rows_wrong)
        history._open(ctx)
        history._choose_category(ctx, 'All items')
        listed = lambda *words: [n for n in history._nodes(ctx, role='list item') if all(w in n['name'] for w in words)]
        for view in ('list', 'gallery'):
            if view == 'gallery':
                history._gallery(ctx)
            seen(view + ': one row with the title of the album', lambda: len(listed(title + '.', 'put.gd album, 7 items.')) == 1, rows_wrong)
            seen(view + ': one row "Album · 2 items", encrypted', lambda: len(listed('Album · 2 items.', 'put.gd album, 2 items.', 'Encrypted')) == 1, rows_wrong)
            ctx.frame('albums-' + view, window='history')
        ctx.click('historyListMode', window='history')
        ctx.wait(lambda: not history._state(ctx)['gridMode'], 'the list again')

        history._focus_items(ctx)
        ctx.keys('End', 'Home')
        seen('details: put.gd album', lambda: history._nodes(ctx, name='*: put.gd album', role='label'))
        seen('details: the first captions', lambda: all(says(ctx, i['caption']) for i in items[:5]))
        ctx.expect(not says(ctx, items[6]['caption']), 'the last captions are folded away at first')
        ctx.click('text:Show all 7 items', window='history')
        entry = re.compile(r'(\d+) · (\S+)\. (.+)')

        def in_order():
            """The items as the details name them, from top to bottom: number, name and caption."""
            nodes = [n for n in history._nodes(ctx, name='* · p*.png. *') if n.get('rect') and entry.fullmatch(n['name'])]
            return [entry.fullmatch(n['name']).groups() for n in sorted(nodes, key=lambda n: n['rect'][1])]
        seen('details: all seven names and captions in their order after Show all 7 items',
             lambda: in_order() == [(str(n), i['name'], i['caption']) for n, i in enumerate(items, 1)], must_miss=True)
        if wrong and wrong[-1].startswith('details: all seven') and not other:
            with beside_the_failure(ctx, 'what the details name'):
                ctx.note('the details name, from top to bottom: ' + '; '.join(' '.join(entry) for entry in in_order()))
        ctx.frame('details-of-seven', window='history')
        history._focus_items(ctx)      # The click on Show all took the focus.
        ctx.keys('Down')
        seen('details: Encrypted put.gd album', lambda: says(ctx, 'Encrypted put.gd album'))
        ctx.frame('details-encrypted', window='history')

        history._focus_items(ctx)
        ctx.keys('End', 'Home')
        step(ctx, wrong, 'Edit as new album', lambda: ctx.click('text:Edit as new album', window='history'),
             lambda d: d['title'] == title and captions(d) == [(i['name'], i['caption']) for i in items])
        appears(ctx, 'album', 'the album window after Edit as new album')
        ctx.frame('as-new-album', window='album')
        composer(ctx, 'close')

        link, html = link_of(row), download(ctx, scope, link_of(row))
        history._open(ctx)
        history._focus_items(ctx)
        ctx.keys('End', 'Home')
        ctx.click('text:Delete from destination…', window='history')
        history._wait_window(ctx, 'historyConfirmAction')
        ctx.frame('delete-asks', window='historyConfirmAction')
        history._confirm_button(ctx, 'historyConfirmAction', 'Delete album')
        ctx.wait(lambda: ctx.call('history.detail', {'id': row['id']})['remoteStatus'] in ('removed', 'already_missing'), 'the album is deleted', timeout=60)
        if other:
            text.on_target(ctx, scope, 'replace', url=link.partition('#')[0], data=base64.b64encode(html).decode(), timeout=60)
        if text.on_target(ctx, scope, 'download', url=link.partition('#')[0], timeout=60)['status'] != 404:
            wrong.append('Delete from destination: the link still opens')
        # In a red run it is an address that the server doesn't have.
        own = link_of(ctx.call('history.detail', {'id': items[0]['id']})).partition('#')[0] + ('-gone' if other else '')
        if text.on_target(ctx, scope, 'download', url=own, timeout=60)['status'] != 200:
            wrong.append("Delete from destination: a picture's own link is gone as well")
        elif other:
            ctx.blocked('the check says yes to a picture that is gone')
        proofs = text.Proofs(ctx)
        proofs.nothing(rows_wrong, 'history.page-row', 'History has one row for each album, in the list, in the gallery and under Other files, with its title and number of items, the sign and the lock', 'other-files')
        proofs.nothing(wrong, 'history.page-inspector', 'the details show the captions as shared, and Edit as new album and Delete do what they say', 'details-of-seven')
        proofs.end()
        ctx.note('two albums as rows and in the gallery, seven captions, Edit as new album, and Delete, after which the link is gone')


def _share_another(ctx):
    """Red: what is shared is not what was written down: another title, another caption, and encryption the other way round."""
    ctx.text.other = True


@recipe('cli.page', timeout=600, red=_share_another)
def from_the_command_line(ctx):
    """putgd-cli page share with a title, a caption, --encrypt and a passphrase file, page inspect, and the two raw methods."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items, wrong = in_history(ctx, files(ctx, scope, 2), service), []
        items.reverse()
        items[0]['caption'] = 'first: with a colon'
        secret = 'made up %d' % random.SystemRandom().randrange(10**6)
        scope.write(scope.root + '/passphrase', secret.encode() + b'\n')
        ctx.text.other = False
        ctx.break_here()
        other = ctx.text.other
        ways = {'plain': [], 'encrypted': ['--encrypt'], 'passphrase': ['--encrypt', '--passphrase-file', scope.root + '/passphrase']}
        for way, extra in ways.items():
            started = terminal(ctx, 'page', 'share', items[0]['id'] + ':' + ('something else' if other else items[0]['caption']), items[1]['id'],
                               '--title', 'Not this' if other else 'From a script', '--profile', service.profile_id, *(ways['encrypted'] if other and way == 'plain' else [] if other else extra))
            ctx.expect(history._settle(ctx, started['operationId'])['state'] == 'completed', 'the album is shared (' + way + ')')
            row = album_row(ctx)
            try:
                link = copied_link(ctx, scope, row)
                page = album_truth.read(download(ctx, scope, link), album_truth.key_of(link), secret if way == 'passphrase' and not other else None)
            except album_truth.NotAnAlbum as error:
                wrong.append('%s: %s' % (way, error))
                continue
            text.keep(ctx, way + '.txt', described(page))
            wrong += ['%s: %s' % (way, w) for w in album_truth.differences(page, 'From a script', items)]
            if page['encrypted'] != (way != 'plain'):
                wrong.append(way + ': encrypted is ' + str(page['encrypted']))
            if way != 'plain' and unreadable(ctx, scope, link_of(row), ['From a script', items[0]['caption'], items[0]['name']]):
                wrong.append(way + ': the server can read the title, caption or name')
            seen = terminal(ctx, 'page', 'inspect', row['id'])
            if (seen['title'], seen['encrypted'], [(i['caption'], i['sha256']) for i in seen['items']]) != ('From a script', way != 'plain', [(i['caption'], i['sha256']) for i in items]):
                wrong.append(way + ': page inspect says something else')
        ctx.call('page.draft', {'action': 'get'})
        for given in ({'paths': [items[0]['path']]}, {'historyIds': [items[1]['id']]}):
            if not other:
                ctx.expect(ctx.cli('page.addToDraft', json.dumps(given))['returncode'] == 0, 'page.addToDraft is accepted')
        draft = json.loads(ctx.cli('page.draft', json.dumps({'action': 'get'}))['stdout'])['result']['draft']
        if [r['sha256'] for r in draft.get('rows', [])] != [i['sha256'] for i in items]:
            wrong.append('page.addToDraft and page.draft: the unfinished album holds something else')
        text.evidence_frame(ctx, scope)
        text.one_proof(ctx, wrong, 'cli.page', 'the albums on the server are what the commands named', 'compared/plain.txt')
        ctx.note('three albums from the command line, plain, encrypted and with a passphrase, opened by another reader; page inspect and the raw methods agree')


def _turn_encrypt_round(ctx):
    """Red: right before Share, Encrypt is turned the other way in the saved album."""
    ctx.text.turn = True


@recipe('page.encrypt', timeout=600, red=_turn_encrypt_round)
def encrypted(ctx):
    """Encrypt follows the destination's Encrypted links setting until it is clicked; the album on the server is as it says."""
    with text.lane(ctx) as scope:
        service, wrong = server(ctx, scope, 'region'), []
        profile = json.loads(json.dumps(service.profile))
        ctx.text.turn = False
        ctx.break_here()

        def setting(mode):
            profile['encrypt'] = {'mode': mode}
            scope.patch({'profiles': [profile]})
            tested(ctx, service)
        on = lambda: composer(ctx)['encrypt']['checked']

        def finish(number, item, title, wanted):
            what = ('follows the setting', 'turned off by hand', 'turned on by hand')[number]
            ctx.frame(what.replace(' ', '-'), window='album')
            if ctx.text.turn:
                change_draft(ctx, lambda draft: draft.update(encrypt=not wanted))
                ctx.wait(lambda: on() is not wanted, 'the window to follow the saved album')
            link = share(ctx, scope)
            page = shared(ctx, scope, link)
            if page['encrypted'] is not wanted:
                wrong.append(what + ': the album on the server is ' + ('encrypted' if page['encrypted'] else 'readable'))
            if bool(unreadable(ctx, scope, link, [title])) is wanted:
                wrong.append(what + ": whoever reads the server's files " + ('can' if wanted else "can't") + ' read the title')
            wrong.extend(what + ': ' + w for w in album_truth.differences(page, title, [item]))
            gone(ctx, 'album', 'the album window to close after sharing')
        items = files(ctx, scope, 3)

        def begin(number):
            title = 'Hidden title %d' % number
            ctx.call('page.addToDraft', {'paths': [items[number]['path']]})
            change_draft(ctx, lambda draft: draft.update(title=title))
            open_album(ctx)
            return title
        setting('off')
        title = begin(0)
        ctx.expect(on() is False, 'Encrypt is off while the destination says Off')
        setting('on')
        ctx.wait(lambda: on() is True, 'Encrypt follows the destination to On')
        ctx.expect(draft_now(ctx).get('encrypt') is None, 'without anybody choosing')
        finish(0, items[0], title, True)

        title = begin(1)
        ctx.click('text:Encrypt', window='album')
        saved_draft(ctx, lambda d: d.get('encrypt') is False, 'Encrypt off is saved')
        setting('off')
        setting('on')
        ctx.expect(on() is False, 'Encrypt stays off by hand although the destination says On again')
        finish(1, items[1], title, False)

        setting('off')
        title = begin(2)
        ctx.click('text:Encrypt', window='album')
        saved_draft(ctx, lambda d: d.get('encrypt') is True, 'Encrypt on is saved')
        finish(2, items[2], title, True)
        text.one_proof(ctx, wrong, 'page.encrypt', 'each album on the server is as Encrypt said', 'turned-on-by-hand')
        ctx.note("Encrypt followed the destination, then stayed as clicked; the server's files showed the title only of the album shared without it")


@recipe('page.remove-row', 'confirm.page-remove-captioned', needs=('file-dialog-fallback',), timeout=900, red=_undo_each_step)
def removed(ctx):
    """Remove by the row's button and by its menu; a caption asks first, for one row and for several; Cancel and Esc keep them."""
    with text.lane(ctx) as scope:
        ctx.fixture('file-dialog-fallback')
        service = server(ctx, scope, 'region')
        made, plain, wrong = files(ctx, scope, 7), [], []
        ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in in_history(ctx, made[:6], service)]})
        change_draft(ctx, lambda draft: [row.update(caption='keep ' + row['name']) for row in draft['rows'][:4]])
        open_album(ctx)
        ctx.break_here()
        at = lambda name: names(draft_now(ctx)).index(name) + 1
        button = lambda name: ctx.click('text:Remove item %d, %s' % (at(name), name), window='album')
        menu = lambda name: album_menu(ctx, at(name), name, 'Remove')
        without = lambda name: lambda d: name not in names(d) and len(d['rows']) == before - 1
        ONE, MANY = 'Its caption is lost', 'Their captions are lost'
        before = 6
        step(ctx, plain, 'the button on a row without a caption', lambda: button('p6.png'), without('p6.png'))
        before = len(draft_now(ctx)['rows'])
        step(ctx, plain, 'the menu on a row without a caption', lambda: menu('p5.png'), without('p5.png'))
        ctx.frame('two-rows-gone', window='album')
        stays(ctx, wrong, 'Cancel on the question', lambda: (button('p1.png'), answered(ctx, 'Remove item', ONE, 'Cancel', 'remove-one-asks')))
        stays(ctx, wrong, 'Esc on the question', lambda: (button('p1.png'), answered(ctx, 'Remove item', ONE, 'Esc')))
        before = len(draft_now(ctx)['rows'])
        step(ctx, wrong, 'the button on a row with a caption', lambda: (button('p1.png'), answered(ctx, 'Remove item', ONE, 'Remove')), without('p1.png'))
        before = len(draft_now(ctx)['rows'])
        step(ctx, wrong, 'the menu on a row with a caption', lambda: (menu('p2.png'), answered(ctx, 'Remove item', ONE, 'Remove')), without('p2.png'))

        # Several rows at once: new pictures can take the place of the ones that were there.
        kept = draft_now(ctx)
        earlier = names(kept)

        def add_one():
            add_by_chooser(ctx, scope, [made[6]['path']])
            ctx.wait(lambda: len(composer(ctx).get('rows', [])) == len(earlier) + 1, 'the new picture in the album', timeout=20)
        add_one()
        replace = lambda: ctx.click('text:Replace the earlier %d' % len(earlier), window='album')
        many = 'Remove %d items' % len(earlier)
        stays(ctx, wrong, 'Cancel on the question about several rows',
              lambda: (replace(), answered(ctx, 'Remove items', MANY, 'Cancel', 'remove-several-asks')))
        if getattr(ctx.text, 'undo', False):      # The link to replace them goes once the red run has changed the rows.
            put(ctx, kept)
            add_one()
        step(ctx, wrong, many, lambda: (replace(), answered(ctx, 'Remove items', MANY, 'Remove')), lambda d: names(d) == ['p7.png'])
        ctx.frame('what-is-left', window='album')
        proofs = text.Proofs(ctx)
        proofs.nothing(plain, 'page.remove-row', 'a row without a caption is gone at once, by its button and by its menu', 'two-rows-gone')
        proofs.nothing(wrong, 'confirm.page-remove-captioned', 'rows with captions go or stay as the question was answered', 'remove-one-asks')
        proofs.end()
        ctx.note('the button and the menu, with and without a caption, one row and %d rows; Cancel and Esc kept them' % len(earlier))


@recipe('page.discard', 'page.key-esc', 'page.empty', needs=('file-dialog-fallback',), timeout=900, red=_undo_each_step)
def discarded(ctx):
    """Discard asks only when a title or a caption would be lost; Esc closes the window and keeps the album; the empty album."""
    with text.lane(ctx) as scope:
        ctx.fixture('file-dialog-fallback')
        service = server(ctx, scope, 'region')
        made, wrong, escaped, nothing = files(ctx, scope, 2), [], [], []
        in_history(ctx, made[:1], service)
        ctx.break_here()

        def album(title='', caption=''):
            """An album with one picture, open."""
            ctx.call('page.addToDraft', {'historyIds': [made[0]['id']]})
            change_draft(ctx, lambda d: (d.update(title=title), d['rows'].__setitem__(slice(1, None), []), d['rows'][0].update(caption=caption)))
            open_album(ctx)
            ctx.wait(lambda: len(composer(ctx).get('rows', [])) == 1, 'the album with one picture')
        empty = lambda d: not d['rows'] and not d['title']
        discard = lambda asks='…': ctx.click('text:Discard album' + asks, window='album')
        LOST = 'Its title and captions are lost'
        album()
        step(ctx, wrong, 'Discard without a title or captions', lambda: discard(asks=''), empty)
        for what, given in (('a title', dict(title='Mine')), ('a caption', dict(caption='only this'))):
            album(**given)
            stays(ctx, wrong, 'Cancel, with ' + what, lambda: (discard(), answered(ctx, 'Discard album', LOST, 'Cancel', 'discard-asks-' + what[2:])))
            stays(ctx, wrong, 'Esc on the question, with ' + what, lambda: (discard(), answered(ctx, 'Discard album', LOST, 'Esc')))
            step(ctx, wrong, 'Discard, with ' + what, lambda: (discard(), answered(ctx, 'Discard album', LOST, 'Discard')), empty)

        kept = lambda name: (text.keep(ctx, name, ('\n'.join(ctx.text.looked) + '\n').encode()), ctx.text.looked.clear())
        kept('album-after-each-answer.txt')
        album(title='Mine', caption='only this')

        def escape():
            ctx.focus('album')
            ctx.keys('Esc')
            gone(ctx, 'album', 'the album window to close with Esc')
            open_album(ctx)
        stays(ctx, escaped, 'the album after Esc', escape)
        kept('album-after-esc.txt')
        ctx.frame('back-after-esc', window='album')
        ctx.expect(composer(ctx)['title'] == 'Mine', 'the album is there again with its title')

        if not getattr(ctx.text, 'undo', False):      # A red run leaves the picture in, so the empty album isn't there.
            throw_away(ctx)
        open_album(ctx)
        try:
            ctx.wait(lambda: says(ctx, 'No items yet. Add images, or select items in History', 'album'), 'what the empty album says', timeout=5)
        except RecipeFailed:
            nothing.append('what the empty album says')
        ctx.frame('album-empty', window='album')
        throw_away(ctx)
        open_album(ctx)
        step(ctx, nothing, 'Add images… of the empty album', lambda: add_by_chooser(ctx, scope, [made[1]['path']]), lambda d: names(d) == ['p2.png'])
        throw_away(ctx)
        open_album(ctx)
        ctx.expect(not history._main_windows(ctx), 'the main window is closed')
        shows = lambda seconds: ctx.wait(lambda: history._main_windows(ctx) and history._selected_page(ctx, 'History'), 'Open History shows History', timeout=seconds)
        if getattr(ctx.text, 'undo', False):          # The click is left out first, so that has to be noticed too.
            left_out(ctx, nothing, 'Open History', lambda: shows(5))
        ctx.click('text:Open History', window='album')
        shows(15)
        ctx.frame('open-history')
        proofs = text.Proofs(ctx)
        proofs.nothing(wrong, 'page.discard', 'the album goes or stays as the question was answered, and goes at once without a title or captions', 'compared/album-after-each-answer.txt')
        proofs.nothing(escaped, 'page.key-esc', 'Esc closes the window and the album is there again afterwards', 'compared/album-after-esc.txt')
        proofs.nothing(nothing, 'page.empty', 'the empty album says what to do, and both of its ways lead there', 'album-empty')
        proofs.end()
        ctx.note('Discard asked only with a title or a caption; Cancel and Esc kept the album; the empty album led to the file chooser and to History')


def add_by_chooser(ctx, scope, paths, confirm=None):
    """Add images… and the file chooser. CONFIRM presses Return instead of the usual way."""
    ctx.click('text:Add images…', window='album')
    ctx.wait(lambda: ctx.call('ui.fileDialog', {'dialog': 'albumImages', 'action': 'inspect'})['open'], 'the image chooser')
    file_names(ctx, scope, ' '.join('"%s"' % p for p in paths))
    ctx.frame('chooser')
    confirm() if confirm else ctx.keys('Return')


def _nothing_in_the_way(ctx):
    """Red: every item is all right and the destination was tested, so nothing may stop Share."""
    ctx.text.trouble = False


def spoil(ctx, scope, item):
    """The file kept for a History item is another one now, and put.gd's own copy is gone."""
    kept = ctx.call('history.detail', {'id': item['id']})
    scope.python('from pathlib import Path\nroot=Path(' + repr(ctx.target.root) + ')\n'
                 'own=[f for d in root.rglob("artifacts/"+' + repr(kept['operationId']) + ') for f in d.rglob("*") if f.is_file()]\n'
                 'assert own\n[f.unlink() for f in own]\nf=Path(' + repr(kept['local']['path']) + ')\nf.write_bytes(f.read_bytes()+b"changed")')


@recipe('page.blocking', timeout=900, red=_nothing_in_the_way)
def blocking(ctx):
    """An untested destination, an item that is gone, one that changed and one too many bytes: each stops Share and offers its fix."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        items, wrong = in_history(ctx, files(ctx, scope, 3), service), []
        ctx.text.trouble = True
        ctx.break_here()
        trouble = ctx.text.trouble
        if not trouble:
            tested(ctx, service)

        def stopped(what, *words):
            """Share is off and WORDS stand above it."""
            try:
                ctx.wait(lambda: not composer(ctx)['shareEnabled'] and all(says(ctx, w, 'album') for w in words), what, timeout=10)
            except RecipeFailed:
                wrong.append(what)
                return False
            ctx.frame(what.replace(' ', '-'), window='album')
            return True
        ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in items]})
        open_album(ctx)
        if stopped('an untested destination', 'Run Test upload and link for'):
            history._click_window_node(ctx, 'album', {'name': 'Open Destinations*', 'role': 'push button'})
            ctx.wait(lambda: history._main_windows(ctx) and history._selected_page(ctx, 'Destinations'), 'Open Destinations opens them')
            ctx.frame('destinations-opened')
        tested(ctx, service)
        open_album(ctx)
        ctx.wait(lambda: composer(ctx)['shareEnabled'], 'Share is on once the destination passed', timeout=15)

        for what, change in (('an item that is gone', lose_copies), ('an item that changed', spoil)):
            composer(ctx, 'close')
            if trouble:
                change(ctx, scope, items[0])
            open_album(ctx)
            if stopped(what, '1 item has no copy left', 'No copy left'):
                ctx.click('text:Remove it', window='album')
                ctx.wait(lambda: composer(ctx)['shareEnabled'], 'Remove it lets the album be shared')
                items.pop(0)
                ctx.expect(names(draft_now(ctx)) == [i['name'] for i in items], 'and takes out that item only')

        # Three pictures of noise, 27 MB each: two fit in an album, three don't. From History, because of files on this computer
        # put.gd adds only as many as fit.
        noise = ['n%d.png' % n for n in (1, 2, 3)]
        scope.python('import os\nfrom PIL import Image\nfor n in ' + repr(noise) + ':\n'
                     ' s=(3000,3000) if ' + repr(trouble) + ' else (300,300)\n'
                     ' Image.frombytes("RGB",s,os.urandom(s[0]*s[1]*3)).save(' + repr(scope.root + '/') + '+n,compress_level=0)')
        large = in_history(ctx, [{'path': scope.root + '/' + n, 'name': n} for n in noise], service)
        ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in large]})
        ctx.wait(lambda: len(composer(ctx).get('rows', [])) == len(items) + 3, 'the large pictures in the album', timeout=60)
        if stopped('more than an album holds', 'Albums hold up to 64 MB', 'is enough'):
            named = [n for n in noise if says(ctx, 'Remove ' + n, 'album')]
            ctx.expect(len(named) == 1, 'one picture is named that is enough to remove')
            history._click_window_node(ctx, 'album', {'name': 'Remove ' + named[0], 'role': 'push button'})
            ctx.wait(lambda: composer(ctx)['shareEnabled'], 'without it the album can be shared', timeout=15)
            ctx.expect(names(draft_now(ctx)) == [i['name'] for i in items] + [n for n in noise if n not in named],
                       'and only that picture went')
        text.one_proof(ctx, wrong, 'page.blocking', 'Share is off, with the reason, for each thing that stops an album', 'an-item-that-is-gone')
        ctx.note('Share was off for an untested destination, an item gone, an item changed and an album too large, and on again after the fix offered')


def _one_file_less(ctx):
    """Red: one picture of each choice is taken out of the album again, as if it had not been added."""
    ctx.text.less = True


def _added(ctx, wrong, what, count):
    ctx.wait(lambda: len(composer(ctx).get('rows', [])) == count, what + ': %d pictures in the album' % count, timeout=30)
    if ctx.text.less:
        change_draft(ctx, lambda draft: draft['rows'].pop())


@recipe('page.add-images', needs=('file-dialog-fallback',), timeout=600, red=_one_file_less)
def from_this_computer(ctx):
    """Add images… of the empty album and of its header: the pictures are copied, so the album is whole after the files are gone."""
    with text.lane(ctx) as scope:
        ctx.fixture('file-dialog-fallback')
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items, wrong = files(ctx, scope, 4), []
        ctx.text.less = False
        open_album(ctx)
        ctx.break_here()
        less = ctx.text.less
        for what, chosen, count in (('the empty album', items[:2], 2), ('the header', items[2:], 3 if less else 4)):
            add_by_chooser(ctx, scope, [i['path'] for i in chosen])
            _added(ctx, wrong, what, count)
            ctx.wait(lambda: says(ctx, 'Added 2 items', 'album'), 'the window says two pictures were added', timeout=8)
            ctx.frame('added-from-' + what.split()[-1], window='album')
        scope.python('import os\nfor p in ' + repr([i['path'] for i in items]) + ':os.unlink(p)')
        page = shared(ctx, scope, share(ctx, scope))
        got = [i['sha256'] for i in page['items']]
        wrong += [i['name'] + ' from ' + ('the empty album' if n < 2 else 'the header') for n, i in enumerate(items) if i['sha256'] not in got]
        if not wrong and got != [i['sha256'] for i in items]:
            wrong.append('the order is another one')
        text.one_proof(ctx, wrong, 'page.add-images', 'the album on the server holds every chosen picture', 'added-from-header')
        ctx.note('4 pictures chosen with both buttons; the files were deleted before sharing and the album on the server holds all of them')


def earlier_album(ctx, scope, service, items):
    """For a failure run: an album of ITEMS shared before anything was broken, which the test of a later album must refuse."""
    if not ctx.red:
        return None
    operation = text.begin(ctx, 'page.share', {'items': [{'historyId': i['id']} for i in items], 'title': 'Earlier', 'profileId': service.profile_id})['operationId']
    ctx.expect(history._settle(ctx, operation)['state'] == 'completed', 'an earlier album was shared')
    link = link_of(album_row(ctx))
    return album_truth.read(download(ctx, scope, link), album_truth.key_of(link))


def missing(page, digests):
    """What is wrong with the album when it should hold the files with DIGESTS, in whatever order."""
    got, wanted = Counter(i['sha256'] for i in page['items']), Counter(digests)
    return ['%d of the files are not in it' % (wanted - got).total()] * bool(wanted - got) + ['%d others are in it' % (got - wanted).total()] * bool(got - wanted)


def beside(album, files_at):
    """A point of the album's window that the file manager doesn't cover, or None."""
    inside = lambda box, x, y: box['x'] <= x < box['x'] + box['width'] and box['y'] <= y < box['y'] + box['height']
    return next(((x, y) for y in (album['y'] + album['height'] // 2, album['y'] + album['height'] // 4, album['y'] + album['height'] * 3 // 4)
                 for x in (album['x'] + album['width'] // 2, album['x'] + 40, album['x'] + album['width'] - 40) if not inside(files_at, x, y)), None)


@recipe('page.drop', desktop_drawn=True, timeout=600, red=_one_file_less)
def dropped(ctx):
    """Two picture files dragged from the desktop's own file manager onto the album window are in the album on the server."""
    from tools.lab.surface_driver.target import qcodes
    manager = ctx.profile.get('file_manager')
    if not manager:
        ctx.blocked('this desktop declares no file manager')
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        older = earlier_album(ctx, scope, service, in_history(ctx, files(ctx, scope, 2, first=3), service) if ctx.red else [])
        ctx.text.less = False
        tiled = ctx.profile.get('compositor', {}).get('kind') == 'hyprctl'
        open_album(ctx)
        ctx.focus('album')
        if not tiled:       # the two windows side by side, as a person puts them for a drag
            ctx.target.key(qcodes('Super+Right'))
            time.sleep(1.5)
        role, name, digests, _ = outcomes._file_manager_window(ctx, scope, manager, pictures=[picture(1), picture(2)])
        if not tiled:
            ctx.focus(role, raise_window=True)
            ctx.target.key(qcodes('Super+Left'))
            time.sleep(1.5)
        box, start = outcomes._right_click_file(ctx, role, name, manager, select_all=True, scope=scope)     # finds the file and selects all; no click
        album = ctx.geometry('album')
        free = beside(album, ctx.geometry(role))
        ctx.frame('two-windows')
        if not free:
            ctx.blocked('the file manager covers the whole album window')
        scale = outcomes._head_scale(ctx, album)
        end = tuple(round((value - album.get(origin, 0)) * scale) for value, origin in zip(free, ('screen_x', 'screen_y')))
        ctx.break_here()
        ctx.focus(role, raise_window=True)
        head = box.get('head', 0)
        if ctx.profile['session'] == 'wayland':     # Hyprland and KWin give the keyboard to the window the files are held over.
            ctx.drag_drawn(start, end, head, lambda image: ctx._guard(point=ctx._global_point(*start, head))['ok'], steps=30)
        else:
            ctx.drag(start, end, steps=30, head=head)
        _added(ctx, [], 'dropped', 2)
        ctx.frame('dropped')
        page = shared(ctx, scope, share(ctx, scope))
        proofs = text.Proofs(ctx)
        if older:
            proofs.refuses(older, lambda page: missing(page, digests.values()), 'page.drop')
        proofs.nothing(missing(page, digests.values()), 'page.drop', 'the album on the server holds both files that were dropped', 'dropped')
        proofs.end()
        ctx.note('two files dragged from ' + manager['process'] + ' are in the album on the server, byte for byte')


def _nothing_to_note(ctx):
    """Red: nothing is left out, the earlier rows are put back after Replace, no copy is slow, and the uploader can delete."""
    ctx.text.plain = True


def uploader(service, deletes):
    """A custom uploader that is never sent anything. DELETES: it has a deletion URL."""
    return {'id': 'surface-uploader', 'label': 'Own uploader', 'provider': 'custom-http', 'credentials': {'mode': 'session', 'reference': None},
            'settings': {'requestUrl': service.endpoint + '/never', 'accepts': ['image', 'text', 'file'], 'requestMethod': 'POST', 'body': 'multipart',
                         'fileFormName': 'file', 'responseUrl': '{response}', 'deletionUrl': '{response}' if deletes else '', 'allowInsecureHttp': False,
                         'dataSecret': False, 'connectTimeoutMs': 1000, 'requestTimeoutMs': 30000,
                         **{name: [] for name in ('arguments', 'headers', 'parameters', 'secrets')}, **{name: '' for name in ('data', 'errorMessage', 'thumbnailUrl')}}}


@recipe('page.notes', needs=('file-dialog-fallback',), timeout=600, red=_nothing_to_note)
def noted(ctx):
    """The notes under the album: what was added, what was left out, Replace the earlier 2, Adding 2 images…, and no deletion URL."""
    from tools.lab.surface_driver.fixtures.resident import identity
    from tools.lab.surface_driver.target import qcodes
    with text.lane(ctx) as scope:
        ctx.fixture('file-dialog-fallback')
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items, proofs, ctx.text.plain = in_history(ctx, files(ctx, scope, 2), service), text.Proofs(ctx), False
        new = files(ctx, scope, 4, first=3)
        ctx.break_here()
        plain = ctx.text.plain
        ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in items]})
        open_album(ctx)
        ctx.wait(lambda: len(composer(ctx)['rows']) == 2, 'the window shows the two earlier pictures')

        def noted_as(words, shown_by, label, pid=None):
            time.sleep(1)
            ctx.frame(label, **({} if pid else {'window': 'album'}))
            with proofs.block('page.notes', shown_by, label):
                ctx.wait(lambda: says(ctx, words, 'album', pid), 'the album window says: ' + words, timeout=3 if ctx.red else 10)
        empty = scope.root + '/album/empty.png'
        scope.write(empty, picture(5) if plain else b'')
        composer(ctx, 'add', paths=[new[0]['path'], new[1]['path'], empty])
        noted_as('Added 2 items (4 total).', 'the window says that two pictures were added and how many there are now', 'added-and-left-out')
        noted_as('1 left out: empty.png (empty).', 'the window names the file that was left out, with the reason', 'left-out')

        before = draft_now(ctx)
        ctx.click('text:Replace the earlier 2', window='album')
        ctx.wait(lambda: len(draft_now(ctx)['rows']) == len(before['rows']) - 2, 'the earlier two are taken out')
        if plain:
            put(ctx, before)
        ctx.frame('earlier-replaced', window='album')
        now = [r['sha256'] for r in draft_now(ctx)['rows']]
        with proofs.block('page.notes', 'Replace the earlier 2 leaves only the pictures that were added last', 'earlier-replaced'):
            ctx.expect(now == [i['sha256'] for i in new[:2]], 'the album holds the two new pictures only; it holds %d' % len(now))

        # put.gd is held still for a moment, so that copying takes longer than the 400 ms after which the window says so.
        # Meanwhile only the window's own process may be asked for anything: put.gd itself would not answer.
        resident, window, count = identity(scope)['pid'], ctx.geometry('album')['pid'], len(now)
        ctx.expect(window != resident, 'the album window has a process of its own')

        def held():
            if not plain:
                ctx.shell('kill -STOP %d' % resident)
            ctx.target.key(qcodes('Return'))
        try:
            add_by_chooser(ctx, scope, [i['path'] for i in new[2:]], confirm=held)
            noted_as('Adding 2 images…', 'the window says that two images are being added while they are copied', 'adding', pid=window)
        finally:
            ctx.shell('kill -CONT %d' % resident, cleanup=True)
        ctx.wait(lambda: len(composer(ctx)['rows']) == count + 2, 'the two images are in the album afterwards', timeout=30)
        ctx.wait(lambda: not says(ctx, 'Adding 2 images…', 'album'), 'the note about adding goes away')

        own = uploader(service, deletes=plain)
        scope.patch({'profiles': [service.profile, own]})
        change_draft(ctx, lambda draft: draft.update(profileId=own['id']))
        ctx.wait(lambda: composer(ctx)['destination'].get('profileId') == own['id'], 'the album goes to the custom uploader')
        noted_as("This uploader has no deletion URL, so put.gd can't delete the album later.",
                 "the window says that put.gd can't delete the album later when the uploader has no deletion URL", 'no-deletion-url')
        proofs.end()
        ctx.note('added, left out, Replace the earlier 2, Adding 2 images… and no deletion URL, each read in the album window')


# In put.gd's own records this one upload went to Proton Drive. The file itself lies on the server of this check: no account is needed.
FROM_PROTON = '''import json, sqlite3, sys
from pathlib import Path
base = Path(sys.argv[1], 'putgd', 'history.sqlite').resolve()
assert not base.is_relative_to(Path.home() / '.local')
db, changed = sqlite3.connect(base, timeout=10), 0
for table in ('operations', 'history', 'item_state'):
    for key, data in db.execute('SELECT id, data FROM ' + table).fetchall():
        value = json.loads(data)
        if key in sys.argv[2:] and ((value.get('receipt') or {}).get('destination') or {}).get('providerId'):
            value['receipt']['destination']['providerId'] = 'proton-drive'
            db.execute('UPDATE %s SET data=? WHERE id=?' % table, (json.dumps(value, separators=(',', ':'), ensure_ascii=False).encode(), key))
            changed += 1
db.commit()
print(changed)
'''


@recipe('page.privacy-warning', timeout=900, red=in_turn.red)
@in_turn.check
def private_elsewhere(ctx):
    """With Encrypt off the album warns, and names the picture that was uploaded encrypted and the one from Proton Drive. With Encrypt on it doesn't."""
    from tools.lab.surface_driver.recipes import settings_effects
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)

        def upload(name, number, encrypt=False):
            path = '%s/album/%d/%s' % (scope.root, number, name)      # a run that breaks things has each name twice
            scope.write(path, picture(number))
            return in_history(ctx, [dict(path=path, name=name)], service, encrypt)[0]
        secret, drive = upload('secret.png', 1, encrypt=True), upload('drive.png', 2)
        # The same two names, uploaded where anyone with the link can open them. Only a run that breaks things needs these.
        open_secret, open_drive = (upload('secret.png', 3), upload('drive.png', 4)) if ctx.red else (None, None)
        operation = ctx.call('history.detail', {'id': drive['id']})['operationId']

        def from_proton():
            changed = settings_effects._script(ctx, FROM_PROTON, settings_effects._data(ctx), drive['id'], operation)
            ctx.expect(int(changed) >= 1, "the second upload went to Proton Drive in put.gd's records")
        ctx._fixture_manager.scope.restart({}, before=from_proton)
        ctx.wait(lambda: ctx.call('ui.snapshot').get('operationsReady'), 'put.gd has started')

        def album(*items):
            throw_away(ctx)
            ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in items]})
            open_album(ctx)
            ctx.wait(lambda: len(composer(ctx)['rows']) == 2, 'the window shows both pictures')
            time.sleep(1)       # a click in the moment the window opens is lost on Hyprland
            ctx.expect(composer(ctx)['encrypt']['checked'], 'Encrypt is on by itself for a picture that was private')
            ctx.click('text:Encrypt', window='album')
            saved_draft(ctx, lambda d: d.get('encrypt') is False, 'Encrypt off is saved')

        def note(label, words, shows, gone=None):
            """The note with this LABEL can be read on the screen with these WORDS in it, and no note has the words GONE."""
            def seen():
                read = []

                def drawn():
                    read.append(history._label_drawn(ctx, 'album', label))
                    return history._has_words(read[-1], words) and not (gone and says(ctx, gone, 'album'))
                try:
                    ctx.wait(drawn, shows, timeout=10)
                finally:
                    in_turn.found(ctx, encrypt='on' if composer(ctx)['encrypt']['checked'] else 'off', the_note_on_the_screen=read[-1:])
            return seen
        album(secret, drive)
        names = ['page.privacy-warning']
        warning = "This album isn't encrypted. Anyone with the link can open it."
        encrypted = 'the album warns by name about a picture that was uploaded encrypted'
        in_turn.look(ctx, lambda: album(open_secret, drive), note(warning + '*', warning + ' secret.png was uploaded encrypted.', encrypted),
                     lambda: album(secret, drive), shows=encrypted, names=names)
        proton = 'the album warns by name about a picture that was uploaded to Proton Drive'
        in_turn.look(ctx, lambda: album(secret, open_drive), note(warning + '*', 'drive.png was uploaded to Proton Drive.', proton),
                     lambda: album(secret, drive), shows=proton, names=names)
        ctx.frame('warning', window='album')
        safe, no_warning = 'Encrypted. Only someone with the full link can open it.', 'with Encrypt on the album says that it is encrypted, and the warning is gone'
        in_turn.act(ctx, lambda: ctx.click('text:Encrypt', window='album'), note(safe, safe, no_warning, gone=warning), shows=no_warning, names=names)
        ctx.frame('encrypted', window='album')
        throw_away(ctx)
    # After the lane, which takes a miss inside it for a run that stopped too early.
    in_turn.end(ctx)


def two_places(ctx, scope, service):
    """A second destination on the same server, in its own folder. Both can show albums."""
    second = json.loads(json.dumps(service.profile))
    second.update(id=service.profile_id + '-2', label='Second place')
    second['settings']['objectPrefix'] = 'second/'
    scope.patch({'profiles': [service.profile, second]})
    for one in (service.profile_id, second['id']):
        revision = ctx.call('settings.get')['metadata']['observedRevision']
        job = ctx.call('setup.unlockCredentials', {'profileId': one, 'expectedRevision': revision})['setupId']
        ctx.wait(lambda: ctx.call('setup.inspect', {'id': job})['state'] != 'running', 'the credentials to load', timeout=30)
        tested(ctx, type(service)(profile_id=one))
    return second


def _stay_put(ctx):
    """Red: the album is sent to the first destination after the check saw the second one chosen."""
    change_draft(ctx, lambda draft: draft.update(profileId=ctx.text.first))


@recipe('page.destination', timeout=420, red=_stay_put)
def destination(ctx):
    """The album goes to the destination chosen under To; one that can't show albums is named, with the reason."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        second = two_places(ctx, scope, service)
        ctx.text.first = service.profile_id
        items = files(ctx, scope, 1)
        ctx.call('page.addToDraft', {'paths': [items[0]['path']]})
        open_album(ctx)
        time.sleep(1)       # a click in the moment the window opens is lost on Hyprland, and the keys went to the title
        history._click_window_node(ctx, 'album', {'role': 'combo box'})     # Qt 6.4 names it by its choice
        ctx.wait(lambda: ctx.accessible({'owned': True, 'visible': True, 'name': 'Second place (S3)'}), 'the list with the second destination opens', timeout=8)
        ctx.keys('Home', 'Down', 'Return')
        saved_draft(ctx, lambda d: d.get('profileId') == second['id'], 'the second destination is saved')
        ctx.frame('second-destination', window='album')
        ctx.break_here()
        link = share(ctx, scope)
        # The window looks the same in a failure run, so this file tells them apart. The link itself is secret.
        proofs, there = text.Proofs(ctx), '/second/' in link
        text.keep(ctx, 'shared-to.json', json.dumps({'chosen': 'second/', 'folder in the shared link': 'second/' if there else 'none, or another one'}).encode())
        proofs.nothing([] if there else ['it is on another'], 'page.destination', 'the album is on the destination that was chosen', 'compared/shared-to.json')
        ctx.expect(not album_truth.differences(shared(ctx, scope, link), '', items), 'and holds the picture')

        # A destination that can't show albums: where captures go by default, and then the album's own.
        litter = {**{k: v for k, v in second.items() if k not in ('settings', 'credentials', 'encrypt')}, 'id': 'surface-litter', 'label': 'Litter place',
                  'provider': 'litterbox', 'credentials': {'mode': 'session', 'reference': None},
                  'settings': {'apiUrl': 'http://127.0.0.1:9/resources/internals/api.php', 'expiry': '1h', 'connectTimeoutMs': 1000, 'requestTimeoutMs': 1000}}
        scope.patch({'profiles': [service.profile, second, litter],
                     'captureDefaults': {'destination': 'upload', 'profileId': service.profile_id if ctx.red else litter['id'], 'publicationMode': 'default'}})
        ctx.call('page.addToDraft', {'paths': [items[0]['path']]})
        open_album(ctx)
        time.sleep(1)
        ctx.frame('goes-elsewhere', window='album')

        def told(words, label, right):
            """RIGHT holds now. In a red run nothing is wrong with the destination, so the window has nothing to say."""
            with proofs.block('page.destination', words, label):
                ctx.wait(right, words, timeout=3 if ctx.red else 10)
        told('the window says why the usual destination is not used', 'goes-elsewhere',
             lambda: says(ctx, "Litter place (Litterbox) can't show an album, so this album goes to", 'album'))
        change_draft(ctx, lambda draft: draft.update(profileId=service.profile_id if ctx.red else litter['id']))
        saved_draft(ctx, lambda d: d.get('profileId') == (service.profile_id if ctx.red else litter['id']), 'the album has another destination')
        time.sleep(1)
        ctx.frame('cannot-show-it', window='album')
        told("the window says that the album's own destination can't show it, and Share is off", 'cannot-show-it',
             lambda: says(ctx, "Litter place (Litterbox) can't show an album any more", 'album') and not composer(ctx)['shareEnabled'])
        proofs.end()
        history._click_window_node(ctx, 'album', {'role': 'combo box'})
        ctx.wait(lambda: ctx.accessible({'owned': True, 'visible': True, 'name': "Litter place*(can't show pages)"}), 'the list marks it', timeout=8)
        ctx.frame('list-of-destinations')
        ctx.keys('Esc')


@recipe('sensitive.page-item', timeout=480, red=_send_it_open)
def private_item(ctx):
    """An album with a private picture asks first: Cancel shares nothing and keeps the album, Redact and continue shares it covered."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        ctx.text.open = False
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        page = ctx.fixture('proof-page')
        page.up()
        x, y, w, h = page.show(lines=private_lines(), font='Sans 24')
        text.click_page(ctx, page, (x, y, w, h))
        shown = ctx.target.capture_image(0).convert('RGB').crop((x - text.EDGE, y - text.EDGE, x + w + text.EDGE, y + h + text.EDGE))
        out = io.BytesIO()
        shown.save(out, 'PNG')
        scope.write(scope.root + '/private.png', out.getvalue())
        page.quit()
        ctx.call('page.addToDraft', {'paths': [scope.root + '/private.png']})
        change_draft(ctx, lambda draft: draft['rows'][0].update(caption='who to ask'))
        open_album(ctx)
        ctx.break_here()
        before = writes(ctx, scope, service)
        ctx.click('text:Share album', window='album')
        appears(ctx, 'sensitive', 'the panel before sharing')
        ctx.frame('album-panel')
        ctx.click('text:Cancel', window='sensitive')
        gone(ctx, 'sensitive', 'the panel to close')
        draft = saved_draft(ctx, lambda d: len(d['rows']) == 1, 'the album stays after Cancel')
        ctx.expect(draft['rows'][0]['caption'] == 'who to ask' and writes(ctx, scope, service) == before, 'Cancel shares nothing')
        open_album(ctx)
        ctx.wait(lambda: composer(ctx)['shareEnabled'], 'the album can be shared again', timeout=15)
        mark = text.sentinel(scope)
        ctx.click('text:Share album', window='album')
        appears(ctx, 'sensitive', 'the panel again')
        ctx.click('text:' + ('Continue without redacting' if ctx.text.open else 'Redact and continue'), window='sensitive')
        link = ctx.wait(lambda: (c if (c := text.clipboard(scope)) not in (None, mark) else None), 'the album link', timeout=45).decode()
        got = shared(ctx, scope, link)
        proofs = text.Proofs(ctx)
        proofs.nothing(judged(shown, text.pixels(got['items'][0]['data'])), 'sensitive.page-item', 'the picture in the shared album hides the address and nothing else',
                       'compared/album-1-item-1.png')
        ctx.expect(got['items'][0]['caption'] == 'who to ask', 'the album keeps its caption')

        ctx.call('page.addToDraft', {'paths': [scope.root + '/private.png']})
        open_album(ctx)
        ctx.wait(lambda: composer(ctx)['shareEnabled'], 'the next album can be shared', timeout=15)
        mark = text.sentinel(scope)
        if ctx.text.open:
            _turn_check_off(ctx)
        before, words = writes(ctx, scope, service), 'an album with a private picture is asked about before it is shared'
        ctx.click('text:Share album', window='album')
        with proofs.block('sensitive.page-item', words, 'next-album'):
            try:
                ctx.wait(lambda: ctx.windows({'title': WINDOWS['sensitive']}) and writes(ctx, scope, service) == before, words, timeout=20 if ctx.text.open else 45, interval=.3)
            finally:
                ctx.frame('next-album')
        proofs.end()
        ctx.click('text:Continue without redacting', window='sensitive')
        link = ctx.wait(lambda: (c if (c := text.clipboard(scope)) not in (None, mark) else None), 'the link of the next album', timeout=45).decode()
        ctx.expect(text.pixels(shared(ctx, scope, link)['items'][0]['data']).tobytes() == shown.tobytes(),
                   'Continue without redacting shares the picture as it is')
        ctx.note('Cancel shared nothing and kept the album; Redact and continue covered the address; Continue without redacting left it')


def cancel_an_album(ctx, scope, service, title, rows):
    """An album cancelled on its way to a server that doesn't answer; its History ID."""
    from types import SimpleNamespace
    from tools.lab.surface_driver.fixtures.destinations import control
    place = SimpleNamespace(root=service.credentials_file.rsplit('/', 1)[0], python=scope.python)
    control(place, stallSeconds=60)
    try:
        operation = text.begin(ctx, 'page.share', {'items': [{'historyId': i['id'], 'caption': i['caption']} for i in rows], 'title': title,
                                            'profileId': service.profile_id, 'sensitiveText': 'report'})['operationId']
        ctx.wait(lambda: ctx.call('operation.inspect', {'id': operation}).get('phase') not in ('queued', 'building_page'), 'the album on its way')
        ctx.call('operation.cancel', {'id': operation})
        ctx.expect(history._settle(ctx, operation)['state'] == 'cancelled', 'the album was cancelled')
    finally:
        control(place, stallSeconds=0)
    return next(r['id'] for r in ctx.call('history.list', {'limit': 20})['records'] if r.get('operationId') == operation)


@recipe('history.edit-page', timeout=900, red=_undo_each_step)
def back_from_history(ctx):
    """Edit album on an album that failed before it was built and on one that was cancelled: title, captions and order are back."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items, wrong = in_history(ctx, files(ctx, scope, 2), service), []
        items[0]['caption'] = 'a caption'
        path, _ = written(scope, 'private.png', private_lines(), 1)
        private = dict(name='private.png', path=path, caption='asked about', sha256='')
        ctx.break_here()

        def begun(title, rows):
            return text.begin(ctx, 'page.share', {'items': [{'historyId': i['id'], 'caption': i['caption']} for i in rows], 'title': title, 'sensitiveText': 'report'})['operationId']

        def back(what, title, rows):
            """Select the newest album row, click Edit album, and look at the album that comes back."""
            history._focus_items(ctx)
            ctx.keys('End', 'Home')
            ctx.wait(lambda: history._nodes(ctx, name='Edit album'), what + ' offers Edit album')
            ctx.frame(what.replace(' ', '-'), window='history')
            step(ctx, wrong, what, lambda: ctx.click('text:Edit album', window='history'),
                 lambda d: d['title'] == title and captions(d) == [(i['name'], i['caption']) for i in rows])
            appears(ctx, 'album', 'the album window with ' + what)
            ctx.frame(what.replace(' ', '-') + '-back', window='album')
            throw_away(ctx)

        # The check of a private picture holds the album; its file goes away meanwhile, so the album can't be built.
        operation = text.begin(ctx, 'upload.files', {'paths': [path], 'profileId': service.profile_id, 'sensitiveText': 'report'})['operationId']
        found = ctx.wait(lambda: (s if (s := ctx.call('operation.inspect', {'id': operation})).get('phase') == 'sensitive_text_found' else None), 'the check of the private picture', timeout=45)
        ctx.call('operation.decide', {'id': operation, 'choice': 'upload', 'prompt': found['sensitive']['prompt']})
        history._settle(ctx, operation)
        private['id'] = next(r['id'] for r in ctx.call('history.list', {'limit': 5})['records'] if r.get('operationId') == operation)
        rows = [private, items[0]]
        operation = begun('Unbuilt', rows)
        found = ctx.wait(lambda: (s if (s := ctx.call('operation.inspect', {'id': operation})).get('phase') == 'sensitive_text_found' else None), 'the check before the album', timeout=45)
        lose_copies(ctx, scope, items[0])
        ctx.call('operation.decide', {'id': operation, 'choice': 'upload', 'prompt': found['sensitive']['prompt']})
        state = history._settle(ctx, operation)
        ctx.expect(state['state'] == 'failed', 'the album fails while it is being built, not ' + state['state'])
        history._open(ctx)
        back('an album that failed', 'Unbuilt', rows)

        rows = [items[1]]
        cancel_an_album(ctx, scope, service, 'Unsent', rows)
        history._open(ctx)
        # History leaves cancelled items out until they are asked for.
        # Not by its menu: on Hyprland the album window, closed by now, still counts as a second owner of that menu.
        ctx.view('ui.history', {'action': 'setFilter', 'key': 'includeCanceled', 'value': 'true'})
        ctx.wait(lambda: history._state(ctx)['rows'] == 5, 'History lists the cancelled album')
        back('a cancelled album', 'Unsent', rows)
        text.keep(ctx, 'what-came-back.txt', ('\n'.join(ctx.text.looked) + '\n').encode())
        text.one_proof(ctx, wrong, 'history.edit-page', 'Edit album brings back the title, the captions and the order', 'compared/what-came-back.txt')
        ctx.note('an album that failed before it was built and a cancelled one came back with title, captions and order')


def _leave_the_copy(ctx):
    """Red: a picture is taken out of the album again before it is shared, and the other one keeps its copy, so it can still go into one."""
    ctx.text.remove, ctx.text.less = False, True


@recipe('history.inspector-share-page', 'history.page-unavailable', timeout=600, red=_leave_the_copy)
def from_the_details_menu(ctx):
    """One picture goes into an album from its details; afterwards neither the album nor the picture without a copy can."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        item, = in_history(ctx, files(ctx, scope, 1), service)
        proofs, ctx.text.remove, ctx.text.less = text.Proofs(ctx), True, False
        ctx.break_here()
        history._open(ctx)
        history._focus_items(ctx)
        ctx.keys('Ctrl+A')
        ctx.wait(lambda: item['id'] in history._state(ctx)['selectedIds'], 'the picture is selected in History')
        ctx.click('historyInspectorMore', window='history')
        ctx.frame('details-menu')
        ctx.click('text:Make an album', window='historyInspectorMenu')
        appears(ctx, 'album', 'the album window after Make an album in the details menu')
        ctx.wait(lambda: [r['name'] for r in composer(ctx).get('rows', [])] == [item['name']], 'the album holds that picture')
        composer(ctx, 'close')
        gone(ctx, 'album', 'the album window to close')
        other, = in_history(ctx, files(ctx, scope, 1, first=2), service)
        history._open(ctx)
        history._focus_items(ctx)
        ctx.keys('End', 'Home')
        ctx.wait(lambda: history._state(ctx)['selectedIds'] == [other['id']], 'the second picture is selected in History')
        ctx.click('historyInspectorMore', window='history')
        ctx.frame('details-menu-unfinished')
        # By the keys: on Hyprland the album window, closed by now, still counts as a second owner of this menu, so no row can be clicked.
        ctx.keys('Up')      # from no row at all to the last one
        ctx.wait(lambda: any(any((n.get('states') or {}).get(s) for s in ('focused', 'selected'))
                             for n in history._nodes(ctx, name='Add to unfinished album', role='menu item')),
                 'the arrow key chose Add to unfinished album in the details menu')
        ctx.keys('Return')
        appears(ctx, 'album', 'the album window after Add to unfinished album in the details menu')
        ctx.wait(lambda: names(composer(ctx)) == [item['name'], other['name']], 'the album holds both pictures')
        if ctx.text.less:
            now = draft_now(ctx)
            put(ctx, {**now, 'rows': now['rows'][:1]})
        page = shared(ctx, scope, share(ctx, scope))
        with proofs.block('history.inspector-share-page', 'the album on the server holds the pictures added from their details', 'compared/album-1.txt'):
            ctx.expect([i['sha256'] for i in page['items']] == [item['sha256'], other['sha256']], 'the album on the server holds both pictures')

        if ctx.text.remove:
            lose_copies(ctx, scope, other)
        gone(ctx, 'album', 'the album window to close after sharing')
        select_all(ctx, 2)
        with proofs.block('history.page-unavailable', 'an album and a picture without a copy cannot go into an album, and put.gd says so', 'nothing-for-an-album'):
            button = ctx.wait(lambda: history._nodes(ctx, **album_button(ctx)), 'the button for the two selected rows')
            ctx.expect(not any(n['enabled'] for n in button), 'Make an album is off')
            ctx.expect(bool(history._nodes(ctx, **album_button(ctx), description='None of the selected items can go in an album.')),
                       'and says that none of the selected items can go in an album')
            reasons = [ctx.call('history.detail', {'id': i})['pageAddable'].get('reason') for i in (album_row(ctx)['id'], other['id'])]
            ctx.expect(all(reasons), 'put.gd says why neither the album nor the picture without a copy can go into an album')
            ctx.frame('nothing-for-an-album', window='history')
        proofs.end()


# ------------------------------------------------------------------ the same through the agent tools

def tool(ctx, name, **arguments):
    reply = ctx.mcp(name, arguments)
    ctx.expect(reply.get('ok') is True, 'the agent tool ' + name + ' answers: ' + str((reply.get('error') or {}).get('code', '')))
    return reply['result']


@recipe('mcp.share-page', 'mcp.inspect-page', timeout=480, red=_share_another)
def shared_by_an_agent(ctx):
    """share_page with a title, captions and an order, readable and encrypted; inspect_page says what the server holds."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items, wrong, told, proofs = in_history(ctx, files(ctx, scope, 3), service), [], [], text.Proofs(ctx)
        older = earlier_album(ctx, scope, service, items)
        earlier = album_row(ctx)['id'] if older else None
        items.reverse()
        items[0]['caption'], items[2]['caption'] = 'from an agent', 'two\nlines'
        ctx.text.other = False
        ctx.break_here()
        other, answers = ctx.text.other, []
        for secret in (False, True):
            what, title = 'encrypted' if secret else 'readable', 'By an agent %d' % random.SystemRandom().randrange(100, 999)
            given = [{'history_id': i['id'], **({'caption': 'something else' if other else i['caption']} if i['caption'] else {})} for i in items]
            operation = tool(ctx, 'share_page', items=given[:2] if other else given, title='Not this' if other else title, profile_id=service.profile_id,
                             encrypt=secret is not other)['operationId']
            ctx.expect(history._settle(ctx, operation)['state'] == 'completed', 'share_page shares the album')
            row = ctx.wait(lambda: (r if (r := album_row(ctx)).get('operationId') == operation else None), 'the album of the agent in History')
            html, page = download(ctx, scope, link_of(row)), shared(ctx, scope, copied_link(ctx, scope, row))
            found = album_truth.differences(page, title, items)
            if page['encrypted'] is not secret:
                found.append('the server has it ' + ('encrypted' if page['encrypted'] else 'readable'))
            if bool(unreadable(ctx, scope, link_of(row), [title])) is secret:
                found.append("whoever reads the server's files " + ('can' if secret else "can't") + ' read the title')
            wrong += [what + ': ' + w for w in found]
            if older and not secret:
                proofs.refuses(older, lambda page: album_truth.differences(page, title, items), 'mcp.share-page')
            # In a failure run the agent asks for the earlier album instead.
            seen = tool(ctx, 'inspect_page', id=earlier if other else row['id'])
            answers.append((what, described(seen)))
            told += [what + ': ' + part for part in unlike(seen, page, len(html), [i['id'] for i in items])]
        for what, answer in answers:
            text.keep(ctx, 'inspected-' + what + '.txt', answer)
        text.evidence_frame(ctx, scope)
        proofs.nothing(wrong, 'mcp.share-page', 'both albums are on the server with the title, the captions, the order and the encryption the agent gave', 'compared/album-1.txt')
        proofs.nothing(told, 'mcp.inspect-page', 'inspect_page says what is in the album on the server', 'compared/inspected-readable.txt')
        proofs.end()
        ctx.note('two albums of three pictures shared with share_page, one encrypted; title, captions, order, encryption and sizes of inspect_page are those of the server')


def unlike(seen, page, size, identities):
    """What inspect_page's answer SEEN says otherwise than PAGE, the album read from the server in a file of SIZE bytes."""
    of = lambda items, *keys: [tuple(i.get(k) for k in keys) for i in items]
    pairs = {'title': (seen['title'], page['title']), 'encryption': (seen['encrypted'], page['encrypted']),
             'items': (of(seen['items'], 'name', 'sha256'), of(page['items'], 'name', 'sha256')),
             'captions': (of(seen['items'], 'caption'), of(page['items'], 'caption')),
             'History IDs': ([i.get('historyId') for i in seen['items']], identities),
             'sizes': (([i['size'] for i in seen['items']], seen['contentBytes'], seen['pageBytes']),
                       ([len(i['data']) for i in page['items']], page['bytes'], size))}
    return [part for part, (got, right) in pairs.items() if got != right]


@recipe('mcp.page-draft', 'mcp.page-add-to-draft', timeout=600, red=_undo_each_step)
def drafted_by_an_agent(ctx):
    """page_draft get, add (from History and from this computer), set and discard; the album is then shared at that revision."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items, added, wrong, proofs = files(ctx, scope, 3), [], [], text.Proofs(ctx)
        in_history(ctx, items[:2], service)
        look = lambda ctx: {'title': '', 'rows': [], **tool(ctx, 'page_draft', action='get')['draft']}
        hold = lambda *rows: lambda d: [(r['name'], r['sha256'], r.get('caption', '')) for r in d['rows']] == [(i['name'], i['sha256'], i['caption']) for i in rows]
        ctx.expect(look(ctx)['rows'] == [], 'there is no unfinished album yet')
        ctx.break_here()
        step(ctx, added, 'add with history_ids', lambda: tool(ctx, 'page_draft', action='add', history_ids=[i['id'] for i in items[:2]]), hold(*items[:2]), look)
        step(ctx, added, 'add with paths', lambda: tool(ctx, 'page_draft', action='add', paths=[items[2]['path']]), hold(*items), look)
        open_album(ctx)
        ctx.wait(lambda: says(ctx, items[2]['name'], 'album'), 'the window shows the same album')
        ctx.frame('put-in-by-an-agent', window='album')

        def change():
            now = tool(ctx, 'page_draft', action='get')
            now['draft']['title'] = 'Set by an agent'
            now['draft']['rows'].reverse()
            now['draft']['rows'][0]['caption'] = 'the last is the first'
            tool(ctx, 'page_draft', action='set', draft=now['draft'], revision=now['revision'])
        items.reverse()
        items[0]['caption'] = 'the last is the first'
        step(ctx, wrong, 'set', change, lambda d: d['title'] == 'Set by an agent' and hold(*items)(d), look)
        ctx.wait(lambda: says(ctx, 'the last is the first', 'album'), 'the window shows the caption')
        ctx.frame('set-by-an-agent', window='album')
        composer(ctx, 'close')
        gone(ctx, 'album', 'the album window to close')
        operation = tool(ctx, 'share_page', expect_revision=tool(ctx, 'page_draft', action='get')['revision'])['operationId']
        ctx.expect(history._settle(ctx, operation)['state'] == 'completed', 'the unfinished album is shared')
        wrong += ['the album on the server: ' + w for w in album_truth.differences(shared(ctx, scope, copied_link(ctx, scope, album_row(ctx))), 'Set by an agent', items)]
        tool(ctx, 'page_draft', action='add', history_ids=[items[1]['id']])
        step(ctx, wrong, 'discard', lambda: tool(ctx, 'page_draft', action='discard'), lambda d: not d['rows'], look)
        proofs.nothing(added, 'mcp.page-add-to-draft', 'the unfinished album holds what the agent added, from History and from this computer', 'put-in-by-an-agent')
        proofs.nothing(wrong, 'mcp.page-draft', 'the unfinished album has the title, the caption and the order the agent set, and is empty after discard', 'set-by-an-agent')
        proofs.end()
        ctx.note('add from History and from this computer, set with a title, a caption and another order, share and discard; the album was opened from the server')


@recipe('mcp.page-composer', timeout=1200, red=_undo_each_step)
def driven_by_an_agent(ctx):
    """Every action of drive_page_composer: the saved album and the window follow each one, and the album on the server is the outcome."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        second = two_places(ctx, scope, service)
        items, wrong, proofs = files(ctx, scope, 6), [], text.Proofs(ctx)
        one, two, three, four, five, six = items
        in_history(ctx, items[:5], service)
        older = earlier_album(ctx, scope, service, [three, two])
        ctx.break_here()
        undo = getattr(ctx.text, 'undo', False)

        def drive(action, **fields):
            return tool(ctx, 'drive_page_composer', action=action, **fields)

        def window(what, act, opposite, there):
            """The album window must be open (THERE) or closed after ACT."""
            shown = lambda: bool(ctx.windows({'title': WINDOWS['album']}))
            act()
            if undo:
                ctx.wait(lambda: shown() is there, what + ', before it is undone')
                opposite()
                ctx.wait(lambda: shown() is not there, what + ' undone')
            try:
                ctx.wait(lambda: shown() is there, what, timeout=2 if undo else 10)
            except RecipeFailed:
                wrong.append(what)
                act()
            else:
                if undo:
                    ctx.blocked('the check says yes without: ' + what)

        def does(action, wanted, what=None, **fields):
            step(ctx, wrong, what or action, lambda: drive(action, **fields), wanted)
            state, saved = drive('inspect'), draft_now(ctx)
            if (state['title'], captions(state)) != (saved['title'], captions(saved)):
                text.not_broken(ctx, 'inspect after ' + action)
                wrong.append('inspect after ' + action)
        rows = lambda *given: lambda d: names(d) == [i['name'] for i in given]
        opened, closed = lambda: drive('open'), lambda: drive('close')
        window('open', opened, closed, True)
        ctx.expect(drive('inspect')['rows'] == [], 'inspect says the album is empty')
        does('add', rows(one), 'add with history_ids', history_ids=[one['id']])
        does('add', rows(one, six), 'add with paths', paths=[six['path']])
        # put.gd deletes its copy of an image from this computer with the row, so that row can't be put back in a failure run.
        drive('remove', index=1)
        # What an undone add leaves behind isn't "earlier" any more, so the note is asked for with a new one.
        drive('add', history_ids=[two['id']])
        does('replaceEarlier', rows(two), confirm=True)
        does('add', rows(two, three, four, five), 'add with three history_ids', history_ids=[three['id'], four['id'], five['id']])
        does('move', rows(three, four, five, two), from_index=0, to_index=3)
        three['caption'] = 'typed by an agent'
        does('caption', lambda d: d['rows'][0].get('caption') == three['caption'], index=0, text=three['caption'])
        does('title', lambda d: d['title'] == 'Driven', text='Driven')
        ctx.frame('driven', window='album')
        asked = drive('remove', index=0)
        ctx.expect('confirm' in asked and names(draft_now(ctx))[0] == three['name'], 'a row with a caption is only removed after a yes')
        does('remove', rows(three, five, two), index=1)
        lose_copies(ctx, scope, five)
        closed()
        opened()
        does('removeUnavailable', rows(three, two))
        does('destination', lambda d: d.get('profileId') == second['id'], profile_id=second['id'])
        does('encrypt', lambda d: d.get('encrypt') is True, on=True)
        ctx.frame('ready-to-share', window='album')
        if undo:
            change_draft(ctx, lambda draft: draft.update(title='Not this', encrypt=False))
            ctx.wait(lambda: drive('inspect')['title'] == 'Not this', 'the window to follow')
        ctx.expect(history._settle(ctx, drive('share')['operationId'])['state'] == 'completed', 'share shares the album')
        row = album_row(ctx)
        page = shared(ctx, scope, copied_link(ctx, scope, row))
        wrong += ['share: ' + w for w in album_truth.differences(page, 'Driven', [three, two])]
        if '/second/' not in link_of(row) or not page['encrypted']:
            wrong.append('share: it is not encrypted on the second destination')
        if older:
            proofs.refuses(older, lambda page: album_truth.differences(page, 'Driven', [three, two]), 'mcp.page-composer')
        gone(ctx, 'album', 'the album window to close after sharing')

        title = 'Not this' if undo else 'Driven'
        step(ctx, wrong, 'editPage as new', lambda: drive('editPage', id=row['id'], as_new=True),
             lambda d: d['title'] == title and captions(d) == [(i['name'], i['caption']) for i in (three, two)])
        window('close', closed, opened, False)
        ctx.expect(bool(draft_now(ctx)['rows']), 'close keeps the album')
        opened()
        ctx.expect('confirm' in drive('discard') and draft_now(ctx)['rows'], 'an album with a title is only discarded after a yes')
        does('discard', lambda d: not d['rows'] and not d['title'], confirm=True)
        closed()
        cancelled = cancel_an_album(ctx, scope, service, 'Unsent', [three])
        step(ctx, wrong, 'editPage of a cancelled album', lambda: drive('editPage', id=cancelled), lambda d: d['title'] == 'Unsent' and rows(three)(d))
        ctx.frame('back-in-the-window', window='album')
        proofs.nothing(wrong, 'mcp.page-composer', 'the album window and the album on the server follow every action of the agent', 'driven')
        proofs.end()
        ctx.note('all 15 actions; the album shared with it is encrypted, on the destination chosen, with that title, caption and order')


def written(scope, name, lines, private):
    """A picture of LINES with one private line, and its pixels."""
    from PIL import Image, ImageDraw, ImageFont
    font = scope.python('import subprocess\nprint(subprocess.run(["fc-match","-f","%{file}","DejaVu Sans"],capture_output=True,text=True).stdout)')
    image = Image.new('RGB', (760, 3 * 60 + 2 * text.EDGE), 'white')
    draw = ImageDraw.Draw(image)
    face = ImageFont.truetype(io.BytesIO(text.read_file(scope.ctx, font.strip())), 30)
    for index, line in enumerate(lines):
        draw.text((40, text.EDGE + 60 * index + 10), line, fill='black', font=face)
    out = io.BytesIO()
    image.save(out, 'PNG')
    scope.write(scope.root + '/' + name, out.getvalue())
    return scope.root + '/' + name, image


def _decide_otherwise(ctx):
    """Red: each decision sent is another one, and the saved reports are cleared before anybody lists them."""
    ctx.text.other = True


@recipe('mcp.decide-upload', 'mcp.false-alarm', 'mcp.false-alarm-list', timeout=420, red=_decide_otherwise)
def decided_by_an_agent(ctx):
    """An agent reads what was found, saves a false alarm and decides; the server gets what it decided."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service, wrong, proofs = server(ctx, scope, 'region'), [], text.Proofs(ctx)
        ctx.text.other = False
        ctx.break_here()
        other = ctx.text.other
        for choice, instead in (('redact_upload', 'upload'), ('upload', 'redact_upload'), ('cancel', 'upload')):
            path, shown = written(scope, choice[:3] + '.png', private_lines(), 1)     # a longer name counts as a part of the secret link
            before = writes(ctx, scope, service)
            operation = text.begin(ctx, 'upload.files', {'paths': [path], 'profileId': service.profile_id, 'sensitiveText': 'report'})['operationId']
            found = ctx.wait(lambda: (s if (s := tool(ctx, 'get_operation', id=operation)).get('phase') == 'sensitive_text_found' else None),
                             'the check to wait for a decision', timeout=45)['sensitive']
            ctx.expect(found['found'].get('email') == 1 and found['complete'], 'the agent is told that one address was found')
            ctx.expect(writes(ctx, scope, service) == before, 'nothing is sent before the decision')
            if choice == 'cancel':
                ctx.expect(tool(ctx, 'report_false_alarm', id=operation)['saved'] is True, 'report_false_alarm answers')
                if other:
                    ctx.call('logs.clear')
                for name, reports, words in (
                        ('mcp.false-alarm', ctx.call('diagnostics.falseAlarms')['reports'], 'put.gd keeps the report that the agent saved about this picture'),
                        ('mcp.false-alarm-list', tool(ctx, 'list_false_alarm_reports')['reports'], 'the agent tool lists that report, and no other')):
                    found_there = [(r['operationId'], r['found'].get('email')) for r in reports]
                    text.keep(ctx, name + '.txt', ('%d reports; %d about this picture with one address\n' % (len(reports), found_there.count((operation, 1)))).encode())
                    with proofs.block(name, words, 'compared/' + name + '.txt'):
                        ctx.expect(found_there == [(operation, 1)], 'there is one report, about this picture; %d are there' % len(reports))
            tool(ctx, 'decide_upload', id=operation, choice=instead if other else choice, prompt=found['prompt'])
            history._settle(ctx, operation)
            if choice == 'cancel':
                if writes(ctx, scope, service) != before:
                    wrong.append('cancel: the picture went to the server')
                continue
            row = next(r for r in ctx.call('history.list', {'limit': 5})['records'] if r.get('operationId') == operation)
            got = text.pixels(download(ctx, scope, link_of(row)))
            text.keep_picture(ctx, choice + '-on-the-server.png', got)
            wrong += [choice + ': ' + w for w in (judged(shown, got) if choice == 'redact_upload' else [] if got.tobytes() == shown.tobytes() else ['the picture changed'])]
        text.evidence_frame(ctx, scope)
        proofs.nothing(wrong, 'mcp.decide-upload', 'the server has what the agent decided, and nothing after a cancel', 'compared/redact_upload-on-the-server.png')
        proofs.end()
        ctx.note('redact_upload covered the address, upload sent the picture as it was, cancel sent nothing; the false alarm is on the list')


# ------------------------------------------------------------------ Settings that change what is uploaded

def _undo_settings(ctx):
    """Red: right before each capture, what the clicks in Settings had just saved is another choice."""
    ctx.text.undo = True


def leave_settings(ctx):
    """Close Settings with its own button. While it is open its "Capture region" row hides the selector of that name."""
    ctx.click('windowClose', window='settings')
    ctx.wait(lambda: not history._main_windows(ctx), 'Settings to close')


def page_up(ctx, page):
    """The page over the whole monitor again. Hyprland takes it out of full screen when Settings opens over it, and leaves it so."""
    page.up()
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        from tools.lab.surface_driver.recipes.editor import _hyprland
        window = 'address:' + ctx.geometry(page.role)['window_id']
        _hyprland(ctx, 'fullscreen({action="set",mode="fullscreen",window="%s"})' % window, 'fullscreenstate 2 2')


LABELS = {'card': 'Card numbers', 'key': 'Keys and tokens', 'list': 'My redaction list', 'email': 'Email addresses', 'phone': 'Phone numbers',
          'ip': 'IP addresses', 'name': 'My username and name'}
CHOICES = ('off', 'warn', 'redact')


def known_settings(ctx):
    """Where Settings' own names don't reach accessibility (Qt 6.4), these controls are found by their labels."""
    known = ctx.profile.get('settings', {}).get('live_controls')
    if known is None:
        return
    choice = lambda label: {'name': '*', 'role': 'combo box', 'label': label}
    # My redaction list is also the name of the section above.
    known.update({'sensitiveTextKind_' + kind: {**choice(label), 'under': 'Sensitive text'} for kind, label in LABELS.items()},
                 sensitiveTextCheck={'name': 'Check captures for sensitive text before uploading', 'role': 'check box'},
                 sensitiveTextApplyAll={'name': 'Apply to all kinds', 'role': '*'},
                 captureStyleEnabled={'name': 'Style screenshots', 'role': 'check box'},
                 captureStyleCorners={'name': 'Rounded corners', 'role': 'check box'}, captureStyleShadow={'name': 'Soft shadow', 'role': 'check box'},
                 captureStyleColor={'name': 'Backdrop color', 'role': '*button*'}, captureStyleColorEnd={'name': 'Gradient end color', 'role': '*button*'},
                 captureStyleLook=choice('Look'), captureStyleBackdrop=choice('Backdrop'), captureStylePadding=choice('Padding'))


@recipe('capture.sensitive-check', 'capture.sensitive-kinds', 'capture.sensitive-apply-all', desktop_drawn=True, timeout=1800, red=_undo_settings)
def check_settings(ctx):
    """The check turned on, every kind on Off, Warn and Redact automatically, and Apply to all kinds with each: the next capture shows it.

    One line per kind is on screen: asked about, covered without asking, or uploaded as it is."""
    if on_physical_desktop(ctx):
        # put.gd takes the name from the system's list of accounts, so no made-up one can be given to it.
        ctx.blocked("one of the kinds is the machine's own account name, which stands on the screen and in the kept pictures, "
                    'so this check only runs in a virtual machine')
    with text.lane(ctx, quickRedactTerms=['Zephyr Harbor']) as scope:
        service, first, single, every = server(ctx, scope, 'region'), [], [], []
        text.bind(ctx, scope, 'region', text.CHORD)
        known_settings(ctx)
        page, pick, proofs = ctx.fixture('proof-page'), random.SystemRandom(), text.Proofs(ctx)
        login = scope.python('import getpass\nprint(getpass.getuser())').strip()
        kinds = list(LABELS)
        ctx.text.undo = False
        ctx.break_here()
        saved = lambda: ctx.call('settings.get')['document']['preferences'].get('sensitiveTextCheck') or {}

        def outcome(wrong, what, wanted, instead, name=None):
            """One capture of a line per kind: what became of each, and in WRONG what should have been otherwise. A red run captures with INSTEAD saved."""
            chosen = saved()
            if ctx.text.undo:
                scope.patch({'preferences': {'sensitiveTextCheck': instead}})
            leave_settings(ctx)
            page_up(ctx, page)
            previous = (newest(ctx) or {}).get('id')
            lines = [login if kind == 'name' else 'Zephyr Harbor' if kind == 'list' else text_pages.value(kind, pick) for kind in kinds]
            shown, _ = capture(ctx, scope, page, apart(lines))
            asked = set()

            def ended():
                if ctx.windows({'title': WINDOWS['sensitive']}):
                    return 'asked'
                row = newest(ctx)
                return row if row and row['id'] != previous and link_of(row) else None
            row = ctx.wait(ended, 'the capture to be uploaded or asked about', timeout=60)
            if row == 'asked':
                found = ctx.call('operation.inspect', {'id': history._recent(ctx)[0]['id']})['sensitive']
                asked = {kind for kind, count in found['found'].items() if count}
                ctx.frame(what.replace(' ', '-') + '-asks', window='sensitive')
                ctx.click('text:Upload anyway', window='sensitive')
                gone(ctx, 'sensitive', 'the panel to close')
                row = uploaded(ctx, previous)
            got = text.pixels(download(ctx, scope, link_of(row)))

            def test(got):
                if got.size != shown.size:
                    return [what + ': the uploaded picture has another size than the capture']
                found = []
                for kind, band in zip(kinds, bands(shown.size, len(apart(kinds)))[::2], strict=True):
                    ink = _ink(shown, band)
                    covered = max(high for _, high in got.crop(ink).getextrema()) <= MARK
                    same = got.crop(ink).tobytes() == shown.crop(ink).tobytes()
                    was = 'redact' if covered else 'only partly covered' if not same else 'warn' if kind in asked else 'off'
                    if was != wanted[kind]:
                        found.append('%s: %s is %s, not %s' % (what, kind, was, wanted[kind]))
                return found
            wrong += test(got)
            if name:
                proofs.refuses(older, test, name)
            if ctx.text.undo:
                scope.patch({'preferences': {'sensitiveTextCheck': chosen}})
            settings.opened(ctx, 5)
            return got
        other = lambda choice: {'enabled': True, 'kinds': {kind: CHOICES[(CHOICES.index(v) + 1) % 3] for kind, v in choice.items()}}

        settings.opened(ctx, 5)
        settings.scroll_click(ctx, 'sensitiveTextCheck')
        ctx.wait(lambda: saved().get('enabled') is True, 'the check is on')
        settings.frame(ctx, 'check-on', 5)
        FIRST, SINGLE, EVERY = (('capture.sensitive-check', 'with the check just turned on, a capture is treated as the user guide says'),
                                ('capture.sensitive-kinds', 'each kind is treated as chosen for it'),
                                ('capture.sensitive-apply-all', 'every kind is treated as Apply to all kinds said'))
        older = outcome([], 'the capture before', dict.fromkeys(kinds, 'off'), {'enabled': False}) if ctx.red else None
        # As the user guide says they start.
        outcome(first, 'the check just turned on', {kind: 'warn' if kind in ('card', 'key', 'list') else 'off' for kind in kinds}, {'enabled': False}, FIRST[0])
        for turn in range(3):
            wanted = {kind: CHOICES[(number + turn) % 3] for number, kind in enumerate(kinds)}
            for kind in kinds:
                settings.choose(ctx, 'sensitiveTextKind_' + kind, CHOICES.index(wanted[kind]))
            ctx.wait(lambda: saved()['kinds'] == wanted, 'every kind is saved as chosen')
            settings.frame(ctx, 'kinds-%d' % (turn + 1), 5)
            outcome(single, 'kinds %d' % (turn + 1), wanted, other(wanted), SINGLE[0])
        for number, choice in enumerate(CHOICES):
            wanted = dict.fromkeys(kinds, choice)
            settings.scroll_click(ctx, 'sensitiveTextApplyAll')
            ctx.keys(*('Down',) * (number + 1), 'Return')
            ctx.wait(lambda: saved()['kinds'] == wanted, 'Apply to all kinds sets every kind to ' + choice)
            settings.frame(ctx, 'all-' + choice, 5)
            outcome(every, 'all on ' + choice, wanted, other(wanted), EVERY[0])
        proofs.nothing(first, *FIRST, 'the-check-just-turned-on-asks')
        proofs.nothing(single, *SINGLE, 'kinds-1-asks')
        proofs.nothing(every, *EVERY, 'all-on-warn-asks')
        proofs.end()
        ctx.note('seven kinds, each on Off, Warn and Redact automatically, one by one and with Apply to all kinds, seen in 7 uploaded captures')


def framed(original, saved, rule, corners, rounded=True, shadow=True):
    """What is wrong with a styled SAVED: RULE is the documented padding (share, least, most), CORNERS the backdrop top left and bottom right.

    SHADOW is None where the backdrop itself varies, so that a shadow can't be told from it."""
    share, least, most = rule
    padding = min(most, max(least, round(min(original.size) * share)))
    size = (original.width + 2 * padding, original.height + 2 * padding)
    if saved.size != size:
        return ['the picture is %dx%d, not %dx%d' % (*saved.size, *size)]
    inside = 34      # Past the rounded corners and their antialiased edge.
    box = (inside, inside, original.width - inside, original.height - inside)
    wrong = []
    if saved.crop(tuple(v + padding for v in box)).convert('RGB').tobytes() != original.crop(box).tobytes():
        wrong.append('the capture inside the frame changed')
    for where, point, wanted in zip(('top left', 'bottom right'), ((1, 1), (size[0] - 2, size[1] - 2)), corners):
        got = saved.getpixel(point)
        if got[3] != wanted[3] or wanted[3] and any(abs(a - b) > 4 for a, b in zip(got, wanted)):
            wrong.append('the backdrop %s is %s, not %s' % (where, got, wanted))
    corner = saved.getpixel((padding, padding))[:4] == (*original.getpixel((0, 0)), 255)
    if corner is rounded:
        wrong.append('the corners are ' + ('square' if rounded else 'rounded'))
    if shadow is not None:
        below, plain = saved.getpixel((size[0] // 2, padding + original.height + 1)), corners[0]
        darker = below[3] > 10 if plain[3] == 0 else sum(below[:3]) < sum(plain[:3]) - 10
        if darker is not shadow:
            wrong.append('there is %s shadow' % ('no' if shadow else 'a'))
    return wrong


SMALL, MEDIUM, LARGE = (.04, 16, 96), (.07, 24, 160), (.11, 40, 256)
CLEAR = ((0, 0, 0, 0),) * 2


def color(name):
    return (*bytes.fromhex(name), 255)


def rgba(data):
    from PIL import Image
    return Image.open(io.BytesIO(data)).convert('RGBA')


@recipe('capture.capture-style', 'capture.capture-style-look', 'capture.capture-style-custom', needs=('file-dialog-fallback',), desktop_drawn=True,
        timeout=1800, red=_undo_settings)
def style_settings(ctx):
    """Style screenshots, the four looks, and Custom with a colour, a gradient, a picture and no backdrop, chosen in Settings.

    Each uploaded capture must have that frame: padding, backdrop, corners and shadow, with the capture itself unchanged."""
    from PIL import Image
    with text.lane(ctx) as scope:
        ctx.fixture('file-dialog-fallback')
        service, on, looks, custom = server(ctx, scope, 'region'), [], [], []
        text.bind(ctx, scope, 'region', text.CHORD)
        known_settings(ctx)
        ctx.profile['windows']['styleColor'] = {'title': '^(Backdrop color|Gradient end color)'}
        quarters = [color('b03a2e'), color('1f618d'), color('b7950b'), color('1e8449')]
        backdrop = Image.new('RGB', (800, 800))
        for number, value in enumerate(quarters):
            backdrop.paste(value[:3], (400 * (number % 2), 400 * (number // 2), 400 * (number % 2) + 400, 400 * (number // 2) + 400))
        out = io.BytesIO()
        backdrop.save(out, 'PNG')
        scope.write(scope.root + '/backdrop.png', out.getvalue())
        page = ctx.fixture('proof-page')
        ctx.text.undo = False
        ctx.break_here()
        saved = lambda: ctx.call('settings.get')['document']['preferences'].get('captureStyle') or {}
        look = lambda index: settings.choose(ctx, 'captureStyleLook', index)
        before, older, proofs = [None], None, text.Proofs(ctx)
        ON, LOOK, CUSTOM = (('capture.capture-style', 'with Style screenshots just turned on, the uploaded capture has the first look'),
                            ('capture.capture-style-look', 'the uploaded capture has the look that was chosen'),
                            ('capture.capture-style-custom', 'the uploaded capture has the backdrop, padding, corners and shadow that were chosen'))

        def taken():
            """One capture: (what was on screen, what the server has)."""
            page.up()
            previous = (newest(ctx) or {}).get('id')
            shown, _ = capture(ctx, scope, page, text.fresh_lines(3))
            return shown, rgba(download(ctx, scope, link_of(uploaded(ctx, previous))))

        def styled(value):
            """VALUE instead of the saved style. settings.patch would mix the two, and it refuses to take the style away."""
            document = ctx.call('settings.get')['document']
            document['preferences'].pop('captureStyle', None)
            if value is not None:
                document['preferences']['captureStyle'] = value
            scope.save(document)
        if ctx.red:     # With the first look, so that the first test can tell it only by what is in the frame.
            styled({'enabled': True})
            older = taken()[1]
            styled(None)

        def case(what, act, ready, *frame, **more):
            """ACT in Settings until READY(saved style), then one capture. A red run captures with the style from before ACT."""
            settings.opened(ctx, 1)
            act()
            ctx.wait(lambda: ready(saved()), what + ' is saved')
            settings.frame(ctx, what.replace(' ', '-').replace(',', ''), 1)
            chosen = saved()
            if ctx.text.undo:
                styled(before[0])
            leave_settings(ctx)
            shown, got = taken()
            text.keep_picture(ctx, what.replace(' ', '-').replace(',', '') + '.png', got)
            wrong, claim = (custom, CUSTOM) if what.startswith('Custom') else (on, ON) if what.startswith('on') else (looks, LOOK)
            wrong.extend(what + ': ' + w for w in framed(shown, got, *frame, **more))
            proofs.refuses(older, lambda picture: framed(shown, picture, *frame, **more), claim[0])
            if ctx.text.undo:
                styled(chosen)
            before[0] = chosen

        def paint(control, value):
            settings.scroll_click(ctx, control, after_window='styleColor')
            history._click_window_node(ctx, 'styleColor', {'name': '*HTML*', 'role': 'text'})
            ctx.keys('Ctrl+A')
            ctx.type_text('#' + value)
            ctx.frame('color-' + value, window='styleColor')
            ctx.keys('Return')
            ctx.wait(lambda: not ctx.windows(ctx.profile['windows']['styleColor']), 'the color window to close')
            ctx.focus('settings')

        def picture():
            settings.scroll_click(ctx, 'captureStyleBackdrop')
            ctx.keys('Esc', 'Alt+Down', 'Home', 'Down', 'Down', 'Return')
            file_names(ctx, scope, scope.root + '/backdrop.png')
            ctx.keys('Return')
            gone(ctx, 'backdropFile', 'the file dialog to close')
            ctx.focus('settings')
        kind = lambda name: lambda s: s.get('backdrop', {}).get('kind') == name
        first = lambda name: lambda s: s.get('backdrop', {}).get('color', '').lower() == '#' + name
        case('on, Graphite', lambda: settings.scroll_click(ctx, 'captureStyleEnabled'), lambda s: s.get('enabled') is True,
             MEDIUM, (color('383633'), color('1c1c1b')), shadow=None)
        case('Amber', lambda: look(1), first('f2c98a'), MEDIUM, (color('f2c98a'), color('c9733a')), shadow=None)
        case('Paper', lambda: look(2), first('efeee9'), MEDIUM, (color('efeee9'),) * 2)
        case('Clear', lambda: look(3), kind('none'), SMALL, CLEAR)
        case('Custom color, large padding', lambda: (look(4), settings.choose(ctx, 'captureStyleBackdrop', 0), paint('captureStyleColor', '9ad0a4'),
                                                     settings.choose(ctx, 'captureStylePadding', 2)),
             lambda s: kind('color')(s) and first('9ad0a4')(s) and s.get('padding') == 'large', LARGE, (color('9ad0a4'),) * 2)
        case('Custom gradient', lambda: (settings.choose(ctx, 'captureStyleBackdrop', 1), paint('captureStyleColorEnd', '4a2f7a')),
             lambda s: kind('gradient')(s) and s['backdrop']['colorEnd'] == '#4a2f7a', LARGE, (color('9ad0a4'), color('4a2f7a')), shadow=None)
        case('Custom picture, medium padding', lambda: (picture(), settings.choose(ctx, 'captureStylePadding', 1)),
             lambda s: kind('picture')(s) and s.get('padding') == 'medium', MEDIUM, (quarters[0], quarters[3]), shadow=None)
        case('Custom without a backdrop, corners or shadow', lambda: (settings.choose(ctx, 'captureStyleBackdrop', 3), settings.scroll_click(ctx, 'captureStyleCorners'),
                                                                      settings.scroll_click(ctx, 'captureStyleShadow'), settings.choose(ctx, 'captureStylePadding', 0)),
             lambda s: kind('none')(s) and s.get('padding') == 'small' and not s['corners'] and not s['shadow'], SMALL, CLEAR, rounded=False, shadow=False)
        proofs.nothing(on, *ON, 'compared/on-Graphite.png')
        proofs.nothing(looks, *LOOK, 'compared/Paper.png')
        proofs.nothing(custom, *CUSTOM, 'compared/Custom-gradient.png')
        proofs.end()
        ctx.note('Graphite, Amber, Paper, Clear, and a color, a gradient, a picture and no backdrop of my own, in all three paddings, each in an uploaded capture')


def _undo_style(ctx):
    """Red: the style is undone before each upload."""
    ctx.text.undo = True


@recipe('editor.tool-style', 'editor.style', timeout=480, red=_undo_style)
def style_in_the_editor(ctx):
    """The Style tool by its button and by S; Style this image, Look and Padding: each uploaded picture has that frame."""
    with text.lane(ctx) as scope:
        service, wrong, proofs = server(ctx, scope, 'region', 'edit'), [], text.Proofs(ctx)
        ctx.text.undo = False
        ctx.break_here()
        ways = (('the Style button', lambda: history._click_window_node(ctx, 'editor', {'name': 'Style'}), 1, 'small',
                 SMALL, (color('f2c98a'), color('c9733a')), None),
                ('S', lambda: ctx.keys('S'), 2, 'large', LARGE, (color('efeee9'),) * 2, True))
        for way, pick_tool, look, padding, rule, corners, shadow in ways:
            path, original = written(scope, 'plain-%s.png' % padding, text.fresh_lines(3), None)
            previous = (newest(ctx) or {}).get('id')
            identity = ctx.call('editor.open', {'source': 'file', 'path': path})['operationId']
            ctx.wait(lambda: ctx.windows({'title': '^Edit '}), 'the editor to open', timeout=30)
            ctx.view('editor.view', {'id': identity, 'action': 'inspect'})
            ctx.focus('editor')
            ctx.expect(not says(ctx, 'Style this image', 'editor'), 'another tool is chosen at first')

            words = 'the Style tool shows its choices'

            def choices():
                lists = dict(owned=True, visible=True, showing=True, pid=ctx.geometry('editor')['pid'], role='combo box')
                return says(ctx, 'Style this image', 'editor') and ctx.accessible(lists) and all(says(ctx, 'Padding: ' + p, 'editor') for p in ('small', 'large'))

            def chosen(picture, timeout=15):
                try:
                    ctx.wait(choices, words, timeout=timeout)
                finally:
                    ctx.frame(picture, window='editor')
            if ctx.text.undo:       # looks before the tool is chosen
                with proofs.block('editor.tool-style', words, 'before-the-tool-' + padding):
                    chosen('before-the-tool-' + padding, timeout=2)
            pick_tool()
            with contextlib.nullcontext() if ctx.text.undo else proofs.block('editor.tool-style', words, 'style-tool-' + padding):
                chosen('style-tool-' + padding)
            ctx.click('text:Style this image', window='editor')
            history._click_window_node(ctx, 'editor', {'role': 'combo box'})
            ctx.keys('Home', *('Down',) * look, 'Return')
            history._click_window_node(ctx, 'editor', {'name': 'Padding: ' + padding})
            ctx.frame('styled-' + padding, window='editor')
            if ctx.text.undo:
                ctx.keys('Ctrl+Z', 'Ctrl+Z', 'Ctrl+Z')
            ctx.keys('Ctrl+Return')
            got = rgba(download(ctx, scope, link_of(uploaded(ctx, previous))))
            text.keep_picture(ctx, 'uploaded-%s.png' % padding, got.convert('RGB'))
            wrong += [way + ': ' + w for w in framed(original, got, rule, corners, shadow=shadow)]
        proofs.nothing(wrong, 'editor.style', 'the uploaded pictures have the look and the padding that were chosen', 'compared/uploaded-large.png')
        proofs.end()
        ctx.note('Amber with small padding by the button and Paper with large padding by S, both in the uploaded pictures')


# ------------------------------------------------------------------ a scrolling capture over the editor's limit

def _lose_rows(ctx):
    """Red: the page itself loses three rows after its content was written down, and what should be thrown away is uploaded."""
    from tools.lab.surface_driver.recipes.scroll import drop_rows
    drop_rows(ctx)
    ctx.text.sneak = True


def to_the_end(ctx, page, patience=2):
    """The wheel to the end of the page. Where the bar says it lost the page, back up until it follows again, as it asks, and on."""
    from tools.lab.surface_driver.fixtures.scroll import BURSTS, ENDED

    def follows():
        deadline = time.monotonic() + patience
        while page.look().get('activity') == 'lost':
            if time.monotonic() > deadline:
                return False
            time.sleep(.2)
        return True
    for times in range(9):
        at = page.hand(['scroll', 'end', BURSTS], limit=240)
        if page.look()['state'] in ENDED or follows() and at['y'] >= at['max'] - 1:
            break
        y = at['y']
        while not follows() and y > 0:      # On a slow machine the wheel is thousands of pixels past what put.gd has.
            y = max(0, y - 600)
            page.hand(['scroll', y, BURSTS], lost_is_fine=True)
        ctx.expect(follows(), 'put.gd finds the page again when it is scrolled back')
    if times:
        ctx.note('put.gd lost the page %d times and found it again when it was scrolled back' % times)
    ctx.expect(at['y'] >= at['max'] - 1, 'the page was scrolled to its end while it was captured')


def capture_too_tall(ctx, page, label):
    """A scrolling capture & edit by hotkey, taller than the editor takes. Ends with the panel open."""
    from tools.lab.surface_driver.fixtures.scroll import ENDED
    from tools.lab.surface_driver.recipes import scroll
    page.hand(['chord', *scroll.KEYS])
    page.select()
    ctx.break_here()
    page.hand(['to', 900, 480], limit=30)
    to_the_end(ctx, page)
    page.press('done')
    page.until(lambda v: v['state'] in ENDED, 60, 'the capture ends')
    appears(ctx, 'tooLarge', 'the panel for a capture too large to edit')
    ctx.frame(label)
    ctx.expect(not ctx.windows({'title': '^Edit '}), 'the editor stays closed')


@recipe('too-large.upload', 'too-large.save', 'too-large.discard', needs=('file-dialog-fallback',), timeout=1800, red=_lose_rows)
def too_large(ctx):
    """A capture over 24 megapixels never opens in the editor: uploaded whole, saved and closed, thrown away, or kept in the archive."""
    from tools.lab.surface_driver.recipes import scroll
    with text.lane(ctx) as scope:
        page = ctx.fixture('scroll')
        # 1700 by 14800 px: 25 megapixels.
        page.open(rows=370, width=1700, height=860, left=100, top=60)
        ctx.fixture('file-dialog-fallback')
        service, sent, copied, thrown = server(ctx, scope, 'edit'), [], [], []     # Capture scrolling region & edit has a hotkey only, and Edit's output.
        scope.patch({'actions': {'scrolledit': {'shortcut': scroll.CHORD}}})
        ctx.wait(lambda: scroll.hotkey(ctx, 'scrolledit'), 'the hotkey is bound on this desktop', timeout=15)
        ctx.text.sneak, number = False, iter(range(1, 6))      # each picture that is slipped in has its own name

        def whole(wrong, what, picture):
            result = page.read(picture, height=page.whole())
            if not result.ok:
                wrong.append(what + ': ' + str(result))
        rows = lambda: ctx.call('history.list', {'limit': 20})['records']
        kept = lambda: [r['id'] for r in rows() if (r.get('local') or {}).get('status') == 'saved']

        def nothing_more(wrong, what, act):
            """ACT closes the panel; afterwards the server and the archive hold what they held."""
            before = writes(ctx, scope, service), kept()
            act()
            gone(ctx, 'tooLarge', 'the panel closes after ' + what)
            ctx.wait(lambda: not [o for o in ctx.call('operation.recent')['operations'] if o['state'] in ('acquiring', 'editing', 'uploading')],
                     'the capture to end', timeout=30)
            if ctx.text.sneak:
                in_history(ctx, files(ctx, scope, 1, first=next(number)), service)
            if (writes(ctx, scope, service), kept()) != before:
                wrong.append(what + ' uploads or keeps something')

        capture_too_tall(ctx, page, 'too-large-panel')
        before = newest(ctx)
        ctx.click('text:Upload without editing', window='tooLarge')
        got = image_of(download(ctx, scope, link_of(uploaded(ctx, before and before['id']))))
        whole(sent, 'Upload without editing', got)
        ctx.note('%d by %d px uploaded' % got.size)

        page.again()
        capture_too_tall(ctx, page, 'too-large-panel-to-save')
        ctx.click('text:Save a copy…', window='tooLarge')
        ctx.wait(lambda: ctx.windows({'title': 'Save a copy'}), 'the file chooser for the copy')
        path = scope.root + '/tall.png'
        file_names(ctx, scope, path)
        ctx.keys('Return')
        ctx.wait(lambda: ctx.shell('test -s ' + shlex.quote(path))['returncode'] == 0, 'the saved copy', timeout=60)
        appears(ctx, 'tooLarge', 'the panel, still open after Save a copy')
        ctx.wait(lambda: says(ctx, 'Close', 'tooLarge'), 'Discard is called Close once a copy is saved', timeout=20)
        ctx.frame('a-copy-is-saved')
        nothing_more(copied, 'Close', lambda: ctx.click('text:Close', window='tooLarge'))
        whole(copied, 'Save a copy', page._fetched(path))

        page.again()
        capture_too_tall(ctx, page, 'too-large-panel-to-discard')
        nothing_more(thrown, 'Discard', lambda: ctx.click('text:Discard', window='tooLarge'))

        scope.patch({'actions': {'edit': {'destination': 'local'}}})
        page.again()
        capture_too_tall(ctx, page, 'too-large-panel-local')
        uploads, before = writes(ctx, scope, service), kept()
        ctx.click('text:Keep in archive', window='tooLarge')
        new = ctx.wait(lambda: next((r for r in rows() if r['id'] not in before and (r.get('local') or {}).get('status') == 'saved'), None),
                       'the capture in the archive', timeout=60)
        whole(sent, 'Keep in archive', page._fetched(new['local']['path']))
        ctx.expect(writes(ctx, scope, service) == uploads, 'Keep in archive uploads nothing')
        proofs = text.Proofs(ctx)
        proofs.nothing(sent, 'too-large.upload', 'the capture is whole on the server, and in the archive where nothing is uploaded', 'too-large-panel')
        proofs.nothing(copied, 'too-large.save', 'the saved copy is whole, and Close afterwards uploads and keeps nothing', 'a-copy-is-saved')
        proofs.nothing(thrown, 'too-large.discard', 'after Discard nothing is uploaded or kept', 'too-large-panel-to-discard')
        proofs.end()
        ctx.note('uploaded, saved as a copy and kept in the archive, each time every row of the page; Close and Discard left nothing behind')


def image_of(data):
    from PIL import Image
    image = Image.open(io.BytesIO(data))
    image.load()
    return image.convert('RGB')
