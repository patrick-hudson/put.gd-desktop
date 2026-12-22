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
    scope.write(path, json.dumps({**job, 'do': do, 'out': path + '.out'}).encode())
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
        opened = tray._pixel_menu(ctx, outcomes._lane_tray_layout(ctx), glyphs)
        tray._press_drawn_row(ctx, opened, 'Copy from region')
        # The entries open inside the menu (Cinnamon) or beside it; read the screen again and click what is drawn.
        found = []

        def drawn():
            image = ctx.target.capture_image(0)
            lines = tray._ocr(ctx, image)
            found[:] = [(l['rect'], image) for l in lines if ' '.join(l['text'].split()).endswith(label)]
            return len(found) == 1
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
            ctx.click_accessible({'owned': True, 'pid': box['pid'], 'name': 'Copy image from region*', 'role': 'menu item'})


def click_page(ctx, page, rect):
    """Make the page the active window. The click also closes any menu someone left open, which would keep our keys."""
    ctx.focus(page.role, raise_window=ctx.profile.get('session') != 'wayland')
    ctx.click_at(rect[0] + rect[2] // 2, rect[1] - 2 * EDGE)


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


def _copy_and_paste(ctx, scope, way):
    page, paste = ctx.fixture('proof-page'), ctx.fixture('paste-target')
    lines = fresh_lines()
    page.up()
    ctx.text.page, ctx.text.lines = page, lines
    ctx.text.rect = page.show(lines=lines, font='Sans 24')
    click_page(ctx, page, ctx.text.rect)
    before = sentinel(scope)
    ctx.break_here()
    ctx.frame(way + '-page')
    with selectors._portal_scope(ctx):
        open_by(ctx, scope, way)
        select(ctx, ctx.text.rect)
        ctx.wait(lambda: clipboard(scope) != before, 'put.gd copied something (' + way + ')', timeout=30, interval=.3)
    got = paste.paste()
    ctx.frame(way + '-pasted')
    ctx.expect(got == '\n'.join(lines), 'another application pastes exactly the text on screen, started from the ' + way)
    ctx.note(way + ': pasted text equals the two lines on screen')


@recipe('tray.menu-copy-text', 'shell.command-copy-text', desktop_drawn=True, timeout=360,
        checks=('text.three-ways',), red=_change_page)
def three_ways(ctx):
    with lane(ctx) as scope:
        text_available(ctx)
        tray._begin(ctx, show_ui=False)
        bind(ctx, scope, 'text', CHORD)
        for way in ('hotkey', 'window', 'tray'):
            _copy_and_paste(ctx, scope, way)


@recipe('shell.command-copy-text', desktop_drawn=True, timeout=180, checks=('text.x11',), red=_change_page)
def x11_hotkey(ctx):
    if ctx.profile['session'] != 'x11':
        ctx.blocked('this check is about X11 desktops')
    with lane(ctx) as scope:
        text_available(ctx)
        bind(ctx, scope, 'text', CHORD)
        _copy_and_paste(ctx, scope, 'hotkey')
