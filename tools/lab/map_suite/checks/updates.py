"""From the last published build to this one, by every way a user has."""
import json
import re
import shlex
import time
import urllib.request

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import (NATIVE, REPOSITORY, add_repository, binaries, checksums, image, install_file, installed, manager, packaged, program,
                                     ready_to_use, refresh, start, with_companion)
from tools.lab.map_suite.checks.lifecycle import EVERY, full, idle
from tools.lab.map_suite.checks.packages import lost_row, remove, repository_upgrade, same_state
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.suite import BASE

APPIMAGE = ('appimage',)


# --- the AppImage's own update

def offered(g):
    """Check now names this build; otherwise it is not the newest any more and nothing can be said about it."""
    status = g.ask('call', method='update.check')
    found = status.get('result') or {}
    if found.get('tag') != g.tag:
        g.blocked('the update server offers %s, not the build under test' % (found.get('latest') or 'nothing'))
    return status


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


# --- apt and dnf

def other_signature(g):
    """What the repository serves is signed by somebody the computer does not trust: its file names another key."""
    other = 'nightly' if g.channel == 'stable' else 'stable'
    if g.package == 'deb':
        g.root("f=%s; { sed '/^Signed-By/,$d' $f; sed -n '/^Signed-By/,$p' /usr/share/putgd/repo/putgd-%s.sources; } > /etc/apt/putgd.tmp; "
               "mv /etc/apt/putgd.tmp $f" % (REPOSITORY['deb'], other))
    else:
        g.root('cd /etc/pki/rpm-gpg && cat RPM-GPG-KEY-putgd-%s > RPM-GPG-KEY-putgd-%s' % (other, g.channel))


@guest_check('update.apt-dnf', packages=NATIVE, timeout=1200, red=other_signature)
def apt_dnf(g):
    old = g.earlier(g.channel)
    install_file(g, old)
    g.expect(installed(g) == packaged(old), 'the package manager has %s, not %s' % (installed(g), packaged(old)))
    shipped = g.ssh('sha256sum < ' + REPOSITORY[g.package])
    g.expect(shipped == g.ssh('sha256sum < /usr/share/putgd/repo/putgd-%s.%s' % (g.channel, {'deb': 'sources', 'rpm': 'repo'}[g.package])),
             'the package installed another repository file than its own')
    g.break_here()
    offer = refresh(g)
    if offer != packaged(g.tag) and not g.broken:
        g.blocked('the repository offers %s, not the build under test' % (offer or 'nothing'))
    words = manager(g, 'sudo -n ' + ('apt-get install -y --only-upgrade putgd' if g.package == 'deb' else
                                     'dnf --color=never upgrade -y --refresh putgd'), 'upgrading from the repository', 900)
    g.expect('conffile' not in words.lower(), 'the upgrade asked about a changed configuration file')
    g.expect(installed(g) == packaged(g.tag), 'after the upgrade the package manager has %s' % installed(g))
    hashes = binaries(g, g.artifact())
    g.expect(g.ssh('sha256sum < ' + REPOSITORY[g.package]) == shipped, 'the upgrade changed the repository file')
    g.keep('upgrade', dict(old=old, programs=hashes, transaction=words.splitlines()[-40:]))
    return 'The signed repository upgraded %s to %s without a question, and its file stayed as it was.' % (old[1:], g.version)


@guest_check('update.keeps-data', packages=NATIVE, timeout=1800, red=lost_row)
def keeps_data(g):
    sentence = repository_upgrade(g, g.earlier(g.channel))
    link = next(row for row in g.ask('state')['history'] if row['link'])
    g.expect(g.ask('link', url=link['link'])['sha256'] == link['sha256'], 'the link no longer opens the picture')
    g.ask('store_key')
    said = g.ask('delete', timeout=120, id=link['id'])
    gone = g.ask('link', url=link['link'])
    g.keep('deleted', dict(link=link, said=said, after=gone))
    g.expect(said['remoteStatus'] == 'removed', 'after Delete from destination History says ' + str(said['remoteStatus']).replace('_', ' '))
    g.expect(gone.get('status') == 404, 'Delete from destination left the file at its link')
    return sentence


# --- Settings of a repository install

def no_repository(g):
    """The repository file is switched off, as a distribution upgrade does it."""
    g.root("printf 'Enabled: no\n' > /etc/apt/putgd.tmp; cat {0} >> /etc/apt/putgd.tmp; mv /etc/apt/putgd.tmp {0}".format(REPOSITORY['deb'])
           if g.package == 'deb' else "sed -i 's/^enabled=1/enabled=0/' " + REPOSITORY['rpm'])


@guest_check('update.repo-settings', packages=NATIVE, timeout=1500, red=no_repository)
def repo_settings(g):
    old = g.earlier(g.channel)
    ready_to_use(g, old)
    g.break_here()
    start(g)
    status = offered(g)
    g.expect(status['channelSource'] == 'repository' and status['action']['kind'] == 'software-updates',
             "Settings does not follow put.gd's repository")
    g.expect(status['channel'] == g.channel and status['result']['updateAvailable'], 'Settings does not offer the newer version')
    g.expect(status['notifies'] is False, 'put.gd would also announce what the system updater announces')
    reply = g.ask('refusal')
    g.expect(reply and reply['code'] == 'update_install_unavailable', 'a package offers to replace itself')
    g.ask('call', method='ui.show', params={'view': 'updates'})
    shown, opened = g.ask('buttons', title='put.gd'), []
    g.frame('updates')
    g.expect('Download and install' not in shown, 'Settings offers a package to download itself')
    if status['action']['updater']:
        g.expect('Open software updates' in shown, "Settings does not lead to the system's updater")
        before = set(g.ask('programs'))
        g.ask('press', title='put.gd', button='Open software updates')
        time.sleep(15)
        opened = [name for name in set(g.ask('programs')) - before if status['action']['updater']['id'] in name]
        g.frame('updater')
        g.expect(opened, 'Open software updates opened nothing')
    else:       # Ubuntu has none that put.gd can open; it gives the command
        g.expect('Copy the update command' in shown and 'Open software updates' not in shown, 'Settings does not give the command either')
    g.ask('quit')
    refresh(g)
    manager(g, 'sudo -n ' + ('apt-get install -y --only-upgrade putgd' if g.package == 'deb' else
                             'dnf --color=never upgrade -y --refresh putgd'), 'upgrading from the repository', 900)
    start(g)
    after = offered(g)
    g.expect(after['result']['updateAvailable'] is False, 'Settings still offers the installed version')
    g.keep('settings', dict(old=old, before=status, buttons=shown, opened=opened, refusal=reply, after=after))
    return "Settings follows put.gd's repository, %s, and says it is up to date after the upgrade." % (
        "opens the system's updater" if opened else 'gives the update command')


# --- the other channel, with the commands Settings shows

def spoiled_channel_file(g):
    """The copy of the other channel's repository file that the package carries names the wrong suite."""
    other = 'nightly' if g.channel == 'stable' else 'stable'
    ending = {'deb': 'sources', 'rpm': 'repo'}[g.package]
    g.root('cp /usr/share/putgd/repo/putgd-%s.%s /usr/share/putgd/repo/putgd-%s.%s' % (g.channel, ending, other, ending))


def follow(g, commands):
    """The commands as they are shown, one after the other, with yes given beforehand to the one question."""
    said = ''
    for line in commands:
        line = line.removeprefix('sudo ')
        if line.startswith(('apt ', 'dnf ')):
            line = re.sub(r'^apt (\w+)', r'apt-get \1 -y', line) if line.startswith('apt') else 'dnf --color=never -y ' + line[4:]
            said += manager(g, 'sudo -n ' + line, 'switching the channel', 900)
        else:
            said += g.root(line)
    return said


@guest_check('update.repo-channel', packages=NATIVE, timeout=1800, red=spoiled_channel_file)
def repo_channel(g):
    other = 'nightly' if g.channel == 'stable' else 'stable'
    install_file(g)
    before = g.ssh('sha256sum < ' + REPOSITORY[g.package])
    start(g)
    status = g.ask('call', method='update.check')
    way = status['action']['otherChannel']
    g.expect(way['channel'] == other, 'Settings shows the way to %s' % way['channel'])
    g.ask('call', method='ui.show', params={'view': 'updates'})
    time.sleep(3)
    g.frame('commands')
    g.ask('quit')
    g.break_here()
    there = follow(g, way['commands'])
    g.expect('conffile' not in there.lower(), 'the switch asked about a changed configuration file')
    started = start(g)
    g.expect(started['build']['channel'] == other, 'after the switch to %s, %s is installed' % (other, started['build']['version']))
    now = g.ask('call', method='update.check')
    g.expect(now['channel'] == other and now['channelSource'] == 'repository', 'Settings follows %s after the switch' % now['channel'])
    g.expect(now['result']['updateAvailable'] is False, 'the switch did not install the newest %s build' % other)
    g.ask('call', method='ui.show', params={'view': 'updates'})
    time.sleep(3)
    g.frame('switched')
    g.ask('quit')
    back = follow(g, now['action']['otherChannel']['commands'])
    g.expect('conffile' not in back.lower(), 'the way back asked about a changed configuration file')
    g.expect(installed(g) == packaged(g.tag), 'after the way back the package manager has %s' % installed(g))
    g.expect(g.ssh('sha256sum < ' + REPOSITORY[g.package]) == before, 'the way back left another repository file')
    g.keep('channels', dict(there=there.splitlines()[-25:], back=back.splitlines()[-25:], other=now))
    return "Settings' own commands moved the package to %s %s and back, without a question." % (other, started['build']['version'])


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
    seen = g.keep('notifications', dict(old=old, status=due, notifications=g.ask('notifications')))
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


# --- the desktop's own programs

# desktop -> (program that lists updates, program that finds software), as "Open software updates" and the menu start them
CENTRES = {
    'ubuntu-gnome-wayland': ('update-manager', None),
    'fedora-gnome-wayland': ('gnome-software --mode=updates', 'gnome-software --search=put.gd'),
    'fedora-budgie-wayland': ('gnome-software --mode=updates', 'gnome-software --search=put.gd'),
    'kubuntu-kde-wayland': ('plasma-discover --mode update', 'plasma-discover --search putgd'),
    'mint-cinnamon-x11': ('mintupdate', 'mintinstall search putgd'),
}


def seen_in(g, command, words, seconds=120):
    """Open COMMAND in the desktop session and wait until its window shows one of WORDS; everything it shows then."""
    g.ask('open', line=command)
    end = time.monotonic() + seconds
    while True:
        shown = g.ask('shown', program=command.split()[0])
        if any(word in text for text in shown for word in words) or time.monotonic() > end:
            return shown
        time.sleep(4)


def packagekit(g, action):
    """Ask PackageKit as root: a password prompt on the screen is not what these checks are about."""
    said = json.loads(g.root("python3 %s/map-check/in_guest.py packagekit '%s'" % (g.home, json.dumps({'action': action})), 900,
                             check=False)[1].strip().splitlines()[-1])
    if 'error' in said:
        raise CouldntRun('PackageKit: ' + said['error'])
    return said['result']


def with_update_manager(g):
    """Ubuntu's Software Updater, used by hand: it selects put.gd alone because every other update is held back."""
    g.root("apt-mark hold $(apt list --upgradable 2>/dev/null | sed -n 's,/.*,,p' | grep -vx putgd) >/dev/null")
    g.ask('open', line='update-manager --no-update')
    g.ask('press_in', timeout=150, program='update-manager', name='Details of updates')
    time.sleep(4)
    shown = g.ask('shown', program='update-manager')
    g.frame('updater')
    g.keep('shown', shown)
    g.expect('put.gd' in shown, "the desktop's updater does not list put.gd")
    g.ask('press_in', program='update-manager', name='Install Now')
    end = time.monotonic() + 300
    while installed(g) != packaged(g.tag) and time.monotonic() < end:
        time.sleep(3)
    time.sleep(6)
    g.frame('installed')
    return "Software Updater"


def with_packagekit(g):
    """The desktop's updater lists put.gd; its back end installs that alone, since the window offers only everything at once."""
    packagekit(g, 'refresh')
    shown = seen_in(g, CENTRES[g.desktop][0], ('put.gd', 'putgd'))
    g.frame('updater')
    g.keep('shown', shown)
    g.expect(any('put.gd' in t or 'putgd' in t for t in shown), "the desktop's updater does not list put.gd")
    packagekit(g, 'update')
    return CENTRES[g.desktop][0].split()[0]


@guest_check('update.desktop-updater', packages=NATIVE, desktops=tuple(CENTRES), timeout=1800, red=no_repository)
def desktop_updater(g):
    old = g.earlier(g.channel)
    install_file(g, old)
    offer = refresh(g)
    if offer != packaged(g.tag):
        g.blocked('the repository offers %s, not the build under test' % (offer or 'nothing'))
    g.break_here()
    if g.broken:
        g.ssh('sudo -n apt-get update' if g.package == 'deb' else 'sudo -n dnf --refresh makecache', 300, check=False)
    updater = (with_update_manager if CENTRES[g.desktop][0] == 'update-manager' else with_packagekit)(g)
    g.expect(installed(g) == packaged(g.tag), 'after the update the package manager has %s' % installed(g))
    binaries(g, g.artifact())
    started = start(g)
    g.expect(started['build']['version'] == g.version, 'put.gd says it is %s' % started['build']['version'])
    g.keep('update', dict(old=old, updater=updater))
    return '%s listed put.gd and updated it from %s to %s.' % (updater, old[1:], g.version)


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
