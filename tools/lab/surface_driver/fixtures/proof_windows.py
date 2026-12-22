"""Small GTK windows for the text recipes, run on the target by its own Python.

``page`` covers the first monitor with known text or a known picture, at a place it reports.
``paste`` is an ordinary application to paste into; it saves what it was given. ``files`` offers files to
drag, as a file manager does. None uses any put.gd code, so what the page shows and what the paste
received are independent of the app.

Commands arrive as JSON lines on a FIFO; reports leave as JSON lines on standard output.
"""
import json
import os
import sys

import gi

gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk  # noqa: E402

PAGE_TITLE = 'putgd synthetic fixture'
PASTE_TITLE = 'putgd paste target'
FILES_TITLE = 'putgd files'


def say(**row):
    print(json.dumps(row), flush=True)


class Page:
    """White, one image pixel to one screen pixel.

    A picture sits in the middle unless asked for ``top``. Text sits near the top, where the paste window doesn't cover it:
    a full-screen page hides the panel unless another window is in front.
    """

    def __init__(self):
        self.window = Gtk.Window(title=PAGE_TITLE)
        self.window.set_decorated(False)
        self.window.override_background_color(Gtk.StateFlags.NORMAL, Gdk.RGBA(1, 1, 1, 1))
        self.area = Gtk.DrawingArea()
        self.area.connect('draw', self.draw)
        self.window.add(self.area)
        self.content, self.serial = {'lines': []}, 0
        display = Gdk.Display.get_default()
        self.monitor = display.get_monitor(0)
        self.window.fullscreen_on_monitor(display.get_default_screen(), 0)
        self.window.show_all()
        self.window.present()

    def do(self, command):
        if command['do'] == 'show':
            self.content, self.serial = command, self.serial + 1
            self.pixbuf = GdkPixbuf.Pixbuf.new_from_file(command['image']) if command.get('image') else None
            self.area.queue_draw()
        elif command['do'] == 'raise':
            self.window.present()

    def draw(self, area, cr):
        box, scale = self.monitor.get_geometry(), area.get_scale_factor()
        width, height = area.get_allocated_width(), area.get_allocated_height()
        cr.set_source_rgb(1, 1, 1)
        cr.paint()
        if self.content.get('image'):
            w, h = self.pixbuf.get_width() / scale, self.pixbuf.get_height() / scale
            x, y = int((width - w) / 2), int(height * .18 if self.content.get('top') else (height - h) / 2)
            surface = Gdk.cairo_surface_create_from_pixbuf(self.pixbuf, scale, None)
            cr.set_source_surface(surface, x, y)
            cr.paint()
        else:
            from gi.repository import Pango, PangoCairo
            layout = PangoCairo.create_layout(cr)
            layout.set_font_description(Pango.FontDescription(self.content.get('font', 'Sans 22')))
            layout.set_text('\n'.join(self.content['lines']), -1)
            w, h = layout.get_pixel_size()
            x, y = int((width - w) / 2), int(height * .18)
            cr.set_source_rgb(0, 0, 0)
            cr.move_to(x, y)
            PangoCairo.show_layout(cr, layout)
        # The monitor's place plus the window's own: right only while the page covers the monitor,
        # so the report carries both sizes for the driver to check.
        say(state='drawn', serial=self.serial, rect=[box.x + x, box.y + y, int(w), int(h)], scale=scale,
            window=[width, height], monitor=[box.x, box.y, box.width, box.height])
        return False


class Paste:
    """A text editor that also accepts a pasted picture. Ctrl+V is handled by GTK as anywhere else."""

    def __init__(self, folder):
        self.folder, self.count = folder, 0
        self.window = Gtk.Window(title=PASTE_TITLE)
        self.window.set_default_size(560, 220)
        self.window.set_position(Gtk.WindowPosition.CENTER)
        self.view = Gtk.TextView()
        self.view.connect('paste-clipboard', self.pasted)
        self.view.connect('key-press-event', self.key)
        self.window.add(self.view)
        self.window.connect('focus-in-event', lambda *_: say(state='focused'))
        self.window.show_all()
        self.view.grab_focus()
        self.window.present()

    def do(self, command):
        if command['do'] == 'clear':
            self.view.get_buffer().set_text('')
            say(state='cleared')
        elif command['do'] == 'raise':
            self.window.present()

    def key(self, _view, event):
        paste = event.state & Gdk.ModifierType.CONTROL_MASK and Gdk.keyval_to_lower(event.keyval) == Gdk.KEY_v
        clipboard = Gtk.Clipboard.get(Gdk.SELECTION_CLIPBOARD)
        if not paste or clipboard.wait_is_text_available() or not clipboard.wait_is_image_available():
            return False
        picture = clipboard.wait_for_image()
        self.save('png', lambda path: picture.savev(path, 'png', [], []))
        buffer = self.view.get_buffer()
        buffer.insert_pixbuf(buffer.get_end_iter(), picture)
        return True

    def pasted(self, _view):
        # GTK fills the buffer after this signal; read it once the paste is in.
        before = self.text()
        tries = [0]

        def check():
            tries[0] += 1
            now = self.text()
            if now == before and tries[0] < 40:
                return True
            self.save('txt', lambda path: open(path, 'x', encoding='utf-8').write(now))
            return False
        GLib.timeout_add(50, check)

    def text(self):
        buffer = self.view.get_buffer()
        return buffer.get_text(buffer.get_start_iter(), buffer.get_end_iter(), True)

    def save(self, kind, write):
        self.count += 1
        path = os.path.join(self.folder, 'pasted-%d.%s' % (self.count, kind))
        write(path)
        say(state='pasted', kind=kind, path=path, count=self.count)


class Files:
    """One label to drag files from, in the top left corner."""

    def __init__(self):
        self.window = Gtk.Window(title=FILES_TITLE)
        self.window.set_default_size(220, 120)
        self.window.move(24, 24)
        self.source, self.uris = Gtk.EventBox(), []
        self.source.add(Gtk.Label(label='files to drag'))
        self.source.drag_source_set(Gdk.ModifierType.BUTTON1_MASK, [], Gdk.DragAction.COPY)
        self.source.drag_source_add_uri_targets()
        self.source.connect('drag-data-get', lambda _w, _c, data, _i, _t: data.set_uris(self.uris))
        self.window.add(self.source)
        self.window.show_all()
        self.window.present()

    def do(self, command):
        if command['do'] == 'offer':
            self.uris = [GLib.filename_to_uri(path) for path in command['paths']]
            say(state='offered', count=len(self.uris))
        elif command['do'] == 'raise':
            self.window.present()


def main():
    mode, fifo, folder = sys.argv[1:4]
    GLib.set_prgname('putgd-proof-' + mode)
    window = {'page': Page, 'files': Files}.get(mode, lambda: Paste(folder))()
    descriptor = os.open(fifo, os.O_RDWR | os.O_NONBLOCK)
    pending = [b'']

    def read(_source, _condition):
        try:
            pending[0] += os.read(descriptor, 65536)
        except BlockingIOError:
            return True
        *lines, pending[0] = pending[0].split(b'\n')
        for line in lines:
            command = json.loads(line)
            if command['do'] == 'quit':
                Gtk.main_quit()
                return False
            window.do(command)
        return True
    GLib.io_add_watch(descriptor, GLib.IO_IN, read)
    window.window.connect('destroy', Gtk.main_quit)
    say(state='ready')
    Gtk.main()


if __name__ == '__main__':
    main()
