# Evaluate on nixos66 with --impure --file and the builder's guest bootstrap
# public key. The login key and SSH host private key never enter the Nix store.
# `appimage` says how the system runs AppImages: "nix-ld" as in the image,
# "appimage-run", or "none". tools/lab/map_suite/checks/nixos.py moves a running
# guest to the other two, as `nixos-rebuild` would.
{ bootstrapPublicKey, appimage ? "nix-ld" }:
let
  lock = builtins.fromJSON (builtins.readFile ../../../flake.lock);
  packages = builtins.fetchTree lock.nodes.nixpkgs.locked;
  system = (import (packages.outPath + "/nixos/lib/eval-config.nix")) {
    system = "x86_64-linux";
    modules = [
      ./target/vms/guest.nix
      ./target/vms/desktops/hyprland.nix
      { networking.hostName = "nixos-hyprland"; }
      ../../../packaging/nix/autostart.nix
      {
        nix-ld = ../../../packaging/nix/appimage.nix;
        appimage-run = {
          imports = [ ../../../packaging/nix/appimage-run.nix ];
          programs.nix-ld.enable = (import (packages.outPath + "/lib")).mkForce false;
        };
        none = { programs.nix-ld.enable = (import (packages.outPath + "/lib")).mkForce false; };
      }.${appimage}
      ({ pkgs, lib, ... }:
        let
          # The moving recording fixture uses GTK's video sink and timeoverlay.
          # Keep its search paths private to the probe interpreter.
          python = pkgs.python3.withPackages (ps: with ps; [
            pyatspi dbus-python pyqt6 pillow pygobject3
          ]);
          gst = with pkgs.gst_all_1; [
            (lib.getLib gstreamer) gst-plugins-base
            (gst-plugins-good.override { gtkSupport = true; })
          ];
          typelibs = gst ++ map lib.getLib (with pkgs; [
            gtk3 glib pango gdk-pixbuf harfbuzz at-spi2-core cairo gobject-introspection
          ]);
          probes = pkgs.runCommand "lab-python" { nativeBuildInputs = [ pkgs.makeWrapper ]; } ''
            mkdir -p "$out/bin"
            makeWrapper ${python}/bin/python3 "$out/bin/python3" \
              --prefix GI_TYPELIB_PATH : "${lib.makeSearchPath "lib/girepository-1.0" typelibs}" \
              --prefix GST_PLUGIN_SYSTEM_PATH_1_0 : "${lib.makeSearchPath "lib/gstreamer-1.0" gst}"
          '';
        in {
          users.users.lab.openssh.authorizedKeys.keys = [ bootstrapPublicKey ];
          # sshd creates a fresh host key on this overlay. Export just its
          # public half through QEMU's private second serial port, never TCP.
          systemd.services.lab-host-key = {
            wantedBy = [ "multi-user.target" ];
            after = [ "sshd.service" ];
            requires = [ "sshd.service" ];
            serviceConfig.Type = "oneshot";
            script = "cat /etc/ssh/ssh_host_ed25519_key.pub > /dev/ttyS1";
          };
          nix.settings = {
            extra-substituters = [ "https://putgd.cachix.org" ];
            extra-trusted-public-keys = [ "putgd.cachix.org-1:+oejJEmBvrMmbYFKuDmumlKjeWm3P3+AWiiFTr7Y0oI=" ];
            max-jobs = 0;
            builders = lib.mkForce "";
          };
          environment.etc."putgd/version-count-off".text = "";
          programs.putgd.hyprlandAutostart.enable = true;
          programs.nix-ld.libraries = with pkgs; [ kdePackages.qtkeychain qt6.qtbase ];
          services.gnome.gnome-keyring.enable = true;
          # Only the lab surface driver needs org.a11y.Bus to locate windows and measure geometry.
          # put.gd users on NixOS Hyprland can run without it.
          services.gnome.at-spi2-core.enable = true;
          programs.dconf.enable = true;
          environment.systemPackages = with pkgs; [
            (lib.hiPrio probes) pulseaudio dbus
            tesseract ffmpeg glib libsecret kdePackages.dolphin xdg-utils
            procps psmisc jq socat file
          ];
          environment.etc."xdg/waybar/config.jsonc".text = builtins.toJSON {
            layer = "top";
            height = 30;
            modules-left = [ "hyprland/workspaces" ];
            modules-center = [ "clock" ];
            modules-right = [ "tray" ];
            tray = { icon-size = 18; spacing = 8; };
          };
          # Match nixos66 so the tray icons stay separate from Waybar's panel border.
          environment.etc."xdg/waybar/style.css".text = ''
            * { font-family: "Noto Sans", "Symbols Nerd Font", "Font Awesome 6 Free"; font-size: 13px; min-height: 0; }
            window#waybar { background: rgba(24, 26, 33, 0.92); color: #d8dee9; border-bottom: 1px solid #3b4252; }
            #workspaces button { padding: 0 8px; color: #8a93a6; border-radius: 0; }
            #workspaces button.active { color: #ffffff; background: #3b4a6b; }
            #workspaces button:hover { background: #2e3440; }
            #clock { font-weight: bold; }
            #tray { padding: 0 10px; }
          '';
          environment.etc."lab/hyprland.lua".text = ''
            hl.monitor({ output = "", mode = "1600x900@60", position = "auto", scale = 1 })
            hl.config({ ecosystem = { no_update_news = true, no_donation_nag = true } })
            hl.on("hyprland.start", function ()
                hl.exec_cmd("systemctl --user import-environment WAYLAND_DISPLAY HYPRLAND_INSTANCE_SIGNATURE XDG_CURRENT_DESKTOP XDG_SESSION_TYPE; systemctl --user restart xdg-desktop-portal.service; systemctl --user start hyprland-autostart.target")
                hl.exec_cmd("waybar")
                hl.exec_cmd("mako")
            end)
          '';
          systemd.tmpfiles.rules = [
            "d /home/lab/.config 0755 lab users -"
            "d /home/lab/.config/hypr 0755 lab users -"
            "L+ /home/lab/.config/hypr/hyprland.lua - - - - /etc/lab/hyprland.lua"
          ];
      })
    ];
  };
in system.config.system.build.images.qemu-efi
