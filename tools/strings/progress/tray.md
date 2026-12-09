# tray area progress

Branch strings/history-tray (shared with the history area).

## Done (built and tested on m74)
- src/ui/TrayMenu.cpp, src/ui/TrayMenu.h: table labels point at accessors; Show recording (phase) rows are whole entries.
- src/ui/NativeTray.cpp: notification button, tooltip fallbacks, D-Bus error reply.
- src/ui/TrayController.cpp, .h: tooltip lines, phase words, clipboard sentence, completion title and message,
  split-request notice, failure reasons (clause + sentence forms), diagnostics, file manager, update, sensitive prompt.

- allow.tsv covers the protocol literals the scanner flags; hand entries are sourced or in justified/tray.tsv.
- gui_tray (8,640-state clipboard test), native_tray_integration and strings_catalog_contract pass on m74.
- The menu's update row uses tray.update.title: a second entry with the same English made test_strings.cpp,
  which finds its slot by that text, patch the wrong slot.

## Questions for the lead
- No shared list helper on the base: TrayController and HistoryWindow each have a local one on tray.list.* /
  history.list.* entries; hoist to core. Three History actions now read "A, B or C" (was "A or B or C").
- FileUploads::typePhrase gives a mid-sentence phrase; the output rows still raise its first letter (core area).
- failureReason's fallback still lowers another area's Error.message into a clause (no clause form exists).
