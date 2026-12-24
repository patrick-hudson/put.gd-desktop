# Removed tests

In November 2026 the test suite was cut twice to shorten CI and stop flaky tests
that guarded nothing a user would notice. The first round took about 21,000
lines of test source and 446 reference images, the second about 26,000 lines.
This page lists what went, what no longer gets caught, and what to do if a
regression shows up.

The bar for keeping a test was that its failure would otherwise be silent and
costly: data loss, credential exposure, uploads to the wrong place, irreversible
release publication, input to a live desktop, destroyed golden images or false
acceptance evidence. Anything else had to justify the time it cost.

The removals are accepted risk. A regression they let through gets fixed when it
appears, and the fix decides whether a test comes back.

## Fourth round

[PR #2556](https://github.com/putgd/put.gd-desktop/pull/2556)
cut compilation time by sharing the recording helper's session with the storage
test, sharing review and export code with the tests and UI catalog, and building
the update request code once for four tests. The helper still builds its own
desktop overlays. The catalog and offscreen review share a separate overlay
build without layer shell.

The capture and advanced Settings cases moved into `gui_settings_general`,
including the shortcut release check restored in #1426. They now share a test
process and timeout. The two longer destination suites still run separately.
Unused fixtures left by earlier cuts were removed, including the Proton session
simulator and clipboard and cursor helpers.

The suite no longer pins the exact wording of upload refusal lists, the
three-destination abbreviation, expiry labels, dialog titles or some Settings
labels. It relaxes checks on helper startup and Proton protocol errors and
on the album button's label, accessible name and tooltip. It drops the one-line
confirmation layout check, Qt's internal label name, card ancestry, menu order
and redundant theme and provider-default cases. Wording, accessibility and
layout regressions can now pass those tests. The suite still checks destructive
dialog defaults, public-host disclosures, secret handling, saved routes,
recording masks and exclusion of audio from cuts.

On a quiet four-core Debian 13 builder with GCC 14.2 and Qt 6.8.2, the
recording helper and tests, UI catalog, Settings suites and four update request
tests rebuilt in 111.17 s, down from 249.76 s. Both runs used the dev preset
with four jobs and warm prerequisites. Only the group's object files were
removed before each run. The group went from 188 to 92 compiler commands.
Their durations in the Ninja log summed to 931.51 s before and 365.90 s
after. These timings cover that group only. The later Catbox test discovery
fix was outside the measured group.

## Third round

In December 2026 a third round cut low-signal suites, internal CI/script tests,
and PR-time catalog renders against the same bar while keeping safety checks
that guard against data loss, credential leaks, wrong publication, or broken
acceptance admission.

| Pull request | Lines removed | What went | What no longer gets caught |
| --- | ---: | --- | --- |
| [#2534](https://github.com/putgd/put.gd-desktop/pull/2534) | 10,231 removed, 263 added (57 files deleted, 24 modified) | **A1 (nightly stress sweeps):** CTest registrations `gui_page_composer_interleavings_sweep`, `pages_draft_file_1000_nightly`, and `pages_draft_file_10000_nightly` (all 15 `sweepRegressions` seeds were moved into the deterministic `gui_page_composer_interleavings` run, and manual env-var sweeps remain runnable). **A2 (style, copy, lint, and UI-pinning):** `tests/ci/{test_strings,test_docs,test_themed_dialogs,test_rounded_corners,test_settings_paths,test_stable_keys,test_wheel_input,test_layers,test_renovate_config,test_catalog_references,test_image_diff}.py`, `tests/unit/{test_strings_tools.py,test_fonts.cpp,test_dialog_attachment.cpp,test_preview_size.cpp,test_bar_placement.cpp}`, `tests/gui/test_theme.cpp` (`gui_theme_contrast`), and `tests/integration/test_config_schema.py`. **B1 (UI catalog off PR/push CI):** `ui_catalog_render_1..6` and `ui_catalog_render` CTests, PR/push catalog rendering, `Check the surface map against the UI catalog` on PR/push CI, and `catalog` path selection in `tools/ci/changes.py` (`putgd-ui-catalog` stays buildable and `nightly.yml`'s `ui-catalog` job plus tagged stable runs in `ci.yml` still render the exact-build catalog and run `surface_map.py check` and `gate.py check-catalog`; `tools/lab/nightly_desktops.py` accepts a passing `UI catalog` job on `nightly.yml` even when an independent Nightly job fails). **A3 (CI, maintenance, and perf-harness script tests):** `tests/ci/{test_flake_tools,test_install_packages,test_stress_weekly,test_cache_prune,test_cache_report,test_ci_images,test_contracts_runner,test_hosted_apt_mirrors,test_sdk_cache,test_appimage_packages,test_s3_fixture}.py` (`tests/ci/test_stress_weekly.py` returned in [#3892](https://github.com/putgd/put.gd-desktop/pull/3892) with offline tests for SDK auto-provisioning, stale suite age and sanitized public failure reporting), `tests/maintenance/test_refresh_pins.py`, `tests/performance/{test_observe_cold_family,test_bench_ui_process,test_wait_proton_helpers,text/test_score,text/test_harness}.py`, the `Cold-family observer contracts` CI step / `observer` group, and `PublishTests`, `RaceTests`, `RecoveryTests`, `LinkAndFetchTests`, and `PartialCloneTests` in `tests/maintenance/test_evidence.py` (`test_archive_evidence.py` stays intact and `test_evidence.py` keeps secret-scanner refusal, token confinement, and redacted-error checks). **A5 (non-safety release helper and audit tests):** `tests/releases/{test_changelog,test_appstream_catalog,test_debug_symbols,test_http_retry,test_check_source_build,test_native_proof_command,test_repository_files,test_native_metadata,test_appimage_root_entry,test_file_manager_plugins_audit,debug_fixture}.py`, `tests/unit/{test_proton_p6_evidence,test_appimage_diagnostics,test_proton_package_audit}.py`, draft-upload bookkeeping and layout inventory in `tests/releases/test_support_assets.py` (keeps immutability, corrupt-local-input, conflicting-remote-bytes, identity, and publication-channel checks), and version/soname checks in `tests/releases/test_arch.py` (keeps `test_database_binds_package_and_rejects_other_bytes`). **A6 (orphaned, manual-render, and low-signal C++ tests):** `tests/unit/{test_capture_delay,test_release_link,test_allocator_policy,test_record_identity,test_record_runtime}.cpp`, `tests/gui/{render_filmstrip_timeline,review_panel_render}.cpp`, `tests/integration/test_version.cpp`, and helper-pipe/sequence cases in `tests/integration/test_ui_control.cpp` (`test_ui_split_services.cpp` and `test_kwin_transfer.cpp` stay intact; `test_ui_control.cpp` keeps bounded-frame and partial-write checks). | Automatic nightly discovery of new random interleaving seeds or 1,000/10,000-set draft growth outside manual runs. Automated CI enforcement of string-catalog literals, doc links, themed dialogs, rounded corners, settings paths, stable keys, wheel-safe controls, module layers, Renovate config, config schema, bundled font lookup, dialog attachment, preview sizing, and contrast ratios. In `test_bar_placement.cpp`, the privacy check that hot-plugging a microphone never turns microphone recording on without user consent (`aMicrophoneIsRecordedOnlyWhenAskedFor`), the live recording-bar discard confirmation (`cancelAsksOnlyOnceRecording`; post-recording review discard confirmation still runs in `tests/gui/test_review_window_actions.cpp`), bar placement, timer tick cadence, and bounds-overlay dimming checks. Pull-request detection of UI catalog render, surface-map, or `secret-states.json` pin drift (caught on the next `nightly.yml` or stable release run, and the live gate still fails closed). In `test_evidence.py`, protections against overwriting occupied `fetch` destinations, deleting already-published evidence files missing from a re-published source, unintended amendments without `--amend`, publishing symlinks or `.git` metadata, file/directory name swaps, foreign clone directories/remotes, unpushed-commit recovery after push failure, and concurrent-publish conflict or partial-clone blob exclusion — carrying data-loss or unintended-publication risk if `tools/maintenance/evidence.py` regresses. Unit tests of internal CI, cache, package-mirror, pin-refresh, observer, benchmark, release-metadata, changelog, debug-symbol, HTTP-retry, and Proton audit scripts, delayed-capture lock/permission unit cases, release-link/allocator/record-identity/runtime unit checks, and `version_integration` (`--version` manifest wiring). |
| [#2539](https://github.com/putgd/put.gd-desktop/pull/2539) | 47,052 removed, 316 added (111 files deleted, 78 modified) | **A4 (lab harness, surface-driver, and nightly-controller internals):** `tests/desktop/{test_multi_output_review,test_wall_registrar,test_s3_differential,test_imgur_canary,test_tsan_summary,test_wayland_toplevels,test_guest_idle,test_native_acceptance,test_lab_scratch,test_fluidity,test_multi_output,test_record_run,test_cover_player,test_redact_sites,test_rfb_frames,test_restore_evidence,test_rr_loop,test_fault_harness,test_redact_fuzz,test_surface_tray_pixels,test_surface_a11y_bounds,test_surface_clear_screen,test_surface_driver_collection}.py`, `tests/desktop/fixtures/tray/glyphs/`, plus `Layout`/`ReplayAndSignals`/orchestration cases in `test_gui_fuzz_rules.py`, Fedora install-receipt and orchestration/wording cases in `test_surface_nightly_desktops.py`, retry/timeout choreography in `test_package_install.py`, and routine bookkeeping/walkthroughs in `test_surface_driver.py`, `test_surface_compositor_witnesses.py`, `test_surface_outcomes_live.py`, and `test_surface_recipes_{history,links,outcomes,review}.py` (keeps all Tier C lab safety files intact, input-authorization/release/endpoint/ambiguity/hit-target checks in the remaining surface-driver and fuzz files, secret/post-audit receipt/user-state checks in `test_surface_live_evidence.py`, `test_surface_consent.py`, `test_surface_fixtures.py`, `test_surface_clipboard.py`, and `test_surface_appimage.py`, destructive-cleanup/ownership/receipt/unresolved-live-cleanup/`#2534` catalog-job acceptance checks in `test_boat_candidate.py`, `test_boat_snapshots.py`, `test_surface_nightly_desktops.py`, `test_surface_outcomes_live.py`, `test_live_credentials_lab.py`, `test_proton_lab.py`, `test_desktop_lock.py`, and `test_overlay_cleanup.py`, and symlink/hardlink, exact-PID termination, and privilege-boundary checks in `test_package_install.py`). **B2 (offscreen GUI widget and review-timeline suites):** `tests/gui/{test_filmstrip_timeline,test_review_panel,test_tray}.cpp`, `tests/unit/test_filmstrip.cpp`, `gui_settings_responsive_large_text`, and layout/geometry/gesture/playback cases plus selected PageComposer cases in `test_review_window_actions.cpp`, `test_dialogs.cpp`, `test_poster.cpp`, `test_page_composer.cpp`, and `test_settings_{general,capture,destinations,destination_drafts}.cpp` (keeps shown-destination page sharing, stale save/discard and wrong-profile edit protection, custom-uploader token exclusion, `openingExistingConfigurationPreservesExactFileAndRoutes`, reduced safety-control wheel checks for `encryptedLinksMode`, `storageProvider`, `s3AclMode`, `b2LinkMode`, and `b2LinkDays` in `closedControlsLeaveTheWheelToThePane`, recording upload edit-acceptance and plain-Enter refusal, and poster/cover masks). **B3 (synthetic scrolling-capture matrices):** `tests/unit/test_scroll_session.cpp`, `tests/integration/test_scroll_service.cpp`, `tests/fixtures/ScrollSynthetic.{h,cpp}`, `tests/fixtures/scroll_tracker_replay.cpp`, and the 4,020-line synthetic scene matrix in `tests/unit/test_scroll_tracker.cpp` (replaced by a bounded `ScrollTracker` + `MemoryCanvas` memory-safety workload registered in `clang-asan`; `test_scroll_capture_x11.cpp` stays intact). **B4 (AppImage login and file-manager launchers):** `tests/unit/test_strings.cpp` and version-ordering, launcher-walkthrough, and registration-matrix cases in `tests/unit/{test_appimage_login_start.py,test_file_manager_launcher.py,test_portable_appimage.py,test_file_manager_integration.cpp}` (keeps untrusted-replacement refusal, selected-file argument boundaries, and cleanup preserving edited/foreign/symlinked user files). **B5 (provider and Proton helper-reuse integrations):** Proton helper-reuse/timing permutations in `test_proton_transport.cpp` (`test_proton.cpp` stays intact) and routine mock-server walkthroughs in `test_{dropbox,gdrive,imgur,catbox,uguu}_integration.cpp` and `test_dav.cpp` (keeps Dropbox/GDrive token-rotation persistence, account switching after acceptance, immutable-ID deletion, and replacement-file preservation, plus delete-key/userhash non-disclosure, untrusted-reply, and TLS checks). **B6 (OCR engine/model and recording pipeline/job suites):** `tests/unit/{test_paddle_engine,test_ocr_logic,test_ocr_seam,test_pause_timeline,test_adaptive_rate,test_recording_model}.cpp`, `tests/integration/{test_ocr_helper,test_text_job,test_recording_helper,test_recording_pipeline,test_poster_job,test_capture_style}.cpp` (and orphaned fixtures), plus cadence/progress/walkthrough cases in `test_paddle_model.cpp`, `test_export_av_sync.cpp`, `test_ocr_model_download.cpp`, `test_recording_service.cpp`, `test_recording_storage.cpp`, and `test_editor_job.cpp`, and newer-clipboard/adapter-error cases (`newerUserCopyIsNotOverwritten`, `newerUserCopySuppressesQrDispatch`, `unavailableSourceReportsItsAdaptersError`) in `test_text_service.cpp` (keeps OCR non-persistence and secret-code withholding, model cleanup preserving user files/symlinks, edited/sanitized image handoff in `test_editor_job.cpp` and `test_image_job.cpp`, explicit-upload-only recording admission and destination/encryption snapshots, and exported masks and cut-audio exclusion privacy checks). **B7 (mock compositor, desktop-adapter, and IPC walkthroughs):** 31 mock-adapter/compositor/IPC files (`test_native_tray`, `test_kde_{clipboard_import,ownership,shortcuts,shortcut_normalization}`, `test_kwin_windows`, `test_gnome_{extension_setup,image_decode}`, `test_gnome_region.mjs`, `test_labwc_bridge`, `test_hyprland`, `tests/desktop/x11/test_{capture_preparation,native_region_overlay,native_snapshot}`, `test_x11_{capture_decode,clipboard_import,core_clipboard,raw_key_matcher}`, `test_wayland_{acquisition,keyboard_map,data_control_source}`, `test_portal_{streams,global_shortcuts}`, `test_ui_{process,native_lifecycle}`, `test_file_dialog`, `test_host_open`, `test_region_selection`, `test_shortcut_keyboard`, `test_native_session`, `test_geometry`, and `cmake/TestsRegionCapture.cmake` plus orphaned fixtures), and non-safety walkthroughs/parity matrices in `test_cli.cpp`, `test_ui_endpoints.cpp`, `test_budgie_labwc.cpp`, `test_x11.cpp`, `test_gnome_ownership.mjs`, `test_session_client.cpp`, `test_capture_process.cpp`, `test_wayland_region_control.cpp`, `test_gnome_bridge.cpp`, `test_capture_control.cpp`, and `test_mcp.py` (keeps credential entry/reveal refusals, secret-free diagnostics, locked-screen capture refusals, lost mutations never automatically retried, callback-lifetime checks under ASan including `session_client_integration` in `clang-asan`, and bounded raw-image/protocol decoding). **B8 and Tier C trims:** `tests/releases/test_{appimage_notices,appimage_complete_sources,appimage_media_sources,proton_sources,release_bundle}.py`, redundant repeated build/CPack matrices in `tests/cmake/version_contract.cmake` (`json_ref_lifetime_contract.cmake` stays intact; mixed/stale binary and mismatched packaged-identity rejections remain), worker-reuse/lane/progress permutations in `test_s3_worker.cpp`, warm-up/clipboard-format matrices in `test_operations.cpp`, presentation and two album-cancel cases (`cancelAtALaterItemKeepsTheEarlierCover`, `aCancelledAlbumOfLocalImagesComesBackOnItsKeptCopies`) in `test_sensitive_check.cpp`, card-visibility/scroll/sizing/wording cases in `test_settings_credentials.cpp` and `test_history_view.cpp`, and changelog/determinism/inventory permutations in `tests/releases/{test_nightly,test_promote,test_source_archive,test_collect,test_pkgrepo,test_sbom,test_installer,test_native_audit,test_verify_tag}.py`. | Automated CI checks for seasonal tray pixels, lab wall registration, S3 differential harness, Imgur canary, TSan report classifier, guest-idle/multi-output/fluidity/rfb/redact-fuzz/fault-harness internals, and nightly-controller status/retry/issue wording. In A4 (`test_native_acceptance.py`), native keychain ownership checks, bad-receipt rejection before a changed default unlocks, post-login presence-only verification, failed-store cleanup, and ambiguous-create reference checks; in `test_gui_fuzz_rules.py`, monitor-layout restoration (`Layout`) and interrupted-teardown signal/replay checks (`ReplayAndSignals`); and in `test_surface_nightly_desktops.py`, Fedora install-receipt guards (`test_fedora_failed_transaction_cannot_certify_a_previous_install`, `test_fedora_desktop_change_or_binary_mismatch_blocks_install_receipt`) that reject false installation evidence or changes to the desktop under test. Offscreen review timeline gesture/zoom/skim/snapping, review panel layout, filmstrip thumbnail/hw-decode fallback, tray presentation/stage/fade wording, responsive 150%-text layout, and non-safety Settings/Dialog layout coverage; in `test_page_composer.cpp`, `filesDroppedOnTextFieldsAreAddedNotTyped` (private local-path disclosure if dropped files are typed into captions), `aQueuedEditPageReadNeverOverwritesTyping` (lost typed edits during an in-flight edit-page read), and `aRowAddedWhileRemoveAsksIsKept` (removing the wrong row if another row arrives during remove confirmation). Synthetic scroll-tracker stitching quality across complex page shapes, scroll-session cadence/recovery loops, and `scroll_service_integration` state wiring (real desktop scrolling capture still runs in physical acceptance and `scroll_capture_x11`). String-catalog runtime lookup/fallback (`test_strings.cpp`), AppImage version-ordering and watcher/monitor walkthroughs, and per-desktop file-manager registration matrices. Proton helper-reuse/re-warm latency permutations and routine mock-server OAuth/folder/resumable/WebDAV/Imgur/Catbox/Uguu upload walkthroughs. Pure-C++ PaddleEngine DBNet/CTC/tiling/emoji matrices, Tesseract script/emoji heuristics, pause-timeline and adaptive-rate math, recording model/helper/pipeline throughput, poster-job cache, and capture-style integration walkthroughs; in `test_text_service.cpp`, `newerUserCopyIsNotOverwritten` and `newerUserCopySuppressesQrDispatch` (overwriting newer user clipboard contents or dispatching a QR action after a newer copy) and `unavailableSourceReportsItsAdaptersError` (reporting an unavailable capture source cleanly). Mock compositor/D-Bus/Wayland/X11/portal/Hyprland/labwc discovery, shortcut normalization, file-dialog/host-open fallback, native-tray layout, UI-process lifecycle, and MCP-to-CLI parity matrices; in `test_gnome_extension_setup.cpp`, filesystem-safety checks (`editedOwnedCopyCountsAsForeign`, `stagingCleanupDoesNotFollowASymlink`, `removeLeavesForeignCopy`) protecting edited GNOME extensions from overwrite and preventing deletion of foreign or symlink-target files. Unit tests of AppImage notices/SPDX/GPL complete-source/media-source/Proton-source/release-bundle/changelog/determinism inventories (shipped-asset audits and publication/signing/identity guards still run), S3 worker-reuse/lane/progress permutations, operation warm-up and clipboard-format matrices, History/Settings card-visibility/pane-sizing/wording cases, and in `test_sensitive_check.cpp`, duplicate presentation cases plus `cancelAtALaterItemKeepsTheEarlierCover` and `aCancelledAlbumOfLocalImagesComesBackOnItsKeptCopies` (retaining earlier redactions and restoring usable kept copies when a multi-item or album check is cancelled). |

## What went in the first round

Each pull request's diff shows the exact tests it removed.

| Pull request | Lines removed | What went | What no longer gets caught |
| --- | ---: | --- | --- |
| [#1324](https://github.com/putgd/put.gd-desktop/pull/1324) | 591 | `test_build_contract.cpp`, `test_tray_season.cpp`, `test_windows_lab.py`, `test_lab_ui_contract.py`, `test_ui_names.py`, `test_sdk_docs.py` | Seasonal tray date boundaries. Spelling drift between the lab driver and the app's strings. |
| [#1326](https://github.com/putgd/put.gd-desktop/pull/1326) | 372, plus 446 PNGs | The catalog pixel comparison, `ui_catalog_light`, `ui_catalog_text_150`, `tests/gui/catalog-references/`, `update_catalog_references.py` | Automatic detection of moved, recoloured or clipped controls. Review the rendered catalog by eye. |
| [#1329](https://github.com/putgd/put.gd-desktop/pull/1329) | 11,969 | Tests of lab tools that nothing runs automatically (listed below) | An edit that breaks one of those tools shows up the next time someone runs it, not at pull request time. |
| [#1330](https://github.com/putgd/put.gd-desktop/pull/1330) | 5,789 | 456 tests of live lab harness internals across 24 files | Breakage in those mechanics shows as a red or grey nightly desktop cell or a failed manual run. Boat and snapshot breakage appears only when someone uses them. |
| [#1331](https://github.com/putgd/put.gd-desktop/pull/1331) | 1,379 | GUI paint, spacing, geometry and exact-copy pins; hosted-runner recording rate floors; the positive PCManFM restart cases | Moved or restyled controls. Recording throughput on CI, which physical acceptance still measures. PCManFM failing to restart on LXDE or LXQt. |
| [#1328](https://github.com/putgd/put.gd-desktop/pull/1328) | 296 | Tests that matched workflow text and release copy; the second run of the surface contracts | A workflow step being reworded or removed, unless a surviving behavioural test notices. |
| [#1335](https://github.com/putgd/put.gd-desktop/pull/1335) | 448 | Slow timing tests (listed below) | The specific timeouts and grace periods those tests waited out. |

`tests/desktop` lost about half its source. The C++ product tests and
`tests/releases` were mostly kept in this round; the [second round](#second-round)
cut the C++ tests too.

### Dormant-tool test files (#1329)

`test_cover_player.py`, `test_neon_autologin.py`, `test_staging_recovery.py`,
`test_storage_preflight.py`, `test_surface_map.py`, `test_surface_r3_fixtures.py`,
`test_surface_recipes_destinations.py`, `test_surface_recipes_dialogs.py`,
`test_surface_recipes_editor.py`, `test_surface_recipes_events.py`,
`test_surface_recipes_review.py`, `test_surface_recipes_selectors.py`,
`test_surface_recipes_settings.py`, `test_surface_recipes_tray.py`,
`test_surface_recording_bar.py`, `test_surface_tray_fixtures.py`,
`test_surface_tray_input.py`, `test_surface_tray_observations.py`,
`test_tray_progress_lab.py` and `test_wall_vnc_watchdog.py`, all under
`tests/desktop`. The tools themselves were kept.

`test_native_acceptance.py` was reduced to its native keychain ownership and
post-login evidence checks. `test_surface_recipes_history.py` lost 50 tests and
`test_surface_recipes_links.py` lost 51, leaving their wrong-identity, failed-result,
restore and stray-browser checks.

`test_staging_recovery.py` covers code normal lab installs run, unlike the others
on this list. It went because an install failure shows in the nightly check, and
what it guarded was rare races inside a disposable overlay. Nothing else tests
those races.

### Slow timing tests (#1335)

| Test | Unloaded seconds | What it checked |
| --- | ---: | --- |
| Seven `backgroundStartupWaitsForLateTray` rows | 79.8 | Late tray and recovery grace periods |
| Eleven heap-cleanup and preview timing tests in `operations_contract` | 61.8 | Resident memory release cadence and preview admission. Physical memory gates still apply. |
| `recordToggleWaitsForASlowStopThroughTheRealClient` | 16.5 | The real client waiting past a 15 second stop |
| `secondLauncherHasOneDeadlineDespitePartialTraffic`, `secondLauncherWaitsForCompleteDelayedResponse` | 18.6 | Launcher deadlines |
| The 31 second idle wait in the S3 module test | 31.0 | Worker identity after the old thread-pool expiry |
| `successFeedbackWaitsForHoverAndFocusAndFailuresStay` | 19.2 | Editor success and failure feedback timing |
| Seven settings fit tests and the `gui_history_view_text150` run | 23.3 | Layout stability and repeat history behaviour at 150% text |
| `nonresponsiveOwnerKeepsEventLoopAlive` | 14.6 | Responsiveness when a clipboard or capture service stops replying |

## Second round

Feature pull requests between 2026-11-08 and 2026-11-12 added about 13,500
lines of tests back. The second round judged those tests, and the older tests in the same files, against
the same bar. From the commit before the first of them was merged (`0d9830c72`)
to the merge of #1423, `tests/` lost 25,985 lines and gained 624, in 89 files.

| Pull request | Lines removed | What went | What no longer gets caught |
| --- | ---: | --- | --- |
| [#1420](https://github.com/putgd/put.gd-desktop/pull/1420) | 3,429 | Scrolling capture: `scroll_stitcher_contract` went from 257 rows to 10, `scroll_capture_x11` from 16 functions to 2, `scroll_service_integration` from 7 to 3. The page shapes (sticky bars, noise, repeating overlaps, numbered lines, layout changes, live pages, overscroll, slow guests), the X11 image cases, and the state-label rows for Stop, Cancel and a missing selector. | A stitch or control-loop change that gives a wrong image, or ends a capture early, on one of those page shapes. Breakage in the X11 helper's image path. A `holdStart` that releases early. Desktop acceptance captures real pages and judges the stitched image on every desktop. |
| [#1421](https://github.com/putgd/put.gd-desktop/pull/1421) | 12,350 | GUI tests: 111 of 117 History view functions; the Settings appearance, shortcuts and updates suites and most of the others, with `gui_settings_startup_unlock`; `gui_application`, `gui_version`, `gui_window_buttons`, `gui_theme` and `gui_theme_cinnamon_dconf`; `gui_tray`, `gui_tray_art` and `gui_tray_notification_latency`; `wayland_region_overlay`; the review window's footer, layout and workspace suites; 63 of 65 editor window functions and 46 of 53 functions in `test_editor.cpp`. | History and Settings layout, wording, view states and autosave; copy and retry flows going wrong in the UI; the window controller, About, title-bar button order and theme colours; tray state, art and toast timing; review window layout; the editor canvas's display of redactions (the saved and uploaded image is still checked). |
| [#1422](https://github.com/putgd/put.gd-desktop/pull/1422) | 6,809 | Storage, recording and jobs: most of the custom uploader's body-type, reply-style, wording, timeout and Test connection cases; the B2 and S3 validation tables, progress, cancellation, lane and Test connection cases; `s3_module_integration` with its fixture modules; Proton transport timing, progress and helper reuse cases; the recording pipeline's rate measurements; recording service, helper and model walk-throughs, `click_overlay_contract` and `kwin_click_effect_contract`; image and editor job walk-throughs; 96 of 120 `operations_contract` cases. | An uploader body type or reply style other than multipart, JSON or header breaking; wording drift; timeout tuning; the resident mapping the AWS SDK; progress and parallelism regressions; slower Proton uploads from lost helper reuse; recording cadence, which physical acceptance measures; capture naming, byte budgets and slot ordering in the operation queue. |
| [#1423](https://github.com/putgd/put.gd-desktop/pull/1423) | 3,573 | Desktop adapters, capture, tray and Python and JS tests: the pixel, geometry, clipboard, click, region and countdown cases of `budgie_labwc_integration`; most of `labwc_bridge_contract`, `gnome_extension_setup`, `capture_delay_contract`, `bar_placement_contract` (with its single-monitor run) and the scroll notice cases of `native_tray_integration`; walk-throughs in `kwin_transfer_contract`, `gnome_core_transport_integration`, `capture_process_integration`, `kde_ownership`, `x11_core_clipboard` and the GNOME extension's gjs test; 22 lab-recipe pytest cases; `test_ubuntu_mirrors.py`; most of `test_mcp.py` and `test_config_schema.py`. | Wrong pixels, geometry or orientation from labwc capture; clipboard and click-highlight regressions on Budgie; a wrong GNOME extension setup message; delayed capture ordering and validation; a recording bar placed inside the clip or off screen; wrong tray pixels or wording; parity between each MCP tool and its session method. Desktop acceptance drives delayed capture, the recording bar and Budgie capture. |

The pull requests measured the suites they touched before and after:

| Suites | Builder | Before | After |
| --- | --- | ---: | ---: |
| `scroll_stitcher_contract`, `scroll_capture_x11`, `scroll_service_integration` | d69 | 177 s | 20 s |
| GUI and editor tests, offscreen | m74 | about 397 s | about 15 s |
| Storage, recording and job suites (24 CTest entries before, 21 after) | f44 | 267 s | 85 s |
| Desktop adapter suites | k72 | 231 s | 103 s |

[#1426](https://github.com/putgd/put.gd-desktop/pull/1426) brought back
eight functions that #1421 removed and that meet the bar, each cut down to the
check that matters:

| Test | Functions | What they catch |
| --- | --- | --- |
| `gui_application` | `railActionsFlushSettingsAndHideScreenWindowsBeforeDispatch`, `screenRailActionKeepsUnstoredCredentialsInTheirWindow` | A capture started from Settings that leaves put.gd's windows on screen, so a revealed credential could land in a screenshot that uploads |
| `gui_application` | `explicitQuitFlushesFinishedEditsBeforeStoppingTheResident`, `finalCloseWaitsForPendingAutosaveDuringAcceptedSetup`, `closeRejectionRetainsTheDraftAndAllowsRetry` | Settings edits dropped on quit, on close during a save, or after a refused close |
| `gui_editor_window` | `saveCopyFinishesThePendingCropLikeUpload` | Save Copy writing the uncropped image when a crop was drawn but not applied |
| `gui_settings_capture` | `shortcutRecordingCancellationAndFailuresReleaseSuspension` | Global hotkeys left suspended after a failed or cancelled shortcut recording |
| `gui_tray` | `failuresStayBadgedUntilAcknowledged` | A failed upload losing its mark on the tray icon |

It also brought back seven contrast-ratio checks from `gui_theme` as
`gui_theme_contrast`, labelled `nightly` so it ran on pushes to `nightly` and
not on pull requests; [#2534](https://github.com/putgd/put.gd-desktop/pull/2534)
later removed `gui_theme_contrast` in the [third round](#third-round).
The rest of `gui_application`, `gui_tray` and `gui_theme` stays removed.

The second round closed eight `flaky-test` issues. #1402
(`scroll_service_integration`), #635 (`gui_history_view`), #1113
(`recording_pipeline_throughput`), #393 (`operations_contract`) and #1416
(`kwin_transfer_contract`) went with the tests that flaked; none was a product
fault. #1318 (`b2_integration`) was a fault in the test fixture and #1417
(`image_job_integration`) a deadline in the test itself; both were fixed in the
tests. #1332 (`budgie_labwc_integration`)
was a product fault: the countdown helper on Budgie and Hyprland could hang in
Qt Wayland's display teardown, so a cancelled or finished countdown was
reported as `delay_unavailable` at its deadline. #1423 fixed the helper and
removed the test; see [capture monitor, delay and repeat](../design/capture-delay.md#the-countdown).

## Flaky checks removed later

| Pull request | What went | What no longer gets caught |
| --- | --- | --- |
| [#2270](https://github.com/putgd/put.gd-desktop/pull/2270) | In `scroll_capture_x11`'s `theUserScrollsAndNothingIsInjected`, the two checks that judged why a "you scroll" capture fell from 60 to 30 frames a second: whichever thread fell behind (the loop, or the source's grab or copy thread) had to spend at least a tenth of the fallback windows waiting for a CPU, and the loop's own CPU and wait times had to account for the frames it missed (#1535). | A fallback on an idle host, or frames counted as missed that weren't, can now pass. The checks also failed correct fallbacks when the display server, not put.gd's helper, was kept from a CPU: on d69, with Xvfb stopped 80 ms of every 100, they failed 10 of 10 runs. On builds without sanitizers, the test still fails when the thread that fell behind was measured needing more CPU a frame than its budget (one frame interval, two for the loop on an unoptimized build). It still checks the exact image, no skipped frames and no injected input. |
| [#2532](https://github.com/putgd/put.gd-desktop/pull/2532) | In `operations_contract`, the three SQLite `-journal` directory fault-injection tests (`unsavedHistoryResultIsRememberedAndFixedByARestart`, `historyWriteRefusedDuringTheRunIsRememberedEvenIfLaterWritesSucceed`, `refusedCopyOutcomeWriteIsRemembered`, #393). In `collision_policy_integration`, the hardcoded `quit.elapsed() < 2000` wall-clock check in `quitKillsTheHelperOfAHeldDeletion` (#1642). In `file_uploads`, the prose-pinning, `routes()`/`fileManagerTypes()`, unlinked clipboard-text refusal, rule-refusal classification, copied-file-list split, batch-limit, folder-zip, settings-validation, and split-part retry subcases of `imageHostSendsOtherUploadsToItsLink` (#2446). | Regressions in remembering failed History writes (upload results, mid-run checkpoints, and automatic copy outcomes) when SQLite cannot create its rollback journal, including refusing `retry`/`retryLocalSave` before taking a slot or starting work, once-per-session `historyResultsUnsaved` notification, and restart recovery followed by reconciliation without uploading again (`failedHistoryReadsAreNotRemembered` and `refusedLocalSaveWriteKeepsTheOperationSnapshot` still run). A slow quit of a held S3 deletion that stays under the test timeout (`quitKillsTheHelperOfAHeldDeletion` still checks that shutdown kills `putgd-s3-worker` instead of waiting out the 10-minute request timeout, blocks the queued overwrite, preserves the intent, and reconciles on retry). For an image-only host's Other uploads link: copy drift, `routes()`/`fileManagerTypes()`, unlinked clipboard-text refusal, rule-refusal classification (`isRuleRefusal`, `otherUploadsFixes`, `refusedByRule`), `request.parts` notice grouping, copied-file-list splitting, whole-selection batch-limit enforcement on copied splits, all-or-nothing refusal when a copied folder cannot be zipped, `Settings::validate` checks for `otherUploads`, and split-part retry bookkeeping (`imageHostSendsOtherUploadsToItsLink` still guards refusing unlinked mixed-file uploads with zero uploads and routing linked non-images and clipboard text to the linked destination, and `imageHostLinkKeepsDiagnosticsAndPassphrase` and `otherUploadsOnlyWhereTheCardShows` still run). |

## Removed with the code they tested

| Pull request | What went | What no longer gets caught |
| --- | --- | --- |
| [#1774](https://github.com/putgd/put.gd-desktop/pull/1774) | The fake-`appimageupdatetool` tests in `update_appimage_install_child` (`zsyncRunsTheHostToolWithItsCaBundleOnThePinnedRelease`, `aFailedZsyncFallsBackToTheDownload`, `zsyncOutputThatIsNotTheReleaseFallsBack`, `withoutTheMirrorTheToolIsNotRun`) and `findsTheHostsZsyncToolAndPinsTheRelease` and `cleansTheToolsOutput` in `update_appimage_install_files` | Nothing: put.gd no longer runs an external zsync tool. Its own zsync client is covered by `zsyncReusesTheRunningImageAndFetchesOnlyTheRest` and `aZsyncThatCantFinishFallsBackToTheDownload`. The latter also covers what `zsyncOutputThatIsNotTheReleaseFallsBack` caught: a zsync result that matches its `.zsync`'s SHA-1 but not the signed SHA-256 falls back with `verification_failed:sha256`. `withoutZsyncToolDownloadsFromTheMirrorAndKeepsABackup` became `aDownloadInstallsFromTheMirrorAndKeepsABackup`, which forces `method: download`. |

## Also changed in CI

[#1336](https://github.com/putgd/put.gd-desktop/pull/1336) ran
`ui_catalog_render` on a pull request only when a changed path could alter the
catalog. [#2534](https://github.com/putgd/put.gd-desktop/pull/2534)
moved catalog rendering and its surface-map and secret-state checks off pull
request and push CI altogether: `putgd-ui-catalog` remains buildable in `dev`,
while `nightly.yml`'s `ui-catalog` job (and tagged stable release runs in
`ci.yml`) render the exact-build catalog with `tools/ci/check_catalog_render.py --sharded`
and run `surface_map.py check` and `tools/lab/surface_driver/gate.py check-catalog`.
See [ci.md](../release/ci.md).
An incomplete render, surface map mismatch or secret-state mismatch therefore
fails on the next nightly or stable release run, and a secret-state mismatch
still makes the live gate fail closed until it is fixed.
Purely visual changes are not compared at any stage.

## If a regression shows up

Find the row that covers it, in any round or under "Flaky checks removed later". To bring a test back, take it from
the pull request that removed it, with `git revert` for a whole batch or by
copying the one function. Most second-round removals are functions or rows in
files that still exist; copy those from the pull request's parent commit. Fix any flakiness before it returns, and keep it only if it meets
the bar at the top of this page.

The flake ledger reopens a closed `flaky-test` issue when a test that still exists
fails and then passes its retry on a run that can write to the tracker. A test that
fails both attempts fails the job instead.
