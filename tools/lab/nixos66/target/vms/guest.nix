# Common settings for every put.gd NixOS lab guest. Login is the standard
# remote guest login from docs/lab/remote-golden-images.md (lab / putgd-lab).
{ pkgs, modulesPath, ... }:
{
  imports = [ "${modulesPath}/profiles/qemu-guest.nix" ];

  users.users.lab = {
    isNormalUser = true;
    initialPassword = "putgd-lab";
    extraGroups = [ "wheel" "networkmanager" "video" "audio" "input" ];
  };
  security.sudo.wheelNeedsPassword = false;
  services.displayManager.autoLogin = { enable = true; user = "lab"; };

  services.openssh.enable = true;
  services.qemuGuest.enable = true;
  services.spice-vdagentd.enable = true;
  networking.networkmanager.enable = true;
  networking.firewall.enable = false;
  services.pipewire = { enable = true; pulse.enable = true; alsa.enable = true; };

  systemd.targets.sleep.enable = false;
  systemd.targets.suspend.enable = false;
  systemd.targets.hibernate.enable = false;
  systemd.targets.hybrid-sleep.enable = false;

  time.timeZone = "America/Chicago";
  i18n.defaultLocale = "en_US.UTF-8";
  nix.settings.experimental-features = [ "nix-command" "flakes" ];
  programs.nix-ld.enable = true;
  programs.firefox.enable = true;
  environment.systemPackages = with pkgs; [ git curl wget vim python3 wl-clipboard xclip ];

  # Size of the standalone golden (qcow2 stays sparse).
  image.modules.qemu-efi = { virtualisation.diskSize = 32 * 1024; };
  # Settings for `nix build .#vm-<desktop>`.
  virtualisation.vmVariant.virtualisation = {
    memorySize = 4096;
    cores = 4;
    diskSize = 16 * 1024;
    resolution = { x = 1600; y = 900; };
  };

  system.stateVersion = "26.11";
}
