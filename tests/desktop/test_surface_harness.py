"""Standalone recipes run today. Historical guest receipts describe the archived desktop."""
import ast
import datetime as dt
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import api, source
from tools.lab.surface_map import automated, harness, proven

DRIVER = Path('tools/lab/surface_driver')
RECIPES = DRIVER / 'recipes'
CHECKS = Path('tools/lab/map_suite/checks')
GUEST_TREE = 'b17c25bacc38e01275511510f85e5e329de61cc8'
GUEST_RECIPES = '78eef140a465ce156200f49ca1cd23df423b5f4f'
GUEST_LIST = '8a26ec31bf9da246f2d1ebacc0231f9b5f6b6f1b'
GUEST_REGISTRY = '8089336101e477a7c64e7e38d86a54ecfc4d0371'
CLASSIFIER = ('gate.py', 'redact.py', 'secret-states.json')
POLICY = Path('tools/ci/catalog-policy.json')
LEGACY = Path(__file__).parent / 'fixtures/guest-driver.tree'
# Keep an independent list in the desktop repo. A pin update that drops a
# suite must fail even when the other suites still pass.
SURFACE_SUITES = (api.ROOT / 'tests/ci/surface-suites.txt').read_text().splitlines()


def guest_recipes():
    data = (automated.HERE / 'guest-recipes.txt').read_bytes()
    assert api.blob(data) == GUEST_LIST
    recipes = dict(line.split('@') for line in data.decode('ascii').splitlines())
    assert len(recipes) == 54 and all(Path(name).parent == RECIPES for name in recipes)
    return recipes


def guest_code(module):
    path = str(RECIPES / module)
    return path + '@' + guest_recipes()[path]


def desktop_has_driver():
    """Only the complete migration tree or a clean removal is a supported state."""
    entry = harness.git(api.ROOT, 'ls-tree', 'HEAD', '--', str(DRIVER))
    if entry:
        assert entry == f'040000 tree {GUEST_TREE}\t{DRIVER}\n'
        assert (api.ROOT / DRIVER).is_dir() and not (api.ROOT / DRIVER).is_symlink()
        return True
    assert not os.path.lexists(api.ROOT / DRIVER)
    return False


def test_an_explicit_missing_pin_cannot_use_local_recipes(tmp_path, monkeypatch):
    for path in ('', str(tmp_path)):
        monkeypatch.setenv('PUTGD_MAP_HARNESS', path)
        with pytest.raises(RuntimeError, match='standalone'):
            automated.recipes()


def test_offline_map_and_guest_code_still_use_desktop(monkeypatch):
    monkeypatch.delenv('PUTGD_MAP_HARNESS', raising=False)
    assert automated.claims()['review.trim'] == {'review.trim-in', 'review.trim-out'}
    code = guest_code('review.py')
    present = desktop_has_driver()
    for explicit in (False, True):
        if explicit:
            monkeypatch.setenv('PUTGD_MAP_HARNESS', '')
        if present:
            assert api.recipe_version('review.trim') == code
        else:
            with pytest.raises(FileNotFoundError):
                api.recipe_version('review.trim')
        assert not automated.outdated({'placement': 'guest', 'code': code})


@pytest.fixture
def pin():
    if 'PUTGD_MAP_HARNESS' not in os.environ:
        assert not os.environ.get('CI'), 'Desktop provenance requires the verified harness'
        pytest.skip('CI supplies the pinned checkout')
    root = Path(os.environ['PUTGD_MAP_HARNESS'])
    harness.verify(root)
    return root


def test_guest_sources_still_match_the_migration_snapshot(pin, tmp_path):
    # git ls-tree 5e3c236357874c06eb4e66dad9fb470f3af32319:tools/lab/surface_driver
    # Verify both tree IDs even in a shallow checkout after the deletion.
    harness.git(tmp_path, 'init', '-q')

    def tree(listing):
        return subprocess.check_output(['git', '--no-replace-objects', 'mktree', '--missing'],
                                       input=listing, cwd=tmp_path, env={'PATH': os.environ['PATH']}, text=True).strip()

    legacy = LEGACY.read_text()
    assert tree(legacy) == GUEST_TREE
    recipes = guest_recipes()
    assert tree(''.join(f'100644 blob {oid}\t{Path(p).name}\n' for p, oid in recipes.items())) == GUEST_RECIPES
    assert f'040000 tree {GUEST_RECIPES}\trecipes\n' in legacy
    assert '040000 tree b5bc5ab138426f654b8b613441f1ff6f46ff18c3\tprofiles\n' in legacy
    assert '100644 blob 8ce10ac5b5845d58516ba3947775e9ff3d83854b\townership.json\n' in legacy

    standalone = harness.git(pin, 'ls-tree', '-r', '--format=%(path)@%(objectname)', 'HEAD', '--', str(RECIPES))
    pinned = dict(line.split('@') for line in standalone.splitlines())
    assert harness.git(pin, 'rev-parse', f'HEAD:{RECIPES}').strip() != GUEST_RECIPES
    assert recipes.keys() <= pinned.keys()
    added = ('appimage_update.py', 'scroll_pane.py', 'update_browser.py')
    assert {str(RECIPES / name) for name in added} <= pinned.keys() - recipes.keys()
    for name in ('history.py', 'events.py'):
        path = str(RECIPES / name)
        assert pinned[path] != recipes[path]
    for path, oid in pinned.items():
        assert source.entry(pin / path) == '100644 ' + oid
        assert automated.now(path) == (path + '@' + recipes[path] if path in recipes else None)
        for placement in ('guest', 'physical', 'container'):
            row = dict(placement=placement, code=path + '@' + oid)
            assert automated.outdated(row) == (placement != 'container' and oid != recipes.get(path))

    # The last desktop checks tree is still in the verified pin. Only its
    # declarations and file identities belong in the desktop archive.
    assert not harness.git(api.ROOT, 'ls-tree', 'HEAD', '--', str(CHECKS))
    assert not os.path.lexists(api.ROOT / CHECKS)
    assert harness.git(pin, 'rev-parse', f'HEAD:{CHECKS}').strip() == '3744fbf5286d04d5d0359e5604cd5ea47943523f'
    listing = harness.git(pin, 'ls-tree', '-r', '--format=%(path)@%(objectname)', 'HEAD', '--', str(CHECKS))
    assert (automated.HERE / 'guest-checks.txt').read_bytes() == listing.encode()
    for line in listing.splitlines():
        name, oid = line.split('@')
        assert source.entry(pin / name) == '100644 ' + oid
        assert automated.now(name) == line
    claims = Path('tools/lab/surface_map/legacy-guest-claims.json')
    expected = {
        Path('tools/lab/map_suite/parked.json'): '6f5ae3b1bffe439466bbf00f871785be8059c1de',
        Path('tools/lab/surface_map/guest-checks.txt'): '9bf282e965a32e5d155223f7f30724ce41570194',
        claims: 'cf1449e7e5c8b955e0e17e0a9c2d3fa467ec83b3',
        Path('tools/lab/map_suite/feeds.py'): '56216b99e7a874f767a6cf6d23170ee690c491c9',
        Path('tools/lab/surface_map/guest-recipes.txt'): GUEST_LIST,
        Path('tools/lab/surface_map/guest-registry.json'): GUEST_REGISTRY,
    }
    if desktop_has_driver():
        expected[DRIVER] = GUEST_TREE
        snapshot = harness.git(api.ROOT, 'ls-tree', '-r', '--format=%(path)@%(objectname)', 'HEAD', '--', str(RECIPES))
        assert (automated.HERE / 'guest-recipes.txt').read_bytes() == snapshot.encode()
    for path, oid in expected.items():
        assert harness.git(api.ROOT, 'rev-parse', f'HEAD:{path}').strip() == oid
    for path in (claims, Path('tools/lab/map_suite/feeds.py')):
        assert harness.git(pin, 'rev-parse', f'HEAD:{path}').strip() == expected[path]

    # Check the files actually read, too, including extra or missing modules.
    tracked = source.note(api.ROOT, 'HEAD')['files']
    for path in expected:
        root = api.ROOT / path
        files = root.rglob('*') if root.is_dir() else [root]
        actual = {str(p.relative_to(api.ROOT)): source.entry(p) for p in files
                  if (p.is_file() or p.is_symlink()) and '__pycache__' not in p.parts}
        assert actual == {name: entry for name, entry in tracked.items() if Path(name).is_relative_to(path)}


def test_guest_declarations_match_the_last_desktop_registry(monkeypatch):
    data = (automated.HERE / 'guest-registry.json').read_bytes()
    assert api.blob(data) == GUEST_REGISTRY
    saved = json.loads(data)
    assert len(saved) == len({name for name, _, _ in saved}) == 597
    if not desktop_has_driver():
        monkeypatch.delenv('PUTGD_MAP_HARNESS', raising=False)
        assert automated.recipe_declarations() == saved
        return
    # Fresh discovery preserves registration order even if another test has
    # already imported some of the lanes. Record no execution or admission data.
    output = subprocess.check_output(
        [sys.executable, '-I', '-B', '-S', harness.__file__, '--inventory'],
        cwd=api.ROOT, env={'PATH': os.environ['PATH']}, timeout=60)
    assert saved == [
        [r['name'], r['interactions'], r['checks']] for r in json.loads(output)]


def test_historical_codes_are_compared_only_to_desktop_blobs():
    recipes = guest_recipes()
    codes = [r['code'] for r in proven.agreed() if r.get('code', '').startswith(str(RECIPES) + '/')]
    assert len(codes) == 997 and len(set(codes)) == 167
    assert len({code.partition('@')[0] for code in codes}) == 35
    older = 0
    for code in codes:
        path, oid = code.split('@')
        changed = recipes[path] != oid
        for placement in ('guest', 'physical', 'container'):
            assert automated.outdated(dict(placement=placement, code=code)) == (changed and placement != 'container')
        older += changed
    assert older == 967


@pytest.fixture
def archive_without_driver(tmp_path):
    archive = tmp_path / 'tools.tar'
    exclude = [':(exclude)' + str(DRIVER)] if desktop_has_driver() else []
    harness.git(api.ROOT, 'archive', '--output', str(archive), 'HEAD', '--', 'tools', *exclude)
    with tarfile.open(archive) as files:
        files.extractall(tmp_path, filter='data')
    assert not os.path.lexists(tmp_path / DRIVER)
    return tmp_path


def test_archive_without_driver_can_compare_old_receipts_but_cannot_issue_them(pin, archive_without_driver, monkeypatch):
    from tests.desktop.test_surface_recorded_results import ROW, results
    from tools.lab.map_suite import round as rounds

    tmp_path = archive_without_driver
    # Keep the separate whole-nightly archive test, including its damaged archive cases.
    documents = [json.loads(results(dict(ROW, recipe=name))) for name in ('destinations.add_credentials', 'k72')]
    assert rounds.readable(documents, tmp_path) == [True, False]
    harness.verify(pin)

    # With no pin, the same privacy rules must work in the archive alone.
    monkeypatch.delenv('PUTGD_MAP_HARNESS')
    assert rounds.readable(documents, tmp_path) == [True, False]
    subprocess.run([sys.executable, '-I', '-B', '-S', '-c', """
import sys
sys.path.insert(0, '.')
from tools.lab.map_suite import api
from tools.lab.surface_map import automated
claims = automated.claims()
assert claims['events.update_links'] == {'settings.update-links'}
assert claims['events.update_notification'] == {'notification.update-available'}
assert 'update_browser.update_links' not in claims
assert 'tools.lab.surface_driver' not in sys.modules
for identity in (automated.HERE / 'guest-recipes.txt').read_text().splitlines():
    assert automated.now(identity.partition('@')[0]) == identity
path = 'tools/lab/surface_driver/recipes/history.py'
code = path + '@17f93babc4ac2d3e87e1642966c79e098456df3f'
for placement in ('guest', 'physical'):
    assert not automated.outdated(dict(placement=placement, code=code))
    assert automated.outdated(dict(placement=placement, code=path + '@' + '0' * 40))
assert automated.now('tools/lab/surface_driver/recipes/update_browser.py') is None
assert automated.now('tools/lab/map_suite/feeds.py') == api.version(api.ROOT / 'tools/lab/map_suite/feeds.py')
try:
    api.recipe_version('history.search')
except FileNotFoundError:
    pass
else:
    raise AssertionError('A missing recipe supplied an execution identity')
"""], cwd=tmp_path, env={'PATH': os.environ['PATH']}, check=True, timeout=30)

    snapshot = tmp_path / 'tools/lab/surface_map/guest-registry.json'
    snapshot.write_text('[["k72", ["history.search"], []]]')
    assert rounds.readable(documents, tmp_path) == [False, False]
    monkeypatch.setenv('PUTGD_MAP_HARNESS', str(pin))
    assert rounds.readable(documents, tmp_path) == [True, False]


@pytest.mark.parametrize('pinned', [False, True], ids=['offline', 'pinned'])
def test_archive_keeps_guest_pass_and_retired_update_warnings(archive_without_driver, pinned, request):
    from tests.desktop.test_surface_recorded_results import ROW, results

    env = {'PATH': os.environ['PATH']}
    if pinned:
        env['PUTGD_MAP_HARNESS'] = str(request.getfixturevalue('pin'))
    now = dt.datetime.now(dt.timezone.utc)
    # Synthetic results with the last desktop blob and a real earlier guest identity.
    guest = dict(ROW, recipe='events.update_found', interactions=['event.update-found'],
                 code=guest_code('events.py'), at=now.strftime(automated.TIME),
                 source=dict(commit='c' * 40, changed=False, files='d' * 64))
    del guest['key']
    old = next(a for a in proven.agreed() if a['recipe'] == guest['recipe'] and a.get('placement') == 'guest'
               and a.get('code') and a['code'] != guest['code'])
    older = dict(guest, desktop=old['desktop'], code=old['code'])
    links = dict(guest, recipe='events.update_links', interactions=['settings.update-links'], placement='container')
    notice = dict(guest, recipe='events.update_notification', interactions=['notification.update-available'])
    # Neither a full failure nor a published fact should be cleared by a later retired pass.
    earlier = (now - dt.timedelta(minutes=1)).strftime(automated.TIME)
    failed = dict(links, result='failed', at=earlier, issue=123)
    fact = proven.fact(dict(notice, at=earlier))
    folder = archive_without_driver
    (folder / 'runs.json').write_text(results(guest, older, links, notice, failed, unexplained=[fact]))
    (folder / 'source.json').write_text(json.dumps(dict(commit='b' * 40, files=['runs.json'])))
    replay = subprocess.run([sys.executable, '-I', '-B', '-S', '-c', """
import json, sys
sys.path.insert(0, '.')
from tools.lab.surface_map import automated, evidence_results
print(json.dumps(evidence_results.load('.', automated.read('model.json'))))
"""], cwd=folder, env=env, capture_output=True, text=True, check=True, timeout=90)
    rows, _, warnings = json.loads(replay.stdout)
    assert [r for r in rows if r['result'] == 'passed'] == [guest, dict(older, olderCheck=True)]
    assert {w['recipe']: (w['interactions'], w.get('issue')) for w in warnings} == {
        links['recipe']: (links['interactions'], 123), notice['recipe']: (notice['interactions'], None)}
    for row in (links, notice):
        assert row['recipe'] + ' on ' + row['desktop'] in replay.stderr


def test_partial_removal_cannot_supply_a_missing_recipe(archive_without_driver):
    folder = archive_without_driver / RECIPES
    folder.mkdir(parents=True)
    (folder / 'review.py').write_text('# different bytes\n')
    subprocess.run([sys.executable, '-I', '-B', '-S', '-c', """
import sys
sys.path.insert(0, '.')
from tools.lab.map_suite import api
from tools.lab.surface_map import automated
assert automated.now(automated.RECIPES + 'history.py') is None
assert automated.now(automated.RECIPES + 'review.py') == api.recipe_version('review.trim')
assert automated.outdated(dict(placement='guest', code=sys.argv[1]))
assert automated.outdated(dict(placement='physical', code=sys.argv[2]))
try:
    automated.recipe_declarations()
except ModuleNotFoundError as error:
    assert error.name == 'tools.lab.surface_driver.api'
else:
    raise AssertionError('A partial driver used the archived registry')
""", guest_code('history.py'), guest_code('review.py')], cwd=archive_without_driver,
                   env={'PATH': os.environ['PATH']}, check=True, timeout=30)


@pytest.mark.parametrize('staged', [False, True], ids=['archive', 'staged'])
def test_guest_checks_use_snapshots_only_after_complete_removal(staged, request, tmp_path):
    from tools.ci import harness_tree

    env = {'PATH': os.environ['PATH']}
    if staged:
        pin = request.getfixturevalue('pin')
        env['PUTGD_MAP_HARNESS'] = str(pin)
        root = tmp_path / 'stage'
        harness_tree.prepare(pin, root)
    else:
        root = request.getfixturevalue('archive_without_driver')
    folder = root / harness_tree.MAP
    listing = folder / 'desktop-blobs.txt'
    module = root / CHECKS / 'proton.py'
    changed = b"@guest_check('local.only', interactions=('local.action',))\ndef check(): pass\n"
    identity = f'{CHECKS}/proton.py@{api.blob(changed)}'
    if staged:
        # No desktop modules listed. Even a conflicting harness file must be ignored.
        module.write_bytes(changed)

    def probe(mode):
        subprocess.run([sys.executable, '-I', '-B', '-S', '-c', """
import datetime as dt, json, sys
sys.path.insert(0, '.')
from tools.lab.surface_map import automated, evidence_results, proven
mode, changed = sys.argv[1:]
proton = 'tools/lab/map_suite/checks/proton.py'
background = 'tools/lab/map_suite/checks/background.py'
original = proton + '@abab7f42ff3d3d217ee38b0f78e74fca33abcac3'
missing = background + '@cad03ea6ff629165e9441d29c45c357f770b7f6a'
assert automated.now(proton) == (original if mode == 'retired' else changed)
assert automated.now(background) == (missing if mode == 'retired' else None)
assert automated.now('tools/lab/map_suite/checks/unknown.py') is None
if mode == 'mismatch':
    try:
        list(automated.of_the_guests())
    except automated.ResultError as error:
        assert 'differs from desktop listing' in str(error)
    else:
        raise AssertionError('Read declarations from the wrong module')
    sys.exit()
guests = list(automated.of_the_guests())
if mode == 'retired':
    saved = json.loads((automated.HERE / 'legacy-guest-claims.json').read_bytes())
    assert guests == [(key, tuple(actions)) for key, actions in saved.items()]
else:
    assert guests == [('local.only', ('local.action',))]
old, = [r['code'] for r in proven.agreed() if r.get('code', '').startswith(proton + '@')]
assert 'proton.privacy-warning' not in automated.claims()
now = dt.datetime(2026, 12, 26, tzinfo=dt.timezone.utc)
for placement in ('guest', 'physical', 'container'):
    rows = [dict(result='passed', at=now.strftime(automated.TIME), placement=placement, code=code)
            for code in (original, missing, changed, old)]
    flags = ['olderCheck' in row for row in evidence_results.current(rows, now=now)]
    expected = [False, False, True, True] if mode == 'retired' else [True, True, False, True]
    assert flags == ([False] * 4 if placement == 'container' else expected)
""", mode, identity], cwd=root, env=env, check=True, timeout=90)

    probe('retired')
    check_damaged_snapshots(root, [('guest-checks.txt', 'guest_check_versions', 'check identities'),
                                   ('legacy-guest-claims.json', 'of_the_guests', 'check declarations')])
    if staged:
        listing.write_text(listing.read_text() + identity + '\n')
    else:
        module.parent.mkdir(parents=True)
        module.write_bytes(changed)
    # A partial package must not need either fallback.
    (folder / 'guest-checks.txt').unlink()
    (folder / 'legacy-guest-claims.json').unlink()
    probe('partial')
    if staged:
        module.write_bytes(b'# unlisted change\n')
        probe('mismatch')


def test_archive_requires_both_intact_snapshots(archive_without_driver):
    check_damaged_snapshots(archive_without_driver, [('guest-recipes.txt', 'recipe_versions', 'recipe identities'),
                                                    ('guest-registry.json', 'recipe_declarations', 'recipe declarations')])


def check_damaged_snapshots(root, snapshots):
    for name, method, kind in snapshots:
        path = root / 'tools/lab/surface_map' / name
        data = path.read_bytes()
        for corrupt, error in ((False, 'FileNotFoundError'), (True, 'Unexpected guest ' + kind)):
            if corrupt:
                path.write_bytes(data + b'\n')
            else:
                path.unlink()
            probe = subprocess.run([sys.executable, '-I', '-B', '-S', '-c', """
import sys
sys.path.insert(0, '.')
from tools.lab.surface_map import automated
list(getattr(automated, sys.argv[1])())
""", method], cwd=root, env={'PATH': os.environ['PATH']},
                                   capture_output=True, text=True, timeout=30)
            assert probe.returncode != 0 and error in probe.stderr, probe.stderr
            if not corrupt:
                assert name in probe.stderr
        path.write_bytes(data)


def test_pinned_registry_moves_the_update_checks_without_losing_claims(pin, monkeypatch):
    suites = 'tests/desktop/test_surface_recipes_*.py'
    assert {p.relative_to(pin).as_posix() for p in pin.glob(suites)} == {
        name for name in SURFACE_SUITES if Path(name).match(suites)}
    records = {r['name']: r for r in harness.pinned(str(pin))}
    claims = automated.claims()
    monkeypatch.delenv('PUTGD_MAP_HARNESS')
    offline = automated.claims()
    # Derive the expected declarations independently of both JSON copies.
    guests = []
    for path in sorted((pin / CHECKS).glob('*.py')):
        for node in ast.parse(path.read_bytes()).body:
            for call in getattr(node, 'decorator_list', ()):
                if isinstance(call, ast.Call) and isinstance(call.func, ast.Name) and call.func.id == 'guest_check':
                    actions = next((ast.literal_eval(k.value) for k in call.keywords if k.arg == 'interactions'), ())
                    guests.append((ast.literal_eval(call.args[0]), actions))
    assert len(guests) == len(dict(guests)) == 42
    assert list(automated.of_the_guests()) == guests
    required = proven.required()
    for key, actions in guests:
        assert claims[key] == offline[key] == {key, *actions, *required.get(key, ())}
    assert offline['update.feeds-agree'] == {'update.feeds-agree'}
    for check, action in (('update_links', 'settings.update-links'),
                          ('update_notification', 'notification.update-available')):
        old, new = 'events.' + check, 'update_browser.' + check
        assert old not in records and records[new]['red']
        assert claims[new] == offline.pop(old) == {action}
        offline[new] = {action}
    # The standalone launcher check replaces a blocked declaration in the guest registry.
    assert "history.launcher_background" not in offline
    offline["history.launcher_background"] = {"cli.launcher-background"}
    assert claims == offline
    # Private trials can have no interactions and disappear from claims even
    # if a decorator accidentally registers them. Check both inventories.
    for name in records.keys() | claims.keys():
        assert not name.startswith(('scroll_pane.', 'scroll_dolphin.', 'appimage_update.'))
        assert name != 'about_website.website_page'
    # The isolated notification check still owns its original public action.
    assert claims['tray.in_flight_limit'] == {'notification.in-flight-limit'}
    assert records['tray.in_flight_limit']['destinations'] == ['local']


def test_map_uses_just_the_pinned_registry(pin):
    subprocess.run([sys.executable, '-S', '-c', """
import sys
from tools.lab.surface_map import automated
assert 'update_browser.update_links' in automated.claims()
assert 'tools.lab.surface_driver.recipes' not in sys.modules
"""], cwd=api.ROOT, check=True, timeout=80)


def test_offline_checkout_refuses_wrong_or_dirty_sources(pin, tmp_path, monkeypatch):
    copy = tmp_path / 'harness'
    harness.checkout(copy, pin)
    monkeypatch.setenv('PUTGD_MAP_HARNESS', str(copy))
    with monkeypatch.context() as wrong:
        wrong.setattr(harness, 'PIN', '0' * 40)
        with pytest.raises(RuntimeError, match='standalone'):
            automated.recipes()
    for name in ('extra.py', 'ignored.pyc', 'review.py'):
        path = copy / RECIPES / name
        path.write_text('raise AssertionError("unaudited import")')
        with pytest.raises(RuntimeError, match='local changes'):
            automated.recipes()
        path.unlink()
    # Even a file hidden from git status must not get imported.
    path = copy / RECIPES / 'review.py'
    harness.git(copy, 'update-index', '--assume-unchanged', str(path.relative_to(copy)))
    path.write_text('raise AssertionError("unaudited import")')
    with pytest.raises(RuntimeError, match='local changes'):
        automated.recipes()


def test_contract_tree_keeps_desktop_inputs_and_runs_every_suite(pin, tmp_path):
    from tools.ci import contracts, harness_tree

    tree = tmp_path / 'suite'
    harness_tree.prepare(pin, tree, contracts=True)
    harness.verify(pin)
    assert harness.git(tree, 'rev-parse', 'HEAD').strip() == harness.PIN

    # Neither maintenance nor another surface glob can hide a missing suite.
    lab = (api.ROOT / 'tests/ci/lab-suites.txt').read_text().splitlines()
    maintenance = sorted(p.relative_to(api.ROOT).as_posix() for p in (api.ROOT / 'tests/maintenance').glob('test_*.py'))
    assert lab + maintenance == contracts.suites('lab', tree)
    assert all((tree / name).read_bytes() == (api.ROOT / name).read_bytes() for name in maintenance)
    surface = [p.relative_to(tree).as_posix() for pattern in contracts.SURFACE for p in sorted(tree.glob(pattern))]
    assert surface == SURFACE_SUITES

    # Only the two reader suites may replace pinned tests. The app also
    # runs its own archive and classifier checks against its Git history.
    local = {p.relative_to(api.ROOT).as_posix() for p in api.ROOT.glob('tests/desktop/test_*.py')}
    assert set(harness_tree.MAP_TESTS) == {'tests/desktop/test_surface_recorded_results.py',
                                          'tests/desktop/test_surface_release_checks.py'}
    assert local.intersection(surface) == {*harness_tree.MAP_TESTS, 'tests/desktop/test_surface_live_evidence.py'}
    assert local.intersection(lab) == {'tests/desktop/test_map_suite_round.py'}
    for name, expected in {
        'test_map_suite_round.py': '02595b8f54fd0ab008b4e6b5991e77b5f5c92749',
        'test_map_suite_proof.py': '07c9edb4c416b4dd836ebfd040794fd4afb11f6b',
        'test_surface_live_evidence.py': '31770e4b77afad18c29f08ca4ed4a6c2f52c9735',
        'surface_live_fixture.py': '8c0a526efe733b7947d86e2d3ef601151a6ef6f4',
    }.items():
        assert api.blob((tree / 'tests/desktop' / name).read_bytes()) == expected
    for name in sorted(local.union(surface, lab)):
        suite = api.ROOT / name
        if name in harness_tree.MAP_TESTS:
            assert (tree / name).read_bytes() == suite.read_bytes()
        elif suite != Path(__file__).resolve():  # runs against the desktop checkout
            assert (tree / name).is_file(), name
            assert (tree / name).read_bytes() == (pin / name).read_bytes()

    for name in ('src/record/ReviewWindow.cpp', 'src/strings/en/editor.toml',
                 'tests/__init__.py', 'tests/performance/text/score.py', 'tools/mcp/uv.lock',
                 'packaging/appimage/host-libraries.json',
                 'tests/fixtures/tray/lane-menu.txt', 'config/development.example.json',
                 'tools/lab/surface_map/towers/page.js', 'tools/lab/surface_map/model.json',
                 'tools/lab/putgd-map-round.service', 'tools/lab/nixos66/nightly-image.nix'):
        assert (tree / name).read_bytes() == (api.ROOT / name).read_bytes()
    assert not (tree / 'tools/lab/putgd-map-round.timer').exists()
    # Keep the archived identities independent of the new standalone reader.
    legacy = LEGACY.read_text()
    present = desktop_has_driver()
    policy = json.loads((api.ROOT / POLICY).read_bytes())
    for name in CLASSIFIER:
        path = DRIVER / name
        data = (tree / path).read_bytes()
        assert data == (pin / path).read_bytes()
        assert hashlib.sha256(data).hexdigest() == policy['sha256'][name]
        historical = '242c44742838473786de48f7b13dd5cddba56fe3' if name == 'gate.py' else api.blob(data)
        assert f'100644 blob {historical}\t{name}\n' in legacy
        if present:
            assert api.blob((api.ROOT / path).read_bytes()) == historical


def test_staged_reader_checks_and_draws_the_selected_desktop_map(pin, tmp_path):
    draw_staged_map(pin, tmp_path, without_driver=False)


def test_staged_reader_keeps_guest_identities_after_driver_retirement(pin, tmp_path):
    draw_staged_map(pin, tmp_path, without_driver=True)


def draw_staged_map(pin, tmp_path, *, without_driver):
    from tests.desktop.test_surface_recorded_results import results as document
    from tests.desktop.test_surface_release_checks import draw_catalog
    from tools.ci import harness_tree

    tree, catalog, out = (tmp_path / name for name in ('tree', 'catalog', 'out'))
    harness_tree.prepare(pin, tree)
    folder = tree / harness_tree.MAP
    listing = folder / 'desktop-blobs.txt'
    actual = harness.git(api.ROOT, 'ls-tree', '-r', '--format=%(path)@%(objectname)', 'HEAD', '--', 'tools/lab')
    assert listing.read_bytes() == actual.encode()
    present = desktop_has_driver()
    assert any(line.startswith(str(DRIVER) + '/') for line in actual.splitlines()) == present
    # Always render one unmodified stage. In the other, simulate the opposite
    # desktop layout while keeping the pin's executable files intact.
    if without_driver and present:
        listing.write_text(''.join(line for line in actual.splitlines(keepends=True)
                                   if not line.startswith(str(DRIVER) + '/')))
    elif not without_driver and not present:
        listing.write_text(actual + (automated.HERE / 'guest-recipes.txt').read_text())
        # A listing with desktop recipes must not need the fallback.
        (folder / 'guest-recipes.txt').unlink()
    reader = [sys.executable, '-I', '-B', '-S', folder / 'surface_map.py']
    env = {'PATH': os.environ['PATH'], 'PUTGD_MAP_HARNESS': str(pin)}
    subprocess.run([*reader, 'check'], env=env, check=True)
    draw_catalog(catalog)
    commit = harness.git(api.ROOT, 'rev-parse', 'HEAD').strip()
    results = tmp_path / 'results'
    results.mkdir()

    def row(recipe, action, placement, code, origin):
        return dict(recipe=recipe, interactions=[action], placement=placement, code=code,
                    desktop='mint-cinnamon-x11', package='deb', result='passed', sentence='It works.',
                    build='v26.1222.9030-nightly', commit='c' * 40, at=dt.datetime.now(dt.timezone.utc).strftime(automated.TIME),
                    source=origin)

    # The two repositories hash different folders. Use the pin's own producer
    # for its row, never for a historical guest or physical row.
    code, origin = json.loads(subprocess.check_output([sys.executable, '-I', '-B', '-S', '-c', """
import json, sys
sys.path.insert(0, '.')
from tools.lab.map_suite import api, source
print(json.dumps([api.recipe_version('update_browser.update_links'), source.now()]))
"""], cwd=pin, env={'PATH': os.environ['PATH']}, timeout=60))
    assert origin['commit'] == harness.PIN and origin['changed'] == []
    path = RECIPES / 'update_browser.py'
    assert code == f'{path}@{api.blob((pin / path).read_bytes())}'
    link = row('update_browser.update_links', 'settings.update-links', 'container', code, dict(origin, changed=False))

    # Synthetic outcomes with real archived identities. Each files digest is
    # SHA-256 of the sorted "path mode blob\n" lines for that commit's FOLDERS.
    guest = row('history.search', 'history.search', 'guest', guest_code('history.py'),
                dict(commit='5e3c236357874c06eb4e66dad9fb470f3af32319', changed=False,
                     files='23e55ac32e4645fc04b712ff2cd92f271d9709b02f520f4570e2ed875f601961'))
    guest['proof'] = [dict(name='history.search', shown_by='fixture search proof')]
    physical = row('history.search', 'history.search', 'physical',
                   str(RECIPES / 'history.py') + '@32c5c602308195487226fbef6f44fc768c563b7e',
                   dict(commit='a8fcd3925d4f8768dd45d41390555e36e177e038', changed=False,
                        files='5de065036aec77b3f6f4b8f56ca6e08347b310d1cd5ee99a1eeb806a4d2985d9'))
    assert guest['code'] != physical['code']
    retired = dict(link, recipe='events.update_links', code=guest_code('events.py'), package='appimage',
                   source=dict(commit='0bca5ee1c91e9a963f0a5b3db7d9f3ee2584120b', changed=False,
                               files='bfc90036735a470adc2074f3d18b3a2e7d77929f9880e036be7d9932991247b7'))
    failed = dict(retired, result='failed', desktop='ubuntu-gnome-wayland', issue=123)
    fact = proven.fact(dict(failed, recipe='events.update_notification'))
    scaled = dict(guest, placement='physical', scale=125)
    red = dict(guest, result='failed', red=True, proof=[dict(name='history.search', shown_by='unmatched fixture')])
    (results / 'runs.json').write_text(document(link, guest, physical, scaled, red, retired, failed, unexplained=[fact]))
    (results / 'source.json').write_text(json.dumps(dict(commit='b' * 40, files=['runs.json'])))
    subprocess.run([*reader, 'build', '--catalog', catalog, '--coverage', *sorted(folder.glob('coverage/[0-9]*.json')),
                    '--results', results, '--output', out, '--index', '--rules', commit, '--label', link['build']],
                   env=env, check=True)
    assert (out / 'details.html').is_file()
    data = json.loads((out / 'map.json').read_text())
    assert data['automation']['source']['rules'] == commit
    actions = {i['id']: i for i in data['interactions']}
    # The retired pass drops out. Its unresolved failure still appears on the map.
    links = actions['settings.update-links']
    shown, = links['desktops']['mint-cinnamon-x11']['automated']
    assert (shown['recipe'], shown['result'], shown['harnessCommit']) == (link['recipe'], 'passed', harness.PIN)
    assert (shown['placement'], shown['buildCommit']) == ('container', link['commit'])
    assert not {'olderCheck', 'source', 'proof'} & shown.keys()
    assert links['unexplained']['ubuntu-gnome-wayland'] == 123
    assert 'ubuntu-gnome-wayland' in actions['notification.update-available']['unexplained']
    runs = actions['history.search']['desktops']['mint-cinnamon-x11']['automated']
    history = {(r['placement'], r.get('scale', 100)): r for r in runs}
    assert len(runs) == 3 and set(history) == {('guest', 100), ('physical', 100), ('physical', 125)}
    assert all(r['package'] == 'deb' and r['result'] == 'passed' for r in runs)
    assert all(not {'harnessCommit', 'source', 'proof', 'red'} & r.keys() for r in runs)
    visible = [r for action in actions.values() for cell in action['desktops'].values() for r in cell.get('automated', ())]
    assert len(visible) == 4 and not any(r.get('red') or r.get('recipe') == 'events.update_links' for r in visible)
    assert history['guest', 100]['code'] == history['physical', 125]['code'] == guest['code']
    assert history['physical', 100]['code'] == physical['code']
    assert 'olderCheck' not in history['guest', 100]
    assert 'olderCheck' not in history['physical', 125]
    assert history['physical', 100]['olderCheck']
    harness.verify(pin)


def synthetic_catalog(catalog, commit):
    """Exercise both real readers with map selectors and the app's entire secret inventory."""
    from tests.desktop.test_surface_release_checks import draw_catalog, MODEL
    from tools.lab.surface_map import surface_map

    draw_catalog(catalog)
    states = json.loads((api.ROOT / POLICY).read_bytes())['states']
    inventories = {path.stem: [] for path in catalog.glob('*.png')}
    surfaces = {s['id']: s for s in MODEL['surfaces']}
    for item in MODEL['interactions']:
        captures = surface_map.interaction_captures(item, surfaces[item['surface']])
        for selector in surface_map.selectors(item):
            value = selector.split(':', 1)[-1].replace('[0-9]', '1').replace('*', '1')
            if selector.startswith(('text:', 'text-glob:')):
                control = {'text': value.replace('&', '&&')}
            elif selector.startswith('class:'):
                control = {'class': value}
            else:
                control = {'class': 'QPushButton', 'name': value}
            inventories.setdefault(captures[0] if captures else 'other', []).append(control)
    for name, secrets in states.items():
        inventories.setdefault(name, []).extend({'name': c, 'sensitive': True} for c in secrets)
    captures = []
    for name, controls in inventories.items():
        path = catalog / (name + '.controls.json')
        path.write_text(json.dumps(dict(controls=controls)))
        captures.append(dict(controls=path.name))
    tree = harness.git(api.ROOT, 'rev-parse', commit + '^{tree}').strip()
    manifest = dict(kind='synthetic-ui-catalog', platform='offscreen', captures=captures,
                    build=dict(gitCommit=commit, gitTree=tree, dirty=False))
    (catalog / 'manifest.json').write_text(json.dumps(manifest))


def test_catalog_checks_use_the_current_map_and_only_the_verified_gate(pin, tmp_path, monkeypatch):
    from tools.ci import harness_tree

    tree = tmp_path / 'stage'
    harness_tree.prepare(pin, tree)
    catalog = tmp_path / 'catalog'
    commit = harness.git(api.ROOT, 'rev-parse', 'HEAD').strip()
    synthetic_catalog(catalog, commit)
    seen = []
    run = subprocess.run

    def record(command, **options):
        if command[0] == sys.executable:
            seen.append((command, options))
        return run(command, **options)

    monkeypatch.setattr(subprocess, 'run', record)
    # This must succeed against the selected app itself. A missing app-owned
    # classifier is a production blocker, even with a pristine standalone pin.
    harness_tree.check_catalog(pin, tree, catalog)
    (reader, first), (gate, second) = seen
    assert reader == [sys.executable, '-I', '-B', '-S', tree / harness_tree.MAP / 'surface_map.py', 'check', '--catalog', catalog]
    assert gate == [sys.executable, '-I', '-B', '-S', '-c',
                    'import os, sys; sys.path.insert(0, os.getcwd()); '
                    'from tools.lab.surface_driver import gate; sys.exit(gate.main())',
                    'check-build-catalog', catalog, '--repository', api.ROOT, '--build', commit]
    assert first['check'] and second['check'] and second['cwd'] == pin
    assert first['env'] == second['env'] == {'PATH': os.environ['PATH'], 'PUTGD_MAP_HARNESS': str(pin)}
    path = catalog / '09-stored-credential-hint.controls.json'
    inventory = json.loads(path.read_bytes())
    inventory['controls'].remove({'name': 'credentialAccessKey', 'sensitive': True})
    path.write_text(json.dumps(inventory))
    with pytest.raises(subprocess.CalledProcessError) as failure:
        harness_tree.check_catalog(pin, tree, catalog)
    assert failure.value.cmd == gate and failure.value.returncode == 1
    seen.clear()
    (tree / '.git/desktop-commit').write_text('0' * 40)
    with pytest.raises(ValueError, match='same desktop commit'):
        harness_tree.check_catalog(pin, tree, catalog)
    assert not seen
    harness.verify(pin)


@pytest.mark.parametrize('name', CLASSIFIER)
def test_catalog_refuses_changed_or_missing_desktop_inputs(pin, tmp_path, monkeypatch, name):
    from tools.ci import harness_tree

    # Start from a committed app. Test changes to the working files and to
    # the actual committed policy separately. Never edit the verified pin.
    harness.git(tmp_path, 'init', '-q')
    paths = [str(POLICY), 'tools/ci/catalog_policy.py', 'tools/ci/harness_tree.py', 'tools/maintenance/harness.py']
    present = desktop_has_driver()
    if present:
        paths.append(str(DRIVER))
    archive = subprocess.check_output(['git', '--no-replace-objects', 'archive', 'HEAD', '--', *paths], cwd=api.ROOT)
    with tarfile.open(fileobj=io.BytesIO(archive)) as files:
        files.extractall(tmp_path, filter='data')

    def commit():
        harness.git(tmp_path, 'add', '-f', '.')
        harness.git(tmp_path, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
                    'commit', '-qm', 'Catalog inputs')

    commit()
    monkeypatch.setattr(harness_tree, 'ROOT', tmp_path)
    run = subprocess.run

    def refuse(command, **kwargs):
        if command[0] == sys.executable:
            pytest.fail('Unverified catalog command')
        return run(command, **kwargs)

    monkeypatch.setattr(subprocess, 'run', refuse)
    for relative in ([POLICY, DRIVER / name] if present else [POLICY]):
        changed = tmp_path / relative
        original = changed.read_bytes()
        harness.git(tmp_path, 'update-index', '--assume-unchanged', str(relative))
        changed.write_bytes(original + b'\n')
        with pytest.raises(ValueError, match=relative.name):
            harness_tree.check_catalog(pin, tmp_path, tmp_path / 'catalog')
        changed.unlink()
        with pytest.raises(FileNotFoundError, match=relative.name):
            harness_tree.check_catalog(pin, tmp_path, tmp_path / 'catalog')
        changed.write_bytes(original)
        harness.git(tmp_path, 'update-index', '--no-assume-unchanged', str(relative))
    policy = json.loads((tmp_path / POLICY).read_bytes())
    policy['sha256'][name] = '0' * 64
    (tmp_path / POLICY).write_text(json.dumps(policy))
    commit()
    with pytest.raises(ValueError, match=name):
        harness_tree.check_catalog(pin, tmp_path, tmp_path / 'catalog')
    del policy['sha256'][name]
    (tmp_path / POLICY).write_text(json.dumps(policy))
    commit()
    with pytest.raises(ValueError, match='Incomplete catalog file list'):
        harness_tree.check_catalog(pin, tmp_path, tmp_path / 'catalog')


def receipt_probe(root, mode, tmp_path):
    script = Path(__file__).resolve().parent / 'fixtures/terminal_receipts.py'
    subprocess.run([sys.executable, '-I', '-B', '-S', script, mode], cwd=root, check=True, timeout=30,
                   env={'PATH': os.environ['PATH'], 'TMPDIR': str(tmp_path), 'HOME': str(tmp_path)})


def test_offline_terminal_receipts(archive_without_driver):
    receipt_probe(archive_without_driver, 'archive', archive_without_driver)


def test_archived_lab_reads_profiles_but_refuses_guest_commands(archive_without_driver):
    command = [sys.executable, '-I', '-B', '-S', 'tools/lab/lab.py']
    profiles = subprocess.check_output([*command, 'profiles'], cwd=archive_without_driver, timeout=10)
    assert 'cinnamon-x11' in {profile['name'] for profile in json.loads(profiles)}
    # Help would succeed for a registered command without operating a guest.
    for action in ('launch', 'install', 'recover-staging', 'preflight', 'start', 'run', 'collect',
                   'screenshot', 'input', 'key', 'layout', 'cli'):
        result = subprocess.run([*command, action, '--help'], cwd=archive_without_driver,
                                capture_output=True, timeout=10)
        assert result.returncode == 2, (action, result.stdout, result.stderr)


def test_pinned_terminal_receipts(pin, tmp_path):
    receipt_probe(pin, 'pin', tmp_path)
    harness.verify(pin)


def suite_receipt(folder, *extra, **changes):
    folder.mkdir()
    plan = dict(tag='v26.1222.9030-nightly', commit='a' * 40, mode='container', red=False,
                desktop='mint-cinnamon-x11', package='deb')
    failed = dict(recipe='about_website.website', checks=[], interactions=['about.website'],
                  result='failed', reason='The page did not open.', at='2026-12-21T20:00:00Z')
    (folder / 'run.json').write_text(json.dumps({**plan, **changes}))
    (folder / 'results.json').write_text(json.dumps(dict(results=[failed, *extra])))
    return folder


@pytest.mark.parametrize('plan,extra', [
    (dict(privateSource={}), []), (dict(tag='private-build'), []),
    (dict(recipes=[dict(name='review.trim'), dict(name='scroll_pane.firefox')]), []),
    ({}, [dict(recipe='scroll_dolphin.numbered', result='failed')]),
    ({}, [dict(recipe='about_website.website_page', result='couldnt-run')]),
    ({}, [dict(recipe='appimage_update.whole', result='passed', red=True)]),
    ({}, [dict(recipe='review.trim', result='failed', breaks=[dict(recipe='appimage_update.zsync')])]),
])
def test_private_suite_excludes_the_entire_run_before_proof(tmp_path, monkeypatch, plan, extra):
    from tools.lab.map_suite import plain, results

    run = suite_receipt(tmp_path / 'run', *extra, **plan)
    output = tmp_path / 'map.json'
    monkeypatch.setattr(results, 'evidence', lambda *_: pytest.fail('looked up private proof'))
    assert list(results.rows(run)) == []
    assert results.write([run], output, refused=[]) == []
    assert plain.main([str(run), '--output', str(output)]) == 1
    assert not output.exists()


@pytest.mark.parametrize('marker', ['private-plan.json', 'private-trial.json'])
def test_private_controller_on_either_side_of_a_link(tmp_path, marker):
    from tools.lab.map_suite import plain, results

    public = suite_receipt(tmp_path / 'public')
    root = tmp_path / 'trial'
    root.mkdir()
    (root / marker).symlink_to('absent')
    nested = suite_receipt(root / 'nested')
    alias, outside = root / 'alias', tmp_path / 'outside'
    alias.symlink_to(public)
    outside.symlink_to(nested)
    output = tmp_path / 'map.json'
    for run in (alias, nested, outside):
        assert list(results.rows(run, None)) == []
        assert plain.main([str(run), '--output', str(output)]) == 1
        assert not output.exists()
    assert plain.main([str(public), str(nested), '--output', str(output)]) == 0
    row, = json.loads(output.read_bytes())['checks']
    assert (row['recipe'], row['result']) == ('about_website.website', 'failed')
    assert plain.plain([row, dict(row, recipe='scroll_pane.chrome')]) == ([], [])


def test_private_recipe_cannot_be_hidden_by_a_link_or_duplicate_field(tmp_path):
    from tools.lab.map_suite import results

    run = suite_receipt(tmp_path / 'run')
    path = run / 'results.json'
    path.write_text('{"results":[{"recipe":"scroll_pane.chrome"}],' + path.read_text()[1:])
    with pytest.raises(automated.ResultError, match='duplicate'):
        list(results.rows(run))
    target = path.rename(tmp_path / 'other.json')
    path.symlink_to(target)
    with pytest.raises(automated.ResultError, match='unlinked'):
        list(results.rows(run))
