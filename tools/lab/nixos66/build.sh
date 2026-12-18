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
  echo "vm $de: $(nix eval --raw path:/src/target/vms#packages.x86_64-linux.vm-$de.drvPath)"
  echo "image $de: $(nix eval --raw path:/src/target/vms#packages.x86_64-linux.image-$de.drvPath)"
done
nix build --print-build-logs path:/src#iso -o /tmp/iso
cp -L /tmp/iso/iso/*.iso /out/
sha256sum /out/*.iso
