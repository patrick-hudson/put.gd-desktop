# NixOS modules used by put.gd

The [product flake](../../../flake.nix) exports [AppImage support](../../../packaging/nix/appimage.nix),
[appimage-run](../../../packaging/nix/appimage-run.nix) and
[Hyprland autostart](../../../packaging/nix/autostart.nix) from `packaging/nix/`.

The installer and host definitions here describe the retired builder. Do not
deploy them. For source review, the installer copies `appimage.nix` and
`autostart.nix` alongside `configuration.nix` in `/etc/nixos`. The copies
must match the product modules. The old `build.sh` expects a read-only mount
of `packaging/nix` at `/src/putgd-modules`. This does not apply to `image.sh`.

Use the [lab guide](https://github.com/putgd/lab/blob/main/docs/bug-checks.md)
and [NixOS acceptance criteria](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md#nixos-on-wayland)
for current checks in disposable containers.
