"""cover_player.py's full-screen cover, drawing the numbered pattern clips.py can read.

The staged copy keeps cover_player.py's name and its check that the compositor really put the
window on the named output, so a lock's release check still recognises one left behind. Only the
video is replaced: a GTK drawing of a 16-bit counter that advances 120 times a second, over a
moving board and a flat bright panel for covers. ``freeze`` holds the picture and its counter.
Every mouse button and key that reaches this window is a line in its log, so a recipe can tell what
lies on it or lets a press through.
``drawn A B`` is answered in its log with how many different pictures it drew from A to B seconds after number 0: a recording can't show more.
``began`` in its first words is the monotonic time of number 0: what is on screen at a moment can be told from the clock.
"""
from pathlib import Path

from ..api import RecipeBlocked

DRAWING = '''

class Counted:
    """The drawing, with the set_state() cover_player.py calls when it closes."""

    def __init__(self, stack, emit):
        import collections, time
        from gi.repository import Gdk, Gtk
        self.clock, self.began, self.held = time.monotonic, time.monotonic(), None
        self.emit, self.last, self.drawn = emit, None, collections.deque(maxlen=40000)
        area = Gtk.DrawingArea()
        area.set_size_request(640, 320)
        area.set_halign(Gtk.Align.CENTER)
        area.set_valign(Gtk.Align.CENTER)
        area.connect('draw', self.draw)
        area.add_tick_callback(lambda *_: area.queue_draw() or True)
        stack.add_named(area, 'media')
        area.show()
        stack.set_visible_child_name('media')
        window = stack.get_toplevel()
        window.add_events(Gdk.EventMask.BUTTON_PRESS_MASK | Gdk.EventMask.KEY_PRESS_MASK)
        for event in ('button-press-event', 'key-press-event'):
            window.connect(event, lambda *_: emit(ok=True, state='pressed') or True)
        emit(ok=True, state='playing', media='counter', began=self.began)

    def set_state(self, _state):
        pass

    def number(self):
        return int((self.clock() - self.began) * 120) % 65536

    def command(self, name):
        if name == 'freeze' and self.held is None:
            self.held = self.number()
        if name == 'resume':
            self.held = None
        if name.startswith('drawn '):
            since, until = map(float, name.split()[1:])
            self.emit(ok=True, state='drawn', since=since, until=until, pictures=sum(since <= at <= until for at in self.drawn))

    def draw(self, _area, paint):
        number = self.number() if self.held is None else self.held
        if number != self.last:
            self.last = number
            self.drawn.append(self.clock() - self.began)

        def box(red, green, blue, *rect):
            paint.set_source_rgb(red, green, blue)
            paint.rectangle(*rect)
            paint.fill()
        paint.rectangle(0, 0, 640, 320)
        paint.clip()
        box(.06, .1, .14, 0, 0, 640, 320)
        for bit in range(16):
            level = number >> bit & 1
            box(level, level, level, bit * 40 + 2, 4, 36, 48)
        for column in range(-1, 22):
            for row in range(8):
                light = (column + row) % 2
                box(.1 + .77 * light, .3 + .56 * light, .5 - .37 * light,
                    column * 32 + number * 2 % 64 - 32, 56 + row * 32, 32, 32)
        box(.97, .98, 1, 48, 112, 224, 128)
        box(.06, .13, .18, 308, 132, 264, 86)
        paint.set_source_rgb(1, 1, 1)
        paint.select_font_face('Monospace')
        paint.set_font_size(52)
        paint.move_to(350, 194)
        paint.show_text('%05d' % number)


def media_pipeline(args, stack, emit, fail):
    return Counted(stack, emit)

'''
COMMANDS = '''        if state['pipeline'] is not None:
            state['pipeline'].command(command)
        if command == 'raise':
            window.present()
        if command.startswith('whole '):
            asked = []

            def whole():
                if placed() == (target['rect'], target['rect'][2:]):
                    emit(ok=True, state='whole', serial=command.split()[1], asked=len(asked))
                    return False
                asked.append(1)
                window.fullscreen_on_monitor(window.get_screen(), index)
                return len(asked) < 40
            if whole():
                GLib.timeout_add(250, whole)
'''


def source():
    """The staged program. Refuses when cover_player.py no longer has the places this replaces."""
    text = (Path(__file__).resolve().parents[2] / 'cover_player.py').read_text()
    edits = (('\ndef main(argv=None):', DRAWING + '\ndef main(argv=None):'),
             ("        if command == 'media' and state['covered']:", COMMANDS + "        if command == 'media' and state['covered']:"),
             # The drawing needs no GStreamer; its set_state() ignores what closing passes.
             ("            from gi.repository import Gst\n            state['pipeline'].set_state(Gst.State.NULL)",
              "            state['pipeline'].set_state(None)"))
    for anchor, replacement in edits:
        if text.count(anchor) != 1:
            raise RecipeBlocked('cover_player.py no longer matches the counter pattern', issue=672)
        text = text.replace(anchor, replacement)
    return text
