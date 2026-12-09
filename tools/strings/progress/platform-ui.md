# platform and ui areas: migration progress

Branch `strings/platform-ui` from `feat/strings-migration-base` (a776f06). Builder: m74,
`~/work/strings-platform-ui` (git archive of the branch, dev preset, nice, -j4).

## Files done (all of `worklists/platform.json` and `worklists/ui.json`)
- `migrate.py --apply`: platform 633 literals, ui 389 literals.
- platform hand rewrites: labwc and Budgie config errors, Budgie bus errors, "Hotkeys are unavailable. %{reason}.",
  GNOME extension setup (extension list, install, Shell start failure), Hyprland IPC, reload, bind and permission
  errors, the labwc keybinding name `put.gd: %{action}`, Wayland protocol errors. "a Lua bind" became its own sentence.
- ui hand rewrites: MainWindow (unavailable reasons, action help list, version and update links, unfinished album
  plural, chooser failure), PageComposer (name lists, item/add/remove/retention plurals, over-limit lines, share
  conflict words), RegionSelection hint, SensitivePrompt, TooLargePrompt, QrCodeWindow, Ui help buttons, putgd-ui's
  startup message. AboutWindow no longer compares its own "Unknown".
- `check_identical.py --baseline ac785af31`: 0 differ, 0 missing, 0 unsourced. Justified: `justified/platform.tsv`,
  `justified/ui.tsv`. Only English change: a 1-day retention reads "1 day" (was "1 days").
- `allow.tsv`: platform 70, ui 61 identities. Plans keep only literals that stay, each with its reason.
- Scanner: no prose literal left in these files outside the catalog or allow.tsv; no catalog output compared.

## Build and tests
- m74 (`~/work/strings-platform-ui`, dev preset, nice -j4): full build passes. Four targets now link putgd_strings:
  putgd_session_lock, putgd_x11_native_snapshot (cmake/Platform.cmake), putgd_ui_state, putgd_visual (cmake/Ui.cmake).
- ctest -j4: 188/189 pass. `budgie_labwc_integration` fails 4 cases that wait for ext-image-copy-capture-v1 outputs:
  m74's labwc is 0.7.1, which offers only zwlr_screencopy (CI runs labwc 0.9.3). Not a string change.
- Contracts: proton, observer, evidence pass on m74; lab passes locally. release: every suite passes across the two hosts
  (m74's tree has no .git, so its git ls-files suites fail there and pass locally; test_verify_tag needs cmake, so it
  fails locally and passes on m74). Surface pytest locally: 567 passed, 2 failed (InputFoundations accessibility
  text filters, RawAccessibility owned walk), and both fail the same way on an archive of the base tree a776f06.
- tests/ci/test_strings.py: passes. With ENFORCE on and restricted to these files: no prose outside the catalog or
  allow.tsv, no unused platform/ui ids, no compared catalog output. Remaining widget-text reads in these files are
  set-if-changed checks (MainWindow, PageComposer), Ui.cpp's menu item matching and Dialog's Qt colour buttons.

## Local list joins (no shared list helper on the base)
- `ui.page_composer.list.last` / `list.more` (PageComposer `names()`, and the share-conflict parts).
- MainWindow: `choose_output_for` gets action names joined with ", "; unavailable reasons are sentences joined with " ".

## Questions for the lead
1. `Ui::railWidth()` measures the History and Settings rail labels (owned by history and settings). Literal and
   allowlisted until integration can point it at their accessors.
2. `MainWindow::populateOutputRows` splits core's `commandtext::outputSummary` rows on ": " and " · ". It needs
   structured rows (names, segments) from core's CommandText.
3. `FileDialog::Result` now has `clause` (a lower-case reason). SettingsWindow's own `chooserFailureText` still
   lower-cases `result.error`; it can switch to `result.clause`.
4. `Dialog.cpp` `topic()` strips " — put.gd" from window titles to head a panel, and re-cases Qt's own
   QColorDialog button text by comparing Qt's English. Both allowlisted.
5. PageComposer `leftOutReason` keeps a marked legacy fallback that lowers a producer's unknown reason into a
   clause; the destination check failure still gets a period added to its reason.
6. Hyprland bind descriptions (frozen table, `put.gd: ` prefix, click highlight) stay literal and allowlisted, not
   `translate=false` entries: they are compared with what Hyprland reports.
7. migrate.py dropped "not" from some slugs (`copied_because_your_clipboard_changed` reads "Not copied…").
