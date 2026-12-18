set -eu
export NIX_CONFIG="experimental-features = nix-command flakes
sandbox = false
max-jobs = 2
cores = 3
system-features = kvm nixos-test benchmark big-parallel"
cp /src/flake.lock /src/target/vms/flake.lock  # the guests use the same pinned nixpkgs
nix build --print-build-logs "path:/src/target/vms#image-$1" -o /tmp/img
ls -la /tmp/img/
cp -L /tmp/img/*.qcow2 "/out/nixos-$1.qcow2"
chmod 644 "/out/nixos-$1.qcow2"
sha256sum "/out/nixos-$1.qcow2"
