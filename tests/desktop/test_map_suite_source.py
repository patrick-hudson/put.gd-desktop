"""Every result says which commit made it and whether something was changed on top, also in a copy without git."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import source  # noqa: E402

CHECK = 'tools/lab/check.py'


@pytest.fixture
def checkout(tmp_path):
    root = tmp_path / 'checkout'
    for name, text in {CHECK: 'print(1)\n', 'tests/fixture.txt': 'a\n', 'docs/x.md': 'x\n', '.gitignore': '*.log\n'}.items():
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text(text)
    env = {**{k: v for k, v in os.environ.items() if not k.startswith('GIT_')}, 'GIT_CONFIG_GLOBAL': os.devnull}
    for command in (['init', '-q'], ['add', '-A'], ['-c', 'user.name=Test', '-c', 'user.email=test@example.invalid', 'commit', '-q', '-m', 'Test']):
        subprocess.run(['git', *command], cwd=root, env=env, check=True)
    return root


def test_a_checkout_and_its_copy_say_the_same(checkout, tmp_path):
    clean = source.now(checkout)
    assert clean == {'commit': source.head(checkout), 'changed': [], 'files': clean['files']} and len(clean['commit']) == 40
    copy = tmp_path / 'copy'
    shutil.copytree(checkout, copy, ignore=shutil.ignore_patterns('.git'))
    assert source.now(copy) == {'files': clean['files']}, 'nobody told it which commit it is'
    (copy / source.NOTE).parent.mkdir()
    (copy / source.NOTE).write_text(json.dumps(source.note(checkout)))
    assert source.now(copy) == clean
    subprocess.run(['git', 'init', '-q', str(copy)], check=True)
    assert source.now(copy) == clean, 'a .git without a commit says nothing'
    for root in (checkout, copy):
        (root / 'docs/x.md').write_text('no check uses it\n')
        (root / 'tools/lab/__pycache__').mkdir()
        (root / 'tools/lab/__pycache__/check.pyc').write_bytes(b'x')
        (checkout / '.git/info/exclude').write_text('__pycache__\n')
        assert source.now(root) == clean
        (root / CHECK).write_text('print(2)\n')
        (root / 'tests/new.py').write_text('')
        found = source.now(root)
        assert (found['commit'], found['changed']) == (clean['commit'], ['tests/new.py', CHECK]) and found['files'] != clean['files']
