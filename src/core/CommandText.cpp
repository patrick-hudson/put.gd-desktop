#include "CommandText.h"
#include "Settings.h"
#include <QJsonArray>
#include <QKeySequence>
#include "putgd/strings/core.h"

namespace putgd::commandtext {
namespace {
const QString nothing = putgd::strings::core::command_text::nothing_is_saved_uploaded();
const QString unchosen = putgd::strings::core::command_text::choose_a_destination();
bool uploads(const QJsonObject& route) { return route["destination"] == "upload" && !route["profileId"].toString().isEmpty(); }
bool editsOrRecords(const QString& action) { return action == "edit" || action == "record"; }
// A route's output as data: what kind it is and, for an upload, its mode words and destination. Code decides by
// these; the words are built from them (name) and never read back.
struct Output {
 enum class Kind { Nothing, Unchosen, LocalOnly, PrivateUpload, PrivateUnavailable, SharedLink, UploadOnly } kind = Kind::Nothing;
 QString mode, name;  // mode: the words before " · " ("Shared link"), or the whole name without a destination
 QStringList segments;  // name's pieces between " · ": {mode, destination}, or {name}
};
Output output(const QJsonObject& document, const QJsonObject& route) {
 using enum Output::Kind;
 const bool local = document["archive"].toObject()["keepUploads"].toBool();
 if (route["destination"] == "local" || route["profileId"].toString().isEmpty()) return local ? Output{LocalOnly, putgd::strings::core::command_text::local_only(), putgd::strings::core::command_text::local_only(), {putgd::strings::core::command_text::local_only()}} : Output{Nothing, nothing, nothing, {nothing}};
 for (const auto& value : document["profiles"].toArray()) {
  const auto profile = value.toObject();
  if (profile["id"] != route["profileId"]) continue;
  const auto mode = route["publicationMode"].toString("default");
  const bool supportsPrivate = profile["provider"] == "proton-drive" || profile["provider"] == "google-drive" || profile["provider"] == "dropbox";
  const bool privateUpload = mode == "private" || (mode == "default" && supportsPrivate && !profile["settings"].toObject()["shareByDefault"].toBool(true));
  Output out;
  out.kind = privateUpload ? (supportsPrivate ? PrivateUpload : PrivateUnavailable) : givesLinks(profile) ? SharedLink : UploadOnly;
  out.mode = out.kind == PrivateUpload ? putgd::strings::core::command_text::private_upload() : out.kind == PrivateUnavailable ? putgd::strings::core::command_text::private_upload_unavailable() : out.kind == SharedLink ? putgd::strings::core::command_text::shared_link() : putgd::strings::core::command_text::upload_only();
  out.name = local ? putgd::strings::core::command_text::output_with_local_copy(out.mode, profile["label"].toString()) : putgd::strings::core::command_text::output(out.mode, profile["label"].toString());
  out.segments = {out.mode, local ? putgd::strings::core::command_text::destination_with_local_copy(profile["label"].toString()) : profile["label"].toString()};
  return out;
 }
 return {Unchosen, unchosen, unchosen, {unchosen}};
}
// The tray row for one output: "Output: Shared link", "Output: none".
QString trayOutput(const Output& output) {
 switch (output.kind) {
 case Output::Kind::Nothing: return putgd::strings::core::command_text::tray_none();
 case Output::Kind::Unchosen: return putgd::strings::core::command_text::tray_no_destination();
 case Output::Kind::PrivateUnavailable: return putgd::strings::core::command_text::tray_unavailable();
 default: return putgd::strings::core::command_text::tray_output(output.mode);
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
 // Whether a route uploads with no local copy kept, which its row then says.
 const auto noLocalCopy = [&](const QJsonObject& route) { return !keep && uploads(route); };
 // Exceptions with the same outcome share one row, in command order: grouped by the route's data, not its words.
 QStringList keys; QHash<QString, QStringList> names; QHash<QString, QString> outcomes; QHash<QString, QStringList> outcomeSegments;
 QStringList onDefault;
 for (const auto& action : Settings::presentationOrder()) {
  const auto route = Settings::effectiveAction(document, action);
  const auto shown = output(document, route);
  // The same profile gives the same words, so the kind and the profile decide.
  const bool differs = shown.kind != defaultOutput.kind || route["profileId"].toString() != defaults["profileId"].toString();
  const bool upload = uploads(route);
  // Editing and recording upload or save only when you choose to; the others right away.
  const auto timing = editsOrRecords(action) ? (upload ? putgd::strings::core::command_text::upload_when_you_choose() : putgd::strings::core::command_text::save_when_you_choose())
                                             : (upload ? putgd::strings::core::command_text::uploads_right_away() : putgd::strings::core::command_text::saves_locally());
  const auto outcome = shown.kind == Nothing ? shown.name : noLocalCopy(route) ? putgd::strings::core::command_text::outcome_no_local_copy(timing, shown.name) : putgd::strings::core::command_text::outcome(timing, shown.name);
  const auto label = Settings::actionLabel(action);
  summary.output.insert(action, shown.name); summary.differs.insert(action, differs); summary.detail.insert(action, putgd::strings::core::command_text::row(label, outcome));
  summary.mixed |= differs;
  if (!differs) { if (editsOrRecords(action)) onDefault << label; continue; }
  const auto key = (upload ? route["profileId"].toString() : QString{}) + ":" + QString::number(int(shown.kind)) + ":" + (shown.kind == Nothing ? QString{} : QString::number(int(editsOrRecords(action))));
  if (!keys.contains(key)) {
   keys << key; outcomes.insert(key, outcome);
   outcomeSegments.insert(key, shown.kind == Nothing ? shown.segments : QStringList{timing} + shown.segments + (noLocalCopy(route) ? QStringList{putgd::strings::core::command_text::no_local_copy()} : QStringList{}));
  }
  names[key] << label;
 }
 const bool bare = noLocalCopy(defaults);
 summary.rows << (summary.mixed ? (bare ? putgd::strings::core::command_text::default_no_local_copy(summary.defaultName) : putgd::strings::core::command_text::default_row(summary.defaultName))
                                 : (bare ? putgd::strings::core::command_text::all_actions_no_local_copy(summary.defaultName) : putgd::strings::core::command_text::all_actions(summary.defaultName)));
 // The default row carries no timing, because it is not the same for every
 // action. The next row says it for the editing and recording actions on the
 // default, and only when the default has an output to keep.
 const bool usable = defaultOutput.kind != Nothing && defaultOutput.kind != Unchosen && defaultOutput.kind != PrivateUnavailable;
 summary.parts << OutputSummary::Row{summary.mixed ? putgd::strings::core::command_text::default_label() : putgd::strings::core::command_text::all_actions_label(),
                                     defaultOutput.segments + (bare ? QStringList{putgd::strings::core::command_text::no_local_copy()} : QStringList{})};
 if (usable && !onDefault.isEmpty()) {
  const auto timing = uploads(defaults) ? putgd::strings::core::command_text::upload_when_you_choose() : putgd::strings::core::command_text::save_when_you_choose();
  summary.rows << putgd::strings::core::command_text::row(onDefault.join(" · "), timing);
  summary.parts << OutputSummary::Row{onDefault.join(" · "), {timing}};
 }
 for (const auto& key : std::as_const(keys)) {
  summary.rows << putgd::strings::core::command_text::row(names.value(key).join(" · "), outcomes.value(key));
  summary.parts << OutputSummary::Row{names.value(key).join(" · "), outcomeSegments.value(key)};
 }
 summary.exceptions = int(keys.size());
 summary.band = summary.mixed ? putgd::strings::core::command_text::mixed_outputs() : defaultOutput.kind == LocalOnly ? putgd::strings::core::command_text::captures_save_locally()
  : defaultOutput.kind == Nothing ? putgd::strings::core::command_text::captures_have_no_output() : putgd::strings::core::command_text::capture_output(summary.defaultName);
 summary.tray = summary.mixed ? putgd::strings::core::command_text::tray_mixed() : trayOutput(defaultOutput);
 return summary;
}

QString delayTitle(int seconds) { return seconds > 0 ? putgd::strings::core::command_text::capture_delay_seconds_seconds(seconds) : putgd::strings::core::command_text::capture_delay_none(); }
QString trayDelayTitle(int seconds) { return seconds > 0 ? putgd::strings::core::command_text::capture_delay_seconds_s(seconds) : putgd::strings::core::command_text::capture_delay_none(); }
QString delayChoice(int seconds) { return seconds > 0 ? putgd::strings::core::command_text::seconds_seconds(seconds) : putgd::strings::core::command_text::none(); }
QString delayTooltip(int seconds) { return putgd::strings::core::command_text::waits_seconds_seconds_first(seconds); }
QString hotkeysImmediate() { return putgd::strings::core::command_text::hotkeys_capture_at_once(); }

QString recordingPhase(const QJsonObject& operation) {
 if (operation["action"] != "record" || operation["state"] != "recording") return {};
 const auto phase = operation["phase"].toString(operation["state"].toString());
 if (phase == "preparing") return putgd::strings::core::command_text::setting_up_the_recording();
 if (phase == "ready") return putgd::strings::core::command_text::ready_to_record();
 if (phase == "recording") return putgd::strings::core::command_text::recording();
 if (phase == "paused") return putgd::strings::core::command_text::recording_paused();
 if (phase == "stopping") return putgd::strings::core::command_text::stopping_the_recording();
 if (phase == "reviewing") return putgd::strings::core::command_text::reviewing_the_recording();
 if (phase == "exporting") return putgd::strings::core::command_text::saving_a_copy_of_the();
 if (phase == "encoding") return putgd::strings::core::command_text::encoding_the_recording();
 return putgd::strings::core::command_text::recording();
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
