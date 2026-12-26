#!/usr/bin/env python3
"""Run one group of hosted Python contract suites and retain a structured report.

Every suite in a group runs even after an earlier failure. The report records
each command and exit code; the process exits with the first failing code.
For lab and surface, --harness points to a clean checkout of the map's pin.
Omitting --harness for lab checks out the pin in a temporary directory.
No suite can reach the desktop of whoever runs this (tests/__init__.py).
"""
import argparse
import ast
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests import without_desktop  # noqa: E402

SURFACE = ('tests/desktop/test_surface*.py', 'tests/desktop/test_review_adversarial.py')
GROUPS = {
    'release': {
        'globs': ('tests/ci/test_*.py', 'tests/releases/test_*.py', 'tests/unit/test_*.py'),
        'scope': 'Release, packaging and CI tool contracts; no package build or publication',
    },
    'proton': {
        'globs': ('tools/proton/test_crypto_source.py', 'tools/proton/test_redistribution.py'),
        'scope': 'Proton helper source and redistribution contracts; the runtime is provisioned by build jobs',
    },
    'lab': {
        'globs': ('tests/desktop/test_*.py', 'tests/maintenance/test_*.py'),
        # The pytest workflow step owns these suites and their surface-tests.xml report.
        'exclude': SURFACE,
        'scope': 'Host protocol and storage safety contracts only; no graphical desktop acceptance',
    },
}


def suites(group, root=ROOT):
    excluded = {path for pattern in GROUPS[group].get('exclude', ())
                for path in root.glob(pattern)}
    found = sorted({path.relative_to(root).as_posix() for pattern in GROUPS[group]['globs']
                    for path in root.glob(pattern) if path.is_file() and path not in excluded})
    if not found:
        raise ValueError('Contract group has no suites: ' + group)
    return found


def is_script(suite, root=ROOT):
    """True when the file runs its own tests: it has an `if __name__ == '__main__'` entry point."""
    tree = ast.parse((root / suite).read_text(), suite)
    return any(isinstance(node, ast.If) and isinstance(node.test, ast.Compare)
               and isinstance(node.test.left, ast.Name) and node.test.left.id == '__name__'
               for node in tree.body)


def suite_command(suite, root=ROOT):
    """A script-style suite runs as a script. Any other suite is written for a test runner and
    runs under pytest, which exits 5 when it collects no test, so a suite cannot pass unrun.
    Python 3.12's unittest.main() exits 5 the same way."""
    if is_script(suite, root):
        return [sys.executable, suite]
    return [sys.executable, '-m', 'pytest', '-q', '-p', 'no:cacheprovider', suite]


def run_group(group, output, root=ROOT):
    commands = [suite_command(suite, root) for suite in suites(group, root)]
    results, log = [], []
    for command in commands:
        started = time.monotonic()
        with tempfile.TemporaryDirectory(prefix='putgd-tests-', ignore_cleanup_errors=True) as runtime:
            environment = without_desktop(os.environ, runtime)
            result = subprocess.run(command, cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, env=dict(environment, PYTHONDONTWRITEBYTECODE='1'))
        name = command[-1]
        results.append({'command': command[1:], 'exitCode': result.returncode,
                        'seconds': round(time.monotonic() - started, 2)})
        log.append('$ python3 ' + ' '.join(command[1:]) + '\n' + result.stdout)
        print(f"{'ok  ' if result.returncode == 0 else 'FAIL'} {name} "
              f"({results[-1]['seconds']}s)", flush=True)
    (output / (group + '-contracts.log')).write_text('\n'.join(log))
    (output / (group + '-contracts.json')).write_text(json.dumps(
        {'suites': results, 'scope': GROUPS[group]['scope']}, indent=2) + '\n')
    failures = [(result, text) for result, text in zip(results, log) if result['exitCode']]
    # The job log names each failing case and its traceback, not only the suite.
    for _, text in failures:
        print(text, file=sys.stderr, flush=True)
    for failure, _ in failures:
        print('Failed: ' + failure['command'][-1], file=sys.stderr)
    return failures[0][0]['exitCode'] if failures else 0


def run_evidence(output):
    """Replay the saved source114 live-S3 numeric evidence; not a fresh cloud run."""
    command = [sys.executable, 'docs/evidence/live-s3-memory/source114/replay.py',
               '--manifest', 'docs/evidence/live-s3-memory/source114/manifest.json', '--require-target']
    result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
    (output / 'live-s3-evidence-replay.log').write_text(result.stdout + result.stderr)
    (output / 'live-s3-evidence-replay.json').write_text(json.dumps({
        'command': command[1:], 'exitCode': result.returncode,
        'scope': 'Saved numeric evidence replay only; no fresh desktop or cloud acceptance',
        'result': json.loads(result.stdout) if result.returncode == 0 else None
    }, indent=2) + '\n')
    print(result.stdout, end='')
    print(result.stderr, end='', file=sys.stderr)
    return result.returncode


def check_inventory(group, files):
    inventory = f'tests/ci/{group}-suites.txt'
    expected = (ROOT / inventory).read_text().splitlines()
    if not files or files != expected:
        raise ValueError(f'The pinned {group} suites differ from {inventory}')


def run_pinned(group, output, pin):
    from tools.ci.harness_tree import harness, prepare

    with tempfile.TemporaryDirectory(prefix='pg-') as folder:
        if pin is None:
            pin = Path(folder) / 'pin'
            harness.checkout(pin)
        tree = Path(folder) / 'suite'
        prepare(pin, tree, contracts=True)
        if group == 'lab':
            check_inventory(group, [p for p in suites(group, tree) if p.startswith('tests/desktop/')])
            return run_group(group, output, tree)
        files = [path.relative_to(tree).as_posix() for pattern in SURFACE
                 for path in sorted(tree.glob(pattern)) if path.is_file()]
        check_inventory(group, files)
        command = [sys.executable, '-B', '-m', 'pytest', '-v', *files,
                   '--junitxml=' + str(output.resolve() / 'surface-tests.xml')]
        return subprocess.run(command, cwd=tree, env=dict(os.environ, PUTGD_MAP_HARNESS=str(pin))).returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('group', choices=(*GROUPS, 'evidence', 'surface'))
    parser.add_argument('--harness', type=Path)
    parser.add_argument('--output', type=Path, default=ROOT / 'build/contracts')
    args = parser.parse_args()
    if args.harness is not None and args.group not in ('lab', 'surface'):
        parser.error('--harness only applies to lab and surface')
    if args.group == 'surface' and args.harness is None:
        parser.error('surface requires --harness')
    args.output.mkdir(parents=True, exist_ok=True)
    if args.group in ('lab', 'surface'):
        raise SystemExit(run_pinned(args.group, args.output, args.harness.absolute() if args.harness else None))
    if args.group == 'evidence':
        raise SystemExit(run_evidence(args.output))
    raise SystemExit(run_group(args.group, args.output))


if __name__ == '__main__':
    main()
