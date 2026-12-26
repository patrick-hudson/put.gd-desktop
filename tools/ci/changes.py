#!/usr/bin/env python3
"""Select CI jobs from a pull request's changed paths.

The contracts job always runs. `build` selects the Linux test matrix; `packages` selects the native/AppImage package builds;
`sanitizers` selects the clang ASan/UBSan core contract job; `pipewire` selects
the AppImage pipewiresrc check against a PipeWire 1.6 daemon.
Any path not explicitly known to be build-neutral selects `build`, so a new
directory is tested by default. Push, schedule, dispatch and called runs
select everything unless a nightly explicitly reuses successful source CI for the exact commit.
A manual run with --sanitizers-only (ci.yml's full_sanitizers input) selects only
`sanitizers`, the contracts job aside.
"""
import argparse
import json
import os
from pathlib import PurePosixPath
import subprocess

# Prose read by people and agents only. Packaged or exported docs are listed in
# PACKAGING_FILES below because they reach the curated source archive.
DOCUMENTATION_PREFIXES = ('docs/',)
DOCUMENTATION_FILES = frozenset({'README.md', 'AGENTS.md', 'CLAUDE.md', 'CHANGELOG.md'})

# Python and lab inputs that no compiled target, CTest registration or package
# reads. Contracts always check the map pin and the desktop-specific suites.
# Keep the pin reader here. The staging code under tools/ci/ retains full CI.
CONTRACT_PREFIXES = ('tools/lab/', 'tools/maintenance/', 'tools/mcp/', 'tools/git-hooks/',
                     'tests/ci/', 'tests/releases/', 'tests/maintenance/')
CONTRACT_SUFFIXES = {'tests/desktop': ('.py', '.yaml'), 'tests/performance': ('.py',)}
# Dependency-bot settings and the contracts job's secret-scan allowlist.
CONTRACT_FILES = frozenset({'.github/renovate.json', '.github/dependabot.yml', '.gitleaks.toml'})

# Inputs to the package builders, the curated source archive or CI itself.
# The file-manager plugins are checked only in the package builds (#1105).
PACKAGING_PREFIXES = ('packaging/', 'tools/releases/', 'tools/proton/', 'tools/ci/',
                      'cmake/', 'integrations/', '.github/workflows/', '.github/actions/', 'src/filemanager/')
PACKAGING_FILES = frozenset({'CMakeLists.txt', 'CMakePresets.json', 'LICENSE',
                             'THIRD_PARTY_NOTICES.md', '.gitignore',
                             'tools/verify_dependencies.py',
                             'docs/release/build.md', 'docs/user/proton-drive.md'})


# The core and application libraries, their C++ tests and the build definitions
# that compile them. The clang ASan/UBSan job runs only for these.
SANITIZER_PREFIXES = ('src/core/', 'src/app/', 'src/ipc/', 'tests/unit/', 'tests/integration/',
                      'tests/fixtures/', 'tests/fuzz/', 'tests/sanitizer/', 'cmake/', 'tools/ci/',
                      '.github/actions/sanitizers/')
SANITIZER_FILES = frozenset({'CMakeLists.txt', 'CMakePresets.json', '.github/workflows/ci.yml'})

# The pipewire job links the AppImage's pipewiresrc, with the recorder's
# properties from src/record, to compositor-like screen casts (#144). Any
# packaging change selects it too, with that run's own AppImage. Its scripts
# are read by that job alone, so they don't select `build`.
PIPEWIRE_CHECK_PREFIXES = ('tests/native/pipewire/',)
PIPEWIRE_PREFIXES = PIPEWIRE_CHECK_PREFIXES + ('src/record/',)


def _documentation(path):
    return path in DOCUMENTATION_FILES or path.startswith(DOCUMENTATION_PREFIXES)


def _contract_only(path):
    # Keep the NixOS builder and installer on the full Nix build path.
    if path.startswith('tools/lab/nixos66/') and path.endswith('.nix'):
        return False
    if path in CONTRACT_FILES or path.startswith(CONTRACT_PREFIXES):
        return True
    parent = str(PurePosixPath(path).parent)
    return path.endswith(CONTRACT_SUFFIXES.get(parent, ()))


# Only these known build inputs can select packages without changing the
# AppImage component recipes. Unclassified paths keep exact source collection.
def _source_neutral(path):
    if path in ('cmake/Recording.cmake', 'cmake/TestsScroll.cmake', 'tools/ci/stress_weekly.py'):
        return True
    if path.startswith(('src/', 'tests/')):
        return path.endswith(('.cpp', '.h', '.hpp', '.toml', '.py'))
    return not _packaging(path) and (_documentation(path) or _contract_only(path))


def _packaging(path):
    return path in PACKAGING_FILES or path.startswith(PACKAGING_PREFIXES)


def _sanitized(path):
    if path in SANITIZER_FILES:
        return True
    # Python suites under tests/unit run in the contracts job, not CTest.
    return path.startswith(SANITIZER_PREFIXES) and not (path.startswith('tests/') and path.endswith('.py'))


def nix_eval_only(paths):
    """Only known ordinary source and test edits can defer compilation to push CI."""
    if not paths:
        return False
    for path in paths:
        # The flake sets BUILD_TESTING=OFF and only smoke-tests the installed package.
        if path == 'cmake/TestsScroll.cmake':
            continue
        if _packaging(path):
            return False
        if _documentation(path) or _contract_only(path) or path.startswith('tests/'):
            continue
        if path.startswith('src/') and path.endswith(('.cpp', '.h', '.hpp', '.toml')):
            continue
        return False
    return True


def select(paths):
    # Full runs (or callers without a known diff base) retain complete coverage.
    if paths is None:
        return {'build': True, 'packages': True, 'sanitizers': True,
                'pipewire': True, 'paths': None}
    paths = sorted(set(paths))
    packages = any(_packaging(path) for path in paths)
    build = packages or any(not _documentation(path) and not _contract_only(path)
                            and not path.startswith(PIPEWIRE_CHECK_PREFIXES) for path in paths)
    sanitizers = any(_sanitized(path) for path in paths)
    pipewire = packages or any(path.startswith(PIPEWIRE_PREFIXES) for path in paths)
    return {'build': build, 'packages': packages, 'sanitizers': sanitizers, 'pipewire': pipewire,
            'paths': paths}


def select_pr(paths, target):
    if target != 'nightly' or paths is None:
        return select(paths)
    # Keep the full diff for reporting. The stress driver only needs contracts.
    # TestsScroll is included by the root build, but defines only test targets.
    paths = sorted(set(paths))
    result = select([p for p in paths if p not in ('tools/ci/stress_weekly.py', 'cmake/TestsScroll.cmake')])
    result['paths'] = paths
    if 'cmake/TestsScroll.cmake' in paths:
        result.update(build=True, sanitizers=True)
    result['defer_sources'] = result['packages'] and all(_source_neutral(path) for path in paths)
    return result


def changed_paths(root, base, head):
    output = subprocess.check_output(['git', '-C', str(root), 'diff', '--name-only', '--no-renames',
                                      base, head], text=True)
    return [line for line in output.splitlines() if line]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', default='.')
    parser.add_argument('--event', default=os.environ.get('GITHUB_EVENT_NAME', ''))
    parser.add_argument('--base', default='HEAD^1', help='Pull request base (the merge commit\'s first parent)')
    parser.add_argument('--head', default='HEAD')
    parser.add_argument('--reuse-source-ci', action='store_true')
    parser.add_argument('--sanitizers-only', action='store_true',
                        help='a manual run of every test under ASan/UBSan: select nothing else')
    args = parser.parse_args()
    if args.event == 'pull_request':
        result = select_pr(changed_paths(args.root, args.base, args.head), os.environ.get('GITHUB_BASE_REF'))
    else:
        result = select(None)
    if args.reuse_source_ci and args.event != 'pull_request':
        from reuse_ci import reuse
        if reuse(args.root):
            result.update(build=False, sanitizers=False)
    if args.sanitizers_only:
        result.update(build=False, packages=False, sanitizers=True, pipewire=False)
    result['event'] = args.event
    if os.environ.get('GITHUB_OUTPUT'):
        with open(os.environ['GITHUB_OUTPUT'], 'a') as stream:
            if result.get('defer_sources'):
                stream.write('defer_sources=true\n')
            stream.write(f"build={str(result['build']).lower()}\n")
            stream.write(f"packages={str(result['packages']).lower()}\n")
            stream.write(f"sanitizers={str(result['sanitizers']).lower()}\n")
            stream.write(f"pipewire={str(result['pipewire']).lower()}\n")
            if args.event == 'pull_request':
                stream.write(f"nix_eval_only={str(nix_eval_only(result['paths'])).lower()}\n")
    if os.environ.get('GITHUB_STEP_SUMMARY'):
        with open(os.environ['GITHUB_STEP_SUMMARY'], 'a') as stream:
            stream.write('| Job group | Selected |\n| --- | --- |\n| contracts | yes |\n')
            stream.write(f"| linux | {'yes' if result['build'] else 'no'} |\n")
            stream.write(f"| packages | {'yes' if result['packages'] else 'no'} |\n")
            stream.write(f"| sanitizers | {'yes' if result['sanitizers'] else 'no'} |\n")
            stream.write(f"| pipewire | {'yes' if result['pipewire'] else 'no'} |\n")
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
