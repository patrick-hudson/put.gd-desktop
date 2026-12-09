# resident, core, encrypt and cli areas: string catalog migration progress

Plans: tools/strings/plans/{resident,core,encrypt,cli}.json. Sites rewritten by hand carry
`refuse: "hand: ..."`; sites that stay literal carry `refuse: "literal: ..."` and an allow.tsv entry.

## Done
- List helper: `putgd::strings::list(items, Conjunction::And|Or)` in src/core/StringsList.{h,cpp}
  (in putgd_strings), `core.list.*` entries, test rows in tests/unit/test_strings.cpp.
- core: every file in tools/strings/worklists/core.json applied; hand rewrites: ByteSize unit labels,
  SensitiveText (whole plurals + list helper), DestinationRules/StorageProvider size-limit sentences,
  CommandText output summaries, ArtifactStore folder limits, TextJobProtocol copy notification,
  Settings/SettingsService MiB texts, TextJob, Update, OrtLoader. Compiles (putgd_core, test_strings on d69).

## Left
- encrypt, cli, resident.
- allow.tsv entries, justified TSVs, check_identical, ENFORCE run, full ctest, contract groups.

## For the lead
- cmake/Core.cmake: putgd_log, putgd_text_protocol and putgd_capture_style link putgd_strings.
- ByteSize::labels stays (marked legacy) while storage text on the base still calls it; drop it after
  the storage branch merges.
