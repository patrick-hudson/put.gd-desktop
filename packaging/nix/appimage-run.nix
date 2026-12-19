# Alternative to nix-ld. Keep the runner's extraction messages out of the
# CLI protocol, including on the first run after an in-place update.
{ pkgs, ... }:
let
  tools = pkgs.appimageTools;
  quiet = pkgs.runCommand "putgd-appimage-exec" { } ''
    mkdir -p "$out/bin"
    substitute ${tools.appimage-exec}/bin/appimage-exec.sh "$out/bin/appimage-exec.sh" \
      --replace-fail $'\n  apprun\n' $'\n  case "''${1-}" in --cli|--version|--version-json) apprun >&2 ;; *) apprun ;; esac\n'
    chmod +x "$out/bin/appimage-exec.sh"
  '';
in {
  programs.appimage = {
    enable = true;
    binfmt = true;
    package = pkgs.appimage-run.override {
      appimageTools = tools // { appimage-exec = quiet; };
      # Keep Proton's Secret Service dependencies in the FHS environment
      # even if the runner drops them from its default package set.
      extraPkgs = p: [ p.glib p.libsecret ];
    };
  };
}
