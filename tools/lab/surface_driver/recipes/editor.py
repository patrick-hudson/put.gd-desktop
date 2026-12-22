"""Real-input Edit & upload recipes; no desktop-specific input code lives here.

The 640x320 synthetic image fixture ports the inspect/pixel invariants from
edit_acceptance.py. CLI/MCP commands are interactions in their own recipes,
never substitutes for the mouse/keyboard actions being tested.
"""
from __future__ import annotations

import base64
from contextlib import contextmanager
import json
import inspect
import io
import math
import re
import shlex
import sys

from tools.lab import lab
from tools.lab.editor_pixels import redactions_black
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.recipes.selectors import _broken, _each, _in_turn, _tell, _without

CORE_ISSUE = 663
IMAGE = ('image',)
REFERENCE = '20-editor-redact'


def _result(reply):
    if 'ok' in reply:
        if not reply['ok']:
            raise RecipeFailed(f"editor command rejected: {reply.get('error', {}).get('code')}")
        return reply['result']
    return reply


def _inspect(ctx, op):
    return _result(ctx.call('editor.inspect', {'id': op}))


def _view(ctx, op, **params):
    return _result(ctx.view('editor.view', {'id': op, **params}))


def _frame(ctx, label, reference=REFERENCE):
    frame = ctx.frame(label, window='editor', reference=reference)
    ctx.use_catalog('editor', reference)
    return frame


def _forget_marks(ctx):
    """Red run: the marks leave the edit behind the recipe's back, as if put.gd had lost them."""
    op = ctx._editor
    _result(ctx.call('editor.apply', {'id': op, 'commands': [
        {'op': 'remove', 'shapeId': s['id']} for s in _inspect(ctx, op)['shapes']]}))


def _turning(ctx):
    """In a red run that leaves out one press after the other."""
    return getattr(ctx, '_missed', None) is not None


def _undone(ctx):
    """Red run: the last change is taken back behind the recipe's back, as if the key or drag had done nothing."""
    _result(ctx.call('editor.apply', {'id': ctx._editor, 'commands': [{'op': 'undo'}]}))


def _redone(ctx):
    """Red run: the mark that Undo took away is back."""
    _result(ctx.call('editor.apply', {'id': ctx._editor, 'commands': [{'op': 'redo'}]}))


def _broken_and_back(ctx, op, seen, breaks=_forget_marks):
    """As _broken, and then Undo takes the break back, so that the steps after this have the edit as it was."""
    if ctx.red:
        edit = lambda: [_inspect(ctx, op).get(k) for k in ('shapes', 'style', 'crop')]
        whole = edit()
        _broken(ctx, breaks, seen)
        for _ in range(12):   # each change is a step of its own
            if edit() == whole:
                break
            _undone(ctx)
        ctx.expect(edit() == whole, 'Undo gives the edit back')
    return seen()


def _forget_view(ctx):
    """Red run: the canvas jumps back to Fit, as if the zoom or pan had never happened."""
    _view(ctx, ctx._editor, action='fit')


def _fixture_colour(x, y):
    return tuple(lab.FIXTURE_RGB[(x >= 320) + 2 * (y >= 160)])


def _exported(ctx, op):
    """put.gd's own export of this edit, in a new private file. Opens the saved-copy row."""
    path = _copy_path(ctx)
    ctx.expect(_result(ctx.call('editor.saveCopy', {'id': op, 'path': path}))['saved'], 'put.gd wrote the edited picture')
    return path


def _saved(ctx, op, save=None):
    """The picture this edit gives a person, decoded here. SAVE: another way to write it, giving its path."""
    path = save() if save else _exported(ctx, op)
    read = ctx.shell('base64 -w0 -- ' + shlex.quote(path))
    ctx.expect(read['returncode'] == 0, 'the edited picture is on disk')
    return _picture(ctx, base64.b64decode(read['stdout']))


def _picture(ctx, data):
    """DATA decoded. The file stays beside the run's evidence, so that someone else can compare it again."""
    from tools.lab.surface_driver.catalog import image_modules
    folder = ctx.out.with_name(ctx.out.name + '-compared')
    folder.mkdir(mode=0o700, exist_ok=True)
    (folder / ('%02d.png' % len(list(folder.iterdir())))).write_bytes(data)
    return image_modules()[0].open(io.BytesIO(data)).convert('RGB')


def _extent(shape):
    """The part of the picture a mark may touch: its geometry and the width of its line or arrow head."""
    width = shape.get('width') or 4
    if shape['kind'] in ('arrow', 'line'):
        xs, ys = zip(shape['from'], shape['to'])
        x, y, w, h = min(xs), min(ys), max(xs) - min(xs), max(ys) - min(ys)
        grow = width * 6
    elif shape['kind'] == 'step':
        size = shape.get('size') or 40
        x, y, w, h = shape['at'][0] - size / 2, shape['at'][1] - size / 2, size, size
        grow = 6
    else:
        x, y, w, h = shape['rect']
        grow = 0 if shape['kind'] in ('redact', 'highlight') else width + 4
    return x - grow, y - grow, x + w + grow, y + h + grow


def _marks_in_picture(ctx, op, what, save=None, shapes=None):
    """The saved picture carries every mark (SHAPES, or what the editor says it has), and nothing else changed."""
    shapes = _inspect(ctx, op)['shapes'] if shapes is None else shapes
    ctx.break_here()
    image = _saved(ctx, op, save)
    ctx.expect(image.size == (640, 320), 'the edited picture keeps its size')
    pixels, changed, outside = image.load(), [0] * len(shapes), 0
    boxes = [_extent(s) for s in shapes]
    for y in range(320):
        for x in range(640):
            if pixels[x, y] == _fixture_colour(x, y):
                continue
            inside = [i for i, (x0, y0, x1, y1) in enumerate(boxes) if x0 <= x < x1 and y0 <= y < y1]
            outside += not inside
            for i in inside:
                changed[i] += 1
    for index, (shape, count) in enumerate(zip(shapes, changed)):
        ctx.expect(count >= 20, 'the saved picture shows the %s' % shape['kind'])
        if shape['kind'] == 'redact':
            x, y, w, h = shape['rect']
            # A mark added later is drawn over the redaction.
            bare = [pixels[a, b] for a in range(x, x + w) for b in range(y, y + h)
                    if not any(x0 <= a < x1 and y0 <= b < y1 for x0, y0, x1, y1 in boxes[index + 1:])]
            ctx.expect(bare and set(bare) == {(0, 0, 0)}, 'every redacted pixel is black')
    ctx.expect(not outside, 'the rest of the picture is untouched')
    ctx.note(what + ': changed pixels per mark ' + json.dumps(changed))
    return image


def _picture_keeps(ctx, op, what, save=None, breaks=_forget_marks):
    """As _marks_in_picture. A red run spoils the edit first, and must see that these marks are not in its picture."""
    shapes = _inspect(ctx, op)['shapes']
    return _broken_and_back(ctx, op, lambda: _marks_in_picture(ctx, op, what, save, shapes), breaks)


def _words(ctx, label, value):
    """Keep what put.gd answered beside the run's pictures, for a person to read. Nothing private goes in."""
    folder = ctx.out.with_name(ctx.out.name + '-compared')
    folder.mkdir(mode=0o700, exist_ok=True)
    (folder / ('%02d-%s.json' % (len(list(folder.iterdir())), label))).write_text(json.dumps(value, indent=1, ensure_ascii=False))


def _on_screen(ctx, name):
    """The control with this object name, if the editor shows it now."""
    return next(iter(ctx.accessible({'owned': True, 'objectName': name, 'visible': True, 'showing': True})), None)


def _colour_on_screen(ctx, op, rect, colour, what):
    """The left edge of a rectangle mark is drawn in this colour on the screen."""
    x, y, w, h = rect
    px, py = _point(ctx, op, x, y + h // 4)
    screen = ctx.target.capture_image(ctx.geometry('editor.canvas').get('head', 0))
    wanted = tuple(bytes.fromhex(colour[1:]))
    ctx.expect(any(max(abs(a - b) for a, b in zip(screen.getpixel((px + dx, py))[:3], wanted)) <= 3
                   for dx in range(-3, 4)), what)


def _close_help(ctx):
    """Red run: the key list closes again, as if the button had done nothing."""
    _view(ctx, ctx._editor, action='keyboardHelp')


def _forget_crop(ctx):
    """Red run: the crop is undone behind the recipe's back."""
    _result(ctx.call('editor.apply', {'id': ctx._editor, 'commands': [{'op': 'resetCrop'}]}))


def _view_on_screen(ctx, op, what, breaks=True):
    """The canvas on the screen shows the fixture at the zoom and position the editor reports."""
    view = _inspect(ctx, op)['view']
    if breaks:
        ctx.break_here()
    canvas = ctx.geometry('editor.canvas')
    screen = ctx.target.capture_image(canvas.get('head', 0))
    scale, (vx, vy, vw, vh) = view['zoomPercent'] / 100, view['visibleRect']
    ox, oy = max(0, (canvas['width'] - vw * scale) / 2), max(0, (canvas['height'] - vh * scale) / 2)
    seen = 0
    # Both sides of the fixture's middle lines, a few picture pixels away from them.
    for x, y in [(320 + dx, 160 + dy) for dx in (-9, 8) for dy in (-9, 8)] + [(12, 12), (627, 307)]:
        px, py = canvas['x'] + ox + (x - vx + .5) * scale, canvas['y'] + oy + (y - vy + .5) * scale
        if not (vx + 2 <= x < vx + vw - 2 and vy + 2 <= y < vy + vh - 2):
            continue
        seen += 1
        got = screen.getpixel((round(px), round(py)))[:3]
        ctx.expect(max(abs(a - b) for a, b in zip(got, _fixture_colour(x, y))) <= 3, what)
    ctx.expect(seen >= 2, 'the visible part of the picture has points to compare')


def _hyprland(ctx, window_call, dispatcher):
    """One window command: a desktop configured in Lua takes hl.dsp.window calls, an older one dispatchers."""
    done = ctx.shell('hyprctl dispatch ' + shlex.quote('hl.dsp.window.' + window_call) + ' | grep -qx ok || hyprctl dispatch '
                     + shlex.quote(dispatcher) + ' | grep -qx ok')
    ctx.expect(done['returncode'] == 0, 'the desktop took the window command')


def _resize(ctx, width, height):
    rect = ctx.geometry('editor')
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        # A tiled window has no edges to drag: the desktop's own float and resize, as its key bindings do.
        window = 'address:' + rect['window_id']
        _hyprland(ctx, 'float({action="enable",window="%s"})' % window, 'setfloating ' + window)
        _hyprland(ctx, 'resize({x=%d,y=%d,window="%s"})' % (width, height, window),
                  'resizewindowpixel exact %d %d,%s' % (width, height, window))
        ctx.wait(lambda: [ctx.geometry('editor')[k] for k in ('width', 'height')] == [width, height],
                 'the desktop resized the editor')
        return
    if [rect['width'],rect['height']] != [width,height]:
        # Ui::WindowEdges owns a 10px corner on every custom-framed window.
        # Dragging it is real compositor input, not a geometry mutation.
        start=(rect['x']+rect['width']-5,rect['y']+rect['height']-5)
        end=(rect['x']+width-5,rect['y']+height-5)
        ctx.drag(start,end)
        def sized():
            r=ctx.geometry('editor')
            # A desktop can snap the lower edge to its panel, some ten pixels away.
            return r if abs(r['width']-width)<=4 and abs(r['height']-height)<=12 else None
        try:
            ctx.wait(sized,'editor resized to the asked size')
        except RecipeFailed:
            observed=ctx.geometry('editor')
            ctx.note(f'editor resize requested {width}x{height}; observed {observed["width"]}x{observed["height"]}')
            # One real corrective drag. A size the desktop still refuses is not put.gd's fault.
            start=(observed['x']+observed['width']-5,observed['y']+observed['height']-5)
            end=(observed['x']+width-5,observed['y']+height-5)
            ctx.drag(start,end)
            try:
                ctx.wait(sized,'editor correction reaches the asked size')
            except RecipeFailed:
                ctx.blocked('this desktop does not give the editor the size %dx%d' % (width, height))


@contextmanager
def _session(ctx, opener=None, recent_colours=None, path=None):
    image = ctx.fixture('image')
    path = path or (image['path'] if isinstance(image, dict) else image)
    if recent_colours:
        current = ctx.call('settings.get')
        ctx.call('settings.patch', {'expectedRevision':current['metadata']['observedRevision'],
                                   'patch':{'preferences':{'editorRecentColors':recent_colours}}})
    params = {'source': 'file', 'path': path}
    opened = _result(opener(params) if opener else ctx.call('editor.open', params))
    op = ctx._editor = opened['operationId']
    ctx.note('editor operationId=' + op)
    try:
        def ready():
            # call() raises for resident errors; readiness needs the raw CLI
            # envelope to distinguish a transient helper start from failure.
            response = ctx.cli('editor.inspect', json.dumps({'id':op}))
            reply = json.loads(response['stdout'])
            if reply.get('ok') is False and reply.get('error', {}).get('code') == 'editor_starting':
                return None
            return _result(reply)
        state = ctx.wait(ready, 'editor ready on synthetic image')
        ctx.expect(state['phase'] == 'editing' and not state['shapes'], 'fresh private editor has no marks')
        ctx.expect([state['width'], state['height']] == [640, 320], 'four-quadrant fixture is 640x320')
        ctx.call('editor.raise',{'id':op})
        ctx.focus('editor', raise_window=False)
        _view(ctx, op, action='fit')
        ctx.expect(_inspect(ctx, op)['view']['fitted'], 'the recipe starts at Fit')
        _frame(ctx, 'before')
        yield op
    except BaseException:
        try:
            ctx.frame('failure-before-cleanup')
        except Exception as error:
            ctx.note('failure frame unavailable: ' + type(error).__name__)
        raise
    finally:
        # Submitted/cancelled operations have no live editor. Inspect the durable
        # operation first so cleanup cannot hide a failed assertion or cancel output.
        failed = sys.exc_info()[0] is not None
        try:
            operation = _result(ctx.call('operation.inspect', {'id': op}))
            if operation['state'] == 'editing':
                ctx.call('editor.cancel', {'id': op})
                ctx.wait(lambda: _result(ctx.call('operation.inspect', {'id':op}))['state'] != 'editing', 'editor cleanup cancelled')
        except Exception as error:
            ctx.note('editor cleanup unavailable: ' + type(error).__name__)
            if not failed:
                raise RecipeFailed('editor cleanup did not complete') from error


def _tool(ctx, op, name, key=None):
    if _inspect(ctx, op)['view']['tool'] == name:
        # The key or button must do the choosing, so another tool is active first.
        _view(ctx, op, action='tool', tool='redact' if name == 'select' else 'select')
    if key:
        ctx.keys(key)
    else:
        ctx.click('text:' + {'select': 'Select and move', 'step': 'Step number'}.get(name, name.title()), window='editor')
    ctx.expect(_inspect(ctx, op)['view']['tool'] == name, f'{name} tool selected by real input')


def _place(ctx, op, kind, text=None):
    """Place through the actual button; Insert only works with canvas focus."""
    before = {shape['id'] for shape in _inspect(ctx, op)['shapes']}
    ctx.click('placeMark', window='editor')
    if kind == 'text':
        ctx.wait(lambda: _inspect(ctx, op)['view']['editingText'], 'text placement starts editing')
        ctx.type_text(text or 'font check')
        ctx.keys('Return')
    def placed():
        state = _inspect(ctx, op)
        selected = state['view']['selectedShapeId']
        return next((shape for shape in state['shapes'] if shape['id'] == selected
                     and shape['id'] not in before and shape['kind'] == kind), None)
    return ctx.wait(placed, 'new selected '+kind+' mark from Place button')['id']


def _shape(ctx, op, identity):
    shape = next((shape for shape in _inspect(ctx, op)['shapes'] if shape['id'] == identity), None)
    ctx.expect(shape is not None, 'placed mark remains in the document')
    return shape


def _point(ctx, op, x, y):
    """Image pixel centre -> canvas screen point, including current pan/zoom."""
    state = _inspect(ctx, op)
    view = state['view']
    canvas = ctx.geometry('editor.canvas')
    ctx.expect([canvas['width'], canvas['height']] == view['canvasSize'], 'geometry identifies the live editor canvas')
    scale = view['zoomPercent'] / 100
    vx, vy, vw, vh = view['visibleRect']
    # visibleRect is rounded; tolerate one image pixel in geometry assertions.
    ox = max(0, (canvas['width'] - vw * scale) / 2)
    oy = max(0, (canvas['height'] - vh * scale) / 2)
    return (math.floor(canvas['x'] + ox + (x - vx + .5) * scale),
            math.floor(canvas['y'] + oy + (y - vy + .5) * scale))


def _draw(ctx, op, kind='redact', key=None):
    _tool(ctx, op, kind, key)
    return _drag_mark(ctx, op, kind)


def _drag_mark(ctx, op, kind):
    """Draw with the tool that is active now."""
    # A blur of one flat colour changes nothing, so it goes across the fixture's middle.
    x, y, w, h = (250, 100, 140, 120) if kind == 'blur' else (340, 20, 260, 120)
    ctx.drag(_point(ctx, op, x, y), _point(ctx, op, x + w, y + h))
    state = ctx.wait(lambda: (lambda s: s if len(s['shapes']) == 1 else None)(_inspect(ctx, op)), 'one mouse-drawn mark')
    shape = state['shapes'][0]
    ctx.expect(shape['kind'] == kind, 'drag creates the chosen kind')
    slack = math.ceil(100 / state['view']['zoomPercent']) + 1
    if kind in ('arrow', 'line'):
        ctx.expect(all(abs(a-b) <= slack for a,b in zip(shape['from']+shape['to'], [x, y, x+w, y+h])), kind+' endpoints follow mouse drag')
    else:
        ctx.expect(all(abs(a-b) <= slack for a,b in zip(shape['rect'], [x, y, w, h])), 'mouse mark image geometry')
    ctx.expect(state['canUndo'], 'drawing adds undo history')
    return shape


def _actual_size(ctx):
    """Red run: the picture is shown at 100%, as if the editor always opened that way."""
    _view(ctx, ctx._editor, action='zoom', percent=100)


@recipe('editor.opens-fit', needs=IMAGE, timeout=240, red=_in_turn)
def opens_fit(ctx):
    """A picture larger than any canvas opens smaller than 100%, and all of it is on the screen. Nothing here touches the zoom."""
    width, height = 4000, 2400
    colours = lab.FIXTURE_RGB
    path = ctx.fixture('image')['path'].replace('.png', '-large.png')
    made = ctx.shell("python3 - <<'PICTURE'\nfrom PIL import Image\nimage = Image.new('RGB', (%d, %d))\n" % (width, height)
                     + ''.join('image.paste(%r, (%d, %d, %d, %d))\n' % (tuple(c), i % 2 * width // 2, i // 2 * height // 2, width, (i // 2 + 1) * height // 2)
                               for i, c in enumerate(colours)) + 'image.save(%r)\nPICTURE' % path)
    ctx.expect(made['returncode'] == 0, 'the large picture was made')
    op = ctx._editor = _result(ctx.call('editor.open', {'source': 'file', 'path': path}))['operationId']
    try:
        def ready():
            reply = json.loads(ctx.cli('editor.inspect', json.dumps({'id': op}))['stdout'])
            return None if reply.get('ok') is False and reply.get('error', {}).get('code') == 'editor_starting' else _result(reply)
        ctx.expect([ctx.wait(ready, 'the editor is ready')[k] for k in ('width', 'height')] == [width, height], 'the editor has the large picture')
        ctx.focus('editor', raise_window=True)
        view, window, canvas = _inspect(ctx, op)['view'], ctx.geometry('editor'), ctx.geometry('editor.canvas')
        ctx.expect(canvas['width'] < width and canvas['height'] < height, 'the picture is larger than the canvas')

        def fits():
            now = _inspect(ctx, op)['view']
            ctx.expect(now['fitted'] and now['zoomPercent'] < 100, 'the editor opens at Fit, below 100%')
        fits()
        ctx.expect(view['propertiesWidth'] > 0 and
                   canvas['x'] + canvas['width'] <= window['x'] + window['width'] - view['propertiesWidth'],
                   'the canvas ends where the properties panel begins')
        _frame(ctx, 'after')
        screen = ctx.target.capture_image(canvas.get('head', 0)).convert('RGB').crop(
            [round(v) for v in (canvas['x'], canvas['y'], canvas['x'] + canvas['width'], canvas['y'] + canvas['height'])])
        near = lambda a, b: max(abs(p - q) for p, q in zip(a, b)) <= 3
        pixels = screen.load()
        # The edges of the picture as it is drawn, found by its own colours.
        drawn = [(x, y) for x in range(0, screen.width, 2) for y in range(0, screen.height, 2) if any(near(pixels[x, y], c) for c in colours)]
        ctx.expect(bool(drawn), 'the picture is on the screen')
        x0, x1 = min(x for x, _ in drawn), max(x for x, _ in drawn)
        y0, y1 = min(y for _, y in drawn), max(y for _, y in drawn)
        ctx.note('drawn %d x %d in a canvas of %d x %d, %s%%' % (x1 - x0, y1 - y0, screen.width, screen.height, view['zoomPercent']))
        ctx.expect(abs((x1 - x0) / (y1 - y0) - width / height) < .02, 'the whole picture is on the screen, in its own shape')
        ctx.expect(x0 > 0 and y0 > 0 and x1 < screen.width - 3 and y1 < screen.height - 3, 'all four edges of the picture are on the screen')
        for index, c in enumerate(colours):
            at = (x0 + (x1 - x0) * (1 + 2 * (index % 2)) // 4, y0 + (y1 - y0) * (1 + 2 * (index // 2)) // 4)
            ctx.expect(near(pixels[at], c), 'each quarter of the picture is where it belongs')
        # A wider panel leaves the canvas less room.
        def narrower():
            ctx.wait(lambda: ctx.geometry('editor.canvas')['width'] <= canvas['width'] - 40, 'a wider properties panel narrows the canvas')
        _each(ctx, lambda: _view(ctx, op, action='propertiesWidth', pixels=view['propertiesWidth'] + 60), narrower)
        _frame(ctx, 'wider-panel')
        _broken(ctx, _actual_size, fits)
        _tell(ctx)
    finally:
        ctx.call('editor.cancel', {'id': op})


@recipe('editor.tool-redact', needs=IMAGE, red=_forget_marks)
def redact(ctx):
    """A drag draws the mark. Drawing over another mark needs Ctrl held: held_modifiers."""
    with _session(ctx) as op:
        _draw(ctx, op)
        _frame(ctx, 'after')
        _marks_in_picture(ctx, op, 'redaction')
        ctx.keys('Ctrl+Z')
        _draw(ctx, op, key='X')
        _marks_in_picture(ctx, op, 'redaction with the key X')


def _select_instead(ctx):
    """Red run: Select is active again, as if the tool's button had done nothing: the drag draws no mark."""
    _view(ctx, ctx._editor, action='tool', tool='select')


def _mark_tool(kind, key, reference):
    @recipe('editor.tool-' + kind, needs=IMAGE, red=_select_instead)
    def draw(ctx):
        """Chosen by its button and again by its key, the tool draws its mark with a drag, and the picture has it."""
        with _session(ctx) as op:
            for chosen_by in (None, key):
                _tool(ctx, op, kind, chosen_by)
                ctx.break_here()
                shape = _drag_mark(ctx, op, kind)
                _frame(ctx, 'by-key' if chosen_by else 'by-button', reference)
                image = _marks_in_picture(ctx, op, kind)
                if kind in ('rectangle', 'ellipse'):
                    x, y = shape['rect'][:2]
                    corner = any(image.getpixel((a, b)) != _fixture_colour(a, b) for a in range(x, x + 4) for b in range(y, y + 4))
                    ctx.expect(corner == (kind == 'rectangle'), 'a rectangle has corners, an ellipse has none')
                ctx.keys('Ctrl+Z')
                ctx.expect(not _inspect(ctx, op)['shapes'], 'undo restores the empty document')
    draw.__name__ = 'tool_' + kind
    return draw


for _kind, _key, _reference in (('arrow', 'A', '22-editor-arrow-style'), ('rectangle', 'R', '26-editor-selected'),
                                ('highlight', 'H', '26-editor-selected'), ('ellipse', 'E', '30d-editor-ellipse')):
    globals()['tool_' + _kind] = _mark_tool(_kind, _key, _reference)


def _drawing_tool(ctx):
    """Red run: a drawing tool is active again, as if Select had never been chosen."""
    _view(ctx, ctx._editor, action='tool', tool='rectangle')


@recipe('editor.tool-select', needs=IMAGE, red=_drawing_tool)
def select_tool(ctx):
    """With Select a drag on the bare picture draws nothing, and a click picks the mark under it."""
    with _session(ctx) as op:
        shape = _draw(ctx, op)
        _tool(ctx, op, 'select')
        _tool(ctx, op, 'select', 'V')
        ctx.break_here()
        ctx.drag(_point(ctx, op, 60, 200), _point(ctx, op, 200, 280))
        ctx.expect(_inspect(ctx, op)['shapes'] == [shape], 'a drag with Select draws nothing')
        ctx.click_at(*_point(ctx, op, 470, 80))
        ctx.expect(_inspect(ctx, op)['view']['selectedShapeId'] == shape['id'], 'a click with Select picks the mark')
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'the picture after using Select')


def _step_numbers(ctx, op):
    return sorted(s['number'] for s in _inspect(ctx, op)['shapes'] if s['kind'] == 'step')


def _two_steps(ctx, op):
    _tool(ctx, op, 'step', 'N')
    for x, y in [(100, 80), (220, 80)]:
        ctx.click_at(*_point(ctx, op, x, y))
    ctx.wait(lambda: _step_numbers(ctx, op) == [1, 2] or None, 'two clicks place steps 1 and 2')


@recipe('editor.tool-step', needs=IMAGE, red=_forget_marks)
def step_tool(ctx):
    """#1362: the tool, by button and by key, drops 1 and then 2."""
    with _session(ctx) as op:
        _tool(ctx, op, 'step')
        _two_steps(ctx, op)
        ctx.expect(_inspect(ctx, op)['view']['nextStepNumber'] == 3, 'Next number follows the highest step')
        _frame(ctx, 'steps', '30-editor-step')
        _marks_in_picture(ctx, op, 'numbered steps')


@recipe('editor.step-number', needs=IMAGE, red=_in_turn)
def step_numbers(ctx):
    """#1362: the field restarts counting at 10, and changes the number of the step that is selected."""
    with _session(ctx) as op:
        def typed(number):
            ctx.click('stepNumber', window='editor')
            ctx.keys('Ctrl+A')
            ctx.type_text(number)
            ctx.keys('Return')
        _two_steps(ctx, op)
        ctx.keys('Escape')
        _each(ctx, lambda: typed('10'),
              lambda: ctx.wait(lambda: _inspect(ctx, op)['view']['nextStepNumber'] == 10 or None, 'typed Next number applies'))
        _each(ctx, lambda: ctx.click_at(*_point(ctx, op, 340, 200)),
              lambda: ctx.wait(lambda: _step_numbers(ctx, op) == [1, 2, 10] or None, 'the next click places step 10'))
        _each(ctx, lambda: typed('47'),   # the step just placed is the selected one
              lambda: ctx.wait(lambda: _step_numbers(ctx, op) == [1, 2, 47] or None, 'the field changes the selected step to 47', timeout=5))
        _frame(ctx, 'steps', '30-editor-step')
        _picture_keeps(ctx, op, 'numbered steps')
    _tell(ctx)


def _colours(image, shape):
    """How many colours the picture has inside this mark."""
    x, y, w, h = shape['rect']
    return len(set(image.crop((x, y, x + w, y + h)).getdata()))


def _smooth_again(ctx):
    """Red run: the mark is an ordinary blur, as if the Pixelate button had done nothing."""
    op = ctx._editor
    shape = _inspect(ctx, op)['shapes'][0]
    _result(ctx.call('editor.apply', {'id': op, 'commands': [
        {'op': 'remove', 'shapeId': shape['id']},
        {'op': 'add', 'shape': {'kind': 'blur', 'rect': shape['rect'], 'strength': shape['strength']}}]}))


@recipe('editor.blur-style', needs=IMAGE, red=_smooth_again)
def pixelate(ctx):
    """#1362: Pixelate is a style of Blur, with the same reversibility warning. Each style is in the saved picture."""
    with _session(ctx) as op:
        _tool(ctx, op, 'blur', 'B')
        ctx.click('blurStylePixelate', window='editor')
        ctx.expect(_inspect(ctx, op)['view']['style']['blurStyle'] == 'pixelate', 'Pixelate style chosen by its button')
        shape = _draw(ctx, op, 'blur')
        ctx.expect(shape.get('style') == 'pixelate', 'the drawn blur is a pixelation')
        _frame(ctx, 'pixelate', '30f-editor-pixelate')
        blocks = _colours(_marks_in_picture(ctx, op, 'pixelation'), shape)
        ctx.expect(4 <= blocks <= 200, 'pixelation leaves flat blocks, not a smooth blur')
        ctx.click('blurStyleBlur', window='editor')
        ctx.expect(_inspect(ctx, op)['shapes'][0].get('style') != 'pixelate', 'Blur turns the selected mark back into a blur')
        smooth = _colours(_marks_in_picture(ctx, op, 'blur'), shape)
        ctx.note('colours in the mark: %d pixelated, %d blurred' % (blocks, smooth))
        ctx.expect(smooth > 200 and smooth > 4 * blocks, 'the saved picture has a smooth blur in place of the blocks')
        _frame(ctx, 'after', '21-editor-blur-warning')


def _sanitized(ctx, shapes, source):
    """Decode the PNG that SOURCE (a quoted path, or - and what is piped in) really holds. Same independent
    pixel oracle as edit_acceptance.py; no preview pixels or source bytes enter receipts."""
    pipe, path = source if isinstance(source, tuple) else ('', source)
    masks = json.dumps([s['rect'] for s in shapes if s['kind'] == 'redact'])
    mask_check = inspect.getsource(redactions_black)
    result = ctx.shell(f'''set -eu
oracle=$(cat <<'ORACLE'
import io, sys
from PIL import Image
{mask_check}
data = sys.stdin.buffer.read() if sys.argv[1] == '-' else open(sys.argv[1], 'rb').read()
image = Image.open(io.BytesIO(data)).convert('RGB')
w, h = image.size
pixels = image.tobytes()
assert (w, h) == (640, 320)
assert redactions_black(w, pixels, {masks})
for x, y, rgb in [(100, 60, [220, 30, 40]), (230, 170, [35, 70, 220]), (330, 290, [235, 190, 20])]:
    i = (y * w + x) * 3
    assert pixels[i:i + 3] == bytes(rgb)
ORACLE
)
{pipe}python3 -c "$oracle" {path}''')
    ctx.expect(result['returncode'] == 0, 'every mask pixel is black and untouched fixture pixels match')


def _paste_tool(ctx):
    return ('wl-paste --type image/png | ' if ctx.profile['session'] == 'wayland'
            else 'xclip -selection clipboard -t image/png -o | ')


def _copy_something_else(ctx):
    """Red run: another program takes the clipboard after put.gd said it had copied."""
    tool = 'wl-copy' if ctx.profile['session'] == 'wayland' else 'xclip -selection clipboard'
    taken = ctx.shell('printf other | ' + tool + ' >/dev/null 2>&1')
    ctx.expect(taken['returncode'] == 0, 'another program took the clipboard')


def _sent_nothing(ctx, op, before):
    """The edit is still open, and neither History nor the operation has a picture."""
    ctx.expect(_inspect(ctx, op)['phase'] == 'editing', 'the edit is still open')
    ctx.expect(not _result(ctx.call('operation.inspect', {'id': op}))['items'] and
               _result(ctx.call('history.list', {'limit': 1})).get('total', 0) == before, 'nothing was uploaded or stored')


def _history_total(ctx):
    return _result(ctx.call('history.list', {'limit': 1})).get('total', 0)


@recipe('editor.copy-image', needs=IMAGE, red=_copy_something_else)
def copy_image(ctx):
    """#1362: the button, and Ctrl+Shift+C, copy the sanitized PNG; the edit stays open and nothing is sent."""
    types = 'wl-paste --list-types' if ctx.profile['session'] == 'wayland' else 'xclip -selection clipboard -t TARGETS -o'
    has_picture = lambda: ctx.shell(types + ' | grep -qx image/png')['returncode'] == 0
    with _session(ctx) as op:
        before = _history_total(ctx)
        _draw(ctx, op)
        for way in ('editorCopyImage', 'Ctrl+Shift+C'):
            _copy_something_else(ctx)
            ctx.expect(not has_picture(), 'the clipboard has no picture yet')
            ctx.click(way, window='editor') if way.startswith('editor') else ctx.keys(way)
            ctx.wait(has_picture, 'the clipboard gets a picture')
            _frame(ctx, 'copied', '30h-editor-image-copied')
            ctx.break_here()
            _sanitized(ctx, _inspect(ctx, op)['shapes'], (_paste_tool(ctx), '-'))
        _sent_nothing(ctx, op, before)


@recipe('editor.tool-blur', needs=IMAGE, red=_forget_marks)
def blur(ctx):
    with _session(ctx) as op:
        shape = _draw(ctx, op, 'blur')
        _frame(ctx, 'after', '21-editor-blur-warning')
        ctx.expect(_colours(_marks_in_picture(ctx, op, 'blur'), shape) > 200, 'the picture under the blur is smeared, not covered')
        _tool(ctx, op, 'blur', 'B')


def _blur_again(ctx):
    """Red run: Blur is the tool again, as if the warning's button had done nothing."""
    _view(ctx, ctx._editor, action='tool', tool='blur')


@recipe('editor.blur-warning', needs=IMAGE, red=_blur_again)
def blur_warning(ctx):
    """The warning's own button leaves the tool that really removes what it covers."""
    with _session(ctx) as op:
        _tool(ctx, op, 'blur')
        _frame(ctx, 'warning', '21-editor-blur-warning')
        ctx.click('text:Switch to Redact', window='editor')
        ctx.break_here()
        _drag_mark(ctx, op, 'redact')
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'redaction')


@recipe('editor.tool-text', 'editor.text-typing', needs=IMAGE, timeout=240, red=_in_turn)
def text_entry(ctx):
    """The button and T choose the tool. Tool letters stay letters while typing, Enter keeps the label, Esc drops it."""
    with _session(ctx) as op:
        labels = lambda: [s['text'] for s in _inspect(ctx, op)['shapes']]
        committed = lambda: ctx.expect(labels() == ['xtract'], 'typed tool letters committed as text')
        suspended = lambda: ctx.expect(_inspect(ctx, op)['view']['tool'] == 'text', 'the typed letters chose no other tool')

        def typed(x, words, *end, frame=None):
            ctx.click_at(*_point(ctx, op, x, 200))
            ctx.type_text(words)
            if frame:
                _frame(ctx, frame, '26i-editor-text-anchor')
            ctx.keys(*end)

        def dropped():
            ctx.wait(lambda: not _inspect(ctx, op)['view']['editingText'], 'Escape closes the field', timeout=5)
            ctx.expect(labels() == ['xtract'], 'Escape drops the label being typed')

        ctx.break_here()
        _each(ctx, lambda: _tool(ctx, op, 'text'), suspended)
        _tool(ctx, op, 'text', 'T')
        if _turning(ctx):
            typed(20, 'xtract', 'Esc')
            _without(ctx, committed, 'Enter')
            _tool(ctx, op, 'text')
            typed(20, 'xtract', 'Return', 'X')   # no field is open any more, so X is a tool key
            _without(ctx, suspended, 'the open field')
            _forget_marks(ctx)
            _tool(ctx, op, 'text')
        typed(20, 'xtract', 'Return', frame='text-anchor')
        committed()
        suspended()
        _tool(ctx, op, 'text')
        if _turning(ctx):
            typed(340, 'left out', 'Return')
            _without(ctx, dropped, 'Escape')
            _undone(ctx)
            _tool(ctx, op, 'text')
        typed(340, 'left out', 'Esc')
        dropped()
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'typed label')
        _without(ctx, lambda: _marks_in_picture(ctx, op, 'no label', lambda: (_forget_marks(ctx), _exported(ctx, op))[1]), 'the label')
        _tell(ctx)


@recipe('editor.key-edit-text', needs=IMAGE, red=_undone)
def edit_text_key(ctx):
    """Enter opens the selected label for editing; it never uploads."""
    with _session(ctx) as op:
        _tool(ctx, op, 'text')
        _place(ctx, op, 'text', 'first words')
        ctx.keys('Return')
        ctx.expect(_inspect(ctx, op)['view']['editingText'], 'Enter edits the selected label')
        ctx.keys('Ctrl+A')
        ctx.type_text('other words')
        ctx.keys('Return')
        ctx.break_here()
        state = _inspect(ctx, op)
        ctx.expect([s['text'] for s in state['shapes']] == ['other words'], 'the label has the new words')
        ctx.expect(state['phase'] == 'editing', 'Enter did not upload')
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'edited label')
        # With nothing selected, and with another mark selected, Enter does nothing at all.
        before = _history_total(ctx)
        ctx.keys('Esc', 'Return')
        ctx.expect(_inspect(ctx, op)['view']['selectedShapeId'] in (None, 0, ''), 'nothing is selected')
        _sent_nothing(ctx, op, before)
        _tool(ctx, op, 'redact', 'X')
        ctx.keys('Insert', 'Return')
        ctx.shell('sleep .5')
        ctx.expect(len(_inspect(ctx, op)['shapes']) == 2 and not _inspect(ctx, op)['view']['editingText'], 'Enter leaves the redaction alone')
        _sent_nothing(ctx, op, before)


@recipe('editor.undo', needs=IMAGE, red=_redone)
def undo(ctx):
    with _session(ctx) as op:
        for way in ('text:Undo (Ctrl+Z)', 'Ctrl+Z'):
            _view(ctx, op, action='place')
            ctx.expect(len(_inspect(ctx, op)['shapes']) == 1, 'there is a mark to undo')
            ctx.click(way, window='editor') if way.startswith('text:') else ctx.keys(way)
            state = _inspect(ctx, op)
            ctx.expect(not state['shapes'] and state['canRedo'], 'Undo takes the mark away')
        _frame(ctx, 'after')
        _marks_in_picture(ctx, op, 'the picture after Undo')


@recipe('editor.redo', needs=IMAGE, red=_undone)
def redo(ctx):
    with _session(ctx) as op:
        _view(ctx, op, action='place')
        first = _inspect(ctx, op)['shapes']
        for way in ('text:Redo (Ctrl+Shift+Z)', 'Ctrl+Y', 'Ctrl+Shift+Z'):
            ctx.keys('Ctrl+Z')
            ctx.expect(not _inspect(ctx, op)['shapes'], 'the mark is undone')
            ctx.click(way, window='editor') if way.startswith('text:') else ctx.keys(way)
            ctx.expect(_inspect(ctx, op)['shapes'] == first, 'Redo brings the mark back')
        _frame(ctx, 'after')
        _marks_in_picture(ctx, op, 'redone mark')


@recipe('editor.place-mark', needs=IMAGE, red=_in_turn)
def place_mark(ctx):
    """The button, and Insert, put a mark in the middle; with Text the button starts a label."""
    with _session(ctx) as op:
        def placed(how):
            shapes = _inspect(ctx, op)['shapes']
            ctx.expect(len(shapes) == 1, how + ' places a mark')
            x, y, w, h = shapes[0]['rect']
            ctx.expect(abs(x + w / 2 - 320) <= 1 and abs(y + h / 2 - 160) <= 1, 'the mark is in the middle of the picture')
        _tool(ctx, op, 'text')
        _each(ctx, lambda: ctx.click('placeMark', window='editor'),
              lambda: ctx.wait(lambda: _inspect(ctx, op)['view']['editingText'], 'the button starts a label'))
        ctx.type_text('placed')
        ctx.keys('Return')
        ctx.expect([s.get('text') for s in _inspect(ctx, op)['shapes']] == ['placed'], 'the label has the typed word')
        ctx.keys('Ctrl+Z')
        _tool(ctx, op, 'redact', 'X')
        _each(ctx, lambda: ctx.keys('Insert'), lambda: placed('Insert'))
        ctx.keys('Ctrl+Z')
        _each(ctx, lambda: ctx.click('placeMark', window='editor'), lambda: placed('the button'))
        _frame(ctx, 'after')
        _picture_keeps(ctx, op, 'placed mark')
    _tell(ctx)


@recipe('editor.remove-mark', needs=IMAGE, red=_undone)
def remove_mark(ctx):
    with _session(ctx) as op:
        for way in ('Delete', 'Backspace', 'text:Remove mark'):
            _view(ctx, op, action='place')
            ctx.click_at(*_point(ctx, op, 320, 160))
            ctx.expect(len(_inspect(ctx, op)['shapes']) == 1, 'there is a selected mark')
            ctx.click(way, window='editor') if way.startswith('text:') else ctx.keys(way)
            ctx.expect(not _inspect(ctx, op)['shapes'], 'the selected mark is removed')
        _frame(ctx, 'after')
        _marks_in_picture(ctx, op, 'the picture without the mark')


@recipe('editor.mouse-move-mark', needs=IMAGE, timeout=240, red=_in_turn)
def move_by_mouse(ctx):
    """A drag moves a mark, also with a drawing tool; a drag on a label's corner scales its text."""
    with _session(ctx) as op:
        shape = _draw(ctx, op)
        rx, ry, rw, rh = shape['rect']
        _tool(ctx, op, 'text', 'T')
        _place(ctx, op, 'text', 'resize')
        x, y, w, h = _inspect(ctx, op)['view']['geometry']
        font = _inspect(ctx, op)['shapes'][-1]['fontPixels']
        _each(ctx, lambda: ctx.drag(_point(ctx, op, x+w-1, y+h-1), _point(ctx, op, x+w+20, y+h+10)),
              lambda: ctx.expect(_inspect(ctx, op)['shapes'][-1]['fontPixels'] > font, 'text corner drag scales the label'))
        _frame(ctx, 'text-scaled', '26-editor-selected')
        _tool(ctx, op, 'rectangle', 'R')
        slack = math.ceil(100 / _inspect(ctx, op)['view']['zoomPercent']) + 1

        def moves():
            moved = _inspect(ctx, op)['shapes']
            ctx.expect(len(moved) == 2 and moved[0]['rect'][2:] == [rw, rh] and
                       abs(moved[0]['rect'][0]-rx-30) <= slack and abs(moved[0]['rect'][1]-ry-20) <= slack,
                       'the drag moves the mark and draws no other')
        _each(ctx, lambda: ctx.drag(_point(ctx, op, 470, 60), _point(ctx, op, 500, 80)), moves)
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'moved mark and scaled label')
        _tell(ctx)


ARROWS = (('Right', 1, 0), ('Left', -1, 0), ('Down', 0, 1), ('Up', 0, -1))


def _by_arrows(ctx, read, what, change, held=''):
    """All four arrows, alone and with Ctrl, change what READ gives by 1 and by 10; it ends 11 px to the right and below."""
    now = read()
    # Right by one: a red run that leaves out presses looks for it before the first.
    _without(ctx, lambda: ctx.expect(read() == change(now, 1, 0), 'an arrow key changes the ' + what))
    for prefix, step in ((held, 1), ('Ctrl+' + held, 10)):
        for key, dx, dy in ARROWS + ARROWS[::2]:
            ctx.keys(prefix + key)
            now = change(now, dx * step, dy * step)
            ctx.expect(read() == now, '%s%s changes the %s by %d' % (prefix, key, what, step))


def _nudged(ctx, read, what):
    _by_arrows(ctx, read, what, lambda r, dx, dy: [r[0] + dx, r[1] + dy, *r[2:]])


@recipe('editor.key-nudge', needs=IMAGE, timeout=240, red=_in_turn)
def nudge(ctx):
    """Arrows move the crop or the selected mark by 1 px, with Ctrl by 10 px."""
    with _session(ctx) as op:
        ctx.break_here()
        rx, ry, rw, rh = _draw(ctx, op)['rect']
        _tool(ctx, op, 'crop', 'C')
        ctx.drag(_point(ctx, op, 40, 40), _point(ctx, op, 500, 240))
        _nudged(ctx, lambda: _inspect(ctx, op)['view']['geometry'], 'crop')
        ctx.keys('Esc')
        _tool(ctx, op, 'select', 'V')
        ctx.click_at(*_point(ctx, op, 470, 80))
        _nudged(ctx, lambda: _inspect(ctx, op)['shapes'][0]['rect'], 'mark')
        ctx.expect(_inspect(ctx, op)['shapes'][0]['rect'] == [rx+11, ry+11, rw, rh], 'the mark ends 11 pixels to the right and below')
        _frame(ctx, 'after', '26-editor-selected')
        _picture_keeps(ctx, op, 'nudged mark', breaks=_undone)
    _tell(ctx)


@recipe('editor.key-resize', needs=IMAGE, timeout=240, red=_in_turn)
def resize_by_keys(ctx):
    """Shift+arrows: a label's text size, an arrow's head, a mark's right and bottom edges."""
    with _session(ctx) as op:
        ctx.break_here()
        rx, ry, rw, rh = _draw(ctx, op)['rect']
        _tool(ctx, op, 'text', 'T')
        _place(ctx, op, 'text', 'resize')
        mark = lambda index, field: lambda: _inspect(ctx, op)['shapes'][index][field]
        _by_arrows(ctx, mark(-1, 'fontPixels'), "label's text size", lambda size, dx, dy: size + dx + dy, 'Shift+')
        _tool(ctx, op, 'arrow', 'A')
        ctx.keys('Insert')   # after its Place button the keys stay with that button
        arrow = _inspect(ctx, op)['shapes'][-1]
        ctx.expect(arrow['kind'] == 'arrow', 'Insert places an arrow')
        _by_arrows(ctx, mark(-1, 'to'), "arrow's head", lambda to, dx, dy: [to[0] + dx, to[1] + dy], 'Shift+')
        ctx.expect(mark(-1, 'from')() == arrow['from'], "the arrow's other end stays")
        _tool(ctx, op, 'select', 'V')
        ctx.click_at(*_point(ctx, op, 540, 60))
        _by_arrows(ctx, mark(0, 'rect'), 'mark', lambda r, dx, dy: [r[0], r[1], r[2] + dx, r[3] + dy], 'Shift+')
        ctx.expect(mark(0, 'rect')() == [rx, ry, rw+11, rh+11], 'Shift arrows move the right and bottom edges')
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'resized marks')
        _tell(ctx)


def _other_selected(ctx):
    """Red run: the other mark is the selected one, as if the last key had done nothing."""
    _view(ctx, ctx._editor, action='selectPrevious')


def _two_marks(ctx, op):
    """A redaction and, selected, a highlight."""
    _draw(ctx, op)
    _tool(ctx, op, 'highlight', 'H')
    ctx.keys('Insert')
    ids = [s['id'] for s in _inspect(ctx, op)['shapes']]
    ctx.expect(len(ids) == 2 and _inspect(ctx, op)['view']['selectedShapeId'] == ids[1], 'two marks, the second selected')
    return ids


@recipe('editor.key-next-mark', needs=IMAGE, red=_other_selected)
def next_mark(ctx):
    with _session(ctx) as op:
        _two_marks(ctx, op)
        _tool(ctx, op, 'rectangle', 'R')
        ctx.keys('Insert')
        ids = [s['id'] for s in _inspect(ctx, op)['shapes']]
        ctx.expect(len(ids) == 3 and _inspect(ctx, op)['view']['selectedShapeId'] == ids[2], 'three marks, the last selected')
        # Three marks, so that next and previous are not the same mark.
        for key, index in ((']', 0), (']', 1), ('[', 0), ('[', 2), ('[', 1), (']', 2), (']', 0)):
            ctx.keys(key)
            ctx.expect(_inspect(ctx, op)['view']['selectedShapeId'] == ids[index], '%s selects mark %d' % (key, index + 1))
        ctx.break_here()
        ctx.keys('Delete')
        ctx.expect([s['id'] for s in _inspect(ctx, op)['shapes']] == ids[1:], 'Delete removes the mark the key selected')
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'the marks that were not selected')


@recipe('editor.key-deselect', needs=IMAGE, timeout=240, red=_in_turn)
def deselect(ctx):
    with _session(ctx) as op:
        ids = _two_marks(ctx, op)
        _tool(ctx, op, 'crop', 'C')
        ctx.drag(_point(ctx, op, 40, 40), _point(ctx, op, 500, 240))
        ctx.expect(_inspect(ctx, op)['view']['cropPending'], 'a crop is drafted')

        def cancelled():
            state = _inspect(ctx, op)
            ctx.expect(not state['view']['cropPending'] and state['crop'] == [0, 0, 640, 320], 'Escape cancels the crop')
        _each(ctx, lambda: ctx.keys('Esc'), cancelled)
        _tool(ctx, op, 'select', 'V')
        ctx.click_at(*_point(ctx, op, 470, 60))
        ctx.expect(_inspect(ctx, op)['view']['selectedShapeId'] == ids[0], 'the mark is selected')

        def kept():
            ctx.keys('Delete')
            ctx.expect([s['id'] for s in _inspect(ctx, op)['shapes']] == ids, 'nothing is selected, so Delete removes nothing')
        if _turning(ctx):
            _without(ctx, kept, 'Escape')
            _undone(ctx)
            ctx.click_at(*_point(ctx, op, 470, 60))
        ctx.keys('Esc')
        kept()
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'both marks')
        _tell(ctx)


@recipe('editor.marks-stay-on-image', needs=IMAGE, timeout=300, red=_in_turn)
def marks_on_image(ctx):
    """A mark dragged, resized or drawn far past the edge stops at the edge; the edge a crop left outside stays where it was."""
    with _session(ctx) as op:
        _, _, w, h = _draw(ctx, op)['rect']
        canvas = ctx.geometry('editor.canvas')
        bottom = canvas['y'] + canvas['height'] - 3
        first = lambda: _inspect(ctx, op)['shapes'][0]['rect']
        _each(ctx, lambda: ctx.drag(_point(ctx, op, 470, 80), (canvas['x'] + canvas['width'] - 3, bottom)),
              lambda: ctx.expect(first() == [640 - w, 320 - h, w, h], 'the dragged mark stops in the corner'))
        corner = _point(ctx, op, 640 - w, 320 - h)
        _each(ctx, lambda: ctx.drag(corner, (canvas['x'] + 3, canvas['y'] + 3)),
              lambda: ctx.expect(first() == [0, 0, 640, 320], 'the resized mark stops at the edges'))
        _frame(ctx, 'resized', '26-editor-selected')
        ctx.drag(_point(ctx, op, 0, 0), corner)
        ctx.expect(all(abs(a - b) <= 1 for a, b in zip(first(), [640 - w, 320 - h, w, h])), 'its corner comes back in')
        _tool(ctx, op, 'rectangle', 'R')
        def drawn():
            mark = _inspect(ctx, op)['shapes'][-1]
            ctx.expect(mark['kind'] == 'rectangle' and mark['rect'][0] == 0 and mark['rect'][1] + mark['rect'][3] == 320,
                       'the drawn mark stops at the edges')
        _each(ctx, lambda: ctx.drag(_point(ctx, op, 60, 250), (canvas['x'] + 3, bottom)), drawn)
        _frame(ctx, 'after', '26-editor-selected')
        ctx.expect(all(s['rect'][0] >= 0 and s['rect'][1] >= 0 and s['rect'][0] + s['rect'][2] <= 640
                       and s['rect'][1] + s['rect'][3] <= 320 for s in _inspect(ctx, op)['shapes']), 'every mark is on the picture')
        _picture_keeps(ctx, op, 'marks at the edges')
    with _session(ctx) as op:
        # A crop leaves the mark partly outside: it may come back in, but goes no farther out.
        x, y, w, h = _draw(ctx, op)['rect']
        _result(ctx.call('editor.apply', {'id': op, 'commands': [{'op': 'crop', 'rect': [0, 0, x + w // 2, 320]}]}))
        _view(ctx, op, action='fit')
        _tool(ctx, op, 'select', 'V')
        rect = lambda: _inspect(ctx, op)['shapes'][0]['rect']
        canvas = ctx.geometry('editor.canvas')
        start = _point(ctx, op, x + 60, y + 60)
        def farther_out(ctx):
            mark = _inspect(ctx, op)['shapes'][0]['id']
            _result(ctx.call('editor.apply', {'id': op, 'commands': [{'op': 'update', 'shapeId': mark, 'shape': {'rect': [x + 20, y, w, h]}}]}))
        ctx.drag(start, (canvas['x'] + canvas['width'] - 3, start[1]))
        _broken_and_back(ctx, op, lambda: ctx.expect(rect() == [x, y, w, h], 'a drag to the outside leaves the mark where it was'), farther_out)
        _each(ctx, lambda: ctx.drag(start, (start[0] - 60, start[1])),
              lambda: ctx.expect(rect()[0] < x and rect()[1:] == [y, w, h], 'a drag to the inside moves it, and it keeps its size'))
        left, top, wide, high = rect()
        ctx.expect(left + wide > x + w // 2, 'the mark is still partly outside the crop')
        _each(ctx, lambda: ctx.drag(_point(ctx, op, left, top + high - 1), (canvas['x'] + 3, canvas['y'] + canvas['height'] - 3)),
              lambda: ctx.expect(rect() == [0, top, left + wide, 320 - top],
                                 'the resized corner stops at the edges, and the edge outside the crop stays where it was'))
        _frame(ctx, 'cropped', '26-editor-selected')
        _result(ctx.call('editor.apply', {'id': op, 'commands': [{'op': 'resetCrop'}]}))
        _picture_keeps(ctx, op, 'the mark after the crop was taken back')
    _tell(ctx)


def _draft_crop(ctx, op, key=None):
    _tool(ctx, op, 'crop', key)
    return _crop_drag(ctx, op)


def _crop_drag(ctx, op):
    ctx.drag(_point(ctx, op, 40, 40), _point(ctx, op, 600, 280))
    state = _inspect(ctx, op)
    ctx.expect(state['view']['cropPending'] and state['crop'] == [0, 0, 640, 320], 'crop draft does not change output')
    return state['view']['geometry']


def _crop_fields(ctx):
    """The four numbers under Crop area, as a person reads them."""
    texts = [ctx.accessible({'owned': True, 'name': name + ' in image pixels', 'visible': True, 'showing': True})[0]['text']
             for name in ('X position', 'Y position', 'Width', 'Height')]
    return [int(text.split()[0]) for text in texts]


@recipe('editor.tool-crop', 'editor.apply-crop', needs=IMAGE, timeout=240, red=_in_turn)
def crop(ctx):
    """The Crop button and C draft an area, Apply crop and Return cut the picture to it."""
    with _session(ctx) as op:
        def applied():
            ctx.expect(_inspect(ctx, op)['crop'] == draft, 'the crop is the drafted area')

        def cut(save=None):
            image = _saved(ctx, op, save)
            x, y, w, h = draft
            ctx.expect(image.size == (w, h), 'the saved picture has the cropped size')
            ctx.expect(all(image.getpixel((a, b)) == _fixture_colour(x + a, y + b)
                           for a in range(0, w, 7) for b in range(0, h, 7)), 'the saved picture is the cropped part')
        ctx.break_here()
        _view(ctx, op, action='tool', tool='select')
        _without(ctx, lambda: _crop_drag(ctx, op), 'the Crop tool')
        dragged = draft = _draft_crop(ctx, op)
        fields = _crop_fields(ctx)
        _frame(ctx, 'draft', '23-editor-crop')
        _each(ctx, lambda: ctx.click('applyCrop', window='editor'), applied)
        ctx.keys('Ctrl+Z')
        draft = _draft_crop(ctx, op, 'C')
        _each(ctx, lambda: ctx.keys('Return'), applied)
        ctx.expect(_inspect(ctx, op)['phase'] == 'editing', 'Return applies crop without submitting')
        _frame(ctx, 'after', '23-editor-crop')
        cut()
        _broken(ctx, _forget_crop, cut)
        _tell(ctx)
        ctx.expect(fields == dragged, 'the four Crop fields show the dragged area', issue=2857)


def _cropped_anyway(ctx):
    """Red run: the crop that was cancelled is applied."""
    _result(ctx.call('editor.apply', {'id': ctx._editor, 'commands': [{'op': 'crop', 'rect': [40, 40, 560, 240]}]}))


@recipe('editor.cancel-crop', needs=IMAGE, red=_cropped_anyway)
def cancel_crop(ctx):
    with _session(ctx) as op:
        _draft_crop(ctx, op)
        _frame(ctx, 'draft', '23-editor-crop')
        ctx.click('cancelCrop', window='editor')
        ctx.expect(not _inspect(ctx, op)['view']['cropPending'], 'Cancel crop clears draft')
        _frame(ctx, 'after', '23-editor-crop')
        _marks_in_picture(ctx, op, 'the whole picture')


def _click_editor_text(ctx, name, roles):
    # AT-SPI may expose a same-label tooltip/text child. Resolve one enabled
    # owned interactive node, then use the editor's guarded pointer API.
    owner = ctx.geometry('editor')
    nodes = ctx.accessible({'owned':True, 'name':name, 'visible':True, 'showing':True})
    nodes = [n for n in nodes if n.get('enabled') and n.get('role') in roles and
             not n.get('popup') and n.get('rect') and min(n['rect'][2:]) > 0 and
             (not owner.get('pid') or n.get('pid')==owner['pid'])]
    if len(nodes) != 1:
        ctx.blocked('Editor control '+name+' needs one owned enabled '+str(roles)+' node, without tooltip duplicates', issue=CORE_ISSUE)
    x,y,w,h = nodes[0]['rect']
    x,y = x+w/2,y+h/2
    if not (owner['x'] <= x < owner['x']+owner['width'] and owner['y'] <= y < owner['y']+owner['height']):
        ctx.blocked('Editor control '+name+' is outside its owned window', issue=CORE_ISSUE)
    scale = owner.get('scale', 1)
    ctx.click_at(round((x-owner.get('screen_x',0))*scale),
                 round((y-owner.get('screen_y',0))*scale),head=owner.get('head',0))


def _click_keyboard_help(ctx):
    _click_editor_text(ctx, 'Keyboard help', ('push button','toggle button','check box'))


GEOMETRY = ('X position', 'Y position', 'Width', 'Height')


def _stepper(ctx, name, up):
    """A real click on the + or the - at the right end of one of the four fields; they have no name of their own."""
    node, = [n for n in ctx.accessible({'owned': True, 'name': name + ' in image pixels', 'visible': True, 'showing': True})
             if n.get('rect') and n['rect'][2] > 100]
    owner = ctx.geometry('editor')
    x, y, w, h = node['rect']
    scale = owner.get('scale', 1)
    ctx.click_at(round((x + w - (17 if up else 49) - owner.get('screen_x', 0)) * scale),
                 round((y + h / 2 - owner.get('screen_y', 0)) * scale), head=owner.get('head', 0))


@recipe('editor.geometry', needs=IMAGE, red=_undone)
def properties(ctx):
    """The four fields take a typed number, and their + and - change it by one."""
    with _session(ctx) as op:
        ctx.click('placeMark', window='editor')
        ctx.click('text:Position and size', window='editor')
        ctx.wait(lambda: _inspect(ctx, op)['view']['geometryDetails']['open'], 'geometry disclosure opens')
        rect = lambda: _inspect(ctx, op)['shapes'][0]['rect']
        for control, value in zip(GEOMETRY, ('30', '40', '100', '80')):
            ctx.click('text:'+control+' in image pixels', window='editor')
            ctx.keys('Ctrl+A'); ctx.type_text(value); ctx.keys('Return')
        ctx.break_here()
        ctx.wait(lambda: rect() == [30,40,100,80], 'the typed numbers move and size the mark')
        wanted = [30, 40, 100, 80]
        for index, control in enumerate(GEOMETRY):
            for up in (True, True, False):
                _stepper(ctx, control, up)
                wanted[index] += 1 if up else -1
                ctx.wait(lambda: rect() == wanted, '%s of %s' % ('+' if up else '-', control), timeout=5)
        _frame(ctx, 'geometry', '26h-editor-geometry-expanded')
        ctx.expect(rect() == [31, 41, 101, 81], 'every field ends one higher')
        _marks_in_picture(ctx, op, 'typed and stepped position and size')


@recipe('editor.keyboard-help', needs=IMAGE, red=_close_help)
def keyboard_help(ctx):
    with _session(ctx) as op:
        ctx.click('placeMark', window='editor')
        ctx.click('text:Position and size', window='editor')
        ctx.wait(lambda: _inspect(ctx, op)['view']['geometryDetails']['open'], 'geometry disclosure opens')
        _frame(ctx, 'geometry-expanded', '26h-editor-geometry-expanded')
        # Keep the disclosure inside the actual scroll viewport (#789).
        ctx.click('text:Position and size', window='editor')
        ctx.wait(lambda: not _inspect(ctx, op)['view']['geometryDetails']['open'], 'geometry disclosure collapses')
        _click_keyboard_help(ctx)
        ctx.wait(lambda: _inspect(ctx, op)['view']['keyboardHelp']['open'], 'keyboard help expands')
        _frame(ctx, 'help', '26d-editor-keyboard-help')
        ctx.break_here()
        ctx.wait(lambda: ctx.accessible({'owned': True, 'name': 'Cycle marks*', 'visible': True, 'showing': True}),
                 'the list of keys is on the screen', timeout=5)
        _click_keyboard_help(ctx)
        ctx.wait(lambda: not _inspect(ctx, op)['view']['keyboardHelp']['open'], 'keyboard help collapses')
        _frame(ctx, 'after', '26-editor-selected')


def _saved_gone(ctx):
    """Red run: the picture is no longer where the editor said it would go."""
    ctx.expect(ctx.shell('rm -- ' + shlex.quote(ctx._saved_at))['returncode'] == 0, 'the saved picture was removed')


@recipe('editor.destination', needs=IMAGE, destinations=('local',), red=_in_turn)
def destination(ctx):
    """The line names the destination and how it is shared, and opens in full; with the local archive Upload saves there and nowhere else."""
    server = ctx.fixture('loopback-s3')
    def goes_to(edit):
        current = ctx.call('settings.get')
        ctx.call('settings.patch', {'expectedRevision': current['metadata']['acceptedRevision'], 'patch': {'actions': {'edit': edit}}})
    before = {k: v for k, v in ctx.call('settings.get')['document']['actions']['edit'].items() if k in ('destination', 'profileId')}
    def says():
        shown = ctx.wait(lambda: _inspect(ctx, op)['view']['destination'], 'the editor has a destination')
        _words(ctx, 'destination', shown)
        mode = _on_screen(ctx, 'editorSharingMode')
        ctx.expect(shown['sharingMode'] == 'Shared link' and mode and mode['name'] == 'Shared link' and _on_screen(ctx, 'editorDestination')
                   and 'local archive' not in shown['text'], 'the line names the server and says that the link is shared')
    ctx.break_here()
    with _session(ctx) as op:
        _without(ctx, says, 'the server')
    goes_to({'destination': 'upload', 'profileId': server['profile_id']})
    with _session(ctx) as op:
        says()
        _frame(ctx, 'server')
    goes_to(before)
    with _session(ctx) as op:
        text = _inspect(ctx, op)['view']['destination']['text']
        ctx.expect('local archive' in text, 'the line says the picture is saved to the local archive')
        shown = lambda: len(ctx.accessible({'owned': True, 'name': text, 'visible': True, 'showing': True}))
        before = shown()
        # Qt 6.4 exposes the revealable label as "push button"; Qt 6.10
        # reports the same QAccessible::Button as "button".
        _each(ctx, lambda: _click_editor_text(ctx, text, ('push button', 'button')),
              lambda: ctx.wait(lambda: shown() > before, 'a click opens the line in full'))
        ctx.frame('in-full')
        ctx.keys('Esc')   # a click elsewhere would only close the full line
        ctx.wait(lambda: shown() == before, 'Escape closes the full line')
        ctx.focus('editor', raise_window=False)
        _frame(ctx, 'after')
        def archived():
            item = _completed(ctx, op)['items'][0]
            archive = ctx.call('settings.get')['document']['archive']['root']
            ctx._saved_at = item['local']['path']
            ctx.expect(item['uploadStatus'] == 'local_only' and ctx._saved_at.startswith(archive + '/')
                       and ctx.shell('test -s ' + shlex.quote(ctx._saved_at))['returncode'] == 0,
                       'the picture is in the local archive and was not uploaded')
        _each(ctx, lambda: ctx.click('editorUpload', window='editor'), archived)
        _broken(ctx, _saved_gone, archived)
    _tell(ctx)


def _shown(ctx, op, what, breaks=False):
    ctx.shell('sleep .4')   # a menu fades away over the canvas
    _view_on_screen(ctx, op, what, breaks)


@recipe('editor.zoom', needs=IMAGE, red=_forget_view)
def zoom_pan(ctx):
    with _session(ctx) as op:
        for row, percent in enumerate((None, 50, 100, 200), 1):
            ctx.click('text:Zoom', window='editor')
            if percent == 200:
                _frame(ctx, 'menu', '26f-editor-zoom-menu')
            # Row by row with the keyboard: a menu in its own popup has no place in the window's tree.
            ctx.keys(*['Down'] * row, 'Return')
            ctx.wait(lambda: (lambda v: v['zoomPercent'] == percent if percent else v['fitted'])(_inspect(ctx, op)['view']),
                     'the menu sets ' + (str(percent) + '%' if percent else 'Fit'))
            if not percent:
                _shown(ctx, op, 'the screen shows the whole picture after Fit')
                _view(ctx, op, action='zoom', percent=300)
            else:
                _shown(ctx, op, 'the screen shows the picture at %d%%' % percent, breaks=percent == 200)
        for row, larger in ((5, True), (6, False)):
            before = _inspect(ctx, op)['view']['zoomPercent']
            ctx.click('text:Zoom', window='editor')
            ctx.keys(*['Down'] * row, 'Return')
            ctx.wait(lambda: (_inspect(ctx, op)['view']['zoomPercent'] > before) is larger
                     and _inspect(ctx, op)['view']['zoomPercent'] != before, 'the menu zooms ' + ('in' if larger else 'out'))
            _shown(ctx, op, 'the screen shows the picture zoomed ' + ('in' if larger else 'out'))
        # Verify the editor has regained native focus after menu dismissal.
        # Keep the Zoom button's child focus so Ctrl+1 still proves the
        # documented window shortcut, rather than requiring canvas focus.
        ctx.focus('editor', raise_window=False)
        ctx.keys('Ctrl+1')
        ctx.wait(lambda: _inspect(ctx, op)['view']['zoomPercent'] == 100, 'actual size shortcut')
        ctx.keys('Ctrl+=')
        ctx.wait(lambda: _inspect(ctx, op)['view']['zoomPercent'] > 100, 'zoom in shortcut')
        _shown(ctx, op, 'the screen shows the picture enlarged')
        ctx.keys('Ctrl+-','Ctrl+0')
        ctx.wait(lambda: _inspect(ctx, op)['view']['fitted'], 'Fit shortcut')
        _frame(ctx, 'after', '26-editor-selected')


@recipe('editor.key-pan-alt', needs=IMAGE, red=_forget_view)
def key_pan(ctx):
    with _session(ctx) as op:
        _tool(ctx, op, 'select', 'V')
        _view(ctx, op, action='zoom', percent=400)
        # 32 and 128 screen pixels are 8 and 32 picture pixels at 400%.
        for prefix, step in (('Alt+', 8), ('Alt+Shift+', 32)):
            for key, dx, dy in (('Left', 1, 0), ('Right', -1, 0), ('Up', 0, 1), ('Down', 0, -1), ('Up', 0, 1)):
                before = _inspect(ctx, op)['view']['visibleRect']
                ctx.keys(prefix + key)
                ctx.wait(lambda: (lambda now: abs(now[0] - before[0] - dx * step) <= 1 and abs(now[1] - before[1] - dy * step) <= 1)(
                    _inspect(ctx, op)['view']['visibleRect']), '%s%s pans by %d screen pixels' % (prefix, key, step * 4), timeout=5)
        _frame(ctx, 'after', '26-editor-selected')
        _view_on_screen(ctx, op, 'the screen shows the canvas moved by the Alt arrows')


def _mapped_window(ctx, role, description):
    def mapped():
        try:
            return ctx.geometry(role)
        except RecipeBlocked:
            return None
    return ctx.wait(mapped, description)


def _discard_ready(ctx):
    _mapped_window(ctx, 'editorDiscard', 'discard confirmation mapped by the window manager')
    ctx.focus('editorDiscard', raise_window=False)


def _closed(ctx):
    try:
        ctx.geometry('editor')
    except RecipeBlocked:
        return True
    return False


@recipe('confirm.editor-discard', needs=IMAGE, red=_in_turn)
def discard(ctx):
    """With edits, Cancel asks. Escape and Keep editing keep the edit; Discard edits closes it and stores nothing."""
    with _session(ctx) as op:
        ctx.click('placeMark', window='editor')
        shapes = _inspect(ctx, op)['shapes']
        ctx.expect(len(shapes) == 1, 'there is an edit to lose')
        def ask():
            _each(ctx, lambda: ctx.click('editorCancel', window='editor'),
                  lambda: ctx.wait(lambda: _inspect(ctx, op)['view']['discardConfirmation']['open'], 'Cancel asks before the edit is lost'))
            _discard_ready(ctx)
        def kept(how):
            ctx.wait(lambda: not _inspect(ctx, op)['view']['discardConfirmation']['open'] and _gone(ctx, 'editorDiscard'), how + ' closes the question')
            ctx.expect(_inspect(ctx, op)['shapes'] == shapes, how + ' keeps the mark')
        ask()
        ctx.frame('question', window='editorDiscard', reference='19-editor-discard-confirm')
        _each(ctx, lambda: ctx.keys('Esc'), lambda: kept('Escape'))
        ask()
        _each(ctx, lambda: ctx.click('text:Keep editing', window='editorDiscard'), lambda: kept('Keep editing'))
        _broken_and_back(ctx, op, lambda: kept('Keep editing'))
        _frame(ctx, 'after')
        ask()
        stored = _stored(ctx)
        _each(ctx, lambda: ctx.click('confirmDiscard', window='editorDiscard'), lambda: _dropped(ctx, op, stored, 'the discarded edit'))
        ctx.frame('closed')
    _tell(ctx)


HIDDEN = 'private words 4711'


def _hiding_image(ctx):
    """The test picture with a comment, EXIF with a place, and a colour profile that names someone. Returns its path."""
    from PIL import ImageCms, PngImagePlugin
    from tools.lab.surface_driver.catalog import image_modules
    Image = image_modules()[0]
    read = ctx.shell('base64 -w0 -- ' + shlex.quote(ctx.fixture('image')['path']))
    picture = Image.open(io.BytesIO(base64.b64decode(read['stdout'])))
    words, exif, data = PngImagePlugin.PngInfo(), Image.Exif(), io.BytesIO()
    words.add_text('Comment', HIDDEN)
    exif[0x010e], exif[0x8825] = HIDDEN, {1: 'N', 2: (12.0, 34.0, 56.0), 3: 'E', 4: (12.0, 34.0, 56.0)}
    picture.save(data, 'PNG', pnginfo=words, exif=exif, icc_profile=ImageCms.ImageCmsProfile(ImageCms.createProfile('sRGB')).tobytes())
    path = _copy_path(ctx)
    wrote = ctx.shell('base64 -d > ' + shlex.quote(path) + ' <<< ' + base64.b64encode(data.getvalue()).decode())
    ctx.expect(wrote['returncode'] == 0, 'the picture with hidden words is there')
    return path


def _nothing_hidden(ctx, path):
    """The PNG at PATH has only what draws it: no text, EXIF, colour profile or time."""
    read = ctx.shell('base64 -w0 -- ' + shlex.quote(path))
    ctx.expect(read['returncode'] == 0, 'the picture can be read')
    data, at, blocks = base64.b64decode(read['stdout']), 8, []
    while at + 8 <= len(data):
        blocks.append(data[at + 4:at + 8].decode('latin-1'))
        at += 12 + int.from_bytes(data[at:at + 4], 'big')
    _words(ctx, 'blocks-in-the-file', blocks)
    ctx.expect(blocks[-1:] == ['IEND'] and at == len(data) and HIDDEN.encode() not in data
               and set(blocks) <= {'IHDR', 'PLTE', 'tRNS', 'sRGB', 'gAMA', 'cHRM', 'pHYs', 'sBIT', 'IDAT', 'IEND'},
               'the picture has no comment, EXIF or colour profile in it')


@recipe('editor.upload', needs=IMAGE, destinations=('local',), timeout=300, red=_in_turn)
def upload(ctx):
    """The button, and Ctrl+Return, send one picture; what the server has carries the redaction and none of the original's hidden words."""
    server = ctx.fixture('loopback-s3')
    current = ctx.call('settings.get')
    ctx.call('settings.patch', {'expectedRevision': current['metadata']['acceptedRevision'],
                                'patch': {'actions': {'edit': {'destination': 'upload', 'profileId': server['profile_id']}}}})
    ctx.break_here()
    original = _hiding_image(ctx)
    for way in ('editorUpload', 'Ctrl+Return'):
        with _session(ctx, path=original) as op:
            _draw(ctx, op)
            _frame(ctx, 'marked')
            marks, sent, got = _inspect(ctx, op)['shapes'], _written(ctx, server), []
            def send():
                ctx.click(way, window='editor') if way.startswith('editor') else ctx.keys(way)
                item = _completed(ctx, op)['items'][0]
                ctx.expect(item['uploadStatus'] == 'uploaded', 'the picture was uploaded')
                row = next(r for r in _result(ctx.call('history.list', {'limit': 5}))['records'] if r.get('operationId') == op)
                link = _result(ctx.call('history.detail', {'id': row['id']}))['link']
                path = _copy_path(ctx)
                read = ctx.shell('python3 -c ' + shlex.quote('import sys,urllib.request;open(sys.argv[2],"wb").write(urllib.request.urlopen(sys.argv[1],timeout=10).read())')
                                 + ' ' + shlex.quote(link) + ' ' + shlex.quote(path))
                ctx.expect(read['returncode'] == 0, 'the link gives the picture the server has')
                got.append(path)
                return path
            one = lambda: ctx.expect(_written(ctx, server) == sent + 1, 'one file was sent, nothing else')
            _without(ctx, one, 'the upload')
            _broken(ctx, _forget_marks, lambda: _marks_in_picture(ctx, op, 'the picture on the server', send, marks))
            one()
            # Red: the server's picture is the original, as if put.gd had passed it on.
            _broken(ctx, lambda ctx: got.append(original), lambda: _nothing_hidden(ctx, got[-1]))
            ctx.wait(lambda: _closed(ctx), 'the editor window is gone')
            ctx.frame('after')
    _tell(ctx)


def _written(ctx, server):
    """How many files the storage server was sent."""
    read = ctx.shell('python3 -c ' + shlex.quote('import json,sys,urllib.request;print(sum(e["method"] in ("PUT","POST") for e in json.load(urllib.request.urlopen(sys.argv[1],timeout=10))))')
                     + ' ' + shlex.quote('http://127.0.0.1:%d/__events' % server['port']))
    ctx.expect(read['returncode'] == 0, 'the storage server answers')
    return int(read['stdout'])


def _has_keyboard(ctx, window):
    """Whether the desktop has WINDOW in front with the keyboard in it."""
    return bool(ctx._probe('foreground', {'geometry': ctx.geometry(window)}).get('ok'))


def _raise_answers(ctx, ask):
    """ASK for the editor while Settings has the keyboard; the answer matches the screen. Leaves the editor in front."""
    ctx.call('ui.show', {'view': 'settings'})
    ctx.focus('settings', raise_window=False)
    in_front = lambda: ctx.expect(_has_keyboard(ctx, 'editor'), 'the editor has the keyboard')
    _without(ctx, in_front, 'the raise')
    raised = ask()
    ctx.expect(raised['raised'] == _has_keyboard(ctx, 'editor'), 'the answer says whether the editor got the keyboard')
    _words(ctx, 'raise', {k: raised.get(k) for k in ('raised', 'reason')})
    if not raised['raised']:   # Hyprland and Sway leave the keyboard where it is unless told otherwise
        ctx.expect(raised.get('reason')=='activation_refused', 'a refused raise names its reason')
        _each(ctx, lambda: ctx.focus('editor', raise_window=True),
              lambda: ctx.expect(ask()['raised'], 'with the keyboard on the editor the answer says so'))
    in_front()
    ctx.focus('editor', raise_window=False)


def _clipboard_picture(ctx):
    read = ctx.shell('set -o pipefail; ' + _paste_tool(ctx) + 'base64 -w0')
    ctx.expect(read['returncode'] == 0 and read['stdout'].strip(), 'the clipboard has a picture')
    return _picture(ctx, base64.b64decode(read['stdout']))


def _asked_edit(ctx, opener, ask, preview, word):
    """One edit made only by asking: ASK(what, **arguments) is the command or the agent tool, PREVIEW(op) its picture."""
    with _session(ctx, opener) as op:
        ctx.break_here()
        _raise_answers(ctx, lambda: ask('raise', id=op))
        marks = [{'kind':'redact','rect':[10,10,60,30]}, {'kind':'blur','rect':[260,110,120,100],'strength':24},
                 {'kind':'arrow','from':[100,300],'to':[200,230],'color':'#ffffff','width':6},
                 {'kind':'highlight','rect':[500,290,120,20]},
                 {'kind':'rectangle','rect':[480,175,140,100],'color':'#111317','width':4},
                 {'kind':'text','at':[20,200],'text':word}]
        def there():
            shapes = ask('inspect', id=op)['shapes']
            ctx.expect([[s.get(k) for k in m] for s, m in zip(shapes, marks)] == [list(m.values()) for m in marks],
                       'the answer lists the six marks as they were asked for')
            _words(ctx, 'marks', shapes)
        _each(ctx, lambda: ask('apply', id=op, commands=[{'op':'add','shape':m} for m in marks]), there)
        rejected = ask('apply', id=op, refused=True, commands=[{'op':'add','shape':marks[0]}, {'op':'remove','shapeId':9999}])
        ctx.expect(rejected['code'] == 'edit_shape_missing', 'a batch with a wrong mark is refused')
        there()
        ctx.expect(len(_inspect(ctx, op)['shapes']) == 6, 'nothing of the refused batch is done')
        _each(ctx, lambda: ask('view', id=op, action='tool', tool='select'),
              lambda: ctx.expect(_inspect(ctx,op)['view']['tool']=='select', 'the window has the asked tool'))
        _frame(ctx, 'after', '26-editor-selected')
        def copied_to():
            path = _copy_path(ctx)
            ctx.expect(ask('saveCopy', id=op, path=path)['saved'] and _inspect(ctx,op)['phase']=='editing', 'the copy is saved, and the edit goes on')
            ctx._last_copy = path
            return path
        saved = _picture_keeps(ctx, op, 'marks that were asked for', copied_to)
        ctx.expect(ask('saveCopy', id=op, refused=True, path=ctx._last_copy).get('code'), 'a file that exists is not overwritten')
        same = lambda picture, what: ctx.expect(picture.size == saved.size and picture.tobytes() == saved.tobytes(), what)
        _broken_and_back(ctx, op, lambda: same(preview(op), 'the preview is the picture with the marks'))
        def dialog_shown():
            dialog = ctx.wait(lambda: (d if (d := ask('fileDialog', id=op, action='inspect'))['open'] and d.get('title') else None), 'the save dialog is open')
            # By the title it says it has: the desktop's own dialog (the portal's) belongs to another program.
            ctx.profile.setdefault('windows', {})['askedDialog'] = {'title': '^' + re.escape(dialog['title']) + '$', 'owned': dialog.get('backend') != 'portal'}
            _mapped_window(ctx, 'askedDialog', 'the save dialog is on the screen')
        _each(ctx, lambda: ask('fileDialog', id=op, action='open'), dialog_shown)
        ctx.frame('save-dialog')
        def dialog_gone():
            ctx.wait(lambda: not ask('fileDialog', id=op, action='inspect')['open'], 'the save dialog is closed')
            ctx.wait(lambda: _gone(ctx, 'askedDialog'), 'the save dialog is off the screen')
        _each(ctx, lambda: ask('fileDialog', id=op, action='cancel'), dialog_gone)
        _copy_something_else(ctx)
        _each(ctx, lambda: ask('copy', id=op), lambda: same(_clipboard_picture(ctx), 'the clipboard has the picture with the marks'))
        def submitted():
            path = _completed(ctx, op)['items'][0]['local']['path']
            same(_saved(ctx, op, lambda: path), 'the picture that was stored has the marks')
            ctx.wait(lambda: _closed(ctx), 'the editor is gone after the submit')
        _each(ctx, lambda: ask('submit', id=op), submitted)
    with _session(ctx, opener) as op:
        ask('apply', id=op, commands=[{'op':'add','shape':marks[0]}])
        stored = _stored(ctx)
        _each(ctx, lambda: ask('cancel', id=op), lambda: _dropped(ctx, op, stored, 'the cancelled edit'))
        ctx.frame('cancelled')
    _tell(ctx)


def _stored(ctx):
    """How many pictures History has, and every file in the archive with its size."""
    archive = ctx.call('settings.get')['document']['archive']['root']
    files = ctx.shell('[ ! -d ' + shlex.quote(archive) + ' ] || find ' + shlex.quote(archive) + " -type f -printf '%s %p\\n' | sort")
    ctx.expect(files['returncode'] == 0, 'the archive can be read')
    return [_result(ctx.call('history.list', {'limit': 1})).get('total', 0), files['stdout'].splitlines()]


def _dropped(ctx, op, stored, what):
    """The edit is cancelled, not failed; its window is gone, and History and the archive are as they were."""
    operation = ctx.wait(lambda: (o if (o := _result(ctx.call('operation.inspect', {'id': op})))['state'] in
                                  ('cancelled', 'failed', 'completed', 'partial') else None), what + ' has ended')
    ctx.expect(operation['state'] == 'cancelled' and not operation['items'], what + ' is cancelled and has no picture')
    ctx.wait(lambda: _closed(ctx), what + ' has no window any more')
    now = _stored(ctx)
    _words(ctx, 'ended', {'state': operation['state'], 'pictures of it': len(operation['items']), 'editor window': 'gone',
                          'History before and after': [stored[0], now[0]], 'files before and after': [len(stored[1]), len(now[1])]})
    ctx.expect(now == stored, what + ' leaves nothing in History or in the archive')


def _gone(ctx, window):
    try:
        ctx.geometry(window)
    except RecipeBlocked:
        return True
    return False


@recipe('cli.editor', needs=IMAGE, timeout=300, red=_in_turn)
def cli_editor(ctx):
    """An edit from open to submit with putgd-cli editor.* alone, and one that is cancelled."""
    def ask(what, refused=False, **params):
        reply = ctx.cli('editor.' + what, json.dumps(params))
        ctx.expect((reply['returncode'] != 0) == refused, 'editor.%s %s' % (what, 'is refused' if refused else 'succeeds'))
        reply = json.loads(reply['stdout'])
        return reply['error'] if refused else _result(reply)
    _asked_edit(ctx, lambda params: ask('open', **params), ask,
                lambda op: _picture(ctx, base64.b64decode(ask('preview', id=op, maxEdge=640)['png'])), 'ok')


# These declarations intentionally stay blocked: the contract cannot express
# their real input or fixture yet. No review-only declaration pretends to prove it.
def _blocked_recipe(name, ids, reason):
    @recipe(*ids, needs=IMAGE)
    def pending(ctx):
        with _session(ctx):
            _frame(ctx, 'after')
            ctx.blocked(reason, issue=CORE_ISSUE)
    pending.__name__ = name
    globals()[name] = pending


def _label_elsewhere(ctx):
    """Red run: the label is not under the pointer, so the double click opens nothing."""
    label = _inspect(ctx, ctx._editor)['shapes'][0]
    _result(ctx.call('editor.apply', {'id': ctx._editor, 'commands': [
        {'op': 'remove', 'shapeId': label['id']},
        {'op': 'add', 'shape': {'kind': 'text', 'at': [20, 20], 'text': 'double click', 'fontPixels': 32}}]}))


@recipe('editor.double-click-text', needs=IMAGE, red=_label_elsewhere)
def double_click(ctx):
    with _session(ctx) as op:
        # Put text across the canvas centre, where double_click resolves the
        # actual canvas bounds in one gesture (no second SSH probe between taps).
        ctx.call('editor.apply', {'id':op, 'commands':[{'op':'add','shape':{
            'kind':'text','at':[300,150],'text':'double click','fontPixels':32}}]})
        _tool(ctx, op, 'select', 'V')
        ctx.break_here()
        ctx.double_click('text:Image being edited', window='editor')
        ctx.expect(_inspect(ctx, op)['view']['editingText'], 'double click edits the existing label')
        ctx.keys('Ctrl+A'); ctx.type_text('edited twice'); ctx.keys('Return')
        ctx.expect(_inspect(ctx, op)['shapes'][0]['text'] == 'edited twice', 'double-click draft commits')
        _frame(ctx, 'after', '26-editor-selected')
        _marks_in_picture(ctx, op, 'edited label')


_blocked_recipe('preparation_failure', ('editor.preparation-failed',), 'Needs deterministic output-limit failure fixture; normal small image cannot exercise this banner')


@recipe('editor.colours', needs=IMAGE, timeout=240, red=_in_turn)
def palette(ctx):
    with _session(ctx, recent_colours=['#123456', '#654321']) as op:
        _tool(ctx, op, 'rectangle')
        mark = _place(ctx, op, 'rectangle')
        ctx.use_catalog('editor', '22-editor-arrow-style')
        def coloured(colour, name):
            state = _inspect(ctx, op)
            ctx.expect(state['view']['style']['color'] == colour and _shape(ctx, op, mark)['color'] == colour,
                       'the swatch changes the style and the selected mark')
            _colour_on_screen(ctx, op, _shape(ctx, op, mark)['rect'], colour, 'the mark is drawn in ' + name)
        # Red comes last: a new mark is red already.
        colours = [('Orange','#f59e0b'),('Yellow','#facc15'),('Green','#22c55e'),
                   ('Blue','#3b82f6'),('White','#ffffff'),('Black','#111317'),('Red','#dc2626')]
        for name, colour in colours:
            _each(ctx, lambda: ctx.click('colorSwatch'+name, window='editor'), lambda: coloured(colour, name.lower()))
        _frame(ctx,'after','22-editor-arrow-style')
        for colour in ('#123456', '#654321'):
            _each(ctx, lambda: ctx.click('recentColorSwatch_'+colour[1:], window='editor'), lambda: coloured(colour, 'the recent colour'))
        _frame(ctx, 'recent-colours', '22-editor-arrow-style')
        def saved():
            image = _marks_in_picture(ctx, op, 'recoloured mark')
            ctx.expect((0x65, 0x43, 0x21) in set(image.getdata()), 'the saved picture has the last chosen colour')
        _broken_and_back(ctx, op, saved, _undone)
    _tell(ctx)


def _changed(image, rect):
    """The pixels inside RECT [x, y, w, h] that are not the bare fixture's, as (x, y)."""
    x, y, w, h = rect
    pixels = image.load()
    return [(a, b) for a in range(max(0, x), min(image.width, x + w)) for b in range(max(0, y), min(image.height, y + h))
            if pixels[a, b] != _fixture_colour(a, b)]


def _tall(points):
    rows = [b for _, b in points]
    return max(rows) - min(rows) + 1


@recipe('editor.line-width', needs=IMAGE, timeout=240, red=_in_turn)
def style_controls(ctx):
    """Line width, blur strength, font and size: each choice is measured in the picture put.gd saves."""
    with _session(ctx) as op:
        _tool(ctx,op,'rectangle')
        mark = _place(ctx, op, 'rectangle')
        ctx.use_catalog('editor', '22-editor-arrow-style')
        ctx.click('lineWidth', window='editor')
        # Return closes the popup with focus on the combo. Continue through
        # its native keyboard controls instead of resolving a closing popup.
        lines = []
        def wide():
            ctx.expect(_inspect(ctx,op)['view']['style']['width']==width and _shape(ctx, op, mark)['width']==width, 'line width updates style and shape')
        for keys, width in [(('Home','Return'),2),(('Down',),4),(('End',),8)]:
            _each(ctx, lambda: ctx.keys(*keys), wide)
            x, y, _, h = _shape(ctx, op, mark)['rect']
            # Across the left edge, over the blue quarter: the line's colour differs from what is under it.
            lines.append(len(_changed(_saved(ctx, op), [x - 12, y + h * 3 // 4, 24, 1])))
        ctx.note('Thin, Medium and Thick are drawn %d, %d and %d pixels wide' % tuple(lines))
        ctx.expect(all(abs(drawn - width) <= 1 for drawn, width in zip(lines, (2, 4, 8))), 'the line in the saved picture has the chosen width')
        _frame(ctx,'width','22-editor-arrow-style')
        ctx.click('text:Remove mark', window='editor')
        _tool(ctx, op, 'blur')
        blur = _place(ctx, op, 'blur')
        ctx.use_catalog('editor', '21-editor-blur-warning')
        weak = len(_changed(_saved(ctx, op), _shape(ctx, op, blur)['rect']))
        def number(control, value):
            ctx.click(control,window='editor'); ctx.keys('Ctrl+A'); ctx.type_text(value); ctx.keys('Return')
        _each(ctx, lambda: number('blurStrengthValue', '24'), lambda: ctx.expect(_shape(ctx, op, blur)['strength']==24,'blur strength control changes mark'))
        strong = len(_changed(_saved(ctx, op), _shape(ctx, op, blur)['rect']))
        ctx.note('the blur changes %d pixels at strength 12 and %d at 24' % (weak, strong))
        ctx.expect(strong > 1.3 * weak > 0, 'a stronger blur reaches farther in the saved picture')
        ctx.click('text:Remove mark', window='editor')
        _tool(ctx,op,'text')
        label = _place(ctx, op, 'text', 'font check')
        ctx.use_catalog('editor', '26e-editor-text-stepper-1060')
        whole = [0, 0, 640, 320]
        small = _changed(_saved(ctx, op), whole)
        _each(ctx, lambda: number('textSize', '56'), lambda: ctx.expect(_shape(ctx, op, label)['fontPixels']==56,'font size control changes label'))
        large = _changed(_saved(ctx, op), whole)
        ctx.note('the label is %d pixels tall at size 28 and %d at 56' % (_tall(small), _tall(large)))
        ctx.expect(1.7 < _tall(large) / _tall(small) < 2.3, 'twice the size makes the letters twice as tall in the saved picture')
        font = _shape(ctx, op, label)['font']
        def next_font():
            ctx.click('textFont',window='editor'); ctx.keys('Down')   # the next font; a click here only puts a cursor in the name
        def redrawn():
            other = _changed(_saved(ctx, op), whole)
            ctx.expect(len(set(large) ^ set(other)) > 200, 'the letters have another shape in the saved picture')
        _each(ctx, next_font, lambda: ctx.expect(_shape(ctx, op, label)['font'] not in ('', font),'font family choice changes label'))
        redrawn()
        _frame(ctx,'after','26e-editor-text-stepper-1060')
        _broken(ctx, _undone, redrawn)
        _tell(ctx)


def _unstyled(ctx):
    """Red run: the style is off again, as if the panel had changed nothing."""
    _result(ctx.call('editor.apply', {'id': ctx._editor, 'commands': [{'op': 'style', 'enabled': False}]}))


def _styled(ctx, op, margin, colour=None):
    image = _saved(ctx, op)
    ctx.expect(image.size == (640 + 2 * margin, 320 + 2 * margin), 'the saved picture has %d pixels of backdrop' % margin)
    for x, y in ((40, 40), (600, 40), (40, 280), (600, 280)):
        ctx.expect(image.getpixel((x + margin, y + margin)) == _fixture_colour(x, y), 'the captured picture is unchanged inside it')
    if colour:
        ctx.expect(image.getpixel((1, 1)) == colour, 'the backdrop has the colour of the chosen look')


@recipe('editor.tool-style', needs=IMAGE, red=_unstyled)
def style_tool(ctx):
    """The Style tool, by key and by button, puts a backdrop round the saved picture and takes it away."""
    with _session(ctx) as op:
        _tool(ctx, op, 'style', 'S')
        _tool(ctx, op, 'style')
        ctx.use_catalog('editor', '30q-editor-style')
        ctx.click('editorStyleEnabled', window='editor')
        _frame(ctx, 'styled', '30q-editor-style')
        ctx.break_here()
        _styled(ctx, op, 24)
        ctx.click('editorStyleEnabled', window='editor')
        _styled(ctx, op, 0)
        _frame(ctx, 'after', '30q-editor-style')


@recipe('editor.style', needs=IMAGE, timeout=300, red=_in_turn)
def style_image(ctx):
    """The switch, look and padding are the backdrop the saved picture has, and the field goes on showing the look."""
    paper = (0xef, 0xee, 0xe9)
    def words():
        node = ctx.wait(lambda: next((n for n in ctx.accessible({'owned': True, 'objectName': 'editorStyleLook', 'visible': True, 'showing': True})
                                      if n.get('role') == 'combo box'), None), 'the look field is on the screen')   # its name is its value
        x, y, w, h = node['rect']
        ctx.shell('sleep .3')
        # The words only: the frame changes with the focus.
        return sum(ctx.target.capture_image(0).convert('L').crop((x + 8, y + 6, x + w * 2 // 3, y + h - 6)).histogram()[:128])
    def padding(name, margin):
        _each(ctx, lambda: ctx.click('editorStylePadding' + name, window='editor'), lambda: _styled(ctx, op, margin, paper))
    def another_look(ctx):
        _result(ctx.call('editor.apply', {'id': op, 'commands': [{'op': 'style', 'backdrop': {'kind': 'color', 'color': '#123456'}}]}))
    with _session(ctx) as op:
        _tool(ctx, op, 'style', 'S')
        ctx.use_catalog('editor', '30q-editor-style')
        _each(ctx, lambda: ctx.click('editorStyleEnabled', window='editor'), lambda: _styled(ctx, op, 24))
        def choose():
            ctx.click('editorStyleLook', window='editor')
            ctx.keys('End', 'Up', 'Return')   # Clear is the last look, Paper the one before it
        _each(ctx, choose, lambda: _styled(ctx, op, 24, paper))
        chosen = words()
        ctx.expect(chosen > 20, 'the field shows a word')
        padding('Small', 16)
        padding('Large', 40)
        _frame(ctx, 'styled', '30q-editor-style')
        def named():
            left = words()
            ctx.note('dark pixels in the Look field: %d after the choice, %d after a padding' % (chosen, left))
            ctx.expect(abs(left - chosen) <= chosen // 5, 'the Look field still shows the chosen look', issue=2887)
        _broken_and_back(ctx, op, named, another_look)
        padding('Medium', 24)
        _each(ctx, lambda: ctx.click('editorStyleEnabled', window='editor'), lambda: _styled(ctx, op, 0))
        _frame(ctx, 'after', '30q-editor-style')
    _tell(ctx)


@recipe('editor.custom-colour', needs=IMAGE, red=_undone)
def custom_colour(ctx):
    """A colour typed into the colour dialog is the colour of the mark on the screen and in the saved picture."""
    with _session(ctx) as op:
        ctx.click('text:Rectangle', window='editor')
        ctx.click('placeMark', window='editor')
        ctx.click('text:Custom color', window='editor')
        _mapped_window(ctx, 'editorColour', 'the colour dialog opens')
        ctx.frame('picker', window='editorColour')
        ctx.focus('editorColour', raise_window=False)
        ctx.keys('Alt+H')   # the HTML field: its label has the same name, so a click by name finds two
        ctx.keys('Ctrl+A')
        ctx.type_text('#12ab34')
        ctx.keys('Return')
        ctx.focus('editor', raise_window=False)
        ctx.wait(lambda: _inspect(ctx, op)['shapes'][0].get('color') == '#12ab34', 'the mark takes the typed colour')
        _colour_on_screen(ctx, op, _inspect(ctx, op)['shapes'][0]['rect'], '#12ab34', 'the screen shows the typed colour')
        ctx.frame('after', window='editor')
        shape = _inspect(ctx, op)['shapes'][0]
        image = _marks_in_picture(ctx, op, 'typed colour')
        x, y, _, h = shape['rect']
        ctx.expect(any(image.getpixel((x + dx, y + h // 4)) == (0x12, 0xab, 0x34) for dx in range(-3, 4)),
                   'the saved picture has the typed colour')


@recipe('editor.affected-text', needs=IMAGE, red=_in_turn)
def affected_text(ctx):
    """Text that the edge of the picture or a crop cuts brings a warning; its button picks that label."""
    with _session(ctx) as op:
        # Two labels and a mark are only the setting: the warning and its button are what is tested.
        def warned(what):
            ctx.expect(_inspect(ctx, op)['view']['textOutsideImage'] and _on_screen(ctx, 'selectAffectedText'), 'the editor warns that ' + what)
        made = []
        def setting():
            made.extend(_result(ctx.call('editor.apply',{'id':op,'commands':[
                {'op':'add','shape':{'kind':'text','at':[620,300],'text':'Label beyond the edge'}},
                {'op':'add','shape':{'kind':'text','at':[200,60],'text':'Label in the middle'}},
                {'op':'add','shape':{'kind':'redact','rect':[20,220,60,40]}}]}))['created'])
        _each(ctx, setting, lambda: warned('the edge cuts a label'))
        edge, middle, mask = made
        def select_mask():
            _tool(ctx, op, 'select', 'V')
            ctx.click_at(*_point(ctx, op, 50, 240))
            ctx.expect(_inspect(ctx, op)['view']['selectedShapeId'] == mask, 'another mark is selected')
        select_mask()
        _frame(ctx,'warning','26b-editor-text-edge')
        press = lambda: ctx.click('selectAffectedText',window='editor')
        _each(ctx, press, lambda: ctx.expect(_inspect(ctx,op)['view']['selectedShapeId']==edge,'the button picks the label beyond the edge'))
        def removed():
            ctx.expect([s['id'] for s in _inspect(ctx, op)['shapes']] == [middle, mask], 'Delete removes the label it picked')
            ctx.expect(not _inspect(ctx,op)['view']['textOutsideImage'] and not _on_screen(ctx, 'selectAffectedText'), 'the warning goes away with it')
        _each(ctx, lambda: ctx.keys('Delete'), removed)
        select_mask()
        _tool(ctx, op, 'crop', 'C')
        _each(ctx, lambda: ctx.drag(_point(ctx, op, 10, 10), _point(ctx, op, 260, 300)), lambda: warned('the crop cuts the other label'))
        _frame(ctx,'crop-warning','26b-editor-text-edge')
        def picked():
            view = _inspect(ctx,op)['view']
            ctx.expect(view['selectedShapeId']==middle and view['cropPending'],'the button picks the label the crop cuts and keeps the crop')
        _each(ctx, press, picked)
        _frame(ctx,'after','26j-editor-affected-text')
    _tell(ctx)


def _copy_path(ctx):
    result = ctx.shell('umask 077; mktemp -d ' + shlex.quote(ctx.target.root + '/files/pg-edit.XXXXXXXX'))
    ctx.expect(result['returncode']==0, 'private export directory created')
    directory = result['stdout'].strip()
    ctx.expect(directory.startswith(ctx.target.root + '/files/pg-edit.') and '\n' not in directory, 'export path is a new private test directory')
    return directory + '/copy.png'


def _completed(ctx, op):
    operation = ctx.wait(lambda: (lambda o: o if o['state'] in ('completed','failed','cancelled','partial') else None)(
        _result(ctx.call('operation.inspect',{'id':op}))), 'agent local output completes', timeout=60)
    ctx.expect(operation['state']=='completed' and len(operation['items'])==1 and operation['items'][0]['local']['status']=='saved',
               'explicit agent submit saves exactly one output')
    return operation


def _mcp(ctx, tool, arguments):
    try:
        reply = ctx.mcp(tool, arguments)
    except NotImplementedError:
        ctx.blocked('Core MCP backend not installed/configured for this target',issue=CORE_ISSUE)
    # Context returns the tool's JSON envelope; official SDK CallToolResult
    # structuredContent is accepted as well, as in mcp_editor_e2e.py.
    return reply.get('structuredContent') or reply


def _mcp_open(ctx, params):
    opened = _result(_mcp(ctx, 'open_editor', params))
    def ready():
        reply = _mcp(ctx, 'get_editor', {'id':opened['operationId']})
        if reply.get('ok') is False and reply.get('error',{}).get('code')=='editor_starting':
            return None
        return _result(reply)
    # The SDK acceptance driver also awaits get_editor readiness. Observe the
    # opaque editor state before the first editor frame reaches the guard.
    ctx.wait(ready, 'MCP editor ready before editor evidence', timeout=30)
    return opened


@recipe('mcp.editor', 'mcp.editor-output', needs=IMAGE, timeout=300, red=_in_turn)
def mcp_editor(ctx):
    """An edit from open to submit with the agent tools alone, and one that is cancelled."""
    names = {'raise': 'raise_editor', 'inspect': 'get_editor', 'apply': 'edit_image', 'view': 'drive_editor', 'saveCopy': 'save_editor_copy',
             'fileDialog': 'editor_file_dialog', 'copy': 'copy_editor_image', 'submit': 'submit_editor', 'cancel': 'cancel_editor'}
    def ask(what, refused=False, **arguments):
        reply = _mcp(ctx, names[what], arguments)
        if not refused:
            return _result(reply)
        ctx.expect(reply.get('ok') is False, names[what] + ' is refused')
        return reply['error']
    def preview(op):
        # Same official SDK image + metadata contract as mcp_editor_e2e.py.
        content = _mcp(ctx, 'preview_editor', {'id':op, 'max_edge':640}).get('content', [])
        ctx.expect(len(content)==2 and content[0]['type']=='image' and content[0]['mimeType']=='image/png',
                   'MCP preview transports one PNG image and metadata')
        meta = _result(json.loads(content[1]['text']))
        ctx.expect([meta['sourceWidth'],meta['sourceHeight']]==[640,320], 'MCP preview metadata matches the synthetic image')
        return _picture(ctx, base64.b64decode(content[0]['data']))
    _asked_edit(ctx, lambda params: _mcp_open(ctx, params), ask, preview, 'MCP')


@recipe('editor.save-copy', needs=IMAGE+('file-dialog-fallback',), timeout=420, desktop_drawn=True, red=_in_turn)
def save_copy(ctx):
    """Save a copy, by button and by Ctrl+S, with put.gd's own file dialog and with the desktop's. Esc saves nothing."""
    from tools.lab.surface_driver.recipes.dialogs import _backend, _ready, _input
    ctx.break_here()
    for backend in ('fallback', 'portal'):
        _backend(ctx, backend)
        with _session(ctx) as op:
            inspect_dialog = lambda: _result(ctx.call('editor.fileDialog', {'id':op,'action':'inspect'}))
            last_save = lambda: _inspect(ctx, op)['view']['lastSave'] or {}
            _draw(ctx, op)
            for way in ('editorSaveCopy', 'Ctrl+S'):
                def save():
                    ctx.focus('editor', raise_window=False)
                    ctx.click(way, window='editor') if way.startswith('editor') else ctx.keys(way)
                    _ready(ctx, inspect_dialog, backend, 'save')
                    path = _copy_path(ctx)
                    _input(ctx, backend, path, 'save', inspect_dialog)
                    ctx.wait(lambda: last_save().get('status') == 'saved' and last_save().get('path') == path,
                             'chooser saves exactly the private selected copy')
                    return path
                _picture_keeps(ctx, op, 'the file chosen in the dialog', save)
            saved = last_save()
            ctx.focus('editor', raise_window=False)
            ctx.keys('Ctrl+S')
            _ready(ctx, inspect_dialog, backend, 'save')
            ctx.keys('Esc')
            ctx.wait(lambda: not inspect_dialog()['open'], 'shortcut chooser cancels')
            ctx.focus('editor', raise_window=False)
            ctx.expect(_inspect(ctx,op)['phase']=='editing' and last_save().get('path') == saved.get('path'), 'Esc saves nothing and keeps the editor open')
            ctx.expect(not _result(ctx.call('operation.inspect',{'id':op}))['items'], 'saving a copy never submits')
            _frame(ctx,'after','27-editor-saved')
    _tell(ctx)


def _all_windows(ctx):
    """Every window on this Hyprland desktop, other programs' too."""
    return json.loads(ctx.shell('hyprctl clients -j')['stdout'])


@recipe('editor.save-feedback', needs=IMAGE+('file-dialog-fallback',), timeout=300, red=_in_turn)
def save_feedback(ctx):
    """The banner after a copy is saved or can't be: Copy path, dismiss, Details, Choose another location and Show in folder."""
    from tools.lab.surface_driver.recipes.dialogs import _backend, _ready
    _backend(ctx, 'fallback')
    with _session(ctx) as op:
        view = lambda: _inspect(ctx,op)['view']
        banner = lambda: _on_screen(ctx, 'dismissEditorSavedCopy')
        dialog = lambda: _result(ctx.call('editor.fileDialog',{'id':op,'action':'inspect'}))
        path=_copy_path(ctx)
        _each(ctx, lambda: ctx.expect(_result(ctx.call('editor.saveCopy',{'id':op,'path':path}))['saved'],'private copy fixture saved'),
              lambda: ctx.expect(view()['saveFeedbackVisible'] and view()['lastSave']['current'] and banner(),'current saved copy banner appears'))
        _frame(ctx,'saved','27-editor-saved')
        def copy_path():
            # The saved-path row uses its real overflow menu at compact widths.
            # The run observer resolves its runtime QMenu; no catalog coordinates.
            if ctx.accessible({'owned':True,'name':'Saved copy actions','visible':True,'showing':True}):
                ctx.click('editorSavedMore',window='editor')
                ctx.click('text:Copy path',window='editorSavedMenu')
            else:
                ctx.click('copySavedPath',window='editor')
        _each(ctx, copy_path, lambda: ctx.wait(lambda: ctx.clipboard_text()==path and view()['lastCopiedPath']==path,'Copy path uses exact saved path'))
        _each(ctx, lambda: ctx.click('dismissEditorSavedCopy',window='editor'),
              lambda: ctx.expect(not view()['saveFeedbackVisible'] and not banner(),'dismiss hides feedback'))
        # A missing private subdirectory deterministically triggers save failure.
        failure=lambda: ctx.expect(ctx.cli('editor.saveCopy',json.dumps({'id':op,'path':path+'/missing.png'}))['returncode']!=0,
                                   'invalid private target fails without upload')
        _each(ctx, failure, lambda: ctx.expect(view()['saveFeedbackVisible'] and _on_screen(ctx, 'chooseAnotherLocation'),'write failure presents recovery banner'))
        _frame(ctx,'write-failure','28-editor-save-failed')
        details = lambda: ctx.click('editorSaveDetails',window='editor')
        _each(ctx, details, lambda: ctx.expect(view()['saveDetailsOpen'],'Details reveals save failure'))
        _frame(ctx,'details','28a-editor-save-path')
        _each(ctx, details, lambda: ctx.expect(not view()['saveDetailsOpen'],'Details toggles closed'))
        _each(ctx, lambda: ctx.click('chooseAnotherLocation',window='editor'),
              lambda: ctx.wait(lambda: dialog()['open'], 'Choose another location opens the save dialog'))
        _ready(ctx, dialog, 'fallback', 'save')
        ctx.keys('Esc')
        ctx.focus('editor', raise_window=False)
        ctx.wait(lambda: not dialog()['open'],'recovery chooser cancelled')
        _frame(ctx,'after','28-editor-save-failed')
        if (ctx.profile.get('compositor') or {}).get('kind') != 'hyprctl':
            ctx.blocked('Saved banner/copy/overflow/dismiss/failure/details/recovery checked; Show in folder needs a bounded file-manager/window fixture',issue=CORE_ISSUE)
        ctx.expect(_result(ctx.call('editor.saveCopy',{'id':op,'path':_copy_path(ctx)}))['saved'],'another copy is saved')
        before = {w['address'] for w in _all_windows(ctx)}
        opened = lambda: ctx.wait(lambda: [w for w in _all_windows(ctx) if w['address'] not in before],
                                  'Show in folder opens a file manager window', timeout=20)
        windows = _each(ctx, lambda: ctx.click('text:Show in folder',window='editor'), opened)
        try:
            ctx.frame('folder')
            ctx.expect(all('putgd' not in w['class'] for w in windows), 'the window belongs to the file manager')
            ctx.note('Show in folder opened ' + ', '.join(sorted({w['class'] for w in windows})))
        finally:
            for window in windows:
                _hyprland(ctx, 'close({window="address:%s"})' % window['address'], 'closewindow address:' + window['address'])
    _tell(ctx)


def _wide_panel(ctx):
    """Red run: the properties panel is as wide as the window lets it be, so the fields go side by side."""
    _view(ctx, ctx._editor, action='propertiesWidth', pixels=600)


@recipe('editor.compact',needs=IMAGE,red=_in_turn)
def compact(ctx):
    """1060 px wide: tool icons without words, and Position and size fields below each other, whole and usable."""
    fields = ('X position', 'Y position', 'Width', 'Height')
    def rects(names):
        return [ctx.accessible({'owned': True, 'name': name, 'visible': True, 'showing': True})[0]['rect'] for name in names]
    def stacked():
        view=_inspect(ctx,op)['view']
        ctx.expect(view['fitted'] and view['propertiesWidth']>0,'compact resize retains Fit and properties')
        places = rects([name + ' in image pixels' for name in fields])
        ctx.expect(all(a[0] == b[0] and a[1] + a[3] <= b[1] for a, b in zip(places, places[1:])),
                   'the four fields are below each other and none covers another')
        ctx.expect(all(r[2] > 0 and r[3] > 0 for r in places) and
                   max(r[0] + r[2] for r in places) - min(r[0] for r in places) <= view['propertiesWidth'],
                   'the fields fit in the panel')
    icons = lambda: ctx.expect(all(r[2] <= 60 for r in rects(['Arrow', 'Rectangle', 'Highlight'])), 'the tools show only their icons')
    with _session(ctx) as op:
        _each(ctx, lambda: _resize(ctx,1060,820), icons)
        ctx.click('placeMark', window='editor')
        ctx.click('text:Position and size', window='editor')
        ctx.wait(lambda: _inspect(ctx, op)['view']['geometryDetails']['open'], 'geometry disclosure opens')
        stacked()
        def type_height():
            ctx.click('text:Height in image pixels', window='editor')
            ctx.keys('Ctrl+A'); ctx.type_text('80'); ctx.keys('Return')
        _each(ctx, type_height, lambda: ctx.wait(lambda: _inspect(ctx, op)['shapes'][0]['rect'][3] == 80, 'the last field still works'))
        _each(ctx, lambda: _stepper(ctx, 'Height', True), lambda: ctx.wait(lambda: _inspect(ctx, op)['shapes'][0]['rect'][3] == 81, 'its + still works'))
        _frame(ctx,'compact','26c-editor-1060')
        _broken(ctx, _wide_panel, stacked)
        _resize(ctx,1180,820)
        _frame(ctx,'restored','26-editor-selected')
    _tell(ctx)


def _resized_and_back(ctx, op, before):
    _each(ctx, lambda: ctx.click('windowMaximize',window='editor'),
          lambda: ctx.wait(lambda: ctx.geometry('editor')['width']>before['width'],'maximize enlarges editor'))
    ctx.expect(_inspect(ctx,op)['phase']=='editing','maximize preserves private edit')
    # Resolve the same stable chrome object live at its maximized position.
    _each(ctx, lambda: ctx.click('windowMaximize',window='editor'),
          lambda: ctx.wait(lambda: ctx.geometry('editor')['width']==before['width'],'restore original window'))
    def minimized():
        try: state = ctx.geometry('editor').get('states', {})
        except RecipeBlocked: return True
        # X11 may retain geometry for an iconified client; the WM state
        # proves minimize even while the old rectangle remains queryable.
        return state.get('minimized') or state.get('iconified')
    _each(ctx, lambda: ctx.click('windowMinimize',window='editor'), lambda: ctx.wait(minimized,'minimize hides live editor window'))
    raised = ctx.call('editor.raise',{'id':op})
    # #911: without a token from user input a compositor may keep the editor
    # minimised (GNOME shows "… is ready"); raise now says so instead of lying.
    if raised.get('raised') is False:
        ctx.expect(raised.get('reason')=='activation_refused','a refused raise names its reason')
        raise RecipeBlocked('the desktop kept the minimised editor hidden; raise reported activation_refused', issue=911)
    _mapped_window(ctx, 'editor', 'raise restores minimized editor')


@recipe('editor.cancel', needs=IMAGE, red=_in_turn)
def cancel(ctx):
    """Cancel asks when there are edits, and closes the editor at once when there are none."""
    with _session(ctx) as op:
        ctx.click('placeMark', window='editor')
        _each(ctx, lambda: ctx.click('editorCancel', window='editor'),
              lambda: ctx.wait(lambda: _inspect(ctx, op)['view']['discardConfirmation']['open'], 'Cancel with edits asks before it discards them'))
        _discard_ready(ctx)
        ctx.frame('question', window='editorDiscard', reference='19-editor-discard-confirm')
        ctx.keys('Esc')
        ctx.expect(_inspect(ctx, op)['phase'] == 'editing', 'the edit is still open')
        ctx.focus('editor', raise_window=False)
        _frame(ctx, 'edited')
    with _session(ctx) as op:
        labelled = lambda edited: ctx.wait(lambda: (_on_screen(ctx, 'editorCancel') or {}).get('name', '').startswith('Discard' if edited else 'Cancel'),
                                           'with edits the button says Discard' if edited else 'without edits the button says Cancel')
        labelled(False)
        _each(ctx, lambda: ctx.click('placeMark', window='editor'), lambda: labelled(True))
        ctx.keys('Ctrl+Z')
        labelled(False)
        stored = _stored(ctx)
        _each(ctx, lambda: ctx.click('editorCancel', window='editor'), lambda: _dropped(ctx, op, stored, 'the edit without changes'))
        ctx.frame('closed')
    _tell(ctx)


@recipe('editor.window-close', needs=IMAGE, red=_in_turn)
def window_chrome(ctx):
    with _session(ctx) as op:
        before=ctx.geometry('editor')
        if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
            # Hyprland has no minimized windows, and its default configuration ignores every program's own
            # maximize request. The buttons must then leave the editor as it is.
            ctx.click('windowMaximize',window='editor')
            ctx.click('windowMinimize',window='editor')
            ctx.shell('sleep 1')
            ctx.expect(all(ctx.geometry('editor')[k]==before[k] for k in ('width','height')) and _inspect(ctx,op)['phase']=='editing',
                       'the desktop keeps the editor as it is, and it still works')
        else:
            _resized_and_back(ctx, op, before)
        ctx.click('placeMark',window='editor')
        asks = lambda: _inspect(ctx,op)['view']['discardConfirmation']['open']
        _each(ctx, lambda: ctx.click('windowClose',window='editor'), lambda: ctx.wait(asks, 'window Close asks before discarding'))
        _discard_ready(ctx)
        ctx.frame('close-question',window='editorDiscard',reference='19-editor-discard-confirm')
        def kept():
            ctx.wait(lambda: not asks(), 'Escape closes the question')
            ctx.expect(_inspect(ctx,op)['phase']=='editing','Escape keeps editor after window Close')
        _each(ctx, lambda: ctx.keys('Esc'), kept)
        ctx.focus('editor', raise_window=False)
        _frame(ctx,'after','26-editor-selected')
    _tell(ctx)


@recipe('editor.mouse-square', 'editor.key-pan-space', 'editor.mouse-zoom', 'editor.mouse-draw', needs=IMAGE, timeout=240)
def held_modifiers(ctx):
    with _session(ctx) as op:
        for kind in ('redact','blur','rectangle','highlight'):
            _tool(ctx, op, kind)
            with ctx.held_keys('Shift'):
                ctx.drag(_point(ctx, op, 80, 40), _point(ctx, op, 200, 100))
            state = _inspect(ctx, op)
            ctx.expect(len(state['shapes']) == 1 and state['shapes'][0]['kind']==kind and
                       abs(state['shapes'][0]['rect'][2]-state['shapes'][0]['rect'][3]) <= 1,
                       'Shift drag constrains '+kind+' square')
            _frame(ctx, 'square-'+kind, '26-editor-selected')
            if kind!='highlight': ctx.keys('Delete')
        _tool(ctx, op, 'rectangle', 'R')
        # Ctrl must draw through an existing mark rather than select/move it.
        with ctx.held_keys('Ctrl'):
            ctx.hover(*_point(ctx, op, 100, 60))
            _frame(ctx, 'ctrl-cursor', '26-editor-selected')
            ctx.drag(_point(ctx, op, 100, 60), _point(ctx, op, 180, 90))
        ctx.expect(len(_inspect(ctx, op)['shapes']) == 2, 'Ctrl drag draws over the existing mark')
        centre = _point(ctx, op, 320, 160)
        before = _inspect(ctx, op)['view']['zoomPercent']
        with ctx.held_keys('Ctrl'):
            ctx.scroll(*centre, clicks=2)
        ctx.expect(_inspect(ctx, op)['view']['zoomPercent'] > before, 'Ctrl wheel zooms at pointer')
        _view(ctx, op, action='zoom', percent=400)
        before = _inspect(ctx, op)['view']['visibleRect']
        centre = _point(ctx, op, 320, 160)
        with ctx.held_keys('Space'):
            ctx.drag(centre, (centre[0]+60, centre[1]+30))
        ctx.expect(_inspect(ctx, op)['view']['visibleRect'] != before, 'Space drag pans without drawing')
        ctx.expect(len(_inspect(ctx, op)['shapes']) == 2, 'held gestures preserve mark count')
        _frame(ctx, 'after', '26-editor-selected')


@recipe('editor.key-ctrl-cursor', needs=IMAGE)
def ctrl_cursor(ctx):
    with _session(ctx) as op:
        _draw(ctx, op, 'rectangle')
        ctx.hover(*_point(ctx, op, 470,80))
        _frame(ctx, 'move-cursor', '26-editor-selected')
        with ctx.held_keys('Ctrl'):
            ctx.hover(*_point(ctx, op, 470,80))
            _frame(ctx, 'draw-over-cursor', '26-editor-selected')
        ctx.blocked('Ctrl hover delivered, but QMP screendumps omit the cursor glyph; a core cursor-shape witness is still required', issue=CORE_ISSUE)
