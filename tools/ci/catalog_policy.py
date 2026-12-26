"""Authenticate the desktop policy and the exact harness files before dispatch."""
import hashlib
import json
import os

from tools.maintenance import harness

POLICY = 'tools/ci/catalog-policy.json'
DRIVER = 'tools/lab/surface_driver'
FILES = ('gate.py', 'redact.py', 'secret-states.json')
# While the original desktop driver is still present, require the entire
# reviewed tree. Its gate predates the standalone policy reader.
LEGACY_TREE = 'b17c25bacc38e01275511510f85e5e329de61cc8'


def _git(root, *args):
    return harness.git(root, '-c', 'safe.directory=' + str(root), *args)


def _checked(root, commit, name):
    """Verify even edits hidden by index flags, filters or a symlinked parent."""
    path = root / name
    if path.resolve(strict=True) != path or not path.is_file() or path.stat().st_mode & 0o111:
        raise ValueError('Expected a regular catalog input: ' + name)
    data = path.read_bytes()
    blob = hashlib.sha1(b'blob %d\0' % len(data) + data).hexdigest()
    if _git(root, 'ls-tree', commit, '--', name) != f'100644 blob {blob}\t{name}\n':
        raise ValueError('Catalog input differs from its commit: ' + name)
    return data


def _unique(pairs):
    value = dict(pairs)
    if len(value) != len(pairs):
        raise ValueError('Ambiguous catalog policy')
    return value


def verify(root, pin):
    harness.verify(pin)
    if not (root / '.git').exists():
        raise ValueError('Expected a desktop checkout')
    commit = _git(root, 'rev-parse', '--verify', 'HEAD^{commit}').strip()
    if commit == harness.PIN:
        raise ValueError('Expected an app commit')
    inputs = [POLICY, 'tools/ci/catalog_policy.py', 'tools/ci/harness_tree.py', 'tools/maintenance/harness.py']
    legacy = _git(root, 'ls-tree', commit, '--', DRIVER)
    if legacy:
        if legacy != f'040000 tree {LEGACY_TREE}\t{DRIVER}\n':
            raise ValueError('Unexpected desktop driver tree')
        inputs.extend(f'{DRIVER}/{name}' for name in FILES)
    elif os.path.lexists(root / DRIVER):
        raise ValueError('Unexpected desktop driver files')
    data = {name: _checked(root, commit, name) for name in inputs}
    if _git(root, 'status', '--porcelain', '--', *inputs):
        raise ValueError('Desktop catalog inputs have local changes')
    policy = json.loads(data[POLICY], object_pairs_hook=_unique)
    if not isinstance(policy, dict) or not isinstance(policy.get('sha256'), dict) or set(policy['sha256']) != set(FILES):
        raise ValueError('Incomplete catalog file list')
    for name in FILES:
        content = _checked(pin, harness.PIN, f'{DRIVER}/{name}')
        if hashlib.sha256(content).hexdigest() != policy['sha256'][name]:
            raise ValueError('Desktop and harness disagree on ' + name)
    return commit
