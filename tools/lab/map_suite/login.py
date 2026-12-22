"""A login key for one run. The image needs none: its desktop signs in by itself, so the public half is typed there."""
import contextlib
import subprocess
import threading
import time

from tools.lab import lab

SHIFTED = {'_': 'minus', '+': 'equal', '>': 'dot', '"': 'apostrophe', '~': 'grave_accent'}
PLAIN = {' ': 'spc', '-': 'minus', '=': 'equal', '/': 'slash', '.': 'dot', ';': 'semicolon', "'": 'apostrophe', '\\': 'backslash', '\n': 'ret'}
# How a desktop opens a place to type a command in: its keys, and the seconds that takes. {} is the command.
TERMINAL, DIALOG = (('ctrl', 'alt', 't'), 5, '{}; exit\n'), (('alt', 'f2'), 3, 'sh -c "{}"\n')
OPENED = {'fedora-gnome-wayland': DIALOG, 'kubuntu-kde-wayland': DIALOG, 'omarchy-hyprland-wayland': (('meta_l', 'ret'), 4, '{}; exit\n')}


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


@contextlib.contextmanager
def typed_in(run, desktop, key):
    """While the machine starts, type KEY's public half into its desktop, again every half minute until this ends."""
    public = ' '.join(key.with_suffix('.pub').read_text().split()[:2])
    command = "printf '\\n%s\\n' >> ~/.ssh/authorized_keys; sync" % public
    ended = threading.Event()

    def work():
        while not (run / 'qmp.sock').exists():
            if ended.wait(.5):
                return
        pause = 40
        while not ended.wait(pause):
            with contextlib.suppress(OSError, lab.LabError, ValueError):
                write(run, desktop, command)
            pause = 30
    thread = threading.Thread(target=work, daemon=True)
    thread.start()
    try:
        yield
    finally:
        ended.set()
        thread.join(30)
