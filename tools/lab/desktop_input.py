"""A keyboard, a mouse and two-finger scrolling through the desktop's own remote control (Python and system libraries only).

For the lab's containers. They share the machine's kernel, so a device made with /dev/uinput would belong to the whole
machine, and their desktops don't read the machine's devices. The class for each desktop has the same methods as
gui_fuzz/uinput.py's Devices, and swipe().
"""
import ctypes
import os
import select
import socket
import struct
import time

try:
    from .gui_fuzz.uinput import BTN, KEYS
except ImportError:                 # copied beside uinput.py into a run's folder
    from uinput import BTN, KEYS

SWIPE_STEPS = 40                    # one each 10 ms, as a touchpad reports
SWIPE_PIXELS = .3                   # of the screen for a step of a touchpad with 40 steps per mm, as libinput has it


class NoInput(Exception):
    """This desktop gave no way to send input."""


class _Devices:
    """What every desktop does the same way. A subclass has _key, _button, _rel, _notch, _smooth and _lift."""

    def __init__(self):
        self.down = {}

    def key(self, name, pressed):
        self._key(KEYS[name], pressed)
        self._holds(self._key, KEYS[name], pressed)

    def button(self, name, pressed):
        self._button(BTN[name], pressed)
        self._holds(self._button, BTN[name], pressed)

    def _holds(self, how, code, pressed):
        if pressed:
            self.down[code] = how
        else:
            self.down.pop(code, None)

    def rel(self, dx, dy):
        if int(dx) or int(dy):
            self._rel(int(dx), int(dy))

    def wheel(self, notches):
        """Up for a positive number, as the kernel counts them."""
        for _ in range(abs(notches)):
            self._notch(-1 if notches > 0 else 1)
            time.sleep(.012)

    def swipe(self, distance):
        """Two fingers move DISTANCE steps of a touchpad in about 0.4 s, stop, and are lifted. It shows what a page makes of smooth scrolling,
        not what the desktop makes of two fingers: that comes from the hardware's driver."""
        for _ in range(SWIPE_STEPS):
            self._smooth(distance * SWIPE_PIXELS / SWIPE_STEPS)
            time.sleep(.01)
        time.sleep(.12)
        self._lift()

    def close(self):
        for code, how in list(self.down.items()):
            how(code, False)
        self.down.clear()


def _session_bus():
    from gi.repository import Gio
    return Gio.bus_get_sync(Gio.BusType.SESSION)


class Gnome(_Devices):
    """GNOME's own remote control. It ends with this process's connection to the bus."""
    NAME = 'org.gnome.Mutter.RemoteDesktop'
    FINISH, FINGER = 1, 4

    def __init__(self):
        super().__init__()
        from gi.repository import GLib
        self.variant, self.bus = GLib.Variant, _session_bus()
        self.path = self.bus.call_sync(self.NAME, '/org/gnome/Mutter/RemoteDesktop', self.NAME, 'CreateSession', None, None, 0, -1).unpack()[0]
        self._send('Start')

    def _send(self, method, signature=None, *values):
        self.bus.call_sync(self.NAME, self.path, self.NAME + '.Session', method,
                           self.variant(signature, values) if signature else None, None, 0, -1)

    def _key(self, code, pressed):
        self._send('NotifyKeyboardKeycode', '(ub)', code, bool(pressed))

    def _button(self, code, pressed):
        self._send('NotifyPointerButton', '(ib)', code, bool(pressed))

    def _rel(self, dx, dy):
        self._send('NotifyPointerMotionRelative', '(dd)', float(dx), float(dy))

    def _notch(self, down):
        self._send('NotifyPointerAxisDiscrete', '(ui)', 0, down)

    def _smooth(self, down):
        self._send('NotifyPointerAxis', '(ddu)', 0., float(down), self.FINGER)

    def _lift(self):
        self._send('NotifyPointerAxis', '(ddu)', 0., 0., self.FINGER | self.FINISH)

    def close(self):
        super().close()
        self._send('Stop')


class Plasma(_Devices):
    """KWin's input server, through libei."""
    disconnected = False
    DISCONNECT, SEAT_ADDED, DEVICE_REMOVED, DEVICE_PAUSED, DEVICE_RESUMED = 2, 3, 6, 7, 8
    POINTER, KEYBOARD, SCROLL, BUTTON = 1, 4, 16, 32
    P, I, U, B, D = ctypes.c_void_p, ctypes.c_int, ctypes.c_uint32, ctypes.c_bool, ctypes.c_double
    CALLS = {'new_sender': (P, P), 'configure_name': (None, P, ctypes.c_char_p), 'setup_backend_fd': (I, P, I), 'get_fd': (I, P),
             'dispatch': (None, P), 'get_event': (P, P), 'event_get_type': (I, P), 'event_get_seat': (P, P), 'event_get_device': (P, P),
             'event_unref': (P, P), 'seat_bind_capabilities': (None, P), 'device_ref': (P, P), 'device_has_capability': (B, P, I),
             'device_start_emulating': (None, P, U), 'device_keyboard_key': (None, P, U, B), 'device_pointer_motion': (None, P, D, D),
             'device_button_button': (None, P, U, B), 'device_scroll_discrete': (None, P, ctypes.c_int32, ctypes.c_int32),
             'device_scroll_delta': (None, P, D, D), 'device_scroll_stop': (None, P, B, B), 'device_frame': (None, P, ctypes.c_uint64),
             'now': (ctypes.c_uint64, P)}

    def __init__(self):
        super().__init__()
        from gi.repository import GLib
        self.bus = _session_bus()     # KWin takes the devices away when this connection ends
        reply, fds = self.bus.call_with_unix_fd_list_sync(
            'org.kde.KWin', '/org/kde/KWin/EIS/RemoteDesktop', 'org.kde.KWin.EIS.RemoteDesktop', 'connectToEIS',
            GLib.Variant('(i)', (7,)), GLib.VariantType('(hi)'), 0, -1, None, None)
        library, self.ei = ctypes.CDLL('libei.so.1'), {}
        for name, (result, *arguments) in self.CALLS.items():
            call = self.ei[name] = getattr(library, 'ei_' + name)
            call.restype, call.argtypes = result, arguments
        self.context, self.ready, self.turn = self.ei['new_sender'](None), {}, 0
        self.ei['configure_name'](self.context, b'putgd-lab')
        if self.ei['setup_backend_fd'](self.context, os.dup(fds.get(reply.unpack()[0]))):
            raise NoInput("KWin's input server did not answer")

    def _device(self, capability):
        """KWin makes its devices anew when the screens change, so look at what it said before each use."""
        if self.disconnected:
            raise NoInput("KWin disconnected the test mouse")
        end = time.monotonic() + 10
        while True:
            self.ei['dispatch'](self.context)
            while event := self.ei['get_event'](self.context):
                try:
                    self._heard(event)
                finally:
                    self.ei['event_unref'](event)
            for device in self.ready.values():
                if self.ei['device_has_capability'](device, capability):
                    return device
            if time.monotonic() > end:
                raise NoInput('KWin gave no device for capability %d' % capability)
            select.select([self.ei['get_fd'](self.context)], [], [], .1)

    def _heard(self, event):
        kind = self.ei['event_get_type'](event)
        if kind == self.DISCONNECT:
            self.disconnected = True   # the last event, even when a drag still has a button down
            self.down.clear()          # the server has already removed the devices
            raise NoInput("KWin disconnected the test mouse")
        if kind == self.SEAT_ADDED:
            wanted = [ctypes.c_int(value) for value in (self.POINTER, self.KEYBOARD, self.SCROLL, self.BUTTON)]
            self.ei['seat_bind_capabilities'](self.ei['event_get_seat'](event), *wanted, None)
        elif kind == self.DEVICE_RESUMED:
            device, self.turn = self.ei['event_get_device'](event), self.turn + 1
            self.ei['device_start_emulating'](device, self.turn)
            self.ready[device] = self.ei['device_ref'](device)
        elif kind in (self.DEVICE_PAUSED, self.DEVICE_REMOVED):
            self.ready.pop(self.ei['event_get_device'](event), None)

    def _do(self, capability, name, *values):
        device = self._device(capability)
        self.ei[name](device, *values)
        self.ei['device_frame'](device, self.ei['now'](self.context))

    def _key(self, code, pressed):
        self._do(self.KEYBOARD, 'device_keyboard_key', code, bool(pressed))

    def _button(self, code, pressed):
        self._do(self.BUTTON, 'device_button_button', code, bool(pressed))

    def _rel(self, dx, dy):
        self._do(self.POINTER, 'device_pointer_motion', dx, dy)

    def _notch(self, down):
        self._do(self.SCROLL, 'device_scroll_discrete', 0, 120 * down)

    def _smooth(self, down):
        self._do(self.SCROLL, 'device_scroll_delta', 0, down)

    def _lift(self):
        self._do(self.SCROLL, 'device_scroll_stop', False, True)

    def close(self):
        try:
            super().close()
        except NoInput:
            if not self.disconnected:  # the disconnect can itself arrive during release
                raise


class X11(_Devices):
    """The X server's test extension. It has no smooth scrolling."""
    BUTTONS = {BTN['left']: 1, BTN['middle']: 2, BTN['right']: 3}
    NAMES = {'esc': 'Escape', 'backspace': 'BackSpace', 'enter': 'Return', 'pageup': 'Prior', 'pagedown': 'Next', 'ctrl': 'Control_L',
             'shift': 'Shift_L', 'alt': 'Alt_L', 'dot': 'period', **{name: name.title() for name in (
                 'tab', 'delete', 'home', 'end', 'up', 'down', 'left', 'right', *('f%d' % n for n in range(1, 11)))}}

    def __init__(self):
        super().__init__()
        self.x11, self.test = ctypes.CDLL('libX11.so.6'), ctypes.CDLL('libXtst.so.6')
        self.x11.XOpenDisplay.restype = ctypes.c_void_p
        self.x11.XStringToKeysym.restype = ctypes.c_ulong
        self.x11.XKeysymToKeycode.restype = ctypes.c_ubyte
        self.display = ctypes.c_void_p(self.x11.XOpenDisplay(None))
        if not self.display:
            raise NoInput('the X display could not be opened')

    def _do(self, name, *values):
        getattr(self.test, name)(self.display, *values, ctypes.c_ulong(0))
        self.x11.XSync(self.display, 0)

    def key(self, name, pressed):
        """By its meaning: a virtual X server numbers some keys unlike the kernel, so its Down key was the Windows key."""
        code = self.x11.XKeysymToKeycode(self.display, ctypes.c_ulong(self.x11.XStringToKeysym(self.NAMES.get(name, name).encode())))
        if not code:
            raise NoInput('the X display has no key for ' + name)
        self._key(code, pressed)
        self._holds(self._key, code, pressed)

    def _key(self, code, pressed):
        self._do('XTestFakeKeyEvent', code, int(pressed))

    def _button(self, code, pressed):
        self._do('XTestFakeButtonEvent', self.BUTTONS[code], int(pressed))

    def _rel(self, dx, dy):
        self._do('XTestFakeRelativeMotionEvent', dx, dy)

    def _notch(self, down):
        for pressed in (1, 0):
            self._do('XTestFakeButtonEvent', 5 if down > 0 else 4, pressed)

    def swipe(self, distance):
        raise NotImplementedError('two-finger scrolling, which the X server gives a test no way to send')

    def close(self):
        super().close()
        self.x11.XCloseDisplay(self.display)


class Wlroots(_Devices):
    """Wayland's virtual keyboard and pointer, which labwc and Hyprland have. It speaks to the compositor itself."""
    KEYBOARDS, POINTERS = 'zwp_virtual_keyboard_manager_v1', 'zwlr_virtual_pointer_manager_v1'
    WHEEL, FINGER = 0, 1

    def __init__(self):
        super().__init__()
        path = os.path.join(os.environ['XDG_RUNTIME_DIR'], os.environ['WAYLAND_DISPLAY'])
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.socket.settimeout(5)
        self.socket.connect(path)
        self.heard, self.last, self.offered, self.done = b'', 1, {}, set()
        self.registry = self._new()
        self._send(1, 1, 'I', self.registry)
        self._answered()
        seat = self._bind('wl_seat')
        keyboards, pointers = self._bind(self.KEYBOARDS), self._bind(self.POINTERS)
        self.keyboard, self.pointer = self._new(), self._new()
        self._send(keyboards, 0, 'II', seat, self.keyboard)
        self._send(pointers, 0, 'II', seat, self.pointer)
        self._layout()
        self._answered()

    def _layout(self):
        """The US layout, whose modifiers this side has to work out itself."""
        self.xkb = xkb = ctypes.CDLL('libxkbcommon.so.0')
        for name in ('xkb_context_new', 'xkb_keymap_new_from_names', 'xkb_state_new'):
            getattr(xkb, name).restype = ctypes.c_void_p
        xkb.xkb_keymap_get_as_string.restype = ctypes.c_char_p
        layout = ctypes.c_void_p(xkb.xkb_keymap_new_from_names(ctypes.c_void_p(xkb.xkb_context_new(0)), None, 0))
        if not layout:
            raise NoInput('the keyboard layout could not be loaded')
        self.keys = ctypes.c_void_p(xkb.xkb_state_new(layout))
        text = xkb.xkb_keymap_get_as_string(layout, 1) + b'\0'
        with os.fdopen(os.memfd_create('layout'), 'wb') as file:
            file.write(text)
            file.flush()
            self.socket.sendmsg([struct.pack('<IIII', self.keyboard, 16 << 16, 1, len(text))],
                                [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack('i', file.fileno()))])

    def _new(self):
        self.last += 1
        return self.last

    def _send(self, thing, request, kinds='', *values, text=b''):
        body = struct.pack('<' + kinds, *values) if not text else text
        self.socket.sendall(struct.pack('<II', thing, (8 + len(body)) << 16 | request) + body)

    def _bind(self, name):
        if name not in self.offered:
            raise NoInput('the compositor offers no ' + name)
        thing, raw = self._new(), name.encode() + b'\0'
        self._send(self.registry, 0, text=struct.pack('<II', self.offered[name], len(raw)) + raw + b'\0' * (-len(raw) % 4) + struct.pack('<II', 1, thing))
        return thing

    def _answered(self):
        """Until the compositor has done everything so far."""
        call = self._new()
        self._send(1, 0, 'I', call)
        while call not in self.done:
            part = self.socket.recv(65536)
            if not part:
                raise NoInput('the compositor closed the connection')
            self.heard += part
            while len(self.heard) >= 8 and len(self.heard) >= (size := struct.unpack_from('<I', self.heard, 4)[0] >> 16):
                thing, word = struct.unpack_from('<II', self.heard)
                body, self.heard = self.heard[8:size], self.heard[size:]
                self._event(thing, word & 0xffff, body)
        self.done.discard(call)

    def _event(self, thing, event, body):
        if (thing, event) == (1, 0):
            raise NoInput('the compositor refused: ' + body[12:].rstrip(b'\0').decode(errors='replace'))
        if (thing, event) == (self.registry, 0):
            name, size = struct.unpack_from('<II', body)
            self.offered[body[8:7 + size].decode()] = name
        elif event == 0:
            self.done.add(thing)

    @staticmethod
    def _now():
        return int(time.monotonic() * 1000) & 0xffffffff

    def _point(self, *requests):
        for number, kinds, *values in (*requests, (4, '')):    # 4 ends a frame
            self._send(self.pointer, number, kinds, *values)
        self._answered()

    def _key(self, code, pressed):
        self._send(self.keyboard, 1, 'III', self._now(), code, int(pressed))
        if self.xkb.xkb_state_update_key(self.keys, code + 8, int(pressed)):
            held = [self.xkb.xkb_state_serialize_mods(self.keys, part) for part in (1, 2, 4)]
            self._send(self.keyboard, 2, 'iiiI', *held, 0)
        self._answered()

    def _button(self, code, pressed):
        self._point((2, 'III', self._now(), code, int(pressed)))

    def _rel(self, dx, dy):
        self._point((0, 'Iii', self._now(), dx * 256, dy * 256))

    def _notch(self, down):
        self._point((5, 'I', self.WHEEL), (7, 'IIii', self._now(), 0, 15 * 256 * down, down))

    def _smooth(self, down):
        self._point((5, 'I', self.FINGER), (3, 'IIi', self._now(), 0, round(down * 256)))

    def _lift(self):
        self._point((5, 'I', self.FINGER), (6, 'II', self._now(), 0))

    def close(self):
        super().close()
        self.socket.close()


def devices():
    """The keyboard and mouse of the desktop this process runs on."""
    names = os.environ.get('XDG_CURRENT_DESKTOP', '').split(':')
    if os.environ.get('XDG_SESSION_TYPE') == 'x11':
        return X11()
    if 'KDE' in names:
        return Plasma()
    return Gnome() if 'GNOME' in names and 'Budgie' not in names else Wlroots()
