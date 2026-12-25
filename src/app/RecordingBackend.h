#pragma once
#include "core/RecordingModel.h"
#include "core/RecordingWindows.h"
#include <QJsonArray>
#include <functional>
#include <memory>
#include "putgd/strings/resident.h"

namespace putgd {
namespace recording {
// The production helper's reply deadlines (RecordingHelperBackend). A session
// client waits past them (LocalServer::replyDeadlineMs), so the resident's own
// answer, recording_helper_timeout included, always reaches the caller.
// helperExportMs is an inactivity limit renewed whenever the helper reports a
// higher exportFraction; QTimer runs on CLOCK_MONOTONIC on Linux, so system
// sleep does not count as standing still.
inline constexpr int helperStartupMs = 10000, helperProbeMs = 30000, helperCommandMs = 15000, helperStopMs = 2 * helperCommandMs, helperPrepareMs = 600000, helperExportMs = 300000;
}
// The resident's view of a recording backend. The production backend
// supervises the transient putgd-record helper; tests inject a fake. Replies
// and events may arrive on any thread; RecordingService marshals them.
// Capability/status inspection must not start capture or permission prompts.
class RecordingBackend {
public:
    using Reply = std::function<void(Error, QJsonObject)>;
    using Event = std::function<void(QJsonObject)>;
    virtual ~RecordingBackend() = default;
    // {available, reason?, targets, formats, codecs, audio:{system,microphone}, overlayExclusion}
    virtual QJsonObject capabilities() const = 0;
    // #1364: the inputs a recording can narrate from and the one `device` (a
    // source name; empty for the system default input) resolves to:
    // {available, reason?, message?, device?: {id, label}, devices: [{id, label,
    // default}], defaultIsMonitor}. Asks the sound server and opens no device.
    virtual void microphones(const QString& device, Reply reply) {
        Q_UNUSED(device);
        reply({}, {{"available", false}, {"reason", "microphone_unsupported"}, {"message", putgd::strings::resident::recording_backend::microphone_recording_is_not_available()}, {"devices", QJsonArray{}}, {"defaultIsMonitor", false}});
    }
    // Makes capabilities() current (a lazy helper probe); never starts capture.
    virtual void refreshCapabilities(std::function<void()> done, bool retryProbeError = true) { Q_UNUSED(retryProbeError); done(); }
    // Unsolicited events: {"id", "event": "stopped"|"failed"|"progress", ...}; from
    // the helper backend also "lateResult" {command, ok}: a command answered after
    // its deadline, whose caller already had recording_helper_timeout (#1443).
    virtual void setEventSink(Event) = 0;
    // Shows ready bounds/controls and asks for any consent. Result: {canvas:[w,h]}.
    virtual void prepare(const QString& id, const RecordingTarget&, const RecordingConfig&, const QString& stagingDirectory, Reply, const QJsonObject& reviewOptions = {}) = 0;
    // start | pause | resume | stop | cancel | raise | overlay. Reply only once the
    // helper reached the state. start/stop report audioEncoder (empty when silent);
    // stop also replies {durationUs, canvas:[w,h]}.
    virtual void control(const QString& id, const QString& command, const QJsonObject& params, Reply) = 0;
    // One frame at clip time with trim/masks applied: {png: base64, timeUs}.
    virtual void preview(const QString& id, const RecordingEdit&, const RecordingConfig&, qint64 timeUs, int maxEdge, Reply) = 0;
    // Writes the final file to outputPath: {bytes, durationUs}.
    virtual void exportClip(const QString& id, const RecordingEdit&, const RecordingConfig&, const QString& outputPath, Reply) = 0;
    // Pushes the authoritative edit (and config) to the helper's review window.
    // limits: {animationSeconds, animationEdge} so the review can warn before an export is refused.
    // answer, when the push answers a window proposal: {proposal} once applied,
    // plus refused {code, message, revision} when it was not.
    virtual void setEdit(const QString&, const RecordingEdit&, const RecordingConfig&, const QJsonObject& limits, const QJsonObject& answer = {}) { Q_UNUSED(limits); Q_UNUSED(answer); }
    // Releases helper/staging ownership for the id without an upload.
    virtual void discard(const QString& id) = 0;
    // The process that owns the session's windows (the control bar), or 0.
    virtual qint64 processId(const QString&) const { return 0; }
    // How long a starting, recording or paused capture may go without an event
    // before the service counts its backend hung and ends the session (#1994); 0 never does.
    virtual int silenceLimitMs() const { return 0; }
};
// Presentation the helper cannot do itself where the compositor keeps clients
// from placing their own surfaces. On GNOME the put.gd Shell extension runs the
// region selector, draws the ready ring and outside dimming as Shell actors and
// moves the helper's control bar out of the recorded area. Unset elsewhere,
// where the helper selects and places everything (X11, KDE layer-shell).
class RecordingShell {
public:
    using Reply = std::function<void(Error, QJsonObject)>;
    virtual ~RecordingShell() = default;
    // True when a recording region can be chosen through this shell now.
    virtual bool selectsRegions() const = 0;
    // When it cannot, why, if the shell knows (an extension that is off, or an
    // older one still loaded after an upgrade); empty leaves the region to the helper.
    virtual Error regionError() const { return {}; }
    // Replies {rect: [x, y, w, h]} in logical desktop pixels, or cancelled.
    virtual void selectRegion(Reply) = 0;
    // Closes an open selector; its pending selectRegion reply reports cancelled.
    virtual void cancelSelection() = 0;
    // {rect, kind, state: ready|recording|paused, pid}: ring, dimming (recording
    // and paused) and bar placement. Replies {bar: {placed, outside, rect}}.
    virtual void showFrame(const QJsonObject&, Reply) = 0;
    virtual void hideFrame() = 0;
    // Where the pointer moves anywhere on the desktop, for the length of a
    // scroll capture's auto-scroll (#1531): {x, y, t} in logical desktop
    // pixels and CLOCK_MONOTONIC milliseconds, every motion, the capture's own
    // included. False where the shell cannot (an older extension still loaded).
    virtual bool watchesPointer() const { return false; }
    virtual void watchPointer(std::function<void(QJsonObject)>) {}
    virtual void unwatchPointer() {}
};
class UnavailableRecordingBackend final : public RecordingBackend {
public:
    explicit UnavailableRecordingBackend(QString reason = "recording_helper_missing") : reason_(std::move(reason)) {}
    QJsonObject capabilities() const override;
    void setEventSink(Event) override {}
    void prepare(const QString&, const RecordingTarget&, const RecordingConfig&, const QString&, Reply reply, const QJsonObject& = {}) override { reply(unavailable(), {}); }
    void control(const QString&, const QString&, const QJsonObject&, Reply reply) override { reply(unavailable(), {}); }
    void preview(const QString&, const RecordingEdit&, const RecordingConfig&, qint64, int, Reply reply) override { reply(unavailable(), {}); }
    void exportClip(const QString&, const RecordingEdit&, const RecordingConfig&, const QString&, Reply reply) override { reply(unavailable(), {}); }
    void discard(const QString&) override {}
private:
    Error unavailable() const { return {"recording_unavailable", putgd::strings::resident::failure::recording_unavailable(), {{"reason", reason_}}}; }
    QString reason_;
};
}
