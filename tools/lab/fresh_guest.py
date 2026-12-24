"""Take off a guest what a new desktop doesn't have, before put.gd is installed (#3157).

The Ubuntu 26.04 image is a former build machine. libopengl0 was among its extra packages, so no guest
showed that the AppImage doesn't start on a new Ubuntu (#2823). The image stays as it is: this works in the
run's own overlay. Kubuntu's image has extra packages too, but none of them hides a library that put.gd needs.
"""
import json
from pathlib import Path
import re
import shlex
import subprocess

from tools.lab import lab

HERE = Path(__file__).parent
# The guest profiles this is for: the release their list was made for, and the list.
UBUNTU = ('26.04', HERE/'ubuntu-26.04-packages.txt')
LISTS = {'gnome-wayland': UBUNTU, 'gnome-wayland-appimage': UBUNTU}
# Kubuntu's and Debian's stay as they are, but what the AppImage misses there is looked up too, before the lab's own tools can hide it.
LOOKED_AT = {*LISTS, 'kde-wayland-appimage'}
# What stays although a new Ubuntu doesn't have it. None of it brings a library outside ssh itself.
KEEP = {'openssh-server': 'the lab reaches the guest only through it',
        'openssh-sftp-server': 'files are copied in and out through it',
        'ncurses-term': 'comes with openssh-server',
        'ssh-import-id': 'comes with openssh-server',
        'wbritish': 'a word list that the installer adds'}
KEEP_KERNELS = 'linux-'     # the kernel that runs, and the newer ones Ubuntu itself has brought since
SECONDS = 900
LOOK = r'''set -eu
. /etc/os-release
printf 'release %s %s\n' "$ID" "$VERSION_ID"
LC_ALL=C dpkg-query -W -f '${db:Status-Status} ${binary:Package}\n'
'''
# apt-get is the only command the image's account may run as root. The last line is apt's own exit status.
APT = 'LC_ALL=C sudo -n /usr/bin/apt-get -o DPkg::Lock::Timeout=120 %s < /dev/null 2>&1; echo "exit $?"'
# The system libraries an AppImage may take, the list its own build is checked against.
ALLOWED = HERE.parents[1]/'packaging/appimage/host-libraries.json'
# The package goes where the next step can't mistake it for an installed one, and leaves again.
UNPACK = r'''set -eu
folder=$(mktemp -d "$HOME/image-look-XXXXXX")
trap 'rm -rf -- "$folder" "$HOME/image-look.AppImage"' EXIT
chmod u+x "$HOME/image-look.AppImage"
cd "$folder"
"$HOME/image-look.AppImage" --appimage-extract >/dev/null 2>&1 < /dev/null
cat > look.py <<'IMAGE_LIBRARIES'
%s
IMAGE_LIBRARIES
python3 -I look.py squashfs-root %s
'''
SYSTEM_LIBRARY = re.compile(r'(?:/usr)?/lib/x86_64-linux-gnu/(lib[^/]+\.so[.0-9]*)')


def told(run, log, script, seconds):
    """What a command in the guest says. LOG has it too, also when the step took too long or the connection broke."""
    log = Path(log)
    try:
        said = lab.ssh(run, script, timeout=seconds)
    except subprocess.TimeoutExpired as error:
        words = error.stdout or ''
        log.write_text((words if isinstance(words, str) else words.decode(errors='replace')) + '\nno end after %d seconds\n' % seconds)
        raise
    except lab.LabError as error:
        log.write_text('no answer: %s\n' % error)
        raise
    log.write_text(said)
    return said


def steps(said):
    """apt's plan, or what it did: {Inst, Remv, Purg: the packages}."""
    lines = [line.split() for line in said.splitlines()]
    return {word: {line[1] for line in lines if len(line) > 1 and line[0] == word} for word in ('Inst', 'Remv', 'Purg')}


def packages(run, version):
    """Everything dpkg knows in the guest, {name: state}. Another Ubuntu than the list is for stops the run.

    dpkg writes libc6:amd64 where apt and the list say libc6. A package for another processor keeps its suffix in all of them."""
    release, *lines = lab.ssh(run, LOOK, timeout=60).splitlines()
    if release != 'release ubuntu '+version:
        raise RuntimeError('the guest could not be made like a new Ubuntu: it is not Ubuntu '+version)
    return {name.removesuffix(':amd64'): state for state, name in (line.split() for line in lines)}


def clean(run, out):
    """Purge the packages a new installation doesn't have. A guest that isn't clean afterwards stops the run."""
    lab.verify_owned_guest(run)
    profile = lab.state(run)['profile']
    if profile not in LISTS:
        return None
    version, source = LISTS[profile]
    new = {line for line in source.read_text().splitlines() if line and not line.startswith('#')}
    report = dict(overlayOnly=True, list=source.name, clean=False)

    def beyond(found):
        return sorted(name for name, state in found.items()
                      if state != 'not-installed' and name not in new and name not in KEEP
                      and not name.startswith(KEEP_KERNELS))

    def stop(why, names=()):
        raise RuntimeError('the guest could not be made like a new Ubuntu: '+why
                           + (': '+', '.join(sorted(names)[:8]) if names else ''))

    def apt(how, seconds):
        said = told(run, Path(out)/'fresh-guest.log', APT % ('%s purge -- %s' % (how, ' '.join(extra))), seconds)
        if not said.endswith('exit 0\n'):
            stop('apt refused; fresh-guest.log has its words')
        return said

    try:
        before = packages(run, version)
        extra = report['extra'] = beyond(before)
        if extra:
            plan = steps(apt('-s', 120))
            if plan['Inst']:
                stop('apt would install packages', plan['Inst'])
            if wanted := (plan['Remv'] | plan['Purg']) - set(extra):
                stop('apt would also remove packages that stay', wanted)
            apt('-y', SECONDS)
            after = packages(run, version)
            if left := beyond(after):
                stop('packages were left', left)
            if lost := [name for name, state in before.items()
                        if state == 'installed' and name not in extra and after.get(name) != 'installed']:
                stop('packages that stay were lost', lost)
        report['clean'] = True
    except (lab.LabError, subprocess.TimeoutExpired) as error:
        report['error'] = type(error).__name__
        stop('the connection broke or a step took too long')
    except RuntimeError as error:
        report['error'] = str(error)
        raise
    finally:
        lab.write_json(Path(out)/'fresh-guest.json', report)
    return report


def look(run, appimage, out):
    """Which system libraries the AppImage doesn't find in the guest, as image_libraries.look() has them.

    This comes before the lab's own tools and before put.gd: python3-pyqt6 brings libopengl0 and the system's Qt, and
    then a missing library shows nowhere any more (#2823). None for the guests that aren't in LOOKED_AT."""
    if lab.state(run)['profile'] not in LOOKED_AT:
        return None
    lab.verify_owned_guest(run)
    script = UNPACK % ((HERE/'image_libraries.py').read_text(), shlex.quote(json.dumps(json.loads(ALLOWED.read_text()))))
    try:
        lab.put(run, str(appimage), 'image-look.AppImage')
        report = json.loads(told(run, Path(out)/'appimage-libraries.log', script, 600))
        if report['unread'] or not report['files']:
            raise ValueError('some files could not be read')
    except (lab.LabError, subprocess.TimeoutExpired, ValueError) as error:
        raise RuntimeError('the libraries of the AppImage could not be looked up in the guest (%s)' % type(error).__name__) from None
    lab.write_json(Path(out)/'appimage-libraries.json', report)
    return report


def lacking(report):
    """One sentence about what look() found, or '' when the system has everything."""
    if not report or not report['missing']:
        return ''
    named = [library+' (needed by '+', '.join(files[:3])+(' and %d more files' % (len(files)-3) if len(files) > 3 else '')+')'
             for library, files in report['missing'].items()]
    return 'the AppImage needs system libraries that this system does not have: '+'; '.join(named)


def before_tools(run, out):
    """Write down what is installed right before the lab's own tools."""
    lab.write_json(Path(out)/'packages-before-tools.json', packages(run, LISTS[lab.state(run)['profile']][0]))


def added(run, out):
    """What the lab's tools have brought since before_tools(). From then on the guest is no new installation any more."""
    before = json.loads((Path(out)/'packages-before-tools.json').read_text())
    now = packages(run, LISTS[lab.state(run)['profile']][0])
    new = sorted(name for name, state in now.items() if state == 'installed' and before.get(name) != 'installed')
    files = lab.ssh(run, 'dpkg-query -L -- '+' '.join(map(shlex.quote, new)), timeout=60).splitlines() if new else []
    names = {found[1] for line in files if (found := SYSTEM_LIBRARY.fullmatch(line))}
    names -= {name for name in names if any(name.startswith(short+'.') for short in names)}     # libQt6Gui.so.6.10.2 is libQt6Gui.so.6
    report = dict(note="the lab's own tools brought these after put.gd was installed; the guest is no new installation any more",
                  packages=new, libraries=sorted(names))
    lab.write_json(Path(out)/'lab-libraries.json', report)
    return report
