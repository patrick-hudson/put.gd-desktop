"""The systems a NixOS guest can start: its image's, with nix-ld or appimage-run for AppImages, or neither."""
import shutil
import subprocess

from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.suite import ROOT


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
