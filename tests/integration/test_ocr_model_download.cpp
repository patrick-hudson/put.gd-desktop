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
 void validAtomicDownloadEmitsProgressAndVerifiesHashes() {
  ModelServer server;
  const auto det = payload(8192, 11);
  const auto rec = payload(12288, 22);
  const QByteArray dict("a\nb\nc\n");
  const QByteArray lic("Apache-2.0\n");
  server.files["/det.onnx"] = det;
  server.files["/rec.onnx"] = rec;
  server.files["/ppocrv5_en_dict.txt"] = dict;
  server.files["/LICENSE"] = lic;

  QTemporaryDir root;
  const auto target = root.filePath("models/paddleocr");
  OcrModelDownloadOptions opts;
  opts.modelDirectory = target;
  opts.pack = makePack(server.baseUrl(), det, rec, dict, lic);
  opts.allowHttpForTesting = true;

  QList<QJsonObject> events;
  Error err;
  const auto result = downloadOcrModel(opts, [&](const QJsonObject& ev) { events.append(ev); }, err);
  QVERIFY2(!err, qPrintable(err.code + ": " + err.message));
  QVERIFY(result["installed"].toBool());
  QVERIFY(result["verified"].toBool());
  QCOMPARE(result["bytes"].toInteger(), opts.pack.totalBytes());
  QVERIFY(!events.isEmpty());
  QCOMPARE(events.first()["event"].toString(), QStringLiteral("progress"));

  const auto inspected = paddleModel::inspect(target, true, opts.pack);
  QCOMPARE(inspected.state, QStringLiteral("installed"));
  QVERIFY(inspected.installed);
  QVERIFY(inspected.verified);
  QVERIFY(!hasStagingResidue(target));
 }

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

 void truncatedAndOversizedTransfersRejectedWithZeroResidue() {
  ModelServer server;
  const auto det = payload(4096, 5);
  const auto rec = payload(4096, 6);
  const QByteArray dict("a\nb\n");
  const QByteArray lic("Apache-2.0\n");
  const auto pack = makePack(server.baseUrl(), det, rec, dict, lic);

  // Truncated.
  {
   server.files["/det.onnx"] = det.left(1000);
   server.files["/rec.onnx"] = rec;
   server.files["/ppocrv5_en_dict.txt"] = dict;
   server.files["/LICENSE"] = lic;

   QTemporaryDir root;
   const auto target = root.filePath("models/truncated");
   OcrModelDownloadOptions opts;
   opts.modelDirectory = target;
   opts.pack = pack;
   opts.allowHttpForTesting = true;
   Error err;
   downloadOcrModel(opts, {}, err);
   QCOMPARE(err.code, QStringLiteral("ocr_model_verification_failed"));
   QCOMPARE(err.details["reason"].toString(), QStringLiteral("size_mismatch"));
   QVERIFY(!QFileInfo::exists(QDir(target).filePath("det.onnx")));
   QVERIFY(!hasStagingResidue(target));
  }

  // Oversized.
  {
   server.files["/det.onnx"] = det + QByteArray(512, 'X');
   QTemporaryDir root;
   const auto target = root.filePath("models/oversized");
   OcrModelDownloadOptions opts;
   opts.modelDirectory = target;
   opts.pack = pack;
   opts.allowHttpForTesting = true;
   Error err;
   downloadOcrModel(opts, {}, err);
   QCOMPARE(err.code, QStringLiteral("ocr_model_verification_failed"));
   QCOMPARE(err.details["reason"].toString(), QStringLiteral("too_large"));
   QVERIFY(!QFileInfo::exists(QDir(target).filePath("det.onnx")));
   QVERIFY(!hasStagingResidue(target));
  }

  // HTTP 500 error.
  {
   server.files["/det.onnx"] = det;
   server.statusOverride["/rec.onnx"] = "500 Internal Server Error";
   QTemporaryDir root;
   const auto target = root.filePath("models/http500");
   OcrModelDownloadOptions opts;
   opts.modelDirectory = target;
   opts.pack = pack;
   opts.allowHttpForTesting = true;
   Error err;
   downloadOcrModel(opts, {}, err);
   QCOMPARE(err.code, QStringLiteral("ocr_model_download_failed"));
   QVERIFY(!QFileInfo::exists(QDir(target).filePath("det.onnx")));
   QVERIFY(!hasStagingResidue(target));
  }
 }

 void cancelMidDownloadAbortsCleanlyWithZeroResidue() {
  ModelServer server;
  const auto det = payload(4096, 7);
  const auto rec = payload(4096, 8);
  const QByteArray dict("a\nb\n");
  const QByteArray lic("Apache-2.0\n");
  server.files["/det.onnx"] = det;
  server.files["/rec.onnx"] = rec;
  server.files["/ppocrv5_en_dict.txt"] = dict;
  server.files["/LICENSE"] = lic;
  server.stallAfterPartial.insert("/rec.onnx");

  QTemporaryDir root;
  const auto target = root.filePath("models/cancel");
  OcrModelDownloadOptions opts;
  opts.modelDirectory = target;
  opts.pack = makePack(server.baseUrl(), det, rec, dict, lic);
  opts.allowHttpForTesting = true;
  opts.cancel = std::make_shared<std::atomic_bool>(false);

  bool triggeredOnRec = false;
  Error err;
  downloadOcrModel(opts, [&](const QJsonObject& ev) {
   if (ev["file"].toString() == QLatin1String("rec.onnx") && ev["bytes"].toDouble() > det.size()) {
    triggeredOnRec = true;
    opts.cancel->store(true);
   }
  }, err);
  QVERIFY(triggeredOnRec);
  QCOMPARE(err.code, QStringLiteral("cancelled"));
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

 void residentServiceDownloadsCancelsVerifiesAndDeletesOnDemandOnly() {
  QTemporaryDir root;
  SettingsService settings(root.filePath("config.json"), [](auto, auto) { return Error{}; });
  QVERIFY(settings.save(Settings::defaults(), {}));

  const auto det = payload(512, 13);
  const auto rec = payload(512, 14);
  const QByteArray dict("a\n");
  const QByteArray lic("Apache-2.0\n");
  const auto pack = makePack(QStringLiteral("https://example.test"), det, rec, dict, lic);
  const auto modelDir = root.filePath("models/paddleocr");

  // Fake downloader script that writes the synthetic pack into the --model-dir argument.
  const auto okScript = root.filePath("fake-dl-ok.sh");
  writeExecutableScript(okScript, QByteArray(
   "#!/bin/sh\n"
   "set -eu\n"
   "DIR=''\n"
   "while [ $# -gt 0 ]; do\n"
   "  if [ \"$1\" = '--model-dir' ]; then DIR=\"$2\"; shift 2; else shift; fi\n"
   "done\n"
   "mkdir -p \"$DIR\"\n"
   "printf '{\"event\":\"progress\",\"phase\":\"downloading\",\"file\":\"det.onnx\",\"fileIndex\":0,\"fileCount\":4,\"bytes\":512,\"total\":1038}\\n'\n"
   "cp \"") + QFile::encodeName(root.filePath("src/det.onnx")) + "\" \"$DIR/det.onnx\"\n"
   "cp \"" + QFile::encodeName(root.filePath("src/rec.onnx")) + "\" \"$DIR/rec.onnx\"\n"
   "cp \"" + QFile::encodeName(root.filePath("src/ppocrv5_en_dict.txt")) + "\" \"$DIR/ppocrv5_en_dict.txt\"\n"
   "cp \"" + QFile::encodeName(root.filePath("src/LICENSE")) + "\" \"$DIR/LICENSE\"\n"
   "printf '{\"schemaVersion\":1,\"ok\":true,\"result\":{\"installed\":true,\"verified\":true,\"bytes\":1038},\"error\":{\"code\":\"\",\"message\":\"\",\"details\":{}}}\\n'\n");

  QVERIFY(QDir().mkpath(root.filePath("src")));
  for (const auto& [name, data] : QList<QPair<QString, QByteArray>>{
        {"det.onnx", det}, {"rec.onnx", rec}, {"ppocrv5_en_dict.txt", dict}, {"LICENSE", lic}}) {
   QFile f(root.filePath("src/" + name));
   QVERIFY(f.open(QIODevice::WriteOnly));
   QCOMPARE(f.write(data), data.size());
  }

  // Declare all callback-captured state for `service` BEFORE `service` and its
  // RAII teardown guard (`joinBg`) so any early assertion failure shuts down
  // `service` and joins background threads while captured locals remain alive
  // (Sol R10 #1).
  Error dlErr;
  QJsonObject dlRes;
  bool dlDone = false;
  QJsonObject boundedRes;
  bool boundedDone = false;
  Error delErr;
  QJsonObject delRes;
  bool delDone = false;
  Error dupErr;
  bool dupDone = false;
  Error cancelErr;
  QJsonObject cancelRes;
  bool cancelDone = false;
  QList<QThread*> bgThreads;
  std::atomic_int bgJobsRun{0};
  OcrModelService service(settings, okScript, {}, modelDir);
  service.setPack(pack);
  service.setOrtStatusForTesting(true, QStringLiteral("1.21.0"));
  // Sol R6 #1: exercise the real asynchronous background executor (separate
  // worker threads joined on teardown, matching OperationService::background).
  service.setBackground([&](std::function<void()> work, std::function<void()> done) {
   QThread* t = QThread::create([&, work = std::move(work), done = std::move(done)] {
    bgJobsRun.fetch_add(1);
    work();
    QMetaObject::invokeMethod(&service, [done = std::move(done)] { done(); }, Qt::QueuedConnection);
   });
   bgThreads.append(t);
   t->start();
  });
  const auto joinBg = qScopeGuard([&] {
   service.shutdown();
   for (QThread* t : bgThreads) {
    t->wait();
    delete t;
   }
   bgThreads.clear();
  });
  service.start();

  // Never auto-downloads on start().
  QVERIFY(!service.downloading());
  QCOMPARE(service.status()["model"].toObject()["state"].toString(), QStringLiteral("missing"));

  // Explicit download succeeds and runs post-install verification on the async executor.
  service.download([&](Error e, QJsonObject r) { dlErr = e; dlRes = r; dlDone = true; });
  PUTGD_TRY_VERIFY(dlDone);
  QVERIFY2(!dlErr, qPrintable(dlErr.code + ": " + dlErr.message));
  QCOMPARE(dlRes["download"].toObject()["state"].toString(), QStringLiteral("running"));
  PUTGD_TRY_VERIFY(!service.downloading());
  QVERIFY(bgJobsRun.load() >= 1);
  QCOMPARE(service.status(false)["model"].toObject()["state"].toString(), QStringLiteral("installed"));
  QVERIFY(service.status(false)["model"].toObject()["verified"].toBool());

  // Sol R6 #1: bounded lock timeout + immediate shutdown cancellation on the
  // async background executor (never hangs when an exclusive reader fence is held).
  {
   paddleModel::ModelLock fenceLock;
   Error flErr;
   QVERIFY2(fenceLock.acquire(modelDir, false, flErr), qPrintable(flErr.code));
   QVERIFY2(fenceLock.acquireReaderFence(flErr, 500), qPrintable(flErr.code));
   service.setVerifyLockTimeoutForTesting(80);
   service.inspectStatus(true, [&](Error, QJsonObject r) { boundedRes = r; boundedDone = true; });
   PUTGD_TRY_VERIFY(boundedDone);
   QCOMPARE(boundedRes["model"].toObject()["state"].toString(), QStringLiteral("unsafe"));
   QCOMPARE(boundedRes["model"].toObject()["error"].toString(), QStringLiteral("reader_lock_busy"));
   // Now verify shutdown() interrupts a long-timeout background inspection promptly.
   Error sdErr;
   bool sdReplied = false;
   std::atomic_bool sdStarted{false};
   QThread* sdThread = nullptr;
   OcrModelService shuttingDown(settings, okScript, {}, modelDir);
   const auto cleanupSd = qScopeGuard([&] {
    shuttingDown.shutdown();
    if (sdThread) {
     sdThread->wait();
     delete sdThread;
     sdThread = nullptr;
    }
    fenceLock.release();
    service.setVerifyLockTimeoutForTesting(5000);
   });
   shuttingDown.setPack(pack);
   shuttingDown.setOrtStatusForTesting(true, QStringLiteral("1.21.0"));
   shuttingDown.setVerifyLockTimeoutForTesting(30000);
   shuttingDown.setBackground([&](std::function<void()> work, std::function<void()> done) {
    sdThread = QThread::create([&, work = std::move(work), done = std::move(done)] {
     sdStarted.store(true);
     work();
     QMetaObject::invokeMethod(&shuttingDown, [done = std::move(done)] { done(); }, Qt::QueuedConnection);
    });
    sdThread->start();
   });
   shuttingDown.inspectStatus(true, [&](Error e, QJsonObject) { sdErr = e; sdReplied = true; });
   PUTGD_TRY_VERIFY(sdStarted.load());
   QElapsedTimer sdTimer;
   sdTimer.start();
   shuttingDown.shutdown();
   QVERIFY(sdThread != nullptr);
   QVERIFY(sdThread->wait(2000));
   QVERIFY(sdTimer.elapsed() < 2000);
   delete sdThread;
   sdThread = nullptr;
   PUTGD_TRY_VERIFY(sdReplied);
   QCOMPARE(sdErr.code, QStringLiteral("cancelled"));
  }

  // Sol R8 #1 / R9 #2: Coalesced & serialized background verification: many
  // concurrent inspectStatus(true) requests behind a held reader fence coalesce
  // into at most 1 in-flight + 1 queued pass (never running concurrently and
  // never multiplying per-request lock timeouts linearly). All callback state
  // is declared before the RAII cleanup guard so early failure joins safely.
  {
   std::atomic_int activeWorkers{0};
   std::atomic_int maxActiveWorkers{0};
   std::atomic_int totalWorkers{0};
   int completed = 0;
   int busyCount = 0;
   QList<QThread*> serialThreads;
   paddleModel::ModelLock coalesceFence;
   OcrModelService serialSvc(settings, okScript, {}, modelDir);
   const auto cleanupSerial = qScopeGuard([&] {
    coalesceFence.release();
    serialSvc.shutdown();
    for (QThread* t : serialThreads) { t->wait(); delete t; }
    serialThreads.clear();
   });
   serialSvc.setPack(pack);
   serialSvc.setOrtStatusForTesting(true, QStringLiteral("1.21.0"));
   serialSvc.setVerifyLockTimeoutForTesting(80);
   serialSvc.setBackground([&](std::function<void()> work, std::function<void()> done) {
    QThread* t = QThread::create([&, work = std::move(work), done = std::move(done)] {
     totalWorkers.fetch_add(1);
     const int cur = activeWorkers.fetch_add(1) + 1;
     int prev = maxActiveWorkers.load();
     while (cur > prev && !maxActiveWorkers.compare_exchange_weak(prev, cur)) {}
     work();
     activeWorkers.fetch_sub(1);
     QMetaObject::invokeMethod(&serialSvc, [done = std::move(done)] { done(); }, Qt::QueuedConnection);
    });
    serialThreads.append(t);
    t->start();
   });
   Error cfErr;
   QVERIFY2(coalesceFence.acquire(modelDir, false, cfErr), qPrintable(cfErr.code));
   QVERIFY2(coalesceFence.acquireReaderFence(cfErr, 500), qPrintable(cfErr.code));
   constexpr int requestCount = 8;
   QElapsedTimer elapsed;
   elapsed.start();
   for (int i = 0; i < requestCount; ++i) {
    serialSvc.inspectStatus(true, [&](Error, QJsonObject r) {
     ++completed;
     if (r["model"].toObject()["error"].toString() == QLatin1String("reader_lock_busy")) ++busyCount;
    });
   }
   PUTGD_TRY_VERIFY(completed == requestCount);
   QCOMPARE(maxActiveWorkers.load(), 1);
   QCOMPARE(totalWorkers.load(), 2);
   QCOMPARE(busyCount, requestCount);
   QVERIFY2(elapsed.elapsed() < 1500, qPrintable(QStringLiteral("Coalesced verify took %1ms").arg(elapsed.elapsed())));
  }

  // Sol R9 #1: Re-entrant generation replacement during stale-waiter dispatch
  // must NOT overwrite the newer queued generation on unwind.
  {
   bool firstDone = false;
   bool oldDone = false;
   bool midDone = false;
   bool newerDone = false;
   QJsonObject newerRes;
   std::atomic_bool firstStarted{false};
   QList<QThread*> reentThreads;
   paddleModel::ModelLock reentFence;
   OcrModelService reentSvc(settings, okScript, {}, modelDir);
   const auto cleanupReent = qScopeGuard([&] {
    reentFence.release();
    reentSvc.shutdown();
    for (QThread* t : reentThreads) { t->wait(); delete t; }
    reentThreads.clear();
   });
   reentSvc.setPack(pack);
   reentSvc.setOrtStatusForTesting(true, QStringLiteral("1.21.0"));
   reentSvc.setVerifyLockTimeoutForTesting(5000);
   reentSvc.setBackground([&](std::function<void()> work, std::function<void()> done) {
    QThread* t = QThread::create([&, work = std::move(work), done = std::move(done)] {
     firstStarted.store(true);
     work();
     QMetaObject::invokeMethod(&reentSvc, [done = std::move(done)] { done(); }, Qt::QueuedConnection);
    });
    reentThreads.append(t);
    t->start();
   });
   Error rfErr;
   QVERIFY2(reentFence.acquire(modelDir, false, rfErr), qPrintable(rfErr.code));
   QVERIFY2(reentFence.acquireReaderFence(rfErr, 500), qPrintable(rfErr.code));

   // Pass 1 is now in flight behind the reader fence.
   reentSvc.inspectStatus(true, [&](Error, QJsonObject) { firstDone = true; });
   PUTGD_TRY_VERIFY(firstStarted.load());

   // Queue an older-generation waiter whose stale callback synchronously bumps
   // the generation again and enqueues `newer`.
   reentSvc.inspectStatus(true, [&](Error, QJsonObject) {
    oldDone = true;
    reentSvc.setPack(pack);
    reentSvc.inspectStatus(true, [&](Error, QJsonObject r) {
     newerRes = r;
     newerDone = true;
    });
   });

   // Replace the queued generation -> triggers stale dispatch of `old`, which
   // re-entrantly replaces `mid` with `newer`.
   reentSvc.setPack(pack);
   reentSvc.inspectStatus(true, [&](Error, QJsonObject) { midDone = true; });
   QVERIFY(oldDone);
   QVERIFY(midDone);
   QVERIFY(!newerDone);

   // Release the fence so Pass 1 finishes and the queued `newer` pass executes
   // and verifies the pack (never misclassified as stale).
   reentFence.release();
   PUTGD_TRY_VERIFY(firstDone && newerDone);
   QCOMPARE(newerRes["model"].toObject()["state"].toString(), QStringLiteral("installed"));
   QVERIFY(newerRes["model"].toObject()["verified"].toBool());
  }

  // Sol R7 #1 / R8 #2 / R9 #2: deterministic handshake verifying cancellation
  // requested BOTH before downloader exit (after SIGTERM handler is installed,
  // racing with committed publication) AND after downloader exit (while async
  // post-install verification is stalled behind a held reader fence) replies
  // promptly without waiting for post-install verification to finish.
  {
   const auto readyPath = root.filePath("race-ready");
   const auto releasePath = root.filePath("race-release");
   const auto commitRaceScript = root.filePath("fake-dl-commit-race.sh");
   writeExecutableScript(commitRaceScript, QByteArray(
    "#!/bin/sh\n"
    "set -eu\n"
    "trap '' TERM\n"
    "printf '{\"event\":\"progress\",\"phase\":\"verifying\",\"bytes\":1038,\"total\":1038}\\n'\n"
    "printf ready > \"") + QFile::encodeName(readyPath) + ".tmp\" && mv \"" + QFile::encodeName(readyPath) + ".tmp\" \"" + QFile::encodeName(readyPath) + "\"\n"
    "while [ ! -f \"" + QFile::encodeName(releasePath) + "\" ]; do sleep 0.01; done\n"
    "printf '{\"schemaVersion\":1,\"ok\":true,\"result\":{\"installed\":true,\"verified\":true,\"bytes\":1038},\"error\":{\"code\":\"\",\"message\":\"\",\"details\":{}}}\\n'\n");

   // Declare all callback-captured state before the RAII cleanup guard.
   bool startedDl = false;
   Error startErr;
   bool beforeReplied = false;
   Error beforeErr;
   bool afterReplied = false;
   Error afterErr;
   std::atomic_bool postVerifyEntered{false};
   QList<QThread*> raceThreads;
   paddleModel::ModelLock raceFence;
   OcrModelService raceSvc(settings, commitRaceScript, {}, modelDir);
   const auto cleanupRace = qScopeGuard([&] {
    raceFence.release();
    if (!QFileInfo::exists(releasePath)) {
     QFile rf(releasePath);
     if (rf.open(QIODevice::WriteOnly)) rf.write("cleanup");
    }
    raceSvc.shutdown();
    for (QThread* t : raceThreads) { t->wait(); delete t; }
    raceThreads.clear();
   });
   raceSvc.setPack(pack);
   raceSvc.setOrtStatusForTesting(true, QStringLiteral("1.21.0"));
   raceSvc.setVerifyLockTimeoutForTesting(10000);
   raceSvc.setBackground([&](std::function<void()> work, std::function<void()> done) {
    QThread* t = QThread::create([&, work = std::move(work), done = std::move(done)] {
     postVerifyEntered.store(true);
     work();
     QMetaObject::invokeMethod(&raceSvc, [done = std::move(done)] { done(); }, Qt::QueuedConnection);
    });
    raceThreads.append(t);
    t->start();
   });

   raceSvc.download([&](Error e, QJsonObject) { startErr = e; startedDl = true; });
   PUTGD_TRY_VERIFY(startedDl);
   QVERIFY2(!startErr, qPrintable(startErr.code + ": " + startErr.message));
   QVERIFY(raceSvc.downloading());
   // Wait until the fixture explicitly confirms `trap '' TERM` is installed.
   PUTGD_TRY_VERIFY(QFileInfo::exists(readyPath));

   // Hold the exclusive reader fence so post-install verification blocks until
   // we explicitly release it (well beyond the prompt cancel reply window).
   Error rfErr;
   QVERIFY2(raceFence.acquire(modelDir, false, rfErr), qPrintable(rfErr.code));
   QVERIFY2(raceFence.acquireReaderFence(rfErr, 500), qPrintable(rfErr.code));

   // 1) Request cancellation BEFORE the downloader exits; it must remain pending
   // until the fixture is released, then reply immediately upon ok:true without
   // waiting for blocked post-install verification.
   raceSvc.cancelDownload([&](Error e, QJsonObject) { beforeErr = e; beforeReplied = true; });
   QVERIFY(!beforeReplied);
   QElapsedTimer beforeTimer;
   beforeTimer.start();
   {
    QFile rf(releasePath + QStringLiteral(".tmp"));
    QVERIFY(rf.open(QIODevice::WriteOnly));
    rf.write("go");
    rf.close();
    QVERIFY(QFile::rename(releasePath + QStringLiteral(".tmp"), releasePath));
   }
   PUTGD_TRY_VERIFY(beforeReplied);
   QVERIFY2(!beforeErr, qPrintable(beforeErr.code));
   QVERIFY2(beforeTimer.elapsed() < 2000, qPrintable(QStringLiteral("Pre-exit cancel waited %1ms").arg(beforeTimer.elapsed())));
   PUTGD_TRY_VERIFY(postVerifyEntered.load());
   QVERIFY(raceSvc.downloading());

   // 2) Cancel AFTER downloader exited while post-install verification is still blocked.
   QElapsedTimer afterTimer;
   afterTimer.start();
   raceSvc.cancelDownload([&](Error e, QJsonObject) { afterErr = e; afterReplied = true; });
   PUTGD_TRY_VERIFY(afterReplied);
   QVERIFY2(!afterErr, qPrintable(afterErr.code));
   QVERIFY2(afterTimer.elapsed() < 2000, qPrintable(QStringLiteral("Post-exit cancel waited %1ms").arg(afterTimer.elapsed())));
   QVERIFY(raceSvc.downloading());

   // Release the fence and confirm post-install verification finishes cleanly.
   raceFence.release();
   PUTGD_TRY_VERIFY(!raceSvc.downloading());
   QCOMPARE(raceSvc.status(false)["model"].toObject()["state"].toString(), QStringLiteral("installed"));
   QVERIFY(raceSvc.status(false)["model"].toObject()["verified"].toBool());
  }

  // Refuses deletion while busy.
  service.setBusy([] { return QStringLiteral("Wait for text recognition to finish before deleting the model."); });
  delErr = {};
  delDone = false;
  service.removeModel([&](Error e, QJsonObject) { delErr = e; delDone = true; });
  PUTGD_TRY_VERIFY(delDone);
  QCOMPARE(delErr.code, QStringLiteral("text_busy"));
  QVERIFY(service.status()["model"].toObject()["installed"].toBool());

  // Clears busy and deletes cleanly.
  service.setBusy({});
  delErr = {};
  delRes = {};
  delDone = false;
  service.removeModel([&](Error e, QJsonObject r) { delErr = e; delRes = r; delDone = true; });
  PUTGD_TRY_VERIFY(delDone);
  QVERIFY2(!delErr, qPrintable(delErr.code + ": " + delErr.message));
  QVERIFY(delRes["removed"].toBool());
  QCOMPARE(service.status()["model"].toObject()["state"].toString(), QStringLiteral("missing"));

  // Stalled downloader can be cancelled cleanly.
  const auto stallScript = root.filePath("fake-dl-stall.sh");
  writeExecutableScript(stallScript,
   "#!/bin/sh\n"
   "trap 'exit 143' TERM\n"
   "printf '{\"event\":\"progress\",\"phase\":\"downloading\",\"file\":\"det.onnx\",\"fileIndex\":0,\"fileCount\":4,\"bytes\":10,\"total\":1038}\\n'\n"
   "sleep 30\n");
  service.setProgram(stallScript);
  dlErr = {};
  dlDone = false;
  service.download([&](Error e, QJsonObject) { dlErr = e; dlDone = true; });
  PUTGD_TRY_VERIFY(dlDone);
  QVERIFY(!dlErr);
  QVERIFY(service.downloading());

  // Duplicate download while one is running is refused.
  dupErr = {};
  dupDone = false;
  service.download([&](Error e, QJsonObject) { dupErr = e; dupDone = true; });
  PUTGD_TRY_VERIFY(dupDone);
  QCOMPARE(dupErr.code, QStringLiteral("ocr_model_busy"));

  // Cancel terminates downloader cleanly.
  cancelErr = {};
  cancelRes = {};
  cancelDone = false;
  service.cancelDownload([&](Error e, QJsonObject r) { cancelErr = e; cancelRes = r; cancelDone = true; });
  PUTGD_TRY_VERIFY(cancelDone);
  QVERIFY2(!cancelErr, qPrintable(cancelErr.code + ": " + cancelErr.message));
  QVERIFY(!service.downloading());
  QCOMPARE(service.status()["download"].toObject()["state"].toString(), QStringLiteral("cancelled"));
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
