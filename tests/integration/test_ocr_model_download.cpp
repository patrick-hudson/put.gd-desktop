// On-demand PaddleOCR model downloader (putgd-cli) and resident OcrModelService
// contract tests against a loopback mock server (#2364). Zero live network.
#include "app/OcrModelService.h"
#include "cli/OcrModelDownload.h"
#include "core/SettingsService.h"
#include "fixtures/Waits.h"
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace putgd;
using namespace putgd::test;

namespace {

QByteArray payload(int size, quint32 seed) {
 QByteArray out(size, '\0');
 for (auto& ch : out) {
  seed = seed * 1664525u + 1013904223u;
  ch = char(seed >> 24);
 }
 return out;
}

QString sha256Hex(const QByteArray& data) {
 return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

class ModelServer final : public QObject {
 Q_OBJECT
public:
 QHash<QByteArray, QByteArray> files;
 QHash<QByteArray, QByteArray> statusOverride;
 QHash<QByteArray, qint64> declaredLengthOverride;
 QSet<QByteArray> stallAfterPartial;
 QList<QByteArray> requestedPaths;

 ModelServer() {
  QVERIFY(server_.listen(QHostAddress::LocalHost));
  connect(&server_, &QTcpServer::newConnection, this, &ModelServer::accept);
 }

 QString baseUrl() const {
  return QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort());
 }

private:
 void accept() {
  while (auto* socket = server_.nextPendingConnection()) {
   auto buf = std::make_shared<QByteArray>();
   connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buf] {
    *buf += socket->readAll();
    const auto end = buf->indexOf("\r\n\r\n");
    if (end < 0) return;
    const auto line = buf->left(buf->indexOf("\r\n"));
    const auto parts = line.split(' ');
    const auto path = parts.value(1);
    requestedPaths.append(path);

    if (statusOverride.contains(path)) {
     const auto status = statusOverride.value(path);
     socket->write("HTTP/1.1 " + status + "\r\nContent-Length: 5\r\nConnection: close\r\n\r\nerror");
     socket->disconnectFromHost();
     return;
    }

    const auto it = files.constFind(path);
    if (it == files.cend()) {
     socket->write("HTTP/1.1 404 Not Found\r\nContent-Length: 7\r\nConnection: close\r\n\r\nmissing");
     socket->disconnectFromHost();
     return;
    }

    const QByteArray& body = *it;
    const qint64 length = declaredLengthOverride.contains(path) ? declaredLengthOverride.value(path) : body.size();
    if (stallAfterPartial.contains(path)) {
     socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(length) + "\r\nConnection: close\r\n\r\n" + body.left(qMin<qsizetype>(body.size(), 64)));
     socket->flush();
     return;
    }

    socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(length) + "\r\nConnection: close\r\n\r\n" + body);
    socket->disconnectFromHost();
   });
  }
 }

 QTcpServer server_;
};

paddleModel::Pack makePack(const QString& baseUrl,
                           const QByteArray& det,
                           const QByteArray& rec,
                           const QByteArray& dict,
                           const QByteArray& license) {
 paddleModel::Pack pack;
 pack.id = QStringLiteral("pp-ocrv5-mobile-en");
 pack.name = QStringLiteral("PP-OCRv5 Mobile (English)");
 pack.license = QStringLiteral("Apache-2.0");
 pack.languages = {QStringLiteral("eng")};
 const QList<QPair<QString, QByteArray>> items{
  {QStringLiteral("det.onnx"), det},
  {QStringLiteral("rec.onnx"), rec},
  {QStringLiteral("ppocrv5_en_dict.txt"), dict},
  {QStringLiteral("LICENSE"), license},
 };
 for (const auto& [name, data] : items) {
  paddleModel::FileSpec spec;
  spec.fileName = name;
  spec.url = baseUrl + QStringLiteral("/") + name;
  spec.bytes = data.size();
  spec.sha256 = sha256Hex(data);
  pack.files.append(spec);
 }
 return pack;
}

bool hasStagingResidueIn(const QString& dir) {
 const QDir d(dir);
 if (!d.exists()) return false;
 for (const auto& entry : d.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot)) {
  if (entry.startsWith(QLatin1String(paddleModel::stagingPrefix)) || entry.endsWith(QStringLiteral(".part")))
   return true;
 }
 return false;
}

bool hasStagingResidue(const QString& dir) {
 return hasStagingResidueIn(dir) || hasStagingResidueIn(QFileInfo(dir).dir().path());
}

void writeExecutableScript(const QString& path, const QByteArray& body) {
 QFile f(path);
 QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
 QCOMPARE(f.write(body), body.size());
 f.close();
 QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

} // namespace

class OcrModelDownloadTest final : public QObject {
 Q_OBJECT
private slots:

 void productionModeRefusesNonHttpsUrls() {
  ModelServer server;
  const auto det = payload(1024, 1);
  const auto rec = payload(1024, 2);
  const QByteArray dict("a\n");
  const QByteArray lic("Apache-2.0\n");
  QTemporaryDir root;
  OcrModelDownloadOptions opts;
  opts.modelDirectory = root.filePath("models/paddleocr");
  opts.pack = makePack(server.baseUrl(), det, rec, dict, lic);
  opts.allowHttpForTesting = false;

  Error err;
  downloadOcrModel(opts, {}, err);
  QCOMPARE(err.code, QStringLiteral("invalid_request"));
  QVERIFY(server.requestedPaths.isEmpty());
 }

 void tamperedBytesRejectedWithZeroResidue() {
  ModelServer server;
  const auto det = payload(4096, 3);
  const auto rec = payload(4096, 4);
  const QByteArray dict("a\nb\n");
  const QByteArray lic("Apache-2.0\n");
  QByteArray badRec = rec;
  badRec[10] = char(badRec[10] ^ 0xFF);

  server.files["/det.onnx"] = det;
  server.files["/rec.onnx"] = badRec;
  server.files["/ppocrv5_en_dict.txt"] = dict;
  server.files["/LICENSE"] = lic;

  QTemporaryDir root;
  const auto target = root.filePath("models/paddleocr");
  OcrModelDownloadOptions opts;
  opts.modelDirectory = target;
  opts.pack = makePack(server.baseUrl(), det, rec, dict, lic);
  opts.allowHttpForTesting = true;

  Error err;
  downloadOcrModel(opts, {}, err);
  QCOMPARE(err.code, QStringLiteral("ocr_model_verification_failed"));
  QCOMPARE(err.details["reason"].toString(), QStringLiteral("sha256_mismatch"));
  QVERIFY(!QFileInfo::exists(QDir(target).filePath("det.onnx")));
  QVERIFY(!QFileInfo::exists(QDir(target).filePath("rec.onnx")));
  QVERIFY(!hasStagingResidue(target));
 }

 void symlinkedTargetOrLeafFileIsRefused() {
  ModelServer server;
  const auto det = payload(1024, 9);
  const auto rec = payload(1024, 10);
  const QByteArray dict("a\n");
  const QByteArray lic("Apache-2.0\n");
  server.files["/det.onnx"] = det;
  server.files["/rec.onnx"] = rec;
  server.files["/ppocrv5_en_dict.txt"] = dict;
  server.files["/LICENSE"] = lic;

  QTemporaryDir root;
  const auto realDir = root.filePath("real");
  QVERIFY(QDir().mkpath(realDir));
  const auto linkedDir = root.filePath("linked");
  QCOMPARE(::symlink(QFile::encodeName(realDir).constData(), QFile::encodeName(linkedDir).constData()), 0);

  OcrModelDownloadOptions opts;
  opts.modelDirectory = linkedDir;
  opts.pack = makePack(server.baseUrl(), det, rec, dict, lic);
  opts.allowHttpForTesting = true;
  Error err;
  downloadOcrModel(opts, {}, err);
  QCOMPARE(err.code, QStringLiteral("ocr_model_unsafe"));
  QVERIFY(!QFileInfo::exists(QDir(realDir).filePath("det.onnx")));

  // Symlinked leaf file inside an otherwise safe directory is also refused before rename.
  const auto safeDir = root.filePath("safe");
  QVERIFY(QDir().mkpath(safeDir));
  const auto outside = root.filePath("outside.txt");
  {
   QFile f(outside);
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("preserve-me");
  }
  QCOMPARE(::symlink(QFile::encodeName(outside).constData(), QFile::encodeName(QDir(safeDir).filePath("det.onnx")).constData()), 0);
  opts.modelDirectory = safeDir;
  err = {};
  downloadOcrModel(opts, {}, err);
  QCOMPARE(err.code, QStringLiteral("ocr_model_unsafe"));
  {
   QFile f(outside);
   QVERIFY(f.open(QIODevice::ReadOnly));
   QCOMPARE(f.readAll(), QByteArray("preserve-me"));
  }
  QVERIFY(!hasStagingResidue(safeDir));
 }


 // Sol S1/S2/S3/S4/S8 regressions: atomic pack replacement preserves previous install on
 // publication failure, cross-process ModelLock prevents overlapping clobbering, unexpected
 // files are never overwritten, same-size tampering clears verified immediately, and ORT
 // probe uses a cleared environment and re-probes after package install.
 void atomicPublicationLockingOwnershipTamperAndOrtRecheck() {
  ModelServer server;
  const auto detV1 = payload(2048, 31);
  const auto recV1 = payload(2048, 32);
  const auto detV2 = payload(2048, 41);
  const auto recV2 = payload(2048, 42);
  const QByteArray dict("a\nb\n");
  const QByteArray lic("Apache-2.0\n");

  server.files["/det.onnx"] = detV1;
  server.files["/rec.onnx"] = recV1;
  server.files["/ppocrv5_en_dict.txt"] = dict;
  server.files["/LICENSE"] = lic;

  QTemporaryDir root;
  const auto target = root.filePath("models/paddleocr");
  const auto packV1 = makePack(server.baseUrl(), detV1, recV1, dict, lic);
  const auto packV2 = makePack(server.baseUrl(), detV2, recV2, dict, lic);

  // Install v1 cleanly.
  OcrModelDownloadOptions opts;
  opts.modelDirectory = target;
  opts.pack = packV1;
  opts.allowHttpForTesting = true;
  Error err;
  (void)downloadOcrModel(opts, {}, err);
  QVERIFY2(!err, qPrintable(err.code + ": " + err.message));
  QVERIFY(paddleModel::inspect(target, true, packV1).verified);

  // S2: Publication failure while replacing v1 -> v2 preserves v1 100% intact with zero staging residue.
  server.files["/det.onnx"] = detV2;
  server.files["/rec.onnx"] = recV2;
  opts.pack = packV2;
  opts.failPublicationForTesting = true;
  err = {};
  (void)downloadOcrModel(opts, {}, err);
  QCOMPARE(err.code, QStringLiteral("ocr_model_io"));
  QVERIFY(paddleModel::inspect(target, true, packV1).verified);
  QVERIFY(!hasStagingResidue(root.filePath("models")));

  // S2: Unsupported RENAME_EXCHANGE refuses replacement rather than falling back
  // to non-atomic two-step rename, preserving v1 intact with zero staging residue.
  opts.failPublicationForTesting = false;
  opts.failExchangeForTesting = true;
  err = {};
  (void)downloadOcrModel(opts, {}, err);
  QCOMPARE(err.code, QStringLiteral("ocr_model_io"));
  QCOMPARE(err.details["reason"].toString(), QStringLiteral("atomic_exchange_unsupported"));
  QVERIFY(paddleModel::inspect(target, true, packV1).verified);
  QVERIFY(!hasStagingResidue(root.filePath("models")));

  // S4: Marker write/fsync failure after creation cleans up both the marker and
  // the staging directory with zero residue.
  opts.failPublicationForTesting = false;
  opts.failExchangeForTesting = false;
  opts.failSentinelWriteForTesting = true;
  err = {};
  (void)downloadOcrModel(opts, {}, err);
  QCOMPARE(err.code, QStringLiteral("ocr_model_io"));
  QVERIFY(paddleModel::inspect(target, true, packV1).verified);
  QVERIFY(!hasStagingResidue(root.filePath("models")));
  opts.failSentinelWriteForTesting = false;

  // Sol R11 #2: Cancellation arriving after acquiring the reader fence and
  // completing final validation (immediately before RENAME_EXCHANGE) aborts
  // publication cleanly, preserves v1 intact, and leaves zero staging residue.
  {
   auto cancelFlag = std::make_shared<std::atomic_bool>(false);
   OcrModelDownloadOptions cancelOpts = opts;
   cancelOpts.cancel = cancelFlag;
   cancelOpts.beforeExchangeForTesting = [cancelFlag] { cancelFlag->store(true); };
   Error cancelSwapErr;
   (void)downloadOcrModel(cancelOpts, {}, cancelSwapErr);
   QCOMPARE(cancelSwapErr.code, QStringLiteral("cancelled"));
   QVERIFY(paddleModel::inspect(target, true, packV1).verified);
   QVERIFY(!hasStagingResidue(root.filePath("models")));
  }

  // S2: Concurrent OCR reader holding LOCK_SH on `.putgd-rd-<leaf>.lock` and an
  // open dirfd to v1 MUST be able to read both det.onnx and rec.onnx from v1
  // without the downloader unlinking files out from under it.
  {
   const QString lockPath = root.filePath("models/.putgd-rd-paddleocr.lock");
   const int rlock = ::open(QFile::encodeName(lockPath).constData(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
   QVERIFY(rlock >= 0);
   QCOMPARE(::flock(rlock, LOCK_SH), 0);
   const int v1DirFd = ::open(QFile::encodeName(target).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
   QVERIFY(v1DirFd >= 0);

   // While the reader holds LOCK_SH with a short fence timeout, replacement
   // fails cleanly with ocr_model_busy and preserves v1's files intact.
   {
    OcrModelDownloadOptions shortOpts = opts;
    shortOpts.readerFenceTimeoutMs = 60;
    Error fenceErr;
    (void)downloadOcrModel(shortOpts, {}, fenceErr);
    QCOMPARE(fenceErr.code, QStringLiteral("ocr_model_busy"));
    QVERIFY(!hasStagingResidue(root.filePath("models")));
   }

   // Sol R8 #3: Deterministic post-fence revalidation test: wait until
   // `acquireReaderFence` actually hits EWOULDBLOCK contention against `rlock`
   // (strictly after pre-fence validation passed), then drop an unexpected file
   // and release `LOCK_SH`. Post-fence revalidation must refuse the swap and
   // preserve the user file untouched at its original path.
   {
    const QString duringWaitFile = QDir(target).filePath("saved-during-fence-wait.txt");
    bool fenceContended = false;
    OcrModelDownloadOptions postFenceOpts = opts;
    postFenceOpts.onReaderFenceContendedForTesting = [&] {
     fenceContended = true;
     QFile uf(duringWaitFile);
     if (uf.open(QIODevice::WriteOnly)) {
      uf.write("keep-me");
      uf.close();
     }
     ::flock(rlock, LOCK_UN);
    };
    Error postFenceErr;
    (void)downloadOcrModel(postFenceOpts, {}, postFenceErr);
    QVERIFY2(fenceContended, "Expected EWOULDBLOCK contention during reader-fence acquisition");
    QCOMPARE(postFenceErr.code, QStringLiteral("ocr_model_unsafe"));
    QVERIFY(QFileInfo::exists(duringWaitFile));
    QVERIFY(!hasStagingResidue(root.filePath("models")));
    QVERIFY(QFile::remove(duringWaitFile));
    // Re-acquire LOCK_SH for the reader-lifetime swap check below.
    QCOMPARE(::flock(rlock, LOCK_SH), 0);
   }

   // Now verify an in-progress reader releasing LOCK_SH after reading det.onnx
   // and rec.onnx allows replacement to complete cleanly right after release.
   const auto readAt = [](int dfd, const char* name) -> QByteArray {
    const int f = ::openat(dfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (f < 0) return {};
    QFile qf;
    if (!qf.open(f, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) { ::close(f); return {}; }
    return qf.readAll();
   };
   QCOMPARE(readAt(v1DirFd, "det.onnx"), detV1);

   // Release the reader lock from a background thread after 120ms while verifying
   // rec.onnx is STILL readable from v1DirFd immediately prior to release.
   QByteArray recSeen;
   QThread* releaser = QThread::create([&] {
    QThread::msleep(120);
    recSeen = readAt(v1DirFd, "rec.onnx");
    ::close(v1DirFd);
    ::flock(rlock, LOCK_UN);
    ::close(rlock);
   });
   releaser->start();

   Error swapErr;
   (void)downloadOcrModel(opts, {}, swapErr);
   releaser->wait();
   delete releaser;
   QCOMPARE(recSeen, recV1);
   // On filesystems without RENAME_EXCHANGE support, verify v1 stays intact
   // and continue to independent tests below; fail on any other error.
   const bool exchangeSupported = !(swapErr && swapErr.details["reason"].toString() == QLatin1String("atomic_exchange_unsupported"));
   if (exchangeSupported) {
    QVERIFY2(!swapErr, qPrintable(swapErr.code + ": " + swapErr.message));
    QVERIFY(paddleModel::inspect(target, true, packV2).verified);
   } else {
    QVERIFY(paddleModel::inspect(target, true, packV1).verified);
   }
   QVERIFY(!hasStagingResidue(target));

   // Sol R4 #1: paddleModel::inspect() participates in the shared reader fence:
   // while an exclusive reader fence is held, inspect(false) respects the fence
   // cleanly instead of reading unfenced; and concurrent inspect(true) during a
   // real atomic replacement sees either complete verified pack, never corrupt.
   {
    paddleModel::ModelLock fenceLock;
    Error flErr;
    QVERIFY2(fenceLock.acquire(target, false, flErr), qPrintable(flErr.code));
    QVERIFY2(fenceLock.acquireReaderFence(flErr, 500), qPrintable(flErr.code));
    const auto blocked = paddleModel::inspect(target, false, exchangeSupported ? packV2 : packV1);
    QCOMPARE(blocked.state, QStringLiteral("unsafe"));
    QCOMPARE(blocked.error, QStringLiteral("reader_lock_busy"));
    fenceLock.release();
   }
   if (exchangeSupported) {
    // Sol R5 #3 / R8 #3: Deterministic concurrent inspect(true) across atomic
    // reinstallation of the SAME pinned manifest (`packV2` -> `packV2`):
    // guarantee >= 1 inspection completes before reinstall starts AND wait for
    // kernel-observed EWOULDBLOCK contention (`onLockContended`) on the reader
    // fence inside `beforeExchangeForTesting` before executing RENAME_EXCHANGE.
    OcrModelDownloadOptions reinstallOpts = opts;
    reinstallOpts.pack = packV2;
    std::atomic_bool doneSwap{false};
    std::atomic_bool sawBad{false};
    std::atomic_bool inPublication{false};
    std::atomic_bool fenceContended{false};
    std::atomic_int inspectCount{0};
    reinstallOpts.beforeExchangeForTesting = [&] {
     inPublication.store(true);
     QElapsedTimer waitOverlap;
     waitOverlap.start();
     while (!fenceContended.load() && waitOverlap.elapsed() < 2000) {
      QThread::msleep(2);
     }
    };
    QThread* inspector = nullptr;
    const auto joinInspector = qScopeGuard([&] {
     doneSwap.store(true);
     if (inspector) {
      inspector->wait();
      delete inspector;
      inspector = nullptr;
     }
    });
    inspector = QThread::create([&] {
     // Phase 1: complete one verified inspection before reinstall starts, then
     // wait until publication holds the exclusive reader fence.
     const auto first = paddleModel::inspect(target, true, packV2);
     if (!(first.installed && first.verified)) sawBad.store(true);
     inspectCount.fetch_add(1);
     while (!inPublication.load() && !doneSwap.load()) {
      QThread::msleep(2);
     }
     if (inPublication.load()) {
      do {
       const auto st = paddleModel::inspect(
           target, true, packV2, {}, -1, [&] { fenceContended.store(true); });
       if (!(st.installed && st.verified)) sawBad.store(true);
       inspectCount.fetch_add(1);
      } while (!doneSwap.load());
     }
    });
    inspector->start();
    // Guarantee at least one inspection completes before reinstall starts.
    PUTGD_TRY_VERIFY(inspectCount.load() >= 1);
    Error reinstallErr;
    (void)downloadOcrModel(reinstallOpts, {}, reinstallErr);
    doneSwap.store(true);
    inspector->wait();
    delete inspector;
    inspector = nullptr;
    QVERIFY2(!reinstallErr, qPrintable(reinstallErr.code + ": " + reinstallErr.message));
    QVERIFY2(fenceContended.load(), "Expected kernel EWOULDBLOCK contention on reader fence during RENAME_EXCHANGE");
    QVERIFY(inspectCount.load() >= 2);
    QVERIFY2(!sawBad.load(), "Concurrent inspect(true) observed an inconsistent pack during atomic reinstallation");
   }
  }

  // Sol R4 #3: Empty existing model directory reports directoryExists=true,
  // fails atomic replacement when exchange is unsupported, and recovers cleanly
  // after paddleModel::remove() clears it.
  {
   const auto emptyTarget = root.filePath("models/empty-recovery");
   QVERIFY(QDir().mkpath(emptyTarget));
   const auto emptySt = paddleModel::inspect(emptyTarget, false, packV2);
   QCOMPARE(emptySt.state, QStringLiteral("missing"));
   QVERIFY(emptySt.directoryExists);
   OcrModelDownloadOptions emptyOpts = opts;
   emptyOpts.modelDirectory = emptyTarget;
   emptyOpts.failExchangeForTesting = true;
   Error emptyErr;
   (void)downloadOcrModel(emptyOpts, {}, emptyErr);
   QCOMPARE(emptyErr.code, QStringLiteral("ocr_model_io"));
   QCOMPARE(emptyErr.details["reason"].toString(), QStringLiteral("atomic_exchange_unsupported"));
   bool removedEmpty = false;
   Error rmErr;
   QVERIFY2(paddleModel::remove(emptyTarget, rmErr, &removedEmpty, packV2), qPrintable(rmErr.code));
   QVERIFY(removedEmpty);
   QVERIFY(!paddleModel::inspect(emptyTarget, false, packV2).directoryExists);
   emptyOpts.failExchangeForTesting = false;
   emptyErr = {};
   (void)downloadOcrModel(emptyOpts, {}, emptyErr);
   QVERIFY2(!emptyErr, qPrintable(emptyErr.code + ": " + emptyErr.message));
   QVERIFY(paddleModel::inspect(emptyTarget, true, packV2).verified);
  }

  // Independent fixture for lock, ownership, negative-cache, and ORT tests so
  // they run even on filesystems that do not support RENAME_EXCHANGE.
  const auto freshTarget = root.filePath("models/fresh-pack");
  OcrModelDownloadOptions freshOpts = opts;
  freshOpts.modelDirectory = freshTarget;
  freshOpts.pack = packV2;
  {
   Error freshErr;
   (void)downloadOcrModel(freshOpts, {}, freshErr);
   QVERIFY2(!freshErr, qPrintable(freshErr.code + ": " + freshErr.message));
   QVERIFY(paddleModel::inspect(freshTarget, true, packV2).verified);
  }

  // S3: Holding cross-process ModelLock blocks overlapping download with ocr_model_busy
  // and stops cleanStaleStaging from deleting active staging dirs.
  {
   paddleModel::ModelLock activeLock;
   Error lockErr;
   QVERIFY2(activeLock.acquire(freshTarget, true, lockErr), qPrintable(lockErr.code));
   const auto activeStage = root.filePath(QStringLiteral("models/") + QString::fromLatin1(paddleModel::stagingPrefix) + "fresh-pack-0123456789ab");
   QVERIFY(QDir().mkpath(activeStage));
   {
    QFile s(QDir(activeStage).filePath(QString::fromLatin1(paddleModel::ownerSentinel)));
    QVERIFY(s.open(QIODevice::WriteOnly));
    s.write(packV2.id.toUtf8() + '\n');
   }
   {
    QFile f(QDir(activeStage).filePath("det.onnx.part"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("active");
   }
   Error busyErr;
   (void)downloadOcrModel(freshOpts, {}, busyErr);
   QCOMPARE(busyErr.code, QStringLiteral("ocr_model_busy"));
   paddleModel::cleanStaleStaging(freshTarget, packV2);
   QVERIFY(QFileInfo::exists(activeStage));
   activeLock.release();
   // Once lock is released, marked 12-hex stale staging is cleaned cleanly.
   paddleModel::cleanStaleStaging(freshTarget, packV2);
   QVERIFY(!QFileInfo::exists(activeStage));
  }

  // S3: World-writable parent directory is refused before creating lock or staging.
  {
   const auto unsafeParent = root.filePath("world-parent");
   QVERIFY(QDir().mkpath(unsafeParent));
   QCOMPARE(::chmod(QFile::encodeName(unsafeParent).constData(), 0777), 0);
   const auto restorePerms = qScopeGuard([&] { ::chmod(QFile::encodeName(unsafeParent).constData(), 0700); });
   OcrModelDownloadOptions unsafeOpts = opts;
   unsafeOpts.modelDirectory = unsafeParent + "/paddleocr";
   Error unsafeErr;
   (void)downloadOcrModel(unsafeOpts, {}, unsafeErr);
   QCOMPARE(unsafeErr.code, QStringLiteral("ocr_model_unsafe"));
  }

  // S4: Unexpected user file inside target dir causes downloadOcrModel to refuse without overwriting.
  const auto userFile = QDir(freshTarget).filePath("my-notes.txt");
  {
   QFile f(userFile);
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("precious");
  }
  err = {};
  (void)downloadOcrModel(freshOpts, {}, err);
  QCOMPARE(err.code, QStringLiteral("ocr_model_unsafe"));
  QVERIFY(QFileInfo::exists(userFile));
  QVERIFY(QFile::remove(userFile));

  // S1: Same-size tamper on disk immediately clears OcrModelService verified:true even on non-hashing status(false).
  SettingsService settings(root.filePath("config.json"), [](auto, auto) { return Error{}; });
  QVERIFY(settings.save(Settings::defaults(), {}));
  OcrModelService svc(settings, QStringLiteral("/bin/false"), {}, freshTarget);
  svc.setPack(packV2);
  svc.setOrtStatusForTesting(true, QStringLiteral("1.21.0"));
  QVERIFY(svc.status(true)["model"].toObject()["verified"].toBool());
  QVERIFY(svc.status(false)["model"].toObject()["verified"].toBool());
  // Flip one byte at identical file size -> ctime/mtime change invalidates stamp immediately.
  {
   QFile f(QDir(freshTarget).filePath("det.onnx"));
   QVERIFY(f.open(QIODevice::ReadWrite));
   QByteArray data = f.readAll();
   data[0] = char(data[0] ^ 0x42);
   QVERIFY(f.seek(0));
   QCOMPARE(f.write(data), data.size());
   f.close();
  }
  QVERIFY(!svc.status(false)["model"].toObject()["verified"].toBool());
  QCOMPARE(svc.status(true)["model"].toObject()["state"].toString(), QStringLiteral("corrupt"));
  // S6: Subsequent non-verifying status(false) must retain the negative
  // verification result against per-file stamps even if an UNRELATED valid file
  // (LICENSE) is modified or replaced.
  {
   const auto licTmp = QDir(freshTarget).filePath("LICENSE.new");
   {
    QFile lf(licTmp);
    QVERIFY(lf.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(lf.write(lic), lic.size());
   }
   QCOMPARE(::rename(QFile::encodeName(licTmp).constData(), QFile::encodeName(QDir(freshTarget).filePath("LICENSE")).constData()), 0);
   const auto afterCorrupt = svc.status(false);
   QCOMPARE(afterCorrupt["model"].toObject()["state"].toString(), QStringLiteral("corrupt"));
   QVERIFY(!afterCorrupt["model"].toObject()["installed"].toBool());
   QVERIFY(!afterCorrupt["available"].toBool());
   QVERIFY(afterCorrupt["model"].toObject()["invalidFiles"].toArray().contains(QStringLiteral("det.onnx")));
  }
  // Sol R7 #3: an inconclusive reader_lock_busy inspection (both non-verifying
  // and verifying) must preserve established corruption evidence so releasing
  // the fence without repairing the model still reports corrupt/unavailable.
  {
   paddleModel::ModelLock busyLock;
   Error blErr;
   QVERIFY2(busyLock.acquire(freshTarget, false, blErr), qPrintable(blErr.code));
   QVERIFY2(busyLock.acquireReaderFence(blErr, 500), qPrintable(blErr.code));
   const auto busyQuick = svc.status(false);
   QCOMPARE(busyQuick["model"].toObject()["state"].toString(), QStringLiteral("unsafe"));
   QCOMPARE(busyQuick["model"].toObject()["error"].toString(), QStringLiteral("reader_lock_busy"));
   svc.setVerifyLockTimeoutForTesting(60);
   const auto busyVerify = svc.status(true);
   QCOMPARE(busyVerify["model"].toObject()["state"].toString(), QStringLiteral("unsafe"));
   QCOMPARE(busyVerify["model"].toObject()["error"].toString(), QStringLiteral("reader_lock_busy"));
   svc.setVerifyLockTimeoutForTesting(5000);
   busyLock.release();
   const auto stillCorrupt = svc.status(false);
   QCOMPARE(stillCorrupt["model"].toObject()["state"].toString(), QStringLiteral("corrupt"));
   QVERIFY(!stillCorrupt["model"].toObject()["installed"].toBool());
   QVERIFY(!stillCorrupt["available"].toBool());
   QVERIFY(stillCorrupt["model"].toObject()["invalidFiles"].toArray().contains(QStringLiteral("det.onnx")));
  }
  // Repairing the pack (delete + re-download, which also works without RENAME_EXCHANGE)
  // gives new inodes/stamps and clears the negative cache cleanly.
  {
   Error rmErr, repairErr;
   QVERIFY2(paddleModel::remove(freshTarget, rmErr, nullptr, packV2), qPrintable(rmErr.code));
   (void)downloadOcrModel(freshOpts, {}, repairErr);
   QVERIFY2(!repairErr, qPrintable(repairErr.code + ": " + repairErr.message));
  }
  QCOMPARE(svc.status(false)["model"].toObject()["state"].toString(), QStringLiteral("installed"));
  QVERIFY(svc.status(true)["model"].toObject()["verified"].toBool());

  // S8: ORT probe runs in cleared environment (ignoring LD_LIBRARY_PATH) and re-probes
  // after a negative startup probe once ORT becomes available.
  const auto flagFile = root.filePath("ort-ready.flag");
  const auto probeScript = root.filePath("fake-ort-probe.sh");
  writeExecutableScript(probeScript, QByteArray(
   "#!/bin/sh\n"
   "if [ -n \"${LD_LIBRARY_PATH:-}\" ]; then\n"
   "  printf '{\"available\":false,\"error\":\"leaked_ld_library_path\"}\\n'\n"
   "  exit 1\n"
   "fi\n"
   "if [ -f \"") + QFile::encodeName(flagFile) + "\" ]; then\n"
   "  printf '{\"available\":true,\"version\":\"1.26.0\"}\\n'\n"
   "  exit 0\n"
   "fi\n"
   "printf '{\"available\":false,\"error\":\"ort_unavailable\"}\\n'\n"
   "exit 1\n");
  qputenv("LD_LIBRARY_PATH", "/tmp/should-not-leak-to-ort-probe");
  const auto restoreLd = qScopeGuard([] { qunsetenv("LD_LIBRARY_PATH"); });
  // Sol R10 #2: declare callback-captured state before `probeSvc` so destructor
  // shutdown draining pending probe waiters cannot touch destroyed locals.
  QJsonObject rechecked;
  bool recheckDone = false;
  OcrModelService probeSvc(settings, QStringLiteral("/bin/false"), probeScript, target);
  probeSvc.start();
  PUTGD_TRY_VERIFY(!probeSvc.ortAvailable() && probeSvc.status()["ort"].toObject()["probed"].toBool());
  QCOMPARE(probeSvc.status()["ort"].toObject()["error"].toString(), QStringLiteral("ort_unavailable"));
  // Simulate user installing libonnxruntime while putgd stays running, then calling inspectStatus(verify=true).
  {
   QFile f(flagFile);
   QVERIFY(f.open(QIODevice::WriteOnly));
   f.write("installed");
  }
  probeSvc.inspectStatus(true, [&](Error, QJsonObject r) { rechecked = r; recheckDone = true; });
  PUTGD_TRY_VERIFY(recheckDone);
  QVERIFY(rechecked["ort"].toObject()["available"].toBool());
  QCOMPARE(rechecked["ort"].toObject()["version"].toString(), QStringLiteral("1.26.0"));
 }

 void upgradesRetiredV5PackAtomicallyWithoutUnsafeError() {
  QTemporaryDir root;
  const QByteArray det("v6-det-bytes");
  const QByteArray rec("v6-rec-bytes");
  const QByteArray yml("PostProcess:\n  character_dict:\n  - a\n");
  const QByteArray lic("Apache-2.0\n");

  ModelServer server;
  server.files["/det.onnx"] = det;
  server.files["/rec.onnx"] = rec;
  server.files["/ppocrv6_rec.yml"] = yml;
  server.files["/LICENSE"] = lic;

  // Use the real built-in pack id ("ppocrv6-tiny") so retired v5 recognition applies.
  paddleModel::Pack v6Pack;
  v6Pack.id = paddleModel::defaultPack().id;
  v6Pack.name = paddleModel::defaultPack().name;
  v6Pack.license = paddleModel::defaultPack().license;
  v6Pack.languages = paddleModel::defaultPack().languages;
  for (const auto& [name, body] : QList<QPair<QString, QByteArray>>{
           {QStringLiteral("det.onnx"), det},
           {QStringLiteral("rec.onnx"), rec},
           {QStringLiteral("ppocrv6_rec.yml"), yml},
           {QStringLiteral("LICENSE"), lic},
       }) {
   paddleModel::FileSpec spec;
   spec.fileName = name;
   spec.url = server.baseUrl() + QStringLiteral("/") + name;
   spec.bytes = body.size();
   spec.sha256 = QString::fromLatin1(QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex());
   v6Pack.files.append(spec);
  }

  // Seed a pre-existing PP-OCRv5 Mobile EN directory on disk.
  const auto target = root.filePath("models/paddleocr");
  QVERIFY(QDir().mkpath(target));
  for (const auto& [name, body] : QList<QPair<QString, QByteArray>>{
           {QStringLiteral("det.onnx"), QByteArray("legacy-v5-det")},
           {QStringLiteral("rec.onnx"), QByteArray("legacy-v5-rec")},
           {QStringLiteral("ppocrv5_en_dict.txt"), QByteArray("a\nb\n")},
           {QStringLiteral("LICENSE"), lic},
           {QString::fromLatin1(paddleModel::ownerSentinel), QByteArray("ppocrv5-mobile-en\n")},
       }) {
   QFile f(QDir(target).filePath(name));
   QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
   QCOMPARE(f.write(body), body.size());
  }

  const auto before = paddleModel::inspect(target, false, v6Pack);
  QCOMPARE(before.state, QStringLiteral("corrupt"));
  QCOMPARE(before.error, QStringLiteral("outdated_pack"));

  OcrModelDownloadOptions opts;
  opts.modelDirectory = target;
  opts.pack = v6Pack;
  opts.allowHttpForTesting = true;
  Error err;
  QJsonObject res = downloadOcrModel(opts, {}, err);
  if (err && err.code == QLatin1String("ocr_model_io") && err.details["reason"] == QLatin1String("atomic_exchange_unsupported")) {
   // On filesystems without renameat2(RENAME_EXCHANGE), verify v5 files stayed
   // intact, delete cleanly via paddleModel::remove, then re-download v6.
   QVERIFY(QFileInfo::exists(QDir(target).filePath("ppocrv5_en_dict.txt")));
   Error rmErr;
   QVERIFY2(paddleModel::remove(target, rmErr, nullptr, v6Pack), qPrintable(rmErr.code + ": " + rmErr.message));
   err = {};
   res = downloadOcrModel(opts, {}, err);
  }
  QVERIFY2(!err, qPrintable(err.code + ": " + err.message));
  QVERIFY(res["installed"].toBool());
  QVERIFY(res["verified"].toBool());
  QCOMPARE(res["pack"].toString(), v6Pack.id);
  QVERIFY(!QFileInfo::exists(QDir(target).filePath("ppocrv5_en_dict.txt")));
  QVERIFY(QFileInfo::exists(QDir(target).filePath("ppocrv6_rec.yml")));
  const auto after = paddleModel::inspect(target, true, v6Pack);
  QCOMPARE(after.state, QStringLiteral("installed"));
  QVERIFY(after.installed && after.verified);

  // Sol Round 1 #1: Downloading over a folder containing ppocrv5_en_dict.txt
  // WITHOUT a retired v5 owner sentinel (missing, foreign, or current v6) MUST
  // fail closed with ocr_model_unsafe and preserve the file untouched.
  for (const auto& [caseName, sentinelBody] : QList<QPair<QString, QByteArray>>{
           {QStringLiteral("missing-sentinel"), QByteArray()},
           {QStringLiteral("foreign-sentinel"), QByteArray("foreign-pack\n")},
           {QStringLiteral("current-v6-sentinel"), QByteArray("ppocrv6-tiny\n")},
       }) {
   const auto badTarget = root.filePath(QStringLiteral("models/bad-") + caseName);
   QVERIFY(QDir().mkpath(badTarget));
   const auto keepPath = QDir(badTarget).filePath("ppocrv5_en_dict.txt");
   {
    QFile f(keepPath);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("precious-user-file\n");
   }
   if (!sentinelBody.isEmpty()) {
    QFile sf(QDir(badTarget).filePath(QString::fromLatin1(paddleModel::ownerSentinel)));
    QVERIFY(sf.open(QIODevice::WriteOnly | QIODevice::Truncate));
    sf.write(sentinelBody);
   }
   OcrModelDownloadOptions badOpts = opts;
   badOpts.modelDirectory = badTarget;
   Error badErr;
   (void)downloadOcrModel(badOpts, {}, badErr);
   QCOMPARE(badErr.code, QStringLiteral("ocr_model_unsafe"));
   QVERIFY2(QFileInfo::exists(keepPath), qPrintable(caseName));
  }
 }
};

QTEST_GUILESS_MAIN(OcrModelDownloadTest)
#include "test_ocr_model_download.moc"
