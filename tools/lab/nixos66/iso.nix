# Live installer for the put.gd NixOS builder.
#
# Boots with sshd up (pinned host key, builder key for nixos and root), then
# installs NixOS unattended onto the machine's one internal disk and reboots.
# It refuses to install when it finds no single candidate disk, or when a disk
# already carries the PUTGD_ROOT label (a finished install), so a USB stick
# left in the machine never reinstalls over it.
{ config, pkgs, lib, nixpkgs, putgdModules, ... }:
let
  authorizedKey = lib.fileContents ./target/authorized_key.pub;
  target = ./target;
  lock = ./flake.lock;
  nixosInstall = config.system.build.nixos-install;
  generateConfig = config.system.build.nixos-generate-config;

  autoinstall = pkgs.writeShellApplication {
    name = "putgd-autoinstall";
    runtimeInputs = with pkgs; [
      coreutils util-linux gnugrep gawk gnused parted dosfstools e2fsprogs
      gptfdisk curl systemd kmod nix nixosInstall generateConfig
    ];
    text = ''
      log() { echo "[putgd-autoinstall] $*"; }

      if blkid -L PUTGD_ROOT >/dev/null 2>&1; then
        log "A finished put.gd install exists ($(blkid -L PUTGD_ROOT)). Not installing; sshd is up."
        exit 0
      fi

      bootsrc=$(findmnt -no SOURCE /iso 2>/dev/null || true)
      bootdisk=""
      if [ -n "$bootsrc" ]; then
        # A partition reports its disk as PKNAME; a hybrid ISO mounted from the whole disk
        # (/dev/sda) has no parent, so fall back to the device's own name.
        bootdev=$(realpath "$bootsrc")
        bootdisk=$(lsblk -dno PKNAME "$bootdev" 2>/dev/null || true)
        [ -n "$bootdisk" ] || bootdisk=$(lsblk -dno NAME "$bootdev" 2>/dev/null || true)
      fi
      log "boot medium: ''${bootsrc:-unknown} (disk ''${bootdisk:-unknown})"

      mapfile -t candidates < <(
        lsblk -dnbo NAME,TYPE,RM,SIZE,TRAN | awk -v boot="$bootdisk" '
          $2 == "disk" && $3 == "0" && $4 >= 60000000000 && $5 != "usb" &&
          $1 != boot && $1 !~ /^(zram|loop|sr|ram)/ { print $1 }'
      )
      lsblk -do NAME,SIZE,TYPE,RM,TRAN,MODEL
      if [ "''${#candidates[@]}" -ne 1 ]; then
        log "Found ''${#candidates[@]} candidate disks (''${candidates[*]:-none}); need exactly one. Not installing; sshd is up."
        exit 0
      fi
      disk="/dev/''${candidates[0]}"
      log "Target disk: $disk ($(lsblk -dno SIZE,MODEL "$disk"))"

      for i in 12 11 10 9 8 7 6 5 4 3 2 1; do
        log "ERASING $disk in $((i * 5)) s. To cancel: sudo systemctl stop putgd-autoinstall"
        sleep 5
      done

      log "waiting for network"
      for _ in $(seq 120); do
        curl -sfm 10 -o /dev/null https://cache.nixos.org/nix-cache-info && break
        sleep 5
      done
      curl -sfm 10 -o /dev/null https://cache.nixos.org/nix-cache-info || { log "no network; giving up"; exit 1; }

      umount -R /mnt 2>/dev/null || true
      wipefs -af "$disk"
      sgdisk --zap-all "$disk"
      if [ -d /sys/firmware/efi ]; then
        firmware=uefi
        parted -s "$disk" -- mklabel gpt \
          mkpart ESP fat32 1MiB 1025MiB set 1 esp on \
          mkpart root ext4 1025MiB 100%
      else
        firmware=bios
        parted -s "$disk" -- mklabel gpt \
          mkpart biosboot 1MiB 2MiB set 1 bios_grub on \
          mkpart root ext4 2MiB 100%
      fi
      udevadm settle
      mapfile -t parts < <(lsblk -lnpo NAME,TYPE "$disk" | awk '$2 == "part" { print $1 }')
      log "firmware $firmware, partitions: ''${parts[*]}"

      modprobe ext4 || true
      modprobe vfat || true
      mkfs.ext4 -F -L putgd-pending "''${parts[1]}"
      if [ "$firmware" = uefi ]; then
        mkfs.fat -F 32 -n PUTGD_BOOT "''${parts[0]}"
      fi
      udevadm settle
      mount -t ext4 "''${parts[1]}" /mnt
      if [ "$firmware" = uefi ]; then
        mkdir -p /mnt/boot
        mount -t vfat -o umask=0077 "''${parts[0]}" /mnt/boot
      fi

      nixos-generate-config --root /mnt
      rm -f /mnt/etc/nixos/configuration.nix
      install -m 0644 ${target}/flake.nix ${target}/configuration.nix ${target}/hyprland.lua ${target}/authorized_key.pub /mnt/etc/nixos/
      install -m 0644 ${putgdModules}/appimage.nix ${putgdModules}/autostart.nix /mnt/etc/nixos/
      install -m 0644 ${lock} /mnt/etc/nixos/flake.lock
      cp -r --no-preserve=mode ${target}/vms /mnt/etc/nixos/vms
      install -m 0644 ${lock} /mnt/etc/nixos/vms/flake.lock

      if [ "$firmware" = uefi ]; then
        cat > /mnt/etc/nixos/boot.nix <<'NIX'
      {
        boot.loader.systemd-boot.enable = true;
        boot.loader.systemd-boot.configurationLimit = 10;
        boot.loader.efi.canTouchEfiVariables = true;
      }
      NIX
      else
        byid=$(find -L /dev/disk/by-id -samefile "$disk" 2>/dev/null | grep -v -- '-part' | grep -v wwn | head -n1 || true)
        cat > /mnt/etc/nixos/boot.nix <<NIX
      {
        boot.loader.grub.enable = true;
        boot.loader.grub.device = "''${byid:-$disk}";
      }
      NIX
      fi

      install -d -m 0755 /mnt/etc/ssh
      install -m 0600 /iso/putgd/ssh_host_ed25519_key /mnt/etc/ssh/ssh_host_ed25519_key
      install -m 0644 /iso/putgd/ssh_host_ed25519_key.pub /mnt/etc/ssh/ssh_host_ed25519_key.pub

      log "running nixos-install"
      nixos-install --flake /mnt/etc/nixos#nixos66 --no-root-passwd --no-channel-copy

      install -d -m 0755 /mnt/var/log
      journalctl -b -u putgd-autoinstall > /mnt/var/log/putgd-autoinstall.log || true
      sync
      umount -R /mnt
      e2label "''${parts[1]}" PUTGD_ROOT
      log "Install finished. Rebooting in 15 s; you can remove the USB stick."
      sleep 15
      systemctl reboot
    '';
  };
in
{
  nix.settings.experimental-features = [ "nix-command" "flakes" ];
  # The install's flake.lock pins this same nixpkgs; keep its source on the ISO
  # so nixos-install does not need to download it.
  system.extraDependencies = [ nixpkgs.outPath ];

  isoImage.squashfsCompression = "zstd -Xcompression-level 6";
  isoImage.contents = [
    { source = ./secrets/ssh_host_ed25519_key; target = "/putgd/ssh_host_ed25519_key"; }
    { source = ./secrets/ssh_host_ed25519_key.pub; target = "/putgd/ssh_host_ed25519_key.pub"; }
  ];

  networking.hostName = "putgd-nixos-installer";
  services.avahi = {
    enable = true;
    nssmdns4 = true;
    openFirewall = true;
    settings.publish = { disable-publishing = false; publish-addresses = true; };
  };

  services.openssh = {
    enable = true;
    hostKeys = [ { path = "/etc/ssh/ssh_host_ed25519_key"; type = "ed25519"; } ];
    settings.PasswordAuthentication = lib.mkForce false;
    settings.KbdInteractiveAuthentication = lib.mkForce false;
    settings.PermitRootLogin = lib.mkForce "prohibit-password";
  };
  systemd.services.sshd.wantedBy = lib.mkForce [ "multi-user.target" ];
  users.users.nixos.openssh.authorizedKeys.keys = [ authorizedKey ];
  users.users.root.openssh.authorizedKeys.keys = [ authorizedKey ];

  systemd.services.putgd-hostkey = {
    description = "Install the pinned put.gd builder SSH host key";
    wantedBy = [ "multi-user.target" ];
    before = [ "sshd.service" "sshd-keygen.service" ];
    requiredBy = [ "sshd.service" ];
    serviceConfig.Type = "oneshot";
    serviceConfig.RemainAfterExit = true;
    script = ''
      install -d -m 0755 /etc/ssh
      install -m 0600 /iso/putgd/ssh_host_ed25519_key /etc/ssh/ssh_host_ed25519_key
      install -m 0644 /iso/putgd/ssh_host_ed25519_key.pub /etc/ssh/ssh_host_ed25519_key.pub
    '';
  };

  systemd.services.putgd-autoinstall = {
    description = "Unattended put.gd NixOS builder install";
    wantedBy = [ "multi-user.target" ];
    after = [ "network-online.target" "sshd.service" "local-fs.target" ];
    wants = [ "network-online.target" ];
    path = [ autoinstall ];
    serviceConfig = {
      Type = "oneshot";
      ExecStart = lib.getExe autoinstall;
      StandardOutput = "journal+console";
      StandardError = "journal+console";
    };
  };

  services.getty.helpLine = lib.mkForce ''

    put.gd NixOS builder installer. IPv4: \4
    It erases the internal disk and installs NixOS on its own.
    Progress: journalctl -fu putgd-autoinstall
    Cancel:   sudo systemctl stop putgd-autoinstall
  '';
}
