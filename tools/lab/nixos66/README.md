# NixOS modules and the nightly image fixture

The [product flake](../../../flake.nix) exports [AppImage support](../../../packaging/nix/appimage.nix),
[appimage-run](../../../packaging/nix/appimage-run.nix) and
[Hyprland autostart](../../../packaging/nix/autostart.nix) from `packaging/nix/`.

The [cache contract](https://github.com/putgd/test-harness/blob/0bca5ee1c91e9a963f0a5b3db7d9f3ee2584120b/tests/desktop/test_nightly_nix.py) reads
[`nightly-image.nix`](nightly-image.nix) to check that the image and the product
flake trust the same cache. Keep the image definition with its
[guest settings](target/vms/guest.nix) and [Hyprland module](target/vms/desktops/hyprland.nix)
until the harness and the historical checks no longer need them. The image uses the
[root lockfile](../../../flake.lock) and the product modules above.

Use the [lab guide](https://github.com/putgd/lab/blob/main/docs/bug-checks.md)
and [NixOS acceptance criteria](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md#nixos-on-wayland)
for current checks in disposable containers.
