#!/usr/bin/env python3
"""Repeatable additive Boat snapshot preparation. Run heavy subcommands on Boat only."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import time
import tempfile
import xml.etree.ElementTree as ET

OLD_NAMES = frozenset(('putgd-build-base', 'putgd-lab-cinnamon',
                       'putgd-lab-ubuntu-gnome', 'putgd-lab-ubuntu-gnome-v2',
                       'putgd-lab-aurora'))
PROBE_PACKAGES = ('python3', 'python3-pyatspi', 'python3-dbus', 'python3-pyqt6',
                  'dbus-bin', 'libglib2.0-bin', 'libx11-6', 'xdotool', 'x11-utils',
                  'x11-xserver-utils', 'xclip', 'wl-clipboard', 'tesseract-ocr')
PROBE_TOOLS = ('dbus-monitor', 'gdbus', 'xdotool', 'xprop', 'xwininfo', 'xrandr',
               'xclip', 'wl-paste', 'wl-copy', 'tesseract')
PROBE_CONTRACT = {
    'commit': '4b5e185ff9df2ae7dd578ae535da1202c58deb68',
    'path': 'tools/lab/surface_driver/profiles/provision-probes.sh',
    'sha256': 'bbbc802c14512ae80d34791e4632ffe557b34bfdc5edb273aaf7ffdb2e6c2816',
    'additionalPackages': ['tesseract-ocr'],
}


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def sha(value, size=40):
    if not re.fullmatch('[0-9a-f]{' + str(size) + '}', value):
        raise argparse.ArgumentTypeError(f'expected {size} lowercase hexadecimal characters')
    return value


def snapshot_name(value):
    if value in OLD_NAMES or not re.fullmatch(r'putgd-[a-z0-9]+(?:-[a-z0-9]+)*-v(?:[2-9]|[1-9][0-9]+)', value):
        raise argparse.ArgumentTypeError('use a NEW versioned putgd snapshot name')
    return value



def package_metadata(name, target=None):
    role = re.sub(r'-v[0-9]+$', '', name)
    supported = {'putgd-build-base': 'ubuntu24.04', 'putgd-lab-cinnamon': 'ubuntu24.04',
                 'putgd-lab-ubuntu-gnome': 'ubuntu26.04'}
    expected = supported.get(role)
    if expected is None or (target is not None and target != expected):
        raise ValueError('package target does not match the snapshot profile')
    return {'packageTarget': expected, 'hostPackageTarget': 'ubuntu24.04',
            'packageBuild': {'method': 'candidate-native-target', 'artifact': expected,
                'command': f'python3 tools/lab/boat/candidate.py COMMIT --artifact {expected} --output NEW_PRIVATE_OUTPUT',
                'environment': 'the target distro container from the exact commit package.yml'}}


def deb_identity(path):
    """Read packaged identity without executing a foreign-distro binary."""
    path = Path(path).resolve()
    with tempfile.TemporaryDirectory(prefix='pgdeb-') as temporary:
        run(['dpkg-deb', '-x', path, temporary])
        root = Path(temporary) / 'usr/share/putgd'
        identity = json.loads((root / 'build-info.json').read_text())
    audit_path = path.parent / 'native-audit.json'
    audit = json.loads(audit_path.read_text())
    package_hash = digest(path)
    if audit.get('package', {}).get('sha256') != package_hash or audit.get('manifest') != identity:
        raise ValueError('native audit does not match the DEB bytes and packaged build identity')
    return {'filename': path.name, 'path': str(path), 'sha256': package_hash,
            'packageTarget': audit['updateCheck']['packageTarget'], 'nativeAuditSha256': digest(audit_path),
            'version': run(['dpkg-deb', '-f', path, 'Version']).strip(),
            'depends': run(['dpkg-deb', '-f', path, 'Depends']).strip(), 'buildInfo': identity}


def validate_package(package, target, commit):
    if (package.get('packageTarget') != target or package['buildInfo'].get('gitCommit') != commit
            or package['buildInfo'].get('dirty') is not False):
        raise ValueError('package must match the guest target and expected clean nightly commit')


def jobs(value):
    number = int(value)
    if not 1 <= number <= 8:
        raise argparse.ArgumentTypeError('jobs must be between 1 and 8')
    return number


def run(argv, *, cwd=None, timeout=1800):
    result = subprocess.run([str(x) for x in argv], cwd=cwd, text=True,
                            capture_output=True, timeout=timeout)
    if result.returncode:
        raise RuntimeError(f'{Path(str(argv[0])).name} exited {result.returncode}: {result.stdout[-4000:]}{result.stderr[-4000:]}')
    return result.stdout


def exclusive_json(path, value):
    with Path(path).open('x') as stream:
        json.dump(value, stream, indent=2, sort_keys=True)
        stream.write('\n')


def ci_packages(checkout):
    """Fail closed if CI no longer has the single supported Ubuntu dependency line."""
    provision = checkout / 'tools/ci/images/provision.sh'
    if provision.is_file():
        # The linux jobs' CI image: the shared test list plus the linux profiles' first additions.
        text = provision.read_text()
        base = re.search(r'^test_packages=\(([^)]*)\)', text, re.M)
        linux = re.search(r'^    packages=\("\$\{test_packages\[@\]\}" ([^)]*)\)', text, re.M)
        if not base or not linux:
            raise ValueError('CI dependency recipe changed; review before provisioning')
        packages = shlex.split(base[1] + ' ' + linux[1], comments=True)
        if not packages or any(not re.fullmatch('[a-z0-9+.-]+', p) for p in packages):
            raise ValueError('unsupported CI package expression')
        return packages
    workflow = (checkout / '.github/workflows/ci.yml').read_text()
    # The base list for both Ubuntu versions: packages=(...) since the install moved into
    # putgd_apt_install, an apt-get install line in older commits.
    lines = [line.strip() for line in workflow.splitlines() if 'build-essential ccache git' in line
             and ('apt-get install -y' in line or line.strip().startswith('packages=('))]
    if len(lines) != 1:
        raise ValueError('CI dependency recipe changed; review before provisioning')
    if lines[0].startswith('packages=('):
        if not lines[0].endswith(')'):
            raise ValueError('unsupported CI package expression')
        packages = shlex.split(lines[0][len('packages=('):-1])
    else:
        packages = shlex.split(lines[0].split('"${apt[@]}" ', 1)[1])
    if not packages or any(not re.fullmatch('[a-z0-9+.-]+', p) for p in packages):
        raise ValueError('unsupported CI package expression')
    return packages


def host_script(checkout, commit, count, prepare):
    q = shlex.quote
    packages = ci_packages(checkout)
    script = '#!/bin/bash\nset -euo pipefail\nexport PATH=/usr/bin:/bin:$PATH LANG=C.UTF-8 LC_ALL=C.UTF-8\n'
    script += 'cd ' + q(str(checkout.resolve())) + '\n'
    script += 'test "$(git rev-parse HEAD)" = ' + q(commit) + '\ntest -z "$(git status --porcelain --untracked-files=no)"\n'
    script += 'uptime\ndf -h .\ndf -i .\n'
    capacity_code = "import os,json; s=os.statvfs(" + repr(str(checkout.resolve())) + "); print(json.dumps(dict(availableBytes=s.f_bavail*s.f_frsize,availableInodes=s.f_favail))); assert s.f_bavail*s.f_frsize >= 14*1024**3 and s.f_favail > 1024"
    script += "python3 -c " + q(capacity_code) + "\n"
    if prepare:
        script += 'sudo -n apt-get update\nsudo -n env DEBIAN_FRONTEND=noninteractive NEEDRESTART_MODE=l apt-get install -y --allow-downgrades ' + shlex.join([*(p + '/noble' if p in ('nodejs', 'npm') else p for p in packages), 'zstd', 'qemu-system-x86', 'acl', 'x11vnc', 'tesseract-ocr']) + '\n'
        script += 'id -u putgd-ci >/dev/null 2>&1 || sudo -n useradd --create-home --shell /bin/bash putgd-ci\n'
        sdk = (checkout / 'tools/ci/provision-linux-sdk.sh').read_text()
        if sdk.count('bash tools/ci/sdk-source.sh\n') != 1:
            raise ValueError('CI SDK provisioning recipe changed')
        sdk = sdk.replace('bash tools/ci/sdk-source.sh\n', 'if test -d build/dependencies/aws-sdk-cpp; then\n  python3 tools/verify_dependencies.py build/dependencies/aws-sdk-cpp\nelse\n  bash tools/ci/sdk-source.sh\nfi\n')
        script += f'export PUTGD_SDK_JOBS={count}\n# CI tools/ci/provision-linux-sdk.sh with verified warm-source reuse:\n' + sdk + '\npython3 tools/proton/provision_runtime.py\n'
    script += "dpkg-query -W -f='${binary:Package}=${Version}\\n' " + shlex.join(packages) + '\n'
    script += 'cmake --preset dev -DPUTGD_BUNDLE_PROTON=ON -DPUTGD_TEST_TIMEOUT_SCALE=3 -DPUTGD_AWS_SOURCE_DIR="$PWD/build/sdk/share/putgd-ci/aws-sdk-source-licenses" -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache\n'
    script += f'nice -n 10 cmake --build --preset dev --parallel {count}\n'
    script += 'build/dev/putgd-cli --version-json\n'
    # Grant the unprivileged CI user traversal, without opening private homes globally.
    ancestors = [p for p in checkout.resolve().parents if str(p).startswith('/home/user')]
    if ancestors:
        script += 'sudo -n setfacl -m u:putgd-ci:--x ' + shlex.join(str(p) for p in ancestors) + '\n'
    script += 'scratch_base=${PUTGD_CI_TMPDIR:-/dev/shm}\n'
    script += 'test "$(stat -f -c %T:%t "$scratch_base")" = tmpfs:1021994\n'
    script += 'df -h "$scratch_base"\n'
    script += 'test_tmp=$(mktemp -d "$scratch_base/p.XXXXXX")\n'
    script += 'sudo -n python3 tools/ci/ctest_preflight.py --build build/dev --tmp "$test_tmp" --user putgd-ci\n'
    script += 'sudo -n chown -R putgd-ci:putgd-ci build/dev "$test_tmp"\n'
    script += 'sudo -n install -d -m 700 -o putgd-ci -g putgd-ci "$test_tmp"/{config,data,state,cache,runtime}\n'
    script += "trap 'sudo -n chown -R user:user build/dev' EXIT\n"
    script += "ctest_status=0\n"
    script += "sudo -n runuser -u putgd-ci -- env -u DISPLAY -u XAUTHORITY -u WAYLAND_DISPLAY PUTGD_TEST_TIME_SCALE=3 LANG=C.UTF-8 LC_ALL=C.UTF-8 TMPDIR=\"$test_tmp\" XDG_CONFIG_HOME=\"$test_tmp/config\" XDG_DATA_HOME=\"$test_tmp/data\" XDG_STATE_HOME=\"$test_tmp/state\" XDG_CACHE_HOME=\"$test_tmp/cache\" XDG_RUNTIME_DIR=\"$test_tmp/runtime\" ctest --preset dev --parallel 12 --resource-spec-file \"$PWD/tools/ci/ctest-resources.json\" --output-junit \"$PWD/build/dev/snapshot-tests.xml\" || ctest_status=$?\n"
    script += 'sudo -n chown -R user:user build/dev\n'
    script += 'python3 ' + q(str(Path(__file__).resolve())) + ' ctest-result --checkout "$PWD" --exit-code "$ctest_status"\n'
    return script



def record_ctest(checkout, code):
    build = checkout.resolve() / 'build/dev'
    cases = list(ET.parse(build / 'snapshot-tests.xml').iter('testcase'))
    expected = {test['name'] for test in json.loads((build / 'registered-tests.json').read_text())['tests']}
    names = {case.attrib['name'] for case in cases}
    failed = [case.attrib['name'] for case in cases if case.find('failure') is not None
              or case.find('error') is not None or case.find('skipped') is not None
              or case.attrib.get('status') in ('fail', 'notrun')]
    ok = code == 0 and bool(expected) and names == expected and len(cases) == len(expected) and not failed
    summary = {'tests': len(cases), 'failedFirst': failed, 'failed': failed, 'retried': [],
               'passedOnRetry': [], 'blocking': failed, 'unexplainedCtestFailure': code != 0 and not failed,
               'ok': ok}
    (build / 'snapshot-flakes.json').write_text(json.dumps({
        'schemaVersion': 1, 'source': {'kind': 'boat-direct-ctest', 'commit': run(['git', 'rev-parse', 'HEAD'], cwd=checkout).strip()},
        'command': ['ctest', '--preset', 'dev', '--parallel', '12', '--resource-spec-file', str(checkout / 'tools/ci/ctest-resources.json')],
        'exitCode': code, 'retryEnabled': False, 'summary': summary}, indent=2) + '\n')
    return summary


def canonical_image(path):
    path = Path(path).absolute()
    if path.resolve() != path or path.parent.parent.name != 'lab-images' or path.parent.parent.parent.name != 'work':
        raise ValueError('image must be under a real canonical work/lab-images/NAME root')
    return path


def seal(source, overlay, destination, expected, commit, name, host_packages, target=None, compress=False):
    target_metadata = package_metadata(name, target)
    source, overlay = Path(source).resolve(), Path(overlay).resolve()
    destination = canonical_image(destination)
    if destination.exists() or destination.parent.exists():
        raise ValueError('new golden directory must not exist')
    if digest(source) != expected:
        raise ValueError('source golden hash mismatch')
    info = json.loads(run(['qemu-img', 'info', '--output=json', overlay]))
    if Path(info.get('full-backing-filename', '')).resolve() != source:
        raise ValueError('overlay must directly reference the specified source golden')
    # qemu-img convert takes an image lock and refuses a writable running source.
    destination.parent.mkdir(mode=0o700, parents=True)
    available = os.statvfs(destination.parent)
    limit = available.f_bavail * available.f_frsize - 10 * 1024**3 - 256 * 1024**2
    if limit <= 0:
        raise ValueError('host reserve unavailable before flattening')
    def output_limit():
        import resource
        resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    converted = subprocess.run(['nice', '-n', '10', 'qemu-img', 'convert', *(['-c'] if compress else []),
        '-f', 'qcow2', '-O', 'qcow2', overlay, destination], text=True, capture_output=True, timeout=1800, preexec_fn=output_limit)
    (destination.parent / 'conversion.log').write_text(converted.stdout + converted.stderr)
    if converted.returncode:
        raise RuntimeError('flattening failed or reached its hard file-size reserve; partial image preserved')
    result = json.loads(run(['qemu-img', 'info', '--output=json', destination]))
    if result['format'] != 'qcow2' or result.get('backing-filename'):
        raise ValueError('new image must be standalone qcow2')
    run(['qemu-img', 'check', destination])
    if digest(source) != expected:
        raise ValueError('source golden changed during sealing')
    destination.chmod(0o444)
    manifest = make_manifest(name, commit, source, expected, destination, digest(destination),
                             host_packages, result['virtual-size'])
    manifest.update(target_metadata)
    if name.startswith('putgd-lab-cinnamon-'):
        manifest['guestSessionPolicy'] = {'mintUpdate': {'autostartOverride': '~/.config/autostart/mintupdate.desktop', 'hidden': True, 'enabled': False, 'scope': 'disposable guest user; original golden preserved'}}
    manifest['golden']['compressedClusters'] = compress
    manifest['conversion'] = {'command': 'qemu-img convert ' + ('-c ' if compress else '') + '-f qcow2 -O qcow2',
                              'hardOutputLimitBytes': limit, 'reserveBytes': 10 * 1024**3}
    parent_manifest = source.parent / 'manifest.json'
    if parent_manifest.is_file():
        parent = json.loads(parent_manifest.read_text())
        if parent.get('golden', {}).get('sha256') == expected:
            manifest['sourceChain'] = [parent['sourceGolden'], *parent.get('sourceChain', [])]
    exclusive_json(destination.parent / 'manifest.json', manifest)
    return manifest


def make_manifest(name, commit, source, source_hash, image, image_hash, packages, virtual_bytes):
    snapshot_name(name)
    sha(commit)
    sha(source_hash, 64)
    sha(image_hash, 64)
    if source_hash == image_hash:
        raise ValueError('new provisioned golden must have a new digest')
    if not packages or len(packages) != len(set(packages)):
        raise ValueError('host package list must be nonempty and unique')
    return {'schemaVersion': 1, 'placement': 'boat', 'snapshotName': name,
            'builtTreeCommit': commit, 'hostPackages': list(packages),
            'probePackages': list(PROBE_PACKAGES), 'probeTools': list(PROBE_TOOLS),
            'probeContract': PROBE_CONTRACT,
            'sourceGolden': {'path': str(source), 'sha256': source_hash},
            'golden': {'path': str(canonical_image(image)), 'sha256': image_hash,
                       'standalone': True, 'virtualBytes': virtual_bytes}, **package_metadata(name)}



def build_manifest(checkout, name, golden, source, expected, output, target=None, deb=None, controller=None, controller_commit=None):
    snapshot_name(name)
    target_metadata = package_metadata(name, target)
    checkout = checkout.resolve()
    identity_path = checkout / 'build/dev/build-identity/build-info.json'
    identity = json.loads(identity_path.read_text())
    commit = run(['git', 'rev-parse', 'HEAD'], cwd=checkout).strip()
    if identity.get('gitCommit') != commit or identity.get('dirty') is not False:
        raise ValueError('built identity must match the clean checkout')
    source_digest = digest(source)
    if source_digest != expected:
        raise ValueError('source golden changed')
    ledger_path = checkout / 'build/dev/snapshot-flakes.json'
    ledger = json.loads(ledger_path.read_text())
    if ledger.get('summary', {}).get('ok') is not True or ledger['summary'].get('tests', 0) <= 0:
        raise ValueError('full CTest run must pass before publication')
    if ledger.get('retryEnabled') is not False:
        raise ValueError('publication requires one full CTest run with retries disabled')
    settings = Path('/etc/environment').read_text().splitlines()
    if not all(line in settings for line in ('PUTGD_CI_TMPDIR=/dev/shm', 'TMPDIR=/dev/shm')):
        raise ValueError('persist the documented fast scratch settings before publication')
    if run(['stat', '-f', '-c', '%T:%t', '/dev/shm']).strip() != 'tmpfs:1021994':
        raise ValueError('documented scratch must be tmpfs')
    golden = canonical_image(golden)
    packages = ci_packages(checkout)
    info = json.loads(run(['qemu-img', 'info', '--output=json', golden]))
    if info.get('backing-filename') or info['format'] != 'qcow2':
        raise ValueError('golden must be standalone qcow2')
    data = {'schemaVersion': 1, 'placement': 'boat', 'snapshotName': name, **target_metadata,
            'builtTreeCommit': commit, 'builtTree': str(checkout), 'buildInfo': identity,
            'fastScratch': {'base': '/dev/shm', 'filesystem': 'tmpfs', 'environment': 'PUTGD_CI_TMPDIR',
                            'privatePerRun': True, 'testParallel': 12, 'timeScale': 3, 'retryEnabled': False},
            'hostPackages': packages, 'hostPackageVersions': run(['dpkg-query', '-W',
                '-f=${binary:Package}=${Version}\n', *packages]).splitlines(),
            'sourceGolden': {'path': str(source), 'sha256': expected},
            'golden': {'path': str(golden), 'sha256': source_digest if golden == source.resolve() else digest(golden), 'standalone': True,
                       'virtualBytes': info['virtual-size']},
            'buildInfoSha256': digest(identity_path),
            'ctestSummary': ledger['summary'], 'ctestLedgerSha256': digest(ledger_path),
            'ctestJunitSha256': digest(checkout / 'build/dev/snapshot-tests.xml')}
    if golden != source.resolve():
        provisioned = json.loads((golden.parent / 'manifest.json').read_text())
        if provisioned['golden']['sha256'] != data['golden']['sha256']:
            raise ValueError('provisioned golden digest changed')
        data.update(probePackages=provisioned['probePackages'], probeTools=provisioned['probeTools'],
                    probeContract=provisioned.get('probeContract', PROBE_CONTRACT),
                    sourceChain=provisioned.get('sourceChain', []))
        if 'guestSessionPolicy' in provisioned:
            data['guestSessionPolicy'] = provisioned['guestSessionPolicy']
        data['golden']['manifestSha256'] = digest(golden.parent / 'manifest.json')
    else:
        data.update(probePackages=[], probeTools=[], goldenUnchanged=True)
    bootstrap = Path('/home/user/snapshot-bootstrap')
    if bootstrap.is_dir():
        data['bootstrap'] = {
            'publicKeySha256': digest(bootstrap / 'identity.pub'),
            'knownHostsSha256': digest(bootstrap / 'known_hosts'),
            'hostKeyFingerprints': run(['ssh-keygen', '-lf', bootstrap / 'known_hosts']).splitlines()}
    data['binaries'] = {name: digest(checkout / 'build/dev' / name)
                        for name in ('putgd', 'putgd-cli', 'putgd-ui')}
    runtime = checkout / 'build/dependencies/proton-runtime'
    data['protonRuntime'] = {'sha256': digest(runtime / 'putgd-proton-runtime'),
                             'manifestSha256': digest(runtime / 'manifest.json')}
    workflow = (checkout / '.github/workflows/package.yml').read_text()
    images = re.findall(r'- name: ' + re.escape(data['packageTarget']) + r'\n\s+format: DEB\n\s+image: ([^\s]+)', workflow)
    if len(images) != 1 or not re.fullmatch(r'ubuntu:[0-9.]+@sha256:[0-9a-f]{64}', images[0]):
        raise ValueError('package target container must be pinned in the exact source workflow')
    data['packageBuild']['containerImage'] = images[0]
    if Path('/home/user/putgd-gnome-golden/image.qcow2').exists():
        raise ValueError('legacy GNOME golden remains outside canonical work/lab-images; preserve its bytes and resolve references before relocation')
    data['imagesRoot'] = str(golden.parent.parent)
    data['goldenInventory'] = []
    for image in sorted(golden.parent.parent.rglob('*.qcow2')):
        image_info = json.loads(run(['qemu-img', 'info', '--output=json', image]))
        if not image_info.get('backing-filename'):
            canonical_image(image)
            data['goldenInventory'].append({'path': str(image), 'format': image_info['format'],
                                           'standalone': True, 'virtualBytes': image_info['virtual-size']})
    if controller is not None:
        actual = run(['git', 'rev-parse', 'HEAD'], cwd=controller).strip()
        if controller_commit is not None and actual != controller_commit:
            raise ValueError('lab controller commit mismatch')
        data['labController'] = {'path': str(controller.resolve()), 'commit': actual,
            'entrypoint': str(controller.resolve() / 'tools/lab/lab.py')}
    if deb is not None:
        package = deb_identity(deb)
        validate_package(package, data['packageTarget'], commit)
        data['packageArtifact'] = package
    exclusive_json(output, data)
    return data


def publication_receipt(worker, name, manifest, output, request=None, timeout=900):
    """Read back a binding, including after an interrupted CLI; never save it again."""
    snapshot_name(name)
    data = json.loads(Path(manifest).read_text())
    if data['snapshotName'] != name or data.get('placement') != 'boat':
        raise ValueError('manifest does not describe this snapshot')
    if Path(output).exists():
        raise ValueError('output receipt already exists')
    deadline = time.monotonic() + timeout
    while True:
        listing = json.loads(run(['boat', '--json', 'snapshots', '--limit', '1'], timeout=120))
        matches = [item for item in listing['named'] if item['name'] == name]
        if matches:
            saved = matches[0]
            if saved.get('sourceSandboxId') != worker:
                raise ValueError('snapshot belongs to a different source worker')
            if saved['status'] == 'ready' and saved.get('snapshotId'):
                exclusive_json(output, {'manifest': data, 'snapshot': saved,
                                         'sourceSandboxId': worker, 'request': request,
                                         'verification': 'boat snapshots readback'})
                return saved
            if saved['status'] not in ('saving', 'pending'):
                raise RuntimeError('snapshot publication failed: ' + saved['status'])
        if time.monotonic() >= deadline:
            raise TimeoutError('snapshot did not become ready; use receipt for read-only recovery')
        time.sleep(2)


def publish(worker, name, manifest, output):
    # No replacing a name, including a previous run's new-version name.
    snapshot_name(name)
    listing = json.loads(run(['boat', '--json', 'snapshots', '--limit', '1'], timeout=120))
    if any(item['name'] == name for item in listing['named']):
        raise ValueError('snapshot name already exists; choose a new name or use receipt')
    data = json.loads(Path(manifest).read_text())
    if data['snapshotName'] != name or data.get('placement') != 'boat':
        raise ValueError('manifest does not describe this snapshot')
    if Path(output).exists():
        raise ValueError('output receipt already exists')
    # The CLI may emit multiple JSON events, or lose its reply after the save.
    # Either case is resolved by readback, never by repeating the save operation.
    try:
        raw = run(['boat', '--json', 'snapshot', worker, name], timeout=600)
        decoder, events = json.JSONDecoder(), []
        while raw.strip():
            raw = raw.lstrip()
            event, consumed = decoder.raw_decode(raw)
            events.append(event)
            raw = raw[consumed:]
        request = {'events': events}
    except (RuntimeError, subprocess.TimeoutExpired, json.JSONDecodeError) as error:
        request = {'errorType': type(error).__name__, 'detail': str(error)[:2000]}
    return publication_receipt(worker, name, manifest, output, request)


def prepare_scratch():
    if run(['stat', '-f', '-c', '%T:%t', '/dev/shm']).strip() != 'tmpfs:1021994':
        raise ValueError('/dev/shm is not a supported tmpfs scratch')
    code = r"""from pathlib import Path
p=Path('/etc/environment')
lines=p.read_text().splitlines()
lines=[line for line in lines if not line.startswith(('PUTGD_CI_TMPDIR=', 'TMPDIR='))]
lines += ['PUTGD_CI_TMPDIR=/dev/shm', 'TMPDIR=/dev/shm']
p.write_text('\n'.join(lines)+'\n')
"""
    subprocess.run(['sudo', '-n', '/usr/bin/python3', '-'], input=code, text=True, check=True, timeout=30)
    return {'base': '/dev/shm', 'filesystem': 'tmpfs', 'environmentFile': '/etc/environment'}


def parser():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='command', required=True)
    sub.add_parser('prepare-scratch', help='persist the Boat tmpfs CTest default without changing /tmp mounts')
    result_p = sub.add_parser('ctest-result', help='record one direct full CTest pass; never retry')
    result_p.add_argument('--checkout', type=Path, required=True)
    result_p.add_argument('--exit-code', type=int, required=True)
    host = sub.add_parser('host-script', help='emit a reviewed script to run on a Boat worker')
    host.add_argument('--checkout', type=Path, required=True)
    host.add_argument('--commit', type=sha, required=True)
    host.add_argument('--jobs', type=jobs, default=4)
    host.add_argument('--prepare', action='store_true', help='install/provision; omit on verification forks')
    seal_p = sub.add_parser('seal', help='flatten a STOPPED fresh provisioning overlay; never boot a golden')
    for flag in ('source', 'overlay', 'destination', 'checkout'):
        seal_p.add_argument('--' + flag, type=Path, required=True)
    seal_p.add_argument('--source-sha256', type=lambda x: sha(x, 64), required=True)
    seal_p.add_argument('--commit', type=sha, required=True)
    seal_p.add_argument('--name', type=snapshot_name, required=True)
    seal_p.add_argument('--package-target', choices=('ubuntu24.04', 'ubuntu26.04'))
    seal_p.add_argument('--compress', action='store_true')
    manifest_p = sub.add_parser('manifest', help='bind built identity, package versions and golden chain')
    for flag in ('checkout', 'golden', 'source', 'output'):
        manifest_p.add_argument('--' + flag, type=Path, required=True)
    manifest_p.add_argument('--name', type=snapshot_name, required=True)
    manifest_p.add_argument('--package-target', choices=('ubuntu24.04', 'ubuntu26.04'))
    manifest_p.add_argument('--deb', type=Path)
    manifest_p.add_argument('--controller-checkout', type=Path)
    manifest_p.add_argument('--controller-commit', type=sha)
    manifest_p.add_argument('--source-sha256', type=lambda x: sha(x, 64), required=True)
    save = sub.add_parser('publish', help='save only a new name and retain its API receipt')
    receipt = sub.add_parser('receipt', help='read back an existing owned snapshot without saving again')
    for command in (save, receipt):
        command.add_argument('--worker', required=True)
        command.add_argument('--name', type=snapshot_name, required=True)
        command.add_argument('--manifest', type=Path, required=True)
        command.add_argument('--output', type=Path, required=True)
    return p


def main():
    a = parser().parse_args()
    if a.command == 'prepare-scratch':
        print(json.dumps(prepare_scratch(), indent=2))
    elif a.command == 'ctest-result':
        summary = record_ctest(a.checkout, a.exit_code)
        print(json.dumps(summary, indent=2))
        if not summary['ok']:
            raise SystemExit(1)
    elif a.command == 'host-script':
        print(host_script(a.checkout, a.commit, a.jobs, a.prepare), end='')
    elif a.command == 'seal':
        print(json.dumps(seal(a.source, a.overlay, a.destination, a.source_sha256,
                              a.commit, a.name, ci_packages(a.checkout), a.package_target, a.compress), indent=2))
    elif a.command == 'manifest':
        print(json.dumps(build_manifest(a.checkout, a.name, a.golden, a.source, a.source_sha256, a.output, a.package_target, a.deb, a.controller_checkout, a.controller_commit), indent=2))
    elif a.command in ('publish', 'receipt'):
        function = publish if a.command == 'publish' else publication_receipt
        print(json.dumps(function(a.worker, a.name, a.manifest, a.output), indent=2))


if __name__ == '__main__':
    main()
