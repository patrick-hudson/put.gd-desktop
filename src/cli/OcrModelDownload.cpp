#include "OcrModelDownload.h"
#include "putgd/strings/cli.h"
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
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1 << 1)
#endif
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
 error = {QStringLiteral("ocr_model_unsupported"), putgd::strings::cli::ocr_model_download::paddleocr_models_are_only_supported(), {}};
 return {};
#else
 const QString targetDir = options.modelDirectory.isEmpty() ? paddleModel::defaultDirectory() : options.modelDirectory;
 const auto& pack = options.pack;
 if (pack.files.isEmpty()) {
  error = {QStringLiteral("invalid_request"), putgd::strings::cli::ocr_model_download::model_pack_has_no_files(), {}};
  return {};
 }
 for (const auto& spec : pack.files) {
  const QUrl url(spec.url);
  const bool schemeOk = url.scheme() == QLatin1String("https") ||
                        (options.allowHttpForTesting && url.scheme() == QLatin1String("http") &&
                         (url.host() == QLatin1String("127.0.0.1") || url.host() == QLatin1String("localhost")));
  if (!validFileName(spec.fileName) || !url.isValid() || !schemeOk || spec.bytes <= 0 || spec.sha256.size() != 64) {
   error = {QStringLiteral("invalid_request"), putgd::strings::cli::ocr_model_download::model_pack_specification_is_invalid(), {}};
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
  sinceLast.start();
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
  error = {QStringLiteral("cancelled"), putgd::strings::cli::ocr_model_download::model_download_cancelled(), {}};
  return {};
 }

 // Cross-process exclusive lock on `<parent>/.putgd-mut-<leaf>.lock` (Sol S3).
 paddleModel::ModelLock lock;
 if (!lock.acquire(targetDir, true, error)) return {};
 const int parentFd = lock.parentFd();
 const QByteArray leafEncoded = QFile::encodeName(lock.leafName());
 const QString canonicalDir = lock.canonicalParent() + QLatin1Char('/') + lock.leafName();

 // Clean only abandoned, sentinel-authenticated staging directories while
 // holding the exclusive lock (BEFORE validating target contents so a marked
 // legacy stage inside the target folder does not cause a spurious unsafe error).
 paddleModel::cleanStaleStagingLocked(lock, pack);

 // Reject unsafe pre-existing leaf before doing network work (symlink,
 // non-directory, bad ownership, or unexpected user files — Sol S4).
 {
  struct stat lst{};
  if (::fstatat(parentFd, leafEncoded.constData(), &lst, AT_SYMLINK_NOFOLLOW) == 0) {
   if (S_ISLNK(lst.st_mode) || !S_ISDIR(lst.st_mode) || !paddleModel::isOwnedAndPrivate(lst.st_uid, lst.st_gid, lst.st_mode)) {
    error = {QStringLiteral("ocr_model_unsafe"), putgd::strings::cli::ocr_model_download::the_paddleocr_model_folder_failed(), {}};
    return {};
   }
   ScopedFd existingFd(::openat(parentFd, leafEncoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
   QString unexpected;
   if (existingFd.fd < 0 || !paddleModel::directoryHasOnlyPackFiles(existingFd.fd, pack, &unexpected)) {
    error = {QStringLiteral("ocr_model_unsafe"),
             unexpected.isEmpty() ? putgd::strings::cli::ocr_model_download::the_paddleocr_model_folder_failed_2()
                                  : putgd::strings::cli::ocr_model_download::refused_to_overwrite_unexpected_file(unexpected),
             unexpected.isEmpty() ? QJsonObject{} : QJsonObject{{QStringLiteral("entry"), unexpected}}};
    return {};
   }
  } else if (errno != ENOENT) {
   error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_inspect_the_paddleocr_model(), {}};
   return {};
  }
 }

 const QByteArray stageName = QByteArray(paddleModel::stagingPrefix) +
                              leafEncoded + '-' +
                              QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-')).left(12).toLower().toLatin1();
 if (::mkdirat(parentFd, stageName.constData(), 0700) != 0) {
  error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_create_temporary_staging_folder(), {}};
  return {};
 }
 ScopedFd stageFd(::openat(parentFd, stageName.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
 if (stageFd.fd < 0) {
  ::unlinkat(parentFd, stageName.constData(), AT_REMOVEDIR);
  error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_open_temporary_staging_folder(), {}};
  return {};
 }

 QStringList stagedFiles;
 const auto cleanupStage = [&]() {
  if (stageFd.fd >= 0) {
   for (const auto& name : std::as_const(stagedFiles)) {
    ::unlinkat(stageFd.fd, QFile::encodeName(name).constData(), 0);
   }
   stageFd.reset();
  }
  ::unlinkat(parentFd, stageName.constData(), AT_REMOVEDIR);
 };

 // Sol S4: write and fsync the pack ownership sentinel at the start of the
 // transaction so even an interrupted download leaves an authenticated staging
 // directory that startup cleanup can safely identify and remove. Register it
 // in `stagedFiles` immediately upon creation so write/fsync errors clean up cleanly.
 {
  const QString sentinelName = QString::fromLatin1(paddleModel::ownerSentinel);
  const QByteArray sentinelEncoded = QFile::encodeName(sentinelName);
  ScopedFd sfd(::openat(stageFd.fd, sentinelEncoded.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (sfd.fd < 0) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_create_pack_ownership_marker(), {}};
   return {};
  }
  stagedFiles.append(sentinelName);
  const QByteArray marker = pack.id.toUtf8() + '\n';
  if (options.failSentinelWriteForTesting || !writeAll(sfd.fd, marker.constData(), marker.size()) || ::fsync(sfd.fd) != 0) {
   sfd.reset();
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_write_pack_ownership_marker(), {}};
   return {};
  }
 }

 QNetworkAccessManager network;
 const QDeadlineTimer overallDeadline(options.totalTimeoutMs);
 qint64 completedBytes = 0;

 for (int i = 0; i < pack.files.size(); ++i) {
  if (isCancelled()) {
   cleanupStage();
   error = {QStringLiteral("cancelled"), putgd::strings::cli::ocr_model_download::model_download_cancelled(), {}};
   return {};
  }
  const auto& spec = pack.files[i];
  const QString partName = spec.fileName + QStringLiteral(".part");
  const QByteArray partEncoded = QFile::encodeName(partName);
  ScopedFd fileFd(::openat(stageFd.fd, partEncoded.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
  if (fileFd.fd < 0) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_create_temporary_file_file(spec.fileName), {}};
   return {};
  }
  stagedFiles.append(partName);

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
   emitProgress(QStringLiteral("downloading"), spec.fileName, completedBytes + transfer.bytes, i, transfer.bytes == chunk.size());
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
   error = {QStringLiteral("cancelled"), putgd::strings::cli::ocr_model_download::model_download_cancelled(), {}};
   return {};
  }
  if (transfer.writeError || ::fsync(fileFd.fd) != 0) {
   fileFd.reset();
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_write_file_name_to(spec.fileName), {{QStringLiteral("file"), spec.fileName}}};
   return {};
  }
  fileFd.reset();

  if (transfer.tooLarge) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_verification_failed"),
            putgd::strings::cli::ocr_model_download::downloaded_file_name_exceeded_its(spec.fileName),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("too_large")}, {QStringLiteral("expectedBytes"), double(spec.bytes)}}};
   return {};
  }
  if (transfer.timedOut) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_download_failed"),
            putgd::strings::cli::ocr_model_download::downloading_file_name_timed_out(spec.fileName),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("timeout")}}};
   return {};
  }
  if (!transfer.ok) {
   cleanupStage();
   const QString message = !transfer.network.isEmpty() ? putgd::strings::cli::ocr_model_download::download_failed(spec.fileName, transfer.network)
                           : transfer.status ? putgd::strings::cli::ocr_model_download::download_failed_http(spec.fileName, transfer.status)
                                             : putgd::strings::cli::ocr_model_download::download_failed_network(spec.fileName);
   error = {QStringLiteral("ocr_model_download_failed"),
            message,
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("httpStatus"), transfer.status ? QJsonValue(transfer.status) : QJsonValue()}}};
   return {};
  }
  if (transfer.bytes != spec.bytes) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_verification_failed"),
            putgd::strings::cli::ocr_model_download::downloaded_file_name_was_truncated(spec.fileName, transfer.bytes, spec.bytes),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("size_mismatch")}, {QStringLiteral("expectedBytes"), double(spec.bytes)}, {QStringLiteral("actualBytes"), double(transfer.bytes)}}};
   return {};
  }
  const QString actualSha = QString::fromLatin1(hash.result().toHex());
  if (actualSha != spec.sha256) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_verification_failed"),
            putgd::strings::cli::ocr_model_download::sha_256_verification_failed_file(spec.fileName),
            {{QStringLiteral("file"), spec.fileName}, {QStringLiteral("reason"), QStringLiteral("sha256_mismatch")}, {QStringLiteral("expected"), spec.sha256}, {QStringLiteral("actual"), actualSha}}};
   return {};
  }

  // Promote verified file to its final name inside the private staging directory.
  const QByteArray finalEncoded = QFile::encodeName(spec.fileName);
  if (::renameat(stageFd.fd, partEncoded.constData(), stageFd.fd, finalEncoded.constData()) != 0) {
   cleanupStage();
   error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_finalize_verified_file_name(spec.fileName), {{QStringLiteral("file"), spec.fileName}}};
   return {};
  }
  stagedFiles.removeAll(partName);
  stagedFiles.append(spec.fileName);

  completedBytes += spec.bytes;
 }

 if (isCancelled()) {
  cleanupStage();
  error = {QStringLiteral("cancelled"), putgd::strings::cli::ocr_model_download::model_download_cancelled(), {}};
  return {};
 }

 emitProgress(QStringLiteral("verifying"), {}, completedBytes, int(pack.files.size()), true);

 (void)::fsync(stageFd.fd);
 stageFd.reset();

 if (options.failPublicationForTesting) {
  paddleModel::cleanStaleStagingLocked(lock, pack);
  error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::simulated_publication_failure(), {}};
  return {};
 }

 // Check cancellation immediately before atomic commit (after emitting
 // verifying progress) so cancellation before commit leaves the pack unpublished.
 if (isCancelled()) {
  paddleModel::cleanStaleStagingLocked(lock, pack);
  error = {QStringLiteral("cancelled"), putgd::strings::cli::ocr_model_download::model_download_cancelled(), {}};
  return {};
 }

 // Single atomic pack-level publication (Sol S2): publish the entire verified
 // staging directory as one transaction, preserving any existing installation
 // intact on failure.
 struct stat existingStat{};
 const bool targetExists = (::fstatat(parentFd, leafEncoded.constData(), &existingStat, AT_SYMLINK_NOFOLLOW) == 0);
 if (!targetExists && errno != ENOENT) {
  paddleModel::cleanStaleStagingLocked(lock, pack);
  error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_inspect_the_paddleocr_model_2(), {}};
  return {};
 }

 if (!targetExists) {
  if (::renameat(parentFd, stageName.constData(), parentFd, leafEncoded.constData()) != 0) {
   paddleModel::cleanStaleStagingLocked(lock, pack);
   error = {QStringLiteral("ocr_model_io"), putgd::strings::cli::ocr_model_download::couldnt_publish_the_verified_paddleocr(), {}};
   return {};
  }
 } else {
  const auto validateExistingTarget = [&]() -> bool {
   struct stat curStat{};
   if (::fstatat(parentFd, leafEncoded.constData(), &curStat, AT_SYMLINK_NOFOLLOW) != 0 ||
       S_ISLNK(curStat.st_mode) || !S_ISDIR(curStat.st_mode) ||
       !paddleModel::isOwnedAndPrivate(curStat.st_uid, curStat.st_gid, curStat.st_mode)) {
    error = {QStringLiteral("ocr_model_unsafe"), putgd::strings::cli::ocr_model_download::refused_to_replace_an_unsafe(), {}};
    return false;
   }
   ScopedFd existingFd(::openat(parentFd, leafEncoded.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
   QString unexpected;
   if (existingFd.fd < 0 || !paddleModel::directoryHasOnlyPackFiles(existingFd.fd, pack, &unexpected)) {
    error = {QStringLiteral("ocr_model_unsafe"),
             unexpected.isEmpty() ? putgd::strings::cli::ocr_model_download::the_paddleocr_model_folder_failed_2()
                                  : putgd::strings::cli::ocr_model_download::refused_to_overwrite_unexpected_file(unexpected),
             unexpected.isEmpty() ? QJsonObject{} : QJsonObject{{QStringLiteral("entry"), unexpected}}};
    return false;
   }
   return true;
  };
  if (!validateExistingTarget()) {
   paddleModel::cleanStaleStagingLocked(lock, pack);
   return {};
  }
  // Sol S2: wait for any in-progress OCR reader holding `LOCK_SH` on the
  // existing model directory to finish loading before atomically swapping and
  // unlinking the previous pack.
  if (!lock.acquireReaderFence(error, options.readerFenceTimeoutMs, isCancelled, options.onReaderFenceContendedForTesting)) {
   paddleModel::cleanStaleStagingLocked(lock, pack);
   return {};
  }
  // Revalidate immediately after acquiring the reader fence and before
  // RENAME_EXCHANGE so any unexpected entry saved into the model folder during
  // the fence wait is never displaced into staging.
  if (!validateExistingTarget()) {
   lock.releaseReaderFence();
   paddleModel::cleanStaleStagingLocked(lock, pack);
   return {};
  }
  if (options.beforeExchangeForTesting) options.beforeExchangeForTesting();
  // Sol R11 #2: recheck cancellation immediately before atomic exchange after
  // reader-fence acquisition and final target validation so cancellation that
  // arrives during final validation never publishes the staged pack.
  if (isCancelled()) {
   lock.releaseReaderFence();
   paddleModel::cleanStaleStagingLocked(lock, pack);
   error = {QStringLiteral("cancelled"), putgd::strings::cli::ocr_model_download::model_download_cancelled(), {}};
   return {};
  }
  // Atomic kernel directory swap (Sol S2): readers observe either the old
  // complete pack or the new complete pack. Refuse replacement rather than
  // falling back to two non-atomic renames if RENAME_EXCHANGE is unavailable.
#ifdef SYS_renameat2
  if (options.failExchangeForTesting ||
      ::syscall(SYS_renameat2, parentFd, stageName.constData(), parentFd, leafEncoded.constData(), RENAME_EXCHANGE) != 0) {
   const bool unsupported = options.failExchangeForTesting || errno == ENOSYS || errno == EINVAL || errno == EOPNOTSUPP;
   lock.releaseReaderFence();
   paddleModel::cleanStaleStagingLocked(lock, pack);
   error = {QStringLiteral("ocr_model_io"),
            unsupported ? putgd::strings::cli::ocr_model_download::atomic_pack_replacement_isnt_supported()
                        : putgd::strings::cli::ocr_model_download::couldnt_atomically_replace_the_paddleocr(),
            {{QStringLiteral("reason"), unsupported ? QStringLiteral("atomic_exchange_unsupported") : QStringLiteral("atomic_exchange_failed")}}};
   return {};
  }
#else
  lock.releaseReaderFence();
  paddleModel::cleanStaleStagingLocked(lock, pack);
  error = {QStringLiteral("ocr_model_io"),
           putgd::strings::cli::ocr_model_download::atomic_pack_replacement_isnt_supported_2(),
           {{QStringLiteral("reason"), QStringLiteral("atomic_exchange_unsupported")}}};
  return {};
#endif
  // Remove the old pack directory now sitting under `stageName` while still
  // holding the exclusive reader fence so no reader can observe unlinked files.
  paddleModel::removeSwappedPackDirLocked(lock, QFile::decodeName(stageName), pack);
  lock.releaseReaderFence();
 }
 (void)::fsync(parentFd);
 paddleModel::cleanStaleStagingLocked(lock, pack);

 const auto verified = paddleModel::inspect(canonicalDir, true, pack);
 if (!verified.installed || !verified.verified) {
  error = {QStringLiteral("ocr_model_verification_failed"), putgd::strings::cli::ocr_model_download::installed_paddleocr_model_files_failed(), {}};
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
    printLine({{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("ok"), false}, {QStringLiteral("result"), QJsonObject{}}, {QStringLiteral("error"), Error{QStringLiteral("invalid_request"), putgd::strings::cli::ocr_model_download::model_dir_takes_a_path(), {}}.toJson()}});
    return 2;
   }
   options.modelDirectory = arguments[++i];
  } else {
   printLine({{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("ok"), false}, {QStringLiteral("result"), QJsonObject{}}, {QStringLiteral("error"), Error{QStringLiteral("invalid_request"), putgd::strings::cli::ocr_model_download::unknown_option(arguments[i].left(40)), {}}.toJson()}});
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
