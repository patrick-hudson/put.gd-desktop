"""What a NixOS guest gets from this machine's Nix store: the lab's own programs, and the systems it can start: its image's,
with nix-ld or appimage-run for AppImages, or neither."""
import shutil
import subprocess

from tools.lab import lab
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.suite import BASE, ROOT


def lend_tools(run):
    """Put the programs of nixos_tools.nix on the PATH of this running guest, before its system's. That stays the image's own.

    Only the store paths that the guest lacks are sent. A folder shared with it would keep QEMU from saving its state."""
    if not shutil.which('nix'):
        raise CouldntRun("this builder has no Nix to build the lab's programs with")
    # The link keeps them when somebody clears the store of what nothing uses.
    built = subprocess.run(['nix', 'build', '--impure', '--file', str(ROOT / 'tools/lab/map_suite/nixos_tools.nix'), '--out-link',
                            str(BASE / 'nixos-tools'), '--print-out-paths'], capture_output=True, text=True, timeout=900, check=False)
    if built.returncode:
        raise CouldntRun("the lab's programs for NixOS could not be built")
    tools = built.stdout.strip()
    needed = subprocess.check_output(['nix-store', '-qR', tools], text=True, timeout=60)
    missing = lab.ssh(run, "nix-store --check-validity --print-invalid $(cat <<'PATHS'\n%sPATHS\n)\n" % needed, timeout=120).split()
    if missing:
        with subprocess.Popen(['nix-store', '--export', *missing], stdout=subprocess.PIPE) as archive:
            subprocess.run([*map(str, lab.ssh_args(run)), 'sudo -n nix-store --import > /dev/null'], stdin=archive.stdout,
                           capture_output=True, check=True, timeout=600)
        if archive.returncode:
            raise CouldntRun("the lab's programs could not be read from this machine's Nix store")
    # `nix-env -i` would build a profile, and this image builds nothing.
    lab.ssh(run, 'sudo -n nix-env -p /nix/var/nix/profiles/default --set ' + tools, timeout=120)
    return len(missing)


def other_system(g, appimage):
    """Give the guest its image's system with this way to run AppImages and the run's own login key, for its next start,
    as `nixos-rebuild boot` does."""
    public = ' '.join((g.out / 'login.pub').read_text().split()[:2])
    image = ROOT / 'tools/lab/nixos66/nightly-image.nix'
    expression = '(import %s { bootstrapPublicKey = "%s"; appimage = "%s"; }).passthru.config.system.build.toplevel' % (
        image, public, appimage)
    if not shutil.which('nix'):
        raise CouldntRun("this builder has no Nix to build the guest's system with")
    built = subprocess.run(['nix', 'build', '--impure', '--no-link', '--print-out-paths', '--expr', expression], capture_output=True, text=True,
                           timeout=600, check=False)
    if built.returncode:
        raise CouldntRun('the system with %s could not be built' % appimage)
    system = built.stdout.strip()
    needed = subprocess.check_output(['nix-store', '-qR', system], text=True, timeout=60)
    missing = g.ssh("nix-store --check-validity --print-invalid $(cat <<'PATHS'\n%sPATHS\n)" % needed, 120).split()
    archive = g.run / 'system.nar'
    try:
        with archive.open('wb') as stream:
            subprocess.run(['nix-store', '--export', *missing], stdout=stream, check=True, timeout=300)
        g.put(archive)
    finally:
        archive.unlink(missing_ok=True)
    g.root('nix-store --import < %s/map-check/system.nar > /dev/null && rm %s/map-check/system.nar && nix-env -p /nix/var/nix/profiles/system --set %s '
           '&& %s/bin/switch-to-configuration boot' % (g.home, g.home, system, system), 600)
    return system


def system_now(g):
    return g.ssh('readlink -f /run/current-system').strip()
