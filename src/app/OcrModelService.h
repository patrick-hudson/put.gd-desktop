#pragma once
#include "core/Error.h"
#include "core/PaddleModel.h"
#include "core/SettingsService.h"
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>

namespace putgd {

// Resident manager for the optional PaddleOCR (PP-OCRv6 Tiny) model
// pack (#2364). Downloads run strictly on demand inside a short-lived
// `putgd-cli --download-ocr-model` child process so the resident never links
// QtNetwork, OpenSSL or ONNX Runtime. ONNX Runtime availability is probed
// asynchronously via `putgd-ocr --ort-probe`.
class OcrModelService final : public QObject {
 Q_OBJECT
public:
 using JsonReply = std::function<void(Error, QJsonObject)>;
 static constexpr int downloadTimeoutMs = 15 * 60 * 1000;
 static constexpr int ortProbeTimeoutMs = 5000;

 OcrModelService(SettingsService& settings,
                 QString cliProgram,
                 QString ocrHelperPath = {},
                 QString modelDirectory = {},
                 QObject* parent = nullptr);
 ~OcrModelService() override;

 // Cleans abandoned staging and runs one async `putgd-ocr --ort-probe`.
 // Never downloads models automatically.
 void start();
 // Signal any in-flight background verification workers to exit promptly and
 // terminate active child processes. Called before OperationService joins
 // background threads during resident shutdown (Sol R6 #1).
 void shutdown();

 // Empty selects the read-only pack in putgd-ocr. Management always targets modelDir_.
 QString recognitionDirectory() const { return bundled_ ? QString() : modelDir_; }
 QString modelDirectory() const { return modelDir_; }
 const paddleModel::Pack& pack() const { return pack_; }
 // A file on disk is not evidence that the confined helper can load it.
 bool needsInitialProbe() const { return !ortProbed_ && !shutdownCancel_->load(); }
 bool ortAvailable() const;
 QString ortVersion() const { return ortVersion_; }
 bool downloading() const { return bool(downloader_) || verifyingPostInstall_; }

 // Non-secret status of the PaddleOCR model pack, ONNX Runtime, and active download.
 QJsonObject status(bool verifyHashes = false) const;

 // Explicit on-demand actions (exposed via text.status, text.downloadModel,
 // text.cancelModelDownload, text.deleteModel).
 void inspectStatus(bool verifyHashes, JsonReply reply);
 void download(JsonReply reply);
 void cancelDownload(JsonReply reply);
 void removeModel(JsonReply reply);

 // Busy predicate (e.g. text recognition job active) refusing deletion while in use.
 void setBusy(std::function<QString()> busy) { busy_ = std::move(busy); }
 // Off-thread runner for full SHA-256 verification.
 void setBackground(std::function<void(std::function<void()>, std::function<void()>)> bg) { background_ = std::move(bg); }

 // Test seams.
 void setProgram(QString program, QStringList prefix = {}) { cliProgram_ = std::move(program); prefix_ = std::move(prefix); }
 void setModelDirectory(QString directory) { customModelDir_ = true; bundled_ = false; modelDir_ = std::move(directory); ++verificationGeneration_; verifiedStamps_.clear(); corruptFileStamps_.clear(); }
 void setPack(paddleModel::Pack pack) { pack_ = std::move(pack); ++verificationGeneration_; verifiedStamps_.clear(); corruptFileStamps_.clear(); }
 void setOrtStatusForTesting(bool available, QString version = {}, QString error = {});
 void setVerifyLockTimeoutForTesting(int timeoutMs) { verifyLockTimeoutMs_ = timeoutMs; }

signals:
 void changed();

private:
 void probeOrt(bool force = false, std::function<void()> onDone = {});
 void finishOrtProbe(bool available, QString version, QString error, bool bundled = false);
 void handleDownloadLine(const QByteArray& line);
 void finishDownload(const QByteArray& lastLine, const Error& fallbackError);
 void enqueueBackgroundVerify(quint64 generation, std::function<void(const paddleModel::Status&)> onDone);
 void pumpBackgroundVerify();
 QJsonObject buildStatus(const paddleModel::Status& modelStatus) const;
 void recordVerification(const paddleModel::Status& modelStatus) const;
 QJsonObject downloadJson() const;

 SettingsService& settings_;
 QString cliProgram_;
 QStringList prefix_;
 QString ocrHelperPath_;
 QString modelDir_;
 paddleModel::Pack pack_;

 QPointer<QProcess> ortProbe_;
 QTimer ortProbeDeadline_;
 QElapsedTimer lastOrtProbe_;
 QList<std::function<void()>> ortProbeWaiters_;
 bool customModelDir_ = false;
 bool bundled_ = false;
 bool ortProbed_ = false;
 bool ortTestingOverride_ = false;
 bool ortAvailable_ = false;
 QString ortVersion_;
 QString ortError_;

 QPointer<QProcess> downloader_;
 QTimer downloadDeadline_;
 QTimer cancelKillTimer_;
 bool cancelling_ = false;
 bool verifyingPostInstall_ = false;
 QList<JsonReply> cancelReplies_;
 QJsonObject download_;
 quint64 verificationGeneration_ = 0;
 int verifyLockTimeoutMs_ = 5000;
 bool verifyInFlight_ = false;
 quint64 queuedVerifyGeneration_ = 0;
 QList<std::function<void(const paddleModel::Status&)>> queuedVerifyWaiters_;
 std::shared_ptr<std::atomic_bool> shutdownCancel_ = std::make_shared<std::atomic_bool>(false);
 mutable QList<paddleModel::FileStamp> verifiedStamps_;
 mutable QHash<QString, paddleModel::FileStamp> corruptFileStamps_;

 std::function<QString()> busy_;
 std::function<void(std::function<void()>, std::function<void()>)> background_;
};

} // namespace putgd
