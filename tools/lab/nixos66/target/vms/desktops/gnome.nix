{ pkgs, ... }:
{
  services.displayManager.gdm.enable = true;
  services.desktopManager.gnome.enable = true;
  # GNOME autologin needs tty1 free.
  systemd.services."getty@tty1".enable = false;
  systemd.services."autovt@tty1".enable = false;
  # put.gd's GNOME rows need a tray host: AppIndicator, enabled for every user.
  environment.systemPackages = [ pkgs.gnomeExtensions.appindicator ];
  programs.dconf.profiles.user.databases = [{
    settings."org/gnome/shell".enabled-extensions = [ "appindicatorsupport@rgcjonas.gmail.com" ];
    settings."org/gnome/desktop/session".idle-delay = pkgs.lib.gvariant.mkUint32 0;
    settings."org/gnome/desktop/screensaver".lock-enabled = false;
  }];
}
