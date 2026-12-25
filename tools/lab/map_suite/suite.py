#!/usr/bin/env python3
"""Run the map's checks of one published build on one desktop. Run it on a builder.

  suite.py run TAG --desktop aurora-kde-wayland                     every recipe that can pass
  suite.py run TAG --desktop ID --recipes 'history.*,editor'        by recipe, interaction or lane
  suite.py run TAG --desktop ID --missing-since 7                   what the map has no newer result for
  suite.py run --resume RUN                                         carry on where a run stopped
  suite.py run TAG --desktop ID --recipes NAME --red                break the real thing: it must fail
  suite.py run TAG --desktop ubuntu-gnome-wayland --guest           in a virtual machine of that desktop (machine.py)
  suite.py send-catalog TAG HOST                                    from a machine signed in to GitHub

The machine's own desktop is used, under its desktop lock, with a private put.gd profile; with --guest it is
left alone, and one virtual machine serves the recipes. The
package comes from the public release and must match its SHA256SUMS. The UI catalog is a build
artifact GitHub only gives to signed-in users: a copy already on the builder is used, and
`send-catalog` puts one there without giving the builder a token.

Every recipe runs in a process of its own, so one that breaks, hangs or loses its session can't
change the next. RUN/results.json is written after each one. A recipe listed in parked.json is known
not to run there and is not started, unless --parked asks for it. When two
recipes in a row can't run for the same reason the batch stops, and --resume starts with those two.
Nothing here gates a release.
"""
import argparse
import contextlib
import ast
from contextlib import contextmanager
import datetime as dt
import fnmatch
import hashlib
import inspect
import io
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import stat
import subprocess
import sys
import textwrap
import threading
import time
import tomllib
import urllib.request
import uuid
import zipfile

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab import desktop_lock, lab, nightly_desktops as nightly  # noqa: E402
from tools.lab.map_suite import guard, proof, results, source  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, DRIVER, FAILED, PASSED, recipe_version, utc  # noqa: E402

REPOSITORY = 'putgd/put.gd-desktop'
HOME = Path.home().resolve()
BASE = Path(os.environ.get('PUTGD_MAP_SUITE_BASE', HOME / 'work/map-suite'))   # round.py keeps its own
READER_KEPT = HOME / 'work/map-suite/reader.json'   # the desktop's own settings during a check: one file for every BASE
VNC_PORTS = {'f44': 5901}                    # docs/lab/remote-builders.md; 5900 everywhere else
APPIMAGE = 'x86_64.AppImage'
NEEDS = dict(need_disk_gib=1, need_ram_gib=2, max_output_gib=1)   # of one recipe; guard.py keeps the rest free
LOAD_WAIT = 1200                             # how long a recipe waits for a busy machine to calm down
SETUP_SECONDS = 180                          # a recipe's own limit covers neither its session's start nor its end
PARKED = Path(__file__).with_name('parked.json')
PYTHON = shutil.which('python3')              # before the suite puts its own first; NixOS has none in /usr/bin
SHORT = Path('/var/tmp/ms')                  # Hyprland's socket path must fit in 107 bytes with the folder before it
COVERAGE = ROOT / 'tools/lab/surface_map/coverage'


def read(path):
    return json.loads(Path(path).read_text(encoding='utf-8'))


# ------------------------------------------------------------------ the published build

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


def catalog(tag, commit, given=None):
    places = [given] if given else [BASE / 'builds' / tag / 'catalog', *HOME.glob('nd/inputs/%s-*/artifacts/catalog' % tag)]
    for place in places:
        try:
            build = read(place / 'manifest.json')['build']
        except (OSError, ValueError, KeyError):
            continue
        if build['gitCommit'] == commit and build['dirty'] is False:
            return place
    raise CouldntRun('no UI catalog of this build here; run send-catalog %s from a machine signed in to GitHub' % tag)


def fetch_catalog(tag):
    """The catalog, fetched with this machine's GitHub login."""
    out = ROOT / 'work/map-suite' / ('catalog-' + tag)
    if not (out / 'manifest.json').exists():
        def gh(*args):
            return subprocess.run(['gh', *args], check=True, capture_output=True, text=True).stdout
        github = argparse.Namespace(repo=REPOSITORY, gh=gh, api=lambda path: json.loads(gh('api', path)))
        nightly.catalog(github, nightly.tag_commit(github, tag), out)
    return out


def send_catalog(tag, host):
    """Unpack the catalog on HOST. The GitHub login stays here."""
    out = fetch_catalog(tag)
    target = 'work/map-suite/builds/%s/catalog' % tag
    with subprocess.Popen(['tar', '-C', str(out), '-cf', '-', '.'], stdout=subprocess.PIPE) as archive:
        subprocess.run(desktop_lock.ssh_command(host, remote_command=(
            'mkdir -p %s && tar -xf - -C %s' % (target, target),)), stdin=archive.stdout, check=True)
    print('%s: %s' % (host, target))


def borrowed(name, packages):
    """The system's own packages, signature checked, unpacked beside the suite: an image-based desktop (Aurora) or a Kubuntu
    without GNOME's keyring lacks tools the driver needs, and the system stays as it is."""
    root = BASE / 'borrowed' / name
    if not root.exists():
        fresh = root.with_name(name + '.' + uuid.uuid4().hex[:8])
        fresh.mkdir(parents=True)
        fetch = (['dnf', 'download', '-q', '--repo=fedora,updates', '--arch', 'x86_64'] if shutil.which('dnf') else
                 ['apt-get', 'download', '-q'])         # apt compares each file with its signed list
        try:
            subprocess.run([*fetch, *packages], cwd=fresh, check=True, capture_output=True, timeout=300)
            for package in fresh.glob('*.deb'):
                subprocess.run(['dpkg-deb', '-x', package.name, '.'], cwd=fresh, check=True)
            for package in fresh.glob('*.rpm'):
                subprocess.run(['rpm', '-K', package.name], cwd=fresh, check=True, capture_output=True)
                subprocess.run(['sh', '-c', 'rpm2cpio "$1" | cpio -idm --quiet', 'sh', package.name], cwd=fresh, check=True)
        except (OSError, subprocess.SubprocessError) as error:
            raise CouldntRun('%s is missing here and could not be fetched' % ' and '.join(packages)) from error
        fresh.rename(root)
    return root


def keyring():
    """The synthetic destinations' own Secret Service, for a desktop without GNOME's. NixOS has it."""
    kinds = {'dnf': (['gnome-keyring', 'gcr3-base'], 'lib64'),
             'apt-get': (['gnome-keyring', 'libgck-1-0', 'libgcr-base-3-1'], 'lib/x86_64-linux-gnu')}
    kind = next(filter(shutil.which, kinds), None)
    if not kind or shutil.which('gnome-keyring-daemon'):
        return {}
    packages, libraries = kinds[kind]
    root = shlex.quote(str(borrowed('keyring', packages)))
    return {'gnome-keyring-daemon': '#!/bin/sh\nLD_LIBRARY_PATH=%s/usr/%s exec %s/usr/bin/gnome-keyring-daemon "$@"\n'
                                    % (root, libraries, root)}


def media_programs():
    """The programs that read a finished recording, for a desktop without them: Mint has only their libraries."""
    missing = [name for name in ('ffmpeg', 'ffprobe') if not shutil.which(name)]
    if not missing or not shutil.which('apt-get'):
        return {}
    root = borrowed('ffmpeg', ['ffmpeg']) / 'usr/bin'
    return {name: '#!/bin/sh\nexec %s "$@"\n' % shlex.quote(str(root / name)) for name in missing}


def wheel_for(package, version):
    """The wheel of a uv.lock package that this Linux x86_64 Python (312 for 3.12) can load."""
    def fits(name):
        python, abi, platform = name.removesuffix('.whl').split('-')[-3:]
        if platform == 'any':
            return 'py3' in python.split('.')
        if 'manylinux' not in platform or 'x86_64' not in platform:
            return False
        return (python, abi) == ('cp%d' % version,) * 2 or abi == 'abi3' and int(python[2:]) <= version
    return next((w for w in package.get('wheels', []) if fits(w['url'].rsplit('/', 1)[1])), None)


def mcp_libraries(version=None):
    """put.gd's MCP helper needs libraries no desktop has: exactly the ones its uv.lock names, hashes checked.
    VERSION is the Python that will load them, this machine's when left out."""
    lock = ROOT / 'tools/mcp/uv.lock'
    version = version or int(subprocess.run([PYTHON, '-c', 'import sys; print("%d%d" % sys.version_info[:2])'],
                                 check=True, capture_output=True, text=True).stdout)
    root = BASE / 'borrowed' / ('mcp-%d-%s' % (version, nightly.digest(lock)[:12]))
    if not root.exists():
        fresh = root.with_name(root.name + '.' + uuid.uuid4().hex[:8])
        fresh.mkdir(parents=True)
        for package in tomllib.loads(lock.read_text())['package']:
            if package['name'] in ('putgd-mcp', 'pywin32', 'httpx2-jsfetch'):   # ourselves, Windows and browsers
                continue
            wheel = wheel_for(package, version)
            if not wheel:
                raise CouldntRun('no %s for this Python' % package['name'])
            with urllib.request.urlopen(wheel['url'], timeout=60) as reply:
                data = reply.read()
            if 'sha256:' + hashlib.sha256(data).hexdigest() != wheel['hash']:
                raise CouldntRun('%s is not the file uv.lock names' % package['name'])
            zipfile.ZipFile(io.BytesIO(data)).extractall(fresh)
        fresh.rename(root)
    return root


# KWin gives screen capture to programs named in the session's own service cache. AppRun writes that entry into
# the run's private folder and calls this before the app starts: copy it to where KWin looks and rebuild the real
# cache with the session's settings. A copy is written down first, beside the private folder, because only what is
# listed there is removed again. A file that is already there belongs to this machine and stays.
KWIN_ENTRIES = '''#!/bin/sh
case "$XDG_DATA_HOME" in SESSIONS/*) ;; *) exec /usr/bin/kbuildsycoca6 "$@" ;; esac
session=${XDG_DATA_HOME#SESSIONS/}   # a fixture's own data folder is deeper inside it
root=SESSIONS/${session%%/*}
mkdir -p "$HOME/.local/share/applications"
for entry in "$XDG_DATA_HOME"/applications/putgd-*.desktop; do
  [ -f "$entry" ] || continue
  copy="$HOME/.local/share/applications/${entry##*/}"
  if grep -qxF -- "${entry##*/}" "$root.entries" 2>/dev/null; then cp -- "$entry" "$copy"; continue; fi
  if [ -e "$copy" ] || [ -L "$copy" ]; then
    if [ -f /etc/lab/session.env ]; then cp -- "$entry" "$copy"; continue; fi
    echo "${entry##*/}" >> "$root.refused"; continue
  fi
  echo "${entry##*/}" >> "$root.entries"
  (set -C; cat -- "$entry" > "$copy")
done
exec env -u LD_LIBRARY_PATH -u QT_PLUGIN_PATH XDG_RUNTIME_DIR="/run/user/$(id -u)" \\
  systemd-run --user --wait --collect --quiet /usr/bin/kbuildsycoca6 --noincremental
'''


def found(code):
    return subprocess.run([PYTHON, '-c', code], capture_output=True).returncode == 0


def asset_name(package, release=Path('/etc/os-release'), ostree=Path('/run/ostree-booted')):
    """The release file of this kind that put.gd's installer picks here; the same rules as packaging/install.sh.in."""
    if package == 'appimage':
        return APPIMAGE
    system = {key: value.strip('"\'') for key, _, value in
              (line.partition('=') for line in release.read_text().splitlines()) if value}
    name, version = system['ID'], system.get('VERSION_ID', '')
    if name == 'arch' or 'arch' in system.get('ID_LIKE', '').split():
        kind, asset = 'arch', 'archlinux-x86_64.pkg.tar.zst'
    elif 'ubuntu' in [name] + system.get('ID_LIKE', '').split() and system.get('UBUNTU_CODENAME') == 'noble':
        kind, asset = 'deb', 'ubuntu24.04-x86_64.deb'   # also Linux Mint 22
    else:
        name, version = {'kubuntu': 'ubuntu'}.get(name, name), version.split('.')[0] if name == 'debian' else version
        kind = {'debian': 'deb', 'ubuntu': 'deb', 'fedora': 'rpm'}.get(name)
        asset = '%s%s-x86_64.%s' % (name, version, kind)
    if kind != package or ostree.exists():
        raise CouldntRun('put.gd has no %s package for this system; use another --package' % package)
    return asset


def check_installed(package):
    """The desktop runs the installed package, so its programs must be the published ones, byte for byte.
    Returns the unpacked copy."""
    unpacked = package.with_name('files')
    if not unpacked.exists():
        fresh = package.with_name('files.' + uuid.uuid4().hex[:8])
        fresh.mkdir()
        unpack = {'.deb': 'dpkg-deb -x "$1" .', '.rpm': 'rpm2cpio "$1" | cpio -idm --quiet'}.get(package.suffix, 'bsdtar -xf "$1"')
        subprocess.run(['sh', '-c', unpack, 'sh', str(package)], cwd=fresh, check=True)
        fresh.rename(unpacked)
    for path in unpacked.glob('usr/bin/putgd*'):
        installed = Path('/usr/bin') / path.name
        if not installed.is_file() or nightly.digest(installed) != nightly.digest(path):
            raise CouldntRun('install %s first: the put.gd on this machine is not that build' % package.name)
    return unpacked


# A static FFmpeg, for the machines whose own leaves H.265 out (Fedora, NixOS) or that have none.
FFMPEG_WHEEL = ('https://files.pythonhosted.org/packages/5d/14/3b70aad546d18016d41ab45f41046ea0ab857a9b353fdf12f3f07a7a6f15/'
                'imageio_ffmpeg-0.8.2-py3-none-manylinux_2_28_x86_64.whl')
FFMPEG_SHA256 = '4749aa8d7c46c0c194373e97d0dba0b8cee66cd1c4fcea84a91ac37d46f79dc1'


def whole_ffmpeg():
    """An FFmpeg that decodes H.265, kept in the suite's folder under this name; the system's stays as it is."""
    kept = BASE / 'ffmpeg-full'
    if not kept.exists():
        wheel = kept.with_name('ffmpeg.' + uuid.uuid4().hex[:8])
        try:
            with urllib.request.urlopen(FFMPEG_WHEEL, timeout=60) as reply, wheel.open('xb') as stream:
                shutil.copyfileobj(reply, stream, 1 << 20)
            if nightly.digest(wheel) != FFMPEG_SHA256:
                raise CouldntRun('the FFmpeg download does not have the expected contents')
            with zipfile.ZipFile(wheel) as archive:
                program, = (n for n in archive.namelist() if '/binaries/ffmpeg' in n)
                fresh = wheel.with_suffix('.program')
                with archive.open(program) as source, fresh.open('xb') as stream:
                    shutil.copyfileobj(source, stream, 1 << 20)
            fresh.chmod(0o755)
            fresh.rename(kept)
        except OSError as error:
            raise CouldntRun('FFmpeg could not be fetched') from error
        finally:
            wheel.unlink(missing_ok=True)
    return kept


CHROME = 'https://dl.google.com/linux/chrome/deb/'


def chrome():
    """The files of Google's current Chrome as a tar for a guest: the scrolling checks want it, and no desktop comes with it.
    It lies where no check on this computer's own desktop finds it."""
    kept = BASE / 'chrome-for-guests.tar.xz'
    if not kept.exists():
        fresh = kept.with_name('chrome.' + uuid.uuid4().hex[:8])
        try:
            with urllib.request.urlopen(CHROME + 'dists/stable/main/binary-amd64/Packages', timeout=60) as reply:
                rows = [dict(line.split(': ', 1) for line in block.splitlines() if ': ' in line)
                        for block in reply.read().decode().split('\n\n')]
            row, = (r for r in rows if r.get('Package') == 'google-chrome-stable')
            with urllib.request.urlopen(CHROME + row['Filename'], timeout=60) as reply:
                package = reply.read()
            if hashlib.sha256(package).hexdigest() != row['SHA256']:
                raise CouldntRun('the Chrome download is not the file that Google names')
            fresh.write_bytes(member(package, 'data.tar.xz'))
            fresh.rename(kept)
        except (OSError, ValueError, KeyError) as error:
            raise CouldntRun('Chrome could not be fetched') from error
        finally:
            fresh.unlink(missing_ok=True)
    return kept


def member(package, wanted):
    """One file of a .deb, which is an `ar` archive: Fedora and NixOS come without a program for it."""
    at = len(b'!<arch>\n')
    while at < len(package):
        name, size = package[at:at + 16].decode().strip().rstrip('/'), int(package[at + 48:at + 58])
        if name == wanted:
            return package[at + 60:at + 60 + size]
        at += 60 + size + size % 2
    raise ValueError('no %s in this package' % wanted)


def programs(tag, asset, package):
    """(PATH folder, program hashes): this build's putgd-launcher and putgd-cli and what the driver needs beside them."""
    folder = BASE / 'builds' / tag / (asset + '.bin')
    folder.mkdir(exist_ok=True)
    shims = {}
    if asset != APPIMAGE:
        image = check_installed(package)
    else:
        image = folder / 'image/squashfs-root'
        if not image.exists():
            image.parent.mkdir(exist_ok=True)
            package.chmod(0o755)
            subprocess.run([str(package), '--appimage-extract'], cwd=image.parent, check=True,
                           stdout=subprocess.DEVNULL, timeout=300)
        shims = {name: body.format(name=package.name)
                 .replace('$HOME/putgd-lab/appimage/squashfs-root', str(image))
                 .replace('$HOME/' + package.name, str(package)) for name, body in lab.APPIMAGE_SHIMS.items()}
    lent = {}
    if not found('import PyQt6.QtGui'):                   # the clipboard keeper
        lent['PYTHONPATH'] = next(borrowed('pyqt6', ['python3-pyqt6-base', 'python3-pyqt6-sip']).glob('usr/lib64/python3*/site-packages'))
    if not found("import gi; gi.require_version('Gst', '1.0'); from gi.repository import Gst; Gst.init(None); "
                 "raise SystemExit(not Gst.ElementFactory.find('gtksink'))"):   # the moving picture that is recorded
        lent['GST_PLUGIN_PATH'] = borrowed('gtksink', ['gstreamer1-plugins-good-gtk']) / 'usr/lib64/gstreamer-1.0'
    if lent:   # the app itself never sees these
        for name in list(shims):
            shims[name] = shims[name].replace('#!/bin/sh\n', '#!/bin/sh\nunset %s\n' % ' '.join(lent), 1)
        shims['python3'] = '#!/usr/bin/env bash\n%sexec -a python3 %s "$@"\n' % (''.join(
            'export %s=%s\n' % (name, shlex.quote(str(value))) for name, value in lent.items()), PYTHON)
    shims.update(keyring())
    shims.update(media_programs())
    shims['ffmpeg-full'] = '#!/bin/sh\nexec %s "$@"\n' % shlex.quote(str(whole_ffmpeg()))
    if shims and shutil.which('kbuildsycoca6'):
        shims['kbuildsycoca6'] = KWIN_ENTRIES.replace('SESSIONS', shlex.quote(str(BASE / 's')))
    try:
        path = shlex.quote('%s:%s' % (mcp_libraries(), ROOT / 'tools/mcp'))
        python = '#!/usr/bin/env bash\nPYTHONPATH=%s exec -a python3 %s' % (path, PYTHON)
        shims['putgd-mcp-python'] = python + ' "$@"\n'
        shims['putgd-mcp'] = python + ' -c "from share_mcp.server import main; main()" "$@"\n'
    except (OSError, CouldntRun, subprocess.SubprocessError) as error:
        print('checks of the MCP helper will not run: %s' % error, file=sys.stderr)
    for name, body in shims.items():
        (folder / name).write_text(body)
        (folder / name).chmod(0o755)
    return folder, {'/usr/bin/' + path.name: nightly.digest(path) for path in sorted(image.glob('usr/bin/putgd*'))}


# ------------------------------------------------------------------ which recipes

def never_passes(recipe):
    """A recipe that ends in an unconditional ctx.blocked() is a note about missing work, not a check."""
    body = ast.parse(textwrap.dedent(inspect.getsource(recipe.function))).body[0].body
    return any(isinstance(s, ast.Expr) and isinstance(s.value, ast.Call)
               and getattr(s.value.func, 'attr', '') == 'blocked' for s in body)


def choose(patterns, desktop, missing_since=None, package='appimage'):
    from tools.lab.surface_driver.run import discover, validate_recipes
    recipes = [r for r in discover(patterns) if 'local' in r.destinations and not never_passes(r)
               and (desktop_lock.in_container() or not r.name.startswith('outcomes.'))   # Tier 1's own flows: they run every night, in guests
               and getattr(r.function, 'made_for', lambda *_: True)(desktop, package)]
    validate_recipes(recipes)
    if missing_since is not None:
        newest = results.newest(COVERAGE, desktop)
        since = utc(time.time() - missing_since * 86400)
        recipes = [r for r in recipes if any(newest.get(i, '') < since for i in r.interactions or r.checks)]
    return recipes


def parked(name, desktop, mode, package=None):
    """Why this recipe is not started here, or None. Whoever repairs it deletes its line. An entry can be for some packages only."""
    for entry in read(PARKED):
        if (fnmatch.fnmatchcase(name, entry['recipe']) and desktop in entry.get('desktops', [desktop])
                and mode in entry.get('modes', [mode])
                and (package is None or package in entry.get('packages', [package]))
                and not any(fnmatch.fnmatchcase(name, other) for other in entry.get('except', ()))):
            return entry['reason']


def same_reason(one, two):
    """Whether two recipes could not run for one cause, whatever control or number each names."""
    def cause(result):
        return re.sub(r"'[^']*'|\d+|: [\w.]+$", '#', result['reason'])
    return one['result'] == two['result'] == COULDNT_RUN and cause(one) == cause(two)


# ------------------------------------------------------------------ the desktop

def others_processes():
    """The PIDs that the guard's records give to other sessions' jobs on this machine, as text."""
    return {str(pid) for job in guard.records() if job['owner'][0] != os.getpid()
            for pid, _ in guard.job_processes(job['id'])}


class Lock:
    """This machine's desktop lock, renewed while the suite runs."""

    def __init__(self, host, session, purpose, wait=0):
        self.host, self.session, self.purpose, self.wait = host, session, purpose, wait
        self.lost, self.done = None, threading.Event()

    def ask(self, action, **more):
        payload = dict(more, action=action, session=self.session, host=self.host)
        if action == 'acquire' and self.host in desktop_lock.GNOME_HOSTS:
            payload['tray_probe'] = desktop_lock.tray_host_module().probe_source()
        return desktop_lock.call(self.host, payload, command=['python3', '-'])

    def __enter__(self):
        until = time.monotonic() + self.wait
        while True:
            reply = self.ask('acquire', owner='map-suite', purpose=self.purpose, minutes=desktop_lock.MAX_MINUTES)
            if reply['ok'] or 'already locked' not in reply['message'] or time.monotonic() >= until:
                break
            time.sleep(min(20, max(1, until - time.monotonic())))
        if not reply['ok']:
            raise CouldntRun('the desktop is in use: ' + reply['message'])
        os.environ[desktop_lock.SESSION_VARIABLE] = self.session   # so the guard knows whose desktop it is
        threading.Thread(target=self.renew, daemon=True).start()
        return self

    def renew(self):
        while not self.done.wait(300):
            reply = self.ask('extend', minutes=desktop_lock.MAX_MINUTES)
            if not reply['ok']:
                self.lost = 'the desktop lock was lost: ' + reply['message']
                return

    def __exit__(self, *_):
        self.done.set()
        self.release()

    def release(self):
        others = set()
        for wait in (3, 5, 10, 20, 30, 45, 0):   # a process may take a moment to be gone, and a kept lock blocks everyone
            reply = self.ask('release', verified_clean=True, not_mine=sorted(others))
            left = reply.get('check', {}).get('left')
            if reply['ok'] or not left:
                break
            others |= others_processes() & {item['id'] for item in left if item['kind'] == 'process'}
            print('desktop lock: not free yet, because of ' + '; '.join(
                '%s %s: %s' % (item['kind'], item['id'], item.get('detail', '')) for item in left), file=sys.stderr, flush=True)
            time.sleep(wait)
        if not reply['ok']:
            left = [i['kind'] + ' ' + i['id'] for i in reply.get('check', {}).get('left', [])]
            print('desktop lock kept: %s %s' % (reply['message'], left), file=sys.stderr)


def path_units():
    reply = subprocess.run(['systemctl', '--user', 'list-units', '--all', '--plain', '--no-legend',
                            'putgd-file-manager-*.path'], capture_output=True, text=True)
    return {line.split()[0] for line in reply.stdout.splitlines() if line.strip()}


def beside(root, kind):
    """What the kbuildsycoca6 wrapper wrote about this private folder: entries it copied, or refused to."""
    return root.with_name(root.name + '.' + kind)


def session_processes(root):
    """Processes that carry this private session's folders in their environment. One whose environment may not be read is
    known by the folder in its command line: NixOS gives the keyring service a capability, and five were left (#3438)."""
    marks = {('XDG_%s=%s/%s' % pair).encode() for pair in (
        ('RUNTIME_DIR', root, 'runtime'), ('CONFIG_HOME', root, 'config'), ('DATA_HOME', root, 'data'))}
    found = []
    for process in Path('/proc').glob('[0-9]*'):
        try:
            if process.stat().st_uid != os.getuid():
                continue
            try:
                ours = marks & set((process / 'environ').read_bytes().split(b'\0'))
            except PermissionError:
                folder = os.fsencode(root) + b'/'
                ours = any(argument.startswith(folder) or b'=' + folder in argument for argument in (process / 'cmdline').read_bytes().split(b'\0'))
            if ours and not guard.shared(process.name):
                found.append(int(process.name))
        except OSError:
            continue
    return found


def stop(pid, sig):
    try:
        handle = os.pidfd_open(pid)
        try:
            signal.pidfd_send_signal(handle, sig)
        finally:
            os.close(handle)
    except ProcessLookupError:
        pass


def sweep(session_root, before):
    """Remove what one recipe left behind: its processes, private folder, copied desktop entries and path units."""
    root = Path(session_root)
    for sig in (signal.SIGTERM, signal.SIGKILL):
        deadline = time.monotonic() + 8
        for pid in session_processes(root):
            stop(pid, sig)
        while session_processes(root) and time.monotonic() < deadline:
            time.sleep(.2)
    if root.exists():
        info = root.lstat()
        mounts = [line.split()[4] for line in Path('/proc/self/mountinfo').read_text().splitlines()]
        if (root.parent not in (BASE / 's', SHORT) or not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid()
                or any(m == str(root) or m.startswith(str(root) + '/') for m in mounts)):
            raise CouldntRun('the private session folder can not be removed safely')
        # A check that makes the settings unwritable, or a driver stopped in the middle of one, leaves a read-only folder.
        for folder, names, _ in os.walk(root):
            for name in names:
                inside = Path(folder, name)
                if not inside.is_symlink():
                    inside.chmod(0o700)
        shutil.rmtree(root)
    copied = beside(root, 'entries')
    if copied.exists():
        for name in copied.read_text().splitlines():
            if re.fullmatch(r'putgd-[\w.-]+\.desktop', name):
                (HOME / '.local/share/applications' / name).unlink(missing_ok=True)
        subprocess.run(['systemd-run', '--user', '--wait', '--collect', '--quiet', '/usr/bin/kbuildsycoca6', '--noincremental'],
                       capture_output=True, timeout=60)
        copied.unlink()
    beside(root, 'refused').unlink(missing_ok=True)
    for unit in path_units() - set(before['units']):
        subprocess.run(['systemctl', '--user', 'stop', unit], capture_output=True)
    clear_clipboard()


READER = [(name + suffix, key) for name in ('org.gnome.desktop', 'org.cinnamon.desktop') for suffix, key in (
    ('.a11y.applications', 'screen-reader-enabled'), ('.interface', 'toolkit-accessibility'))]


def reader_settings():
    """The desktop's own switches for its screen reader, as [schema, key, value]; none where it has no such settings."""
    if not shutil.which('gsettings'):
        return []
    environment, _ = desktop_environment()
    asked = [(schema, key, subprocess.run(['gsettings', 'get', schema, key], env=environment, capture_output=True, text=True, timeout=10))
             for schema, key in READER]
    return [[schema, key, answer.stdout.strip()] for schema, key, answer in asked if answer.returncode == 0]


def put_reader_back():
    """Opening Settings can switch the screen reader on. Left on, it scrolls the pages of every later check."""
    if not READER_KEPT.exists():
        return
    environment, _ = desktop_environment()

    def ask(*words):
        return subprocess.run(['gsettings', *words], env=environment, capture_output=True, text=True, timeout=10).stdout.strip()
    kept = []
    for schema, key, value in read(READER_KEPT):
        with contextlib.suppress(subprocess.TimeoutExpired):
            if ask('get', schema, key) != value:
                ask('set', schema, key, value)
            if ask('get', schema, key) == value:
                continue
        kept.append(schema + ' ' + key)
    if kept:
        raise CouldntRun('the desktop kept a changed setting of its screen reader: ' + ', '.join(kept))
    READER_KEPT.unlink()


def clear_clipboard():
    """The driver refuses a desktop whose clipboard it could not give back, so start each recipe with none."""
    environment, _ = desktop_environment()
    if 'GNOME' in environment.get('XDG_CURRENT_DESKTOP', ''):
        # After a login GNOME stays in its overview, where no client gets the focus wl-copy waits for.
        subprocess.run(['gdbus', 'call', '--session', '--dest', 'org.gnome.Shell', '--object-path', '/org/gnome/Shell',
                        '--method', 'org.freedesktop.DBus.Properties.Set', 'org.gnome.Shell', 'OverviewActive',
                        '<false>'], env=environment, capture_output=True, timeout=10)
        time.sleep(.5)
    if 'KDE' in environment.get('XDG_CURRENT_DESKTOP', ''):
        for method in ('clearClipboardHistory', 'clearClipboardContents'):
            subprocess.run(['gdbus', 'call', '--session', '--dest', 'org.kde.klipper', '--object-path', '/klipper',
                            '--method', 'org.kde.klipper.klipper.' + method], env=environment, capture_output=True, timeout=10)
    elif environment.get('XDG_SESSION_TYPE') == 'wayland':
        if 'GNOME' in environment.get('XDG_CURRENT_DESKTOP', ''):
            # GNOME puts an earlier picture back when the clipboard is cleared, and no check starts with one there. A text
            # takes its place, and that does go. wl-copy stays to offer it, so nothing may wait for its output to end.
            with contextlib.suppress(subprocess.TimeoutExpired):
                subprocess.run(['wl-copy', 'put.gd'], env=environment, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, timeout=10)
            time.sleep(.5)
        subprocess.run(['wl-copy', '--clear'], env=environment, capture_output=True, timeout=10)


# Whatever earlier sessions left on the screen, by its number: these desktops do not say whose a notification is.
# Where GTK 3 is missing nothing is closed, as nothing is looked at afterwards.
CLOSE_OLD = """
import gi
gi.require_version('Gtk', '3.0')
from gi.repository import Gio, GLib, Gtk
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
def ask(method, arguments):
    return bus.call_sync('org.freedesktop.Notifications', '/org/freedesktop/Notifications', 'org.freedesktop.Notifications',
                         method, arguments, None, Gio.DBusCallFlags.NO_AUTO_START, 1000, None)
newest = 2000
try:    # a desktop that has run for weeks counts further than that, so a notification of our own tells how far it is
    newest = ask('Notify', GLib.Variant('(susssasa{sv}i)', ('put.gd lab', 0, '', 'put.gd lab', 'clearing the screen', [], {}, 1000))).unpack()[0]
except GLib.Error:
    pass
for number in range(newest, max(0, newest - 2000), -1):   # what earlier sessions left on the screen
    bus.call('org.freedesktop.Notifications', '/org/freedesktop/Notifications', 'org.freedesktop.Notifications',
             'CloseNotification', GLib.Variant('(u)', (number,)), None, Gio.DBusCallFlags.NO_AUTO_START, 1000, None, None)
bus.flush_sync()
"""

CAPS_LOCK_LOOK = """
import sys
import gi
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, GLib, Gtk
window = Gtk.Window(title='keyboard check')
def look():
    if window.is_active():
        print('caps' if Gdk.Keymap.get_for_display(window.get_display()).get_caps_lock_state() else 'plain', flush=True)
        Gtk.main_quit()
    return True
GLib.timeout_add(300, look)
GLib.timeout_add(6000, Gtk.main_quit)
window.show_all()
window.present()
Gtk.main()
"""

CAPS_LOCK = '''
import os, sys, time
sys.path.insert(0, sys.argv[1])
from tools.lab.gui_fuzz import uinput
keyboard = uinput._create('putgd-lab-caps-lock', [58], [])
time.sleep(1)   # until the desktop has seen it
for down in (1, 0):
    uinput._event(keyboard, uinput.EV_KEY, 58, down)
    uinput._event(keyboard, uinput.EV_SYN, 0, 0)
    time.sleep(.1)
'''


def program_of(pid):
    with contextlib.suppress(OSError):
        return Path('/proc/%d/comm' % pid).read_text().strip()


def mako_serves(environment):
    """Whether mako shows this desktop's notifications. makoctl alone says nothing: it is installed beside other servers too.
    busctl, because NixOS has no gdbus."""
    try:
        asked = subprocess.run(['busctl', '--user', 'call', 'org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
                                'GetConnectionUnixProcessID', 's', 'org.freedesktop.Notifications'],
                               env=environment, capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.SubprocessError):
        return False
    owner = re.fullmatch(r'u (\d+)\s*', asked.stdout) if asked.returncode == 0 else None
    return bool(owner) and program_of(int(owner[1])) in ('mako', '.mako-wrapped')


def mako_left(environment, patience=10):
    """Close what put.gd left on the screen of a desktop with mako, which keeps an error until somebody closes it (NixOS,
    2026-12-23: five of an earlier run lay over what a check read). Mako says whose each one is, so another program's stays.
    It may still go by itself; one that doesn't would lie over the checks. PATIENCE is for all of it, however many there are."""
    deadline = time.monotonic() + patience

    def makoctl(*words, check):
        # Never the error itself: it holds what mako printed, and that is what the notifications say.
        return subprocess.run(['makoctl', *words], env=environment, capture_output=True, text=True, check=check,
                              timeout=min(patience, max(1, deadline - time.monotonic()))).stdout

    def listed():
        try:
            return [(n['id'], n['app_name']) for n in json.loads(makoctl('list', '-j', check=True))]
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError):
            raise CouldntRun('the desktop did not say which notifications are on the screen') from None
    ours = [number for number, program in listed() if program in ('put.gd', 'putgd')]     # Qt sends the tray's as putgd
    for number in ours:
        if time.monotonic() >= deadline:
            break
        try:
            makoctl('dismiss', '-n', str(number), check=False)      # one that has just gone by itself is no failure: the next list tells
        except (OSError, subprocess.SubprocessError):
            raise CouldntRun('the desktop did not close an old notification in time') from None
    while (left := listed()) and time.monotonic() < deadline:
        time.sleep(.5)
    gone = len(set(ours) - {number for number, _ in left})
    print("closed %d of put.gd's notifications that an earlier run left on the screen" % gone, flush=True)
    if left:
        raise CouldntRun('a notification stays on the screen, from ' + ', '.join(sorted({program or 'a program without a name' for _, program in left})))


def stop_login_resident():
    """A container starts put.gd at login. It has to go, so that the run's own put.gd has the only tray icon and the hotkeys."""
    # At login Cinnamon can restart between pgrep and the read of /proc/PID/environ.
    deadline = time.monotonic() + 10
    while True:
        try:
            environment, _ = desktop_environment()
            break
        except (ProcessLookupError, FileNotFoundError, CouldntRun) as error:
            if time.monotonic() >= deadline:
                raise CouldntRun('the container desktop did not finish signing in') from error
            time.sleep(.2)
    appimage = HOME / '.local/bin/putgd.AppImage'
    cli = [str(appimage), '--cli'] if appimage.is_file() else ['putgd-cli']
    with contextlib.suppress(OSError, subprocess.SubprocessError):
        subprocess.run([*cli, 'ui.quit'], env=environment, capture_output=True, timeout=10)
    end = time.monotonic() + 15
    while subprocess.run(['pgrep', '-u', str(os.getuid()), '^putgd'], capture_output=True).returncode == 0:
        if time.monotonic() > end:
            raise CouldntRun('the put.gd that this container started at login is still running')
        time.sleep(.2)


def tidy_desktop():
    """Close old notifications and turn Caps Lock off: with it on, every letter the driver types is a capital."""
    environment, _ = desktop_environment()
    closing = CLOSE_OLD
    if mako_serves(environment):
        mako_left(environment)
        closing = ''    # by their numbers it would close other programs' too
    def look():
        return subprocess.run([PYTHON, '-c', closing + CAPS_LOCK_LOOK], env=environment, capture_output=True, text=True,
                              timeout=20).stdout.strip()
    state = look()
    if not state:
        print('could not see whether Caps Lock is on', flush=True)
    if state == 'caps':
        # A key of its own from the kernel: the desktop's VNC server drops lock keys when it can't see the lights.
        subprocess.run(['sudo', '-n', PYTHON, '-c', CAPS_LOCK, str(ROOT)], capture_output=True, timeout=20)
        if look() == 'caps':
            raise CouldntRun('Caps Lock is on and could not be turned off')


def desktop_environment():
    from tools.lab.record_run import RunError, session_environment
    try:
        return session_environment()
    except RunError as error:
        raise CouldntRun('nobody is signed in to this desktop') from error


# ------------------------------------------------------------------ one run

class Run:
    """RUN/run.json says what was asked; RUN/results.json holds one entry per finished recipe. Its `code` names the
    version of the recipe that gave it, which --resume may find changed."""

    def __init__(self, folder):
        self.folder = Path(folder)
        self.plan = read(self.folder / 'run.json')
        kept = self.folder / 'results.json'
        self.results = read(kept)['results'] if kept.exists() else []
        self.told = threading.Event()   # to stop

    @classmethod
    def create(cls, plan):
        folder = BASE / 'runs' / ('%s-%s-%s' % (dt.datetime.now(dt.timezone.utc).strftime('%Y%m%dT%H%M%SZ'),
                                                plan['desktop'], uuid.uuid4().hex[:4]))
        folder.mkdir(parents=True, mode=0o700)
        nightly.save(folder / 'run.json', plan)
        return cls(folder)

    def left(self):
        """What still has to run. A check marked `prove` that passed runs once more with the thing broken on purpose,
        before any other one starts."""
        done = {(r['recipe'], r.get('red', False), r.get('older', False)): r['result'] for r in self.results}
        return ([f for r in self.plan['recipes'] if r.get('prove') and done.get((r['name'], False, False)) == PASSED
                 for f in failures(r) if (r['name'], True, f.get('older', False)) not in done]
                + [r for r in self.plan['recipes'] if (r['name'], r.get('red', False), r.get('older', False)) not in done])

    def add(self, result):
        self.results.append(result)
        nightly.save(self.folder / 'results.json', {'results': self.results})

    def forget(self, *names):
        """These run again on --resume."""
        self.results = [r for r in self.results if r['recipe'] not in names]
        nightly.save(self.folder / 'results.json', {'results': self.results})

    @contextmanager
    def session(self):
        """One private session: written down before it starts, so the next start can clear up after a crash."""
        current = self.folder / 'current.json'
        self.clear()
        put_reader_back()   # what any earlier run could not, before its changed settings are taken for the desktop's own
        short = 'HYPRLAND_INSTANCE_SIGNATURE' in desktop_environment()[0]
        root = SHORT / uuid.uuid4().hex[:4] if short else BASE / 's' / uuid.uuid4().hex[:8]
        root.parent.mkdir(mode=0o700, exist_ok=True)
        info = root.parent.lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o022:
            raise CouldntRun('the folder for private sessions belongs to somebody else')
        nightly.save(current, {'root': str(root), 'units': sorted(path_units()),
                               'owner': [os.getpid(), guard.processes()[os.getpid()][0]]})
        nightly.save(READER_KEPT, reader_settings())
        clear_clipboard()
        try:
            yield root
        finally:
            self.clear()

    def clear(self):
        current = self.folder / 'current.json'
        if current.exists():
            left = read(current)
            try:
                sweep(left['root'], left)
            finally:
                put_reader_back()
            current.unlink()


def marked(name):
    """Whether a run of this check here has shown that its picture is new. Then it must also refuse an older one."""
    return any(p['name'] == proof.MARKER for path in (BASE / 'runs').glob('*/recipes/%s-proof.json' % name) for p in read(path)['shown'])


def failures(recipe):
    """The runs in which it must fail: with the thing it checks broken, and with a picture from before the page changed."""
    return [dict(recipe, red=True)] * recipe.get('breaks', True) + [dict(recipe, red=True, older=True)] * marked(recipe['name'])


def finished(recipe, result, reason, **more):
    return dict(recipe=recipe['name'], interactions=recipe['interactions'], checks=recipe['checks'], result=result,
                reason=reason, at=utc(), **{k: True for k in ('red', 'older') if recipe.get(k)}, **more)


def enter_job(stack, run, recipe, lock, **needs):
    """Start the recipe's job. Load and memory come and go with others' work, and with our own last recipe, so
    they are waited out; every other refusal ends the run. The guard checks all its limits again each time."""
    until = time.monotonic() + LOAD_WAIT
    while True:
        try:
            return stack.enter_context(guard.job('map-suite', timeout=recipe['timeout'] + SETUP_SECONDS,
                                                 output=run.folder, **{**NEEDS, **needs}))
        except CouldntRun as error:
            if not str(error).startswith(('the load is', 'too little memory')) or lock.lost or run.told.is_set() or time.monotonic() >= until:
                raise
        time.sleep(15)


class NoLock:
    """In a container, whose desktop is this run's alone."""
    session = None
    lost = None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        pass


class Here:
    """This machine's own desktop: one guarded job and one private session for each recipe."""

    def __init__(self, run, lock, tools):
        self.owner, self.lock, self.tools = run, lock, tools

    @property
    def lost(self):
        return self.lock.lost

    @staticmethod
    def whole():
        """Nothing drawn after a reset of the graphics chip says anything about put.gd."""
        if why := guard.graphics_reset():
            raise CouldntRun(why)

    @contextmanager
    def job(self, recipe):
        self.whole()
        with contextlib.ExitStack() as stack:
            job = enter_job(stack, self.owner, recipe, self.lock)
            job.at_end([sys.executable, Path(__file__).resolve(), 'clear', self.owner.folder])
            yield job

    @contextmanager
    def session(self, run):
        """What the driver must know to work on this desktop, and its environment."""
        with run.session() as root:
            lock_args = ['--lock-session', self.lock.session] if self.lock.session else []
            yield (['--placement', 'native', '--host-profile', str(run.folder / 'host.json'), *lock_args,
                    '--bin-dir', str(self.tools), '--session-root', str(root)],
                   dict(os.environ, PATH='%s:%s' % (self.tools, os.environ['PATH'])))
            if beside(root, 'refused').exists():
                raise CouldntRun('this machine has its own put.gd AppImage entry, which the check will not replace')
            self.whole()    # it may have been reset during the check

    def passed(self):
        pass   # its session is gone already


@contextmanager
def this_desktop(run, package, wait):
    plan = run.plan
    tools, binaries = programs(plan['tag'], plan['asset'], package)
    # Its own folder: the driver treats this path as private, and refuses evidence stored under it.
    (run.folder / 'host').mkdir(exist_ok=True)
    nightly.save(run.folder / 'host/package.json', {'installedBinarySha256': binaries})   # whose windows are put.gd's
    container = plan['host'] == 'container'
    nightly.save(run.folder / 'host.json', {
        'name': plan['host'], 'run': str(run.folder / 'host'), 'transport': 'local',
        'user': os.environ.get('USER', 'lab') if container else desktop_lock.USER,
        'host': '127.0.0.1' if container else desktop_lock.HOSTS[plan['host']][0],
        'vnc_port': 5900 if container else VNC_PORTS.get(plan['host'], 5900),
        'profile': {'name': plan['desktop']}})
    holder = NoLock() if container else Lock(plan['host'], 'map-' + run.folder.name, 'map suite, %s' % plan['tag'], wait)
    with holder as lock:
        try:
            if container:
                stop_login_resident()
            tidy_desktop()
            yield Here(run, lock, tools)
        finally:
            run.clear()


def reads_albums():
    """The driver opens encrypted albums with a library that Fedora and NixOS leave out: then the one that put.gd's MCP helper has."""
    if found('import cryptography'):
        return {}
    try:
        return {'PYTHONPATH': str(mcp_libraries())}
    except (OSError, CouldntRun, subprocess.SubprocessError) as error:
        print('checks of encrypted albums will not run: %s' % error, file=sys.stderr)
        return {}


def attempt(run, recipe, place, job):
    """Run one recipe in its own process and private session; always returns a result."""
    plan, name, older = run.plan, recipe['name'], recipe.get('older')
    red = (recipe.get('red') or plan['red']) and not older     # an older picture breaks nothing: the check itself must see it
    out = run.folder / 'recipes' / (name + ('-older' if older else '-red' if red else ''))
    out.parent.mkdir(exist_ok=True)
    if out.exists():   # a run killed in the middle of this recipe
        out.rename(out.with_name(out.name + '.' + uuid.uuid4().hex[:6]))
    started, code = time.time(), {}
    try:
        code = {'code': recipe_version(name), 'source': source.now()}   # now, not when the result is written: the file may change meanwhile
        proof.forget(out)
        with place.session(run) as (where, environment):
            albums = reads_albums() if plan['mode'] == 'guest' else {}
            paths = [lent['PYTHONPATH'] for lent in (environment, albums) if lent.get('PYTHONPATH')]
            command = ['python3', '-m', 'tools.lab.surface_driver.run', '--desktop', plan['desktop'],
                       '--host', plan['host'], *where, '--scroll-into-view', '--package', plan['package'],
                       '--destination', 'local', '--recipes', name, '--catalog', plan['catalog'],
                       '--build', plan['commit'], '--out', str(out),
                       '--campaign', 'map-suite', '--coverage', str(out) + '-coverage.json']
            with open(str(out) + '.log', 'ab') as log:
                job.run(command + (['--red'] if red else []), cwd=ROOT, stdin=subprocess.DEVNULL, stdout=log,
                        lowered=plan['mode'] == 'guest', stderr=log, env={**environment, **({'PYTHONPATH': os.pathsep.join(map(str, paths))} if paths else {}), **DRIVER, **({proof.OLDER: '1'} if older else {})})
        result, reason = results.verdict(out, name, plan['commit'])
    except CouldntRun as error:
        result, reason = COULDNT_RUN, str(error)
    except (OSError, subprocess.SubprocessError) as error:
        result, reason = COULDNT_RUN, 'the runner failed: ' + type(error).__name__
    issue = None if result == PASSED else results.known_issue(out, name)
    return finished(recipe, result, reason, seconds=round(time.time() - started), evidence=out.name, **code,
                    **({'issue': issue} if issue else {}))


def streak(run):
    """How many of the newest results could not run for one cause. A check the plan marks `again` could not run last
    time either, so when it can't again, that says nothing new about the machine."""
    again = {r['name'] for r in run.plan['recipes'] if r.get('again')}
    newest = [r for r in reversed(run.results) if r['recipe'] not in again or r['result'] != COULDNT_RUN]
    return next((n for n, r in enumerate(newest) if not same_reason(newest[0], r)), len(newest))


def execute(run, wait=0, most=None, minutes=None, in_a_row=2):
    plan = run.plan
    package, commit = published(plan['tag'], plan['asset'])
    if commit != plan['commit']:
        raise CouldntRun('the release now names another commit')
    if plan['mode'] == 'guest':
        from tools.lab.map_suite.machine import Machine
        desktop = Machine(run, package)
    else:
        desktop = this_desktop(run, package, wait)
    with desktop as place:
        began = time.monotonic()
        left, previous = run.left(), None
        if not plan['parked']:
            left = [r for r in left if not parked(r['name'], plan['desktop'], plan['mode'], plan.get('package'))]
        for number, recipe in enumerate(left, 1):
            if not (recipe.get('red') and previous):   # a pass and its failure run back to back
                if minutes and time.monotonic() - began >= minutes * 60:
                    print('the turn is over with %d recipes left' % (len(left) - number + 1), flush=True)
                    return 75
                if most and number > most:
                    print('stopped after %d, as asked; %d left' % (most, len(left) - most), flush=True)
                    return 75
            result, problem = None, place.lost
            try:
                if not problem:
                    with place.job(recipe) as job:
                        result = attempt(run, recipe, place, job)
                        if result['result'] == PASSED:
                            place.passed()
            except CouldntRun as error:
                problem = str(error)
            if run.told.is_set():   # a clean-up that failed on the way out has put its own error in place of the stop
                raise KeyboardInterrupt
            if result is None:
                print('stopped with %d recipes left: %s' % (len(left) - number + 1, problem), flush=True)
                return 75
            run.add(result)
            if recipe.get('prove') and not recipe.get('red') and result['result'] == PASSED:
                left[number:number] = failures(recipe)
            print('%3d/%d %-11s %4ds %s%s%s' % (number, len(left), result['result'], result['seconds'], recipe['name'],
                                              ', given an older picture' if recipe.get('older') else ', broken on purpose' if recipe.get('red') else '',
                                              ': ' + result['reason'] if result['reason'] else ''), flush=True)
            if in_a_row > 2:
                if streak(run) >= in_a_row:
                    print('gave up with %d recipes left: %s' % (len(left) - number, result['reason']), flush=True)
                    return 75
            elif previous and same_reason(previous, result):
                run.forget(previous['recipe'], result['recipe'])
                print('stopped: two in a row could not run for the same reason; fix it, then --resume %s'
                      % run.folder, flush=True)
                return 75
            previous = result
    refused = []
    results.write([run.folder], run.folder / 'coverage.json', refused)
    if refused:
        print('left out of coverage.json, because the text looks private: ' + ', '.join(refused), flush=True)
    if plan['red']:
        return 0 if all(r['result'] == FAILED for r in run.results) else 1
    return 0


def plan_run(args):
    guest = getattr(args, 'guest', False)      # round.py's runs are only on real desktops
    if guest:
        from tools.lab.map_suite.machine import asset
        kind, name = asset(args.desktop, args.package)
    else:
        kind = args.package or 'appimage'
        name = asset_name(kind)
    package, commit = published(args.tag, name)
    recipes = [dict(name=r.name, interactions=r.interactions, checks=r.checks, timeout=r.timeout, breaks=bool(r.red),
                    **({'monitors': 2} if {'two-monitors', 'second-monitor'} & set(r.needs) else {}))
               for r in choose(args.recipes, args.desktop, args.missing_since, kind)]
    if args.red:
        recipes = [failure for r in recipes for failure in failures(r)]
    if not recipes:
        raise CouldntRun('nothing to run')
    return dict(tag=args.tag, commit=commit, desktop=args.desktop, mode='guest' if guest else 'physical', host=guard.machine(),
                package=kind, asset=name, sha256=nightly.digest(package), catalog=str(catalog(args.tag, commit, getattr(args, 'catalog', None))), red=args.red,
                parked=args.parked, started=utc(), recipes=recipes)


def at_least_two(text):
    if int(text) < 2:
        raise argparse.ArgumentTypeError('one result alone is no row: use 2 or more')
    return int(text)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    actions = parser.add_subparsers(dest='action', required=True)
    running = actions.add_parser('run')
    running.add_argument('tag', nargs='?', help='a published release, for example v26.1221.9025-nightly')
    running.add_argument('--desktop', help="the map's id of this machine's desktop")
    running.add_argument('--recipes', default='*', help='comma-separated names, globs, interactions or lanes')
    running.add_argument('--package', choices=('appimage', 'deb', 'rpm', 'arch'),
                         help='the AppImage when left out; any other must already be installed on the machine. '
                              "In a virtual machine: the desktop's own kind, which is installed there")
    running.add_argument('--catalog', type=Path, metavar='DIR', help="the build's UI catalog, where it isn't in one of the usual places")
    running.add_argument('--guest', action='store_true', help="in a virtual machine, not on this machine's desktop")
    running.add_argument('--missing-since', type=float, metavar='DAYS')
    running.add_argument('--resume', type=Path, metavar='RUN')
    running.add_argument('--red', action='store_true')
    running.add_argument('--parked', action='store_true', help='also start the recipes parked.json lists')
    running.add_argument('--wait-lock', type=float, default=0, metavar='SECONDS',
                         help='how long to wait while another session holds the desktop')
    running.add_argument('--minutes', type=float, metavar='M',
                         help='start nothing more after M minutes, so others get the desktop; --resume carries on')
    running.add_argument('--in-a-row', type=at_least_two, default=2, metavar='N',
                         help='with nobody watching: keep results that could not run, and stop only when N in a row '
                              'have the same reason')
    running.add_argument('--most', type=int, metavar='N',
                         help='stop after N recipes and release the desktop, so others get a turn; --resume carries on')
    running.add_argument('--list', action='store_true', help='only say what would run')
    sending = actions.add_parser('send-catalog')
    sending.add_argument('tag')
    sending.add_argument('host', choices=sorted(desktop_lock.HOSTS))
    clearing = actions.add_parser('clear', help='what the guard calls after a crash')
    clearing.add_argument('run', type=Path)
    args = parser.parse_args(argv)
    if args.action == 'send-catalog':
        send_catalog(args.tag, args.host)
        return 0
    if args.action == 'clear':
        run = Run(args.run)
        current = run.folder / 'current.json'
        if current.exists():   # its owner is gone, or failed to do this itself
            owner = read(current).get('owner')
            try:
                run.clear()
            finally:
                if (not owner or not guard.alive(*owner)) and run.plan['host'] != 'container':   # one that goes on still needs the desktop
                    Lock(run.plan['host'], 'map-' + run.folder.name, 'clear').release()
        return 0
    if bool(args.resume) == bool(args.tag and args.desktop):
        parser.error('give a TAG and --desktop, or --resume RUN')
    if args.list:
        for recipe in choose(args.recipes, args.desktop, args.missing_since, args.package or 'appimage'):
            if args.red and not recipe.red:
                continue
            print(recipe.name, *filter(None, [parked(recipe.name, args.desktop, 'guest' if args.guest else 'physical',
                                                    args.package or (None if args.guest else 'appimage'))]), sep=': ')
        return 0

    told = threading.Event()

    def stopped(number, _):
        told.set()
        signal.signal(signal.SIGTERM, lambda *_: None)   # systemd sends it twice; the desktop lock is still to be given back
        raise KeyboardInterrupt   # unlike CouldntRun it is no result: the recipe runs again on --resume
    for number in (signal.SIGTERM, signal.SIGINT):
        signal.signal(number, stopped)
    guard.machine()
    BASE.mkdir(parents=True, exist_ok=True)
    try:
        run = Run(args.resume) if args.resume else Run.create(plan_run(args))
        run.told = told
        print(run.folder, flush=True)
        return execute(run, args.wait_lock, args.most, args.minutes, args.in_a_row)
    except KeyboardInterrupt:
        print('stopped; carry on with --resume')
        return 75
    except CouldntRun as error:
        print(json.dumps({'result': COULDNT_RUN, 'reason': str(error)}))
        return 75


if __name__ == '__main__':
    raise SystemExit(main())
