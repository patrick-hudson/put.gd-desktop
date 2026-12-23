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
from tools.lab.map_suite.api import CouldntRun  # noqa: E402

CHECK = 'tools/lab/check.py'


@pytest.fixture
def checkout(tmp_path):
    root = tmp_path / 'checkout'
    for name, text in {CHECK: 'print(1)\n', 'tests/fixture.txt': 'a\n', 'docs/x.md': 'x\n', '.gitignore': '*.log\n.venv\n*.pyc\n',
                       'packaging/run.sh': 'true\n', 'config/example.json': '{}\n', 'tools/same.py': 'print(1)\n'}.items():
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text(text)
    (root / 'packaging/run.sh').chmod(0o755)
    (root / 'tools/link.py').symlink_to('same.py')
    (root / 'tools/folder').symlink_to('lab')
    env = {**{k: v for k, v in os.environ.items() if not k.startswith('GIT_')}, 'GIT_CONFIG_GLOBAL': os.devnull}
    for command in (['init', '-q'], ['add', '-A'], ['-c', 'user.name=Test', '-c', 'user.email=test@example.invalid', 'commit', '-q', '-m', 'Test']):
        subprocess.run(['git', *command], cwd=root, env=env, check=True)
    return root


def copy_of(checkout, copy):
    shutil.copytree(checkout, copy, symlinks=True, ignore=shutil.ignore_patterns('.git'))
    return copy


def annotate(copy, checkout):
    (copy / source.NOTE).parent.mkdir(exist_ok=True)
    (copy / source.NOTE).write_text(json.dumps(source.note(checkout, source.head(checkout))))


def test_a_checkout_and_its_copy_say_the_same(checkout, tmp_path):
    clean = source.now(checkout)
    assert clean == {'commit': source.head(checkout), 'changed': [], 'files': clean['files']} and len(clean['commit']) == 40
    copy = copy_of(checkout, tmp_path / 'copy')
    assert source.now(copy) == {'files': clean['files']}, 'nobody told it which commit it is'
    annotate(copy, checkout)
    assert source.now(copy) == clean
    subprocess.run(['git', 'init', '-q', str(copy)], check=True)
    assert source.now(copy) == clean, 'a .git without a commit says nothing'
    for root in (checkout, copy):
        (root / 'docs/x.md').write_text('no check uses it\n')
        for left in ('tools/lab/__pycache__/check.pyc', 'tools/lab/.venv/lib.py', 'tools/lab/old.pyc'):
            (root / left).parent.mkdir(exist_ok=True)
            (root / left).write_bytes(b'x')
        (checkout / '.git/info/exclude').write_text('__pycache__\n')
        assert source.now(root) == clean
        (root / CHECK).write_text('print(2)\n')
        (root / 'tests/new.py').write_text('')
        found = source.now(root)
        assert (found['commit'], found['changed']) == (clean['commit'], ['tests/new.py', CHECK]) and found['files'] != clean['files']


@pytest.mark.parametrize('change, names', [
    (lambda root: (root / CHECK).unlink(), [CHECK]),
    (lambda root: (root / 'packaging/run.sh').chmod(0o644), ['packaging/run.sh']),
    (lambda root: (root / 'config/example.json').write_text('[]\n'), ['config/example.json']),
    (lambda root: ((root / CHECK).unlink(), (root / CHECK).symlink_to('../same.py')), [CHECK]),
    (lambda root: (root / 'tests/gone').symlink_to('nowhere'), ['tests/gone'])], ids=['gone', 'mode', 'example settings', 'link', 'broken link'])
def test_a_change_that_leaves_every_other_byte_alone_is_seen(checkout, tmp_path, change, names):
    copy = copy_of(checkout, tmp_path / 'copy')
    annotate(copy, checkout)
    for root in (checkout, copy):
        clean = source.now(root)
        change(root)
        found = source.now(root)
        assert (clean['changed'], found['changed']) == ([], names) and found['files'] != clean['files']


def test_a_copy_inside_another_checkout_does_not_take_its_commit(checkout):
    copy = copy_of(checkout, checkout / 'work/copy')
    (copy / '.git').mkdir()
    assert source.head(copy) is None and 'commit' not in source.now(copy)


def test_a_version_that_cannot_be_read_is_the_machines_fault(checkout, monkeypatch):
    real = source.git
    monkeypatch.setattr(source, 'git', lambda root, *args: real(root, *args) if args[0] == 'rev-parse' else real(root, 'no-such-command'))
    with pytest.raises(CouldntRun, match='which version of the checks'):
        source.now(checkout)
