"""Keeps the Python tests away from the desktop of whoever starts them, also when a stand-in was forgotten.

Importing this package is enough: in this process and in what it starts there is no display, the session bus is an
address where nothing answers, and XDG_RUNTIME_DIR is an empty private folder, removed at the end. A forgotten
notify-send, gdbus or Gio.bus_get_sync() then fails at once. A test that starts a bus or a compositor of its own gives
its address to what it starts, as before.

tools/ci/contracts.py does this for each suite, conftest.py for pytest, and `python3 -m unittest tests.desktop.test_x`
by importing the package.

Not covered:
- `python3 tests/desktop/test_x.py` and `unittest discover -s tests/desktop` by hand, for a file that imports nothing
  from `tests`.
- Code that looks for the desktop itself, in /proc/PID/environ or under /run/user, as session_environment() in
  tools/lab/record_run.py does. Such a function always needs a stand-in.
- The system bus, /dev/uinput, sudo, and settings that are files in the home folder.
A test that swallows the error still passes, but it has reached nothing.
"""
import atexit
import os
import shutil
import tempfile

NO_BUS = 'unix:path=/nonexistent/no-desktop-in-tests'
# Each of these leads to a running session by itself. The other sockets of one are found through XDG_RUNTIME_DIR.
SESSION = ('DISPLAY', 'XAUTHORITY', 'WAYLAND_DISPLAY', 'WAYLAND_SOCKET', 'AT_SPI_BUS_ADDRESS', 'DBUS_STARTER_ADDRESS', 'SWAYSOCK', 'I3SOCK',
           'NIRI_SOCKET', 'HYPRLAND_INSTANCE_SIGNATURE', 'PIPEWIRE_RUNTIME_DIR', 'PIPEWIRE_REMOTE', 'PULSE_SERVER')
DONE = 'PUTGD_TESTS_WITHOUT_DESKTOP'    # so that a process a test starts keeps the bus or display the test gave it


def without_desktop(environment, runtime):
    """A copy of ENVIRONMENT that leads to no desktop, with the empty private folder RUNTIME."""
    kept = {name: value for name, value in environment.items() if name not in SESSION}
    # ydotool alone looks in /tmp when it is told nothing.
    return {**kept, 'XDG_RUNTIME_DIR': str(runtime), 'DBUS_SESSION_BUS_ADDRESS': NO_BUS, 'YDOTOOL_SOCKET': '/nonexistent/ydotool', DONE: '1'}


def leave_desktop():
    if DONE in os.environ:
        return
    runtime, owner = tempfile.mkdtemp(prefix='putgd-tests-'), os.getpid()     # mode 0700
    changed = without_desktop(os.environ, runtime)
    for name in set(os.environ) - set(changed):
        del os.environ[name]
    os.environ.update(changed)

    def remove():
        if os.getpid() == owner:    # not in a fork
            shutil.rmtree(runtime, ignore_errors=True)
    atexit.register(remove)


leave_desktop()
