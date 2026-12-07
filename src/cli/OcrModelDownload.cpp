#include "OcrModelDownload.h"
#include "UpdateCheck.h"
#include "core/CaBundle.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSocketNotifier>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstring>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace putgd {
namespace {

void printLine(const QJsonObject& object) {
 const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
 std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
 std::fflush(stdout);
}

#ifdef Q_OS_LINUX
struct ScopedFd {
 int fd = -1;
 ScopedFd() = default;
 explicit ScopedFd(int raw) : fd(raw) {}
 ~ScopedFd() { reset(); }
 ScopedFd(const ScopedFd&) = delete;
 ScopedFd& operator=(const ScopedFd&) = delete;
 void reset(int raw = -1) {
  if (fd >= 0) ::close(fd);
  fd = raw;
 }
};

int gSignalPipe[2] = {-1, -1};
std::atomic_bool gSignalCancelled{false};

void handleCancelSignal(int) {
 gSignalCancelled.store(true);
 if (gSignalPipe[1] >= 0) {
  const char b = 'c';
  const ssize_t ignored = ::write(gSignalPipe[1], &b, 1);
  (void)ignored;
 }
}

bool writeAll(int fd, const char* data, qsizetype size) {
 qsizetype done = 0;
 while (done < size) {
  const ssize_t n = ::write(fd, data + done, size_t(size - done));
  if (n < 0 && errno == EINTR) continue;
  if (n <= 0) return false;
  done += qsizetype(n);
 }
 return true;
}

bool validFileName(const QString& name) {
 return !name.isEmpty() && name.size() <= 128 && !name.contains(QLatin1Char('/')) &&
        !name.contains(QLatin1Char('\\')) && name != QLatin1String(".") && name != QLatin1String("..") &&
        !name.startsWith(QLatin1Char('.'));
}
#endif

struct Transfer {
 int status = 0;
 QString network;
 bool tooLarge = false;
 bool timedOut = false;
 bool cancelled = false;
 bool writeError = false;
 bool ok = false;
 qint64 bytes = 0;
};

} // namespace

QJsonObject downloadOcrModel(const OcrModelDownloadOptions& options,
                             const std::function<void(const QJsonObject&)>& emitLine,
                             Error& error) {
 error = {};
#ifndef Q_OS_LINUX
 Q_UNUSED(options);
 Q_UNUSED(emitLine);
 error = {QStringLiteral("ocr_model_unsupported"), QStringLiteral("PaddleOCR models are only supported on Linux."), {}};
 return {};
#else
 const QString targetDir = options.modelDirectory.isEmpty() ? paddleModel::defaultDirectory() : options.modelDirectory;
 const auto& pack = options.pack;
 if (pack.files.isEmpty()) {
  error = {QStringLiteral("invalid_request"), QStringLiteral("Model pack has no files to download."), {}};
  return {};
 }
 for (const auto& spec : pack.files) {
  const QUrl url(spec.url);
  const bool schemeOk = url.scheme() == QLatin1String("https") ||
                        (options.allowHttpForTesting && url.scheme() == QLatin1String("http") &&
                         (url.host() == QLatin1String("127.0.0.1") || url.host() == QLatin1String("localhost")));
  if (!validFileName(spec.fileName) || !url.isValid() || !schemeOk || spec.bytes <= 0 || spec.sha256.size() != 64) {
   error = {QStringLiteral("invalid_request"), QStringLiteral("Model pack specification is invalid."), {}};
   return {};
  }
 }

 const qint64 totalBytes = pack.totalBytes();
 QString lastPhase;
 QString lastFile;
 QElapsedTimer sinceLast;
 const auto emitProgress = [&](const QString& phase, const QString& file, qint64 bytes, int fileIndex, bool force = false) {
  if (!emitLine) return;
  if (!force && phase == lastPhase && file == lastFile && sinceLast.isValid() && sinceLast.elapsed() < 150 && bytes < totalBytes) {
   return;
  }
  lastPhase = phase;
  lastFile = file;
  sinceLast.restart();
  emitLine(QJsonObject{
      {QStringLiteral("event"), QStringLiteral("progress")},
      {QStringLiteral("phase"), phase},
      {QStringLiteral("file"), file},
      {QStringLiteral("bytes"), double(bytes)},
      {QStringLiteral("total"), double(totalBytes)},
      {QStringLiteral("fileIndex"), fileIndex},
      {QStringLiteral("fileCount"), int(pack.files.size())},
  });
 };

 const auto isCancelled = [&]() -> bool {
  return (options.cancel && options.cancel->load()) || gSignalCancelled.load();
 };

 if (isCancelled()) {
  error = {QStringLiteral("cancelled"), QStringLiteral("Model download cancelled."), {}};
  return {};
 }

 QString canonicalDir;
 ScopedFd dirFd(paddleModel::ensureSafeDirectory(targetDir, canonicalDir, error));
 if (dirFd.fd < 0) return {};

 paddleModel::cleanStaleStaging(canonicalDir);

 const QByteArray stageName = QByteArray(paddleModel::stagingPrefix) +
                              QUuid::createUuid().toString(QUuid::WithoutBraces).left(12).toLatin1();
 if (::mkdirat(dirFd.fd, stageName.constData(), 0700) != 0) {
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't create temporary staging folder for the PaddleOCR model."), {}};
  return {};
 }
 ScopedFd stageFd(::openat(dirFd.fd, stageName.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
 if (stageFd.fd < 0) {
  ::unlinkat(dirFd.fd, stageName.constData(), AT_REMOVEDIR);
  error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't open temporary staging folder for the PaddleOCR model."), {}};
  return {};
 }

 QStringList stagedParts;
 const auto cleanupStage = [&]() {
  if (stageFd.fd >= 0) {
   for (const auto& part : std::as_const(stagedParts)) {
    ::unlinkat(stageFd.fd, QFile::encodeName(part).constData(), 0);
   }
   stageFd.reset();
  }
  if (dirFd.fd >= 0) {
   ::unlinkat(dirFd.fd, stageName.constData(), AT_REMOVEDIR);
  }
 };

 QNetworkAccessManager network;
 const QDeadlineTimer overallDeadline(options.totalTimeoutMs);
 qint64 completedBytes = 0;

 for (int i = 0; i < pack.files.size(); ++i) {
  if (isCancelled()) {
   cleanupStage();
   error = {QStringLiteral("cancelled"), QStringLiteral("Model download cancelled."), {}};
   return {};
  }
  const auto& spec = pack.files[i];
  const QString partName = spec.fileName + QStringLiteral(".part");
  const QByteArray partEncoded = QFile::encodeName(partName);
  ScopedFd fileFd(::openat(stageFd.fd, partEncoded.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (fileFd.fd < 0) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't create temporary file for %1.").arg(spec.fileName), {}};
   return {};
  }
  stagedParts.append(partName);

  emitProgress(QStringLiteral("downloading"), spec.fileName, completedBytes, i, true);

  QNetworkRequest request(QUrl(spec.url));
  request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("put.gd-ocr-model/1"));
  request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
  request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
  request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
  request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       options.allowHttpForTesting ? QNetworkRequest::NoLessSafeRedirectPolicy
                                                   : QNetworkRequest::NoLessSafeRedirectPolicy);
  request.setMaximumRedirectsAllowed(5);
  request.setTransferTimeout(std::max(1000, options.stallTimeoutMs));

  QCryptographicHash hash(QCryptographicHash::Sha256);
  Transfer transfer;
  QEventLoop loop;
  QNetworkReply* reply = network.get(request);

  QTimer expiry;
  expiry.setSingleShot(true);
  QObject::connect(&expiry, &QTimer::timeout, reply, [&] {
   transfer.timedOut = true;
   reply->abort();
  });
  if (!overallDeadline.isForever()) {
   expiry.start(int(qBound(qint64(1), overallDeadline.remainingTime(), qint64(INT_MAX))));
  }

  QTimer cancelPoll;
  cancelPoll.setInterval(50);
  QObject::connect(&cancelPoll, &QTimer::timeout, reply, [&] {
   if (isCancelled()) {
    transfer.cancelled = true;
    reply->abort();
   }
  });
  cancelPoll.start();

  std::unique_ptr<QSocketNotifier> signalNotifier;
  if (gSignalPipe[0] >= 0) {
   signalNotifier = std::make_unique<QSocketNotifier>(gSignalPipe[0], QSocketNotifier::Read);
   QObject::connect(signalNotifier.get(), &QSocketNotifier::activated, reply, [&] {
    char drainBuf[32];
    const ssize_t ignored = ::read(gSignalPipe[0], drainBuf, sizeof(drainBuf));
    (void)ignored;
    if (isCancelled()) {
     transfer.cancelled = true;
     reply->abort();
    }
   });
  }

  const auto drain = [&] {
   const QByteArray chunk = reply->readAll();
   if (chunk.isEmpty()) return;
   if (isCancelled()) {
    transfer.cancelled = true;
    reply->abort();
    return;
   }
   transfer.bytes += chunk.size();
   if (transfer.bytes > spec.bytes) {
    transfer.tooLarge = true;
    reply->abort();
    return;
   }
   hash.addData(chunk);
   if (!writeAll(fileFd.fd, chunk.constData(), chunk.size())) {
    transfer.writeError = true;
    reply->abort();
    return;
   }
   emitProgress(QStringLiteral("downloading"), spec.fileName, completedBytes + transfer.bytes, i);
  };

  QObject::connect(reply, &QNetworkReply::readyRead, reply, drain);
  QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
  if (!reply->isFinished()) loop.exec();
  cancelPoll.stop();
  expiry.stop();
  if (reply->isOpen() && !transfer.tooLarge && !transfer.cancelled && !transfer.writeError) drain();

  transfer.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (transfer.network.isEmpty() && reply->error() != QNetworkReply::NoError) {
   transfer.network = networkErrorText(*reply);
  }
  transfer.ok = !transfer.tooLarge && !transfer.timedOut && !transfer.cancelled && !transfer.writeError &&
                transfer.network.isEmpty() && transfer.status == 200;
  reply->deleteLater();

  if (transfer.cancelled || isCancelled()) {
   fileFd.reset();
   cleanupStage();
   error = {QStringLiteral("cancelled"), QStringLiteral("Model download cancelled."), {}};
   return {};
  }
  if (transfer.writeError || ::fsync(fileFd.fd) != 0) {
   fileFd.reset();
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't write %1 to disk. Check free disk space and try again.").arg(spec.fileName), {{QStringLiteral("file"), spec.fileName}}};
   return {};
  }
  fileFd.reset();

  if (transfer.tooLarge) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_verification_failed"),
            QStringLiteral("Downloaded %1 exceeded its expected size. Nothing was installed.").arg(spec.fileName),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("too_large")}, {QStringLiteral("expectedBytes"), double(spec.bytes)}}};
   return {};
  }
  if (transfer.timedOut) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_download_failed"),
            QStringLiteral("Downloading %1 timed out. Check your network connection and try again.").arg(spec.fileName),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("timeout")}}};
   return {};
  }
  if (!transfer.ok) {
   cleanupStage();
   const QString detail = !transfer.network.isEmpty() ? transfer.network
                          : transfer.status ? QStringLiteral("HTTP %1").arg(transfer.status)
                                            : QStringLiteral("network error");
   error = {QStringLiteral("ocr_model_download_failed"),
            QStringLiteral("Couldn't download %1: %2.").arg(spec.fileName, detail),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("httpStatus"), transfer.status ? QJsonValue(transfer.status) : QJsonValue()}}};
   return {};
  }
  if (transfer.bytes != spec.bytes) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_verification_failed"),
            QStringLiteral("Downloaded %1 was truncated (%2 of %3 bytes). Nothing was installed.").arg(spec.fileName).arg(transfer.bytes).arg(spec.bytes),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("size_mismatch")}, {QStringLiteral("expectedBytes"), double(spec.bytes)}, {QStringLiteral("actualBytes"), double(transfer.bytes)}}};
   return {};
  }
  const QString actualSha = QString::fromLatin1(hash.result().toHex());
  if (actualSha != spec.sha256) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_verification_failed"),
            QStringLiteral("SHA-256 verification failed for %1. Nothing was installed.").arg(spec.fileName),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("sha256_mismatch")}, {QStringLiteral("expected"), spec.sha256}, {QStringLiteral("actual"), actualSha}}};
   return {};
  }

  completedBytes += spec.bytes;
 }

 if (isCancelled()) {
  cleanupStage();
  error = {QStringLiteral("cancelled"), QStringLiteral("Model download cancelled."), {}};
  return {};
 }

 emitProgress(QStringLiteral("verifying"), {}, completedBytes, int(pack.files.size()), true);

 // Atomic install into canonicalDir via renameat on the same filesystem.
 for (const auto& spec : pack.files) {
  const QByteArray partEncoded = QFile::encodeName(spec.fileName + QStringLiteral(".part"));
  const QByteArray finalEncoded = QFile::encodeName(spec.fileName);
  // Refuse to replace a symlink planted at the final path.
  struct stat lst{};
  if (::fstatat(dirFd.fd, finalEncoded.constData(), &lst, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(lst.st_mode)) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_unsafe"), QStringLiteral("Refused to overwrite a symbolic link at %1.").arg(spec.fileName), {{QStringLiteral("file"), spec.fileName}}};
   return {};
  }
  if (::renameat(stageFd.fd, partEncoded.constData(), dirFd.fd, finalEncoded.constData()) != 0) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), QStringLiteral("Couldn't move verified %1 into place.").arg(spec.fileName), {{QStringLiteral("file"), spec.fileName}}};
   return {};
  }
 }
 (void)::fsync(dirFd.fd);
 stagedParts.clear();
 cleanupStage();

 const auto verified = paddleModel::inspect(canonicalDir, true, pack);
 if (!verified.installed || !verified.verified) {
  error = {QStringLiteral("ocr_model_verification_failed"), QStringLiteral("Installed PaddleOCR model files failed post-install verification."), {}};
  return {};
 }

 emitProgress(QStringLiteral("done"), {}, totalBytes, int(pack.files.size()), true);

 return QJsonObject{
     {QStringLiteral("installed"), true},
     {QStringLiteral("verified"), true},
     {QStringLiteral("pack"), pack.id},
     {QStringLiteral("bytes"), double(verified.bytes)},
     {QStringLiteral("directory"), canonicalDir},
     {QStringLiteral("installedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
 };
#endif
}

bool isOcrModelDownloadMode(int argc, char** argv) {
 return argc >= 2 && std::strcmp(argv[1], "--download-ocr-model") == 0;
}

int runOcrModelDownloadMode(int argc, char** argv) {
 QCoreApplication app(argc, argv);
 QCoreApplication::setOrganizationName(QStringLiteral("putgd"));
 QCoreApplication::setApplicationName(QStringLiteral("putgd-cli"));
 OcrModelDownloadOptions options;
 options.allowHttpForTesting = false;
 const auto arguments = app.arguments();
 for (int i = 2; i < arguments.size(); ++i) {
  if (arguments[i] == QLatin1String("--model-dir")) {
   if (i + 1 >= arguments.size()) {
    printLine({{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("ok"), false}, {QStringLiteral("result"), QJsonObject{}}, {QStringLiteral("error"), Error{QStringLiteral("invalid_request"), QStringLiteral("--model-dir takes a path"), {}}.toJson()}});
    return 2;
   }
   options.modelDirectory = arguments[++i];
  } else {
   printLine({{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("ok"), false}, {QStringLiteral("result"), QJsonObject{}}, {QStringLiteral("error"), Error{QStringLiteral("invalid_request"), QStringLiteral("Unknown option ") + arguments[i].left(40), {}}.toJson()}});
   return 2;
  }
 }
 useHostCaBundle();
#ifdef Q_OS_LINUX
 gSignalCancelled.store(false);
 if (::pipe2(gSignalPipe, O_NONBLOCK | O_CLOEXEC) == 0) {
  struct sigaction sa{};
  sa.sa_handler = handleCancelSignal;
  sigemptyset(&sa.sa_mask);
  ::sigaction(SIGTERM, &sa, nullptr);
  ::sigaction(SIGINT, &sa, nullptr);
 }
#endif
 Error error;
 const QJsonObject result = downloadOcrModel(options, printLine, error);
#ifdef Q_OS_LINUX
 if (gSignalPipe[0] >= 0) { ::close(gSignalPipe[0]); gSignalPipe[0] = -1; }
 if (gSignalPipe[1] >= 0) { ::close(gSignalPipe[1]); gSignalPipe[1] = -1; }
#endif
 printLine({{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("ok"), !error}, {QStringLiteral("result"), error ? QJsonObject{} : result}, {QStringLiteral("error"), error.toJson()}});
 return error ? 1 : 0;
}

} // namespace putgd
