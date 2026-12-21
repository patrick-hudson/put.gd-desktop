{ pkgs, ... }:
{
  services.displayManager.sddm = { enable = true; wayland.enable = true; };
  programs.hyprland.enable = true;
  services.displayManager.defaultSession = "hyprland";
  environment.systemPackages = with pkgs; [ kitty wofi waybar mako grim slurp ];
}
