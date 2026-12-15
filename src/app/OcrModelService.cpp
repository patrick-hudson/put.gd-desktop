#include "OcrModelService.h"
#include "core/Log.h"
#include "core/TextJob.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <memory>
#include <utility>
#include "putgd/strings/resident.h"

namespace putgd {
namespace {
constexpr qint64 maximumChildOutput = 64 * 1024;
QString isoNow() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODate); }
} // namespace

OcrModelService::OcrModelService(SettingsService& settings,
                                 QString cliProgram,
                                 QString ocrHelperPath,
                                 QString modelDirectory,
                                 QObject* parent)
    : QObject(parent),
      settings_(settings),
      cliProgram_(std::move(cliProgram)),
      ocrHelperPath_(ocrHelperPath.isEmpty() ? TextJob::defaultHelper() : ocrHelperPath),
      modelDir_(modelDirectory.isEmpty() ? paddleModel::defaultDirectory() : modelDirectory),
      pack_(paddleModel::defaultPack()),
      ortProbeDeadline_(this),
      downloadDeadline_(this),
      cancelKillTimer_(this) {
 // Packaged helpers always contain the pack. The startup probe checks the
 // embedded digests and can switch to an independently verified user pack.
 customModelDir_ = !modelDirectory.isEmpty();
 bundled_ = !customModelDir_ && ocrHelperPath.isEmpty();
 ortProbeDeadline_.setSingleShot(true);
 ortProbeDeadline_.setInterval(ortProbeTimeoutMs);
 connect(&ortProbeDeadline_, &QTimer::timeout, this, [this] {
  if (ortProbe_) ortProbe_->kill();
 });

 downloadDeadline_.setSingleShot(true);
 downloadDeadline_.setInterval(downloadTimeoutMs);
 connect(&downloadDeadline_, &QTimer::timeout, this, [this] {
  if (downloader_) {
   logging::warning(logApp(), "PaddleOCR model download timed out and was stopped");
   downloader_->kill();
  }
 });

 cancelKillTimer_.setSingleShot(true);
 cancelKillTimer_.setInterval(1500);
 connect(&cancelKillTimer_, &QTimer::timeout, this, [this] {
  if (downloader_ && downloader_->state() != QProcess::NotRunning) {
   downloader_->kill();
  }
 });
}

OcrModelService::~OcrModelService() {
 shutdown();
}

void OcrModelService::shutdown() {
 shutdownCancel_->store(true);
 ++verificationGeneration_;
 ortProbeDeadline_.stop();
 downloadDeadline_.stop();
 cancelKillTimer_.stop();
 if (ortProbe_) {
  ortProbe_->disconnect();
  ortProbe_->kill();
  ortProbe_->waitForFinished(500);
  ortProbe_ = nullptr;
 }
 if (downloader_) {
  downloader_->disconnect();
  downloader_->terminate();
  if (!downloader_->waitForFinished(500)) {
   downloader_->kill();
   downloader_->waitForFinished(1000);
  }
  downloader_ = nullptr;
  paddleModel::cleanStaleStaging(modelDir_, pack_);
 }
 verifyingPostInstall_ = false;
 const auto probeWaiters = std::exchange(ortProbeWaiters_, {});
 for (const auto& fn : probeWaiters) {
  if (fn) fn();
 }
 const auto queuedVerifies = std::exchange(queuedVerifyWaiters_, {});
 for (auto& fn : queuedVerifies) {
  if (fn) fn({});
 }
 const auto waiting = std::exchange(cancelReplies_, {});
 for (const auto& r : waiting) {
  r({QStringLiteral("cancelled"), putgd::strings::resident::ocr_model_service::put_gd_is_shutting_down(), {}}, {});
 }
}

void OcrModelService::start() {
 paddleModel::cleanStaleStaging(modelDir_, pack_);
 probeOrt(false);
}

void OcrModelService::setOrtStatusForTesting(bool available, QString version, QString error) {
 ortTestingOverride_ = true;
 ortProbed_ = true;
 ortAvailable_ = available;
 ortVersion_ = std::move(version);
 ortError_ = std::move(error);
 emit changed();
}

bool OcrModelService::ortAvailable() const {
 if (ortProbed_) return ortAvailable_;
 return paddleModel::ortLibraryPresent(QFileInfo(ocrHelperPath_).absolutePath());
}

void OcrModelService::finishOrtProbe(bool available, QString version, QString error, bool bundled) {
 const bool useBundle = bundled && !customModelDir_;
 const bool changedState = bundled_ != useBundle || !ortProbed_ || ortAvailable_ != available || ortVersion_ != version || ortError_ != error;
 bundled_ = useBundle;
 ortProbed_ = true;
 ortAvailable_ = available;
 ortVersion_ = std::move(version);
 ortError_ = std::move(error);
 lastOrtProbe_.start();
 if (changedState) emit changed();
 const auto waiters = std::exchange(ortProbeWaiters_, {});
 for (const auto& fn : waiters) {
  if (fn) fn();
 }
}

void OcrModelService::probeOrt(bool force, std::function<void()> onDone) {
 if (ortTestingOverride_) {
  if (onDone) onDone();
  return;
 }
 if (ortProbe_) {
  if (onDone) ortProbeWaiters_.append(std::move(onDone));
  return;
 }
 if (ortProbed_ && !force) {
  if (onDone) onDone();
  return;
 }
 if (onDone) ortProbeWaiters_.append(std::move(onDone));
 const QFileInfo helper(ocrHelperPath_);
 if (!helper.isFile() || !helper.isExecutable()) {
  finishOrtProbe(false, {}, QStringLiteral("text_helper_missing"));
  return;
 }
 auto* proc = new QProcess(this);
 ortProbe_ = proc;
 proc->setProcessChannelMode(QProcess::SeparateChannels);
 // Match TextJob's cleared runtime environment so probe and recognition agree (Sol S8).
 QProcessEnvironment env;
 env.insert(QStringLiteral("OMP_THREAD_LIMIT"), QStringLiteral("1"));
 env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
 proc->setProcessEnvironment(env);
 auto output = std::make_shared<QByteArray>();
 connect(proc, &QProcess::readyReadStandardOutput, proc, [proc, output] {
  *output += proc->readAllStandardOutput();
  if (output->size() > maximumChildOutput) proc->kill();
 });
 connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError err) {
  if (err != QProcess::FailedToStart || ortProbe_ != proc) return;
  ortProbeDeadline_.stop();
  ortProbe_ = nullptr;
  proc->deleteLater();
  finishOrtProbe(false, {}, QStringLiteral("probe_failed"));
 });
 connect(proc, &QProcess::finished, this, [this, proc, output](int, QProcess::ExitStatus) {
  if (ortProbe_ != proc) return;
  ortProbeDeadline_.stop();
  *output += proc->readAllStandardOutput();
  ortProbe_ = nullptr;
  proc->deleteLater();
  const auto obj = QJsonDocument::fromJson(output->trimmed()).object();
  const bool avail = obj[QStringLiteral("available")].toBool(false);
  const QString ver = obj[QStringLiteral("version")].toString();
  const QString err = avail ? QString() : obj[QStringLiteral("error")].toString(QStringLiteral("ort_unavailable"));
  finishOrtProbe(avail, ver, err, obj["bundled"].toBool());
 });
 ortProbeDeadline_.start();
 proc->start(ocrHelperPath_, {QStringLiteral("--ort-probe")}, QIODevice::ReadOnly);
}

QJsonObject OcrModelService::downloadJson() const {
 QJsonObject obj = download_;
 if (!obj.contains(QStringLiteral("state"))) obj[QStringLiteral("state")] = QStringLiteral("idle");
 obj[QStringLiteral("running")] = bool(downloader_) || verifyingPostInstall_;
 if (!obj.contains(QStringLiteral("total"))) obj[QStringLiteral("total")] = double(pack_.totalBytes());
 if (!obj.contains(QStringLiteral("bytes"))) obj[QStringLiteral("bytes")] = 0;
 return obj;
}

void OcrModelService::recordVerification(const paddleModel::Status& modelStatus) const {
 if (modelStatus.state == QLatin1String("unsafe")) {
  // Sol R7 #3: an inconclusive inspection (e.g. reader_lock_busy, cancelled,
  // or unreadable/unsafe directory) did not inspect the pack files; preserve
  // any previously established per-file corruption record.
  return;
 }
 if (modelStatus.installed && modelStatus.verified) {
  verifiedStamps_ = modelStatus.stamps;
  corruptFileStamps_.clear();
  return;
 }
 verifiedStamps_.clear();
 // Sol S6: associate each negative verification result with the specific
 // failed file's stamp so modifying an unrelated valid file never clears
 // a known corruption result for an unchanged corrupt file.
 QHash<QString, paddleModel::FileStamp> byName;
 for (const auto& st : modelStatus.stamps) byName.insert(st.fileName, st);
 for (const auto& spec : pack_.files) {
  if (modelStatus.invalidFiles.contains(spec.fileName) && byName.contains(spec.fileName)) {
   corruptFileStamps_.insert(spec.fileName, byName.value(spec.fileName));
  } else {
   corruptFileStamps_.remove(spec.fileName);
  }
 }
}

QJsonObject OcrModelService::buildStatus(const paddleModel::Status& modelStatus) const {
 const bool ortOk = ortAvailable();
 paddleModel::Status effective = modelStatus;
 if (!effective.verified && effective.state != QLatin1String("unsafe") && !corruptFileStamps_.isEmpty()) {
  QHash<QString, paddleModel::FileStamp> byName;
  for (const auto& st : effective.stamps) byName.insert(st.fileName, st);
  const auto tracked = corruptFileStamps_.keys();
  for (const auto& name : tracked) {
   const auto it = byName.constFind(name);
   if (it != byName.constEnd() && it.value() == corruptFileStamps_.value(name)) {
    if (!effective.invalidFiles.contains(name)) effective.invalidFiles.append(name);
   } else {
    corruptFileStamps_.remove(name);
   }
  }
  if (!effective.invalidFiles.isEmpty()) {
   effective.state = QStringLiteral("corrupt");
   effective.installed = false;
   effective.verified = false;
   effective.error = QStringLiteral("integrity_mismatch");
  }
 }

 auto modelObj = effective.toJson();
 // Never carry verified:true across file modifications: require either a fresh
 // hash check or an exact per-file (dev, ino, size, mtime, ctime) match (Sol S1).
 const bool stampMatch = !verifiedStamps_.isEmpty() && effective.stamps == verifiedStamps_;
 if (effective.installed && (effective.verified || stampMatch)) {
  modelObj[QStringLiteral("verified")] = true;
 } else {
  modelObj[QStringLiteral("verified")] = false;
  if (!effective.installed || !stampMatch) verifiedStamps_.clear();
 }
 QJsonObject ortObj{
     {QStringLiteral("available"), ortOk},
     {QStringLiteral("probed"), ortProbed_},
     {QStringLiteral("hint"), paddleModel::ortInstallHint()},
 };
 if (!ortVersion_.isEmpty()) ortObj[QStringLiteral("version")] = ortVersion_;
 if (!ortOk && !ortError_.isEmpty()) ortObj[QStringLiteral("error")] = ortError_;

 return QJsonObject{
     {QStringLiteral("engine"), settings_.snapshot().textRecognitionEngine},
     {QStringLiteral("available"), ortOk && (bundled_ || effective.installed)},
     {QStringLiteral("bundled"), bundled_},
     {QStringLiteral("pack"), pack_.toJson()},
     {QStringLiteral("ort"), ortObj},
     {QStringLiteral("model"), modelObj},
     {QStringLiteral("download"), downloadJson()},
 };
}

QJsonObject OcrModelService::status(bool verifyHashes) const {
 const auto modelStatus = paddleModel::inspect(
     modelDir_, verifyHashes, pack_,
     [cancelFlag = shutdownCancel_] { return cancelFlag->load(); },
     verifyHashes ? verifyLockTimeoutMs_ : -1);
 if (verifyHashes) {
  recordVerification(modelStatus);
 } else if (!modelStatus.installed || (!verifiedStamps_.isEmpty() && modelStatus.stamps != verifiedStamps_)) {
  verifiedStamps_.clear();
 }
 return buildStatus(modelStatus);
}

void OcrModelService::enqueueBackgroundVerify(quint64 generation, std::function<void(const paddleModel::Status&)> onDone) {
 // Sol R8 #1 / R9 #1: coalesce all waiting callers for the same generation
 // into a single pending verification pass (at most 1 in-flight + 1 queued),
 // installing the replacement generation and waiter BEFORE dispatching stale
 // callbacks so a re-entrant callback that bumps the generation and enqueues
 // a newer verification cannot have its queue state overwritten on unwind.
 QList<std::function<void(const paddleModel::Status&)>> stale;
 if (!queuedVerifyWaiters_.isEmpty() && queuedVerifyGeneration_ != generation) {
  stale = std::exchange(queuedVerifyWaiters_, {});
 }
 queuedVerifyGeneration_ = generation;
 queuedVerifyWaiters_.append(std::move(onDone));
 QPointer<OcrModelService> guard(this);
 for (auto& fn : stale) {
  if (fn) fn({});
 }
 if (guard && !guard->shutdownCancel_->load()) guard->pumpBackgroundVerify();
}

void OcrModelService::pumpBackgroundVerify() {
 while (!verifyInFlight_ && !queuedVerifyWaiters_.isEmpty()) {
  const quint64 batchGen = queuedVerifyGeneration_;
  auto batch = std::exchange(queuedVerifyWaiters_, {});
  if (shutdownCancel_->load() || batchGen != verificationGeneration_) {
   for (auto& fn : batch) {
    if (fn) fn({});
   }
   continue;
  }
  verifyInFlight_ = true;
  auto result = std::make_shared<paddleModel::Status>();
  const QString dir = modelDir_;
  const auto pack = pack_;
  const auto cancelFlag = shutdownCancel_;
  const int lockTimeoutMs = verifyLockTimeoutMs_;
  QPointer<OcrModelService> guard(this);
  background_(
      [dir, pack, result, cancelFlag, lockTimeoutMs] {
       *result = paddleModel::inspect(dir, true, pack, [cancelFlag] { return cancelFlag->load(); }, lockTimeoutMs);
      },
      [guard, result, batch = std::move(batch)]() mutable {
       if (!guard) return;
       for (auto& fn : batch) {
        if (fn) fn(*result);
       }
       if (!guard) return;
       guard->verifyInFlight_ = false;
       if (!guard->shutdownCancel_->load()) guard->pumpBackgroundVerify();
      });
  return;
 }
}

void OcrModelService::inspectStatus(bool verifyHashes, JsonReply reply) {
 auto runInspect = [this, verifyHashes, reply = std::move(reply)]() mutable {
  if (shutdownCancel_->load()) {
   reply({QStringLiteral("cancelled"), putgd::strings::resident::ocr_model_service::put_gd_is_shutting_down(), {}}, {});
   return;
  }
  if (!verifyHashes || !background_) {
   reply({}, status(verifyHashes));
   return;
  }
  const quint64 gen = verificationGeneration_;
  QPointer<OcrModelService> guard(this);
  enqueueBackgroundVerify(gen, [guard, gen, reply = std::move(reply)](const paddleModel::Status& res) {
   if (!guard || guard->shutdownCancel_->load()) {
    reply({QStringLiteral("cancelled"), putgd::strings::resident::ocr_model_service::put_gd_is_shutting_down(), {}}, {});
    return;
   }
   // Ignore stale verification completions that started before a newer
   // install, repair, delete, pack change, or model-directory change.
   if (guard->verificationGeneration_ != gen) {
    reply({}, guard->status(false));
    return;
   }
   const bool hadCorrupt = !guard->corruptFileStamps_.isEmpty();
   guard->recordVerification(res);
   if (hadCorrupt != !guard->corruptFileStamps_.isEmpty()) emit guard->changed();
   reply({}, guard->buildStatus(res));
  });
 };

 // Bounded ORT recheck (Sol S8): after a negative startup probe (or when
 // explicit verify is requested), re-probe ORT so installing libonnxruntime
 // takes effect without restarting put.gd.
 constexpr qint64 recheckCooldownMs = 2000;
 const bool shouldRecheck = !ortTestingOverride_ &&
                            (ortProbe_ || !ortProbed_ || verifyHashes ||
                             (!ortAvailable_ && (!lastOrtProbe_.isValid() || lastOrtProbe_.elapsed() >= recheckCooldownMs)));
 if (shouldRecheck) {
  QPointer<OcrModelService> guard(this);
  auto sharedInspect = std::make_shared<std::function<void()>>(std::move(runInspect));
  probeOrt(true, [guard, sharedInspect] {
   if (guard && *sharedInspect) (*sharedInspect)();
  });
  return;
 }
 runInspect();
}

void OcrModelService::download(JsonReply reply) {
 if (downloader_ || verifyingPostInstall_) {
  reply({QStringLiteral("ocr_model_busy"), putgd::strings::resident::ocr_model_service::the_paddleocr_model_is_already(), {}}, {});
  return;
 }
 const auto current = paddleModel::inspect(modelDir_, false, pack_);
 if (current.state == QLatin1String("unsafe")) {
  reply({QStringLiteral("ocr_model_unsafe"),
         putgd::strings::resident::ocr_model_service::the_paddleocr_model_folder_failed(paddleModel::displayDirectory(modelDir_)),
         {{QStringLiteral("reason"), current.error}}},
        {});
  return;
 }

 auto* proc = new QProcess(this);
 downloader_ = proc;
 cancelling_ = false;
 proc->setProcessChannelMode(QProcess::SeparateChannels);
 download_ = QJsonObject{
     {QStringLiteral("state"), QStringLiteral("running")},
     {QStringLiteral("phase"), QStringLiteral("starting")},
     {QStringLiteral("bytes"), 0},
     {QStringLiteral("total"), double(pack_.totalBytes())},
     {QStringLiteral("fileIndex"), 0},
     {QStringLiteral("fileCount"), int(pack_.files.size())},
     {QStringLiteral("startedAt"), isoNow()},
 };

 auto buffer = std::make_shared<QByteArray>();
 auto last = std::make_shared<QByteArray>();
 connect(proc, &QProcess::readyReadStandardOutput, proc, [this, proc, buffer, last] {
  *buffer += proc->readAllStandardOutput();
  for (qsizetype end; (end = buffer->indexOf('\n')) >= 0;) {
   const QByteArray line = buffer->left(end).trimmed();
   buffer->remove(0, end + 1);
   if (QJsonDocument::fromJson(line).object().contains(QStringLiteral("schemaVersion"))) {
    *last = line;
   } else {
    handleDownloadLine(line);
   }
  }
  if (buffer->size() > maximumChildOutput) proc->kill();
 });
 connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError err) {
  if (err != QProcess::FailedToStart || downloader_ != proc) return;
  downloadDeadline_.stop();
  cancelKillTimer_.stop();
  downloader_ = nullptr;
  proc->deleteLater();
  finishDownload({}, {QStringLiteral("ocr_model_download_failed"),
                      putgd::strings::resident::ocr_model_service::couldnt_start_the_paddleocr_model(),
                      {{QStringLiteral("program"), cliProgram_}}});
 });
 connect(proc, &QProcess::finished, this, [this, proc, buffer, last](int code, QProcess::ExitStatus exitStatus) {
  if (downloader_ != proc) return;
  downloadDeadline_.stop();
  cancelKillTimer_.stop();
  *buffer += proc->readAllStandardOutput();
  const QByteArray tail = buffer->trimmed();
  if (QJsonDocument::fromJson(tail).object().contains(QStringLiteral("schemaVersion"))) {
   *last = tail;
  }
  downloader_ = nullptr;
  proc->deleteLater();
  const Error fallback = cancelling_
                             ? Error{QStringLiteral("cancelled"), putgd::strings::resident::ocr_model_service::model_download_cancelled(), {}}
                             : Error{QStringLiteral("ocr_model_download_failed"), putgd::strings::resident::ocr_model_service::the_paddleocr_model_downloader_stopped(), {}};
  finishDownload(exitStatus == QProcess::NormalExit && (code == 0 || code == 1) ? *last : QByteArray(), fallback);
 });

 QStringList args{QStringLiteral("--download-ocr-model"), QStringLiteral("--model-dir"), modelDir_};
 logging::info(logApp(), "Downloading PaddleOCR model pack", {{QStringLiteral("pack"), pack_.id}});
 downloadDeadline_.start();
 proc->start(cliProgram_, prefix_ + args, QIODevice::ReadOnly);
 emit changed();
 reply({}, status(false));
}

void OcrModelService::handleDownloadLine(const QByteArray& line) {
 const auto event = QJsonDocument::fromJson(line).object();
 if (event[QStringLiteral("event")] != QLatin1String("progress")) return;
 for (const char* key : {"phase", "file", "bytes", "total", "fileIndex", "fileCount"}) {
  const auto qkey = QLatin1String(key);
  if (event.contains(qkey)) download_[qkey] = event[qkey];
 }
 emit changed();
}

void OcrModelService::finishDownload(const QByteArray& lastLine, const Error& fallbackError) {
 const auto replyObj = QJsonDocument::fromJson(lastLine).object();
 Error error = fallbackError;
 QJsonObject result;
 if (replyObj[QStringLiteral("schemaVersion")] == 1 && replyObj[QStringLiteral("ok")] == true) {
  error = {};
  result = replyObj[QStringLiteral("result")].toObject();
 } else if (replyObj[QStringLiteral("schemaVersion")] == 1 && replyObj[QStringLiteral("ok")] == false) {
  const auto e = replyObj[QStringLiteral("error")].toObject();
  error = {e[QStringLiteral("code")].toString(), e[QStringLiteral("message")].toString(), e[QStringLiteral("details")].toObject()};
 }

 const bool committed = (replyObj[QStringLiteral("schemaVersion")] == 1 && replyObj[QStringLiteral("ok")] == true);
 const bool wasCancelled = !committed && (cancelling_ || error.code == QLatin1String("cancelled"));
 cancelling_ = false;
 if (error) {
  paddleModel::cleanStaleStaging(modelDir_, pack_);
 }

 download_[QStringLiteral("finishedAt")] = isoNow();
 if (wasCancelled) {
  download_[QStringLiteral("state")] = QStringLiteral("cancelled");
  download_[QStringLiteral("phase")] = QStringLiteral("cancelled");
  download_.remove(QStringLiteral("error"));
  logging::info(logApp(), "PaddleOCR model download cancelled");
 } else if (error) {
  download_[QStringLiteral("state")] = QStringLiteral("failed");
  download_[QStringLiteral("phase")] = QStringLiteral("failed");
  download_[QStringLiteral("error")] = error.toJson();
  logging::warning(logApp(), "PaddleOCR model download failed", {{QStringLiteral("code"), error.code}});
 } else {
  // Sol R7 #1: atomic publication already committed, so any cancellation that
  // raced with downloader exit can no longer abort publication. Reply to
  // waiting cancellation callers immediately instead of deferring them behind
  // post-install verification.
  const auto waitingCancels = std::exchange(cancelReplies_, {});
  // Sol R5 #2: run post-install SHA-256 verification on the background executor
  // (never blocking the resident's event-loop thread on an unbounded flock) and
  // finalize download state on its generation-checked completion.
  ++verificationGeneration_;
  const quint64 gen = verificationGeneration_;
  auto finalize = [this, gen, result](const paddleModel::Status& postInstall) {
   verifyingPostInstall_ = false;
   if (verificationGeneration_ == gen) {
    recordVerification(postInstall);
    download_[QStringLiteral("finishedAt")] = isoNow();
    if (postInstall.installed && postInstall.verified) {
     download_[QStringLiteral("state")] = QStringLiteral("installed");
     download_[QStringLiteral("phase")] = QStringLiteral("done");
     download_[QStringLiteral("bytes")] = double(pack_.totalBytes());
     download_.remove(QStringLiteral("error"));
     logging::info(logApp(), "PaddleOCR model pack installed and verified", {{QStringLiteral("pack"), pack_.id}, {QStringLiteral("bytes"), result[QStringLiteral("bytes")]}});
    } else {
     download_[QStringLiteral("state")] = QStringLiteral("failed");
     download_[QStringLiteral("phase")] = QStringLiteral("failed");
     download_[QStringLiteral("error")] = Error{QStringLiteral("ocr_model_verification_failed"), putgd::strings::resident::ocr_model_service::installed_paddleocr_model_files_failed(), {}}.toJson();
     logging::warning(logApp(), "PaddleOCR model pack failed post-install verification");
    }
    emit changed();
   }
  };
  if (background_) {
   verifyingPostInstall_ = true;
   download_[QStringLiteral("phase")] = QStringLiteral("verifying");
   emit changed();
   QPointer<OcrModelService> guard(this);
   enqueueBackgroundVerify(gen, [guard, finalize = std::move(finalize)](const paddleModel::Status& postInstall) mutable {
    if (!guard || guard->shutdownCancel_->load()) return;
    finalize(postInstall);
   });
   if (!waitingCancels.isEmpty()) {
    const auto current = status(false);
    for (const auto& r : waitingCancels) r({}, current);
   }
   return;
  }
  finalize(paddleModel::inspect(modelDir_, true, pack_, [cancelFlag = shutdownCancel_] { return cancelFlag->load(); }, verifyLockTimeoutMs_));
  if (!waitingCancels.isEmpty()) {
   const auto current = status(false);
   for (const auto& r : waitingCancels) r({}, current);
  }
  return;
 }

 emit changed();
 const auto waiting = std::exchange(cancelReplies_, {});
 if (!waiting.isEmpty()) {
  const auto current = status(false);
  for (const auto& r : waiting) r({}, current);
 }
}

void OcrModelService::cancelDownload(JsonReply reply) {
 if (!downloader_) {
  // Either idle, or atomic publication already committed and post-install
  // verification is finalizing: respond immediately with the committed state
  // (never deferring cancellation behind a background verification worker).
  reply({}, status(false));
  return;
 }
 cancelReplies_.append(std::move(reply));
 if (cancelling_) return;
 cancelling_ = true;
 downloader_->terminate();
 cancelKillTimer_.start();
}

void OcrModelService::removeModel(JsonReply reply) {
 if (downloader_ || verifyingPostInstall_) {
  reply({QStringLiteral("ocr_model_busy"), putgd::strings::resident::ocr_model_service::cancel_the_active_model_download(), {}}, {});
  return;
 }
 if (busy_) {
  if (const QString reason = busy_(); !reason.isEmpty()) {
   reply({QStringLiteral("text_busy"), reason, {}}, {});
   return;
  }
 }
 Error error;
 bool existed = false;
 if (!paddleModel::remove(modelDir_, error, &existed, pack_)) {
  reply(error, {});
  return;
 }
 ++verificationGeneration_;
 verifiedStamps_.clear();
 corruptFileStamps_.clear();
 download_ = QJsonObject{};
 logging::info(logApp(), "PaddleOCR model pack deleted", {{QStringLiteral("existed"), existed}});
 emit changed();
 auto out = status(false);
 out[QStringLiteral("removed")] = existed;
 reply({}, out);
}

} // namespace putgd
