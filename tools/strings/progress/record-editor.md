# record and editor areas: migration progress

Branch `strings/record-editor` from `feat/strings-migration-base` (a776f06). Builder: aurora-amd,
`/var/home/patrick/work/strings-record-editor` in the `putgd-build` Toolbx (`nice`, `-j4`).

## Files done

All of `tools/strings/worklists/record.json` (`src/record/**`) and `tools/strings/worklists/editor.json`
(`src/editor/**`, `src/ui/EditorWindow.*`, `ImageEditor.cpp`, `EditorText.cpp`, `BlurRadius.h`). Restricted
to these files, the scanner finds no prose literal outside the catalog or `allow.tsv`, and no catalog id is
unused.

- `migrate.py --apply`: 785 record and 595 editor literals (1,380), then by hand: identities the work list
  promoted put back (GStreamer descriptions, an sscanf format, debug-log labels, the secret matcher's
  keywords, a font-metrics sample).
- Hand rewrites: 213 catalog entries (each in `justified/record.tsv` / `justified/editor.tsv`): glued
  error suffixes (`"X: " + reason`), label + time sentences, per-edge and per-kind whole sentences instead
  of re-cased words (`edge.toLower()`, `kindLabel().toLower()`, `audioName().toLower()`,
  `labels[i].toLower()`), format titles, undo notes, canvas summaries joined from whole sentences, real
  plurals (covers not shown, marks none selected, added/removed suggested redactions), key names in the
  editor's keyboard help and the review's gesture list.
- `check_identical.py --baseline ac785af31`: 0 differ, 0 missing, 0 unsourced. Non-identical on purpose
  (in the TSVs): "1 more cover not shown" (was "1 more covers"), "Insert places an arrow/an ellipse" (was
  "a arrow"/"a ellipse"; the sentence is now whole per kind), and "That change wasn't applied: <reason>"
  no longer adds a full stop to a refusal that has none (it used to chop and re-add them).
- Self-parse fixed: the review panel row's accessible name no longer replaces "–" in its own span (a
  spoken span entry); cut-edge object names no longer come from the shown edge word; the editor's colour
  swatch and padding object names no longer come from catalog text; the editor's Cancel/Discard and blur
  label key on state, not on the button's words; the review's advice dialog no longer cuts "Export
  failed: " off its own status line (`showExportError` keeps the reason).
- `allow.tsv`: 113 record/editor entries, all identities (role names, JSON keys and status values, icon
  names, object-name parts, D-Bus members, GStreamer syntax, putgd-record lab output, the secret
  matcher's keywords, libc error words parsed from outside).
- Plans list only literals that stay (71 record, 114 editor), each with its reason.
- CMake: `putgd_strings` linked into `putgd-record`, `putgd_quick_redact` (Ui.cmake, one line) and the
  record test targets that compile these sources (Recording.cmake, TestsScroll.cmake).

## List-helper sites (plain join for now; the lead swaps them)

- `ScrollBar.cpp` `select_done_or_press_keys`: finishing keys joined with ", ".
- `ReviewPanel.cpp` `gesture_keys_action`: gesture keys joined with " or ".
- `EditorWindow.cpp` `redacttext_takes_categories(_optional)`: category ids joined with ", " and " and ".
- `FilmstripTimeline.cpp` `more_covers_not_shown` names and `MediaProbe.cpp` encoder names: comma lists.

## Open questions for the lead

1. The recording bar title "put.gd recording controls" lives in `src/core/RecordingModel.h`
   (`recording::controlBarTitle`, core area); record files only use the constant. Its `translate=false`
   entry belongs with core.
2. `ReviewWindow::refreshStatus` still checks a retryable export error's words ("save", "export",
   "upload") before adding "Couldn't export the recording: ". It needs the resident's `raise` to carry
   `error.code` (`src/app/RecordingService.cpp`, resident area); marked legacy in the code. The libc and
   FFmpeg words ("No space left", "Permission denied") stay as an external parser.
3. `tests/gui/ui_catalog.cpp:1886` now calls `showExportError(reason)` (one line, so the scene renders the
   same advice text without the self-parse).
4. Layout reading composed text from the resident: `Overlays.cpp` makes the target label's dimensions
   non-breaking after its last " · " and measures the part after it.
5. Widget-text change detection the enforce check lists (not decisions on catalog words):
   `Overlays.cpp` time label, `ReviewPanel.cpp` time fields (user-typed text).
6. `RecordSession.cpp` `exporting_to_upper` re-cases the format id (`mp4` → `MP4`), an identity, not
   catalog text.

## Verified (aurora-amd, putgd-build Toolbx, full dev build at 07279dbf1)

- Build rc=0; ctest 196/196 passed (`-j4`); contracts release, proton, lab, observer, evidence rc=0;
  surface pytest 569 passed, 1 skipped.
- `compare_renders.py` against `render-ac785af31`: 760 images and 670 text dumps, 0 images differ; 6 text
  changes, all the canvas summary's "Insert places an arrow/an ellipse" (justified above).
- `tests/ci/test_strings.py` passes in report mode; with ENFORCE on, my files list no prose outside the
  catalog and no unused id (only the widget-text change detection in open question 5).
