# Final pass: progress

Branch `strings/final` from `origin/strings/integration-fixes` (6c082ecec: all seven areas plus the
integration fixes, on nightly ac785af31). Builder: aurora-amd, `putgd-build` Toolbx,
`/var/home/patrick/work/strings-final` (blobless clone), logs in `/var/home/patrick/work/strings-final-logs`,
`nice -j4`.

| # | Step | State |
| --- | --- | --- |
| 1 | Prove the pre-rebase tree (full build, render both schemes, pixel + text compare with render-ac785af31) | running |
| 2 | Window titles: topic entries + `core.window.title` | done (build check pending) |
| 3 | Widget-text check narrowed, ENFORCE on | |
| 4 | Remaining sentence surgery | |
| 5 | Rebase onto current origin/nightly, migrate new literals | |
| 6 | Prove the rebased tree (new baseline render, compare, check_identical at the new base) | |
| 7 | Full build, ctest, six contract groups on the rebased head | |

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
