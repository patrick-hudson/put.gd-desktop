# Optional compatibility for the standalone x86_64 AppImage. The native
# derivation needs neither nix-ld nor an FHS environment.
{ lib, pkgs, ... }:
{
  # The bundled libxkbcommon otherwise looks only in /usr/share/X11/xkb.
  environment.sessionVariables.XKB_CONFIG_ROOT =
    lib.mkDefault "${pkgs.xkeyboard-config}/share/X11/xkb";
  programs.nix-ld = {
    enable = true;
    libraries = with pkgs; [
      libglvnd libx11 libxcb wayland
      libdrm libgbm libva pipewire
      fontconfig freetype fribidi harfbuzz
      e2fsprogs gmp libgpg-error
      # Bun loads both by name after the app restores the host environment.
      glib libsecret
    ];
  };
}
