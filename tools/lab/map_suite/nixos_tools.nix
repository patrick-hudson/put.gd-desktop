# The programs the map's checks need beside a NixOS desktop, without changing the system:
#   nix build --impure --file tools/lab/map_suite/nixos_tools.nix --out-link DIR
# Put DIR/bin first on PATH. A virtual machine gets them from this machine's Nix store (nixos.py, lend_tools).
# The first packages are the ones the nightly NixOS guest has too. GTK 4, Chromium and the two code readers are for the map alone.
let
  lock = builtins.fromJSON (builtins.readFile ../../../flake.lock);
  pkgs = import (builtins.fetchTree lock.nodes.nixpkgs.locked).outPath { system = "x86_64-linux"; };
  inherit (pkgs) lib;
  python = pkgs.python3.withPackages (ps: with ps; [ pyatspi dbus-python pyqt6 pillow pygobject3 mcp ]);
  gst = with pkgs.gst_all_1; [
    (lib.getLib gstreamer) gst-plugins-base (gst-plugins-good.override { gtkSupport = true; })
  ];
  typelibs = gst ++ map lib.getLib (with pkgs; [
    gtk3 gtk4 graphene glib pango gdk-pixbuf harfbuzz at-spi2-core cairo gobject-introspection
  ]);
  probes = pkgs.runCommand "lab-python" { nativeBuildInputs = [ pkgs.makeWrapper ]; } ''
    mkdir -p "$out/bin"
    makeWrapper ${python}/bin/python3 "$out/bin/python3" \
      --prefix GI_TYPELIB_PATH : "${lib.makeSearchPath "lib/girepository-1.0" typelibs}" \
      --prefix GST_PLUGIN_SYSTEM_PATH_1_0 : "${lib.makeSearchPath "lib/gstreamer-1.0" gst}"
  '';
  # nixpkgs builds this library without its program ZXingReader.
  zxing = pkgs.zxing-cpp.overrideAttrs (old: { cmakeFlags = (old.cmakeFlags or [ ]) ++ [ "-DZXING_EXAMPLES=ON" ]; });
in pkgs.buildEnv {
  name = "map-suite-tools";
  paths = [ probes ] ++ map lib.getBin ([ zxing ] ++ (with pkgs; [
    glib libsecret tesseract ffmpeg procps psmisc file xdg-utils chromium zbar
  ]));
  pathsToLink = [ "/bin" ];
}
