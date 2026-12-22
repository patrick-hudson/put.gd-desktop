"""From the last published build to this one, by every way a user has."""
import re
import shlex
import time
import urllib.request

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import (NATIVE, add_repository, binaries, checksums, image, install_file, installed, manager, packaged, program,
                                     ready_to_use, refresh, start)
from tools.lab.map_suite.checks.lifecycle import full, idle
from tools.lab.map_suite.checks.packages import remove, same_state
from tools.lab.map_suite.checks.repositories import CENTRES, no_repository, offered, packagekit, seen_in
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.suite import BASE

APPIMAGE = ('appimage',)


# --- the AppImage's own update

def older(g, use=True):
    """The build before this one, installed, running and used a little."""
    old = g.earlier(g.channel)
    ready_to_use(g, old)
    started = start(g)
    g.expect_lab(started['build']['version'] == old[1:], 'the older put.gd did not start')
    return old, g.ask('seed', timeout=180, capture=False) if use else None


def replaced(g, before):
    """The AppImage at its own path is this release's, with the mode and owner it had."""
    now = image(g)
    g.expect(now[0] == checksums(g)[g.artifact().name], 'the file is not the published AppImage')
    g.expect(now[1:] == before[1:], 'the file had mode and owner %s and has %s' % (' '.join(before[1:]), ' '.join(now[1:])))


def backups(g):
    return g.ssh('ls -A "$HOME/Applications"').split()


def spoiled(g):
    """One byte of the file the update put in place is another."""
    g.ssh('printf x >> "%s"' % program(g))


def pressed(g):
    """Download and install, by its own button in Settings."""
    g.ask('call', method='ui.show', params={'view': 'updates'})
    g.ask('press', title='put.gd', button='Download and install')
    end = time.monotonic() + 900
    while (install := g.ask('call', method='update.status')['install'])['running'] or install['state'] == 'idle':
        g.expect_lab(time.monotonic() < end, 'the update did not end in 15 minutes')
        time.sleep(2)
    return install


@guest_check('update.appimage-in-app', packages=APPIMAGE, timeout=2400, red=spoiled)
def in_app(g):
    old, data = older(g)
    status = offered(g)
    g.expect(status['result']['updateAvailable'] and status['install']['available'], 'put.gd does not offer the update')
    before, first = image(g), g.ask('processes')
    mounted = g.ask('mounts')
    done = pressed(g)
    g.frame('installed')
    g.break_here()
    g.expect(done['state'] == 'installed', 'the update failed: %s' % (done.get('error') or {}).get('code'))
    replaced(g, before)
    result = done['result']
    g.expect(result['method'] == 'zsync' and result['zsync']['used'], 'it downloaded the whole file instead of what changed')
    size = g.artifact().stat().st_size
    g.expect(result['downloadedBytes'] < size / 2, 'it downloaded %d of %d MB' % (result['downloadedBytes'] >> 20, size >> 20))
    g.expect(done['restartRequired'], 'Settings does not ask for the restart')
    started = g.ask('restart_update')
    g.expect(started['build']['version'] == g.version, 'after the restart put.gd says it is %s' % started['build']['version'])
    after = g.ask('processes')
    g.expect({p['appimage'] for p in after} == {program(g)}, 'another file than the updated one runs')
    now = g.ask('mounts')
    g.expect(len(now) == 1 and not set(now) & set(mounted), '%d mounts of the AppImage are left, not one' % len(now))
    g.expect(backups(g) == ['put.gd.AppImage'], 'the first start left files beside it: ' + ', '.join(backups(g)))
    same_state(g, data, g.ask('state', timeout=120))
    g.ask('call', method='ui.show', params={'view': 'updates'})
    shown = g.ask('window', title='put.gd')
    g.frame('updated')
    g.keep('zsync', dict(old=old, install=done, before=first, after=after, mounts=[mounted, now], shown=shown))
    # The same again from a server that can not send parts: the whole file is the way out.
    g.ask('quit')
    install_file(g, old)
    g.ssh('mv "$HOME/.local/state/putgd" "$HOME/map-check/first-state"')
    address = mirror(g, 'whole')
    start(g, environment={'PUTGD_UPDATE_MIRROR_URL': address})
    offered(g)
    done = g.ask('install_update', timeout=1000)
    asked = g.ask('requests', folder='release')
    g.keep('whole-file', dict(install=done, requests=asked))
    g.expect(done['state'] == 'installed', 'the whole-file update failed: %s' % (done.get('error') or {}).get('code'))
    replaced(g, before)
    result = done['result']
    g.expect(result['method'] == 'download' and result['zsync']['fallbackReason'] == 'range_refused',
             'it did not fall back to the whole file as it should')
    g.expect(any(r['part'] for r in asked) and any(not r['part'] and r['file'].endswith('.AppImage') for r in asked),
             'the server never saw the request for parts and then the whole file')
    started = g.ask('restart_update')
    g.expect(started['build']['version'] == g.version, 'after the restart put.gd says it is %s' % started['build']['version'])
    return 'Settings updated %s to %s by downloading only what changed, and again as a whole file; one program ran after each restart.' % (
        old[1:], g.version)


def mirror(g, mode):
    """This release's own files on a loopback server in the guest."""
    from pathlib import Path
    package = g.artifact()
    if g.ssh('[ -e "$HOME/map-check/release" ] && echo there || true').strip() != 'there':
        g.ssh('mkdir "$HOME/map-check/release"')
        g.put(Path(__file__).parents[1] / 'mirror.py')
        g.put(package, 'release/' + package.name)
        kept = package.parent
        for name in ('SHA256SUMS', 'SHA256SUMS.minisig', package.name + '.zsync'):
            if not (kept / name).exists():
                try:
                    with urllib.request.urlopen('https://pkg.put.gd/releases/%s/%s' % (g.tag, name), timeout=60) as reply:
                        (kept / name).write_bytes(reply.read())
                except OSError:
                    raise CouldntRun('the release files could not be downloaded') from None
            g.put(kept / name, 'release/' + name)
    return g.ask('mirror', folder='release', mode=mode)


# --- starting at login after an update

def old_file_back(g):
    """The old version is put back where the update replaced it."""
    g.ssh('cd "$HOME/Applications" && mv .putgd-update-backup-*.AppImage put.gd.AppImage')


@guest_check('update.login', packages=APPIMAGE, timeout=1800, red=old_file_back)
def login_after_update(g):
    old, _ = older(g, use=False)
    g.ask('launch_at_login')
    offered(g)
    done = g.ask('install_update', timeout=1000)
    g.expect(done['state'] == 'installed' and done['restartRequired'], 'the update failed: %s' % (done.get('error') or {}).get('code'))
    running = g.ask('call', method='update.status')['build']['version']
    g.expect(running == old[1:], 'put.gd restarted by itself')
    g.break_here()
    g.reboot()
    found = g.ask('processes', wait=30)
    g.keep('login', dict(install=done, processes=found))
    g.expect(found, 'put.gd did not start at login after the update')
    said = g.ask('ready')['build']['version']
    g.expect(said == g.version, 'the login after the update started %s' % said)
    g.expect({p['appimage'] for p in found} == {program(g)}, 'another file than the updated one runs')
    g.frame('after-login')
    return 'Updated from %s and never restarted by hand, the next login started %s from the same file.' % (old[1:], g.version)


# --- every refusal

def folder_writable(g):
    """The folder can be written to after all, so nothing stands in the way of the update."""
    g.ssh('chmod 755 "$HOME/Applications"')


def refused(g, code, what, show=True, **parameters):
    """put.gd says no with CODE and shows why, and the file is as it was."""
    before = image(g)
    reply = g.ask('refusal', timeout=1000, show=show, **parameters)
    g.expect(reply is not None, 'the update was installed although ' + what)
    g.expect(reply['code'] == code, 'it was refused as %s, not %s, although %s' % (reply['code'], code, what))
    if show:
        g.expect(any(reply['message'] in text for text in reply['shown']), 'Settings does not show why, although ' + what)
    g.expect(image(g) == before, 'the refused update changed the file')
    return reply


@guest_check('update.refusals', packages=APPIMAGE, timeout=2400, red=folder_writable)
def refusals(g):
    old, _ = older(g)
    offered(g)
    found, path = {}, program(g)
    g.ssh('chmod 555 "$HOME/Applications"')
    g.break_here()
    found['folder'] = refused(g, 'update_image_not_writable', 'its folder can not be written to')
    g.frame('folder')
    g.ssh('chmod 755 "$HOME/Applications"')
    g.root('chown root:root ' + path)
    found['owner'] = refused(g, 'update_image_not_writable', 'the file belongs to another user')
    g.root('chown "$(stat -c %%U:%%G %s)" %s' % (g.home, path))
    g.ask('slow_upload', seconds=60)
    found['busy'] = refused(g, 'update_install_busy', 'an upload was running', show=False)
    g.ask('slow_upload', seconds=0)
    g.ask('quit')
    # A changed release, served by a server that has all of its genuine files.
    address = mirror(g, 'image')
    start(g, environment={'PUTGD_UPDATE_MIRROR_URL': address, 'PUTGD_UPDATE_RELEASE_URL': address})
    offered(g)
    found['image'] = refused(g, 'update_verification_failed', 'the downloaded file was changed', method='download')
    mirror(g, 'unsigned')
    found['unsigned'] = refused(g, 'update_signature_invalid', 'the list of checksums had no signature')
    mirror(g, 'sums')
    found['sums'] = refused(g, 'update_signature_invalid', 'the list of checksums was rewritten')
    g.frame('sums')
    mirror(g, 'whole')
    done = g.ask('install_update', timeout=1000)
    g.expect(done['state'] == 'installed', 'the genuine release was refused as well: %s' % (done.get('error') or {}).get('code'))
    found['waiting'] = refused(g, 'update_restart_required', 'an update was waiting for the restart', show=False)
    g.ask('quit')
    # A folder with room for one copy only.
    size = g.artifact().stat().st_size
    g.root('mount -t tmpfs -o size=%d,mode=755,uid=$(stat -c %%u %s) tmpfs %s/Applications' % (size + (64 << 20), g.home, g.home))
    install_file(g, old)
    g.ssh('mv "$HOME/.local/state/putgd" "$HOME/map-check/state-of-the-first"')
    start(g)
    offered(g)
    found['room'] = refused(g, 'update_disk_full', 'there was no room for a second copy')
    g.frame('room')
    g.keep('refusals', found)
    return 'All %d reasons were given and left the file as it was: %s.' % (
        len(found), 'folder, owner, running upload, changed file, missing and wrong signature, waiting restart, no room')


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


def stale_file(g):
    """The file is the release before this one, under the same name."""
    install_file(g, g.earlier(g.channel))


@guest_check('update.zsync-check', packages=APPIMAGE, timeout=1200, red=stale_file)
def zsync_check(g):
    install_file(g)
    start(g)
    offered(g)
    g.ask('quit')
    digest = updater(g)
    g.break_here()
    newest = says(g, program(g))
    g.keep('newest', dict(tool=digest, updateAvailable=newest))
    g.expect(not newest, 'appimageupdatetool offers an update for the newest build')
    old = g.earlier(g.channel)
    install_file(g, old)
    g.expect(says(g, program(g)), 'appimageupdatetool finds no update for ' + old[1:])
    return 'appimageupdatetool finds an update for %s and none for %s, as the server has it.' % (old[1:], g.version)


def wrong_update(g):
    """One byte of the file the tool wrote is another."""
    g.ssh('cd "$HOME/Applications"; for f in putgd-*.AppImage; do printf x >> "$f"; done')


@guest_check('update.appimageupdatetool', packages=APPIMAGE, timeout=1800, red=wrong_update)
def update_tool(g):
    old, data = older(g)
    g.ask('launch_at_login')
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
    g.reboot()
    found = g.ask('processes', wait=30)
    g.keep('tool', dict(tool=digest, words=words.splitlines()[-12:], files=there, processes=found))
    g.expect(found, 'put.gd did not start at login after the update')
    said = g.ask('ready')['build']['version']
    g.expect(said == g.version and {p['appimage'] for p in found} == {path}, 'the login after the update started ' + said)
    same_state(g, data, g.ask('state', timeout=120))
    g.frame('after-login')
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

def forgetful(g):
    """An AppImage forgets which version it already told the user about; a package has lost its repository, whose updater would tell."""
    g.ask('quit')
    if g.package != 'appimage':
        no_repository(g)
    g.ssh('rm -f -- "$HOME"/.local/state/putgd/update*.json')
    start(g)


@guest_check('update.notifications', packages=('deb', 'rpm', 'appimage'), timeout=2700, red=forgetful)
def notifications(g):
    ready_to_use(g, old := g.earlier(g.channel))
    g.ask('listen')
    start(g)
    first = g.ask('call', method='update.status')
    told = g.package == 'appimage' and g.channel == 'stable'
    g.expect(first['notifies'] is told, 'put.gd says it %s notify' % ('will not' if told else 'will'))
    due = g.ask('checked', timeout=1100, seconds=1000)       # its own check, 5 to 15 minutes after the start
    if (due.get('result') or {}).get('tag') != g.tag:
        g.blocked('the update server offers %s, not the build under test' % ((due.get('result') or {}).get('latest') or 'nothing'))
    time.sleep(5)
    g.frame('after-the-check')
    about = lambda: [words for words in g.ask('notifications') if any(g.version in word for word in words)]
    g.expect(len(about()) == int(told), 'it notified %d times about %s, not %d' % (len(about()), g.version, told))
    g.break_here()
    if not g.broken:
        g.ask('quit')
        start(g)
    g.ask('call', method='update.check')
    if g.broken:
        g.ask('checked', timeout=1100, seconds=1000)
    time.sleep(20)
    g.keep('notifications', dict(old=old, status=due, notifications=g.ask('notifications')))
    g.expect(len(about()) == int(told), 'after a restart it notified %d times about %s, not %d' % (len(about()), g.version, told))
    return ('It told once about %s, and not again after a restart and Check now.' if told else
            'Neither its own check nor Check now sent a notification about %s; Settings has it.') % g.version


# --- nothing left behind

def start_up_left(g):
    """The start-up entry stays behind, with nothing to take it away."""
    g.ssh("systemctl --user stop 'putgd-login-startup-*.path' 'putgd-login-startup-*.service'; "
          'cp "$HOME/.config/autostart/putgd.desktop" "$HOME/map-check/entry"')
    g.leave = 'cp "$HOME/map-check/entry" "$HOME/.config/autostart/putgd.desktop"'


@guest_check('update.cleanup', packages=('deb', 'rpm', 'appimage'), timeout=2100, red=start_up_left)
def cleanup(g):
    before, g.leave = g.ask('left'), 'true'
    old = updated(g)
    g.ask('launch_at_login')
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
    g.ssh(g.leave)
    g.reboot()
    g.expect(not g.ask('processes'), 'put.gd still runs after the next login')
    left = sorted(set(g.ask('left')) - set(before))
    g.keep('left', dict(old=old, left=left, files=mine))
    g.expect(not left, 'files were left behind: ' + ', '.join(f.rpartition('/')[2] for f in left[:4]))
    g.expect(g.ask('files') == mine, 'the removal changed the settings or History')
    return 'After the update from %s and a removal, nothing of put.gd is left but the settings and History.' % old[1:]


# --- the AppImage's own way to the other channel

def switch(g, other, tag):
    """Ask for OTHER, whose newest build is TAG, and restart into it; what put.gd said."""
    g.ask('patch', change={'preferences': {'updates': {'channel': other}}})
    status = g.ask('call', method='update.check')
    found = status['result']
    g.expect(status['channel'] == other, 'Settings still follows %s' % status['channel'])
    if tag and found['tag'] != tag:
        g.blocked('the update server offers %s, not the build under test' % found['latest'])
    older = bool((status['install'].get('switch') or {}).get('older'))
    before = image(g)
    said = {'status': status, 'older': older}
    if older:
        reply = g.ask('refusal', channel=other)
        g.expect(reply and reply['code'] == 'update_switch_older', 'the switch went to an older build without asking')
        g.expect(image(g) == before, 'the refused switch changed the file')
        said['refused'] = reply
    done = said['install'] = g.ask('install_update', timeout=1000, channel=other, **({'allowOlder': True} if older else {}))
    if not g.broken:
        g.break_here()
    g.expect(done['state'] == 'installed', 'the switch failed: %s' % (done.get('error') or {}).get('code'))
    now = image(g)
    g.expect(now[0] == found['asset']['sha256'], 'the file is not the published AppImage of ' + other)
    g.expect(now[1:] == before[1:], 'the switch changed the mode or owner of the file')
    started = g.ask('restart_update')
    g.expect(started['build']['version'] == found['latest'], 'after the switch put.gd says it is %s' % started['build']['version'])
    after = g.ask('call', method='update.status')
    g.expect(after['channel'] == other, 'after the switch Settings follows ' + after['channel'])
    return said


@guest_check('update.appimage-channel', packages=APPIMAGE, timeout=2400, red=old_file_back)
def appimage_channel(g):
    other = 'nightly' if g.channel == 'stable' else 'stable'
    ready_to_use(g)
    start(g)
    data = g.ask('seed', timeout=180, capture=False)
    there = switch(g, other, None)
    g.ask('call', method='ui.show', params={'view': 'updates'})
    time.sleep(3)
    g.frame('switched')
    back = switch(g, g.channel, g.tag)
    now = g.ask('state', timeout=120)
    g.expect(now['total'] == data['total'] and now['history'] == data['history'], 'the switches changed History')
    g.keep('switches', dict(there=there, back=back))
    return 'It went from %s to %s %s and back, asked before an older build, and kept History.' % (
        g.version, other, there['status']['result']['latest'])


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
    g.expect(started['build']['version'] == g.version and {p['appimage'] for p in started['processes']} == {entry['appimage']},
             'the menu entry starts ' + started['build']['version'])
    g.ask('call', method='ui.show', params={'view': 'updates'})
    time.sleep(3)
    g.frame('after-' + entry['file'].rpartition('/')[2][:12])
    g.ask('quit')
    return dict(entry=entry, record=record, install=done)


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
    g.keep('integrators', dict(old=old, launcher=package.name, **seen))
    return "Updated from the menu entries of AppImageLauncher and Gear Lever, each entry and record stayed and starts %s." % g.version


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
