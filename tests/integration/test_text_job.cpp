// TextJob against a real child process (#1428): the fake putgd-ocr helper
// speaks the real protocol, so this is the parent's side of the contract.
#include "core/PaddleModel.h"
#include "core/TextJob.h"
#include "fixtures/FakeTextHelper.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <atomic>
#include <memory>

using namespace putgd;

class TextJobTest:public QObject {
 Q_OBJECT
private slots:
 // A helper from another build, or one that returns more than the output cap,
 // is refused: its result would otherwise be read by a parent that expects
 // other shapes or other bounds. The first row is the control: the same path
 // succeeds, and the child got the two memfds and nothing else of the parent's
 // (no other descriptor, no environment), with its input sealed.
 void resultIsAcceptedOnlyFromThisBuildWithinTheOutputCap_data() {
  QTest::addColumn<QString>("mode");QTest::addColumn<QString>("code");
  QTest::newRow("this build")<<QString("describe")<<QString();
  QTest::newRow("another build")<<QString("wrong-build")<<QString("text_incompatible");
  QTest::newRow("over the output cap")<<QString("oversize")<<QString("text_incompatible");
 }
 void resultIsAcceptedOnlyFromThisBuildWithinTheOutputCap() {
  QFETCH(QString,mode);QFETCH(QString,code);
  test::FakeTextHelper helper;QVERIFY(helper.directory.isValid());QVERIFY(helper.plan({{"mode",mode}}));
  TextJob job(QStringLiteral(PUTGD_TEXT_JOB_FIXTURE));job.setDataDirectories(helper.dataDirectories());
  QImage image(64,32,QImage::Format_Grayscale8);image.fill(7);
  TextJob::Options options;options.languages={"eng"};Error error;
  const auto result=job.recognize(image,options,error);
  QCOMPARE(error.code,code);
  if(code.isEmpty()) {
   QVERIFY2(result.text.contains("image 64x32 stride 64 sum 14336\n"),qPrintable(result.text));
   // The colour plane too: the same grey 7 as packed RGB (#1748).
   QVERIFY2(result.text.contains("\ncolour stride 192 sum 43008\n"),qPrintable(result.text));
   QVERIFY2(result.text.contains("\ndescriptors 0,1,2,3,4\n"),qPrintable(result.text));
   QVERIFY2(result.text.contains("\nenvironment LC_ALL,OMP_THREAD_LIMIT,PUTGD_TEXT_DATA\n"),qPrintable(result.text));
   QVERIFY2(result.text.endsWith("input sealed"),qPrintable(result.text));
  } else QVERIFY(result.text.isEmpty());
  // The exact child is gone when the job returns.
  const auto pid=helper.pid();QVERIFY(pid>0);QVERIFY(!QFileInfo::exists("/proc/"+QString::number(pid)));
  QVERIFY(!TextJob::busy());
 }
 // A scaled screen's capture carries a device pixel ratio. The helper gets its
 // pixels, every one, across the strips the parent writes: drawn at a point,
 // each strip came out at half size with white beside and below it.
 void aScaledCaptureKeepsItsPixels() {
  test::FakeTextHelper helper;QVERIFY(helper.directory.isValid());QVERIFY(helper.plan({{"mode","describe"}}));
  TextJob job(QStringLiteral(PUTGD_TEXT_JOB_FIXTURE));job.setDataDirectories(helper.dataDirectories());
  QImage image(64,300,QImage::Format_Grayscale8);image.fill(7);image.setDevicePixelRatio(2);
  TextJob::Options options;options.languages={"eng"};Error error;
  const auto result=job.recognize(image,options,error);
  QVERIFY2(error.code.isEmpty(),qPrintable(error.code));
  QVERIFY2(result.text.contains("image 64x300 stride 64 sum 134400\n"),qPrintable(result.text));
  QVERIFY2(result.text.contains("\ncolour stride 192 sum 403200\n"),qPrintable(result.text));
 }
 // A PaddleOCR helper that can't start names the model's state: missing, an older pack, damaged or unsafe,
 // each its own details.reason, so the check before uploading says what to do about it.
 void paddleFailureNamesTheModelState_data(){
  QTest::addColumn<QString>("layout");QTest::addColumn<QString>("state");QTest::addColumn<QString>("reason");QTest::addColumn<QString>("message");
  QTest::newRow("missing")<<QString("missing")<<QString("missing")<<QString("model_missing")<<QString("is not downloaded");
  QTest::newRow("outdated")<<QString("outdated")<<QString("corrupt")<<QString("model_outdated")<<QString("older PaddleOCR model pack");
  QTest::newRow("corrupt")<<QString("corrupt")<<QString("corrupt")<<QString("model_corrupt")<<QString("incomplete or damaged");
  QTest::newRow("unsafe")<<QString("unsafe")<<QString("unsafe")<<QString("model_unsafe")<<QString("failed safety checks");
 }
 void paddleFailureNamesTheModelState(){
  QFETCH(QString,layout);QFETCH(QString,state);QFETCH(QString,reason);QFETCH(QString,message);
  test::FakeTextHelper helper;QVERIFY(helper.directory.isValid());
  QVERIFY(helper.plan({{"mode","child-error"},{"code","engine_unavailable"}}));
  QTemporaryDir root;QVERIFY(root.isValid());
  const QString modelDir=root.filePath("models/paddleocr");
  const auto write=[](const QString& path,const QByteArray& bytes){QFile f(path);return f.open(QIODevice::WriteOnly|QIODevice::Truncate)&&f.write(bytes)==bytes.size();};
  if(layout=="outdated"){
   // A PP-OCRv5 install from before the v6 pack.
   QVERIFY(QDir().mkpath(modelDir));
   QVERIFY(write(QDir(modelDir).filePath("det.onnx"),"old-v5-det"));QVERIFY(write(QDir(modelDir).filePath("rec.onnx"),"old-v5-rec"));
   QVERIFY(write(QDir(modelDir).filePath("ppocrv5_en_dict.txt"),"a\nb\n"));QVERIFY(write(QDir(modelDir).filePath("LICENSE"),"Apache-2.0\n"));
   QVERIFY(write(QDir(modelDir).filePath(QString::fromLatin1(paddleModel::ownerSentinel)),"ppocrv5-mobile-en\n"));
  }else if(layout=="corrupt"){
   QVERIFY(QDir().mkpath(modelDir));QVERIFY(write(QDir(modelDir).filePath("det.onnx"),"truncated"));
  }else if(layout=="unsafe"){
   QVERIFY(QDir().mkpath(root.filePath("elsewhere")));QVERIFY(QDir().mkpath(root.filePath("models")));
   QVERIFY(QFile::link(root.filePath("elsewhere"),modelDir));
  }
  QCOMPARE(paddleModel::inspect(modelDir,false,paddleModel::defaultPack()).state,state);
  QImage image(32,16,QImage::Format_Grayscale8);image.fill(7);
  TextJob::Options options;options.languages={"eng"};options.engine=QStringLiteral("paddle");options.modelDirectory=modelDir;
  TextJob job(QStringLiteral(PUTGD_TEXT_JOB_FIXTURE),5000);job.setDataDirectories(helper.dataDirectories());
  Error err;(void)job.recognize(image,options,err);
  QCOMPARE(err.code,QStringLiteral("engine_unavailable"));
  QCOMPARE(err.details[QStringLiteral("engine")].toString(),QStringLiteral("paddle"));
  QCOMPARE(err.details[QStringLiteral("reason")].toString(),reason);
  QVERIFY2(err.message.contains(message),qPrintable(err.message));
  // Recognition errors carry no user-specific resolved path (docs/user/errors.md).
  QVERIFY2(!err.message.contains(root.path()),qPrintable(err.message));
 }
 // Sol R7 #2: PaddleOCR failure diagnostics must respect the job's own
 // cancellation flag and remaining deadline even when an exclusive reader fence
 // is held on the model directory (never waiting for a 5-second lock timeout).
 void paddleDiagnosticInspectionRespectsCancellationAndDeadline() {
  test::FakeTextHelper helper;QVERIFY(helper.directory.isValid());
  QVERIFY(helper.plan({{"mode","child-error"},{"code","engine_unavailable"}}));
  QTemporaryDir root;QVERIFY(root.isValid());
  const QString modelDir=root.filePath("models/paddleocr");
  QVERIFY(QDir().mkpath(modelDir));

  paddleModel::ModelLock fenceLock;Error flErr;
  QVERIFY2(fenceLock.acquire(modelDir,false,flErr),qPrintable(flErr.code));
  QVERIFY2(fenceLock.acquireReaderFence(flErr,500),qPrintable(flErr.code));

  QImage image(32,16,QImage::Format_Grayscale8);image.fill(7);
  TextJob::Options options;options.languages={"eng"};options.engine=QStringLiteral("paddle");options.modelDirectory=modelDir;

  // 1) Cancellation interrupts diagnostic verification promptly.
  {
   TextJob job(QStringLiteral(PUTGD_TEXT_JOB_FIXTURE),10000);job.setDataDirectories(helper.dataDirectories());
   auto cancel=std::make_shared<std::atomic_bool>(false);
   QThread* canceller=QThread::create([cancel]{QThread::msleep(150);cancel->store(true);});
   canceller->start();
   QElapsedTimer elapsed;elapsed.start();
   Error err;
   (void)job.recognize(image,options,err,cancel);
   canceller->wait();delete canceller;
   QCOMPARE(err.code,QStringLiteral("cancelled"));
   QVERIFY2(elapsed.elapsed()<2000,qPrintable(QStringLiteral("Diagnostic cancel took %1ms").arg(elapsed.elapsed())));
  }

  // 2) Short job deadline bounds diagnostic verification promptly.
  {
   TextJob job(QStringLiteral(PUTGD_TEXT_JOB_FIXTURE),350);job.setDataDirectories(helper.dataDirectories());
   QElapsedTimer elapsed;elapsed.start();
   Error err;
   (void)job.recognize(image,options,err);
   QCOMPARE(err.code,QStringLiteral("text_job_timeout"));
   QVERIFY2(elapsed.elapsed()<2000,qPrintable(QStringLiteral("Diagnostic deadline took %1ms").arg(elapsed.elapsed())));
  }

  // 3) Once the fence is released, diagnostic verification still inspects and
  // classifies the missing model cleanly.
  fenceLock.release();
  {
   TextJob job(QStringLiteral(PUTGD_TEXT_JOB_FIXTURE),5000);job.setDataDirectories(helper.dataDirectories());
   Error err;
   (void)job.recognize(image,options,err);
   QCOMPARE(err.code,QStringLiteral("engine_unavailable"));
   QCOMPARE(err.details[QStringLiteral("engine")].toString(),QStringLiteral("paddle"));
   QCOMPARE(err.details[QStringLiteral("reason")].toString(),QStringLiteral("model_missing"));
  }
 }
};
QTEST_GUILESS_MAIN(TextJobTest)
#include "test_text_job.moc"
