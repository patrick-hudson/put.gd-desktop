#pragma once
#include "RecordingBackend.h"
#include "core/RecordingClicks.h"
#include "core/Operation.h"
#include <QElapsedTimer>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

namespace putgd {
using JsonReply = std::function<void(Error, QJsonObject)>;
// Owns the one active recording session: its durable intent (an operation in
// state `recording`), the authoritative state machine, the edit model and the
// private export staging. Media work lives behind RecordingBackend. Only the
// explicit `upload` command admits bytes to the shared artifact pipeline;
// preview, edits, local copies, cancel and restart never do.
class RecordingService final : public QObject {
    Q_OBJECT
public:
    struct Host {
        std::function<Settings()> settings;
        // Fills identity, settings snapshot, destination and ownership; rejects when busy.
        std::function<Error(Operation&)> accept;
        std::function<QJsonObject(const Operation&)> reviewOptions;
        std::function<void(const Operation&, std::function<void(Error)>)> persist;
        std::function<void(const Operation&)> observe;
        // Hands the validated export file to the immutable artifact pipeline.
        // `released` runs once the pipeline no longer needs the staged file.
        std::function<void(Operation, ClipboardPayload, std::function<void()> released)> admit;
        // Terminal cancel/failure without any upload.
        std::function<void(Operation)> finish;
        // Saves a change the recording bar made to a remembered preference
        // (#1364: the microphone toggle); optional.
        std::function<void(const QJsonObject& preferences)> remember;
        // #2079: the review's Encrypt toggle changed for this operation; optional.
        std::function<void(const QString& operationId, bool on)> encrypt;
        // #2079: why this operation can't be encrypted now (encrypt_unavailable, encrypt_check_required, or
        // encrypt_passphrase_locked), or no error when it can; an upload request that asks for
        // encryption is refused with it before anything is exported. Optional.
        std::function<Error(const Operation&)> encryptRefusal;
        // #2079: the Encrypt choice the review's toggle holds now (as the window shows it); an
        // upload started without its own encrypt is admitted with it. Optional.
        std::function<bool(const Operation&)> encryptChoice;
        // The desktop's shortcut status (capabilities()["shortcuts"]), for the hotkey a bar names; optional.
        std::function<QJsonObject()> shortcuts;
        // The shared destination check: why the upload's destination (the operation's own, or `profileId`
        // when the review chose another saved one) can't take a file of this name and size, saying which
        // saved destinations can; no error when it can. Asked with bytes 0 before an export (the type
        // alone) and with the exact size after it, before anything is admitted. Optional.
        std::function<Error(const Operation&, const QString& profileId, const QString& fileName, qint64 bytes, bool encrypt)> uploadCheck;
        // The destination ("Other uploads go to") a clip goes to when its own refuses its format; empty when it stays.
        std::function<QString(const Operation&, const QString& fileName, qint64 bytes, bool encrypt)> follow;
        // After rebind to the destination `follow` named: History's note and the notice's reason ("Destination changed
        // to Files because Imgur doesn't accept .mp4 files."). Optional.
        std::function<void(Operation&, const QString& from, const QString& fileName)> followed;
        // Moves the operation, not yet admitted, to the saved destination `profileId` for this upload;
        // an error says why it can't, and the operation is unchanged. Optional.
        std::function<Error(Operation&, const QString& profileId)> rebind;
    };
    RecordingService(QString stagingRoot, Host, QObject* parent = nullptr);
    ~RecordingService() override;
    void setBackend(std::unique_ptr<RecordingBackend>);
    // The desktop shell that selects regions and frames the recording where the
    // helper cannot (GNOME); not owned, and it must outlive the service.
    void setShell(RecordingShell* shell) { shell_ = shell; }
    // The desktop's window list for window recordings (KDE, GNOME Wayland); not owned.
    void setWindows(RecordingWindows* windows) { windows_ = windows; }
    // Where the desktop reports pointer presses for click highlights (#1364);
    // not owned. Unset on X11, where the helper reads them from the X server.
    void setClicks(RecordingClicks* clicks) { clicks_ = clicks; }
    QJsonObject capabilities() const;
    bool active() const { return session_.has_value(); }
    QString activeId() const { return session_ ? session_->op.id : QString{}; }
    // #2079: where the session is, for the Encrypt toggle: its window is open, or an export runs.
    bool reviewing() const { return session_ && session_->state == RecordingState::Reviewing; }
    bool exporting() const { return session_ && session_->state == RecordingState::Exporting; }
    // capabilities | windows | prepare | start | pause | resume | stop | cancel |
    // inspect | select | raise | overlay | edit | preview | saveCopy | upload
    void command(const QString& command, const QJsonObject& params, JsonReply);
    // The tray and shortcut entry: with no session, prepare a dragged region with
    // the default configuration; otherwise "open" raises the session's window and
    // "toggle" starts a ready session or stops a recording (paused) one.
    // activationToken: the desktop's permission to bring that window forward, when the click or key brought one.
    void invoke(const QString& mode, JsonReply, const QString& activationToken = {});
    void shutdown();
    // Abandoned exports never survive their resident.
    static void discardStaging(const QString& root);
    static RecordingLimits limits(const Settings&);
    // The smallest budget a recording starts with; prepare refuses below it (#213).
    static constexpr qint64 minimumBudgetBytes = 64LL * 1024 * 1024;
signals:
    void changed(const QString& operationId);
    // The capture ended itself on its byte budget (#225); `stop` is recording.inspect's stopDetails.
    void budgetStopped(const QString& operationId, const QJsonObject& stop);
    // Video frames stopped arriving while the recording still runs (#3851).
    void frameStalled(const QString& operationId, const QJsonObject& stall);
    // #3156: the review window was asked for (invoke) and the desktop kept it behind another one, or it came forward since.
    void reviewBehind(const QString& operationId, bool behind);
private:
    struct Session {
        Operation op;
        RecordingState state = RecordingState::Preparing;
        QString pending;
        // A step outside recording::allowedStep was logged for this session (#1434).
        bool offTableStep = false;
        RecordingTarget target;
        RecordingConfig config;
        QSize canvas;
        qint64 duration = 0;
        RecordingEdit edit;
        // #1613: the review's undo and redo steps; reset with the edit when review starts.
        RecordingEditHistory history;
        QJsonObject progress;
        // The latest saveCopy/upload export: {command, status, revision, path?, bytes?, durationUs?, error?}.
        QJsonObject lastExport;
        QJsonObject lastExportRequest;
        // An upload's export its destination refused after the export (too large, a type it doesn't take):
        // {path, revision, config, bytes, durationUs}. Upload again at the same revision and output (to
        // another destination) sends this file instead of exporting again; anything else discards it.
        QJsonObject keptExport;
        // Each answered review-window proposal by number: {} when applied, else
        // its refusal {code, message, revision}. recording.review reads its own
        // proposals' outcomes here; the newest 128 are kept.
        QMap<quint64, QJsonObject> proposalOutcomes;
        // While the helper exports (it takes no edit then): proposal answers and
        // whether another push waits, and a format or sound choice made meanwhile.
        bool helperExporting = false, pushHeld = false;
        QList<QJsonObject> heldAnswers;
        QJsonObject heldConfig;
        // The window's latest output choice (its configChanged seq) applied here.
        quint64 windowConfigSeq = 0;
        std::optional<bool> overlayExcluded;
        // outside | inside | hidden | compositor: where the control bar ended up.
        QString overlayPlacement;
        // "helper" or "shell" while a region selection is open; `selection`
        // numbers the shell selector so a superseded reply is ignored.
        QString selector;
        quint64 selection = 0;
        // The logical rectangle the stream records, and whether the shell draws its frame.
        QRect recorded;
        bool shellFrame = false;
        QString staging;
        // Why the helper ended the capture: user, or budget when the disk/file cap ran out.
        QString stopReason;
        // Finalization survives later review/edit/export state transitions.
        bool captureStopped = false;
        // Capture capability survives silent export formats during review.
        bool capturedSystemAudio = false;
        // #1364: the track also (or only) holds the microphone.
        bool capturedMicrophone = false;
        bool clickWatchTried = false;  // the desktop was asked to report clicks for this recording, whatever it answered
        // #1994: the error of a native source that failed while this start ran and whose
        // teardown has not returned yet; a start that then misses its deadline stalled there.
        QString startTrouble;
        // Whether the PipeWire daemon had hung up on the helper's connection by then.
        bool startDaemonGone = false;
        // Which bound set the budget at prepare (disk_space or max_file_bytes), and after
        // a budget stop {reason, message, hint, budgetBytes, maxFileBytes, durationUs, freeBytes?, ...}.
        QString budgetLimit;
        QJsonObject stopDetails;
        QJsonObject frameStall;
        int exports = 0;
        quint64 generation = 0;
        // Since the session was accepted: the log's step timings (#250).
        QElapsedTimer clock;
    };
    QJsonObject publicJson(const Session&) const;
    // The phase defaults to the state; Upload's export reports as `encoding`.
    void transition(Session&, RecordingState, const QString& phase = {});
    void pushEdit(Session&, QJsonObject answer = {});
    void resumeReview(Session&);
    // Logs, once per session, a step outside the from/to table; the step is taken all the same.
    void checkStep(Session&, RecordingState to);
    QJsonObject limitsJson(const Session&) const;
    void fail(Error);
    void cancelActive(JsonReply);
    void handleEvent(const QJsonObject&);
    void stoppedOnBudget(Session&, const QJsonObject& observed = {});
    void noteFrameStall(Session&, const QJsonObject& stall);
    // `remembered`: the tray, dashboard and shortcut entry, whose microphone
    // and click-highlight choices are preferences, not requests: where one is
    // unavailable the recording prepares without it instead of failing.
    void prepareSession(const QJsonObject& params, JsonReply, bool remembered = false);
    // {available, route, drawnBy, targets, reason?, message?} for this desktop.
    QJsonObject clickCapability() const;
    // Click highlights run from Record to Stop: the desktop's presses go to the
    // helper, which draws them (or the compositor's own effect is switched on).
    // then: runs once the desktop has answered (or after clickWatchWaitMs), whether or not it could watch.
    void watchClicks(Session&, std::function<void()> then = {});
    void startCapture(const QString& id, JsonReply);
    static constexpr int clickWatchWaitMs = 1500;
    void unwatchClicks();
    // What a capture reported it records: {audioSources: {system, microphone}}, or
    // only audioEncoder from a backend that predates the microphone.
    static void noteCaptured(Session&, const QJsonObject& result, bool required);
    // The input a prepare (or the capabilities) asks about: the request's own
    // device, else the one chosen in Settings, else the system default.
    QString microphoneDevice(const QJsonObject& params) const;
    // capabilities() with what the sound server offers right now.
    QJsonObject withMicrophone(QJsonObject capabilities, const QJsonObject& microphones) const;
    // After the durable intent: a shell selection when needed, then the backend.
    void beginPrepare(quint64 generation);
    // A window target: the active external window or the identity asked for,
    // from the desktop's window list, before the helper opens its stream.
    void resolveWindow(quint64 generation);
    void prepareBackend(quint64 generation);
    void prepared(Error, const QJsonObject& result);
    QJsonObject shellFrame(const Session&, RecordingState) const;
    void closeShell(Session&);
    void commandSession(const QString& command, const QJsonObject& params, JsonReply);
    // `reply` answers once the export starts (or is refused); `done`, when
    // given, runs with the export's outcome.
    void retryExport(JsonReply reply, JsonReply done = {});
    void exportTo(const QString& command, const QJsonObject& params, JsonReply reply, JsonReply done = {});
    // The kept export for this revision and output, if any; a stale one is removed.
    QJsonObject takeKeptExport(Session&, quint64 revision);
    RecordingBackend::Reply marshal(quint64 generation, std::function<void(Error, QJsonObject)>);
    // While the capture starts, records, is paused or stops, every event from the backend
    // restarts silence_; when it runs out the helper is taken as hung, and the
    // session fails and ends it (#1994). Stopped in every other state.
    void heard(const Session&);
    static bool watched(RecordingState);
    // A start the helper stalled in after its PipeWire source failed: pipewire_stopped when
    // the daemon hung up, source_failed otherwise; `error` when nothing failed first.
    static Error stalledStart(const Session&, Error error);
    QTimer silence_;
    QString stagingRoot_;
    Host host_;
    std::unique_ptr<RecordingBackend> backend_;
    RecordingShell* shell_ = nullptr;
    RecordingWindows* windows_ = nullptr;
    RecordingClicks* clicks_ = nullptr;
    bool clicksWatched_ = false;
    std::optional<Session> session_;
    quint64 generation_ = 0;
    bool stopping_ = false;
    // Set by invoke() for the prepare it issues: its choices are remembered preferences.
    bool rememberedPreferences_ = false;
};
}
