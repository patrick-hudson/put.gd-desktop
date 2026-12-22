"""Install the published flake in a fresh guest, with no local or remote builds."""
import inspect
import json
import re
import shlex
import subprocess
import time
import urllib.error
import urllib.request

CACHE = 'https://putgd.cachix.org'


def published_path(tag, deadline, stable=False):
    """Wait for the output before taking a desktop lease or booting a VM."""
    if not re.fullmatch(r'v\d{2}\.\d{3,4}\.\d+' + ('(-nightly)?' if stable else '-nightly'), tag):
        raise RuntimeError('Nix desktop requires a published nightly tag')
    ref = 'github:putgd/put.gd-desktop/'+tag+'#putgd'
    path = subprocess.check_output([
        'nix', 'eval', '--raw', '--no-accept-flake-config', '--no-write-lock-file',
        '--option', 'allow-import-from-derivation', 'false', ref+'.outPath',
    ], timeout=180, text=True)
    match = re.fullmatch(r'/nix/store/([a-z0-9]{32})-putgd-[a-f0-9]+', path)
    if not match:
        raise RuntimeError('Unexpected put.gd output for the published flake')
    # Cachix rejects urllib's default user agent before it looks up the path.
    request = urllib.request.Request(CACHE+'/'+match[1]+'.narinfo',
                                     headers={'User-Agent': 'putgd-nightly-desktops/1.0'})
    until = min(deadline, time.monotonic()+1800)
    while True:
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                if ('StorePath: '+path).encode() in response.read(65536).splitlines():
                    return ref, path
                raise RuntimeError('Cachix reported a different store path for the nightly')
        except urllib.error.HTTPError as error:
            if error.code != 404:
                raise RuntimeError('Cachix could not confirm the published nightly') from error
        if time.monotonic()+30 >= until:
            raise RuntimeError('Cachix has no output for the published nightly. Local builds are disabled.')
        time.sleep(30)


def guest_install(ref, path, commit, cache):
    import hashlib
    import json
    from pathlib import Path
    import subprocess

    def nix(*args):
        return subprocess.check_output(['nix', *args], text=True, timeout=900).strip()

    root = Path(path)
    if root.exists():
        raise RuntimeError('put.gd already present in golden')
    flags = ['--max-jobs', '0', '--option', 'builders', '', '--option', 'allow-import-from-derivation', 'false',
             '--no-accept-flake-config', '--no-write-lock-file']
    # The guest trusts the cache key in its NixOS configuration, independently
    # of the tested source. A missing dependency must fail, never compile.
    actual = nix('build', *flags, '--no-link', '--print-out-paths', ref)
    if actual != path:
        raise RuntimeError('unexpected store output')
    info = json.loads(nix('path-info', '--json', '--json-format', '1', path))[path]
    remote = json.loads(nix('path-info', '--json', '--json-format', '1', '--store', cache, path))[path]
    signatures = set(info.get('signatures', [])) & set(remote.get('signatures', []))
    if (info.get('ultimate') or info['narHash'] != remote['narHash']
            or not any(s.startswith('putgd.cachix.org-1:') for s in signatures)):
        raise RuntimeError('no signed Cachix substitution')
    nix('profile', 'add', *flags, path)
    binary = Path.home()/'.nix-profile/bin/putgd'
    if binary.resolve(strict=True) != root/'libexec/putgd/bin/putgd':
        raise RuntimeError('profile selected a different executable')
    identity = json.loads(subprocess.check_output([binary, '--version-json']))
    if (identity['gitCommit'] != commit or identity['dirty'] is not False
            or identity['sourceProvenance'] != 'nix'):
        raise RuntimeError('installed build differs from the published nightly')
    ocr = root/'libexec/putgd/bin/putgd-ocr'
    if not json.loads(subprocess.check_output([ocr, '--ort-probe']))['available']:
        raise RuntimeError('OCR runtime unavailable in the installed closure')
    hashes = {}
    for program in binary.resolve().parent.glob('putgd*'):
        if program.is_file():
            with program.open('rb') as stream:
                hashes['/usr/bin/'+program.name] = hashlib.file_digest(stream, 'sha256').hexdigest()
    print(json.dumps(dict(format='nix', installedPath=path, version=identity, installedBinarySha256=hashes,
                          flake=ref, cache=cache, narHash=info['narHash'], signatures=sorted(signatures),
                          maxJobs=0, builders=[], previouslyPresent=False)))


def install(run, output, commit):
    from tools.lab import lab
    lab.verify_owned_guest(run)
    args = [*output, commit, CACHE]
    script = ("python3 - "+shlex.join(args)+" <<'NIX_INSTALL'\nimport sys\n"
              +inspect.getsource(guest_install)+"\nguest_install(*sys.argv[1:])\nNIX_INSTALL\n")
    try:
        receipt = json.loads(lab.ssh(run, script, timeout=1200))
    except (lab.LabError, ValueError) as error:
        raise RuntimeError('Could not verify a signed Cachix substitution for the published tag. Builds disabled.') from error
    lab.write_json(run/'package.json', receipt)
    return receipt
