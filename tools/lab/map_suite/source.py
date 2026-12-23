#!/usr/bin/env python3
"""Which version of our own code made a result: the `source` of every result a run writes down.

  python3 -m tools.lab.map_suite.source > NOTE      in the checkout that a machine's copy is made from

A checkout with git knows its commit. A copy without git needs the NOTE, as tools/lab/map_suite/source.json: the commit
and the hash of every file in it. So for a copy in ~/work/copy on HOST, after copying the code:

  python3 -m tools.lab.map_suite.source | ssh HOST 'cat > work/copy/tools/lab/map_suite/source.json'

`source` has the `commit`, `changed` with every file that is new, different or gone, and `files`, one checksum of everything
in FOLDERS as it was when the check started. So a copy needs all of FOLDERS. Without a NOTE it has only the checksum, and
nobody can say which commit made its results.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

if __name__ == '__main__':
    sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.lab.map_suite.api import CouldntRun, ROOT, blob  # noqa: E402

FOLDERS = 'tools', 'tests', 'packaging', 'config'     # whatever a check runs, sends or compares with is in one of them
NOTE = 'tools/lab/map_suite/source.json'
MOST = 50       # names of changed files in one receipt


def git(root, *args):
    env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
    env['GIT_CEILING_DIRECTORIES'] = str(root.resolve().parent)     # a copy inside another checkout is not that checkout
    return subprocess.run(['git', '-C', str(root), *args], env=env, check=True, capture_output=True, text=True).stdout


def head(root):
    """The commit of this checkout, or None in a copy: one without git, or with a .git that has no commit."""
    try:
        return git(root, 'rev-parse', '--verify', 'HEAD').strip()
    except (OSError, subprocess.SubprocessError):
        return None


def note(root, commit):
    """What this commit has: {"commit", "files": path -> its mode and git blob}."""
    lines = [line.split('\t') for line in git(root, 'ls-tree', '-r', '-z', commit, '--', *FOLDERS).split('\0') if line]
    return dict(commit=commit, files={path: '%s %s' % (meta.split()[0], meta.split()[2]) for meta, path in lines})


def entry(path):
    """The mode and blob that git would give this file, or None without one. A link is where it points, not what is there."""
    if path.is_symlink():
        return '120000 ' + blob(os.fsencode(os.readlink(path)))
    if path.is_file():
        return '%s %s' % ('100755' if path.stat().st_mode & 0o100 else '100644', blob(path.read_bytes()))


def walk(root):
    """Every file in FOLDERS of a copy without git, without what Python and uv leave there."""
    for top in FOLDERS:
        for folder, folders, files in os.walk(root / top):
            links = [name for name in folders if os.path.islink(os.path.join(folder, name))]
            folders[:] = set(folders) - {'__pycache__', '.venv'}
            yield from (str((Path(folder) / name).relative_to(root)) for name in files + links if not name.endswith('.pyc'))


def now(root=ROOT):
    try:
        return read(root)
    except (OSError, subprocess.SubprocessError, ValueError, LookupError) as error:
        raise CouldntRun('which version of the checks this is could not be read: %s' % type(error).__name__) from error


def read(root):
    commit = head(root)
    if commit:
        made_from, names = note(root, commit), git(root, 'ls-files', '-z', '--cached', '--others', '--exclude-standard', '--', *FOLDERS).split('\0')
    else:
        made_from = json.loads((root / NOTE).read_text(encoding='utf-8')) if (root / NOTE).exists() else None
        names = walk(root)
    here = {name: made for name in sorted(set(names) - {'', NOTE}) if (made := entry(root / name))}
    found = dict(files=hashlib.sha256(''.join('%s %s\n' % pair for pair in here.items()).encode()).hexdigest())
    if made_from:
        there = made_from['files']
        found.update(commit=made_from['commit'], changed=[n for n in sorted({*here, *there}) if here.get(n) != there.get(n)][:MOST])
    return found


def main():
    commit = head(ROOT)
    if not commit:
        raise SystemExit('this is a copy without git: write the note in the checkout it was made from')
    print(json.dumps(note(ROOT, commit)))


if __name__ == '__main__':
    main()
