#include "platform/x11/CaptureProcessController.h"
#include "platform/x11/CaptureCursorCache.h"
#include "platform/x11/X11NativeSnapshot.h"
#include <QTest>
#include <QElapsedTimer>
#include <QVersionNumber>
#include <QJsonArray>
#include <QColor>
#include <memory>
#include <QImageReader>
#include "platform/x11/CaptureArtifactLease.h"
#include "core/BuildInfo.h"
#include <QJsonDocument>
#include <QDir>
#include <QUuid>
#include <sys/stat.h>
#include <thread>
#include <QScopeGuard>
#include <xcb/xcb.h>
#include <xcb/xcb_keysyms.h>
#include <xcb/xtest.h>
#include "platform/x11/X11CoreSourceAdapter.h"
#include <QTemporaryDir>
#include "fixtures/Waits.h"
namespace {
// A verified, accepted capture ends with a normal zero exit, or with the
// resident stopping a helper that was slow to exit after the accept (#398).
bool acceptedExit(const QJsonObject& exit){return exit["stoppedAfterAccept"].toBool()||(exit["status"].toString()=="normal"&&exit["code"].toInt()==0);}
bool cacheExpected(){return QVersionNumber::fromString(QString::fromLatin1(qVersion()))<QVersionNumber(6,5,0);}
QJsonObject regionSnapshot(char fingerprint='a');
bool createCursorTrace(const QString& path){
 QFile file(path);if(!file.open(QIODevice::WriteOnly)||!file.setPermissions(QFile::ReadOwner|QFile::WriteOwner))return false;
 file.close();qputenv("PUTGD_TEST_CAPTURE_TRACE",QFile::encodeName(path));return true;
}
QList<QJsonObject> cursorTrace(const QString& path){
 QFile file(path);if(!file.open(QIODevice::ReadOnly))return {};const auto bytes=file.readAll();
 if(!bytes.endsWith('\n'))return {};
 QList<QJsonObject> records;
 for(const auto& line:bytes.split('\n')){if(line.isEmpty())continue;QJsonParseError error;const auto document=QJsonDocument::fromJson(line,&error);if(error.error!=QJsonParseError::NoError||!document.isObject())return {};records.append(document.object());}
 return records;
}
}

QJsonObject snapshot(){return {{"schemaVersion",1},{"action","desktop"},{"window","0"},{"windowRect",QJsonArray{}},{"area",QJsonArray{}},{"selection",QJsonArray{}},{"selectionLayout",QJsonArray{}},{"layout",QJsonObject{{"outputs",QJsonArray{QJsonObject{{"identity","monitor"},{"native",QJsonArray{0,0,640,480}},{"rotation",1}}}},{"configuration","1"},{"root",QJsonArray{0,0,640,480}},{"scale",QString(64,'a')}}}};}
namespace {
QJsonObject regionSnapshot(char fingerprint){auto result=snapshot();result["action"]="region";auto layout=result["layout"].toObject();layout["scale"]=QString(64,QChar(fingerprint));result["layout"]=layout;return result;}
}
namespace {
int pointerGrabStatus(xcb_connection_t* connection){
 const auto root=xcb_setup_roots_iterator(xcb_get_setup(connection)).data->root;
 auto* reply=xcb_grab_pointer_reply(connection,xcb_grab_pointer(connection,0,root,0,XCB_GRAB_MODE_ASYNC,XCB_GRAB_MODE_ASYNC,XCB_WINDOW_NONE,XCB_CURSOR_NONE,XCB_CURRENT_TIME),nullptr);
 const int status=reply?reply->status:-1;std::free(reply);
 // The next grab comes from another connection, and the server may read that one
 // first: a flush alone lets it find this probe's grab still in place (#398).
 if(status==XCB_GRAB_STATUS_SUCCESS){xcb_ungrab_pointer(connection,XCB_CURRENT_TIME);std::free(xcb_get_input_focus_reply(connection,xcb_get_input_focus(connection),nullptr));}
 return status;
}
void seedCursor(putgd::CaptureProcessController& controller){
 qputenv("PUTGD_TEST_CAPTURE_MODE",cacheExpected()?"cursor-seed":"observe-cursor");int completed=0;
 controller.start(regionSnapshot(),{},[&](putgd::PayloadResult value){QVERIFY2(!value.error,qPrintable(value.error.code));++completed;});
 PUTGD_TRY_COMPARE(completed,1);
}
}
class CaptureProcessTests final:public QObject {
 Q_OBJECT
private slots:
 // Copy text (#1428) selects as a region capture does, and Repeat last region
 // must still mean the last region capture: a text selection that replaced the
 // remembered rectangle would make the next Repeat capture and upload another area.
 void cleanup(){qunsetenv("PUTGD_TEST_CAPTURE_MODE");qunsetenv("PUTGD_TEST_CAPTURE_TRACE");}
 void sourceReleasePrecedesCallbacksThatDestroyController_data(){
  QTest::addColumn<bool>("deleteOnRelease");QTest::newRow("delete-in-acquisition")<<false;QTest::newRow("delete-in-release")<<true;
 }
 void sourceReleasePrecedesCallbacksThatDestroyController(){
  QFETCH(bool,deleteOnRelease);auto controller=std::make_unique<putgd::CaptureProcessController>(PUTGD_CAPTURE_FIXTURE);int releases=0,completed=0;
  auto ticket=controller->prepare(snapshot(),{}, {},[&]{QVERIFY(!controller->busy());QCOMPARE(controller->processId(),qint64(0));++releases;if(deleteOnRelease)controller.reset();});
  controller->begin(ticket,[&](putgd::PayloadResult result){QVERIFY(!result.error);QCOMPARE(releases,1);++completed;controller.reset();});
  PUTGD_TRY_COMPARE(completed,1);QCOMPARE(releases,1);QVERIFY(!controller);putgd::test::settle(30);PUTGD_TRY_COMPARE(completed,1);PUTGD_TRY_COMPARE(releases,1);
 }
 void earlyTerminalCallbackCanDestroyController(){
  qputenv("PUTGD_TEST_CAPTURE_MODE","preview-error");auto controller=std::make_unique<putgd::CaptureProcessController>(PUTGD_CAPTURE_FIXTURE);int early=0;
  auto ticket=controller->prepare(regionSnapshot(),{},[&](putgd::Error error){QCOMPARE(error.code,QString("capture_geometry"));++early;controller.reset();});
  PUTGD_TRY_COMPARE(early,1);QVERIFY(!controller);ticket.reset();putgd::test::settle(30);PUTGD_TRY_COMPARE(early,1);
 }
 void cancellationNotificationCanDestroyControllerWhileStarting(){
  qputenv("PUTGD_TEST_CAPTURE_MODE","preview-waiting");auto controller=std::make_unique<putgd::CaptureProcessController>(PUTGD_CAPTURE_FIXTURE);int early=0;
  auto ticket=controller->prepare(regionSnapshot(),{},[&](putgd::Error error){QCOMPARE(error.code,QString("cancelled"));++early;controller.reset();});
  QVERIFY(!controller->preparedReady());controller->cancel();
  PUTGD_TRY_COMPARE(early,1);QVERIFY(!controller);ticket.reset();putgd::test::settle(30);PUTGD_TRY_COMPARE(early,1);
 }
 void missingHelperCallbackCanDestroyController(){
  auto controller=std::make_unique<putgd::CaptureProcessController>("/does-not-exist-putgd-capture");
  int count=0;
  controller->start(snapshot(),{},[&](putgd::PayloadResult result){
   QVERIFY(result.error);
   ++count;
   controller.reset();
  });
  PUTGD_TRY_COMPARE(count,1);
  QVERIFY(!controller);
  putgd::test::settle(30);
  PUTGD_TRY_COMPARE(count,1);
 }
 void successfulCallbackCanDestroyController(){
  auto controller=std::make_unique<putgd::CaptureProcessController>(PUTGD_CAPTURE_FIXTURE);
  int count=0;
  controller->start(snapshot(),{},[&](putgd::PayloadResult result){
   QVERIFY(!result.error);
   QCOMPARE(result.payload.image.size(),QSize(3,2));
   ++count;
   controller.reset();
  });
  PUTGD_TRY_COMPARE(count,1);
  QVERIFY(!controller);
  putgd::test::settle(30);
  PUTGD_TRY_COMPARE(count,1);
 }
 void destructionCancelsOutstandingCallbackExactlyOnce(){
  qputenv("PUTGD_TEST_CAPTURE_MODE","waiting");
  auto controller=std::make_unique<putgd::CaptureProcessController>(PUTGD_CAPTURE_FIXTURE);
  int count=0;putgd::Error error;
  controller->start(snapshot(),{},[&](putgd::PayloadResult result){error=result.error;++count;});
  PUTGD_TRY_VERIFY(controller->processId()>0);
  controller.reset();
  QCOMPARE(count,1);
  QCOMPARE(error.code,QString("cancelled"));
  putgd::test::settle(30);
  PUTGD_TRY_COMPARE(count,1);
 }
 void artifactCleanupPreservesReplacementFile(){
  QTemporaryDir directory("/tmp/putgd-capture-XXXXXX");QVERIFY(directory.isValid());const auto path=directory.filePath("result.png");
  QFile original(path);QVERIFY(original.open(QIODevice::ReadWrite));QVERIFY(original.setPermissions(QFile::ReadOwner|QFile::WriteOwner));struct stat st{};QVERIFY(!::lstat(QFile::encodeName(path).constData(),&st));
  putgd::CaptureArtifactLease artifact;QVERIFY(artifact.acquire(path,QString::number(qulonglong(st.st_dev)),QString::number(qulonglong(st.st_ino))));
  QVERIFY(QFile::remove(path));QFile replacement(path);QVERIFY(replacement.open(QIODevice::WriteOnly));QVERIFY(replacement.setPermissions(QFile::ReadOwner|QFile::WriteOwner));QCOMPARE(replacement.write("replacement"),qint64(11));replacement.close();
  artifact.cleanup();QVERIFY(QFile::exists(path));QVERIFY(replacement.open(QIODevice::ReadOnly));QCOMPARE(replacement.readAll(),QByteArray("replacement"));
 }
 void artifactCleanupPreservesReplacementDirectory(){
  QTemporaryDir directory("/tmp/putgd-capture-XXXXXX");QVERIFY(directory.isValid());const auto oldPath=directory.path();const auto moved=oldPath+"-moved";const auto path=directory.filePath("result.png");
  QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));QVERIFY(file.setPermissions(QFile::ReadOwner|QFile::WriteOwner));file.close();struct stat st{};QVERIFY(!::lstat(QFile::encodeName(path).constData(),&st));
  putgd::CaptureArtifactLease artifact;QVERIFY(artifact.acquire(path,QString::number(qulonglong(st.st_dev)),QString::number(qulonglong(st.st_ino))));
  QVERIFY(QDir().rename(oldPath,moved));QVERIFY(QDir().mkdir(oldPath));QVERIFY(QFile::setPermissions(oldPath,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
  artifact.cleanup();QVERIFY(QDir(oldPath).exists());QVERIFY(QFile::exists(moved+"/result.png"));QVERIFY(QDir(moved).removeRecursively());
 }
};
QTEST_GUILESS_MAIN(CaptureProcessTests)
#include "test_capture_process.moc"
