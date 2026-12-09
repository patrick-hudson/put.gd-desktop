# platform and ui areas: migration progress

Branch `strings/platform-ui` from `feat/strings-migration-base` (a776f06). Builder: m74,
`~/work/strings-platform-ui` (git archive of the branch, dev preset, nice, -j4).

## Done
- `migrate.py --apply`: platform 633 literals, ui 389 literals.
- platform: every glued sentence in `tools/strings/worklists/platform.json` rewritten as a whole entry
  (labwc, Budgie, GNOME extension setup, Hyprland IPC and binds, Wayland protocol errors).
  Identities in `allow.tsv`: D-Bus names, labwc markup, Hyprland Lua, the frozen Hyprland bind
  descriptions (#2453), CursorOutputProbe diagnostics, version banners.

## Left
- ui hand rewrites: MainWindow, PageComposer, RegionSelection, SensitivePrompt, TooLargePrompt,
  QrCodeWindow, Dialog, Ui.cpp, main.cpp.
- Build and tests on m74.

## Questions for the lead
- `Ui::railWidth()` measures the History and Settings rail labels, which other areas own. It stays
  literal (plan + allow.tsv) until integration can point it at their accessors.
