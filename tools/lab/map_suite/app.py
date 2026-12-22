"""put.gd inside the guest in each form it is published in: installing it, removing it, and what it says."""
import re
import shlex
import time

from tools.lab import lab, nightly_nix
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.guest import Failed

NATIVE = ('deb', 'rpm')
NETWORK = re.compile(r'failed retrieving file|Could not resolve|Failed to fetch|Temporary failure|Cannot download|Curl error|Connection (?:failed|timed)|'
                     r'Could not get lock|Unable to locate a mirror', re.I)
REPOSITORY = {'deb': '/etc/apt/sources.list.d/putgd.sources', 'rpm': '/etc/yum.repos.d/putgd.repo'}


IMAGE = '/Applications/put.gd.AppImage'      # in the user's home


# --- package managers

def manager(g, script, what, timeout=600):
    """Run apt or dnf. A refusal is the package's fault, a missing network is not."""
    code, output = g.ssh('export DEBIAN_FRONTEND=noninteractive\n' + script, timeout, check=False)
    if code and NETWORK.search(output):
        raise CouldntRun('the package servers could not be reached')
    if code:
        reason = [line for line in output.splitlines() if re.match(r'(E|Error|Problem|dpkg: error)\b', line.strip())]
        raise Failed('%s was refused: %s' % (what, re.sub(r'https?://([\w.-]+)\S*', r'\1', (reason or ['exit status %d' % code])[0].strip())))
    return output


def program(g):
    """What the menu entry of an installed put.gd runs; an AppImage is started by its own file."""
    return {'appimage': g.home + IMAGE, 'nix': g.home + '/.nix-profile/bin/putgd'}.get(g.package, '/usr/bin/putgd')


def checksums(g, tag=None):
    """name -> SHA-256 of a release's files, as its signed list says."""
    text = (g.artifact(tag).parent / 'SHA256SUMS').read_text()
    return {name.lstrip('*'): value for value, name in (line.split() for line in text.splitlines())}


def image(g, path=None):
    """(SHA-256, mode, owner) of the AppImage in the guest."""
    path = shlex.quote(path or program(g))
    return g.ssh('sha256sum < %s | cut -d" " -f1; stat -c "%%a %%U" %s' % (path, path)).split()


def start(g, **more):
    return g.ask('start', program=program(g), **more)


def install_file(g, tag=None):
    """Install a release's own file, as the README says."""
    if g.package == 'nix':
        output = nightly_nix.published_path(tag or g.tag, time.monotonic() + 600, stable=True)
        return output[1], nightly_nix.install(g.run, output, g.commit(tag))
    package = g.artifact(tag)
    g.put(package, package.name)
    if g.package == 'appimage':
        g.ssh('mkdir -p ~/Applications && mv "$HOME/map-check/%s" "$HOME%s" && chmod 755 "$HOME%s"' % (package.name, IMAGE, IMAGE))
        return package, ''
    if g.package == 'arch':
        code, output = g.root('pacman -U --noconfirm %s/map-check/%s' % (g.home, package.name), 900, check=False)
        if code and NETWORK.search(output):
            raise CouldntRun('the package servers could not be reached')
        if code:
            raise Failed('installing the package was refused: ' + (re.findall(r'^error: .*$', output, re.M) or ['no reason'])[0])
        return package, output
    file = '"$HOME/map-check/%s"' % package.name
    command = 'apt-get install -y' if g.package == 'deb' else 'dnf --color=never install -y'
    output = manager(g, 'sudo -n %s %s' % (command, file), 'installing the package')
    return package, output


def installed(g):
    """The version the package manager has, or None."""
    if g.package == 'arch':
        code, output = g.ssh('pacman -Q putgd', check=False)
        return None if code else re.sub(r'(?<=\d)nightly', '~nightly', output.split()[1].rpartition('-')[0])   # tools/releases/arch.py takes the ~ out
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
        offered = (re.findall(r'^\d[\w.~]*$', output, re.M) or [''])[-1]   # between dnf's own messages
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


def left_behind(g, before):
    """What a removal leaves that was not there BEFORE. On Fedora, PackageKit keeps its copy of the software catalogue of every
    repository that is gone, and no program shows it any more: that is kept as evidence and is not put.gd's."""
    left = sorted(set(g.ask('left')) - set(before))
    ours = [f for f in left if g.package != 'rpm' or not f.startswith('/var/cache/swcatalog/')]
    if left != ours:
        g.keep('catalogue-kept-by-packagekit', sorted(set(left) - set(ours)))
    return ours


def add_repository(g):
    """Only the repository file and key the package would install, taken out of it without installing it."""
    package = g.artifact()
    g.put(package, package.name)
    extract = 'dpkg-deb -x' if g.package == 'deb' else 'unpack() { rpm2cpio "$1" | (cd "$2" && cpio -idm --quiet); }; unpack'
    g.ssh('rm -rf -- "$HOME/map-check/unpacked"; mkdir "$HOME/map-check/unpacked"; %s "$HOME/map-check/%s" "$HOME/map-check/unpacked"'
          % (extract, package.name), 180)
    unpacked = g.home + '/map-check/unpacked'
    if g.package == 'deb':
        g.root('install -m 644 %s/usr/share/putgd/repo/putgd-%s.sources %s' % (unpacked, g.channel, REPOSITORY['deb']))
    else:
        key = 'etc/pki/rpm-gpg/RPM-GPG-KEY-putgd-' + g.channel
        g.root('install -m 644 %s/%s /%s; install -m 644 %s/usr/share/putgd/repo/putgd-%s.repo %s'
               % (unpacked, key, key, unpacked, g.channel, REPOSITORY['rpm']))


def with_companion(g):
    """GNOME reads a new extension only when its shell starts, so its users log in again after installing."""
    if 'gnome' in g.desktop:
        if g.package == 'appimage':     # it installs its extension when it first runs
            start(g)
            time.sleep(3)
            g.ask('quit')
        g.reboot()


def about(g):
    """Open About and read what it shows, with a picture. The first start's own window is closed: it would cover it."""
    g.ask('call', method='ui.show', params={'view': 'about'})
    shown = g.ask('window', title='About put.gd')
    g.ask('close_window', title='put.gd')
    time.sleep(1)
    g.frame('about')
    wanted = 'Nix build · ' + g.commit()[:12] if g.package == 'nix' else g.version.partition('-')[0]
    g.expect(any(wanted in text for text in shown), 'About does not show ' + wanted)
    return shown


def ready_to_use(g, tag=None):
    """A release installed and, on GNOME, logged in again: once in a run, then from a snapshot of it.

    Only at the start of a check, and not where the installation itself is what is looked at."""
    name = 'with-' + (tag or g.tag)
    if name in g.snapshots:
        return g.go_back(name)
    install_file(g, tag)
    with_companion(g)
    g.remember(name)
