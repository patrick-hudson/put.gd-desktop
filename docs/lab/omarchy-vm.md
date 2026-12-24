# Omarchy (Hyprland) VM golden

Omarchy is an Arch Linux and Hyprland setup from omarchy.org
([basecamp/omarchy](https://github.com/basecamp/omarchy)). Its guest is the lab target for
Hyprland and for Arch packages, tracked in
[#1275](https://github.com/putgd/put.gd-desktop/issues/1275). It has an acceptance
row in the [matrix](../testing/acceptance-matrix.md#hyprland-omarchy-vm-row) that is not a
release gate. The nightly desktop check runs it as a row on m74 with the AppImage (Patrick,
2026-11-19). No nightly row installs
the Arch package on an Omarchy package set; the Arch CI job installs it on current Arch,
where OpenSSL always matches. That is why [#1525](https://github.com/putgd/put.gd-desktop/issues/1525)
(a package that pacman accepted on Omarchy and that then could not load `libcrypto.so.4`)
went unseen for five nightlies.

## OpenSSL and the Arch package

Omarchy's core and extra repositories come from its own pinned Arch mirror, which lags
Arch. Arch moved to OpenSSL 4 on 2026-10-24; through 2026-11-22 the `omarchy-hyprland-20261108`
golden (Omarchy `4.5.0-3`) still carried `openssl 3.6.5-1` and `libcrypto.so.3`
([#1909](https://github.com/putgd/put.gd-desktop/issues/1909),
[#1525](https://github.com/putgd/put.gd-desktop/issues/1525)). On 2026-12-06,
upgrading a disposable overlay via `omarchy update -y` brought Omarchy `4.6.0-1` and
`openssl 4.1.1-1` (`libcrypto.so.4`), which is now baked into `omarchy-hyprland-20261206`.
To check future mirror updates without modifying a golden, run `omarchy update -y` in a
disposable overlay you will retire. The updater starts with `sudo true`, and the golden allows
only `pacman` without a password, so first add a rule in the overlay (the lab password goes
on stdin; see `sudo -n` under [Guest traps](#guest-traps)):

```sh
sudo -S -p '' sh -c 'echo "lab ALL=(ALL) NOPASSWD: ALL" > /etc/sudoers.d/99-update && chmod 440 /etc/sudoers.d/99-update'
```

Then run the update with the session environment (see the SSH trap under Guest traps). It
refuses to run without the session's `OMARCHY_PATH`. Run it with `ssh -tt`, because it logs
through `script`:

```sh
p=$(pgrep -u lab -x quickshell | head -1)
for v in OMARCHY_PATH PATH WAYLAND_DISPLAY HYPRLAND_INSTANCE_SIGNATURE XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS; do
  export "$(tr '\0' '\n' < /proc/$p/environ | grep "^$v=")"
done
omarchy update -y
```

The parent `omarchy-hyprland-20261108` golden was built end to end on a temporary EC2 instance
on 2026-11-08 (UTC), uploaded to S3 from there, and downloaded to the builders. The current
`omarchy-hyprland-20261206` golden was provisioned on `f44` on 2026-12-06 from a disposable
overlay of `omarchy-hyprland-20261108`, upgraded via `omarchy update -y`, pre-populated with
all nightly probe tools (`PACMAN_TOOLS` and `WAYLAND_TOOLS`, without `putgd`), compacted, and
sealed as a standalone qcow2 while keeping `omarchy-hyprland-20261108` immutable.

## Golden

| Item | Value |
| --- | --- |
| Name | `omarchy-hyprland-20261206` (parent: immutable `omarchy-hyprland-20261108`, SHA-256 `bd74b7832c4a43f15a06f5a5b448e670a77d33ae75516b5bc5856773b69f3256`, built from Omarchy 4.5.0 ISO `5d6288bc57f96f6231719830457582c846a2291985201c36a9a7d1216978b00f`) |
| Guest | Omarchy `4.6.0-1`, `omarchy-settings 4.6.0-1`, kernel `1:7.3.6-11` (`7.3.6-11-omarchy`), Hyprland `0.57.2-12` (Lua configuration), xdg-desktop-portal `1.22.1-2`, xdg-desktop-portal-hyprland `1.5.0-2`, xdg-desktop-portal-gtk `1.15.3-2`, qt6-base `6.12.1-1`, qt6-wayland `6.12.1-1`, layer-shell-qt `6.8.3-2`, greetd `0.10.3-2.1`, Limine `12.11.3-1`, gstreamer `1.28.9-3`, gst-plugins-base-libs `1.28.9-3`, gst-plugins-bad-libs `1.28.9-3`, pipewire `1:1.6.12-1`, mesa `1:26.3.1-3`, openssl `4.1.1-1`, folio `0.8.4-1` (replaces nautilus in Omarchy 4.6), chromium `158.0.8127.107-3`, gnome-keyring `1:51.1-1`; btrfs on LUKS2 |
| Baked probe tools | All `PACMAN_TOOLS` and `WAYLAND_TOOLS` pre-installed so `prepare_pacman()` moves zero packages: `python-atspi 2.58.2-1`, `python-pyqt6 6.12.1-2` (`python-pyqt6-sip 13.13.1-1`), `python-pillow 13.0.0-1`, `gst-plugin-gtk 1.28.9-3`, `gst-plugins-base 1.28.9-3` (`cdparanoia 10.2-10`), `qtkeychain-qt6 0.18.0-1`, `tesseract 5.5.5-1`, `tesseract-data-eng 2:4.1.0-5`, `wl-clipboard 1:2.3.0-1`, `grim 1.5.0-2`. `putgd` is **not** installed. |
| Packages | `[omarchy]` from `https://pkgs.omarchy.org/stable/$arch`; core, extra and multilib from Omarchy's pinned Arch mirror `https://stable-mirror.omarchy.org/$repo/os/$arch`. |
| Session | `greetd` autologin as `lab` (`Service=omarchy-login`, `/etc/greetd/config.toml` `[initial_session]` running `/usr/share/omarchy/default/splash/login-session`, Hyprland through uwsm), `Type=wayland`, `seat0`. `XDG_CURRENT_DESKTOP=Hyprland`, `WAYLAND_DISPLAY=wayland-1`, `QT_QPA_PLATFORM=wayland;xcb`. Omarchy's desktop shell is one quickshell process (bar, dock, tray, notifications, lock and idle). |
| Login | [Standard remote guest login](remote-golden-images.md#standard-remote-guest-login). The disk passphrase is the same password (LUKS keyslot 0). |
| Unattended unlock | LUKS keyslot 1 holds a 64-byte `/crypto_keyfile.bin` (pbkdf2, 1,000 iterations). `/etc/mkinitcpio.conf.d/zz-putgd-lab-luks-keyfile.conf` adds it to the initramfs (`FILES+=(/crypto_keyfile.bin)`), and Omarchy's busybox `encrypt` hook uses it without a prompt. The updated `7.3.6-11-omarchy` UKI (`/boot/EFI/Linux/omarchy_linux-omarchy.efi`) embeds it via that drop-in. The key sits in the unified kernel image on the unencrypted ESP: this disk is not encrypted in any useful sense, which is fine for a lab guest only. |
| Firmware | UEFI without Secure Boot. Overlays boot from a fresh OVMF variables copy, as `lab.py` makes one, through the installer's fallback `EFI/BOOT/BOOTX64.EFI` (Limine), then the UKI. |
| Lab settings | Omarchy's Stay Awake on (`~/.local/state/omarchy/indicators/stay-awake`: no idle lock or screensaver); first-run and Omarchy 4.6 Chrome-offer sticky notifications dismissed (`live.json` empty); `/etc/sudoers.d/90-putgd-lab-pacman` lets `lab` run only `/usr/bin/pacman` without a password, as the apt and dnf rules on other goldens do; sshd enabled and ufw allowing SSH; hostname `omarchy-lab`; America/Chicago. |
| SSH | Host key `SHA256:QXkymaRZDqZC2DYzEmSJbqiZ1HNfVfRI41Lh/vokXSs`; the golden's `known_hosts` pins `[127.0.0.1]:22440` to `:22443`. Authorized key: only the bootstrap key `putgd-lab-omarchy` (`SHA256:iujcLZEruB3NquogHdTqR4ot4OVpcc+coKpR4z6nqKg`), kept on the workstation and at `~/work/put.gd/work/lab-bootstrap-omarchy/identity` on `f44`, `d69` and `m74`. |
| Display | Hyprland renders in software with plain `-device virtio-vga` (no virgl and no host GPU), as Omarchy's own CI runs it. It boots at 1280x800; `lab.py layout` sets other sizes. The desktop shows on the wall like any other VM. |
| Image | Standalone qcow2, 13,763,608,576 bytes, virtual 51,539,607,552 (48 GiB), SHA-256 `3ba13d403f69b6dfa83296fe997da4135d44e9a15bc42b4b3ab1bbbf5051f202`, `qemu-img compare` identical to the provisioned overlay, `qemu-img check` clean. The encrypted root barely compresses: the `zstd --long=27` object is 13,551,892,507 bytes (SHA-256 `ca80c1c890bf59efd9dddce3c9eba0f3c5a15d1e79b1a2e4487a0244d65aeda6`). |
| Copies | `f44`, `d69`, `m74` and S3 (`GLACIER_IR`, SSE-S3, verified 2026-12-06); see [golden images](remote-golden-images.md#omarchy-hyprland-golden). |

Use the `omarchy-hyprland` profile in `tools/lab/profiles/` with this golden. It needs
the lab changes from [#1284](https://github.com/putgd/put.gd-desktop/pull/1284):
quickshell as the session process, the Stay Awake idle policy, and Hyprland outputs through
`hyprctl`.

```sh
g=~/work/put.gd/work/lab-images/omarchy-hyprland-20261206
r=~/work/put.gd/work/lab-runs/o1     # a new, short run name
python3 tools/lab/lab.py launch --profile omarchy-hyprland \
  --golden "$g/image.qcow2" --known-hosts "$g/known_hosts" \
  --bootstrap-key ~/work/put.gd/work/lab-bootstrap-omarchy/identity \
  --run "$r" --ssh-port 22440 --vnc-display 40
```

## Guest traps

- Hyprland 0.56 reads a Lua configuration. `hyprctl keyword` is refused; use
  `hyprctl eval '<lua>'` (for example `hl.monitor({ output = "Virtual-1", mode =
  "1920x1080@60", position = "0x0", scale = 1 })`). `hyprctl dispatch` takes Lua too.
- Never run a bind handle's `:remove()` in a guest you still need: a stale handle crashed
  Hyprland, which then restarted in `--safe-mode`. Don't run `hl.unbind(...)` by hand on a
  chord Omarchy uses in a guest you still need: it takes every bind written with that exact
  modifier order and key (spaces and case ignored), Omarchy's own and other submaps' included.
  `hyprctl reload` restores the configuration's binds and drops every runtime one.
- A Lua mistake in `~/.config/hypr/*.lua` makes Hyprland fall back to defaults. Regex strings
  belong in long brackets: `[[/tmp/\.mount_[^/]+/usr/bin/putgd]]`.
- Critical-urgency notifications stay in quickshell's `~/.local/state/omarchy/notifications/live.json`
  and come back after a reboot. Dismiss them with `omarchy-shell notifications dismiss
  "<summary>"` from the session environment (it needs `OMARCHY_PATH`).
- Commands from SSH need the session environment: take `WAYLAND_DISPLAY`,
  `HYPRLAND_INSTANCE_SIGNATURE` and `OMARCHY_PATH` from quickshell's `/proc/<pid>/environ`.
  Keep `WAYLAND_DISPLAY` as quickshell has it (`wayland-1`). `omarchy-shell` names the shell's
  IPC socket after it, so an absolute path finds no socket and reports "omarchy-shell is not
  running".
- quickshell's `omarchy.clipboard` plugin records every copy on disk, through `wl-paste --watch`
  running its `capture.sh`, in `~/.local/state/omarchy/clipboard-history.json` and
  `clipboard-images/`. `omarchy-plugin-disable omarchy.clipboard` adds it to `disabledPlugins` in
  `~/.config/omarchy/shell.json` and stops the watchers. The nightly guest does this for its
  live cells.
- The golden's default keyring is gnome-keyring's "Default keyring". Omarchy makes it without a
  password, as a plain text file. After a start it says that it is locked until a program first
  uses it; then it opens by itself and nothing asks for a password. Don't unlock it with a
  password: gnome-keyring accepts any, and the next save puts that password on the file, so later
  logins do ask. The credential bridge's `lab_keyring.py` makes a blank `putgd lab` collection the
  default in the overlay, as on the other goldens.
- `sudo -n` works only for `pacman`. Anything else needs `sudo -S` with the lab password on
  stdin. `pacman -Sy` then `-S` in an overlay is a partial upgrade against a moving mirror;
  keep it to overlays you will retire.
- With `ecosystem:enforce_permissions` on, Hyprland asks through `hyprland-dialog`, which
  crashes under software rendering (`DRM_IOCTL_MODE_CREATE_DUMB` permission denied), so the
  asking client hangs. Use explicit `hl.permission` rules in the VM.
- `lab.py run` scenarios need `putgd-desktop-fixture`, which only lab DEB builds ship.
- Omarchy keeps its browser default in `~/.config/hyprland-mimeapps.list`, read before
  `mimeapps.list`. The lab's browser helper changes the HTTP and HTTPS handlers in both for
  the run and restores both files afterwards.
- quickshell exports no tray items and no notification text to AT-SPI. The nightly reads its
  banners from the screen. Its Tray menu cell pins put.gd's tray item, finds the icon by its
  pixels and scrolls the menu card
  ([how](remote-builders.md#what-the-nightly-check-runs)).
- The nightly guest checks its probe packages (`python-atspi`, `python-pyqt6`, `python-pillow`,
  `gst-plugin-gtk`, `gst-plugins-base`) and `qtkeychain-qt6`, which the lab's credential bridge
  links, via `prepare_pacman()` in `tools/lab/nightly_desktop_guest.py`. Before installing it
  refuses a plan that would change an installed package's version; after installing it compares
  the whole installed inventory and fails the row if any package changed or disappeared.
  `omarchy-hyprland-20261206` pre-installs all of these packages so `prepare_pacman()` returned
  `NIGHTLY_PACMAN_OK` with zero packages moved when provisioned and verified on 2026-12-06.
  Because `prepare_pacman()` still runs `pacman -Sy` before checking `--needed`, a future
  mirror bump to any pre-installed probe package can still cause a refusal until the golden is
  refreshed again.
- Omarchy `4.6.0-1` replaced Nautilus with `folio` (`0.8.4-1`), and both packages own
  `/usr/share/dbus-1/services/org.freedesktop.FileManager1.service`, so `nautilus` cannot be
  installed alongside `folio`. put.gd integrates with Folio through its v1 plugin interface
  (`/usr/share/folio/plugins/putgd/manifest.json` in packages and
  `$XDG_DATA_HOME/folio/plugins/putgd/` for the AppImage), and the Omarchy nightly
  `Right-click upload` cell drives Folio in List view (`Ctrl+2`).
- Omarchy `4.6.0-1` ships `openssl 4.1.1-1` (`Provides: libcrypto.so=4-64 libssl.so=4-64`),
  satisfying the Arch package's OpenSSL 4 SONAME check (`#1525`). On `omarchy-hyprland-20261206`,
  all `PKGBUILD` dependencies except `gst-plugins-good`, `gst-plugins-bad`, `gst-plugins-ugly`
  and `gst-libav` are already pre-installed (`pacman` resolves those four from Omarchy's pinned
  Arch mirror when installing the Arch package).

## How it was made

### 2026-12-06 refresh (`omarchy-hyprland-20261206`)

1. Verified `omarchy-hyprland-20261108/image.qcow2` on `f44` against its immutable SHA-256 and
   booted a disposable overlay (`om261206`) with `tools/lab/lab.py launch`.
2. Added a temporary `/etc/sudoers.d/99-update` rule and ran `omarchy update -y` in the session
   environment over `ssh -tt`, upgrading to Omarchy `4.6.0-1`, kernel `1:7.3.6-11`, Hyprland
   `0.57.2-12`, GStreamer `1.28.9-3`, OpenSSL `4.1.1-1`, `greetd 0.10.3-2.1` and `folio 0.8.4-1`
   while `limine-mkinitcpio` rebuilt the UKI with `/etc/mkinitcpio.conf.d/zz-putgd-lab-luks-keyfile.conf`.
3. Installed all nightly `PACMAN_TOOLS` (`python-atspi`, `python-pyqt6`, `python-pillow`,
   `gst-plugin-gtk`, `gst-plugins-base`, `qtkeychain-qt6`), confirmed `WAYLAND_TOOLS`
   (`tesseract`, `tesseract-data-eng`, `wl-clipboard`, `grim`) present and `putgd` absent.
4. Removed the update's pre-upgrade Snapper snapshot (`snapper delete --sync 1` and
   `limine-snapper-sync`), cleared `/var/cache/pacman/pkg/*`, removed `/etc/sudoers.d/99-update`,
   and rebooted to verify unattended LUKS unlock and `greetd` autologin.
5. Dismissed Omarchy 4.6's one-time `Switch to Google Chrome?` sticky notification, cleared
   transient launch unit `putgd-lab-visible.service`, vacuumed the journal, ran `fstrim -av`,
   and powered off cleanly.
6. Sealed the overlay to standalone `omarchy-hyprland-20261206/image.qcow2` with
   `qemu-img convert`, verified `qemu-img compare` identical and `qemu-img check` clean, set
   mode `0444`, retired `om261206` via guarded cleanup, and verified a fresh overlay (`om26v1`)
   with QMP screenshot `golden-boot-verify.png` and `prepare_pacman()` (`NIGHTLY_PACMAN_OK`,
   0 packages moved).
7. Replicated to `d69` and `m74` via a single workstation SSH pipe (zero workstation disk
   writes), verified `sha256sum -c restore-sha256sums.txt` and `qemu-img check` on each host,
   verified a fresh overlay (`om26m74`) on `m74` before retiring it, updated `d69` and `m74`
   `~/.config/putgd-nightly/config.json` (with `.before-omarchy-20261206` backups), uploaded
   the `zstd --long=27` archive and sidecars directly from `f44` to S3 (`GLACIER_IR`, SSE-S3,
   202 parts, ETag `"92bc75fa70df0bcc146f339fae8749db-202"`, per-part MD5/ETag and `head_object`
   verified) using batched presigned URLs, and removed the temporary `f44` staging file.

### 2026-11-08 initial EC2 build (`omarchy-hyprland-20261108`)

The original ISO recipe needs no AWS credentials beyond an instance role scoped to the golden's S3 prefix.

1. Launch an `m7i.2xlarge` Ubuntu 24.04 instance in us-west-2 with
   `NestedVirtualization=enabled`, a 200 GiB gp3 volume, shutdown behaviour `terminate`, a
   12-hour `shutdown -h` timer, SSH open only to the workstation's address, and an instance
   profile allowed only `s3:PutObject`/`GetObject` and multipart calls on
   `linux/omarchy-hyprland-*`. Install `qemu-system-x86`, `ovmf`, `zstd`, `mtools`,
   `dosfstools`, `jq` and the AWS CLI.
2. Download the ISO, check its `.sha256` and verify its `.sig` against the Omarchy key.
3. Write the installer's unattended configuration to a 4 MiB FAT drive labelled `CIDATA`:
   `user_configuration.json` (full disk `/dev/vda`, 2 GiB ESP, btrfs subvolumes, LUKS on the
   root partition, Limine, `linux-omarchy`, the `omarchy` and `omarchy-settings` packages),
   `user_credentials.json` (`lab` with the standard password as a `openssl passwd -6` hash and
   the same `encryption_password`), `user_encrypt_installation.txt` (`true`),
   `authorized_keys` (the bootstrap key and a temporary provisioner key), and cloud-init
   `meta-data`/`user-data`. The shapes follow `test/integration.d/base-test.sh` in
   [omacom-io/omarchy-iso](https://github.com/omacom-io/omarchy-iso).
4. Boot QEMU (q35, KVM, UEFI, `virtio-vga`, the ISO as `ide-cd` bootindex 2, the drive as
   `usb-storage`, a 48 GiB qcow2 as `virtio-blk` bootindex 1). The install finishes in about a
   minute and reboots into the LUKS prompt; type the passphrase once with QMP `send-key`.
5. Over SSH: add the keyfile and the mkinitcpio drop-in and run `limine-mkinitcpio`; add the
   pacman sudoers rule; run `omarchy-toggle-idle stay-awake`; dismiss the intro
   notifications; remove provisioning files; vacuum the journal; `fstrim -av`; remove the
   provisioner key last; power off.
6. Boot an overlay with a fresh OVMF variables copy and no ISO or drive, confirm SSH with the
   bootstrap key, `sddm-autologin`, no notifications, Stay Awake, and a clean desktop frame.
7. `qemu-img convert`, `compare` and `check`; hash; `zstd --long=27`; upload with
   `GLACIER_IR`, SSE-S3 and the `sha256`, `zst-sha256`, `virtual-size` and `source-iso-sha256`
   metadata, plus the manifest, `known_hosts` and a desktop screenshot. Download it back on
   the instance and compare both hashes and the image.
8. Pull it to each builder through a short-lived presigned URL, checking both hashes, the
   image format, backing file and virtual size, and `qemu-img check`; then make it read-only.
9. Terminate the instance and delete its role, instance profile, security group and key pair.

Private receipts are on the workstation under `work/omarchy-1275-c/` (`ec2-receipts/`,
`shots/`, `cidata/`), and each builder's restore receipt is `restore-sha256sums.txt` beside
the image.
