set -eu
export NIX_CONFIG="experimental-features = nix-command flakes
sandbox = false
max-jobs = 4
cores = 3"
cd /src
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
