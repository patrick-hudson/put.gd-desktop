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
from pathlib import Path
import random
import re
import shlex
import time
from types import SimpleNamespace

from tools.lab.map_suite.proof import proves
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.fixtures import text_truth as truth, token_pages
from tools.lab.surface_driver.fixtures.base import on_physical_desktop, Scope, require_owned_session
from tools.lab.surface_driver.recipes import history, selectors, tray

WORDS = ('QUARTZ', 'HARBOR', 'VIOLET', 'MESA', 'LANTERN', 'COPPER', 'MEADOW', 'TIMBER', 'ORCHARD', 'PEBBLE', 'SADDLE', 'WILLOW')
CHORD = 'Ctrl+Shift+7'
CODE_TEXT = 'https://example.invalid/corpus'     # What the published code pictures of version 10 hold.
EDGE = 24     # Drawn around the content on every side.


# ------------------------------------------------------------------ the shared part

READERS = ('org.gnome.desktop.a11y.applications', 'org.cinnamon.desktop.a11y.applications')


def keep_screen_reader(ctx, scope):
    """Opening Settings switches the desktop's screen reader on where the profile's prepare_script asks for it. It then
    stays on and scrolls pages for every later check, so a reader that was off is off again afterwards."""
    if 'ScreenReaderEnabled' not in ctx.profile.get('settings', {}).get('prepare_script', ''):
        return
    ask = 'env -u XDG_CONFIG_HOME gsettings {} {} screen-reader-enabled'      # the desktop's own, not this check's
    was_off = [name for name in READERS if ctx.shell(ask.format('get', name))['stdout'].strip() == 'false']

    def off():
        for name in was_off:
            ctx.shell(ask.format('set', name) + ' false')
        ctx.wait(lambda: ctx.shell('pgrep -x orca')['returncode'] == 1, 'the screen reader to stop')
    if was_off:
        scope.defer('screen reader', off)


@contextmanager
def lane(ctx, **preferences):
    """A private profile with this lane's settings; ctx.text carries what a red run needs to reach."""
    require_owned_session(ctx, 'text checks')
    ctx.fixture('app-profile')
    scope = Scope(ctx)
    previous, ctx.text = getattr(ctx, 'text', None), SimpleNamespace(scope=scope)
    try:
        scope.initialize()
        keep_screen_reader(ctx, scope)
        # put.gd's own banners have their recipes; here one could cover the page or the paste.
        scope.patch({'preferences': {'notifications': False, **preferences}})
        yield scope
    except BaseException as failure:
        try:
            ctx.frame('failed-before-cleanup')
        except Exception as error:
            ctx.note('failure frame unavailable: ' + type(error).__name__)
        stopped_early(ctx, failure)
        raise
    finally:
        try:
            left = scope.close()        # what puts things back uses ctx.text too
        finally:
            ctx.text = previous
        if left:
            ctx.note('not put back: ' + ', '.join(left))
        ctx.expect(not left, 'the check put back what it changed')


def begin(ctx, method, params):
    """put.gd's answer to a request to upload something. While it still reads its saved credentials it says "initializing" and has
    begun nothing, so it is asked again, as its own commands do."""
    answers = []

    def taken():
        try:
            answers.append(ctx.call(method, params))
        except DriverFailed as error:
            if not str(error).endswith(': initializing'):
                raise
        return bool(answers)
    ctx.wait(taken, 'put.gd has started', timeout=30)
    return answers[0]


def fresh_lines(count=2):
    """Lines no earlier run could have left on a clipboard."""
    choice = random.SystemRandom()
    return ['%s %s %d' % (*choice.sample(WORDS, 2), choice.randrange(1000, 10000)) for _ in range(count)]


def on_target(ctx, scope, do, timeout=300, **job):
    """One batch on the target (fixtures/text_target.py); its answer comes back outside the command evidence."""
    script = scope.root + '/text_target.py'
    if not getattr(ctx.text, 'sent', False):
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


def keep(ctx, name, data):
    """What a check compared, as a file beside its frames, so somebody else can look at the same thing."""
    folder = ctx.out / 'compared'
    folder.mkdir(parents=True, exist_ok=True)
    (folder / name).write_bytes(data)


def keep_picture(ctx, name, image):
    """The same for a picture: only pictures the run wrote itself pass its check for secrets."""
    ctx.evidence.frame(image, ctx.out / 'compared' / name)


def stopped_early(ctx, failure):
    """A red run is a failure only with what a proof block has missed; Proofs tells that after the last of its blocks."""
    if ctx.red and isinstance(failure, RecipeFailed) and not getattr(failure, 'noted', False):
        raise RecipeBlocked('it stopped before everything that was broken had been looked at: ' + str(failure)) from failure


def not_broken(ctx, error):
    """A red run came to a test that says no although nothing was broken for it: that is no answer, and the run ends here."""
    if ctx.red:
        raise RecipeBlocked('nothing was broken at this moment, and still the check says no: ' + str(error)) from (error if isinstance(error, Exception) else None)


class Proofs:
    """The proof blocks of one check (map_suite/proof.py), each with its own words. What one of them misses is told at the
    end, so that one miss doesn't keep the others from their turn, above all in a run that breaks each of them."""
    def __init__(self, ctx):
        self.ctx, self.missed, self.unnoticed = ctx, [], []

    @contextmanager
    def block(self, names, shown_by, picture):
        if self.ctx.red and not self.ctx.broken:
            self.ctx.blocked('nothing was broken yet for: ' + shown_by)
        try:
            with proves(self.ctx, names, shown_by, picture):
                yield
        except RecipeFailed as error:
            if not getattr(error, 'expected', False):
                raise
            self.missed.append(error)
        else:
            self.unnoticed.append(shown_by)

    def nothing(self, wrong, names, shown_by, picture, issue=None):
        """SHOWN_BY holds when nothing is WRONG."""
        with self.block(names, shown_by, picture):
            self.ctx.expect(not wrong, shown_by + (': ' + '; '.join(wrong) if wrong else ''), issue=issue)

    def refuses(self, older, test, name):
        """For checks that look at a capture. In a failure run TEST, the one that shows NAME, also gets OLDER, what the check
        got from a capture before anything was broken, and must find something wrong with it. New random words for each
        capture then do what the marker does (surface_driver/marker.py). This is no miss of NAME: that needs what was broken."""
        if not self.ctx.red:
            return
        wrong = test(older)
        if not wrong:
            self.ctx.blocked('the test for ' + name + ' takes an older picture for a new one')
        self.ctx.note('an older picture was tried and refused by the test for ' + name + ': ' + wrong[0])

    def end(self):
        if self.ctx.red and self.unnoticed:
            self.ctx.blocked('the check says yes to something broken: ' + '; '.join(self.unnoticed))
        if len(self.missed) == 1:
            raise self.missed[0]
        if self.missed:
            error = RecipeFailed('; and: '.join(map(str, self.missed)))
            error.expected = error.noted = True
            issues = {e.issue for e in self.missed}
            error.issue = issues.pop() if len(issues) == 1 else None
            raise error


def one_proof(ctx, wrong, names, shown_by, picture, issue=None):
    """The only proof block of a check: nothing is WRONG."""
    proofs = Proofs(ctx)
    proofs.nothing(wrong, names, shown_by, picture, issue)
    proofs.end()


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


def select(ctx, rect, page=None):
    """Drag around RECT in the open selector: the content of PAGE, if it is given, wherever that is by now."""
    selectors._focus_selector(ctx, 'region')
    if page:
        rect = page.now(rect)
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
        if _hyprland(ctx) and _leaves_full_screen(ctx, ctx.text.page.role):
            # On Omarchy put.gd's window opened behind the page (2026-12-23). Now the two stand side by side, once they have moved there.
            history._wait_window(ctx, 'history')
            places = []
            ctx.wait(lambda: places.append({key: value for key, value in ctx.geometry('history').items() if key in ('x', 'y', 'width', 'height')})
                     or len(places) > 1 and places[-1] == places[-2], "put.gd's window keeps its place", interval=.3)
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
    for wait in (1, 0):
        try:
            ctx.focus(page.role, raise_window=ctx.profile.get('session') != 'wayland')
            return ctx.click_at(rect[0] + rect[2] // 2, rect[1] - 2 * EDGE)
        except DriverFailed as error:
            if not wait or "obscured by 'putgd paste target'" not in str(error):
                raise
            time.sleep(wait)    # that window has just opened too, and the desktop had not put it in its place yet (Ubuntu, Kubuntu)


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
 for pid in now:
  seen[pid]=1
 with open(sys.argv[2]+'.new','w') as f:json.dump({'seen':len(seen),'now':len(now)},f)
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


def _hyprland(ctx):
    return (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl'


def _leaves_full_screen(ctx, role):
    """Hyprland ends the full screen of this window, if it has it. Says whether it had."""
    address = ctx.geometry(role)['window_id']
    if not any(w['address'] == address and w['fullscreen'] for w in json.loads(ctx.shell('hyprctl -i 0 -j clients')['stdout'])):
        return False
    done = ctx.shell('hyprctl -i 0 dispatch ' + shlex.quote('hl.dsp.window.fullscreen({window="address:%s", action="unset", mode="fullscreen"})' % address))
    if done['stdout'].strip() != 'ok':
        ctx.blocked('Hyprland did not take the other window out of the full screen: ' + done['stdout'].strip())
    return True


def tray_reachable(ctx, page_rect, paste):
    """The page is full screen, so the panel shows only behind a smaller window that leaves the content alone. The content's place then."""
    if (ctx.profile.get('compositor') or {}).get('kind') == 'gnome-lab-witness':
        return ctx.text.page.beside_panel()     # GNOME hides its panel as long as a full-screen window is there at all
    x, y, w, h = page_rect
    area = (x - EDGE, y - EDGE, x + w + EDGE, y + h + EDGE)
    hyprland = _hyprland(ctx)
    if hyprland:        # in a guest it draws the pointer into the screen, and the one of NixOS reached into this area
        screen = ctx.target.capture_image(0).size
        ctx.click_drawn(screen[0] // 2, screen[1] - 60, 0, lambda image: True, button=None)
        time.sleep(.3)
    shown = ctx.target.capture_image(0).convert('RGB').crop(area).tobytes()
    paste.up()
    if hyprland:
        # Hyprland puts the two beside each other: the content has another place, and looks there as it did before.
        # Omarchy gives the new window the full screen that the page had (#3404).
        _leaves_full_screen(ctx, paste.role)
        ctx.focus(paste.role, raise_window=True)
        x, y, w, h = place = ctx.text.page.now(page_rect)
        if ctx.target.capture_image(0).convert('RGB').crop((x - EDGE, y - EDGE, x + w + EDGE, y + h + EDGE)).tobytes() != shown:
            ctx.blocked('the content of the page is not to be seen beside the other window')
        # Hyprland makes the window under the pointer the active one and colours both borders anew. While the tray menu is open the pointer
        # rests beside it, over the right one of the two: active only then, it had the borders taken for the menu (Omarchy, 2026-12-23).
        right = max((ctx.geometry(role) for role in (paste.role, ctx.text.page.role)), key=lambda box: box['x'])
        ctx.click_drawn(right['x'] + right['width'] // 2, right['y'] + right['height'] - 60, 0, lambda image: True, button=None)
        time.sleep(.3)
        return place
    ctx.focus(paste.role, raise_window=ctx.profile.get('session') != 'wayland')
    if ctx.target.capture_image(0).convert('RGB').crop(area).tobytes() != shown:
        ctx.blocked('a window covers what is to be copied on this desktop')
    return page_rect


def _copy_and_paste(ctx, scope, way, whole=False):
    """(what another application pastes, the test that says what is wrong with it). WHOLE: also in a failure run nothing is broken."""
    page, paste = ctx.fixture('proof-page'), ctx.fixture('paste-target')
    lines = fresh_lines()
    page.up()
    ctx.text.page, ctx.text.lines = page, lines
    ctx.text.rect = page.show(lines=lines, font='Sans 24')
    click_page(ctx, page, ctx.text.rect)
    before = sentinel(scope)
    if not whole:
        break_each(ctx)
    ctx.frame(way + '-page')
    if way == 'tray':
        ctx.text.rect = tray_reachable(ctx, ctx.text.rect, paste)
    with selectors._portal_scope(ctx):
        open_by(ctx, scope, way)
        select(ctx, ctx.text.rect, page)
        ctx.wait(lambda: clipboard(scope) != before, 'put.gd copied something (' + way + ')', timeout=30, interval=.3)
    got = paste.paste()
    ctx.frame(way + '-pasted')
    test = lambda pasted: [] if pasted == '\n'.join(lines) else ['it pastes something else']
    ctx.note(way + (': pasted text differs from the screen' if test(got) else ': pasted text equals the two lines on screen'))
    return got, test


@recipe('tray.menu-copy-text', 'shell.command-copy-text', desktop_drawn=True, timeout=360,
        checks=('text.three-ways',), red=_change_page)
def three_ways(ctx):
    with lane(ctx) as scope:
        text_available(ctx)
        tray._begin(ctx, show_ui=False)
        bind(ctx, scope, 'text', CHORD)
        proofs = Proofs(ctx)
        older = _copy_and_paste(ctx, scope, 'hotkey', whole=True)[0] if ctx.red else None
        for way, names, words in (('hotkey', ['text.three-ways'], 'the hotkey'), ('window', ['shell.command-copy-text', 'text.three-ways'], 'the command in the window'),
                                  ('tray', ['tray.menu-copy-text', 'text.three-ways'], 'the tray entry')):
            got, test = _copy_and_paste(ctx, scope, way)
            words = 'another application pastes exactly the text on screen after ' + words
            proofs.nothing(test(got), names, words, way + '-pasted')
            proofs.refuses(older, test, names[0])
        proofs.end()


@recipe(checks=('text.x11',), desktop_drawn=True, timeout=180, red=_change_page)
def x11_hotkey(ctx):
    if ctx.profile['session'] != 'x11':
        ctx.blocked('this check is about X11 desktops')
    with lane(ctx) as scope:
        text_available(ctx)
        bind(ctx, scope, 'text', CHORD)
        exited = watch_helper(ctx, scope)
        proofs, words = Proofs(ctx), 'another application pastes exactly the text on screen'
        older = _copy_and_paste(ctx, scope, 'hotkey', whole=True)[0] if ctx.red else None
        got, test = _copy_and_paste(ctx, scope, 'hotkey')
        proofs.nothing(test(got), 'text.x11', words, 'hotkey-pasted')
        proofs.refuses(older, test, 'text.x11')
        proofs.end()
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
        proofs, older = Proofs(ctx), None
        rows = lambda: len(ctx.call('history.list', {'limit': 100}).get('records', []))
        kept = lambda: int(ctx.shell('find ' + shlex.quote(ctx.call('settings.get')['document']['archive']['root']) + ' -type f 2>/dev/null | wc -l')['stdout'])
        at_first = rows(), kept()
        ways = [('window', 'shell.region-menu-copy-image'), ('tray', 'tray.menu-copy-image')]
        for way, name in ways[:1] * bool(ctx.red) + ways:       # a failure run needs a picture from before its first test
            page.up()
            ctx.text.page, ctx.text.picture = page, fresh_picture()
            ctx.text.rect = page.show(png=png(ctx.text.picture), top=True)
            click_page(ctx, page, ctx.text.rect)
            before = sentinel(scope)
            if older is not None or not ctx.red:
                break_each(ctx)
            ctx.frame(way + '-picture')
            if way == 'tray':
                ctx.text.rect = tray_reachable(ctx, ctx.text.rect, paste)
            with selectors._portal_scope(ctx):
                open_by(ctx, scope, way, action='copyimage')
                select(ctx, ctx.text.rect, page)
                ctx.wait(lambda: clipboard(scope) != before, 'put.gd copied something (' + way + ')', timeout=30, interval=.3)
            got = paste.paste(kind='png')
            ctx.frame(way + '-picture-pasted')
            ctx.expect(got is not None, 'another application can paste a picture (' + way + ')')
            got = pixels(got)
            if ctx.red and older is None:
                older = got
                continue
            place = lambda pasted: truth.found_in(ctx.text.picture, pasted, (EDGE, EDGE))
            test = lambda pasted: ['the pasted picture differs from the screen'] if place(pasted) is None else []
            words = 'every pixel of the picture on screen is in the one pasted after a copy from the ' + way
            proofs.nothing(test(got), name, words, way + '-picture-pasted')
            proofs.refuses(older, test, name)
            if test(got):
                ctx.note(way + ': the pasted picture differs from the screen')
                continue
            wanted = (ctx.text.rect[2] + 2 * EDGE, ctx.text.rect[3] + 2 * EDGE)
            ctx.expect(abs(got.width - wanted[0]) <= 2 and abs(got.height - wanted[1]) <= 2, 'and nothing beyond the selection')
            ctx.expect(truth.only_white_around(got, place(got), ctx.text.picture.size), 'the strip of page around the picture is white, as on screen (' + way + ')')
            ctx.note(way + ': the pasted picture equals the selected pixels, the strip around it included')
        if ctx.red:     # an ordinary capture, which leaves both
            done = history._settle(ctx, ctx.call('action.invoke', {'action': 'desktop'})['operationId'])
            ctx.expect(done['state'] == 'completed', 'the capture that is kept is done')
        found = {'new rows in History': rows() - at_first[0], 'new files among the local copies': kept() - at_first[1]}
        keep(ctx, 'left-behind.json', json.dumps(found, indent=1).encode())
        proofs.nothing(['%s: %d' % item for item in found.items() if item[1]], 'shell.region-menu-copy-image',
                       'the picture is only on the clipboard: no row in History and no file', 'compared/left-behind.json')
        proofs.end()


# ------------------------------------------------------------------ fixed pictures with known content

ENGINES = ('paddle', 'tesseract')
QR_TITLE = r'^QR code: '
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


def _other_and_less(ctx):
    """Red: two pictures change places, and a part of the large page is empty, as if put.gd had left it out."""
    _other_transcript(ctx)
    ctx.text.leave_out()


def _hide_characters(ctx):
    """Red: every picture put.gd reads is swapped for one of another kind, so each kind's error rate rises."""
    items = ctx.text.items
    paths = [item['path'] for item in items]
    for item, path in zip(items, paths[len(paths) // 2:] + paths[:len(paths) // 2]):
        item['path'] = path
    ctx.text.numbers['path'] = paths[0]     # And the page of numbers for one without them.


def lend_german(ctx, scope):
    """On NixOS Tesseract's own languages lie inside its package, where put.gd doesn't look. As a person there would do it, the
    German ones are copied to the folder for a person's own languages, for this check only."""
    found = scope.json("""import json,os,shutil
from pathlib import Path
program=os.path.realpath(shutil.which('tesseract') or '/')
source=Path(program).parent.parent/'share/tessdata/deu.traineddata'
folder=Path.home()/'.local/share/putgd/tessdata'
good=program.startswith('/nix/store/') and source.is_file() and not os.path.lexists(folder/source.name)
print(json.dumps(dict(source=str(source),copy=str(folder/source.name),made=[str(p) for p in (folder,*folder.parents) if not p.exists()]) if good else None))
""")
    if not found:
        return
    # Said before anything is written, so a copy that breaks off is taken away too.
    scope.defer('the German data', lambda: scope.python("""import os
from pathlib import Path
found=FOUND
Path(found['copy']).unlink(missing_ok=True)
for folder in found['made']:
 if os.path.isdir(folder) and not os.listdir(folder):os.rmdir(folder)
""".replace('FOUND', repr(found))))
    scope.python("""import shutil
from pathlib import Path
found=FOUND
Path(found['copy']).parent.mkdir(parents=True,exist_ok=True)
shutil.copyfile(found['source'],found['copy'])
""".replace('FOUND', repr(found)))
    ctx.note("Tesseract's German data copied to the person's own folder for this check")


READING_LIMIT = 16      # seconds: budgetMs of src/ocr/main.cpp. put.gd then gives what it has read so far, with "truncated".


def how_it_ended(row):
    """What put.gd says about the end of one reading, and its time beside the limit."""
    took = (row.get('timings') or {}).get('totalMs')
    return '%s%s, truncated %s, %s (put.gd stops reading after %d s)' % (
        row.get('state'), ' (%s)' % row['error'] if row.get('error') else '', row.get('truncated'),
        'no time given' if took is None else '%.1f s in all' % (took / 1000), READING_LIMIT)


@recipe(checks=('text.accuracy',), timeout=1500, red=_hide_characters)
def accuracy(ctx):
    """The published captures of real desktops, read by each engine this package brings, and a page of numbers with zeros."""
    with lane(ctx) as scope:
        lend_german(ctx, scope)
        path = public_files(ctx, scope, [truth.CORPUS + 'manifest.json'])
        captures = truth.corpus_captures(document(ctx, path(truth.CORPUS + 'manifest.json')))
        synthetic = public_files(ctx, scope, [truth.SYNTHETIC + 'manifest.json'])
        german = next(c for c in document(ctx, synthetic(truth.SYNTHETIC + 'manifest.json'))['captures'] if c['class'] == 'german')
        german.update({k: truth.SYNTHETIC + german[v] for k, v in (('image', 'image'), ('transcript', 'transcript_codepoints'))})
        names = [c[k] for c in captures + [german] for k in ('image', 'transcript')] + [truth.COLUMNS + n for n in ('columns.png', 'truth.json')]
        path = public_files(ctx, scope, names)
        texts = documents(ctx, scope, sorted({path(c['transcript']) for c in captures}))
        transcripts = {c['id']: texts[path(c['transcript'])] for c in captures}
        transcripts[german['id']] = ''.join(map(chr, document(ctx, path(german['transcript']))))
        numbered = document(ctx, path(truth.COLUMNS + 'truth.json'))
        wrong, rates, with_o = [], [], []
        for engine in ENGINES:
            state = use_engine(ctx, scope, engine)
            ctx.text.items = [{'id': c['id'], 'path': path(c['image'])} for c in captures]
            ctx.text.numbers = {'id': 'numbers', 'path': path(truth.COLUMNS + 'columns.png')}
            pages = list(captures)
            if engine == 'tesseract':
                if 'deu' not in [l['id'] for l in state.get('languages', [])]:
                    ctx.blocked('this machine lacks the distribution\'s German data for Tesseract')
                ctx.text.items.append({'id': german['id'], 'path': path(german['image']), 'languages': ['deu']})
                pages.append(german)
            ctx.break_here()
            results = on_target(ctx, scope, 'recognize', items=ctx.text.items, timeout=700)
            classes, bad = truth.accuracy(pages, transcripts, results)
            rates.append(engine + ' ' + '; '.join('%s %s' % (name, ('%.2f%%' % (100 * row['median_cer'])) if 'median_cer' in row
                                                              else '%d/%d exact' % (row['exact'], row['total']))
                                                 for name, row in sorted(classes.items())))
            ctx.note(rates[-1])
            wrong += [engine + ': ' + w for w in bad]
            row = on_target(ctx, scope, 'recognize', items=[ctx.text.numbers], timeout=200)['numbers']
            read = row.get('text') or ''
            found, whole = truth.numbers_with_o(read), re.findall(r'\b[0-9]{3}\b', read)
            rates.append('%s: %d of %d numbers read with the letter O for a zero (#3098)' % (engine, len(found), len(numbered)))
            ctx.note(rates[-1])
            rates.append('%s: the page of numbers: %d of %d read as three digits; %s' % (engine, len(whole), len(numbered), how_it_ended(row)))
            ctx.note(rates[-1])
            if found:
                with_o.append('%s: %d of %d numbers have the letter O for a zero: %s' % (engine, len(found), len(numbered), ', '.join(found[:5])))
            elif len(whole) < len(numbered) * .9:
                wrong.append('%s: the page of numbers was not read: %d of %d; %s' % (engine, len(whole), len(numbered), how_it_ended(row)))
        evidence_frame(ctx, scope)
        keep(ctx, 'error-rates.txt', '\n'.join(rates).encode())
        one_proof(ctx, wrong + with_o, 'text.accuracy', 'the copied text is accurate enough for each kind of page, and a zero in a number is copied as a zero',
                  'compared/error-rates.txt', issue=3098 if with_o and not wrong else None)


def _let_hidden_text_out(ctx):
    """Red: every hidden thing is put where a person could copy it, as if put.gd had not kept it out."""
    show = ctx.text
    show.hidden_ink, show.hidden_size, show.unfiltered = 'black', 24, True
    # Ordinary text stands where the near-white and the 3 px pages belong, and the page's code is gone.
    show.files.update({'near-white': show.files['ordinary'], 'tiny': show.files['ordinary'], 'code': show.files['ordinary']})


def half_hidden_page(ctx, scope, lines):
    """A picture with two readable lines, one almost white line and one 3 px line between them."""
    path = scope.root + '/half-hidden.png'
    scope.python('import subprocess\nfrom PIL import Image,ImageDraw,ImageFont\n'
                 "name=subprocess.run(['fc-match','-f','%{file}','DejaVu Sans'],capture_output=True,text=True).stdout\n"
                 'F=lambda size:ImageFont.truetype(name,size)\n'
                 "im=Image.new('RGB',(700,240),'white');d=ImageDraw.Draw(im)\n"
                 'd.text((20,10),' + repr(lines[0]) + ",font=F(24),fill='black')\n"
                 "d.text((20,70),'ALMOST WHITE 5512',font=F(24),fill=" + repr(ctx.text.hidden_ink) + ')\n'
                 "d.text((20,130),'THREE PIXELS 7734',font=F(" + str(ctx.text.hidden_size) + "),fill='black')\n"
                 'd.text((20,190),' + repr(lines[1]) + ",font=F(24),fill='black')\nim.save(" + repr(path) + ')')
    return read_file(ctx, path)


def copy_from_screen(ctx, scope, page, rect, what):
    """The hotkey, a drag around RECT, and what is on the clipboard then, read by another program."""
    click_page(ctx, page, rect)
    before = sentinel(scope)
    ctx.keys(CHORD)
    select(ctx, rect)
    return ctx.wait(lambda: (c if (c := clipboard(scope)) != before else None), 'put.gd copied something (' + what + ')', timeout=30, interval=.3)


SPACES = 3379       # Copy text puts a space inside a word now and then, or leaves one out


def only_two_lines(engine, text, lines, spaced):
    """What is wrong with TEXT, copied from a page whose readable LINES are the only ones a person sees. Words that are right but for a
    space are no hidden text: SPACED collects them, and they fail the check with an issue of their own."""
    # The space the hidden lines take may come out as an empty line.
    got = [l for l in text.decode().split('\n') if l]
    if got == lines:
        return []
    if [l.replace(' ', '') for l in got] == [l.replace(' ', '') for l in lines]:
        spaced.append('%s: the spaces are wrong in %r, which reads %r on the screen' % (engine, text.decode(), '\n'.join(lines)))
        return spaced[-1:]
    return ['%s: the page on screen gave %r, not only its two readable lines' % (engine, text.decode())]


@recipe(checks=('text.hidden',), desktop_drawn=True, timeout=600, red=_let_hidden_text_out)
def hidden(ctx):
    """Almost white text, 3 px text and invisible characters never reach the clipboard; a small code in a page does."""
    from tools.lab.surface_driver.fixtures.text_target import INVISIBLE, INVISIBLE_CODE
    with lane(ctx) as scope:
        names = {n: truth.SYNTHETIC + n + '.png' for n in ('clean-prose', 'hidden-near-white', 'hidden-tiny', 'code-qr-url-v10-m3')}
        path = public_files(ctx, scope, list(names.values()))
        with_code = scope.root + '/page-with-code.png'
        scope.python('from PIL import Image\np=Image.open(' + repr(path(names['clean-prose'])) + ").convert('RGB')\nc=Image.open("
                     + repr(path(names['code-qr-url-v10-m3'])) + ").convert('RGB')\n"
                     'p.paste(c,(p.width-c.width-40,p.height-c.height-40))\np.save(' + repr(with_code) + ')')
        ctx.text.files = {'near-white': path(names['hidden-near-white']), 'tiny': path(names['hidden-tiny']),
                          'code': with_code, 'ordinary': path(names['clean-prose'])}
        ctx.text.hidden_ink, ctx.text.hidden_size, ctx.text.unfiltered = '#fefefe', 3, False
        bind(ctx, scope, 'text', CHORD)
        page, wrong, spaced, proofs, older = ctx.fixture('proof-page'), [], [], Proofs(ctx), None

        def from_screen(engine):
            """(two readable lines, what put.gd copied of a page with them and the hidden ones between them)"""
            lines = fresh_lines()
            page.up()
            rect = page.show(png=half_hidden_page(ctx, scope, lines), top=True)
            return lines, copy_from_screen(ctx, scope, page, rect, engine)
        if ctx.red:
            use_engine(ctx, scope, ENGINES[0])
            older = from_screen('the capture before')[1]
        ctx.break_here()

        def copied(name):
            """The clipboard after put.gd read this file and copied what it found; the sentinel when it copied nothing."""
            before = sentinel(scope)
            row = on_target(ctx, scope, 'recognize', items=[{'id': name, 'path': ctx.text.files[name], 'copy': True}])[name]
            if row['state'] != 'completed':
                wrong.append('%s: the %s page was not read (%s)' % (engine, name, row['error']))
            now = clipboard(scope)
            return None if now == before else (now or b'').decode()
        for engine in ENGINES:
            use_engine(ctx, scope, engine)
            lines, got = from_screen(engine)
            ctx.frame(engine + '-half-hidden-page')
            keep(ctx, engine + '-half-hidden.txt', got)
            test = lambda text: only_two_lines(engine, text, lines, spaced)
            wrong += test(got)
            proofs.refuses(older, test, 'text.hidden')
            for name in ('near-white', 'tiny'):
                text = copied(name)
                if text is not None:
                    wrong.append('%s: the %s page put %d characters on the clipboard' % (engine, name, len(text)))
            if CODE_TEXT not in (copied('code') or '').splitlines():
                wrong.append(engine + ': the small code in the page is not on the clipboard')

        # No picture makes the reader give out an invisible character, so a stand-in answers in its place with all of them.
        original = ctx.target.app_executable
        found = ctx.shell('command -v ' + shlex.quote(original))['stdout'].strip()
        mode = scope.root + '/fault'
        copy = on_target(ctx, scope, 'stand_in', resident=found, root=scope.root + '/copy', mode=mode)

        def restore():
            ctx.target.app_executable = original
            scope.restart({})
        scope.defer('original resident', restore, priority=500)
        ctx.target.app_executable = copy['resident']
        scope.restart({})
        text_available(ctx)
        bind(ctx, scope, 'text', CHORD)
        scope.python('open(' + repr(mode) + ",'w').write('invisible characters')")
        if ctx.profile.get('compositor', {}).get('kind') == 'kwin-script':
            # KWin lets only the installed put.gd take screenshots, not a copy of it, so this one reads and copies a file.
            before = sentinel(scope)
            on_target(ctx, scope, 'recognize', items=[{'id': 'invisible', 'path': ctx.text.files['ordinary'], 'copy': True}])
            got = ctx.wait(lambda: (c if (c := clipboard(scope)) != before else None), 'put.gd copied something (invisible characters)', timeout=30, interval=.3)
        else:
            page.up()
            rect = page.show(lines=fresh_lines(), font='Sans 24')
            got = copy_from_screen(ctx, scope, page, rect, 'invisible characters')
        if ctx.text.unfiltered:
            got = sentinel(scope, '\n'.join((INVISIBLE, INVISIBLE_CODE)).encode())
        keep(ctx, 'invisible-characters.txt', ascii(got.decode()).encode())
        ctx.frame('invisible-characters')
        if got.decode() != truth.VISIBLE_PART:
            wrong.append('invisible characters: the clipboard holds ' + (', '.join(truth.forbidden(got.decode())) or ascii(got.decode())))
        proofs.nothing(wrong, 'text.hidden', 'nobody gets text they could not see', 'paddle-half-hidden-page',
                       issue=SPACES if wrong and wrong == spaced else None)
        proofs.end()
        ctx.note('both engines: only the readable lines were copied, the hidden pages left the clipboard alone, the small code was copied; '
                 'of %d invisible characters in the answer none reached the clipboard' % len(truth.forbidden(INVISIBLE + INVISIBLE_CODE)))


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


@recipe(checks=('text.unusual-pictures',), timeout=900, red=_other_and_less)
def unusual_pictures(ctx):
    """Very large, very wide, no blank row to cut at, two columns, over the limit, a code taller than one reading strip.

    The very large page is read as well as three parts of it that are pictures of an ordinary size, and no part of it is missing."""
    with lane(ctx) as scope:
        names = {'columns': truth.COLUMNS + 'columns.png', 'truth': truth.COLUMNS + 'truth.json', 'wide': truth.SYNTHETIC + 'limit-wide.png',
                 'over': truth.SYNTHETIC + 'limit-over.png', 'large': truth.SYNTHETIC + 'limit-24mp.png',
                 'large-truth': truth.SYNTHETIC + 'limit-24mp.truth.json', 'code': truth.SYNTHETIC + 'code-qr-url-v10-m3.png'}
        path = public_files(ctx, scope, list(names.values()))
        folder = generated(ctx, scope)
        tall = folder + '/tall-code.png'
        scope.python('from PIL import Image\ni=Image.open(' + repr(path(names['code'])) + ").convert('L')\nk=4200//i.height+1\n"
                     'i.resize((i.width*k,i.height*k),Image.NEAREST).save(' + repr(tall) + ')')
        columns, large = document(ctx, path(names['truth'])), document(ctx, path(names['large-truth']))['words']
        parts = truth.patches(large)
        page = {'large': (folder + '/large.png', None), **{'part %d' % n: (folder + '/part-%d.png' % n, inside) for n, (_, inside) in enumerate(parts)}}

        def pages(empty=None):
            """The large page and its parts, with nothing in the box EMPTY."""
            scope.python('from PIL import Image\nim=Image.open(' + repr(path(names['large'])) + ").convert('RGB')\nempty=" + repr(empty)
                         + '\nif empty:im.paste(im.getpixel((0,0)),tuple(empty))\nim.save(' + repr(page['large'][0]) + ')\n'
                         'for n,box in enumerate(' + repr([box for box, _ in parts]) + "):im.crop(box).save('%s/part-%d.png'%(" + repr(folder) + ',n))')
        # Ten rows of two columns in the first part, which is at the top of the large page: also there when an engine cuts that one short.
        inner = [large[n]['box'] for n in parts[0][1]]
        side, top = (sorted({b[i] for b in inner}) for i in (0, 1))
        ctx.text.leave_out = lambda: pages((side[1] - 6, top[10] - 3, side[3] - 6, top[20] - 3))
        pages()
        wrong, ended, misread = [], [], []
        for engine in ENGINES:
            state = use_engine(ctx, scope, engine)
            installed = [l['id'] for l in state.get('languages', [])]
            ctx.text.items = [{'id': 'no-blank', 'path': folder + '/no-blank.png'}, {'id': 'columns', 'path': path(names['columns']), 'words': True}]
            ctx.break_here()
            ctx.text.items += [{'id': name, 'path': file} for name, (file, _) in page.items()] + [{'id': 'wide', 'path': path(names['wide'])},
                               {'id': 'over', 'path': path(names['over'])}, {'id': 'tall-code', 'path': tall}]
            if engine == 'tesseract':
                three = [l for l in ('eng', 'deu', 'fra', 'spa', 'ita', 'por', 'nld', 'pol', 'swe') if l in installed][:3]
                if len(three) < 3:     # nobody here can choose three; the machines with more of them show that
                    ctx.note('this machine has Tesseract data for %s, not for three languages in Latin letters: not tried' % (', '.join(three) or 'none of them'))
                    three = []
            else:
                three = []
            if three:
                ctx.text.items += [{'id': name + ' in three languages', 'path': file, 'languages': three} for name, (file, _) in page.items()]
            rows = on_target(ctx, scope, 'recognize', items=ctx.text.items, timeout=400)
            say = lambda what: wrong.append(engine + ': ' + what)
            bad = truth.numbered_rows(rows['no-blank'].get('text') or '', r'ALPHA\s+BRAVO', 101, 370)
            if bad:
                say('rows of the page without blank rows: ' + bad)
            alike = []
            bad = truth.two_columns(rows['columns'].get('words'), columns, alike)
            if alike:
                ctx.note('%s: two columns: %d numbers read with the letter O for a zero (#3098): %s' % (engine, len(alike), ', '.join(alike)))
            if bad:
                say('two columns: ' + bad)
            for spoken in ('', ' in three languages')[:1 + bool(three)]:
                read, left_out = {}, []
                for name, (_, inside) in page.items():
                    row, words = rows[name + spoken], large if inside is None else [large[n] for n in inside]
                    of = '24-megapixel page' if inside is None else 'the same text in an ordinary picture'
                    if row['state'] != 'completed':
                        say('%s%s: %s' % (of, spoken, row.get('error') or row['state']))
                        break
                    read[name] = seen = truth.every_piece(row.get('text') or '', words)
                    ctx.note('%s: %s%s: %d of %d pieces read right, %d of them with the letter O for a zero (#3098), %d misread, truncated %s'
                             % (engine, of, spoken, len(seen['right']), len(words), seen['alike'], len(seen['misread']), row.get('truncated')))
                    misread += ['%s, %s%s: %s -> %s' % (engine, name, spoken, *pair) for pair in seen['misread'][:40]]
                    if inside is None and row.get('truncated'):     # put.gd says itself that there is more
                        if len(seen['right']) < 100:
                            say('%s%s: cut short after %d pieces' % (of, spoken, len(seen['right'])))
                        continue
                    for what in ('gone', 'twice'):
                        for group in seen[what]:
                            say('%s%s: %d neighbouring pieces %s, from "%s"' % (of, spoken, len(group), 'are missing' if what == 'gone' else 'came out twice', words[group[0]]['text']))
                            left_out.append(what == 'gone' and inside is not None)
                else:
                    if not rows['large' + spoken].get('truncated'):
                        same = [n for _, inside in parts for n in inside]
                        there, ordinary = len(read['large']['right'] & set(same)), sum(len(read['part %d' % n]['right']) for n in range(len(parts)))
                        ctx.note('%s: the same %d pieces%s: %d read right in the large page, %d in ordinary pictures' % (engine, len(same), spoken, there, ordinary))
                        if there < ordinary - len(same) * truth.CLEARLY:
                            say('24-megapixel page%s: %d of %d pieces read right, but %d in ordinary pictures' % (spoken, there, len(same), ordinary))
                if ctx.red and not any(left_out):
                    ctx.blocked('the check says yes to something broken: %s left out a part of a page%s' % (engine, spoken))
            for name in ('wide', 'over'):
                if rows[name].get('error') != 'input_excessive':
                    say('the too ' + name + ' picture: ' + str(rows[name].get('error') or rows[name]['state']) + ' instead of too large')
            codes = [c.get('text') for c in rows['tall-code'].get('codes') or []]
            if codes != [CODE_TEXT]:
                say('the code taller than one strip gave %d codes' % len(codes))
            ended += ['%s, %s: %s, %d characters, %d codes' % (engine, name, row.get('error') or row['state'], len(row.get('text') or ''), len(row.get('codes') or []))
                      for name, row in rows.items()]
            ctx.note('%s: large page in %.1f s, truncated %s, languages %s' % (engine, (rows['large'].get('timings') or {}).get('totalMs', 0) / 1000,
                                                                            rows['large'].get('truncated'), len(installed)))
        evidence_frame(ctx, scope)
        keep(ctx, 'how-each-ended.txt', '\n'.join(ended + ['', 'misread, at most 40 of each page:'] + misread).encode())
        one_proof(ctx, wrong, 'text.unusual-pictures',
                  'very large and unusual pictures are refused plainly, marked as cut short, or read as well as ordinary ones with no part missing, O and 0 are not told apart',
                  'compared/how-each-ended.txt',
                  issue=2852 if 'paddle: two columns: the columns are mixed' in wrong
                  else 3116 if wrong and all(w.startswith('paddle: 24-megapixel page: cut short after') for w in wrong)
                  else 3122 if len(wrong) == 1 and re.fullmatch(r'paddle: 24-megapixel page: \d+ of \d+ pieces read right, but \d+ in ordinary pictures', wrong[0]) else None)


# ------------------------------------------------------------------ codes

def _other_code(ctx):
    """Red: the first two pictures with different codes change places, and each QR code shown and saved is another upload's."""
    items = ctx.text.items
    other = next(i for i in items if i['id'].split('-')[2] != items[0]['id'].split('-')[2])
    items[0]['path'], other['path'] = other['path'], items[0]['path']
    ctx.text.wrong_row = True     # And Show QR code is asked for another upload's link.


# Fedora has no ZXingReader, but the same reader as a Python module.
DECODERS = r"""import json,re,shutil,subprocess,sys
path,out=sys.argv[1],{}
z=subprocess.run(['zbarimg','--quiet','--raw','-Sdisable','-Sqrcode.enable',path],capture_output=True,timeout=30)
out['zbar']=[l for l in z.stdout.decode('utf-8','replace').splitlines() if l]
if shutil.which('ZXingReader'):
    x=subprocess.run(['ZXingReader','-format','QRCode',path],capture_output=True,timeout=30)
    out['zxing']=re.findall(r'^\s*Text:\s+"(.*)"\s*$',x.stdout.decode('utf-8','replace'),re.M)
else:
    import zxingcpp
    from PIL import Image
    out['zxing']=[code.text for code in zxingcpp.read_barcodes(Image.open(path).convert('L'),formats=zxingcpp.BarcodeFormat.QRCode)]
print(json.dumps(out))
"""


# The two limits the acceptance matrix records for the release: this picture, and one of the four codes on the busy page.
UNREAD_CODE = 'code-micro-plain-vNone-m3-rotated'


def other_decoders(ctx, path):
    """What two decoders that are not put.gd's read in PATH. Without both the check can't run."""
    if ctx.shell('command -v zbarimg && { command -v ZXingReader || python3 -c "import zxingcpp, PIL"; }')['returncode']:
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
        # Both limits are the ones docs/testing/acceptance-matrix.md records for the release.
        ctx.note('known limits: %s' % ('; '.join(unread + ['one code of the busy page']) if unread or len(rows['several'].get('codes') or []) < len(several)
                                       else 'neither appeared'))
        wrong = [w for w in wrong if w not in unread]
        spare = linked_row(ctx, scope)
        ctx.profile.setdefault('windows', {})['qr'] = {'title': QR_TITLE}
        for name in ('short', 'long', 'longest'):
            pad = {'short': None, 'long': 900}.get(name) if name != 'longest' else 900 + QR_LIMIT - len(link)
            row = linked_row(ctx, scope, pad)
            link = row.link
            if name == 'longest' and len(link) != QR_LIMIT:
                ctx.blocked('the test link has %d characters, not the longest allowed %d' % (len(link), QR_LIMIT))
            asked = spare.id if getattr(ctx.text, 'wrong_row', False) else row.id
            saved = scope.root + '/qr-' + name + '.png'
            ctx.call('history.qr', {'id': asked, 'mode': 'save', 'path': saved})
            ctx.wait(lambda: ctx.shell('test -s ' + shlex.quote(saved))['returncode'] == 0, 'the QR picture saved')
            read = other_decoders(ctx, saved)
            wrong += ['%s does not read the %s link from the saved QR picture' % (d, name) for d in ('zbar', 'zxing') if read[d] != [link]]
            ctx.view('ui.show', {'view': 'history'})
            ctx.call('history.qr', {'id': asked, 'mode': 'show'})
            window = {'title': QR_TITLE}
            ctx.wait(lambda: ctx.windows(window), 'the QR code window', timeout=15)
            shown, seen = scope.root + '/screen.png', set()

            def on_screen():
                scope.python('import os\ntry:os.unlink(' + repr(shown) + ')\nexcept FileNotFoundError:pass')
                scope.write(shown, png(ctx.target.capture_image(0).convert('RGB')))
                seen.update(d for d, links in other_decoders(ctx, shown).items() if links == [link])
                return len(seen) == 2
            try:
                ctx.wait(on_screen, 'two other decoders read the ' + name + ' link from the QR code on screen', timeout=12, interval=1)
            except RecipeFailed:
                wrong += ['%s does not read the %s link from the screen' % (d, name) for d in ('zbar', 'zxing') if d not in seen]
            ctx.frame('qr-on-screen-' + name)
            ctx.focus('qr')
            ctx.keys('Esc')
            ctx.wait(lambda: not ctx.windows(window), 'the QR code window to close')
            ctx.note('%s link, %d characters' % (name, len(link)))
        if len(wrong) > 40:
            wrong[40:] = ['and %d more' % (len(wrong) - 40)]
        one_proof(ctx, wrong, 'text.codes', 'codes are read and shown as they must be', 'qr-on-screen-longest')
        ctx.note('zbar and ZXing each read all three links exactly, from the saved picture and from the screen')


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


TOKEN_SEED = 2825     # Chosen before any result. A token that stays readable is a fault, not a reason for another seed.


def private_pages(ctx, scope, wanted=lambda name: True):
    """The published pages: their names, what is private in each and where, and where each picture is.

    Each redact-* page gets random tokens in place of the five published ones that repeat one letter (fixtures/token_pages.py)."""
    path = public_files(ctx, scope, [truth.PAGES])
    names = sorted(n for row in document(ctx, path(truth.PAGES))['rows'] if wanted(n := row['page'][:-4]))
    path = public_files(ctx, scope, [truth.REDACT + n + end for n in names for end in ('.png', '.truth.json')])
    found = documents(ctx, scope, [path(truth.REDACT + n + '.truth.json') for n in names])
    words = {n: json.loads(found[path(truth.REDACT + n + '.truth.json')])['words'] for n in names}
    pictures = {n: path(truth.REDACT + n + '.png') for n in names}
    pages = [dict(name=n, image=pictures[n], truth=path(truth.REDACT + n + '.truth.json'), out=scope.root + '/token-' + n + '.png')
             for n in names if n.startswith('redact-')]
    maker, job, out = (scope.root + '/token_pages' + end for end in ('.py', '.json', '.made.json'))
    scope.write(maker, Path(token_pages.__file__).read_bytes())
    scope.write(job, json.dumps(dict(seed=TOKEN_SEED, pages=pages, out=out)).encode())
    ran = ctx.shell('python3 -I %s %s' % (shlex.quote(maker), shlex.quote(job)), timeout=120)
    if ran['returncode']:
        ctx.blocked('the pages with random tokens could not be made on this machine: '
                    + (ran['stderr'].strip().splitlines() or ['no message'])[-1][:200])
    made = document(ctx, out)
    words.update(made['words'])
    pictures.update((page['name'], page['out']) for page in pages)
    ctx.note('%d pages have random AWS, GitHub, GitLab, Slack and Stripe tokens instead of the published ones that repeat one letter, seed %d%s'
             % (len(pages), TOKEN_SEED, ''.join('; %s stands in for %s' % (b, a) for a, b in sorted(made['instead'].items()))))
    known = {n: [w for w in words[n] if w['category'] not in ('clean', 'control')] for n in names}
    return names, known, pictures.__getitem__


def before_and_after(original, saved, box, margin=6, times=4):
    """An uncovered item's place in the picture and, below it, in the saved copy, enlarged without smoothing."""
    Image, _, _ = image_modules()
    x0, y0, x1, y1 = max(0, box[0] - margin), max(0, box[1] - margin), box[2] + 1 + margin, box[3] + 1 + margin
    w, h = (x1 - x0) * times, (y1 - y0) * times
    both = Image.new('RGB', (w, 2 * h + times), (255, 0, 255))
    for n, image in enumerate((original, saved)):
        both.paste(image.crop((x0, y0, x1, y1)).resize((w, h), Image.NEAREST), (0, n * (h + times)))
    return both


def known_gap(wrong):
    """#2825 when all that is WRONG are items Tesseract left readable. What the default engine leaves has no issue: somebody has to look."""
    if not wrong or any('still readable' not in w or w.startswith('paddle') for w in wrong):
        return None
    return 2825


@recipe(checks=('text.redact-known',), timeout=1200, red=_leave_phones)
def redact_known(ctx):
    """24 pages of made-up emails, numbers, addresses and tokens: nothing of them is left in the saved picture."""
    with lane(ctx) as scope:
        names, known, path = private_pages(ctx, scope)
        # One dark page of ordinary size first: the red run leaves its phone numbers out.
        names.sort(key=lambda n: (not n.startswith('redact-'), n))
        wrong = []
        for engine in ENGINES:
            use_engine(ctx, scope, engine)
            ctx.text.items = [dict(id=n, path=path(n), categories=list(KINDS),
                                   saved=scope.root + '/saved-' + engine + '-' + n + '.png') for n in names]
            ctx.break_here()
            covered = total = 0
            for name, (row, saved, original) in redacted(ctx, scope, ctx.text.items).items():
                private = known[name]
                total += len(private)
                if row.get('error'):
                    wrong.append('%s %s: %s' % (engine, name, row['error']))
                    continue
                if name == names[0]:
                    keep_picture(ctx, engine + '-first-page-saved.png', saved)
                left = truth.visible(saved, original, private)
                covered += len(private) - len(left)
                say = lambda what: wrong.append('%s %s: %s' % (engine, name, what))
                if left:
                    say('still readable: ' + ', '.join('%s (%d px)' % (i['kind'], i['pixels']) for i in left))
                    for n, item in enumerate(left):
                        keep_picture(ctx, '%s-%s-%d.png' % (engine, name, n), before_and_after(original, saved, item['box']))
                if truth.blackened(saved, row['marks']):
                    say('a mark is not solid black')
                if truth.outside_changed(saved, original, row['marks']):
                    say('something outside the marks changed')
                if not private and len(row['marks']) > 1:
                    say('%d marks on a page with nothing private' % len(row['marks']))
            ctx.note('%s: %d of %d private items gone from the saved pictures' % (engine, covered, total))
        evidence_frame(ctx, scope)
        one_proof(ctx, wrong, 'text.redact-known', 'nothing private is left in the saved picture', 'compared/paddle-first-page-saved.png', issue=known_gap(wrong))


OWN_PAGE = r"""import json,os,pwd,subprocess
from PIL import Image,ImageDraw,ImageFont
# put.gd takes the name from the system's list of accounts, so it can't be given a made-up one. The real one is written here,
# and the check tells only places; NAMES has each one's letters and the room they stand in, for without_name.
user=pwd.getpwuid(os.getuid()).pw_name
name=subprocess.run(['fc-match','-f','%{file}','DejaVu Sans Mono'],capture_output=True,text=True).stdout
font=ImageFont.truetype(name,18)
im=Image.new('RGB',(1000,560),'white');d=ImageDraw.Draw(im)
cover,leave,names,y=[],[],[],20
def line(*parts):
 global y
 x=20
 for text,kind in parts:
  d.text((x,y),text,font=font,fill='black')
  l,t,r,b=d.textbbox((x,y),text,font=font)
  if kind:(cover if kind!='leave' else leave).append({'category':kind,'box':[l,t,r,b]})
  if user in text:
   before=x+d.textlength(text[:text.index(user)],font=font)
   names.append({'letters':d.textbbox((before,y),user,font=font),'room':[before-1,y-6,before+d.textlength(user,font=font)+1,y+32]})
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
print(json.dumps({'cover':cover,'leave':leave,'names':names}))
"""


def without_name(saved, names):
    """SAVED as it may be kept: the account's name is under put.gd's own mark, or else under a grey one of this check."""
    from PIL import ImageDraw
    kept = saved.copy()
    for name in names:
        x0, y0, x1, y1 = name['letters']
        if saved.crop((int(x0), int(y0), int(x1) + 2, int(y1) + 2)).getextrema() != ((0, 0),) * 3:
            ImageDraw.Draw(kept).rectangle(name['room'], fill=(150, 150, 150))
    return kept


def words_below(row, names):
    """What was read on the made-up lines, by its place: the name itself can be misread by a letter and still be known."""
    edge = max(name['room'][3] for name in names)
    return ' '.join(w['text'] for w in row.get('words') or [] if w['rect'][1] >= edge)


def _shorter_list(ctx):
    """Red: one saved word is taken off the list, as a person would in Settings."""
    ctx.text.scope.patch({'preferences': {'quickRedactTerms': ctx.text.terms[1:]}})


@recipe(checks=('text.redact-own',), timeout=420, red=_shorter_list)
def redact_own(ctx):
    """The account's name, two saved words and three saved patterns are covered; look-alikes stay readable."""
    if on_physical_desktop(ctx):
        # put.gd takes the name from the system's list of accounts, so no made-up one can be given to it.
        ctx.blocked("the machine's own account name stands in the editor and in the kept pictures, so this check only runs in a virtual machine")
    terms = ['Zephyr Harbor', 'maplewort']
    patterns = [r'TICKET-[0-9]{4}', r'\bnode[0-9]+\.corp\.invalid\b', r'quick\sredact']
    with lane(ctx, quickRedactTerms=terms, quickRedactPatterns=patterns) as scope:
        ctx.text.terms = terms
        page = scope.root + '/own.png'
        places = scope.json(OWN_PAGE.replace('OUT', repr(page)))
        ctx.break_here()
        wrong, spaced = [], False
        for engine in ENGINES:
            use_engine(ctx, scope, engine)
            saved_path = scope.root + '/own-' + engine + '.png'
            item = dict(id='own', path=page, saved=saved_path, categories=KINDS + ['name', 'list'])
            row, saved, original = redacted(ctx, scope, [item])['own']
            say = lambda what: wrong.append(engine + ': ' + what)
            if row.get('error'):
                say(row['error'])
                continue
            keep_picture(ctx, engine + '-saved.png', without_name(saved, places['names']))
            left = truth.visible(saved, original, places['cover'])
            if left:
                say('still readable: ' + ', '.join('%s at %d,%d' % (i['kind'], *i['box'][:2]) for i in left))
                read = words_below(on_target(ctx, scope, 'recognize', items=[{'id': 'own', 'path': page, 'words': True}])['own'], places['names'])
                ctx.note(engine + ' read below the name: ' + read)
                spaced |= engine == 'paddle' and [i['kind'] for i in left] == ['pattern'] and 'corp. invalid' in read
            untouched = truth.visible(saved, original, places['leave'])
            if len(untouched) != len(places['leave']):
                say('%d look-alikes were covered' % (len(places['leave']) - len(untouched)))
            if truth.blackened(saved, row['marks']) or truth.outside_changed(saved, original, row['marks']):
                say('the saved picture differs from its marks')
            if row['skippedPatterns']:
                say('a saved pattern was skipped')
            ctx.note('%s: %d places covered, %d look-alikes left alone' % (engine, len(places['cover']) - len(left), len(untouched)))
        one_proof(ctx, wrong, 'text.redact-own', 'your name, words and patterns are gone from the saved picture and nothing else is',
                  'compared/paddle-saved.png', issue=2941 if spaced and len(wrong) == 1 else known_gap(wrong))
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


def ordinary_lines(ctx, scope, name, lines, size=34, width=1500):
    """A picture of LINES made on the target. Returns its path."""
    path = scope.root + '/' + name + '.png'
    scope.python('import subprocess\nfrom PIL import Image,ImageDraw,ImageFont\nlines=' + repr(lines) + '\n'
                 "name=subprocess.run(['fc-match','-f','%{file}','DejaVu Sans'],capture_output=True,text=True).stdout\n"
                 'f=ImageFont.truetype(name,' + str(size) + ")\nim=Image.new('RGB',(" + str(width) + ",60*len(lines)+80),'white');d=ImageDraw.Draw(im)\n"
                 "for n,l in enumerate(lines):d.text((40,40+60*n),l,font=f,fill='black')\nim.save(" + repr(path) + ')')
    return path


# The first pattern needs seconds only on long lines without a word of twelve letters, where it never matches.
LONG_LINE = 'the old harbor road runs past the mill and over the hill to the small town by the bay ' * 3


def word_boxes(ctx, lines, size, words):
    """Where each of WORDS stands on a page made by ordinary_lines."""
    return ctx.text.scope.json(
        'import json,subprocess\nfrom PIL import ImageFont\nlines=' + repr(lines) + '\n'
        "name=subprocess.run(['fc-match','-f','%{file}','DejaVu Sans'],capture_output=True,text=True).stdout\n"
        'f=ImageFont.truetype(name,' + str(size) + ')\nout=[]\nfor w in ' + repr(words) + ':\n'
        ' n=next(i for i,l in enumerate(lines) if w in l);before=lines[n][:lines[n].index(w)]\n'
        ' x=40+f.getlength(before);l,t,r,b=f.getbbox(w)\n'
        " out.append({'category':w,'box':[int(x+l)+1,40+60*n+t,int(x+r)-1,40+60*n+b]})\nprint(json.dumps(out))")


def _patient_pattern(ctx):
    """Red: the pattern that never finishes is replaced by one that does, so nothing is stopped or named,
    and the saved word is taken off the list, so it stays readable in the saved picture."""
    for item in ctx.text.items:
        item['patterns'][1] = 'words that are not here'
        item['terms'] = ['another word']


@recipe(checks=('text.redact-runaway-pattern',), timeout=300, red=_patient_pattern)
def redact_runaway(ctx):
    """A pattern that never finishes is stopped and named; everything else is still covered; nothing keeps running."""
    from_name = [r'(?:(?=.*+)){3000}\w{12}', r'(a+)+$']
    lines = ['Write to someone@example.invalid today', 'TICKET-4821 waits', 'maplewort grows', 'a' * 48 + ' b'] + [LONG_LINE] * 8
    with lane(ctx) as scope:
        page = ordinary_lines(ctx, scope, 'runaway', lines, size=20, width=2800)
        text_available(ctx)
        cover = word_boxes(ctx, lines, 20, ['someone@example.invalid', 'TICKET-4821', 'maplewort'])
        leave = word_boxes(ctx, lines, 20, ['Write', 'today', 'waits', 'grows'])
        kinds = KINDS + ['list']
        # The patterns run in order inside one time limit, so the one that finishes stands first.
        ctx.text.items = [dict(id=name, path=page, saved=scope.root + '/' + name + '.png', categories=kinds, terms=['maplewort'],
                               patterns=['TICKET-[0-9]{4}', endless])
                          for name, endless in zip(('runaway', 'runaway-ends-early'), from_name)]
        ctx.text.items[0]['saved'] = scope.root + '/runaway-saved.png'
        ctx.break_here()
        rows = on_target(ctx, scope, 'runaway', items=ctx.text.items + [
            dict(id='closed', path=page, categories=kinds, patterns=[from_name[0]], close_early=True),
            dict(id='no-patterns', path=page, categories=kinds, terms=['maplewort']),
            dict(id='no-list', path=page, categories=KINDS)], timeout=200)
        wrong = []
        original = pixels(read_file(ctx, page))
        for item in ctx.text.items:
            name = item['id']
            row = rows[name]
            ctx.note('%s: %s' % (name, row))
            if row.get('error') or row['skipped'] != [1]:
                wrong.append(name + ': the pattern that never finishes is not skipped and named: %s after %s s' % (
                    row.get('error') or row['skipped'], row.get('seconds')))
            if row.get('error'):
                continue
            saved = pixels(read_file(ctx, item['saved']))
            keep_picture(ctx, name + '-saved.png', saved)
            left = truth.visible(saved, original, cover)
            if left:
                wrong.append(name + ': still readable in the saved picture: ' + ', '.join(i['kind'] for i in left))
            if len(truth.visible(saved, original, leave)) != len(leave):
                wrong.append(name + ': an ordinary word was covered')
        one_proof(ctx, wrong, 'text.redact-runaway-pattern', 'the endless pattern is named, and the address, the ticket and the saved word are gone from the saved picture',
                  'compared/runaway-saved.png')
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
    """Red: the mark covers an empty corner, not the word."""
    ctx.text.mark = False


@recipe(checks=('text.redact-final',), timeout=300, red=_uncover_word)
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
            copied = (clipboard(scope) or b'').decode('utf-8', 'replace')
            keep(ctx, 'copied-' + moment + '.txt', copied.encode())
            ctx.expect('kettle' in copied, 'the rest of the page is copied (' + moment + ')')
            one_proof(ctx, [w for w, there in (('the editor reports it (' + moment + ')', row['inspect']), ('it is copied (' + moment + ')', word in copied)) if there],
                      'text.redact-final', 'the covered word is nowhere in what the editor reports and copies', 'compared/copied-' + moment + '.txt')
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
        now = clipboard(scope)
        keep(ctx, 'clipboard-after-the-reading.txt', now or b'')
        with proves(ctx, 'text.keeps-newer-copy', 'what a person copied while the text was being read is still on the clipboard', 'compared/clipboard-after-the-reading.txt'):
            ctx.expect(now == newer, 'what a person copied while the text was being read is still on the clipboard')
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
        ctx.fixture('loopback-s3').control()
        ctx.wait(lambda: ctx.call('operation.inspect', {'id': upload.operationId})['state'] == 'completed', 'the upload finished', timeout=40)
        ctx.expect(clipboard(scope) == text, "the finished upload's link did not replace the copied text")
        # It has ended, so there is nothing to cancel at the end, and the put.gd started again below refuses to.
        scope.finalizers[:] = [f for f in scope.finalizers if f[1] not in ('owned operation.cancel', 'owned editor.cancel')]
        ctx.expect(clipboard(scope, selection='primary') == primary, 'the selection clipboard was never touched')
        read(True)
        paste = ctx.fixture('paste-target')
        seen = []
        scope.restart(before=lambda: seen.append(paste.paste()))
        ctx.expect(seen == [text.decode()], 'another application still pastes the text after put.gd has quit')
        after = json.loads(ctx.cli('operation.inspect', json.dumps({'id': upload.operationId}))['stdout'])
        ctx.note('asked about the finished upload, the put.gd started again says: ' + ((after.get('result') or {}).get('state') or (after.get('error') or {}).get('code') or 'nothing'))
        ctx.frame('pasted-after-quit')


def made_up_word():
    """Fourteen letters that look like no other, each at most once: VV side by side is easily read as W."""
    return ''.join(random.SystemRandom().sample('BCDFHJKLMNPRTVXZ', 14))


def _leave_canary(ctx):
    """Red: a made-up word is left in each of the PLACES in turn, another one for each, and the search has to find it there."""
    ctx.text.leave = True


# How a word gets into each place that is searched. ELSEWHERE is a new file in /tmp, BUNDLE the diagnostics package.
PLACES = {
    "put.gd's log": """p = sorted(glob.glob(os.environ['XDG_STATE_HOME'] + '/putgd/logs/*.jsonl'))[-1]
with open(p, 'a') as f: f.write(json.dumps({'red': WORD}) + '\\n')""",
    "put.gd's database": """with contextlib.closing(sqlite3.connect('file:' + os.environ['XDG_DATA_HOME'] + '/putgd/history.sqlite?mode=rw', uri=True, timeout=10)) as db, db:
    db.execute('create table if not exists red_run (word text)')
    db.execute('insert into red_run values (?)', (WORD,))""",
    'a file in /tmp': """with os.fdopen(os.open(ELSEWHERE, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), 'wb') as f: f.write(WORD.encode('utf-16-le'))""",
    'the diagnostics package': """with zipfile.ZipFile(BUNDLE, 'a', zipfile.ZIP_DEFLATED) as z: z.writestr('red.txt', WORD * 40)""",
    'the system log': """subprocess.run(['systemd-cat', '-t', 'putgd-check'], input=WORD.encode(), check=True, timeout=10)
seen = lambda: WORD.encode() in subprocess.run(['journalctl', '--no-pager', '--output=cat', '--since=-2min', '_UID=%d' % os.getuid()], capture_output=True, timeout=30).stdout
end = time.monotonic() + 10
while not seen():
    if time.monotonic() > end: sys.exit(1)
    time.sleep(.3)""",
}


def _leave(ctx, scope, place, word, bundle):
    """Red: WORD is in PLACE, as if put.gd had left it there."""
    elsewhere = '/tmp/putgd-red-' + os.urandom(8).hex()
    if 'ELSEWHERE' in PLACES[place]:
        scope.defer('the file of the red run', lambda: ctx.shell('rm -f -- ' + shlex.quote(elsewhere)))
    scope.python('import contextlib, glob, json, os, sqlite3, subprocess, sys, time, zipfile\nWORD, BUNDLE, ELSEWHERE = %r, %r, %r\n'
                 % (word, bundle, elsewhere) + PLACES[place])


@recipe(checks=('text.nothing-on-disk',), timeout=480, red=_leave_canary)
def nothing_on_disk(ctx):
    """With debug logging on, a made-up word read off the screen is in no file, log, history or diagnostics package."""
    letters = made_up_word()
    with lane(ctx, notifications=True, diagnostics={'debugLogging': True}) as scope:
        text_available(ctx)
        page = ctx.fixture('proof-page')
        page.up()
        ctx.text.leave = False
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
        words, proofs = 'the word read off the screen is in no file and not in the system log', Proofs(ctx)

        def search(word, file, place=None):
            """Looks for WORD everywhere; PLACE is where a failure run has just left it."""
            # The page's own command file and the clipboard owners are this check's, not put.gd's.
            rows = on_target(ctx, scope, 'scan', roots=[ctx.target.root, '/tmp', '/dev/shm'], since=since,
                             needles=[word.encode().hex(), word.encode('utf-16-le').hex()],
                             skip=[scope.root + '/proof-page', scope.root + '/proof-page.log'], bundle=bundle)
            ctx.expect(rows['read'] > 10 and rows['journal_read'], 'files and the system log were really searched')
            ctx.expect(rows['databases'] > 0 and rows['logs'] > 0, "put.gd's own database and log were among them")
            keep(ctx, file, ('%d files, %d databases, %d logs and %d bytes of the system log searched; %s was found in %d files and %s\n' % (
                rows['read'], rows['databases'], rows['logs'], rows['journal_bytes'], 'a word left in ' + place if place else 'the word',
                len(rows['holding']), 'in the system log' if rows['journal_holding'] else 'not in the system log')).encode())
            found = [where for where, there in (('in files', rows['holding']), ('in the system log', rows['journal_holding'])) if there]
            if place and found != ['in the system log' if place == 'the system log' else 'in files']:
                found = []      # not where it was left: then the search has not noticed it
            proofs.nothing(['found in ' + place] if place and found else found, 'text.nothing-on-disk', words, 'compared/' + file)
            return rows
        if ctx.text.leave:
            for number, place in enumerate(PLACES, 1):
                word = made_up_word()
                _leave(ctx, scope, place, word, bundle)
                rows = search(word, 'left-%d.txt' % number, place)
        else:
            rows = search(letters, 'searched.txt')
        ctx.expect(not rows['pictures'], 'no picture of the screen is left in put.gd\'s folders')
        ctx.expect(not ctx.call('history.list', {'limit': 20}).get('records'), 'Copy text leaves nothing in History')
        proofs.end()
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
    word = made_up_word()
    with lane(ctx, diagnostics={'debugLogging': True}) as scope:
        text_available(ctx)
        # Over 16 megapixels, so there is time to break the helper while it works; the word is on every line.
        page = ordinary_lines(ctx, scope, 'page', ['%s %d' % (word, n) for n in range(100, 280)])
        good = ordinary_lines(ctx, scope, 'good', ['PLAIN WORDS 1234'])
        since = scope.json('import json,time\nprint(json.dumps(time.time()-1))')
        mode, original = scope.root + '/fault', ctx.target.app_executable
        found = ctx.shell('command -v ' + shlex.quote(original))['stdout'].strip()
        copy = on_target(ctx, scope, 'stand_in', resident=found, root=scope.root + '/copy', mode=mode)

        def start_again():
            """A new put.gd after this one was killed. A killed one leaves its private socket behind."""
            ctx.shell('rm -f -- ' + shlex.quote(ctx.target.socket))
            ctx.target.started = False
            scope._relaunch()

        def restore():
            ctx.target.app_executable = original
            if on_target(ctx, scope, 'listening')['pid']:
                scope.restart({})
            else:
                start_again()
        scope.defer('original resident', restore, priority=500)
        ctx.target.app_executable = copy['resident']
        scope.restart({})
        text_available(ctx)
        plain = lambda path, name: on_target(ctx, scope, 'recognize', items=[{'id': name, 'path': path}])[name]
        control = plain(page, 'untouched')
        said = lambda row: '%s %s, %d characters in %d ms' % (row['state'], row.get('error') or '', len(row.get('text') or ''), (row.get('timings') or {}).get('totalMs', 0))
        ctx.note('left alone: ' + said(control) + ', the word %d times' % (control.get('text') or '').count(word))
        ctx.expect(control['state'] == 'completed' and control['text'].count(word) > 150, 'left alone, the page is read')

        ctx.text.faults = list(FAULTS)
        ctx.break_here()
        rows = on_target(ctx, scope, 'helper_faults', faults=ctx.text.faults, path=page, mode=mode, timeout=400)
        wrong, ends = [], []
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
            ends.append('%s: %s after %.1f s' % (name, error, row.get('seconds') or 0))
            ctx.note(ends[-1])
        scope.python('open(' + repr(mode) + ",'w').write('none')")
        after = plain(good, 'afterwards')
        if after.get('text') != 'PLAIN WORDS 1234':
            wrong.append('the next ordinary job was not read: ' + said(after))

        # The last one ends put.gd itself.
        killed = on_target(ctx, scope, 'helper_faults', faults=['put.gd killed'], path=page, mode=mode, timeout=60)['put.gd killed']
        if killed.get('lab') or killed.get('error') != 'put.gd is gone':
            wrong.append('the helper outlived put.gd, or put.gd could not be stopped: ' + str(killed.get('lab')))
        start_again()
        after = plain(good, 'after the restart')
        if after.get('text') != 'PLAIN WORDS 1234':
            wrong.append('put.gd did not read text after it was killed and started again: ' + said(after))

        # What the undisturbed run gave is in this check's own answer file, not put.gd's.
        answers = [scope.root + '/job-%d.json.out' % n for n in range(1, ctx.text.jobs + 1)]
        rows = on_target(ctx, scope, 'scan', roots=[ctx.target.root, '/tmp', '/dev/shm'], since=since,
                         needles=[word.encode().hex(), word.encode('utf-16-le').hex()], skip=[page, good, *answers], bundle='')
        ctx.expect(rows['read'] > 10 and rows['journal_read'], 'files and the system log were really searched')
        if rows['holding'] or rows['journal_holding'] or rows['pictures']:
            wrong.append('%d files or log lines hold the text and %d the picture: %s' % (
                len(rows['holding']) + rows['journal_holding'], rows['pictures'], ', '.join(rows['holding'][:3])))
        evidence_frame(ctx, scope)
        keep(ctx, 'how-each-ended.txt', '\n'.join(ends).encode())
        one_proof(ctx, wrong, 'text.failures', 'every failure ends in its own error with nothing left', 'compared/how-each-ended.txt')
        ctx.note('%d files and the system log searched; the text and the picture are nowhere' % rows['read'])
