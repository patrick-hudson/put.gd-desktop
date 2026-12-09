# storage area: string catalog migration progress

Plan: tools/strings/plans/storage.json. Sites rewritten by hand carry `refuse: "hand: ..."`; sites that
stay literal (protocol text, identifiers, text matched in server or ssh output) carry
`refuse: "literal: ..."` and an entry in tools/strings/allow.tsv.

## Done (every file in tools/strings/worklists/storage.json)
- worker/: ProviderExchange `unconfirmedEnding` and `startFailureMessage` replaced by whole
  `storage.exchange.*` messages (`unconfirmedMessage`, `Unconfirmed`, `Place`, `StartSubject`);
  new header-only `TextList.h` (comma and "and" lists through the catalog).
- b2, catbox, dav, dropbox, gcs, gdrive, http, imgur, proton, s3, sftp, uguu: provider, common and
  worker files.
- Shared entries: `storage.transport.*` (network reason clauses of every worker), `storage.common.*`
  (text repeated across providers), `storage.brand.*` (translate = false).
- Self-parse fixed: DavWorkerMain compared `r.detail` with "the secure connection failed"; it now
  reads a `tlsFailed` flag.
- Ident leaks fixed: Nextcloud test share status and test-file removal status went into messages
  raw; they are whole per-status sentences now.

## Builds and tests (2026-12-08)
- d69 ~/work/strings-storage, full dev build (nice -j4): passes.
- ctest on d69: all 191 tests pass (the 32 storage tests, then the other 159).
- check_identical.py --baseline ac785af31: 1262 identical, 0 differ, 0 missing, 0 unsourced, 556 justified.
- tests/ci/test_strings.py with ENFORCE on, storage only: no prose outside the catalog, no unused ids, no compared output.
- contracts.py release, proton, lab, observer, evidence: pass (workstation, uv with pytest and cmake).
- Surface pytest: 567 pass; 2 accessibility-rect tests fail identically on the base commit.

## For the lead
- cmake/{Catbox,Dav,Dropbox,GDrive,Gcs,Http,Imgur,Sftp,Uguu}.cmake: the *_rules and sftp_wire
  libraries link putgd_strings (their sources include putgd/strings/storage.h).
- tools/strings/allow.tsv: a storage block appended at the end; other areas append there too.
- Kept byte-identical on purpose: "a argument name is empty…" and "A argument has an empty or
  unusable name." (HttpCommon), "its its settings" when sxcuFieldName falls back. Wording fixes are
  out of scope for this migration.
- `storage.common.and_pair` / `comma_pair` stand in for the shared list helper, which the base
  doesn't have yet; swap them when it lands.
- Only English change: storage.dav_worker_main.share_expiry_days reads "1 day" instead of "1 days".
