#include "TrayMenu.h"
#include "core/CommandText.h"
#include "core/Settings.h"
#include "putgd/strings/tray.h"
#include <functional>

namespace putgd::traymenu {
namespace {
constexpr int retired = -1;

// label is the row's fixed catalog text, or nullptr when shown() names it from State or the action table.
using Label = QString (*)();
struct Row { Kind kind; const char* action; Label label; int parent; const char* name; };
// ID = position + 1. Never reorder, remove or reuse an entry; retire it.
constexpr Row rows[] {
 /* 1*/ {Kind::Command, "region", nullptr, 0, "region"},
 /* 2*/ {Kind::Command, "window", nullptr, 58, "window"},
 /* 3*/ {Kind::Command, "desktop", nullptr, 58, "desktop"},
 /* 4*/ {Kind::Command, "clipboard", nullptr, 0, "clipboard"},
 /* 5*/ {Kind::Command, "edit", nullptr, 0, "edit"},
 // 6 was traySeparatorScreenshots; retired by the consolidated layout (#2342).
 /* 6*/ {Kind::Separator, "", nullptr, retired, ""},
 /* 7*/ {Kind::Command, "settings", [](){return strings::tray::menu::settings();}, 0, "preferences"},
 // 8 was "History": the same action, the main window on History, under the name that says what it opens.
 /* 8*/ {Kind::Command, "history", [](){return strings::tray::menu::open_putgd();}, 0, "history"},
 // 9 was "Recent activity", which opened the same History page.
 /* 9*/ {Kind::Command, "", nullptr, retired, ""},
 // 10 was traySeparatorEditing; retired by the consolidated layout (#2342).
 /*10*/ {Kind::Separator, "", nullptr, retired, ""},
 // 11 was "About put.gd"; About stays in the window's menu and ui.show.
 /*11*/ {Kind::Command, "", nullptr, retired, ""},
 /*12*/ {Kind::Command, "quit", [](){return strings::tray::menu::quit();}, 0, "trayQuit"},
 /*13*/ {Kind::Submenu, "", [](){return strings::tray::menu::edit_image();}, 0, "edit-sources"},
 /*14*/ {Kind::Command, "edit-clipboard", [](){return strings::tray::menu::edit_clipboard();}, 13, "trayEditClipboard"},
 /*15*/ {Kind::Command, "edit-file", [](){return strings::tray::menu::edit_file();}, 13, "trayEditFile"},
 /*16*/ {Kind::Command, "record", nullptr, 0, "record"},
 // Hidden until a stable update is available; its label names the version (#293, #2342).
 /*17*/ {Kind::Command, "update", [](){return strings::tray::update::title();}, 0, "update"},
 // 18 was "Destinations", a tab of the window "Open put.gd" opens.
 /*18*/ {Kind::Command, "", nullptr, retired, ""},
 /*19*/ {Kind::Info, "", nullptr, 0, "trayUploadStatus"},
 /*20*/ {Kind::Command, "cancel-upload", nullptr, 0, "trayCancelUpload"},
 /*21*/ {Kind::Separator, "", nullptr, 0, "trayStatusSeparator"},
 /*22*/ {Kind::Command, "failed-uploads", nullptr, 0, "trayFailedUploads"},
 /*23*/ {Kind::Submenu, "", nullptr, 0, "trayOutputSummary"},
 /*24*/ {Kind::Info, "", nullptr, 23, "trayOutputRow0"},
 /*25*/ {Kind::Info, "", nullptr, 23, "trayOutputRow1"},
 /*26*/ {Kind::Info, "", nullptr, 23, "trayOutputRow2"},
 /*27*/ {Kind::Info, "", nullptr, 23, "trayOutputRow3"},
 /*28*/ {Kind::Info, "", nullptr, 23, "trayOutputRow4"},
 /*29*/ {Kind::Info, "", nullptr, 23, "trayOutputRow5"},
 /*30*/ {Kind::Command, "capture-settings", [](){return strings::tray::menu::change_output();}, 23, "trayChangeOutput"},
 // #1363, from 31.
 /*31*/ {Kind::Command, "monitor", nullptr, 58, "monitor"},
 /*32*/ {Kind::Command, "repeat", nullptr, 58, "repeat"},
 /*33*/ {Kind::Submenu, "", nullptr, 0, "trayCaptureDelay"},
 /*34*/ {Kind::Choice, "delay-0", nullptr, 33, "trayCaptureDelay0"},
 /*35*/ {Kind::Choice, "delay-3", nullptr, 33, "trayCaptureDelay3"},
 /*36*/ {Kind::Choice, "delay-5", nullptr, 33, "trayCaptureDelay5"},
 /*37*/ {Kind::Choice, "delay-10", nullptr, 33, "trayCaptureDelay10"},
 /*38*/ {Kind::Info, "", nullptr, 23, "trayOutputRow6"},
 /*39*/ {Kind::Command, "scroll", nullptr, 58, "scroll"},
 /*40*/ {Kind::Info, "", nullptr, 23, "trayOutputRow7"},
 // 41, Copy text (#1428).
 /*41*/ {Kind::Command, "text", nullptr, 59, "text"},
 // 42 was trayRecordingStatus; retired (#2342) as 43 carries the phase in-place over 16.
 /*42*/ {Kind::Info, "", nullptr, retired, ""},
 /*43*/ {Kind::Command, "show-recording", [](){return strings::tray::menu::show_recording();}, 0, "trayShowRecording"},
 /*44*/ {Kind::Info, "", nullptr, 33, "trayDelayHotkeys"},
 /*45*/ {Kind::Info, "", nullptr, 23, "trayOutputRow8"},
 /*46*/ {Kind::Separator, "", nullptr, 23, "trayOutputSeparator"},
 /*47*/ {Kind::Separator, "", nullptr, 0, "traySeparatorClipboard"},
 /*48*/ {Kind::Separator, "", nullptr, 0, "traySeparatorSettings"},
 // 49 was traySeparatorQuit; retired by the consolidated layout (#2342).
 /*49*/ {Kind::Separator, "", nullptr, retired, ""},
 // #2079: Capture region with Encrypt on for this upload, inside Other captures when its destination can encrypt.
 /*50*/ {Kind::Command, "region-encrypted", [](){return strings::tray::menu::region_encrypted();}, 58, "trayRegionEncrypted"},
 // 51, Copy image from region (#2178): inside Copy from region.
 /*51*/ {Kind::Command, "copyimage", nullptr, 59, "copyimage"},
 // 52, Scroll capture & edit (#2183, #2342): inside Edit image.
 /*52*/ {Kind::Command, "scrolledit", nullptr, 13, "scrolledit"},
 // From 53, the Upload/Make group separator and its rows (reparented into 60 by #2342).
 /*53*/ {Kind::Separator, "", nullptr, 0, "traySeparatorUpload"},
 /*54*/ {Kind::Command, "upload-files", nullptr, 60, "trayUploadFiles"},
 // Shown where the file manager's encrypted entry is (OperationService::encryptedEntryState).
 /*55*/ {Kind::Command, "upload-files-encrypted", [](){return strings::tray::menu::upload_encrypted_files();}, 60, "trayUploadEncryptedFiles"},
 // Reads "Continue album (N)" while the album draft has items or typed text.
 /*56*/ {Kind::Command, "album", nullptr, 60, "trayAlbum"},
 /*57*/ {Kind::Command, "album-images", nullptr, 60, "trayAlbumImages"},
 // From 58, the consolidated depth-1 submenus and submenu separators (council 2026-12-06, #2342).
 /*58*/ {Kind::Submenu, "", [](){return strings::tray::menu::other_captures();}, 0, "other-captures"},
 /*59*/ {Kind::Submenu, "", [](){return strings::tray::menu::copy_from_region();}, 0, "copy-sources"},
 /*60*/ {Kind::Submenu, "", [](){return strings::tray::menu::files_and_albums();}, 0, "files-and-albums"},
 /*61*/ {Kind::Separator, "", nullptr, 13, "traySeparatorEditScroll"},
 /*62*/ {Kind::Separator, "", nullptr, 60, "traySeparatorFilesAlbums"},
 // 63: under the album rows while no destination can show an album; opens Destinations (council 2026-12-08).
 /*63*/ {Kind::Command, "album-host", [](){return strings::tray::menu::album_host();}, 60, "trayAlbumHost"},
 /*64*/ {Kind::Command, "shorten", nullptr, 60, "trayShortenClipboard"},
};
constexpr int total = sizeof(rows) / sizeof(rows[0]);
// Output detail rows in order: the first six, then 38, 40 and 45.
int outputIndex(int id) { return id >= 24 && id <= 29 ? id - 24 : id == 38 ? 6 : id == 40 ? 7 : id == 45 ? 8 : -1; }
const Row& row(int id) { return rows[id - 1]; }
// Concise recording phase inside "Show recording (<phase>)", fitting Omarchy's 24-glyph card. It is chosen by the
// phase id (commandtext::recordingPhase's input), never by the phase's words; any other phase reads as live, as
// commandtext::recordingPhase calls it Recording.
QString recordingRowLabel(const State& state) {
 if (state.recording.isEmpty()) return strings::tray::menu::show_recording();
 static const QHash<QString, Label> shortPhases{{"preparing", [](){return strings::tray::menu::recording_setup();}}, {"ready", [](){return strings::tray::menu::recording_ready();}},
  {"recording", [](){return strings::tray::menu::recording_live();}}, {"paused", [](){return strings::tray::menu::recording_paused();}}, {"stopping", [](){return strings::tray::menu::recording_ending();}},
  {"reviewing", [](){return strings::tray::menu::recording_review();}}, {"exporting", [](){return strings::tray::menu::recording_saving();}}, {"encoding", [](){return strings::tray::menu::recording_encode();}}};
 return shortPhases.value(state.recordingPhase, [](){return strings::tray::menu::recording_live();})();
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
 if (id == 60) return {54, 55, 64, 62, 56, 57, 63};
 QList<int> result;
 for (int child = 1; child <= total; ++child) if (row(child).parent == id) result.append(child);
 return result;
}

Shown shown(int id, const State& state) {
 Shown s;
 if (id == 0) return s;
 const auto& r = row(id);
 const auto command = QString::fromLatin1(r.action);
 s.label = Settings::actionGroup(command) >= 0 ? Settings::actionLabel(command) : r.label ? r.label() : QString{};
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
 case 43: s.label = recordingRowLabel(state); s.conditional = true; s.visible = !state.recording.isEmpty(); break;
 case 19: s.label = state.upload; s.conditional = true; s.visible = !state.upload.isEmpty(); break;
 case 20: s.label = state.uploads > 1 ? strings::tray::menu::cancel_all_uploads() : strings::tray::menu::cancel_upload(); s.conditional = true; s.visible = s.enabled = !state.upload.isEmpty(); break;
 case 22: s.label = state.attentionLabel; s.conditional = true; s.visible = state.attention; break;
 case 21: s.conditional = true; s.visible = block; break;
 case 17: if (!state.update.isEmpty()) s.label = state.update; s.conditional = true; s.visible = !state.update.isEmpty(); break;
 case 23: s.label = state.output; break;
 case 33: s.label = commandtext::trayDelayTitle(state.delay); break;
 case 44: s.label = commandtext::hotkeysImmediate(); s.conditional = true; s.visible = state.delay > 0 && !state.hotkeysDelay; break;
 case 50: s.conditional = true; s.visible = state.encryptedRegion; break;
 case 52: s.label = strings::tray::menu::scroll_capture_edit(); break;
 case 55: s.conditional = true; s.visible = state.encryptedUpload; break;
 // No destination can show an album: a new one can't start, but an unfinished one still opens.
 case 56: if (const auto shown = unfinishedAlbum(state); !shown.isEmpty()) s.label = shown; else s.enabled = state.albumsAvailable; break;
 case 57: s.label = strings::tray::menu::album_from_images(); s.enabled = state.albumsAvailable || !unfinishedAlbum(state).isEmpty(); break;
 case 60: if (!unfinishedAlbum(state).isEmpty()) s.label = strings::tray::menu::album_drafts(); break;
 case 63: s.conditional = true; s.visible = !state.albumsAvailable && unfinishedAlbum(state).isEmpty(); break;
 default: break;
 }
 if (r.kind == Kind::Choice) { const int seconds = command.mid(6).toInt(); s.label = commandtext::delayChoice(seconds); s.toggle = seconds == state.delay ? 1 : 0; }
 if (const int index = outputIndex(id); index >= 0) { s.label = state.outputRows.value(index); s.conditional = true; s.visible = index < state.outputRows.size(); }
 return s;
}

QString unfinishedAlbum(const State& state) {
 // The count alone: Omarchy's tray card shows about 20 characters of a row, and the count must survive it
 if (state.albumItems > 0) return strings::tray::menu::continue_album_count(state.albumItems);
 return state.albumTyped ? strings::tray::menu::continue_album() : QString{};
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
