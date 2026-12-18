# put.gd NixOS builder: Hyprland (default) and Plasma 6 desktops, VM host. Hardware and boot loader come from
# hardware-configuration.nix and boot.nix, written by the installer.
{ pkgs, lib, ... }:
{
  networking.hostName = "nixos66";
  networking.networkmanager.enable = true;
  time.timeZone = "America/Chicago";
  i18n.defaultLocale = "en_US.UTF-8";

  hardware.enableRedistributableFirmware = true;
  zramSwap.enable = true;

  users.mutableUsers = true;
  users.users.patrick = {
    isNormalUser = true;
    description = "patrick";
    extraGroups = [ "wheel" "networkmanager" "kvm" "libvirtd" "video" "audio" "input" "render" ];
    openssh.authorizedKeys.keyFiles = [ ./authorized_key.pub ];
  };
  security.sudo.wheelNeedsPassword = false;

  services.openssh = {
    enable = true;
    openFirewall = true;
    hostKeys = [ { path = "/etc/ssh/ssh_host_ed25519_key"; type = "ed25519"; } ];
    settings = {
      PasswordAuthentication = false;
      KbdInteractiveAuthentication = false;
      PermitRootLogin = "no";
    };
  };

  services.avahi = {
    enable = true;
    nssmdns4 = true;
    openFirewall = true;
    settings.publish = { disable-publishing = false; publish-addresses = true; };
  };

  # A builder must never sleep.
  systemd.targets.sleep.enable = false;
  systemd.targets.suspend.enable = false;
  systemd.targets.hibernate.enable = false;
  systemd.targets.hybrid-sleep.enable = false;
  services.logind.settings.Login = {
    HandleLidSwitch = "ignore";
    HandleLidSwitchDocked = "ignore";
    HandleSuspendKey = "ignore";
  };

  services.getty.helpLine = lib.mkForce ''
    put.gd NixOS builder. IPv4: \4
  '';

  nix.settings = {
    experimental-features = [ "nix-command" "flakes" ];
    trusted-users = [ "root" "patrick" ];
    auto-optimise-store = true;
  };
  nix.gc = { automatic = true; dates = "weekly"; options = "--delete-older-than 14d"; };

  # Run prebuilt binaries (AppImages, CI tools) that expect an FHS loader.
  programs.nix-ld.enable = true;

  # Desktops: Hyprland is the default session, Plasma 6 is the second one.
  services.displayManager.sddm = { enable = true; wayland.enable = true; };
  services.displayManager.defaultSession = "hyprland";
  services.displayManager.autoLogin = { enable = true; user = "patrick"; };
  services.desktopManager.plasma6.enable = true;
  programs.hyprland.enable = true;
  services.pipewire = { enable = true; pulse.enable = true; alsa.enable = true; };
  programs.firefox.enable = true;

  # VM host: QEMU/KVM with UEFI firmware, libvirt, TPM emulation, nested KVM.
  virtualisation.libvirtd = { enable = true; qemu.swtpm.enable = true; };
  programs.virt-manager.enable = true;
  virtualisation.podman.enable = true;
  boot.extraModprobeConfig = ''
    options kvm_amd nested=1
    options kvm_intel nested=1
  '';

  environment.systemPackages = with pkgs; [
    git vim curl wget rsync jq file tmux htop python3 socat
    pciutils usbutils lsof psmisc efibootmgr
    # Hyprland session basics; wayvnc serves the desktop to the wall.
    kitty wofi waybar mako grim slurp wl-clipboard wayvnc hyprpolkitagent
    # VM tooling.
    qemu_kvm swtpm virtiofsd
  ];
  # Icon fonts for Waybar's default modules, plus general coverage.
  fonts.packages = with pkgs; [ font-awesome nerd-fonts.symbols-only noto-fonts noto-fonts-color-emoji ];

  # Wall VNC for the Hyprland session on 127.0.0.1:5900 (the workstation tunnels it).
  # Hyprland's autostart imports WAYLAND_DISPLAY and starts this unit.
  systemd.user.services.wall-vnc = {
    description = "wayvnc for the lab wall (Hyprland session)";
    serviceConfig = {
      ExecStart = "${pkgs.wayvnc}/bin/wayvnc 127.0.0.1 5900";
      Restart = "always";
      RestartSec = 3;
    };
  };

  # UEFI firmware for hand-run QEMU guests: /etc/ovmf/OVMF_CODE.fd and OVMF_VARS.fd.
  environment.etc."ovmf".source = "${pkgs.OVMF.fd}/FV";

  system.stateVersion = "26.11";
}
