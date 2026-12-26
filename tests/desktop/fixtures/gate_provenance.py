"""Probe the verified standalone gate in a fresh interpreter, with the app's own Git objects."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path.cwd()))
from tools.lab.surface_driver import gate, redact  # noqa: E402


def git(*args, **options):
    return subprocess.check_output(['git', '--no-replace-objects', *args], text=True, **options).strip()


def policy_cases(result, commit, folder):
    """Change committed data only in an alternate index in the disposable copy."""
    policy = 'tools/ci/catalog-policy.json'
    checker = 'tools/ci/catalog_policy.py'
    env = dict(os.environ, GIT_INDEX_FILE=str(folder / 'index'))

    def variant(content, *, mode='100644', omit_checker=False):
        git('read-tree', commit, env=env)
        if content is None:
            git('update-index', '--force-remove', policy, env=env)
        else:
            oid = git('hash-object', '-w', '--stdin', input=content)
            git('update-index', '--add', '--cacheinfo', mode, oid, policy, env=env)
        if omit_checker:
            git('update-index', '--force-remove', checker, env=env)
        return git('-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
                   'commit-tree', git('write-tree', env=env), '-m', 'Catalog policy fixture')

    source = git('show', commit + ':' + policy)
    invalid = {'no-policy': variant(None), 'no-checker': variant(source, omit_checker=True),
               'bad-json': variant('{'), 'duplicate': variant('{"schemaVersion":1,' + source[1:]),
               'executable': variant(source, mode='100755'), 'symlink': variant('elsewhere', mode='120000'),
               'not-a-commit': git('rev-parse', commit + '^{tree}')}
    for name in ('gate.py', 'redact.py', 'secret-states.json'):
        document = json.loads(source)
        document['sha256'][name] = '0' * 64
        result[name] = gate.classifier_blockers(variant(json.dumps(document)))
    for field in ('pattern', 'flags', 'excludedClasses', 'states'):
        document = json.loads(source)
        if field == 'pattern':
            document[field] = 'password'
        elif field == 'flags':
            document[field] ^= re.I
        elif field == 'excludedClasses':
            document[field].append('QLineEdit')
        else:
            document[field]['09-stored-credential-hint'].remove('credentialAccessKey')
        result['policy-' + field] = gate.classifier_blockers(variant(json.dumps(document)))
    for key, oid in invalid.items():
        result[key] = gate.classifier_blockers(oid)
    # A replacement ref cannot supply policy for a commit that lacks it.
    git('replace', invalid['no-policy'], commit)
    assert subprocess.check_output(['git', 'rev-parse', invalid['no-policy'] + '^{tree}'],
                                   text=True).strip() == git('rev-parse', commit + '^{tree}')
    result['replaced'] = gate.classifier_blockers(invalid['no-policy'])
    # Pre-migration format: only the three actual old committed files can
    # supply the classifier. A driverless tree has no historical source.
    result['legacy'] = gate.classifier_blockers(variant(None, omit_checker=True))


def probe(app, commit, folder):
    assert gate.ROOT == Path.cwd() and app != gate.ROOT
    assert gate.COMMIT.fullmatch(commit)
    assert gate.PIN.parent == Path(redact.__file__).parent == Path(gate.__file__).parent
    assert gate.PIN.parent == Path.cwd() / 'tools/lab/surface_driver'

    # The checkout used for inventory is shallow and has no desktop commits.
    # Confirm it cannot authenticate this app by substituting its own HEAD.
    result = {'standalone': gate.classifier_blockers(commit)}
    result['explicit'] = gate.classifier_blockers(commit, repository=app)
    states = json.loads(gate.PIN.read_text())['states']
    field = redact.SECRET_FIELD
    result['loaded'] = [states, field.pattern, field.flags, gate.NOT_SECRET_CLASSES]

    # Fetch the exact local object without switching HEAD, overlaying files
    # or replacing the gate's Git reader. Missing build inputs must stay missing.
    subprocess.run(['git', 'fetch', '-q', '--depth=1', '--no-tags', app, commit], check=True, timeout=90)
    subprocess.run(['git', 'cat-file', '-e', commit + '^{commit}'], check=True)
    result['app'] = gate.classifier_blockers(commit)
    if result['app'][0] is not None:
        result['committed'] = gate.build_classifier(commit)
    result['unknown'] = gate.classifier_blockers('f' * 40)
    # A known commit without build inputs must fail even when the loaded
    # checkout has every file. Leave HEAD and the working tree untouched.
    empty = subprocess.check_output(['git', 'mktree'], input='', text=True).strip()
    missing = subprocess.check_output(
        ['git', '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
         'commit-tree', empty, '-m', 'No build inputs'], text=True).strip()
    result['missing'] = gate.classifier_blockers(missing)
    policy_cases(result, commit, folder)

    for key in ('reduced', 'removed'):
        document = json.loads(gate.PIN.read_text())
        if key == 'reduced':
            document['states'] = {k: v for k, v in states.items() if 'credential' not in k}
        else:
            document['states']['09-stored-credential-hint'].remove('credentialAccessKey')
        path = folder / 'secret-states.json'
        path.write_text(json.dumps(document))
        with patch.object(gate, 'PIN', path):
            result[key] = gate.classifier_blockers(commit)

    with patch.object(redact, 'SECRET_FIELD', re.compile('password', field.flags)):
        result['pattern'] = gate.classifier_blockers(commit)
    with patch.object(redact, 'SECRET_FIELD', re.compile(field.pattern, field.flags ^ re.I)):
        result['flags'] = gate.classifier_blockers(commit)
    with patch.object(gate, 'NOT_SECRET_CLASSES', gate.NOT_SECRET_CLASSES + ('QLineEdit',)):
        result['classes'] = gate.classifier_blockers(commit)

    captures = []
    for name, controls in states.items():
        path = folder / (name + '.controls.json')
        path.write_text(json.dumps({'controls': [{'name': c, 'sensitive': True} for c in controls]}))
        captures.append({'controls': path.name})
    tree = git('rev-parse', commit + '^{tree}')
    for key, identity, dirty, expected_tree in (('wrong', 'f' * 40, False, tree), ('dirty', commit, True, tree),
                                                 ('wrong-tree', commit, False, 'f' * 40),
                                                 ('harness', git('rev-parse', 'HEAD'), False, git('rev-parse', 'HEAD^{tree}')),
                                                 ('clean', commit, False, tree)):
        manifest = dict(kind='synthetic-ui-catalog', captures=captures,
                        build=dict(gitCommit=identity, gitTree=expected_tree, dirty=dirty))
        (folder / 'manifest.json').write_text(json.dumps(manifest))
        result[key] = gate.catalog_blockers(folder, identity if key == 'harness' else commit)
    result['explicit-clean'] = gate.catalog_blockers(folder, commit, repository=app)
    (folder / '09-stored-credential-hint.controls.json').write_text('{"controls":[]}')
    result['incomplete'] = gate.catalog_blockers(folder, commit)
    return result


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as folder:
        print(json.dumps(probe(Path(sys.argv[1]), sys.argv[2], Path(folder))))
