#include "CommandText.h"
#include "Settings.h"
#include <QJsonArray>
#include <QKeySequence>

namespace putgd::commandtext {
namespace {
const QString nothing = QStringLiteral("Nothing is saved or uploaded");
const QString unchosen = QStringLiteral("Choose a destination");
bool uploads(const QJsonObject& route) { return route["destination"] == "upload" && !route["profileId"].toString().isEmpty(); }
bool editsOrRecords(const QString& action) { return action == "edit" || action == "record"; }
// A route's output as data: what kind it is and, for an upload, its mode words and destination. Code decides by
// these; the words are built from them (name) and never read back.
struct Output {
 enum class Kind { Nothing, Unchosen, LocalOnly, PrivateUpload, PrivateUnavailable, SharedLink, UploadOnly } kind = Kind::Nothing;
 QString mode, name;  // mode: the words before " · " ("Shared link"), or the whole name without a destination
};
Output output(const QJsonObject& document, const QJsonObject& route) {
 using enum Output::Kind;
 const bool local = document["archive"].toObject()["keepUploads"].toBool();
 if (route["destination"] == "local" || route["profileId"].toString().isEmpty()) return local ? Output{LocalOnly, QStringLiteral("Local only"), QStringLiteral("Local only")} : Output{Nothing, nothing, nothing};
 for (const auto& value : document["profiles"].toArray()) {
  const auto profile = value.toObject();
  if (profile["id"] != route["profileId"]) continue;
  const auto mode = route["publicationMode"].toString("default");
  const bool supportsPrivate = profile["provider"] == "proton-drive" || profile["provider"] == "google-drive" || profile["provider"] == "dropbox";
  const bool privateUpload = mode == "private" || (mode == "default" && supportsPrivate && !profile["settings"].toObject()["shareByDefault"].toBool(true));
  Output out;
  out.kind = privateUpload ? (supportsPrivate ? PrivateUpload : PrivateUnavailable) : givesLinks(profile) ? SharedLink : UploadOnly;
  out.mode = out.kind == PrivateUpload ? QStringLiteral("Private upload") : out.kind == PrivateUnavailable ? QStringLiteral("Private upload unavailable") : out.kind == SharedLink ? QStringLiteral("Shared link") : QStringLiteral("Upload only");
  out.name = out.mode + " · " + profile["label"].toString() + (local ? QStringLiteral(" + local copy") : QString{});
  return out;
 }
 return {Unchosen, unchosen, unchosen};
}
QString shortOutputMode(const Output& output) {
 switch (output.kind) {
 case Output::Kind::Nothing: return QStringLiteral("none");
 case Output::Kind::Unchosen: return QStringLiteral("no destination");
 case Output::Kind::PrivateUnavailable: return QStringLiteral("unavailable");
 default: return output.mode;
 }
}
}

bool givesLinks(const QJsonObject& profile) {
 return profile["provider"] != QLatin1String("sftp") || profile["settings"].toObject()["publicUrlBase"].isString();
}
QString outputName(const QJsonObject& document, const QJsonObject& route) { return output(document, route).name; }

OutputSummary outputSummary(const QJsonObject& document) {
 using enum Output::Kind;
 OutputSummary summary;
 const bool keep = document["archive"].toObject()["keepUploads"].toBool();
 const auto defaults = document.contains("captureDefaults") ? document["captureDefaults"].toObject() : Settings::effectiveAction(document, "region");
 const auto defaultOutput = output(document, defaults);
 summary.defaultName = defaultOutput.name;
 const auto noLocalCopy = [&](const QJsonObject& route) { return !keep && uploads(route) ? QStringLiteral(" · No local copy") : QString{}; };
 // Exceptions with the same outcome share one row, in command order: grouped by the route's data, not its words.
 QStringList keys; QHash<QString, QStringList> names; QHash<QString, QString> outcomes;
 QStringList onDefault;
 for (const auto& action : Settings::presentationOrder()) {
  const auto route = Settings::effectiveAction(document, action);
  const auto shown = output(document, route);
  // The same profile gives the same words, so the kind and the profile decide.
  const bool differs = shown.kind != defaultOutput.kind || route["profileId"].toString() != defaults["profileId"].toString();
  const bool upload = uploads(route);
  // Editing and recording upload or save only when you choose to; the others right away.
  const auto timing = editsOrRecords(action) ? (upload ? QStringLiteral("Upload when you choose") : QStringLiteral("Save when you choose"))
                                             : (upload ? QStringLiteral("Uploads right away") : QStringLiteral("Saves locally"));
  const auto outcome = shown.kind == Nothing ? shown.name : timing + " · " + shown.name + noLocalCopy(route);
  const auto label = Settings::actionLabel(action);
  summary.output.insert(action, shown.name); summary.differs.insert(action, differs); summary.detail.insert(action, label + ": " + outcome);
  summary.mixed |= differs;
  if (!differs) { if (editsOrRecords(action)) onDefault << label; continue; }
  const auto key = (upload ? route["profileId"].toString() : QString{}) + ":" + QString::number(int(shown.kind)) + ":" + (shown.kind == Nothing ? QString{} : QString::number(int(editsOrRecords(action))));
  if (!keys.contains(key)) { keys << key; outcomes.insert(key, outcome); }
  names[key] << label;
 }
 summary.rows << (summary.mixed ? QStringLiteral("Default: ") : QStringLiteral("All actions: ")) + summary.defaultName + noLocalCopy(defaults);
 // The default row carries no timing, because it is not the same for every
 // action. The next row says it for the editing and recording actions on the
 // default, and only when the default has an output to keep.
 const bool usable = defaultOutput.kind != Nothing && defaultOutput.kind != Unchosen && defaultOutput.kind != PrivateUnavailable;
 if (usable && !onDefault.isEmpty()) summary.rows << onDefault.join(" · ") + ": " + (uploads(defaults) ? QStringLiteral("Upload when you choose") : QStringLiteral("Save when you choose"));
 for (const auto& key : std::as_const(keys)) summary.rows << names.value(key).join(" · ") + ": " + outcomes.value(key);
 summary.exceptions = int(keys.size());
 summary.band = summary.mixed ? QStringLiteral("Mixed outputs") : defaultOutput.kind == LocalOnly ? QStringLiteral("Captures save locally")
  : defaultOutput.kind == Nothing ? QStringLiteral("Captures have no output") : "Capture output: " + summary.defaultName;
 summary.tray = "Output: " + (summary.mixed ? QStringLiteral("mixed") : shortOutputMode(defaultOutput));
 return summary;
}

QString delayTitle(int seconds) { return seconds > 0 ? QStringLiteral("Capture delay: %1 seconds").arg(seconds) : QStringLiteral("Capture delay: none"); }
QString trayDelayTitle(int seconds) { return seconds > 0 ? QStringLiteral("Capture delay: %1s").arg(seconds) : QStringLiteral("Capture delay: none"); }
QString delayChoice(int seconds) { return seconds > 0 ? QStringLiteral("%1 seconds").arg(seconds) : QStringLiteral("None"); }
QString delayTooltip(int seconds) { return QStringLiteral("Waits %1 seconds first").arg(seconds); }
QString hotkeysImmediate() { return QStringLiteral("Hotkeys capture at once"); }

QString recordingPhase(const QJsonObject& operation) {
 if (operation["action"] != "record" || operation["state"] != "recording") return {};
 const auto phase = operation["phase"].toString(operation["state"].toString());
 if (phase == "preparing") return "Setting up the recording";
 if (phase == "ready") return "Ready to record";
 if (phase == "recording") return "Recording";
 if (phase == "paused") return "Recording paused";
 if (phase == "stopping") return "Stopping the recording";
 if (phase == "reviewing") return "Reviewing the recording";
 if (phase == "exporting") return "Saving a copy of the recording";
 if (phase == "encoding") return "Encoding the recording";
 return "Recording";
}

QString hotkeyText(const QString& portable) {
 const auto sequence = QKeySequence::fromString(portable, QKeySequence::PortableText);
 const auto text = sequence.toString(QKeySequence::NativeText);
 return sequence.isEmpty() || text.isEmpty() ? portable : text;
}
QString boundHotkey(const QJsonObject& status, const QString& action, const QString& configured) {
 const auto entry = status["bindings"].toObject()[action].toObject();
 const bool changed = entry["state"].toString() == QLatin1String("changed");
 if (!status["available"].toBool() || !entry["bound"].toBool() || (!changed && (configured.isEmpty() || entry["requested"].toString() != configured)) ||
     !entry["error"].toString().isEmpty() || !entry["error"].toObject().isEmpty()) return {};
 return boundHotkeys(entry).value(0);
}
QStringList boundHotkeys(const QJsonObject& entry) {
 const auto requested = entry["requested"].toString();
 const auto chord = [](const QString& text) { return QKeySequence::fromString(text, QKeySequence::PortableText); };
 const auto asked = chord(requested), effective = chord(entry["effective"].toString());
 QStringList reported;
 if (entry["actual"].isString()) reported << entry["actual"].toString();
 else for (const auto& value : entry["actual"].toArray()) reported << value.toString();
 QStringList keys;
 for (const auto& text : std::as_const(reported)) {
  if (text.isEmpty()) continue;
  const auto key = chord(text);
  keys << (!requested.isEmpty() && !key.isEmpty() && (key == asked || (!effective.isEmpty() && key == effective)) ? requested : text);
 }
 return keys;
}
}
