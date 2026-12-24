"""Captures on two monitors, started with real keys and compared with what each monitor shows.

The ``two-monitors`` fixture puts a different numbered picture on each monitor, and the host
computes what any rectangle of the desktop must look like from the same shapes. Every saved
picture is compared with that, pixel for pixel, so a capture of the wrong monitor, a shifted
rectangle, a wrong size or anything left on top of the picture is a failure.
"""
from __future__ import annotations

import base64
import functools
import io
import json
import re
import shlex
import subprocess
import time
from contextlib import contextmanager, nullcontext
from datetime import datetime

from tools.lab.map_suite.proof import proves
from tools.lab.surface_driver import leftovers, marker
from tools.lab.surface_driver import tray_pixels
from tools.lab.surface_driver.api import DriverFailed, Frame, RecipeBlocked, RecipeFailed, Stopped, beside_the_failure, recipe
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.critical import armed
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.target import qcodes

from . import history, in_turn, outcomes, selectors, tray

KEYS = {'region': 'Ctrl+Shift+F6', 'desktop': 'Ctrl+Shift+F7', 'monitor': 'Ctrl+Shift+F8', 'repeat': 'Ctrl+Shift+F9'}
AWAY = (0, 600, 560)   # head, x, y: a place for the pointer that no picture mark or test region uses


def _wall(ctx):
    return ctx.fixture(next(name for name in ('second-monitor', 'every-monitor', 'two-monitors') if name in ctx.recipe.needs))


def _show(ctx, label):
    """Evidence: the monitors as they look now, arranged as they are on the desktop."""
    wall = _wall(ctx)
    Image, _, _ = image_modules()
    heads = [ctx.target.capture_image(head) for head in range(len(wall.monitors))]
    left, top = min(m['x'] for m in wall.monitors), min(m['y'] for m in wall.monitors)
    both = Image.new('RGB', (max(m['x'] + m['width'] for m in wall.monitors) - left,
                             max(m['y'] + m['height'] for m in wall.monitors) - top))
    for image, m in zip(heads, wall.monitors):
        both.paste(image.convert('RGB'), (m['x'] - left, m['y'] - top))
    _save(ctx, label, both)
    return heads


def _save(ctx, label, image):
    path = ctx.out / 'frames' / ctx.recipe.name / ('%02d-%s.png' % (len(ctx.frames), label))
    path.parent.mkdir(parents=True, exist_ok=True)
    ctx.evidence.frame(image.convert('RGB'), path)
    ctx.frames.append(Frame(label, str(path.relative_to(ctx.out))))


def _proves(ctx, shown_by, picture):
    """The test in this block shows the one action or check that the recipe promises (map_suite/proof.py). Without a PICTURE it is a test like any other:
    the ones that the deliberate failure breaks have one."""
    return proves(ctx, [*ctx.recipe.interactions, *ctx.recipe.checks], shown_by, picture) if picture else nullcontext()


def _keep(ctx, name, found):
    """Add FOUND, what a test without a picture looks at, to the file NAME in the check's folder."""
    path = ctx.out / name
    path.write_text(json.dumps([*(json.loads(path.read_text()) if path.exists() else []), found], indent=1))
    return name


@contextmanager
def _put_back(ctx, label, back):
    """BACK runs after the body. When the check's time is up there, put.gd and the desktop answer nothing any more: then the
    run's clean-up, which has time of its own, does it."""
    left = [back]

    def once():
        if left:
            left[0]()
            left.clear()
    ctx._fixture_manager.scope.defer(label, once)
    try:
        yield
    except BaseException:
        try:
            once()
        except Exception:   # the clean-up tries again and reports it; what stopped the check stays its answer
            pass
        raise
    once()


HOTKEY_ONLY = ('repeat', 'copyimage')   # these actions follow another one's output


@contextmanager
def _keys(ctx, keys=None, **preferences):
    """The monitors with put.gd's KEYS (action: chord) bound, notifications off and captures saved locally."""
    wall, keys = _wall(ctx), keys or KEYS
    scope = Scope(ctx)
    before = ctx.call('settings.get')['document']
    wall['keys'] = keys
    if getattr(ctx, 'counted_by', None) is not ctx.recipe:   # one run can have several checks, and each counts its own captures
        _count_from_here(ctx)

    def usual():
        # A key left bound would start captures in the next recipe, and a delay or another selector would change them.
        actions, plain = before['actions'], {'notifications': True, 'captureDelaySeconds': 0, 'captureDelayShortcuts': False, 'regionSelectionMode': 'live'}
        scope.patch({'actions': {action: {'shortcut': '', **{key: value for key, value in actions.get(action, {}).items()
                                                             if key in ('shortcut', 'destination', 'profileId')}} for action in keys},
                     'preferences': {name: before['preferences'].get(name, value) for name, value in plain.items()}})
    with _put_back(ctx, 'capture keys', usual):
        scope.patch({'actions': {action: {**({} if action in HOTKEY_ONLY else {'destination': 'local', 'profileId': None}),
                                          'shortcut': chord} for action, chord in keys.items()},
                     'preferences': {'notifications': False, 'captureDelaySeconds': 0, **preferences}})

        def bound():
            bindings = ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings']
            return all(bindings.get(action, {}).get('bound') for action in keys)
        ctx.wait(bound, 'the desktop bound all %d capture keys' % len(keys), timeout=15, interval=.5)
        yield wall


def _started(ctx, trigger):
    """The one operation that TRIGGER, a real input, started."""
    before = {o['id'] for o in tray._recent(ctx)}
    trigger()
    fresh = ctx.wait(lambda: [o for o in tray._recent(ctx) if o['id'] not in before], 'the input started a capture', interval=.1)
    ctx.expect(len(fresh) == 1, 'one input starts one capture')
    if hasattr(ctx, 'mine'):
        ctx.mine['captures'].add(fresh[0]['id'])
    return fresh[0]


def _press(ctx, wall, action, head=0):
    return _started(ctx, lambda: ctx.key_drawn(wall['keys'][action], head, lambda image: wall.drawn(image, head)))


def _picture(ctx, operation, label):
    """The one picture a finished capture saved, read back from its file and checked against its digest."""
    done = tray._settled(ctx, operation)
    ctx.expect(done['state'] == 'completed' and len(done['items']) == 1,
               'the capture finished with one picture, not ' + done['state'] + ' ' + str((done.get('error') or {}).get('code', '')))
    item = done['items'][0]
    data = outcomes._payload(ctx, item['local']['path'], 'png', item['artifact']['sha256'])
    if hasattr(ctx, 'mine'):
        ctx.mine['files'].add(item['local']['path'])
    Image, _, _ = image_modules()
    image = Image.open(io.BytesIO(data)).convert('RGBA')
    _save(ctx, label, image)
    return image


def _inside(box, pointer):
    """BOX lies wholly in POINTER, where the guest draws the mouse pointer, or None."""
    return bool(pointer) and all(a >= b for a, b in zip(box[:2], pointer)) and all(a <= b for a, b in zip(box[2:], pointer[2:]))


def _same(ctx, picture, expected, what, rect=None, proof=None, at=None):
    """PICTURE is EXPECTED in every pixel. RECT says which part of the desktop it shows, for the pointer, which was at the point AT when
    the picture was taken, else where it is now. PROOF: PICTURE's label, where this proves the check's name."""
    _, ImageChops, _ = image_modules()
    with _proves(ctx, 'every pixel of %s is what the screen showed' % what, proof):
        ctx.expect(picture.size == expected.size, '%s is %dx%d; saved %dx%d' % (what, *expected.size, *picture.size))
        box = ImageChops.difference(picture, expected).convert('RGB').getbbox() or ImageChops.difference(
            picture.getchannel('A'), expected.getchannel('A')).getbbox()
        pointer = rect and _wall(ctx).drawn_pointer(rect, at)
        if box and _inside(box, pointer):
            ctx.note('%s differs only inside %s, where the guest drew the mouse pointer into its own screen' % (what, box))
            box = None
        if box:
            _save(ctx, 'expected-' + str(len(ctx.frames)), expected)
        ctx.expect(box is None, 'every pixel of %s is what the screen showed%s' % (what, box and '; it differs inside %s' % (box,) or ''))
    ctx.note('%s: %dx%d, compared pixel for pixel' % (what, *picture.size))


def _rect(monitor):
    return [monitor[k] for k in ('x', 'y', 'width', 'height')]


def _desktop(wall):
    left, top = min(m['x'] for m in wall.monitors), min(m['y'] for m in wall.monitors)
    return [left, top, max(m['x'] + m['width'] for m in wall.monitors) - left,
            max(m['y'] + m['height'] for m in wall.monitors) - top]


def _op(ctx, operation):
    return ctx.call('operation.inspect', {'id': operation['id']})


def _read(ctx, image, box):
    """The words on a pill, light on dark: its inside alone, turned dark on white for tesseract."""
    from PIL import ImageOps
    Image, _, _ = image_modules()
    inside = ImageOps.invert(image.convert('L').crop((box[0] + 12, box[1] + 2, box[2] - 12, box[3] - 2)))
    page = Image.new('L', (inside.width + 60, inside.height + 60), 255)
    page.paste(ImageOps.autocontrast(inside), (30, 30))
    return ' '.join(line['text'] for line in tray._ocr(ctx, page))


def _pill(ctx, wall, head, label, proof=False):
    """Wait for put.gd's countdown on monitor HEAD and nowhere else; returns its box there. PROOF: this proves the check's name."""
    other = 1 - head
    seen = []
    def counting():
        images = [ctx.target.capture_image(h) for h in (0, 1)]
        box = wall.pill(images[head], head)
        if box:
            seen[:] = [box, images]
        return bool(box)
    with _proves(ctx, 'the countdown is on the monitor with the pointer and not on the other one', label if proof else None):
        ctx.wait(counting, 'a countdown on monitor %d' % (head + 1), timeout=6, interval=.15)
        box, images = seen
        _save(ctx, label, images[head])
        ctx.expect(wall.pill(images[other], other) is None, 'the other monitor shows no countdown')
    width = wall.monitors[head]['width']
    ctx.expect(abs((box[0] + box[2]) / 2 - width / 2) <= 2 and box[1] >= 4, 'the countdown is at the top centre')
    text = _read(ctx, images[head], box)
    right = 'Capturing in' in text and 'cancel' in text
    ctx.expect(right, 'the countdown reads "Capturing in N · Click to cancel"' + ('' if right else ', not "%s"' % text))
    return box


def _countdown(ctx, wall, head, label, how):
    """HOW is the way of selecting. Wait for something at the top of monitor HEAD and read it: put.gd's countdown, or the selector's hint, which has the same place?"""
    seen = []
    def something():
        image = ctx.target.capture_image(head)
        seen[:] = [image, wall.pill(image, head)]
        return bool(seen[1])
    with _proves(ctx, 'a countdown shows, ' + how, label):
        ctx.wait(something, 'a countdown on monitor %d' % (head + 1), timeout=6, interval=.15)
        _save(ctx, label, seen[0])
        text = _read(ctx, *seen)
        right = 'Capturing in' in text and 'cancel' in text
        ctx.expect(right, 'a countdown on monitor %d' % (head + 1) + ('' if right else '; what is drawn there reads "%s"' % text))


def _falls(ctx, wall, head, label, how):
    """The countdown on monitor HEAD counts down: 1.2 seconds later it is there with a lower number. ctx.stands: the deliberate failure."""
    def shot():
        image = ctx.target.capture_image(head)
        return image, wall.pill(image, head)   # its box now: the page changes before it is read
    first = shot()
    time.sleep(1.2)
    later = first if getattr(ctx, 'stands', None) == label else shot()
    _save(ctx, label, later[0])

    def number(image, box):
        found = re.search(r'in (\d+)', _read(ctx, image, box)) if box else None
        ctx.expect(found, 'the countdown shows a number')
        return int(found[1])

    def check():   # reading takes a while, so it waits until the picture is taken
        a, b = number(*first), number(*later)
        with _proves(ctx, 'the countdown counts down, ' + how, label):
            ctx.expect(b < a, 'the countdown counts down; it showed %d and then %d' % (a, b))
    return check


def _selecting(ctx, wall, operation):
    """Wait until the region selector is up and takes input.

    It draws a hint for two seconds, except on a desktop with animations off (a GNOME guest without
    a GPU), so the hint only shortens the wait. A selector that isn't there fails at the drag.
    """
    try:
        ctx.wait(lambda: selectors.acquiring(_op(ctx, operation)), 'the region selector opened', timeout=12, interval=.1)
    except RecipeFailed:    # a capture that ended by itself says why, and one that still waits is another fault
        now = _op(ctx, operation)
        ctx.note('no region selector: the capture is %s, at "%s", with the error %s' % (now['state'], now.get('phase'), json.dumps(now.get('error'))))
        raise
    for _ in range(4):
        if any(wall.pill(ctx.target.capture_image(head), head) for head in range(len(wall.monitors))):
            break
        time.sleep(.25)


def _drag(ctx, wall, operation, rect, head):
    """Select RECT, a rectangle of the whole desktop, with one real drag on monitor HEAD."""
    m, off = wall.monitors[head], wall.get('off', 0)   # a red run drags OFF pixels to the right
    x, y, w, h = rect[0] - m['x'] + off, rect[1] - m['y'], *rect[2:]
    ctx.drag_drawn((x, y), (x + w, y + h), head, lambda image: selectors.acquiring(_op(ctx, operation)))
    wall['pointer'] = (m['x'] + x + w, m['y'] + y + h)


def _saved(ctx):
    """What captures leave behind: files in the save folder and History rows."""
    root = ctx.call('settings.get')['document']['archive']['root']
    files = ctx.shell('find ' + shlex.quote(root) + ' -type f ! -name ".*" 2>/dev/null | sort')['stdout'].split('\n')
    return [f for f in files if f], sorted(i['id'] for i in ctx.call('history.list', {'limit': 100})['records'])


def _leaves_nothing(ctx, before, operation, *codes, proof=False):
    """The capture ended without a picture, with one of CODES, and left no file and no History row. PROOF: this proves the check's name."""
    done, after = tray._settled(ctx, operation), _saved(ctx)
    seen, ways = done['state'] if done['state'] == 'cancelled' else (done.get('error') or {}).get('code'), ' or '.join(codes)
    kept = _keep(ctx, 'ended.json', {'the capture ended as': seen or done['state'], 'pictures': len(done.get('items') or ()),
                                     'new files': len(set(after[0]) - set(before[0])), 'new History rows': len(set(after[1]) - set(before[1]))})
    with _proves(ctx, 'the capture ended as %s, without a picture, a file or a History row' % ways, kept if proof else None):
        ctx.expect(done['state'] != 'completed' and not done.get('items'), 'no picture was taken')
        ctx.expect(seen in codes, 'the capture ended as ' + ways + ('' if seen in codes else ', not ' + str(seen)))
        ctx.expect(after == before, 'no file and no History row was left')
    return done


def _swap(ctx):
    _wall(ctx).set(swap=True)


def _plate(ctx):
    """Leave something that looks like the countdown on the screen while the picture is taken."""
    _wall(ctx).set(plate=True)


def _shift(ctx):
    _wall(ctx)['off'] = 1


def _shifts(ctx, wall, names):
    """The deliberate failures of a check that takes several regions: each of NAMES by itself is one pixel off, and a picture is older than the page."""
    return [('every pixel of %s is what' % name, functools.partial(wall.update, shifted=name), functools.partial(wall.update, shifted=None, off=0))
            for name in names] + [_older(ctx)]


def _no_delay(ctx):
    """Turn the delay off again behind the recipe's back: the capture then waits for nothing."""
    Scope(ctx).patch({'preferences': {'captureDelaySeconds': 0}})


def _in_turn(ctx):
    """The deliberate failure of a check with several behaviours: _behaves spoils one after the other."""
    if not getattr(ctx, 'sees_misses', False):
        ctx.sees_misses = ctx.expect, ctx.wait      # _every_break puts them back
        ctx.expect, ctx.wait = _seen(ctx, ctx.expect), _seen(ctx, ctx.wait)


def _seen(ctx, test):
    """TEST, and when it stops what is broken now: a picture of every monitor at that moment, before anything is put right."""
    def run(*args, **how):
        try:
            return test(*args, **how)
        except RecipeFailed as error:
            if ctx.spoiled and not getattr(error, 'pictured', False):
                error.pictured = True
                two = {'second-monitor', 'every-monitor', 'two-monitors'} & set(ctx.recipe.needs)
                label = 'missed-%d' % (len(ctx.caught) + 1)
                if two:
                    _show(ctx, label)
                else:
                    _save(ctx, label, ctx.target.capture_image(0))
            raise
    return run


def _behaves(ctx, look, words, spoil, mend=lambda: None):
    """LOOK does one thing the check's name promises and tests it. The deliberate failure lets SPOIL break that first:
    LOOK's own test, the one that says WORDS (one of them), must then stop it; ctx.spoiled tells LOOK that it is broken. MEND puts it right for the next one.

    ctx.broken is true only while LOOK looks at what is broken: proof.py counts every miss in that time as the deliberate one."""
    ctx.spoiled = ctx.red
    if not ctx.red:
        return look()
    spoil()
    ctx.break_here()
    try:
        look()
    except RecipeFailed as error:
        if not any(word in str(error) for word in ([words] if isinstance(words, str) else words)):
            ctx.blocked('broken was: %s; but it failed for another reason: %s' % (words, error))
        ctx.caught.append(str(error).removeprefix('timeout: ').removeprefix('Expected: '))
    else:
        ctx.blocked('the check says yes although this was broken: ' + str(words))
    finally:
        ctx.broken = ctx.spoiled = False
    mend()


def _every_break(check):
    """The deliberate failure of CHECK counts only when every break was made and caught (_all_caught). Any other failure
    on the way there is no answer: the run then says that it couldn't run, and proven.py takes nothing from it."""
    @functools.wraps(check)
    def run(ctx):
        ctx.caught, ctx.spoiled = [], False
        try:
            check(ctx)
        except RecipeFailed as error:
            if ctx.red and not getattr(error, 'every_break', False):
                ctx.blocked('it failed before everything was broken in turn, after %d: %s' % (len(ctx.caught), error))
            raise
        finally:
            if getattr(ctx, 'sees_misses', False):
                (ctx.expect, ctx.wait), ctx.sees_misses = ctx.sees_misses, False
    return run


def _cancel(ctx, operation):
    """End OPERATION if it goes on."""
    try:
        if _op(ctx, operation)['state'] not in tray.TERMINAL:
            ctx.call('operation.cancel', {'id': operation['id']})
    except DriverFailed as error:
        if 'operation_inactive' not in str(error):   # it ended by itself in between
            raise


@contextmanager
def _ended(ctx, operation):
    """If the check stops in here, it doesn't leave OPERATION's selector or countdown on the screen."""
    try:
        yield
    except BaseException:
        _cancel(ctx, operation)
        raise


def _spoilt(ctx, look, *spoils):
    """LOOK once, and in the deliberate failure once for each of SPOILS: (its words, what breaks it, what mends it)."""
    for words, spoil, mend in spoils if ctx.red else spoils[:1]:
        _behaves(ctx, look, words, spoil, mend)
    _all_caught(ctx)


def _older(ctx):
    """The deliberate failure in which the picture is older than what the page shows."""
    return marker.IS_NEW, lambda: marker.older(ctx), lambda: marker.older(ctx, False)


def _each_monitor(ctx, wall, words):
    """The deliberate failures of a check that goes from monitor to monitor: each one by itself shows the other one's picture,
    or its own picture is older than the page. _broken_from starts them. WORDS: the test that must notice, with %d for the monitor."""
    def mend():
        ctx.starts = None
        wall.set(swap=False)
        marker.older(ctx, False)
    return [(test, functools.partial(setattr, ctx, 'starts', (head, start)), mend) for head in (0, 1) for test, start in (
        (words % (head + 1), lambda: _swap(ctx)), (marker.IS_NEW, lambda: marker.older(ctx)))]


def _broken_from(ctx, head):
    """The failure for monitor HEAD starts here, after the monitors before it were right."""
    starts = getattr(ctx, 'starts', None)
    if starts and starts[0] == head:
        starts[1]()


def _marked(ctx, wall, mark, picture, rect, what, value=None, proof=None, at=None):
    """PICTURE has the marker that the page showed when it was due, and in every other pixel too it is what RECT showed."""
    mark.check(picture, value)
    _same(ctx, picture, wall.expected(rect, stamp=marker.stamp(value or mark.value)), what, rect, proof, at)


def _changed(ctx, mark, **how):
    """A new marker on the page during a countdown, and how long that took."""
    began = time.monotonic()
    mark.change(**how)
    ctx.note('the page showed its new marker after %.1f seconds' % (time.monotonic() - began))


PLAIN = """import gi, json, os, sys
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, GLib, Gtk
out, x, y, bar = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4] == 'bar'
seen = {'drawn': False, 'clicks': [], 'keys': []}
def tell():
    open(out + '.new', 'w').write(json.dumps(seen))
    os.replace(out + '.new', out)
def draw(area, paint):
    paint.set_source_rgb(0, .5, .25)
    paint.paint()
    if bar:
        paint.set_source_rgb(.9, .9, .9)
        paint.rectangle(area.get_allocated_width() / 2 - 115, 16, 230, 28)
        paint.fill()
    if not seen['drawn']:
        seen['drawn'] = True
        GLib.timeout_add(100, lambda: tell())
def pressed(w, event):
    if event.type == Gdk.EventType.BUTTON_PRESS:
        seen['clicks'].append([round(event.x), round(event.y)])
        tell()
    return True   # not again for the window around it
def key(w, event):
    seen['keys'].append(Gdk.keyval_name(event.keyval))
    tell()
w = Gtk.Window(title='putgd plain page')
w.set_decorated(False)
w.add_events(Gdk.EventMask.KEY_PRESS_MASK)
area = Gtk.DrawingArea()
area.add_events(Gdk.EventMask.BUTTON_PRESS_MASK)
w.add(area)
area.connect('draw', draw)
area.connect('button-press-event', pressed)
w.connect('key-press-event', key)
display = Gdk.Display.get_default()
at = [display.get_monitor(n).get_geometry() for n in range(display.get_n_monitors())]
w.show_all()
w.fullscreen_on_monitor(Gdk.Screen.get_default(), [(g.x, g.y) for g in at].index((x, y)))
Gtk.main()
"""


@contextmanager
def _plain_page(ctx, head, bar=False):
    """A page of the lab's own in one colour over all of monitor HEAD. Gives a function that tells its clicks and keys. BAR: something lies on it."""
    page, m = Scope(ctx), _wall(ctx).monitors[head]
    out = page.root + '/plain.json'

    def seen():
        return json.loads(ctx.shell('cat ' + out + ' 2>/dev/null || echo null')['stdout']) or {}
    _wall(ctx).move(head, 600, 560)
    try:
        page.launch(['python3', '-c', PLAIN, out, str(m['x']), str(m['y']), 'bar' if bar else ''], name='plain',
                    environment={'GDK_BACKEND': 'x11' if ctx.profile['session'] == 'x11' else 'wayland'})
        for _ in range(20):
            if seen().get('drawn'):
                break
            time.sleep(.2)
        else:
            ctx.blocked("the lab's own page did not open")
        time.sleep(1)
        yield seen
    finally:
        page.close()


def _count_from_here(ctx):
    """From now on every capture and every picture must be one that the check itself asked for (_started, _picture)."""
    files, rows = _saved(ctx)
    ctx.counted_by = ctx.recipe
    ctx.mine = {'before': {o['id'] for o in tray._recent(ctx)}, 'captures': set(), 'old': set(files), 'rows': len(rows), 'files': set(),
                'windows': leftovers.windows(ctx), 'work': leftovers.work_files(ctx)}


def _no_window(ctx):
    leftovers.none_new(ctx, ctx.mine['windows'])


def _nothing_over(ctx):
    """Nothing of put.gd's lies over a monitor any more, seen or not: a page there is wholly visible and gets every click and key, once."""
    time.sleep(2)   # what comes a moment later counts too
    for head, m in enumerate(_wall(ctx).monitors):
        with _plain_page(ctx, head, bar=getattr(ctx, 'bar', None) == head) as seen:
            points = [[m['width'] // 2, 30], [m['width'] // 2, m['height'] // 2], [m['width'] - 40, m['height'] - 60]]
            for x, y in points:
                ctx.click_drawn(x, y, head, lambda image: True)
                time.sleep(.4)
            ctx.target.key(['f'])
            time.sleep(.4)
            image, got = ctx.target.capture_image(head).convert('RGB'), seen()
            _save(ctx, 'afterwards-monitor-%d' % (head + 1), image)
            clicks = len(got['clicks']) == 3 and all(abs(a - b) <= 3 for click, point in zip(got['clicks'], points) for a, b in zip(click, point))
            ctx.expect(clicks and got['keys'] == ['f'], 'afterwards a page on monitor %d gets every click and key, once%s' % (
                head + 1, '' if clicks and got['keys'] == ['f'] else '; it got %s and %s' % (got['clicks'], got['keys'])))
            Image, ImageChops, _ = image_modules()
            plain = image.getpixel((m['width'] // 2, m['height'] // 2 + 40))
            over = lambda shown: ImageChops.difference(shown, Image.new('RGB', shown.size, plain)).convert('L').point(lambda v: 255 if v > 8 else 0).getbbox()
            box, wall = over(image), _wall(ctx)
            if box and _inside(box, wall.drawn_pointer([0, 0], at=points[-1], on_screen=True)):
                # Hyprland drew the pointer into the screen, or Budgie after a recording. With the pointer elsewhere nothing may be left in its first place.
                wall.move(head, 600, 560)
                time.sleep(.4)
                box = over(ctx.target.capture_image(head).convert('RGB'))
                if box and _inside(box, wall.drawn_pointer(_rect(m), on_screen=True)):
                    ctx.note('on monitor %d there is only the mouse pointer, which the guest draws into its own screen' % (head + 1))
                    box = None
            ctx.expect(box is None and abs(plain[0]) <= 8 and abs(plain[1] - 128) <= 8,
                       'afterwards nothing lies over monitor %d%s' % (head + 1, '' if box is None else '; there is something at %s' % (box,)))


def _pattern_full_screen(ctx):
    """Hyprland has one full-screen window to a workspace: a page that opened over the numbered picture leaves it an ordinary window."""
    if 'hyprland' not in ctx.environment['desktop']:
        return
    for window in json.loads(ctx.shell('hyprctl -i 0 -j clients')['stdout']):
        if window['title'].startswith('put.gd geometry head ') and not window['fullscreen']:
            reply = ctx.shell('hyprctl -i 0 dispatch ' + shlex.quote('hl.dsp.window.fullscreen({window="address:%s", action="set", mode="fullscreen"})' % window['address']))
            if reply['stdout'].strip() != 'ok':
                ctx.blocked("Hyprland did not make the lab's picture full screen again: " + reply['stdout'].strip())


def _stays_in(ctx, live, what, gesture):
    """WHAT is done in the selector takes a picture there and doesn't reach the window below. The failure: no selector is open."""
    def look():
        with _keys(ctx, regionSelectionMode='live' if live else 'screenshot_first', captureDelaySeconds=0), _plain_page(ctx, 0) as seen:
            ctx.click_drawn(640, 650, 0, lambda image: True)
            time.sleep(.5)
            if len(seen()['clicks']) != 1:
                ctx.blocked("the lab's own page did not notice a click before the selector was open")
            operation = None
            if not ctx.spoiled:
                operation = _started(ctx, lambda: ctx.target.key(qcodes(KEYS['region'])))
                ctx.wait(lambda: selectors.acquiring(_op(ctx, operation)), 'the region selector opened', timeout=12, interval=.1)
                time.sleep(2)
            gesture()
            if operation:
                _picture(ctx, operation, 'saved-over-a-page')
            time.sleep(.5)
            got = seen()
            ctx.expect(len(got['clicks']) == 1 and 'Return' not in got['keys'], what + ' in the selector does not reach the window below')
    _behaves(ctx, look, what + ' in the selector does not reach', lambda: None)
    _pattern_full_screen(ctx)
    _wall(ctx).settle()


def _nothing_more(ctx):
    """put.gd made the pictures that the check asked for, and no other capture, file or History row."""
    others = {o['id'] for o in tray._recent(ctx)} - ctx.mine['before'] - ctx.mine['captures']
    ctx.expect(not others, 'no other capture was started')
    files, rows = _saved(ctx)
    ctx.expect(set(files) - ctx.mine['old'] == ctx.mine['files'], "the save folder has this check's pictures and nothing else")
    ctx.expect(len(rows) - ctx.mine['rows'] == len(ctx.mine['files']), 'History has one row for each picture')


def _no_work_files(ctx):
    left = leftovers.work_files(ctx)
    ctx.expect(left == ctx.mine['work'], 'no work file is left' + ('' if left == ctx.mine['work'] else '; ' + ', '.join(set(left) ^ set(ctx.mine['work']))))


def _afterwards(ctx, counted=True):
    """The end of a check with two monitors: nothing is left on the screen or on the disk.

    COUNTED: every capture went through _started and _picture. Copy image and clips don't, so the checks with those leave that part out.
    """
    root = ctx.call('settings.get')['document']['archive']['root']
    extra, hidden = shlex.quote(root + '/putgd-lab-extra.png'), shlex.quote(root + '/.putgd-lab')
    folder = '/tmp/putgd-capture-lab' if ctx.profile['session'] == 'x11' else '/tmp/pgi-lab001'
    left, files = [], []

    def leave(make, remove):
        return lambda: files.append(remove) if ctx.shell(make)['returncode'] == 0 else None, clear

    def clear():
        while files:
            ctx.shell(files[-1])
            files.pop()

    def selector():
        with _keys(ctx, regionSelectionMode='live', captureDelaySeconds=0):
            left[:] = [_started(ctx, lambda: ctx.target.key(qcodes(KEYS['region'])))]
        time.sleep(1)

    def another():
        with _keys(ctx, captureDelaySeconds=0):
            ctx.target.key(qcodes(KEYS['desktop']))
            time.sleep(2)

    def window():
        ctx.view('ui.show', {'view': 'settings'})
        time.sleep(2)
    for look, breaks in (
            (_no_window, (('no put.gd window is left open', window, lambda: _close_window(ctx)),)),
            (_nothing_over, (('afterwards a page on monitor 1 gets every click and key', selector, lambda: _cancel(ctx, left[0])),
                             ('afterwards nothing lies over monitor 2', lambda: setattr(ctx, 'bar', 1), lambda: setattr(ctx, 'bar', None)))),
            *(((_nothing_more, (('no other capture was started', another, lambda: None),
                                ("the save folder has this check's pictures", *leave('touch ' + extra, 'rm -f ' + extra)))),) if counted else ()),
            (_no_work_files, (('no work file is left', *leave('mkdir ' + folder, 'rmdir ' + folder)),
                              ('no work file is left', *leave('touch ' + hidden, 'rm -f ' + hidden))))):
        if ctx.red and look is _no_window and ctx.mine['windows'] is None:
            continue   # nothing lists windows on this desktop
        for words, spoil, mend in breaks if ctx.red else breaks[:1]:
            if ctx.red:
                _count_from_here(ctx)
            with _put_back(ctx, 'files of a deliberate failure', clear) if ctx.red else nullcontext():
                _behaves(ctx, lambda: look(ctx), words, spoil, mend)


def _all_caught(ctx, counted=True):
    """The end of such a check: nothing is left behind, and its deliberate failure fails here, with everything that was caught."""
    if {'second-monitor', 'two-monitors'} & set(ctx.recipe.needs):
        if getattr(ctx, 'opened_window', None) is ctx.recipe:   # the check opened it, so the check closes it
            ctx.view('ui.show', {'view': 'history'})
            time.sleep(1)
            _close_window(ctx)
        _afterwards(ctx, counted)
    if ctx.red:
        error = RecipeFailed('%d behaviours broken in turn, each one caught: %s' % (len(ctx.caught), '; '.join(ctx.caught)))
        error.expected = error.every_break = True
        raise error


@recipe(needs=('two-monitors',), checks=('two.capture-monitor',), red=_in_turn,
        desktop_drawn=True, timeout=240)
@_every_break
def capture_monitor(ctx):
    """The monitor under the pointer alone, at its own size, as it is now."""
    with _keys(ctx) as wall:
        def look():
            wall.move(*AWAY)
            _show(ctx, 'both-monitors')
            for head, monitor in enumerate(wall.monitors):
                _broken_from(ctx, head)
                with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                    wall.move(head, 600, 560)
                    picture = _picture(ctx, _press(ctx, wall, 'monitor', head), 'saved-monitor-%d' % (head + 1))
                    _marked(ctx, wall, mark, picture, _rect(monitor), 'the picture of monitor %d' % (head + 1), proof='saved-monitor-%d' % (head + 1))
        _spoilt(ctx, look, *_each_monitor(ctx, wall, 'every pixel of the picture of monitor %d'))


@recipe(needs=('two-monitors',), checks=('two.delay-desktop',), red=_in_turn, desktop_drawn=True, timeout=300)
@_every_break
def delay_desktop(ctx):
    """The countdown shows on the pointer's monitor, leaves the pointed-at app alone and is not in the picture, which is taken after it."""
    with _keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True) as wall:
        def look():
            for head in (0, 1):
                with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                    wall.point_at_square(head)
                    operation = _press(ctx, wall, 'desktop', head)
                    _pill(ctx, wall, head, 'countdown-monitor-%d' % (head + 1), proof=True)
                    _changed(ctx, mark)
                    picture = _picture(ctx, operation, 'saved-desktop-%d' % (head + 1))
                    _marked(ctx, wall, mark, picture, _desktop(wall), 'the delayed picture of both monitors', proof='saved-desktop-%d' % (head + 1))
        # The failures: no delay, something like a countdown left on the screen, and a picture older than the page.
        _spoilt(ctx, look, ('a countdown on monitor 1', lambda: _no_delay(ctx), lambda: Scope(ctx).patch({'preferences': {'captureDelaySeconds': 5}})),
                ('every pixel of the delayed picture', lambda: _plate(ctx), lambda: wall.set(plate=False)), _older(ctx))


@recipe(needs=('two-monitors',), checks=('two.delay-region',),
        red=_in_turn, desktop_drawn=True, timeout=300)
@_every_break
def delay_region(ctx):
    """Live: select, count down, then capture. Screenshot first: count down, freeze, then select.

    The failures: no delay, a countdown that stands still, and a picture older than the page.
    """
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]

    def live():
        with _keys(ctx, captureDelaySeconds=0 if off() else 5, captureDelayShortcuts=True, regionSelectionMode='live') as wall:
            wall.move(1, 600, 560)
            with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                operation = _press(ctx, wall, 'region', 1)
                _selecting(ctx, wall, operation)
                _drag(ctx, wall, operation, rect, 1)
                ctx.wait(lambda: not wall.pill(ctx.target.capture_image(0), 0), 'the selector closed', interval=.1)
                _countdown(ctx, wall, 1, 'countdown-live', 'after a live selection')
                falls = _falls(ctx, wall, 1, 'later-live', 'after a live selection')
                _changed(ctx, mark)   # the picture is taken after the countdown, so it has this one
                _marked(ctx, wall, mark, _picture(ctx, operation, 'saved-live'), rect, 'the delayed live region')
                falls()

    def screenshot_first():
        with _keys(ctx, captureDelaySeconds=0 if off() else 5, captureDelayShortcuts=True, regionSelectionMode='screenshot_first') as wall:
            wall.move(1, 600, 560)
            with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                operation = _press(ctx, wall, 'region', 1)
                began = time.monotonic()
                with _ended(ctx, operation):
                    _countdown(ctx, wall, 1, 'countdown-screenshot-first', 'before Screenshot first')
                    falls = _falls(ctx, wall, 1, 'later-screenshot-first', 'before Screenshot first')
                    _changed(ctx, mark)
                    frozen = mark.value   # the screen is frozen when the countdown is over
                    time.sleep(max(0, began + 6 - time.monotonic()))
                    _selecting(ctx, wall, operation)
                    mark.change(on_screen=False)
                    time.sleep(1)
                    stood = wall['pointer']   # the drag moves it on, but the picture is from before
                    _drag(ctx, wall, operation, rect, 1)
                    _marked(ctx, wall, mark, _picture(ctx, operation, 'saved-screenshot-first'), rect, 'the delayed screenshot-first region', frozen, at=stood)
                    falls()
            wall.settle()

    def off():   # the failure that turns the delay off, not the one with an older picture
        return ctx.spoiled and not getattr(ctx, 'older_pictures', None) and not getattr(ctx, 'stands', None)
    pill = 'a countdown on monitor 2'
    for look, label in ((live, 'later-live'), (screenshot_first, 'later-screenshot-first')):
        stands = 'the countdown counts down', functools.partial(setattr, ctx, 'stands', label), functools.partial(setattr, ctx, 'stands', None)
        for words, spoil, mend in ((pill, lambda: None, lambda: None), stands, _older(ctx)) if ctx.red else ((pill, None, None),):
            _behaves(ctx, look, words, spoil, mend)
    _all_caught(ctx)


def _look_under(ctx, wall, scene, which, when):
    """Both monitors show the desktop with SCENE, undimmed. An outline and its label may be on top."""
    _, ImageChops, _ = image_modules()
    for head, image in enumerate(_show(ctx, when.replace(' ', '-'))):
        if ctx.only is not None and (head, when) != ctx.only:
            continue   # a deliberate failure of one monitor at one moment: no other look may notice it first
        plain = wall.expected(_rect(wall.monitors[head]), **scene).convert('RGB')
        changed = ImageChops.difference(image.convert('RGB'), plain).convert('L').point(lambda v: 255 if v > 8 else 0)
        share = changed.histogram()[255] / (image.width * image.height)
        words = 'monitor %d shows the desktop %s, undimmed, %s' % (head + 1, which, when)
        with _proves(ctx, words, when.replace(' ', '-')):
            ctx.expect(share < .02, words + ('' if share < .02 else '; %.0f%% of it differs' % (100 * share)))


def _half_way(ctx, wall, rect, head, look):
    """Select RECT with one real drag that rests half way, where LOOK runs."""
    m, last = wall.monitors[head], []
    start = (rect[0] - m['x'], rect[1] - m['y'])
    middle, end = ((start[0] + rect[2] * k // 2, start[1] + rect[3] * k // 2) for k in (1, 2))
    w, h, last[:] = m['width'], m['height'], [start]
    with armed(ctx.review):   # nothing may stop the check while the button is down
        try:
            ctx.target.pointer(*start, w, h, head=head)
            time.sleep(.1)
            ctx._press(*start, w, h, 'left', head)
            ctx._drawn_motion(start, middle, w, h, head, 8, last)
            look()
            ctx._drawn_motion(middle, end, w, h, head, 8, last)
        finally:
            ctx._release_pointer(last[0], w, h, 'left', head)
    wall['pointer'] = (m['x'] + end[0], m['y'] + end[1])


SCRIM = """import gi
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gtk
w = Gtk.Window(decorated=False, app_paintable=True, default_width=900, default_height=600)
w.set_visual(w.get_screen().get_rgba_visual())
w.connect('draw', lambda w, c: (c.set_source_rgba(0, 0, 0, .4), c.set_operator(1), c.paint())[0])
w.show_all()
Gtk.main()
"""


@contextmanager
def _dimmer(ctx):
    """Gives a function that lays something dark over the numbered picture. On Hyprland a window that opens stays behind the
    full-screen picture and ends the drag, so there the picture itself becomes see-through."""
    if 'hyprland' not in ctx.environment['desktop']:
        scope = Scope(ctx)
        try:
            yield lambda: scope.launch(['python3', '-c', SCRIM], name='scrim')
        finally:
            scope.close()
        return
    before = []

    def opacity(value, **more):
        reply = ctx.shell('hyprctl -i 0 eval ' + shlex.quote('hl.config({ decoration = { fullscreen_opacity = %s } })' % value), **more)
        if reply['stdout'].strip() != 'ok':
            ctx.blocked('Hyprland did not take the opacity: ' + reply['stdout'].strip())

    def dim():
        before.append(json.loads(ctx.shell('hyprctl -i 0 -j getoption decoration:fullscreen_opacity')['stdout'])['float'])
        opacity(.6)
    with _put_back(ctx, "Hyprland's opacity", lambda: opacity(before[0], cleanup=True) if before else None):
        yield dim


def _changes_under(ctx, live):
    """The desktop changes twice while a region is selected: with the selector open, and half way through the drag.

    Both times both monitors must show it (LIVE), or go on showing how they were at the key press; so must the saved region.
    """
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 700, 500]
    which = 'as it is now' if live else 'as it was at the key press'
    with _keys(ctx, regionSelectionMode='live' if live != ctx.other else 'screenshot_first') as wall:
        wall.set(settled=False, repaint=False, swap=False)   # the marker's own look at the screen, below, shows that it is drawn
        wall.move(1, 600, 560)
        frozen = None if live else wall['pointer']   # the drag moves it on, but a frozen picture is from before
        with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
            first = mark.value

            def change(**scene):
                # Whether the monitors show it is put.gd's part here, so _look_under asks, not the marker.
                wall.set(settled=False, **scene)
                mark.change(on_screen=False)
                time.sleep(1.5)

            def shows(when, **scene):
                _look_under(ctx, wall, {**(scene if live else {}), 'stamp': marker.stamp(mark.value if live else first)}, which, when)
            operation = _press(ctx, wall, 'region', 1)
            with _ended(ctx, operation):
                _selecting(ctx, wall, operation)
                time.sleep(2.5)   # the hint is gone
                change(repaint=True)
                shows('before the drag', repaint=True)
                ctx.expect(selectors.acquiring(_op(ctx, operation)), 'the selector was open all the time')

                def look():
                    if ctx.scrim:
                        dim()
                    if not ctx.still:
                        change(swap=True)
                    time.sleep(1)
                    shows('half way through the drag', repaint=True, swap=True)
                with _dimmer(ctx) as dim:
                    _half_way(ctx, wall, rect, 1, look)
                picture = _picture(ctx, operation, 'saved')
                mark.check(picture, None if live else first)
                scene = dict(repaint=True, swap=True, stamp=marker.stamp(mark.value)) if live else dict(stamp=marker.stamp(first))
                _same(ctx, picture, wall.expected(rect, **scene), 'the region selected ' + ('live' if live else 'on the frozen picture'), rect, at=frozen)
        wall.settle()   # and the changes did happen


def _selector(ctx, live, *spoils):
    """_changes_under. The deliberate failures: the other way of selecting, noticed on each monitor at each moment by itself; SPOILS; and an older picture."""
    ctx.other = ctx.still = ctx.scrim = False
    ctx.only = None

    def failure(name, words, only=None):
        def spoil():
            ctx.only = only
            setattr(ctx, name, True)

        def mend():
            ctx.only = None
            setattr(ctx, name, False)
        return words, spoil, mend
    _stays_in(ctx, live, 'a drag', lambda: ctx.drag_drawn((300, 300), (600, 500), 0, lambda image: True))
    moments = ('before the drag', 'half way through the drag')
    _spoilt(ctx, lambda: _changes_under(ctx, live), *(failure('other', 'undimmed, ' + when, (head, when)) for when in moments for head in (0, 1)),
            *(failure(*spoil) for spoil in spoils), _older(ctx))


@recipe('region.live-mode', needs=('two-monitors',), red=_in_turn, desktop_drawn=True, timeout=500)
@_every_break
def live_selector(ctx):
    """While a region is selected live, both monitors keep showing the desktop as it is, undimmed, and so does the picture."""
    _selector(ctx, True, ('still', 'undimmed, half way through the drag'), ('scrim', 'undimmed, half way through the drag'))


@recipe('region.screenshot-first', needs=('two-monitors',), red=_in_turn, desktop_drawn=True, timeout=500)
@_every_break
def frozen_selector(ctx):
    """With Screenshot first both monitors stand still while a region is selected, and the picture shows the frozen moment."""
    def soon():
        """The page changes within a second of the key press. A selector that froze the screen later than that would have the change."""
        m = _wall(ctx).monitors[1]
        rect, pressed = [m['x'] + 200, m['y'] + 180, 700, 500], []
        with _keys(ctx, regionSelectionMode='live' if ctx.other else 'screenshot_first') as wall:
            wall.set(settled=False, repaint=False, swap=False)
            wall.move(1, 600, 560)
            frozen = wall['pointer']   # the drag moves it on, but the picture is from before
            with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                first = mark.value

                def at_the_key(image):
                    pressed[:] = [time.monotonic()]
                    return wall.drawn(image, 1)
                operation = _started(ctx, lambda: ctx.key_drawn(wall['keys']['region'], 1, at_the_key))
                with _ended(ctx, operation):
                    mark.change(on_screen=False)
                    after = time.monotonic() - pressed[0]
                    ctx.note('the page changed %.2f seconds after the key press' % after)
                    if after > 1:
                        ctx.blocked('the page changed only %.2f seconds after the key press' % after)
                    _selecting(ctx, wall, operation)
                    _drag(ctx, wall, operation, rect, 1)
                    picture = _picture(ctx, operation, 'saved-soon')
                    # By the guest's own clock. A picture with the change in it: did the key come late, or did put.gd take that long?
                    ctx.note('put.gd began the capture %.2f seconds before the page said that it had changed, which it says up to 0.15 seconds late' % (wall.changed_at() - _began(ctx, operation)))
                    _marked(ctx, wall, mark, picture, rect, 'the region selected right after the key press', first, at=frozen)
            wall.settle()   # and the change did happen
    ctx.other = False
    _behaves(ctx, soon, marker.IS_NEW, lambda: setattr(ctx, 'other', True), lambda: setattr(ctx, 'other', False))
    _selector(ctx, False, ('other', marker.IS_NEW, ()))   # no look at the screen: the saved picture alone must show the change


@recipe(needs=('two-monitors',), checks=('two.delay-cancel',), red=_in_turn, desktop_drawn=True, timeout=300)
@_every_break
def delay_cancel(ctx):
    """A click on the countdown cancels the capture, and so does an agent's cancel: the countdown is gone at once, and there is
    no file and no History row, also after the time it would have taken."""
    with _keys(ctx, captureDelaySeconds=5, captureDelayShortcuts=True) as wall:
        def click(action, head, box):
            # The deliberate failure clicks below it.
            x, y = (box[0] + box[2]) // 2, box[3] + 40 if ctx.spoiled else (box[1] + box[3]) // 2
            ctx.click_drawn(x, y, head, lambda image: wall.pill(image, head) is not None)
            time.sleep(.15)   # Mint passes a release on up to 25 ms late: without a pause the button goes up after the pointer has left
            wall.move(head, 600, 560)   # a pointer left there would look like something on the monitor

        def cancels(action, head, cancel, late=False):
            how = 'a click on it' if cancel is by_click else "an agent's cancel"
            wall.move(head, 600, 560)
            before = _saved(ctx)
            operation = _press(ctx, wall, action, head)
            box = _pill(ctx, wall, head, 'countdown-' + action)
            pressed = time.monotonic()
            cancel(action, head, box, operation)
            if not late:
                time.sleep(max(0, pressed + 1 - time.monotonic()))
                with _proves(ctx, 'the countdown is gone a second after ' + how, 'one-second-after-' + action):
                    ctx.expect(not any(wall.pill(image, h) for h, image in enumerate(_show(ctx, 'one-second-after-' + action))),
                               'the countdown is gone a second after it was cancelled')
            time.sleep(6)   # past the end of the countdown
            _leaves_nothing(ctx, before, operation, 'cancelled', proof=True)

        def by_agent(action, head, box, operation):
            if not ctx.spoiled:
                ctx.call('operation.cancel', {'id': operation['id']})
        by_click, gone = lambda action, head, box, operation: click(action, head, box), 'the countdown is gone a second after'
        _behaves(ctx, lambda: cancels('desktop', 0, by_click), gone, lambda: None, lambda: time.sleep(6))
        _behaves(ctx, lambda: cancels('monitor', 1, by_click, late=ctx.red), 'no picture was taken', lambda: None)
        _behaves(ctx, lambda: cancels('desktop', 0, by_agent), gone, lambda: None, lambda: time.sleep(6))
        _all_caught(ctx)


LOCK = {'hyprland': 'Super+Ctrl+L', 'gnome': 'Super+L', 'kde': 'Super+L', 'budgie': 'Super+L', 'cinnamon': 'Ctrl+Alt+L'}


def _locked(ctx):
    """The desktop's own word on whether it is locked: Hyprland's, Budgie's running lock screen, Cinnamon's, or logind's.

    The lock screens of Omarchy, Budgie and Cinnamon don't tell logind.
    """
    return ctx.shell('hyprctl -i 0 locked 2>/dev/null || { pidof -q gtklock && echo yes; } || { cinnamon-screensaver-command -q 2>/dev/null | grep -q "is active" && echo yes; } || for s in $(loginctl list-sessions --no-legend | awk \'$4=="seat0"{print $1}\'); '
                     'do loginctl show-session "$s" -p LockedHint --value; done')['stdout'].strip() in ('yes', 'true')


def _type_login(ctx, letters='putgd-lab', enter=True):
    """The guest's published password and Return, on the keyboard."""
    for letter in letters:
        ctx.target.key(['minus' if letter == '-' else letter])
    if enter:
        ctx.target.key(['ret'])


def _unlock(ctx):
    """Unlock a lab guest: through logind, or where its lock screen ignores that, with the guest's published login."""
    ctx.shell('loginctl unlock-session $(loginctl list-sessions --no-legend | awk \'$4=="seat0"{print $1}\')')
    try:
        ctx.wait(lambda: not _locked(ctx), 'the guest unlocked', timeout=5)
    except DriverFailed:    # the end of the run or of the time is an answer of its own
        raise
    except RecipeFailed:
        # Shift only wakes it. Return would try an empty password, after which Budgie's takes no more keys.
        ctx.target.key(['shift'])
        time.sleep(1)
        seen = []
        with beside_the_failure(ctx, 'what the lock screen showed before the password'):
            seen.append(('before-the-password', ctx.target.capture_image(0, patience=3)))
        if _locked(ctx):    # it can have unlocked meanwhile, and then this would go into some window
            _type_login(ctx)
        try:
            ctx.wait(lambda: not _locked(ctx), 'the guest unlocked', timeout=10)
        except DriverFailed:
            raise
        except RecipeFailed:
            with beside_the_failure(ctx, 'what the lock screen showed after the password'):
                seen.append(('after-the-password', ctx.target.capture_image(0, patience=3)))
            with beside_the_failure(ctx, 'the pictures of the lock screen'):
                for label, image in seen:
                    in_turn.picture(ctx, label, image)
            ctx.blocked('the guest stayed locked')
    # Locking may also have put the displays to sleep; a key press wakes them.
    ctx.target.key(['shift'])


def _no_lock(ctx, chord):
    """The key did not lock the screen. The lab's NixOS comes without a program that could."""
    if 'nixos' in ctx.environment['desktop'] and ctx.shell('command -v hyprlock || command -v swaylock || command -v gtklock')['returncode']:
        ctx.blocked('no screen locker is set up on this machine')
    ctx.blocked('this desktop did not lock with ' + chord)


@recipe(needs=('two-monitors',), checks=('two.lock',), red=_in_turn, desktop_drawn=True, timeout=240)
@_every_break
def lock_during_countdown(ctx):
    """Locking the screen while a capture counts down ends it: no picture, no file, no History row, also after the time it had left.

    The failures: nobody locks the screen, and an agent's cancel ends the countdown instead.
    """
    chord = next((keys for name, keys in LOCK.items() if name in ctx.environment['desktop']), None)
    with _keys(ctx, captureDelaySeconds=10, captureDelayShortcuts=True) as wall:
        def look():
            wall.move(0, 600, 560)
            before = _saved(ctx)
            operation = _press(ctx, wall, 'desktop')
            over = time.monotonic() + 13   # when its 10 seconds are over, with some to spare
            _pill(ctx, wall, 0, 'countdown')
            with _put_back(ctx, 'lock screen', lambda: _unlock(ctx) if _locked(ctx) else None):
                if wall.get('instead') == 'cancel':
                    ctx.call('operation.cancel', {'id': operation['id']})
                elif not wall.get('instead'):
                    ctx.key_drawn(chord, 0, lambda image: wall.drawn(image, 0))
                    try:
                        ctx.wait(lambda: _locked(ctx), 'the screen locked', timeout=5)
                    except RecipeFailed:
                        _no_lock(ctx, chord)
                    # The session says so a moment before the lock screen is up, or the monitors are off.
                    ctx.wait(lambda: not any(wall.drawn(ctx.target.capture_image(head), head) for head in (0, 1)),
                             'neither monitor shows the desktop any more', timeout=8, interval=.3)
                    _show(ctx, 'locked')
                _leaves_nothing(ctx, before, operation, 'session_locked', proof=True)
                started = {o['id'] for o in tray._recent(ctx)}
                ctx.target.key(qcodes(KEYS['monitor']))   # the lock screen has the keyboard: a hotkey starts nothing
                time.sleep(1.5)
                ctx.expect({o['id'] for o in tray._recent(ctx)} == started, 'a hotkey does nothing while the screen is locked')
                ctx.expect(_locked(ctx), 'the screen was still locked')
            wall.settle()
            time.sleep(max(0, over - time.monotonic()))
            ctx.expect(_saved(ctx) == before, 'nothing was saved when the 10 seconds were over either')
        _spoilt(ctx, look, *((words, functools.partial(wall.update, instead=instead), functools.partial(wall.update, instead=None))
                             for words, instead in (('no picture was taken', 'nothing'), ('the capture ended as session_locked', 'cancel'))))


def _another(ctx):
    """Take another region, so the last region is no longer the one the recipe repeats."""
    wall = _wall(ctx)
    m = wall.monitors[1]
    _region(ctx, wall, [m['x'] + 320, m['y'] + 260, 413, 307], 1)


def _region(ctx, wall, rect, head):
    wall.move(head, 600, 560)
    operation = _press(ctx, wall, 'region', head)
    _selecting(ctx, wall, operation)
    _drag(ctx, wall, operation, rect, head)
    return _picture(ctx, operation, 'saved-region')


@recipe(needs=('two-monitors',), checks=('two.repeat-region',), red=_in_turn, desktop_drawn=True, timeout=300)
@_every_break
def repeat_region(ctx):
    """Repeat last region takes the same area again, wherever the pointer is, and shows the screen as it is now.

    With no region to repeat, or on another monitor layout, it takes nothing; that part has no deliberate failure of its own.
    """
    a, m = _wall(ctx).monitors
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    if ctx.call('capabilities')['source']['capture']['repeat'].get('remembered'):
        Scope(ctx).restart()   # put.gd forgets the region when it quits
    with _keys(ctx, regionSelectionMode='live') as wall:
        before = _saved(ctx)
        _leaves_nothing(ctx, before, _press(ctx, wall, 'repeat'), 'repeat_unavailable')
        _region(ctx, wall, rect, 1)

        def look():
            with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                wall.move(*AWAY)   # on the other monitor
                _marked(ctx, wall, mark, _picture(ctx, _press(ctx, wall, 'repeat'), 'repeated'), rect, 'the repeated region', proof='repeated')
        # The failures: another region is the last one, and the picture is older than the page.
        _spoilt(ctx, look, ('every pixel of the repeated region', lambda: _another(ctx), lambda: _region(ctx, wall, rect, 1)), _older(ctx))
        before = _saved(ctx)
        sizes = '%dx%d+0+0,%dx%d' % (a['width'], a['height'], m['width'], m['height'])
        # The desktop may swap the two full-screen pictures when the monitors move, so from here on
        # what a monitor shows is read from the monitor itself.
        def press():
            wall.move(*AWAY)
            return _started(ctx, lambda: ctx.key_drawn(wall['keys']['repeat'], 0, lambda image: True))
        wall.place(sizes + '+0+%d' % a['height'])
        _leaves_nothing(ctx, before, press(), 'repeat_layout_changed')
        wall.place(sizes + '+%d+%d' % (m['x'], m['y']))
        time.sleep(2)
        again = _picture(ctx, press(), 'repeated-on-the-old-layout')
        _same(ctx, again, ctx.target.capture_image(1).convert('RGBA').crop((200, 180, 613, 487)), 'the region repeated once the monitors were back')


@recipe('region.multi-display', needs=('two-monitors',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def drag_across(ctx):
    """The selector covers both monitors: a drag on either, and one from the first into the second."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        first = wall.monitors[0]
        drags = [('the region on monitor %d' % (head + 1), head, [m['x'] + 240, m['y'] + 200, 301, 203]) for head, m in enumerate(wall.monitors)]
        drags.append(('the region dragged across both monitors', 0, [first['x'] + 1000, 300, 700, 200]))

        def look():
            for name, head, rect in drags:
                with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                    wall['off'] = int(wall.get('shifted') == name)
                    _marked(ctx, wall, mark, _region(ctx, wall, rect, head), rect, name, proof='saved-region')
        _spoilt(ctx, look, *_shifts(ctx, wall, [name for name, _, _ in drags]))


@recipe('region.key-tab', needs=('two-monitors',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def tab_between(ctx):
    """Tab and Shift+Tab carry the selection to the other monitor at its size and place there."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        ways = {'the region after ' + ' and then '.join(keys): keys for keys in (('Tab',), ('Tab', 'Shift+Tab'), ('Shift+Tab',))}

        def look():
            for name, keys in ways.items():
                wall.move(0, 600, 560)
                with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                    operation = _press(ctx, wall, 'region', 0)
                    _selecting(ctx, wall, operation)
                    for key in ('Right', *(['Right'] if wall.get('shifted') == name else []), *keys, 'Return'):
                        ctx.key_drawn(key, 0, lambda image: selectors.acquiring(_op(ctx, operation)))
                        time.sleep(.3)
                    a, b = wall.monitors
                    x, y, w, h = a['width'] // 4, a['height'] // 4, a['width'] // 2, a['height'] // 2
                    to = b if len(keys) == 1 else a
                    rect = [to['x'] + min(x, to['width'] - w), to['y'] + min(y, to['height'] - h), w, h]
                    label = 'saved-' + '-'.join(keys)
                    _marked(ctx, wall, mark, _picture(ctx, operation, label), rect, name, proof=label)
        _spoilt(ctx, look, *_shifts(ctx, wall, ways))


PAGE = (255, 190, 210)     # no color of what the monitors show otherwise
CLICKS = """import gi, sys
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, Gtk
seen, label = [0], Gtk.Label(label='no click yet')
w = Gtk.Window(title='putgd clicks', decorated=False, default_width=900, default_height=600)
w.add_events(Gdk.EventMask.BUTTON_PRESS_MASK)
style = Gtk.CssProvider()
style.load_from_data(b'window { background: rgb%s; }')
w.get_style_context().add_provider(style, Gtk.STYLE_PROVIDER_PRIORITY_USER)
def pressed(w, event):
    if event.type == Gdk.EventType.BUTTON_PRESS:
        seen[0] += 1
        label.set_text('clicks noticed: %d' % seen[0])
        open(sys.argv[1], 'w').write(str(seen[0]))
w.connect('button-press-event', pressed)
w.add(label)
w.move(190, 110)
w.set_keep_above(True)
w.show_all()
Gtk.main()
""".replace('%s', str(PAGE))


@contextmanager
def _page_below(ctx):
    """A page of the lab's own on monitor 1. Gives a function that clicks there and tells whether the page noticed it. Its in_front() brings
    the page back where the desktop put another window of the lab's over it."""
    page = Scope(ctx)
    counted, opened, at = page.root + '/clicks', [], [640]

    def in_sight():
        """Whether the page is there, in the middle or, on a desktop that puts windows side by side, in one half: click() goes there from now on."""
        shown = ctx.target.capture_image(0).convert('RGB')
        for x in (640, 400, 880):
            around = shown.crop((x - 60, 360, x + 60, 480))
            like = sum(all(abs(a - b) <= 8 for a, b in zip(pixel, PAGE)) for pixel in around.getdata())
            if like >= .7 * around.width * around.height:       # the rest may be the pointer and the page's own words
                at[0] = x
                return True
        return False

    def launch():
        count_in = counted + '-%d' % (len(opened) + 1)
        opened.append((count_in, page.launch(['python3', '-c', CLICKS, count_in], name='clicks-%d' % (len(opened) + 1),
                                             environment={'GDK_BACKEND': 'x11' if ctx.profile['session'] == 'x11' else 'wayland'})))
        time.sleep(2)

    def in_front():
        """GNOME puts the picture of monitor 2 over the page on monitor 1 when the monitors move. A click there says nothing about put.gd."""
        if in_sight():
            return
        if ctx.profile['session'] != 'x11':     # there a new window could come above a selector that is left over, or end it
            page.stop(opened[-1][1])
            launch()
            if in_sight():
                return
        ctx.blocked("the lab's own page is not in front after the monitors moved")

    def count():
        return ctx.shell('cat ' + opened[-1][0] + ' 2>/dev/null || true')['stdout']

    def click():
        before = count()
        ctx.click_drawn(at[0], 420, 0, lambda image: True)
        time.sleep(1)
        return count() != before
    _wall(ctx).move(0, 600, 560)   # some desktops open a window where the pointer is
    try:
        launch()
        in_sight()
        if not click():
            ctx.blocked("the lab's own page did not notice a click before anything was selected")
        click.in_front = in_front
        yield click
    finally:
        page.close()


@recipe('event.display-changed', needs=('two-monitors',), red=_in_turn, desktop_drawn=True, timeout=300)
@_every_break
def display_changed(ctx):
    """Moving a monitor while a region is being selected ends the selection: the selector is gone and nothing is left behind."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        with _page_below(ctx) as click:
            a, b = wall.monitors
            moved = '%dx%d+0+0,%dx%d+0+%d' % (a['width'], a['height'], b['width'], b['height'], a['height'])
            before = _saved(ctx)

            def select():
                wall.move(0, 600, 560)
                operation = _started(ctx, lambda: ctx.key_drawn(wall['keys']['region'], 0, lambda image: True))
                _selecting(ctx, wall, operation)
                time.sleep(1)
                wall['open'] = operation
                return operation

            def ends():
                operation = select()
                if wall.get('instead') == 'Escape':
                    ctx.key_drawn('Escape', 0, lambda image: selectors.acquiring(_op(ctx, operation)))
                elif not wall.get('instead'):
                    wall.place(moved)
                time.sleep(3)
                state = _op(ctx, operation)
                if state['state'] not in tray.TERMINAL:
                    ctx.call('operation.cancel', {'id': operation['id']})
                    ctx.expect(False, 'the selection ended when the monitor moved, not ' + state['state'])
                _leaves_nothing(ctx, before, operation, 'display_changed', proof=True)

            def gone():
                _show(ctx, 'after-the-change')
                ctx.target.key(['ret'])   # a selector that is still there, seen or not, would take a whole monitor
                time.sleep(3)
                with _proves(ctx, 'Return takes no picture: the selector is gone', 'after-the-change'):
                    ctx.expect(_saved(ctx) == before, 'Return takes no picture: the selector is gone')

            def lets_go():
                """A selector that stays without the keyboard is invisible while selecting live, but it still takes the clicks."""
                noticed = click()
                _show(ctx, 'clicked-below')
                with _proves(ctx, 'a click reaches the page below: no selector is left over it', 'clicked-below'):
                    ctx.expect(noticed, 'a click reaches the page below: no selector is left over it')
            # The failures: the monitor stays, something else ends the selection, and a selector is still there: for the pointer, and for the keyboard.
            for words, instead in (('the selection ended when the monitor moved', 'nothing'), ('the capture ended as display_changed', 'Escape'))[:2 if ctx.red else 1]:
                _behaves(ctx, ends, words, lambda: wall.update(instead=instead), lambda: wall.update(instead=None))

            def away():
                if _op(ctx, wall['open'])['state'] not in tray.TERMINAL:   # the click may have ended that selection
                    ctx.call('operation.cancel', {'id': wall['open']['id']})
            click.in_front()
            _behaves(ctx, lets_go, 'a click reaches the page below', select, away)
            _behaves(ctx, gone, 'Return takes no picture', select)
        _all_caught(ctx)


@recipe('region.key-enter', needs=('two-monitors',), red=_in_turn, desktop_drawn=True, timeout=240)
@_every_break
def enter_whole_monitor(ctx):
    """Enter takes the selection, or without one the whole monitor the pointer is on."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        def whole():
            for head in (0, 1):
                _broken_from(ctx, head)
                wall.move(head, 600, 560)
                with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                    operation = _press(ctx, wall, 'region', head)
                    _selecting(ctx, wall, operation)
                    _show(ctx, 'selecting-on-monitor-%d' % (head + 1))
                    ctx.key_drawn('Return', head, lambda image: selectors.acquiring(_op(ctx, operation)))
                    _marked(ctx, wall, mark, _picture(ctx, operation, 'saved-monitor-%d' % (head + 1)), _rect(wall.monitors[head]),
                            'the whole of monitor %d, where the pointer is' % (head + 1), proof='saved-monitor-%d' % (head + 1))

        def selection():
            m = wall.monitors[0]
            wall.move(0, 600, 560)
            with marker.fresh(ctx, marker.wall(ctx, wall)) as mark:
                operation = _press(ctx, wall, 'region')
                _selecting(ctx, wall, operation)
                for key in ('Right', *wall.get('extra', ()), 'Return'):   # an arrow key starts with the middle of the monitor
                    ctx.key_drawn(key, 0, lambda image: selectors.acquiring(_op(ctx, operation)))
                    time.sleep(.3)
                rect = [m['x'] + m['width'] // 4, m['y'] + m['height'] // 4, m['width'] // 2, m['height'] // 2]
                _marked(ctx, wall, mark, _picture(ctx, operation, 'saved-selection'), rect, 'the selection taken with Enter', proof='saved-selection')
        for failure in _each_monitor(ctx, wall, 'every pixel of the whole of monitor %d')[:None if ctx.red else 1]:
            _behaves(ctx, whole, *failure)
        _behaves(ctx, selection, 'every pixel of the selection taken with Enter', lambda: wall.update(extra=('Right',)), lambda: wall.update(extra=()))
        if ctx.red:
            _behaves(ctx, selection, *_older(ctx))
        _stays_in(ctx, True, 'Return', lambda: ctx.target.key(['ret']))
        _all_caught(ctx)


def _still(one, two, box, cursor=False):
    """Nothing moves between the two pictures. Where the menu's BOX is known, a line of small things away from it may:
    the clock on the controls of a recording never stands still. With CURSOR a text cursor may blink: one line, at most three pixels wide."""
    _, ImageChops, _ = image_modules()
    moved = ImageChops.difference(one.convert('RGB'), two.convert('RGB')).getbbox()
    if cursor and moved and moved[2] - moved[0] <= 3 and moved[3] - moved[1] <= 40:
        return True
    if not moved or not box:
        return not moved
    beside = moved[2] < box[0] - 16 or moved[0] > box[2] + 16 or moved[3] < box[1] - 16 or moved[1] > box[3] + 16
    return beside and moved[3] - moved[1] <= 30


def _no_outlines(page, across=40, down=20):
    """PAGE, dark words on white, without its straight lines of at least ACROSS or DOWN pixels: the outline of the lit row, the menu's edge."""
    _, ImageChops, _ = image_modules()
    lines = None
    for length, step in ((across, lambda n: (n, 0)), (down, lambda n: (0, n))):
        whole, grown = page.point(lambda v: 0 if v < 200 else 255), 1
        while grown < length:       # what stays dark is dark for LENGTH pixels on
            by = min(grown, length - grown)
            whole, grown = ImageChops.lighter(whole, ImageChops.offset(whole, *(-v for v in step(by)))), grown + by
        grown = 1
        while grown < length:       # and back to its full length
            by = min(grown, length - grown)
            whole, grown = ImageChops.darker(whole, ImageChops.offset(whole, *step(by))), grown + by
        lines = whole if lines is None else ImageChops.darker(lines, whole)
    return ImageChops.lighter(page, ImageChops.invert(lines))


class Menu:
    """A popup driven as a person does: by the words drawn on it. The same way for the tray and the window."""

    bare = None     # the monitor before the menu came up at all, known once a row of it has been pressed

    def __init__(self, ctx, head=0, layout=4):
        self.ctx, self.head, self.layout, self.before = ctx, head, layout, ctx.target.capture_image(head)
        self.row = None   # the height of the row pressed last
        self.told = False   # True: Waybar's menu, whose rows are known to screen readers by their place
        self.moving = ''     # what kept the menu from being read, in words
        self.alone = False   # True: what moves outside the menu's box, such as a picture that is recorded, isn't waited for and isn't read
        self.cursor = False     # True: a field for text is open, and its cursor blinks

    def _now(self):
        return self.ctx.target.capture_image(self.head)

    def _lines(self, gap=24, outlines=True):
        """The popup's text, read once it has stopped changing. Everything that changed since BEFORE is the popup;
        without a BEFORE it is all the monitor shows. Words further apart than GAP are two lines. OUTLINES False takes the lines around rows away.

        Omarchy puts a submenu in its menu's place. Where it is smaller, the page behind shows again, and that has changed too: the block
        pattern of the test's page was read, and "5 seconds" was not (monitors.tray_delay, 2026-12-23). Such a submenu is read as a menu that
        has just come up: what isn't as in BARE."""
        if self.told:
            return self._rows_told()
        ctx, (Image, ImageChops, _) = self.ctx, image_modules()
        from PIL import ImageFilter
        def settled():
            one = self._now()
            time.sleep(.3)
            two = self._now()
            differs = lambda other: ImageChops.difference(two.convert('RGB'), other.convert('RGB')).convert('L').point(lambda v: 255 if v > 12 else 0)
            changed = None if self.before is None else differs(self.before)
            if changed is not None and self.bare is not None:
                popups = differs(self.bare)
                gone = ImageChops.subtract(changed, popups).getbbox()       # changed, and as it was before any menu came up
                if gone and gone[2] - gone[0] >= 60 and gone[3] - gone[1] >= 40:
                    # The submenu alone: whatever is less than 40 pixels wide or high, such as the pointer or a lit icon in the bar, is no menu.
                    solid = popups.reduce(8).point(lambda v: 255 if v else 0).filter(ImageFilter.MinFilter(5)).filter(ImageFilter.MaxFilter(5))
                    solid = solid.resize((solid.width * 8, solid.height * 8), Image.NEAREST).crop((0, 0, *two.size))
                    changed = ImageChops.darker(popups, solid)
            place = self.box() if hasattr(self, 'box') else None
            if self.alone and not place:
                return None
            same = _still(one.crop(place), two.crop(place), None) if self.alone else _still(one, two, place, self.cursor)
            if self.alone and changed is not None:
                menu = Image.new('L', two.size)
                menu.paste(changed.crop(place), place[:2])
                changed = menu
            box = (0, 0, *two.size) if changed is None else changed.getbbox()
            self.moving = '; nothing as high as a menu is new, only %s' % (box,) if same else '; something still moved at %s' % (
                ImageChops.difference(one.convert('RGB'), two.convert('RGB')).getbbox(),)
            return (two, changed, box) if same and box and box[3] - box[1] > 30 else None
        image, changed, box = ctx.wait(settled, 'the menu is drawn', timeout=8)
        self.moving = ''
        page = image.convert('RGB')
        if changed is not None:
            # A row of the menu that was there before, at the same height, would be read as one line with the new row.
            near = changed.reduce(8).point(lambda v: 255 if v else 0).filter(ImageFilter.MaxFilter(5))
            near = near.resize((near.width * 8, near.height * 8), Image.NEAREST).crop((0, 0, *image.size))
            colours = page.crop(box).getcolors(1 << 24)
            page = Image.composite(page, Image.new('RGB', image.size, max(colours)[1]), near)
        # Only what differs from its surroundings: tesseract skips the rows of a submenu on a darker ground.
        page = page.crop(box).convert('L')
        page = ImageChops.difference(page, page.filter(ImageFilter.MedianFilter(21))).point(lambda v: max(0, 255 - 2 * v))
        lines = tray._ocr(ctx, page if outlines else _no_outlines(page), self.layout, gap)   # a submenu's row and the menu's row beside it are two
        for line in lines:
            line['rect'][0] += box[0]
            line['rect'][1] += box[1]
        return image, lines

    def _rows_told(self):
        """The rows of Waybar's open menu and submenu, each read off the screen by itself once nothing moves there any more.

        Read as a whole, a submenu had the test page's black blocks right beside its first letters: "Capture monitor" was read as
        "“apture monitor", and two checks failed though the menu was right (NixOS in a VM, 2026-12-23)."""
        ctx, second = self.ctx, _wall(self.ctx).monitors[self.head] if self.head else None      # a check with one monitor has no wall

        def settled():
            rects = [list(node['rect']) for node in tray._old_rows(ctx) + tray._old_rows(ctx, submenu=True)]
            if not rects:
                return None
            if second and max(x + w for x, y, w, h in rects) > second['width']:     # counted from the desktop's corner, not the monitor's
                rects = [[x - second['x'], y - second['y'], w, h] for x, y, w, h in rects]
            box = min(r[0] for r in rects), min(r[1] for r in rects), max(r[0] + r[2] for r in rects), max(r[1] + r[3] for r in rects)
            one = ctx.target.capture_image(self.head)
            time.sleep(.3)
            two = ctx.target.capture_image(self.head)
            return (two, rects) if _still(one.crop(box), two.crop(box), None) else None
        image, rects = ctx.wait(settled, 'the menu is drawn', timeout=8)
        lines = []
        for rect in rects:
            read = tray._row_words(ctx, image, rect)
            if read:
                x, y = min(r['rect'][0] for r in read), min(r['rect'][1] for r in read)
                right, bottom = max(r['rect'][0] + r['rect'][2] for r in read), max(r['rect'][1] + r['rect'][3] for r in read)
                lines.append({'text': ' '.join(r['text'] for r in read), 'rect': [rect[0] - 6 + x, rect[1] - 8 + y, right - x, bottom - y]})
        return image, lines

    def find(self, label):
        """(capture, line) of the one row that reads LABEL."""
        ctx, read, looks = self.ctx, [], []
        def look():
            # Every second look is without the outlines: Plasma's around the lit row cost the reader its word, "None" (Aurora, 2026-12-23).
            looks.append(len(looks))
            image, lines = self._lines(outlines=len(looks) % 2 == 1)
            wanted = ''.join(label.lower().split())
            read[:] = [line['text'] for line in lines]
            texts = [''.join(line['text'].lower().split()) for line in lines]
            # "Capture region" is a row of its own beside "Capture region & edit".
            found = [line for line, text in zip(lines, texts) if text == wanted] or [line for line, text in zip(lines, texts) if wanted in text]
            if not found and ctx.environment['desktop'].startswith('omarchy'):
                # The zero of Omarchy's font has a bar in it, and the reader takes it for an 8 at any size: "18 seconds". The 5 of
                # "5 seconds" was read as an S (both 2026-12-23). Nothing else passes, and what the row does is still asked of put.gd.
                found = [line for line, text in zip(lines, texts) if len(text) == len(wanted) and all(a == b or (a, b) in (('0', '8'), ('5', 's')) for a, b in zip(wanted, text))]
            return (image, found[0]) if len(found) == 1 else None
        try:
            return ctx.wait(look, 'the menu shows "%s"' % label, timeout=10)
        except RecipeFailed:
            _save(ctx, 'menu-without-row', ctx.target.capture_image(self.head))
            raise RecipeFailed('the menu shows "%s" once; it reads: %s%s' % (label, ' | '.join(read), self.moving))

    def pressed(self, line, image):
        """The row LINE is about to be pressed, and IMAGE is what the monitor shows until then."""
        x, y, w, h = line['rect']
        self.bare = self.bare or self.before
        self.row, self.column, self.before = y + h // 2, x + w // 2, image

    def _beside(self, before, row):
        """Whether something as big as a submenu has come up since BEFORE. The row itself, [x, y, w, h], is lit now."""
        x, y, w, h = row
        now = self.ctx.target.capture_image(self.head)
        return any(x1 - x0 >= 60 and y1 - y0 >= 40 for x0, y0, x1, y1 in tray_pixels.changed(before, now, (0, max(0, y - 8), now.width, y + h + 8)))

    def press(self, label, evidence=None, opens=False):
        """Click the row that reads LABEL. OPENS: resting on the row opens its submenu, and then it isn't clicked: GTK closes a submenu
        on a click that comes more than a second after it opened, and over the lab's connection to a real Mint it does (2026-12-23)."""
        ctx = self.ctx
        _, ImageChops, _ = image_modules()
        # GNOME scrolls an opened submenu when the menu is taller than the monitor, and remembers how far.
        wheels = ['wheel-down', 'wheel-up'] if self.row is not None and 'gnome' in ctx.environment['desktop'] else []
        while True:
            try:
                image, line = self.find(label)
                break
            except RecipeFailed:
                if not wheels:
                    raise
            wheel, size = wheels.pop(0), ctx.target.capture_image(self.head).size
            for down in (True, False) * 4:
                ctx.target.pointer(self.column, self.row + 30, *size, down=down, button=wheel, head=self.head)
        if self.row is not None:
            # Along the row into its submenu, then down: the straight way crosses other rows, which close it.
            x, _, w, _ = line['rect']
            ctx.target.pointer(min(image.width - 1, x + w + 6), self.row, image.width, image.height, head=self.head)
            image, line = self.find(label)   # the row may be lit now
        if evidence:
            _save(ctx, evidence, image)
        x, y, w, h = line['rect']
        box = (x, y, x + w, y + h)
        # A hand glides onto the row. Qt may ignore a click right after a jump into a submenu that just opened.
        # Debian's Plasma opens a wide submenu under the resting pointer, with a row right there. Until the pointer has gone further than
        # 10 px or has moved more than 6 times since then, Qt takes a click for the one that opened the menu, and closes it (#3386).
        glide = range(28, -1, -4) if self.row is not None and tray._plasma(ctx) else (18, 12, 6, 0)
        self.pressed(line, image)
        for step in glide:
            ctx.target.pointer(min(image.width - 1, self.column + step), self.row, image.width, image.height, head=self.head)
            time.sleep(.08)
        time.sleep(.3)
        for _ in range(4 if opens else 0):
            if self._beside(self.before, line['rect']):
                ctx.note('resting on the row opened its submenu: ' + label)
                return
            time.sleep(.3)
        image = ctx.target.capture_image(self.head)   # with the row lit
        ctx.click_drawn(x + w // 2, y + h // 2, self.head, lambda now: ImageChops.difference(
            now.convert('RGB').crop(box), image.convert('RGB').crop(box)).getbbox() is None)
        time.sleep(.3)   # Plasma may take a click that moves on at once for one on the row it moves to
        # Rest beside the words, where the pointer can't cover the row that is read next.
        ctx.target.pointer(max(1, x - 24), y + h // 2, image.width, image.height, head=self.head)


def _menu_asked(ctx):
    """How often the desktop has asked put.gd for its tray menu, or None. It tells a click that was lost from a menu that was not drawn."""
    menu = (ctx.call('ui.snapshot').get('diagnostics') or {}).get('trayMenu')
    return tray._asked(menu) if isinstance(menu, dict) else None


def _come_over(ctx, head):
    """Bring the pointer to the middle of monitor HEAD, before it goes to a place near an edge there.

    Plasma 6.3 to 6.5 hold the pointer at an edge between two monitors, also when it jumps, for 100 px, and for 2000 px near a corner.
    On Debian's (2026-12-23) the tray icon is 2 px below monitor 2's bottom edge: the pointer stayed in that corner and no menu came,
    eight times of eight. On the way to put.gd's window on monitor 2 it stopped 199 px short, and the click opened another menu.
    """
    ctx.click_drawn(*(side // 2 for side in ctx.target.capture_image(head).size), head, lambda image: True, button=None)
    time.sleep(.1)


def _menu_away(ctx, keys=1):
    """Close the tray's menu. KEYS: an open submenu takes the first Escape for itself.

    Omarchy's menu takes no Escape at all: it stayed open, and the next right-click on the icon brought no new one
    (monitors.tray_delay, 2026-12-23). A click beside it closes it.
    """
    for _ in range(keys):
        ctx.target.key(['esc'])
    if (tray._profile(ctx).get('pixels') or {}).get('reveal') == 'omarchy-pin':
        tray._click_beside(ctx)


@contextmanager
def _tray(ctx, head=0):
    """put.gd's tray menu, opened with a real right-click on its icon, which is on monitor HEAD."""
    pixels = tray._profile(ctx).get('pixels')
    if not pixels:
        menu = Menu(ctx, head)
        tray._icon_input(ctx, 'right')
        yield menu
        return
    def idle():
        # The icon shows how the last capture went for a moment before it is itself again.
        rows = [ctx.tray(pixels=True), time.sleep(1), ctx.tray(pixels=True)]
        one, two = ([p['sha256'] for p in row[0].get('icon_pixmaps', [])] if len(row) == 1 else None for row in (rows[0], rows[2]))
        return one and one == two and not rows[2][0].get('tooltip', {}).get('title', '').startswith(tray.TRAY_TITLES)
    ctx.wait(idle, 'the tray icon is idle', timeout=30)
    glyphs, item = tray._published_glyphs(ctx)
    with tray._tray_shown(ctx, item):
        found, panel, _ = tray._pixel_icon(ctx, glyphs, head)
        x, y, w, h = found['rect']
        _come_over(ctx, head)
        menu, asked = Menu(ctx, head), _menu_asked(ctx)
        menu.told = bool(tray._profile(ctx).get('menu', {}).get('names_can_be_old'))
        # It rests on the icon before the button is pressed, as a person does it.
        ctx.click_drawn(x + w / 2, y + h / 2, head, lambda image: tray._same_icon(image, panel, glyphs, found['rect']), button=None)
        time.sleep(.25)     # before its tooltip comes up
        ctx.click_drawn(x + w / 2, y + h / 2, head, lambda image: True, button='right')
        try:
            yield menu
        except BaseException as error:
            try:
                if isinstance(error, RecipeFailed) and not isinstance(error, Stopped) and asked is not None:
                    with beside_the_failure(ctx, 'how often the desktop asked put.gd for its menu'):
                        ctx.note('since the right-click on the icon the desktop asked put.gd %s times for its menu' % ((_menu_asked(ctx) or 0) - asked))
            finally:
                with beside_the_failure(ctx, 'whether the menu closed'):
                    _menu_away(ctx, keys=2)     # an open menu would cover the icon for the next recipe
            raise


def _capture_button(ctx):
    """The window's Capture region button, on monitor 1: (its accessible node, x and y of its arrow)."""
    _, node, (x, y) = history._window_node(ctx, 'history', {'name': 'Capture region'})
    return node, x + node['rect'][2] / 2 - 9, y


# The desktop's own key that takes the active window to the monitor on the right. Omarchy's Super+Shift+Right swaps two windows instead.
TO_MONITOR_2 = {**dict.fromkeys(('gnome', 'kde', 'cinnamon'), 'Super+Shift+Right'), 'omarchy': 'Super+Shift+Ctrl+Right'}


def _empty_header(image, words):
    """The middle of the widest empty stretch of the window's header left of WORDS, [x, y, w, h] on its Capture region button."""
    right, y = words[0], words[1] + words[3] // 2
    band = image.convert('RGB').crop((0, y - 10, right, y + 10))
    columns = [band.crop((x, 0, x + 1, band.height)).getcolors(1) for x in range(right)]     # None: more than one colour
    runs, start = [(0, 0)], 0
    for x in range(1, right + 1):
        if x == right or columns[x] != columns[start]:
            if columns[start]:
                runs.append((x - start, start))
            start = x
    wide, left = max(runs)
    return (left + wide // 2, y) if wide >= 24 else None


def _drag_to_monitor_2(ctx):
    """Take put.gd's window by its header and drop it at the same place on monitor 2.

    Budgie has a key for that, Super+Shift+Right, but up to 10.10.3 its labwc has nothing to do for it: the window stayed on
    monitor 1 (2026-12-23). A window that is on monitor 2 already stays there; whoever looks for it there next finds out.
    """
    window = Menu(ctx, 0, layout=11)
    window.before = None
    for _ in range(3):
        image, lines = window._lines()
        there = [line['rect'] for line in lines if 'captureregion' in ''.join(line['text'].lower().split())]
        if len(there) == 1:
            break
    else:
        ctx.note("put.gd's window was not seen on monitor 1, so it was not dragged")
        return
    start = _empty_header(image, there[0])
    if not start:
        ctx.blocked("no empty part of the window's header is there to drag it by")
    one, two = _wall(ctx).monitors
    ctx.drag_drawn(start, (start[0] + two['x'] - one['x'], start[1] + two['y'] - one['y']), 0, lambda now: True)


def _send_to_monitor_2(ctx):
    """Take put.gd's window to monitor 2 with Hyprland's own command: the settings of the lab's NixOS guest have no key for that.

    Hyprland says "ok" to some commands that it doesn't take, so where the window is afterwards is what counts."""
    clients = lambda: json.loads(ctx.shell('hyprctl -i 0 -j clients')['stdout'])
    pid = ctx.geometry('history')['pid']
    left, found = _wall(ctx).monitors[1]['x'], [w for w in clients() if w['pid'] == pid]
    window = [w['address'] for w in found]
    if len(window) != 1:
        ctx.blocked("Hyprland knows %d windows of put.gd's, so none was sent to monitor 2" % len(window))
    if found[0]['at'][0] >= left:
        return      # "+1" would take it back to monitor 1
    reply = ctx.shell('hyprctl -i 0 dispatch ' + shlex.quote('hl.dsp.window.move({ monitor = "+1", follow = true, window = "address:%s" })' % window[0]))
    try:
        ctx.wait(lambda: [w['at'][0] >= left for w in clients() if w['address'] == window[0]] == [True], "put.gd's window is on monitor 2", timeout=5)
    except DriverFailed:    # covered input or the time limit is an answer of its own
        raise
    except RecipeFailed:
        ctx.blocked("Hyprland did not take put.gd's window to monitor 2: " + reply['stdout'].strip()[-200:])


@contextmanager
def _window_menu(ctx, how='right-click', head=0):
    """The menu of the window's Capture region button, opened by a person: right-click, its arrow or Alt+Down.

    HEAD 1 is for the right-click: the window is taken to monitor 2 with the desktop's own key, or with the mouse on Budgie.
    """
    _use_monitor_1(ctx)
    window = Menu(ctx, head, layout=11)
    window.before = None
    ctx.view('ui.show', {'view': 'history'})
    ctx.opened_window = ctx.recipe
    time.sleep(1)
    if head:
        key = next((key for name, key in TO_MONITOR_2.items() if name in ctx.environment['desktop']), None)
        if 'budgie' in ctx.environment['desktop']:
            _drag_to_monitor_2(ctx)
        elif key:
            ctx.target.key(qcodes(key))
        elif 'hyprland' in ctx.environment['desktop']:
            _send_to_monitor_2(ctx)
        else:
            ctx.blocked('no key is known here that takes a window to the other monitor')
        time.sleep(1.5)
        _show(ctx, 'window-on-monitor-2')
    page = _wall(ctx).get('page')
    if page and page.shown and not marker.read(ctx.target.capture_image(page.heads[0])):
        page = None   # GNOME opens the window maximised: no block is to be seen, and a page that is covered completely is not drawn again
    with marker.plain(ctx, page):
        _, line = window.find('Capture region')
        if how == 'Alt+Down':
            window.press('History')   # the tab of the page that is shown: the window has the keyboard now
    x, y, w, h = line['rect']
    if how == 'right-click':
        if head:
            _come_over(ctx, head)
        menu = Menu(ctx, head)
        ctx.click_drawn(x + w // 2, y + h // 2, head, lambda now: True, button='right')
    elif how == 'arrow':
        _, x, y = _capture_button(ctx)
        menu = Menu(ctx)
        ctx.click_drawn(x, y, 0, lambda now: True)
    else:
        query = {'owned': True, 'visible': True, 'showing': True, 'name': 'Capture region', 'states': {'focused': True},
                 'pid': ctx.geometry('history')['pid']}
        for _ in range(25):
            if ctx.accessible(query):
                break
            ctx.key_drawn('Tab', 0, lambda now: True)
            time.sleep(.2)
        else:
            ctx.expect(False, 'Tab reaches the Capture region button')
        menu = Menu(ctx)
        ctx.key_drawn('Alt+Down', 0, lambda now: True)
    yield menu


FLOATS = 12     # pixels between a floating panel of Plasma and the edge, and a few more


def _differs(picture, screen, plasma=False):
    """(the share of PICTURE that is not as SCREEN, what of Plasma's panel was let pass, in words, or '').

    Plasma's panel is darker while a window touches it, and gets lighter for a moment after put.gd's has gone. A floating panel also
    glides a few pixels back to its place then. So where all that differs is one strip along the top or bottom edge, a small change of
    shade there doesn't count, nor that the whole strip stands a little higher or lower; what is on the panel does."""
    _, ImageChops, _ = image_modules()
    share = lambda one, two, level: ImageChops.difference(one, two).convert('L').point(
        lambda v: 255 if v > level else 0).histogram()[255] / (screen.width * screen.height)
    whole, box = share(picture, screen, 8), ImageChops.difference(picture, screen).convert('L').point(lambda v: 255 if v > 8 else 0).getbbox()
    if not plasma or whole < .005 or box[3] - box[1] > screen.height // 10 or box[1] > FLOATS and box[3] < screen.height - FLOATS:
        return whole, ''
    shade = share(picture, screen, 24)
    if shade < .005:
        return shade, 'the shade'
    strip = lambda image, up=0: image.crop((0, box[1] - up, image.width, box[3] - up))
    moved = min(share(strip(picture), strip(screen, up), 24) for up in range(-FLOATS, FLOATS + 1) if up <= box[1] and box[3] - up <= screen.height)
    return (moved, 'the place') if moved < .005 else (shade, 'the shade')


BORDER = 4      # pixels: Hyprland's border around a window is 1 to 3 wide on the lab's desktops
INACTIVE = 56, 148      # what each channel of its inactive border, #595959aa, can be over any wallpaper: 59 to 144


def _border_since(picture, screen):
    """PICTURE with the border that SCREEN draws around its active window, or None when more than such a border differs around it.

    Hyprland gives a window its active border back only some time after the tray menu has closed. A border is a frame a few pixels wide,
    of one colour on the SCREEN, where the PICTURE has the inactive border's grey: everything inside it and outside it still has to be the same."""
    Image, ImageChops, _ = image_modules()
    changed = ImageChops.difference(picture, screen).convert('L').point(lambda v: 255 if v > 8 else 0)
    colours = Image.composite(screen, Image.new('RGB', screen.size, 'black'), changed).getcolors(screen.width * screen.height)
    count, colour = max((found for found in colours if found[1] != (0, 0, 0)), default=(0, None))
    if not count:
        return None
    is_it = ImageChops.difference(screen, Image.new('RGB', screen.size, colour)).convert('L').point(lambda v: 255 if v == 0 else 0)
    frame = ImageChops.darker(changed, is_it)
    left, top, right, bottom = frame.getbbox()
    if min(right - left, bottom - top) <= 4 * BORDER:
        return None
    ring = frame.copy()
    ring.paste(0, (left + BORDER, top + BORDER, right - BORDER, bottom - BORDER))
    many = lambda mask: mask.histogram()[255]
    # Most of all that differs is this frame, and the PICTURE has the inactive border's grey there, which the wallpaper shines through.
    grey = [band.point(lambda v: 255 if INACTIVE[0] <= v <= INACTIVE[1] else 0) for band in picture.split()]
    before = ImageChops.darker(ring, ImageChops.darker(grey[0], ImageChops.darker(grey[1], grey[2])))
    if many(ring) < .9 * many(changed) or many(before) < .9 * many(ring):
        return None
    # All four sides are there along their length, and the SCREEN has another colour just inside them: it draws a border, not a plain area.
    for side in ((left, top, right, top + BORDER), (left, bottom - BORDER, right, bottom), (left, top, left + BORDER, bottom), (right - BORDER, top, right, bottom)):
        part = ring.crop(side)
        flat = (part.width, 1) if part.width > part.height else (1, part.height)
        if many(part.reduce((part.width // flat[0], part.height // flat[1])).point(lambda v: 255 if v else 0)) < .8 * max(flat):
            return None
    inside = ((left + BORDER, top + BORDER, right - BORDER, top + BORDER + 1), (left + BORDER, bottom - BORDER - 1, right - BORDER, bottom - BORDER),
              (left + BORDER, top + BORDER, left + BORDER + 1, bottom - BORDER), (right - BORDER - 1, top + BORDER, right - BORDER, bottom - BORDER))
    if any(many(is_it.crop(line)) > .2 * max(line[2] - line[0], line[3] - line[1]) for line in inside):
        return None
    return Image.composite(screen, picture, ring)


def _shown_monitor(ctx, picture, head, what, where, proof):
    """PICTURE is monitor HEAD as its own display shows it, but for a clock that may tick. WHERE: the menu; PROOF: PICTURE's label or None, as in _same."""
    screen = ctx.target.capture_image(head).convert('RGB')
    with _proves(ctx, '%s is what monitor %d shows, from %s' % (what, head + 1, where), proof):
        ctx.expect(picture.size == screen.size, '%s is %dx%d; saved %dx%d' % (what, *screen.size, *picture.size))
        share, shade = _differs(picture.convert('RGB'), screen, 'kde' in ctx.environment['desktop'])
        if share >= .005 and where == 'the tray menu' and 'hyprland' in ctx.environment['desktop'] and (
                now := _border_since(picture.convert('RGB'), screen)):
            share, _ = _differs(now, screen)
            ctx.note('the border of the active window had another colour when the picture was taken; %.1f%% differs beside it' % (100 * share))
        if shade:
            ctx.note("only %s of Plasma's panel differs, as put.gd's window had just gone" % shade)
        if share >= .005:
            _save(ctx, 'expected-screen', screen)
        ctx.expect(share < .005, '%s is what monitor %d shows; %.1f%% of it differs' % (what, head + 1, 100 * share))


def _use_monitor_1(ctx):
    """Point at monitor 1, where the desktop then opens the next window."""
    wall = _wall(ctx)
    wall.move(0, 600, 560)
    time.sleep(.5)
    if 'kde' in ctx.environment['desktop']:
        # Plasma opens it beside the active window instead, so click the empty desktop there.
        ctx.click_drawn(600, 560, 0, lambda image: True)
        time.sleep(.5)


def _hotkeys_page(ctx):
    """Settings > Hotkeys on monitor 1, and what reads it."""
    _use_monitor_1(ctx)
    ctx.view('ui.show', {'view': 'settings'})
    time.sleep(1)
    window = Menu(ctx, layout=11)
    window.before = None
    window.press('Hotkeys')
    return window


def _hotkey_rows(ctx):
    """Settings lists both captures under Hotkeys, without a key until the user sets one."""
    window = _hotkeys_page(ctx)
    def listed():
        image, lines = window._lines()
        unset = [y + h / 2 for x, y, w, h in (line['rect'] for line in lines if 'not set' in line['text'].lower())]
        rows = [line for line in lines if line['text'].lower().startswith(('capture monitor', 'repeat last region'))]
        return image if len(rows) == 2 and all(any(abs(y - r['rect'][1] - r['rect'][3] / 2) < 14 for y in unset) for r in rows) else None
    try:
        _save(ctx, 'hotkeys', ctx.wait(listed, 'both captures have a row under Hotkeys that says "Not set"', timeout=15))
    except RecipeFailed:
        _save(ctx, 'hotkeys', ctx.target.capture_image(0))
        raise


def _waited(ctx, operation):
    """Seconds from the start of a finished capture until its file was written, by the guest's clock."""
    done = _op(ctx, operation)
    written = float(ctx.shell('stat -c %.3Y ' + shlex.quote(done['items'][0]['local']['path']))['stdout'])
    return written - _began(ctx, done)


def _began(ctx, operation):
    """When put.gd began this capture, by the guest's clock."""
    return datetime.fromisoformat(_op(ctx, operation)['created'].replace('Z', '+00:00')).timestamp()


def _submenu(ctx, menu, label, evidence=None):
    """Open the submenu of the tray menu's row LABEL.

    Mint opens it for a pointer that rests on the row, and a click closes it again once it has been open for a second. So there is no click there.
    Nor on Plasma: Debian's opens a wide submenu right over its row the first time, and a click there takes a row of the submenu.
    Nor on Waybar: resting had opened the submenu, the click closed it, and "Capture monitor" was gone (NixOS in a VM, 2026-12-23).
    """
    if 'cinnamon' not in ctx.environment['desktop']:
        menu.press(label, evidence, opens=tray._plasma(ctx) or menu.told)
        return
    _, ImageChops, _ = image_modules()
    image, line = menu.find(label)
    if evidence:
        _save(ctx, evidence, image)
    x, y, w, h = line['rect']
    menu.pressed(line, image)
    def rest():
        for step in (12, 0):
            ctx.target.pointer(menu.column + step, menu.row, image.width, image.height, head=menu.head)
    rest()

    def drawn():
        now = ImageChops.difference(ctx.target.capture_image(menu.head).convert('RGB'), image.convert('RGB')).convert('L').point(lambda v: 255 if v > 12 else 0)
        now.paste(0, (0, max(0, y - 10), now.width, y + h + 10))   # the row itself, lit
        return now.histogram()[255] > 4000
    words, since = 'the submenu of "%s" opens' % label, time.monotonic()
    while not drawn() and time.monotonic() < since + 6:
        time.sleep(.1)
        if time.monotonic() > since + 2:      # a menu that was still opening may miss the pointer: off the row and back, as a hand does
            ctx.target.pointer(menu.column, max(1, menu.row - 2 * h), image.width, image.height, head=menu.head)
            time.sleep(.3)
            rest()
            time.sleep(1)
    if not drawn():
        _save(ctx, 'menu-without-submenu', ctx.target.capture_image(menu.head))
    ctx.wait(drawn, words, timeout=1, interval=.1)


def _from(ctx, opened, label, evidence=None, **how):
    """Start the capture called LABEL from the tray's or the window's menu."""
    with opened(ctx, **how) as menu:
        if opened is _tray:
            _submenu(ctx, menu, 'Other captures')
        return _started(ctx, lambda: menu.press(label, evidence))


def _repeat_from(ctx, wall, opened, ways=({},), where='the menu'):
    """Repeat last region from the menu, opened in each of WAYS, after a region on monitor 2."""
    m = wall.monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    _region(ctx, wall, rect, 1)

    names = ['the region repeated from ' + where + ''.join(', opened with ' + v for v in how.values()) for how in ways]
    wall['another'] = None

    def look():
        for how, name in zip(ways, names):
            if wall['another'] == name:
                _another(ctx)
            with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
                _marked(ctx, wall, mark, _picture(ctx, _from(ctx, opened, 'Repeat last region', 'menu', **how), 'repeated'), rect, name, proof='repeated')

    def mended():
        wall['another'] = None
        _region(ctx, wall, rect, 1)
    # The failures: for each of WAYS by itself, put.gd remembers another region; and a picture older than the page.
    for words, spoil, mend in [('every pixel of ' + name, functools.partial(wall.update, another=name), mended) for name in names[:None if ctx.red else 1]
                               ] + ([_older(ctx)] if ctx.red else []):
        _behaves(ctx, look, words, spoil, mend)


@contextmanager
def _page(ctx, wall, head=0):
    """A small window with the marker on monitor HEAD, for the captures of _monitor_from."""
    wall.move(head, 600, 560)
    time.sleep(.5)
    with marker.window(ctx, head=head, at=(wall.monitors[head]['x'], wall.monitors[head]['y'])) as page:
        page.show([])   # it opens where the pointer is, so the pointer may only leave when it is there
        before, wall['page'] = wall.get('page'), page
        try:
            yield
        finally:
            wall['page'] = before


def _monitor_from(ctx, wall, opened, seconds=None, head=0, **how):
    """Capture monitor from the menu on monitor HEAD. It proves which monitor that takes, or with SECONDS how long after the click."""
    where = 'the tray menu' if opened is _tray else "the window's menu"
    with marker.fresh(ctx, wall['page']) as mark:
        if wall.get('wrong'):   # a deliberate failure: the picture is of the other monitor
            wall.move(1 - head, 600, 560)
            operation = _started(ctx, lambda: ctx.key_drawn(wall['keys']['monitor'], 1 - head, lambda image: True))
        else:
            operation = _from(ctx, opened, wall.get('row', 'Capture monitor'), 'capture-menu', **({'head': head} if head else {}), **how)
        if seconds:
            time.sleep(1)
            _save(ctx, 'countdown', ctx.target.capture_image(head))
            _changed(ctx, mark)
        picture = _picture(ctx, operation, 'saved-monitor')
        waited = _waited(ctx, operation)
        kept, wanted = _keep(ctx, 'waited.json', {'chosen seconds': seconds or 0, 'seconds until the picture was saved': round(waited, 2)}), seconds or 0
        with _proves(ctx, 'Capture monitor from %s waits for %d seconds' % (where, wanted), kept if seconds is not None else None):
            ctx.expect(wanted <= waited < wanted + 2, 'Capture monitor waited for %d seconds; it took %.1f' % (wanted, waited))
        _shown_monitor(ctx, picture, head, 'the picture of the monitor with the menu', where, 'saved-monitor' if seconds is None else None)
        mark.check(picture)


def _close_window(ctx):
    """Close put.gd's window with its own button. A menu that is still open takes the first click, so the window is looked for again."""
    one = _wall(ctx).monitors[0]['width']   # Cinnamon lets a window that is wider than monitor 1 reach into monitor 2
    for _ in range(3):
        box, _, (x, y) = history._window_node(ctx, 'history', {'name': 'Close window'})
        x, y, head = (x - one, y, 1) if x >= one else (x, y, box.get('head', 0))
        width, height = ctx.target.capture_image(head).size
        if 0 <= x < width and 0 <= y < height:
            ctx.click_drawn(x, y, head, lambda now: True)
        else:       # GNOME keeps the window as wide as it was when it goes to the smaller monitor 2: its button is past the edge there
            ctx.focus('history')
            ctx.keys('Alt+F4')
        time.sleep(1)
        if not ctx.accessible({'owned': True, 'name': 'Close window', 'visible': True, 'showing': True}):
            return
    ctx.blocked("put.gd's window did not close")


def _choose_delay(ctx, opened, seconds):
    """Pick one Capture delay in the menu."""
    with opened(ctx) as menu:
        whole = menu.find

        def words(label):
            """Only the words of LABEL: a tooltip beside the row can be read as the same line."""
            image, line = whole(label)
            (x, y, w, h), text = line['rect'], line['text'].lower()
            start = max(0, text.find(label.lower()))
            return image, {**line, 'rect': [x + w * start // len(text), y, max(1, w * min(len(label), len(text) - start) // len(text)), h]}
        if opened is _tray:
            _submenu(ctx, menu, 'Capture delay', 'menu')
        else:
            menu.press('Capture delay', 'menu')
        menu.find = words
        menu.press('%d seconds' % seconds if seconds else 'None', 'delay-menu')
        ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == seconds, 'Capture delay is %d seconds' % seconds)
    if opened is _window_menu:   # put.gd's window stays, and what it covers completely is not drawn: neither is the marker
        _close_window(ctx)


@recipe(needs=('second-monitor',), checks=('two.menus',),
        red=_in_turn, desktop_drawn=True, timeout=1200)
@_every_break
def menus(ctx):
    """Capture delay, Capture monitor and Repeat last region do what they say in the tray menu and in the window's menu.

    Both captures have a row without a key under Hotkeys.
    """
    _hotkey_rows(ctx)
    _close_window(ctx)   # on Cinnamon it covers a part of monitor 2
    with _keys(ctx, regionSelectionMode='live') as wall:
        with _page(ctx, wall):
            for opened, where, seconds in ((_tray, 'the tray', 10), (_window_menu, 'the window', 3)):
                _repeat_from(ctx, wall, opened, where=where)
                for words, spoil, mend in (('the picture of the monitor with the menu is', lambda: wall.update(row='Capture desktop'), lambda: wall.update(row='Capture monitor')),
                                           _older(ctx))[:2 if ctx.red else 1]:
                    _behaves(ctx, lambda: _monitor_from(ctx, wall, opened), words, spoil, mend)
                _choose_delay(ctx, opened, seconds)
                _behaves(ctx, lambda: _monitor_from(ctx, wall, opened, seconds), 'Capture monitor waited for %d seconds' % seconds, lambda: _no_delay(ctx))
                if not ctx.red:   # the failure has left it off
                    _choose_delay(ctx, opened, 0)
        _all_caught(ctx)   # with the lab's own page closed: it would lie over monitor 1


def _two_ways(ctx, one, two):
    """Capture monitor in two situations. Failures: the row beside it is pressed, the other monitor is taken, the picture is older."""
    wall, wrong = _wall(ctx), 'the picture of the monitor with the menu is'
    beside = wrong, lambda: wall.update(row='Capture desktop'), lambda: wall.update(row='Capture monitor')
    other = wrong, lambda: wall.update(wrong=True), lambda: wall.update(wrong=False)
    for look, spoils in ((one, (beside, other, _older(ctx))), (two, (other, _older(ctx)))):
        for words, spoil, mend in spoils if ctx.red else spoils[:1]:
            _behaves(ctx, look, words, spoil, mend)
    _all_caught(ctx)


def _bare(ctx, wall):
    """Take the full-screen picture away from monitor 2, so that the desktop there shows. True the first time."""
    if wall.get('bare'):
        return False
    scope = ctx._fixture_manager.scope
    scope.stop(scope.processes[-1])
    wall['bare'] = True
    return True


def _budgie_panel(ctx, head):
    """Budgie's panel goes to monitor 2 with the setting that its own Settings write, and moves at once. HEAD 0: the setting is as it was before."""
    # The desktop's own settings: ctx.shell has the run's private folders.
    settings, key = 'XDG_CONFIG_HOME="$HOME/.config" XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" gsettings ', ' com.solus-project.budgie-panel primary-monitor-list'
    wall = _wall(ctx)
    if head:
        before = ctx.shell(settings + 'get' + key)
        if before['returncode']:
            ctx.blocked("this Budgie has no setting for the monitor that its panel is on (Budgie has it since 10.10.3): " + before['stderr'].strip()[-200:])
        wall['budgie_panel'] = before['stdout'].strip()
    elif 'budgie_panel' not in wall:
        return {'returncode': 0}    # it was never moved
    return ctx.shell(settings + 'set' + key + ' ' + shlex.quote("['Virtual-2']" if head else wall['budgie_panel']))


def _main_monitor(ctx, head):
    """Make monitor HEAD the desktop's main one, which has the panel with the tray. Where every monitor has a tray, nothing changes."""
    a, b = _wall(ctx).monitors
    if 'gnome' in ctx.environment['desktop']:
        modes = re.findall(r'\d+x\d+@[\d.]+', ctx.shell('gdctl show')['stdout'])
        if len(modes) != 2:
            ctx.blocked('gdctl does not name the mode of each monitor')
        parts = ['--logical-monitor --monitor Virtual-%d --mode %s --x %d --y %d%s' % (n + 1, modes[n], m['x'], m['y'], ' --primary' if n == head else '')
                 for n, m in enumerate((a, b))]
        # A guest's display takes the new main monitor only when the second one has been off; otherwise both stand still.
        done = ctx.shell('gdctl set --logical-monitor --monitor Virtual-1 --primary && sleep 1.5 && gdctl set ' + ' '.join(parts))
    elif 'kde' in ctx.environment['desktop']:
        done = ctx.shell('kscreen-doctor output.Virtual-%d.priority.1 output.Virtual-%d.priority.2' % (head + 1, 2 - head))
    elif 'cinnamon' in ctx.environment['desktop']:
        done = ctx.shell('xrandr --output Virtual-%d --primary' % (head + 1))
    elif 'budgie' in ctx.environment['desktop']:
        done = _budgie_panel(ctx, head)
    elif 'hyprland' in ctx.environment['desktop']:
        # Nothing to move: Omarchy's shell draws its bar on every monitor (Bar.qml makes one for each of Quickshell.screens), and so does
        # Waybar on NixOS, whose settings name no "output". Each bar has a tray. _tray() looks for the icon in the picture of the
        # monitor it is asked for and clicks there, and without an icon on that monitor it stops the check.
        ctx.note('every monitor has a bar with a tray here, so nothing moves; the tray used is the one on monitor %d' % (head + 1))
        time.sleep(1)
        return
    else:
        ctx.blocked('not tried on this desktop: making the other monitor the main one')
    if done['returncode']:
        ctx.blocked('the desktop did not change its main monitor: ' + done['stderr'][-200:])
    time.sleep(4)


@recipe('tray.menu-capture-monitor', needs=('second-monitor',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def tray_monitor(ctx):
    """Capture monitor in the tray menu takes the monitor with the menu, and no other: with the tray on either monitor."""
    with _keys(ctx) as wall:
        def on_one():
            with _page(ctx, wall):
                if not wall.get('wrong'):   # the active window is on the other monitor
                    ctx.click_drawn(600, 560, 1, lambda image: wall.drawn(image, 1))
                _monitor_from(ctx, wall, _tray)

        def on_two():
            if _bare(ctx, wall):   # the picture would cover the panel
                _main_monitor(ctx, 1)
                _show(ctx, 'tray-on-monitor-2')
            with _page(ctx, wall, 1):
                _monitor_from(ctx, wall, _tray, head=1)
        with _put_back(ctx, 'main monitor', lambda: _main_monitor(ctx, 0) if wall.get('bare') else None):
            _two_ways(ctx, on_one, on_two)


@recipe('tray.menu-repeat', needs=('second-monitor',), red=_in_turn, desktop_drawn=True, timeout=300)
@_every_break
def tray_repeat(ctx):
    """Repeat last region in the tray menu takes the same area again."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        _repeat_from(ctx, wall, _tray)
        _all_caught(ctx)


@recipe('tray.menu-capture-delay', needs=('second-monitor',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def tray_delay(ctx):
    """Each Capture delay in the tray menu delays the next capture from it by that much. The menu names it, and says that hotkeys skip it."""
    with _keys(ctx) as wall:
        def skips():
            m = wall.monitors[1]
            wall.move(1, 600, 560)
            with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
                operation = _press(ctx, wall, 'monitor', 1)
                picture = _picture(ctx, operation, 'saved-by-hotkey')
                waited = _waited(ctx, operation)
                ctx.expect(waited < 2, 'the hotkey did not wait for the 3 seconds; it took %.1f' % waited)
                _marked(ctx, wall, mark, picture, _rect(m), 'the picture taken with the hotkey')

        def says():
            with _tray(ctx) as menu:
                menu.press('Capture delay', opens=tray._plasma(ctx) or menu.told)
                _save(ctx, 'hotkeys-capture-at-once', menu.find('Hotkeys capture at once')[0])
                _menu_away(ctx, keys=2)

        def names():
            with _tray(ctx) as menu:
                _save(ctx, 'names-the-delay', menu.find('Capture delay: 3s')[0])
                _menu_away(ctx)

        def hotkeys(wait):
            Scope(ctx).patch({'preferences': {'captureDelayShortcuts': wait}})

        def mended():
            hotkeys(False)
            time.sleep(1)
            _menu_away(ctx, keys=2)
            time.sleep(2)

        def three():
            mended()
            _choose_delay(ctx, _tray, 3)
        _choose_delay(ctx, _tray, 3)
        _behaves(ctx, names, 'the menu shows "Capture delay: 3s"', lambda: _no_delay(ctx), three)
        _behaves(ctx, skips, 'the hotkey did not wait', lambda: hotkeys(True), lambda: hotkeys(False))
        _behaves(ctx, says, 'the menu shows "Hotkeys capture at once"', lambda: hotkeys(True), mended)
        _delays(ctx, wall, _tray)


def _delays(ctx, wall, opened):
    """Each of the menu's delays, and the end of the check. The failures: after each choice put.gd waits another time, and a picture older than the page."""
    ctx.instead = None
    def look(seconds):
        _choose_delay(ctx, opened, seconds)
        if ctx.instead is not None:
            Scope(ctx).patch({'preferences': {'captureDelaySeconds': ctx.instead}})
        _monitor_from(ctx, wall, opened, seconds)
    with _page(ctx, wall):
        for seconds, instead in ((3, 0), (5, 3), (10, 3), (0, 3)):
            _behaves(ctx, lambda: look(seconds), 'Capture monitor waited for %d seconds' % seconds,
                     lambda: setattr(ctx, 'instead', instead), lambda: setattr(ctx, 'instead', None))
        if ctx.red:
            _no_delay(ctx)   # a choice that is chosen already leaves the menu open for the next click
            _behaves(ctx, lambda: look(3), *_older(ctx))
    _all_caught(ctx)


@recipe('shell.command-capture-monitor', needs=('second-monitor',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def window_monitor(ctx):
    """Capture monitor in the window's Capture region menu takes the monitor with the window, and no other: on either monitor."""
    with _keys(ctx) as wall:
        def on(head):
            if head:   # Plasma puts the picture back in front of everything on monitor 2 as soon as put.gd hides its window
                _bare(ctx, wall)
            with _page(ctx, wall, head):
                _monitor_from(ctx, wall, _window_menu, head=head)
        _two_ways(ctx, lambda: on(0), lambda: on(1))


@recipe('shell.region-menu', needs=('second-monitor',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def window_repeat(ctx):
    """The Capture region menu opens with a right-click, its arrow and Alt+Down, and Repeat last region takes the area again."""
    with _keys(ctx, regionSelectionMode='live') as wall:
        _repeat_from(ctx, wall, _window_menu, [{'how': way} for way in ('right-click', 'arrow', 'Alt+Down')])
        _all_caught(ctx)


@recipe('shell.capture-delay', needs=('second-monitor',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def window_delay(ctx):
    """Each Capture delay in the Capture region menu delays the next capture from it by that much."""
    with _keys(ctx) as wall:
        _delays(ctx, wall, _window_menu)


def _current_extension(ctx):
    """Nothing to change: the red run goes to a guest whose extension is up to date, which allows what must be refused."""


def _outdated(ctx, version):
    """This guest runs put.gd's extension of an older build, whose number is VERSION."""
    if 'gnome' not in ctx.environment['desktop']:
        ctx.blocked('only GNOME has a put.gd extension')
    helper = ctx.call('capabilities')['source']['helper']
    if not ctx.red and (not helper.get('outdated') or helper.get('extensionVersion') != version):
        ctx.blocked('needs an older extension loaded: tools/lab/old_gnome_extension.py RUN %d' % version)


def _of_monitor_2(wall, picture):
    """The part of a PICTURE of the whole desktop that shows monitor 2."""
    m, (left, top, _, _) = wall.monitors[1], _desktop(wall)
    return picture.crop((m['x'] - left, m['y'] - top, m['x'] - left + m['width'], m['y'] - top + m['height']))


REFUSED = ('capture one monitor', 'repeat a region', 'delay a capture')
NEEDS_NEWER = 'GNOME extension updated Log out and back in once to load the updated GNOME extension'
NEEDS_NEWER_PARTS = ('Log out and back in once',)
NO_HOTKEY = ('Log out and back in once to load the updated GNOME extension. '
             'register the hotkey for Copy image from region.')
NO_HOTKEY_PARTS = ('Log out and back in once', 'register the hotkey for Copy image from region')


def _watched(ctx, before, seconds=8):
    """Monitor 1 during the next SECONDS: each picture that has something on it that wasn't there BEFORE, once.

    GNOME takes an ordinary notification away after four seconds, and reading one picture can take two. So first the pictures, then the reading.
    """
    _, ImageChops, _ = image_modules()
    seen, until, empty = [], time.monotonic() + seconds, before.convert('RGB')
    while time.monotonic() < until:
        now = ctx.target.capture_image(0).convert('RGB')
        new = ImageChops.difference(now, empty).convert('L').point(lambda v: 255 if v > 12 else 0).getbbox()    # as Menu._lines looks for it
        if new and new[3] - new[1] > 30 and (not seen or ImageChops.difference(now, seen[-1]).getbbox()):
            seen.append(now)
        time.sleep(.2)
    return seen


def _says(ctx, text, parts=(), under=None, proof=None, before=None, pictures=None):
    """Wait until monitor 1 shows TEXT, read off the screen: nine words in ten, and each of PARTS as it stands.

    UNDER is the row of a page with columns that the text belongs to: only what stands directly below it is read.
    PROOF: these words prove the check's name. BEFORE: the monitor without the text; only what is new since then is read,
    so that nothing of the wallpaper gets in between two of its words. PICTURES of _watched are read instead of the screen as it is now.
    """
    def words(value):
        return value.lower().replace('.', ' ').replace(',', ' ').split()
    shown, wanted, read = Menu(ctx, layout=11), words(text), []
    shown.before = before
    def said():
        image, lines = shown._lines()
        if under:
            rows = [line['rect'] for line in lines if line['text'].lower().startswith(under.lower())]
            left, top = rows[0][:2] if len(rows) == 1 else image.size
            lines = sorted((line for line in lines if line['rect'][0] > left - 8 and top + 14 < line['rect'][1] < top + 90), key=lambda line: line['rect'][1])
        read[:] = [' '.join(line['text'] for line in lines), image]
        seen = words(read[0])
        return sum(word in seen for word in wanted) >= .9 * len(wanted) and all(' '.join(words(part)) in ' '.join(seen) for part in parts)
    with _proves(ctx, proof, 'message' if proof else None):
        try:
            if pictures is None:
                ctx.wait(said, 'the screen shows "%s"' % text, timeout=15, interval=1)
                right = True
            else:
                right, most = False, []
                for picture in pictures:
                    shown._now = lambda: picture
                    right = said()
                    if right:
                        break
                    most = max(most, list(read), key=lambda one: len(one[0]) if one else -1)
                else:
                    read[:] = most      # the last picture can be from after a notification
        except RecipeFailed as error:
            if not getattr(error, 'expected', False):       # the time is up or the guest is gone: put.gd is not to blame
                raise
            right = False
        # Nothing was read where nothing new came on the screen, as with an extension that is up to date (#3207).
        said_instead, image = read or ('nothing new', ctx.target.capture_image(0))
        _save(ctx, 'message', image)
        ctx.expect(right, 'put.gd says "%s"' % text + ('' if right else '; the screen reads: ' + said_instead[:400]))


@contextmanager
def _notifications_shown(ctx):
    """GNOME shows ordinary notifications meanwhile, which the lab's guests start without. Afterwards none is on the screen and none comes:
    a menu is read off what is new on the screen, and a notification beside it would be read with it."""
    off = outcomes._show_banners(ctx, ctx._fixture_manager.scope)
    time.sleep(1)
    tray.no_banner(ctx)     # one that has waited, such as GNOME's own about updates: put.gd's would come behind it
    yield
    off()
    tray._pointer_away(ctx)     # GNOME keeps the one under the pointer
    policy = ctx.profile['notifications']['accessible']
    try:
        ctx.wait(lambda: not ctx.accessible({**policy, 'role': 'notification', 'visible': True, 'showing': True}), "put.gd's notification leaves the screen", timeout=30)
    except RecipeFailed as error:
        if not getattr(error, 'expected', False):
            raise
        ctx.blocked('GNOME keeps the notification on the screen for more than 30 s')


@recipe(needs=('second-monitor',), checks=('two.gnome-outdated',), red=_current_extension,
        desktop_drawn=True, timeout=420)
def gnome_outdated(ctx):
    """With an extension from before these captures, one monitor, a repeat and a delay are refused and put.gd says why.

    Window and desktop pictures still work.
    """
    _outdated(ctx, 19)
    ctx.break_here()
    _count_from_here(ctx)
    wall, before = _wall(ctx), _saved(ctx)
    m = wall.monitors[1]
    with _notifications_shown(ctx):
        empty, pictures = ctx.target.capture_image(0), []
        with _window_menu(ctx) as menu:
            operation = _started(ctx, lambda: menu.press('Capture monitor', 'menu') or pictures.extend(_watched(ctx, empty)))
        _says(ctx, NEEDS_NEWER, NEEDS_NEWER_PARTS, proof='put.gd says to log out and back in once to load the updated GNOME extension',
              before=empty, pictures=pictures)
    done = _leaves_nothing(ctx, before, operation, 'helper_outdated')
    if isinstance(done, dict):
        message = (done.get('error') or {}).get('message', '')
        ctx.expect(all(part in message for part in REFUSED), 'the message names all three: ' + ', '.join(REFUSED) + ('' if all(part in message for part in REFUSED) else ': ' + message))
    # From the tray: the notification covers the window's button.
    with _tray(ctx) as menu:
        menu.press('Other captures')
        operation = _started(ctx, lambda: menu.press('Repeat last region'))
    _leaves_nothing(ctx, before, operation, 'helper_outdated')
    with _tray(ctx) as menu:
        menu.press('Capture delay')
        menu.press('3 seconds')
    ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == 3, 'Capture delay is 3 seconds')
    with _tray(ctx) as menu:
        menu.press('Other captures')
        operation = _started(ctx, lambda: menu.press('Capture desktop'))
    _leaves_nothing(ctx, before, operation, 'helper_outdated')
    with _tray(ctx) as menu:
        menu.press('Capture delay')
        menu.press('None')
    ctx.wait(lambda: ctx.call('settings.get')['document']['preferences'].get('captureDelaySeconds') == 0, 'Capture delay is off')
    with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
        with _tray(ctx) as menu:
            menu.press('Other captures')
            operation = _started(ctx, lambda: menu.press('Capture desktop'))
        _marked(ctx, wall, mark, _of_monitor_2(wall, _picture(ctx, operation, 'saved-desktop')), _rect(m), 'monitor 2 in the desktop picture')
    # The picture on monitor 2 is a window: click it, and it is the active one.
    ctx.click_drawn(600, 560, 1, lambda image: wall.drawn(image, 1))
    with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
        with _tray(ctx) as menu:
            menu.press('Other captures')
            operation = _started(ctx, lambda: menu.press('Capture window'))
        _marked(ctx, wall, mark, _picture(ctx, operation, 'saved-window'), _rect(m), 'the picture of the active window')
    ctx.view('ui.show', {'view': 'history'})   # its menu was opened above, and it hid itself for the captures
    time.sleep(1)
    _close_window(ctx)
    tray.no_banner(ctx)   # what put.gd said about the refusals stays until a person closes it, and would take the first click below
    _afterwards(ctx)


def _clipboard_picture(ctx):
    """The picture on the guest's clipboard, as another app reads it, or None."""
    reply = ctx.shell('wl-paste --type image/png | base64 -w0')
    Image, _, _ = image_modules()
    try:
        return Image.open(io.BytesIO(base64.b64decode(reply['stdout']))).convert('RGBA')
    except OSError:   # no picture there
        return None


def _copies(ctx, wall, start, what):
    """START Copy image from region, drag over a region of monitor 2, and find it on the clipboard."""
    m = wall.monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    ctx.shell('wl-copy --clear')
    wall.move(1, 600, 560)
    with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
        start()
        time.sleep(1.5)   # the selector shows no sign of itself on a guest without a GPU; if it isn't there, nothing gets copied
        x, y, w, h = rect[0] - m['x'], rect[1] - m['y'], *rect[2:]
        ctx.drag_drawn((x, y), (x + w, y + h), 1, lambda image: True)
        copied = ctx.wait(lambda: _clipboard_picture(ctx), 'the picture is on the clipboard')
        _save(ctx, 'copied', copied)
        _marked(ctx, wall, mark, copied, rect, what)


@recipe(needs=('second-monitor',),
        checks=('two.gnome-outdated',), red=_current_extension, desktop_drawn=True, timeout=480)
def gnome_update_waiting(ctx):
    """After an update and before the next login, with the oldest extension that still selects a region.

    Both ways of selecting a region work from the tray and the hotkey, and Copy image works from the tray.
    Its hotkey needs a newer extension: Settings says so on the screen, and pressing it does nothing.
    """
    _outdated(ctx, 25)
    m = _wall(ctx).monitors[1]
    rect = [m['x'] + 200, m['y'] + 180, 413, 307]
    COPY = 'Ctrl+Shift+F10'
    for mode in ('live', 'screenshot_first'):
        with _keys(ctx, {'region': KEYS['region']}, regionSelectionMode=mode) as wall:
            ctx.break_here()
            def tray_region():
                with _tray(ctx) as menu:
                    return _started(ctx, lambda: menu.press('Capture region'))
            for how, start in (('hotkey', lambda: _press(ctx, wall, 'region', 1)), ('tray', tray_region)):
                wall.move(1, 600, 560)
                with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
                    operation = start()
                    _selecting(ctx, wall, operation)
                    _drag(ctx, wall, operation, rect, 1)
                    picture = _picture(ctx, operation, 'saved-%s-%s' % (mode, how))
                    _marked(ctx, wall, mark, picture, rect, 'the region selected %s from the %s' % (mode, how))
                before = _saved(ctx)
                wall.move(1, 600, 560)
                operation = start()
                _selecting(ctx, wall, operation)
                ctx.key_drawn('Escape', 1, lambda image: selectors.acquiring(_op(ctx, operation)))
                _leaves_nothing(ctx, before, operation, 'cancelled')
    scope, wall = Scope(ctx), _wall(ctx)
    with _put_back(ctx, 'copy image key', lambda: scope.patch({'actions': {'copyimage': {'shortcut': ''}}})):
        scope.patch({'actions': {'copyimage': {'shortcut': COPY}}, 'preferences': {'regionSelectionMode': 'live'}})
        def from_the_tray():
            with _tray(ctx) as menu:
                menu.press('Copy from region')
                menu.press('Copy image')
        _copies(ctx, wall, from_the_tray, 'the copied region')
        _hotkeys_page(ctx)
        _says(ctx, NO_HOTKEY, NO_HOTKEY_PARTS, under='Copy image from region', proof='Settings says that the Copy image hotkey needs the newer extension')
        ctx.click_drawn(*history._window_node(ctx, 'history', {'name': 'Close window'})[2], 0, lambda now: True)
        binding = ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings'].get('copyimage'), 'put.gd reports the Copy image hotkey')
        refused = not binding.get('bound') and 'helper_outdated' in json.dumps(binding)
        ctx.expect(refused, 'the Copy image hotkey is refused as helper_outdated' + ('' if refused else ', not ' + json.dumps(binding)))
        ctx.shell('wl-copy --clear')
        wall.settle()
        ctx.key_drawn(COPY, 1, lambda image: wall.drawn(image, 1))
        time.sleep(2)
        ctx.expect(wall.drawn(ctx.target.capture_image(1), 1) and _clipboard_picture(ctx) is None, 'the hotkey did nothing')
    _afterwards(ctx, counted=False)   # Copy image leaves a capture of its own


def _login(ctx, waiting):
    """What works in a GNOME session whose loaded extension is older (WAITING for the next login) or current."""
    if 'gnome' not in ctx.environment['desktop']:
        ctx.blocked('only GNOME has a put.gd extension')
    ctx.break_here()
    # GNOME's own word: what it runs now, and what is in the folder that it loads at the next login.
    says = ctx.shell('gnome-extensions info putgd@put.gd')['stdout']
    facts = dict(line.strip().split(': ', 1) for line in says.splitlines() if ': ' in line)
    runs = int(facts['Version'])
    # The user's own folder goes first; without it, the package's.
    waits = json.loads(ctx.shell('cat %s || cat /usr/share/gnome-shell/extensions/putgd@put.gd/metadata.json' % shlex.quote(
        facts['Path'] + '/metadata.json'))['stdout'])['version']
    words = 'GNOME runs ' + ('an older extension than the installed one' if waiting else 'the installed extension')
    with _proves(ctx, words, _keep(ctx, 'extension.json', {'GNOME runs version': runs, 'installed version': waits})):
        ctx.expect(runs < waits if waiting else runs == waits, words + '; it runs version %s, and %s is installed' % (runs, waits))
    helper = ctx.call('capabilities')['source']['helper']
    loaded, installed = helper.get('extensionVersion'), helper.get('packagedExtensionVersion')
    ctx.note('extension %s is loaded, %s is installed' % (loaded, installed))
    if waiting:
        ctx.expect(helper.get('outdated') and loaded < installed, 'put.gd knows that the loaded extension %s is older than %s' % (loaded, installed))
        right = helper['setup'].get('state') == 'login_required' and 'Log out and back in' in helper['setup'].get('message', '')
        ctx.expect(right, 'put.gd says to log out and back in' + ('' if right else ', not ' + json.dumps(helper['setup'])))
    else:
        ctx.expect(not helper.get('outdated') and loaded == installed and helper['setup'].get('state') == 'ready',
                   'the installed extension %s is the loaded one after the login%s' % (installed, '' if installed == loaded else ', not %s' % loaded))
    # Copy image from region got its hotkey in extension 26. The other two are in both.
    keys = {'desktop': KEYS['desktop'], 'monitor': KEYS['monitor'], **({} if waiting else {'copyimage': 'Ctrl+Shift+F10'})}
    with _keys(ctx, keys) as wall:
        m = wall.monitors[1]
        for action in ('desktop', 'monitor'):
            wall.move(1, 600, 560)
            with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
                picture = _picture(ctx, _press(ctx, wall, action, 1), 'saved-' + action)
                _marked(ctx, wall, mark, _of_monitor_2(wall, picture) if action == 'desktop' else picture, _rect(m),
                        'monitor 2, captured with the %s hotkey' % action)
        with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
            with _tray(ctx) as menu:
                menu.press('Other captures', 'tray')
                operation = _started(ctx, lambda: menu.press('Capture desktop'))
            _marked(ctx, wall, mark, _of_monitor_2(wall, _picture(ctx, operation, 'saved-from-the-tray')), _rect(m), 'monitor 2, captured from the tray')
        if not waiting:
            _copies(ctx, wall, lambda: ctx.key_drawn(keys['copyimage'], 1, lambda image: wall.drawn(image, 1)), 'the region copied with the Copy image hotkey')
        with selectors._portal_scope(ctx):
            rid = selectors._open_record(ctx, rect=_rect(m))
            try:
                with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
                    selectors._start(ctx, rid)
                    time.sleep(2)
                    _clip_shows(ctx, wall, mark, 1, _stopped(ctx, rid))
            finally:
                selectors._cancel_record(ctx, rid)
    _afterwards(ctx, counted=False)   # Copy image and a clip leave captures of their own


def _other_login(ctx):
    """Nothing to change: the red run goes to a guest on the other side of the login."""


@recipe(needs=('second-monitor',), checks=('release.gnome-relogin',), red=_other_login, desktop_drawn=True, timeout=360)
def before_login(ctx):
    """After an update, until the next login, GNOME still runs the older extension, and hotkeys, tray, capture and recording keep working."""
    _login(ctx, True)


@recipe(needs=('second-monitor',), checks=('release.gnome-relogin',), red=_other_login, desktop_drawn=True, timeout=360)
def after_login(ctx):
    """After the login the new extension is loaded, with its new hotkey, and everything works."""
    _login(ctx, False)


def _clip_shows(ctx, wall, mark, head, frames, proof=False):
    """FRAMES, the first and last picture of a clip of monitor HEAD, show what the monitor showed, and are new. PROOF: this proves the check's name."""
    m = wall.monitors[head]
    for name, image in frames.items():
        _save(ctx, 'clip-' + name, image)
        with _proves(ctx, 'a frame of the clip shows only what the recorded monitor showed', 'clip-' + name if proof else None):
            ctx.expect(image.size == (m['width'], m['height']), 'the clip has the size of monitor %d, %dx%d; it is %dx%d' % (head + 1, m['width'], m['height'], *image.size))
            stray = wall.solid(image, head, 9, 60, wall.expected(_rect(m), stamp=marker.stamp(mark.value)))
            ctx.expect(stray is None, 'the %s frame of the clip shows only what the recorded monitor showed' % name + ('' if stray is None else '; it differs around %s' % (stray,)))
        mark.check(image)


def _bar(ctx, wall):
    """Where the recording bar is drawn on each monitor, from what the monitors show: a box, or None.

    put.gd dims what it doesn't record, so each monitor is compared with its picture as dark as it is
    shown now. Dimming alone is not a bar, and neither is the pointer or an outline, which are smaller.
    """
    boxes = []
    for head in (0, 1):
        image = ctx.target.capture_image(head).convert('RGB')
        m = wall.monitors[head]
        plain = wall.expected(_rect(m), stamp=wall.scene['stamp']).convert('RGB')
        spots = [(x, y) for x in range(20, m['width'], 97) for y in range(20, m['height'], 61)]
        ratios = sorted(sum(image.getpixel(spot)) / sum(plain.getpixel(spot)) for spot in spots if sum(plain.getpixel(spot)) > 150)
        shade = ratios[len(ratios) // 2]
        boxes.append(wall.solid(image, head, 25, 24, plain.point(lambda v: round(v * shade))))
    return boxes


def _clip_frames(ctx, path):
    """The first and last picture of a saved clip, decoded on this machine: some guests have no FFmpeg."""
    selectors._retain(ctx, path, 'mp4')
    clip = max((ctx.out.with_name(ctx.out.name + '-functional')).glob('*.mp4'), key=lambda p: p.stat().st_mtime_ns)
    Image, _, _ = image_modules()
    frames = {}
    for name, at in (('first', []), ('last', ['-sseof', '-0.4'])):
        try:
            png = subprocess.run(['ffmpeg', '-nostdin', '-v', 'error', *at, '-i', str(clip), '-frames:v', '1', '-c:v', 'png', '-f', 'image2pipe', '-'],
                                 check=True, capture_output=True, timeout=60).stdout
            frames[name] = Image.open(io.BytesIO(png)).convert('RGB')
        except (OSError, subprocess.SubprocessError) as error:
            ctx.blocked('no FFmpeg here can read the clip: ' + str(error))
    return frames


def _stopped(ctx, rid):
    """Stop recording RID, save the clip and return its first and last picture."""
    ctx.view('recording.stop', {'id': rid})
    selectors._state(ctx, rid, 'reviewing')
    path = ctx.target.root + '/files/' + rid + '.mp4'
    ctx.call('recording.saveCopy', {'id': rid, 'path': path, 'overwrite': False})
    done = ctx.wait(lambda: (e if (e := selectors._inspect(ctx, rid).get('lastExport') or {}).get('path') == path
                             and e.get('status') in ('saved', 'failed') else None), 'the clip was saved', timeout=60)
    ctx.expect(done['status'] == 'saved', 'the clip was saved' + (', not ' + str(done['error']) if done.get('error') else ''))
    return _clip_frames(ctx, path)


def _clip_over(ctx):
    """Something else is on top of the monitor while it is recorded."""
    # put.gd dims monitor 1 now, so the usual picture isn't waited for.
    _wall(ctx).set(settled=False, plate=True)


@recipe('bar.placement', needs=('two-monitors',), red=_in_turn, desktop_drawn=True, timeout=600)
@_every_break
def bar_other_monitor(ctx):
    """Recording all of monitor 2 puts the bar on monitor 1, and the clip never shows it. On X11 a drag can't bring it over either.

    The failures: monitor 1 is recorded instead, something lies over the recorded monitor, and the clip is older than the page.
    """
    wall = _wall(ctx)
    _count_from_here(ctx)

    def look():
        with selectors._portal_scope(ctx):
            rid = selectors._open_record(ctx, rect=_rect(wall.monitors[wall.get('recorded', 1)]))
            try:
                placement = selectors._inspect(ctx, rid)['overlayPlacement']
                ctx.note('put.gd says the bar is ' + placement)
                with _proves(ctx, 'the bar is on monitor 1 while monitor 2 is recorded', 'bar'):
                    _show(ctx, 'bar')
                    here, there = _bar(ctx, wall)
                    ctx.expect(here is not None, 'the bar is on monitor 1')
                ctx.expect(here[2] - here[0] < wall.monitors[0]['width'] and here[3] - here[1] < 200, 'what covers monitor 1 is a bar, at %s' % (here,))
                ctx.note('the bar is drawn at %s on monitor 1' % (here,))
                if placement == 'outside':
                    ctx.expect(there is None, 'no part of the bar is on the recorded monitor; it is at %s' % (there,))
                if ctx.profile['session'] == 'x11':
                    w = wall.monitors[0]
                    # The bar's top edge holds no control. Monitor 2 is to the right of monitor 1.
                    ctx.target.pointer((here[0] + here[2]) // 2, here[1] + 3, w['width'], w['height'], head=0)
                    ctx.drag_drawn(((here[0] + here[2]) // 2, here[1] + 3), (w['width'] - 2, w['height'] // 2), 0, lambda image: True)
                    _show(ctx, 'dragged')
                    moved, there = _bar(ctx, wall)
                    ctx.expect(moved is not None and moved != here, 'the bar moved under the pointer')
                    ctx.expect(there is None, 'the drag kept the bar off the recorded monitor')
                with marker.fresh(ctx, marker.wall(ctx, wall, heads=(1,))) as mark:
                    selectors._start(ctx, rid)
                    if wall.get('over'):
                        _clip_over(ctx)
                    time.sleep(2)
                    _show(ctx, 'recording')
                    _clip_shows(ctx, wall, mark, 1, _stopped(ctx, rid), proof=True)
            finally:
                selectors._cancel_record(ctx, rid)

    def mended():
        wall.update(over=False)
        wall.set(plate=False)
    for failure in (('the bar is on monitor 1', lambda: wall.update(recorded=0), lambda: wall.update(recorded=1)),
                    ('frame of the clip shows only what the recorded monitor showed', lambda: wall.update(over=True), mended), _older(ctx))[:None if ctx.red else 1]:
        _behaves(ctx, look, *failure)
    _all_caught(ctx, counted=False)
