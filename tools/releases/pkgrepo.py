#!/usr/bin/env python3
"""Signed apt and dnf repositories at pkg.put.gd, fed from published GitHub releases (#293 phase 2).

A systemd user timer on one lab builder runs `pkgrepo.py run`. Each run:

1. lists the published releases (anonymous GitHub API) and takes the newest
   nightly and stable newer than what the repositories carry;
2. verifies the release: the tag's commit, release-builds.json, SHA256SUMS, each
   package's bytes against SHA256SUMS, its receipt and GitHub's digest, and the
   package's own name, version and architecture;
3. builds the next repository state in a copy of the channel's workspace:
   reprepro for apt/<label>/dists/<channel>, createrepo_c for
   rpm/fedora/<release>/x86_64/<channel> (one per Fedora release), each with an AppStream catalog made from the
   package it carries (DEP-11 listed in Release, appstream in repomd.xml; #314);
4. signs it: nightly here with the builder's nightly key (InRelease and
   Release.gpg over the finished Release, an rpmsign signature on a copy of the RPM, SHA256SUMS.minisig,
   the feed's .minisig); stable is staged unsigned until sign_stable.py on the
   workstation returns the stable key's signatures and signed RPM, which are
   checked here before use. dnf checks the RPM signature (gpgcheck=1); the
   repodata is unsigned because GNOME Software's dnf5daemon on Fedora 44 can't
   load a repo with repo_gpgcheck=1 (#293). The receipt maps each GitHub RPM
   digest to the signed one;
5. uploads packages, then indexes, then the signed metadata, waits for cached
   metadata to expire and reads InRelease and repomd.xml back through the CDN,
   and only then writes the update feed, so the feed never names a version apt or dnf cannot
   fetch;
6. leaves a receipt, locally and at receipts/<tag>.json.

Objects that leave the repositories are deleted an hour later, after every
cached InRelease or repomd.xml that names them has expired.

Lab mode (`publish-local --scope lab`) publishes locally built, tagged packages
under pkg.put.gd/lab/ with the same key and the same path, for acceptance before
the packages that carry the repository are merged.

No key material or credential is ever an argument, a log line or receipt
content: gpg and minisign read their keys from GNUPGHOME and the key file, and
boto3 reads the AWS profile from the files named by AWS_CONFIG_FILE and
AWS_SHARED_CREDENTIALS_FILE.
"""
import argparse
from dataclasses import dataclass, field
import datetime as dt
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))
from release_identity import parse_tag, parse_version  # noqa: E402
import appimage_update  # noqa: E402
import repository_names  # noqa: E402
import pacman_repo
import appstream_catalog  # noqa: E402
import update_feed  # noqa: E402

REPOSITORY = repository_names.CURRENT
DEB_LABELS = ('ubuntu24.04', 'ubuntu26.04', 'debian13')
# Fedora 45 has its own build: its FFmpeg 9 has other sonames than Fedora 44's 8.1.
RPM_LABELS = {'fedora44': 'rpm/fedora/44/x86_64', 'fedora45': 'rpm/fedora/45/x86_64'}
# Labels every release must carry; the others are required once release-builds.json has their receipt,
# so a release built before a label existed still publishes.
BASE_LABELS = DEB_LABELS + ('fedora44',)
LABELS = DEB_LABELS + tuple(RPM_LABELS) + ('archlinux',)
CHANNELS = ('nightly', 'stable')
SCOPES = {'live': '', 'lab': 'lab/'}
PACKAGE_ASSET = re.compile(r'^putgd-(?P<version>[0-9][0-9A-Za-z.-]*)-(?P<label>ubuntu24\.04|ubuntu26\.04|debian13|fedora4[45]|archlinux)'
                           r'-x86_64\.(?P<ext>deb|rpm|pkg[.]tar[.]zst)$')
MIRROR_BASE = 'https://pkg.put.gd/'
MAX_ZSYNC = 16 * 1024 * 1024
SAFE_NAME = re.compile(r'^[A-Za-z0-9][A-Za-z0-9._+~-]{0,199}$')
HEX64 = re.compile(r'^[0-9a-f]{64}$')
IMMUTABLE = 'public, max-age=31536000, immutable'
SHORT = 'public, max-age=60, must-revalidate'
TOP_METADATA = {'InRelease', 'Release', 'Release.gpg', 'repomd.xml', 'repomd.xml.asc'}
MAX_JSON = 64 * 1024 * 1024
MAX_PACKAGE = 512 * 1024 * 1024
CONTENT_TYPES = {
    '.deb': 'application/vnd.debian.binary-package', '.rpm': 'application/x-rpm', '.gz': 'application/gzip',
    '.xz': 'application/x-xz', '.zst': 'application/zstd', '.bz2': 'application/x-bzip2', '.xml': 'application/xml',
    '.asc': 'application/pgp-signature', '.gpg': 'application/pgp-signature', '.json': 'application/json',
    '.minisig': 'text/plain; charset=utf-8', '.txt': 'text/plain; charset=utf-8', '.sqlite': 'application/vnd.sqlite3',
    '.AppImage': 'application/vnd.appimage', '.zsync': 'application/x-zsync',
}


class SignerError(Exception):
    pass


def now_utc():
    return dt.datetime.now(dt.timezone.utc)


def iso(moment):
    return moment.strftime('%Y-%m-%dT%H:%M:%SZ')


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def version_key(version):
    """Order versions as packages do: calendar versions (#373) by date and count after every
    pre-#373 one; on one version nightly < candidate < stable."""
    return parse_version(version).key


def repo_channel(tag):
    """The repository a release feeds: nightlies and stable releases; candidates stay drafts."""
    identity = parse_tag(tag)
    return identity.channel if identity.channel in CHANNELS else None


@dataclass
class Config:
    state: Path
    gnupghome: Path
    minisign_key: Path
    keys: Path
    nightly_fingerprint: str
    stable_fingerprint: str
    bucket: str = 'putgd-pkg'
    distribution: str = 'EY4KKRLYNFZ1W'
    feed_distributions: list = field(default_factory=list)
    base_url: str = 'https://pkg.put.gd'
    repository: str = REPOSITORY
    aws_profile: str = 'publish'
    rpm_sign: bool = True
    dnf_keep: int = 3
    # AppImage mirror (#293 phase 3): the newest few releases per channel keep
    # their image and .zsync under releases/<tag>/; the .zsync names that copy.
    appimage_keep: int = 2
    delete_after: int = 3600
    readback_timeout: int = 600
    invalidation_timeout: int = 1200

    @classmethod
    def load(cls, path, **overrides):
        values = json.loads(Path(path).read_text()) if path and Path(path).exists() else {}
        values.update({key: value for key, value in overrides.items() if value is not None})
        for key in ('state', 'gnupghome', 'minisign_key', 'keys'):
            values[key] = Path(os.path.expanduser(str(values[key])))
        for key in ('nightly_fingerprint', 'stable_fingerprint'):
            if not re.fullmatch(r'[0-9A-F]{40}', values.get(key, '')):
                raise SignerError(key + ' must be a 40-digit uppercase fingerprint')
        return cls(**values)

    def fingerprint(self, channel):
        return self.nightly_fingerprint if channel == 'nightly' else self.stable_fingerprint


# --- GitHub --------------------------------------------------------------------------------------------------

class GitHub:
    """Anonymous, read-only access to the repository's releases; the builder holds no GitHub token."""

    def __init__(self, repository, opener=None):
        if not re.fullmatch(r'[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+', repository):
            raise SignerError('Exact repository owner/name required')
        self.repository = repository
        self.opener = opener or urllib.request.urlopen

    def _get(self, url, limit, accept='application/vnd.github+json'):
        request = urllib.request.Request(url, headers={'Accept': accept, 'User-Agent': 'put.gd-pkg-signer/1'})
        with self.opener(request, timeout=60) as response:
            data = response.read(limit + 1)
        if len(data) > limit:
            raise SignerError('Response larger than expected: ' + url)
        return data

    def api(self, path):
        return json.loads(self._get(f'https://api.github.com/repos/{self.repository}/{path}', 16 * 1024 * 1024))

    def releases(self):
        return [release for release in self.api('releases?per_page=40') if not release.get('draft')]

    def tag_commit(self, tag):
        value = self.api('git/ref/tags/' + tag)['object']
        for _ in range(8):
            if value.get('type') == 'commit':
                return value['sha']
            if value.get('type') != 'tag':
                break
            value = self.api('git/tags/' + value['sha'])['object']
        raise SignerError('Tag does not resolve to a commit')

    def download(self, url, destination, size):
        prefixes = tuple(f'https://github.com/{name}/releases/download/'
                         for name in repository_names.names(self.repository))
        if not url.startswith(prefixes):
            raise SignerError('Asset URL is outside the repository releases: ' + url)
        request = urllib.request.Request(url, headers={'User-Agent': 'put.gd-pkg-signer/1'})
        written = 0
        partial = destination.with_name(destination.name + '.part')
        with self.opener(request, timeout=600) as response, open(partial, 'wb') as stream:
            for block in iter(lambda: response.read(1 << 20), b''):
                written += len(block)
                if written > size:
                    raise SignerError('Asset is larger than GitHub reports: ' + destination.name)
                stream.write(block)
        if written != size:
            raise SignerError('Asset size differs from GitHub: ' + destination.name)
        partial.replace(destination)


# --- Verification --------------------------------------------------------------------------------------------

def control_fields(path, label, run=subprocess.run):
    """Package name, version and architecture as the package itself states them."""
    if label == 'archlinux':
        fields = pacman_repo.info(path)
        return dict(zip(('name', 'version', 'architecture'), (fields['pkgname'][0], fields['pkgver'][0], fields['arch'][0])))
    if label in RPM_LABELS:
        result = run(['rpm', '-qp', '--nosignature', '--nodigest', '--qf', '%{NAME}\\n%{VERSION}\\n%{ARCH}\\n', str(path)],
                     capture_output=True, text=True, check=True)
    else:
        result = run(['dpkg-deb', '-f', str(path), 'Package', 'Version', 'Architecture'],
                     capture_output=True, text=True, check=True)
    lines = [line.split(':', 1)[-1].strip() for line in result.stdout.strip().splitlines()]
    if len(lines) != 3:
        raise SignerError('Cannot read package fields: ' + path.name)
    return dict(zip(('name', 'version', 'architecture'), lines))


def check_package(path, label, package_version, run=subprocess.run):
    fields = control_fields(path, label, run)
    architecture = 'x86_64' if label in RPM_LABELS or label == 'archlinux' else 'amd64'
    if label == 'archlinux':
        package_version = package_version.replace('~nightly', 'nightly') + '-1'
    expected = {'name': 'putgd', 'version': package_version, 'architecture': architecture}
    if fields != expected:
        raise SignerError(f'{path.name} states {fields}, expected {expected}')
    return fields


def verify_release(release, github, workdir, run=subprocess.run):
    """Download and verify one published release; returns the inputs the repositories are built from."""
    tag = release['tag_name']
    identity = parse_tag(tag)
    channel = repo_channel(tag)
    if release.get('draft') or channel is None:
        raise SignerError('Only published nightly and stable releases feed the repositories')
    if bool(release.get('prerelease')) != (channel == 'nightly'):
        raise SignerError('Release prerelease flag does not match its tag')
    assets = {}
    for asset in release.get('assets', []):
        name = asset['name']
        if not SAFE_NAME.match(name) or name in assets:
            raise SignerError('Unsafe or duplicate asset name: ' + name)
        if asset.get('state', 'uploaded') != 'uploaded':
            raise SignerError('Asset is not fully uploaded: ' + name)
        assets[name] = asset
    for required in ('SHA256SUMS', 'release-builds.json'):
        if required not in assets:
            raise SignerError('Release has no ' + required)
    workdir.mkdir(parents=True, exist_ok=True)
    checks = []

    def fetch(name, limit):
        asset = assets[name]
        if asset['size'] > limit:
            raise SignerError(name + ' is larger than allowed')
        path = workdir / name
        github.download(asset['browser_download_url'], path, asset['size'])
        digest = sha256_file(path)
        if asset.get('digest') and asset['digest'] != 'sha256:' + digest:
            raise SignerError(name + ' differs from the digest GitHub reports')
        return path, digest

    sums_path, _ = fetch('SHA256SUMS', 1024 * 1024)
    sums = update_feed.parse_sums(sums_path.read_text())
    if set(sums) != set(assets) - {'SHA256SUMS'}:
        raise SignerError('SHA256SUMS does not list exactly the release assets')
    builds_path, builds_digest = fetch('release-builds.json', MAX_JSON)
    if builds_digest != sums['release-builds.json']:
        raise SignerError('release-builds.json differs from SHA256SUMS')
    checks.append('SHA256SUMS lists exactly the release assets')
    builds = json.loads(builds_path.read_text())
    source = builds.get('release', {})
    commit = github.tag_commit(tag)
    expected = {'tag': tag, 'version': identity.version, 'packageVersion': identity.package_version, 'gitCommit': commit}
    if any(source.get(key) != value for key, value in expected.items()):
        raise SignerError('release-builds.json names another tag, version or commit')
    checks.append('tag resolves to the commit release-builds.json names')
    packages = {}
    for name in sorted(assets):
        match = PACKAGE_ASSET.match(name)
        if not match:
            continue
        label = match['label']
        if match['version'] != identity.version or label in packages:
            raise SignerError('Unexpected package asset: ' + name)
        receipt = builds.get('receipts', {}).get(label, {}).get('package', {})
        if (receipt.get('sha256') != sums[name] or receipt.get('size') != assets[name]['size']
                or receipt.get('format') != ('PACMAN' if label == 'archlinux' else match['ext'].upper())):
            raise SignerError(name + ' differs from its release-builds.json receipt')
        path, digest = fetch(name, MAX_PACKAGE)
        if digest != sums[name]:
            raise SignerError(name + ' differs from SHA256SUMS')
        fields = check_package(path, label, identity.package_version, run)
        packages[label] = {'name': name, 'path': path, 'sha256': digest, 'size': assets[name]['size'],
                           'checks': ['SHA256SUMS', 'release-builds.json receipt',
                                      'GitHub digest' if assets[name].get('digest') else 'GitHub digest absent',
                                      'package fields ' + ' '.join(fields.values())]}
    required_labels = set(BASE_LABELS) | (set(LABELS) & set(builds.get('receipts', {})))
    if set(packages) != required_labels:
        raise SignerError('Release lacks packages for ' + ', '.join(sorted(set(LABELS) - set(packages))))
    appimage = None
    name = appimage_name(identity.version)
    if name in assets:
        if name + '.zsync' not in assets:
            raise SignerError('The AppImage has no .zsync')
        receipt = builds.get('receipts', {}).get('appimage', {})
        artifact, control = receipt.get('artifact', {}), receipt.get('update', {}).get('zsync', {})
        if (artifact.get('file') != name or artifact.get('sha256') != sums[name] or artifact.get('bytes') != assets[name]['size']
                or control.get('file') != name + '.zsync' or control.get('sha256') != sums[name + '.zsync']):
            raise SignerError('The AppImage differs from its release-builds.json receipt')
        image_path, image_digest = fetch(name, MAX_PACKAGE)
        zsync_path, zsync_digest = fetch(name + '.zsync', MAX_ZSYNC)
        if image_digest != sums[name] or zsync_digest != sums[name + '.zsync']:
            raise SignerError('The AppImage or its .zsync differs from SHA256SUMS')
        appimage = appimage_inputs(tag, image_path, zsync_path, sums, MIRROR_BASE,
                                   ['SHA256SUMS', 'release-builds.json receipt',
                                    'GitHub digest' if assets[name].get('digest') else 'GitHub digest absent'])
    return {'tag': tag, 'channel': channel, 'version': identity.version, 'packageVersion': identity.package_version,
            'commit': commit, 'release': release, 'sums': sums, 'sumsPath': sums_path, 'packages': packages,
            'appimage': appimage, 'checks': checks, 'source': 'github'}


def appimage_name(version):
    return f'putgd-{version}-x86_64.AppImage'


def mirror_url(base, tag, name):
    """Where the signer serves a release's AppImage: an address that doesn't redirect (#297)."""
    return base.rstrip('/') + f'/releases/{tag}/{name}'


def appimage_inputs(tag, image_path, zsync_path, sums, base, checks):
    """The AppImage and its .zsync, which must describe exactly these bytes. Its URL is the
    GitHub asset (releases built before the mirror) or this mirror's copy."""
    name = image_path.name
    # Images built before the move to putgd (#2554) name the old owner's release asset.
    accepted = (*(appimage_update.asset_url(repository, tag, name) for repository in repository_names.names(REPOSITORY)),
                mirror_url(base, tag, name))
    fields = appimage_update.zsync_header(zsync_path)[0]
    if fields.get('URL') not in accepted:
        raise SignerError('The .zsync names neither the release asset nor its mirror copy')
    try:
        appimage_update.verify_zsync(zsync_path, image_path, name, fields['URL'])
    except ValueError as error:
        raise SignerError(str(error)) from error
    return {'name': name, 'path': image_path, 'sha256': sums[name], 'size': image_path.stat().st_size,
            'zsync': {'name': zsync_path.name, 'path': zsync_path, 'sha256': sums[zsync_path.name],
                      'size': zsync_path.stat().st_size, 'url': fields['URL']},
            'checks': checks + ['.zsync describes the image at ' + fields['URL']]}


def local_inputs(tag, directory, run=subprocess.run, base=MIRROR_BASE + SCOPES['lab']):
    """Lab inputs: locally built, tagged packages and/or the AppImage with its .zsync, beside their SHA256SUMS."""
    identity = parse_tag(tag)
    if identity.channel != 'nightly':
        raise SignerError('Lab publication takes nightly tags only')
    directory = Path(directory)
    sums_path = directory / 'SHA256SUMS'
    sums = update_feed.parse_sums(sums_path.read_text())
    packages = {}
    for name, digest in sorted(sums.items()):
        match = PACKAGE_ASSET.match(name)
        if not match:
            continue
        if match['version'] != identity.version or match['label'] in packages:
            raise SignerError('Unexpected package: ' + name)
        path = directory / name
        if path.is_symlink() or not path.is_file() or sha256_file(path) != digest:
            raise SignerError(name + ' differs from SHA256SUMS')
        fields = check_package(path, match['label'], identity.package_version, run)
        packages[match['label']] = {'name': name, 'path': path, 'sha256': digest, 'size': path.stat().st_size,
                                    'checks': ['SHA256SUMS', 'package fields ' + ' '.join(fields.values())]}
    appimage = None
    name = appimage_name(identity.version)
    if name in sums:
        image, zsync = directory / name, directory / (name + '.zsync')
        for path in (image, zsync):
            if path.name not in sums or path.is_symlink() or not path.is_file() or sha256_file(path) != sums[path.name]:
                raise SignerError(path.name + ' differs from SHA256SUMS')
        appimage = appimage_inputs(tag, image, zsync, sums, base, ['SHA256SUMS'])
    # An AppImage-only lab release (#293 phase 3) leaves the lab apt/dnf repositories as they are.
    if (packages or not appimage) and not set(BASE_LABELS).issubset(packages):
        raise SignerError('Lab directory lacks packages for ' + ', '.join(sorted(set(LABELS) - set(packages))))
    published = iso(now_utc())
    release = {'tag_name': tag, 'published_at': published,
               'html_url': f'https://github.com/{REPOSITORY}/releases/tag/{tag}',
               'assets': [{'name': p['name'], 'size': p['size'],
                           'browser_download_url': f'https://github.com/{REPOSITORY}/releases/download/{tag}/{p["name"]}'}
                          for p in list(packages.values()) + ([appimage, appimage['zsync']] if appimage else [])]}
    return {'tag': tag, 'channel': 'nightly', 'version': identity.version, 'packageVersion': identity.package_version,
            'commit': None, 'release': release, 'sums': sums, 'sumsPath': sums_path, 'packages': packages,
            'appimage': appimage, 'checks': ['lab build: SHA256SUMS and package fields only'], 'source': 'lab'}


# --- Workspaces ----------------------------------------------------------------------------------------------

def clone_workspace(source, destination):
    """Copy a workspace; package files and AppImages are hard links (never modified), everything else is copied."""
    if destination.exists():
        shutil.rmtree(destination)
    if not source.exists():
        destination.mkdir(parents=True)
        return

    def copy(src, dst):
        if src.endswith(('.deb', '.rpm', '.pkg.tar.zst', '.pkg.tar.zst.sig', '.AppImage')):
            os.link(src, dst)
        else:
            shutil.copy2(src, dst)
    shutil.copytree(source, destination, symlinks=False, copy_function=copy)


def distributions_stanza(channel, label):
    # reprepro writes only Release: the signer adds the DEP-11 catalog to it, then signs it
    # (nightly here, stable on the workstation).
    lines = ['Origin: put.gd', 'Label: put.gd', f'Suite: {channel}', f'Codename: {channel}', 'Architectures: amd64',
             'Components: main', f'Description: put.gd {channel} packages for {label}']
    return '\n'.join(lines) + '\n'


class Workspace:
    def __init__(self, root, channel, config, run=subprocess.run):
        self.root, self.channel, self.config, self.run = Path(root), channel, config, run
        self.tree = self.root / 'tree'
        # label -> what each AppStream catalog was made from and the files it wrote (#314).
        self.catalogs = {}

    def env(self):
        return dict(os.environ, GNUPGHOME=str(self.config.gnupghome))

    def reprepro(self, label, *arguments):
        command = ['reprepro', '--silent', '--basedir', str(self.root / 'reprepro' / label),
                   '--outdir', str(self.tree / 'apt' / label), *arguments]
        self.run(command, check=True, env=self.env(), capture_output=True, text=True)

    def rpm_dir(self, label):
        return self.tree / RPM_LABELS[label] / self.channel

    def prepare(self):
        for label in DEB_LABELS:
            conf = self.root / 'reprepro' / label / 'conf'
            conf.mkdir(parents=True, exist_ok=True)
            (conf / 'distributions').write_text(distributions_stanza(self.channel, label))
        for label in RPM_LABELS:
            (self.rpm_dir(label) / 'Packages').mkdir(parents=True, exist_ok=True)

    def published(self):
        path = self.root / 'published.json'
        return json.loads(path.read_text()) if path.exists() else None

    def export_empty(self):
        for label in DEB_LABELS:
            self.reprepro(label, 'export', self.channel)
        for label in RPM_LABELS:
            self.createrepo(label, None)
        pacman_repo.database(self.arch_dir(), self.channel)

    def arch_dir(self):
        return self.tree / "pacman" / "x86_64" / self.channel

    def include(self, inputs, rpm_paths):
        """rpm_paths: RPM label -> the file to add; a label the release has no RPM for keeps what it carries."""
        for label in DEB_LABELS:
            self.reprepro(label, '-C', 'main', 'includedeb', self.channel, str(inputs['packages'][label]['path']))
            self.catalog_deb(label)
        for label in RPM_LABELS:
            self.createrepo(label, rpm_paths.get(label))
        package = inputs['packages'].get('archlinux')
        if package:
            target = self.arch_dir() / package['name']
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(package['path'], target)
            pacman_repo.database(self.arch_dir(), self.channel, target)

    def dists(self, label):
        return self.tree / 'apt' / label / 'dists' / self.channel

    def catalog_deb(self, label):
        """DEP-11 from the DEB the suite now carries, listed in its Release before anything signs it."""
        dists = self.dists(label)
        stanzas = [stanza for stanza in deb_stanzas((dists / 'main/binary-amd64/Packages').read_text())
                   if stanza.get('Package') == 'putgd']
        if len(stanzas) != 1 or not SAFE_PATH.match(stanzas[0].get('Filename', '')):
            raise SignerError(f'The {label} suite does not carry exactly one putgd package')
        deb = self.tree / 'apt' / label / stanzas[0]['Filename']
        origin = f'putgd-{label}-{self.channel}'
        with tempfile.TemporaryDirectory(prefix='appstream-', dir=self.config.state) as work:
            files = appstream_catalog.write_dep11(deb, origin, dists, Path(work), self.run)
        appstream_catalog.list_in_release(dists / 'Release', dists, list(files))
        self.catalogs[label] = {'origin': origin, 'package': deb.name, 'packageSha256': sha256_file(deb),
                                'files': {f'apt/{label}/dists/{self.channel}/{name}': digest for name, digest in files.items()}}

    def catalog_rpm(self, label, rpm):
        """appstream and appstream-icons in repomd.xml from the newest RPM; dnf5 files them under the repo id."""
        origin = 'putgd-' + self.channel
        with tempfile.TemporaryDirectory(prefix='appstream-', dir=self.config.state) as work:
            files = appstream_catalog.write_appstream_repodata(rpm, origin, self.rpm_dir(label), Path(work), self.run)
        self.catalogs[label] = {'origin': origin, 'package': rpm.name, 'packageSha256': sha256_file(rpm),
                                'files': {f'{RPM_LABELS[label]}/{self.channel}/{name}': digest
                                          for name, digest in files.items()}}

    def createrepo(self, label, rpm_path):
        packages = self.rpm_dir(label) / 'Packages'
        if rpm_path:
            # The header's name, not the release asset's: dnf users see this one.
            target = packages / rpm_file_name(rpm_path, self.run)
            if not target.exists():
                shutil.copy2(rpm_path, target)
        # Keep the newest few for `dnf downgrade`; older ones stay on GitHub.
        rpms = sorted(packages.glob('putgd-*.rpm'), key=lambda path: version_key(rpm_version(path.name)), reverse=True)
        for old in rpms[self.config.dnf_keep:]:
            old.unlink()
        self.run(['createrepo_c', '--quiet', '--update', '--unique-md-filenames', '--checksum', 'sha256',
                  '--no-database', str(self.rpm_dir(label))], check=True, capture_output=True, text=True)
        # createrepo_c drops the types it didn't make; the catalog describes the newest package.
        if rpms:
            self.catalog_rpm(label, rpms[0])

    def replace_rpm(self, label, signed):
        """Put a signed RPM in place of its unsigned build and regenerate the repodata."""
        target = self.rpm_dir(label) / 'Packages' / signed.name
        if not target.exists():
            raise SignerError('The staged repository has no ' + signed.name)
        target.unlink()
        shutil.copy2(signed, target)
        self.createrepo(label, None)

    def write_published(self, inputs):
        record = {'tag': inputs['tag'], 'version': inputs['version'], 'publishedAt': iso(now_utc())} if inputs else None
        (self.root / 'published.json').write_text(json.dumps(record) + '\n')


SAFE_PATH = re.compile(r'^pool/main/p/putgd/[A-Za-z0-9][A-Za-z0-9._+~-]{0,199}\.deb$')


def deb_stanzas(text):
    return [dict(re.findall(r'^([A-Za-z0-9-]+): ?(.*)$', block, re.M)) for block in text.split('\n\n') if block.strip()]


def rpm_version(filename):
    """putgd-26.1022.942~nightly-1.fc44.x86_64.rpm -> 26.1022.942-nightly; pre-#373
    putgd-0.1.1~nightly.588-1.fc44.x86_64.rpm -> 0.1.1-nightly.588."""
    match = re.match(r'^putgd-(?P<version>[0-9.]+(?:~nightly|~(?:nightly|rc)\.[0-9]+)?)-', filename)
    if not match:
        raise SignerError('Unexpected RPM file name: ' + filename)
    return match['version'].replace('~', '-')


def rpm_file_name(path, run=subprocess.run):
    result = run(['rpm', '-qp', '--nosignature', '--nodigest', '--qf', '%{NAME}-%{VERSION}-%{RELEASE}.%{ARCH}.rpm',
                  str(path)], capture_output=True, text=True, check=True)
    name = result.stdout.strip()
    if not SAFE_NAME.match(name):
        raise SignerError('Unexpected RPM header name: ' + name)
    return name


def rpm_digests(path, run=subprocess.run):
    """Header and payload digests, which signing an RPM leaves unchanged."""
    result = run(['rpm', '-qp', '--nosignature', '--qf', '%{SHA256HEADER} %{PAYLOADDIGEST}', str(path)],
                 capture_output=True, text=True, check=True)
    return result.stdout.split()


def verify_rpm(armored_key, path, run=subprocess.run):
    """True when the RPM carries a valid signature by exactly this key."""
    with tempfile.TemporaryDirectory(prefix='rpmkeys-') as database:
        run(['rpmkeys', '--dbpath', database, '--import', str(armored_key)], check=True, capture_output=True, text=True)
        result = run(['rpmkeys', '--dbpath', database, '--checksig', str(path)], capture_output=True, text=True)
    return result.returncode == 0 and result.stdout.strip().endswith('digests signatures OK')


# --- Signatures ----------------------------------------------------------------------------------------------

def minisign(config, path, trusted, run=subprocess.run):
    signature = path.with_name(path.name + '.minisig')
    run(['minisign', '-S', '-q', '-s', str(config.minisign_key), '-m', str(path), '-x', str(signature), '-t', trusted],
        check=True, capture_output=True, text=True, stdin=subprocess.DEVNULL)
    return signature


def sign_release(release, fingerprint, gnupghome, run=subprocess.run):
    """InRelease and Release.gpg over a finished Release (one that lists the DEP-11 catalog)."""
    command = ['gpg', '--batch', '--yes', '--no-tty', '--local-user', fingerprint, '--digest-algo', 'SHA512']
    env = dict(os.environ, GNUPGHOME=str(gnupghome))
    for name, mode in (('InRelease', ['--clearsign']), ('Release.gpg', ['--armor', '--detach-sign'])):
        run(command + mode + ['--output', str(release.with_name(name)), str(release)], check=True,
            capture_output=True, text=True, env=env, stdin=subprocess.DEVNULL)


def sign_detached(path, fingerprint, gnupghome, run=subprocess.run):
    run(['gpg', '--batch', '--yes', '--local-user', fingerprint, '--digest-algo', 'SHA512', '--detach-sign',
         '--output', str(path) + '.sig', str(path)], check=True,
        env=dict(os.environ, GNUPGHOME=str(gnupghome)), stdin=subprocess.DEVNULL)


def arch_aliases(workspace):
    directory = workspace.arch_dir()
    for suffix in ('', '.sig'):
        source = directory / ('putgd-' + workspace.channel + '.db.tar.gz' + suffix)
        if source.exists():
            shutil.copy2(source, directory / ('putgd-' + workspace.channel + '.db' + suffix))


def verify_gpg(keyring, signed, signature=None, run=subprocess.run):
    """True when signed (clearsigned, or with a detached signature) verifies against exactly this keyring."""
    command = ['gpgv', '--keyring', str(keyring)] + ([str(signature), str(signed)] if signature else [str(signed)])
    return run(command, capture_output=True, text=True).returncode == 0


def verify_minisign(public_key, path, signature, run=subprocess.run):
    return run(['minisign', '-V', '-q', '-p', str(public_key), '-m', str(path), '-x', str(signature)],
               capture_output=True, text=True).returncode == 0


def clearsigned_body(path):
    """The text a clearsigned InRelease covers, with dash-escaping undone."""
    lines = Path(path).read_text().split('\n')
    start = lines.index('') + 1
    end = lines.index('-----BEGIN PGP SIGNATURE-----')
    return '\n'.join(line[2:] if line.startswith('- ') else line for line in lines[start:end]) + '\n'


# --- Publishing ----------------------------------------------------------------------------------------------

def content_type(key):
    name = key.rsplit('/', 1)[-1]
    if name in ('InRelease', 'Release', 'Packages', 'SHA256SUMS'):
        return 'text/plain; charset=utf-8'
    return CONTENT_TYPES.get(Path(name).suffix, 'application/octet-stream')


def cache_control(key):
    name = key.rsplit('/', 1)[-1]
    if name.endswith(('.deb', '.rpm', '.pkg.tar.zst', '.pkg.tar.zst.sig', '.AppImage', '.AppImage.zsync')) and '/dl/' not in '/' + key:
        return IMMUTABLE
    if ('/repodata/' in key and re.match(r'^[0-9a-f]{64}-', name)):
        return IMMUTABLE
    return SHORT


def phase(key):
    """Upload order: packages, indexes, signed top-level metadata, per-release files; feeds and receipts last."""
    name = key.rsplit('/', 1)[-1]
    if name.endswith(('.deb', '.rpm', '.pkg.tar.zst', '.pkg.tar.zst.sig', '.AppImage')):
        return 0
    # The channel's .zsync permalink moves with the feed, after the image it names.
    if '/update/' in '/' + key or '/receipts/' in '/' + key or '/dl/' in '/' + key:
        return 4
    if '/releases/' in '/' + key:
        return 3
    if name.endswith(('.db.tar.gz', '.db.tar.gz.sig', '.db', '.db.sig')):
        return 2
    if name in TOP_METADATA:
        return 2
    return 1


def tree_files(tree):
    files = {}
    if tree.exists():
        for path in sorted(tree.rglob('*')):
            if path.is_file() and not path.name.endswith('.part'):
                files[path.relative_to(tree).as_posix()] = path
    return files


class Publisher:
    """Uploads a workspace tree to the bucket under a scope prefix, in phases, and tracks what it put there."""

    def __init__(self, config, scope, channel, s3, cloudfront, http=None, clock=time.time, sleep=time.sleep):
        self.config, self.prefix, self.channel = config, SCOPES[scope], channel
        self.s3, self.cloudfront = s3, cloudfront
        self.http = http or (lambda url: urllib.request.urlopen(
            urllib.request.Request(url, headers={'User-Agent': 'put.gd-pkg-signer/1', 'Cache-Control': 'no-cache'}),
            timeout=60).read())
        self.clock, self.sleep = clock, sleep
        state = config.state / 'published' / f'{scope}-{channel}.json'
        self.state_path = state
        self.state = json.loads(state.read_text()) if state.exists() else {'objects': {}, 'pending': {}}

    def save(self):
        self.state_path.parent.mkdir(parents=True, exist_ok=True)
        temporary = self.state_path.with_suffix('.tmp')
        temporary.write_text(json.dumps(self.state, indent=1, sort_keys=True) + '\n')
        temporary.replace(self.state_path)

    def upload(self, tree, phases, receipt):
        """Upload every changed file of these phases; returns changed mutable keys."""
        files = tree_files(tree)
        changed = []
        for relative, path in sorted(files.items(), key=lambda item: (phase(item[0]), item[0])):
            if phase(relative) not in phases:
                continue
            key = self.prefix + relative
            digest = sha256_file(path)
            policy = cache_control(key)
            policies = self.state.setdefault('cache_control', {})
            # Migrate existing mutable objects to the short TTL even if their bytes
            # are unchanged. Record each successful header update for safe retries.
            if self.state['objects'].get(key) == digest and (
                    policy == IMMUTABLE or policies.get(key) == policy):
                continue
            with open(path, 'rb') as body:
                self.s3.put_object(Bucket=self.config.bucket, Key=key, Body=body, ContentType=content_type(key),
                                   CacheControl=cache_control(key))
            self.state['objects'][key] = digest
            policies[key] = policy
            self.state['pending'].pop(key, None)
            self.save()
            receipt['s3']['uploaded'].append({'key': key, 'sha256': digest})
            if cache_control(key) != IMMUTABLE:
                changed.append(key)
        return changed

    def retire(self, tree, receipt):
        """Mark objects that left the tree; delete those gone for longer than delete_after."""
        present = {self.prefix + relative for relative in tree_files(tree)}
        moment = self.clock()
        for key in sorted(set(self.state['objects']) - present):
            self.state['pending'].setdefault(key, moment)
        due = [key for key, since in sorted(self.state['pending'].items()) if moment - since >= self.config.delete_after]
        for key in due:
            self.s3.delete_object(Bucket=self.config.bucket, Key=key)
            self.state['objects'].pop(key, None)
            self.state.get('cache_control', {}).pop(key, None)
            self.state['pending'].pop(key)
            receipt['s3']['deleted'].append(key)
        self.save()
        return due

    def readback(self, tree, relatives, receipt):
        """Fetch each file through the CDN until it matches the local bytes."""
        deadline = self.clock() + self.config.readback_timeout
        for relative in relatives:
            expected = sha256_file(tree / relative)
            url = f'{self.config.base_url}/{self.prefix}{relative}'
            while True:
                try:
                    served = hashlib.sha256(self.http(url)).hexdigest()
                except Exception:  # retried until the deadline
                    served = None
                if served == expected:
                    receipt['readback'].append({'url': url, 'sha256': expected})
                    break
                if self.clock() > deadline:
                    raise SignerError('The CDN does not serve the new ' + relative)
                self.sleep(15)


def staged_rpms(manifest):
    """RPM label -> the staged RPM; schema 2 stages carry one fedora44 RPM as 'rpm'."""
    if manifest['schemaVersion'] >= 3:
        return manifest['rpms']
    return {'fedora44': manifest['rpm']} if manifest.get('rpm') else {}


def readback_files(workspace):
    files = [f'apt/{label}/dists/{workspace.channel}/{name}' for label in DEB_LABELS
             for name in ('InRelease', 'main/binary-amd64/Packages')]
    # Empty suites (no package yet) carry no catalog.
    catalogs = [f'apt/{label}/dists/{workspace.channel}/{appstream_catalog.DEP11}/{appstream_catalog.COMPONENTS}'
                for label in DEB_LABELS]
    files += [relative for relative in catalogs if (workspace.tree / relative).exists()]
    files += [str(p.relative_to(workspace.tree)) for p in workspace.arch_dir().glob('*.db*')]
    # A repository added after this workspace's last package (an AppImage-only lab release) has no repodata yet.
    repomds = [f'{directory}/{workspace.channel}/repodata/repomd.xml' for directory in RPM_LABELS.values()]
    return files + [relative for relative in repomds if (workspace.tree / relative).exists()]


def aws_clients(config):
    import boto3  # only the signer host needs it
    session = boto3.Session(profile_name=config.aws_profile)
    return session.client('s3'), session.client('cloudfront')


# --- Runs ----------------------------------------------------------------------------------------------------

def new_receipt(inputs, scope):
    return {'schemaVersion': 1, 'tag': inputs['tag'] if inputs else None, 'channel': None, 'scope': scope,
            'startedAt': iso(now_utc()), 'finishedAt': None, 'result': 'running',
            'source': {}, 'inputs': [], 'rpm': [], 'catalog': {}, 'signatures': [], 's3': {'uploaded': [], 'deleted': []},
            'invalidations': [], 'readback': [], 'feed': None, 'error': None}


def write_receipt(config, receipt, name):
    directory = config.state / 'receipts' / receipt['scope']
    directory.mkdir(parents=True, exist_ok=True)
    path = directory / (name + '.json')
    path.write_text(json.dumps(receipt, indent=1) + '\n')
    return path


class Signer:
    def __init__(self, config, github=None, clients=None, run=subprocess.run, log=print, http=None):
        self.config, self.run, self.log, self.http = config, run, log, http
        self.github = github or GitHub(config.repository)
        self._clients = clients

    def clients(self):
        if self._clients is None:
            self._clients = aws_clients(self.config)
        return self._clients

    def workspace(self, scope, channel, name='current'):
        return Workspace(self.config.state / 'workspaces' / scope / channel / name, channel, self.config, self.run)

    def stage_root(self, scope, tag):
        return self.config.state / 'stage' / scope / 'stable' / (tag or 'empty')

    # Nightly (and, after signing, stable) publication shares this path.
    def build_next(self, scope, channel, inputs, receipt, root=None):
        current = self.workspace(scope, channel)
        workspace = Workspace(root or current.root.with_name('next'), channel, self.config, self.run)
        clone_workspace(current.root, workspace.root)
        workspace.prepare()
        keys = workspace.tree / 'keys'
        keys.mkdir(exist_ok=True)
        for key_channel in CHANNELS:
            shutil.copy2(self.config.keys / ('putgd-' + key_channel + '.asc'), keys / ('putgd-' + key_channel + '.asc'))
        if inputs is None:
            workspace.export_empty()
            return workspace
        if inputs['packages']:
            rpms = {label: inputs['packages'][label] for label in RPM_LABELS if label in inputs['packages']}
            if self.config.rpm_sign and channel == 'nightly':
                with tempfile.TemporaryDirectory(prefix='rpmsign-', dir=self.config.state) as directory:
                    signed = {}
                    for label, rpm in rpms.items():
                        (Path(directory) / label).mkdir()
                        signed[label] = self.rpm_signed_copy(label, rpm, Path(directory) / label, receipt)
                    workspace.include(inputs, signed)
            else:
                workspace.include(inputs, {label: rpm['path'] for label, rpm in rpms.items()})
            receipt['catalog'].update(workspace.catalogs)
        elif not (workspace.tree / 'apt' / DEB_LABELS[0] / 'dists' / channel / 'Release').exists():
            # An AppImage-only lab release on a fresh lab scope still gets (empty) signed repositories.
            workspace.export_empty()
        sums = workspace.tree / 'releases' / inputs['tag'] / 'SHA256SUMS'
        sums.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(inputs['sumsPath'], sums)
        if inputs.get('appimage'):
            self.mirror_appimage(workspace, inputs)
        feed = workspace.tree / 'update' / 'v1' / f'{channel}.json'
        feed.parent.mkdir(parents=True, exist_ok=True)
        document = update_feed.feed(channel, inputs['release'], inputs['sums'], iso(now_utc()))
        update_feed.check_feed(document)
        feed.write_text(json.dumps(document, indent=2) + '\n')
        return workspace

    def mirror_appimage(self, workspace, inputs):
        """The release's AppImage and .zsync under releases/<tag>/, and the channel's .zsync permalink
        (dl/<channel>/appimage.zsync, served at app.put.gd) naming it; older images beyond appimage_keep go."""
        appimage = inputs['appimage']
        release = workspace.tree / 'releases' / inputs['tag']
        for entry in (appimage, appimage['zsync']):
            target = release / entry['name']
            target.parent.mkdir(parents=True, exist_ok=True)
            if target.exists():
                target.unlink()
            try:
                os.link(entry['path'], target)
            except OSError:  # the lab's assets may sit on another file system
                shutil.copy2(entry['path'], target)
        permalink = workspace.tree / 'dl' / workspace.channel / 'appimage.zsync'
        permalink.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(appimage['zsync']['path'], permalink)
        images = sorted((path for path in (workspace.tree / 'releases').glob('v*/putgd-*-x86_64.AppImage')),
                        key=lambda path: version_key(path.parent.name[1:]), reverse=True)
        for old in images[self.config.appimage_keep:]:
            old.unlink()
            old.with_name(old.name + '.zsync').unlink(missing_ok=True)

    def rpm_signed_copy(self, label, rpm, directory, receipt):
        target = directory / rpm_file_name(rpm['path'], self.run)
        shutil.copy2(rpm['path'], target)
        self.run(['rpmsign', '--define', '_gpg_name ' + self.config.nightly_fingerprint, '--define',
                  '_gpg_path ' + str(self.config.gnupghome), '--addsign', str(target)], check=True,
                 capture_output=True, text=True, env=dict(os.environ, GNUPGHOME=str(self.config.gnupghome)))
        self.check_signed_rpm(label, rpm, target, self.config.keys / 'putgd-nightly.asc', self.config.nightly_fingerprint,
                              receipt)
        return target

    def check_signed_rpm(self, label, rpm, signed, armored_key, fingerprint, receipt):
        """The signed RPM is the GitHub build plus a signature by this channel's key, nothing else."""
        if rpm_digests(signed, self.run) != rpm_digests(rpm['path'], self.run):
            raise SignerError('The signed RPM is not the GitHub build: ' + rpm['name'])
        if not verify_rpm(armored_key, signed, self.run):
            raise SignerError('The RPM signature does not verify against the channel key: ' + rpm['name'])
        receipt['rpm'].append({'label': label, 'asset': rpm['name'], 'file': signed.name, 'githubSha256': rpm['sha256'],
                               'repoSha256': sha256_file(signed), 'signedWith': fingerprint})

    def record_inputs(self, receipt, inputs):
        receipt['channel'] = inputs['channel']
        receipt['source'] = {'kind': inputs['source'], 'repository': self.config.repository, 'commit': inputs['commit'],
                             'checks': inputs['checks']}
        receipt['inputs'] = [{'label': label, 'name': package['name'], 'sha256': package['sha256'],
                              'size': package['size'], 'checks': package['checks']}
                             for label, package in sorted(inputs['packages'].items())]
        if inputs.get('appimage'):
            appimage = inputs['appimage']
            receipt['inputs'] += [{'label': 'appimage', 'name': appimage['name'], 'sha256': appimage['sha256'],
                                   'size': appimage['size'], 'checks': appimage['checks']},
                                  {'label': 'appimage-zsync', 'name': appimage['zsync']['name'], 'sha256': appimage['zsync']['sha256'],
                                   'size': appimage['zsync']['size'], 'checks': ['SHA256SUMS', 'URL ' + appimage['zsync']['url']]}]

    def sign_nightly(self, workspace, inputs, receipt):
        signed = []
        for label in DEB_LABELS:
            release = workspace.dists(label) / 'Release'
            if not release.exists():
                raise SignerError('reprepro wrote no Release for ' + label)
            sign_release(release, self.config.nightly_fingerprint, self.config.gnupghome, self.run)
            signed += [release.with_name('InRelease'), release.with_name('Release.gpg')]
        for path in sorted(workspace.arch_dir().glob('*')):
            if path.name.endswith(('.pkg.tar.zst', '.db.tar.gz')):
                sign_detached(path, self.config.nightly_fingerprint, self.config.gnupghome, self.run)
                if not verify_gpg(self.config.keys / 'putgd-nightly.gpg', path, path.with_name(path.name + '.sig'), self.run):
                    raise SignerError('Invalid pacman signature: ' + path.name)
                receipt['signatures'].append({'file': str(path.relative_to(workspace.tree)) + '.sig', 'kind': 'openpgp', 'key': self.config.nightly_fingerprint})
        arch_aliases(workspace)
        extra = []
        if inputs:
            trusted = f'put.gd {inputs["tag"]} {workspace.channel}'
            extra.append(minisign(self.config, workspace.tree / 'releases' / inputs['tag'] / 'SHA256SUMS', trusted, self.run))
            extra.append(minisign(self.config, workspace.tree / 'update' / 'v1' / f'{workspace.channel}.json', trusted, self.run))
        keyring = self.config.keys / 'putgd-nightly.gpg'
        for path in signed:
            # (signed file, detached signature); InRelease carries its own.
            pair = {'InRelease': (path, None), 'Release.gpg': (path.with_name('Release'), path)}[path.name]
            if not verify_gpg(keyring, *pair, run=self.run):
                raise SignerError('A signature does not verify against the nightly key: ' + path.name)
            receipt['signatures'].append({'file': (pair[1] or pair[0]).relative_to(workspace.tree).as_posix(),
                                          'kind': 'openpgp', 'key': self.config.nightly_fingerprint})
        for entry in receipt['rpm']:
            receipt['signatures'].append({'file': f'{RPM_LABELS[entry["label"]]}/{workspace.channel}/Packages/{entry["file"]}',
                                          'kind': 'rpm', 'key': entry['signedWith']})
        for path in extra:
            receipt['signatures'].append({'file': path.relative_to(workspace.tree).as_posix(), 'kind': 'minisign',
                                          'key': 'nightly'})

    def publish(self, scope, workspace, receipt, readback=()):
        """Upload, read back after cache expiry, then the feed and receipt; swap the workspace in on success."""
        s3, cloudfront = self.clients()
        publisher = Publisher(self.config, scope, workspace.channel, s3, cloudfront, http=self.http)
        publisher.upload(workspace.tree, {0, 1, 2, 3}, receipt)
        publisher.readback(workspace.tree, readback_files(workspace) + list(readback), receipt)
        # The existing readback deadline also covers the previous five-minute TTL
        # during migration. Never advance the feed before CDN metadata matches.
        publisher.upload(workspace.tree, {4}, receipt)
        feed = workspace.tree / 'update' / 'v1' / f'{workspace.channel}.json'
        if feed.exists():
            receipt['feed'] = {'key': SCOPES[scope] + f'update/v1/{workspace.channel}.json', 'sha256': sha256_file(feed)}
        current = self.workspace(scope, workspace.channel)
        retired = current.root.with_name('previous')
        if retired.exists():
            shutil.rmtree(retired)
        if current.root.exists():
            current.root.rename(retired)
        # The first stable publication comes from its stage, outside workspaces/.
        current.root.parent.mkdir(parents=True, exist_ok=True)
        workspace.root.rename(current.root)
        shutil.rmtree(retired, ignore_errors=True)
        publisher.retire(current.tree, receipt)
        return publisher

    def finish(self, scope, receipt, name, publisher=None):
        receipt['finishedAt'] = iso(now_utc())
        path = write_receipt(self.config, receipt, name)
        if publisher and receipt['result'] == 'published':
            s3, _ = self.clients()
            key = SCOPES[scope] + f'receipts/{name}.json'
            s3.put_object(Bucket=self.config.bucket, Key=key, Body=path.read_bytes(), ContentType='application/json',
                          CacheControl=SHORT)
        self.log(json.dumps({'receipt': str(path), 'tag': receipt['tag'], 'result': receipt['result'],
                             'error': receipt['error']}))
        return path

    def publish_nightly(self, scope, inputs):
        receipt = new_receipt(inputs, scope)
        publisher = None
        try:
            self.record_inputs(receipt, inputs)
            workspace = self.build_next(scope, 'nightly', inputs, receipt)
            self.sign_nightly(workspace, inputs, receipt)
            appimage = inputs.get('appimage')
            publisher = self.publish(scope, workspace, receipt,
                                     [f'releases/{inputs["tag"]}/{appimage["zsync"]["name"]}'] if appimage else ())
            self.workspace(scope, 'nightly').write_published(inputs)
            receipt['result'] = 'published'
        except Exception as error:
            receipt['result'], receipt['error'] = 'failed', f'{type(error).__name__}: {error}'
            self.finish(scope, receipt, inputs['tag'] + '.failed')
            raise
        return self.finish(scope, receipt, inputs['tag'], publisher)

    # Stable: stage here, sign on the workstation, publish after checking the signatures.
    def stage_stable(self, scope, inputs):
        stage = self.stage_root(scope, inputs['tag'] if inputs else None)
        if (stage / 'manifest.json').exists():
            return stage
        receipt = new_receipt(inputs, scope)
        if inputs:
            self.record_inputs(receipt, inputs)
        else:
            receipt['channel'] = 'stable'
        stage.mkdir(parents=True, exist_ok=True)
        workspace = self.build_next(scope, 'stable', inputs, receipt, root=stage / 'workspace')
        if inputs is None:
            feed = workspace.tree / 'update' / 'v1' / 'stable.json'
            feed.parent.mkdir(parents=True, exist_ok=True)
            document = update_feed.feed('stable', None, {}, iso(now_utc()))
            update_feed.check_feed(document)
            feed.write_text(json.dumps(document, indent=2) + '\n')
        to_sign = {'clearsign': [f'apt/{label}/dists/stable/Release' for label in DEB_LABELS],
                   'minisign': ['update/v1/stable.json'] + ([f'releases/{inputs["tag"]}/SHA256SUMS'] if inputs else [])}
        to_sign['detached'] = [str(p.relative_to(workspace.tree)) for p in workspace.arch_dir().glob('*.db.tar.gz')]
        check = {'packages': [f'apt/{label}/dists/stable/main/binary-amd64/Packages' for label in DEB_LABELS]}
        # The workstation downloads these RPMs from GitHub itself, signs them and returns them.
        rpms = {}
        for label in RPM_LABELS:
            package = (inputs or {}).get('packages', {}).get(label)
            if package:
                rpms[label] = {'asset': package['name'], 'sha256': package['sha256'],
                               'file': rpm_file_name(package['path'], self.run)}
                shutil.copy2(package['path'], stage / f'unsigned-{label}.rpm')
        manifest = {'schemaVersion': 3, 'scope': scope, 'tag': inputs['tag'] if inputs else None,
                    'stableFingerprint': self.config.stable_fingerprint, 'sign': to_sign, 'check': check, 'rpms': rpms,
                    'pacman': ({'asset': inputs['packages']['archlinux']['name'], 'sha256': inputs['packages']['archlinux']['sha256']} if inputs and 'archlinux' in inputs['packages'] else None),
                    'sha256': {relative: sha256_file(workspace.tree / relative)
                               for group in (to_sign, check) for paths in group.values() for relative in paths},
                    'stagedAt': iso(now_utc())}
        (stage / 'signatures').mkdir(exist_ok=True)
        (stage / 'receipt.json').write_text(json.dumps(receipt, indent=1) + '\n')
        (stage / 'manifest.json').write_text(json.dumps(manifest, indent=1) + '\n')
        self.log(json.dumps({'staged': str(stage), 'tag': manifest['tag'],
                             'next': 'python3 tools/releases/sign_stable.py on the workstation'}))
        return stage

    def stable_signed(self, stage):
        manifest = json.loads((stage / 'manifest.json').read_text())
        signatures = stage / 'signatures'
        wanted = ([relative + suffix for relative in manifest['sign']['clearsign'] for suffix in ('.InRelease', '.gpg')]
                  + [relative + '.minisig' for relative in manifest['sign']['minisign']]
                  + [rpm['file'] for rpm in staged_rpms(manifest).values()]
                  + [r + '.sig' for r in manifest['sign'].get('detached', [])]
                  + ([manifest['pacman']['asset'] + '.sig'] if manifest.get('pacman') else []))
        return all((signatures / name.replace('/', '__')).is_file() for name in wanted)

    def publish_stable(self, scope, stage):
        manifest = json.loads((stage / 'manifest.json').read_text())
        receipt = json.loads((stage / 'receipt.json').read_text())
        workspace = Workspace(stage / 'workspace', 'stable', self.config, self.run)
        signatures = stage / 'signatures'
        keyring = self.config.keys / 'putgd-stable.gpg'
        public = self.config.keys / 'putgd-stable.minisign.pub'
        name = manifest['tag'] or 'stable-empty'
        publisher = None
        try:
            for relative, digest in manifest['sha256'].items():
                if sha256_file(workspace.tree / relative) != digest:
                    raise SignerError('Staged file changed after staging: ' + relative)
            for relative in manifest['sign']['clearsign']:
                release = workspace.tree / relative
                inrelease = signatures / (relative.replace('/', '__') + '.InRelease')
                detached = signatures / (relative.replace('/', '__') + '.gpg')
                if not verify_gpg(keyring, inrelease, None, self.run) or clearsigned_body(inrelease) != release.read_text():
                    raise SignerError('InRelease does not verify against the stable key: ' + relative)
                if not verify_gpg(keyring, release, detached, self.run):
                    raise SignerError('Release.gpg does not verify against the stable key: ' + relative)
                shutil.copy2(inrelease, release.with_name('InRelease'))
                shutil.copy2(detached, release.with_name('Release.gpg'))
                receipt['signatures'] += [{'file': relative.rsplit('/', 1)[0] + '/' + file, 'kind': 'openpgp',
                                           'key': self.config.stable_fingerprint} for file in ('InRelease', 'Release.gpg')]
            for relative in manifest['sign'].get('detached', []):
                path = workspace.tree / relative
                signature = signatures / (relative.replace('/', '__') + '.sig')
                if not verify_gpg(keyring, path, signature, self.run):
                    raise SignerError('Invalid stable pacman db signature')
                shutil.copy2(signature, str(path) + '.sig')
                receipt['signatures'].append({'file': relative + '.sig', 'kind': 'openpgp', 'key': self.config.stable_fingerprint})
            if manifest.get('pacman'):
                path = workspace.arch_dir() / manifest['pacman']['asset']
                signature = signatures / (path.name + '.sig')
                if sha256_file(path) != manifest['pacman']['sha256'] or not verify_gpg(keyring, path, signature, self.run):
                    raise SignerError('Invalid stable pacman package signature')
                shutil.copy2(signature, str(path) + '.sig')
                receipt['signatures'].append({'file': str(path.relative_to(workspace.tree)) + '.sig', 'kind': 'openpgp', 'key': self.config.stable_fingerprint})
            arch_aliases(workspace)
            for label, rpm in staged_rpms(manifest).items():
                signed = signatures / rpm['file']
                # Stages made before Fedora 45 had a build kept their one RPM as unsigned.rpm.
                staged = stage / (f'unsigned-{label}.rpm' if manifest['schemaVersion'] >= 3 else 'unsigned.rpm')
                unsigned = {'name': rpm['asset'], 'sha256': rpm['sha256'], 'path': staged}
                if sha256_file(unsigned['path']) != unsigned['sha256']:
                    raise SignerError('The staged unsigned RPM changed after staging: ' + rpm['asset'])
                self.check_signed_rpm(label, unsigned, signed, self.config.keys / 'putgd-stable.asc',
                                      self.config.stable_fingerprint, receipt)
                workspace.replace_rpm(label, signed)
                receipt.setdefault('catalog', {}).update(workspace.catalogs)
                receipt['signatures'].append({'file': f'{RPM_LABELS[label]}/stable/Packages/{signed.name}',
                                              'kind': 'rpm', 'key': self.config.stable_fingerprint})
            for relative in manifest['sign']['minisign']:
                signature = signatures / (relative.replace('/', '__') + '.minisig')
                if not verify_minisign(public, workspace.tree / relative, signature, self.run):
                    raise SignerError('minisign signature does not verify against the stable key: ' + relative)
                shutil.copy2(signature, workspace.tree / (relative + '.minisig'))
                receipt['signatures'].append({'file': relative + '.minisig', 'kind': 'minisign', 'key': 'stable'})
            publisher = self.publish(scope, workspace, receipt)
            self.workspace(scope, 'stable').write_published(
                {'tag': manifest['tag'], 'version': manifest['tag'][1:]} if manifest['tag'] else None)
            receipt['result'] = 'published'
            shutil.rmtree(stage)
        except Exception as error:
            receipt['result'], receipt['error'] = 'failed', f'{type(error).__name__}: {error}'
            self.finish(scope, receipt, name + '.failed')
            raise
        return self.finish(scope, receipt, name, publisher)

    def retire_only(self, scope):
        """Delete objects whose grace period ended, without publishing anything."""
        for channel in CHANNELS:
            current = self.workspace(scope, channel)
            if not current.root.exists():
                continue
            s3, cloudfront = self.clients()
            receipt = new_receipt(None, scope)
            deleted = Publisher(self.config, scope, channel, s3, cloudfront).retire(current.tree, receipt)
            if deleted:
                receipt.update(channel=channel, result='retired')
                self.finish(scope, receipt, f'retire-{channel}-{int(time.time())}')

    def run_once(self):
        """One timer run against the live scope."""
        releases = self.github.releases()
        newest = {}
        for release in releases:
            try:
                channel = repo_channel(release['tag_name'])
            except ValueError:
                continue
            if channel and (channel not in newest or version_key(release['tag_name'][1:]) >
                            version_key(newest[channel]['tag_name'][1:])):
                newest[channel] = release
        done = []
        nightly = newest.get('nightly')
        published = self.workspace('live', 'nightly').published()
        if nightly and (not published or version_key(nightly['tag_name'][1:]) > version_key(published['version'])):
            workdir = self.config.state / 'downloads' / nightly['tag_name']
            try:
                inputs = verify_release(nightly, self.github, workdir, self.run)
            except Exception as error:
                receipt = new_receipt({'tag': nightly['tag_name']}, 'live')
                receipt.update(channel='nightly', result='rejected', error=f'{type(error).__name__}: {error}')
                self.finish('live', receipt, nightly['tag_name'] + '.failed')
                raise
            self.publish_nightly('live', inputs)
            shutil.rmtree(workdir, ignore_errors=True)
            done.append(nightly['tag_name'])
        stable = newest.get('stable')
        published = self.workspace('live', 'stable').published()
        if stable and (not published or version_key(stable['tag_name'][1:]) > version_key(published['version'])):
            stage = self.stage_root('live', stable['tag_name'])
            if not (stage / 'manifest.json').exists():
                inputs = verify_release(stable, self.github, self.config.state / 'downloads' / stable['tag_name'], self.run)
                self.stage_stable('live', inputs)
            elif self.stable_signed(stage):
                self.publish_stable('live', stage)
                done.append(stable['tag_name'])
        empty = self.stage_root('live', None)
        if (empty / 'manifest.json').exists() and self.stable_signed(empty):
            self.publish_stable('live', empty)
            done.append('stable-empty')
        self.retire_only('live')
        return done


def default_config_path():
    return Path(os.path.expanduser('~/.config/putgd-signer/signer.json'))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--config', type=Path, default=default_config_path())
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('run', help='poll GitHub and publish (the timer runs this)')
    local = commands.add_parser('publish-local', help='publish locally built, tagged nightly packages (lab scope)')
    local.add_argument('--tag', required=True)
    local.add_argument('--assets', type=Path, required=True)
    local.add_argument('--scope', choices=['lab'], default='lab')
    commands.add_parser('init-stable', help='stage empty stable repositories for the workstation to sign')
    commands.add_parser('status', help='print what each scope and channel carries')
    arguments = parser.parse_args(argv)
    config = Config.load(arguments.config)
    config.state.mkdir(parents=True, exist_ok=True)
    with open(config.state / 'lock', 'w') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print(json.dumps({'skipped': 'another signer run holds the lock'}))
            return 0
        signer = Signer(config)
        if arguments.command == 'run':
            print(json.dumps({'published': signer.run_once()}))
        elif arguments.command == 'publish-local':
            published = signer.workspace(arguments.scope, 'nightly').published()
            if published and version_key(arguments.tag[1:]) <= version_key(published['version']):
                raise SignerError('The lab repository already carries ' + published['version'])
            signer.publish_nightly(arguments.scope, local_inputs(arguments.tag, arguments.assets,
                                                                 base=config.base_url + '/' + SCOPES[arguments.scope]))
        elif arguments.command == 'init-stable':
            if signer.workspace('live', 'stable').root.exists():
                raise SignerError('The stable repositories already exist')
            signer.stage_stable('live', None)
        else:
            status = {scope: {channel: signer.workspace(scope, channel).published() for channel in CHANNELS}
                      for scope in SCOPES}
            status['staged'] = sorted(str(path.parent.relative_to(config.state))
                                      for path in (config.state / 'stage').rglob('manifest.json'))
            print(json.dumps(status, indent=1))
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (SignerError, ValueError, subprocess.CalledProcessError) as error:
        detail = error.stderr.strip()[-500:] if isinstance(error, subprocess.CalledProcessError) and error.stderr else ''
        print(json.dumps({'error': f'{type(error).__name__}: {error}', 'detail': detail}), file=sys.stderr)
        sys.exit(1)
