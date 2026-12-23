"""The window that shows marker.py's stamps, run on the target by its own Python (GTK 3).

    marker_window.py WANTED DRAWN MONITOR full|WIDTH HEIGHT

WANTED holds [serial, stamp]. When it changes, the window draws that stamp all over and writes the serial to DRAWN.
"""
import json
from pathlib import Path
import sys

BLOCK, PITCH = 6, 64     # pixels: the side of a block, and from one stamp to the next
EDGE = (PITCH - 9 * BLOCK) // 2


def blocks(stamp, width, height):
    """The black rectangles of a white page full of STAMP: x, y, width, height."""
    for top in range(EDGE, height, PITCH):
        for left in range(EDGE, width, PITCH):
            for column, row, length in stamp:
                yield left + column * BLOCK, top + row * BLOCK, length * BLOCK, BLOCK


def main():
    import gi
    gi.require_version('Gtk', '3.0')
    gi.require_version('Gdk', '3.0')
    from gi.repository import Gdk, GLib, Gtk
    wanted, drawn, monitor, *size = sys.argv[1:]
    wanted, drawn, monitor, shown = Path(wanted), Path(drawn), int(monitor), [0, []]
    window = Gtk.Window(title='putgd marker')
    window.set_decorated(False)
    area = Gtk.DrawingArea()
    window.add(area)

    def draw(widget, paint):
        paint.set_source_rgb(1, 1, 1)
        paint.paint()
        paint.set_source_rgb(0, 0, 0)
        for rectangle in blocks(shown[1], widget.get_allocated_width(), widget.get_allocated_height()):
            paint.rectangle(*rectangle)
        paint.fill()
        # Only after this frame has gone to the desktop.
        GLib.timeout_add(50, lambda serial: drawn.write_text(str(serial)) and False, shown[0])

    def follow():
        try:
            now = json.loads(wanted.read_text())
        except (OSError, ValueError):
            return True
        if now != shown:
            shown[:] = now
            area.queue_draw()
        return True
    area.connect('draw', draw)
    window.connect('destroy', Gtk.main_quit)
    if size == ['full']:
        window.show_all()
        window.fullscreen_on_monitor(Gdk.Screen.get_default(), monitor)
    else:
        place = Gdk.Display.get_default().get_monitor(monitor).get_geometry()
        window.set_default_size(*map(int, size))
        window.move(place.x + 80, place.y + 120)
        window.set_keep_above(True)
        window.set_accept_focus(False)
        window.set_skip_taskbar_hint(True)
        window.show_all()
    GLib.timeout_add(20, follow)
    Gtk.main()


if __name__ == '__main__':
    main()
