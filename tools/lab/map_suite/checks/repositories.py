"""put.gd's own repository, as apt, dnf, Settings and the desktop's updater use it."""
import difflib
import json
import re
import shlex
import time

from tools.lab import lab
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import (NATIVE, REPOSITORY, binaries, check_now, in_repository, install_file, installed, letters, manager, packaged,
                                     ready_to_use, refresh, start, with_companion)
from tools.lab.map_suite.checks.packages import lost_choice, lost_row, remove, repository_upgrade
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.proof import proves


def offered(g):
    """Check now names this build; otherwise it is not the newest any more and nothing can be said about it."""
    status = g.ask('call', method='update.check')
    found = status.get('result') or {}
    if found.get('tag') != g.tag:
        g.blocked('the update server offers %s, not the build under test' % (found.get('latest') or 'nothing'))
    return status


# --- apt and dnf

def other_signature(g):
    """What the repository serves is signed by somebody the computer does not trust: its file names another key."""
    other = 'nightly' if g.channel == 'stable' else 'stable'
    if g.package == 'deb':
        g.root("f=%s; { sed '/^Signed-By/,$d' $f; sed -n '/^Signed-By/,$p' /usr/share/putgd/repo/putgd-%s.sources; } > /etc/apt/putgd.tmp; "
               "mv /etc/apt/putgd.tmp $f" % (REPOSITORY['deb'], other))
    else:
        g.root('cd /etc/pki/rpm-gpg && cat RPM-GPG-KEY-putgd-%s > RPM-GPG-KEY-putgd-%s' % (other, g.channel))


@guest_check('update.apt-dnf', packages=NATIVE, timeout=1200, red=(other_signature, remove))
def apt_dnf(g):
    old = g.earlier(g.channel)
    install_file(g, old)
    g.break_here(remove)        # as if installing had done nothing
    g.expect(installed(g) == packaged(old), 'the package manager has %s, not %s' % (installed(g), packaged(old)))
    shipped = g.ssh('sha256sum < ' + REPOSITORY[g.package])
    g.expect(shipped == g.ssh('sha256sum < /usr/share/putgd/repo/putgd-%s.%s' % (g.channel, {'deb': 'sources', 'rpm': 'repo'}[g.package])),
             'the package installed another repository file than its own')
    g.break_here(other_signature)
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


@guest_check('update.keeps-data', packages=NATIVE, timeout=1800, red=(lost_row, lost_choice))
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
    said = check_now(g, "put.gd %s is available from put.gd's %s repository. This is %s." % (g.version, g.channel, old[1:]))
    shown, opened = g.ask('buttons', title='put.gd'), []
    g.frame('updates')
    g.expect('Download and install' not in shown, 'Settings offers a package to download itself')
    if status['action']['updater']:
        g.expect('Open software updates' in shown, "Settings does not lead to the system's updater")
        updater = status['action']['updater']['program'].rpartition('/')[2]
        g.expect_lab(not g.ask('shown', program=updater), "the system's updater was open already")
        g.scroll_to('put.gd', 'Open software updates')
        g.click('put.gd', 'Open software updates')
        end = time.monotonic() + 40
        while not (opened := g.ask('shown', program=updater)) and time.monotonic() < end:
            time.sleep(2)
        time.sleep(5)
        g.frame('updater')
        g.expect(opened, 'Open software updates opened nothing')
    else:       # Ubuntu has none that put.gd can open; it gives the command
        g.expect('Copy the update command' in shown and 'Open software updates' not in shown, 'Settings does not give the command either')
    g.ask('quit')
    refresh(g)
    manager(g, 'sudo -n ' + ('apt-get install -y --only-upgrade putgd' if g.package == 'deb' else
                             'dnf --color=never upgrade -y --refresh putgd'), 'upgrading from the repository', 900)
    start(g)
    after = check_now(g, 'Up to date: %s is the newest %s version.' % (g.version, g.channel))
    g.keep('settings', dict(old=old, before=status, said=said, buttons=shown, opened=opened, refusal=reply, after=after))
    return "Check now says what put.gd's repository has, before and after the upgrade, and Settings %s." % (
        "opens the system's updater" if opened else 'gives the update command')


def updater_ended(g):
    """The system's updater is gone again, as if the button had opened nothing."""
    g.ssh("pkill -f -- '[%s]%s'; sleep 3" % (g.updater[0], g.updater[1:]), check=False)


# Ubuntu has no updater that put.gd can open.
@guest_check('update.open-updater', packages=NATIVE, desktops=('fedora-gnome-wayland', 'kubuntu-kde-wayland', 'mint-cinnamon-x11'), timeout=1200,
             red=updater_ended, interactions=('settings.open-software-updates',), checks=())
def open_updater(g):
    old = g.earlier(g.channel)
    ready_to_use(g, old)
    start(g)
    updater = offered(g)['action']['updater']
    g.expect_lab(updater, 'put.gd knows no updater on this desktop')
    g.updater = updater['program'].rpartition('/')[2]
    g.expect_lab(not g.ask('shown', program=g.updater), "the system's updater was open already")
    g.ask('call', method='ui.show', params={'view': 'updates'})
    g.scroll_to('put.gd', 'Open software updates')
    g.frame('settings')
    g.click('put.gd', 'Open software updates')
    time.sleep(8)
    g.break_here()
    end = time.monotonic() + 40
    while not (opened := g.ask('shown', program=g.updater)) and time.monotonic() < end:
        time.sleep(2)
    g.frame('updater')
    g.keep('opened', dict(program=g.updater, shows=opened))
    with proves(g, 'settings.open-software-updates', "a click on the button opens the system's updater", 'updater.png'):
        g.expect(opened, 'Open software updates opened nothing')
    return "Open software updates in put.gd's Settings opened %s." % updater['name']


# --- the other channel, with the commands Settings shows

def spoiled_channel_file(g):
    """The copy of the other channel's repository file that the package carries names the wrong suite."""
    other = 'nightly' if g.channel == 'stable' else 'stable'
    ending = {'deb': 'sources', 'rpm': 'repo'}[g.package]
    g.root('cp /usr/share/putgd/repo/putgd-%s.%s /usr/share/putgd/repo/putgd-%s.%s' % (g.channel, ending, other, ending))


def copied_commands(g, picture):
    """The commands for the other channel, as Settings shows them and its Copy button gives them."""
    g.ask('call', method='ui.show', params={'view': 'updates'})
    g.ask('clipboard', text='nothing yet')
    button = 'Copy the commands that move to the other channel'
    g.scroll_to('put.gd', button)
    place = g.ask('spot', title='put.gd', name=button)
    below = g.ask('spot', title='put.gd', name='How switching channels works')
    shown = g.read(picture, (place['x'] - 640, place['y'] - 18, place['x'] - 38, below['y'] - 14))
    g.click('put.gd', button)
    time.sleep(1)
    copied = g.ask('clipboard')
    g.keep(picture, dict(shown=shown, copied=copied))
    g.expect(copied != 'nothing yet', 'Copy put nothing on the clipboard')
    # A letter misread from the picture is allowed; "nightly" for "stable" is far more than that.
    g.expect(difflib.SequenceMatcher(None, letters(copied), letters(shown)).ratio() > .97, 'Copy gives other commands than Settings shows')
    return [' '.join(command.split()) for command in copied.split('&&')]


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
    newest = refresh(g) and in_repository(g)
    if newest != packaged(g.tag):       # the way back installs the newest build, whichever that is by now
        g.blocked('the repository offers %s, not the build under test' % (newest or 'nothing'))
    with_companion(g)
    before = g.ssh('sha256sum < ' + REPOSITORY[g.package])
    start(g)
    status = g.ask('call', method='update.check')
    way = status['action']['otherChannel']
    g.expect(way['channel'] == other, 'Settings shows the way to %s' % way['channel'])
    commands = copied_commands(g, 'commands')
    g.ask('quit')
    g.break_here()
    there = follow(g, commands)
    g.expect('conffile' not in there.lower(), 'the switch asked about a changed configuration file')
    started = start(g)
    g.expect(started['build']['channel'] == other, 'after the switch to %s, %s is installed' % (other, started['build']['version']))
    now = g.ask('call', method='update.check')
    g.expect(now['channel'] == other and now['channelSource'] == 'repository', 'Settings follows %s after the switch' % now['channel'])
    newest = refresh(g) and in_repository(g)
    g.expect(installed(g) == newest and now['result']['updateAvailable'] is False, 'the switch did not install the newest %s build, %s' % (other, newest))
    commands = copied_commands(g, 'commands-back')
    g.ask('quit')
    back = follow(g, commands)
    g.expect('conffile' not in back.lower(), 'the way back asked about a changed configuration file')
    g.expect(installed(g) == packaged(g.tag), 'after the way back the package manager has %s' % installed(g))
    g.expect(g.ssh('sha256sum < ' + REPOSITORY[g.package]) == before, 'the way back left another repository file')
    g.keep('channels', dict(there=there.splitlines()[-25:], back=back.splitlines()[-25:], other=now, newest=newest))
    return "The commands copied from Settings moved the package to %s %s and back, without a question." % (other, started['build']['version'])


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


def packages_there(g):
    """package -> version, of everything the package manager has. The keys dnf counts as packages are left out."""
    query = "dpkg-query -W -f='${binary:Package} ${Version} ${db:Status-Status}\\n'" if g.package == 'deb' else \
            "rpm -qa --qf '%{NAME}.%{ARCH} %{VERSION}-%{RELEASE}\\n' | grep -v '^gpg-pubkey'"
    return dict(line.split(' ', 1) for line in g.ssh(query).splitlines())


def snaps_there(g):
    """snap -> version and revision. The package manager doesn't know them."""
    listed = g.ssh('command -v snap >/dev/null || exit 0; snap list --color=never --unicode=never').splitlines()[1:]
    return {line.split()[0]: ' '.join(line.split()[1:3]) for line in listed}


def changes(before, after):
    return {name: [before.get(name), after.get(name)] for name in sorted(before.keys() | after.keys()) if before.get(name) != after.get(name)}


def not_installed(g):
    """As if the updater had installed nothing: the older put.gd is back."""
    file = g.home + '/map-check/' + g.artifact(g.earlier(g.channel)).name
    g.root(('dpkg -i "%s"' if g.package == 'deb' else 'rpm -U --oldpackage "%s"') % file)


def another_changed(g):
    """As if the updater had taken another package away as well."""
    g.root('dpkg --remove --force-depends less' if g.package == 'deb' else 'rpm -e --nodeps less')


LISTED = 'the updater of the desktop lists put.gd'       # the words of one test, whichever updater it is


def show_packages(g, names):
    """A picture of what the package manager says about these packages, in a terminal on the desktop."""
    ask = 'dpkg-query -l %s | cut -c1-110' if g.package == 'deb' else 'for name in %s; do rpm -q $name; done'
    text = 'clear\necho "Expected after the update: put.gd %s, and no other package changed"\necho\n%s 2>&1\necho END OF LIST\nsleep 600\n' % (
        packaged(g.tag), ask % ' '.join(map(shlex.quote, names)))
    g.ssh('mkdir -p ~/map-check; printf %%s %s > ~/map-check/packages.sh' % shlex.quote(text))
    g.key('alt', 'f4')          # the updater fills the screen
    time.sleep(3)
    terminal = g.ssh('command -v ptyxis konsole gnome-terminal | head -1').strip().rpartition('/')[2]
    if terminal:
        g.ask('open', line=terminal + {'ptyxis': ' --standalone --', 'konsole': ' -e'}.get(terminal, ' --') + ' sh %s/map-check/packages.sh' % g.home)
    end = time.monotonic() + 40
    while 'END OF LIST' not in g.read('miss') and time.monotonic() < end:      # without it the miss still counts, only its picture says less
        time.sleep(2)


def updater_list(g, picture):
    """Software Updater's list from its first row to its last: the rows, and pictures that together show each of them."""
    seen = g.ask('updater_rows')

    def turn(way, times):
        for _ in range(times):
            for down in (True, False):
                lab.pointer(g.run, seen['left'] + 400, seen['middle'], seen['width'], seen['height'], down=down, button=way)
                time.sleep(.03)
    turn('wheel-up', 60)
    shown = set()
    for page in range(1, 13):
        time.sleep(1.5)
        g.frame(picture + ('-%d' % page if page > 1 else ''))
        seen = g.ask('updater_rows')
        shown |= {number for number, row in enumerate(seen['rows']) if row['shown']}
        if len(shown) == len(seen['rows']):
            break
        turn('wheel-down', 4)
    g.keep(picture, seen)
    g.expect_lab(len(shown) == len(seen['rows']), 'the pictures do not show the whole list of updates')
    return seen


def untick(g, seen, row):
    """Click the box of a ticked row, where the picture shows it, and return the list once the tick is gone."""
    g.expect_lab(row['shown'], 'the list is not scrolled to ' + row['name'])
    line = g.screen().crop((seen['left'], row['y'], seen['left'] + 120, row['y'] + 1))
    box = [x for x in range(line.width) if line.getpixel((x, 0))[0] > 200 and line.getpixel((x, 0))[2] < 70]    # Ubuntu's orange
    box = [x for x in box if x - box[0] < 16]       # the row's own icon may have the colour too
    g.expect_lab(len(box) > 5, 'the picture shows no tick at ' + row['name'])
    g.click_at(seen['left'] + (box[0] + box[-1]) // 2, row['y'], seen['width'], seen['height'])
    end = time.monotonic() + 90         # it first fetches the list of changes of the row, and shows nothing new until then
    while time.monotonic() < end:
        time.sleep(3)
        now = g.ask('updater_rows')
        if not any(other['ticked'] for other in now['rows'] if other['y'] == row['y']):
            break
    return now


def with_update_manager(g):
    """Ubuntu's Software Updater, used by hand. put.gd is the only package ticked when Install Now is clicked, and Ubuntu asks for no
    password then. It does ask when old kernels are to be removed too. No password is typed here: a prompt is cancelled."""
    g.root("apt-mark hold $(apt list --upgradable 2>/dev/null | sed -n 's,/.*,,p' | grep -vx putgd) >/dev/null")
    g.ask('open', line='update-manager --no-update')
    end = time.monotonic() + 150
    while not re.search('Details of updates|is up to date', shown := ' '.join(g.ask('shown', program='update-manager'))) and time.monotonic() < end:
        time.sleep(2)
    if 'is up to date' in shown:        # it lists nothing at all then
        time.sleep(3)       # its words can be read before the window is drawn
        g.frame('miss')
        seen = g.keep('updater', dict(rows=[], says=shown))
    else:
        g.ask('press_in', timeout=150, program='update-manager', name='Details of updates')
        time.sleep(4)
        g.key('meta_l', 'up')       # as large as the screen, so that the whole list is there
        time.sleep(3)
        seen = updater_list(g, 'updater')
    with proves(g, 'update.desktop-updater', LISTED, 'updater.json'):
        g.expect('put.gd' in [row['name'] for row in seen['rows']], "the desktop's updater does not list put.gd")
    for _ in seen['rows']:      # it also ticks old kernels that it would remove; a click on the group's box clears all of them
        more = [row for row in seen['rows'] if row['ticked'] and row['name'] not in ('Other updates', 'put.gd')]
        if not more:
            break
        seen = untick(g, seen, more[0])
    seen = updater_list(g, 'only-put-gd')
    ticked = [row['name'] for row in seen['rows'] if row['ticked']]
    # the group is marked because one of its rows is
    g.expect_lab(ticked == ['Other updates', 'put.gd'], 'Software Updater has more than put.gd ticked: ' + ', '.join(ticked))
    place = g.ask('spot_in', program='update-manager', name='Install Now')
    g.click_at(place['x'], place['y'], place['width'], place['height'])
    end = time.monotonic() + 300
    while installed(g) != packaged(g.tag) and time.monotonic() < end:
        time.sleep(5)
        if time.monotonic() > end - 280 and 'Authentication' in g.read('waiting'):
            g.frame('password-prompt')
            g.key('esc')
            time.sleep(2)
            g.expect_lab(False, 'the system asked for a password before the update, and nobody types one')
    time.sleep(6)
    while 'Installing updates' in ' '.join(g.ask('shown', program='update-manager')) and time.monotonic() < end:     # it goes on with snaps
        time.sleep(3)
    g.frame('installed')
    return 'Software Updater lists put.gd and updated it'


def with_gnome_software(g):
    """Fedora's updater by hand, with its own buttons. It installs all updates at once: with the other repositories off, that is put.gd alone."""
    program = 'gnome-software'

    def click(name):
        place = g.ask('spot_in', program=program, name=name, timeout=400, seconds=300)
        g.click_at(place['x'], place['y'], place['width'], place['height'])
    g.root('for file in /etc/yum.repos.d/*.repo; do [ "$file" = %s ] || sed -i "s/^enabled=1/enabled=0/" "$file"; done' % REPOSITORY['rpm'])
    packagekit(g, 'refresh')
    g.ask('open', line=program + ' --quit')
    time.sleep(5)
    shown = seen_in(g, CENTRES[g.desktop][0], ('put.gd',), 60)
    if 'Ignore' in shown:       # Fedora first asks about other repositories
        click('Ignore')
        time.sleep(2)
        shown = g.ask('shown', program=program)
    g.expect_lab('Ignore' not in shown, 'a question covers the list of updates')
    g.frame('updater')
    g.keep('shown', shown)
    with proves(g, 'update.desktop-updater', LISTED, 'shown.json'):
        g.expect(any('put.gd' in text and g.version in text for text in shown), "the desktop's updater does not list put.gd")
    click('Download')           # the last one; the first is Fedora's own upgrade
    end = time.monotonic() + 300
    while 'Restart & Update…' not in (shown := g.ask('shown', program=program)):
        g.expect(time.monotonic() < end, 'the update was not downloaded')
        if 'Import Key' in shown:       # the first time it asks about put.gd's key
            g.frame('key')
            g.keep('key', shown)
            click('Import Key')
        time.sleep(3)
    g.frame('downloaded')
    before = g.boot()
    click('Restart & Update…')
    time.sleep(3)
    g.frame('restart')
    place = g.ask('menu_spot', words='Restart & Install', x=g.screen().size[0] * 57 // 100)     # it goes by itself after a minute
    g.click_at(place['x'], place['y'], place['width'], place['height'])
    g.wait_for_desktop(before, 600)
    return 'GNOME Software lists put.gd and updated it'


def with_packagekit(g):
    """The desktop's updater lists put.gd; its back end installs that alone, since the window offers only everything at once."""
    packagekit(g, 'refresh')
    shown = seen_in(g, CENTRES[g.desktop][0], ('put.gd', 'putgd'))
    if 'Ignore' in shown:       # Fedora first asks about other repositories
        g.ask('press_in', program=CENTRES[g.desktop][0].split()[0], name='Ignore')
        time.sleep(2)
    g.frame('updater')
    g.keep('shown', shown)
    with proves(g, 'update.desktop-updater', LISTED, 'shown.json'):
        g.expect(any('put.gd' in t or 'putgd' in t for t in shown), "the desktop's updater does not list put.gd")
    packagekit(g, 'update')
    return CENTRES[g.desktop][0].split()[0] + ' lists put.gd, and its back end PackageKit updated it'


@guest_check('update.desktop-updater', packages=NATIVE, desktops=tuple(CENTRES), timeout=1800,
             red=(no_repository, not_installed, another_changed))
def desktop_updater(g):
    old = g.earlier(g.channel)
    install_file(g, old)
    offer = refresh(g)
    if offer != packaged(g.tag):
        g.blocked('the repository offers %s, not the build under test' % (offer or 'nothing'))
    g.break_here(no_repository)
    if g.broken:
        g.ssh('sudo -n apt-get update' if g.package == 'deb' else 'sudo -n dnf --refresh makecache', 300, check=False)
    before, snaps = packages_there(g), snaps_there(g)
    updater = (with_update_manager if CENTRES[g.desktop][0] == 'update-manager' else
               with_gnome_software if g.desktop == 'fedora-gnome-wayland' else with_packagekit)(g)
    if g.red in (not_installed, another_changed):
        g.expect(installed(g) == packaged(g.tag), 'the updater installed nothing, so there is nothing to break')
    g.break_here(not_installed, another_changed)
    after = packages_there(g)
    changed, new_snaps = changes(before, after), changes(snaps, snaps_there(g))
    # Ubuntu's updater looks after Ubuntu's own snaps once the packages are done, without a row in its list; snapd renews snaps by itself too
    g.keep('packages', dict(changed=changed, before=len(before), after=len(after), snaps=dict(
        changed=new_snaps, before=snaps, log=g.ssh('! command -v snap >/dev/null || snap changes', check=False)[1])))
    others = [name for name in changed if name.partition('.')[0] != 'putgd']
    if others or installed(g) != packaged(g.tag):
        show_packages(g, ['putgd', *others][:12])
    with proves(g, 'update.desktop-updater', 'after the update the package manager has the new put.gd', 'packages.json'):
        g.expect(installed(g) == packaged(g.tag), 'after the update the package manager has %s' % installed(g))
    with proves(g, 'update.desktop-updater', 'the update changes no other package', 'packages.json'):
        g.expect(not others, 'the update changed other packages as well: ' + ', '.join(others))
    binaries(g, g.artifact())
    started = start(g)
    g.expect(started['build']['version'] == g.version, 'put.gd says it is %s' % started['build']['version'])
    g.keep('update', dict(old=old, updater=updater))
    return '%s from %s to %s, and changed no other package.%s' % (
        updater, old[1:], g.version, ' Meanwhile these snaps changed: %s.' % ', '.join(new_snaps) if new_snaps else '')
