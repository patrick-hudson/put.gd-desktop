"""The map reads the standalone recipe registry. It never runs a recipe.

    python3 tools/maintenance/harness.py /new/checkout [--local /existing/repository]
    PUTGD_MAP_HARNESS=/new/checkout python3 tools/lab/surface_map/surface_map.py check

Only checkout fetches. With no PUTGD_MAP_HARNESS, the map uses desktop
recipes or, in archives without them, the saved map declarations.
Never import both drivers into one Python process.
"""
import argparse
import functools
import importlib
import json
import os
from pathlib import Path
import pkgutil
import subprocess
import sys
import time

PIN = '6e1e98315f3f0b52550997a4f03d884b6b85382d'
REMOTE = 'https://github.com/putgd/test-harness.git'


def git(root, *args):
    # Do not inherit a caller's repository, index or GitHub credentials.
    return subprocess.check_output(['git', '--no-replace-objects', *args], cwd=root, text=True,
                                   env={'PATH': os.environ['PATH'], 'GIT_TERMINAL_PROMPT': '0',
                                        'GIT_CONFIG_GLOBAL': os.devnull, 'GIT_CONFIG_NOSYSTEM': '1'},
                                   timeout=90)


def verify(root):
    if not root.is_absolute() or not (root / '.git').is_dir() or git(root, 'rev-parse', 'HEAD').strip() != PIN:
        raise RuntimeError('Expected a standalone test-harness checkout of ' + PIN)
    # Include ignored files: even an extra module or cached bytecode can change imports.
    # A sparse index or assume-unchanged entry can hide edits from status.
    if (git(root, 'status', '--porcelain', '--ignored', '--untracked-files=all')
            or any(not line.startswith('H ') for line in git(root, 'ls-files', '-v').splitlines())):
        raise RuntimeError('The test-harness checkout has local changes')


def checkout(root, local=None):
    root.mkdir(mode=0o700)
    git(root, 'init', '-q')
    for attempt in range(3):
        try:
            git(root, 'fetch', '-q', '--depth=1', '--no-tags', str(local.resolve()) if local else REMOTE, PIN)
            break
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            if local or attempt == 2:
                raise
            time.sleep(2 ** attempt)
    git(root, 'checkout', '-q', '--detach', PIN)
    verify(root)
    print('Map recipes from putgd/test-harness ' + PIN)


def registry():
    from tools.lab.surface_driver import recipes
    from tools.lab.surface_driver.api import REGISTRY
    for module in pkgutil.iter_modules(recipes.__path__):
        importlib.import_module(f'{recipes.__name__}.{module.name}')
    if not REGISTRY or len({r.name for r in REGISTRY}) != len(REGISTRY):
        raise RuntimeError('Empty recipe registry or duplicate recipe names')
    return [dict(name=r.name, interactions=r.interactions, checks=r.checks, needs=r.needs,
                 destinations=r.destinations, desktop_drawn=r.desktop_drawn, timeout=r.timeout,
                 red=r.red is not None) for r in REGISTRY]


@functools.cache
def pinned(path):
    root = Path(path)
    verify(root)
    # Use the same reader in a fresh interpreter with only the pin and the
    # standard library on its path. No desktop rules or receipts cross over.
    output = subprocess.check_output([sys.executable, '-I', '-B', '-S', __file__, '--inventory'],
                                     cwd=root, env={'PATH': os.environ['PATH']}, timeout=60)
    return json.loads(output)


if __name__ == '__main__':
    if sys.argv[1:] == ['--inventory']:
        sys.path.insert(0, str(Path.cwd()))
        print(json.dumps(registry()))
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument('destination', type=Path)
        parser.add_argument('--local', type=Path)
        args = parser.parse_args()
        checkout(args.destination.absolute(), args.local)
