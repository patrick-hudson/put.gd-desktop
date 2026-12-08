# settings area: migration progress

Branch `strings/settings` from `feat/strings-migration-base` (a776f06). Builder: aurora-amd,
`/var/home/patrick/work/strings-settings` in the `putgd-build` Toolbx.

## Files done (all of `tools/strings/worklists/settings.json`)

SettingsWindow.cpp/.h, ErrorLogPage, ShortcutEditor, CustomUploaderPanel/.h, CatboxPanel, DavDestinationPanel,
DropboxPanel, EncryptedLinksPanel, GDrivePanel, GcsPanel, ImgurPanel, SftpPanel, UguuPanel, SettingsDav,
SettingsDropbox, SettingsGDrive, SettingsImgur. The scanner finds no prose literal in them outside the catalog
or `allow.tsv`.

- `migrate.py --apply`: 1,528 literals (two runs; the second with `section()` read as the local helper,
  not `QString::section`).
- Hand rewrites: about 290 catalog entries (each listed in `justified/settings.tsv`), covering glued
  sentences, `count == 1` ternaries made real plurals, clause forms (update channels, install "how"
  clauses), per-kind entries instead of re-cased nouns (custom uploader rows, SFTP and S3 secrets,
  local copy folders), and `{token}` text moved to `code` params.
- `check_identical.py --baseline ac785af31`: 0 differ, 0 missing, 0 unsourced; 5 entries differ on
  purpose (plurals that used to read "1 files"/"1 log records"/"1 records were dropped"/"1 days").
- `allow.tsv`: 125 settings-area entries, all identities the scanner files as prose (role names, page
  keys, JSON keys, combo data, object-name parts, brands, the limit keyword `Auto`).
- The plan file now lists only literals that stay: identities the work list promoted from another
  occurrence of the same text (its rows are keyed by file+text, so one user row makes every occurrence
  user).

## Open questions for the lead

1. No list helper exists on the base branch. Comma lists stay `join(", ")` (missing OCR languages,
   secret names, changed hotkeys).
2. Re-punctuation of foreign messages stays: `endSentence()` (ShortcutEditor, SettingsWindow) and the
   folder chooser's lower-cased error; `actionLabel(...).toLower()` in "Remove %{action} exception"
   (the label comes from core's action table). They need clause forms from their producers.
3. Layout splits that read composed text, not decisions: the destination list item's `label\nstate`
   and `destinationStateLines()` splitting on " · ".
4. Widget-text comparisons the enforce check will list (all pre-existing, none decides on catalog
   words except the two below): `edit->text()==foreverText` (the retention field's Forever keyword)
   and `profileLabel_->text()==defaultName` (was the new destination renamed?).
5. migrate.py can mint ids whose last segment is an entry field (`text`, `other`); renamed to `*_label`.
   Its `--apply` re-analyses and refuses the local `section(page, title, text)` helper as surgery.
6. The operation line in the diagnostics dialog shows the raw state id (failed/partial/interrupted);
   kept byte-identical as a `code` param.
