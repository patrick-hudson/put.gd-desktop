# integration fixes: progress

Branch `strings/integration-fixes` from `origin/strings/integration` (269c9c86d). Builder: d69,
`~/work/strings-integration` (rsync of tracked files, `nice -j4`).

| # | Item | State |
| --- | --- | --- |
| 1 | Thousands separators: `number` param type | done |
| 2 | History inspector rows from facts | done |
| 3 | One list helper | done |
| 4 | Remove `ByteSize::labels` | done: no caller left after the storage merge |
| 5 | Recording bar title `translate=false` | done: core.recording_model.control_bar_title |
| 6 | Export errors keyed on `error.code` | done |
| 7 | Two Settings comparisons | done |
| 8 | Sentence surgery | done: 4 rewritten, the rest listed |
| 9 | `migrate.py` include placement and ids | done |
| a | `Ui::railWidth()` from catalog entries | done |
| b | `CommandText` output rows as fields | done |
| c | SettingsWindow chooser failure uses `FileDialog::Result::clause` | done (with 8) |
| d | PageComposer destination check full stop (with 8) | kept, marked legacy: stored check reason |
| e | GNOME extension copy refreshed on any bundled file change | done |

## 1. Thousands separators
- generate.py: param type `number` (C++ only), filled by `detail::localNumber` = `QLocale().toString`;
  a plural's count may be `int` or `number`.
- Every nightly site that grouped a count (`QLocale().toString(n)`; there was no `%L1`) was matched to its
  catalog entry: history.model.items, history.window.items/matching_items/characters now `number`.
  The inspector's album count printed plain digits on nightly, so it got its own int entry
  (history.window.album_items). EditorWindow's word and character counts were still glued literals;
  now editor.editor_window.word_count/character_count (`number`).
- `QLocale(QLocale::English)` sites (OperationService, ScrollCaptureService, ScrollBar) still format at
  the call site into string params: unchanged. Every other int param printed plain digits on nightly.
- test_strings.cpp `groupsNumberParamsTheUsersWay` (n=1234, en_US and de_DE).

Merged `origin/strings/integration` 135a75704 (platform-ui) after item 1: 7,877 identical, 0 differ. Item 1's audit
covers platform and ui too: no nightly site there grouped a count with `QLocale()`; TooLargePrompt formats with
`QLocale(QLocale::English)` at the call site, unchanged.

## 2. History inspector rows
- `HistoryModel::saidKeys` / `inspectorRowSaid` / `inspectorLink`: the Upload, Local copy, Link and Remote file rows
  are left out when the outcome line's facts (and the shown no-local-copy note's, plus `note:uploaded` for its
  sentences about the uploaded file) carry the key that says the same thing. Facts the rows read got their own keys
  (`waiting`, `uploading`, `review`, `creating_link`; they were all `working`).
- Free text (a stored error, an operation note, a refusal cause, a page reason) is no longer searched for row words:
  a row can now show where such a message happened to contain its word.
- tests/gui/test_history_view.cpp `inspectorRowsFollowFactKeysNotWords`: ~69k states, rows equal to the old word
  search, and equal again with every fact reworded.

## 3. One list helper
- `putgd::strings::list` gained `Conjunction::None` ("a, b, c", names with no conjunction, core.list.middle) and
  `putgd::strings::chained` ("2 and 4 and 5": only the sxcu key-part notes, which always read so).
- Moved onto it, byte-identical (each site's 2-item and 3+-item forms checked against nightly):
  storage `TextList.h` (deleted; `storage.common.comma_pair`/`and_pair` removed), TrayController `andList`/`orList`
  (`tray.list.*` removed), HistoryWindow's deletion lists and Copy text's "characters and codes" (`history.list.*`,
  `history.window.and_pair` removed), OtherUploadsCard's "such as" examples (two at most), CustomUploaderPanel
  secrets, ShortcutEditor changed hotkeys, SettingsWindow missing and uncovered OCR languages, ScrollBar finishing keys,
  MediaProbe encoders, EditorCommands presets, FilmstripTimeline hidden covers, ReviewPanel gesture keys (two at
  most), ReviewWindow zoom levels, EditorWindow redactText categories, PageComposer names and changed parts
  (`ui.page_composer.list.last` removed; `list.more`, "and N more", stays its own entry).
- The tray's three-action "A, B or C" change (was "A or B or C") is now justified on core.list.or_end.

## 6. Export errors
- RecordingService's "raise" sends `code`, and `namesStep` when the error's details carry it. ReviewWindow adds
  "Couldn't export the recording: " to a retryable error whose code is an export-step failure
  (recording_export_failed, recording_unsupported, invalid_request, local_save_failed, file_exists, recording_io,
  recording_incompatible, recording_helper_timeout/unresponsive/closed/protocol/start_failed/start_timeout) and whose
  message doesn't name the step.
- Messages that name the step but share a code with ones that don't carry `details.namesStep`: "The export produced
  no file" (resident and ClipExporter) and "Invalid export request" (RecordSession). Every catalog message of those
  codes was checked: the clause lands exactly where the old word check put it. Codes not in the list (upload and
  destination refusals, cancelled, recording_busy, input_excessive, recording_helper_exited/crashed, whose messages
  say "upload" or "export") never get it.
- libc/FFmpeg phrases ("No space left", "Permission denied") are still parsed: external text.
- test_review_window_actions `exportErrorsAreHeadedByTheirCode`.

## 7. Settings comparisons
- History retention's Forever choice: the field's `forever` property, set when the choice puts its words in the field
  (or the combo lands on it), cleared by any other text; `showsForever` reads it. The reset button reruns when the
  combo changes on its own. Typing the words "Keep forever" by hand no longer counts as the choice.
- Custom uploader import: renames the destination only while it still has the name Add destination offered and
  the person accepted unedited (`Ui::askText` now reports `edited`; `defaultNamed_`, cleared by any change of the
  name). A saved destination that happens to be called "Custom
  uploader", or one whose name was typed back to it, keeps its name.
- Tests: test_settings_advanced `retentionForeverFollowsTheChoiceNotItsWords`, test_settings_destination_drafts
  `customUploaderImportNamesOnlyAFreshDestination`.

## e. GNOME extension copy
- GnomeExtensionSetup refreshed a same-version managed user copy only when extension.js's hash changed. It now
  compares every bundled file and the file list (`bundleDiffers`): strings.js, metadata.json, a file added.
- test_gnome_extension_setup `changedBundleFileRefreshesTheCopy` (strings.js alone, metadata.json alone, a new file,
  and nothing copied when nothing changed).

## 8. Sentence surgery
Rewritten (catalog text made in this build):
- SettingsWindow `chooserFailureText` lower-cased the chooser's error and added a full stop: it takes
  `FileDialog::Result::clause` now (item c); the entry carries the full stop.
- TrayController's Output rows raised the first letter of `typePhrase`: `typePhrase(types, start)` gives
  core.image_types.images_start ("Images"); "images" and the format-name list (via the list helper) came out of
  literals in ImageTypes.h.
- SettingsWindow "Remove %{action} exception" lower-cased core's action label: one whole entry per routed action
  (`remove_exception_for.*`).
Kept, marked legacy (stored English or any producer's text, no producer to give a clause form):
- PageComposer: a destination check's stored reason gets a full stop (item d); `leftOutReason` fallback lowers an
  unknown stored reason.
- HistoryService: stored "confirm whether the partial file" and pre-`details.cleanup` records; HistoryModel "Page · ";
  HistoryWindow stored page errors and " Try again".
Left for the lead (each needs every producer of Error.message to give a clause or sentence form, or wording work):
- `endSentence()` adds a full stop to resident/adapter Error.message: ShortcutEditor (10 sites), SettingsWindow
  (9 sites: update, OCR pack download, install, Paddle).
- TrayController `failureReason` lowers and chops any Error.message without a known code.
- HistoryService `readdedMessage` chops a storage check error's full stop into parentheses.
- OperationService cleanup notice ends a storage message with a full stop; HistoryWindow page left-out reasons get one.
- Dialog `topic()` cuts " — put.gd" off window titles: 64 title entries carry it; a title format entry
  ("%{topic} — put.gd") and topic entries would replace it.

## 9. migrate.py
- `include_at`: the new `#include "putgd/strings/<area>.h"` goes after the last file-level `#include`: never inside
  `extern "C"`, `#if/#ifdef/#else` or after a `.moc` include; a header's include guard counts as file level; after
  `#pragma once` when there is no include.
- `_segment`: an id segment is never an entry field (`text`, `other`, `one`, `count`, `params`, `context`,
  `translate`, `used_by`) or a reserved word: `_label` is added. A file named like a field gets an `f_` topic.
- Fixture tests: `test_apply_puts_the_include_at_file_level`, `test_ids_never_end_in_an_entry_field`.
- The tree had 7 more misplaced strings includes (Overlays.cpp's broke the build once core.h was needed outside its
  `#ifdef`): UploadClient (after the .moc), LayerShellRegionOverlay, Overlays, RecordSession, FileDialog, ImageEditor,
  RegionOverlay (inside `#if`). Moved to file level. S3Module's stays in its `#else`, the only branch that uses it.

## a. railWidth
- `Ui::railWidth()` measures the History and Settings rail labels from the entries those windows show; its 11
  allow.tsv probes are gone.

## b. CommandText output rows
- `OutputSummary::parts`: each row's names and its outcome's segments, built from the same state as `rows` (the
  destination name is one segment even when it holds ": " or " · "). MainWindow's Capture output menu lays out
  from `parts` instead of splitting `rows` on ": " and " · ". `rows` are unchanged.
- New pieces: core.command_text.default_label, all_actions_label, no_local_copy, destination_with_local_copy.
- test_settings `outputRowsSayTimingOnlyWhereItIsTrue` checks the pieces, a destination named "Team: A · B", and that
  every row is its names + ": " + its segments joined with " · ".

## Verified (d69 ~/work/strings-integration, full dev build, nice -j4)
- Build rc=0; ctest 191/191 passed (-j4).
- contracts.py release, proton, lab, observer, evidence: pass (git copy ~/work/strings-integration-git);
  surface pytest 570 passed.
- check_identical.py --baseline ac785af31: 8056 identical, 0 differ, 0 missing, 0 unsourced.
- tests/ci/test_strings.py passes; with ENFORCE on, every check passes but the widget-text one (44 reads, most are
  set-if-changed; it has no allowlist).
