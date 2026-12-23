#include <QScopeGuard>
#include "platform/wayland/SurfaceVisibility.h"
#include "platform/wayland/CaptureConnection.h"
// The Budgie adapter's lock-screen refusal (#1385) and the shared Wayland
// capture's visibility witness against a real headless labwc (#1275):
// WLR_BACKENDS=headless WLR_RENDERER=pixman, two outputs, and a real
// ext-session-lock client. Nothing behind a lock screen is ever captured, and
// the witness never answers from another compositor than the one captured.
// Skips when labwc is not installed, or older than 0.9.0: capture needs
// ext-image-copy-capture-v1, which labwc first offers in 0.9.0 (labwc NEWS.md,
// #2740). An unreadable version runs the test as before.
#include "platform/budgie/BudgieSourceAdapter.h"
#include "platform/wayland/ImageCopyCapture.h"
#include "platform/wayland/WaylandOutputs.h"
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QVersionNumber>
#include <QCoreApplication>
#include <QProcessEnvironment>
#include <QTest>
#include "fixtures/Waits.h"

namespace putgd {
struct BudgieCaptureTestAccess {
 static void visibility(BudgieSourceAdapter& adapter,std::function<void(std::function<void(bool)>)> query){adapter.visibilityQuery_=std::move(query);}
 static void query(BudgieSourceAdapter& adapter,std::function<void(bool)> reply){querySurfaceVisible(&adapter,adapter.capture_.connection(),std::move(reply));}
};
}
using namespace putgd;
namespace {
template<typename T> bool waitFor(T condition,int ms=10000){return putgd::test::waitFor(std::move(condition),ms);}
// "labwc 0.9.3 (+xwayland ...)"; null when the version can't be read.
QVersionNumber labwcVersion(const QString& program){
 QProcess process;process.setProcessChannelMode(QProcess::MergedChannels);process.start(program,{"--version"});
 if(!process.waitForFinished(5000)){process.kill();process.waitForFinished(1000);return {};}
 const auto match=QRegularExpression(QStringLiteral("labwc\\s+v?(\\d+\\.\\d+(?:\\.\\d+)?)")).match(QString::fromUtf8(process.readAll()));
 return match.hasMatch()?QVersionNumber::fromString(match.captured(1)):QVersionNumber{};
}
}
class BudgieLabwcTest:public QObject {
 Q_OBJECT
 QTemporaryDir runtime_{QStringLiteral("/tmp/pgl-XXXXXX")};QString config_;
 QProcess labwc_;
private slots:
 void initTestCase(){
  const auto labwcProgram=QStandardPaths::findExecutable("labwc");
  if(labwcProgram.isEmpty())QSKIP("labwc is not installed");
  const QVersionNumber minimum(0,9,0);
  if(const auto version=labwcVersion(labwcProgram);!version.isNull()&&version<minimum)
   QSKIP(qPrintable(QStringLiteral("labwc %1 is installed; this test needs %2 or later for ext-image-copy-capture-v1").arg(version.toString(),minimum.toString())));
  QVERIFY(runtime_.isValid());QFile::setPermissions(runtime_.path(),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
  config_=runtime_.filePath("labwc");QDir().mkpath(config_);
  QFile rc(config_+"/rc.xml");QVERIFY(rc.open(QIODevice::WriteOnly));rc.write("<?xml version=\"1.0\"?>\n<labwc_config><core><decoration>server</decoration></core><keyboard></keyboard></labwc_config>\n");rc.close();
  auto environment=QProcessEnvironment::systemEnvironment();
  for(const auto& name:{"WAYLAND_DISPLAY","DISPLAY","XDG_CURRENT_DESKTOP"})environment.remove(name);
  environment.insert("XDG_RUNTIME_DIR",runtime_.path());environment.insert("WLR_BACKENDS","headless");environment.insert("WLR_RENDERER","pixman");
  environment.insert("WLR_HEADLESS_OUTPUTS","2");environment.insert("WLR_LIBINPUT_NO_DEVICES","1");
  labwc_.setProcessEnvironment(environment);labwc_.setProcessChannelMode(QProcess::MergedChannels);
  labwc_.start(labwcProgram,{"-C",config_});QVERIFY(labwc_.waitForStarted(5000));
  QString socket;QVERIFY2(waitFor([&]{for(const auto& name:QDir(runtime_.path()).entryList({"wayland-*"},QDir::System)){if(!name.endsWith(".lock")){socket=name;return true;}}return false;}),labwc_.readAll().constData());
  qputenv("XDG_RUNTIME_DIR",runtime_.path().toUtf8());qputenv("WAYLAND_DISPLAY",socket.toUtf8());
  qputenv("XDG_SESSION_TYPE","wayland");qputenv("XDG_CURRENT_DESKTOP","Budgie");qunsetenv("QT_QPA_PLATFORM");
  WaylandOutputs outputs;QVERIFY(waitFor([&]{return outputs.layout().size()==2;}));
 }
 void cleanupTestCase(){
  if(labwc_.state()!=QProcess::NotRunning){labwc_.terminate();if(!labwc_.waitForFinished(3000))labwc_.kill();}
 }
 // Every capabilitiesChanged() makes the UI load its data again. A window that opens
 // or closes changes what the diagnostics say; another title does not.
 void aWindowsTitleIsNoChangeOfCapabilities(){
  BudgieSourceAdapter adapter;const auto listed=[&]{return adapter.capabilities()["imageCopy"].toObject()["windows"].toObject()["listed"].toInt();};
  QVERIFY(waitFor([&]{return adapter.capabilities()["capture"].toObject()["window"].toObject()["available"].toBool();}));
  const int before=listed();ImageCopyCapture watcher;QSignalSpy changes(&adapter,&BudgieSourceAdapter::capabilitiesChanged);
  QProcess window;auto environment=QProcessEnvironment::systemEnvironment();environment.insert("QT_QPA_PLATFORM","wayland");window.setProcessEnvironment(environment);
  auto cleanup=qScopeGuard([&]{if(window.state()!=QProcess::NotRunning){window.closeWriteChannel();if(!window.waitForFinished(3000)){window.kill();window.waitForFinished(1000);}}});
  window.start(QCoreApplication::applicationDirPath()+"/putgd-title-window-fixture",{});
  QVERIFY2(waitFor([&]{return window.readAllStandardOutput().contains("shown");}),window.readAllStandardError().constData());
  QVERIFY(waitFor([&]{return listed()==before+1;}));QVERIFY(!changes.isEmpty());
  // The window has its place and focus once it was drawn; what still arrives of that is let through first.
  putgd::test::settle(300);changes.clear();
  const auto titled=[&](const QString& title){
   window.write(title.toUtf8()+'\n');
   return waitFor([&]{ImageCopyCapture::Toplevel active;Error error;bool done=false;watcher.freezeActive([&](ImageCopyCapture::Toplevel found,Error failure){active=std::move(found);error=std::move(failure);done=true;});
    return waitFor([&]{return done;})&&!error&&active.title==title;});
  };
  QVERIFY(titled("second"));QVERIFY(titled("third"));PUTGD_COMPARE_STEADY(changes.size(),0,100);
  window.write("close\n");QVERIFY(waitFor([&]{return listed()==before;}));QVERIFY(!changes.isEmpty());
 }
 void lockDuringCopyIsRefused(){
  const QString action("desktop");BudgieSourceAdapter adapter;ImageCopyCapture probe;
  QVERIFY(waitFor([&]{return probe.outputsAvailable();}));
  QVERIFY(waitFor([&]{return adapter.capabilities()["capture"].toObject()["desktop"].toObject()["available"].toBool();}));
  QProcess locker;bool locked=false;int witnesses=0;
  auto cleanup=qScopeGuard([&]{if(locker.state()!=QProcess::NotRunning){locker.terminate();locker.waitForFinished(3000);}});
  BudgieCaptureTestAccess::visibility(adapter,[&](auto reply){
   const bool first=++witnesses==1;
   BudgieCaptureTestAccess::query(adapter,[&,first,reply=std::move(reply)](bool visible)mutable{
    if(first&&visible){
     // Deliver the successful pre-copy witness only after locking, forcing
     // the copy to overlap a lock. The second real witness must discard it.
     locker.start(QCoreApplication::applicationDirPath()+"/putgd-session-lock-fixture",{});
     locked=waitFor([&]{return locker.readAllStandardOutput().contains("locked");},5000);
    }
    reply(visible);
   });
  });
  PayloadResult result;bool done=false;
  adapter.prepareAcquisition(action)(ResourceLimits{},[&](PayloadResult value){result=std::move(value);done=true;});
  QVERIFY(waitFor([&]{return done;},10000));QVERIFY(locked);
  QCOMPARE(result.error.code,QString("session_locked"));QVERIFY(result.payload.image.isNull());QCOMPARE(witnesses,2);
 }
 void lockedDesktopCaptureIsRefused(){
  BudgieSourceAdapter adapter;
  QVERIFY(waitFor([&]{return adapter.capabilities()["capture"].toObject()["desktop"].toObject()["available"].toBool();}));
  QProcess locker;locker.start(QCoreApplication::applicationDirPath()+"/putgd-session-lock-fixture",{});
  auto cleanup=qScopeGuard([&]{if(locker.state()!=QProcess::NotRunning){locker.terminate();locker.waitForFinished(3000);}});
  QVERIFY(locker.waitForStarted(3000));
  QVERIFY(waitFor([&]{return locker.readAllStandardOutput().contains("locked");},5000));
  PayloadResult result;bool done=false;
  adapter.acquire("desktop",ResourceLimits{},[&](PayloadResult value){result=std::move(value);done=true;});
  QVERIFY(waitFor([&]{return done;},5000));
  QCOMPARE(result.error.code,QString("session_locked"));
  QVERIFY(result.payload.image.isNull());
 }
};
QTEST_GUILESS_MAIN(BudgieLabwcTest)
#include "test_budgie_labwc.moc"
