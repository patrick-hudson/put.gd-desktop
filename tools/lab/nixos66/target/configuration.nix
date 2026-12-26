# put.gd NixOS builder: Hyprland (default) and Plasma 6 desktops, VM host. Hardware and boot loader come from
# hardware-configuration.nix and boot.nix, written by the installer.
{ pkgs, lib, specialArgs, ... }:
let
  # The installer copies the two product modules next to this file in /etc/nixos.
  putgdModules = specialArgs.putgdModules or ./.;
  # Test each user route without inheriting the builder's lab-only libraries.
  labTools = !(specialArgs.putgdAcceptance or false);
in
{
  imports = [ (putgdModules + "/autostart.nix") ] ++ lib.optional labTools (putgdModules + "/appimage.nix");
  programs.putgd.hyprlandAutostart.enable = true;
  environment.etc."putgd/version-count-off".text = "";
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
    # Provisioned separately on builders that participate in nightly checks.
    openssh.authorizedKeys.keyFiles = [ ./authorized_key.pub ]
      ++ lib.optional (builtins.pathExists ./nightly_key.pub) ./nightly_key.pub;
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

  # The Proton lab relay is a standalone Qt executable from the Debian builder.
  programs.nix-ld.libraries = lib.optionals labTools [ pkgs.kdePackages.qtkeychain pkgs.qt6.qtbase ];
  services.gnome.gnome-keyring.enable = true;
  environment.variables.GI_TYPELIB_PATH = "${lib.getLib pkgs.glib}/lib/girepository-1.0";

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
    git vim curl wget rsync jq file tmux htop btop fastfetch (python3.withPackages (p: [ p.pillow p.pygobject3 ])) socat
    pciutils usbutils lsof psmisc efibootmgr
    # Hyprland session basics; wayvnc serves the desktop to the wall.
    kitty wofi waybar mako swaybg pavucontrol grim slurp wl-clipboard wayvnc hyprpolkitagent
    # w0vncserver serves the Plasma session to the wall.
    tigervnc
    (writeTextDir "share/applications/org.tigervnc.w0vncserver.desktop" ''
      [Desktop Entry]
      Type=Application
      Name=nixos66 lab desktop wall
      Exec=${tigervnc}/bin/w0vncserver
      Icon=preferences-desktop-remote-desktop
      NoDisplay=true
    '')
    # VM tooling.
    qemu_kvm swtpm virtiofsd
  ];
  # Icon fonts for Waybar's default modules, plus general coverage.
  fonts.packages = with pkgs; [ font-awesome nerd-fonts.symbols-only noto-fonts noto-fonts-color-emoji ];

  # The lab wall reads the desktop from 127.0.0.1:5900 (the workstation tunnels it). One server per session
  # type: wayvnc for Hyprland, w0vncserver for Plasma; each unit's ExecCondition skips it in the other session.
  # (No Conflicts=: when Plasma starts while wall-vnc queues a restart, systemd silently drops the Plasma job.)
  # Hyprland's autostart imports WAYLAND_DISPLAY and XDG_CURRENT_DESKTOP and restarts wall-vnc.
  systemd.user.services.wall-vnc = {
    description = "wayvnc for the lab wall (Hyprland session)";
    serviceConfig = {
      # Also require the compositor's socket: XDG_CURRENT_DESKTOP stays Hyprland in the user manager
      # after Hyprland exits, and wayvnc would fail and restart every few seconds at the greeter.
      ExecCondition = "${pkgs.bash}/bin/sh -c 'test \"$$XDG_CURRENT_DESKTOP\" = Hyprland && test -S \"$$XDG_RUNTIME_DIR/$$WAYLAND_DISPLAY\"'";
      ExecStart = "${pkgs.wayvnc}/bin/wayvnc 127.0.0.1 5900";
      Restart = "always";
      RestartSec = 3;
    };
  };
  # The unit name gives the portal the app id org.tigervnc.w0vncserver; the portal only accepts a host app id
  # that has a .desktop file (otherwise "unidentifiable application"). The id is pre-authorised for KDE's
  # RemoteDesktop portal, so no Allow dialog appears. Same recipe as aurora-amd.
  systemd.user.services."app-org.tigervnc.w0vncserver" = {
    description = "w0vncserver for the lab wall (Plasma session)";
    partOf = [ "graphical-session.target" ];
    after = [ "plasma-kwin_wayland.service" "plasma-portal-refresh.service" ];
    wantedBy = [ "plasma-workspace-wayland.target" ];
    serviceConfig = {
      ExecCondition = "${pkgs.bash}/bin/sh -c 'test \"$$XDG_CURRENT_DESKTOP\" = KDE'";
      ExecStartPre = "${pkgs.glib.bin}/bin/gdbus call --session --dest org.freedesktop.impl.portal.PermissionStore"
        + " --object-path /org/freedesktop/impl/portal/PermissionStore"
        + " --method org.freedesktop.impl.portal.PermissionStore.SetPermission"
        + " kde-authorized true remote-desktop org.tigervnc.w0vncserver \"['yes']\"";
      ExecStart = "${pkgs.systemd}/bin/systemd-inhibit --what=idle:sleep --who=nixos66-lab-wall --why=desktop-wall"
        + " --mode=block ${pkgs.tigervnc}/bin/w0vncserver -interface=127.0.0.1 -localhost -UseIPv6=0"
        + " -rfbport=5900 -SecurityTypes=None -AlwaysShared -DisconnectClients=0 -RememberDisplayChoice=Always";
      Restart = "on-failure";
      RestartSec = 5;
    };
  };

  # Plasma 6 runs KWin and plasmashell as systemd user units, and lab SSH logins keep the user manager alive.
  # Without this, restarting the display manager leaves the old session's units (and a portal that read the
  # old session's portal config) running under the next login, which then has no working desktop.
  systemd.services.display-manager.serviceConfig.ExecStopPost = [
    "-${pkgs.systemd}/bin/systemctl --machine=patrick@.host --user stop graphical-session.target xdg-desktop-portal.service wall-vnc.service"
  ];
  # A logout and login through the greeter does not stop the display manager, so each session also restarts
  # the portal frontend once its environment is in place (Hyprland does it from its autostart).
  systemd.user.services.plasma-portal-refresh = {
    description = "Restart xdg-desktop-portal so it reads Plasma's portal config";
    wantedBy = [ "plasma-workspace-wayland.target" ];
    before = [ "app-org.tigervnc.w0vncserver.service" ];
    partOf = [ "graphical-session.target" ];
    serviceConfig = {
      Type = "oneshot";
      RemainAfterExit = true;
      ExecCondition = "${pkgs.bash}/bin/sh -c 'test \"$$XDG_CURRENT_DESKTOP\" = KDE'";
      ExecStart = "${pkgs.systemd}/bin/systemctl --user restart xdg-desktop-portal.service";
    };
  };
  # DrKonqi's crash launcher aborts when it has no display and then reports its own crash, which looped
  # hundreds of times a minute on a stale session. Crash dialogs are noise on a lab wall anyway.
  systemd.user.units."drkonqi-coredump-launcher.socket".enable = false;
  systemd.user.units."drkonqi-coredump-pickup.service".enable = false;

  # Plasma must not lock the screen or blank it: the wall would show a locker or nothing.
  environment.etc."xdg/kscreenlockerrc".text = ''
    [Daemon]
    Autolock=false
    LockOnResume=false
  '';
  environment.etc."xdg/powerdevilrc".text = ''
    [AC][Display]
    DimDisplayWhenIdle=false
    TurnOffDisplayWhenIdle=false

    [AC][SuspendAndShutdown]
    AutoSuspendAction=0
  '';

  # Hyprland has no desktop icons by design: a wallpaper, a Waybar panel with a launcher, workspaces and the
  # tray (put.gd needs a StatusNotifier host), and wofi on Super+R.
  # The Hyprland config is part of the system: ~/.config/hypr/hyprland.lua links to /etc/lab/hyprland.lua.
  environment.etc."lab/hyprland.lua".source = ./hyprland.lua;
  systemd.tmpfiles.rules = [
    "d /home/patrick/.config 0755 patrick users -"
    "d /home/patrick/.config/hypr 0755 patrick users -"
    "L+ /home/patrick/.config/hypr/hyprland.lua - - - - /etc/lab/hyprland.lua"
  ];
  environment.etc."lab/wallpaper.png".source =
    "${pkgs.nixos-artwork.wallpapers.nineish-dark-gray}/share/backgrounds/nixos/nix-wallpaper-nineish-dark-gray.png";
  environment.etc."xdg/waybar/config.jsonc".text = builtins.toJSON {
    layer = "top";
    position = "top";
    height = 30;
    spacing = 4;
    modules-left = [ "custom/launcher" "hyprland/workspaces" "hyprland/window" ];
    modules-center = [ "clock" ];
    modules-right = [ "tray" "pulseaudio" "network" "cpu" "memory" "temperature" "custom/power" ];
    "custom/launcher" = { format = "  Apps"; on-click = "wofi --show drun"; tooltip = false; };
    "hyprland/workspaces" = { format = "{id}"; persistent-workspaces = { "*" = 4; }; };
    "hyprland/window" = { max-length = 60; separate-outputs = true; };
    clock = { format = "{:%a %b %d  %H:%M}"; tooltip-format = "<tt>{calendar}</tt>"; };
    tray = { icon-size = 18; spacing = 8; };
    pulseaudio = { format = "{icon} {volume}%"; format-muted = " muted"; format-icons.default = [ "" "" "" ]; on-click = "pavucontrol"; };
    network = { format-ethernet = " {ipaddr}"; format-wifi = " {essid}"; format-disconnected = "offline"; tooltip-format = "{ifname} {ipaddr}/{cidr}"; };
    cpu = { format = " {usage}%"; interval = 5; };
    memory = { format = " {percentage}%"; interval = 5; };
    temperature = { format = " {temperatureC}°C"; critical-threshold = 85; };
    "custom/power" = {
      format = "";
      tooltip = false;
      on-click = "printf 'Log out\\nReboot\\nPower off\\n' | wofi --dmenu --prompt power | { read -r c; case $c in 'Log out') hyprctl dispatch \"hl.dsp.exit()\";; Reboot) systemctl reboot;; 'Power off') systemctl poweroff;; esac; }";
    };
  };
  environment.etc."xdg/waybar/style.css".text = ''
    * { font-family: "Noto Sans", "Symbols Nerd Font", "Font Awesome 6 Free"; font-size: 13px; min-height: 0; }
    window#waybar { background: rgba(24, 26, 33, 0.92); color: #d8dee9; border-bottom: 1px solid #3b4252; }
    #custom-launcher { padding: 0 12px; color: #7eb6ff; font-weight: bold; }
    #workspaces button { padding: 0 8px; color: #8a93a6; border-radius: 0; }
    #workspaces button.active { color: #ffffff; background: #3b4a6b; }
    #workspaces button:hover { background: #2e3440; }
    #window { padding: 0 10px; color: #aab3c5; }
    #clock { font-weight: bold; }
    #tray, #pulseaudio, #network, #cpu, #memory, #temperature, #custom-power { padding: 0 10px; }
    #temperature.critical { color: #ff6b6b; }
    #custom-power { color: #ff8f8f; }
  '';

  # UEFI firmware for hand-run QEMU guests: /etc/ovmf/OVMF_CODE.fd and OVMF_VARS.fd.
  environment.etc."ovmf".source = "${pkgs.OVMF.fd}/FV";

  system.stateVersion = "26.11";
}
