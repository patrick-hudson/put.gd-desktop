# Hyprland leaves XDG autostart to the session. The systemd target refuses
# direct activation, so pull it in after importing the login environment.
{ config, lib, ... }:
{
  options.programs.putgd.hyprlandAutostart.enable =
    lib.mkEnableOption "XDG autostart through hyprland-autostart.target";
  config = lib.mkIf config.programs.putgd.hyprlandAutostart.enable {
    systemd.user.targets.hyprland-autostart = {
      description = "Hyprland desktop applications";
      wants = [ "xdg-desktop-autostart.target" ];
      partOf = [ "graphical-session.target" ];
    };
  };
}
