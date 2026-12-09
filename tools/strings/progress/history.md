# history area progress

Branch strings/history-tray (shared with the tray area).

## Done
- src/ui/HistoryWindow.cpp, HistoryModel.cpp/.h, HistoryDrag.cpp, OtherUploadsCard.cpp/.h, ActivityStrip.cpp: every
  user, message and agent literal comes from src/strings/en/history.toml; what stays is in tools/strings/allow.tsv.
- HistoryModel hands the window facts (text, role, tone, key, outcome; FactsRole) and the delegate lays out and
  colours from them: no status text is split on " · " or compared with catalog words any more.
- The deletion confirmation and pagesLine are whole sentences (history.deletion.*): agreement lives in plural entries
  and sentence-start name forms; lists go through history.list.*.
- check_identical: 0 differ, 0 missing; hand entries are sourced or justified in tools/strings/justified/history.tsv.
- gui_history_view passes on m74.

## Left for the lead
- Inspector rows (HistoryWindow::updateSummary) still decide which rows repeat the outcome line by finding catalog
  words in its shown text (commented as legacy). A state-keyed version needs the outcome's facts and the note's
  kind; left because the containment rules are fuzzy and a wrong port changes which rows show.
- Legacy parses of stored English (stored page errors, "Page · " names, " Try again" advice) are kept, marked
  legacy and allowlisted; their producers need clause forms or codes.
