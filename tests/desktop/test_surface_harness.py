"""The map may read the standalone registry. Guest receipts still describe the desktop checkout."""
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import api, source
from tools.lab.surface_map import automated, harness

RECIPES = Path('tools/lab/surface_driver/recipes')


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


def test_pinned_registry_matches_offline_driver_and_blobs(pin, monkeypatch):
    def by_name(records):
        return {r['name']: r for r in records}

    expected = by_name(json.loads(json.dumps(harness.registry())))
    assert by_name(harness.pinned(str(pin))) == expected
    suites = 'tests/desktop/test_surface_recipes_*.py'
    assert {p.name for p in pin.glob(suites)} == {p.name for p in api.ROOT.glob(suites)}
    claims = automated.claims()
    monkeypatch.delenv('PUTGD_MAP_HARNESS')
    assert automated.claims() == claims

    # Until guest drivers migrate, a pin bump must keep their module paths and blob IDs.
    def files(root, folder):
        return {p.relative_to(root): source.entry(p) for p in (root / folder).rglob('*')
                if p.is_file() and '__pycache__' not in p.parts and p.suffix != '.md'}

    for folder in (RECIPES, RECIPES.parent / 'profiles'):
        assert files(pin, folder) == files(api.ROOT, folder)
    for path in (RECIPES.parent / 'ownership.json', Path('tools/lab/map_suite/parked.json')):
        assert (pin / path).read_bytes() == (api.ROOT / path).read_bytes()


def test_map_uses_just_the_pinned_registry(pin):
    subprocess.run([sys.executable, '-S', '-c', """
import sys
from tools.lab.surface_map import automated
assert 'review.trim' in automated.claims()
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
