"""From the last published build to this one, by every way a user has."""
import difflib
import json
from pathlib import Path
import re
import shlex
import time
import urllib.request

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import (IMAGE, NATIVE, add_repository, binaries, checksums, image, install_file, installed, manager, packaged, program,
                                     ready_to_use, refresh, start)
from tools.lab.map_suite.checks.lifecycle import full, hidden_entry, idle
from tools.lab.map_suite.checks.packages import remove, same_state
from tools.lab.map_suite.checks.repositories import CENTRES, no_repository, offered, packagekit, seen_in
from tools.lab.map_suite.guest import ASSETS, guest_check
from tools.lab.map_suite.suite import BASE, published

APPIMAGE = ('appimage',)


# --- the AppImage's own update

SETTINGS = 'put.gd'     # the window with Settings has the program's name
WORD = re.compile(r'[a-z0-9]+(?:\.[0-9]+)*')


def reads(words, text):
    """TEXT, read from a picture, has WORDS: most of them in their order, and every one with a digit in it exactly."""
    wanted, seen = WORD.findall(words.lower()), WORD.findall(text.lower())
    if any(word not in seen for word in wanted if '.' in word):
        return False
    # One letter read wrong is still that word.
    near = {word: difflib.get_close_matches(word, wanted, 1, .8) for word in set(seen) if not re.search(r'\d', word)}
    seen = [(near.get(word) or [word])[0] for word in seen]
    same = difflib.SequenceMatcher(None, wanted, seen, autojunk=False).get_matching_blocks()
    return sum(block.size for block in same) >= .85 * len(wanted)


def shows(g, words, name, seconds=15):
    """The screen has WORDS on it, in the picture NAME. They are read from the picture: no accessibility service gets them (#2862)."""
    end = time.monotonic() + seconds
    while not reads(words, text := g.read(name)):
        g.expect(time.monotonic() < end, 'the screen does not say: ' + words)
        time.sleep(1)
    return text


def click(g, name, window=SETTINGS):
    """Press a button: with the mouse where the desktop tells where its windows are, else as a screen reader does."""
    if 'gnome' in g.desktop:
        g.click(window, name)
    else:
        g.ask('press', title=window, button=name)


def updates_page(g):
    g.ask('call', method='ui.show', params={'view': 'updates'})
    time.sleep(1.5)


def older(g, use=True, login=False):
    """The build before this one, installed, running and used a little, with LOGIN also set to start at login; and what must survive."""
    old = g.earlier(g.channel)
    ready_to_use(g, old)
    started = start(g)
    g.expect_lab(started['build']['version'] == old[1:], 'the older put.gd did not start')
    if use:
        g.ask('seed', timeout=180, capture=False)
    if login:
        g.ask('launch_at_login')
    return old, g.ask('state', timeout=120) if use or login else None   # put.gd writes no settings before the first change


def log_in_again(g):
    """Shut the computer down in order, start it and log in: put.gd begins as it does every morning."""
    before = g.boot()
    g.root('systemd-run --quiet --on-active=2 systemctl reboot')
    g.wait_for_desktop(before)


def replaced(g, before, tag=None):
    """The AppImage at its own path is this release's, with the mode and owner it had."""
    now = image(g)
    g.expect(now[0] == checksums(g, tag)[g.artifact(tag).name], 'the file is not the published AppImage')
    g.expect(now[1:] == before[1:], 'the file had mode and owner %s and has %s' % (' '.join(before[1:]), ' '.join(now[1:])))


def files(processes):
    """The AppImages that PROCESSES run from; the file's own small starter is one of them and names no AppImage."""
    return {p['appimage'] or p['program'] for p in processes}


def backups(g):
    return g.ssh('ls -A "$HOME/Applications"').split()


def spoiled(g):
    """The last byte of the file the update put in place is lost, as when a disk loses a write."""
    g.ssh('truncate -s -1 "%s"' % program(g))


def pressed(g, button='Download and install', seconds=900):
    """Press BUTTON in Settings and follow what it starts; put.gd's own account of it at the end."""
    before = g.ask('call', method='update.status')['install']
    click(g, button)
    return followed(g, before, seconds)


def followed(g, before, seconds=900):
    """The install put.gd begins now, after its account of the one BEFORE, at its end."""
    look = lambda: g.ask('call', method='update.status')['install']
    began, end = time.monotonic(), time.monotonic() + seconds
    while (install := look())['running'] or (install == before and time.monotonic() < began + 5):
        g.expect_lab(time.monotonic() < end, 'the update did not end in %d minutes' % (seconds // 60))
        time.sleep(1)
    return install


def failure(install):
    return 'the update failed: %s' % (install.get('error') or {}).get('code', install['state'])


def restart(g, version=None):
    """Restart put.gd by its button; one put.gd runs then, from the same file, and no mount of the old one is left."""
    version, before = version or g.version, g.ask('processes')
    mounted = g.ask('mounts')
    click(g, 'Restart put.gd')
    started = g.ask('restarted', old=[p['pid'] for p in before])
    g.expect(started['build']['version'] == version, 'after the restart put.gd says it is %s' % started['build']['version'])
    after, now = g.ask('processes'), g.ask('mounts')
    g.expect(files(after) == {program(g)}, 'another file than the updated one runs')
    g.expect(len(now) == 1 and not set(now) & set(mounted), '%d mounts of the AppImage are there, not one new one' % len(now))
    left = [name for name in backups(g) if name != 'put.gd.AppImage']
    g.expect(not left, 'the first start left files beside it: ' + ', '.join(left))
    return dict(before=before, after=after, mounts=[mounted, now])


@guest_check('update.appimage-in-app', packages=APPIMAGE, timeout=2400, red=spoiled)
def in_app(g):
    old, data = older(g, login=True)
    log_in_again(g)
    g.expect_lab(g.ask('processes', wait=30) and g.ask('ready')['build']['version'] == old[1:], 'the older put.gd did not start at login')
    before = image(g)
    status = offered(g)
    g.expect(status['result']['updateAvailable'] and status['install']['available'], 'put.gd does not offer the update')
    updates_page(g)
    shows(g, 'put.gd %s is available. This is %s.' % (g.version, old[1:]), 'offered')
    done = pressed(g)
    g.break_here()
    g.expect(done['state'] == 'installed', failure(done))
    replaced(g, before)
    result, size = done['result'], g.artifact().stat().st_size
    g.expect(result['method'] == 'zsync' and result['zsync']['used'], 'it downloaded the whole file instead of what changed')
    g.expect(result['downloadedBytes'] < size / 2, 'it downloaded %d of %d MB' % (result['downloadedBytes'] >> 20, size >> 20))
    said = [shows(g, 'Installed %s with a zsync update that downloaded' % g.version, 'installed')]
    part, ran = result['downloadedBytes'], restart(g)
    same_state(g, data, g.ask('state', timeout=120))
    updates_page(g)
    said.append(shows(g, 'Updated from %s to %s with a zsync update that downloaded' % (old[1:], g.version), 'updated'))
    g.keep('zsync', dict(old=old, install=done, screen=said, **ran))
    # The same again from a server that can not send parts: the whole file is the way out.
    g.ask('quit')
    install_file(g, old)
    g.ssh('mv "$HOME/.local/state/putgd" "$HOME/map-check/first-state"')
    address = mirror(g, 'whole')
    start(g, environment={'PUTGD_UPDATE_MIRROR_URL': address})
    offered(g)
    updates_page(g)
    done = pressed(g)
    asked = g.ask('requests', folder=g.tag)
    g.keep('whole-file', dict(install=done, requests=asked))
    g.expect(done['state'] == 'installed', 'with a server that sends only whole files ' + failure(done))
    replaced(g, before)
    result = done['result']
    g.expect(result['method'] == 'download' and result['zsync']['fallbackReason'] == 'range_refused',
             'it did not fall back to the whole file as it should')
    g.expect(any(r['part'] for r in asked) and any(not r['part'] and r['file'].endswith('.AppImage') for r in asked),
             'the server never saw the request for parts and then the whole file')
    restart(g)
    return 'Download and install, then Restart put.gd took %s to the published %s with %.1f MB, and again as a whole file; settings and History stayed.' % (
        old[1:], g.version, part / 1e6)


def mirror(g, mode, tag=None):
    """A release's own files on a loopback server in the guest."""
    tag = tag or g.tag
    package = g.artifact(tag)
    if g.ssh('[ -e "$HOME/map-check/%s" ] && echo there || true' % tag).strip() != 'there':
        g.ssh('mkdir "$HOME/map-check/%s"' % tag)
        g.put(Path(__file__).parents[1] / 'mirror.py')
        g.put(package, tag + '/' + package.name)
        kept = package.parent
        for name in ('SHA256SUMS', 'SHA256SUMS.minisig', package.name + '.zsync'):
            if not (kept / name).exists():
                try:
                    with urllib.request.urlopen('https://pkg.put.gd/releases/%s/%s' % (tag, name), timeout=60) as reply:
                        (kept / name).write_bytes(reply.read())
                except OSError:
                    raise CouldntRun('the release files could not be downloaded') from None
            g.put(kept / name, tag + '/' + name)
    return g.ask('mirror', folder=tag, mode=mode)


# --- starting at login after an update

def old_file_back(g):
    """The old version is put back where the update replaced it."""
    g.ssh('cd "$HOME/Applications" && mv .putgd-update-backup-*.AppImage put.gd.AppImage')


@guest_check('update.login', packages=APPIMAGE, timeout=1800, red=hidden_entry, interactions=('event.autostart-login',))
def login_after_update(g):
    old, data = older(g, login=True)
    log_in_again(g)     # the older put.gd now runs as it does for a user: its own start-up entry has started it
    g.expect_lab(g.ask('processes', wait=30), 'the older put.gd did not start at login')
    g.expect_lab(g.ask('ready')['build']['version'] == old[1:], 'another put.gd than the older one started at login')
    offered(g)
    updates_page(g)
    done = pressed(g)
    g.expect(done['state'] == 'installed' and done['restartRequired'], failure(done))
    running = g.ask('call', method='update.status')['build']['version']
    g.expect(running == old[1:], 'put.gd restarted by itself')
    g.break_here()
    log_in_again(g)
    found = g.ask('processes', wait=30)
    g.keep('login', dict(install=done, processes=found))
    g.expect(found, 'put.gd did not start at login after the update')
    said = g.ask('ready')['build']['version']
    g.expect(said == g.version, 'the login after the update started %s' % said)
    g.expect(files(found) == {program(g)}, 'another file than the updated one runs')
    g.expect(backups(g) == ['put.gd.AppImage'], 'the first start left files beside it: ' + ', '.join(backups(g)))
    same_state(g, data, g.ask('state', timeout=120))
    updates_page(g)
    shows(g, 'Updated from %s to %s' % (old[1:], g.version), 'after-login')
    return 'Updated from %s and never restarted by hand, the next login started %s from the same file.' % (old[1:], g.version)


# --- every refusal

def refused(g, code, what, name, **parameters):
    """The button does nothing but say why, in the picture NAME; the reason has CODE, and the file is as it was."""
    before = image(g)
    updates_page(g)
    done = pressed(g)
    g.expect(not done['restartRequired'], 'the update was installed although ' + what)
    g.expect(image(g) == before, 'the refused update changed the file')
    text = g.read(name)
    reply = g.ask('refusal', timeout=1000, **parameters)
    g.expect(reply is not None, 'the update was installed although ' + what)
    g.expect(reply['code'] == code, 'it was refused as %s, not %s, although %s' % (reply['code'], code, what))
    g.expect(reads(reply['message'], text), 'Settings does not say %r, although %s' % (reply['message'], what))
    g.expect(image(g) == before, 'the refused update changed the file')
    left = [f for f in backups(g) if f != 'put.gd.AppImage']
    g.expect(not left, 'the refused update left files behind: ' + ', '.join(left))
    return reply


def only_its_packages(g):
    """A DEB or RPM: a package is updated by the system: Settings has no button for it, and an agent asking is told so."""
    old = g.earlier(g.channel)
    ready_to_use(g, old)
    start(g)
    status = g.ask('call', method='update.check')
    g.expect(status['result']['updateAvailable'], 'put.gd does not know of the update')
    before = installed(g)
    g.break_here()
    updates_page(g)
    there = g.ask('buttons', title=SETTINGS)
    g.frame('no-button')
    reply = g.ask('refusal')
    g.keep('refusal', dict(reply=reply, buttons=there))
    g.expect('Download and install' not in there, 'Settings offers to install the update by itself')
    g.expect(reply and reply['code'] == 'update_install_unavailable', 'it did not refuse to install by itself')
    g.expect(installed(g) == before, 'the refusal changed the package')
    return 'As a package it offers no Download and install and refuses it: "%s"' % reply['message']


def something_to_refuse(g):
    """Nothing stands in the way of the update any more: the folder can be written to, or an AppImage runs instead of the package."""
    if g.package == 'appimage':
        return g.ssh('chmod 755 "$HOME/Applications"')
    old = g.earlier(g.channel)
    file = published(old, ASSETS[g.desktop]['appimage'])[0]
    g.ask('quit')
    g.ssh('mkdir -p "$HOME/Applications"')
    g.ssh('chmod 755 ' + g.put(file, 'other.AppImage') + ' && mv "$HOME/map-check/other.AppImage" "$HOME%s"' % IMAGE)
    g.ask('start', program=g.home + IMAGE)
    g.ask('call', method='update.check')


@guest_check('update.refusals', packages=('deb', 'rpm', 'appimage'), timeout=2400, red=something_to_refuse)
def refusals(g):
    if g.package != 'appimage':
        return only_its_packages(g)
    old, _ = older(g)
    offered(g)
    found, path = {}, program(g)
    g.ssh('chmod 555 "$HOME/Applications"')
    g.break_here()
    found['folder'] = refused(g, 'update_image_not_writable', 'its folder can not be written to', 'folder')
    g.ssh('chmod 755 "$HOME/Applications"')
    g.root('chown root:root ' + path)
    found['owner'] = refused(g, 'update_image_not_writable', 'the file belongs to another user', 'owner')
    g.root('chown "$(stat -c %%U:%%G %s)" %s' % (g.home, path))
    g.ask('slow_upload', seconds=60)
    found['busy'] = refused(g, 'update_install_busy', 'an upload was running', 'busy')
    g.ask('slow_upload', seconds=0)
    g.ask('quit')
    # A changed release, served by a server that has all of its genuine files.
    address = mirror(g, 'image')
    start(g, environment={'PUTGD_UPDATE_MIRROR_URL': address, 'PUTGD_UPDATE_RELEASE_URL': address})
    offered(g)
    found['image'] = refused(g, 'update_verification_failed', 'the downloaded file was changed', 'image')
    mirror(g, 'unsigned')
    found['unsigned'] = refused(g, 'update_signature_invalid', 'the list of checksums had no signature', 'unsigned')
    mirror(g, 'sums')
    found['sums'] = refused(g, 'update_signature_invalid', 'the list of checksums was rewritten', 'sums')
    mirror(g, 'whole')
    updates_page(g)
    done = pressed(g)
    g.expect(done['state'] == 'installed', 'the genuine release was refused as well: ' + failure(done))
    shows(g, 'Installed %s from a full download. Restart put.gd to use it.' % g.version, 'waiting')
    before, found['waiting'] = image(g), g.ask('refusal')
    g.expect((found['waiting'] or {}).get('code') == 'update_restart_required', 'it installs again while an update waits for the restart')
    there = g.ask('buttons', title=SETTINGS)
    g.expect('Download and install' not in there and 'Restart put.gd' in there, 'Settings still offers the update that waits for the restart')
    g.expect(image(g) == before, 'the refused update changed the file')
    g.ask('quit')
    # A folder with room for one copy only.
    size = g.artifact().stat().st_size
    g.root('mount -t tmpfs -o size=%d,mode=755,uid=$(stat -c %%u %s) tmpfs %s/Applications' % (size + (64 << 20), g.home, g.home))
    install_file(g, old)
    g.ssh('mv "$HOME/.local/state/putgd" "$HOME/map-check/state-of-the-first"')
    start(g)
    offered(g)
    found['room'] = refused(g, 'update_disk_full', 'there was no room for a second copy', 'room')
    g.keep('refusals', found)
    return ('The button said why and left the file as it was for %d reasons: folder, owner, running upload, changed file, missing '
            'and wrong signature, no room. While an update waits, Settings offers Restart put.gd in its place.' % (len(found) - 1))


# --- appimageupdatetool

UPDATER = 'https://github.com/AppImageCommunity/AppImageUpdate/releases/download/continuous/appimageupdatetool-x86_64.AppImage'


def download(url):
    """Another project's program, once for all runs on this builder."""
    kept = BASE / 'builds' / url.rpartition('/')[2]
    if not kept.exists():
        try:
            with urllib.request.urlopen(url, timeout=120) as reply:
                data = reply.read()
        except OSError:
            raise CouldntRun(kept.name + ' could not be downloaded') from None
        kept.with_suffix('.new').write_bytes(data)
        kept.with_suffix('.new').rename(kept)
    return kept


def updater(g):
    """The tool AppImage users have; its SHA-256 goes into the evidence."""
    g.put(download(UPDATER), 'appimageupdatetool')
    return g.ssh('chmod 755 "$HOME/map-check/appimageupdatetool"; sha256sum < "$HOME/map-check/appimageupdatetool"').split()[0]


def tool(g, arguments, timeout=900):
    """(exit status, words). Fedora keeps its certificates where the tool does not look (#297)."""
    return g.ssh('f=/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem; [ ! -e "$f" ] || export SSL_CERT_FILE="$f"\n'
                 'cd "$HOME/Applications" && "$HOME/map-check/appimageupdatetool" ' + arguments, timeout, check=False)


def says(g, file):
    """True: an update is there; False: it is the newest."""
    code, words = tool(g, '--check-for-update ' + shlex.quote(file), 180)
    if code not in (0, 1) or 'error' in words.lower():
        raise CouldntRun('appimageupdatetool could not ask the server')
    return code == 1


def swapped(g):
    """Each of the two files is in the other one's place."""
    g.ssh('cd "$HOME/Applications" && mv put.gd.AppImage kept && mv older.AppImage put.gd.AppImage && mv kept older.AppImage')


@guest_check('update.zsync-check', packages=APPIMAGE, timeout=1200, red=swapped)
def zsync_check(g):
    install_file(g)
    start(g)
    offered(g)
    g.ask('quit')
    digest, old = updater(g), g.earlier(g.channel)
    g.put(g.artifact(old), 'older')
    g.ssh('mv "$HOME/map-check/older" "$HOME/Applications/older.AppImage"')
    g.break_here()
    newest, older_one = says(g, program(g)), says(g, program(g).replace('put.gd.AppImage', 'older.AppImage'))
    g.keep('answers', dict(tool=digest, updateOffered={g.version: newest, old[1:]: older_one}))
    wrong = ['offers an update for the newest build'] * newest + ['finds no update for ' + old[1:]] * (not older_one)
    g.expect(not wrong, 'appimageupdatetool ' + ' and '.join(wrong))
    return 'appimageupdatetool finds an update for %s and none for %s, as the server has it.' % (old[1:], g.version)


def wrong_update(g):
    """One byte of the file the tool wrote is another."""
    g.ssh('cd "$HOME/Applications"; for f in putgd-*.AppImage; do printf x >> "$f"; done')


@guest_check('update.appimageupdatetool', packages=APPIMAGE, timeout=1800, red=wrong_update)
def update_tool(g):
    old, data = older(g, login=True)
    offered(g)
    before, digest = image(g), updater(g)
    g.expect(says(g, program(g)), 'appimageupdatetool finds no update for ' + old[1:])
    code, words = tool(g, shlex.quote(program(g)))
    if code and re.search(r'resolve|connect|timed out', words, re.I):
        raise CouldntRun('appimageupdatetool could not reach the server')
    g.expect(code == 0, 'appimageupdatetool ended with exit status %d' % code)
    g.break_here()
    new = g.artifact().name
    there = g.ssh('ls "$HOME/Applications"').split()
    g.expect(new in there, 'the updated file is not beside the old one: ' + ', '.join(there))
    path = program(g).rpartition('/')[0] + '/' + new
    g.expect(image(g, path)[0] == checksums(g)[new], 'the updated file is not the published AppImage')
    g.expect(image(g) == before, 'the old file was changed')
    log_in_again(g)
    found = g.ask('processes', wait=30)
    g.keep('tool', dict(tool=digest, words=words.splitlines()[-12:], files=there, processes=found))
    g.expect(found, 'put.gd did not start at login after the update')
    said = g.ask('ready')['build']['version']
    g.expect(said == g.version and files(found) == {path}, 'the login after the update started ' + said)
    same_state(g, data, g.ask('state', timeout=120))
    updates_page(g)
    shows(g, 'Up to date: %s is the newest' % g.version, 'after-login')
    return 'appimageupdatetool wrote the published %s beside %s, and the next login started it.' % (g.version, old[1:])


def updated(g):
    """Updated from the build before this one the way each package is; started, and OLD."""
    if g.package == 'appimage':
        old, _ = older(g, use=False)
        offered(g)
        done = g.ask('install_update', timeout=1000)
        g.expect(done['state'] == 'installed', 'the update failed: %s' % (done.get('error') or {}).get('code'))
        started = g.ask('restart_update')
    else:
        old = g.earlier(g.channel)
        ready_to_use(g, old)
        offer = refresh(g)
        if offer != packaged(g.tag):
            g.blocked('the repository offers %s, not the build under test' % (offer or 'nothing'))
        manager(g, 'sudo -n ' + ('apt-get install -y --only-upgrade putgd' if g.package == 'deb' else
                                 'dnf --color=never upgrade -y --refresh putgd'), 'upgrading from the repository', 900)
        started = start(g)
    g.expect(started['build']['version'] == g.version, 'after the update put.gd says it is %s' % started['build']['version'])
    return old


@guest_check('update.idle', packages=('deb', 'rpm', 'appimage'), timeout=2100, red=full)
def idle_after_update(g):
    old = g.earlier(g.channel)
    ready_to_use(g, old)
    start(g)
    before = g.ask('memory', timeout=300, settle=30, seconds=180)
    g.ask('quit')
    g.go_back('clean')
    updated(g)
    g.ask('quit')
    start(g)
    g.break_here()
    used = idle(g, 30, 180)
    g.keep('compared', dict(old=old, before=before, after=used))
    return 'After the update from %s it held %.1f MiB idle (%.1f before), under 40 MiB.' % (old[1:], used['rss'], before['rss'])


# --- who is told

NEXT, AFTER = '99.101.1', '99.102.2'        # releases that only the test's own feed names


def feed(g, version):
    """The update server's own answers, naming VERSION as the newest release, on a loopback server in the guest."""
    g.ssh('mkdir -p "$HOME/map-check/feed"')
    g.put(Path(__file__).parents[1] / 'mirror.py')
    for channel in ('stable', 'nightly'):
        try:
            with urllib.request.urlopen('https://app.put.gd/update/v1/%s.json' % channel, timeout=60) as reply:
                found = json.load(reply)
        except (OSError, ValueError):
            raise CouldntRun('the update server could not be reached') from None
        text = json.dumps(found).replace(found['release']['version'], version + ('-nightly' if channel == 'nightly' else ''))
        g.ssh("cat > \"$HOME/map-check/feed/%s.json\" <<'MAP_FEED'\n%s\nMAP_FEED" % (channel, text))
    return g.ask('mirror', folder='feed', mode='whole')


def next_day(g, version):
    """put.gd is started again a day later, when the server names VERSION; what its own check finds, 5 to 15 minutes after."""
    if g.ask('processes'):
        g.ask('quit')
    g.ask('day_passes')
    address = feed(g, version)
    g.ask('start', program=g.instead or program(g), environment={'PUTGD_UPDATE_FEED_URL': address})
    due = g.ask('checked', timeout=1100, seconds=1000)
    latest = str((due.get('result') or {}).get('latest'))
    g.expect_lab(latest in (version, version + '-nightly'), "put.gd did not read the test's feed")
    time.sleep(3)
    return due


def loose_tongue(g):
    """A build that notifies forgets what it already told; in place of one that never does, the stable AppImage runs, which does."""
    g.ask('quit')
    if g.package == 'appimage' and g.channel == 'stable':
        return g.ssh('rm -- "$HOME/.local/state/putgd/update-check.json"')
    file = published(g.earlier('stable'), ASSETS[g.desktop]['appimage'])[0]
    g.instead = g.home + '/map-check/other.AppImage'
    g.ssh('chmod 755 ' + g.put(file, 'other.AppImage'))


def check_now(g, version):
    """Check now is clicked in Settings; a new look at the server has to follow, and find VERSION."""
    before = g.ask('call', method='update.status')['checkedAt']
    updates_page(g)
    click(g, 'Check now')
    end = time.monotonic() + 30
    while (now := g.ask('call', method='update.status'))['checking'] or now['checkedAt'] == before:
        g.expect(time.monotonic() < end, 'Check now did not look for updates')
        time.sleep(1)
    g.expect(version in now['result']['latest'], 'Check now found ' + now['result']['latest'])


def about(g, version):
    return [words for words in g.ask('notifications') if any(version in word for word in words)]


def notification_opens(g, version):
    """A mouse click on the notification opens the notes of that release in the browser."""
    try:
        place = g.ask('shell_spot', words=version, top=40, bottom=220)
    except CouldntRun:      # its banner is gone: the desktop keeps it in the list under the clock
        g.key('meta_l', 'v')
        time.sleep(1)
        place = g.ask('shell_spot', words=version, top=40, bottom=700)
    g.frame('notification')
    g.click_at(place['x'], place['y'], place['width'], place['height'])
    shows(g, 'releases/tag/v' + version, 'release-notes', 90)


def only_once(g):
    """A stable AppImage tells about a new version once, whatever else happens, and then about the one after it."""
    due = next_day(g, NEXT)
    g.expect(len(about(g, NEXT)) == 1, 'its own check found %s and notified %d times, not once' % (NEXT, len(about(g, NEXT))))
    if 'gnome' in g.desktop:
        notification_opens(g, NEXT)
    g.expect('Update: ' + NEXT in g.ask('tray'), 'the tray menu does not name the update')
    g.break_here()
    next_day(g, NEXT)
    g.expect(len(about(g, NEXT)) == 1, 'the day after it notified again about the same version')
    check_now(g, NEXT)
    time.sleep(5)
    g.expect(len(about(g, NEXT)) == 1, 'Check now notified about the version already told')
    next_day(g, AFTER)
    g.expect(len(about(g, AFTER)) == 1, 'it notified %d times about the next version, not once' % len(about(g, AFTER)))
    g.keep('notifications', dict(first=due, notifications=g.ask('notifications')))
    return 'Its own check told once about a new version%s, not again the day after or with Check now, and once about the one after it.' % (
        ', a click on it opened the release notes' if 'gnome' in g.desktop else '')


@guest_check('update.notifications', packages=('deb', 'rpm', 'appimage'), timeout=4200, red=loose_tongue)
def notifications(g):
    g.instead = None
    ready_to_use(g)
    g.ask('listen')
    first = start(g) and g.ask('call', method='update.status')
    told = g.package == 'appimage' and g.channel == 'stable'
    g.expect(first['notifies'] is told, 'put.gd says it %s notify' % ('will not' if told else 'will'))
    if told:
        return only_once(g)
    g.break_here()
    due = next_day(g, NEXT)
    check_now(g, NEXT)
    time.sleep(20)
    # Something else notifies: silence proves nothing unless the listener hears.
    g.ssh("gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications "
          "--method org.freedesktop.Notifications.Notify 'map check' 0 '' 'heard by the listener' '' '[]' '{}' 3000 >/dev/null")
    time.sleep(1)
    seen, tray = g.ask('notifications'), g.ask('tray')
    g.expect_lab(about(g, 'heard by the listener'), 'the listener does not hear notifications')
    g.keep('notifications', dict(status=due, notifications=seen, tray=tray))
    g.expect(not about(g, NEXT), 'it notified about %s although the user is told in Settings only' % NEXT)
    in_tray = g.package != 'appimage' and g.channel == 'stable'
    g.expect(any(entry.startswith('Update: ') for entry in tray) is in_tray, 'the tray menu %s the update' % ('hides' if in_tray else 'names'))
    updates_page(g)
    shows(g, NEXT + ('-nightly' if g.channel == 'nightly' else ''), 'settings')
    return 'Neither its own check nor Check now sent a notification about a newer version; Settings%s it.' % (
        ' and the tray menu name' if in_tray else ' names')


# --- nothing left behind

def start_up_left(g):
    """Both ways put.gd takes its start-up entry away are gone: the session's watch, and the script that looks at the next login."""
    g.ssh("systemctl --user stop 'putgd-login-startup-*.path' 'putgd-login-startup-*.service'; "
          'rm -- "$HOME/.local/share/putgd/login/start.sh"')


# What may stay in the home folder after a removal: what is the user's, and small files that do nothing alone (#2939).
STAYS = {'the settings': r'\.config/putgd/config\.json|\.local/share/putgd/destination-status\.json',
         'History': r'\.local/share/putgd/(history\.sqlite(-wal|-shm)?|(artifacts|previews)/.+|\.preview-layout-v2)',
         'the log': r'\.local/state/putgd/logs/putgd-[\w-]+\.jsonl'}
SMALL = ('.local/share/putgd/file-manager/appimage.stamp', '.local/share/putgd/file-manager/encrypted-entry-hidden',
         '.local/share/putgd/cli-path/appimage.owned', '.local/share/putgd/shortcut-state.json',
         '.local/share/putgd/resident.lock', '.local/state/putgd/update-check.json',
         '.local/state/putgd/update-install.json', '.cache/putgd/gstreamer-1.0-appimage-registry.bin')

TRACES = r"""python3 - <<'MAP_TRACES'
import json, os
from pathlib import Path
home, found = Path.home(), {}
own = [home / f for f in ('.config/putgd', '.local/share/putgd', '.local/state/putgd', '.cache/putgd')]
def note(path):
    try:
        about = path.lstat()
    except FileNotFoundError:       # gone since the folder was listed
        return
    found[str(path)] = 'folder' if path.is_dir() and not path.is_symlink() else '%d bytes of %d' % (about.st_size, about.st_mtime_ns)
for folder in own:
    for path in folder.rglob('*'):
        if path.is_symlink() or not path.is_dir():
            note(path)
for top in (home, *map(Path, ('/tmp', '/var/tmp', '/usr', '/etc', '/opt', '/var/lib/swcatalog', '/var/cache/swcatalog'))):
    for folder, folders, files in os.walk(top):
        folders[:] = [f for f in folders if Path(folder, f) not in (*own, home / 'map-check') and 'putgd-lab' not in f]
        for name in folders + files:
            if any(word in name.lower() for word in ('putgd', 'put.gd')) and 'putgd-lab' not in name:
                note(Path(folder, name))
print(json.dumps(found))
MAP_TRACES"""


def traces(g):
    """path -> its size and time: every file in the four folders put.gd keeps for itself, and whatever else is named after it in
    the home folder, the folders for temporary files and those of packages."""
    return json.loads(g.ssh(TRACES, 180))


@guest_check('update.cleanup', packages=('deb', 'rpm', 'appimage'), timeout=2100, red=start_up_left)
def cleanup(g):
    before = traces(g)
    new = lambda: {f: what for f, what in traces(g).items() if before.get(f) != what}     # a file it overwrote counts too
    old = updated(g)
    g.ask('launch_at_login')
    made = new()
    g.expect_lab(any(f.endswith('.desktop') for f in made), 'put.gd made no file that could stay behind')
    g.ask('quit')
    mine = g.ask('files')
    g.break_here()
    if g.package == 'appimage':
        if 'gnome' in g.desktop:
            g.ssh('"%s" --remove-gnome-extension' % program(g))
        g.ssh('rm -- "%s"' % program(g))
        g.expect(not backups(g), 'the update left files beside the AppImage: ' + ', '.join(backups(g)))
    else:
        remove(g)
        refresh(g)      # the software catalogue of a repository goes with the next look at the servers
    time.sleep(5)
    passing = {f: what for f, what in new().items() if f.startswith(('/tmp/', '/var/tmp/'))}     # a restart empties /tmp
    g.reboot()
    g.expect(not g.ask('processes'), 'put.gd still runs after the next login')
    left = {**passing, **new()}
    # The two terminal commands stay by design: they say that the AppImage is gone, and the next put.gd takes them away.
    commands = [f for f in left if g.package == 'appimage' and f in (g.home + '/.local/bin/putgd', g.home + '/.local/bin/putgd-cli')]
    said = {f: g.ssh('"%s" --version' % f, check=False) for f in commands}
    g.keep('left', dict(old=old, made=made, left=left, files=mine, after=g.ask('files'), commands=said))
    for code, words in said.values():
        g.expect(code == 127 and 'AppImage not found at ' + program(g) in words, 'a command left behind does not say that the AppImage is gone')
    rest = [f.replace(g.home + '/', '', 1) for f in left if f not in commands]
    small = [f for f in rest if f in SMALL]
    stay = [name for name, those in STAYS.items() if any(re.fullmatch(those, f) for f in rest)]
    unknown = sorted(f for f in rest if f not in SMALL and not re.fullmatch('|'.join(STAYS.values()), f))
    g.expect(not unknown, 'files were left behind: ' + ', '.join(unknown[:4]))
    g.expect(g.ask('files') == mine, 'the removal changed the settings or History')
    if commands:
        stay.append('%d commands that say the AppImage is gone' % len(commands))
    if small:
        stay.append('%d small files (%s)' % (len(small), ', '.join(f.rpartition('/')[2] for f in small)))
    return 'After the update from %s and a removal, only this of put.gd is left: %s.' % (old[1:], ', '.join(stay))


# --- the AppImage's own way to the other channel

DIALOG = 'Switch to an older version — put.gd'


def choose_channel(g, other):
    """The other channel in Settings, and Check now; put.gd's status after it."""
    updates_page(g)
    if 'gnome' in g.desktop:
        g.click(SETTINGS, 'Nightly' if other == 'stable' else 'Stable', roles=['combo box'])
        time.sleep(.5)
        g.key('up' if other == 'stable' else 'down')
        g.key('ret')
        time.sleep(1)
    else:
        g.ask('patch', change={'preferences': {'updates': {'channel': other}}})
    status = g.ask('call', method='update.status')
    g.expect(status['channel'] == other, 'Settings still follows %s' % status['channel'])
    click(g, 'Check now')
    end = time.monotonic() + 60
    while (status := g.ask('call', method='update.status'))['checking'] or (status.get('result') or {}).get('channel') != other:
        g.expect_lab(time.monotonic() < end and not status.get('error'), 'the update server did not answer')
        time.sleep(1)
    return status


def settings_copies(g):
    return g.ssh('cd "$HOME/.config/putgd" && for f in config.before-older-version-*.json; do [ ! -e "$f" ] || sha256sum < "$f"; done').split()[::2]


def install_other(g, other, found, older):
    """Press the button that names the other channel's release; an older one is asked about first, and Cancel means no."""
    label, before = 'Switch to %s %s' % (other, found['latest']), image(g)
    if not older:
        return pressed(g, label)
    button = label + ' (older)'
    copies, settings = settings_copies(g), g.ask('state')['settings']
    install = g.ask('call', method='update.status')['install']
    click(g, button)
    shows(g, '%s (older than %s)? An older version may not open settings or history saved by a newer one' % (label, g.ask('ready')['build']['version']),
          'asked')
    click(g, 'Cancel', DIALOG)
    time.sleep(2)
    now = g.ask('call', method='update.status')['install']
    g.expect(now == install and image(g) == before and settings_copies(g) == copies, 'Cancel did not stop the switch')
    click(g, button)
    click(g, label, DIALOG)
    done = followed(g, install)
    # Settings that did not change since the last copy need no second one.
    g.expect(set(settings_copies(g)) == {*copies, settings}, 'there is no copy of the settings from before the older version')
    return done


def switch(g, other, tag=None):
    """From Settings to the newest build of OTHER, which has to be TAG, restarted into it; what put.gd said."""
    status = choose_channel(g, other)
    found, before = status['result'], image(g)
    if tag and found['tag'] != tag:
        g.blocked('the update server offers %s, not the build under test' % found['latest'])
    older = bool((status['install'].get('switch') or {}).get('older'))
    said = {'status': status, 'older': older}
    if older:
        said['refused'] = reply = g.ask('refusal', channel=other)
        g.expect(reply and reply['code'] == 'update_switch_older', 'the switch went to an older build without asking')
        g.expect(image(g) == before, 'the refused switch changed the file')
    done = said['install'] = install_other(g, other, found, older)
    if not g.broken:
        g.break_here()
    g.expect(done['state'] == 'installed', failure(done))
    replaced(g, before, found['tag'])
    said['ran'] = restart(g, found['latest'])
    after = g.ask('call', method='update.status')
    g.expect(after['channel'] == other, 'after the switch Settings follows ' + after['channel'])
    updates_page(g)
    said['screen'] = shows(g, 'to %s %s with' % (other, found['latest']), 'switched-to-' + other)
    return said


@guest_check('update.appimage-channel', packages=APPIMAGE, timeout=3000, red=old_file_back)
def appimage_channel(g):
    other = 'nightly' if g.channel == 'stable' else 'stable'
    ready_to_use(g)
    start(g)
    g.ask('seed', timeout=180, capture=False)
    # A changed release of the other channel, from a server that has all of its genuine files.
    status, before = choose_channel(g, other), image(g)
    found, older = status['result'], bool((status['install'].get('switch') or {}).get('older'))
    g.ask('quit')
    address = mirror(g, 'image', found['tag'])
    start(g, environment={'PUTGD_UPDATE_MIRROR_URL': address, 'PUTGD_UPDATE_RELEASE_URL': address})
    updates_page(g)
    changed = install_other(g, other, found, older)
    g.expect(changed['state'] == 'failed' and changed['error']['code'] == 'update_verification_failed', 'a changed %s release was not refused' % other)
    g.expect(image(g) == before, 'the refused switch changed the file')
    shows(g, changed['error']['message'], 'changed-release')
    g.ask('quit')
    start(g)
    g.ask('patch', change={'preferences': {'updates': {'channel': g.channel}}})
    data = g.ask('state', timeout=120)
    there = switch(g, other)
    back = switch(g, g.channel, g.tag)
    now = g.ask('state', timeout=120)
    g.expect(now['total'] == data['total'] and now['history'] == data['history'], 'the switches changed History')
    g.keep('switches', dict(changed=changed, there=there, back=back))
    return 'It went from %s to %s %s and back, asked before an older build and copied the settings, refused a changed release, and kept History.' % (
        g.version, other, found['latest'])


# --- programs that put AppImages into the menu

LAUNCHER = 'https://github.com/TheAssassin/AppImageLauncher/releases/download/v3.0.0-beta-3/appimagelauncher_3.0.0-beta-2-gha287.96cb937_'
GEAR_LEVER = 'flatpak run it.mijorus.gearlever'


def old_file_in_menu(g):
    """The old version is put back where the update replaced it."""
    g.ssh('cp "$HOME/map-check/before.AppImage" "%s"' % g.entry['appimage'])


def through_menu(g, old, listed):
    """Update from the integrator's menu entry; the entry, the record and the one file must still belong together."""
    entries = g.ask('entries')
    g.expect_lab(len(entries) == 1, 'the integrator made %d menu entries' % len(entries))
    entry = g.entry = entries[0]
    record = g.ssh(listed) if listed else ''
    g.ssh('cp "%s" "$HOME/map-check/before.AppImage"' % entry['appimage'])
    before = image(g, entry['appimage'])
    started = g.ask('launch', file=entry['file'])
    g.expect_lab(started['build']['version'] == old[1:], 'the menu entry started ' + started['build']['version'])
    offered(g)
    done = g.ask('install_update', timeout=1000)
    g.expect(done['state'] == 'installed', 'the update failed: %s' % (done.get('error') or {}).get('code'))
    started = g.ask('restart_update')
    g.expect(started['build']['version'] == g.version, 'after the restart put.gd says it is %s' % started['build']['version'])
    g.ask('quit')
    if not g.broken:
        g.break_here()
    now = image(g, entry['appimage'])
    g.expect(now[0] == checksums(g)[g.artifact().name], 'the file in the menu is not the published AppImage')
    g.expect(now[1:] == before[1:], 'the update changed the mode or owner of the file')
    time.sleep(5)       # an integrator watches its folder
    after = g.ask('entries')
    g.expect(after == entries, 'the update changed the menu entry, or there is another one: %d' % len(after))
    g.expect(not listed or g.ssh(listed) == record, "the integrator's own list changed")
    left = g.ssh('ls -A "$(dirname "%s")" | grep putgd-update; true' % entry['appimage']).split()
    g.expect(not left, 'the update left files behind: ' + ', '.join(left))
    started = g.ask('launch', file=entry['file'])
    g.expect(started['build']['version'] == g.version and files(started['processes']) == {entry['appimage']},
             'the menu entry starts ' + started['build']['version'])
    g.ask('call', method='ui.show', params={'view': 'updates'})
    time.sleep(3)
    g.frame('after-' + entry['file'].rpartition('/')[2][:12])
    g.ask('quit')
    return dict(entry=entry, record=record, install=done)


def by_gear_lever(g, old):
    """A new copy of OLD, updated by Gear Lever itself: the published file, and the menu entry starts it."""
    g.ssh('%s --remove "%s" --delete -y' % (GEAR_LEVER, g.entry['appimage']), 180)
    install_file(g, old)
    g.ssh('mv "%s" "$HOME/map-check/put.gd.AppImage"; %s --integrate "$HOME/map-check/put.gd.AppImage" -y' % (program(g), GEAR_LEVER), 180)
    entries = g.ask('entries')
    g.expect_lab(len(entries) == 1, 'Gear Lever made %d menu entries' % len(entries))
    path = entries[0]['appimage']
    g.expect_lab(image(g, path)[0] == checksums(g, old)[g.artifact(old).name], 'Gear Lever did not take the older put.gd')
    code, words = g.ssh('%s --update "%s" -y' % (GEAR_LEVER, path), 900, check=False)
    now = g.ask('entries')
    g.expect(image(g, path)[0] == checksums(g)[g.artifact().name], 'Gear Lever did not update put.gd: ' + words.strip()[-80:])
    g.expect(len(now) == 1 and now[0]['appimage'] == path, 'Gear Lever left %d menu entries' % len(now))
    started = g.ask('launch', file=now[0]['file'])
    g.expect(started['build']['version'] == g.version, 'the menu entry starts ' + started['build']['version'])
    g.ask('quit')
    return dict(status=code, words=words.splitlines()[-6:], entry=now[0])


@guest_check('update.integrators', packages=APPIMAGE, desktops=('ubuntu-gnome-wayland', 'fedora-gnome-wayland', 'mint-cinnamon-x11',
                                                                'kubuntu-kde-wayland'), timeout=3600, red=old_file_in_menu)
def integrators(g):
    old, seen = g.earlier(g.channel), {}
    # AppImageLauncher
    package = download(LAUNCHER + ('amd64.deb' if g.package_manager == 'apt' else 'x86_64.rpm'))
    g.put(package, package.name)
    manager(g, 'sudo -n %s install -y "$HOME/map-check/%s"' % ('apt-get' if g.package_manager == 'apt' else 'dnf', package.name),
            'installing AppImageLauncher', 600)
    install_file(g, old)
    g.ssh('systemctl --user daemon-reload; systemctl --user enable --now appimagelauncherd; ail-cli integrate "%s"' % program(g), 180)
    seen['appimagelauncher'] = through_menu(g, old, None)
    g.ssh('systemctl --user disable --now appimagelauncherd; ail-cli unintegrate "%s"; rm -f -- "%s"' % ((g.entry['appimage'],) * 2), 60)
    # Gear Lever
    manager(g, 'command -v flatpak >/dev/null || sudo -n %s install -y flatpak' % ('apt-get' if g.package_manager == 'apt' else 'dnf'),
            'installing Flatpak', 600)
    code, words = g.ssh('flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo && '
                        'flatpak install --user -y --noninteractive flathub it.mijorus.gearlever', 1500, check=False)
    g.expect_lab(code == 0, 'Gear Lever could not be installed')
    install_file(g, old)
    g.ssh('mv "%s" "$HOME/map-check/put.gd.AppImage"; %s --integrate "$HOME/map-check/put.gd.AppImage" -y' % (program(g), GEAR_LEVER), 180)
    seen['gearlever'] = through_menu(g, old, GEAR_LEVER + ' --list-installed')
    words = g.ssh(GEAR_LEVER + ' --list-updates', 180)
    g.expect('put.gd' not in words and 'No updates' in words, 'Gear Lever still offers an update: ' + words.strip()[-80:])
    seen['by gear lever'] = by_gear_lever(g, old)
    g.keep('integrators', dict(old=old, launcher=package.name, **seen))
    return ('Updated from the menu entries of AppImageLauncher and Gear Lever, each entry and record stayed and starts %s; '
            "Gear Lever's own Update did the same." % g.version)


# --- the software centre

@guest_check('update.discovery', packages=NATIVE, desktops=tuple(d for d, c in CENTRES.items() if c[1]), timeout=1800, red=no_repository)
def discovery(g):
    before = g.ask('left')
    add_repository(g)
    offer = refresh(g)
    if offer != packaged(g.tag):
        g.blocked('the repository offers %s, not the build under test' % (offer or 'nothing'))
    g.break_here()
    packagekit(g, 'refresh')
    shown = seen_in(g, CENTRES[g.desktop][1], ('put.gd', 'Putgd'))
    time.sleep(5)
    g.frame('found')
    g.keep('shown', shown)
    g.expect(any(re.search(r'put\.gd|Putgd', t) and 'search' not in t.lower() for t in shown), 'the software centre does not find put.gd')
    packagekit(g, 'install')
    g.expect(installed(g) == packaged(g.tag), 'the installation left %s' % installed(g))
    binaries(g, g.artifact())
    remove(g)
    left = sorted(set(g.ask('left')) - set(before))
    g.keep('left', left)
    g.expect(not left, 'files were left behind: ' + ', '.join(f.rpartition('/')[2] for f in left[:4]))
    return 'Its software centre finds put.gd, the back end installs %s, and a removal leaves nothing.' % g.version
