"""Copy text and Copy image, checked against content known before put.gd saw it.

The page on screen and the application pasted into are the proof windows of fixtures/proof.py.
All content is made up fresh for each run. Nothing here reads
the app's opinion of its own result where the result itself can be looked at.
"""
from __future__ import annotations

import base64
from contextlib import contextmanager
import hashlib
import io
import json
import random
import shlex
from types import SimpleNamespace

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.fixtures import text_truth as truth
from tools.lab.surface_driver.fixtures.base import Scope, require_owned_session
from tools.lab.surface_driver.recipes import history, selectors, tray

WORDS = ('QUARTZ', 'HARBOR', 'VIOLET', 'MESA', 'LANTERN', 'COPPER', 'MEADOW', 'TIMBER', 'ORCHARD', 'PEBBLE', 'SADDLE', 'WILLOW')
CHORD = 'Ctrl+Shift+7'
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
seen={}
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
 for pid in now:seen[pid]=1
 with open(sys.argv[2]+'.new','w') as f:json.dump({'seen':len(seen),'now':len(now)},f)
 os.replace(sys.argv[2]+'.new',sys.argv[2])
 time.sleep(.02)
"""


def watch_helper(ctx, scope):
    """Watch for the resident's text helper from now on. The returned check wants to have seen it at work, then gone."""
    resident = scope.json('import json,socket,struct\ns=socket.socket(socket.AF_UNIX)\ns.connect(' + repr(ctx.target.socket)
                          + ")\nprint(json.dumps(struct.unpack('3i',s.getsockopt(socket.SOL_SOCKET,socket.SO_PEERCRED,12))[0]))\n")
    out = scope.root + '/helpers.json'
    scope.launch(['python3', '-c', WATCH, str(resident), out], name='helper-watch')
    state = lambda: json.loads(read_file(ctx, out))
    ctx.wait(lambda: ctx.shell('test -s ' + shlex.quote(out))['returncode'] == 0, 'the helper watch running', timeout=10)

    def exited():
        ctx.wait(lambda: state()['now'] == 0, 'the text helper to exit after its work', timeout=10)
        if not state()['seen']:
            ctx.blocked('the text helper was never seen at work, so its exit proves nothing')
        ctx.note('the text helper was seen at work and has exited')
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
            ctx.note(way + ': the pasted picture equals the selected pixels')
        ctx.expect(not wrong, 'the pasted picture holds the pixels that were on screen, every one of them; it differs from the ' + ', '.join(wrong))
        rows = ctx.call('history.list', {'limit': 20}).get('records', [])
        ctx.expect(not rows, 'Copy image keeps nothing in History')
