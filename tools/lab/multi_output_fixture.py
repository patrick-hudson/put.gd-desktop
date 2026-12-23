#!/usr/bin/env python3
"""Native GTK checkerboard/paste witness for the multi-output geometry campaign.

Synthetic pixels only. One fullscreen window per output. Ctrl+V performs an
independent native clipboard paste; Ctrl+Shift+T owns the cancellation sentinel.
The JSON output records actual GDK monitor geometry, never a requested layout.

With --named every monitor also shows its number, a mark in each corner and a square
that turns white under the pointer. ``shapes`` is that whole picture as whole-pixel
rectangles, so a lab host can compute what a capture of any rectangle must contain
(``expected_picture``) without looking at the guest. The scene can change while the
fixture runs: write SCENE keys to OUTPUT/scene.json and wait for the same JSON in
OUTPUT/scene-drawn.json.
"""
import argparse
import json
import os
from pathlib import Path
import signal
import sys
import time
import uuid

COLORS = [(220, 30, 40), (20, 180, 70), (35, 70, 220), (235, 190, 20),
          (30, 200, 210), (180, 40, 200), (230, 110, 30), (70, 90, 110)]
TILE = 128
SENTINEL = 'putgd multi-output cancellation sentinel'
HOVER = (80, 80, 64, 64)   # turns white under the pointer
# swap: each monitor shows the other one's picture. repaint: the same picture in other colours.
# plate: a black plate at the top centre of every monitor, where a countdown would be.
# stamp: a number in blocks in every tile, as surface_driver/marker.py's stamp() gives it.
SCENE = {'swap': False, 'repaint': False, 'plate': False, 'stamp': None}
BLOCK = 6
FONT = {' ': (0,) * 7,
        'B': (30, 17, 17, 30, 17, 17, 30), 'I': (14, 4, 4, 4, 4, 4, 14), 'L': (16, 16, 16, 16, 16, 16, 31),
        'M': (17, 27, 21, 21, 17, 17, 17), 'N': (17, 25, 21, 19, 17, 17, 17), 'O': (14, 17, 17, 17, 17, 17, 14),
        'R': (30, 17, 17, 30, 20, 18, 17), 'T': (31, 4, 4, 4, 4, 4, 4),
        '1': (4, 12, 4, 4, 4, 4, 14), '2': (14, 17, 1, 2, 4, 8, 31), '3': (30, 1, 1, 14, 1, 1, 30),
        '4': (2, 6, 10, 18, 31, 2, 2)}


def text_shapes(text, x, y, dot):
    """TEXT in white 5x7 dots on its own black plate, whose top left corner is X, Y."""
    yield (0, 0, 0), x, y, dot * (6 * len(text) + 1), dot * 9
    for column, letter in enumerate(text):
        for row, bits in enumerate(FONT[letter]):
            for bit in range(5):
                if bits & (16 >> bit):
                    yield (255, 255, 255), x + dot * (1 + 6 * column + bit), y + dot * (1 + row), dot, dot


def shapes(index, width, height, named=False, hover=False, scene=SCENE, monitors=2):
    """One monitor's picture as (colour, x, y, width, height), painted in this order."""
    if scene.get('swap'):
        index = monitors - 1 - index
    first = index * 4 + (2 if scene.get('repaint') else 0)
    for y in range(0, height, TILE):
        for x in range(0, width, TILE):
            yield COLORS[(first + (x // TILE) % 2 + 2 * ((y // TILE) % 2)) % len(COLORS)], x, y, TILE, TILE
            if scene.get('stamp'):
                left, top = x + (TILE - 9 * BLOCK) // 2, y + (TILE - 9 * BLOCK) // 2
                yield (255, 255, 255), left, top, 9 * BLOCK, 9 * BLOCK
                for column, row, length in scene['stamp']:
                    yield (0, 0, 0), left + column * BLOCK, top + row * BLOCK, length * BLOCK, BLOCK
    if named:
        name = 'MONITOR %d' % (index + 1)
        yield from text_shapes(name, (width - 8 * (6 * len(name) + 1)) // 2, (height - 72) // 2, 8)
        for corner, x, y in (('TL', 0, 0), ('TR', width - 52, 0), ('BL', 0, height - 36), ('BR', width - 52, height - 36)):
            yield from text_shapes(corner, x, y, 4)
    if hover:
        yield ((255, 255, 255), *HOVER)
    if scene.get('plate'):
        yield (0, 0, 0), width // 2 - 120, 24, 240, 40


def expected_picture(monitors, rect, hover=(), scene=SCENE):
    """The RGBA image a capture of RECT (x, y, width, height on the desktop) must equal, at scale 1.

    HOVER names the monitors whose hover square has the pointer. Places no monitor covers are transparent.
    """
    from PIL import Image, ImageDraw
    left, top, width, height = rect
    picture = Image.new('RGBA', (width, height), (0, 0, 0, 0))
    for index, monitor in enumerate(monitors):
        size = (monitor['width'], monitor['height'])
        screen = Image.new('RGBA', size)
        draw = ImageDraw.Draw(screen)
        for colour, x, y, w, h in shapes(index, *size, True, index in hover, scene, len(monitors)):
            draw.rectangle((x, y, x + w - 1, y + h - 1), fill=(*colour, 255))
        picture.paste(screen, (monitor['x'] - left, monitor['y'] - top))
    return picture


def geometry_ready(monitors):
    return bool(monitors) and all(m.get('fullscreen') and m.get('draws', 0) > 0 and
        (m.get('allocatedWidth'), m.get('allocatedHeight')) == (m['width'], m['height']) and
        m.get('placedRect') == [m[k] for k in ('x', 'y', 'width', 'height')] for m in monitors)


def save(path, value):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def main():
    import gi
    gi.require_version('Gtk', '3.0')
    gi.require_version('Gdk', '3.0')
    gi.require_foreign('cairo')
    from gi.repository import Gdk, GLib, Gtk
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--motion', action='store_true')
    p.add_argument('--named', action='store_true')
    p.add_argument('--monitor', type=int, help='cover only this monitor, counted from 1')
    p.add_argument('--attempt', default=uuid.uuid4().hex)
    a = p.parse_args()
    a.output.mkdir(mode=0o700, parents=True, exist_ok=False)
    display = Gdk.Display.get_default()
    if display is None:
        raise SystemExit('No native display')
    monitors = []
    windows = []
    draws = []
    tick = [0]
    hovered = set()
    scene = dict(SCENE)
    def paint(_area, cr, index):
        draws[index] += 1
        w, h = _area.get_allocated_width(), _area.get_allocated_height()
        for color, *rectangle in shapes(index, w, h, a.named, index in hovered, scene, display.get_n_monitors()):
            cr.set_source_rgb(*(v / 255 for v in color))
            cr.rectangle(*rectangle)
            cr.fill()
        if a.motion:
            cr.set_source_rgb(1, 1, 1)
            # Every 160px recording target sees motion, including on a wide
            # output where a single sweeping bar can miss the sampled region.
            phase = (tick[0] * 13) % TILE
            for x in range(-TILE + phase, w, TILE):
                cr.rectangle(x, 0, 32, h)
            cr.fill()
        return False
    def pointer(widget, event, index):
        x, y, w, h = HOVER
        inside = event.type == Gdk.EventType.MOTION_NOTIFY and x <= event.x < x + w and y <= event.y < y + h
        if inside != (index in hovered):
            (hovered.add if inside else hovered.discard)(index)
            widget.queue_draw()
        return False
    def key(_window, event):
        state = event.state & (Gdk.ModifierType.CONTROL_MASK | Gdk.ModifierType.SHIFT_MASK | Gdk.ModifierType.MOD1_MASK)
        clipboard = Gtk.Clipboard.get(Gdk.SELECTION_CLIPBOARD)
        if state == Gdk.ModifierType.CONTROL_MASK and Gdk.keyval_to_lower(event.keyval) == Gdk.KEY_v:
            image = clipboard.wait_for_image()
            if image is not None:
                image.savev(str(a.output / 'paste.png'), 'png', [], [])
                result = {'kind': 'image', 'width': image.get_width(), 'height': image.get_height()}
            else:
                result = {'kind': 'text', 'text': clipboard.wait_for_text()}
            save(a.output / 'paste.json', result)
            return True
        if state == (Gdk.ModifierType.CONTROL_MASK | Gdk.ModifierType.SHIFT_MASK) and Gdk.keyval_to_lower(event.keyval) == Gdk.KEY_t:
            clipboard.set_text(SENTINEL, -1)
            return True
        return False
    for index in range(display.get_n_monitors()):
        draws.append(0)
        if a.monitor and index + 1 != a.monitor:
            continue
        monitor = display.get_monitor(index)
        g = monitor.get_geometry()
        monitors.append({'index': index, 'x': g.x, 'y': g.y, 'width': g.width, 'height': g.height,
                         'integerScale': monitor.get_scale_factor(), 'model': monitor.get_model()})
        window = Gtk.Window(title=f'put.gd geometry head {index}')
        window.set_decorated(False)
        window.move(g.x, g.y)
        area = Gtk.DrawingArea()
        area.connect('draw', paint, index)
        if a.named:
            area.add_events(Gdk.EventMask.POINTER_MOTION_MASK | Gdk.EventMask.LEAVE_NOTIFY_MASK)
            area.connect('motion-notify-event', pointer, index)
            area.connect('leave-notify-event', pointer, index)
        window.add(area)
        window.connect('key-press-event', key)
        window.show_all()
        window.fullscreen_on_monitor(Gdk.Screen.get_default(), index)
        windows.append(window)
    deadline = time.monotonic() + 10
    failure = []
    def ready():
        actual = []
        for i, window in enumerate(windows):
            if window.get_window() is None:
                if time.monotonic() < deadline:
                    return True
                failure.append('Compositor did not map the fixture before deadline')
                Gtk.main_quit()
                return False
            placed = display.get_monitor_at_window(window.get_window()).get_geometry()
            actual.append({**monitors[i], 'allocatedWidth': window.get_allocated_width(),
                           'allocatedHeight': window.get_allocated_height(),
                           'placedRect': [placed.x, placed.y, placed.width, placed.height],
                           'draws': draws[monitors[i]['index']],
                           'fullscreen': bool(window.get_window().get_state() & Gdk.WindowState.FULLSCREEN)})
        complete = geometry_ready(actual)
        if not complete:
            if time.monotonic() < deadline:
                return True
            save(a.output / 'readiness-failure.json', {'attempt': a.attempt, 'pid': os.getpid(), 'monitors': actual})
            failure.append('Compositor did not acknowledge separately drawn fullscreen windows before deadline')
            Gtk.main_quit()
            return False
        save(a.output / 'ready.json', {'backend': type(display).__name__, 'monitors': actual,
                                     'attempt': a.attempt, 'pid': os.getpid(),
                                     'colors': COLORS, 'tile': TILE, 'motion': a.motion, 'named': a.named})
        return False
    GLib.timeout_add(100, ready)
    def animate():
        tick[0] += 1
        if a.motion:
            for window in windows:
                window.queue_draw()
        return True
    GLib.timeout_add(33, animate)
    def follow_scene():
        try:
            wanted = json.loads((a.output / 'scene.json').read_text())
        except (OSError, ValueError):
            return True
        if wanted != scene:
            scene.update(wanted)
            drawn = list(draws)
            for window in windows:
                window.queue_draw()
            def presented():
                if any(draws[m['index']] <= drawn[m['index']] for m in monitors):
                    return True
                save(a.output / 'scene-drawn.json', scene)
                return False
            GLib.timeout_add(50, presented)
        return True
    if a.named:
        GLib.timeout_add(100, follow_scene)
    def counts():
        save(a.output / 'frame-counts.json', {'draws': draws, 'ticks': tick[0]})
        return True
    GLib.timeout_add(1000, counts)
    # A normal signal handler also works when input EOF arrives during an output change.
    GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, signal.SIGTERM, lambda: (Gtk.main_quit(), False)[1])
    Gtk.main()
    if failure:
        raise SystemExit(failure[0])


if __name__ == '__main__':
    main()
