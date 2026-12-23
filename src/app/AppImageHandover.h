#pragma once
#include <QJsonObject>
#include <QString>
#include <functional>

namespace putgd::handover {

// Snapshot of an AppImage file on disk so a running resident can tell whether
// its own file was deleted or replaced in place since startup (#2976).
struct FileIdentity {
 bool valid = false;
 quint64 device = 0;
 quint64 inode = 0;
 qint64 size = -1;
 qint64 mtimeSec = 0;
 qint64 mtimeNsec = 0;
 bool operator==(const FileIdentity&) const = default;
};

FileIdentity fileIdentity(const QString& path);

struct RunningAppImage {
 bool isAppImage = false;
 QString imagePath;
 FileIdentity startupIdentity;
 QString updateInfo;
 QString version;
 QString channel;
 qint64 appRunPid = 0;
 quint64 appRunStart = 0;
};

struct CandidateAppImage {
 QString imagePath;
 QString version;
 QString channel;
 QString view;
 bool background = false;
};

struct CandidateInspector {
 std::function<QString(const QString&)> canonicalPath;
 std::function<FileIdentity(const QString&)> identity;
 std::function<bool(const QString&)> ownedByUser;
 std::function<bool(const QString&)> executable;
 std::function<bool(const QString&)> isAppImage;
 std::function<QString(const QString&)> updateInformation;
};

struct Eligibility {
 bool eligible = false;
 // Eligible: "file_gone" | "file_replaced" | "newer_version".
 // Refused: "not_appimage" | "invalid_candidate" | "not_owned" | "not_executable" |
 //          "not_appimage_file" | "channel_mismatch" | "same_image" | "not_newer".
 QString reason;
 QString canonicalCandidate;
};

Eligibility evaluateEligibility(const RunningAppImage& running,
                                const CandidateAppImage& candidate,
                                const CandidateInspector& inspector = {});

// Central busy check for AppImage handover (#2976). Every resident subsystem
// that can hold in-progress work or unsaved state has an explicit probe here.
// checkBusy() fails closed (reports busy) if any probe is left unwired so a
// caller cannot silently forget a part.
struct BusyProbes {
 std::function<bool()> recording;
 std::function<bool()> scrollCapture;
 std::function<bool()> imageEditor;
 std::function<bool()> captureOrSelection;
 std::function<bool()> sensitiveCheck;
 std::function<bool()> uploads;
 std::function<bool()> textRecognition;
 std::function<bool()> historyWork;
 std::function<bool()> albumWork;
 std::function<bool()> setupWork;
 std::function<bool()> updateInstall;
 std::function<bool()> ocrModelDownload;
 std::function<bool()> diagnosticsBundle;
 std::function<bool()> clipboardWork;
 std::function<bool()> manualCleanup;
 std::function<bool()> shortcutRecording;
 std::function<bool()> uiCommandOrTransition;
 std::function<bool()> unsavedSettingsCheckpoint;
};

struct BusyState {
 bool busy = false;
 QString part;
 QString reason;
};

BusyState checkBusy(const BusyProbes& probes);

// Maps a live UI helper busy part ("unsaved_settings", "unsaved_album",
// "open_dialog", "ui_action", or fallback "ui_busy") to its catalog sentence.
QString busyReasonForUiPart(const QString& part);

// Whether a retained Settings checkpoint holds unsaved edits, conflicts, or a
// provisional destination draft.
bool hasUnsavedSettingsState(const QJsonObject& settingsState);

// Older running resident (such as stable 26.1221.9027) that returned
// unknown_method to app.handover, inspected via update.status.
struct LegacyStatus {
 bool isAppImage = false;
 QString version;
 QString imagePath;
};

LegacyStatus parseLegacyUpdateStatus(const QJsonObject& updateStatusResult);

bool shouldWarnLegacyResident(const LegacyStatus& legacy,
                              const QString& candidateCanonicalPath,
                              const QString& candidateVersion,
                              const std::function<bool(const QString&)>& existsOnDisk = {});

// Waits for the exact process (pid and /proc/<pid>/stat start time) to exit
// cleanly, without ever sending SIGTERM or SIGKILL. Returns true once gone.
bool waitForProcessExit(qint64 pid, quint64 startTime, int timeoutMs);

// Verified AppRun supervisor parent (PUTGD_APPRUN_PID / PUTGD_APPRUN_START).
struct AppRunParent {
 qint64 pid = 0;
 quint64 start = 0;
};
AppRunParent verifiedAppRunParent();

// Signals this launch's verified AppRun supervisor (SIGUSR1) to refresh
// putgd-ui.desktop / putgd-record.desktop after the previous AppRun cleaned up.
bool refreshAppRunIcons();

} // namespace putgd::handover
