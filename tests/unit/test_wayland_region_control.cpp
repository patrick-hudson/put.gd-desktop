#include "platform/wayland/RegionProcess.h"
#include "platform/CountdownProcess.h"
#include "platform/wayland/CaptureCompose.h"
#include "platform/wayland/RegionProtocol.h"
#include <QScopeGuard>
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <chrono>
#include <iostream>
#include <limits>
#include <memory>
#include <thread>
#include <algorithm>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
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
 void appearanceReachesColdAndPrestartedHelpers() {
  qputenv("PUTGD_TEST_KDE_REGION_HELPER","appearance-light");
  const auto cleanup=qScopeGuard([]{qunsetenv("PUTGD_TEST_KDE_REGION_HELPER");});
  for(bool warm:{false,true}){
   WaylandRegionProcess process(QCoreApplication::applicationFilePath());
   if(warm)process.prestart();
   bool done=false;Error failure;
   process.start(frames(),[&](QRectF,Error error){failure=error;done=true;},{},{},{{"scheme","light"}});
   PUTGD_TRY_VERIFY(done);
   QVERIFY2(!failure,qPrintable(failure.code));
  }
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
 void invalidSelectionIsRejected() {
  for(const auto& rectangle:{QRectF(0,0,0,20),QRectF(900,0,20,20),QRectF(-700,0,100,20),
                            QRectF(0,std::numeric_limits<double>::quiet_NaN(),20,20)}) {
   Error e;QVERIFY(waylandRegionRectangle(waylandRegionRectangle(rectangle),frames(),e).isEmpty());QVERIFY(e);
  }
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
 // #2934: the countdown shows on the monitor the adapter finds the pointer on. A lookup that never answers leaves the
 // monitor to the compositor, and a cancel during the lookup starts no countdown.
 void countdownShowsOnTheLocatedMonitor(){
  QTemporaryDir dir;QFile helper(dir.filePath("helper"));QVERIFY(helper.open(QIODevice::WriteOnly));
  helper.write("#!/bin/sh\nprintf '%s|' \"$#\" \"$5\" >> \"$0.seen\"\n");helper.close();QVERIFY(helper.setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
  const auto seen=[&]{QFile file(helper.fileName()+".seen");return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();};
  CountdownProcess countdown(helper.fileName());int answers=0;Error error;const auto reply=[&](Error e){++answers;error=e;};
  countdown.start(3,{},reply,[](auto answer){answer("DP-2");answer("DP-3");});
  PUTGD_TRY_COMPARE(answers,1);QVERIFY(!error);QCOMPARE(seen(),QByteArray("5|DP-2|"));
  countdown.start(3,{},reply,[](auto){});QVERIFY(countdown.busy());
  PUTGD_TRY_COMPARE(answers,2);QVERIFY(!error);QCOMPARE(seen(),QByteArray("5|DP-2|4||"));
  std::function<void(const QString&)> late;countdown.start(3,{},reply,[&](auto answer){late=answer;});countdown.cancel();
  PUTGD_TRY_COMPARE(answers,3);QCOMPARE(error.code,QString("cancelled"));late("DP-2");QVERIFY(!countdown.busy());QCOMPARE(answers,3);
 }
};
int main(int argc,char** argv) {
 const auto mode=qEnvironmentVariable("PUTGD_TEST_KDE_REGION_HELPER");
 if(!mode.isEmpty()) return fixture(mode);
 QCoreApplication app(argc,argv);WaylandRegionControlTest test;return QTest::qExec(&test,argc,argv);
}
#include "test_wayland_region_control.moc"
