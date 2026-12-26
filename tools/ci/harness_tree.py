"""Prepare a disposable checkout of the map's pin with this desktop's inputs.

The pin must stay pristine for the isolated registry reader. The working copy
needs a real HEAD for git archive and the gate's classifier provenance tests.
"""
import argparse
import io
import os
from pathlib import Path
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.maintenance import harness  # noqa: E402

MAP = 'tools/lab/surface_map'
MAP_INPUTS = (MAP, 'packaging/linux/putgd.svg', 'tools/maintenance/harness.py', 'tools/ci/redraw.py')
# These tests cover desktop changes newer than the harness snapshot. Keep the
# reader and its tests together, including the warning and evidence rules.
MAP_TESTS = ('tests/desktop/test_surface_recorded_results.py',
             'tests/desktop/test_surface_release_checks.py',
             'tests/desktop/test_map_suite_proof.py')
CONTRACT_INPUTS = (
    *MAP_TESTS, 'tests/maintenance', 'tools/maintenance', 'conftest.py', 'pytest.ini',
    'tests/__init__.py', 'tests/performance/text/score.py', 'tools/mcp/uv.lock',
    'packaging/appimage/host-libraries.json',
    'tests/fixtures/tray/lane-menu.txt', 'config/development.example.json',
    'src/*.cpp', 'src/strings/en/*.toml', 'tools/diagnostics/check_socket_paths.py',
    'tools/ci/images/provision.sh', '.github/workflows/map-redraw.yml',
    '.github/workflows/nightly.yml', 'flake.nix', 'tools/lab/nixos66/nightly-image.nix',
    'tools/lab/putgd-map-round.service',
)


def prepare(pin, tree, *, contracts=False):
    harness.verify(pin)
    harness.checkout(tree, pin)
    # A deleted rule, coverage file or signature must not reappear from the
    # older snapshot. Move only the disposable checkout's copy out of the way.
    (tree / MAP).rename(tree / '.git/unused-map')
    inputs = MAP_INPUTS + (CONTRACT_INPUTS if contracts else ())
    # Only tracked files from the selected desktop commit. Never copy its Git
    # configuration, caches, build output or whole lab and test directories.
    git = ['git', '--no-replace-objects']
    commit = subprocess.check_output([*git, 'rev-parse', '--verify', 'HEAD'], cwd=ROOT, text=True).strip()
    data = subprocess.check_output([*git, 'archive', commit, '--', *inputs], cwd=ROOT)
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        if any(not (member.isfile() or member.isdir()) for member in archive):
            raise ValueError('Expected regular desktop inputs')
        archive.extractall(tree, filter='data')

    # A guest or physical receipt names a file of the desktop rules commit.
    # Carry just its identity, never the old driver, into the newer harness.
    versions = subprocess.check_output([*git, 'ls-tree', '-r', '--format=%(path)@%(objectname)',
                                        commit, '--', 'tools/lab'], cwd=ROOT)
    (tree / MAP / 'desktop-blobs.txt').write_bytes(versions)


def check_catalog(pin, tree, catalog):
    # The build commit still owns live admission. Refuse a pin that would
    # check the rendered controls against a different classifier or state.
    for name in ('gate.py', 'redact.py', 'secret-states.json'):
        path = Path('tools/lab/surface_driver') / name
        if (pin / path).read_bytes() != (ROOT / path).read_bytes():
            raise ValueError('Desktop and harness disagree on ' + name)
    env = {'PATH': os.environ['PATH'], 'PUTGD_MAP_HARNESS': str(pin)}
    subprocess.run([sys.executable, '-I', '-B', '-S', tree / MAP / 'surface_map.py',
                    'check', '--catalog', catalog], env=env, check=True)
    subprocess.run([sys.executable, '-B', '-S', '-m', 'tools.lab.surface_driver.gate',
                    'check-catalog', catalog], cwd=pin, env=env, check=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pin', type=Path)
    parser.add_argument('tree', type=Path)
    parser.add_argument('--contracts', action='store_true')
    parser.add_argument('--catalog', type=Path)
    args = parser.parse_args()
    pin, tree = args.pin.absolute(), args.tree.absolute()
    prepare(pin, tree, contracts=args.contracts)
    if args.catalog:
        check_catalog(pin, tree, args.catalog.absolute())
