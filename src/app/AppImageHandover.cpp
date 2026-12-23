#include "AppImageHandover.h"
#include "AppImageInstall.h"
#include "LocalIpc.h"
#include "LoginStartup.h"
#include "core/Update.h"
#include "putgd/strings/resident.h"
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QThread>
#include <algorithm>
#include <cerrno>
#include <climits>
#ifdef Q_OS_LINUX
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace putgd::handover {
namespace {

bool processRunning(qint64 pid, quint64 startTime) {
#ifdef Q_OS_LINUX
 if (pid <= 0 || startTime == 0) return false;
 QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
 if (!stat.open(QIODevice::ReadOnly)) return false;
 const auto line = stat.readAll();
 const auto fields = line.mid(line.lastIndexOf(')') + 1).split(' ');
 return fields.size() > 20 && fields[20].toULongLong() == startTime &&
        fields[1] != "Z" && fields[1] != "X";
#else
 Q_UNUSED(pid);
 Q_UNUSED(startTime);
 return false;
#endif
}

CandidateInspector hostInspector() {
 return {
  [](const QString& path) {
   const auto canonical = QFileInfo(path).canonicalFilePath();
   return canonical.isEmpty() ? QString{} : canonical;
  },
  [](const QString& path) { return fileIdentity(path); },
  [](const QString& path) {
#ifdef Q_OS_LINUX
   struct stat st{};
   return ::stat(QFile::encodeName(path).constData(), &st) == 0 && st.st_uid == ::getuid();
#else
   Q_UNUSED(path);
   return false;
#endif
  },
  [](const QString& path) {
#ifdef Q_OS_LINUX
   return ::access(QFile::encodeName(path).constData(), X_OK) == 0;
#else
   return QFileInfo(path).isExecutable();
#endif
  },
  [](const QString& path) { return appimage::isAppImage(path); },
  [](const QString& path) { return LoginStartup::appImageUpdateInformation(path); },
 };
}

} // namespace

FileIdentity fileIdentity(const QString& path) {
 if (path.isEmpty()) return {};
#ifdef Q_OS_LINUX
 struct stat st{};
 if (::stat(QFile::encodeName(path).constData(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
 return {true, quint64(st.st_dev), quint64(st.st_ino), qint64(st.st_size),
         qint64(st.st_mtim.tv_sec), qint64(st.st_mtim.tv_nsec)};
#else
 const QFileInfo info(path);
 if (!info.isFile()) return {};
 return {true, 0, 0, info.size(), info.lastModified().toSecsSinceEpoch(), 0};
#endif
}

Eligibility evaluateEligibility(const RunningAppImage& running,
                                const CandidateAppImage& candidate,
                                const CandidateInspector& custom) {
 if (!running.isAppImage || running.imagePath.isEmpty())
  return {false, QStringLiteral("not_appimage"), {}};
 if (candidate.imagePath.isEmpty() || !QDir::isAbsolutePath(candidate.imagePath) ||
     candidate.imagePath.contains('\n') || candidate.imagePath.contains('\r'))
  return {false, QStringLiteral("invalid_candidate"), {}};

 const auto defaults = hostInspector();
 const auto& canonicalPath = custom.canonicalPath ? custom.canonicalPath : defaults.canonicalPath;
 const auto& identity = custom.identity ? custom.identity : defaults.identity;
 const auto& ownedByUser = custom.ownedByUser ? custom.ownedByUser : defaults.ownedByUser;
 const auto& executable = custom.executable ? custom.executable : defaults.executable;
 const auto& isAppImage = custom.isAppImage ? custom.isAppImage : defaults.isAppImage;
 const auto& updateInformation = custom.updateInformation ? custom.updateInformation : defaults.updateInformation;

 const auto canonical = canonicalPath(candidate.imagePath);
 if (canonical.isEmpty() || !identity(canonical).valid)
  return {false, QStringLiteral("invalid_candidate"), {}};
 if (!ownedByUser(canonical))
  return {false, QStringLiteral("not_owned"), canonical};
 if (!executable(canonical))
  return {false, QStringLiteral("not_executable"), canonical};
 if (!isAppImage(canonical))
  return {false, QStringLiteral("not_appimage_file"), canonical};

 const auto candidateUpdateInfo = updateInformation(canonical);
 if (!running.updateInfo.isEmpty() || !candidateUpdateInfo.isEmpty()) {
  if (candidateUpdateInfo != running.updateInfo)
   return {false, QStringLiteral("channel_mismatch"), canonical};
 }
 if (candidate.channel != running.channel)
  return {false, QStringLiteral("channel_mismatch"), canonical};

 const auto currentId = identity(running.imagePath);
 const bool fileGone = !currentId.valid;
 const bool fileReplaced = currentId.valid &&
                           (!running.startupIdentity.valid || currentId != running.startupIdentity);
 if (!fileGone && !fileReplaced && canonical == running.imagePath)
  return {false, QStringLiteral("same_image"), canonical};
 if (fileGone)
  return {true, QStringLiteral("file_gone"), canonical};
 if (fileReplaced)
  return {true, QStringLiteral("file_replaced"), canonical};

 // Running AppImage is still intact on disk; hand over only to a strictly newer
 // release of the same channel (download-then-open without deleting first).
 const auto order = update::compareVersions(candidate.version, running.version);
 if (order && *order > 0)
  return {true, QStringLiteral("newer_version"), canonical};
 return {false, QStringLiteral("not_newer"), canonical};
}

BusyState checkBusy(const BusyProbes& probes) {
 struct Entry {
  const char* part;
  const std::function<bool()>* probe;
  QString (*reason)();
 };
 const Entry entries[] = {
  {"recording", &probes.recording, &strings::resident::handover::busy_recording},
  {"scroll_capture", &probes.scrollCapture, &strings::resident::handover::busy_scroll_capture},
  {"image_editor", &probes.imageEditor, &strings::resident::handover::busy_image_editor},
  {"capture", &probes.captureOrSelection, &strings::resident::handover::busy_capture},
  {"sensitive_check", &probes.sensitiveCheck, &strings::resident::handover::busy_sensitive_check},
  {"upload", &probes.uploads, &strings::resident::handover::busy_upload},
  {"text_recognition", &probes.textRecognition, &strings::resident::handover::busy_text_recognition},
  {"history", &probes.historyWork, &strings::resident::handover::busy_history},
  {"album", &probes.albumWork, &strings::resident::handover::busy_album},
  {"setup", &probes.setupWork, &strings::resident::handover::busy_setup},
  {"update_install", &probes.updateInstall, &strings::resident::handover::busy_update_install},
  {"ocr_download", &probes.ocrModelDownload, &strings::resident::handover::busy_ocr_download},
  {"diagnostics", &probes.diagnosticsBundle, &strings::resident::handover::busy_diagnostics},
  {"clipboard", &probes.clipboardWork, &strings::resident::handover::busy_clipboard},
  {"cleanup", &probes.manualCleanup, &strings::resident::handover::busy_cleanup},
  {"shortcut_recording", &probes.shortcutRecording, &strings::resident::handover::busy_shortcut_recording},
  {"ui_busy", &probes.uiCommandOrTransition, &strings::resident::handover::busy_ui_busy},
  {"unsaved_settings", &probes.unsavedSettingsCheckpoint, &strings::resident::handover::busy_unsaved_settings},
 };
 for (const auto& entry : entries) {
  if (!entry.probe || !(*entry.probe))
   return {true, QStringLiteral("unconfigured_") + QLatin1String(entry.part),
           strings::resident::handover::busy_unconfigured()};
  if ((*entry.probe)())
   return {true, QLatin1String(entry.part), entry.reason()};
 }
 return {};
}

QString busyReasonForUiPart(const QString& part) {
 if (part == QLatin1String("unsaved_settings"))
  return strings::resident::handover::busy_unsaved_settings();
 if (part == QLatin1String("unsaved_album"))
  return strings::resident::handover::busy_unsaved_album();
 if (part == QLatin1String("open_dialog"))
  return strings::resident::handover::busy_open_dialog();
 if (part == QLatin1String("shortcut_recording"))
  return strings::resident::handover::busy_shortcut_recording();
 return strings::resident::handover::busy_ui_busy();
}

bool hasUnsavedSettingsState(const QJsonObject& settingsState) {
 if (settingsState.isEmpty()) return false;
 if (settingsState["dirty"].toBool() || settingsState["conflict"].toBool() ||
     settingsState["autosaveBlocked"].toBool() ||
     !settingsState["provisionalProfile"].toObject().isEmpty())
  return true;
 for (const auto& editor : settingsState["profileEditors"].toArray())
  if (editor.toObject()["providers"].toObject().size() > 1) return true;
 return false;
}

LegacyStatus parseLegacyUpdateStatus(const QJsonObject& result) {
 const auto build = result["build"].toObject();
 const auto install = result["install"].toObject();
 const auto image = install["image"].toString();
 const bool isAppImage = build["packageTarget"].toString() == QLatin1String("appimage") && !image.isEmpty();
 return {isAppImage, build["version"].toString(), image};
}

bool shouldWarnLegacyResident(const LegacyStatus& legacy,
                              const QString& candidateCanonicalPath,
                              const QString& candidateVersion,
                              const std::function<bool(const QString&)>& existsOnDisk) {
 if (!legacy.isAppImage || legacy.imagePath.isEmpty()) return false;
 const auto exists = existsOnDisk ? existsOnDisk : [](const QString& path) { return QFileInfo(path).isFile(); };
 if (!exists(legacy.imagePath)) return true;
 if (!candidateCanonicalPath.isEmpty() && legacy.imagePath != candidateCanonicalPath) return true;
 if (!legacy.version.isEmpty() && !candidateVersion.isEmpty() && legacy.version != candidateVersion) return true;
 return false;
}

bool waitForProcessExit(qint64 pid, quint64 startTime, int timeoutMs) {
#ifdef Q_OS_LINUX
 if (pid <= 0 || startTime == 0) return false;
 if (!processRunning(pid, startTime)) return true;
 int pidfd = -1;
#ifdef SYS_pidfd_open
 pidfd = int(::syscall(SYS_pidfd_open, pid_t(pid), 0));
 if (pidfd >= 0 && !processRunning(pid, startTime)) {
  ::close(pidfd);
  return true;
 }
#endif
 struct Closer {
  int& fd;
  ~Closer() {
   if (fd >= 0) ::close(fd);
  }
 } closer{pidfd};
 QDeadlineTimer deadline(timeoutMs);
 for (;;) {
  if (!processRunning(pid, startTime)) return true;
  if (deadline.hasExpired()) return false;
  if (pidfd >= 0) {
   pollfd item{pidfd, POLLIN, 0};
   const int result = ::poll(&item, 1, int(std::min<qint64>(deadline.remainingTime(), INT_MAX)));
   if (result > 0 && (item.revents & POLLIN)) return true;
   if (result > 0) return !processRunning(pid, startTime);
   if (result < 0 && errno == EINTR) continue;
   if (result < 0) return !processRunning(pid, startTime);
  } else {
   QThread::msleep(50);
  }
 }
#else
 Q_UNUSED(pid);
 Q_UNUSED(startTime);
 Q_UNUSED(timeoutMs);
 return false;
#endif
}

AppRunParent verifiedAppRunParent() {
#ifdef Q_OS_LINUX
 bool pidOk = false, startOk = false;
 const qint64 pid = qEnvironmentVariable("PUTGD_APPRUN_PID").toLongLong(&pidOk);
 const quint64 start = qEnvironmentVariable("PUTGD_APPRUN_START").toULongLong(&startOk);
 if (!pidOk || !startOk || pid <= 1 || start == 0) return {};
 if (qint64(::getppid()) != pid) return {};
 if (processStartTime(pid) != start) return {};
 return {pid, start};
#else
 return {};
#endif
}

bool refreshAppRunIcons() {
#ifdef Q_OS_LINUX
 const auto parent = verifiedAppRunParent();
 if (parent.pid <= 0) return false;
 return ::kill(pid_t(parent.pid), SIGUSR1) == 0;
#else
 return false;
#endif
}

} // namespace putgd::handover
