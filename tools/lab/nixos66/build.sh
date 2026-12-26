set -eu
export NIX_CONFIG="experimental-features = nix-command flakes
sandbox = false
max-jobs = 4
cores = 3"
cd /src
# The path flake cannot read outside /src. Supply the same modules it installs.
if [ ! -f putgd-modules/appimage.nix ] || [ ! -f putgd-modules/autostart.nix ]; then
  echo 'Also mount packaging/nix with -v "$PWD/../../../packaging/nix:/src/putgd-modules:ro,Z"' >&2
  exit 1
fi
nix flake lock path:/src
cp flake.lock target/vms/flake.lock
cp flake.lock target/flake.lock
nix eval --raw path:/src#nixosConfigurations.target-check.config.system.build.toplevel.drvPath; echo
for de in gnome plasma hyprland cinnamon budgie xfce; do
  # Separate assignments, so a failed evaluation stops the script under set -e.
  vm=$(nix eval --raw path:/src/target/vms#packages.x86_64-linux.vm-$de.drvPath)
  image=$(nix eval --raw path:/src/target/vms#packages.x86_64-linux.image-$de.drvPath)
  echo "vm $de: $vm"
  echo "image $de: $image"
done
nix build --print-build-logs path:/src#iso -o /tmp/iso
cp -L /tmp/iso/iso/*.iso /out/
sha256sum /out/*.iso
