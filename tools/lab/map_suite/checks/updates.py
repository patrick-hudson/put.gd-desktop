"""From the last published build to this one, by every way a user has."""
import contextlib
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
from tools.lab.map_suite.guest import ASSETS, Failed, guest_check
from tools.lab.map_suite.proof import proves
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


def shows(g, words, name, seconds=15, box=None):
    """The screen has WORDS on it, in the picture NAME. They are read from the picture: no accessibility service gets them (#2862).
    BOX is a part of the screen that is read by itself too."""
    end = time.monotonic() + seconds
    while not reads(words, text := g.read(name)) and not (box and reads(words, text := g.read(name, box))):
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


# What Settings says beside the bar while it installs an update: one of these at a time.
DOING = ('Checking the release', 'Finding the parts this version already has', 'Downloading only what changed', 'Downloading from pkg.put.gd',
         'Downloading from the GitHub release', "Checking against the release's SHA256SUMS", 'Putting the new version in place')


def other_page(g):
    """Settings says nothing about the update that runs: it shows another page."""
    g.ask('call', method='ui.show', params={'view': 'history'})


def watched(g, seconds=900):
    """Press Download and install; put.gd's own account at the end, and what Settings said meanwhile, as in the picture installing.png."""
    look, said = lambda: g.ask('call', method='update.status')['install'], None
    before = look()
    click(g, 'Download and install')
    g.break_here(other_page)
    began = time.monotonic()
    while (install := look())['running'] or (install == before and time.monotonic() < began + 5):
        g.expect_lab(time.monotonic() < began + seconds, 'the update did not end in %d minutes' % (seconds // 60))
        if install['running'] and not said:
            text = g.read('installing')
            said = next((words for words in DOING if reads(words, text)), None)
        else:
            time.sleep(1)
    return install, said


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


def says_nothing(g):
    """Settings no longer say how the last install ended: put.gd was started again since."""
    g.ask('quit')
    start(g, environment=g.serving)
    updates_page(g)


def older_runs(g):
    """The restart brought the version from before the update back."""
    g.ask('quit')
    install_file(g, g.earlier(g.channel))
    start(g)


def restart(g, version=None):
    """Restart put.gd by its button; one put.gd runs then, from the same file, and no mount of the old one is left."""
    version, before = version or g.version, g.ask('processes')
    mounted, old = g.ask('mounts'), {p['pid'] for p in before}
    click(g, 'Restart put.gd')
    end = time.monotonic() + 45
    while (not (now := {p['pid'] for p in g.ask('processes')}) or now & old) and time.monotonic() < end:
        time.sleep(1)
    g.break_here(older_runs)
    after = g.ask('processes')
    runs = g.ask('ready')['build']['version'] if after else None
    g.keep('restarted', dict(before=before, after=after, runs=runs, wanted=version))
    with (proves(g, 'settings.update-restart', 'after Restart put.gd the installed version runs, from the same file', 'restarted.json')
          if 'settings.update-restart' in g.recipe.interactions else contextlib.nullcontext()):
        g.expect(not old & {p['pid'] for p in after}, 'the button did not end the put.gd that ran')
        g.expect(runs == version, 'after the restart put.gd says it is %s' % runs)
        g.expect(files(after) == {program(g)}, 'another file than the updated one runs')
    now = g.ask('mounts')
    g.expect(len(now) == 1 and not set(now) & set(mounted), '%d mounts of the AppImage are there, not one new one' % len(now))
    left = [name for name in backups(g) if name != 'put.gd.AppImage']
    g.expect(not left, 'the first start left files beside it: ' + ', '.join(left))
    return dict(before=before, after=after, mounts=[mounted, now])


@guest_check('update.appimage-in-app', packages=APPIMAGE, timeout=2400, red=(spoiled, other_page, says_nothing, older_runs),
             interactions=('settings.update-install', 'settings.update-restart'))
def in_app(g):
    old, data = older(g, login=True)
    log_in_again(g)
    g.expect_lab(g.ask('processes', wait=30) and g.ask('ready')['build']['version'] == old[1:], 'the older put.gd did not start at login')
    if (serving := as_newest(g)):      # only now: a server in the guest ends when the guest starts again
        g.ask('quit')
        start(g, environment=serving)
    g.serving, before = serving, image(g)
    status = offered(g)
    g.expect(status['result']['updateAvailable'] and status['install']['available'], 'put.gd does not offer the update')
    updates_page(g)
    shows(g, 'put.gd %s is available. This is %s.' % (g.version, old[1:]), 'offered')
    done, doing = watched(g)
    g.expect(done['state'] == 'installed', failure(done))
    with proves(g, 'settings.update-install', 'while it installs, Settings says what it is doing', 'installing.png'):
        g.expect(doing, 'Settings did not say what it was doing while it installed the update')
    g.break_here(spoiled)
    g.keep('installed', dict(before=before, now=image(g), published=checksums(g)[g.artifact().name], install=done, said=doing))
    with proves(g, ['settings.update-install', 'update.appimage-in-app'], 'the button puts the published AppImage in place of the older one', 'installed.json'):
        replaced(g, before)
    result, size = done['result'], g.artifact().stat().st_size
    g.expect(result['method'] == 'zsync' and result['zsync']['used'], 'it downloaded the whole file instead of what changed')
    g.expect(result['downloadedBytes'] < size / 2, 'it downloaded %d of %d MB' % (result['downloadedBytes'] >> 20, size >> 20))
    g.break_here(says_nothing)
    with proves(g, 'settings.update-install', 'Settings says that the update is installed and waits for the restart', 'installed.png'):
        said = [shows(g, 'Installed %s with a zsync update that downloaded. Restart put.gd to use it.' % g.version, 'installed')]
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
    start(g, environment={**g.serving, 'PUTGD_UPDATE_MIRROR_URL': address})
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
    return 'Download and install, then Restart put.gd took %s to the published %s with %.1f MB, and again as a whole file; settings and History stayed.%s' % (
        old[1:], g.version, part / 1e6, told_by(g))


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


@guest_check('update.login', packages=APPIMAGE, timeout=1800, red=(hidden_entry, old_file_back), interactions=('event.autostart-login',))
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
    said = g.ask('ready')['build']['version'] if found else None
    g.keep('login', dict(before=old[1:], install=done, processes=found, started=said))
    with proves(g, ['event.autostart-login', 'update.login'], 'at the login after the update put.gd starts by itself', 'login.json'):
        g.expect(found, 'put.gd did not start at login after the update')
    with proves(g, 'update.login', 'what starts at that login is the new version', 'login.json'):
        g.expect(said == g.version, 'the login after the update started %s' % said)
    g.expect(files(found) == {program(g)}, 'another file than the updated one runs')
    g.expect(backups(g) == ['put.gd.AppImage'], 'the first start left files beside it: ' + ', '.join(backups(g)))
    same_state(g, data, g.ask('state', timeout=120))
    updates_page(g)
    shows(g, 'Updated from %s to %s' % (old[1:], g.version), 'after-login')
    return 'After the update from %s, put.gd started by itself at the next login, as %s.' % (old[1:], g.version)


# --- every refusal

def refused(g, name, what, code, words, gone, reached=None, **parameters):
    """The button does nothing but say why, in the picture NAME; the reason has CODE and the WORDS that only this obstacle has, and the file is as
    it was. An unchanged file is also what a put.gd that never tried leaves: REACHED says whether the test server was asked for what belongs to
    this obstacle. GONE takes the obstacle away."""
    g.broken = False        # one failure goes through several obstacles: until its break has been made at this one too, a miss here is no deliberate one
    g.break_here(gone)
    before, asked = image(g), len(g.ask('requests', folder=g.tag))
    updates_page(g)
    done, published_file = pressed(g), checksums(g)[g.artifact().name]

    def not_installed(**more):
        """The kept file says which AppImage is there now: whether the update really was installed, not only that no refusal came."""
        now = image(g)[0]
        g.keep(name, dict(pressed=done, file=dict(before=before[0], now=now, published=published_file, replaced=now != before[0],
                                                  byThePublishedOne=now == published_file), **more))
        g.expect(now == before[0], 'the update was installed although ' + what)
    with proves(g, 'update.refusals', 'the button does not install the update although ' + what, name + '.json'):
        not_installed()
    g.expect(not done['restartRequired'], 'put.gd says that it installed the update although %s, and the file is another one' % what)
    g.expect(image(g) == before, 'the refused update changed the file')
    requests = g.ask('requests', folder=g.tag)[asked:]
    said = (done.get('error') or {}).get('message') or words

    def look():
        end = time.monotonic() + 15
        while not reads(said, text := g.read(name)) and time.monotonic() < end:     # a notification of the desktop may lie over it for some seconds
            time.sleep(1)
        return text
    if g.red in (says_nothing, upload_reason_gone):
        g.expect(reads(said, look()), 'Settings does not say %r even before that is taken away' % said)
    g.break_here(says_nothing, upload_reason_gone)
    text = look()
    reply = g.ask('refusal', timeout=1000, **parameters)
    not_installed(screen=text, reply=reply, requests=requests)
    g.expect(reply is not None, 'put.gd did not refuse although ' + what)
    g.expect(reply['code'] == code, 'it was refused as %s, not %s, although %s' % (reply['code'], code, what))
    g.expect(words in reply['message'], 'it was refused for another reason, %r, although %s' % (reply['message'], what))
    g.expect(reached is None or reached(requests), 'the test server was not asked for what belongs to this: ' + what)
    try:
        with proves(g, 'update.refusals', 'Settings says why it does not install the update although ' + what, name + '.png'):
            g.expect(reads(reply['message'], text), 'Settings does not say %r, although %s' % (reply['message'], what))
    except Failed as miss:
        if g.red is not says_nothing:
            raise
        g.silent[name], g.broken = str(miss), False      # this failure looks at every reason that Settings shows the same way
    g.expect(image(g) == before, 'the refused update changed the file')
    left = [f for f in backups(g) if f != 'put.gd.AppImage']
    g.expect(not left, 'the refused update left files behind: ' + ', '.join(left))
    return reply


def upload(g):
    """The newest operation as put.gd itself tells it, id and state, and whether it runs now."""
    newest = g.ask('call', method='operation.recent')['operations'][0]
    return dict(id=newest['id'], state=newest['state'], running=newest['state'] not in ('completed', 'failed', 'cancelled', 'partial', 'interrupted'))


def only_its_packages(g):
    """A DEB or RPM: a package is updated by the system: Settings has no button for it, and an agent asking is told so."""
    old = g.earlier(g.channel)
    ready_to_use(g, old)
    start(g)
    status = g.ask('call', method='update.check')
    g.expect(status['result']['updateAvailable'], 'put.gd does not know of the update')
    before = installed(g)
    if g.red:       # the ways to break an AppImage's refusals mean nothing to a package
        appimage_instead(g)
        g.broken = True
    updates_page(g)
    there = g.ask('buttons', title=SETTINGS)
    g.frame('no-button')
    reply = g.ask('refusal')
    g.keep('refusal', dict(reply=reply, buttons=there))
    with proves(g, 'update.refusals', 'Settings has no button to install the update of a package', 'refusal.json'):
        g.expect('Download and install' not in there, 'Settings offers to install the update by itself')
    g.expect(reply and reply['code'] == 'update_install_unavailable', 'it did not refuse to install by itself')
    g.expect(installed(g) == before, 'the refusal changed the package')
    return 'As a package it offers no Download and install and refuses it: "%s"' % reply['message']


def appimage_instead(g):
    """An AppImage runs in place of the package: that one does install its updates."""
    old = g.earlier(g.channel)
    file = published(old, ASSETS[g.desktop]['appimage'])[0]
    g.ask('quit')
    g.ssh('mkdir -p "$HOME/Applications"')
    g.ssh('chmod 755 ' + g.put(file, 'other.AppImage') + ' && mv "$HOME/map-check/other.AppImage" "$HOME%s"' % IMAGE)
    g.ask('start', program=g.home + IMAGE)
    g.ask('call', method='update.check')


# Each takes one reason away, so the update goes through where put.gd should refuse it.

def folder_opened(g):
    g.ssh('chmod 755 "$HOME/Applications"')


def file_given_back(g):
    g.root('chown "$(stat -c %%U:%%G %s)" %s' % (g.home, program(g)))


def upload_ended(g):
    g.ask('slow_upload', seconds=0)
    time.sleep(5)


def genuine_image(g):
    mirror(g, 'whole')


def signature_there(g):
    mirror(g, 'whole')


def genuine_sums(g):
    mirror(g, 'whole')


def room_made(g):
    g.root('mount -o remount,size=2g %s/Applications' % g.home)


def upload_reason_gone(g):
    """The same for the running upload, whose reason Settings shows only until it looks at its state again."""
    click(g, 'Check now')
    time.sleep(3)


def update_undone(g):
    """The update no longer waits: the older file is back and runs."""
    g.ask('quit')
    old_file_back(g)
    start(g)


@guest_check('update.refusals', packages=('deb', 'rpm', 'appimage'), timeout=1800, red=(
    folder_opened, says_nothing, file_given_back, upload_ended, upload_reason_gone, genuine_image, signature_there, genuine_sums, update_undone, room_made))
def refusals(g):
    if g.package != 'appimage':
        return only_its_packages(g)
    g.serving, g.silent = None, {}
    old, _ = older(g)
    offered(g)
    found, path = {}, program(g)
    due = lambda *breaks: not g.red or g.red in breaks      # a deliberate failure needs only the parts that it breaks
    if due(folder_opened, says_nothing):
        g.ssh('chmod 555 "$HOME/Applications"')
        found['folder'] = refused(g, 'folder', 'its folder can not be written to', 'update_image_not_writable', "can't write to the AppImage's folder", folder_opened)
        folder_opened(g)
    if due(file_given_back, says_nothing):
        g.root('chown root:root ' + path)
        found['owner'] = refused(g, 'owner', 'the file belongs to another user', 'update_image_not_writable', 'belongs to another user', file_given_back)
        file_given_back(g)
    g.ask('quit')
    if due(genuine_image, signature_there, genuine_sums, says_nothing, upload_ended, upload_reason_gone, update_undone):
        # A changed release, served by a server that has all of its genuine files.
        address = mirror(g, 'whole')
        g.serving = {'PUTGD_UPDATE_MIRROR_URL': address, 'PUTGD_UPDATE_RELEASE_URL': address}
        start(g, environment=g.serving)
        offered(g)
        got = lambda asked, end, status: any(r['file'].endswith(end) and r['status'] == status for r in asked)
        listed = lambda asked: got(asked, 'SHA256SUMS', 200) and not got(asked, '.AppImage', 200)       # refused before it asked for the file
        for mode, code, words, what, reached, gone in (
                ('image', 'update_verification_failed', "The download doesn't match", 'the downloaded file was changed',
                 lambda asked: got(asked, 'SHA256SUMS.minisig', 200) and got(asked, '.AppImage', 200), genuine_image),
                ('unsigned', 'update_signature_invalid', 'has no signature', 'the list of checksums had no signature',
                 lambda asked: listed(asked) and got(asked, 'SHA256SUMS.minisig', 404), signature_there),
                ('sums', 'update_signature_invalid', "the signature doesn't match", 'the list of checksums was rewritten',
                 lambda asked: listed(asked) and got(asked, 'SHA256SUMS.minisig', 200), genuine_sums)):
            if due(gone, says_nothing):
                mirror(g, mode)
                found[mode] = refused(g, mode, what, code, words, gone, reached)
        mirror(g, 'whole')
        if due(upload_ended, upload_reason_gone):
            g.ask('store_key')      # put.gd was started again, and keeps this key for the session only
            g.ask('slow_upload', seconds=60)
            first = upload(g)
            g.expect_lab(first['running'], 'no upload was running')
            found['busy'] = refused(g, 'busy', 'an upload was running', 'update_install_busy', 'An upload is running', upload_ended)
            last = upload(g)
            g.expect_lab(last == first, 'the upload ended before the update was refused twice')
            g.ask('slow_upload', seconds=0)
            end = time.monotonic() + 30
            while (over := upload(g))['running']:
                g.expect_lab(time.monotonic() < end, 'the upload did not end')
                time.sleep(1)
            g.keep('busy-upload', dict(before=first, whenRefusedTwice=last, released=over))
            g.expect_lab(over == dict(first, state='completed', running=False), 'the upload ended ' + over['state'])
        if due(update_undone):
            # Nothing stands in the way now, and the same button installs the genuine release.
            updates_page(g)
            done = pressed(g)
            g.expect(done['state'] == 'installed', 'the genuine release was refused as well: ' + failure(done))
            shows(g, 'Installed %s from a full download. Restart put.gd to use it.' % g.version, 'waiting')
            g.break_here(update_undone)
            updates_page(g)
            there = g.ask('buttons', title=SETTINGS)
            g.frame('waiting-buttons')
            g.keep('waiting', dict(installed=done, buttons=there))
            with proves(g, 'update.refusals', 'while an installed update waits, Settings offers the restart and not the update', 'waiting-buttons.png'):
                g.expect('Download and install' not in there and 'Restart put.gd' in there, 'Settings still offers the update that waits for the restart')
            before, found['waiting'] = image(g), g.ask('refusal')
            g.expect((found['waiting'] or {}).get('code') == 'update_restart_required', 'it installs again while an update waits for the restart')
            g.expect(image(g) == before, 'the refused update changed the file')
        g.ask('quit')
    if due(room_made, says_nothing):
        # A folder with room for one copy only.
        g.serving = None
        size = g.artifact().stat().st_size
        g.root('mount -t tmpfs -o size=%d,mode=755,uid=$(stat -c %%u %s) tmpfs %s/Applications' % (size + (64 << 20), g.home, g.home))
        install_file(g, old)
        g.ssh('mv "$HOME/.local/state/putgd" "$HOME/map-check/state-of-the-first"')
        start(g)
        offered(g)
        found['room'] = refused(g, 'room', 'there was no room for a second copy', 'update_disk_full', "isn't enough free space", room_made)
    if g.red is says_nothing:
        g.keep('silent', g.silent)
        if g.silent.keys() == found.keys():
            g.all_noticed('Settings gave no reason for any of these: ' + ', '.join(g.silent))
        return 'Settings gave a reason although it was taken away.'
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


def answer(channel):
    """What the update server says about CHANNEL now."""
    try:
        with urllib.request.urlopen('https://app.put.gd/update/v1/%s.json' % channel, timeout=60) as reply:
            return json.load(reply)
    except (OSError, ValueError):
        raise CouldntRun('the update server could not be reached') from None


def feed(g, version):
    """The update server's own answers, naming VERSION as the newest release, on a loopback server in the guest."""
    texts = {}
    for channel in ('stable', 'nightly'):
        found = answer(channel)
        texts[channel] = json.dumps(found).replace(found['release']['version'], version + ('-nightly' if channel == 'nightly' else ''))
    return serve_feed(g, texts)


def as_newest(g):
    """The environment in which the update server's answer names this build. Nothing while it is the newest release. Later that answer comes
    from a loopback server in the guest, with this release's own name, sizes and checksums in it; its files come from the real servers.
    A server that still names an older build is never helped along: its users wouldn't get this one."""
    answers = {channel: answer(channel) for channel in ('stable', 'nightly')}
    release = answers[g.channel]['release']
    if release['tag'] == g.tag:
        return {}
    number = lambda tag: [int(n) for n in re.findall(r'\d+', tag)]
    if number(release['tag']) <= number(g.tag):
        g.blocked('the update server offers %s, not the build under test' % release['version'])
    file, sums = g.artifact(), checksums(g)
    release = json.loads(json.dumps(release).replace(release['version'], g.version))
    # Only this package's row: the sizes of the others are not known here.
    release['assets'] = {key: dict(row, size=file.stat().st_size, sha256=sums[file.name])
                         for key, row in release['assets'].items() if row['name'] == file.name}
    g.expect_lab(release['tag'] == g.tag and release['assets'], "the update server's answer could not be made to name this build")
    answers[g.channel]['release'] = release
    return {'PUTGD_UPDATE_FEED_URL': serve_feed(g, {channel: json.dumps(found) for channel, found in answers.items()})}


def told_by(g):
    """The end of a check's sentence when put.gd did not hear of this build from the real update server."""
    return ' A newer build is out, so the answer that names %s came from a server of the test.' % g.version if g.serving else ''


def serve_feed(g, texts):
    g.ssh('mkdir -p "$HOME/map-check/feed"')
    g.put(Path(__file__).parents[1] / 'mirror.py')
    for channel, text in texts.items():
        g.ssh("cat > \"$HOME/map-check/feed/%s.json\" <<'MAP_FEED'\n%s\nMAP_FEED" % (channel, text))
    return g.ask('mirror', folder='feed', mode='whole')


def next_day(g, version):
    """put.gd is started again as if a day later, when the server names VERSION; its status after its own check.

    That check comes 5 to 15 minutes after the start. The guest's clock is put past them, and put.gd looks at the clock again when
    its daily check is switched off and on."""
    if g.ask('processes'):
        g.ask('quit')
    g.ask('day_passes')
    address = feed(g, version)
    g.ask('start', program=g.instead or program(g), environment={'PUTGD_UPDATE_FEED_URL': address})
    status = lambda: g.ask('call', method='update.status')
    before = status()['attemptedAt']
    g.root('timedatectl set-ntp false; date -s @$(( $(date +%s) + 16 * 60 ))')
    for on in (False, True):
        g.ask('patch', change={'preferences': {'updates': {'check': on}}})
    end = time.monotonic() + 60
    while (now := status())['checking'] or now['attemptedAt'] == before:
        g.expect(time.monotonic() < end, 'its own check did not come')
        time.sleep(1)
    latest = str((now.get('result') or {}).get('latest'))
    g.expect_lab(latest in (version, version + '-nightly'), "put.gd did not read the test's feed")
    time.sleep(5)
    return dict(now, notReal='no day passed: the time of the last check was moved back 36 hours and the clock 16 minutes on, '
                             'and the daily check was switched off and on')


def run_instead(g, kind):
    """From now on the AppImage of KIND runs: this build's, or the newest release of the other channel before it."""
    if g.ask('processes'):
        g.ask('quit')
    tag = g.tag if g.channel == kind else g.earlier(kind)
    file = published(tag, ASSETS[g.desktop]['appimage'])[0]
    g.ssh('chmod 755 ' + g.put(file, kind + '.AppImage'))
    g.instead = '%s/map-check/%s.AppImage' % (g.home, kind)
    return tag


def first_start(g):
    """The put.gd that runs from now on has its first start behind it, watched too: an AppImage may say once that it added its entries to the
    file manager, and nothing else, although the server names a newer version. Then the listening begins again."""
    if g.ask('processes'):
        g.ask('quit')
    address = feed(g, NEXT)
    g.ask('listen')
    version = g.ask('start', program=g.instead or program(g), environment={'PUTGD_UPDATE_FEED_URL': address})['build']['version']
    time.sleep(12)
    said = told(g)
    g.keep('first-start-of-' + version, dict(notifications=said))
    other = [words for words in said if words[2:3] != ['File manager menu']]
    g.expect(not other and len(said) < 2, 'at its first start %s sent %d notifications, "%s", not only the one about the file manager' % (
        version, len(said), ' '.join((other or said or [[]])[0][2:4])))
    g.ask('quit')
    g.ask('listen')


def talks(g):
    """In place of the one that never notifies runs one that does."""
    run_instead(g, 'stable')
    first_start(g)


def keeps_quiet(g):
    """In place of the one that notifies runs one that never does."""
    run_instead(g, 'nightly')
    first_start(g)


def forgets(g):
    """It no longer knows what it told."""
    g.ask('quit')
    g.ssh('rm -- "$HOME/.local/state/putgd/update-check.json"')


def knows_the_next(g):
    """It believes that it told about the version after this one, too."""
    g.ask('quit')
    g.ssh("""cd "$HOME/.local/state/putgd" && grep -q '"stable": *"%s"' update-check.json && sed -i 's/"stable": *"%s"/"stable": "%s"/' update-check.json"""
          % (NEXT, NEXT, AFTER))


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


def told(g):
    """Every notification from put.gd or about it since its first start, whatever it says. GNOME's shell hands each one on to itself: that copy is none."""
    return [words for words in g.ask('notifications') if 'x-shell-sender' not in words
            and any('putgd' in word.lower().replace('.', '') for word in words)]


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


def tells_once(g):
    """A stable AppImage tells about a new version once, whatever else happens, and then about the one after it."""
    first_start(g)
    g.expect(g.ask('start', program=g.instead or program(g)) and g.ask('call', method='update.status')['notifies'], 'the stable put.gd says it will not notify')
    g.break_here(keeps_quiet)
    due = next_day(g, NEXT)
    g.frame('told')
    first = told(g)
    g.keep('stable', dict(status=due, notifications=first))
    with proves(g, 'update.notifications', 'a stable AppImage sends one notification about a newer version', 'stable.json'):
        g.expect(len(first) == 1 and any(NEXT in word for word in first[0]), 'the stable put.gd found %s and notified %d times, not once' % (NEXT, len(first)))
    if 'gnome' in g.desktop:
        notification_opens(g, NEXT)
    g.expect('Update: ' + NEXT in g.ask('tray'), 'the tray menu does not name the update')
    g.break_here(forgets)
    next_day(g, NEXT)
    again = told(g)[1:]
    g.keep('stable-day-after', dict(notifications=again))
    with proves(g, 'update.notifications', 'its next daily check sends no second one about the same version', 'stable-day-after.json'):
        g.expect(not again, 'the day after, the stable put.gd notified again about the same version')
    check_now(g, NEXT)
    time.sleep(5)
    g.expect(len(told(g)) == 1, 'Check now notified about the version already told')
    g.break_here(knows_the_next)
    due = next_day(g, AFTER)
    then = told(g)[1:]
    g.keep('stable-next-version', dict(status=due, notifications=then))
    with proves(g, 'update.notifications', 'it sends one notification about the version after that', 'stable-next-version.json'):
        g.expect(len(then) == 1 and any(AFTER in word for word in then[0]), 'the stable put.gd notified %d times about the next version, not once' % len(then))


def never_tells(g):
    """A nightly build, and a DEB or RPM that the system updates, send no notification at all; Settings names the newer version."""
    first_start(g)
    g.expect(g.ask('start', program=g.instead or program(g)) and not g.ask('call', method='update.status')['notifies'], 'put.gd says it will notify')
    g.break_here(talks)
    due = next_day(g, NEXT)
    check_now(g, NEXT)
    time.sleep(15)
    # Something else notifies: silence proves nothing unless the listener hears.
    g.ssh("gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications "
          "--method org.freedesktop.Notifications.Notify 'map check' 0 '' 'heard by the listener' '' '[]' '{}' 3000 >/dev/null")
    time.sleep(1)
    everything, sent, tray = g.ask('notifications'), told(g), g.ask('tray')
    g.expect_lab(any('heard by the listener' in words for words in everything), 'the listener does not hear notifications')
    g.keep('notifications', dict(status=due, notifications=everything, tray=tray))
    g.frame('silent')
    with proves(g, 'update.notifications', 'a nightly build or a system package sends no notification about a newer version', 'notifications.json'):
        g.expect(not sent, 'it sent a notification, "%s", although the user is told in Settings only' % ' '.join(sent[0][2:4] if sent else ()))
    in_tray = due['channel'] == 'stable'
    g.expect(any(entry.startswith('Update: ') for entry in tray) is in_tray, 'the tray menu %s the update' % ('hides' if in_tray else 'names'))
    updates_page(g)
    shows(g, NEXT + ('-nightly' if due['channel'] == 'nightly' else ''), 'settings')


@guest_check('update.notifications', packages=('deb', 'rpm', 'appimage'), timeout=1500, red=(talks, keeps_quiet, forgets, knows_the_next))
def notifications(g):
    """This build first, and then an AppImage of the other channel from the clean desktop: one of the two notifies, the other never."""
    g.instead = None
    ready_to_use(g)
    loud = g.package == 'appimage' and g.channel == 'stable'
    (tells_once if loud else never_tells)(g)
    if g.broken:        # nothing is broken any more on the clean desktop, so no miss there would be a deliberate one
        return 'What was broken went unnoticed.'
    g.ask('quit')
    g.go_back('clean')
    other = run_instead(g, 'nightly' if loud else 'stable')
    (never_tells if loud else tells_once)(g)
    kind = {'appimage': 'AppImage'}.get(g.package, g.package.upper())
    silent, stable = ('AppImage of ' + other[1:], g.version) if loud else ('%s of %s' % (kind, g.version), other[1:])
    return ('The %s sent no notification about a newer version. The stable AppImage of %s sent one for each of two, and no second one. No day '
            'passed: the clock was moved and the daily check switched off and on.' % (silent, stable))


# --- the system's updater

def updater_ended(g):
    """The system's updater is gone again, as if the button had opened nothing."""
    g.ssh("pkill -f -- '[%s]%s'; sleep 3" % (g.updater[0], g.updater[1:]), check=False)


def no_reminder(g):
    """Ubuntu's own reminder opens Software Updater by itself a minute after the login. Without it, only put.gd's button can."""
    g.ssh('gsettings set com.ubuntu.update-notifier auto-launch false')
    g.expect_lab(g.ssh('gsettings get com.ubuntu.update-notifier auto-launch').strip() == 'false', "Ubuntu's own reminder can't be switched off")


def updaters(g):
    """How each running Software Updater was started. Its window can still be on its way."""
    return g.ssh("pgrep -a -u \"$(id -u)\" -f '[u]pdate-manager'", check=False)[1].strip().splitlines()


# On Mint's X11 nothing in the guest says yet which windows are open.
@guest_check('update.open-updater', packages=NATIVE, desktops=('ubuntu-gnome-wayland', 'fedora-gnome-wayland', 'kubuntu-kde-wayland'),
             timeout=1200, red=updater_ended, interactions=('settings.open-software-updates',), checks=())
def open_updater(g):
    """The button of this build, which hears of a newer version from the test's own feed."""
    ready_to_use(g)
    ubuntu = g.desktop == 'ubuntu-gnome-wayland'
    if ubuntu:
        no_reminder(g)
    if g.ask('processes'):
        g.ask('quit')
    start(g, environment={'PUTGD_UPDATE_FEED_URL': feed(g, NEXT)})
    status = g.ask('call', method='update.check')
    g.expect_lab(str((status.get('result') or {}).get('latest')) in (NEXT, NEXT + '-nightly'), "put.gd did not read the test's feed")
    updater = status['action']['updater']
    g.expect_lab(updater, 'put.gd knows no updater on this desktop')
    g.updater = updater['program'].rpartition('/')[2]
    g.expect_lab(not g.ask('shown', program=g.updater), "the system's updater was open already")
    updates_page(g)
    g.scroll_to('put.gd', 'Open software updates')
    g.frame('settings')
    g.expect_lab(not (ubuntu and updaters(g)), "the system's updater was running already")
    g.click('put.gd', 'Open software updates')
    time.sleep(8)
    g.break_here()
    end = time.monotonic() + 40
    while not (opened := g.ask('shown', program=g.updater)) and time.monotonic() < end:
        time.sleep(2)
    g.frame('updater')
    started = updaters(g) if ubuntu else []
    g.keep('opened', dict(program=g.updater, shows=opened, offered=status['result']['latest'], started=started))
    g.expect_lab(not any('--no-focus-on-map' in line for line in started), "Ubuntu's own reminder opened the updater")
    with proves(g, 'settings.open-software-updates', "a click on the button opens the system's updater", 'updater.png'):
        g.expect(opened, 'Open software updates opened nothing')
    return "Open software updates in put.gd's Settings opened %s." % updater['name']


# --- nothing left behind

def start_up_left(g):
    """Both ways put.gd takes its start-up entry away are gone: the session's watch, and the script that looks at the next login."""
    g.ssh("systemctl --user stop 'putgd-login-startup-*.path' 'putgd-login-startup-*.service'; "
          'rm -- "$HOME/.local/share/putgd/login/start.sh"')


# What may stay in the home folder after a removal: what is the user's, and small files that do nothing alone (#2939).
STAYS = {'the settings': r'\.config/putgd/config\.json|\.local/share/putgd/destination-status\.json',
         'History': r'\.local/share/putgd/(history\.sqlite(-wal|-shm)?|(artifacts|previews)/.+|\.preview-layout-v2)',
         'the log': r'\.local/state/putgd/logs/putgd-[\w-]+\.jsonl'}
GO = ('.local/share/putgd/file-manager/appimage.stamp', '.local/share/putgd/file-manager/encrypted-entry-hidden',
      '.local/share/putgd/cli-path/appimage.owned')         # with an AppImage, as its two terminal commands do
SMALL = ('.local/share/putgd/shortcut-state.json',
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
    after = g.ask('files')
    g.keep('left', dict(old=old, made=made, left=left, files=mine, after=after))
    rest = [f.replace(g.home + '/', '', 1) for f in left]
    allowed = SMALL if g.package == 'appimage' else SMALL + GO
    small = [f for f in rest if f in allowed]
    stay = [name for name, those in STAYS.items() if any(re.fullmatch(those, f) for f in rest)]
    unknown = sorted(f for f in rest if f not in allowed and not re.fullmatch('|'.join(STAYS.values()), f))
    g.expect(not unknown, 'files were left behind: ' + ', '.join(unknown[:4]))
    users = lambda files: {f: what for f, what in files.items() if f not in SMALL + GO}
    g.expect(users(after) == users(mine), 'the removal changed the settings or History')
    if small:
        stay.append('%d small files (%s)' % (len(small), ', '.join(f.rpartition('/')[2] for f in small)))
    return 'After the update from %s and a removal, only this of put.gd is left: %s.' % (old[1:], ', '.join(stay))


# --- the two links to the release

# Firefox greys an address after its server's name, and of the whole picture only that name is read (#3217). This is the row with the
# address of a maximized Firefox below GNOME's bar, on the 1280x800 that a guest starts with.
ADDRESS = (0, 76, 1280, 117)


def page_closed(g):
    """The browser is gone again, as if the button had opened nothing."""
    g.ssh("pkill -f -- '[f]irefox'; pkill -f -- '[c]hromium'; sleep 3", check=False)     # Omarchy has Chromium


def download_lost(g):
    """What the browser saved is gone again, as if the button had downloaded nothing."""
    g.ssh('rm -f -- "$HOME"/Downloads/*.AppImage')


def browser_saves(g, seconds=600):
    """name -> SHA-256 of every AppImage in Downloads, once the browser has ended its download or the time is up."""
    end, before = time.monotonic() + seconds, None
    while True:
        # Firefox writes beside the file, into one that ends in .part. Two looks alike: that one may come a moment after the file's name.
        now = g.ssh('cd "$HOME/Downloads" 2>/dev/null && stat -c "%s %n" -- *; true', check=False)[1].splitlines()
        # Until its download has ended, Firefox can leave the file itself empty.
        whole = any(line.endswith('.AppImage') and not line.startswith('0 ') for line in now) and not any(line.endswith('.part') for line in now)
        if whole and now == before or time.monotonic() > end:
            break
        before = now
        time.sleep(3)
    said = g.ssh('cd "$HOME/Downloads" 2>/dev/null && for f in *.AppImage; do [ ! -e "$f" ] || sha256sum -- "$f"; done; true')
    return {name: digest for digest, name in (line.split(None, 1) for line in said.splitlines())}


# Settings names both links together in the map, so one test shows them: the page first, then the file.
@guest_check('update.browser-links', packages=APPIMAGE, timeout=1800, red=(page_closed, download_lost), interactions=('settings.update-links',), checks=())
def browser_links(g):
    """Release notes and Download VERSION in Settings, with the real release of this build and the browser of the desktop.

    The buttons are those of an older put.gd, which this build is offered to: only there is a newer real release to open. So this
    says nothing about the buttons of the build under test."""
    old, _ = older(g, use=False)
    serving = as_newest(g)
    if serving:
        g.ask('quit')
        start(g, environment=serving)
    g.serving = serving
    offered(g)
    before = browser_saves(g, 0)
    g.expect_lab(not before, 'there is an AppImage in Downloads already')
    if 'gnome' in g.desktop:
        # Fedora's own notice of a new Fedora stayed over the browser's address for all of the 90 seconds.
        quiet = 'org.gnome.desktop.notifications show-banners'
        said = g.ssh('gsettings set %s false && gsettings get %s' % (quiet, quiet))
        g.expect_lab(said.strip() == 'false', "the desktop's own notices could not be turned off")
    updates_page(g)
    g.frame('settings')
    click(g, 'Release notes')
    time.sleep(10)
    g.break_here(page_closed)
    with proves(g, 'settings.update-links', 'Release notes opens the page of the new version in the browser', 'notes.png'):
        shows(g, 'releases/tag/v' + g.version, 'notes', 90, ADDRESS)
    page_closed(g)      # it would cover the window with the other button
    updates_page(g)
    click(g, 'Download ' + g.version)
    saved = browser_saves(g)
    g.break_here(download_lost)
    if g.broken:
        saved = browser_saves(g, 0)
    wanted = checksums(g)[g.artifact().name]
    g.frame('download')
    g.keep('downloaded', dict(saved=saved, published={g.artifact().name: wanted}))
    with proves(g, 'settings.update-links', 'Download saves the published AppImage of the new version', 'downloaded.json'):
        g.expect(list(saved.values()) == [wanted], 'the browser saved %s' % ('another file' if saved else 'nothing'))
    return 'In the older %s, not in the build under test, Release notes opened the page of %s in the browser, and Download saved the published AppImage.%s' % (old[1:], g.version, told_by(g))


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


def goes_on(g):
    """The older version is installed while the question about it is still open."""
    g.ask('install_update', timeout=1000, channel=g.ask('call', method='update.status')['channel'], allowOlder=True)


def install_other(g, other, found, older, genuine=False):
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
    if genuine:     # a changed release is refused anyway
        g.break_here(goes_on)
    click(g, 'Cancel', DIALOG)
    time.sleep(2)
    now = g.ask('call', method='update.status')['install']
    with proves(g, 'confirm.switch-older', 'before an older version Settings asks, and Cancel leaves everything as it is', 'asked.png'):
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
    done = said['install'] = install_other(g, other, found, older, genuine=True)
    g.expect(done['state'] == 'installed', failure(done))
    if not g.broken:
        g.break_here(old_file_back)
    g.keep('switched', dict(before=before, now=image(g), published=checksums(g, found['tag'])[g.artifact(found['tag']).name], install=done))
    with proves(g, ['settings.update-install', 'update.appimage-channel'], "the button puts the other channel's newest build in place", 'switched.json'):
        replaced(g, before, found['tag'])
    said['ran'] = restart(g, found['latest'])
    after = g.ask('call', method='update.status')
    g.expect(after['channel'] == other, 'after the switch Settings follows ' + after['channel'])
    updates_page(g)
    said['screen'] = shows(g, 'to %s %s with' % (other, found['latest']), 'switched-to-' + other)
    return said


@guest_check('update.appimage-channel', packages=APPIMAGE, timeout=3000, red=(old_file_back, goes_on),
             interactions=('settings.update-install', 'confirm.switch-older'))
def appimage_channel(g):
    other = 'nightly' if g.channel == 'stable' else 'stable'
    ready_to_use(g)
    g.serving = as_newest(g)
    start(g, environment=g.serving)
    g.ask('seed', timeout=180, capture=False)
    # A changed release of the other channel, from a server that has all of its genuine files.
    status, before = choose_channel(g, other), image(g)
    found, older = status['result'], bool((status['install'].get('switch') or {}).get('older'))
    g.ask('quit')
    address = mirror(g, 'image', found['tag'])
    start(g, environment={**g.serving, 'PUTGD_UPDATE_MIRROR_URL': address, 'PUTGD_UPDATE_RELEASE_URL': address})
    updates_page(g)
    changed = install_other(g, other, found, older)
    g.expect(changed['state'] == 'failed' and changed['error']['code'] == 'update_verification_failed', 'a changed %s release was not refused' % other)
    g.expect(image(g) == before, 'the refused switch changed the file')
    shows(g, changed['error']['message'], 'changed-release')
    g.ask('quit')
    start(g, environment=g.serving)
    g.ask('patch', change={'preferences': {'updates': {'channel': g.channel}}})
    data = g.ask('state', timeout=120)
    there = switch(g, other)
    back = switch(g, g.channel, g.tag)
    now = g.ask('state', timeout=120)
    g.expect(now['total'] == data['total'] and now['history'] == data['history'], 'the switches changed History')
    g.keep('switches', dict(changed=changed, there=there, back=back))
    return 'It went from %s to %s %s and back, asked before an older build and copied the settings, refused a changed release, and kept History.%s' % (
        g.version, other, found['latest'], told_by(g))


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
