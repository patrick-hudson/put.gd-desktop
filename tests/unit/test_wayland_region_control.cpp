#include "platform/wayland/RegionProcess.h"
#include "platform/wayland/CaptureCompose.h"
#include "platform/wayland/RegionProtocol.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QtTest>
#include <chrono>
#include <iostream>
#include <limits>
#include <memory>
#include <thread>
#include <algorithm>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#include <QTemporaryFile>
#include "fixtures/Waits.h"

using namespace putgd;
namespace {
QList<CaptureFrame> frames() {
 CaptureFrame left; left.identity="LEFT"; left.logicalRect=QRectF(-640,0,640,480);
 CaptureFrame right; right.identity="RIGHT"; right.logicalRect=QRectF(0,0,800,600);
 return {left,right};
}
// This executable is also a disposable pipe peer. It proves the resident's
// protocol/normal-exit gate, not real compositor selection or cursor behavior.
int fixture(const QString& mode) {
 std::string line; if(!std::getline(std::cin,line)) return 3;
 const auto first=QJsonDocument::fromJson(QByteArray::fromStdString(line)).object()["payload"].toObject();
 const auto nonce=first["nonce"],generation=first["generation"]; quint64 sequence=0;
 auto send=[&](const QString& type,QJsonObject payload) {
  const auto bytes=QJsonDocument(QJsonObject{{"version",1},{"sequence",QString::number(++sequence)},
      {"type",type},{"payload",payload}}).toJson(QJsonDocument::Compact);
  std::cout<<bytes.constData()<<'\n'<<std::flush;
 };
 auto envelope=[&]{return QJsonObject{{"nonce",nonce},{"generation",generation}};};
 if(mode=="appearance-light" && first["appearance"]["scheme"]!="light") return 4;
 if(mode=="early-eof") return 0;
 if(mode=="malformed") { std::cout<<"{broken-frame}\n"<<std::flush;std::this_thread::sleep_for(std::chrono::seconds(10));return 0; }
 auto ready=envelope(); ready["build"]=first["build"];
 if(mode=="wrong-build") ready["build"]=QJsonObject{};
 if(mode=="stale-generation") ready["generation"]="18446744073709551615";
 send("ready",ready);
 if(mode=="wrong-build" || mode=="stale-generation") return 0;
 if(!std::getline(std::cin,line)) return 3;
 const auto next=QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
 if(mode=="wait-cancel") {
  while(next["type"]!="cancel" && std::getline(std::cin,line)) {
   if(QJsonDocument::fromJson(QByteArray::fromStdString(line)).object()["type"]=="cancel") break;
  }
  auto cancelled=envelope(); cancelled["code"]="cancelled";send("cancelled",cancelled);return 0;
 }
 if(mode=="pointer-relay") {
  // The press, the latest move and the release.
  for(const char* expected:{"press:10:20","move:30:40","release:31:41"}) {
   if(!std::getline(std::cin,line)) return 3;
   const auto frame=QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();const auto p=frame["payload"].toObject();
   if(frame["type"]!="pointer" || QStringLiteral("%1:%2:%3").arg(p["kind"].toString()).arg(p["x"].toDouble()).arg(p["y"].toDouble())!=QLatin1String(expected)) return 9;
  }
 }
 if(mode=="crash-before-teardown") { std::raise(SIGKILL); return 8; }
 if(mode=="terminal-flood" || mode=="mismatched-terminal") {
  auto terminal=envelope();terminal["code"]=mode=="terminal-flood"?"cancelled":"display_changed";
  for(int i=0;i<80;++i) { send("cancelled",terminal);std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
  return 0;
 }
 if(mode=="keyboard-grant") {
  // The selector was told to wait for the keyboard, and gets it with the key that asked.
  if(first["deferKeyboard"]!=true) return 9;
  if(!std::getline(std::cin,line)) return 3;
  const auto frame=QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
  if(frame["type"]!="takeover"||frame["payload"]["key"].toInt()!=int(Qt::Key_Left)||frame["payload"]["modifiers"].toInt()!=int(Qt::ShiftModifier)) return 9;
 }
 auto result=envelope(); result["rectangle"]=waylandRegionRectangle(mode=="outside"?QRectF(900,0,20,20):QRectF(-20,20,60,40));
 send("result",result);
 if(mode=="duplicate") send("result",result);
 if(!std::getline(std::cin,line)) return 3;
 if(mode=="crash") { std::raise(SIGKILL); return 8; }
 if(mode=="no-exit") { std::this_thread::sleep_for(std::chrono::seconds(10));return 0; }
 std::this_thread::sleep_for(std::chrono::milliseconds(25));
 return mode=="nonzero-exit"?7:0;
}
}
class WaylandRegionControlTest:public QObject {
 Q_OBJECT
private slots:
 void resolvedAppearanceReachesTheRegionHelper(){
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","appearance-light");WaylandRegionProcess process(QCoreApplication::applicationFilePath());int callbacks=0;Error error;
  process.start(frames(),[&](QRectF rect,Error e){QVERIFY(!rect.isEmpty());error=e;++callbacks;},{},{},{{"scheme","light"}});
  PUTGD_TRY_COMPARE(callbacks,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");QVERIFY2(!error,qPrintable(error.message));QVERIFY(!process.busy());
 }
 void layoutAndRectangleRoundTrip() {
  Error e; const auto encoded=waylandRegionLayout(frames(),e);QVERIFY(!e);QCOMPARE(encoded.size(),2);
  const auto decoded=waylandRegionLayout(encoded,e);QVERIFY(!e);QVERIFY(waylandRegionLayoutsMatch(frames(),decoded));
  const QRectF selected(-20,20,60,40);QCOMPARE(waylandRegionRectangle(waylandRegionRectangle(selected),decoded,e),selected);QVERIFY(!e);
  auto reordered=decoded;std::reverse(reordered.begin(),reordered.end());QVERIFY(waylandRegionLayoutsMatch(frames(),reordered));
  reordered[0].logicalRect.translate(1,0);QVERIFY(!waylandRegionLayoutsMatch(frames(),reordered));
 }
 void frozenFramesTravelInASealedMemfd() {
  // #629: the helper reads only a sealed memfd of exactly the announced size.
  QList<CaptureFrame> layout{{"DP-1",QRectF(0,0,40,30),{},1,0,{}},{"DP-2",QRectF(40,0,20,15),{},1,0,{}}};
  auto pixels=layout;pixels[0].pixels=QImage(80,60,QImage::Format_RGB32);pixels[0].pixels.fill(Qt::red);pixels[0].density=2;pixels[0].nativeRect=QRect(0,0,80,60);
  pixels[1].pixels=QImage(20,15,QImage::Format_ARGB32_Premultiplied);pixels[1].pixels.fill(Qt::blue);pixels[1].nativeRect=QRect(80,0,20,15);
  Error error;auto frozen=waylandFrozenFrames(layout,pixels,error);QVERIFY(!error);QVERIFY(frozen.fd>=3);
  QVERIFY(::fcntl(frozen.fd,F_GETFD)&FD_CLOEXEC);
  auto received=layout;QVERIFY(waylandFrozenPixels(::dup(frozen.fd),frozen.frames,received,error));QVERIFY(!error);
  QCOMPARE(received[0].pixels.size(),QSize(80,60));QCOMPARE(received[0].pixels.pixelColor(10,10),QColor(Qt::red));QCOMPARE(received[0].density,2.0);QCOMPARE(received[0].nativeRect,QRect(0,0,80,60));
  QCOMPARE(received[1].pixels.pixelColor(5,5),QColor(Qt::blue));QCOMPARE(received[1].nativeRect,QRect(80,0,20,15));
  // The memfd cannot be written once sealed.
  QCOMPARE(::write(frozen.fd,"x",1),ssize_t(-1));
  // A wrong announced size, or an ordinary unsealed file, is refused.
  auto wrong=frozen.frames;auto row=wrong[1].toObject();row["width"]=21;wrong[1]=row;received=layout;QVERIFY(!waylandFrozenPixels(::dup(frozen.fd),wrong,received,error));QVERIFY(bool(error));
  QTemporaryFile file;QVERIFY(file.open());QByteArray bytes(80*60*4+20*15*4,'\0');QCOMPARE(file.write(bytes),qint64(bytes.size()));QVERIFY(file.flush());
  received=layout;QVERIFY(!waylandFrozenPixels(::dup(file.handle()),frozen.frames,received,error));QVERIFY(bool(error));
  ::close(frozen.fd);
  // Pixels must match the layout one to one.
  pixels.removeLast();QCOMPARE(waylandFrozenFrames(layout,pixels,error).fd,-1);QVERIFY(bool(error));
 }
 void invalidLayoutIsRejected() {
  for(int kind=0;kind<5;++kind) {
   auto f=frames();
   if(kind==0) f[1].identity=f[0].identity;
   if(kind==1) f[0].logicalRect.setWidth(0);
   if(kind==2) f[0].logicalRect.setX(std::numeric_limits<double>::infinity());
   if(kind==3) f[0].pixels=QImage(1,1,QImage::Format_ARGB32);
   if(kind==4) f[0].rotation=45;
   Error e;QVERIFY(waylandRegionLayout(f,e).isEmpty());QCOMPARE(e.code,QString("capture_geometry"));
  }
  Error e;auto encoded=waylandRegionLayout(frames(),e);auto row=encoded[0].toObject();row["pixels"]="forbidden";encoded[0]=row;
  QVERIFY(waylandRegionLayout(encoded,e).isEmpty());QVERIFY(e);
 }
 void dragEdgesAreHalfOpen_data() {
  // KWin 6.6.6 positions for real tablet drags (#333). The lab's ceil(x*32768/w)
  // ticks land just past each edge; the extent-1 mapping lands 0.7 px inside the
  // end pixel, which nearest-edge rounding had turned into one extra pixel.
  QTest::addColumn<QPointF>("press");QTest::addColumn<QPointF>("release");QTest::addColumn<QRectF>("expected");
  QTest::newRow("lab-1120x680")<<QPointF(400.019531,200.027344)<<QPointF(1520.039062,880.003906)<<QRectF(400,200,1120,680);
  QTest::newRow("extent-1-1120x680")<<QPointF(400.195312,200.160156)<<QPointF(1520.742188,880.761719)<<QRectF(400,200,1120,680);
  QTest::newRow("extent-1-80x60")<<QPointF(400.195312,200.160156)<<QPointF(480.234375,260.210938)<<QRectF(400,200,80,60);
  QTest::newRow("upward-left")<<QPointF(480.7,260.9)<<QPointF(400.2,200.1)<<QRectF(400,200,80,60);
  QTest::newRow("exact-integers")<<QPointF(0,0)<<QPointF(1920,1080)<<QRectF(0,0,1920,1080);
  // QEMU's VNC scaling lands just below each edge (measured on KWin 6.6.6): the
  // hotspot is in the pixel before it, so the rectangle moves up-left by one
  // pixel and keeps its size, as the GNOME extension's Math.floor selects.
  QTest::newRow("vnc-below-edges")<<QPointF(149.941406,99.964844)<<QPointF(1129.921875,699.949219)<<QRectF(149,99,980,600);
 }
 void edgeIsThePixelUnderTheHotspot_data() {
  QTest::addColumn<qreal>("position");QTest::addColumn<qreal>("edge");
  QTest::newRow("x.0")<<qreal(400)<<qreal(400);
  QTest::newRow("x.004")<<qreal(400.00390625)<<qreal(400);
  QTest::newRow("x.5")<<qreal(400.5)<<qreal(400);
  QTest::newRow("x.99")<<qreal(399.99)<<qreal(399);
  QTest::newRow("wl_fixed-max-fraction")<<qreal(399+255.0/256)<<qreal(399);
  QTest::newRow("negative-x.5")<<qreal(-640.5)<<qreal(-641);
  QTest::newRow("negative-x.0")<<qreal(-640)<<qreal(-640);
 }
 void edgeIsThePixelUnderTheHotspot() {
  QFETCH(qreal,position);QFETCH(qreal,edge);
  QCOMPARE(waylandRegionEdge(QPointF(position,position)),QPointF(edge,edge));
 }
 void dragEdgesAreHalfOpen() {
  QFETCH(QPointF,press);QFETCH(QPointF,release);QFETCH(QRectF,expected);
  const QRectF selection=QRectF(waylandRegionEdge(press),waylandRegionEdge(release)).normalized();
  QCOMPARE(selection,expected);
  CaptureFrame frame;frame.identity="HDMI-A-1";frame.logicalRect=QRectF(0,0,1920,1080);frame.nativeRect=QRect(0,0,1920,1080);
  frame.pixels=QImage(1920,1080,QImage::Format_ARGB32);frame.pixels.fill(Qt::white);
  Error e;const auto image=composeOutputFrames({frame},selection,qint64(1)<<31,e);QVERIFY(!e);
  QCOMPARE(image.size(),expected.size().toSize());
 }
 void fractionalScaleKeepsLogicalSize_data() {
  QTest::addColumn<qreal>("scale");QTest::addColumn<QPointF>("press");QTest::addColumn<QPointF>("release");QTest::addColumn<QSize>("pixels");
  // Edges on the native grid scale exactly; otherwise composeFrames rounds the
  // native boundaries outwards, adding at most one native pixel per axis.
  QTest::newRow("1.5-even")<<qreal(1.5)<<QPointF(400.4,200.3)<<QPointF(480.6,260.8)<<QSize(120,90);
  QTest::newRow("1.5-odd")<<qreal(1.5)<<QPointF(401.4,201.3)<<QPointF(481.6,261.8)<<QSize(121,91);
  QTest::newRow("1.25-aligned")<<qreal(1.25)<<QPointF(400.9,200.9)<<QPointF(480.9,260.9)<<QSize(100,75);
  QTest::newRow("1.25-1120x680")<<qreal(1.25)<<QPointF(400.7,200.2)<<QPointF(1520.7,880.6)<<QSize(1400,850);
 }
 void fractionalScaleKeepsLogicalSize() {
  QFETCH(qreal,scale);QFETCH(QPointF,press);QFETCH(QPointF,release);QFETCH(QSize,pixels);
  const QSize native(qRound(1536*scale),qRound(864*scale));
  CaptureFrame frame;frame.identity="HDMI-A-1";frame.logicalRect=QRectF(0,0,1536,864);frame.nativeRect=QRect(QPoint(0,0),native);frame.density=scale;
  frame.pixels=QImage(native,QImage::Format_ARGB32);frame.pixels.fill(Qt::white);
  const QRectF selection=QRectF(waylandRegionEdge(press),waylandRegionEdge(release)).normalized();
  Error e;const auto image=composeOutputFrames({frame},selection,qint64(1)<<31,e);QVERIFY(!e);
  QCOMPARE(image.size(),pixels);
 }
 void invalidSelectionIsRejected() {
  for(const auto& rectangle:{QRectF(0,0,0,20),QRectF(900,0,20,20),QRectF(-700,0,100,20),
                            QRectF(0,std::numeric_limits<double>::quiet_NaN(),20,20)}) {
   Error e;QVERIFY(waylandRegionRectangle(waylandRegionRectangle(rectangle),frames(),e).isEmpty());QVERIFY(e);
  }
 }
 void privatePeerExitGate_data() {
  QTest::addColumn<QByteArray>("mode");QTest::addColumn<bool>("success");
  QTest::newRow("normal-exit-after-result")<<QByteArray("valid")<<true;
  // Accepted, then too slow to exit: the resident stops it and keeps the selection.
  QTest::newRow("no-exit")<<QByteArray("no-exit")<<true;
  for(const auto* mode:{"early-eof","wrong-build","stale-generation","outside","duplicate","nonzero-exit","crash","malformed"})
   QTest::newRow(mode)<<QByteArray(mode)<<false;
 }
 void privatePeerExitGate() {
  QFETCH(QByteArray,mode);QFETCH(bool,success);
  qputenv("PUTGD_TEST_KDE_REGION_HELPER",mode);
  WaylandRegionProcess process(QCoreApplication::applicationFilePath());int callbacks=0;QRectF result;Error error;
  process.start(frames(),[&](QRectF rect,Error e){QVERIFY(!process.busy());result=rect;error=e;++callbacks;});
  PUTGD_TRY_COMPARE(callbacks,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QCOMPARE(!bool(error),success);QCOMPARE(result.isEmpty(),!success);
  putgd::test::settle(40);PUTGD_TRY_COMPARE(callbacks,1);PUTGD_TRY_COMPARE(process.processId(),qint64(0));
  const auto exit=process.diagnostics()["lastExit"].toObject();
  QVERIFY(exit["processId"].toInteger()>0);QVERIFY(exit["startTicks"].toString().toULongLong()>0);
  if(success) { QVERIFY(!process.cleanupRequired());QVERIFY(exit["teardownCertified"].toBool()); if(mode=="no-exit")QVERIFY(exit["stoppedAfterAccept"].toBool());else{QCOMPARE(exit["code"].toInt(),0);QCOMPARE(exit["status"].toString(),QString("normal"));} }
 }
 void cancellationAndBusyAreBounded() {
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","wait-cancel");
  WaylandRegionProcess process(QCoreApplication::applicationFilePath());int cancelled=0,busy=0;
  process.start(frames(),[&](QRectF rect,Error e){QVERIFY(rect.isEmpty());QCOMPARE(e.code,QString("cancelled"));++cancelled;});
  process.start(frames(),[&](QRectF rect,Error e){QVERIFY(rect.isEmpty());QCOMPARE(e.code,QString("busy_selecting"));++busy;});
  QCOMPARE(busy,1);putgd::test::settle(30);process.cancel();process.cancel();PUTGD_TRY_COMPARE(cancelled,1);
  qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");QVERIFY(!process.busy());
  const auto exit=process.diagnostics()["lastExit"].toObject();
  QCOMPARE(exit["code"].toInt(),0);QCOMPARE(exit["status"].toString(),QString("normal"));
  QVERIFY(exit["teardownCertified"].toBool());QVERIFY(!process.cleanupRequired());
  QVERIFY(exit["processId"].toInteger()>0);QVERIFY(exit["startTicks"].toString().toULongLong()>0);
 }
 void terminalFramesCannotExtendShutdown_data() {
  QTest::addColumn<QByteArray>("mode");QTest::addColumn<QString>("expectedCode");
  QTest::newRow("terminal-flood")<<QByteArray("terminal-flood")<<QString("cancelled");
  QTest::newRow("mismatched-terminal")<<QByteArray("mismatched-terminal")<<QString("capture_protocol");
 }
 void terminalFramesCannotExtendShutdown() {
  QFETCH(QByteArray,mode);QFETCH(QString,expectedCode);qputenv("PUTGD_TEST_KDE_REGION_HELPER",mode);
  WaylandRegionProcess process(QCoreApplication::applicationFilePath());int callbacks=0;Error error;QElapsedTimer elapsed;elapsed.start();
  process.start(frames(),[&](QRectF rectangle,Error e){QVERIFY(rectangle.isEmpty());error=e;++callbacks;});
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(callbacks,1,4000);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QVERIFY2(elapsed.elapsed()<4000,"Repeated terminal frames postponed the shutdown bound");
  QCOMPARE(error.code,expectedCode);QVERIFY(!process.busy());QCOMPARE(process.processId(),qint64(0));
  putgd::test::settle(40);PUTGD_TRY_COMPARE(callbacks,1);
 }
 void abruptPreFenceExitBlocksFurtherSelection() {
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","crash-before-teardown");
  WaylandRegionProcess process(QCoreApplication::applicationFilePath());int completed=0;Error error;
  process.start(frames(),[&](QRectF r,Error e){QVERIFY(r.isEmpty());error=e;++completed;});
  PUTGD_TRY_COMPARE(completed,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QCOMPARE(error.code,QString("capture_crashed"));QVERIFY(process.cleanupRequired());QVERIFY(!process.busy());
  QVERIFY(!process.diagnostics()["lastExit"].toObject()["teardownCertified"].toBool());
  process.start(frames(),[&](QRectF r,Error e){QVERIFY(r.isEmpty());QCOMPARE(e.code,QString("capture_cleanup_pending"));++completed;});
  QCOMPARE(completed,2);QCOMPARE(process.processId(),qint64(0));
 }
 void ownerDestructionCannotReenterCallback_data() {
  QTest::addColumn<bool>("explicitShutdown");
  QTest::newRow("explicit-idempotent-shutdown")<<true;
  QTest::newRow("active-owner-destructor")<<false;
 }
 void ownerDestructionCannotReenterCallback() {
  QFETCH(bool,explicitShutdown);qputenv("PUTGD_TEST_KDE_REGION_HELPER","wait-cancel");
  bool tearingDown=false;int callbacks=0,reentries=0;
  struct Owner {
   bool& tearingDown;WaylandRegionProcess process;
   Owner(bool& flag):tearingDown(flag),process(QCoreApplication::applicationFilePath()){}
   ~Owner(){tearingDown=true;}
  };
  auto owner=std::make_unique<Owner>(tearingDown);auto* raw=owner.get();
  owner->process.start(frames(),[&,raw](QRectF,Error){
   ++callbacks;
   // A callback during destruction would reenter its partially dying owner.
   if(tearingDown){++reentries;raw->process.cancel();}
  });
  PUTGD_TRY_VERIFY(owner->process.processId()>0);
  QPointer<QProcess> child=owner->process.findChild<QProcess*>();QVERIFY(child);
  if(explicitShutdown){
   owner->process.shutdown();owner->process.shutdown();
   QVERIFY(!owner->process.busy());QCOMPARE(owner->process.processId(),qint64(0));
   QCOMPARE(child->state(),QProcess::NotRunning);
  }
  owner.reset();QVERIFY(child.isNull());
  putgd::test::settle(40);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QVERIFY(tearingDown);QCOMPARE(callbacks,0);QCOMPARE(reentries,0);
 }
 void preparedSelectionWaitsForBegin() {
  // The selector runs ahead of the journal; its geometry is held until begin().
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","ok");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  int terminals=0,releases=0;
  auto ticket=process.prepare(frames(),{},{},[&](Error){++terminals;},[&]{++releases;});
  QVERIFY(process.busy());PUTGD_TRY_COMPARE(releases,1);QVERIFY(!process.busy());QCOMPARE(terminals,0);
  QRectF selected;Error error;int replies=0;
  process.begin(ticket,[&](QRectF rectangle,Error e){selected=rectangle;error=e;++replies;});
  qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QCOMPARE(replies,1);QVERIFY2(!error,qPrintable(error.message));QCOMPARE(selected,QRectF(-20,20,60,40));
  // A ticket delivers once.
  process.begin(ticket,[&](QRectF,Error e){error=e;++replies;});QCOMPARE(replies,2);QCOMPARE(error.code,QString("capture_protocol"));
 }
 void earlyDragIsHeldUntilTheHelperHasBegun() {
  // A drag caught before the selector had surfaces arrives in order, its moves merged.
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","pointer-relay");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  int ended=0;connect(&process,&WaylandRegionProcess::ended,this,[&]{++ended;});
  QRectF selected;Error error;int replies=0;
  process.start(frames(),[&](QRectF rectangle,Error e){selected=rectangle;error=e;++replies;});
  process.relayPointer("press",{10,20});process.relayPointer("move",{20,30});process.relayPointer("move",{30,40});process.relayPointer("release",{31,41});
  PUTGD_TRY_COMPARE(replies,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QVERIFY2(!error,qPrintable(error.message));QCOMPARE(selected,QRectF(-20,20,60,40));QCOMPARE(ended,1);
  // Nothing relayed once it is over.
  process.relayPointer("press",{1,1});QVERIFY(!process.busy());
 }
 void earlyDragWaitsForTheHelperToStart() {
  // Armed at the hotkey: a press before the helper exists is not dropped.
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","pointer-relay");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  process.relayPointer("press",{1,1});  // not armed: nothing to keep
  process.armPointerRelay();process.relayPointer("press",{10,20});process.relayPointer("move",{30,40});
  QRectF selected;Error error;int replies=0;
  process.start(frames(),[&](QRectF rectangle,Error e){selected=rectangle;error=e;++replies;});
  process.relayPointer("release",{31,41});
  PUTGD_TRY_COMPARE(replies,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QVERIFY2(!error,qPrintable(error.message));QCOMPARE(selected,QRectF(-20,20,60,40));
 }
 void keyboardWaitsForTheGrant() {
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","keyboard-grant");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  process.setDeferKeyboard(true);
  QRectF selected;Error error;int replies=0;
  process.start(frames(),[&](QRectF rectangle,Error e){selected=rectangle;error=e;++replies;});
  QVERIFY(!process.grantKeyboard(Qt::Key_Left,Qt::ShiftModifier));  // not before the helper has begun
  PUTGD_TRY_VERIFY(process.grantKeyboard(Qt::Key_Left,Qt::ShiftModifier));
  PUTGD_TRY_COMPARE(replies,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QVERIFY2(!error,qPrintable(error.message));QCOMPARE(selected,QRectF(-20,20,60,40));
 }
 void preparedSelectionDeliversThroughEarlyBegin() {
  // The durable continuation arrived first: the selection completes it directly.
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","ok");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  int terminals=0,releases=0,replies=0;QRectF selected;
  auto ticket=process.prepare(frames(),{},{},[&](Error){++terminals;},[&]{++releases;});
  process.begin(ticket,[&](QRectF rectangle,Error){selected=rectangle;++replies;});QCOMPARE(replies,0);
  PUTGD_TRY_COMPARE(replies,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QCOMPARE(releases,1);QCOMPARE(terminals,0);QCOMPARE(selected,QRectF(-20,20,60,40));
 }
 void preparedCancellationReportsTerminalMetadata() {
  // Esc before the journal finishes: the operation learns of it without a begin().
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","wait-cancel");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  int releases=0;Error terminal;
  auto ticket=process.prepare(frames(),{},{},[&](Error e){terminal=e;},[&]{++releases;});
  putgd::test::settle(100);process.cancel();PUTGD_TRY_COMPARE(releases,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QCOMPARE(terminal.code,QString("cancelled"));
  Error error;process.begin(ticket,[&](QRectF,Error e){error=e;});QCOMPARE(error.code,QString("cancelled"));
 }
 void droppedPreparationCancelsItsSelector() {
  // The journal failed: nothing will ever ask for this geometry.
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","wait-cancel");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  int releases=0;
  // A prepared continuation can die on a journal worker, not the session thread.
  {auto ticket=process.prepare(frames(),{},{},{},[&]{++releases;});PUTGD_VERIFY_STEADY(process.busy(),100);std::thread worker([ticket=std::move(ticket)]()mutable{ticket.reset();});worker.join();}
  PUTGD_TRY_COMPARE(releases,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");QVERIFY(!process.busy());
 }
 void busyPreparationFailsWithoutDisturbingTheSelector() {
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","wait-cancel");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  int firstReleases=0,secondReleases=0;Error second;
  auto first=process.prepare(frames(),{},{},{},[&]{++firstReleases;});
  auto other=process.prepare(frames(),{},{},[&](Error e){second=e;},[&]{++secondReleases;});
  QCOMPARE(second.code,QString("busy_selecting"));QCOMPARE(secondReleases,1);QVERIFY(process.busy());QCOMPARE(firstReleases,0);
  process.discard(first);PUTGD_TRY_COMPARE(firstReleases,1);qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
 }
 void prestartedHelperIsTakenOver() {
  // Started at the hotkey: the selection that follows uses that process, which
  // learns its nonce and generation only from the bootstrap sent now. Taken
  // over both before and after its start was reported.
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","ok");WaylandRegionProcess process(QCoreApplication::applicationFilePath());
  for(const bool settled:{false,true}) {
   process.prestart();QVERIFY(process.prestarted());QVERIFY(!process.busy());
   const auto early=process.prestartedProcessId();QVERIFY(early>0);
   if(settled)putgd::test::settle(300);
   QRectF selected;Error error;int replies=0;
   process.start(frames(),[&](QRectF rectangle,Error e){selected=rectangle;error=e;++replies;});
   QVERIFY(!process.prestarted());QCOMPARE(process.processId(),early);
   PUTGD_TRY_COMPARE(replies,1);QVERIFY2(!error,qPrintable(error.message));QCOMPARE(selected,QRectF(-20,20,60,40));
  }
  qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
 }
 void frozenSelectionAndShutdownStopThePrestartedHelper() {
  // Screenshot first hands its helper a memfd at spawn, so it starts its own;
  // a helper nothing took over never outlives its owner.
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","ok");
  {
   WaylandRegionProcess process(QCoreApplication::applicationFilePath());
   process.prestart();const auto early=process.prestartedProcessId();QVERIFY(early>0);
   QList<CaptureFrame> layout{{"DP-1",QRectF(0,0,40,30),{},1,0,{}}};auto pixels=layout;
   pixels[0].pixels=QImage(40,30,QImage::Format_RGB32);pixels[0].pixels.fill(Qt::red);pixels[0].nativeRect=QRect(0,0,40,30);
   Error error;int replies=0;
   process.start(layout,[&](QRectF,Error e){error=e;++replies;},{},pixels);
   QVERIFY(!process.prestarted());QVERIFY(process.processId()!=early);
   PUTGD_TRY_VERIFY(::kill(pid_t(early),0)!=0);
   PUTGD_TRY_COMPARE(replies,1);
  }
  qint64 left=0;
  {WaylandRegionProcess process(QCoreApplication::applicationFilePath());process.prestart();left=process.prestartedProcessId();QVERIFY(left>0);}
  qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");
  QCOMPARE(::kill(pid_t(left),0),-1);
 }
 void droppedPrestartThatFailsToStartIsFreed() {
  // A refused press drops its helper while it may still be starting; a start that
  // then fails reports an error, never finished, and must not leave its process behind.
  WaylandRegionProcess process("/does-not-exist-putgd-region");
  for(int i=0;i<3;++i){process.prestart();process.dropPrestart();}
  PUTGD_TRY_COMPARE(process.findChildren<QProcess*>().size(),qsizetype(0));
 }
 void missingHelperFailsOnce() {
  WaylandRegionProcess process("/does-not-exist-putgd-region");int callbacks=0;
  process.start(frames(),[&](QRectF r,Error e){QVERIFY(r.isEmpty());QCOMPARE(e.code,QString("capture_start_failed"));++callbacks;});
  PUTGD_TRY_COMPARE(callbacks,1);QVERIFY(!process.busy());putgd::test::settle(30);PUTGD_TRY_COMPARE(callbacks,1);
 }
};
int main(int argc,char** argv) {
 const auto mode=qEnvironmentVariable("PUTGD_TEST_KDE_REGION_HELPER");
 if(!mode.isEmpty()) return fixture(mode);
 QCoreApplication app(argc,argv);WaylandRegionControlTest test;return QTest::qExec(&test,argc,argv);
}
#include "test_wayland_region_control.moc"
