#!/usr/bin/env python3
"""Load the put.gd extension of an older published build in a GNOME guest, with the current one installed.

That is where a desktop is after an update until the next login. The Shell reads a user's copy
before the system's, so the old files are put there for one login, then removed again.
Reboot the guest (guest_reboot.py) to go back to the current extension.

  old_gnome_extension.py RUN 19    from before Capture monitor, Repeat last region and Capture delay
  old_gnome_extension.py RUN 25    the oldest one that still selects a region for current builds
"""
import argparse
import hashlib
from pathlib import Path
import sys
import tempfile
import urllib.request

if __package__ in (None, ''):
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import guest_reboot, lab  # noqa: E402

SOURCE = 'https://raw.githubusercontent.com/putgd/put.gd-desktop/%s/integrations/gnome/%s'
BUILDS = {
    19: ('v26.1108.4139-nightly', {
        'metadata.json': '56382cdb7a1ca9e195983403e4e39f800ce00caf9986e3929b508e9d34a3b9a0',
        'extension.js': '1d1ff740c0e468ba146a108392230aa966a4203720516c142086d63eeddc74cf'}),
    25: ('v26.1117.5114-nightly', {
        'metadata.json': '935ba9ae45f2c87fcdf7f8f591c4a60365dc634522097774c515c41925e26524',
        'extension.js': '34d1053f388326faffb04fd10493ba40975ff5161846a90d216b2242aad85a2c'}),
}
COPY = '.local/share/gnome-shell/extensions/putgd@put.gd'
REMOVE = 'd="$HOME/%s"\n[ ! -d "$d" ] || { rm -- "$d/extension.js" "$d/metadata.json" && rmdir -- "$d"; }\n' % COPY


def load(run, version):
    tag, files = BUILDS[version]
    with tempfile.TemporaryDirectory() as folder:
        for name, digest in files.items():
            with urllib.request.urlopen(SOURCE % (tag, name), timeout=60) as reply:
                data = reply.read()
            if hashlib.sha256(data).hexdigest() != digest:
                raise lab.LabError('%s of %s is not the published file' % (name, tag))
            (Path(folder) / name).write_bytes(data)
        # Fails if this user already has a copy: it is not ours to replace.
        lab.guest_session(run, 'mkdir -p "$HOME/%s" && mkdir "$HOME/%s"\n' % (COPY.rpartition('/')[0], COPY), timeout=20)
        for name in files:
            lab.put(run, str(Path(folder) / name), COPY + '/' + name)
    try:
        return guest_reboot.reboot(run)
    finally:
        lab.guest_session(run, REMOVE, timeout=20)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('run', type=Path)
    parser.add_argument('version', type=int, choices=BUILDS)
    args = parser.parse_args()
    load(args.run.absolute(), args.version)
