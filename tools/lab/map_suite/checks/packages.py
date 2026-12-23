"""Installing, upgrading and removing put.gd the way a user does, on a clean desktop."""
import shlex
import subprocess
import time

from PIL import Image

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import (NATIVE, REPOSITORY, about, add_repository, binaries, check_now, checksums, image, in_repository, install_file, installed,
                                     left_behind, manager, package_files, packaged, program, ready_to_use, refresh, region_upload, same_as_screen, start, verify,
                                     with_companion)
from tools.lab.map_suite.guest import ROOT, guest_check
from tools.lab.map_suite.suite import BASE

# --- A. identity

def changed_program(g):
    if g.package == 'appimage':
        return g.ssh('printf x >> "%s"' % program(g))
    g.root('printf x >> /usr/bin/putgd-cli')


def other_version(g):
    """put.gd's command line reports another version than the one installed."""
    if g.package == 'appimage':
        return install_file(g, g.earlier(g.channel))
    g.root("""printf '#!/bin/sh\\n/usr/bin/putgd "$@" | sed "s/%s/%s/g; s/%s/26.1.1/g"\\n' > /usr/local/bin/putgd; chmod 755 /usr/local/bin/putgd"""
           % (g.commit(), '0' * 40, g.version.partition('-')[0]))


def appimage_identity(g):
    package, _ = install_file(g)
    g.break_here(changed_program)
    found, wanted = image(g), checksums(g)[package.name]
    g.expect(found[0] == wanted, 'the file is not the published AppImage')
    g.break_here(other_version)
    build = g.json('"%s" --version-json' % program(g))
    g.expect(build.get('tag', g.tag) == g.tag and build['gitCommit'] == g.commit(),
             '--version-json names another build: %s' % build.get('version'))
    started = start(g)
    g.expect({p['appimage'] for p in started['processes']} == {program(g)}, 'another file than the installed one runs')
    g.expect(started['build']['version'] == g.version, 'put.gd says it is %s' % started['build']['version'])
    shown = about(g)
    g.keep('identity', dict(package=package.name, sha256=found[0], versionJson=build, build=started['build'], about=shown))
    return 'The file is the published AppImage, and About and the command line say %s.' % g.version


@guest_check('package.identity', packages=NATIVE + ('appimage',), red=(changed_program, other_version))
def identity(g):
    if g.package == 'appimage':
        return appimage_identity(g)
    package, output = install_file(g)
    g.break_here(changed_program, other_version)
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
    started = start(g)
    running = started['processes'][0]
    g.expect(running['program'] == '/usr/bin/putgd' and not running['deleted'], 'another program than the installed one runs')
    g.expect(running['sha256'] == hashes['/usr/bin/putgd'], 'the running program is not the published one')
    g.expect(started['build']['version'] == g.version, 'put.gd says it is %s' % started['build']['version'])
    shown = about(g)
    g.keep('identity', dict(package=package.name, installed=installed(g), programs=hashes, versionJson=build, build=started['build'],
                            about=shown, files=len(files)))
    return 'The installed programs are the published ones, and About and the command line say %s.' % g.version


# --- L. from the repository

def broken_companion(g):
    """GNOME can not load the extension; KWin no longer finds put.gd's permission; Cinnamon shows no tray icons."""
    if 'gnome' in g.desktop:
        g.root('printf "throw new Error();\\n" > /usr/share/gnome-shell/extensions/putgd@put.gd/extension.js')
    elif 'kde' in g.desktop:
        g.root("sed -i '/^X-KDE-DBUS-Restricted-Interfaces/d' /usr/share/applications/putgd.desktop /usr/share/applications/putgd-record.desktop")
        g.ssh('kbuildsycoca6 >/dev/null 2>&1; true')
    else:
        g.root('f=$(ls /usr/lib/*/xapps/xapp-sn-watcher /usr/libexec/xapps/xapp-sn-watcher 2>/dev/null | head -1); mv "$f" "$f.gone"')


def foreign_signature(g):
    """The repository's file trusts another key, as if somebody else had signed what it serves."""
    other = 'nightly' if g.channel == 'stable' else 'stable'
    if g.package == 'deb':
        g.root('''other="$HOME/map-check/unpacked/usr/share/putgd/repo/putgd-%s.sources"
{ sed '/^Signed-By/,$d' %s; sed -n '/^Signed-By/,$p' %s/map-check/unpacked/usr/share/putgd/repo/putgd-%s.sources; } > /etc/apt/putgd.tmp
mv /etc/apt/putgd.tmp %s''' % (other, REPOSITORY['deb'], g.home, other, REPOSITORY['deb']))
    else:
        g.root('install -m 644 %s/map-check/unpacked/etc/pki/rpm-gpg/RPM-GPG-KEY-putgd-%s /etc/pki/rpm-gpg/RPM-GPG-KEY-putgd-%s'
               % (g.home, other, g.channel))


@guest_check('package.repo-install', packages=NATIVE, timeout=1200, red=(foreign_signature, broken_companion))
def repo_install(g):
    g.expect(installed(g) is None, 'put.gd was installed already')
    add_repository(g)
    before = g.ssh('sha256sum < ' + REPOSITORY[g.package])
    g.break_here(foreign_signature)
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
    g.break_here(broken_companion)
    with_companion(g)
    start(g, arguments=[])
    first = g.ask('window', title='put.gd', seconds=30)
    g.leave_overview()
    g.frame('first-start')
    g.expect(any('New captures have no output' in text for text in first), 'the first start does not ask where captures should go')
    g.ask('seed', timeout=180, capture=False)
    region = region_upload(g)
    g.keep('repo-install', dict(offered=offered, installed=installed(g), programs=hashes, transaction=output.splitlines()[-40:], first=first, region=region))
    return ('It installed %s from the signed repository; the first start asked for a destination, and a region drawn with the mouse was uploaded '
            'and its link copied.' % g.version)


# --- P. removal

def lost_capture(g):
    g.ssh('f=$(find "$HOME/map-check/archive" -type f | head -1); [ -n "$f" ] && rm -- "$f"')


def still_there(g):
    """Something of put.gd is started at the next login after the removal, as by a start-up entry it forgot."""
    g.ssh("""cp /usr/bin/bash "$HOME/map-check/putgd"; mkdir -p "$HOME/.config/autostart"
printf '[Desktop Entry]\\nType=Application\\nName=left\\nExec=%s/map-check/putgd -c "while :; do sleep 9; done"\\n' > "$HOME/.config/autostart/left.desktop"
""" % g.home)


def remove(g):
    if g.package == 'deb':
        manager(g, 'sudo -n apt-get remove -y putgd', 'removing the package')
        g.expect(installed(g) is None, 'the package manager still has put.gd')
        manager(g, 'sudo -n apt-get purge -y putgd', 'purging the package')
    else:
        manager(g, 'sudo -n dnf --color=never remove -y putgd', 'removing the package')
        g.expect(installed(g) is None, 'the package manager still has put.gd')


@guest_check('package.remove', packages=NATIVE, timeout=1200, red=(lost_capture, still_there))
def removal(g):
    before = g.ask('left')
    ready_to_use(g)
    start(g)
    g.ask('seed', timeout=180)
    g.ask('launch_at_login')
    g.ask('quit')
    files, mine = package_files(g), g.ask('files')
    g.expect(len(mine) >= 4, 'put.gd kept no files to look after')
    start(g)      # a removal while it runs, as most people do it
    remove(g)
    after_removal = g.ask('processes', gone=10)
    g.break_here()
    g.reboot()
    running = g.ask('processes', wait=20)       # what a start-up entry starts needs a moment
    g.expect(not running, 'put.gd still runs after the next login: %s' % [p['program'] for p in running])
    still = g.ssh('for f in %s; do [ ! -e "$f" ] || printf "%%s\\n" "$f"; done' % ' '.join(map(shlex.quote, files))).splitlines()
    g.expect(not still, 'files of the package are still there: ' + ', '.join(f.rpartition('/')[2] for f in still[:3]))
    left = left_behind(g, before)
    g.expect(not left, 'files were left behind: ' + ', '.join(f.rpartition('/')[2] for f in left[:3]))
    after = g.ask('files')
    lost = sorted(set(mine) - set(after))
    g.expect(not lost, "the user's files are gone: " + ', '.join(f.rpartition('/')[2] for f in lost[:3]))
    settings = '.config/putgd/config.json'
    g.expect(after[settings] == mine[settings], 'the settings file changed')
    captures = {f: h for f, h in mine.items() if 'map-check/archive/' in f}
    g.expect(captures and all(after[f] == h for f, h in captures.items()), 'a saved capture changed')
    g.keep('removal', dict(packageFiles=len(files), before=mine, after=after, left=left, runningAfterRemoval=after_removal, runningAfterLogin=running))
    return 'All %d package files are gone, nothing runs after the next login, and settings, History and captures are unchanged.' % len(files)


# --- the upgrade from the last stable release

def lost_row(g):
    g.ssh('''python3 - <<'RED'
import os, sqlite3
with sqlite3.connect(os.path.expanduser('~/.local/share/putgd/history.sqlite')) as c:
    c.execute('PRAGMA foreign_keys=ON')
    c.execute('DELETE FROM history WHERE rowid=(SELECT min(rowid) FROM history)')
RED''')


def lost_choice(g):
    """A setting the user chose is back at another value."""
    g.ssh("""grep -q '"dark"' "$HOME/.config/putgd/config.json" && sed -i 's/"dark"/"light"/' "$HOME/.config/putgd/config.json\"""")


def mixed_previews(g):
    """History shows one entry's preview at another entry."""
    g.ssh('''set -- $(find "$HOME/.local/share/putgd" "$HOME/.local/state/putgd" "$HOME/.cache/putgd" -path "*previews/*" -type f 2>/dev/null)
[ $# -ge 2 ] && cat "$1" > "$2"''')


def nightly_only(tag):
    return None if tag.endswith('-nightly') else 'an old nightly is upgraded to a nightly, and this is a stable build'


def same_state(g, before, after):
    g.expect(after['settings'] == before['settings'], 'the settings file changed')
    g.expect(after['total'] == before['total'], 'History had %d entries and now has %d' % (before['total'], after['total']))
    for old in before['history']:
        new = next((r for r in after['history'] if r['id'] == old['id']), None)
        g.expect(new is not None, 'a History entry is gone')
        for part, name in (('link', 'link'), ('file', 'saved file'), ('preview', 'preview'), ('upload', 'state'), ('sha256', 'content')):
            g.expect(new[part] == old[part], "a History entry's %s changed" % name)


@guest_check('package.upgrade-stable', packages=NATIVE + ('arch', 'appimage'), timeout=1500, red=(lost_row, lost_choice, mixed_previews))
def upgrade_stable(g):
    old = g.earlier('stable')
    ready_to_use(g, old)
    started = start(g)
    g.expect(started['build']['version'] == old[1:], 'the last stable release did not start')
    before = g.ask('seed', timeout=180)
    g.expect(before['total'] == 2, 'the last stable release kept no History')
    g.frame('before')
    g.ask('quit')
    install_file(g)
    g.break_here()
    if g.package == 'appimage':
        g.expect(image(g)[0] == checksums(g)[g.artifact().name], 'the file is not the published AppImage')
    else:
        g.expect(installed(g) == packaged(g.tag), 'the package manager has %s, not %s' % (installed(g), packaged(g.tag)))
    started = start(g)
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


def upgrade_from_repository(g):
    """What the README says for an update; the transaction."""
    offered = refresh(g)
    if offered != packaged(g.tag):
        g.blocked('the repository offers %s, not the build under test' % (offered or 'nothing'))
    return manager(g, 'sudo -n ' + ('apt-get install -y --only-upgrade putgd' if g.package == 'deb' else
                                    'dnf --color=never upgrade -y --refresh putgd'), 'upgrading from the repository', 900)


def repository_upgrade(g, old):
    """OLD installed and used, then the repository's version over it while put.gd runs, as people have it."""
    install_file(g, old)
    g.expect(installed(g) == packaged(old), 'the package manager has %s, not %s' % (installed(g), packaged(old)))
    with_companion(g)
    start(g)
    before = g.ask('seed', timeout=180)
    g.expect_lab(before['total'] == 2, 'the older put.gd kept no History')
    repository = g.ssh('sha256sum < ' + REPOSITORY[g.package])
    transaction = upgrade_from_repository(g)
    g.break_here(lost_row)
    g.expect('conffile' not in transaction.lower(), 'the upgrade asked about a changed configuration file')
    g.expect(installed(g) == packaged(g.tag), 'the package manager has %s, not %s' % (installed(g), packaged(g.tag)))
    hashes = binaries(g, g.artifact())
    g.expect(g.ssh('sha256sum < ' + REPOSITORY[g.package]) == repository, 'the upgrade changed the repository file')
    g.ask('quit')
    g.break_here(lost_choice)
    started = start(g)
    g.expect(started['build']['version'] == g.version, 'put.gd says it is %s' % started['build']['version'])
    g.expect(started['processes'][0]['sha256'] == hashes['/usr/bin/putgd'], 'the running program is not the published one')
    after = g.ask('state', timeout=120)
    same_state(g, before, after)
    g.ask('call', method='ui.show', params={'view': 'history'})
    time.sleep(3)
    g.frame('after')
    g.keep('upgrade', dict(old=old, before=before, after=after, transaction=transaction.splitlines()[-40:]))
    return 'The repository upgraded %s to %s; settings, History, previews and the link are the same.' % (old[1:], g.version)


@guest_check('package.upgrade-old-nightly', packages=NATIVE, timeout=1500, red=lost_row, needs=nightly_only)
def upgrade_old_nightly(g):
    return repository_upgrade(g, g.earlier('nightly', oldest=True))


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
    ready_to_use(g)
    start(g)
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
    start(g)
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

def older_offer(g):
    """The package manager knows only an older version than Settings, as from a repository that is behind."""
    if g.package == 'deb':
        g.root("sed -i 's/^Version: %s$/Version: %s/' /var/lib/apt/lists/pkg.put.gd*Packages" % (packaged(g.tag), packaged(g.earlier(g.channel))))
    else:
        g.root("printf 'excludepkgs=putgd-%s*\n' >> %s" % (packaged(g.tag), REPOSITORY['rpm']))


@guest_check('update.package-manager-view', packages=NATIVE, red=older_offer)
def package_manager_view(g):
    install_file(g)
    refresh(g)
    offered = in_repository(g)
    if offered != packaged(g.tag):
        g.blocked('the repository offers %s, not the build under test' % (offered or 'nothing'))
    g.break_here()
    offered = in_repository(g)
    with_companion(g)
    start(g)
    said = check_now(g, 'Up to date: %s is the newest %s version.' % (g.version, g.channel))
    g.keep('versions', dict(offered=offered, installed=installed(g), said=said))
    g.expect(offered == installed(g), 'Settings calls %s the newest, and the repository has %s' % (g.version, offered or 'nothing'))
    return 'The repository and the package manager have %s, and Settings says it is the newest.' % g.version


# --- M1. from October 2026

OCTOBER = ('0.1.1-dev.133', 'putgd-0.1.1-dev.133-x86_64.AppImage', 'de047d535ada9016e76772bde7d1bf1ec435244b124eb3f57e2ede6746c1063d')
ROWS = 10000


def lost_thousand(g):
    """A tenth of the old History is gone before put.gd moves it."""
    g.ssh('''python3 - <<'RED'
import os, sqlite3
with sqlite3.connect(os.path.expanduser('~/.local/share/putgd/putgd/history.sqlite')) as c:
    c.execute('PRAGMA foreign_keys=ON')
    c.execute('DELETE FROM history WHERE rowid IN (SELECT rowid FROM history LIMIT 1000)')
RED''')


@guest_check('package.upgrade-schema5', packages=NATIVE, timeout=1500, red=lost_thousand)
def upgrade_schema5(g):
    name, file, digest = OCTOBER
    kept = BASE / 'builds' / 'dev.133' / file
    if not kept.exists():
        g.blocked('the October 2026 build is not on this machine')
    g.put(kept, 'october.AppImage')
    g.put(ROOT / 'tools/lab/native_acceptance.py')
    g.expect_lab(g.ssh('chmod 755 "$HOME/map-check/october.AppImage"; sha256sum < "$HOME/map-check/october.AppImage"').split()[0] == digest,
                 'the October 2026 build is not the known one')
    if 'gnome' in g.desktop and UUID not in g.ssh('gnome-extensions list').split():
        # Its deb and rpm brought GNOME's extension; an AppImage of that month does not install the one it carries.
        g.ssh('cd "$HOME/map-check" && ./october.AppImage --appimage-extract "usr/share/gnome-shell/extensions/*" >/dev/null', 120)
        g.root('mkdir -p /usr/share/gnome-shell/extensions && cp -r %s/map-check/squashfs-root/usr/share/gnome-shell/extensions/%s /usr/share/gnome-shell/extensions/'
               % (g.home, UUID))
        g.reboot()
        g.ssh('gnome-extensions enable ' + UUID)
        time.sleep(3)
    used = g.ask('october', timeout=400, program=g.home + '/map-check/october.AppImage', rows=ROWS)
    before = g.keep('before', g.ask('counted', old=True))
    g.expect_lab(before['version'] == 5 and before['rows'] == ROWS and before['integrity'] == 'ok', 'the old put.gd left no History to upgrade')
    g.break_here()
    install_file(g)
    with_companion(g)
    begun = time.monotonic()
    start(g, arguments=[])
    ready = time.monotonic() - begun
    listed = g.ask('call', method='history.list', params={'limit': 100})
    g.expect(listed['total'] == ROWS, 'History shows %d of %d entries' % (listed['total'], ROWS))
    settings = g.ask('call', method='settings.get')['document']
    g.ask('call', method='ui.show', params={'view': 'history'})
    time.sleep(4)
    g.frame('history')
    g.ask('quit')
    after = g.keep('after', g.ask('counted'))
    g.expect(after['version'] == 7 and after['integrity'] == 'ok', 'the History file is version %s and %s' % (after['version'], after['integrity']))
    g.expect(after['rows'] == ROWS and after['ids'] == before['ids'], 'History has %d entries, not the same %d' % (after['rows'], ROWS))
    g.expect(after['outputs'] == before['outputs'], 'a saved capture changed')
    g.expect(not after['oldFolders'], "the old folder is still there: " + ', '.join(after['oldFolders']))
    for column, counts in before['states'].items():
        g.expect(after['states'].get(column) == counts, 'the number of entries by %s changed' % column.replace('_', ' '))
    old = before['document']
    g.expect(settings['actions']['region']['shortcut'] == old['actions']['region']['shortcut'], 'the hotkey for a region changed')
    g.expect([p['settings']['endpoint'] for p in settings['profiles']] == [p['settings']['endpoint'] for p in old['profiles']],
             'the destination changed')
    g.expect(settings['archive']['root'] == old['archive']['root'], 'the folder for captures changed')
    g.keep('upgrade', dict(old=name, used=used, seconds=round(ready, 1)))
    return 'All %d entries, their states, the captures and settings of %s are there after the upgrade; it was ready in %.0f s.' % (
        ROWS, name, ready)


# --- O. the desktop's side of capturing

@guest_check('package.companion', packages=NATIVE, desktops=('ubuntu-gnome-wayland', 'fedora-gnome-wayland', 'kubuntu-kde-wayland',
                                                              'mint-cinnamon-x11'), timeout=1500, red=broken_companion)
def companion(g):
    return (gnome_extension if 'gnome' in g.desktop else kwin_permission if 'kde' in g.desktop else cinnamon_tray)(g)


UUID = 'putgd@put.gd'


def region(g):
    return g.ask('call', method='capabilities')['recording']['regionSelection']


def save_captures(g):
    g.ask('patch', change={'archive': {'keepUploads': True, 'root': g.home + '/map-check/archive'},
                           'actions': {'desktop': {'destination': 'local', 'profileId': None}},
                           'preferences': {'notifications': False}})
    g.ask('close_window', title='put.gd')


def true_capture(g, name):
    """Take a picture of the desktop: how it ended, and whether it is what the display showed."""
    g.ask('close_window', title='put.gd')
    time.sleep(2)
    screen = g.screen()
    taken = g.ask('try_capture')
    g.expect(taken['state'] == 'completed', 'a capture failed: %s' % taken['code'])
    taken['differs'] = same_as_screen(g, g.ask('saved_picture'), (0, 0, *screen.size), screen, name, 'the saved picture')
    return taken


def true_recording(g, name, box=(200, 150, 840, 630)):
    """Record a region: a picture out of the recording is what the display showed there."""
    if g.package_manager == 'dnf' and not g.broken:      # Fedora ships a placeholder; this is what put.gd tells its user to do
        g.root('rpm -q openh264 >/dev/null || dnf install -y openh264 gstreamer1-plugin-openh264')
    screen = g.screen()
    done = g.ask('record', timeout=150, save='recording.mp4', kind='region',
                 rect=[box[0], box[1], box[2] - box[0], box[3] - box[1]])
    g.expect(done['state'] == 'reviewing', 'a recording ended %s: %s' % (done['state'], (done['error'] or {}).get('code')))
    clip = g.fetch(g.home + '/map-check/recording.mp4', name + '.mp4')
    first = clip.with_suffix('.png')
    try:
        subprocess.run(['ffmpeg', '-nostdin', '-v', 'error', '-ss', '1', '-i', str(clip), '-frames:v', '1', str(first)], check=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        raise CouldntRun('no FFmpeg on this machine can read the recording') from None
    part = screen.crop(box)
    part.save(g.check_out / (name + '-screen.png'))
    with Image.open(first) as picture:
        done['differs'] = g.expect_same(picture, part, 'the recording', .02)
    return done


def gnome_extension(g):
    seen = {}
    loaded = g.ssh('gnome-extensions info %s 2>/dev/null | sed -n "s/^ *Version: //p"' % UUID).strip()
    install_file(g)
    start(g)
    save_captures(g)
    if loaded:      # the image's shell still runs an old extension, as after an update
        seen['outdated'] = region(g)
        error = seen['outdated'].get('error') or {}
        g.expect(error.get('code') == 'helper_outdated' and error['details']['loaded'] < error['details']['packaged']
                 and 'Log out' in error['message'], 'an extension from before the update is not named as outdated')
        seen['outdated-capture'] = g.ask('try_capture')
        g.expect(seen['outdated-capture']['state'] == 'completed', 'a capture failed while the old extension was loaded')
    g.ask('quit')
    g.break_here()
    g.reboot()
    start(g)
    seen['ready'] = region(g)
    seen['capture'] = true_capture(g, 'capture')
    g.expect(seen['ready'].get('available') is True, 'after a new login the extension is not ready: %s' % (seen['ready'].get('error') or {}).get('code'))
    seen['recording'] = true_recording(g, 'recording')
    g.frame('ready')
    g.ssh('gnome-extensions disable ' + UUID)
    time.sleep(3)
    seen['off'] = g.ask('try_capture')
    g.expect(seen['off']['state'] != 'completed' and 'extension' in (seen['off']['message'] or ''),
             'with the extension switched off put.gd does not say what is missing')
    g.ssh('gnome-extensions enable ' + UUID)
    time.sleep(5)
    seen['on'] = true_capture(g, 'capture-again')
    g.ask('quit')
    remove(g)
    g.reboot()
    g.expect(UUID not in g.ssh('gnome-extensions list').split(), 'the extension is still there after a removal and a new login')
    g.keep('extension', seen)
    return ('The extension loaded at the next login; a capture and a recorded region show what was on the screen, switching it off is explained, '
            'and a removal takes it away.')


def kwin_permission(g):
    install_file(g)
    g.break_here()
    g.reboot()
    start(g)
    save_captures(g)
    seen = dict(capture=true_capture(g, 'capture'), recording=true_recording(g, 'recording'))
    g.frame('ready')
    g.ask('quit')
    remove(g)
    g.reboot()
    listed = g.ssh('ls /usr/share/applications | grep -i putgd; kbuildsycoca6 --menutest 2>/dev/null | grep -i putgd; true').strip()
    g.expect(not listed, "put.gd's menu entries are still there after a removal")
    g.keep('permission', seen)
    return 'Captures and a recording worked with no question, and a removal took the permission away.'


def cinnamon_tray(g):
    """Cinnamon needs nothing of put.gd's own: the package brings no applet, and the desktop's tray shows its icon."""
    install_file(g)
    applets = [f for f in package_files(g) if '/cinnamon/' in f]
    g.expect(not applets, 'the package brings an applet: ' + ', '.join(f.rpartition('/')[2] for f in applets[:3]))
    g.break_here()
    g.reboot()
    start(g)
    save_captures(g)
    try:
        entries = g.ask('tray')
    except CouldntRun as error:
        g.expect('the tray icon' not in str(error), 'the tray shows no icon of put.gd')
        raise
    seen = dict(tray=entries, capture=true_capture(g, 'capture'))
    g.expect('Quit put.gd' in entries, 'the tray menu has no Quit')
    g.frame('ready')
    g.keep('tray', seen)
    return 'The package brings no applet; after a new login the tray shows put.gd and its menu, and a capture works.'
