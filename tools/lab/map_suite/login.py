"""A login key for one run. The image needs none: its desktop signs in by itself, so the public half is typed there."""
import contextlib
import subprocess
import threading
import time

from tools.lab import lab

SHIFTED = {'_': 'minus', '+': 'equal', '>': 'dot', '"': 'apostrophe', '~': 'grave_accent', '|': 'backslash'}
PLAIN = {' ': 'spc', '-': 'minus', '=': 'equal', '/': 'slash', '.': 'dot', ';': 'semicolon', "'": 'apostrophe', '\\': 'backslash', '\n': 'ret'}
# How a desktop opens a place to type a command in: its keys, and the seconds that takes. {} is the command.
TERMINAL, DIALOG = (('ctrl', 'alt', 't'), 5, '{}; exit\n'), (('alt', 'f2'), 3, 'sh -c "{}"\n')
OPENED = {'fedora-gnome-wayland': DIALOG, 'kubuntu-kde-wayland': DIALOG, 'aurora-kde-wayland': DIALOG, 'omarchy-hyprland-wayland': (('meta_l', 'ret'), 4, '{}; exit\n')}

# Seconds until the first typing. Two guests of Aurora on a busy machine stood at the login screen after five minutes, with the command in the
# password field (2026-12-24).
FIRST, FIRST_ON = 40, {'aurora-kde-wayland': 120}


def new_key(out):
    key = out / 'login'
    subprocess.run(['ssh-keygen', '-q', '-t', 'ed25519', '-N', '', '-C', 'map-suite', '-f', str(key)], check=True)
    return key


def forget(out):
    for name in ('login', 'login.pub'):
        (out / name).unlink(missing_ok=True)


def tap(qmp, *keys):
    for down, order in ((True, keys), (False, keys[::-1])):
        qmp.execute('input-send-event', {'events': [
            {'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': key}}} for key in order]})
        time.sleep(.012)


def write(run, desktop, command):
    keys, wait, form = OPENED.get(desktop, TERMINAL)
    if form is DIALOG[2]:
        command = command.replace('\\', '\\\\')
    with lab.QMP(run / 'qmp.sock', timeout=60) as qmp:
        tap(qmp, *keys)
        time.sleep(wait)
        for letter in form.format(command):
            if letter in SHIFTED or letter.isupper():
                tap(qmp, 'shift', SHIFTED.get(letter, letter.lower()))
            else:
                tap(qmp, PLAIN.get(letter, letter))


def on_console(run, public):
    """The NixOS guest's Hyprland binds no key to a terminal, so sign in on a text console with the image's published login.

    NixOS reads no keys from the home folder, and writes its own file again when it starts: guest.py then gives
    the guest a system that has the key."""
    command = "printf '\\n%s\\n' | sudo tee -a /etc/ssh/authorized_keys.d/lab; exit" % public
    with lab.QMP(run / 'qmp.sock', timeout=60) as qmp:
        tap(qmp, 'ctrl', 'alt', 'f4')
        time.sleep(3)
        for line, wait in (('lab', 2), ('putgd-lab', 3), (command, 1)):
            for letter in line + '\n':
                if letter in SHIFTED or letter.isupper():
                    tap(qmp, 'shift', SHIFTED.get(letter, letter.lower()))
                else:
                    tap(qmp, PLAIN.get(letter, letter))
            time.sleep(wait)
        tap(qmp, 'ctrl', 'alt', 'f1')


@contextlib.contextmanager
def typed_in(run, desktop, key):
    """While the machine starts, type KEY's public half into its desktop, again every half minute until this ends.

    What its screen shows just before the first time is kept beside the machine's disk, as before-typing-head0.ppm. lab.py keeps
    boot-timeout-head0.ppm there if the machine never lets us in."""
    public = ' '.join(key.with_suffix('.pub').read_text().split()[:2])
    command = "printf '\\n%s\\n' >> ~/.ssh/authorized_keys; sync" % public
    ended = threading.Event()

    def work():
        while not (run / 'qmp.sock').exists():
            if ended.wait(.5):
                return
        pause, first = FIRST_ON.get(desktop, FIRST), True
        while not ended.wait(pause):
            if first:
                with contextlib.suppress(OSError, lab.LabError, ValueError):
                    lab.screenshot(run, 'before-typing')
            with contextlib.suppress(OSError, lab.LabError, ValueError):
                if desktop.startswith('nixos'):
                    on_console(run, public)
                else:
                    write(run, desktop, command)
            pause, first = 30, False
    thread = threading.Thread(target=work, daemon=True)
    thread.start()
    try:
        yield
    finally:
        ended.set()
        thread.join(30)
