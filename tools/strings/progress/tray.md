# tray area progress

Branch strings/history-tray (shared with the history area).

## Done (not yet built)
- src/ui/TrayMenu.cpp, src/ui/TrayMenu.h: table labels point at accessors; Show recording (phase) rows are whole entries.
- src/ui/NativeTray.cpp: notification button, tooltip fallbacks, D-Bus error reply.
- src/ui/TrayController.cpp, .h: tooltip lines, phase words, clipboard sentence, completion title and message,
  split-request notice, failure reasons (clause + sentence forms), diagnostics, file manager, update, sensitive prompt.

## Left
- Build and run test_tray, test_strings, contract groups on m74.
- allow.tsv entries for protocol literals the scanner flags (D-Bus names, dbusmenu key names, JSON keys).
- Justifications for hand entries (tools/strings/justified/tray.tsv).

## Questions for the lead
- No shared list helper on the base: TrayController has a local andList/orList on tray.list.* entries.
- FileUploads::typePhrase gives a mid-sentence phrase; the output rows still raise its first letter (core area).
- failureReason's fallback still lowers another area's Error.message into a clause (no clause form exists).
