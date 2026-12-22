#!/usr/bin/env python3
"""Load an older put.gd extension in a GNOME guest while the current one stays installed.

That is where a desktop is after an update until the next login. The Shell reads a user's copy
before the system's, so a copy that reports an older version and lacks what version 20 added is
put there for one login, then removed again. Reboot the guest (guest_reboot.py) to go back.
"""
import argparse
from pathlib import Path
import sys

if __package__ in (None, ''):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import guest_reboot, lab  # noqa: E402

COPY = r'''python3 - <<'PY'
import json, re
from pathlib import Path
name = 'putgd@put.gd'
installed = Path('/usr/share/gnome-shell/extensions')/name
copy = Path.home()/'.local/share/gnome-shell/extensions'/name
if copy.exists():
    raise SystemExit('this user already has a copy of the extension')
document = json.loads((installed/'metadata.json').read_text())
document['version'] = 19
source, found = re.subn(r'captureVersion: \d+', 'captureVersion: 1', (installed/'extension.js').read_text())
if found != 1:
    raise SystemExit('the extension no longer reports captureVersion once')
copy.mkdir(parents=True)
for file in installed.iterdir():
    (copy/file.name).write_bytes(file.read_bytes())
(copy/'metadata.json').write_text(json.dumps(document))
(copy/'extension.js').write_text(source)
PY
'''
REMOVE = r'''d="$HOME/.local/share/gnome-shell/extensions/putgd@put.gd"
[ -d "$d" ] && rm -- "$d"/*.js "$d"/metadata.json && rmdir -- "$d"
'''


def load(run):
    lab.guest_session(run, COPY, timeout=20)
    try:
        return guest_reboot.reboot(run)
    finally:
        lab.guest_session(run, REMOVE, timeout=20)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    load(parser.parse_args().run.absolute())
