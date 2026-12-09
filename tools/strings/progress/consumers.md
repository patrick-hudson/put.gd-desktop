# Consumers (gnome, filemanager, packaging, mcp): progress

Branch strings/consumers from origin/feat/strings-migration-base.

## Done
- gnome: integrations/gnome/extension.js imports str() from strings.js; 96 entries in gnome.toml
  (79 bridge failure messages; countdown; the region picker's hint and description as whole
  entries mirroring src/ui/RegionSelection.h). strings.js is installed beside extension.js
  (packaging/linux/CMakeLists.txt), required by tools/releases/audit_native.py and added to the
  GNOME release ZIP (release_bundle.py, generated from the checkout's catalog). The gjs contracts
  take its path as a second argument (cmake/TestsGnome.cmake). D-Bus names, St CSS, the legacy
  recording-bar title and the caught tray-tooltip errors stay literal (allow.tsv).
- filemanager: fm-api.h, menu-provider.c, module-check.c and peony-menu.cpp use PUTGD_STR_* from
  the generated putgd-strings.h (src/filemanager/CMakeLists.txt adds its folder and orders the
  plugins after putgd_strings). Peony's plugin name stays literal (identity). KIO reads its name
  from the KIO service menu; putgd-kio.json, putgd-peony.json and the .desktop/.nemo_action/
  .contract files stay native.
- packaging: AppRun sources usr/share/putgd/strings/strings.sh (installed for the appimage target,
  in components.json, audited by portable_appimage.audit_shell_strings); a missing file falls back
  to showing ids. install.sh is generated from packaging/install.sh.in by tools/strings/substitute.py
  and committed (put.gd-site serves it raw); tests/ci/test_strings.py checks it is current. The
  generated install.sh is byte-identical except the Omarchy prompt line (justified).
- mcp: server.py returns its own failure text through share_mcp/strings.py; tool descriptions,
  instructions and the argparse text stay English.
- tools: check_identical.py reads JS/shell/Python baselines with scan.py's lexers; scan.py reads
  "$(putgd_str id)" as a catalog lookup, not prose.

## Not touched (owned elsewhere)
- src/app/*.sh: only file-manager-script.sh shows text (a notification); strings/resident-core
  already substitutes it (NO_LOCAL_PATH, rendered byte-identical). The other scripts' say lines
  are stderr logs.

## Questions for the lead
- src/platform/gnome/GnomeExtensionSetup.cpp (platform-ui's file): the AppImage's per-user copy
  is refreshed at the same extension version only when extension.js's hash changed. A catalog edit
  changes only strings.js, so the copy would keep old text until the version moves. Fix: compare
  every bundled file (strings.js too), not only extension.js.
- gnome.region_selection.* duplicates ui.region_selection.* (platform-ui) text for text; they could
  become one entry with used_by = ["cpp", "gnome"] at integration.
- integrations/gnome/metadata.json (name, description) and the KIO/Peony plugin JSON stay native,
  like .desktop files.
- Docs (separate PR): install.sh is now generated from install.sh.in.

## Verified (2026-12-08, head 4b38e75f8 code)
- aurora-amd putgd-build Toolbx, /var/home/patrick/work/strings-consumers: full dev build; full ctest
  189/189; contracts release, proton, lab, observer, evidence; surface pytest 569 passed; MCP
  integration suite (uv --locked) 10/10.
- aurora has no gjs or file-manager headers, so on k72 (nice, files only, no build tree):
  gnome_region_selection_contract and gnome_ui_ownership_contract with the generated strings.js;
  Nautilus, Caja and Peony plugins compiled -Werror against putgd-strings.h, and their -check
  helpers load them and see the catalog's labels.
- check_identical.py --baseline ac785af31: 179 identical, 0 differ, 0 missing, 0 unsourced.
