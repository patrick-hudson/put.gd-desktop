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
