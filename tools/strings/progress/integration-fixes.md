# integration fixes: progress

Branch `strings/integration-fixes` from `origin/strings/integration` (269c9c86d). Builder: d69,
`~/work/strings-integration` (rsync of tracked files, `nice -j4`).

| # | Item | State |
| --- | --- | --- |
| 1 | Thousands separators: `number` param type | done |
| 2 | History inspector rows from facts | |
| 3 | One list helper | |
| 4 | Remove `ByteSize::labels` | |
| 5 | Recording bar title `translate=false` | |
| 6 | Export errors keyed on `error.code` | |
| 7 | Two Settings comparisons | |
| 8 | Sentence surgery | |
| 9 | `migrate.py` include placement and ids | |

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
