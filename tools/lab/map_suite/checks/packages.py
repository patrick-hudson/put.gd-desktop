"""Installing, upgrading and removing the DEB and RPM the way a user does, on a clean desktop."""
import re
import shlex
import subprocess
import time

from tools.lab import lab
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.guest import Failed, guest_check

NATIVE = ('deb', 'rpm')
NETWORK = re.compile(r'Could not resolve|Failed to fetch|Temporary failure|Cannot download|Curl error|Connection (?:failed|timed)|'
                     r'Could not get lock|Unable to locate a mirror', re.I)
REPOSITORY = {'deb': '/etc/apt/sources.list.d/putgd.sources', 'rpm': '/etc/yum.repos.d/putgd.repo'}


# --- package managers

def manager(g, script, what, timeout=600):
    """Run apt or dnf. A refusal is the package's fault, a missing network is not."""
    code, output = g.ssh('export DEBIAN_FRONTEND=noninteractive\n' + script, timeout, check=False)
    if code and NETWORK.search(output):
        raise CouldntRun('the package servers could not be reached')
    if code:
        reason = [line for line in output.splitlines() if re.match(r'(E|Error|Problem|dpkg: error)\b', line.strip())]
        raise Failed('%s was refused: %s' % (what, (reason or ['exit status %d' % code])[0].strip()))
    return output


def install_file(g, tag=None):
    """Install a release's own file, as the README says."""
    package = g.artifact(tag)
    g.put(package, package.name)
    file = '"$HOME/map-check/%s"' % package.name
    command = 'apt-get install -y' if g.package == 'deb' else 'dnf --color=never install -y'
    output = manager(g, 'sudo -n %s %s' % (command, file), 'installing the package')
    return package, output


def installed(g):
    """The version the package manager has, or None."""
    query = "dpkg-query -W -f '${db:Status-Status} ${Version}' putgd" if g.package == 'deb' else \
            "rpm -q --qf 'installed %{VERSION}' putgd"
    code, output = g.ssh(query, check=False)
    status, _, version = output.strip().partition(' ')
    return version if not code and status == 'installed' else None


def packaged(tag):
    """v26.1221.9025-nightly is 26.1221.9025~nightly to apt and dnf."""
    return tag[1:].replace('-', '~')


def refresh(g):
    """Read the repositories again; the version put.gd's own one offers."""
    if g.package == 'deb':
        output = manager(g, 'sudo -n apt-get update', 'reading the package repositories', 180)
        if refused := re.search(r'^(?:W|E|Err).*pkg\.put\.gd.*$', output, re.M):
            raise Failed("put.gd's repository was refused: " + refused[0])
        offered = g.ssh("apt-cache policy putgd | sed -n 's/^ *Candidate: //p'").strip()
    else:
        output = manager(g, "sudo -n dnf --color=never --refresh repoquery --latest-limit=1 --qf '%{version}\\n' --repo='putgd-*' putgd",
                         'reading the package repositories', 180)
        offered = (output.strip().splitlines() or [''])[-1]
    return offered


def binaries(g, package):
    """The installed programs are byte for byte the ones in the published package."""
    try:
        return lab.verify_installed_binaries(g.run, package)
    except lab.LabError as error:
        if 'differ' in str(error) or 'ssh failed' in str(error):
            raise Failed('an installed program is not the one in the published package') from error
        raise


def package_files(g):
    query = 'dpkg -L putgd' if g.package == 'deb' else 'rpm -ql putgd'
    return g.ssh(query + ' | while IFS= read -r f; do [ -d "$f" ] && [ ! -L "$f" ] || printf "%s\\n" "$f"; done').splitlines()


def verify(g):
    return g.ssh('dpkg --verify putgd' if g.package == 'deb' else 'rpm -V putgd', check=False)[1].strip()


def add_repository(g):
    """Only the repository file and key the package would install, taken out of it without installing it."""
    package = g.artifact()
    g.put(package, package.name)
    extract = 'dpkg-deb -x' if g.package == 'deb' else 'unpack() { rpm2cpio "$1" | (cd "$2" && cpio -idm --quiet); }; unpack'
    g.ssh('rm -rf -- "$HOME/map-check/unpacked"; mkdir "$HOME/map-check/unpacked"; %s "$HOME/map-check/%s" "$HOME/map-check/unpacked"'
          % (extract, package.name), 180)
    home = g.ssh('printf %s "$HOME"')
    unpacked = home + '/map-check/unpacked'
    if g.package == 'deb':
        g.root('install -m 644 %s/usr/share/putgd/repo/putgd-%s.sources %s' % (unpacked, g.channel, REPOSITORY['deb']))
    else:
        key = 'etc/pki/rpm-gpg/RPM-GPG-KEY-putgd-' + g.channel
        g.root('install -m 644 %s/%s /%s; install -m 644 %s/usr/share/putgd/repo/putgd-%s.repo %s'
               % (unpacked, key, key, unpacked, g.channel, REPOSITORY['rpm']))


def with_companion(g):
    """GNOME reads a new extension only when its shell starts, so its users log in again after installing."""
    if 'gnome' in g.desktop:
        g.reboot()


# --- A. identity

def changed_program(g):
    g.root('printf x >> /usr/bin/putgd-cli')


@guest_check('package.identity', packages=NATIVE, red=changed_program)
def identity(g):
    package, output = install_file(g)
    g.break_here()
    g.expect(installed(g) == packaged(g.tag), 'the package manager has %s, not %s' % (installed(g), packaged(g.tag)))
    hashes = binaries(g, package)
    changed = verify(g)
    g.expect(not changed, 'installed files differ from the package: ' + changed)
    build = g.json('putgd --version-json')
    g.expect(build.get('tag', g.tag) == g.tag and build['gitCommit'] == g.commit(),
             '--version-json names another build: %s' % build.get('version'))
    files = package_files(g)
    for wanted in ('/usr/share/applications/putgd.desktop', '/usr/share/applications/putgd-record.desktop',
                   '/usr/share/metainfo/gd.put.Putgd.metainfo.xml', REPOSITORY[g.package]):
        g.expect(wanted in files, 'the package does not install ' + wanted.rpartition('/')[2])
    started = g.ask('start')
    running = started['processes'][0]
    g.expect(running['program'] == '/usr/bin/putgd' and not running['deleted'], 'another program than the installed one runs')
    g.expect(running['sha256'] == hashes['/usr/bin/putgd'], 'the running program is not the published one')
    g.expect(started['build']['version'] == g.version, 'put.gd says it is %s' % started['build']['version'])
    g.ask('call', method='ui.show', params={'view': 'about'})
    time.sleep(3)
    g.frame('about')
    g.keep('identity', dict(package=package.name, installed=installed(g), programs=hashes, versionJson=build, build=started['build'],
                            files=len(files)))
    return 'The installed programs are the published ones, and About and the command line say %s.' % g.version


# --- L. from the repository

def foreign_signature(g):
    """The repository's file trusts another key, as if somebody else had signed what it serves."""
    other = 'nightly' if g.channel == 'stable' else 'stable'
    if g.package == 'deb':
        g.root('''other="$HOME/map-check/unpacked/usr/share/putgd/repo/putgd-%s.sources"
{ sed '/^Signed-By/,$d' %s; sed -n '/^Signed-By/,$p' %s/map-check/unpacked/usr/share/putgd/repo/putgd-%s.sources; } > /etc/apt/putgd.tmp
mv /etc/apt/putgd.tmp %s''' % (other, REPOSITORY['deb'], g.ssh('printf %s "$HOME"'), other, REPOSITORY['deb']))
    else:
        g.root('install -m 644 %s/map-check/unpacked/etc/pki/rpm-gpg/RPM-GPG-KEY-putgd-%s /etc/pki/rpm-gpg/RPM-GPG-KEY-putgd-%s'
               % (g.ssh('printf %s "$HOME"'), other, g.channel))


@guest_check('package.repo-install', packages=NATIVE, timeout=1200, red=foreign_signature)
def repo_install(g):
    g.expect(installed(g) is None, 'put.gd was installed already')
    add_repository(g)
    before = g.ssh('sha256sum < ' + REPOSITORY[g.package])
    g.break_here()
    offered = refresh(g)
    if offered != packaged(g.tag) and not g.broken:
        g.blocked('the repository offers %s, not the build under test' % (offered or 'nothing'))
    output = manager(g, 'sudo -n %s install -y putgd' % ('apt-get' if g.package == 'deb' else 'dnf --color=never'),
                     'installing from the repository', 900)
    g.expect('pkg.put.gd' in output or g.package == 'rpm', 'the package did not come from pkg.put.gd')
    g.expect(installed(g) == packaged(g.tag), 'the package manager has %s, not %s' % (installed(g), packaged(g.tag)))
    hashes = binaries(g, g.artifact())
    if not g.broken:
        g.expect(g.ssh('sha256sum < ' + REPOSITORY[g.package]) == before, 'installing changed the repository file')
    with_companion(g)
    g.ask('start', arguments=[])
    time.sleep(4)
    g.frame('first-start')
    used = g.ask('seed', timeout=180)
    g.expect(used['total'] == 2 and all(row['preview'] for row in used['history']), 'the first capture is not in History')
    g.keep('repo-install', dict(offered=offered, installed=installed(g), programs=hashes, transaction=output.splitlines()[-40:], used=used))
    return 'It installed %s from the signed repository; a first upload and a first capture worked.' % g.version


# --- P. removal

def lost_capture(g):
    g.ssh('f=$(find "$HOME/map-check/archive" -type f | head -1); [ -n "$f" ] && rm -- "$f"')


def remove(g):
    if g.package == 'deb':
        manager(g, 'sudo -n apt-get remove -y putgd', 'removing the package')
        g.expect(installed(g) is None, 'the package manager still has put.gd')
        manager(g, 'sudo -n apt-get purge -y putgd', 'purging the package')
    else:
        manager(g, 'sudo -n dnf --color=never remove -y putgd', 'removing the package')
        g.expect(installed(g) is None, 'the package manager still has put.gd')


@guest_check('package.remove', packages=NATIVE, timeout=1200, red=lost_capture)
def removal(g):
    before = g.ask('left')
    install_file(g)
    with_companion(g)
    g.ask('start')
    g.ask('seed', timeout=180)
    g.ask('launch_at_login')
    g.ask('quit')
    files, mine = package_files(g), g.ask('files')
    g.expect(len(mine) >= 4, 'put.gd kept no files to look after')
    g.ask('start')      # a removal while it runs, as most people do it
    remove(g)
    g.break_here()
    g.reboot()
    running = g.ask('processes')
    g.expect(not running, 'put.gd still runs after the next login: %s' % [p['program'] for p in running])
    still = g.ssh('for f in %s; do [ ! -e "$f" ] || printf "%%s\\n" "$f"; done' % ' '.join(map(shlex.quote, files))).splitlines()
    g.expect(not still, 'files of the package are still there: ' + ', '.join(still[:3]))
    left = sorted(set(g.ask('left')) - set(before))
    g.expect(not left, 'files were left behind: ' + ', '.join(left[:3]))
    after = g.ask('files')
    lost = sorted(set(mine) - set(after))
    g.expect(not lost, "the user's files are gone: " + ', '.join(f.rpartition('/')[2] for f in lost[:3]))
    settings = '.config/putgd/config.json'
    g.expect(after[settings] == mine[settings], 'the settings file changed')
    captures = {f: h for f, h in mine.items() if 'map-check/archive/' in f}
    g.expect(captures and all(after[f] == h for f, h in captures.items()), 'a saved capture changed')
    g.keep('removal', dict(packageFiles=len(files), before=mine, after=after, left=left))
    return 'All %d package files are gone, nothing runs after the next login, and settings, History and captures are unchanged.' % len(files)


# --- the upgrade from the last stable release

def lost_row(g):
    g.ssh('''python3 - <<'RED'
import os, sqlite3
with sqlite3.connect(os.path.expanduser('~/.local/share/putgd/history.sqlite')) as c:
    c.execute('PRAGMA foreign_keys=ON')
    c.execute('DELETE FROM history WHERE rowid=(SELECT min(rowid) FROM history)')
RED''')


def same_state(g, before, after):
    g.expect(after['settings'] == before['settings'], 'the settings file changed')
    g.expect(after['total'] == before['total'], 'History had %d entries and now has %d' % (before['total'], after['total']))
    for old in before['history']:
        new = next((r for r in after['history'] if r['id'] == old['id']), None)
        g.expect(new is not None, 'a History entry is gone')
        for part, name in (('link', 'link'), ('file', 'saved file'), ('preview', 'preview'), ('upload', 'state'), ('sha256', 'content')):
            g.expect(new[part] == old[part], "a History entry's %s changed" % name)


@guest_check('package.upgrade-stable', packages=NATIVE, timeout=1500, red=lost_row)
def upgrade_stable(g):
    old = g.earlier('stable')
    install_file(g, old)
    with_companion(g)
    started = g.ask('start')
    g.expect(started['build']['version'] == old[1:], 'the last stable release did not start')
    before = g.ask('seed', timeout=180)
    g.expect(before['total'] == 2, 'the last stable release kept no History')
    g.frame('before')
    g.ask('quit')
    install_file(g)
    g.break_here()
    g.expect(installed(g) == packaged(g.tag), 'the package manager has %s, not %s' % (installed(g), packaged(g.tag)))
    started = g.ask('start')
    g.expect(started['build']['version'] == g.version, 'put.gd says it is %s' % started['build']['version'])
    g.expect(all(not p['deleted'] for p in started['processes']), 'the old program still runs')
    after = g.ask('state', timeout=120)
    same_state(g, before, after)
    data = g.ask('database')
    g.expect(data['integrity'] == 'ok', 'the History file is damaged')
    link = next(row for row in after['history'] if row['link'])
    g.expect(g.ask('link', url=link['link'])['sha256'] == link['sha256'], 'the link no longer opens the picture')
    g.ask('call', method='ui.show', params={'view': 'history'})
    time.sleep(3)
    g.frame('after')
    g.keep('upgrade', dict(old=old, before=before, after=after, database=data))
    return 'Settings, both History entries, their previews and the link are the same after the upgrade from %s.' % old[1:]


# --- Q. launch at login after an uninstall

def no_watch(g):
    """The session's own watch on the installed program is gone, so nothing notices the removal."""
    g.ssh("systemctl --user stop 'putgd-login-startup-*.path' 'putgd-login-startup-*.service'")


def cleaned_up(g, when, seconds):
    end = time.monotonic() + seconds
    while (found := g.ask('startup'))['entry'] or found['script']:
        if time.monotonic() > end:
            break
        time.sleep(1)
    g.keep('startup-' + when, found)
    g.expect(not found['entry'] and not found['script'], 'the start-up entry is still there ' + found_when(when))


def found_when(when):
    return {'signed-in': 'after the uninstall', 'signed-out': 'at the login after an uninstall while signed out'}[when]


@guest_check('package.remove-autostart', packages=NATIVE, timeout=1200, red=no_watch)
def remove_autostart(g):
    install_file(g)
    with_companion(g)
    g.ask('start')
    made = g.keep('startup-on', g.ask('launch_at_login'))
    keys, script = made['entryKeys'], made['scriptKeys']
    g.expect(keys.get('X-putgd-Managed') == script.get('X-putgd-Managed') == 'true', 'the start-up files are not marked as managed')
    g.ask('quit')
    mine = g.ask('files')
    g.break_here()
    remove(g)
    cleaned_up(g, 'signed-in', 15)
    g.expect(g.ask('files') == mine, 'the uninstall changed the settings or History')
    g.expect(g.ask('preference') is True, 'the saved choice was changed')

    # The same with nobody signed in: the package goes before the desktop starts again.
    install_file(g)
    g.ask('start')
    end = time.monotonic() + 20
    while not (back := g.ask('startup'))['entry']:
        g.expect(time.monotonic() < end, 'the first start after installing again did not restore launch at login')
        time.sleep(1)
    g.keep('startup-again', back)
    g.ask('quit')
    command = 'apt-get purge -y putgd' if g.package == 'deb' else 'dnf remove -y putgd'
    g.root('''cat > /etc/systemd/system/map-remove.service <<'UNIT'
[Unit]
DefaultDependencies=no
After=local-fs.target dbus.socket
Before=display-manager.service systemd-user-sessions.service
ConditionPathExists=!/var/lib/map-removed
[Service]
Type=oneshot
Environment=DEBIAN_FRONTEND=noninteractive
ExecStart=/bin/sh -c '%s && touch /var/lib/map-removed'
[Install]
WantedBy=graphical.target multi-user.target
UNIT
systemctl daemon-reload; systemctl enable map-remove.service''' % command)
    g.reboot()
    g.expect_lab(installed(g) is None, 'the uninstall before the login did not happen')
    cleaned_up(g, 'signed-out', 30)
    g.expect(not g.ask('processes'), 'put.gd still runs')
    failed = g.ssh("systemctl --user list-units --failed --plain --no-legend '*putgd*'").strip()
    g.expect(not failed, 'a put.gd unit failed at login: ' + failed.split(' ')[0])
    return 'Both start-up files are gone after an uninstall while signed in and while signed out, and the saved choice stays on.'


# --- J, K. what the package manager says, and Quit

def newer_offer(g):
    """The repository file asks for the other channel, where another version is current."""
    other = 'nightly' if g.channel == 'stable' else 'stable'
    ending = {'deb': 'sources', 'rpm': 'repo'}[g.package]
    g.root('install -m 644 /usr/share/putgd/repo/putgd-%s.%s %s' % (other, ending, REPOSITORY[g.package]))


@guest_check('update.package-manager-view', packages=NATIVE, red=newer_offer)
def package_manager_view(g):
    install_file(g)
    g.break_here()
    offered = refresh(g)
    if not g.broken and offered != packaged(g.tag):
        g.blocked('the repository offers %s, not the build under test' % (offered or 'nothing'))
    g.expect(offered == installed(g), 'the repository offers %s and %s is installed' % (offered, installed(g)))
    g.ask('start')
    status = g.ask('call', method='update.check')
    g.expect(status['channel'] == g.channel, 'Settings follows %s' % status['channel'])
    g.expect((status.get('result') or {}).get('state') == 'current' or status.get('state') == 'current',
             'Settings does not say that put.gd is up to date')
    g.ask('call', method='ui.show', params={'view': 'updates'})
    time.sleep(3)
    g.frame('updates')
    g.keep('versions', dict(offered=offered, installed=installed(g), status=status))
    return 'The repository, the package manager and Settings all have %s.' % g.version
