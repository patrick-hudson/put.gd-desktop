"""The sensitive text panel and albums on a real desktop, checked in what the server received.

Uploads go to the lab's own S3 server on this machine. The album is read from its uploaded bytes by the
published format (fixtures/album_truth.py), so put.gd's record of what it shared is never the proof.
"""
from __future__ import annotations

import base64
import hashlib
import io
import json
import random
import shlex
from collections import Counter
from pathlib import Path

from tools.lab.surface_driver.api import RecipeFailed, recipe
from tools.lab.surface_driver.fixtures import album_truth, text_pages
from tools.lab.surface_driver.recipes import history, settings
from tools.lab.surface_driver.recipes import text

WINDOWS = {'sensitive': r'^(Sensitive text found|Check before)\b', 'album': r'^Album\b', 'tooLarge': r'^Too large to edit\b'}
CHECK = {'enabled': True, 'kinds': {'email': 'warn', 'phone': 'warn'}}
OFF = {'enabled': False, 'kinds': {'email': 'warn', 'phone': 'warn'}}
MARK = 40      # A redaction mark is solid and darker than this everywhere.


# ------------------------------------------------------------------ the shared part

def server(ctx, scope, *actions):
    """The local S3 server as the destination of ACTIONS and of albums."""
    value = ctx.fixture('loopback-s3')
    scope.patch({'actions': {a: {'destination': 'upload', 'profileId': value.profile_id} for a in actions}} if actions else {})
    ctx.profile['windows'] = {**ctx.profile.get('windows', {}), **{role: {'title': title} for role, title in WINDOWS.items()}}
    return value


def link_of(row):
    return (row.get('receipt') or {}).get('directUrl') or ''


def download(ctx, scope, link):
    """The bytes a visitor gets. They never enter the command evidence."""
    got = text.on_target(ctx, scope, 'download', url=link.partition('#')[0], timeout=60)
    ctx.expect(got['status'] == 200, 'the link opens on the server')
    return base64.b64decode(got['data'])


def writes(ctx, scope, service):
    """How many files the server has been sent so far."""
    got = text.on_target(ctx, scope, 'download', url=service.endpoint + '/__events', timeout=60)
    return sum(e['method'] in ('PUT', 'POST') for e in json.loads(base64.b64decode(got['data'])))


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
    try:
        ctx.wait(lambda: ctx.windows({'title': WINDOWS[role]}), what, timeout=timeout, interval=.3)
    except RecipeFailed:
        raise RecipeFailed(what + ': it never appeared') from None


def gone(ctx, role, what):
    ctx.wait(lambda: not ctx.windows({'title': WINDOWS[role]}), what, timeout=15)


# ------------------------------------------------------------------ the sensitive text panel

def private_lines():
    """An ordinary line, a made-up address alone on its line, an ordinary line."""
    first, last = text.fresh_lines(2)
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


@recipe('region.to-sensitive-prompt', 'sensitive.redact', desktop_drawn=True, timeout=420, red=_turn_check_off)
def redact_and_upload(ctx):
    """Redact and upload, with the button and with Return: the server gets the picture with the address covered."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service, page = _panel_lane(ctx, scope)
        for way in ('button', 'Return'):
            shown, previous, _ = panel(ctx, scope, page, service, way)
            if way == 'button':
                ctx.click('text:Redact and upload', window='sensitive')
            else:
                ctx.focus('sensitive')
                ctx.keys('Return')
            row = uploaded(ctx, previous)
            wrong = judged(shown, text.pixels(download(ctx, scope, link_of(row))))
            ctx.expect(not wrong, 'the uploaded picture hides the address and nothing else (%s): %s' % (way, '; '.join(wrong)))
            ctx.note(way + ': the address is covered in the bytes on the server')


@recipe('sensitive.upload', 'sensitive.cancel', desktop_drawn=True, timeout=420, red=_turn_check_off)
def upload_or_cancel(ctx):
    """Upload anyway sends the picture as it was; Cancel and Esc send nothing."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service, page = _panel_lane(ctx, scope)
        shown, previous, _ = panel(ctx, scope, page, service, 'upload')
        ctx.click('text:Upload anyway', window='sensitive')
        row = uploaded(ctx, previous)
        got = text.pixels(download(ctx, scope, link_of(row)))
        ctx.expect(got.size == shown.size and got.tobytes() == shown.tobytes(), 'Upload anyway sends exactly what was on screen')
        for way in ('button', 'Esc'):
            _, _, before = panel(ctx, scope, page, service, 'cancel-' + way)
            operation = history._recent(ctx)[0]['id']
            if way == 'button':
                ctx.click('text:Cancel', window='sensitive')
            else:
                ctx.focus('sensitive')
                ctx.keys('Esc')
            gone(ctx, 'sensitive', 'the panel to close')
            history._settle(ctx, operation)
            ctx.expect(writes(ctx, scope, service) == before, 'Cancel (%s) sends nothing' % way)


@recipe('sensitive.edit', 'sensitive.false-alarm', 'editor.false-alarm', 'mcp.false-alarm-list', desktop_drawn=True, timeout=480,
        red=_turn_check_off)
def edit_and_false_alarm(ctx):
    """Not sensitive saves a report and keeps waiting; Open in editor shows the suggestions, and Done uploads them covered."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service, page = _panel_lane(ctx, scope)
        reports = lambda: ctx.call('diagnostics.falseAlarms')['reports']
        _, _, before = panel(ctx, scope, page, service, 'false-alarm')
        ctx.click('text:Not sensitive', window='sensitive')
        ctx.wait(lambda: len(reports()) == 1, 'the panel saves a report', timeout=30)
        ctx.expect(reports()[0]['reportedFrom'] == 'prompt' and reports()[0]['found'].get('email') == 1,
                   'the report says it came from the panel and what was found')
        ctx.expect(bool(ctx.windows({'title': WINDOWS['sensitive']})) and writes(ctx, scope, service) == before,
                   'the panel stays open and still sends nothing')
        ctx.frame('report-saved')
        ctx.click('text:Cancel', window='sensitive')
        gone(ctx, 'sensitive', 'the panel to close')

        shown, previous, before = panel(ctx, scope, page, service, 'edit')
        ctx.click('text:Open in editor', window='sensitive')
        ctx.wait(lambda: ctx.windows({'title': '^Edit '}), 'the editor to open', timeout=30)
        ctx.view('editor.view', {'action': 'inspect'})
        ctx.click('text:Not sensitive', window='editor')
        ctx.wait(lambda: len(reports()) == 2, 'the editor saves a report', timeout=30)
        ctx.expect(reports()[0]['reportedFrom'] == 'editor', 'the second report says it came from the editor')
        ctx.frame('editor-with-suggestions')
        ctx.expect(writes(ctx, scope, service) == before, 'nothing is sent while the editor is open')
        ctx.focus('editor')
        ctx.keys('Ctrl+Return')
        row = uploaded(ctx, previous)
        wrong = judged(shown, text.pixels(download(ctx, scope, link_of(row))))
        ctx.expect(not wrong, 'the edited upload hides the address and nothing else: ' + '; '.join(wrong))


PAGE_SIZES = ((2200, 1400), (1920, 1080))


def _checked_upload(ctx, scope, service, page, items):
    """Upload PAGE with the check on, answering Redact and upload: (whether it asked, the ITEMS still readable on the server)."""
    operation = ctx.call('upload.files', {'paths': [page], 'profileId': service.profile_id, 'sensitiveText': 'report'})['operationId']

    def checked():
        state = ctx.call('operation.inspect', {'id': operation})
        return state if state.get('phase') == 'sensitive_text_found' or state['state'] in ('completed', 'failed', 'cancelled') else None
    state = ctx.wait(checked, 'the check of one page to finish', timeout=60)
    asked = state.get('phase') == 'sensitive_text_found'
    if asked:
        ctx.call('operation.decide', {'id': operation, 'choice': 'redact_upload', 'prompt': state['sensitive']['prompt']})
        state = history._settle(ctx, operation)
    ctx.expect(state['state'] == 'completed', 'the page is uploaded')
    row = next(r for r in ctx.call('history.list', {'limit': 5})['records'] if r.get('operationId') == operation)
    return asked, text.truth.visible(text.pixels(download(ctx, scope, link_of(row))), text.pixels(text.read_file(ctx, page)), items)


@recipe('sensitive.redact', timeout=2400, red=_turn_check_off)
def known_pages(ctx):
    """The published pages of made-up private text, whole and cut to 1920x1080: the check asks, and Redact and upload leaves nothing.

    An item counts as covered when no letter pixel inside its published box survives in the bytes on the server.
    """
    kinds = {'enabled': True, 'kinds': {kind: 'warn' for kind in text.KINDS}}
    truth = text.truth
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
                    scope.python('from PIL import Image\nImage.open(%r).convert("RGB").crop((0,0,%d,%d)).save(%r)' % (path(truth.REDACT + name + '.png'), *size, page))
                    was_asked, left = _checked_upload(ctx, scope, service, page, known[name])
                    asked += was_asked
                    present.update(w['category'] for w in known[name])
                    covered.update(w['category'] for w in known[name])
                    covered.subtract(item['kind'] for item in left)
                    if left:
                        wrong.append('%s %dx%d %s: %d still readable' % (engine, *size, name, len(left)))
                where = '%s %dx%d' % (engine, *size)
                ctx.note('%s: asked on %d of %d pages; %d of %d private items covered (%s)' % (
                    where, asked, len(names), covered.total(), present.total(),
                    ', '.join('%s %d/%d' % (kind, covered[kind], present[kind]) for kind in sorted(present))))
        ctx.expect(not wrong, 'Redact and upload leaves nothing private in the picture on the server: ' + '; '.join(wrong),
                   issue=text.known_gap(wrong))


@recipe('sensitive.redact', timeout=2400, red=_turn_check_off)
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
                asked, left = _checked_upload(ctx, scope, service, folder + '/' + page['name'] + '.png', item)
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
        ctx.expect(not wrong, 'every page with a private item is asked about and covered: ' + '; '.join(wrong), issue=text.known_gap(wrong))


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
        data, path = picture(number), scope.root + '/album/pic%d.png' % number
        scope.write(path, data)
        made.append(dict(path=path, name='pic%d.png' % number, sha256=hashlib.sha256(data).hexdigest(), caption=''))
    return made


def in_history(ctx, items, service, encrypt=False):
    """Upload each picture on its own, so History has one row each, oldest first."""
    for item in items:
        params = {'paths': [item['path']], 'profileId': service.profile_id}
        if encrypt:
            params['encrypt'] = {'enabled': True}
        reply = ctx.call('upload.files', params)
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


def saved_draft(ctx, wanted, what):
    """The saved album, once WANTED(draft) holds."""
    return ctx.wait(lambda: (d if wanted(d := ctx.call('page.draft', {'action': 'get'})['draft']) else None), what, timeout=15)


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


def shared(ctx, scope, link):
    try:
        return album_truth.read(download(ctx, scope, link), album_truth.key_of(link))
    except album_truth.NotAnAlbum as error:
        ctx.expect(False, 'the shared link opens as an album: ' + str(error))


def select_all(ctx, count):
    history._open(ctx)
    history._focus_items(ctx)
    ctx.keys('Home', *('Shift+Down',) * (count - 1))
    ctx.wait(lambda: history._state(ctx)['selectedRows'] == count, 'the pictures are selected in History')


def _swap_rows(ctx):
    """Red: two rows of the saved album change places after the check wrote down their order."""
    def swap(draft):
        draft['rows'][0], draft['rows'][1] = draft['rows'][1], draft['rows'][0]
    change_draft(ctx, swap)


@recipe('history.share-page', 'page.title', 'page.caption', 'page.reorder', 'page.share', 'page.unfinished', 'history.page-row',
        'history.page-inspector', timeout=600, red=_swap_rows)
def from_history(ctx):
    """Three pictures from History become an album; the server has its title, captions and pictures in the order chosen."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = in_history(ctx, files(ctx, scope, 3), service)
        select_all(ctx, 3)
        ctx.frame('three-selected')
        # The button is in the details beside the list; the name is what a person reads.
        history._confirm_button(ctx, 'history', 'Make an album')
        appears(ctx, 'album', 'the album window after Make an album')
        state = ctx.wait(lambda: (s if len((s := composer(ctx)).get('rows', [])) == 3 else None), 'the three pictures in the album')
        ctx.expect([r['name'] for r in state['rows']] == [i['name'] for i in items], 'the album starts oldest first')
        ctx.expect(state['unfinished'].startswith('Unfinished album'), 'the window says the album is not shared yet')

        title = 'Trip %d' % random.SystemRandom().randrange(10, 99)
        enter(ctx, 'Album title', title)
        for number in (1, 3):
            items[number - 1]['caption'] = random.SystemRandom().choice(text.WORDS).lower() + str(number)
            enter(ctx, 'Caption for item %d, %s' % (number, items[number - 1]['name']), items[number - 1]['caption'])
        # The caption of the third is still being edited: Alt+Up moves its row. Then the first goes one down with its button.
        ctx.keys('Alt+Up')
        items[1], items[2] = items[2], items[1]
        ctx.wait(lambda: [r['name'] for r in composer(ctx)['rows']] == [i['name'] for i in items], 'Alt+Up moves the row')
        ctx.click('text:Move down, item 1, ' + items[0]['name'], window='album')
        items[0], items[1] = items[1], items[0]
        saved_draft(ctx, lambda d: d['title'] == title and captions(d) == [(i['name'], i['caption']) for i in items],
                    'title, captions and order are saved')
        ctx.frame('album-ready', window='album')
        ctx.break_here()
        link = share(ctx, scope)
        page = shared(ctx, scope, link)
        wrong = album_truth.differences(page, title, items)
        ctx.expect(not wrong and not page['encrypted'], 'the album on the server has the title, captions, pictures and order chosen: '
                   + '; '.join(wrong))
        ctx.note('the album on the server holds 3 pictures in the chosen order')

        row = album_row(ctx)
        record = ctx.call('page.inspect', {'id': row['id']})
        ctx.expect(record['title'] == title and [i['sha256'] for i in record['items']] == [i['sha256'] for i in items],
                   'History keeps the album as it was shared')
        history._open(ctx)
        nodes = history._nodes(ctx, name='*' + title + '*')
        ctx.expect(bool(nodes), 'History shows the album under its title')
        history._focus_items(ctx)
        ctx.keys('Home')
        ctx.wait(lambda: history._nodes(ctx, name='put.gd album'), 'the details say put.gd album')
        ctx.expect(all(history._nodes(ctx, name='*' + i['caption'] + '*') for i in items if i['caption']), 'the details list the captions')
        ctx.frame('album-in-history', window='history')


def _alter_byte(ctx):
    """Red: one byte of the shared album changes on the server."""
    link = ctx.text.link
    html = download(ctx, ctx.text.scope, link)
    text.on_target(ctx, ctx.text.scope, 'replace', url=link.partition('#')[0], data=base64.b64encode(album_truth.flip(html)).decode(), timeout=60)


@recipe('cli.page', timeout=360, red=_alter_byte)
def from_the_command_line(ctx):
    """putgd-cli page share and page inspect, and page.draft and page.addToDraft as raw methods."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = in_history(ctx, files(ctx, scope, 2), service)
        items.reverse()
        items[0]['caption'] = 'first: with a colon'
        ran = ctx.cli('page', 'share', items[0]['id'] + ':' + items[0]['caption'], items[1]['id'], '--title', 'From a script',
                      '--profile', service.profile_id)
        ctx.expect(ran['returncode'] == 0, 'page share is accepted')
        state = history._settle(ctx, json.loads(ran['stdout'])['result']['operationId'])
        ctx.expect(state['state'] == 'completed', 'the album is shared')
        row = album_row(ctx)
        ctx.text.link = link_of(row)
        ctx.break_here()
        page = shared(ctx, scope, ctx.text.link)
        wrong = album_truth.differences(page, 'From a script', items)
        ctx.expect(not wrong, 'the album on the server is what the command named: ' + '; '.join(wrong))
        seen = json.loads(ctx.cli('page', 'inspect', row['id'])['stdout'])['result']
        ctx.expect([i['caption'] for i in seen['items']] == [i['caption'] for i in items], 'page inspect lists the same items')
        added = ctx.cli('page.addToDraft', json.dumps({'paths': [items[0]['path']]}))
        ctx.expect(added['returncode'] == 0, 'page.addToDraft takes a picture from this computer')
        draft = json.loads(ctx.cli('page.draft', json.dumps({'action': 'get'}))['stdout'])['result']['draft']
        ctx.expect([r['sha256'] for r in draft['rows']] == [items[0]['sha256']], 'page.draft shows it in the unfinished album')


def _turn_encrypt_off(ctx):
    """Red: the album goes up unencrypted after the check saw Encrypt on."""
    change_draft(ctx, lambda draft: draft.update(encrypt=False))


@recipe('page.encrypt', 'page.privacy-warning', timeout=480, red=_turn_encrypt_off)
def encrypted(ctx):
    """The warning about private pictures, then an encrypted album: nothing readable on the server, all of it with the link."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = in_history(ctx, files(ctx, scope, 1), service, encrypt=True) + in_history(ctx, files(ctx, scope, 1, first=2), service)
        ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in items]})
        items[1]['caption'] = 'kept from readers'
        change_draft(ctx, lambda draft: (draft.update(title='Hidden title'), draft['rows'][1].update(caption=items[1]['caption'])))
        open_album(ctx)
        warning = lambda: [n['text'] for n in composer(ctx).get('notes', []) if 'Anyone with the link can open it' in n.get('text', '')]
        ctx.expect(any(items[0]['name'] in line for line in warning()), 'a warning names the picture that was uploaded encrypted')
        ctx.expect(bool(history._nodes(ctx, name='*Anyone with the link can open it*')), 'the warning is on screen')
        ctx.frame('album-not-encrypted', window='album')
        ctx.click('text:Encrypt', window='album')
        saved_draft(ctx, lambda d: d.get('encrypt') is True, 'Encrypt is saved')
        ctx.wait(lambda: not warning(), 'the warning goes away')
        ctx.frame('album-encrypted', window='album')
        ctx.break_here()
        link = share(ctx, scope)
        html = download(ctx, scope, link)
        page = shared(ctx, scope, link)
        ctx.expect(page['encrypted'], 'the album on the server is encrypted')
        opened = b''.join(base64.b64decode(m, validate=False) for _, m in album_truth.ELEMENT.findall(html))
        for private in ('Hidden title', items[1]['caption'], items[0]['name'], items[1]['name']):
            ctx.expect(private.encode() not in html and private.encode() not in opened, 'the server can\'t read the title, captions or names')
        wrong = album_truth.differences(page, 'Hidden title', items)
        ctx.expect(not wrong, 'the link opens the whole album: ' + '; '.join(wrong))


def _forget_caption(ctx):
    """Red: the caption is gone from the saved album, so the window has nothing to ask about."""
    change_draft(ctx, lambda draft: [row.update(caption='') for row in draft['rows']])


@recipe('page.remove-row', 'confirm.page-remove-captioned', 'page.discard', 'page.key-esc', 'page.empty', timeout=480, red=_forget_caption)
def remove_and_discard(ctx):
    """A row with a caption and an album with a title ask first; Esc keeps the album; the empty album says what to do."""
    with text.lane(ctx) as scope:
        server(ctx, scope, 'region')
        items = files(ctx, scope, 3)
        ctx.call('page.addToDraft', {'paths': [i['path'] for i in items]})
        change_draft(ctx, lambda draft: draft['rows'][0].update(caption='keep me'))
        open_album(ctx)
        names = lambda: [r['name'] for r in ctx.call('page.draft', {'action': 'get'})['draft']['rows']]
        ctx.break_here()
        ctx.click('text:Remove item 3, pic3.png', window='album')
        ctx.wait(lambda: names() == ['pic1.png', 'pic2.png'], 'a row without a caption goes at once')
        ctx.click('text:Remove item 1, pic1.png', window='album')
        asks = lambda: ctx.windows({'title': '^Remove item'})
        ctx.wait(asks, 'a question before a caption is lost')
        ctx.frame('remove-asks')
        ctx.keys('Esc')
        ctx.wait(lambda: not asks(), 'the question to close')
        ctx.expect(names() == ['pic1.png', 'pic2.png'], 'Esc on the question keeps the row')
        ctx.click('text:Remove item 1, pic1.png', window='album')
        ctx.wait(asks, 'the question again')
        ctx.profile['windows']['albumQuestion'] = {'title': '^(Remove item|Discard album)'}
        ctx.click('text:Remove', window='albumQuestion')
        ctx.wait(lambda: names() == ['pic2.png'], 'Remove takes the row out')

        enter(ctx, 'Album title', 'Mine')
        saved_draft(ctx, lambda d: d['title'] == 'Mine', 'the title is saved')
        ctx.keys('Esc')
        gone(ctx, 'album', 'Esc to close the album window')
        ctx.expect(names() == ['pic2.png'], 'the album stays after Esc')
        open_album(ctx)
        ctx.expect(composer(ctx)['title'] == 'Mine', 'the album is there again with its title')
        ctx.click('text:Discard album', window='album')
        ctx.wait(lambda: ctx.windows({'title': '^Discard album'}), 'a question before the title is lost')
        ctx.frame('discard-asks')
        ctx.click('text:Discard', window='albumQuestion')
        ctx.wait(lambda: not names(), 'Discard empties the album')
        open_album(ctx)
        ctx.expect(bool(history._nodes(ctx, name='No items yet*')), 'the empty album says how to add pictures')
        ctx.frame('album-empty', window='album')
        ctx.click('text:Open History', window='album')
        ctx.wait(lambda: ctx.geometry('history'), 'Open History opens History')


def _keep_file(ctx):
    """Red: the picture's file stays where it is, so nothing stops Share."""
    ctx.text.remove = False


@recipe('page.blocking', timeout=420, red=_keep_file)
def blocking(ctx):
    """An untested destination and a picture whose file is gone each stop Share, say so and offer the fix."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        items = in_history(ctx, files(ctx, scope, 2), service)
        ctx.call('page.addToDraft', {'historyIds': [i['id'] for i in items]})
        open_album(ctx)
        lines = lambda: [b.get('text', '') for b in composer(ctx).get('blocking', [])]
        ctx.wait(lambda: any('Run Test upload and link' in t for t in lines()), 'the window asks for Test upload and link first')
        ctx.expect(not composer(ctx)['shareEnabled'], 'Share is off for an untested destination')
        ctx.frame('untested-destination', window='album')
        tested(ctx, service)
        ctx.wait(lambda: composer(ctx)['shareEnabled'], 'Share is on once the destination passed', timeout=15)
        ctx.text.remove = True
        ctx.break_here()
        kept = ctx.call('history.detail', {'id': items[0]['id']})['local']['path']
        if ctx.text.remove:
            scope.python('import os\nos.unlink(' + repr(kept) + ')')
        composer(ctx, 'close')
        open_album(ctx)
        ctx.wait(lambda: any('no copy left' in t for t in lines()), 'the window says a picture has no copy left', timeout=15)
        ctx.expect(not composer(ctx)['shareEnabled'], 'Share is off while a picture has no copy')
        ctx.frame('picture-gone', window='album')
        ctx.click('text:Remove it', window='album')
        ctx.wait(lambda: composer(ctx)['shareEnabled'], 'Remove it lets the album be shared')
        page = shared(ctx, scope, share(ctx, scope))
        ctx.expect([i['sha256'] for i in page['items']] == [items[1]['sha256']], 'the album on the server holds the picture that was left')


def _one_file_less(ctx):
    """Red: one of the pictures written down is never offered."""
    ctx.text.offer = ctx.text.offer[:-1]


@recipe('page.add-images', 'page.drop', 'page.notes', needs=('file-dialog-fallback',), timeout=600, red=_one_file_less)
def from_this_computer(ctx):
    """Pictures from the file chooser and dropped from another window go into the album and onto the server."""
    with text.lane(ctx) as scope:
        ctx.fixture('file-dialog-fallback')
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = files(ctx, scope, 4)
        open_album(ctx)
        ctx.click('text:Add images…', window='album')
        ctx.wait(lambda: ctx.call('ui.fileDialog', {'dialog': 'albumImages', 'action': 'inspect'})['open'], 'the image chooser')
        ctx.click('class:QLineEdit', window='putgdFileDialog')
        ctx.keys('Ctrl+A')
        ctx.type_text(' '.join('"%s"' % i['path'] for i in items[:2]))
        ctx.frame('chooser')
        ctx.keys('Return')
        has = lambda count: ctx.wait(lambda: len(composer(ctx).get('rows', [])) == count, '%d pictures in the album' % count, timeout=20)
        has(2)
        notes = [n.get('text', '') for n in composer(ctx).get('notes', [])]
        ctx.expect(any(n.startswith('Added 2 items') for n in notes), 'the window says two pictures were added')
        ctx.frame('two-added', window='album')
        ctx.text.offer = [i['path'] for i in items[2:]]
        ctx.break_here()
        source = ctx.fixture('drag-source')
        start = source.offer(ctx.text.offer)
        box = ctx.geometry('album')
        ctx.focus(source.role, raise_window=ctx.profile.get('session') != 'wayland')
        ctx.drag(start, (round(box['x'] + box['width'] / 2), round(box['y'] + box['height'] / 2)), steps=24)
        has(4)
        ctx.frame('four-in-album', window='album')
        page = shared(ctx, scope, share(ctx, scope))
        wrong = album_truth.differences(page, '', items)
        ctx.expect(not wrong, 'the album on the server holds the chosen and the dropped pictures: ' + '; '.join(wrong))


def _stay_put(ctx):
    """Red: the album is sent to the first destination after the check saw the second one chosen."""
    change_draft(ctx, lambda draft: draft.update(profileId=ctx.text.first))


@recipe('page.destination', timeout=420, red=_stay_put)
def destination(ctx):
    """To: names the destinations; the album goes to the one chosen."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        second = json.loads(json.dumps(service.profile))
        second.update(id=service.profile_id + '-2', label='Second place')
        second['settings']['objectPrefix'] = 'second/'
        scope.patch({'profiles': [service.profile, second]})
        for one in (service.profile_id, second['id']):
            revision = ctx.call('settings.get')['metadata']['observedRevision']
            job = ctx.call('setup.unlockCredentials', {'profileId': one, 'expectedRevision': revision})['setupId']
            ctx.wait(lambda: ctx.call('setup.inspect', {'id': job})['state'] != 'running', 'the credentials to load', timeout=30)
            tested(ctx, type(service)(profile_id=one))
        ctx.text.first = service.profile_id
        items = files(ctx, scope, 1)
        ctx.call('page.addToDraft', {'paths': [items[0]['path']]})
        open_album(ctx)
        ctx.click('pageDestination', window='album')
        ctx.keys('Home', 'Down', 'Return')
        saved_draft(ctx, lambda d: d['profileId'] == second['id'], 'the second destination is saved')
        ctx.frame('second-destination', window='album')
        ctx.break_here()
        link = share(ctx, scope)
        ctx.expect('/second/' in link, 'the album is on the destination chosen')
        ctx.expect(not album_truth.differences(shared(ctx, scope, link), '', items), 'and holds the picture')


def _check_off_for_albums(ctx):
    ctx.text.scope.patch({'preferences': {'sensitiveTextCheck': OFF}})


@recipe('sensitive.page-item', timeout=480, red=_check_off_for_albums)
def private_item(ctx):
    """An album with a private picture asks first: Cancel shares nothing and keeps the album, Redact and continue shares it covered."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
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
        ctx.click('text:Redact and continue', window='sensitive')
        link = ctx.wait(lambda: (c if (c := text.clipboard(scope)) not in (None, mark) else None), 'the album link', timeout=45).decode()
        got = shared(ctx, scope, link)
        wrong = judged(shown, text.pixels(got['items'][0]['data']))
        ctx.expect(not wrong and got['items'][0]['caption'] == 'who to ask', 'the picture in the shared album hides the address: ' + '; '.join(wrong))


def _never_cancel(ctx):
    """Red: the album was really shared, so there is nothing to bring back."""
    ctx.text.cancel = False


@recipe('history.edit-page', 'history.page-unavailable', 'history.inspector-share-page', timeout=600, red=_never_cancel)
def back_from_history(ctx):
    """A cancelled album comes back with Edit album; a shared one as a new album; an album can't go into an album."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = in_history(ctx, files(ctx, scope, 2), service)
        items[0]['caption'] = 'a caption'
        # The stalled server keeps the album from finishing, so Cancel catches it before it is shared.
        from types import SimpleNamespace
        from tools.lab.surface_driver.fixtures.destinations import control
        place = SimpleNamespace(root=service.credentials_file.rsplit('/', 1)[0], python=scope.python)
        stall = lambda seconds: control(place, stallSeconds=seconds)
        ctx.text.cancel = True
        ctx.break_here()
        if ctx.text.cancel:
            stall(60)
        operation = ctx.call('page.share', {'items': [{'historyId': i['id'], 'caption': i['caption']} for i in items], 'title': 'Unsent'})['operationId']
        if ctx.text.cancel:
            ctx.wait(lambda: ctx.call('operation.inspect', {'id': operation}).get('phase') not in ('queued', 'building_page'), 'the album on its way')
            ctx.call('operation.cancel', {'id': operation})
        history._settle(ctx, operation)
        stall(0)
        history._open(ctx)
        history._focus_items(ctx)
        ctx.keys('Home')
        ctx.wait(lambda: history._nodes(ctx, name='Edit album'), 'the cancelled album offers Edit album')
        ctx.frame('cancelled-album', window='history')
        share_button = lambda: history._nodes(ctx, name='Make an album')
        ctx.expect(not any(n.get('enabled') for n in share_button() if n.get('role') == 'push button' and 'Make an album' == n['name'])
                   or ctx.call('history.list', {'limit': 1})['records'][0]['pageAddable']['ok'] is False,
                   'an album can\'t go into an album')
        ctx.click('text:Edit album', window='history')
        appears(ctx, 'album', 'the album window with the album that was cancelled')
        draft = saved_draft(ctx, lambda d: len(d['rows']) == 2, 'its pictures are back')
        ctx.expect(draft['title'] == 'Unsent' and captions(draft) == [(i['name'], i['caption']) for i in items], 'its title, captions and order are back')
        ctx.frame('album-back', window='album')


# ------------------------------------------------------------------ the same through the agent tools

def tool(ctx, name, **arguments):
    reply = ctx.mcp(name, arguments)
    ctx.expect(reply.get('ok') is True, 'the agent tool ' + name + ' answers: ' + str((reply.get('error') or {}).get('code', '')))
    return reply['result']


@recipe('mcp.share-page', 'mcp.inspect-page', 'mcp.page-draft', 'mcp.page-add-to-draft', 'mcp.page-composer', timeout=480, red=_alter_byte)
def through_the_agent_tools(ctx):
    """share_page, inspect_page, page_draft and drive_page_composer; the albums are read from the server."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        tested(ctx, service)
        items = in_history(ctx, files(ctx, scope, 3), service)
        items[1]['caption'] = 'from an agent'
        given = [{'history_id': i['id'], **({'caption': i['caption']} if i['caption'] else {})} for i in items]
        operation = tool(ctx, 'share_page', items=given, title='By an agent', profile_id=service.profile_id)['operationId']
        ctx.expect(history._settle(ctx, operation)['state'] == 'completed', 'share_page shares the album')
        row = album_row(ctx)
        ctx.text.link = link_of(row)
        ctx.break_here()
        wrong = album_truth.differences(shared(ctx, scope, ctx.text.link), 'By an agent', items)
        ctx.expect(not wrong, 'the album on the server is what the agent asked for: ' + '; '.join(wrong))
        seen = tool(ctx, 'inspect_page', id=row['id'])
        ctx.expect([(i['sha256'], i['caption']) for i in seen['items']] == [(i['sha256'], i['caption']) for i in items], 'inspect_page lists the same')

        tool(ctx, 'page_draft', action='add', history_ids=[items[0]['id']])
        tool(ctx, 'page_draft', action='add', paths=[items[1]['path']])
        now = tool(ctx, 'page_draft', action='get')
        ctx.expect([r['sha256'] for r in now['draft']['rows']] == [i['sha256'] for i in items[:2]], 'page_draft holds both pictures')
        now['draft']['title'] = 'Second'
        tool(ctx, 'page_draft', action='set', draft=now['draft'], revision=now['revision'])
        tool(ctx, 'drive_page_composer', action='open')
        tool(ctx, 'drive_page_composer', action='caption', index=0, text='moved last')
        tool(ctx, 'drive_page_composer', action='move', from_index=0, to_index=1)
        ctx.frame('driven-by-tools', window='album')
        state = tool(ctx, 'drive_page_composer', action='share')
        ctx.expect(history._settle(ctx, state['operationId'])['state'] == 'completed', 'the window shares the album')
        second = [items[1] | {'caption': ''}, items[0] | {'caption': 'moved last'}]
        wrong = album_truth.differences(shared(ctx, scope, link_of(album_row(ctx))), 'Second', second)
        ctx.expect(not wrong, 'the second album is as it was arranged with the tools: ' + '; '.join(wrong))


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


@recipe('mcp.decide-upload', 'mcp.false-alarm', timeout=420, red=_turn_check_off)
def decided_by_an_agent(ctx):
    """An agent reads what was found, saves a false alarm and decides; the server gets what it decided."""
    with text.lane(ctx, sensitiveTextCheck=CHECK) as scope:
        service = server(ctx, scope, 'region')
        ctx.break_here()
        for choice in ('redact_upload', 'upload', 'cancel'):
            path, shown = written(scope, choice + '.png', private_lines(), 1)
            before = writes(ctx, scope, service)
            reply = ctx.call('upload.files', {'paths': [path], 'profileId': service.profile_id, 'sensitiveText': 'report'})
            operation = reply['operationId']
            found = ctx.wait(lambda: (s if (s := ctx.call('operation.inspect', {'id': operation})).get('phase') == 'sensitive_text_found' else None),
                             'the check to wait for a decision', timeout=45)['sensitive']
            ctx.expect(found['found'].get('email') == 1 and found['complete'], 'the agent is told that one address was found')
            ctx.expect(writes(ctx, scope, service) == before, 'nothing is sent before the decision')
            if choice == 'cancel':
                ctx.expect(tool(ctx, 'report_false_alarm', id=operation)['saved'] is True, 'report_false_alarm saves a report')
                listed = tool(ctx, 'list_false_alarm_reports')['reports']
                ctx.expect([r['operationId'] for r in listed] == [operation], 'list_false_alarm_reports names it')
            tool(ctx, 'decide_upload', id=operation, choice=choice, prompt=found['prompt'])
            history._settle(ctx, operation)
            if choice == 'cancel':
                ctx.expect(writes(ctx, scope, service) == before, 'cancel sends nothing')
                continue
            row = next(r for r in ctx.call('history.list', {'limit': 5})['records'] if r.get('operationId') == operation)
            got = text.pixels(download(ctx, scope, link_of(row)))
            wrong = judged(shown, got) if choice == 'redact_upload' else [] if got.tobytes() == shown.tobytes() else ['the picture changed']
            ctx.expect(not wrong, choice + ' does what it says to the bytes on the server: ' + '; '.join(wrong))


# ------------------------------------------------------------------ Settings that change what is uploaded

def _undo_settings(ctx):
    """Red: the settings the clicks saved are taken back before the captures."""
    ctx.text.scope.patch({'preferences': ctx.text.undo})


@recipe('capture.sensitive-check', 'capture.sensitive-kinds', 'capture.sensitive-apply-all', desktop_drawn=True, timeout=720, red=_undo_settings)
def check_settings(ctx):
    """Turned on in Settings, email on Redact automatically, Off and Warn: each does what it says to the next capture."""
    settings.opened(ctx, 5)
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        text.bind(ctx, scope, 'region', text.CHORD)
        kinds = lambda: ctx.call('settings.get')['document']['preferences'].get('sensitiveTextCheck') or {}
        ctx.text.undo = {'sensitiveTextCheck': OFF}
        settings.scroll_click(ctx, 'sensitiveTextCheck')
        ctx.wait(lambda: kinds().get('enabled') is True, 'the check is on')
        settings.choose(ctx, 'sensitiveTextKind_email', 2)
        ctx.wait(lambda: kinds()['kinds'].get('email') == 'redact', 'email is on Redact automatically')
        settings.frame(ctx, 'email-redact', 5)
        page = ctx.fixture('proof-page')
        ctx.break_here()

        def taken():
            page.up()
            previous = (newest(ctx) or {}).get('id')
            shown, _ = capture(ctx, scope, page, private_lines())
            return shown, previous
        shown, previous = taken()
        wrong = judged(shown, text.pixels(download(ctx, scope, link_of(uploaded(ctx, previous)))))
        ctx.expect(not wrong, 'Redact automatically covers the address without asking: ' + '; '.join(wrong))

        ctx.view('ui.show', {'view': 'settings'})
        settings.choose(ctx, 'sensitiveTextKind_email', 0)
        ctx.wait(lambda: kinds()['kinds'].get('email') == 'off', 'email is Off')
        shown, previous = taken()
        got = text.pixels(download(ctx, scope, link_of(uploaded(ctx, previous))))
        ctx.expect(got.tobytes() == shown.tobytes(), 'Off leaves the address alone')

        ctx.view('ui.show', {'view': 'settings'})
        settings.scroll_click(ctx, 'sensitiveTextApplyAll')
        ctx.keys('Down', 'Down', 'Return')
        ctx.wait(lambda: set(kinds()['kinds'].values()) == {'warn'}, 'Apply to all sets every kind to Warn')
        settings.frame(ctx, 'all-warn', 5)
        taken()
        appears(ctx, 'sensitive', 'Warn asks before uploading')
        ctx.click('text:Cancel', window='sensitive')
        gone(ctx, 'sensitive', 'the panel to close')


def framed(original, saved, share, least, most, backdrop):
    """What is wrong with a styled SAVED: the documented padding, the backdrop in its corner, the capture untouched inside."""
    padding = min(most, max(least, round(min(original.size) * share)))
    size = (original.width + 2 * padding, original.height + 2 * padding)
    if saved.size != size:
        return ['the picture is %dx%d, not %dx%d' % (*saved.size, *size)]
    inside = 34      # Past the rounded corners and their antialiased edge.
    box = (inside, inside, original.width - inside, original.height - inside)
    wrong = []
    if saved.crop(tuple(v + padding for v in box)).convert('RGB').tobytes() != original.crop(box).tobytes():
        wrong.append('the capture inside the frame changed')
    if saved.getpixel((1, 1)) != backdrop:
        wrong.append('the backdrop is %s, not %s' % (saved.getpixel((1, 1)), backdrop))
    return wrong


def rgba(data):
    from PIL import Image
    return Image.open(io.BytesIO(data)).convert('RGBA')


@recipe('capture.capture-style', 'capture.capture-style-look', 'capture.capture-style-custom', desktop_drawn=True, timeout=720, red=_undo_settings)
def style_settings(ctx):
    """Style screenshots, the Paper look, then a custom look without a backdrop: the uploaded captures have those frames."""
    settings.opened(ctx, 1)
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region')
        text.bind(ctx, scope, 'region', text.CHORD)
        style = lambda: ctx.call('settings.get')['document']['preferences'].get('captureStyle') or {}
        ctx.text.undo = {'captureStyle': None}
        settings.scroll_click(ctx, 'captureStyleEnabled')
        ctx.wait(lambda: style().get('enabled') is True, 'Style screenshots is on')
        settings.choose(ctx, 'captureStyleLook', 2)
        ctx.wait(lambda: style()['backdrop'].get('color', '').lower() == '#efeee9', 'Paper is saved')
        settings.frame(ctx, 'paper', 1)
        page = ctx.fixture('proof-page')
        ctx.break_here()

        def taken():
            page.up()
            previous = (newest(ctx) or {}).get('id')
            shown, _ = capture(ctx, scope, page, text.fresh_lines(3))
            return shown, rgba(download(ctx, scope, link_of(uploaded(ctx, previous))))
        wrong = framed(*taken(), .07, 24, 160, (0xef, 0xee, 0xe9, 255))
        ctx.expect(not wrong, 'the uploaded capture has the Paper frame: ' + '; '.join(wrong))

        ctx.view('ui.show', {'view': 'settings'})
        settings.choose(ctx, 'captureStyleLook', 4)
        settings.choose(ctx, 'captureStyleBackdrop', 3)
        ctx.wait(lambda: style()['backdrop'].get('kind') == 'none', 'a custom look without a backdrop is saved')
        settings.choose(ctx, 'captureStylePadding', 2)
        ctx.wait(lambda: style().get('padding') == 'large', 'Large padding is saved')
        settings.frame(ctx, 'custom', 1)
        shown, got = taken()
        wrong = framed(shown, got, .11, 40, 256, (0, 0, 0, 0))
        ctx.expect(not wrong, 'the uploaded capture has the custom frame: ' + '; '.join(wrong))


def _undo_style(ctx):
    """Red: the style is undone before Upload."""
    ctx.keys('Ctrl+Z', 'Ctrl+Z', 'Ctrl+Z')


@recipe('editor.tool-style', 'editor.style', timeout=300, red=_undo_style)
def style_in_the_editor(ctx):
    """S, Style this image, Paper and Large: the uploaded picture has that frame."""
    with text.lane(ctx) as scope:
        service = server(ctx, scope, 'region', 'edit')
        path, original = written(scope, 'plain.png', text.fresh_lines(3), None)
        previous = (newest(ctx) or {}).get('id')
        identity = ctx.call('editor.open', {'source': 'file', 'path': path})['operationId']
        ctx.wait(lambda: ctx.windows({'title': '^Edit '}), 'the editor to open', timeout=30)
        ctx.view('editor.view', {'id': identity, 'action': 'inspect'})
        ctx.focus('editor')
        ctx.keys('S')
        ctx.click('text:Style this image', window='editor')
        ctx.click('editorStyleLook', window='editor')
        ctx.keys('Home', 'Down', 'Down', 'Return')
        ctx.click('editorStylePaddingLarge', window='editor')
        ctx.frame('styled', window='editor')
        ctx.break_here()
        ctx.keys('Ctrl+Return')
        got = rgba(download(ctx, scope, link_of(uploaded(ctx, previous))))
        wrong = framed(original, got, .11, 40, 256, (0xef, 0xee, 0xe9, 255))
        ctx.expect(not wrong, 'the uploaded picture has the frame chosen: ' + '; '.join(wrong))
