"""Verified release downloads for the desktop-independent check in feeds.py."""
import json
import os
from pathlib import Path
import shutil
import urllib.request
import uuid

if __name__ == '__main__':
    raise SystemExit('Desktop map runs have been retired.')

from tools.lab import desktop_lock, nightly_desktops as nightly  # noqa: E402
from tools.lab.map_suite.api import CouldntRun  # noqa: E402

REPOSITORY = 'putgd/put.gd-desktop'
BASE = Path(os.environ.get('PUTGD_MAP_SUITE_BASE', Path.home().resolve() / 'work/map-suite'))


def read(path):
    return json.loads(Path(path).read_text(encoding='utf-8'))


class PublicRelease:
    """The part of nightly_desktops.GitHub that release_assets() needs, without a token."""
    repo = REPOSITORY

    def gh(self, *args):
        tag, name, out = args[2], args[args.index('--pattern') + 1], Path(args[args.index('--dir') + 1])
        mounted = Path('/putgd') / name
        if desktop_lock.in_container() and mounted.is_file():
            shutil.copy2(mounted, out / name)
            return
        url = 'https://github.com/%s/releases/download/%s/%s' % (self.repo, tag, name)
        with urllib.request.urlopen(url, timeout=60) as reply, (out / name).open('xb') as stream:
            shutil.copyfileobj(reply, stream, 1 << 20)


def published(tag, asset):
    """(package file, commit) of a published release's asset, checked against its SHA256SUMS."""
    kept = BASE / 'builds' / tag / asset
    if not kept.exists():
        fresh = kept.with_name(asset + '.' + uuid.uuid4().hex[:8])
        kept.parent.mkdir(parents=True, exist_ok=True)
        nightly.release_assets(PublicRelease(), tag, fresh, [{'asset': asset}])
        fresh.rename(kept)
    package = next(kept.glob('putgd-*-' + asset))
    sums = dict(reversed(line.split()) for line in (kept / 'SHA256SUMS').read_text().splitlines())
    if nightly.digest(package) != sums[package.name]:
        raise CouldntRun('the downloaded package no longer matches the release')
    return package, read(kept / 'release-builds.json')['release']['gitCommit']
