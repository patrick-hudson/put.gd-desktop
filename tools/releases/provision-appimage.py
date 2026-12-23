#!/usr/bin/env python3
"""Provision pinned AppImage dependencies with their upstream builds (CMake, FFmpeg configure)."""
import argparse
import hashlib
import shutil
import json
import os
import re
from pathlib import Path
import subprocess


def run(*argv):
    subprocess.run(list(argv), check=True)


def checkout(item, destination, license_only=False):
    if destination.exists():
        raise ValueError('Dependency source destination must be new: ' + str(destination))
    run('git', 'init', str(destination))
    run('git', '-C', str(destination), 'remote', 'add', 'origin', item['repository'])
    run('git', '-C', str(destination), 'fetch', '--depth', '1', '--filter=blob:none', 'origin', item['commit'])
    if license_only:
        run('git', '-C', str(destination), 'sparse-checkout', 'init', '--no-cone')
        # Qt's qt_attribution.json entries name their licence files, for example
        # LICENCE.md (PCRE2), ijg-license.txt (libjpeg) and ../MIT_LICENSE.txt
        # (Qt Wayland protocols): match license/licence, copying and copyright
        # in any case.
        run('git', '-C', str(destination), 'sparse-checkout', 'set', '--no-cone',
            '/LICENSES/', '**/*[Ll][Ii][Cc][Ee][Nn][CcSs][Ee]*', '**/*[Cc][Oo][Pp][Yy][Ii][Nn][Gg]*',
            '**/*[Cc][Oo][Pp][Yy][Rr][Ii][Gg][Hh][Tt]*', '**/NOTICE*', '**/qt_attribution.json')
    run('git', '-C', str(destination), 'checkout', '--detach', 'FETCH_HEAD')
    actual = subprocess.check_output(['git', '-C', str(destination), 'rev-parse', 'HEAD'], text=True).strip()
    if actual != item['commit']:
        raise ValueError('Dependency checkout differs from locked commit')


def zxing_notices(root: Path, source: Path):
    """Retain the reader library's embedded BSD and MIT notices from its pin."""
    embedded = next(c for c in json.loads((root / 'packaging/appimage/components.json').read_text())['components'] if c['id'] == 'zxing')['embedded'][0]
    zueci = source / 'core/src/libzueci'
    version = re.search(r'/\* Version:\s*([0-9.]+)\s*\*/', (zueci / 'zueci.h').read_text())
    if version is None or version[1] != embedded['version']:
        raise ValueError('Refresh the embedded libzueci identity and notices for this ZXing release')
    copyrights = sorted({line.strip().strip('/* ').rstrip(' */')
                          for path in zueci.iterdir() if path.suffix in ('.c', '.h')
                          for line in path.read_text().splitlines()[:12] if 'Copyright' in line})
    mit = [text for text in re.findall(r'/\*.*?\*/', (zueci / 'zueci.c').read_text(), re.S)
           if 'Permission is hereby granted' in text]
    if not copyrights or len(mit) != 1:
        raise ValueError('Pinned libzueci lost its expected copyright or inline MIT notice')
    notice = ('libzueci ' + version[1] + ', embedded in ZXing-cpp\n\n' +
              '\n'.join(copyrights) + '\n\n' +
              (root / 'packaging/appimage/BSD-3-Clause.txt').read_text() +
              '\nInline UTF-8 decoder notice from zueci.c:\n' + mit[0] + '\n')
    (source / 'PUTGD-THIRD-PARTY-NOTICES.txt').write_text(notice)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qt-root', required=True, type=Path)
    parser.add_argument('--skip-build', action='store_true', help='Verify source/license checkouts after exact installed-prefix cache restore')
    args = parser.parse_args()
    root = Path.cwd()
    lock = json.loads((root / 'packaging/appimage/tools.lock.json').read_text())['buildInputs']
    prefix = root / 'build/appimage-deps'
    sources = root / 'build/dependencies/appimage'
    sources.mkdir(parents=True, exist_ok=True)
    records = []
    for key, name in (('extraCmakeModules', 'ecm'), ('qtKeychain', 'qtkeychain'), ('layerShellQt', 'layershell')):
        item = lock[key]
        source = sources / name
        checkout(item, source)
        build = root / 'build' / ('appimage-' + name)
        options = ['-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_INSTALL_PREFIX=' + str(prefix),
                   '-DCMAKE_INSTALL_LIBDIR=lib', '-DCMAKE_PREFIX_PATH=' + str(prefix) + ';' + str(args.qt_root),
                   '-DBUILD_TESTING=OFF']
        if name == 'qtkeychain':
            options += ['-DBUILD_WITH_QT6=ON', '-DBUILD_TEST_APPLICATION=OFF', '-DBUILD_TRANSLATIONS=OFF']
        if name == 'layershell':
            # libGL like Qt's own libraries, never libOpenGL, which a fresh Ubuntu lacks (#2823).
            options += ['-DKDE_INSTALL_QTPLUGINDIR=' + str(prefix / 'lib/qt6/plugins'), '-DOpenGL_GL_PREFERENCE=LEGACY']
            # Qt's private Wayland headers declare the core protocol from Qt's own
            # wayland.xml (1.24 in Qt 6.12, with wl_fixes) behind the same include
            # guard as the builder's older wayland-client-protocol.h (1.22 on
            # Ubuntu 24.04). Include Qt's copy first so its declarations win; the
            # protocol code itself is compiled into QtWaylandClient (#418).
            header = (args.qt_root / 'include/QtWaylandClient' / lock['qt'] /
                      'QtWaylandClient/private/wayland-wayland-client-protocol.h')
            if not header.is_file():
                raise ValueError('Qt Wayland client protocol header missing: ' + str(header))
            options += ['-DCMAKE_CXX_FLAGS=-include ' + str(header.resolve())]
        if not args.skip_build:
            run('cmake', '-S', str(source), '-B', str(build), '-G', 'Ninja', *options)
            run('cmake', '--build', str(build), '--parallel', '2')
            run('cmake', '--install', str(build))
        records.append({'name': name, 'commit': item['commit'], 'source': str(source)})
    # putgd-record's export libraries: the pinned upstream FFmpeg, configured
    # LGPL-only with the components packaging/appimage/media.json lists.
    item = lock['ffmpeg']
    source = sources / 'ffmpeg'
    checkout(item, source)
    configure = json.loads((root / 'packaging/appimage/media.json').read_text())['ffmpeg']['configure']
    if not args.skip_build:
        build = root / 'build/appimage-ffmpeg'
        build.mkdir(parents=True, exist_ok=False)
        subprocess.run([str(source / 'configure'), '--prefix=' + str(prefix), '--libdir=' + str(prefix / 'lib'), *configure],
                       check=True, cwd=build)
        run('make', '-C', str(build), '-j' + str(os.cpu_count() or 2))
        run('make', '-C', str(build), 'install')
    records.append({'name': 'ffmpeg', 'commit': item['commit'], 'source': str(source), 'configure': configure})
    # OCR libraries use the same sealed prefix cache as FFmpeg. sdk_cache.py
    # keys this script, the lock (including configure recipes), and toolchain.
    for name in ('leptonica', 'tesseract', 'zxing'):
        item = lock[name]
        source = sources / name
        checkout(item, source)
        if name == 'zxing':
            zxing_notices(root, source)
        options = ['-DCMAKE_BUILD_TYPE=Release', '-DBUILD_SHARED_LIBS=ON',
                   '-DCMAKE_INSTALL_PREFIX=' + str(prefix), '-DCMAKE_INSTALL_LIBDIR=lib',
                   '-DCMAKE_PREFIX_PATH=' + str(prefix), '-DCMAKE_INSTALL_RPATH=$ORIGIN',
                   *item['configure']]
        if not args.skip_build:
            build = root / 'build' / ('appimage-' + name)
            run('cmake', '-S', str(source), '-B', str(build), '-G', 'Ninja', *options)
            run('cmake', '--build', str(build), '--parallel', '2')
            run('cmake', '--install', str(build))
        records.append({'name': name, 'commit': item['commit'], 'source': str(source), 'configure': options})
    item = lock['tessdata_fast']
    source = sources / 'tessdata_fast'
    checkout(item, source)
    data = source / item['file']
    if hashlib.file_digest(data.open('rb'), 'sha256').hexdigest() != item['sha256']:
        raise ValueError('English tessdata_fast digest differs from lock')
    # #1981: the script check's data, osd and one language a script.
    for name, sha256 in item.get('scriptFiles', {}).items():
        if hashlib.file_digest((source / name).open('rb'), 'sha256').hexdigest() != sha256:
            raise ValueError('tessdata_fast ' + name + ' digest differs from lock')
    if not args.skip_build:
        destination = prefix / 'share/putgd/tessdata'
        destination.mkdir(parents=True, exist_ok=True)
        shutil.copy2(data, destination / item['file'])
        for name in item.get('scriptFiles', {}):
            shutil.copy2(source / name, destination / name)
    records.append({'name': 'tessdata_fast', **item})
    # CPU-only ONNX Runtime shared library for PaddleOCR (#2364), dlopened by putgd-ocr.
    ort_cmd = ['python3', str(root / 'tools/releases/provision-ort.py'),
               '--source', str(sources / 'onnxruntime'),
               '--build', str(root / 'build/appimage-onnxruntime'),
               '--prefix', str(prefix),
               '--jobs', str(os.cpu_count() or 2)]
    if args.skip_build:
        ort_cmd.append('--skip-build')
    run(*ort_cmd)
    ort_manifest = json.loads((prefix / 'ort-runtime-manifest.json').read_text())
    records.append({'name': 'onnxruntime', 'commit': ort_manifest['commit'], 'source': str(sources / 'onnxruntime')})
    # Keep ICU private so build tools and unrelated dependencies retain their
    # own ICU. Replace only Qt's three runtime libraries after linuxdeploy.
    item = lock['icu']
    source = sources / 'icu'
    checkout(item, source)
    patch = root / 'packaging/appimage/icu-23572.patch'
    if hashlib.sha256(patch.read_bytes()).hexdigest() != item['patchSha256']:
        raise ValueError('ICU-23572 patch differs from lock')
    run('git', '-C', str(source), 'apply', str(patch))
    if not args.skip_build:
        build = root / 'build/appimage-icu'
        build.mkdir()
        subprocess.run([str(source / 'icu4c/source/configure'), '--prefix=' + str(prefix / 'icu'),
                        *item['configure']], cwd=build, check=True)
        run('make', '-C', str(build), '-j4')
        run('make', '-C', str(build), 'install')
    records.append({'name': 'icu', **item, 'source': str(source)})
    # Licence texts only for the official Qt modules and mimalloc.
    for item in [*lock['qtLicenseSources'], lock['mimalloc']]:
        name = item['repository'].rsplit('/', 1)[1].removesuffix('.git')
        source = sources / name
        checkout(item, source, license_only=True)
        records.append({'name': name, 'commit': item['commit'], 'source': str(source), 'licenseOnly': True})
    (root / 'build/appimage-dependencies.json').write_text(json.dumps(records, indent=2) + '\n')


if __name__ == '__main__':
    main()
