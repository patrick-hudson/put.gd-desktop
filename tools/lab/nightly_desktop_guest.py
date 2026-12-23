"""Existing Tier 1 campaign preparation, applied only to fresh owned overlays."""
import json
import fnmatch
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

from tools.lab import fresh_guest, gnome_tray_host, lab
from tools.lab.gnome_tray_host import TRAY_HOST_PACKAGE

# These are probe/media/secret-service tools, never desktop or portal upgrades.
DEB_TOOLS = ('python3-pyqt6 python3-pyatspi python3-dbus python3-pil tesseract-ocr '
             'xdotool x11-utils x11-xserver-utils xclip wl-clipboard gstreamer1.0-gtk3 gnome-keyring '
             'libqt6keychain1')  # The native stdin credential bridge also runs beside AppImages.
# On the guest that is made like a new Ubuntu also this one, which its old image happened to have:
# the GTK windows of the clipboard and monitor fixtures draw with it.
UBUNTU_TOOLS = DEB_TOOLS+' python3-gi-cairo'
DEB_DESKTOP = re.compile(r'\b(?:mutter|gnome-shell|kwin|plasma|xorg|mesa|pipewire|xdg-desktop-portal)')

# One mirror that can't be read is an error here, not a warning. Waiting for the package lists' own lock isn't
# something apt can do (DPkg::Lock::Timeout is for dpkg's), so only that refusal is tried again.
REFRESH = r'''end=$(($(date +%s) + 120))
while :; do
 said=$(LC_ALL=C sudo -n /usr/bin/apt-get -o DPkg::Lock::Timeout=120 -o Acquire::Retries=3 -o APT::Update::Error-Mode=any update < /dev/null 2>&1)
 code=$?
 case "$code $said" in
  0\ *) break ;;
  *'Could not get lock /var/lib/apt/lists/lock'*) [ "$(date +%s)" -lt "$end" ] || break; sleep 2 ;;
  *) break ;;
 esac
done
printf '%s\nexit %s\n' "$said" "$code"
'''

FEDORA_DESKTOP = ('gnome-shell*', 'mutter*', 'xdg-desktop-portal*', 'gdm*', 'pipewire*', 'kernel*')
# Fedora 45 Budgie: the panel, labwc and its bridge, the display manager, the
# portals, the media stack and the Secret Service the session starts.
BUDGIE_DESKTOP = ('budgie*', 'labwc*', 'wlroots*', 'gtk-layer-shell*', 'gtklock*', 'swaybg*', 'sddm*',
                  'xdg-desktop-portal*', 'pipewire*', 'wireplumber*', 'mesa*', 'oo7*', 'kernel*')
PROTECTED_DESKTOPS = {'fedora45-budgie': BUDGIE_DESKTOP}
FEDORA_TOOLS = ('python3-pyqt6 python3-pyatspi python3-dbus python3-pillow tesseract '
                'xdotool xprop xwininfo xrandr xclip wl-clipboard gstreamer1-plugins-good-gtk gnome-keyring '
                'openh264 gstreamer1-plugin-openh264')

# The Debian-family guests' own package updaters. Ubuntu's apt-daily-upgrade fires between 06:00 and 07:00
# guest time, which is when the nightly runs: on 2026-11-20 it upgraded openssh-server mid-row in the
# Kubuntu guest, restarting sshd under a live cell, so the cell and every cleanup step lost the guest.
# Fedora installs no updates by itself (dnf-makecache only refreshes metadata), Aurora's uupd is held by
# ATOMIC_TOOLS and Omarchy has no updater unit.
UPDATE_TIMERS = ('apt-daily.timer', 'apt-daily-upgrade.timer', 'mintupdate-automation-upgrade.timer',
                 'mintupdate-automation-autoremove.timer')
UPDATE_SERVICES = ('apt-daily.service', 'apt-daily-upgrade.service', 'mintupdate-automation-upgrade.service',
                   'mintupdate-automation-autoremove.service')
UPDATE_UNITS = UPDATE_TIMERS + UPDATE_SERVICES
# The apt goldens' only passwordless root command is apt-get, and their lab passwords differ (Mint's is
# not the standard one), so root steps run from apt-get's Pre-Invoke hook, as lab.py's helper staging
# does: no sources (nothing is fetched), no package cache written, and no lists lock, which a running
# apt-daily holds. No updater is ever stopped: apt-daily-upgrade's KillMode=process would leave
# unattended-upgrade running behind an inactive unit, and Mint's upgrade service would lose dpkg mid-way.
# The timers are stopped and masked, so nothing new starts; then a running or queued updater is left to
# finish (its unit inactive, no job, an empty cgroup) within the deadline, and only then masked.
UPDATE_DRAIN_SECONDS = 1200
# Idle needs positive evidence: a job list that was read, and a unit cgroup that a successful listing of
# system.slice doesn't show or whose cgroup.events reports `populated 0`. A failed read counts as busy.
_IDLE = r'''idle() {
 [ -e /sys/fs/cgroup/cgroup.controllers ] || return 1
 case "$(systemctl show -P ActiveState "$1" 2>/dev/null)" in inactive|failed) ;; *) return 1 ;; esac
 jobs=$(systemctl list-jobs --no-legend --no-pager 2>/dev/null) || return 1
 printf '%s\n' "$jobs" | awk '{print $2}' | grep -qxF -- "$1" && return 1
 groups=$(ls -A /sys/fs/cgroup/system.slice 2>/dev/null) || return 1
 if printf '%s\n' "$groups" | grep -qxF -- "$1"; then
  grep -qx 'populated 0' "/sys/fs/cgroup/system.slice/$1/cgroup.events" 2>/dev/null || return 1
 fi
 return 0
}
'''
HOLD_UPDATES = (r'''set -u
# The root hooks live in a private directory only lab can write; any failure to make them stops here.
# tmpfs-ok: runs in the guest and holds a few hook files
hold=$(mktemp -d) || exit 1
''' + _IDLE + r'''as_root() {
 command -v apt-get >/dev/null 2>&1 || return 0
 LC_ALL=C sudo -n /usr/bin/apt-get -o Debug::NoLocking=1 -o Dir::Etc::sourcelist=/dev/null \
  -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache= \
  -o "APT::Update::Pre-Invoke::=sh $1" update >/dev/null 2>&1 < /dev/null || true
}
for unit in @TIMERS@ @SERVICES@; do
 printf '%s %s\n' "$unit" "$(systemctl show -P LoadState "$unit" 2>/dev/null)"
done > "$hold/before" || exit 1
cat > "$hold/timers" <<'NIGHTLY_TIMERS' || exit 1
for unit in @TIMERS@; do
 if [ "$(systemctl show -P LoadState "$unit" 2>/dev/null)" = loaded ]; then
  systemctl stop "$unit" >/dev/null 2>&1 && systemctl mask "$unit" >/dev/null 2>&1
 fi
done
exit 0
NIGHTLY_TIMERS
as_root "$hold/timers"
deadline=$(( $(date +%s) + @DRAIN@ ))
while :; do
 busy=
 for unit in @SERVICES@; do idle "$unit" || busy=1; done
 [ -z "$busy" ] || [ "$(date +%s)" -ge "$deadline" ] && break
 sleep 5
done
{ cat <<'NIGHTLY_IDLE'
''' + _IDLE + r'''NIGHTLY_IDLE
cat <<'NIGHTLY_SERVICES'
for unit in @SERVICES@; do
 if [ "$(systemctl show -P LoadState "$unit" 2>/dev/null)" = loaded ] && idle "$unit"; then
  systemctl mask "$unit" >/dev/null 2>&1
 fi
done
exit 0
NIGHTLY_SERVICES
} > "$hold/services" || exit 1
as_root "$hold/services"
while read -r unit before; do
 if idle "$unit"; then drained=drained; else drained=busy; fi
 printf '%s %s %s %s %s\n' "$unit" "${before:-unknown}" "$(systemctl show -P LoadState "$unit" 2>/dev/null)" \
  "$(systemctl show -P ActiveState "$unit" 2>/dev/null)" "$drained"
done < "$hold/before"
rm -f -- "$hold/before" "$hold/timers" "$hold/services"
rmdir -- "$hold"
''').replace('@TIMERS@', ' '.join(UPDATE_TIMERS)).replace(
    '@SERVICES@', ' '.join(UPDATE_SERVICES)).replace('@DRAIN@', str(UPDATE_DRAIN_SECONDS))


def hold_package_updates(run, out):
    """Hold the guest's own package updaters in this disposable overlay, before anything is installed.

    Every unit must end absent or masked, not running, with no queued job and no process left in its
    cgroup, or the row stops here: an updater left running can restart sshd or the desktop under a live
    cell. The report is written whatever happens.
    """
    lab.verify_owned_guest(run)
    report = dict(overlayOnly=True, units={})
    try:
        for line in lab.ssh(run, HOLD_UPDATES, timeout=UPDATE_DRAIN_SECONDS+300).splitlines():
            fields = line.split()
            if len(fields) == 5 and fields[0] in UPDATE_UNITS:
                report['units'][fields[0]] = dict(before=fields[1], after=fields[2], active=fields[3],
                                                  drained=fields[4])
    except Exception as error:
        report['error'] = type(error).__name__
        raise
    finally:
        units = report['units']
        held = {name for name, unit in units.items()
                if unit['after'] in ('not-found', 'masked') and unit['active'] in ('inactive', 'failed')
                and unit['drained'] == 'drained'}
        report.update(held=sorted(name for name in held if units[name]['after'] == 'masked'),
                      notHeld=sorted(set(UPDATE_UNITS) - held))
        lab.write_json(Path(out)/'package-updates.json', report)
    if report['notHeld']:
        raise RuntimeError('guest package updaters could not be held: '+', '.join(report['notHeld']))
    return report


def before_install(run, out):
    """Everything a fresh overlay needs before put.gd is installed. Tier 1 and the map's checks both come through here."""
    hold_package_updates(run, out)
    fresh_guest.clean(run, out)


def rpm_inventory(run):
    """Every installed RPM in the guest: {name.arch: [epoch:version-release]}."""
    value = lab.ssh(run, "rpm -qa --qf '%{NAME}.%{ARCH} %{EPOCHNUM}:%{VERSION}-%{RELEASE}\\n'\n")
    packages = {}
    for line in value.splitlines():
        name, version = line.split(maxsplit=1)
        packages.setdefault(name, []).append(version)
    return {name: sorted(versions) for name, versions in packages.items()}


def protected_packages(packages, desktop):
    return {name: version for name, version in packages.items()
            if any(fnmatch.fnmatchcase(name, pattern) for pattern in desktop)}


# The tray host (gnome_tray_host.py) joins the desktop; nothing it brings may move the Shell, Mutter, GDM or the portals.
TRAY_HOST_PROTECTED = ('gnome-shell.*', 'gnome-shell-common.*', 'gnome-shell-extension-common.*', 'mutter*',
                       'xdg-desktop-portal*', 'gdm*', 'pipewire*', 'kernel*')


def install_tray_host(run, out):
    """Install Fedora's AppIndicator extension in the disposable guest, before the Shell restarts."""
    lab.verify_owned_guest(run)
    run, out = Path(run), Path(out)
    before = rpm_inventory(run)
    exclude = shlex.quote('--exclude=' + ','.join(p.rstrip('.*') if p.endswith('.*') else p
                                                   for p in TRAY_HOST_PROTECTED))
    result = lab.command(lab.ssh_args(run)+['sh', '-s'], check=False, timeout=900,
        input=f'sudo -n dnf --color=never {exclude} install -y {TRAY_HOST_PACKAGE}\n')
    (out/'tray-host-install.txt').write_text(result.stdout+'\n'+result.stderr)
    after = rpm_inventory(run)
    changes = [dict(package=name, before=before.get(name), after=after.get(name))
               for name in sorted(before.keys() | after.keys()) if before.get(name) != after.get(name)]
    report = dict(exitCode=result.returncode, package=TRAY_HOST_PACKAGE, packagesChanged=changes,
                  installed=any(name.startswith(TRAY_HOST_PACKAGE + '.') for name in after),
                  desktopUnchanged=protected_packages(before, TRAY_HOST_PROTECTED) == protected_packages(after, TRAY_HOST_PROTECTED),
                  # New packages only: an upgrade of something the desktop already runs is refused.
                  nothingUpgraded=all(c['before'] is None for c in changes))
    lab.write_json(out/'tray-host.json', report)
    if result.returncode or not report['installed']:
        raise RuntimeError('Fedora AppIndicator tray host could not be installed; private transaction retained')
    if not report['desktopUnchanged'] or not report['nothingUpgraded']:
        raise RuntimeError('installing the AppIndicator tray host changed the desktop; private transaction retained')
    return report


TRAY_HOST_READY = ("python3 - <<'NIGHTLY_TRAY_HOST'\n" + gnome_tray_host.probe_source(enable=True, wait=20)
                   + 'NIGHTLY_TRAY_HOST\n')


def fedora_tools(profile):
    """What dnf brings to a Fedora guest for the lab, as words of a shell command."""
    # On Budgie the Qt probe install can advance Dolphin and KIO while the
    # RPM soname requirements still accept older KF6 libraries missing
    # KConfig::copyFrom and KFormat::formatByteSize (#2579).
    # Bare names leave the golden's already installed 6.31 providers in place.
    return FEDORA_TOOLS + (" 'kf6-kconfig >= 6.33' 'kf6-kcoreaddons >= 6.33'" if profile == 'fedora45-budgie' else '')


def install_rpm(run, package, out, password=''):
    """Install the published RPM through the golden's authorized package manager.

    PASSWORD is the guest login's own, for a golden whose sudo asks for it.

    Runtime dependencies may advance in this disposable overlay; the desktop
    under test must retain its exact installed packages. Record the full RPM
    inventory delta as well as verifying the installed application bytes.
    """
    info = lab.verify_owned_guest(run)
    run, package, out = Path(run), Path(package), Path(out)
    (run/'package.json').unlink(missing_ok=True)
    # The guest's own profile names the desktop stack that must not move.
    desktop = PROTECTED_DESKTOPS.get(info.get('profile'), FEDORA_DESKTOP)

    def inventory():
        return rpm_inventory(run)

    def protected(packages):
        return protected_packages(packages, desktop)

    tools = fedora_tools(info.get('profile'))
    before = inventory()
    lab.write_json(out/'rpm-before.json', before)
    lab.put(run, str(package), 'putgd-nightly.rpm')
    exclude = shlex.quote('--exclude='+','.join(desktop))
    result = lab.command(lab.ssh_args(run)+['sh', '-s'], check=False, timeout=900,
        input=(f"printf '%s\\n' {shlex.quote(password)} | sudo -S -p '' -v\n" if password else '')
              + f'sudo -n dnf --color=never {exclude} install -y "$HOME/putgd-nightly.rpm" {tools}\n')
    (out/'rpm-install.txt').write_text(result.stdout+'\n'+result.stderr)
    after = inventory()
    lab.write_json(out/'rpm-after.json', after)
    changes = [dict(package=name, before=before.get(name), after=after.get(name))
               for name in sorted(before.keys() | after.keys()) if before.get(name) != after.get(name)]
    report = dict(exitCode=result.returncode, excluded=list(desktop),
                  desktopUnchanged=protected(before) == protected(after), packagesChanged=changes)
    lab.write_json(out/'rpm-transaction.json', report)
    if not report['desktopUnchanged']:
        raise RuntimeError('Fedora installation changed the protected desktop stack; private transaction retained')
    if result.returncode:
        raise RuntimeError('Fedora dnf installation failed; private transaction retained')
    installed = lab.verify_installed_binaries(run, package)
    receipt = dict(sha256=lab.hash_file(package), filename=package.name, format='rpm',
                   installedBinarySha256=installed, rpmTransaction=report)
    lab.write_json(run/'package.json', receipt)
    lab.write_json(out/'rpm-install.json', receipt)
    return receipt


GNOME_DESKTOP = r'''python3 - <<'NIGHTLY_GNOME'
import dbus,json,subprocess,time
from pathlib import Path
from gi.repository import Gio
settings=Gio.Settings.new('org.gnome.shell')
uuid='putgd-lab-witness@put.gd'
assert uuid in settings.get_strv('enabled-extensions'), 'lab witness is not enabled'
assert not settings.get_boolean('disable-user-extensions'), 'user extensions are disabled'
assert (Path.home()/'.local/share/gnome-shell/extensions'/uuid/'extension.js').is_file()
witness=dbus.Interface(dbus.SessionBus().get_object('org.gnome.Shell','/org/putgd/LabWitness'),
                       'org.putgd.LabWitness')
before=json.loads(str(witness.Desktop(timeout=3)))
assert before['witnessVersion']>=7, 'lab witness is stale'
assert before['locked'] is False, 'GNOME session is locked'
subprocess.run(['gnome-extensions','enable','putgd@put.gd'],check=True,capture_output=True)
assert witness.HideOverview(timeout=3), 'overview dismissal refused'
deadline=time.monotonic()+5
while True:
 after=json.loads(str(witness.Desktop(timeout=3)))
 if (after['overviewVisible'] is False and after['overviewAnimating'] is False and
     after['locked'] is False and after['nativeHelperEnabled'] is True):break
 assert time.monotonic()<deadline, 'GNOME desktop/native helper did not become ready'
 time.sleep(.1)
print(json.dumps(dict(witnessEnabled=True,before=before,after=after)))
NIGHTLY_GNOME
'''


def prepare_gnome_desktop(run, out):
    lab.verify_owned_guest(run)
    report = json.loads(lab.guest_session(run, 'export XDG_CONFIG_HOME="$HOME/.config"\n'+GNOME_DESKTOP))
    lab.write_json(Path(out)/'gnome-desktop.json', report)
    return report


QUIET = r'''python3 - <<'NIGHTLY_QUIET'
from pathlib import Path
import configparser,json,os,shlex,signal,subprocess,time
# guest_session deliberately isolates the app. These writes instead belong to
# the disposable desktop account, so the actual Shell sees them.
os.environ['XDG_CONFIG_HOME']=str(Path.home()/'.config')
root=Path.home()/'.config/autostart';root.mkdir(parents=True,exist_ok=True)
def matches(args):
 if not args:return False
 executable=Path(args[0]).name
 return (executable=='update-notifier' or
         (executable=='gnome-software' and '--gapplication-service' in args[1:]) or
         any(a in ('/usr/lib/linuxmint/mintUpdate/mintUpdate.py','/usr/lib/linuxmint/mintUpdate/mintUpdate') for a in args))
names={'update-notifier.desktop','org.gnome.Software.desktop'}
for source in list(Path('/etc/xdg/autostart').glob('*.desktop'))+list(root.glob('*.desktop')):
 p=configparser.ConfigParser(interpolation=None,strict=False)
 try:
  p.read(source)
  if matches(shlex.split(p.get('Desktop Entry','Exec',fallback=''))):names.add(source.name)
 except (ValueError,configparser.Error):pass
for name in sorted(names):
 (root/name).write_text('[Desktop Entry]\nType=Application\nName=Disabled update nag in disposable nightly guest\nHidden=true\n')
stopped=[]
for p in Path('/proc').iterdir():
 if not p.name.isdigit():continue
 try:
  if p.stat().st_uid!=os.getuid():continue
  args=[v.decode() for v in (p/'cmdline').read_bytes().split(b'\0') if v]
  if matches(args):
   fd=os.pidfd_open(int(p.name))
   try:signal.pidfd_send_signal(fd,signal.SIGTERM)
   finally:os.close(fd)
   stopped.append(int(p.name))
 except (OSError,UnicodeDecodeError):pass
settings={}
schemas=subprocess.check_output(['gsettings','list-schemas'],text=True).splitlines()
if 'org.gnome.software' in schemas:
 for key in ('download-updates','allow-updates'):
  subprocess.run(['gsettings','set','org.gnome.software',key,'false'],check=True,capture_output=True)
  assert subprocess.check_output(['gsettings','get','org.gnome.software',key],text=True).strip()=='false'
  settings[key]=False
if os.environ.get('XDG_CURRENT_DESKTOP','').find('GNOME')>=0:
 subprocess.run(['gsettings','set','org.gnome.desktop.notifications','show-banners','false'],check=True,capture_output=True)
 time.sleep(12)
print(json.dumps(dict(overlayOnly=True,maskedUserAutostart=sorted(names),exactPidsStopped=stopped,gnomeSoftware=settings)))
NIGHTLY_QUIET
'''

RAM = r'''python3 - <<'NIGHTLY_RAM'
from pathlib import Path
import json,os,subprocess
for name in ('nd-firefox','nd-downloads','nd-tmp'):
 root=Path('/dev/shm')/name;root.mkdir(mode=0o700)
 assert not root.is_symlink() and root.stat().st_uid==os.getuid()
 assert subprocess.check_output(['stat','-f','-c','%T',str(root)],text=True).strip()=='tmpfs'
downloads=Path.home()/'Downloads'
assert downloads.is_dir() and not downloads.is_symlink() and not any(downloads.iterdir())
downloads.rename(Path.home()/'Downloads.nightly-before')
downloads.symlink_to('/dev/shm/nd-downloads',target_is_directory=True)
print(json.dumps(dict(browserAndDownloadsInRam=True,emptyDownloadsPreserved=True)))
NIGHTLY_RAM
'''


ISOLATED_SECRET_SERVICES = ('ksecretd', 'oo7-daemon')


LIVE_KEYRING_ROOT = '/dev/shm/nd-keys'
# One gnome-keyring-daemon for the live keyring. FRESH makes its folders on the guest's
# tmpfs; a restart reuses them, so the blank collection and its items come back as they were.
LIVE_KEYRING_DAEMON = '''import json,os,subprocess
from pathlib import Path
root=Path(ROOT)
if FRESH:
 root.mkdir(mode=0o700)
 for name in ('config','data','cache','control'):(root/name).mkdir(mode=0o700)
log=root/'daemon.log'
for index in range(1,100):
 if FRESH or not log.exists():break
 log=root/('daemon-restart-%d.log'%index)
with log.open('xb') as stream:
 p=subprocess.Popen(['gnome-keyring-daemon','--foreground','--components=secrets',
                     '--control-directory='+str(root/'control')],
  env=dict(os.environ,XDG_CONFIG_HOME=str(root/'config'),XDG_DATA_HOME=str(root/'data'),
           XDG_CACHE_HOME=str(root/'cache')),stdin=subprocess.DEVNULL,stdout=stream,stderr=stream,start_new_session=True)
print(json.dumps(dict(pid=p.pid,start=Path('/proc/%d/stat'%p.pid).read_text().rsplit(')',1)[1].split()[19])))
'''
# Read only: whether the recorded connection still has an owner, and which daemons still
# serve this keyring's control folder (none may be running when it is started again).
LIVE_KEYRING_STATE = '''import json,os
from pathlib import Path
from gi.repository import Gio,GLib
bus=Gio.bus_get_sync(Gio.BusType.SESSION,None)
owned=bus.call_sync('org.freedesktop.DBus','/org/freedesktop/DBus','org.freedesktop.DBus','NameHasOwner',
 GLib.Variant('(s)',(NAME,)),GLib.VariantType('(b)'),Gio.DBusCallFlags.NONE,3000,None).unpack()[0]
control=('--control-directory='+ROOT+'/control').encode()
daemons=[]
for entry in Path('/proc').iterdir():
 try:
  if entry.name.isdigit() and entry.stat().st_uid==os.getuid() and control in (entry/'cmdline').read_bytes().split(b'\\0'):
   daemons.append(int(entry.name))
 except OSError:pass
print(json.dumps(dict(owned=owned,daemons=daemons,data=(Path(ROOT)/'data/keyrings').is_dir())))
'''


class KeyringRestartRefused(RuntimeError):
    """The live keyring was not started again; the message is fixed text, safe to record."""


def _start_live_keyring(run, fresh):
    from tools.lab.surface_driver.fixtures.keyring import UNIQUE_SERVICE
    import time
    script = LIVE_KEYRING_DAEMON.replace('ROOT', repr(LIVE_KEYRING_ROOT)).replace('FRESH', repr(fresh))
    identity = json.loads(lab.guest_session(run, "python3 - <<'PY'\n"+script+'\nPY\n'))
    probe = UNIQUE_SERVICE.replace('IDENTITY', repr(identity))
    deadline = time.monotonic()+10
    try:
        while True:
            names = json.loads(lab.guest_session(run, "python3 - <<'PY'\n"+probe+'\nPY\n'))
            if len(names) == 1:
                return identity, names[0]
            if len(names) > 1 or time.monotonic() >= deadline:
                raise RuntimeError('isolated live Secret Service connection unavailable or ambiguous')
            time.sleep(.2)
    except BaseException:
        _stop_live_keyring(run, identity)  # never a daemon nobody can name
        raise


def _stop_live_keyring(run, identity):
    """End exactly the daemon this restart started (pid and start time), best effort."""
    pid, start = int(identity['pid']), str(identity['start'])
    if not start.isdigit():
        return
    try:
        lab.guest_session(run, f'''p=/proc/{pid}
[ "$(sed 's/.*) //' $p/stat 2>/dev/null | cut -d' ' -f20)" = {start} ] && kill -TERM {pid} || true
''')
    except (lab.LabError, OSError, ValueError):
        pass


def prepare_live_keyring(run, out):
    """Use the local fixture's unique GNOME connection alongside Atomic KWallet.

    The daemon and its blank collection live on the disposable guest's tmpfs.
    Its unique bus name is shared by the bridge and every private app resident.
    KWallet keeps its original owner, collections and default alias.
    """
    from tools.lab.surface_driver.fixtures.keyring import OWNER
    lab.verify_owned_guest(run)
    prior = json.loads(lab.guest_session(run, "python3 - <<'PY'\n"+OWNER+'\nPY\n'))
    # Atomic's KWallet (ksecretd) and Fedora 45 Budgie's oo7-daemon, whose login
    # collection stays locked after autologin, keep their name and collections.
    if prior['provider'] not in ISOLATED_SECRET_SERVICES:
        return
    root = LIVE_KEYRING_ROOT
    from tools.lab.surface_driver.target import checked_socket
    checked_socket(root+'/control/control')
    identity, name = _start_live_keyring(run, fresh=True)
    # Establish the collection before importing either real credential.
    lab.put(run, str(Path(__file__).with_name('lab_keyring.py')), root+'/lab_keyring.py')
    info = lab.state(run)
    info['secret_service'] = name
    prefix = lab.guest_secret_prefix(info)
    created = json.loads(lab.guest_session(run, prefix+'python3 '+root+'/lab_keyring.py'))
    status = json.loads(lab.guest_session(run, prefix+'python3 '+root+'/lab_keyring.py --status'))
    after = json.loads(lab.guest_session(run, "python3 - <<'PY'\n"+OWNER+'\nPY\n'))
    if after != prior or status.get('locked') is not False or status.get('default') != created['collection']:
        raise RuntimeError('isolated live keyring readiness or preserved KWallet owner failed')
    lab.write_json(run/'state.json', info)
    (out/'live-keyring.json').write_text(json.dumps(dict(identity, busName=name,
        root=root, collection=status, desktopServicePreserved=after == prior), indent=2))


def restart_live_keyring(run):
    """Start the guest's live keyring daemon again if it has died; None when the guest has none.

    The recorded unique connection must have no owner and no daemon may still serve the
    keyring's folder: a daemon that is only slow is never replaced. The desktop's own Secret
    Service must be up before and unchanged after, so the new daemon never takes its name.
    The new daemon reads the same tmpfs files, so the blank collection and the lent entry are
    back once it is opened with its empty password. Only then does the run's state name the
    new connection for the bridge and every later guest step. One restart per run at a time.
    Returns only connection names, the process identity and the collection's label and lock state.
    """
    import fcntl
    from tools.lab.surface_driver.fixtures.keyring import OWNER
    run = Path(run)
    lab.verify_owned_guest(run)
    with (run/'live-keyring-restart.lock').open('a') as serial:
        fcntl.flock(serial, fcntl.LOCK_EX)
        info = lab.state(run)
        previous = info.get('secret_service')
        if previous is None:
            return None
        lab.guest_secret_prefix(info)  # the recorded name is a unique connection
        check = LIVE_KEYRING_STATE.replace('NAME', repr(previous)).replace('ROOT', repr(LIVE_KEYRING_ROOT))
        found = json.loads(lab.guest_session(run, "python3 - <<'PY'\n"+check+'\nPY\n'))
        if found['owned']:
            return {'restarted': False, 'busName': previous, 'reason': 'the live keyring daemon still answers'}
        if found['daemons']:
            raise KeyringRestartRefused('a daemon still serves the live keyring folder without its connection')
        if not found['data']:
            raise KeyringRestartRefused('the live keyring files are missing from the guest')
        owner = "python3 - <<'PY'\n"+OWNER+'\nPY\n'
        prior = json.loads(lab.guest_session(run, owner))
        if prior.get('provider') not in ISOLATED_SECRET_SERVICES:
            raise KeyringRestartRefused("the desktop's own Secret Service is not running")
        identity, name = _start_live_keyring(run, fresh=False)
        try:
            # A new daemon loads the blank collection locked: open it with its empty password, on
            # the new connection, before the run's state names it.
            lab.put(run, str(Path(__file__).with_name('lab_keyring.py')), LIVE_KEYRING_ROOT+'/lab_keyring.py')
            prefix = lab.guest_secret_prefix(dict(info, secret_service=name))
            status = json.loads(lab.guest_session(run, prefix+'python3 '+LIVE_KEYRING_ROOT+'/lab_keyring.py --unlock'))
            if status.get('label') != 'putgd lab' or status.get('locked') is not False:
                raise KeyringRestartRefused('the restarted live keyring is not the unlocked lab collection')
            if json.loads(lab.guest_session(run, owner)) != prior:
                raise KeyringRestartRefused("the desktop's own Secret Service changed during the restart")
            info['secret_service'] = name
            lab.write_json(run/'state.json', info)
        except BaseException:
            # Never leave the new daemon behind: it could hold the desktop's name or the folder.
            _stop_live_keyring(run, identity)
            raise
        return dict(restarted=True, previousBusName=previous, busName=name, pid=identity['pid'],
                    start=identity['start'], collection=status)


# A broken repository stops rpm-ostree from layering anything, and it reads its
# repository list from the image, so no guest configuration can leave one out.
# Fedora's updates-archive has broken this way (#1206) and is not needed for
# these tools. Only then, install them with dnf on a /usr overlay, which lasts
# until the next reboot; the sudo rule does not cover dnf, so this uses the
# standard guest password (docs/lab/remote-golden-images.md).
ATOMIC_TOOLS = '''set -eu
sudo -n systemctl stop uupd.service
sudo -n systemctl disable --now uupd.timer
sudo -n systemctl mask uupd.timer
missing=''
for package in python3-pyqt6 python3-pyatspi python3-dbus python3-pillow python3-gobject tesseract xdotool xprop xwininfo xrandr xclip wl-clipboard gstreamer1-plugins-good-gtk gnome-keyring; do
 if ! rpm -q "$package" >/dev/null; then missing="$missing $package"; fi
done
if [ -n "$missing" ]; then
 status=0
 layered=$(sudo -n rpm-ostree install --apply-live $missing 2>&1) || status=$?
 printf '%s\n' "$layered"
 if [ "$status" -ne 0 ]; then
  case "$layered" in *"rpm-md repo 'updates-archive'"*) ;; *) exit "$status" ;; esac
  sudo -n rpm-ostree usroverlay
  printf '%s\n' putgd-lab | sudo -S -p '' dnf -y --setopt=install_weak_deps=False --disablerepo=updates-archive install $missing
  echo NIGHTLY_TOOLS_DNF_OVERLAY
 fi
 echo NIGHTLY_TOOLS_APPLIED
fi
'''


# Omarchy's golden has no synced package databases, and its mirror moves: a
# sync then -S is a partial upgrade. Only packages that are not installed may
# enter; a transaction that would upgrade, downgrade or remove any installed
# package (Hyprland, quickshell, Qt, Mesa, PipeWire, portals...) is refused.
# qtkeychain-qt6: the lab's credential bridge (live S3, R2 and Proton lends) links libqt6keychain, as DEB_TOOLS' libqt6keychain1.
PACMAN_TOOLS = ('python-atspi', 'python-pyqt6', 'python-pillow', 'gst-plugin-gtk', 'gst-plugins-base', 'qtkeychain-qt6')
PACMAN = r'''set -eu
before=$(pacman -Q)
sudo -n pacman -Sy --noconfirm >/dev/null
plan=$(sudo -n pacman HOW --needed --print --print-format '%n %v' WHAT)
printf '%s\n' "$plan" > "$HOME/nightly-pacman-plan.txt"
conflict=''
while read -r name version; do
 [ -n "$name" ] || continue
 installed=$(printf '%s\n' "$before" | awk -v n="$name" '$1==n{print $2}')
 if [ -n "$installed" ] && [ "$installed" != "$version" ]; then conflict="$conflict $name:$installed->$version"; fi
done <<PLAN
$plan
PLAN
if [ -n "$conflict" ]; then echo "NIGHTLY_PACMAN_REFUSED$conflict"; exit 3; fi
[ -z "$plan" ] || sudo -n pacman HOW --needed --noconfirm WHAT
after=$(pacman -Q)
changed=$(printf '%s\n' "$before" | while read -r name version; do
 now=$(printf '%s\n' "$after" | awk -v n="$name" '$1==n{print $2}')
 [ "$now" = "$version" ] || printf '%s %s->%s\n' "$name" "$version" "${now:-removed}"
done)
if [ -n "$changed" ]; then printf 'NIGHTLY_PACMAN_CHANGED\n%s\n' "$changed"; exit 4; fi
printf 'NIGHTLY_PACMAN_OK\n%s\n' "$plan"
'''
# The package leaves its repository file to the installer (packaging/install.sh), which puts it here.
# Omarchy's golden lets the account run only pacman without its password.
ARCH_REPOSITORY = "printf '%%s\\n' putgd-lab | sudo -S -p '' install -m 644 /usr/share/putgd/repo/putgd-%s.conf /etc/pacman.d/putgd.conf\n"

# Probe programs each desktop's cells use. X11 tools only where X11 runs the session.
WAYLAND_TOOLS = {'nixos-hyprland': ('tesseract', 'wl-copy', 'wl-paste', 'grim', 'firefox', 'waybar'),
                 'fedora45-budgie': ('tesseract', 'wl-copy', 'wl-paste', 'grim', 'wlr-randr'),
                 'omarchy-hyprland': ('tesseract', 'wl-copy', 'wl-paste', 'grim')}
X11_TOOLS = ('tesseract', 'xdotool', 'xprop', 'xwininfo', 'xrandr', 'xclip', 'wl-copy', 'wl-paste')

QUIET_OMARCHY = r'''python3 - <<'NIGHTLY_OMARCHY'
import json,os,subprocess
from pathlib import Path
# Omarchy's update and first-run notices are critical quickshell cards that stay on screen.
state=Path.home()/'.local/state/omarchy/notifications/live.json'
cards=[]
try:cards=json.loads(state.read_text())
except (OSError,ValueError):pass
print(json.dumps(dict(overlayOnly=True,liveNotificationsBefore=len(cards) if isinstance(cards,list) else None,
                      stayAwake=(Path.home()/'.local/state/omarchy/indicators/stay-awake').exists())))
NIGHTLY_OMARCHY
'''


# Omarchy's shell keeps a clipboard history on disk, and put.gd auto-copies every link it makes, a signed one
# included. The disposable overlay turns the history plugin off through Omarchy's own command, which records
# it in shell.json (so a restarted shell keeps it off) and unloads the plugin with its wl-paste watchers.
OMARCHY_CLIPBOARD = r'''qs=$(pgrep -u "$(id -un)" -x quickshell | head -n 1)
[ -n "$qs" ]
omarchy=$(tr '\0' '\n' < /proc/$qs/environ | sed -n 's/^OMARCHY_PATH=//p')
[ -n "$omarchy" ]
# The shell names its IPC socket after the display as it was given (wayland-1), not as an absolute path.
WAYLAND_DISPLAY=${WAYLAND_DISPLAY##*/} OMARCHY_PATH=$omarchy PATH=$omarchy/bin:$PATH \
 "$omarchy/bin/omarchy-plugin-disable" omarchy.clipboard < /dev/null > /dev/null
'''


def prepare_omarchy_clipboard(run, out):
    """Turn Omarchy's clipboard history off in the overlay, and check it the way live admission does."""
    from tools.lab.surface_driver.fixtures.live_outcomes import CLIPBOARD_HISTORY_OFF
    lab.verify_owned_guest(run)
    lab.guest_session(run, OMARCHY_CLIPBOARD, timeout=60)
    report = json.loads(lab.guest_session(run, CLIPBOARD_HISTORY_OFF, timeout=60))
    lab.write_json(Path(out)/'omarchy-clipboard.json', report)
    if report.get('historyOff') is not True:
        raise RuntimeError('Omarchy clipboard history could not be turned off: '+str(report.get('reason'))[:200])
    return report


def pacman_adds(run, out, name, how, what, added):
    """One pacman transaction in the Omarchy guest: new packages only, nothing installed may move."""
    result = lab.command(lab.ssh_args(run)+['sh', '-s'], check=False, timeout=900, input=PACMAN.replace('HOW', how).replace('WHAT', what))
    (out/(name+'-install.txt')).write_text(result.stdout+'\n'+result.stderr)
    report = dict(exitCode=result.returncode, tools=added,
                  installedUnchanged=result.returncode == 0 and 'NIGHTLY_PACMAN_OK' in result.stdout,
                  refused=next((line for line in result.stdout.splitlines() if line.startswith('NIGHTLY_PACMAN_REFUSED')), None))
    lab.write_json(out/(name+'-transaction.json'), report)
    return report


def prepare_pacman(run, out):
    """Probe tools for the Omarchy golden."""
    report = pacman_adds(run, out, 'pacman', '-S', ' '.join(PACMAN_TOOLS), list(PACMAN_TOOLS))
    if not report['installedUnchanged']:
        raise RuntimeError('Omarchy probe tools would change an installed package; private transaction retained')
    return report


def install_arch(run, package, out, channel):
    """Install the published pacman package and put.gd's repository, as packaging/install.sh does."""
    lab.verify_owned_guest(run)
    run, package, out = Path(run), Path(package), Path(out)
    (run/'package.json').unlink(missing_ok=True)
    lab.put(run, str(package), 'putgd-nightly.pkg.tar.zst')
    report = pacman_adds(run, out, 'arch', '-U', '"$HOME/putgd-nightly.pkg.tar.zst"', ['putgd'])
    if not report['installedUnchanged']:
        raise RuntimeError('The pacman package could not be installed without changing an installed package; private transaction retained')
    lab.ssh(run, ARCH_REPOSITORY % channel)
    receipt = dict(sha256=lab.hash_file(package), filename=package.name, format='arch',
                   installedBinarySha256=lab.verify_installed_binaries(run, package))
    lab.write_json(run/'package.json', receipt)
    return receipt


def merge_labwc_rules(text, rules):
    """labwc's rc.xml with the lab's window rules, each replacing an earlier rule for the same window.

    A rule turns the window's server-side decoration off and moves it to its position when it
    first maps, so its content's top left is exactly there (probe.rule_rect reads the same rules).
    labwc matches titles as globs: a rule title holds no glob characters, but for one "*" after
    "Preview: " and the like, where the name of a file stands (probe.rule_names), and the "?" at the end
    of a question, which stands for itself too.
    """
    import xml.etree.ElementTree as ET
    root = ET.fromstring(text)
    section = root.find('windowRules')
    if section is None:
        section = ET.SubElement(root, 'windowRules')
    for rule in rules:
        if any(c in rule['title'].replace(': * ', ' ', 1).replace('? — ', ' — ', 1) + rule['app_id'] for c in '*?[]') or len(rule['position']) != 2:
            raise ValueError('a lab window rule names one exact window and one position')
        for old in [e for e in section.findall('windowRule')
                    if (e.get('identifier'), e.get('title')) == (rule['app_id'], rule['title'])]:
            section.remove(old)
        element = ET.SubElement(section, 'windowRule', identifier=rule['app_id'], title=rule['title'],
                                serverDecoration='no')
        ET.SubElement(element, 'action', name='MoveTo', x=str(int(rule['position'][0])), y=str(int(rule['position'][1])))
    ET.indent(root, space='\t')
    return ET.tostring(root, encoding='unicode')


# Budgie's labwc bridge loads rc.xml once, when it starts, and writes its own copy back on every
# change it makes (put.gd's shortcuts reach it as gsettings). Rules written while it runs are
# dropped at its next write. So: stop the bridge, write the rules, start it again from its own
# environment, and wait for its first write (it reloads labwc) to still hold them.
LABWC_RULES = r'''python3 - <<'NIGHTLY_LABWC'
import json,os,select,signal,subprocess,time
from pathlib import Path
MERGE
RULES=json.loads(RULES_JSON)
BRIDGE='/usr/libexec/budgie-desktop/labwc-bridge'
def own(match):
 found=[]
 for p in Path('/proc').iterdir():
  try:
   if p.name.isdigit() and p.stat().st_uid==os.getuid():
    args=[v.decode() for v in (p/'cmdline').read_bytes().split(b'\0') if v]
    if args and match(args):found.append(int(p.name))
  except (OSError,UnicodeDecodeError):pass
 return found
labwc=own(lambda a:Path(a[0]).name=='labwc')
assert len(labwc)==1,'labwc is not running exactly once'
args=[v.decode() for v in Path('/proc/%d/cmdline'%labwc[0]).read_bytes().split(b'\0') if v]
assert '--config-dir' in args,'labwc runs without the Budgie configuration folder'
rc=Path(args[args.index('--config-dir')+1])/'rc.xml'
bridge=lambda a:a[1:2]==[BRIDGE]
old=own(bridge)
assert len(old)==1,'the Budgie labwc bridge is not running exactly once'
env=dict(v.split('=',1) for v in Path('/proc/%d/environ'%old[0]).read_bytes().decode().split('\0') if '=' in v)
original=rc.read_text()
merged=merge_labwc_rules(original,RULES)  # a bad rule or rc.xml fails here, with the bridge still running
start=lambda:subprocess.Popen(['/usr/bin/python3',BRIDGE],env=env,cwd=env.get('HOME','/'),stdin=subprocess.DEVNULL,
                              stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,start_new_session=True)
# Both files are written before the bridge stops; each later change of rc.xml is one rename.
staged,kept=rc.with_name('rc.xml.putgd-lab'),rc.with_name('rc.xml.putgd-lab-original')
staged.write_text(merged)
kept.write_text(original)
def stop(pids):
 for pid in pids:
  try:fd=os.pidfd_open(pid)
  except ProcessLookupError:continue
  try:
   signal.pidfd_send_signal(fd,signal.SIGTERM)
   assert select.select([fd],[],[],10)[0],'the labwc bridge did not stop'
  except ProcessLookupError:pass
  finally:os.close(fd)
stop(old)
try:
 os.replace(staged,rc)
 before=rc.stat().st_mtime_ns
 p=start()
 deadline=time.monotonic()+30
 while rc.stat().st_mtime_ns==before:
  assert p.poll() is None,'the restarted labwc bridge exited'
  assert time.monotonic()<deadline,'the restarted labwc bridge did not write rc.xml'
  time.sleep(.2)
 time.sleep(1)
 import xml.etree.ElementTree as ET
 held=[(e.get('identifier'),e.get('title'),e.get('serverDecoration'),[(a.get('name'),a.get('x'),a.get('y')) for a in e])
       for e in ET.fromstring(rc.read_text()).iter('windowRule')]
 for r in RULES:
  assert (r['app_id'],r['title'],'no',[('MoveTo',str(r['position'][0]),str(r['position'][1]))]) in held,'the bridge dropped a lab window rule'
 assert p.poll() is None and own(bridge)==[p.pid],'the labwc bridge is not running exactly once after the restart'
except BaseException:
 # Leave the session as it was: no bridge of ours still writing, its own rc.xml, one bridge running.
 # A bridge that will not stop is left as the one running, and this setup fails with it.
 stop(own(bridge))
 try:
  os.replace(kept,rc)
 finally:
  start()
 raise
kept.unlink()
print(json.dumps(dict(rcXml=str(rc),rules=RULES,bridgeBefore=old[0],bridgeAfter=p.pid,heldAfterBridgeWrite=True)))
NIGHTLY_LABWC
'''


def prepare_labwc_rules(run, out, rules):
    """Install the profile's labwc window rules in this disposable guest's Budgie session."""
    import inspect
    lab.verify_owned_guest(run)
    merge_labwc_rules('<labwc_config/>', rules)  # refuse a bad rule before the guest's bridge is touched
    script = (LABWC_RULES.replace('MERGE', inspect.getsource(merge_labwc_rules))
              .replace('RULES_JSON', repr(json.dumps(rules))))
    report = json.loads(lab.guest_session(run, script, timeout=90))
    lab.write_json(Path(out)/'labwc-rules.json', report)
    return report


# put.gd's machine-wide switch for the anonymous version count. New goldens have it from their
# bootstrap; older ones get it here through whatever root path the guest has: a broad sudo, or the
# apt goldens' Pre-Invoke hook. Every lab launcher also starts put.gd with PUTGD_VERSION_COUNT=0 and
# seeds versionCount false, so a guest without a root path is still kept out of the public count.
VERSION_COUNT_OFF = r"""set -u
f=/etc/putgd/version-count-off
[ -e "$f" ] && { echo present; exit 0; }
if sudo -n install -d -m 0755 /etc/putgd 2>/dev/null && sudo -n install -m 0644 /dev/null "$f" 2>/dev/null; then echo sudo; exit 0; fi
if command -v apt-get >/dev/null 2>&1; then
 # tmpfs-ok: runs in the guest and holds one hook file
 hook=$(mktemp) || exit 0
 printf 'install -d -m 0755 /etc/putgd && install -m 0644 /dev/null %s\n' "$f" > "$hook"
 LC_ALL=C sudo -n /usr/bin/apt-get -o Debug::NoLocking=1 -o Dir::Etc::sourcelist=/dev/null \
  -o Dir::Etc::sourceparts=- -o APT::Get::List-Cleanup=0 -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache= \
  -o "APT::Update::Pre-Invoke::=sh $hook" update >/dev/null 2>&1 < /dev/null || true
 rm -f -- "$hook"
 [ -e "$f" ] && { echo apt-hook; exit 0; }
fi
echo absent
"""


def switch_off_version_count(run, out):
    """Puts /etc/putgd/version-count-off in the guest when a root path allows; records how."""
    how = lab.ssh(run, VERSION_COUNT_OFF, timeout=120).strip().splitlines()[-1:] or ['absent']
    lab.write_json(Path(out)/'version-count-switch.json',
                   dict(file='/etc/putgd/version-count-off', how=how[0],
                        launchers='PUTGD_VERSION_COUNT=0 and versionCount false on every lab launch'))
    return how[0]


def prepare_apt(run, out):
    """The lab's own tools; a desktop package among what they bring stops the run."""
    if lab.state(run)['profile'] in fresh_guest.LISTS:
        return prepare_new_ubuntu(run, out)
    plan = lab.ssh(run, 'sudo -n apt-get -s install --no-install-recommends '+DEB_TOOLS, timeout=120)
    for line in plan.splitlines():
        if line.startswith('Inst ') and DEB_DESKTOP.search(line):
            raise RuntimeError('desktop-package transaction refused')
    (out/'probe-install.txt').write_text(lab.ssh(run, 'sudo -n apt-get install -y --no-install-recommends '+DEB_TOOLS, timeout=300))


def prepare_new_ubuntu(run, out):
    """prepare_apt for the guest whose tools the clean-up has taken off: most of them are fetched again."""
    def stop(why):
        raise RuntimeError("the lab's own tools could not be installed: "+why)

    def apt(script, log, seconds, why):
        said = fresh_guest.told(run, out/log, script, seconds)
        if not said.endswith('exit 0\n'):
            stop(why+'; '+log+' has its words')
        return said

    install = 'install --no-install-recommends '+UBUNTU_TOOLS
    try:
        fresh_guest.before_tools(run, out)
        # Only installing a deb reads the package lists again. Beside an AppImage they are as old as the image and
        # may name files that the servers no longer have.
        apt(REFRESH, 'probe-refresh.txt', 600, 'apt could not read the package lists')
        plan = apt(fresh_guest.APT % ('-s '+install), 'probe-plan.txt', 240, 'apt has no plan for them')
        found = fresh_guest.steps(plan)
        if gone := sorted(found['Remv'] | found['Purg']):
            stop('apt would remove '+', '.join(gone[:8]))
        if any(DEB_DESKTOP.search(line) for line in plan.splitlines() if line.startswith('Inst ')):
            raise RuntimeError('desktop-package transaction refused')
        apt(fresh_guest.APT % ('-y '+install), 'probe-install.txt', 900, 'apt refused')
        fresh_guest.added(run, out)
    except (lab.LabError, subprocess.TimeoutExpired):
        stop('the connection broke or a step took too long')


def write_profiles(row, browser, profiles):
    """The desktop profiles for this row, with what only its guest and its package have."""
    from tools.lab.surface_driver.profiles import load_profile
    shutil.copytree(Path(__file__).parent/'surface_driver/profiles', profiles)
    fragment = profiles/(row['desktop']+'.d/zz-nightly.json')
    fragment.parent.mkdir(parents=True, exist_ok=True)
    value = {'browser':dict(command=browser['command'], profile_root='/dev/shm/nd-firefox')}
    if row['desktop'] == 'aurora-kde-wayland':
        kde = load_profile('kubuntu-kde-wayland')
        value.update(focus=kde['focus'], compositor=kde['compositor'], shell_health=kde['shell_health'])
    if row['desktop'] == 'fedora-gnome-wayland':
        gnome = load_profile('ubuntu-gnome-wayland')
        # Fedora does not grant focus to every CLI-opened private window.
        # Request the witness's explicit dock-like activation before each
        # guarded gesture; the compositor hit-test/focus check still applies.
        value.update(focus=dict(gnome['focus'], raise_before_input=True), compositor=gnome['compositor'])
    if row['package'] == 'appimage' and load_profile(row['desktop']).get('file_manager', {}).get('process') == 'nautilus':
        # The packages bring Nautilus an extension. The AppImage has a script, one menu further down.
        value['file_manager'] = {'submenu': 'Scripts'}
    fragment.write_text(json.dumps(value, indent=2))
    return profiles


def prepare(run, row, out):
    lab.verify_owned_guest(run)
    switch_off_version_count(run, out)
    # AppImages also run on Debian-derived guests. Their probe dependencies
    # still come from apt; selecting the probes never changes the app artifact.
    guest = lab.state(run)['profile']
    package = 'pacman' if guest == 'omarchy-hyprland' else row.get('probePackageManager', row['package'])
    if guest == 'nixos-hyprland':
        # The image includes the probes but no XDG user directory generator.
        # RAM still requires an empty, non-symlink Downloads before moving it.
        lab.ssh(run, 'mkdir -p -m 0700 "$HOME/Downloads"')
    elif package == 'pacman':
        prepare_pacman(run, out)
    elif package == 'deb':
        prepare_apt(run, out)
    elif package in ('rpm', 'installed'):
        # The package's own transaction already brought the distro probes.
        pass  # Individual probe diagnostics are recorded below.
    else:
        # Reuse Phase A's Atomic overlay layering; the immutable source stays
        # read-only. rpm-ostree install layers tools onto the pinned base.
        components = 'kwin plasma-workspace qt6-qtbase qt6-qtwayland xdg-desktop-portal xdg-desktop-portal-kde'
        before = lab.ssh(run, 'rpm -q '+components).strip()
        preparation = lab.guest_session(run, ATOMIC_TOOLS, timeout=1200)
        (out/'atomic-overlay.txt').write_text(preparation)
        if lab.ssh(run, 'rpm -q '+components).strip() != before:
            raise RuntimeError('Atomic overlay changed a desktop component; no acceptance run allowed')
    # Record individual missing probe names, never Python tracebacks or inputs.
    probes = lab.guest_session(run, '''python3 - <<'PROBES'
import importlib,json,shutil
modules={}
for name in ('pyatspi','dbus','PyQt6.QtGui'):
 try:importlib.import_module(name);modules[name]=True
 except Exception:modules[name]=False
print(json.dumps(dict(modules=modules,tools={name:bool(shutil.which(name)) for name in TOOLS})))
PROBES
'''.replace('TOOLS', repr(WAYLAND_TOOLS.get(guest, X11_TOOLS))))
    (out/'guest-probes.json').write_text(probes)
    missing = [name for group in json.loads(probes).values() for name,present in group.items() if not present]
    if missing:
        raise RuntimeError('guest probe dependencies unavailable: '+', '.join(missing))
    if 'gnome' in row['desktop']:
        if row['package'] == 'appimage':
            # The image does not install a host Shell extension. Set up its
            # exact packaged extension in this disposable account before the
            # existing witness reboot, as required by GNOME AppImage setup.
            extension = '''session_data=$(tr '\\0' '\\n' < /proc/$pid/environ | sed -n 's/^XDG_DATA_HOME=//p')
export PUTGD_LAB_SHELL_DATA="${session_data:-$HOME/.local/share}"
python3 - <<'NIGHTLY_IMAGE_EXTENSION'
import hashlib,json,os,shutil
from pathlib import Path
source=Path.home()/'putgd-lab/appimage/squashfs-root/usr/share/gnome-shell/extensions/putgd@put.gd'
metadata=json.loads((source/'metadata.json').read_text())
assert metadata['uuid']=='putgd@put.gd'
target=Path(os.environ['PUTGD_LAB_SHELL_DATA'])/'gnome-shell/extensions/putgd@put.gd'
shutil.copytree(source,target,dirs_exist_ok=True)
files={p.relative_to(source).as_posix():hashlib.file_digest(p.open('rb'),'sha256').hexdigest() for p in source.rglob('*') if p.is_file()}
assert all(hashlib.file_digest((target/name).open('rb'),'sha256').hexdigest()==digest for name,digest in files.items())
print(json.dumps(dict(metadata=metadata,files=files,scope='exact AppImage extension installed into owned disposable GNOME account')))
NIGHTLY_IMAGE_EXTENSION
'''
            (out/'appimage-gnome-extension.json').write_text(lab.guest_session(run, extension))
        from tools.lab.surface_driver.compositor.stage_gnome_witness import stage
        from tools.lab.guest_reboot import reboot
        if row['desktop'] == 'fedora-gnome-wayland' and package != 'installed':
            # The Shell loads a newly installed extension only when it starts: the reboot below.
            install_tray_host(run, out)
        (out/'witness.txt').write_text(stage(run, Path(__file__).parent/'surface_driver/compositor/gnome-witness'))
        (out/'reboot.json').write_text(json.dumps(reboot(run), indent=2))
        prepare_gnome_desktop(run, out)
        if row['desktop'] == 'fedora-gnome-wayland':
            # The resident starts only after this: its tray must find a registered host.
            try:
                report = lab.guest_session(run, 'export XDG_CONFIG_HOME="$HOME/.config"\n'+TRAY_HOST_READY, timeout=60)
            except lab.LabError as error:
                raise RuntimeError('could not verify that the Fedora AppIndicator extension registered a tray host '
                                   'after the reboot') from error
            (out/'tray-host-ready.json').write_text(report)
    elif 'kde' in row['desktop']:
        from tools.lab.surface_driver.compositor.stage_plasma_accessibility import stage
        (out/'accessibility.txt').write_text(stage(run))
    (out/'nag-suppression.json').write_text(lab.guest_session(run, QUIET, timeout=60))
    from tools.lab.surface_driver.profiles import load_profile
    rules = load_profile(row['desktop']).get('compositor', {}).get('window_rules')
    if rules:
        prepare_labwc_rules(run, out, rules)
    if guest == 'omarchy-hyprland':
        (out/'omarchy-state.json').write_text(lab.guest_session(run, QUIET_OMARCHY, timeout=60))
        prepare_omarchy_clipboard(run, out)
    (out/'ram-placement.json').write_text(lab.guest_session(run, RAM))
    from tools.lab.stage_firefox import stage
    if guest == 'nixos-hyprland':
        # Use the distro Firefox. Mozilla's tarball would itself need FHS libraries.
        browser = dict(command=['/run/current-system/sw/bin/firefox'],
                       version=lab.ssh(run, 'firefox --version').strip())
    else:
        browser = json.loads(stage(run))
    (out/'firefox.json').write_text(json.dumps(browser, indent=2))
    profiles = write_profiles(row, browser, out/'profiles')
    lab.guest_preflight(run, stage='nightly-ready')
    return profiles
