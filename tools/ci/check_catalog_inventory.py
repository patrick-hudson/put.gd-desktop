#!/usr/bin/env python3
"""Qualify a private dark widget inventory. Never produces rendered or desktop evidence."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile

import check_catalog_render as full


KIND = 'synthetic-ui-inventory'
PARTS = ('main-1', 'main-2', 'main-3', 'pages', 'editor', 'review', 'about', 'widths', 'large-text')
GROUPS = tuple(tuple(group.split(',')) for group in full.SHARDS)
CHILDREN = {'widths': 'widths-captures.json', 'widths-large-text': 'widths-captures.json',
            'large-text': 'large-text-captures.json'}
SIDECARS = ('.controls.json', '.text.json')
TRAY = '00-tray-upload-status'  # writeInventory outside the captures array
MENUS = set("""
    00-tray-menu-idle 00-tray-other-captures-submenu 00-tray-edit-submenu
    00-tray-copy-submenu 00-tray-files-albums-submenu 00-tray-output-submenu
    00-tray-menu-uploading 00-tray-menu-proton-busy 84-capture-region-menu
    84b-capture-edit-menu 84c-copy-text-menu 84d-upload-clipboard-menu
    84e-album-menu 86-capture-delay-menu
""".split())  # catalogMenuRows writes controls only
# These writers currently append dimensions without calling writeInventory.
PIXELS_ONLY = set("""
    50b-history-failure-compact 50c-history-failure-compact-inspector history-remote-groups
    49-history-delete-details 57-history-management-menu 68-history-expanded-preview
    settings-uploader-import-dialog history-edit-sources-no-output main-mixed-outputs
    57-output-summary-full-text 58-diagnostics-package 28b-editor-save-path-popup
    29a-editor-saving 30n-editor-quick-redact-menu-list-off 30o-editor-quick-redact-menu
    69-history-qr-code 26l-editor-dark-content settings-proton-signed-out
    settings-proton-browser-retry settings-config-editor-failure
    large-text/70e-sensitive-prompt-large-text large-text/page-composer-large-text
""".split()) | {f'large-text/page-composer-items-{n}{suffix}-large-text'
                for n in (1, 6, 20) for suffix in ('', '-narrow')}
# The other outputs of the pinned writer may be present during merge. Never deliver them.
AUX = set("""
    tray-native-layout.txt command-band-measurements.json
    widths/responsive-measurements.json widths-large-text/responsive-measurements.json
    large-text/command-band-measurements-large-text.json
    30-review.json 31-review-edit.json 31a-review-placing.json 31b-review-blur-selected.json
    31c-review-annotation.json 32-review-compact.json 33-review-light.json
    43-review-upload-limit.json 43a-review-upload-limit-light.json
    43b-review-upload-limit-none.json 43c-review-upload-limit-none-light.json
""".split())
IMAGE = re.compile(r'(?:(?:widths|widths-large-text|large-text)/)?[a-zA-Z0-9][a-zA-Z0-9_-]*\.png')
LIMIT = 16 * 1024 * 1024


class Invalid(Exception):
    """Only fixed diagnostics and counts. Never include input strings or renderer output."""


def require(ok, reason='missing or invalid metadata'):
    if not ok:
        raise Invalid(reason)


def unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs), 'duplicate JSON key')
    return result


def reject_number(_):
    raise Invalid('invalid JSON number')


def read(path):
    try:
        return json.loads(path.read_bytes().decode('utf-8'), object_pairs_hook=unique,
                          parse_constant=reject_number)
    except (UnicodeError, ValueError, RecursionError):
        raise Invalid('invalid JSON') from None


def same(left, right):
    # Python compares True == 1 and 1 == 1.0.
    return json.dumps(left, sort_keys=True, allow_nan=False) == json.dumps(right, sort_keys=True, allow_nan=False)


def scan(root, rendered=False):
    """Bound the trusted pod's quiescent tree before letting the full checker open paths."""
    require(root.absolute() == root.resolve(strict=True) and root.is_dir(), 'unsafe directory')
    files = set()
    total = 0

    def visit(folder):
        nonlocal total
        for path in folder.iterdir():
            name = path.relative_to(root).as_posix()
            info = path.lstat()
            if stat.S_ISDIR(info.st_mode):
                require(name in CHILDREN, 'unexpected directory')
                visit(path)
                continue
            require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, 'unsafe file')
            png = bool(IMAGE.fullmatch(name))
            require(not png or rendered, 'mixed rendered and inventory files')
            require(0 < info.st_size <= (64 * 1024 * 1024 if png else LIMIT), 'invalid file size')
            total += info.st_size
            require(len(files) < 10000 and total <= 2 ** 31, 'catalog too large')
            require(png or name == 'manifest.json' or name in AUX or name.endswith(SIDECARS)
                    or (rendered and name == full.REPORT)
                    or name in {f'{d}/{f}' for d, f in CHILDREN.items()}, 'unexpected file')
            files.add(name)

    visit(root)
    require('manifest.json' in files, 'missing manifest')
    return files


def check_build(build, revision):
    require(build['dirty'] is False and build['sourceProvenance'] in ('git', 'supplied'))
    require(type(build['schemaVersion']) is int and build['schemaVersion'] == 1)
    require(build['gitCommit'] == revision and all(re.fullmatch('[0-9a-f]{40}', value)
            and value != '0' * 40 for value in (revision, build['gitTree'])), 'wrong source revision')
    require(type(build['commitCount']) is int and build['commitCount'] > 0)
    require(all(isinstance(build[key], str) and build[key].strip()
                for key in ('version', 'packageVersion', 'baseVersion')))


def check_controls(root, stem, capture):
    controls = read(root / (stem + SIDECARS[0]))
    require(isinstance(controls['class'], str) and controls['class'])
    for key in ('width', 'height'):
        require(type(controls[key]) is int and controls[key] > 0)
        require(capture is None or controls[key] == capture[key], 'control dimensions differ')
    require(isinstance(controls['controls'], list) and isinstance(controls['keys'], list))
    for row in controls['controls']:
        require(all(isinstance(row[k], str) for k in ('class', 'name', 'text', 'kind')))
        require(row['kind'] and row['class'] and type(row['enabled']) is bool)
        require(isinstance(row['rect'], list) and len(row['rect']) == 4
                and all(type(n) is int for n in row['rect']))
        if 'sensitive' in row:
            require(row['sensitive'] is True and row['kind'] in ('field', 'text-area'))
        if row['kind'] == 'field':
            require(type(row['readOnly']) is bool and type(row['echo']) is int and row['echo'] in range(4))
            require(row['echo'] == 0 or row.get('sensitive') is True, 'missing sensitivity flag')
        else:
            require('echo' not in row)
        if row['kind'] == 'menu-item':
            require(type(row['submenu']) is bool)
    for row in controls['keys']:
        require(isinstance(row['keys'], list) and row['keys'] and all(isinstance(k, str) for k in row['keys']))
        require(type(row['enabled']) is bool and type(row['context']) is int
                and isinstance(row['name'], str) and isinstance(row['text'], str))
    if stem in MENUS:
        require(controls['class'] == 'QMenu' and controls['controls'])
        return
    texts = read(root / (stem + SIDECARS[1]))
    require(texts['class'] == controls['class'] and isinstance(texts['widgets'], list))
    for row in texts['widgets']:
        require(isinstance(row['path'], str) and isinstance(row['class'], str)
                and type(row['visible']) is bool and len(row) > 3)


def exact_files(expected, actual):
    missing, extra = len(expected - actual), len(actual - expected)
    require(not (missing or extra), f'inventory files missing={missing} extra={extra}')


def reference(root, revision):
    files = scan(root, rendered=True)
    manifest = read(root / 'manifest.json')
    captures = manifest['captures']
    ids = [c['file'] for c in captures]
    images = manifest['images']
    require(isinstance(images, list) and isinstance(captures, list))
    require(all(IMAGE.fullmatch(name) for name in ids + images), 'unsafe capture ID')
    require(not full.render_problem(root), 'full render validator failed')
    require(len(set(ids)) == len(ids) and len(set(images)) == len(images), 'duplicate capture or image')
    require(set(images) == {f for f in files if f.endswith('.png') and '/' not in f})
    require(TRAY + '.png' in images and TRAY + '.png' not in ids)
    require({'01-history-list.png', '05-settings-advanced.png', 'settings-b2-stepper-1060.png',
             'history-pages.png', '20-editor-redact.png', '46a-capture-countdown.png', 'about.png'} <= set(ids),
            'missing required capture IDs')
    require('sequence' not in manifest and 'inventoryShardSha256' not in manifest
            and same(manifest['scope'], full.FULL_SCOPE))
    require(manifest['desktopAcceptance'] is False and manifest['skippedCaptures'] == [])
    require(manifest['credentialFixture'] == 'synthetic session only')
    require(all(type(manifest[k]) is int and manifest[k] == 0 for k in ('sourceReads', 'networkActions')))
    require(re.fullmatch(r'6\.\d+\.\d+', manifest['qtVersion']))
    check_build(manifest['build'], revision)
    require(full.REPORT in files, 'missing full render report')
    report = read(root / full.REPORT)
    require(report['ok'] is True and report['scheme'] == 'dark' and report['textScale'] is None
            and report['clock'] == full.CLOCK + ' UTC' and report['qtVersion'] == manifest['qtVersion']
            and 'parts' not in report, 'wrong full render settings')

    # Parent manifests drop child controls. Restore declarations from the original
    # child ledgers, requiring the same files, dimensions and order in both places.
    declared = {TRAY: None}
    indexes = set()

    def declare(capture, prefix=''):
        name = capture['file']
        require(IMAGE.fullmatch(name) and '/' not in name and not {'index', 'part'} & capture.keys())
        require(all(type(capture[k]) is int and capture[k] > 0 for k in ('width', 'height')))
        stem = name[:-4]
        require(('controls' in capture) == (prefix + stem not in PIXELS_ONLY), 'wrong controls declaration')
        if 'controls' in capture:
            require(capture['controls'] == stem + SIDECARS[0])
            declared[prefix + stem] = capture

    for capture in captures:
        if '/' not in capture['file']:
            declare(capture)
    for folder, ledger in CHILDREN.items():
        index = folder + '/' + ledger
        require(index in files, 'missing nested capture ledger')
        indexes.add(index)
        child = read(root / index)
        require(isinstance(child, list) and child)
        projected = []
        for entry in child:
            declare(entry, folder + '/')
            projected.append({**{k: v for k, v in entry.items() if k != 'controls'},
                              'file': folder + '/' + entry['file']})
        require(same(projected, [c for c in captures if c['file'].startswith(folder + '/')]),
                'nested capture IDs or metadata differ')
        require(any(stem.startswith(folder + '/') for stem in declared), 'empty nested inventory')
    expected = {stem + suffix for stem in declared for suffix in SIDECARS
                if suffix != '.text.json' or stem not in MENUS}
    exact_files(expected, {f for f in files if f.endswith(SIDECARS)})
    for stem, capture in declared.items():
        check_controls(root, stem, capture)
    # Exact bytes bind every key and row, including hidden strings, echo mode
    # and property-only sensitivity. Never print any payload, path or digest.
    hashes = {name: sha256((root / name).read_bytes()).digest() for name in expected | indexes}
    return dict(manifest, kind=KIND, images=[]), hashes


def check_shards(dirs, expected, hashes):
    require(len(dirs) == len(GROUPS) == 6, 'incomplete shard set')
    by_id = {c['file']: c for c in expected['captures']}
    sequences, kept = {}, set()
    for folder, parts in zip(dirs, GROUPS):
        files = scan(folder)
        manifest = read(folder / 'manifest.json')
        # The companion native merger verifies the digest over Qt's compact
        # serialization and all files, then removes it before merging.
        require(re.fullmatch('[a-f0-9]{64}', manifest.pop('inventoryShardSha256', '')),
                'missing or malformed inventory shard digest')
        sequence, captures = manifest.pop('sequence'), manifest.pop('captures')
        header = dict(expected, scope=dict(full.FULL_SCOPE, parts=list(parts)))
        del header['captures']
        require(same(manifest, header), 'wrong shard metadata or build')
        main = parts[0].startswith('main-')
        require(set(sequence) == set(PARTS[:3] if main else parts), 'wrong part coverage')
        for part, ids in sequence.items():
            require(isinstance(ids, list) and ids and all(name in by_id for name in ids))
            require(sequences.setdefault(part, ids) == ids, 'shard sequences disagree')
        require(isinstance(captures, list) and captures, 'empty shard')
        stems = {TRAY} if 'main-1' in parts else set()
        for capture in captures:
            part, index = capture.pop('part'), capture.pop('index')
            name = capture['file']
            # Main states showing the fixed data path can move to main-1.
            require(part in parts or (part in PARTS[:3] and parts == ('main-1',)), 'foreign capture')
            require(type(index) is int and 0 <= index < len(sequence[part]) and sequence[part][index] == name)
            require(name not in kept and same(capture, by_id[name]), 'duplicate or changed capture')
            kept.add(name)
            stems.add(name[:-4])
        owned = {f for f in hashes if f.endswith(SIDECARS) and f.split('.')[0] in stems}
        for child, ledger in CHILDREN.items():
            if ('widths' if child.startswith('widths') else 'large-text') in parts:
                owned.add(child + '/' + ledger)
        exact_files(owned, files - AUX - {'manifest.json'})
    require(kept == set(by_id) and [name for p in PARTS for name in sequences[p]] == list(by_id),
            'missing or reordered capture IDs')


def qualify(folder, expected, hashes):
    files = scan(folder)
    manifest = read(folder / 'manifest.json')
    require([row['file'] for row in manifest['captures']] == [row['file'] for row in expected['captures']],
            'missing or reordered capture IDs')
    require(same(manifest, expected), 'merged capture metadata or build differs')
    exact_files(set(hashes), files - AUX - {'manifest.json'})
    changed = sum(sha256((folder / name).read_bytes()).digest() != digest for name, digest in hashes.items())
    require(not changed, f'inventory data drift in {changed} files')


def environment():
    # full.render strips every PUTGD_CATALOG_* variable. Apply the opt-in
    # after the same filtering and pass this copy to the native merge too.
    env = {k: v for k, v in os.environ.items() if k not in full.UNSET and not k.startswith('PUTGD_CATALOG_')}
    env.pop('PUTGD_TEXT_SCALE', None)
    env.update(QT_QPA_PLATFORM='offscreen', TZ='UTC', LC_ALL='C.UTF-8', LANG='C.UTF-8',
               PUTGD_CATALOG_THEME='dark', PUTGD_CATALOG_INVENTORY_ONLY='1')
    return env


def invoke(command, env):
    result = subprocess.run(command, env=env, stdin=subprocess.DEVNULL,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    require(result.returncode == 0, 'native inventory command failed')


def render(binary, folder, parts):
    library = full.faketime_library()
    require(library, 'libfaketime unavailable')
    folder.mkdir(mode=0o700)
    data, lock = full.data_folder('dark', None, parts)
    try:
        with tempfile.TemporaryDirectory(prefix='pginv-') as runtime:
            env = environment()
            env.update(XDG_RUNTIME_DIR=runtime, PUTGD_CATALOG_DATA_DIR=str(data),
                       PUTGD_CATALOG_PARTS=','.join(parts), LD_PRELOAD=library,
                       FAKETIME=full.CLOCK, FAKETIME_DONT_FAKE_MONOTONIC='1')
            invoke([binary, folder], env)
    finally:
        with lock:
            shutil.rmtree(data)


def run(binary, output, source, revision):
    parent = output.parent
    require(parent.absolute() == parent.resolve(strict=True) and parent.stat().st_uid == os.getuid()
            and not parent.stat().st_mode & 0o077 and not os.path.lexists(output),
            'need a fresh output under a private owned directory')
    require(source.resolve() not in (output.absolute(), *output.absolute().parents), 'overlapping output')
    expected, hashes = reference(source, revision)
    with tempfile.TemporaryDirectory(dir=parent, prefix='inv-') as tmp:
        work = Path(tmp)
        dirs = [work / str(i) for i in range(len(GROUPS))]
        with ThreadPoolExecutor(max_workers=len(GROUPS)) as pool:
            jobs = [pool.submit(render, binary, folder, parts) for folder, parts in zip(dirs, GROUPS)]
            for job in jobs:
                job.result()
        check_shards(dirs, expected, hashes)
        merged = work / 'merged'
        merged.mkdir(mode=0o700)
        invoke([binary, '--merge', merged, *dirs], environment())
        qualify(merged, expected, hashes)
        # Publish only the qualified private inventory, without any render
        # report, layout, measurements or review diagnostics.
        ready = work / 'ready'
        ready.mkdir(mode=0o700)
        for name in ['manifest.json', *hashes]:
            destination = ready / name
            destination.parent.mkdir(mode=0o700, exist_ok=True)
            (merged / name).rename(destination)
        ready.rename(output)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--catalog', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--qualify-against', required=True, type=Path, metavar='FULL_DARK_DIRECTORY')
    parser.add_argument('--revision', required=True, help='expected full Git commit ID')
    args = parser.parse_args(argv)
    previous = os.umask(0o077)
    try:
        run(args.catalog.resolve(strict=True), args.output, args.qualify_against, args.revision)
    except Invalid as problem:
        print('Private UI inventory rejected:', problem, file=sys.stderr)
        return 1
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError, RecursionError, SystemExit):
        print('Private UI inventory rejected (invalid input or execution failure)', file=sys.stderr)
        return 1
    finally:
        os.umask(previous)
    print('Private UI inventory matched. No rendered or desktop evidence produced.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
