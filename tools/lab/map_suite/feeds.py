#!/usr/bin/env python3
"""The one check without a desktop: everything the update servers hand out names the same release.

  feeds.py TAG          the newest release of its channel
  feeds.py TAG --red    one byte of what the servers hand out is changed on the way: it must fail

It reads the public addresses only, as apt, dnf, pacman, an AppImage and a browser do, and checks each
signature with the channel's own public key from this repository. Needs gpgv, rpmkeys, zstd and Python's cryptography.
RUN/results.json is what results.py reads.
"""
import argparse
import base64
import datetime as dt
import gzip
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab.map_suite import results, source  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED, utc, version  # noqa: E402
from tools.lab.map_suite.guest import Failed, channel  # noqa: E402
from tools.lab.map_suite.suite import BASE, published  # noqa: E402

KEYS = ROOT / 'packaging/linux/repo/keys'
CODE = version(__file__)
APP, PKG = 'https://app.put.gd/', 'https://pkg.put.gd/'
APT, FEDORA = ('debian13', 'ubuntu24.04', 'ubuntu26.04'), ('44', '45')


def sha(data, kind='sha256'):
    return hashlib.new(kind, data).hexdigest()


def minisigned(data, signature, key):
    """The trusted comment of a minisign signature over DATA, or None when KEY did not make it."""
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
    _, first, comment, second = signature.decode().splitlines()
    packet, public = base64.b64decode(first), base64.b64decode(key.splitlines()[1])
    trusted = comment.removeprefix('trusted comment: ')
    try:
        if packet[:2] != b'ED' or packet[2:10] != public[2:10]:
            return None
        check = Ed25519PublicKey.from_public_bytes(public[10:])
        check.verify(packet[10:], hashlib.blake2b(data).digest())
        check.verify(base64.b64decode(second), packet[10:] + trusted.encode())
    except InvalidSignature:
        return None
    return trusted


class Servers:
    def __init__(self, tag, spoil=None):
        self.tag, self.channel, self.spoil, self.asked = tag, channel(tag), spoil, []

    def get(self, url, start=None):
        request = urllib.request.Request(url, headers={'Range': 'bytes=%d-%d' % (start, start + 4095)} if start is not None else {})
        try:
            with urllib.request.urlopen(request, timeout=300) as reply:
                data, status, final = reply.read(), reply.status, reply.url
        except urllib.error.HTTPError as error:
            raise Failed('%s answers %d' % (url.partition('//')[2], error.code)) from None
        except OSError:
            raise CouldntRun('the update servers could not be reached') from None
        if self.spoil and self.spoil in url:
            data = data[:-1] + bytes([data[-1] ^ 1])
        self.asked.append(dict(url=url, status=status, bytes=len(data), sha256=sha(data)))
        if start is not None and status != 206:
            raise Failed('the update server does not send parts of a file')
        if not final.startswith('https://'):
            raise Failed(url + ' ends at an address without TLS')
        return data

    def signed(self, url):
        """The bytes, once the channel's release key has signed them for this release."""
        data, signature = self.get(url), self.get(url + '.minisig')
        name = url.rpartition('/')[2]
        comment = minisigned(data, signature, (KEYS / ('putgd-%s.minisign.pub' % self.channel)).read_text())
        expect(comment is not None, 'the signature of %s is not by the %s key' % (name, self.channel))
        expect(comment == 'put.gd %s %s' % (self.tag, self.channel), 'the signature of %s is for another release' % name)
        return data

    def gpg(self, data):
        """Signed by the channel's repository key."""
        with tempfile.TemporaryDirectory(dir=BASE) as folder:
            Path(folder, 'data').write_bytes(data)
            return subprocess.run(['gpgv', '--keyring', str(KEYS / ('putgd-%s.gpg' % self.channel)), folder + '/data'],
                                  capture_output=True).returncode == 0

    def rpm(self, data):
        """The same for an RPM, in a key store that knows only this key."""
        with tempfile.TemporaryDirectory(dir=BASE) as folder:
            Path(folder, 'data.rpm').write_bytes(data)
            store = ['rpmkeys', '--define', '_dbpath ' + folder + '/keys']
            subprocess.run([*store, '--import', str(KEYS / ('putgd-%s.asc' % self.channel))], check=True, capture_output=True)
            said = subprocess.run([*store, '-Kv', folder + '/data.rpm'], capture_output=True, text=True)
            return said.returncode == 0 and re.search(r'signature.*: OK', said.stdout, re.I) is not None and 'NOT OK' not in said.stdout


def expect(condition, text):
    if not condition:
        raise Failed(text)


def check(s):
    """What the servers said about TAG, or Failed."""
    feeds = [s.signed('%supdate/v1/%s.json' % (place, s.channel)) for place in (APP, PKG)]
    release = json.loads(feeds[0])['release']
    if release['tag'] != s.tag:
        raise CouldntRun('the newest %s release is %s, not the build under test' % (s.channel, release['version']))
    expect(feeds[0] == feeds[1], 'app.put.gd and pkg.put.gd name different releases')
    mirror = '%sreleases/%s/' % (PKG, s.tag)
    sums = s.signed(mirror + 'SHA256SUMS')
    listed = {name.lstrip('*'): value for value, name in map(str.split, sums.decode().splitlines())}
    expect(set(release['assets']) == {*APT, 'archlinux', 'appimage', *('fedora' + v for v in FEDORA)}, 'the feed lists other packages')
    for target, asset in release['assets'].items():
        expect(listed.get(asset['name']) == asset['sha256'], 'the feed and the release disagree about the %s package' % target)
        data = s.get('%sdl/%s/%s' % (APP, s.channel, target))
        expect(sha(data) == asset['sha256'], 'the download link for %s gives another file' % target)
        if target == 'appimage':
            image = data
    name = release['assets']['appimage']['name']
    control = s.get(mirror + name + '.zsync')
    expect(sha(control) == listed[name + '.zsync'] == sha(s.get('%sdl/%s/appimage.zsync' % (APP, s.channel))), 'the .zsync files differ')
    head = dict(line.split(': ', 1) for line in control.split(b'\n\n', 1)[0].decode().splitlines())
    expect(head['URL'] == mirror + name and int(head['Length']) == len(image) and head['SHA-1'] == sha(image, 'sha1'),
           'the .zsync describes another AppImage')
    expect(sha(s.get(mirror + name)) == listed[name], 'the mirror holds another AppImage')
    expect(s.get(mirror + name, start=4096) == image[4096:8192], 'the mirror sends the wrong part of the AppImage')
    return dict(apt=[apt(s, target, release, listed) for target in APT], dnf=[dnf(s, version) for version in FEDORA], files=len(listed))


def apt(s, target, release, listed):
    place = '%sapt/%s/' % (PKG, target)
    suite = '%sdists/%s/' % (place, s.channel)
    head = s.get(suite + 'InRelease')
    expect(s.gpg(head), "the %s repository is not signed by the %s key" % (target, s.channel))
    sums = {line.split()[2]: line.split()[0] for line in head.decode().split('SHA256:\n', 1)[1].splitlines() if len(line.split()) == 3}

    def index(path):
        data = s.get(suite + path)
        expect(sha(data) == sums[path], 'the %s package list does not match its signature' % target)
        return data.decode()
    version, asset = s.tag[1:].replace('-', '~'), release['assets'][target]
    entries = [dict(line.split(': ', 1) for line in block.splitlines() if ': ' in line and line[0] != ' ')
               for block in index('main/binary-amd64/Packages').split('\n\n') if block.strip()]
    entry = next((e for e in entries if e['Package'] == 'putgd' and e['Version'] == version), None)
    expect(entry is not None, 'the %s repository does not have %s' % (target, version))
    expect(entry['SHA256'] == asset['sha256'] == sha(s.get(place + entry['Filename'])), 'the %s repository has another package' % target)
    catalog = index('main/dep11/Components-amd64.yml')
    expect('ID: gd.put.Putgd' in catalog and version in catalog, "the %s software catalogue does not name %s" % (target, version))
    return dict(target=target, version=version)


def dnf(s, version):
    place = '%srpm/fedora/%s/x86_64/%s/' % (PKG, version, s.channel)
    listed = ET.fromstring(s.get(place + 'repodata/repomd.xml'))    # unsigned on purpose (docs/release/package-repositories.md)

    def index(kind):
        entry = listed.find('.//{*}data[@type="%s"]' % kind)
        data = s.get(place + entry.find('{*}location').get('href'))
        expect(sha(data) == entry.findtext('{*}checksum'), 'the Fedora %s package list does not match its index' % version)
        return subprocess.run(['zstd', '-dc'], input=data, capture_output=True, check=True).stdout if data[:4] == b'(\xb5/\xfd' else \
            gzip.GzipFile(fileobj=io.BytesIO(data)).read()
    wanted = s.tag[1:].replace('-', '~')
    entry = next((p for p in ET.fromstring(index('primary')) if p.findtext('{*}name') == 'putgd'
                  and p.find('{*}version').get('ver') == wanted), None)
    expect(entry is not None, 'the Fedora %s repository does not have %s' % (version, wanted))
    package = s.get(place + entry.find('{*}location').get('href'))
    expect(sha(package) == entry.findtext('{*}checksum'), 'the Fedora %s repository has another package' % version)
    expect(s.rpm(package), 'the Fedora %s package is not signed by the %s key' % (version, s.channel))
    catalog = index('appstream').decode()
    expect('gd.put.Putgd' in catalog and wanted in catalog, 'the Fedora %s software catalogue does not name %s' % (version, wanted))
    return dict(fedora=version, version=wanted)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('tag')
    parser.add_argument('--red', action='store_true')
    args = parser.parse_args(argv)
    try:
        commit = published(args.tag, 'x86_64.AppImage')[1]
    except CouldntRun as error:     # without the release there is no result to keep
        print(json.dumps({'result': COULDNT_RUN, 'reason': str(error)}))
        return 75
    folder = BASE / 'runs' / ('%s-feeds-%s' % (dt.datetime.now(dt.timezone.utc).strftime('%Y%m%dT%H%M%SZ'), uuid.uuid4().hex[:4]))
    (folder / 'feeds').mkdir(parents=True, mode=0o700)
    (folder / 'run.json').write_text(json.dumps(dict(tag=args.tag, commit=commit, mode='physical', red=args.red, started=utc())))
    started = time.monotonic()
    servers = Servers(args.tag, '/ubuntu26.04/dists/%s/main/binary-amd64/Packages' % channel(args.tag) if args.red else None)
    found, made_by = {}, {}
    try:
        made_by = source.now()
        found = check(servers)
        result, reason = PASSED, 'Both feeds, every download link, the AppImage mirror and the apt and dnf repositories have %s, correctly signed.' % args.tag[1:]
    except Failed as error:
        result, reason = FAILED, str(error)
    except CouldntRun as error:
        result, reason = COULDNT_RUN, str(error)
    (folder / 'feeds/servers.json').write_text(json.dumps(dict(found=found, asked=servers.asked), indent=1))
    done = dict(recipe='update.feeds-agree', interactions=[], checks=['update.feeds-agree'], result=result, reason=results.sentence(reason),
                at=utc(), seconds=round(time.monotonic() - started), evidence='feeds', code=CODE, source=made_by)
    (folder / 'results.json').write_text(json.dumps(dict(results=[done]), indent=1))
    print('%s %s: %s\n%s' % (result, done['recipe'], done['reason'], folder))
    return 0 if result == (FAILED if args.red else PASSED) else 1


if __name__ == '__main__':
    raise SystemExit(main())
