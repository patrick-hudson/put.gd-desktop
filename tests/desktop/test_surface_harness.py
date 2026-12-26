"""The map may read the standalone registry. Guest receipts still describe the desktop checkout."""
import datetime as dt
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import api, source
from tools.lab.surface_map import automated, harness, proven

RECIPES = Path('tools/lab/surface_driver/recipes')
# Keep an independent list in the desktop repo. A pin update that drops a
# suite must fail even when the other suites still pass.
SURFACE_SUITES = (api.ROOT / 'tests/ci/surface-suites.txt').read_text().splitlines()


def test_an_explicit_missing_pin_cannot_use_local_recipes(tmp_path, monkeypatch):
    for path in ('', str(tmp_path)):
        monkeypatch.setenv('PUTGD_MAP_HARNESS', path)
        with pytest.raises(RuntimeError, match='standalone'):
            automated.recipes()


def test_offline_map_and_guest_code_still_use_desktop(monkeypatch):
    monkeypatch.delenv('PUTGD_MAP_HARNESS', raising=False)
    assert 'review.trim' in automated.claims()
    code = api.recipe_version('review.trim')
    monkeypatch.setenv('PUTGD_MAP_HARNESS', '')
    assert api.recipe_version('review.trim') == code
    assert not automated.outdated({'placement': 'guest', 'code': code})


@pytest.fixture
def pin():
    if 'PUTGD_MAP_HARNESS' not in os.environ:
        pytest.skip('CI supplies the pinned checkout')
    return Path(os.environ['PUTGD_MAP_HARNESS'])


def test_guest_sources_still_match_the_migration_snapshot(pin):
    # git ls-tree on putgd/test-harness 0bca5ee (unchanged since 35178ae1).
    # A tree ID pins every path, mode and blob without fetching a second harness.
    expected = {
        RECIPES: '78eef140a465ce156200f49ca1cd23df423b5f4f',
        RECIPES.parent / 'profiles': 'b5bc5ab138426f654b8b613441f1ff6f46ff18c3',
        RECIPES.parent / 'ownership.json': '8ce10ac5b5845d58516ba3947775e9ff3d83854b',
        Path('tools/lab/map_suite/parked.json'): '6f5ae3b1bffe439466bbf00f871785be8059c1de',
    }
    for path, oid in expected.items():
        assert harness.git(api.ROOT, 'rev-parse', f'HEAD:{path}').strip() == oid
    assert harness.git(pin, 'rev-parse', f'HEAD:{RECIPES}').strip() != expected[RECIPES]

    # Check the files actually read, too, including extra or missing modules.
    tracked = source.note(api.ROOT, 'HEAD')['files']
    for path in expected:
        root = api.ROOT / path
        files = root.rglob('*') if root.is_dir() else [root]
        actual = {str(p.relative_to(api.ROOT)): source.entry(p) for p in files
                  if (p.is_file() or p.is_symlink()) and '__pycache__' not in p.parts}
        assert actual == {name: entry for name, entry in tracked.items() if Path(name).is_relative_to(path)}


def test_pinned_registry_moves_the_update_checks_without_losing_claims(pin, monkeypatch):
    suites = 'tests/desktop/test_surface_recipes_*.py'
    assert {p.relative_to(pin).as_posix() for p in pin.glob(suites)} == {
        name for name in SURFACE_SUITES if Path(name).match(suites)}
    records = {r['name']: r for r in harness.pinned(str(pin))}
    claims = automated.claims()
    monkeypatch.delenv('PUTGD_MAP_HARNESS')
    offline = automated.claims()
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
    assert not any(name.startswith('scroll_pane.') for name in records)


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

    # The map tests overlay the pin. GatePinProvenance also runs against the
    # app commit. Any other local surface copy would go untested here.
    local = {p.relative_to(api.ROOT).as_posix() for p in api.ROOT.glob('tests/desktop/test_*.py')}
    assert local.intersection(surface) == {*(set(harness_tree.MAP_TESTS) - {'tests/desktop/test_map_suite_proof.py'}),
                                           'tests/desktop/test_surface_live_evidence.py'}
    assert local.intersection(lab) == {'tests/desktop/test_map_suite_round.py', 'tests/desktop/test_map_suite_proof.py'}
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
    # Live admission still reads this classifier at the desktop build commit.
    for name in ('gate.py', 'redact.py', 'secret-states.json'):
        path = RECIPES.parent / name
        assert (tree / path).read_bytes() == (api.ROOT / path).read_bytes()


def test_staged_reader_checks_and_draws_the_selected_desktop_map(pin, tmp_path):
    from tests.desktop.test_surface_recorded_results import results as document
    from tests.desktop.test_surface_release_checks import draw_catalog
    from tools.ci import harness_tree

    tree, catalog, out = (tmp_path / name for name in ('tree', 'catalog', 'out'))
    harness_tree.prepare(pin, tree)
    folder = tree / harness_tree.MAP
    reader = [sys.executable, '-I', '-B', '-S', folder / 'surface_map.py']
    env = {'PATH': os.environ['PATH'], 'PUTGD_MAP_HARNESS': str(pin)}
    subprocess.run([*reader, 'check'], env=env, check=True)
    draw_catalog(catalog)
    commit = 'a' * 40
    results = tmp_path / 'results'
    results.mkdir()

    def row(recipe, action, placement, code):
        return dict(recipe=recipe, interactions=[action], placement=placement, code=code,
                    desktop='mint-cinnamon-x11', package='deb', result='passed', sentence='It works.',
                    build='v26.1222.9030-nightly', commit='c' * 40, at=dt.datetime.now(dt.timezone.utc).strftime(automated.TIME),
                    source=dict(commit=harness.PIN if placement == 'container' else commit, changed=False, files='d' * 64))

    def pinned_code(name):
        path = RECIPES / name
        return f'{path}@{api.blob((pin / path).read_bytes())}'

    link = row('update_browser.update_links', 'settings.update-links', 'container', pinned_code('update_browser.py'))
    guest = row('history.search', 'history.search', 'guest', api.recipe_version('history.search'))
    physical = dict(guest, placement='physical', code=pinned_code('history.py'))
    assert guest['code'] != physical['code']
    retired = dict(link, recipe='events.update_links', code=api.recipe_version('events.update_links'),
                   source=dict(link['source'], commit='e' * 40), package='appimage')
    failed = dict(retired, result='failed', desktop='ubuntu-gnome-wayland', issue=123)
    fact = proven.fact(dict(failed, recipe='events.update_notification'))
    (results / 'runs.json').write_text(document(link, guest, physical, retired, failed, unexplained=[fact]))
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
    assert links['unexplained']['ubuntu-gnome-wayland'] == 123
    assert 'ubuntu-gnome-wayland' in actions['notification.update-available']['unexplained']
    runs = actions['history.search']['desktops']['mint-cinnamon-x11']['automated']
    history = {r['placement']: r for r in runs}
    assert 'olderCheck' not in history['guest']
    assert history['physical']['olderCheck']
    harness.verify(pin)


def test_catalog_checks_use_the_current_map_and_only_the_verified_gate(pin, tmp_path, monkeypatch):
    from tools.ci import harness_tree

    catalog = tmp_path / 'catalog'
    seen = []
    monkeypatch.setattr(subprocess, 'run', lambda command, **options: seen.append((command, options)))
    harness_tree.check_catalog(pin, tmp_path, catalog)
    (reader, first), (gate, second) = seen
    assert reader[-4:] == [tmp_path / harness_tree.MAP / 'surface_map.py', 'check', '--catalog', catalog]
    assert gate[-4:] == ['-m', 'tools.lab.surface_driver.gate', 'check-catalog', catalog]
    assert first['check'] and second['check'] and second['cwd'] == pin
    assert first['env'] == second['env'] == {'PATH': os.environ['PATH'], 'PUTGD_MAP_HARNESS': str(pin)}

    # An out-of-date harness must not approve a changed desktop classifier.
    monkeypatch.setattr(harness_tree, 'ROOT', tmp_path)
    (tmp_path / RECIPES.parent).mkdir(parents=True)
    (tmp_path / RECIPES.parent / 'gate.py').write_text('# changed')
    with pytest.raises(ValueError, match='gate.py'):
        harness_tree.check_catalog(pin, tmp_path, catalog)
    assert len(seen) == 2
