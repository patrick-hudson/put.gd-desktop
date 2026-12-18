# nixos66: NixOS builder configuration

Source of the NixOS 26.11 builder `nixos66` (`192.168.68.66`) and of the USB
installer that set it up. Operating notes are in
[remote builders](../../../docs/lab/remote-builders.md).

put.gd does not support NixOS yet; support is tracked in #2746. Until it lands, this host
and its NixOS guests are for builds and VMs only, never a put.gd test target.

| Path | What it is |
| --- | --- |
| `target/` | The installed system. It is `/etc/nixos` on the host: `flake.nix`, `configuration.nix`, `hyprland.lua`, the builder public key. The installer adds `hardware-configuration.nix` and `boot.nix`. |
| `target/hyprland.lua` | Hyprland's generated config plus the lab block at the end. The system installs it as `/etc/lab/hyprland.lua`, and `~/.config/hypr/hyprland.lua` links to it. |
| `target/vms/` | NixOS lab guests, one per desktop (`/etc/nixos/vms` on the host). |
| `flake.nix`, `iso.nix` | The unattended installer ISO. |
| `build.sh`, `image.sh` | Build scripts for a throwaway `docker.io/nixos/nix` podman container. |

## Changing the host

Edit `target/` here, copy the changed files to `/etc/nixos`, and run
`sudo nixos-rebuild switch --flake /etc/nixos` on the host. Keep both copies the
same. The host's `hardware-configuration.nix` and `boot.nix` exist only there.

## Desktops and the wall

Hyprland is the autologin session; Plasma 6 is the second one in SDDM. The wall
tile on port 5966 shows whichever runs: `wall-vnc.service` (wayvnc) serves
Hyprland, `app-org.tigervnc.w0vncserver.service` serves Plasma. Each skips
itself in the other session. The Plasma server is pre-authorised for KDE's
RemoteDesktop portal, so no Allow dialog appears.

Hyprland has no desktop icons. It shows a wallpaper and a Waybar panel with
Apps (wofi), workspaces, the tray, the clock and a power menu. Super+R also
opens wofi and Super+Q opens kitty.

To log in again, run `sudo systemctl restart display-manager`. Stopping the
display manager also stops the user's graphical session units and the portal.
Plasma runs as systemd user units, and SSH logins keep the user manager alive,
so a stale Plasma would otherwise survive into the next login. To try Plasma
without changing the default, edit `defaultSession` in `/etc/nixos`, run
`sudo nixos-rebuild test --flake /etc/nixos`, restore the file, and restart the
display manager. `nixos-rebuild switch` or a reboot goes back to Hyprland.

## Lab guests

The guests use the standard remote guest login (`lab` / `putgd-lab`) with
autologin, passwordless sudo and sshd. Desktops: gnome, plasma, hyprland,
cinnamon, budgie, xfce.

```sh
nix build /etc/nixos/vms#vm-plasma -o ~/vms/plasma      # VM that shares the host's /nix/store
QEMU_OPTS="-display none -vnc 127.0.0.1:47" ~/vms/plasma/bin/run-nixos-plasma-vm
nix build /etc/nixos/vms#image-gnome -o ~/vms/gnome-img # standalone UEFI qcow2
```

Register a guest's display on the wall like any remote guest
([remote VM displays](../../../docs/lab/remote-vm-displays.md)).

## The installer

The ISO starts sshd with a pinned host key and the builder key, then installs
onto the machine's only internal disk of 60 GB or more. It waits 60 seconds
first; `sudo systemctl stop putgd-autoinstall` on the console cancels. It
installs nothing when it finds no such disk, finds more than one, or finds a
disk labelled `PUTGD_ROOT` (a finished install). After the install it reboots.

The host key is not in git. To rebuild the ISO for nixos66, put its key pair in
`secrets/ssh_host_ed25519_key{,.pub}`, then run `build.sh` in the container
from this directory:

```sh
podman run --rm -v $PWD:/src:Z -v $PWD/out:/out:Z -v $PWD/build.sh:/build.sh:Z \
  docker.io/nixos/nix:latest sh /build.sh
```

For a new machine, generate a new key and pin it first. Run `image.sh <desktop>`
the same way, with `--device /dev/kvm`, to build a guest image.
