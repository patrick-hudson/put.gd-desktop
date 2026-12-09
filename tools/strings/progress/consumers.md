# Consumers (gnome, filemanager, packaging, mcp): progress

Branch strings/consumers from origin/feat/strings-migration-base.

## Done
- gnome: integrations/gnome/extension.js imports str() from strings.js; 95 entries in gnome.toml
  (78 bridge failure messages, countdown, region picker hint as whole entries mirroring
  src/ui/RegionSelection.h). strings.js installed beside extension.js (packaging/linux/CMakeLists.txt),
  required by tools/releases/audit_native.py, added to the GNOME release ZIP (release_bundle.py);
  the gjs contracts take its path as a second argument (cmake/TestsGnome.cmake).
- check_identical.py reads JS, shell and Python baselines with scan.py's lexers.

## Left
- filemanager, packaging (AppRun, install.sh), mcp.

## Questions for the lead
- src/platform/gnome/GnomeExtensionSetup.cpp (platform-ui's file): the AppImage's per-user copy
  is refreshed at the same extension version only when extension.js's hash changed. A catalog edit
  changes only strings.js, so the copy would keep old text until the version moves. Fix: compare
  every bundled file (strings.js too), not only extension.js.
