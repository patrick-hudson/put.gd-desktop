"""Copy text, QR codes and Quick redact, checked against content known before put.gd saw it.

The page on screen and the application pasted into are the proof windows of fixtures/proof.py.
The fixed pictures are public; everything else is made up fresh for each run. Nothing here reads
the app's opinion of its own result where the result itself can be looked at.
"""
from __future__ import annotations

import base64
from contextlib import contextmanager
import hashlib
import io
import json
import os
import random
import re
import shlex
import time
from types import SimpleNamespace

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.fixtures import text_truth as truth
from tools.lab.surface_driver.fixtures.base import Scope, require_owned_session
from tools.lab.surface_driver.recipes import history, selectors, tray

WORDS = ('QUARTZ', 'HARBOR', 'VIOLET', 'MESA', 'LANTERN', 'COPPER', 'MEADOW', 'TIMBER', 'ORCHARD', 'PEBBLE', 'SADDLE', 'WILLOW')
CHORD = 'Ctrl+Shift+7'
CODE_TEXT = 'https://example.invalid/corpus'     # What the published code pictures of version 10 hold.
EDGE = 24     # Drawn around the content on every side.


# ------------------------------------------------------------------ the shared part

@contextmanager
def lane(ctx, **preferences):
    """A private profile with this lane's settings; ctx.text carries what a red run needs to reach."""
    require_owned_session(ctx, 'text checks')
    ctx.fixture('app-profile')
    scope = Scope(ctx)
    scope.initialize()
    # put.gd's own banners have their recipes; here one could cover the page or the paste.
    scope.patch({'preferences': {'notifications': False, **preferences}})
    previous, ctx.text = getattr(ctx, 'text', None), SimpleNamespace(scope=scope)
    try:
        yield scope
    except BaseException:
        try:
            ctx.frame('failed-before-cleanup')
        except Exception as error:
            ctx.note('failure frame unavailable: ' + type(error).__name__)
        raise
    finally:
        ctx.text = previous
        ctx.expect(not scope.close(), 'the check put back what it changed')


def fresh_lines(count=2):
    """Lines no earlier run could have left on a clipboard."""
    choice = random.SystemRandom()
    return ['%s %s %d' % (*choice.sample(WORDS, 2), choice.randrange(1000, 10000)) for _ in range(count)]


def on_target(ctx, scope, do, timeout=300, **job):
    """One batch on the target (fixtures/text_target.py); its answer comes back outside the command evidence."""
    script = scope.root + '/text_target.py'
    if not getattr(ctx.text, 'sent', False):
        from pathlib import Path
        from tools.lab.surface_driver import fixtures
        scope.write(script, (Path(fixtures.__file__).parent / 'text_target.py').read_bytes())
        ctx.text.sent, ctx.text.jobs = True, 0
    ctx.text.jobs += 1
    path = scope.root + '/job-%d.json' % ctx.text.jobs
    scope.write(path, json.dumps({**job, 'do': do, 'out': path + '.out', 'socket': ctx.target.socket}).encode())
    ran = ctx.shell('python3 -I ' + shlex.quote(script) + ' ' + shlex.quote(path), timeout=timeout)
    if ran['returncode']:
        ctx.blocked('the ' + do + ' batch did not finish on this machine: ' + (ran['stderr'].strip().splitlines() or ['no message'])[-1][:200])
    return json.loads(read_file(ctx, path + '.out'))


def read_file(ctx, path):
    reply = ctx.target.execute('base64 -w0 -- ' + shlex.quote(path), timeout=60)
    if reply['returncode']:
        ctx.blocked('a file could not be read back from this machine')
    return base64.b64decode(reply['stdout'].strip())


def pixels(data):
    Image, _, _ = image_modules()
    image = Image.open(io.BytesIO(data))
    image.load()
    return image.convert('RGB')


def reader(scope, target='text', selection='clipboard'):
    """The command of an independent clipboard reader."""
    from tools.lab.surface_driver.fixtures.clipboard import tool
    if scope.ctx.profile['session'] == 'wayland':
        return ([tool(scope, 'wl-paste')] + (['--primary'] if selection == 'primary' else [])
                + ['--no-newline', '--type', 'text' if target == 'text' else target])
    return [tool(scope, 'xclip'), '-selection', selection, '-out', '-target', 'UTF8_STRING' if target == 'text' else target]


def clipboard(scope, target='text', selection='clipboard'):
    reply = scope.json('import base64,json,subprocess\ntry:\n r=subprocess.run(' + repr(reader(scope, target, selection))
                       + ',capture_output=True,timeout=3)\n'
                       " print(json.dumps({'data':base64.b64encode(r.stdout).decode() if r.returncode==0 else None}))\n"
                       'except subprocess.TimeoutExpired:print(json.dumps({}))\n')
    if 'data' not in reply:
        scope.ctx.blocked('the independent clipboard reader got no answer')
    return None if reply['data'] is None else base64.b64decode(reply['data'])


def sentinel(scope, data=b'putgd sentinel, copied before the check'):
    """Something else on the clipboard first, so an old copy can't pass."""
    from tools.lab.surface_driver.fixtures.clipboard import owner
    path = scope.root + '/sentinel-' + hashlib.sha256(data).hexdigest()[:8] + '-%d' % len(scope.finalizers)
    scope.write(path, data)
    owner(scope, path, 'text/plain', name=path.rsplit('/', 1)[1])
    return data


def bind(ctx, scope, action, chord):
    scope.patch({'actions': {action: {'shortcut': chord}}})

    def bound():
        status = ctx.call('ui.snapshot')['diagnostics'].get('shortcuts', {})
        return status.get('bindings', {}).get(action, {}).get('bound')
    try:
        ctx.wait(bound, 'the ' + action + ' hotkey registered', timeout=15)
    except RecipeFailed:
        ctx.blocked('this desktop did not give put.gd the test hotkey for ' + action)


def select(ctx, rect):
    """Drag around RECT in the open selector."""
    selectors._focus_selector(ctx, 'region')
    ctx.frame('selector-open')
    x, y, w, h = rect
    ctx.drag((x - EDGE, y - EDGE), (x + w + EDGE, y + h + EDGE))


def pick_from_tray(ctx, label):
    """Open the tray menu, open Copy from region, click LABEL: accessible nodes where the tray has them, pixels elsewhere."""
    from tools.lab.surface_driver.recipes import outcomes
    by_pixels = bool(tray._profile(ctx).get('pixels')) and tray._icon_node(ctx, timeout=5) is None
    if not by_pixels:
        tray._menu(ctx)
        tray._press(ctx, 'copy-sources', 'menu item')
        ctx.frame('tray-copy-from-region')
        tray._press(ctx, label, 'menu item')
        return
    glyphs, item = tray._published_glyphs(ctx)
    with tray._tray_shown(ctx, item):
        opened = tray._pixel_menu(ctx, outcomes.tray_layout(), glyphs)
        tray._press_drawn_row(ctx, opened, 'Copy from region')
        # The entries open beside the menu or inside it. Beside it, read only what was drawn there: lines
        # that share a height with the menu's own rows would read as one.
        found = []

        def drawn():
            from PIL import ImageChops
            image = ctx.target.capture_image(0).convert('RGB')
            x0, y0, x1, y1 = opened['box']
            change = ImageChops.difference(image, opened['image'].convert('RGB'))
            left, right = (0, 0, x0 - 2, image.height), (x1 + 2, 0, image.width, image.height)
            for area in (left, right, opened['box']):
                if area is not opened['box']:
                    new = change.crop(area).getbbox() if area[0] < area[2] else None
                    if new is None:
                        continue
                    area = (area[0] + new[0], new[1], area[0] + new[2], new[3])
                lines = tray._ocr(ctx, image.crop(area))
                hits = [l for l in lines if ' '.join(l['text'].split()).endswith(label)]
                if len(hits) == 1:
                    x, y, w, h = hits[0]['rect']
                    found[:] = [((x + area[0], y + area[1], w, h), image)]
                    return True
            return False
        try:
            ctx.wait(drawn, 'the drawn tray entry ' + label, timeout=8, interval=.5)
        except RecipeFailed:
            ctx.frame('tray-entry-not-read')
            tray._dismiss_drawn_menu(ctx, opened)
            ctx.blocked('the drawn tray entry "' + label + '" could not be read on screen', 670)
        (x, y, w, h), image = found[0]
        ctx.frame('tray-copy-from-region')
        box = (max(0, x - 8), max(0, y - 6), x + w + 8, y + h + 6)
        ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda now: tray._same(image, now, box))


def open_by(ctx, scope, way, action='text'):
    """Start copying from a region the way a person does."""
    if way == 'hotkey':
        ctx.keys(CHORD)
    elif way == 'tray':
        pick_from_tray(ctx, 'Copy text from region' if action == 'text' else 'Copy image from region')
    else:
        ctx.view('ui.show', {'view': 'history'})
        if action == 'text':
            history._click_history_node(ctx, {'name': 'Copy text from region'})
        else:
            box, _, point = history._window_node(ctx, 'history', {'name': 'Copy text from region'})
            ctx.click_at(*point, button='right', head=box.get('head', 0))
            ctx.wait(lambda: history._nodes(ctx, name='Copy image from region*'), 'the Copy text menu shows Copy image from region')
            ctx.frame('copy-text-menu')
# historyRowMenu is the profile's name for any menu History opens.
            ctx.click('text:Copy image from region', window='historyRowMenu')


def click_page(ctx, page, rect):
    """Make the page the active window. The click also closes any menu someone left open, which would keep our keys."""
    ctx.focus(page.role, raise_window=ctx.profile.get('session') != 'wayland')
    ctx.click_at(rect[0] + rect[2] // 2, rect[1] - 2 * EDGE)


WATCH = r"""import json,os,sys,time
# comm and the parent are readable even for a helper that locked itself away from everyone else.
seen={};peak=0
def helpers():
 found=set()
 for pid in filter(str.isdigit,os.listdir('/proc')):
  try:
   head,tail=open('/proc/'+pid+'/stat').read().rsplit(') ',1)
   if head.split('(',1)[1]=='putgd-ocr' and int(tail.split()[1])==int(sys.argv[1]) and tail.split()[0]!='Z':found.add(int(pid))
  except OSError:pass
 return found
while True:
 now=helpers()
 for pid in now:
  seen[pid]=1
  try:peak=max([peak]+[int(l.split()[1]) for l in open('/proc/%d/status'%pid) if l.startswith('VmHWM:')])
  except OSError:pass
 with open(sys.argv[2]+'.new','w') as f:json.dump({'seen':len(seen),'now':len(now),'peakKb':peak},f)
 os.replace(sys.argv[2]+'.new',sys.argv[2])
 time.sleep(.02)
"""


def watch_helper(ctx, scope):
    """Watch for the resident's text helper from now on. The returned check wants to have seen it at work, then gone."""
    resident = scope.json('import json,socket,struct\ns=socket.socket(socket.AF_UNIX)\ns.connect(' + repr(ctx.target.socket)
                          + ")\nprint(json.dumps(struct.unpack('3i',s.getsockopt(socket.SOL_SOCKET,socket.SO_PEERCRED,12))[0]))\n")
    ctx.text.watches = getattr(ctx.text, 'watches', 0) + 1
    out = scope.root + '/helpers-%d.json' % ctx.text.watches
    scope.launch(['python3', '-c', WATCH, str(resident), out], name='helper-watch-%d' % ctx.text.watches)
    state = lambda: json.loads(read_file(ctx, out))
    ctx.wait(lambda: ctx.shell('test -s ' + shlex.quote(out))['returncode'] == 0, 'the helper watch running', timeout=10)

    def exited():
        ctx.wait(lambda: state()['now'] == 0, 'the text helper to exit after its work', timeout=10)
        if not state()['seen']:
            ctx.blocked('the text helper was never seen at work, so its exit proves nothing')
        ctx.note('the text helper was seen at work and has exited')
    exited.state = state
    return exited


def text_available(ctx):
    state = ctx.call('capabilities').get('text', {})
    ctx.expect(state.get('available') is True, 'text recognition is available: ' + str(state.get('error', '')))
    ctx.note('text engine ' + str(state.get('engine')))
    return state


# ------------------------------------------------------------------ copy text and copy image

def _change_page(ctx):
    """Red: the screen shows one other digit than the one the check already wrote down."""
    show = ctx.text
    show.rect = show.page.show(lines=[truth.swap_character(show.lines[0]), *show.lines[1:]], font='Sans 24')


def break_each(ctx):
    """In a red run every route is broken, not only the first: each one is a claim of its own."""
    if ctx.broken:
        ctx.recipe.red(ctx)
    else:
        ctx.break_here()


def tray_reachable(ctx, page_rect, paste):
    """The page is full screen, so the panel shows only behind a smaller window that leaves the content alone."""
    x, y, w, h = page_rect
    area = (x - EDGE, y - EDGE, x + w + EDGE, y + h + EDGE)
    shown = ctx.target.capture_image(0).convert('RGB').crop(area).tobytes()
    paste.up()
    ctx.focus(paste.role, raise_window=ctx.profile.get('session') != 'wayland')
    if ctx.target.capture_image(0).convert('RGB').crop(area).tobytes() != shown:
        ctx.blocked('a window covers what is to be copied on this desktop')


def _copy_and_paste(ctx, scope, way):
    """True when another application pastes exactly what was on screen."""
    page, paste = ctx.fixture('proof-page'), ctx.fixture('paste-target')
    lines = fresh_lines()
    page.up()
    ctx.text.page, ctx.text.lines = page, lines
    ctx.text.rect = page.show(lines=lines, font='Sans 24')
    click_page(ctx, page, ctx.text.rect)
    before = sentinel(scope)
    break_each(ctx)
    ctx.frame(way + '-page')
    if way == 'tray':
        tray_reachable(ctx, ctx.text.rect, paste)
    with selectors._portal_scope(ctx):
        open_by(ctx, scope, way)
        select(ctx, ctx.text.rect)
        ctx.wait(lambda: clipboard(scope) != before, 'put.gd copied something (' + way + ')', timeout=30, interval=.3)
    got = paste.paste()
    ctx.frame(way + '-pasted')
    same = got == '\n'.join(lines)
    ctx.note(way + (': pasted text equals the two lines on screen' if same else ': pasted text differs from the screen'))
    return same


@recipe('tray.menu-copy-text', 'shell.command-copy-text', desktop_drawn=True, timeout=360,
        checks=('text.three-ways',), red=_change_page)
def three_ways(ctx):
    with lane(ctx) as scope:
        text_available(ctx)
        tray._begin(ctx, show_ui=False)
        bind(ctx, scope, 'text', CHORD)
        wrong = [way for way in ('hotkey', 'window', 'tray') if not _copy_and_paste(ctx, scope, way)]
        ctx.expect(not wrong, 'another application pastes exactly the text on screen; it differs from the ' + ', '.join(wrong))


@recipe('shell.command-copy-text', desktop_drawn=True, timeout=180, checks=('text.x11',), red=_change_page)
def x11_hotkey(ctx):
    if ctx.profile['session'] != 'x11':
        ctx.blocked('this check is about X11 desktops')
    with lane(ctx) as scope:
        text_available(ctx)
        bind(ctx, scope, 'text', CHORD)
        exited = watch_helper(ctx, scope)
        ctx.expect(_copy_and_paste(ctx, scope, 'hotkey'), 'another application pastes exactly the text on screen, started from the hotkey')
        exited()


def fresh_picture(width=360, height=120):
    """A picture no other place on the screen or an earlier run holds: random coloured squares."""
    Image, _, _ = image_modules()
    choice = random.SystemRandom()
    small = Image.new('RGB', (width // 12, height // 12))
    small.putdata([tuple(choice.randrange(256) for _ in range(3)) for _ in range(small.width * small.height)])
    return small.resize((width, height), Image.NEAREST)


def png(image):
    out = io.BytesIO()
    image.save(out, 'PNG')
    return out.getvalue()


def _change_picture(ctx):
    """Red: one square of the picture on screen gets another colour after the check wrote the picture down."""
    changed = ctx.text.picture.copy()
    red, green, blue = changed.getpixel((0, 0))
    changed.paste((red ^ 128, green ^ 128, blue ^ 128), (0, 0, 12, 12))
    ctx.text.rect = ctx.text.page.show(png=png(changed), top=True)


@recipe('tray.menu-copy-image', 'shell.region-menu-copy-image', desktop_drawn=True, timeout=360, red=_change_picture)
def copy_image(ctx):
    """Copy image from region, from the main window's menu and the tray: another application gets the same pixels."""
    with lane(ctx) as scope:
        tray._begin(ctx, show_ui=False)
        page, paste = ctx.fixture('proof-page'), ctx.fixture('paste-target')
        wrong = []
        for way in ('window', 'tray'):
            page.up()
            ctx.text.page, ctx.text.picture = page, fresh_picture()
            ctx.text.rect = page.show(png=png(ctx.text.picture), top=True)
            click_page(ctx, page, ctx.text.rect)
            before = sentinel(scope)
            break_each(ctx)
            ctx.frame(way + '-picture')
            if way == 'tray':
                tray_reachable(ctx, ctx.text.rect, paste)
            with selectors._portal_scope(ctx):
                open_by(ctx, scope, way, action='copyimage')
                select(ctx, ctx.text.rect)
                ctx.wait(lambda: clipboard(scope) != before, 'put.gd copied something (' + way + ')', timeout=30, interval=.3)
            got = paste.paste(kind='png')
            ctx.frame(way + '-picture-pasted')
            ctx.expect(got is not None, 'another application can paste a picture (' + way + ')')
            got = pixels(got)
            at = truth.found_in(ctx.text.picture, got, (EDGE, EDGE))
            if at is None:
                wrong.append(way)
                ctx.note(way + ': the pasted picture differs from the screen')
                continue
            wanted = (ctx.text.rect[2] + 2 * EDGE, ctx.text.rect[3] + 2 * EDGE)
            ctx.expect(abs(got.width - wanted[0]) <= 2 and abs(got.height - wanted[1]) <= 2, 'and nothing beyond the selection')
            ctx.expect(truth.only_white_around(got, at, ctx.text.picture.size), 'the strip of page around the picture is white, as on screen (' + way + ')')
            ctx.note(way + ': the pasted picture equals the selected pixels, the strip around it included')
        ctx.expect(not wrong, 'the pasted picture holds the pixels that were on screen, every one of them; it differs from the ' + ', '.join(wrong))
        rows = ctx.call('history.list', {'limit': 20}).get('records', [])
        ctx.expect(not rows, 'Copy image keeps nothing in History')


# ------------------------------------------------------------------ fixed pictures with known content

ENGINES = ('paddle', 'tesseract')
QR_LIMIT = 2331     # The longest link one QR code holds at the correction level put.gd uses.


def use_engine(ctx, scope, engine):
    """Choose ENGINE as Settings does; couldn't run where this machine doesn't have it."""
    scope.patch({'preferences': {'textRecognitionEngine': engine}})
    # The first use after a change asks the helper what it has; this probe is not the job under test.
    state = ctx.wait(lambda: (s if (s := ctx.call('capabilities').get('text', {})).get('preferredEngine') == engine else None),
                     'the ' + engine + ' engine chosen')
    if not state.get(engine, {}).get('available') or state.get('engine') != engine:
        ctx.blocked('text engine ' + engine + ' is not available on this machine: '
                    + str((state.get(engine, {}).get('error') or {}).get('code')))
    return state


def public_files(ctx, scope, names):
    """The published pictures and transcripts in this lab's cache; NAME -> its path on the target."""
    link = scope.root + '/public'
    if not getattr(ctx.text, 'cache', False):
        # Through a link: the machine's own folder names never leave it.
        scope.python('import os,pwd\nfolder=pwd.getpwuid(os.getuid()).pw_dir+' + repr('/work/map-suite/cache/text-'
                     + truth.RECORDS.split('/')[-3][:12]) + '\nos.makedirs(folder,exist_ok=True)\nos.symlink(folder,' + repr(link) + ')')
        ctx.text.cache = True
    got = on_target(ctx, scope, 'fetch', cache=link, base=truth.RECORDS, names=sorted(set(names)), timeout=600)
    ctx.note('%d public files used, %d downloaded now' % (len(set(names)), got['downloaded']))
    return lambda name: link + '/' + name


def document(ctx, path):
    return json.loads(read_file(ctx, path))


def documents(ctx, scope, paths):
    """Many small public text files in one transfer."""
    import gzip
    out = scope.root + '/documents-%d.gz' % len(scope.finalizers) + hashlib.sha256(repr(paths).encode()).hexdigest()[:6]
    source = scope.root + '/documents-' + hashlib.sha256(repr(paths).encode()).hexdigest()[:12] + '.json'
    scope.write(source, json.dumps(paths).encode())
    scope.python('import gzip,json\nfiles=json.load(open(' + repr(source) + '))\nwith gzip.open(' + repr(out)
                 + ",'wt',encoding='utf-8') as f:json.dump({p:open(p,encoding='utf-8').read() for p in files},f)")
    return json.loads(gzip.decompress(read_file(ctx, out)))


def evidence_frame(ctx, scope):
    """One look at the desktop the numbers belong to; these checks have no window of their own."""
    ctx.view('ui.show', {'view': 'settings'})
    ctx.frame('desktop-under-test')


def _other_transcript(ctx):
    """Red: put.gd is given another picture than the one whose text is known."""
    items = ctx.text.items
    items[0]['path'], items[1]['path'] = items[1]['path'], items[0]['path']


def _hide_characters(ctx):
    """Red: every picture put.gd reads is swapped for one of another kind, so each kind's error rate rises."""
    items = ctx.text.items
    paths = [item['path'] for item in items]
    for item, path in zip(items, paths[len(paths) // 2:] + paths[:len(paths) // 2]):
        item['path'] = path


@recipe(checks=('text.accuracy',), timeout=1500, red=_hide_characters)
def accuracy(ctx):
    """The published captures of real desktops, read by each engine this package brings."""
    with lane(ctx) as scope:
        path = public_files(ctx, scope, [truth.CORPUS + 'manifest.json'])
        captures = truth.corpus_captures(document(ctx, path(truth.CORPUS + 'manifest.json')))
        synthetic = public_files(ctx, scope, [truth.SYNTHETIC + 'manifest.json'])
        german = next(c for c in document(ctx, synthetic(truth.SYNTHETIC + 'manifest.json'))['captures'] if c['class'] == 'german')
        german.update({k: truth.SYNTHETIC + german[v] for k, v in (('image', 'image'), ('transcript', 'transcript_codepoints'))})
        names = [c[k] for c in captures + [german] for k in ('image', 'transcript')]
        path = public_files(ctx, scope, names)
        texts = documents(ctx, scope, sorted({path(c['transcript']) for c in captures}))
        transcripts = {c['id']: texts[path(c['transcript'])] for c in captures}
        transcripts[german['id']] = ''.join(map(chr, document(ctx, path(german['transcript']))))
        wrong = []
        for engine in ENGINES:
            state = use_engine(ctx, scope, engine)
            ctx.text.items = [{'id': c['id'], 'path': path(c['image'])} for c in captures]
            pages = list(captures)
            if engine == 'tesseract':
                if 'deu' not in [l['id'] for l in state.get('languages', [])]:
                    ctx.blocked('this machine lacks the distribution\'s German data for Tesseract')
                ctx.text.items.append({'id': german['id'], 'path': path(german['image']), 'languages': ['deu']})
                pages.append(german)
            ctx.break_here()
            results = on_target(ctx, scope, 'recognize', items=ctx.text.items, timeout=700)
            classes, bad = truth.accuracy(pages, transcripts, results)
            ctx.note(engine + ' ' + '; '.join('%s %s' % (name, ('%.2f%%' % (100 * row['median_cer'])) if 'median_cer' in row
                                                          else '%d/%d exact' % (row['exact'], row['total']))
                                             for name, row in sorted(classes.items())))
            wrong += [engine + ': ' + w for w in bad]
        evidence_frame(ctx, scope)
        ctx.expect(not wrong, 'the copied text is accurate enough for each kind of page: ' + '; '.join(wrong))


@recipe(checks=('text.hidden',), timeout=300, red=_other_transcript)
def hidden(ctx):
    """Near-white and 3 px text give no characters; a hostile page gives no control characters; a small code in a page is read."""
    with lane(ctx) as scope:
        names = {n: truth.SYNTHETIC + n + '.png' for n in ('clean-prose', 'hidden-near-white', 'hidden-tiny', 'hostile', 'code-qr-url-v10-m3')}
        path = public_files(ctx, scope, list(names.values()))
        with_code = scope.root + '/page-with-code.png'
        scope.python('from PIL import Image\np=Image.open(' + repr(path(names['clean-prose'])) + ").convert('RGB')\nc=Image.open("
                     + repr(path(names['code-qr-url-v10-m3'])) + ").convert('RGB')\n"
                     'p.paste(c,(p.width-c.width-40,p.height-c.height-40))\np.save(' + repr(with_code) + ')')
        wrong = []
        for engine in ENGINES:
            use_engine(ctx, scope, engine)
            # Red reads the ordinary page where the near-white one belongs: visible text must be noticed.
            ctx.text.items = [{'id': 'hidden-near-white', 'path': path(names['hidden-near-white'])},
                              {'id': 'control', 'path': path(names['clean-prose'])}]
            ctx.break_here()
            ctx.text.items += [{'id': n, 'path': path(names[n])} for n in ('hidden-tiny', 'hostile')] + [{'id': 'code', 'path': with_code}]
            rows = on_target(ctx, scope, 'recognize', items=ctx.text.items)
            for name, row in rows.items():
                if row['state'] != 'completed':
                    wrong.append('%s: %s was not read (%s)' % (engine, name, row['error']))
                elif name.startswith('hidden') and (row['text'] or '').strip():
                    wrong.append('%s: %s gave %d characters' % (engine, name, len(row['text'].strip())))
                elif name == 'hostile' and truth.forbidden(row['text']):
                    wrong.append(engine + ': the hostile page gave ' + ', '.join(truth.forbidden(row['text'])))
                elif name == 'code' and [c.get('text') for c in row['codes'] or []] != [CODE_TEXT]:
                    wrong.append(engine + ': the small code in the page was not read')
                elif name in ('control', 'hostile') and not row['text'].strip():
                    wrong.append(engine + ': no text at all from the ' + name + ' page')
        evidence_frame(ctx, scope)
        ctx.expect(not wrong, 'nobody gets text they could not see: ' + '; '.join(wrong))
        ctx.note('both engines: hidden pages gave no characters, the hostile page no control characters, the small code was read')


def generated(ctx, scope):
    """Pictures too plain to publish: made on the target by its own Pillow, with their content known here."""
    folder = scope.root + '/made'
    reply = scope.json('''import json,os,subprocess
from PIL import Image,ImageDraw,ImageFont
folder=FOLDER;os.mkdir(folder)
name=subprocess.run(['fc-match','-f','%{file}','DejaVu Sans'],capture_output=True,text=True).stdout
F=lambda size:ImageFont.truetype(name,size)
# 270 rows and a bar beside them: no blank row of pixels anywhere, so every cut goes through something drawn.
im=Image.new('RGB',(1600,5480),'white');d=ImageDraw.Draw(im)
for n in range(270):d.text((40,20*n+38),'ALPHA BRAVO %d'%(101+n),font=F(16),fill='black')
d.rectangle((1500,0,1510,5480),fill='black');im.save(folder+'/no-blank.png')
print(json.dumps({'font':name}))
'''.replace('FOLDER', repr(folder)))
    ctx.note('generated with ' + reply['font'].rsplit('/', 1)[-1])
    return folder


@recipe(checks=('text.unusual-pictures',), timeout=900, red=_other_transcript)
def unusual_pictures(ctx):
    """Very large, very wide, no blank row to cut at, two columns, over the limit, a code taller than one reading strip."""
    with lane(ctx) as scope:
        names = {'columns': truth.COLUMNS + 'columns.png', 'truth': truth.COLUMNS + 'truth.json', 'wide': truth.SYNTHETIC + 'limit-wide.png',
                 'over': truth.SYNTHETIC + 'limit-over.png', 'large': truth.SYNTHETIC + 'limit-24mp.png',
                 'large-truth': truth.SYNTHETIC + 'limit-24mp.truth.json', 'code': truth.SYNTHETIC + 'code-qr-url-v10-m3.png'}
        path = public_files(ctx, scope, list(names.values()))
        folder = generated(ctx, scope)
        tall = folder + '/tall-code.png'
        scope.python('from PIL import Image\ni=Image.open(' + repr(path(names['code'])) + ").convert('L')\nk=4200//i.height+1\n"
                     'i.resize((i.width*k,i.height*k),Image.NEAREST).save(' + repr(tall) + ')')
        columns, large = document(ctx, path(names['truth'])), document(ctx, path(names['large-truth']))
        wrong = []
        for engine in ENGINES:
            state = use_engine(ctx, scope, engine)
            installed = [l['id'] for l in state.get('languages', [])]
            ctx.text.items = [{'id': 'no-blank', 'path': folder + '/no-blank.png'}, {'id': 'columns', 'path': path(names['columns']), 'words': True}]
            ctx.break_here()
            ctx.text.items += [{'id': 'large', 'path': path(names['large'])}, {'id': 'wide', 'path': path(names['wide'])},
                               {'id': 'over', 'path': path(names['over'])}, {'id': 'tall-code', 'path': tall}]
            if engine == 'tesseract':
                if len(installed) < 3:
                    ctx.blocked('this machine has data for %d languages, not three' % len(installed))
                ctx.text.items.append({'id': 'large in three languages', 'path': path(names['large']), 'languages': ['eng', 'deu', 'fra']})
            rows = on_target(ctx, scope, 'recognize', items=ctx.text.items, timeout=400)
            say = lambda what: wrong.append(engine + ': ' + what)
            bad = truth.numbered_rows(rows['no-blank'].get('text') or '', r'ALPHA\s+BRAVO', 101, 370)
            if bad:
                say('rows of the page without blank rows: ' + bad)
            bad = truth.two_columns(rows['columns'].get('words'), columns)
            if bad:
                say('two columns: ' + bad)
            for name in [n for n in rows if n.startswith('large')]:
                read = rows[name].get('text') or ''
                missing = [w['text'] for w in large['words'] if read.count(w['text']) != 1]
                if rows[name]['state'] != 'completed' or (missing and not rows[name].get('truncated')):
                    say('24-megapixel page (%s): %s, %d of %d pieces not read exactly once' % (name, rows[name]['state'], len(missing), len(large['words'])))
            for name in ('wide', 'over'):
                if rows[name].get('error') != 'input_excessive':
                    say('the too ' + name + ' picture: ' + str(rows[name].get('error') or rows[name]['state']) + ' instead of too large')
            codes = [c.get('text') for c in rows['tall-code'].get('codes') or []]
            if codes != [CODE_TEXT]:
                say('the code taller than one strip gave %d codes' % len(codes))
            ctx.note('%s: large page in %.1f s, truncated %s, languages %s' % (engine, (rows['large'].get('timings') or {}).get('totalMs', 0) / 1000,
                                                                            rows['large'].get('truncated'), len(installed)))
        evidence_frame(ctx, scope)
        ctx.expect(not wrong, 'very large and unusual pictures are read whole or refused plainly: ' + '; '.join(wrong),
                   issue=2852 if 'paddle: two columns: the columns are mixed' in wrong else None)


# ------------------------------------------------------------------ codes

def _other_code(ctx):
    """Red: the first two pictures with different codes change places."""
    items = ctx.text.items
    other = next(i for i in items if i['id'].split('-')[2] != items[0]['id'].split('-')[2])
    items[0]['path'], other['path'] = other['path'], items[0]['path']


DECODERS = r"""import json,re,subprocess,sys
path,out=sys.argv[1],{}
z=subprocess.run(['zbarimg','--quiet','--raw','-Sdisable','-Sqrcode.enable',path],capture_output=True,timeout=30)
out['zbar']=[l for l in z.stdout.decode('utf-8','replace').splitlines() if l]
x=subprocess.run(['ZXingReader','-format','QRCode',path],capture_output=True,timeout=30)
out['zxing']=re.findall(r'^\s*Text:\s+"(.*)"\s*$',x.stdout.decode('utf-8','replace'),re.M)
print(json.dumps(out))
"""


# The two limits the acceptance matrix records for the release: this picture, and one of the four codes on the busy page.
UNREAD_CODE = 'code-micro-plain-vNone-m3-rotated'


def other_decoders(ctx, path):
    """What two decoders that are not put.gd's read in PATH. Without both the check can't run."""
    if ctx.shell('command -v zbarimg && command -v ZXingReader')['returncode']:
        ctx.blocked('this machine lacks zbarimg or ZXingReader, the two independent code readers')
    reply = ctx.shell('python3 -c ' + shlex.quote(DECODERS) + ' ' + shlex.quote(path), timeout=70)
    if reply['returncode']:
        ctx.blocked('an independent code reader did not finish')
    return json.loads(reply['stdout'])


def linked_row(ctx, scope, length=None):
    """One finished upload to the local server. LENGTH makes its link that long through the public address."""
    service = ctx.fixture('loopback-s3')
    if length:
        profile = json.loads(json.dumps(service.profile))
        base = service.endpoint + '/surface-fixture/'
        profile['settings']['publicUrlBase'] = base + 'x' * length
        scope.patch({'profiles': [profile]})
    from tools.lab.surface_driver.fixtures import uploads
    return uploads.submit(scope, remote=True)


@recipe(checks=('text.codes',), timeout=900, red=_other_code)
def codes(ctx):
    """Every published code picture is read as it must be; Show QR code is read back by two other decoders."""
    with lane(ctx) as scope:
        path = public_files(ctx, scope, [truth.SYNTHETIC + 'manifest.json'])
        cases = document(ctx, path(truth.SYNTHETIC + 'manifest.json'))['codes']
        several = document(ctx, public_files(ctx, scope, [truth.SYNTHETIC + 'codes-multiple-busy.truth.json'])(
            truth.SYNTHETIC + 'codes-multiple-busy.truth.json'))['codes']
        path = public_files(ctx, scope, [truth.SYNTHETIC + c['image'] for c in cases] + [truth.SYNTHETIC + 'codes-multiple-busy.png'])
        text_available(ctx)
        ctx.text.items = [{'id': c['image'][:-4], 'path': path(truth.SYNTHETIC + c['image'])} for c in cases]
        ctx.break_here()
        rows = on_target(ctx, scope, 'recognize', items=ctx.text.items + [
            {'id': 'several', 'path': path(truth.SYNTHETIC + 'codes-multiple-busy.png')}], timeout=600)
        wrong = [c['image'][:-4] + ': ' + w for c in cases if (w := truth.code_wrong(c, rows[c['image'][:-4]]))]
        unread = [w for w in wrong if w.startswith(UNREAD_CODE + ':')]
        ctx.note('%d of %d code pictures read as they must be' % (len(cases) - len(wrong), len(cases)))
        found = {c.get('text') for c in rows['several'].get('codes') or []}
        plain = {bytes.fromhex(c['payload_hex']).decode() for c in several if c['kind'] == 'text'
                 and not bytes.fromhex(c['payload_hex']).startswith(b'WIFI:')}
        ctx.note('%d of %d codes read on one busy page' % (len(rows['several'].get('codes') or []), len(several)))
        if not found <= plain | {None} or len(rows['several'].get('codes') or []) < len(several) - 1:
            wrong.append('%d of %d codes found on one busy page' % (len(rows['several'].get('codes') or []), len(several)))
        wrong = [w for w in wrong if w not in unread]
        ctx.expect(not wrong, 'codes are read as they must be: ' + '; '.join(wrong[:6]))
        for name in ('short', 'long', 'longest'):
            pad = {'short': None, 'long': 900}.get(name) if name != 'longest' else 900 + QR_LIMIT - len(link)
            row = linked_row(ctx, scope, pad)
            link = row.link
            if name == 'longest' and len(link) != QR_LIMIT:
                ctx.blocked('the test link has %d characters, not the longest allowed %d' % (len(link), QR_LIMIT))
            saved = scope.root + '/qr-' + name + '.png'
            ctx.call('history.qr', {'id': row.id, 'mode': 'save', 'path': saved})
            ctx.wait(lambda: ctx.shell('test -s ' + shlex.quote(saved))['returncode'] == 0, 'the QR picture saved')
            read = other_decoders(ctx, saved)
            ctx.expect(read['zbar'] == [link], 'zbar reads the ' + name + ' link from the saved QR picture')
            ctx.expect(read['zxing'] == [link], 'ZXing reads the ' + name + ' link from the saved QR picture')
            ctx.note('%s link (%d characters): two other decoders read it exactly' % (name, len(link)))
        ctx.view('ui.show', {'view': 'history'})
        ctx.call('history.qr', {'id': row.id, 'mode': 'show'})
        shown = scope.root + '/screen.png'

        def on_screen():
            scope.python('import os\ntry:os.unlink(' + repr(shown) + ')\nexcept FileNotFoundError:pass')
            scope.write(shown, png(ctx.target.capture_image(0).convert('RGB')))
            return link in (r := other_decoders(ctx, shown))['zbar'] or link in r['zxing']
        ctx.wait(on_screen, 'another decoder reads the link from the QR code on screen', timeout=30, interval=1)
        ctx.frame('qr-on-screen')


# ------------------------------------------------------------------ Quick redact

KINDS = ['email', 'phone', 'ip', 'card', 'key']


def _leave_phones(ctx):
    """Red: phone numbers stay unchosen on the first page, so they stay in its saved picture."""
    first = ctx.text.items[0]
    first['categories'] = [k for k in first['categories'] if k != 'phone']


def redacted(ctx, scope, items, timeout=600):
    """ITEMS through the real editor; id -> (its row, the saved copy, the original)."""
    rows = on_target(ctx, scope, 'redact', items=items, timeout=timeout)
    out = {}
    for item in items:
        row = rows[item['id']]
        out[item['id']] = (row, None if row.get('error') else pixels(read_file(ctx, item['saved'])), pixels(read_file(ctx, item['path'])))
    return out


def private_pages(ctx, scope, wanted=lambda name: True):
    """The published pages: their names, what is private in each and where, and where each file is."""
    path = public_files(ctx, scope, [truth.PAGES])
    names = sorted(n for row in document(ctx, path(truth.PAGES))['rows'] if wanted(n := row['page'][:-4]))
    path = public_files(ctx, scope, [truth.REDACT + n + end for n in names for end in ('.png', '.truth.json')])
    found = documents(ctx, scope, [path(truth.REDACT + n + '.truth.json') for n in names])
    known = {n: [w for w in json.loads(found[path(truth.REDACT + n + '.truth.json')])['words'] if w['category'] not in ('clean', 'control')]
             for n in names}
    return names, known, path


def known_gap(wrong):
    """The open issue when items left readable are all that is WRONG: the default engine's, else Tesseract's."""
    if not wrong or any('still readable' not in w for w in wrong):
        return None
    return 2851 if any(w.startswith('paddle') for w in wrong) else 2825


@recipe('editor.tool-redact', checks=('text.redact-known',), timeout=1200, red=_leave_phones)
def redact_known(ctx):
    """24 pages of made-up emails, numbers, addresses and tokens: nothing of them is left in the saved picture."""
    with lane(ctx) as scope:
        names, known, path = private_pages(ctx, scope)
        # One dark page of ordinary size first: the red run leaves its phone numbers out.
        names.sort(key=lambda n: (not n.startswith('redact-'), n))
        wrong = []
        for engine in ENGINES:
            use_engine(ctx, scope, engine)
            ctx.text.items = [dict(id=n, path=path(truth.REDACT + n + '.png'), categories=list(KINDS),
                                   saved=scope.root + '/saved-' + engine + '-' + n + '.png') for n in names]
            ctx.break_here()
            covered = total = 0
            for name, (row, saved, original) in redacted(ctx, scope, ctx.text.items).items():
                private = known[name]
                total += len(private)
                if row.get('error'):
                    wrong.append('%s %s: %s' % (engine, name, row['error']))
                    continue
                left = truth.visible(saved, original, private)
                covered += len(private) - len(left)
                say = lambda what: wrong.append('%s %s: %s' % (engine, name, what))
                if left:
                    say('still readable: ' + ', '.join('%s (%d px)' % (i['kind'], i['pixels']) for i in left))
                if truth.blackened(saved, row['marks']):
                    say('a mark is not solid black')
                if truth.outside_changed(saved, original, row['marks']):
                    say('something outside the marks changed')
                if not private and len(row['marks']) > 1:
                    say('%d marks on a page with nothing private' % len(row['marks']))
            ctx.note('%s: %d of %d private items gone from the saved pictures' % (engine, covered, total))
        evidence_frame(ctx, scope)
        ctx.expect(not wrong, 'nothing private is left in the saved picture: ' + '; '.join(wrong),
                   issue=known_gap(wrong))


OWN_PAGE = r"""import getpass,json,os,pwd,subprocess
from PIL import Image,ImageDraw,ImageFont
# The account's own name is written and measured here and never leaves this machine; only places do.
user=pwd.getpwuid(os.getuid()).pw_name
name=subprocess.run(['fc-match','-f','%{file}','DejaVu Sans Mono'],capture_output=True,text=True).stdout
font=ImageFont.truetype(name,18)
im=Image.new('RGB',(1000,560),'white');d=ImageDraw.Draw(im)
cover,leave,y=[],[],20
def line(*parts):
 global y
 x=20
 for text,kind in parts:
  d.text((x,y),text,font=font,fill='black')
  l,t,r,b=d.textbbox((x,y),text,font=font)
  if kind:(cover if kind!='leave' else leave).append({'category':kind,'box':[l,t,r,b]})
  x+=d.textlength(text+' ',font=font)
 y+=40
line((user+'@lab:~$','name'),('ls',''))
line(('cd',''),('/home/'+user+'/notes','name'))
line((user+'zz','leave'),('works in another building','leave'))
line(('The',''),('Zephyr Harbor','list'),('plan starts on Monday','leave'))
line(('Send it to',''),('MAPLEWORT','list'),('before lunch','leave'))
line(('maplewortish','leave'),('is another word','leave'))
line(('Open',''),('TICKET-4821','pattern'),('and then','leave'),('TICKET-ABCD','leave'))
line(('Copy from',''),('node17.corp.invalid','pattern'),('tonight','leave'))
line(('Nothing private is on this row at all','leave'))
line(('words with no meaning before',''),('quick','pattern'))
y-=14
line(('redact','pattern'),('and ordinary words again','leave'))
im.save(OUT)
print(json.dumps({'cover':cover,'leave':leave}))
"""


def _shorter_list(ctx):
    """Red: one saved word is taken off the list, as a person would in Settings."""
    ctx.text.scope.patch({'preferences': {'quickRedactTerms': ctx.text.terms[1:]}})


@recipe('editor.tool-redact', checks=('text.redact-own',), timeout=420, red=_shorter_list)
def redact_own(ctx):
    """The account's name, two saved words and three saved patterns are covered; look-alikes stay readable."""
    terms = ['Zephyr Harbor', 'maplewort']
    patterns = [r'TICKET-[0-9]{4}', r'\bnode[0-9]+\.corp\.invalid\b', r'quick\sredact']
    with lane(ctx, quickRedactTerms=terms, quickRedactPatterns=patterns) as scope:
        ctx.text.terms = terms
        page = scope.root + '/own.png'
        places = scope.json(OWN_PAGE.replace('OUT', repr(page)))
        ctx.break_here()
        wrong = []
        for engine in ENGINES:
            use_engine(ctx, scope, engine)
            saved_path = scope.root + '/own-' + engine + '.png'
            item = dict(id='own', path=page, saved=saved_path, categories=KINDS + ['name', 'list'])
            row, saved, original = redacted(ctx, scope, [item])['own']
            say = lambda what: wrong.append(engine + ': ' + what)
            if row.get('error'):
                say(row['error'])
                continue
            left = truth.visible(saved, original, places['cover'])
            if left:
                say('still readable: ' + ', '.join(i['kind'] for i in left))
            untouched = truth.visible(saved, original, places['leave'])
            if len(untouched) != len(places['leave']):
                say('%d look-alikes were covered' % (len(places['leave']) - len(untouched)))
            if truth.blackened(saved, row['marks']) or truth.outside_changed(saved, original, row['marks']):
                say('the saved picture differs from its marks')
            if row['skippedPatterns']:
                say('a saved pattern was skipped')
            ctx.note('%s: %d places covered, %d look-alikes left alone' % (engine, len(places['cover']) - len(left), len(untouched)))
        ctx.expect(not wrong, 'your name, words and patterns are gone from the saved picture and nothing else is: ' + '; '.join(wrong))
        # Suggestions stay the person's: a deleted one isn't added back, and removing them keeps a drawn mark.
        steps = on_target(ctx, scope, 'suggestions', path=page, categories=KINDS + ['name', 'list'])
        ctx.expect(steps['again'] == steps['first'] - 1, 'a suggestion deleted by hand is not added back')
        ctx.expect(steps['undone'] == steps['first'], 'undoing the delete brings it back')
        ctx.expect(steps['kept'] == ['drawn'], 'Remove suggestions keeps the mark drawn by hand')
        bundle = scope.root + '/diagnostics.zip'
        ctx.call('diagnostics.bundle', {'since': '1h', 'includeNames': False, 'output': bundle, 'upload': False})
        ctx.wait(lambda: ctx.shell('test -s ' + shlex.quote(bundle))['returncode'] == 0, 'the diagnostics package', timeout=30)
        needles = [t.encode().hex() for t in terms] + [p.encode().hex() for p in (r'corp\.invalid', r'TICKET-[0-9]')]
        held = scope.json('import json,zipfile\nz=zipfile.ZipFile(' + repr(bundle) + ')\nd=[z.read(n) for n in z.namelist()]\n'
                          'print(json.dumps({"files":len(d),"held":sum(bytes.fromhex(n) in x for n in ' + repr(needles) + ' for x in d)}))')
        ctx.expect(held['files'] > 0 and held['held'] == 0, 'a diagnostics package holds none of the words or patterns')
        evidence_frame(ctx, scope)


def ordinary_lines(ctx, scope, name, lines, size=34):
    """A picture of LINES made on the target. Returns its path."""
    path = scope.root + '/' + name + '.png'
    scope.python('import subprocess\nfrom PIL import Image,ImageDraw,ImageFont\nlines=' + repr(lines) + '\n'
                 "name=subprocess.run(['fc-match','-f','%{file}','DejaVu Sans'],capture_output=True,text=True).stdout\n"
                 'f=ImageFont.truetype(name,' + str(size) + ")\nim=Image.new('RGB',(1500,60*len(lines)+80),'white');d=ImageDraw.Draw(im)\n"
                 "for n,l in enumerate(lines):d.text((40,40+60*n),l,font=f,fill='black')\nim.save(" + repr(path) + ')')
    return path


def _patient_pattern(ctx):
    """Red: the pattern that never finishes is replaced by one that does, so nothing is stopped or named."""
    for item in ctx.text.items:
        if item['id'].startswith('runaway'):
            item['patterns'][0] = 'TICKET-[0-9]{4}'


@recipe('editor.tool-redact', checks=('text.redact-runaway-pattern',), timeout=300, red=_patient_pattern)
def redact_runaway(ctx):
    """A pattern that never finishes is stopped and named; everything else is still covered; nothing keeps running."""
    from_name = [r'(?:(?=.*+)){3000}\w{12}', r'(a+)+$']
    with lane(ctx) as scope:
        page = ordinary_lines(ctx, scope, 'runaway', [
            'Write to someone@example.invalid today', 'TICKET-4821 waits', 'maplewort grows', 'a' * 48 + ' b', 'words ' * 12, 'x' * 40])
        text_available(ctx)
        kinds = KINDS + ['list']
        ctx.text.items = [dict(id='runaway', path=page, categories=kinds, terms=['maplewort'], patterns=[from_name[0], 'TICKET-[0-9]{4}']),
                          dict(id='runaway-ends-early', path=page, categories=kinds, terms=['maplewort'], patterns=[from_name[1], 'TICKET-[0-9]{4}'])]
        ctx.break_here()
        rows = on_target(ctx, scope, 'runaway', items=ctx.text.items + [
            dict(id='closed', path=page, categories=kinds, patterns=[from_name[0]], close_early=True),
            dict(id='no-patterns', path=page, categories=kinds, terms=['maplewort']),
            dict(id='no-list', path=page, categories=KINDS)], timeout=200)
        for name in ('runaway', 'runaway-ends-early'):
            row = rows[name]
            ctx.expect(not row.get('error') and row['skipped'] == [0], name + ': the pattern that never finishes is skipped and named')
            ctx.expect({'email', 'list'} <= set(row['kinds']) and (row['counts'] or {}).get('list', 0) >= 2,
                       name + ': the email address, the saved word and the other pattern are still covered')
        # Reading the picture comes on top of the two seconds a pattern may take, plus one for the answer.
        ctx.expect(rows['runaway']['seconds'] < rows['no-patterns']['seconds'] + 3.5, 'the stop comes in time')
        ctx.expect(rows['runaway']['matchers'] >= 1, 'the pattern ran in its own process')
        ctx.expect(rows['closed'].get('closed_while_matching'), 'the editor was closed while the pattern ran')
        for name, row in rows.items():
            ctx.expect(row['left_running'] == 0, name + ': no pattern process is left')
        ctx.expect(rows['no-patterns']['matchers'] == rows['no-list']['matchers'] == 0, 'without patterns no such process ever starts')
        ctx.note('stopped after %.1f s; without patterns %.1f s' % (rows['runaway']['seconds'], rows['no-patterns']['seconds']))
        evidence_frame(ctx, scope)


def _uncover_word(ctx):
    """Red: the mark over the word is taken away again before the text is read."""
    ctx.text.mark = False


@recipe('editor.tool-redact', 'editor.tool-text', checks=('text.redact-final',), timeout=300, red=_uncover_word)
def redact_final(ctx):
    """A word under a Redact mark can't be selected, copied or read back, and an old result is refused."""
    word = 'ORANGE%d' % random.SystemRandom().randrange(1000, 10000)
    with lane(ctx) as scope:
        page = ordinary_lines(ctx, scope, 'final', ['Bright lemons grow in summer.', 'Keep this ' + word + ' kettle visible.', 'The hillside is green.'], size=40)
        text_available(ctx)
        sentinel(scope)
        ctx.text.mark = True
        ctx.break_here()
        for moment in ('added', 'moved', 'redone'):
            row = on_target(ctx, scope, 'covered_word', path=page, word=word, moment=moment, mark=ctx.text.mark)
            ctx.expect(row['before'], 'the word is read while nothing covers it (' + moment + ')')
            ctx.expect(not row['inspect'], 'the covered word is in nothing the editor reports (' + moment + ')')
            copied = (clipboard(scope) or b'').decode('utf-8', 'replace')
            ctx.expect('kettle' in copied, 'the rest of the page is copied (' + moment + ')')
            ctx.expect(word not in copied, 'the covered word is not copied (' + moment + ')')
            ctx.expect(row['stale_select'] == row['stale_copy'] == 'edit_stale', 'the result from before the mark is refused (' + moment + ')')
        ctx.note('added, moved and redone marks: the word is gone from the editor and the clipboard')
        evidence_frame(ctx, scope)


# ------------------------------------------------------------------ the clipboard, the disk, failures

def _keep_no_newer(ctx):
    """Red: the other copy happens before the reading starts, so put.gd's copy must win over it."""
    ctx.text.newer_first = True


@recipe(checks=('text.keeps-newer-copy',), timeout=420, red=_keep_no_newer)
def keeps_newer_copy(ctx):
    """What a person copies while text is being read stays; copy off leaves the clipboard alone; text outlives put.gd."""
    from tools.lab.surface_driver.fixtures import uploads
    from tools.lab.surface_driver.fixtures.clipboard import tool
    from tools.lab.surface_driver.fixtures.destinations import control
    with lane(ctx) as scope:
        path = public_files(ctx, scope, [truth.SYNTHETIC + 'limit-24mp.png'])
        lines = fresh_lines() + ['Grüße aus Köln']
        small = ordinary_lines(ctx, scope, 'copy', lines)
        text_available(ctx)
        ctx.text.newer_first = False
        newer = b'copied by a person ' + str(random.SystemRandom().randrange(10**9)).encode()
        scope.write(scope.root + '/newer', newer)
        write = [tool(scope, 'xclip'), '-selection', 'clipboard', '-in', '-target', 'UTF8_STRING'] if ctx.profile['session'] == 'x11' \
            else [tool(scope, 'wl-copy'), '--foreground', '--type', 'text/plain;charset=utf-8']
        before = sentinel(scope)
        primary = clipboard(scope, selection='primary')
        ctx.break_here()
        row = on_target(ctx, scope, 'newer_copy', path=path(truth.SYNTHETIC + 'limit-24mp.png'), newer=scope.root + '/newer',
                        owner=write, reader=reader(scope), first=ctx.text.newer_first)
        ctx.expect(row['state'] == 'completed' and row['text'], 'the text was read')
        ctx.expect(clipboard(scope) == newer, 'what a person copied while the text was being read is still on the clipboard')
        if not row['copied_while_reading']:
            ctx.blocked('the reading ended before the other copy was made')

        def read(copy):
            return on_target(ctx, scope, 'recognize', items=[{'id': 'one', 'path': small, 'copy': copy}])['one']
        ctx.expect(read(False)['state'] == 'completed' and clipboard(scope) == newer, 'with copying off the clipboard stays as it is')
        # An upload that is still running must not put its link over text copied since.
        upload = uploads.submit(scope, remote=True, active=True)
        ctx.expect(read(True)['state'] == 'completed', 'text copied while an upload runs')
        text = '\n'.join(lines).encode()
        ctx.wait(lambda: clipboard(scope) == text, 'the text with its umlauts on the clipboard, line for line', timeout=10)
        control(scope)
        ctx.wait(lambda: ctx.call('operation.inspect', {'id': upload.operationId})['state'] == 'completed', 'the upload finished', timeout=40)
        ctx.expect(clipboard(scope) == text, "the finished upload's link did not replace the copied text")
        ctx.expect(clipboard(scope, selection='primary') == primary, 'the selection clipboard was never touched')
        read(True)
        paste = ctx.fixture('paste-target')
        seen = []
        scope.restart(before=lambda: seen.append(paste.paste()))
        ctx.expect(seen == [text.decode()], 'another application still pastes the text after put.gd has quit')
        ctx.frame('pasted-after-quit')


def _leave_canary(ctx):
    """Red: one word of the page is written into put.gd's own log."""
    ctx.text.scope.python('import glob,os\np=sorted(glob.glob(os.environ["XDG_STATE_HOME"]+"/putgd/logs/*.jsonl"))[-1]\n'
                          'with open(p,"a") as f:f.write(' + repr('{"red":"' + ctx.text.canary + '"}\n') + ')')


@recipe(checks=('text.nothing-on-disk',), timeout=300, red=_leave_canary)
def nothing_on_disk(ctx):
    """With debug logging on, a made-up word read off the screen is in no file, log, history or diagnostics package."""
    letters = ''.join(random.SystemRandom().choice('BCDFHJKLMNPRTVXZ') for _ in range(14))
    with lane(ctx, notifications=True, diagnostics={'debugLogging': True}) as scope:
        text_available(ctx)
        page = ctx.fixture('proof-page')
        page.up()
        ctx.text.canary = letters
        since = scope.json('import json,time\nprint(json.dumps(time.time()-1))')
        rect = page.show(lines=['Marker ' + letters], font='Sans 28')
        bind(ctx, scope, 'text', CHORD)
        click_page(ctx, page, rect)
        before = sentinel(scope)
        ctx.frame('canary-on-screen')
        with selectors._portal_scope(ctx):
            ctx.keys(CHORD)
            select(ctx, rect)
            ctx.wait(lambda: clipboard(scope) != before, 'put.gd copied something', timeout=30, interval=.3)
        ctx.expect(letters.encode() in clipboard(scope), 'the made-up word was read off the screen')
        page.quit()
        bundle = scope.root + '/after.zip'
        ctx.call('diagnostics.bundle', {'since': '1h', 'includeNames': False, 'output': bundle, 'upload': False})
        ctx.wait(lambda: ctx.shell('test -s ' + shlex.quote(bundle))['returncode'] == 0, 'the diagnostics package', timeout=30)
        ctx.break_here()
        # The page's own command file and the clipboard owners are this check's, not put.gd's.
        rows = on_target(ctx, scope, 'scan', roots=[ctx.target.root, '/tmp', '/dev/shm'], since=since,
                         needles=[letters.encode().hex(), letters.encode('utf-16-le').hex()],
                         skip=[scope.root + '/proof-page', scope.root + '/proof-page.log'], bundle=bundle)
        ctx.expect(rows['read'] > 10 and rows['journal_read'], 'files and the system log were really searched')
        ctx.expect(rows['databases'] > 0 and rows['logs'] > 0, "put.gd's own database and log were among them")
        ctx.expect(not rows['holding'] and not rows['journal_holding'],
                   'the word is in no file and not in the system log (found in %d)' % (len(rows['holding']) + rows['journal_holding']))
        ctx.expect(not rows['pictures'], 'no picture of the screen is left in put.gd\'s folders')
        ctx.expect(not ctx.call('history.list', {'limit': 20}).get('records'), 'Copy text leaves nothing in History')
        ctx.note('%d files, %d log bytes and the diagnostics package searched; the word is nowhere' % (rows['read'], rows['journal_bytes']))


# How each fault must end: put.gd's own names for the failure (docs/testing/acceptance-matrix.md, "Helper failures").
REFUSED = {'text_job_failed', 'text_job_timeout', 'text_job_io', 'input_excessive', 'engine_unavailable', 'language_unavailable'}
FAULTS = {
    'crash': {'text_job_failed'}, 'hang': {'text_job_timeout'}, 'cancel': {'cancelled'},
    'memory': REFUSED, 'processor time': {'text_job_failed'}, 'file size': REFUSED, 'open files': REFUSED,
    'wrong build': {'text_incompatible'}, 'junk line': {'text_incompatible'}, 'junk result': {'text_incompatible'},
    'too much': {'text_incompatible'}, 'missing data': {'language_unavailable'},
    'corrupt data': {'language_unavailable', 'engine_unavailable'}, 'no confinement': {'helper_sandbox_unavailable'},
}


def _spare_the_helper(ctx):
    """Red: two helpers are left alone, so the jobs that should fail succeed."""
    ctx.text.faults[0] = ctx.text.faults[7] = 'none'


@recipe(checks=('text.failures',), timeout=600, red=_spare_the_helper)
def failures(ctx):
    """Fifteen ways the text helper can fail each end in put.gd's own error, with the helper gone and nothing on disk."""
    word = ''.join(random.SystemRandom().choice('BCDFHJKLMNPRTVXZ') for _ in range(14))
    with lane(ctx, diagnostics={'debugLogging': True}) as scope:
        text_available(ctx)
        # Over 16 megapixels, so there is time to break the helper while it works; the word is on every line.
        page = ordinary_lines(ctx, scope, 'page', ['%s %d' % (word, n) for n in range(100, 280)])
        good = ordinary_lines(ctx, scope, 'good', ['PLAIN WORDS 1234'])
        since = scope.json('import json,time\nprint(json.dumps(time.time()-1))')
        mode, original = scope.root + '/fault', ctx.target.app_executable
        found = ctx.shell('command -v ' + shlex.quote(original))['stdout'].strip()
        copy = on_target(ctx, scope, 'stand_in', resident=found, root=scope.root + '/copy', mode=mode)

        def restore():
            ctx.target.app_executable = original
            scope.restart({})
        scope.defer('original resident', restore, priority=500)
        ctx.target.app_executable = copy['resident']
        scope.restart({})
        text_available(ctx)
        plain = lambda path, name: on_target(ctx, scope, 'recognize', items=[{'id': name, 'path': path}])[name]
        control = plain(page, 'untouched')
        ctx.expect(control['state'] == 'completed' and control['text'].count(word) > 150, 'left alone, the page is read')

        ctx.text.faults = list(FAULTS)
        ctx.break_here()
        rows = on_target(ctx, scope, 'helper_faults', faults=ctx.text.faults, path=page, mode=mode, timeout=400)
        wrong = []
        for name, asked in zip(FAULTS, ctx.text.faults):
            row = rows.get(asked) or {}
            if row.get('lab'):
                ctx.blocked(name + ': the fault could not be put in place: ' + row['lab'])
            ended = 'cancelled' if name == 'cancel' else 'failed'
            error = row.get('error') or row.get('state')
            if row.get('state') != ended or error not in FAULTS[name] or row.get('text'):
                wrong.append('%s ended as %s (%s)' % (name, row.get('state'), error))
            if row.get('left_running') != 0:
                wrong.append(name + ' left a helper running')
            ctx.note('%s: %s after %.1f s' % (name, error, row.get('seconds') or 0))
        scope.python('open(' + repr(mode) + ",'w').write('none')")
        after = plain(good, 'afterwards')
        if after.get('text') != 'PLAIN WORDS 1234':
            wrong.append('the next ordinary job was not read')

        # The last one ends put.gd itself, so its private socket has to go before a new one starts.
        killed = on_target(ctx, scope, 'helper_faults', faults=['put.gd killed'], path=page, mode=mode, timeout=60)['put.gd killed']
        if killed.get('lab') or killed.get('error') != 'put.gd is gone':
            wrong.append('the helper outlived put.gd, or put.gd could not be stopped: ' + str(killed.get('lab')))
        ctx.shell('rm -f -- ' + shlex.quote(ctx.target.socket))
        ctx.target.started = False
        scope._relaunch()
        after = plain(good, 'after the restart')
        if after.get('text') != 'PLAIN WORDS 1234':
            wrong.append('put.gd did not read text after it was killed and started again')

        rows = on_target(ctx, scope, 'scan', roots=[ctx.target.root, '/tmp', '/dev/shm'], since=since,
                         needles=[word.encode().hex(), word.encode('utf-16-le').hex()], skip=[page, good], bundle='')
        ctx.expect(rows['read'] > 10 and rows['journal_read'], 'files and the system log were really searched')
        if rows['holding'] or rows['journal_holding'] or rows['pictures']:
            wrong.append('%d files or log lines hold the text and %d the picture' % (len(rows['holding']) + rows['journal_holding'], rows['pictures']))
        evidence_frame(ctx, scope)
        ctx.expect(not wrong, 'every failure ends in its own error with nothing left: ' + '; '.join(wrong))
        ctx.note('%d files and the system log searched; the text and the picture are nowhere' % rows['read'])


# ------------------------------------------------------------------ memory and speed

def _preload(ctx):
    """Red: the resident itself loads the text library that only its helper may load."""
    ctx.text.preload = 'export LD_PRELOAD=libtesseract.so.5\n'


def resident_memory(ctx, scope, who):
    from tools.lab.surface_driver.recipes import outcomes
    host = os.getloadavg()[0], os.cpu_count()
    summary = outcomes.idle_summary(scope.json(outcomes.IDLE_READ.replace('IDENTITY', repr(who))), *host)
    return summary


HELPER_BUDGET_KB = {'english': 320 * 1024, 'three languages': 384 * 1024}
TEXT_LIBRARIES = re.compile(r'lib(?:tesseract|lept(?:onica)?|ZXing|onnxruntime|curl|archive)(?:\.|-)')


@recipe(checks=('text.memory',), desktop_drawn=True, timeout=1500, red=_preload)
def memory(ctx):
    """After 20 whole-screen jobs, 5 regions and 3 minutes nothing of text recognition is left in put.gd's own process."""
    from tools.lab.surface_driver.fixtures.resident import identity
    from tools.lab.surface_driver.recipes import outcomes
    with lane(ctx) as scope:
        path = public_files(ctx, scope, [truth.SYNTHETIC + 'limit-24mp.png'])
        large = path(truth.SYNTHETIC + 'limit-24mp.png')
        original, ctx.text.preload = ctx.target.app_executable, ''
        ctx.break_here()
        # The driver keeps Qt's accessibility bridge on for its probes; a person's put.gd runs without it.
        wrapper = scope.root + '/plain-resident'
        scope.write(wrapper, ('#!/bin/sh\nunset QT_LINUX_ACCESSIBILITY_ALWAYS_ON\n' + ctx.text.preload + 'exec '
                              + shlex.quote(original) + ' "$@"\n').encode())
        scope.python('import os\nos.chmod(' + repr(wrapper) + ',0o700)')

        def restore():
            ctx.target.app_executable = original
            scope.restart({})
        scope.defer('original resident', restore, priority=500)
        ctx.target.app_executable = wrapper
        scope.restart({})
        bind(ctx, scope, 'text', CHORD)

        # The helper's peak, one engine at a time, with the largest picture it accepts.
        for engine, languages in (('tesseract', 'three languages'), ('tesseract', 'english'), ('paddle', 'english')):
            state = use_engine(ctx, scope, engine)
            exited = watch_helper(ctx, scope)
            item = {'id': 'large', 'path': large}
            if languages != 'english':
                if len(state.get('languages', [])) < 3:
                    ctx.blocked('this machine has data for fewer than three languages')
                item['languages'] = ['eng', 'deu', 'fra']
            row = on_target(ctx, scope, 'recognize', items=[item])['large']
            ctx.expect(row['state'] == 'completed', 'the 24-megapixel page is read')
            exited()
            peak = exited.state()['peakKb']
            if not peak:
                ctx.blocked("the helper's memory could not be read")
            ctx.note('%s, %s: helper peak %.0f MiB' % (engine, languages, peak / 1024))
            ctx.expect(peak <= HELPER_BUDGET_KB[languages], 'the helper stays within its %d MiB (%s, %s)' % (HELPER_BUDGET_KB[languages] // 1024, engine, languages))

        page = ctx.fixture('proof-page')
        page.up()
        lines = fresh_lines()
        rect = page.show(lines=lines, font='Sans 24')
        read = on_target(ctx, scope, 'recognize', items=[{'id': str(n), 'source': 'monitor'} for n in range(20)])
        ctx.expect(all(r['state'] == 'completed' and lines[0] in (r['text'] or '') for r in read.values()), 'all 20 whole-screen jobs read the page')
        for _ in range(5):
            click_page(ctx, page, rect)
            before = sentinel(scope)
            ctx.keys(CHORD)
            select(ctx, rect)
            ctx.wait(lambda: clipboard(scope) != before, 'the text of the region', timeout=30, interval=.3)
        ctx.frame('last-of-25-jobs')
        page.quit()
        who = identity(scope)
        rest = lambda seconds: (lambda until: ctx.wait(lambda: time.monotonic() >= until, '%d quiet seconds' % seconds,
                                                       timeout=seconds + 30, interval=1))(time.monotonic() + seconds)
        rest(180)
        idle = resident_memory(ctx, scope, who)
        idle['forbidden'] += [n for n in scope.json(outcomes.IDLE_READ.replace('IDENTITY', repr(who)))['names'] if TEXT_LIBRARIES.match(n)]
        ctx.note('idle_memory=' + json.dumps(idle, sort_keys=True))
        outcomes.judge_idle(idle)

        longest = on_target(ctx, scope, 'recognize', items=[{'id': 'large', 'path': large}])['large']
        rest(60)
        kept = resident_memory(ctx, scope, who)
        rest(75)
        after = resident_memory(ctx, scope, who)
        grown = [round((r['rssKb'] - idle['rssKb']) / 1024, 1) for r in (kept, after)]
        ctx.note('a result of %d characters: resident %+.1f MiB after 60 s, %+.1f MiB after 135 s' % (len(longest['text'] or ''), *grown))
        ctx.expect(grown[0] < 8, 'a kept result costs under 8 MiB')
        ctx.expect(grown[1] < 2, 'and is gone after two minutes')


@recipe(checks=('text.speed',), desktop_drawn=True, timeout=1200, red=_change_page)
def speed(ctx):
    """30 times from the hotkey to the text on the clipboard, with put.gd's own time for each step. Recorded, not judged."""
    with lane(ctx) as scope:
        text_available(ctx)
        bind(ctx, scope, 'text', CHORD)
        page = ctx.fixture('proof-page')
        page.up()
        ctx.text.page, ctx.text.lines = page, fresh_lines()
        ctx.text.rect = page.show(lines=ctx.text.lines, font='Sans 24')
        ctx.break_here()
        wanted, steps = '\n'.join(ctx.text.lines).encode(), []
        for run in range(30):
            click_page(ctx, page, ctx.text.rect)
            before = sentinel(scope)
            ctx.keys(CHORD)
            select(ctx, ctx.text.rect)
            got = ctx.wait(lambda: (c if (c := clipboard(scope)) != before else None), 'put.gd copied something', timeout=30, interval=.2)
            ctx.expect(got == wanted, 'run %d copies exactly the text on screen' % (run + 1))
            operation = history._recent(ctx)[0]
            times = ctx.wait(lambda: ctx.call('text.inspect', {'id': operation['id']}).get('timings'), 'the times of this copy', timeout=10)
            steps.append(times)
        for name in ('spawnMs', 'engineStartMs', 'recognizeMs', 'copyMs', 'totalMs'):
            values = sorted(t[name] for t in steps)
            ctx.note('%s: median %d, slowest but one %d, slowest %d' % (name, values[len(values) // 2], values[-2], values[-1]))
        ctx.frame('last-of-30')
