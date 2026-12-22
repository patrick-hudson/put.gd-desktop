#!/usr/bin/env python3
"""Show that a desktop lets a held key go when the test driver dies. Run it on that desktop, under its lock.

  held_key_proof.py --wev /path/to/wev --out DIR [--port 5900]

wev, a small Wayland program, writes down every key event it gets. A second process holds Shift, Ctrl
and Alt in turn through the driver's own held.py, and this one kills it (SIGKILL) in the middle of the
hold. Each key must be down before the kill, stay down until it, and come up within a second after it.
Then the five-second limit: a process that never lets go must lose the key by itself. At the end a plain
"a" must arrive as "a". DIR gets wev's own log and result.json. Exit 0 only when all of it held.
"""
import argparse
import json
from pathlib import Path
import re
import signal
import subprocess
import sys
import time
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.lab import rfb  # noqa: E402
from tools.lab.surface_driver import held  # noqa: E402

SYMBOLS = {'shift': 'Shift_L', 'ctrl': 'Control_L', 'alt': 'Alt_L'}


def hold(port, key):
    """The process that gets killed: press KEY as a recipe does, then never let go."""
    connection = rfb.RFB(port)
    target = SimpleNamespace(vnc=lambda: connection, heartbeat=lambda force: None)
    held.HeldModifier(target).key_state([key], True)
    print('down', flush=True)
    time.sleep(60)


class Watch:
    """wev's log, each line with the time it was read."""

    def __init__(self, wev, log):
        self.log = open(log, 'wb')
        self.path = Path(log)
        self.process = subprocess.Popen(['stdbuf', '-oL', wev], stdout=self.log, stderr=subprocess.STDOUT)

    def text(self):
        return self.path.read_text(errors='replace')

    def wait(self, pattern, since, seconds):
        """Seconds until PATTERN is in the log after offset SINCE, or None."""
        start = time.monotonic()
        while time.monotonic() - start < seconds:
            if re.search(pattern, self.text()[since:]):
                return round(time.monotonic() - start, 2)
            time.sleep(.02)
        return None

    def close(self):
        self.process.terminate()
        self.process.wait(timeout=5)
        self.log.close()


def event(symbol, state):
    return r'key: \d+; state: %d \((?:pressed|released)\)\s+sym: %s\s' % (state, symbol)


def one_key(watch, port, key, kill):
    symbol, since, row = SYMBOLS[key], len(watch.text()), {'key': key, 'killed': kill}
    child = subprocess.Popen([sys.executable, __file__, '--hold', key, '--port', str(port)], stdout=subprocess.PIPE)
    try:
        row['pressed'] = watch.wait(event(symbol, 1), since, 10) is not None
        if kill:
            time.sleep(1)
            row['still_down_before_the_kill'] = not re.search(event(symbol, 0), watch.text()[since:])
            child.send_signal(signal.SIGKILL)
            row['up_after_seconds'] = watch.wait(event(symbol, 0), since, 10)
            row['ok'] = bool(row['pressed'] and row['still_down_before_the_kill']
                             and row['up_after_seconds'] is not None and row['up_after_seconds'] <= 1)
        else:
            row['up_after_seconds'] = watch.wait(event(symbol, 0), since, held.SECONDS + 3)
            row['process_alive_when_it_came_up'] = child.poll() is None
            row['ok'] = bool(row['pressed'] and row['process_alive_when_it_came_up'] and row['up_after_seconds'] is not None
                             and held.SECONDS - 1 < row['up_after_seconds'] < held.SECONDS + 1)
    finally:
        child.kill()
        child.wait()
        connection = rfb.RFB(port)   # on a desktop that fails this, the key must not stay down
        connection.key_state(key, False)
        connection.close()
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--port', type=int, default=5900)
    parser.add_argument('--wev')
    parser.add_argument('--out')
    parser.add_argument('--hold', choices=held.KEYS, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.hold:
        return hold(args.port, args.hold)
    out = Path(args.out)
    out.mkdir(parents=True)
    watch = Watch(args.wev, out / 'wev.log')
    try:
        if watch.wait(r'wl_keyboard\] enter', 0, 10) is None:
            raise SystemExit("wev's window didn't get the keyboard")
        rows = [one_key(watch, args.port, key, kill=True) for key in held.KEYS]
        rows.append(one_key(watch, args.port, 'shift', kill=False))
        since = len(watch.text())
        connection = rfb.RFB(args.port)
        connection.key('a')
        plain = watch.wait(r"state: 1 \(pressed\)\s+sym: a\s", since, 5) is not None
        connection.close()
    finally:
        watch.close()
    result = {'server': rfb_name(args.port), 'keys': rows, 'a_plain_a_after_it': plain, 'ok': plain and all(r['ok'] for r in rows)}
    (out / 'result.json').write_text(json.dumps(result, indent=1) + '\n')
    print(json.dumps(result, indent=1))
    return 0 if result['ok'] else 1


def rfb_name(port):
    connection = rfb.RFB(port)
    try:
        return connection.name
    finally:
        connection.close()


if __name__ == '__main__':
    raise SystemExit(main())
