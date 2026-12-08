#include "TrayMenu.h"
#include "core/CommandText.h"
#include "core/Settings.h"
#include <functional>

namespace putgd::traymenu {
namespace {
constexpr int retired = -1;
struct Row { Kind kind; const char* action; const char* label; int parent; const char* name; };
// ID = position + 1. Never reorder, remove or reuse an entry; retire it.
constexpr Row rows[] {
 /* 1*/ {Kind::Command, "region", "", 0, "region"},
 /* 2*/ {Kind::Command, "window", "", 58, "window"},
 /* 3*/ {Kind::Command, "desktop", "", 58, "desktop"},
 /* 4*/ {Kind::Command, "clipboard", "", 0, "clipboard"},
 /* 5*/ {Kind::Command, "edit", "", 0, "edit"},
 // 6 was traySeparatorScreenshots; retired by the consolidated layout (#2342).
 /* 6*/ {Kind::Separator, "", "", retired, ""},
 /* 7*/ {Kind::Command, "settings", "Settings", 0, "preferences"},
 // 8 was "History": the same action, the main window on History, under the name that says what it opens.
 /* 8*/ {Kind::Command, "history", "Open put.gd", 0, "history"},
 // 9 was "Recent activity", which opened the same History page.
 /* 9*/ {Kind::Command, "", "", retired, ""},
 // 10 was traySeparatorEditing; retired by the consolidated layout (#2342).
 /*10*/ {Kind::Separator, "", "", retired, ""},
 // 11 was "About put.gd"; About stays in the window's menu and ui.show.
 /*11*/ {Kind::Command, "", "", retired, ""},
 /*12*/ {Kind::Command, "quit", "Quit put.gd", 0, "trayQuit"},
 /*13*/ {Kind::Submenu, "", "Edit image", 0, "edit-sources"},
 /*14*/ {Kind::Command, "edit-clipboard", "Edit clipboard image", 13, "trayEditClipboard"},
 /*15*/ {Kind::Command, "edit-file", "Edit an image file…", 13, "trayEditFile"},
 /*16*/ {Kind::Command, "record", "", 0, "record"},
 // Hidden until a stable update is available; its label names the version (#293, #2342).
 /*17*/ {Kind::Command, "update", "Update available", 0, "update"},
 // 18 was "Destinations", a tab of the window "Open put.gd" opens.
 /*18*/ {Kind::Command, "", "", retired, ""},
 /*19*/ {Kind::Info, "", "", 0, "trayUploadStatus"},
 /*20*/ {Kind::Command, "cancel-upload", "", 0, "trayCancelUpload"},
 /*21*/ {Kind::Separator, "", "", 0, "trayStatusSeparator"},
 /*22*/ {Kind::Command, "failed-uploads", "", 0, "trayFailedUploads"},
 /*23*/ {Kind::Submenu, "", "", 0, "trayOutputSummary"},
 /*24*/ {Kind::Info, "", "", 23, "trayOutputRow0"},
 /*25*/ {Kind::Info, "", "", 23, "trayOutputRow1"},
 /*26*/ {Kind::Info, "", "", 23, "trayOutputRow2"},
 /*27*/ {Kind::Info, "", "", 23, "trayOutputRow3"},
 /*28*/ {Kind::Info, "", "", 23, "trayOutputRow4"},
 /*29*/ {Kind::Info, "", "", 23, "trayOutputRow5"},
 /*30*/ {Kind::Command, "capture-settings", "Change output…", 23, "trayChangeOutput"},
 // #1363, from 31.
 /*31*/ {Kind::Command, "monitor", "", 58, "monitor"},
 /*32*/ {Kind::Command, "repeat", "", 58, "repeat"},
 /*33*/ {Kind::Submenu, "", "", 0, "trayCaptureDelay"},
 /*34*/ {Kind::Choice, "delay-0", "", 33, "trayCaptureDelay0"},
 /*35*/ {Kind::Choice, "delay-3", "", 33, "trayCaptureDelay3"},
 /*36*/ {Kind::Choice, "delay-5", "", 33, "trayCaptureDelay5"},
 /*37*/ {Kind::Choice, "delay-10", "", 33, "trayCaptureDelay10"},
 /*38*/ {Kind::Info, "", "", 23, "trayOutputRow6"},
 /*39*/ {Kind::Command, "scroll", "", 58, "scroll"},
 /*40*/ {Kind::Info, "", "", 23, "trayOutputRow7"},
 // 41, Copy text (#1428).
 /*41*/ {Kind::Command, "text", "", 59, "text"},
 // 42 was trayRecordingStatus; retired (#2342) as 43 carries the phase in-place over 16.
 /*42*/ {Kind::Info, "", "", retired, ""},
 /*43*/ {Kind::Command, "show-recording", "Show recording", 0, "trayShowRecording"},
 /*44*/ {Kind::Info, "", "", 33, "trayDelayHotkeys"},
 /*45*/ {Kind::Info, "", "", 23, "trayOutputRow8"},
 /*46*/ {Kind::Separator, "", "", 23, "trayOutputSeparator"},
 /*47*/ {Kind::Separator, "", "", 0, "traySeparatorClipboard"},
 /*48*/ {Kind::Separator, "", "", 0, "traySeparatorSettings"},
 // 49 was traySeparatorQuit; retired by the consolidated layout (#2342).
 /*49*/ {Kind::Separator, "", "", retired, ""},
 // #2079: Capture region with Encrypt on for this upload, inside Other captures when its destination can encrypt.
 /*50*/ {Kind::Command, "region-encrypted", "Capture region (encrypted)", 58, "trayRegionEncrypted"},
 // 51, Copy image from region (#2178): inside Copy from region.
 /*51*/ {Kind::Command, "copyimage", "", 59, "copyimage"},
 // 52, Scroll capture & edit (#2183, #2342): inside Edit image.
 /*52*/ {Kind::Command, "scrolledit", "", 13, "scrolledit"},
 // From 53, the Upload/Make group separator and its rows (reparented into 60 by #2342).
 /*53*/ {Kind::Separator, "", "", 0, "traySeparatorUpload"},
 /*54*/ {Kind::Command, "upload-files", "", 60, "trayUploadFiles"},
 // Shown where the file manager's encrypted entry is (OperationService::encryptedEntryState).
 /*55*/ {Kind::Command, "upload-files-encrypted", "Upload encrypted files…", 60, "trayUploadEncryptedFiles"},
 // Reads "Continue album (N)" while the album draft has items or typed text.
 /*56*/ {Kind::Command, "album", "", 60, "trayAlbum"},
 /*57*/ {Kind::Command, "album-images", "", 60, "trayAlbumImages"},
 // From 58, the consolidated depth-1 submenus and submenu separators (council 2026-12-06, #2342).
 /*58*/ {Kind::Submenu, "", "Other captures", 0, "other-captures"},
 /*59*/ {Kind::Submenu, "", "Copy from region", 0, "copy-sources"},
 /*60*/ {Kind::Submenu, "", "Files & albums", 0, "files-and-albums"},
 /*61*/ {Kind::Separator, "", "", 13, "traySeparatorEditScroll"},
 /*62*/ {Kind::Separator, "", "", 60, "traySeparatorFilesAlbums"},
 // 63: under the album rows while no destination can show an album; opens Destinations (council 2026-12-08).
 /*63*/ {Kind::Command, "album-host", "Add host for albums…", 60, "trayAlbumHost"},
};
constexpr int total = sizeof(rows) / sizeof(rows[0]);
// Output detail rows in order: the first six, then 38, 40 and 45.
int outputIndex(int id) { return id >= 24 && id <= 29 ? id - 24 : id == 38 ? 6 : id == 40 ? 7 : id == 45 ? 8 : -1; }
const Row& row(int id) { return rows[id - 1]; }
// Concise recording phase inside "Show recording (<phase>)", fitting Omarchy's 24-glyph card.
QString recordingRowLabel(const QString& recording) {
 if (recording.isEmpty()) return QStringLiteral("Show recording");
 QString shortPhase;
 if (recording == QLatin1String("Setting up the recording")) shortPhase = QStringLiteral("setup");
 else if (recording == QLatin1String("Ready to record")) shortPhase = QStringLiteral("ready");
 else if (recording == QLatin1String("Recording")) shortPhase = QStringLiteral("live");
 else if (recording == QLatin1String("Recording paused")) shortPhase = QStringLiteral("paused");
 else if (recording == QLatin1String("Stopping the recording")) shortPhase = QStringLiteral("ending");
 else if (recording == QLatin1String("Reviewing the recording")) shortPhase = QStringLiteral("review");
 else if (recording == QLatin1String("Saving a copy of the recording")) shortPhase = QStringLiteral("saving");
 else if (recording == QLatin1String("Encoding the recording")) shortPhase = QStringLiteral("encode");
 else if (recording.size() <= 7) shortPhase = recording.toLower();
 return shortPhase.isEmpty() ? QStringLiteral("Show recording") : QStringLiteral("Show recording (%1)").arg(shortPhase);
}
}

int count() { return total; }
bool known(int id) { return id == 0 || (id > 0 && id <= total && row(id).parent != retired); }
Kind kind(int id) { return id == 0 ? Kind::Submenu : row(id).kind; }
QString action(int id) { return id == 0 ? QString{} : QString::fromLatin1(row(id).action); }
QString name(int id) { return id == 0 ? QString{} : QString::fromLatin1(row(id).name); }
int parent(int id) { return id == 0 ? retired : row(id).parent; }

QList<int> children(int id) {
 // Explicit display order for the consolidated tray menu (#2342), decoupled from
 // Settings::actionTable() so MainWindow's CommandBand and Settings::presentationOrder()
 // keep their own order.
 if (id == 0) return {19, 20, 22, 21, 1, 58, 5, 13, 59, 16, 43, 53, 4, 60, 47, 33, 23, 48, 8, 7, 17, 12};
 if (id == 13) return {52, 61, 14, 15};
 if (id == 23) return {24, 25, 26, 27, 28, 29, 38, 40, 45, 46, 30};
 if (id == 58) return {32, 2, 31, 3, 39, 50};
 if (id == 59) return {41, 51};
 if (id == 60) return {54, 55, 62, 56, 57, 63};
 QList<int> result;
 for (int child = 1; child <= total; ++child) if (row(child).parent == id) result.append(child);
 return result;
}

Shown shown(int id, const State& state) {
 Shown s;
 if (id == 0) return s;
 const auto& r = row(id);
 const auto command = QString::fromLatin1(r.action);
 s.label = Settings::actionGroup(command) >= 0 ? Settings::actionLabel(command) : QString::fromUtf8(r.label);
 if (r.kind == Kind::Info) s.enabled = false;
 const auto shortcutAction = command == QLatin1String("region-encrypted") ? Settings::regionEncryptedActionName()
  : command == QLatin1String("upload-files") ? Settings::uploadFilesActionName()
  : command == QLatin1String("upload-files-encrypted") ? Settings::uploadEncryptedActionName()
  : command == QLatin1String("album-images") ? Settings::albumImagesActionName()
  : command;
 if (Settings::shortcutOrder().contains(shortcutAction)) s.shortcut = state.shortcuts.value(shortcutAction);
 const bool block = !state.upload.isEmpty() || state.attention;
 switch (id) {
 case 16: s.conditional = true; s.visible = state.recording.isEmpty(); break;
 case 43: s.label = recordingRowLabel(state.recording); s.conditional = true; s.visible = !state.recording.isEmpty(); break;
 case 19: s.label = state.upload; s.conditional = true; s.visible = !state.upload.isEmpty(); break;
 case 20: s.label = state.uploads > 1 ? QStringLiteral("Cancel all uploads…") : QStringLiteral("Cancel upload"); s.conditional = true; s.visible = s.enabled = !state.upload.isEmpty(); break;
 case 22: s.label = state.attentionLabel; s.conditional = true; s.visible = state.attention; break;
 case 21: s.conditional = true; s.visible = block; break;
 case 17: if (!state.update.isEmpty()) s.label = state.update; s.conditional = true; s.visible = !state.update.isEmpty(); break;
 case 23: s.label = state.output; break;
 case 33: s.label = commandtext::trayDelayTitle(state.delay); break;
 case 44: s.label = commandtext::hotkeysImmediate(); s.conditional = true; s.visible = state.delay > 0 && !state.hotkeysDelay; break;
 case 50: s.conditional = true; s.visible = state.encryptedRegion; break;
 case 52: s.label = QStringLiteral("Scroll capture & edit"); break;
 case 55: s.conditional = true; s.visible = state.encryptedUpload; break;
 // No destination can show an album: a new one can't start, but an unfinished one still opens.
 case 56: if (const auto shown = unfinishedAlbum(state); !shown.isEmpty()) s.label = shown; else s.enabled = state.albumsAvailable; break;
 case 57: s.label = QStringLiteral("Album from images…"); s.enabled = state.albumsAvailable || !unfinishedAlbum(state).isEmpty(); break;
 case 60: if (!unfinishedAlbum(state).isEmpty()) s.label = QStringLiteral("Album draft & files"); break;
 case 63: s.conditional = true; s.visible = !state.albumsAvailable && unfinishedAlbum(state).isEmpty(); break;
 default: break;
 }
 if (r.kind == Kind::Choice) { const int seconds = command.mid(6).toInt(); s.label = commandtext::delayChoice(seconds); s.toggle = seconds == state.delay ? 1 : 0; }
 if (const int index = outputIndex(id); index >= 0) { s.label = state.outputRows.value(index); s.conditional = true; s.visible = index < state.outputRows.size(); }
 return s;
}

QString unfinishedAlbum(const State& state) {
 // The count alone: Omarchy's tray card shows about 20 characters of a row, and the count must survive it
 if (state.albumItems > 0) return QStringLiteral("Continue album (%1)").arg(state.albumItems);
 return state.albumTyped ? QStringLiteral("Continue album") : QString{};
}

bool dispatches(int id, const State& state) {
 if (id <= 0 || !known(id) || action(id).isEmpty()) return false;
 const auto s = shown(id, state);
 return s.visible && s.enabled;
}

QString text(const State& state) {
 QStringList lines;
 std::function<void(int, int)> walk = [&](int id, int depth) {
  for (const int child : children(id)) {
   const auto s = shown(child, state);
   if (!s.visible) continue;
   const QString indent(depth * 4, ' ');
   QString line;
   if (kind(child) == Kind::Separator) line = "────";
   else {
    line = s.toggle == 1 ? "● " : s.toggle == 0 ? "○ " : QString{};
    line += kind(child) == Kind::Info ? "[" + s.label + "]" : s.label;
    if (kind(child) == Kind::Submenu) line += "  ▸";
    if (!s.shortcut.isEmpty()) line += "    " + commandtext::hotkeyText(s.shortcut);
   }
   lines << indent + line + QString("    #%1").arg(child);
   if (kind(child) == Kind::Submenu) walk(child, depth + 1);
  }
 };
 walk(0, 0);
 return lines.join('\n') + '\n';
}
}
