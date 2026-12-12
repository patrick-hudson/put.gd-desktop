#include "RecordingModel.h"
#include "AnnotationDefaults.h"
#include "KeptSpans.h"
#include <QHash>
#include <QJsonArray>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include "putgd/strings/core.h"

namespace putgd {
namespace {
Error invalid(const QString& message, const QString& field = {}) {
    QJsonObject details;
    if (!field.isEmpty()) details["field"] = field;
    return {"invalid_request", message, details};
}
bool integer(const QJsonValue& value, qint64 min, qint64 max, qint64* out = nullptr) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || std::floor(number) != number || number < double(min) || number > double(max)) return false;
    if (out) *out = qint64(number);
    return true;
}
bool rect(const QJsonValue& value, QRect& out) {
    if (!value.isArray() || value.toArray().size() != 4) return false;
    qint64 parts[4];
    const auto array = value.toArray();
    for (int i = 0; i < 4; ++i) if (!integer(array[i], -1000000, 1000000, &parts[i])) return false;
    out = QRect(int(parts[0]), int(parts[1]), int(parts[2]), int(parts[3]));
    return out.width() >= 1 && out.height() >= 1;
}
QJsonArray rectJson(const QRect& r) { return {r.x(), r.y(), r.width(), r.height()}; }
bool knownKeys(const QJsonObject& object, const QStringList& allowed) {
    for (auto it = object.begin(); it != object.end(); ++it) if (!allowed.contains(it.key())) return false;
    return true;
}
}

QJsonObject RecordingTarget::toJson() const {
    QJsonObject o{{"kind", kind}};
    if (!identity.isEmpty()) o["identity"] = identity;
    if (kind == "region" && rect.isValid() && !rect.isEmpty()) o["rect"] = rectJson(rect);
    return o;
}
QString RecordingConfig::mime() const {
    if (format == "mp4") return "video/mp4";
    if (format == "webm") return "video/webm";
    if (format == "gif") return "image/gif";
    return "image/webp";
}
QString RecordingConfig::extension() const { return format; }
QJsonObject RecordingAudio::toJson() const {
    QJsonObject o{{"system", system}, {"microphone", microphone}};
    if (!microphoneDevice.isEmpty()) o["microphoneDevice"] = microphoneDevice;
    return o;
}
QJsonObject RecordingConfig::toJson() const {
    QJsonObject o{{"format", format}, {"codec", codec}, {"fps", fps}, {"adaptiveFps", adaptiveFps},
        {"audio", audio.toJson()}, {"clickHighlights", clickHighlights}, {"mime", mime()}};
    if (maxEdge) o["maxEdge"] = *maxEdge;
    if (budgetBytes > 0) o["budgetBytes"] = double(budgetBytes);
    return o;
}
QJsonObject RecordingMask::toJson() const {
    QJsonObject o{{"id", id}, {"kind", kind}, {"rect", rectJson(rect)}, {"start", double(start)}, {"end", double(end)}};
    if (kind == "blur") o["strength"] = strength;
    if (annotation()) {
        o["color"] = mark.color;
        if (kind == "step") o["number"] = mark.number;
        else if (kind != "highlighter") o["size"] = mark.size;
        if (kind == "text") o["text"] = mark.text;
        if (!mark.points.isEmpty()) {
            QJsonArray points;
            for (const auto& point : mark.points) points.append(QJsonArray{point.x(), point.y()});
            o["points"] = points;
        }
    }
    return o;
}
QJsonObject RecordingCut::toJson() const { return {{"id", id}, {"start", double(start)}, {"end", double(end)}}; }
qint64 RecordingEdit::exportDuration(qint64 duration) const { return recording::KeptSpans(*this, duration).outputDuration(); }
QJsonObject RecordingEdit::toJson() const {
    QJsonArray array;
    for (const auto& mask : masks) array.append(mask.toJson());
    QJsonArray cutArray;
    for (const auto& cut : cuts) cutArray.append(cut.toJson());
    return {{"revision", double(revision)}, {"trimStart", double(trimStart)},
        {"trimEnd", trimEnd ? QJsonValue(double(*trimEnd)) : QJsonValue(QJsonValue::Null)}, {"masks", array},
        {"cuts", cutArray}, {"canUndo", canUndo}, {"canRedo", canRedo}};
}

namespace recording {
QString stateName(RecordingState state) {
    switch (state) {
    case RecordingState::Preparing: return QStringLiteral("preparing");
    case RecordingState::Ready: return QStringLiteral("ready");
    case RecordingState::Starting: return QStringLiteral("starting");
    case RecordingState::Recording: return QStringLiteral("recording");
    case RecordingState::Paused: return QStringLiteral("paused");
    case RecordingState::Stopping: return QStringLiteral("stopping");
    case RecordingState::Reviewing: return QStringLiteral("reviewing");
    case RecordingState::Exporting: return QStringLiteral("exporting");
    case RecordingState::Submitted: return QStringLiteral("submitted");
    case RecordingState::Cancelled: return QStringLiteral("cancelled");
    case RecordingState::Failed: return QStringLiteral("failed");
    }
    return {};
}
QStringList states() {
    QStringList names;
    for (int state = int(RecordingState::Preparing); state <= int(RecordingState::Failed); ++state) names.append(stateName(RecordingState(state)));
    return names;
}
QStringList targetKinds() { return {"monitor", "desktop", "region", "window"}; }
QStringList formats() { return {"mp4", "webm", "gif", "webp"}; }
QStringList codecs(const QString& format) {
    if (format == "mp4") return {"h264", "h265"};
    if (format == "webm") return {"vp9"};
    return {};
}
bool terminal(RecordingState state) { return state == RecordingState::Submitted || state == RecordingState::Cancelled || state == RecordingState::Failed; }
bool allowedStep(RecordingState from, RecordingState to) {
    using S = RecordingState;
    if (terminal(from)) return false;
    // fail() and cancelActive() end the session from any state.
    if (to == S::Failed || to == S::Cancelled) return true;
    switch (from) {
    // prepared(): the helper's prepare result, or the shell placed the bar; or
    // Record on the helper's bar (its `starting` event) while the shell still places it (#1994).
    case S::Preparing: return to == S::Ready || to == S::Starting;
    // recording.start; or Record on the helper's bar (the `started` event).
    case S::Ready: return to == S::Starting || to == S::Recording;
    // The start reply, or the bar's `started` event while the start is in flight.
    case S::Starting: return to == S::Recording;
    // Pause; recording.stop; the helper's `stopped` event (its budget, a lost source, Stop on the bar).
    case S::Recording: return to == S::Paused || to == S::Stopping || to == S::Reviewing;
    case S::Paused: return to == S::Recording || to == S::Stopping || to == S::Reviewing;
    // The stop reply or the `stopped` event.
    case S::Stopping: return to == S::Reviewing;
    // saveCopy, upload or a retried export.
    case S::Reviewing: return to == S::Exporting;
    // A saved copy or a failed export goes back to review; an upload hands the clip over.
    case S::Exporting: return to == S::Reviewing || to == S::Submitted;
    default: return false;
    }
}
Error checkTransition(RecordingState state, const QString& command) {
    using S = RecordingState;
    static const QList<S> live{S::Preparing, S::Ready, S::Starting, S::Recording, S::Paused, S::Stopping, S::Reviewing, S::Exporting};
    static const QHash<QString, QList<S>> allowed{
        {"start", {S::Ready}},
        {"pause", {S::Recording}},
        {"resume", {S::Paused}},
        {"stop", {S::Recording, S::Paused}},
        {"cancel", live},
        // Completes an open region selection with a rectangle, as a drag would.
        {"select", {S::Preparing}},
        {"edit", {S::Reviewing}},
        {"preview", {S::Reviewing}},
        // Drives the review window's controls (#283); inspect also while exporting.
        {"review", {S::Reviewing, S::Exporting}},
        {"saveCopy", {S::Reviewing}},
        {"upload", {S::Reviewing}},
        {"inspect", live + QList<S>{S::Submitted, S::Cancelled, S::Failed}},
        {"raise", {S::Ready, S::Starting, S::Recording, S::Paused, S::Stopping, S::Reviewing, S::Exporting}},
        {"overlay", {S::Ready, S::Starting, S::Recording, S::Paused}},
        // The ready bar's audio toggles (#1364): what the clip records is fixed at Record.
        {"audio", {S::Ready}}};
    if (!allowed.contains(command)) return {"unknown_method", putgd::strings::core::recording_model::unknown_recording_command(), {}};
    const auto name = stateName(state);
    if (!allowed[command].contains(state)) return {"recording_state", command == QLatin1String("audio") ? putgd::strings::core::recording_model::audio_sources_can_only_be(name)
                                                                                                         : putgd::strings::core::recording_model::cannot_command_a_recording_that(command, name), {{"state", name}, {"command", command}}};
    return {};
}
QString phaseName(HelperPhase phase) {
    switch (phase) {
    case HelperPhase::Idle: return QStringLiteral("idle");
    case HelperPhase::Preparing: return QStringLiteral("preparing");
    case HelperPhase::Ready: return QStringLiteral("ready");
    case HelperPhase::Starting: return QStringLiteral("starting");
    case HelperPhase::Recording: return QStringLiteral("recording");
    case HelperPhase::Paused: return QStringLiteral("paused");
    case HelperPhase::Stopping: return QStringLiteral("stopping");
    case HelperPhase::Recorded: return QStringLiteral("recorded");
    case HelperPhase::Exporting: return QStringLiteral("exporting");
    case HelperPhase::Cancelled: return QStringLiteral("cancelled");
    case HelperPhase::Failed: return QStringLiteral("failed");
    }
    return {};
}
std::optional<RecordingState> residentState(HelperPhase phase) {
    switch (phase) {
    case HelperPhase::Idle: return std::nullopt;
    case HelperPhase::Preparing: return RecordingState::Preparing;
    case HelperPhase::Ready: return RecordingState::Ready;
    case HelperPhase::Starting: return RecordingState::Starting;
    case HelperPhase::Recording: return RecordingState::Recording;
    case HelperPhase::Paused: return RecordingState::Paused;
    case HelperPhase::Stopping: return RecordingState::Stopping;
    case HelperPhase::Recorded: return RecordingState::Reviewing;
    case HelperPhase::Exporting: return RecordingState::Exporting;
    case HelperPhase::Cancelled: return RecordingState::Cancelled;
    case HelperPhase::Failed: return RecordingState::Failed;
    }
    return std::nullopt;
}
Error checkHelperCommand(HelperPhase phase, const QString& command) {
    using P = HelperPhase;
    static const QList<P> prepared{P::Ready, P::Starting, P::Recording, P::Paused, P::Stopping, P::Recorded, P::Exporting, P::Cancelled, P::Failed};
    static const QHash<QString, QList<P>> accepted{
        {"prepare", {P::Idle}},
        {"select", {P::Preparing}},
        {"start", {P::Ready}},
        {"pause", {P::Recording}},
        {"resume", {P::Paused}},
        {"stop", {P::Recording, P::Paused}},
        {"cancel", {P::Preparing, P::Ready, P::Starting, P::Recording, P::Paused, P::Stopping, P::Recorded, P::Exporting}},
        {"audio", {P::Ready}},
        {"raise", {P::Ready, P::Starting, P::Recording, P::Paused, P::Stopping, P::Recorded, P::Exporting}},
        {"overlay", {P::Ready, P::Starting, P::Recording, P::Paused}},
        {"review", {P::Recorded, P::Exporting}},
        {"preview", {P::Recorded}},
        // The resident's edit, saveCopy and upload.
        {"setEdit", {P::Recorded}},
        {"export", {P::Recorded}},
        {"savedCopy", prepared},
        {"notice", prepared},
        {"click", prepared}};
    if (!accepted.contains(command)) return {"unknown_method", putgd::strings::core::recording_model::unknown_recording_helper_command(), {}};
    if (!accepted[command].contains(phase)) return {"recording_state", putgd::strings::core::recording_model::the_recording_helper_cannot_command(command, phaseName(phase)), {{"phase", phaseName(phase)}, {"command", command}}};
    return {};
}
Error parseTarget(const QJsonValue& value, RecordingTarget& out) {
    if (!value.isObject()) return invalid(putgd::strings::core::recording_model::a_recording_target_must_be(), "target");
    const auto object = value.toObject();
    if (!knownKeys(object, {"kind", "identity", "rect"})) return invalid(putgd::strings::core::recording_model::unknown_recording_target_field(), "target");
    RecordingTarget target;
    target.kind = object["kind"].toString();
    if (!targetKinds().contains(target.kind)) return invalid(putgd::strings::core::recording_model::target_kind_must_be_monitor(), "target.kind");
    if (object.contains("identity")) {
        if (!object["identity"].isString() || object["identity"].toString().isEmpty() || object["identity"].toString().size() > 256) return invalid(putgd::strings::core::recording_model::target_identity_must_be_a(), "target.identity");
        target.identity = object["identity"].toString();
    }
    if (target.kind == "region") {
        // Without a rect the helper asks the user to drag the area; release keeps
        // the bounds in the ready state.
        if (object.contains("rect") && !rect(object["rect"], target.rect)) return invalid(putgd::strings::core::recording_model::a_region_rect_is_x(), "target.rect");
    } else if (object.contains("rect")) return invalid(putgd::strings::core::recording_model::only_region_targets_take_a(), "target.rect");
    // Monitor and window identities are optional: without one the helper takes
    // the primary monitor on X11, or lets the compositor's picker choose on Wayland.
    if ((target.kind == "desktop" || target.kind == "region") && !target.identity.isEmpty()) return invalid(putgd::strings::core::recording_model::desktop_region_targets_take_no(), "target.identity");
    out = target;
    return {};
}
Error parseConfig(const QJsonObject& params, RecordingConfig& out) {
    if (!knownKeys(params, {"format", "codec", "fps", "adaptiveFps", "audio", "clickHighlights", "maxEdge"})) return invalid(putgd::strings::core::recording_model::unknown_recording_configuration_field());
    RecordingConfig config;
    config.format = params["format"].toString();
    if (!formats().contains(config.format)) return invalid(putgd::strings::core::recording_model::format_must_be_mp4_webm(), "format");
    const auto available = codecs(config.format);
    // A serialized config round-trips an empty codec for GIF/WebP.
    if (params.contains("codec") && !(params["codec"].isString() && params["codec"].toString().isEmpty() && available.isEmpty())) {
        if (!params["codec"].isString() || !available.contains(params["codec"].toString())) return invalid(putgd::strings::core::recording_model::codec_is_not_valid_format(), "codec");
        config.codec = params["codec"].toString();
    } else config.codec = available.isEmpty() ? QString{} : available.first();
    qint64 fps = 30;
    if (params.contains("fps") && !integer(params["fps"], 1, 60, &fps)) return invalid(putgd::strings::core::recording_model::fps_must_be_an_integer(), "fps");
    config.fps = int(fps);
    if (params.contains("adaptiveFps") && !params["adaptiveFps"].isBool()) return invalid(putgd::strings::core::recording_model::adaptivefps_must_be_a_boolean(), "adaptiveFps");
    config.adaptiveFps = params["adaptiveFps"].toBool(true);
    if (params.contains("audio")) {
        if (!params["audio"].isObject() || !knownKeys(params["audio"].toObject(), {"system", "microphone", "microphoneDevice"})) return invalid(putgd::strings::core::recording_model::audio_takes_system_microphone_booleans(), "audio");
        const auto audio = params["audio"].toObject();
        if (audio.contains("system") && !audio["system"].isBool()) return invalid(putgd::strings::core::recording_model::audio_system_must_be_a(), "audio.system");
        if (audio.contains("microphone") && !audio["microphone"].isBool()) return invalid(putgd::strings::core::recording_model::audio_microphone_must_be_a(), "audio.microphone");
        if (audio.contains("microphoneDevice") && !validMicrophoneDevice(audio["microphoneDevice"])) return invalid(putgd::strings::core::recording_model::audio_microphonedevice_is_the_name(), "audio.microphoneDevice");
        config.audio.system = audio["system"].toBool();
        config.audio.microphone = audio["microphone"].toBool();
        config.audio.microphoneDevice = audio["microphoneDevice"].toString();
        if (config.silent() && config.audio.system) return invalid(putgd::strings::core::recording_model::gif_webp_are_silent_formats(), "audio.system");
        if (config.silent() && config.audio.microphone) return invalid(putgd::strings::core::recording_model::gif_webp_are_silent_formats(), "audio.microphone");
    }
    if (params.contains("clickHighlights") && !params["clickHighlights"].isBool()) return invalid(putgd::strings::core::recording_model::clickhighlights_must_be_a_boolean(), "clickHighlights");
    config.clickHighlights = params["clickHighlights"].toBool();
    if (params.contains("maxEdge")) {
        qint64 edge = 0;
        if (!integer(params["maxEdge"], 16, 8192, &edge)) return invalid(putgd::strings::core::recording_model::maxedge_must_be_an_integer(), "maxEdge");
        config.maxEdge = int(edge);
    }
    out = config;
    return {};
}
bool validMicrophoneDevice(const QJsonValue& value) {
    if (!value.isString()) return false;
    const auto name = value.toString();
    if (name.size() > 256) return false;
    // A source name never holds control characters; refuse them before they reach a pipeline description.
    for (const QChar c : name) if (c.unicode() < 0x20 || c.unicode() == 0x7f) return false;
    return true;
}
bool monitorSourceName(const QString& name) { return name.endsWith(QStringLiteral(".monitor"), Qt::CaseInsensitive) || name == QStringLiteral("@DEFAULT_MONITOR@"); }
QStringList annotationKinds() {
    return {"arrow", "rectangle", "ellipse", "line", "pen", "highlighter", "text", "step"};
}
Error parseMask(const QJsonValue& value, RecordingMask& mask, qint64 duration, const QSize& canvas) {
    using namespace putgd::strings::core::recording_model;
    if (!value.isObject()) return invalid(a_mask_must_be_an(), "mask");
    const auto object = value.toObject();
    RecordingMask result;
    result.id = mask.id;
    result.kind = object["kind"].toString("blur");
    if ((object.contains("kind") && !object["kind"].isString()) ||
        (result.annotation() && !annotationKinds().contains(result.kind)))
        return invalid(mask_kind_must_be_blur(), "mask.kind");
    if (!integer(object["start"], 0, duration, &result.start) || !integer(object["end"], 0, duration, &result.end) || result.end <= result.start)
        return invalid(mask_start_end_must_be(), "mask.start");
    QStringList fields{"kind", "rect", "start", "end"};
    if (result.annotation()) {
        auto bad = [] { return invalid(invalid_annotation(), "mask"); };
        auto& mark = result.mark;
        fields << "color";
        const auto kind = result.kind;
        mark.color = object.contains("color") ? object["color"].toString() :
                     kind == "highlighter" ? QStringLiteral("#facc15") : QStringLiteral("#dc2626");
        if (mark.color.size() != 7 || !mark.color.startsWith('#')) return bad();
        for (const auto c : mark.color.mid(1)) if (!QStringLiteral("0123456789abcdefABCDEF").contains(c)) return bad();
        if (kind == "pen" || result.twoPoint()) {
            fields << "points";
            const auto points = object["points"].toArray();
            if (points.isEmpty() || points.size() > 2000 || (result.twoPoint() && points.size() != 2)) return bad();
            for (const auto& entry : points) {
                const auto pair = entry.toArray();
                qint64 x, y;
                if (pair.size() != 2 || !integer(pair[0], 0, 1000000, &x) || !integer(pair[1], 0, 1000000, &y)) return bad();
                const QPoint point{int(x), int(y)};
                mark.points.append(point);
                result.rect |= QRect(point, point);
            }
            if (result.twoPoint() && mark.points.first() == mark.points.last()) return bad();
            QRect box;
            if (object.contains("rect") && (!rect(object["rect"], box) || box != result.rect)) return bad();
        } else if (!rect(object["rect"], result.rect)) return bad();
        if (kind == "step") {
            fields << "number";
            if (result.rect.width() != result.rect.height() || result.rect.width() < 16 || result.rect.width() > 256) return bad();
            if (object.contains("number")) {
                if (!integer(object["number"], 1, 999)) return bad();
                mark.number = object["number"].toInt();
            }
        } else if (kind != "highlighter") {
            fields << "size";
            const bool text = kind == "text";
            if (object.contains("size") && !integer(object["size"], text ? 8 : 1, text ? 200 : 32)) return bad();
            mark.size = object["size"].toInt(text ? 28 : 4);
            if (text) {
                fields << "text";
                mark.text = object["text"].toString();
                if (mark.text.trimmed().isEmpty() || mark.text.size() > 500) return bad();
                for (const auto c : mark.text) if (c.category() == QChar::Other_Control || c.category() == QChar::Separator_Line || c.category() == QChar::Separator_Paragraph) return bad();
            }
        }
    } else {
        fields << "strength";
        if (!rect(object["rect"], result.rect)) return invalid(a_mask_needs_rect_x(), "mask.rect");
        if (object.contains("strength") && !integer(object["strength"], 2, 64)) return invalid(mask_strength_must_be_2(), "mask.strength");
        result.strength = object["strength"].toInt(16);
    }
    if (!knownKeys(object, fields)) return invalid(unknown_mask_field(), "mask");
    // Preview and export draw nothing narrower or shorter than 2 px (a blur needs a
    // neighbour), so a smaller cover would be accepted and cover nothing.
    if (!result.annotation() && (result.rect.width() < 2 || result.rect.height() < 2)) return invalid(putgd::strings::core::recording_model::a_mask_must_be_at(), "mask.rect");
    if (!canvas.isEmpty() && (result.rect.x() < 0 || result.rect.y() < 0 || result.rect.right() >= canvas.width() || result.rect.bottom() >= canvas.height()))
        return invalid(putgd::strings::core::recording_model::mask_rect_must_lie_inside(), "mask.rect");
    mask = result;
    return {};
}
namespace {
// A cut's start and end clamped to the clip; the interval must be nonempty
// both as sent and once clamped.
Error validateCutSpan(const QJsonObject& object, qint64 duration, qint64& start, qint64& end) {
    qint64 rawStart = 0, rawEnd = 0;
    const qint64 limit = 1LL << 50;
    if (!integer(object["start"], -limit, limit, &rawStart) || !integer(object["end"], -limit, limit, &rawEnd) || rawEnd <= rawStart)
        return invalid(putgd::strings::core::recording_model::cut_start_end_must_be(), "start");
    start = std::clamp<qint64>(rawStart, 0, duration);
    end = std::clamp<qint64>(rawEnd, 0, duration);
    if (end <= start) return invalid(putgd::strings::core::recording_model::a_cut_must_overlap_the(), "start");
    return {};
}
// Puts [start, end) into `cuts`: every cut it overlaps or touches is absorbed
// into one, which takes `id` (a fresh id when empty).
void mergeCut(QList<RecordingCut>& cuts, QString id, qint64 start, qint64 end) {
    if (id.isEmpty()) id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (auto it = cuts.begin(); it != cuts.end();) {
        if (it->start <= end && it->end >= start) {
            start = std::min(start, it->start);
            end = std::max(end, it->end);
            it = cuts.erase(it);
        } else ++it;
    }
    RecordingCut merged;
    merged.id = id;
    merged.start = start;
    merged.end = end;
    const auto at = std::find_if(cuts.begin(), cuts.end(), [&](const RecordingCut& c) { return c.start > start; });
    cuts.insert(at, merged);
}
// #1635: the review's frame grid, edge k at round(k * 1e6 / fps) µs (the same
// grid the review window snaps to). down: the last edge at or before us; up:
// the first edge at or after it.
qint64 gridEdge(qint64 k, int fps) { return qint64(std::llround(double(k) * 1e6 / fps)); }
qint64 snapDown(qint64 us, int fps) {
    qint64 k = qint64(std::floor(double(us) * fps / 1e6));
    while (gridEdge(k + 1, fps) <= us) ++k;
    while (k > 0 && gridEdge(k, fps) > us) --k;
    return gridEdge(k, fps);
}
qint64 snapUp(qint64 us, int fps) {
    const qint64 down = snapDown(us, fps);
    if (down == us) return us;
    return gridEdge(qint64(std::llround(double(down) * fps / 1e6)) + 1, fps);
}
void syncHistoryFlags(RecordingEdit& edit, const RecordingEditHistory* history) {
    edit.canUndo = history && !history->undo.isEmpty();
    edit.canRedo = history && !history->redo.isEmpty();
}
}
Error applyEditCommands(RecordingEdit& edit, const QJsonArray& commands, qint64 duration, const QSize& canvas, int fps, RecordingEditHistory* history, const QJsonObject& defaults) {
    if (commands.isEmpty() || commands.size() > maximumEditCommands) return invalid(putgd::strings::core::recording_model::send_1_to_100_edit(), "commands");
    // undo and redo step the history on their own; they never share a batch.
    for (const auto& value : commands) {
        const auto op = value.toObject()["op"].toString();
        if (op != "undo" && op != "redo") continue;
        if (commands.size() != 1 || !knownKeys(value.toObject(), {"op"})) return invalid(putgd::strings::core::recording_model::undo_redo_are_sent_alone(), "commands");
        if (!history) return invalid(putgd::strings::core::recording_model::there_is_no_edit_history(), "op");
        auto& from = op == "undo" ? history->undo : history->redo;
        auto& to = op == "undo" ? history->redo : history->undo;
        if (from.isEmpty()) return {"recording_history_empty", op == "undo" ? putgd::strings::core::recording_model::there_is_nothing_to_undo() : putgd::strings::core::recording_model::there_is_nothing_to_redo(), {{"op", op}}};
        RecordingEdit snapshot = from.takeLast();
        RecordingEdit left = edit;
        to.append(left);
        snapshot.revision = edit.revision + 1;
        syncHistoryFlags(snapshot, history);
        edit = snapshot;
        return {};
    }
    RecordingEdit next = edit;
    const qint64 minimum = fps > 0 ? 1000000 / fps : 1;
    bool cutsOrTrimChanged = false;
    // #1635: every edge lands on the frame grid, in the direction that never lets
    // unwanted footage through: a cover and a cut grow outward (start down, end
    // up), the trim shrinks inward (start up, end down). Ends stay within the clip.
    auto down = [&](qint64 us) { return fps > 0 ? std::clamp<qint64>(snapDown(us, fps), 0, duration) : us; };
    auto up = [&](qint64 us) { return fps > 0 ? std::clamp<qint64>(snapUp(us, fps), 0, duration) : us; };
    auto snapMask = [&](RecordingMask& mask) { mask.start = down(mask.start); mask.end = mask.end >= duration ? duration : up(mask.end); };
    for (const auto& value : commands) {
        if (!value.isObject()) return invalid(putgd::strings::core::recording_model::each_command_must_be_an(), "commands");
        const auto command = value.toObject();
        const auto op = command["op"].toString();
        if (op == "setTrim") {
            if (!knownKeys(command, {"op", "start", "end"})) return invalid(putgd::strings::core::recording_model::settrim_takes_start_end(), "commands");
            qint64 start = 0, end = duration;
            if (!integer(command["start"], 0, duration, &start)) return invalid(putgd::strings::core::recording_model::trim_start_must_be_microseconds(), "start");
            if (command.contains("end") && !command["end"].isNull() && !integer(command["end"], 0, duration, &end)) return invalid(putgd::strings::core::recording_model::trim_end_must_be_microseconds(), "end");
            start = up(start);
            if (end < duration) end = down(end);
            if (end - start < minimum) return invalid(putgd::strings::core::recording_model::the_trimmed_clip_must_contain(), "end");
            next.trimStart = start;
            if (command.contains("end") && !command["end"].isNull() && end != duration) next.trimEnd = end; else next.trimEnd.reset();
            cutsOrTrimChanged = true;
        } else if (op == "resetTrim") {
            if (!knownKeys(command, {"op"})) return invalid(putgd::strings::core::recording_model::resettrim_takes_no_fields(), "commands");
            next.trimStart = 0; next.trimEnd.reset();
            cutsOrTrimChanged = true;
        } else if (op == "addMask") {
            if (!knownKeys(command, {"op", "mask"})) return invalid(putgd::strings::core::recording_model::addmask_takes_a_mask(), "commands");
            if (next.masks.size() >= maximumMasks) return invalid(putgd::strings::core::recording_model::you_can_add_at_most(), "mask");
            RecordingMask mask;
            if (!command["mask"].isObject()) return parseMask(command["mask"], mask, duration, canvas);
            auto fields = command["mask"].toObject();
            annotationDefaults::supplyVideoFields(fields, defaults);
            if (auto error = parseMask(fields, mask, duration, canvas)) return error;
            if (mask.kind == "step" && !mask.mark.number) {
                int highest = 0;
                for (const auto& prior : std::as_const(next.masks)) highest = std::max(highest, prior.mark.number);
                mask.mark.number = std::min(999, highest + 1);
            }
            snapMask(mask);
            mask.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            next.masks.append(mask);
        } else if (op == "updateMask" || op == "removeMask") {
            if (!knownKeys(command, op == "updateMask" ? QStringList{"op", "maskId", "mask"} : QStringList{"op", "maskId"}) || !command["maskId"].isString()) return invalid(putgd::strings::core::recording_model::mask_commands_need_a_maskid(), "maskId");
            int index = -1;
            for (int i = 0; i < next.masks.size(); ++i) if (next.masks[i].id == command["maskId"].toString()) index = i;
            if (index < 0) return {"recording_mask_unknown", putgd::strings::core::recording_model::no_mask_has_id(), {{"maskId", command["maskId"].toString()}}};
            if (op == "removeMask") next.masks.removeAt(index);
            else {
                auto& current = next.masks[index];
                auto replacement = current;
                if (auto error = parseMask(command["mask"], replacement, duration, canvas)) return error;
                // A style or geometry change must never silently disable a privacy cover.
                if (current.kind != replacement.kind && (current.annotation() || replacement.annotation()))
                    return invalid(putgd::strings::core::recording_model::invalid_annotation(), "mask.kind");
                if (replacement.kind == "step" && !replacement.mark.number) replacement.mark.number = current.mark.number;
                current = replacement;
                snapMask(current);
            }
        } else if (op == "addCut") {
            if (!knownKeys(command, {"op", "start", "end"})) return invalid(putgd::strings::core::recording_model::addcut_takes_start_end(), "commands");
            qint64 start = 0, end = 0;
            if (auto error = validateCutSpan(command, duration, start, end)) return error;
            start = down(start);
            end = end >= duration ? duration : up(end);
            mergeCut(next.cuts, {}, start, end);
            if (next.cuts.size() > maximumCuts) return invalid(putgd::strings::core::recording_model::you_can_add_at_most_2(), "start");
            cutsOrTrimChanged = true;
        } else if (op == "updateCut" || op == "removeCut") {
            if (!knownKeys(command, op == "updateCut" ? QStringList{"op", "cutId", "start", "end"} : QStringList{"op", "cutId"}) || !command["cutId"].isString()) return invalid(putgd::strings::core::recording_model::cut_commands_need_a_cutid(), "cutId");
            const auto id = command["cutId"].toString();
            int index = -1;
            for (int i = 0; i < next.cuts.size(); ++i) if (next.cuts[i].id == id) index = i;
            if (index < 0) return {"recording_cut_unknown", putgd::strings::core::recording_model::no_cut_has_id(), {{"cutId", id}}};
            if (op == "removeCut") next.cuts.removeAt(index);
            else {
                qint64 start = 0, end = 0;
                if (auto error = validateCutSpan(command, duration, start, end)) return error;
                start = down(start);
                end = end >= duration ? duration : up(end);
                next.cuts.removeAt(index);
                mergeCut(next.cuts, id, start, end);
            }
            cutsOrTrimChanged = true;
        } else return invalid(putgd::strings::core::recording_model::edit_op_must_be_settrim(), "op");
    }
    // At least one frame must stay kept once the trim and the cuts are both applied.
    if (cutsOrTrimChanged && !next.cuts.isEmpty() && next.exportDuration(duration) < minimum)
        return {"recording_cut_empty", putgd::strings::core::recording_model::the_cuts_would_leave_less(), {{"keptUs", double(next.exportDuration(duration))}}};
    if (history) {
        history->undo.append(edit);
        while (history->undo.size() > maximumUndoSteps) history->undo.removeFirst();
        history->redo.clear();
    }
    next.revision = edit.revision + 1;
    syncHistoryFlags(next, history);
    edit = next;
    return {};
}
QSize outputSize(const QSize& canvas, const std::optional<int>& maxEdge) {
    if (!maxEdge || canvas.isEmpty()) return canvas;
    const int edge = std::max(canvas.width(), canvas.height());
    if (edge <= *maxEdge) return canvas;
    const double scale = double(*maxEdge) / edge;
    // Encoders want even dimensions; keep at least two pixels per side.
    auto even = [](double v) { return std::max(2, int(std::lround(v / 2.0)) * 2); };
    return {even(canvas.width() * scale), even(canvas.height() * scale)};
}
Error checkExportBudget(const RecordingConfig& config, const RecordingEdit& edit, qint64 duration, const QSize& canvas, const RecordingLimits& limits) {
    const auto retained = edit.exportDuration(duration);
    if (retained <= 0) return invalid(putgd::strings::core::recording_model::the_trimmed_clip_has_no(), "trim");
    if (!config.animation()) return {};
    if (retained > limits.animationMaxUs)
        return {"recording_animation_too_long", putgd::strings::core::recording_model::to_upper_exports_are_limited(config.format.toUpper(), limits.animationMaxUs / 1000000), {{"retainedUs", double(retained)}, {"limitUs", double(limits.animationMaxUs)}}};
    const auto size = outputSize(canvas, config.maxEdge);
    const int edge = std::max(size.width(), size.height());
    if (edge > limits.animationMaxEdge)
        return {"recording_animation_too_large", putgd::strings::core::recording_model::to_upper_exports_are_limited_2(config.format.toUpper(), limits.animationMaxEdge), {{"edge", edge}, {"limitEdge", limits.animationMaxEdge}}};
    return {};
}
bool clampAnimationSize(RecordingConfig& config, const QSize& canvas, const RecordingLimits& limits) {
    if (!config.animation() || canvas.isEmpty()) return false;
    const auto size = outputSize(canvas, config.maxEdge);
    if (std::max(size.width(), size.height()) <= limits.animationMaxEdge) return false;
    config.maxEdge = limits.animationMaxEdge;
    return true;
}
}
}
