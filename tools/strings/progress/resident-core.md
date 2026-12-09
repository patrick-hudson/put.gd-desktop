# resident, core, encrypt and cli areas: string catalog migration progress

Plans: tools/strings/plans/{resident,core,encrypt,cli}.json. Sites rewritten by hand carry
`refuse: "hand: ..."`; sites that stay literal carry `refuse: "literal: ..."` and an allow.tsv entry
(block "# resident, core, encrypt and cli areas" at the end).

## Done
- List helper: `putgd::strings::list(items, Conjunction::And|Or)` in src/core/StringsList.{h,cpp}
  (in putgd_strings), `core.list.*` entries, rows in tests/unit/test_strings.cpp.
- Every file in tools/strings/worklists/{resident,core,encrypt,cli}.json applied.
- Hand rewrites: ByteSize unit labels; SensitiveText (whole plurals + list helper); DestinationRules and
  StorageProvider size-limit sentences; CommandText output summaries; ArtifactStore folder limits;
  TextJobProtocol copy notification; FileUploads refusals; OperationService refusals, album, cleanup
  notice; HelperSupervisor (whole message per helper, HelperKind); HistoryService deletion sentences;
  PageService item reasons; UpdateService/UpdateInstall channel messages; UploadClient; LocalServer;
  LoginStartup; main.cpp launcher errors; Litterbox and link-expiry warnings.
- Self-parse fixed: "Upload didn't start." lead stripping (OperationService inputRefusal, FileUploads
  refusal) and the alternatives/advice tails (FileUploads withOtherUploadsFix, link reasons) now use
  `Error::withoutLead` / `Error::cause` (in-process only, never serialized).
- Kept as marked legacy: HistoryService's read of stored English ("confirm whether the partial file"),
  HistoryService's check-error embedding (chops its full stop), OperationService's cleanup reason
  (adds a full stop, looks for S3's AbortMultipartUpload action name).
- Error log resolution words come from the catalog; stored text is unchanged (English identical).
- file-manager-script.sh's notification is a placeholder filled from the catalog when the script is
  written; the written script is byte-identical.

## Builds and tests (2026-12-08)
- d69 ~/work/strings-resident-core, full dev build (nice -j4): passes.
- ctest on d69 (nice -j4): 191 of 191 pass.
- check_identical.py --baseline ac785af31: 1621 identical, 0 differ, 0 missing, 0 unsourced, 240 justified.
- tests/ci/test_strings.py: passes (report mode); with ENFORCE's checks run on these areas' files:
  no prose outside the catalog, no unused ids, no compared output, no widget-text reads.
- contracts.py release (in a git clone on d69), proton, lab, observer, evidence: pass.
- Surface pytest on d69: 565 passed, 5 skipped.

## For the lead
- cmake: putgd_log, putgd_text_protocol, putgd_capture_style (Core.cmake), putgd_encrypt_page
  (Encrypt.cmake), putgd_minisign (Executables.cmake), putgd_session_protocol, putgd_ui_control
  (Ui.cmake), putgd_capture_control (Platform.cmake), putgd_http_rules (Http.cmake, same line as the
  storage branch) and putgd-record + 3 record tests (Recording.cmake, same lines as record-editor)
  link putgd_strings; ByteSize.h now includes putgd/strings/core.h.
- ByteSize::labels stays, marked legacy, while storage text on the base calls it; drop it after the
  storage branch merges (storage stopped calling it).
- tools/strings/migrate.py puts the new #include after the last #include even inside #if/#else
  blocks; I moved 18 of them to the top level. Other areas may have the same.
- Error gained two in-process fields (withoutLead, cause); toJson is unchanged.
