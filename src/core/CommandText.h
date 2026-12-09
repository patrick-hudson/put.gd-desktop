#pragma once
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace putgd::commandtext {
// What new captures do with their result, written once for the tray's Capture
// output submenu, the window's status band and its output popup.
struct OutputSummary {
 // The default route's words: "Shared link · Proton Drive + local copy",
 // "Local only", "Nothing is saved or uploaded" or "Choose a destination".
 QString defaultName;
 bool mixed = false;
 // The status band's control: "Capture output: <name>", "Mixed outputs",
 // "Captures save locally" or "Captures have no output".
 QString band;
 // The tray row, concise enough for narrow tray cards: "Output: <short mode>"
 // ("Output: Shared link", "Output: Local only", "Output: mixed", "Output: none").
 QString tray;
 // The detail rows in order: "Default: …" (or "All actions: …" when nothing
 // differs), the timing row for the editing and recording actions on the
 // default ("Capture region & edit · Record screen: Upload when you choose",
 // only when the default keeps something), then one row per group of
 // exceptions with the same outcome. Each is "<names>: <outcome>"; names in
 // one row are joined with " · ".
 QStringList rows;
 // rows as their pieces, for a layout that wraps them: the names before ": " and the outcome's segments, which
 // rows join with " · ". Built from the same state as rows, never by splitting them.
 struct Row { QString names; QStringList segments; };
 QList<Row> parts;
 // How many of rows are exceptions: the last ones.
 int exceptions = 0;
 // Per routed action: its own output words, its full detail line
 // ("Capture window: Saves locally · Local only") and whether it differs from the default.
 QHash<QString, QString> output, detail;
 QHash<QString, bool> differs;
};
// The output words for one effective route (Settings::effectiveAction) of the document.
QString outputName(const QJsonObject& document, const QJsonObject& route);
// Whether uploads to this destination get a link to copy: every destination but an SFTP one
// without a Link address (#1871), whose uploads say where the file went instead.
bool givesLinks(const QJsonObject& profile);
OutputSummary outputSummary(const QJsonObject& document);

// The capture delay (#1363): "Capture delay: none" / "Capture delay: 5 seconds"
// (concise in the tray menu: "Capture delay: 5s"), a choice's label ("None",
// "5 seconds") and the line a delayed button's tooltip adds.
QString delayTitle(int seconds);
QString trayDelayTitle(int seconds);
QString delayChoice(int seconds);
QString delayTooltip(int seconds);
// The disabled row under the choices while a delay is set and hotkeys skip it.
QString hotkeysImmediate();

// A recording operation's phase in words ("Recording paused"); empty for any
// operation that is not an active recording session.
QString recordingPhase(const QJsonObject& operation);

// A hotkey as every put.gd surface shows it (tray hints, menu shortcut
// columns, tooltips, the Hotkeys page, the scrolling capture bar): the
// configured portable text ("Ctrl+Shift+1") in the desktop's native key
// names. Shift with a digit or symbol stays Shift and the unshifted key, the
// form the recorder stores (#504), never the shifted symbol ("Ctrl+!").
// Text that is not a key sequence comes back unchanged.
QString hotkeyText(const QString& portable);
// The keys the desktop reports for one action (a shortcut status entry:
// requested, effective, actual), as portable text in its order. A chord equal
// to what put.gd asked for, or to the desktop's own form of it ("effective":
// KDE registers Ctrl+Shift+1 as Ctrl+!), reads as the requested key; any other
// chord (the user rebound it in the desktop) is kept as reported.
QStringList boundHotkeys(const QJsonObject& entry);
// The key that runs this action now, as portable text: the first of boundHotkeys
// when the desktop's shortcut status (its "available" and "bindings") confirms a
// binding for the configured key without an error; empty when it confirms none.
QString boundHotkey(const QJsonObject& status, const QString& action, const QString& configured);
}
