"""Shift, Ctrl or Alt held on a real desktop, over the VNC connection the pointer uses.

``DriverContext.hold`` is the way in. The key comes up in four ways:

* when the with body ends, however it ends;
* after ``SECONDS`` at the latest, by a timer in this process;
* when a release can't be sent: the connection is closed;
* when this process dies: the kernel closes the connection.

The last two only work where the desktop's VNC server lets go of the keys of a connection
that ends. ``tools/lab/held_key_proof.py`` kills a holding process and watches the key; a
desktop's profile gets ``held_key_proof`` only after that ran there.
"""
import threading

from .api import RecipeBlocked

KEYS = ('shift', 'ctrl', 'alt')
SECONDS = 5


class HeldModifier:
    """The two calls ``_HeldKeys`` makes, for one modifier."""

    def __init__(self, target, seconds=SECONDS):
        self.target, self.seconds = target, seconds
        self.connection = self.timer = None
        self.late = threading.Event()

    def key_state(self, codes, down):
        """The press. Called with the deadline signals blocked, so the timer's thread never takes one."""
        (code,) = codes
        if code not in KEYS or not down:
            raise ValueError('only a press of Shift, Ctrl or Alt')
        connection = self.target.vnc()
        if verify := getattr(self.target, '_verify_endpoints', None):
            verify()
        self.target.heartbeat(force=True)   # nothing between the lock check and the press
        self.connection = connection
        self.target._in_gesture = True      # a lock check at each pointer step would eat the five seconds
        self.timer = threading.Timer(self.seconds, self._time_is_up, [code])
        self.timer.daemon = True
        self.timer.start()
        connection.key_state(code, True)

    def _time_is_up(self, code):
        self.late.set()
        self._let_go(code)

    def _let_go(self, code):
        """Key up, whatever the lock says. Without a connection there is no key left to hold."""
        try:
            self.connection.key_state(code, False)
        except OSError:
            self.connection.close()
            self.target._rfb = None
            raise

    def release_keys(self, codes):
        self.target._in_gesture = False
        if self.connection is None:   # the lock was lost before the press
            return
        self.timer.cancel()
        self._let_go(codes[0])
        if self.late.is_set():
            raise RecipeBlocked('a key was held for %g seconds and let go in the middle of the step' % self.seconds)
