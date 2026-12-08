# settings area: migration progress

Branch `strings/settings` from `feat/strings-migration-base`. Plan: `tools/strings/plans/settings.json`
(after `--apply` it holds only what's left for a person). Builder: aurora-amd, `/var/home/patrick/work/strings-settings`.

## Done
- `migrate.py --apply`: 1,495 literals, after dropping role names, combo data, JSON keys and page keys the
  work list filed as user (its first row per text promoted every occurrence).
- Hand rewrites: CustomUploaderPanel (row text per list, not a glued noun; object names keyed by list),
  DavDestinationPanel, DropboxPanel, GDrivePanel, ImgurPanel, EncryptedLinksPanel, SftpPanel,
  SettingsDav, SettingsDropbox, SettingsGDrive, SettingsImgur.

## Left
- ErrorLogPage, ShortcutEditor, SettingsWindow (hand rewrites, self-parse sites, page names).
- allow.tsv entries for identities the scanner files as prose (JSON keys, role names, object names).
- Build, ctest, contract groups, Settings render scenes on aurora.

## Questions for the lead
- No list helper exists on the base branch; comma lists stay `join(", ")` for now.
- migrate.py can mint an id whose last segment is an entry field (`text`, `other`): renamed by hand to `*_label`.
