# Final pass: progress

Now on nightly 31e5acb59 (step 5); the pre-rebase history is `strings/final-prerebase` (7d366eaea).

Branch `strings/final` from `origin/strings/integration-fixes` (6c082ecec: all seven areas plus the
integration fixes, on nightly ac785af31). Builder: aurora-amd, `putgd-build` Toolbx,
`/var/home/patrick/work/strings-final` (blobless clone), logs in `/var/home/patrick/work/strings-final-logs`,
`nice -j4`.

| # | Step | State |
| --- | --- | --- |
| 1 | Prove the pre-rebase tree (full build, render both schemes, pixel + text compare with render-ac785af31) | done: 7d366eaea 0 pixels, only justified text |
| 2 | Window titles: topic entries + `core.window.title` | done |
| 3 | Widget-text check narrowed, ENFORCE on | done |
| 4 | Remaining sentence surgery | done: 1 fixed, rest legacy-listed |
| 5 | Rebase onto current origin/nightly, migrate new literals | done: 31e5acb59 |
| 6 | Prove the rebased tree (new baseline render, compare, check_identical at the new base) | done: 0 pixels, only justified text |
| 7 | Full build, ctest, six contract groups on the rebased head | done: all pass |

## 1. Pre-rebase proof
First run, 6c082ecec (aurora `strings-final`, full dev build with `-DPUTGD_UI_CATALOG_RENDER=ON`, build rc=0; render
`/var/home/patrick/work/strings-final-logs/render-6c082ecec`, both schemes, every shard rc=0):
`compare_renders.py render-ac785af31 render-6c082ecec`: 760 images and 670 text dumps compared, **48 images differ,
722 strings changed** (full output: `tools/strings/progress/final-evidence/compare-6c082ecec-vs-ac785af31.txt`, JSON on
aurora `strings-final-logs/compare-6c082ecec.json`).

Justified (in `justified/*.tsv`): "1 selected files" → "1 selected file" (history.window.selected_files, 336),
"a arrow"/"a ellipse" → "an …" (editor canvas descriptions, 6).

Not justified, three regressions, each from a set-if-changed widget read rewritten to dodge the old widget-text check
or from the catalog fixture:
- History inspector outcome line ("Uploaded · Shared link", "Link revoked", …) blank: `HistoryOutcome::refresh` cached
  the HTML in `html_` instead of reading `text()`, and `loadSelectedItem` clears the label, so the same HTML was never
  set again (250 text changes; the 625–1957 px diffs). Restored nightly's `if(text()!=html)`.
- History inspector action row (Open, QR code, Edit…, Copy text) kept its labels when it should drop them to icons:
  `HistoryActionRow` compared a `historyShownLabel` property that starts empty, so clearing the labels never ran
  (84 text changes; the command-band and history diffs). Restored nightly's `if(button->text()!=text)`.
- "Couldn't open the file/folder chooser: the desktop's file chooser did not answer." lost its clause in the UI
  catalog scenes 55/56: the catalog's fixture `FileDialog::Result` had no `clause` (every real failure path sets one).
  The fixture now carries it.
Also restored: SettingsWindow's "Waiting for destination setup…" notice is set only when it changed (nightly's
set-if-changed; the branch re-sent the feedback on every flush).
The narrowed widget-text check (step 3) allows these reads, so no workaround is needed.

Re-proof, 7d366eaea (the pre-rebase head: 6c082ecec + steps 2–4 + the three fixes; same tree, incremental build
rc=0; render `/var/home/patrick/work/strings-final-logs/render-7d366eaea`, every shard rc=0):
`compare_renders.py render-ac785af31 render-7d366eaea`: 760 images and 670 text dumps compared, **0 images differ**,
0 missing, 0 new, 342 strings changed, all justified: 336 × "1 selected files" → "1 selected file"
(history.window.selected_files), 4 × "a arrow" → "an arrow" (editor.editor_canvas.insert_places_arrow), 2 × "a ellipse"
→ "an ellipse" (insert_places_ellipse). Output: `tools/strings/progress/final-evidence/compare-7d366eaea-vs-ac785af31.txt`
(JSON on aurora `strings-final-logs/compare-7d366eaea.json`). This also proves steps 2–4 changed nothing visible.

## 2. Window titles
- The 64 entries that held "<topic> — put.gd" now hold the topic only. Ids ending `_put_gd`/`_put` became
  `<name>_topic`; the rest kept their ids. Each context says core.window.title wraps it.
- `core.window.title` = "%{topic} — put.gd", the one title format.
- `Ui::confirm`, `Ui::askText` and `Ui::chooseColor` (and `PageComposer::ask`) take the topic: the heading is the
  topic and the window title is `core.window.title(topic)`. `topic()`, which cut " — put.gd" off the window
  title, is gone, and so is its allow.tsv entry. `showHelp` builds "Help — put.gd" the same way.
- Every other use (setWindowTitle, FileDialog titles, notices) wraps its topic in `core.window.title`.
- check_identical: a text-dump source with `"wrap": "core.window.title"` is compared as the whole title (the wrap
  entry with this entry as `%{topic}`). 60 sources carry it; the other 4 titles were hand rewrites already
  justified (preview, QR code, export failed, recording error), their reasons updated.
- check_identical --baseline ac785af31: 8056 identical, 0 differ, 0 missing, 0 unsourced.
- tests/gui/test_dialogs.cpp passes topics now and checks the window titles ("Discard recording — put.gd",
  "Clear logs — put.gd", "New Proton folder — put.gd") and the askText heading.

## 3. Widget-text check, ENFORCE on
- `test_code_does_not_read_its_own_widget_text` now matches only a widget's text()/currentText()/windowTitle()/
  toolTip()/placeholderText()/tabText()/itemText() (optionally trimmed/re-cased) compared (==, !=, compare),
  startsWith/endsWith/contains/indexOf'd, or split/section'd against a string literal or a catalog accessor call,
  either side of the comparison. A variable on the other side (set-if-changed, "still what we put there") and a cut
  at a character ('\n', '\t') pass.
- Fixtures (`WidgetText`): 11 real cases found (literal, wrapped literal, accessor, reversed, trimmed/re-cased,
  tabText, currentText/tr, section and split at words); 10 allowed (set-if-changed, property comparison, line cuts).
- The 44 old hits drop to 8, all identities, in the new `tools/strings/allow-widget-text.tsv` (path, sha1 of the
  matched text, reason; a stale entry fails): Catbox's API reply, Qt's two QColorDialog button texts, the S3
  storage class code, the S3 endpoint URL, the byte-limit "auto" keyword (2), a reference path suffix.
- `ENFORCE = True`: the whole tree passes (prose outside the catalog 0, unused ids 0, widget reads 0 unallowed).

## 4. Sentence surgery
Fixed (byte-identical):
- HistoryWindow's "Nothing to add." notice added a full stop to any left-out reason without one. The resident's
  reasons there are codes (page.addToDraft: `no_file`, `page`, `running`, …) and never ended with one; the one
  History adds ("This entry has no file.") already does. The resident's lines now come from
  `history.window.left_out_code` ("%{name}: %{reason}." with a code param), History's from `left_out_item`.
  Found on the way, not changed (no rewording here): the notice shows the resident's raw codes ("a.png: no_file.")
  where PageComposer maps the same codes to phrases (`leftOutReason`). Follow-up.

New check: `test_messages_are_not_cut_into_other_sentences` finds a message ended as a sentence (`endSentence`,
`+= '.'`, `? text : text + "."`), cut at its full stop (`endsWith('.')` + `chop(1)`) or re-cased
(`.left(1).toLower()`, `s[0] = s[0].toLower()/toUpper()`), with fixtures both ways. What is left is in
`tools/strings/legacy-surgery.tsv` (path, sha1 of the matched text, reason; a stale entry fails).

Legacy, for a follow-up issue (each needs every producer of the embedded message to give a clause or sentence
form, or wording work):
- ShortcutEditor `endSentence` on a hotkey backend's Error.message: 10 sites (lines 1461, 1465, 1692, 1770, 1820,
  1823, 1877, 1982, 2181, 2350) plus the helper.
- SettingsWindow `endSentence` on update, OCR pack download, install and Paddle errors: 9 sites (1142, 1150, 1173,
  1272, 1289, 2427, 2971, 3031, 3752) plus the helper.
- SettingsWindow diagnostics package `unavailableReason`: a destination's error ended as a sentence (801) and the
  fallback raised to a capital (805).
- TrayController `failureReason`: an uncoded error's message lowered and its full stop chopped (505, 507).
- HistoryService `readdedMessage`: the destination check's message without its full stop, in parentheses (362).
- OperationService cleanup notice: the storage message ended with a full stop (4095).
- PageComposer: `leftOutReason` fallback lowers an unknown stored reason (93); a destination check's stored reason
  gets a full stop (816).
- EditorWindow `showSaveFailed`: the chooser error or QSaveFile's errorString turned into a clause (961).
- ImageEditor report save: the reason ended as a sentence (288).
Not prose, listed as such: DNS host root dot (HttpCommon 489, PublicUrl 17/82), a decimal's trailing point
(SettingsWindow 345).

## 5. Rebase onto nightly 31e5acb59
- Fetched nightly: 53 commits past ac785af31, 47 files; 6 of them also changed on the branch.
- The branch is 119 commits plus 8 merges of parallel area branches that share the catalog, allow.tsv and the text
  dumps, so a commit-by-commit rebase would replay those conflicts many times. It is one squashed commit on nightly
  instead (b4e7f445e); the history stays at `strings/final-prerebase` (7d366eaea).
- Conflicts: TrayController (nightly's `otherUploads` takes the provider registry: our catalog rows with nightly's
  call) and ImgurBrowser (nightly reworded the browser messages and rebuilt the guardian launch: nightly's side,
  then its literals migrated). Everything else merged cleanly.
- New literals from nightly, migrated (c217b2547). The planner (`migrate.py --plan` on the 8 nightly-touched source
  files) also lists allowlisted identities, so the ENFORCE prose check named the real ones: 7.
  - OperationService (#2464) `reason + " Or upload it without encryption."`: glued, hand rewritten as
    `resident.operation_service.encrypt_unavailable_refusal` ("%{reason} Or upload it without encryption."), justified.
  - ImgurBrowser: 4 unchanged texts back on their ids (the_browser_set_imgur_uploads, the_browser_chosen_imgur_uploads,
    couldnt_start_the_browser, couldnt_start_the_browser_safely); 2 nightly rewordings:
    imgur_uploads_need_chromium_chrome takes the new text, put_gd_can_use_firefox → put_gd_can_use_flatpak_browser.
    The storage dump records those two at the new base.
- On the rebased tree: test_strings (ENFORCE) passes; `check_identical.py --baseline 31e5acb59`: 8056 identical,
  0 differ, 0 missing, 0 unsourced, 1819 justified. The tool takes any baseline (it reads each file with
  `git show <baseline>:<file>`); only its usage line named ac785af31.

## 6. Rebased proof (code head c217b2547 on nightly 31e5acb59)
- New baseline: plain nightly 31e5acb59 plus `strings-baseline/textdump.patch`, full build (aurora
  `strings-base-31e5acb59`, rc=0), rendered both schemes (every shard rc=0) to
  `/var/home/patrick/work/strings-baseline/render-31e5acb59` (README and manifest.sha256 beside it).
- The rebased branch, same build and render (`strings-final`, incremental from 7d366eaea, rc=0;
  `strings-final-logs/render-c217b2547`).
- `compare_renders.py render-31e5acb59 render-c217b2547`: 760 images and 670 text dumps, **0 images differ**, 0 missing,
  0 new, 342 strings changed, all justified (the same 336 + 4 + 2 as step 1). Output:
  `tools/strings/progress/final-evidence/compare-c217b2547-vs-31e5acb59.txt`; JSON on aurora
  `strings-final-logs/rebased/compare.json`.
- `check_identical.py --baseline 31e5acb59`: 8056 identical, 0 differ, 0 missing, 0 unsourced, 1819 justified.

## 7. Checks on the rebased head (aurora `putgd-build` Toolbx, nice, -j4; logs in `strings-final-logs/rebased/`)
- Full dev build with `-DPUTGD_UI_CATALOG_RENDER=ON`: rc=0.
- ctest -j4: 196/196 passed.
- contracts.py release (includes tests/ci/test_strings.py with ENFORCE on and tests/unit/test_strings_tools.py),
  proton, lab, observer (18 tests OK; its two `"passed": false` lines are the deadline and interrupt recipes'
  receipts), evidence: all rc=0, in the git clone.
- Surface pytest: 569 passed, 1 skipped.
- MCP integration (tests/integration/test_mcp.py with the built putgd-cli and putgd): 10 tests OK.
- The commits after c217b2547 touch only tools/strings/progress/, its evidence files and check_identical's usage
  line; test_strings and test_strings_tools pass on the final head too.

## Follow-ups (for issues)
- Legacy sentence surgery: the list under step 4 (`tools/strings/legacy-surgery.tsv`).
- History's "Nothing to add." notice shows the resident's left-out reason codes raw ("a.png: no_file."), where the
  album window maps them to phrases.
