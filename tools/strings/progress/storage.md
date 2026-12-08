# storage area: string catalog migration progress

Plan: tools/strings/plans/storage.json. Hand-rewritten sites carry `refuse: "hand: ..."`, sites that
stay literal (identifiers, protocol text, server output) carry `refuse: "literal: ..."`.

## Done
- src/storage/worker/ProviderExchange.{h,cpp}: unconfirmedEnding/startFailureMessage replaced by
  whole storage.exchange.* messages (unconfirmedMessage, StartSubject).
- src/storage/worker/WorkerStdio.cpp
- B2Common.cpp, B2Provider.cpp
- CatboxCommon.cpp, CatboxProvider.cpp
- Exchange policies of every provider (DAV, Dropbox, GCS, GDrive, HTTP, Imgur, Uguu) rewritten.

## Left
Everything else in tools/strings/worklists/storage.json.

## For the lead
- cmake/{Catbox,Dav,Dropbox,GDrive,Gcs,Http,Imgur,Sftp,Uguu}.cmake: the *_rules and sftp_wire
  libraries now link putgd_strings (their sources include putgd/strings/storage.h).
