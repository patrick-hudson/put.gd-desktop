#!/usr/bin/env python3
"""Which version of our own code made a result: the `source` of every result a run writes down.

  python3 -m tools.lab.map_suite.source > NOTE      in the checkout that a machine's copy is made from

A checkout with git knows its commit. A copy without git needs the NOTE, as tools/lab/map_suite/source.json: the commit
and the hash of every file in it. So for a copy in ~/work/copy on HOST, after copying the code:

  python3 -m tools.lab.map_suite.source | ssh HOST 'cat > work/copy/tools/lab/map_suite/source.json'

`source` has the `commit`, `changed` with the files that differ from it or that it doesn't have, and `files`, one checksum
of everything in FOLDERS as it was when the check started. A copy without a NOTE has only the checksum, and its results are not accepted.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

if __name__ == '__main__':
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.lab.map_suite.api import ROOT, blob  # noqa: E402

FOLDERS = 'tools', 'tests', 'packaging'     # whatever a check runs, sends or compares with is in one of them
NOTE = 'tools/lab/map_suite/source.json'
MOST = 50       # names of changed files in one receipt


def git(root, *args):
    env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
    return subprocess.run(['git', '-C', str(root), *args], env=env, check=True, capture_output=True, text=True).stdout


def head(root):
    """The commit of this checkout, or None in a copy: one without git, or with a .git that has no commit."""
    try:
        return git(root, 'rev-parse', '--verify', 'HEAD').strip() if (root / '.git').exists() else None
    except (OSError, subprocess.SubprocessError):
        return None


def note(root):
    """What the commit of this checkout has: {"commit", "files": path -> git blob}."""
    lines = [line.split('\t') for line in git(root, 'ls-tree', '-r', '-z', 'HEAD', '--', *FOLDERS).split('\0') if line]
    return dict(commit=head(root), files={path: meta.split()[2] for meta, path in lines})


def now(root=ROOT):
    if head(root):
        made_from, names = note(root), git(root, 'ls-files', '-z', '--cached', '--others', '--exclude-standard', '--', *FOLDERS).split('\0')
    else:
        made_from = json.loads((root / NOTE).read_text(encoding='utf-8')) if (root / NOTE).exists() else None
        names = [str((Path(folder) / name).relative_to(root)) for top in FOLDERS for folder, _, found in os.walk(root / top)
                 for name in found if not folder.endswith('__pycache__')]
    here = {name: blob((root / name).read_bytes()) for name in sorted(set(names) - {'', NOTE}) if (root / name).is_file()}
    found = dict(files=hashlib.sha256(''.join('%s %s\n' % pair for pair in here.items()).encode()).hexdigest())
    if made_from:
        found.update(commit=made_from['commit'], changed=[name for name in here if here[name] != made_from['files'].get(name)][:MOST])
    return found


def main():
    if not head(ROOT):
        raise SystemExit('this is a copy without git: write the note in the checkout it was made from')
    print(json.dumps(note(ROOT)))


if __name__ == '__main__':
    main()
