#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include "ui/NativeTray.h"
#include "ui/TrayController.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusVirtualObject>
#include <QScopeGuard>
#include <QTest>
using namespace putgd;using namespace putgd::test;

class PlasmaNoticeFixture final:public QDBusVirtualObject {
public:
 uint nextId=21;QList<uint> closedIds;
 QString introspect(const QString&)const override{return {};}
 bool handleMessage(const QDBusMessage& message,const QDBusConnection& connection)override{
  if(message.member()=="GetServerInformation")return connection.send(message.createReply(QVariantList{"Plasma","KDE","6.3.6","1.2"}));
  if(message.member()=="Notify")return connection.send(message.createReply(QVariantList{nextId++}));
  if(message.member()=="CloseNotification"){
   const uint id=message.arguments().value(0).toUInt();closedIds.append(id);
   connection.send(message.createReply());
   auto sig=QDBusMessage::createSignal("/org/freedesktop/Notifications","org.freedesktop.Notifications","NotificationClosed");
   sig<<id<<3u;return connection.send(sig);
  }
  return false;
 }
};

// A desktop whose selector needs no pixels, as on Plasma: what the picture is read from waits for the hold.
class HoldingSource final:public SourceAdapter {
public:
 bool holds=true,hidesBanners=false;int started=0,read=0;QElapsedTimer click;qint64 startedAt=-1;
 QJsonObject capabilities()const override{return {{"region",true},{"monitor",true},{"desktop",true}};}
 bool holdsPixels()const override{return holds;}
 bool hidesOwnBanners()const override{return hidesBanners;}
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> done)override{
  ++started;startedAt=click.elapsed();
  const auto picture=[this,done=std::move(done)]{++read;done({{},{"cancelled","Synthetic end",{}}});};
  if(pixelsHeld())afterHold(picture);else picture();
 }
 quint64 clipboardRevision()const override{return 0;}
 void cancelAcquisition()override{runHeldReads();}
 void copy(const CopyPayload&,std::function<void(Error)> done)override{done({});}
};
class TrayCapture final:public QObject {
 Q_OBJECT
private slots:
 // Plasma's own animation settings, not those of the machine that runs this.
 void initTestCase(){
  QVERIFY(home_.isValid());
  for(const char* name:{"HOME","XDG_CONFIG_HOME","XDG_CONFIG_DIRS"})qputenv(name,home_.path().toLocal8Bit());
 }
 void aCancelledCaptureDoesNotWaitForTheMenu(){
  HoldingSource source;source.click.start();source.holdPixels();QString code;
  source.acquire("region",{},[&code](PayloadResult result){code=result.error.code;});
  QCOMPARE(source.read,0);
  source.cancelAcquisition();QCOMPARE(code,QString("cancelled"));
  source.releasePixels();QCOMPARE(source.read,1);
 }
 // #3331: Plasma draws the tray menu and fades it out for half a second. The menu may not be in the picture, but
 // the selector doesn't have to wait for that.
 void aLiveRegionOpensBeforeTheMenuIsGone_data(){
  QTest::addColumn<QString>("action");QTest::addColumn<QString>("mode");QTest::addColumn<bool>("holds");QTest::addColumn<bool>("atOnce");
  QTest::newRow("live region")<<"region"<<"live"<<true<<true;
  QTest::newRow("screenshot first")<<"region"<<"screenshot_first"<<true<<false;
  QTest::newRow("whole monitor")<<"monitor"<<"live"<<true<<false;
  QTest::newRow("a desktop that cannot hold")<<"region"<<"live"<<false<<false;
 }
 void aLiveRegionOpensBeforeTheMenuIsGone(){
  QFETCH(QString,action);QFETCH(QString,mode);QFETCH(bool,holds);QFETCH(bool,atOnce);
  qputenv("XDG_CURRENT_DESKTOP","KDE");
  QTemporaryDir dir;ProviderRegistry registry;SettingsService settings(dir.filePath("config.json"),[&registry](auto id,auto value){return registry.validate(id,value);});
  auto document=configuration(dir.path(),true);auto preferences=document["preferences"].toObject();preferences["regionSelectionMode"]=mode;document["preferences"]=preferences;
  QVERIFY(settings.save(document,{}));
  HoldingSource source;source.holds=holds;
  OperationService operations(dir.filePath("data"),settings,registry,source);
  TrayController tray(operations,[](const QString&){},[]{});
  PUTGD_TRY_VERIFY(operations.ready());
  auto* native=tray.findChild<NativeTray*>();QVERIFY(native);
  emit native->menuShown(true);
  source.click.start();
  emit native->menuClosed();emit native->actionActivated(action,{});
  if(atOnce){PUTGD_TRY_COMPARE(source.started,1);QCOMPARE(source.read,0);}
  PUTGD_TRY_COMPARE(source.read,1);
  QVERIFY2(source.click.elapsed()>=400,qPrintable(QString::number(source.click.elapsed())));
  QVERIFY2(atOnce||source.startedAt>=400,qPrintable(QString::number(source.startedAt)));
  QCOMPARE(source.started,1);
  operations.shutdown();
 }
 // #3763: OperationService's banner gate runs only when the adapter does not hide banners itself,
 // and is skipped immediately when no recent routine banner is open or hidesOwnBanners is true.
 void captureBannerGateRespectsAdapterCapability(){
  QTemporaryDir dir;ProviderRegistry registry;SettingsService settings(dir.filePath("config.json"),[&registry](auto id,auto value){return registry.validate(id,value);});
  QVERIFY(settings.save(configuration(dir.path(),true),{}));
  HoldingSource source;source.holds=false;
  OperationService operations(dir.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  int gateCalls=0;
  std::function<void()> pendingGate;
  operations.setBannerGate([&](const QString& src,std::function<void()> ready){
   ++gateCalls;
   if(src=="desktop"){pendingGate=std::move(ready);return true;}
   return false;
  });

  // Adapter does NOT hide banners -> gate runs and holds acquisition until ready().
  source.hidesBanners=false;
  QString opId;
  operations.invoke("desktop",[&](Error err,QJsonObject res){QVERIFY(!err);opId=res["operationId"].toString();});
  PUTGD_TRY_COMPARE(gateCalls,1);
  QCOMPARE(source.started,0);
  QVERIFY(bool(pendingGate));
  std::exchange(pendingGate,{})();
  PUTGD_TRY_COMPARE(source.started,1);
  PUTGD_TRY_VERIFY(!operations.hasActiveCaptureOrSelection());

  // Adapter DOES hide banners -> gate is bypassed completely.
  source.hidesBanners=true;
  operations.invoke("desktop",[&](Error err,QJsonObject){QVERIFY(!err);});
  PUTGD_TRY_COMPARE(source.started,2);
  QCOMPARE(gateCalls,1);
  operations.shutdown();
 }
 // #3856: on KDE Plasma, dismissing put.gd's own open routine notice waits for KWin's popup fade
 // (not just one 34 ms frame), while captures with no notice or window captures wait 0 ms.
 void plasmaDismissOwnBannersWaitsForPopupFadeAndZeroWhenEmpty(){
  qputenv("XDG_CURRENT_DESKTOP","KDE");
  auto bus=QDBusConnection::connectToBus(QDBusConnection::SessionBus,"plasma-notice-test");
  PlasmaNoticeFixture desktop;
  const auto leave=qScopeGuard([&bus]{
   bus.unregisterService("org.freedesktop.Notifications");
   bus.unregisterObject("/org/freedesktop/Notifications");
   QDBusConnection::disconnectFromBus("plasma-notice-test");
  });
  QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications",&desktop)&&bus.registerService("org.freedesktop.Notifications"));
  QTemporaryDir dir;ProviderRegistry registry;SettingsService settings(dir.filePath("config.json"),[&registry](auto id,auto value){return registry.validate(id,value);});
  QVERIFY(settings.save(configuration(dir.path(),true),{}));
  HoldingSource source;source.holds=false;
  OperationService operations(dir.filePath("data"),settings,registry,source);
  TrayController tray(operations,[](const QString&){},[]{});
  operations.setBannerGate([&tray](const QString& src,std::function<void()> ready){return tray.dismissOwnBannersForCapture(src,std::move(ready));});
  PUTGD_TRY_VERIFY(operations.ready());
  auto* native=tray.findChild<NativeTray*>();QVERIFY(native);
  PUTGD_TRY_COMPARE(native->notificationServer(),QString("Plasma"));

  // 1. No notice open -> returns false immediately (zero wait, zero D-Bus CloseNotification).
  QCOMPARE(tray.dismissOwnBannersForCapture("desktop",[]{}),false);
  QVERIFY(desktop.closedIds.isEmpty());

  // 2. Open routine notice -> window capture is unaffected (0 wait, notice stays open).
  native->notify("Saved locally","Saved locally and copied to clipboard.",false,{},{});
  PUTGD_TRY_COMPARE(tray.openNotificationIds(),QList<uint>{21u});
  QCOMPARE(tray.dismissOwnBannersForCapture("window",[]{}),false);
  QVERIFY(desktop.closedIds.isEmpty());

  // 3. Desktop capture -> closes only id 21 and waits for KWin's popup fade (~518 ms, <= 600 ms).
  bool ready=false;QElapsedTimer wait;wait.start();
  QCOMPARE(tray.dismissOwnBannersForCapture("desktop",[&]{ready=true;}),true);
  PUTGD_TRY_VERIFY(ready);
  const qint64 elapsed=wait.elapsed();
  QCOMPARE(desktop.closedIds,QList<uint>{21u});
  QVERIFY2(elapsed>=470&&elapsed<=750,qPrintable(QString("Plasma banner fade wait was %1 ms").arg(elapsed)));

  // 4. Subsequent capture after the notice was closed -> returns false immediately (zero wait).
  QCOMPARE(tray.dismissOwnBannersForCapture("desktop",[]{}),false);

  // 5. Starting dismissal early (at hotkey arrival) overlaps KWin's fade with monitor/selector setup.
  native->notify("Saved locally","Third capture.",false,{},{});
  PUTGD_TRY_COMPARE(tray.openNotificationIds(),QList<uint>{22u});
  tray.beginOwnBannerDismissal("desktop");
  PUTGD_TRY_COMPARE(desktop.closedIds,(QList<uint>{21u,22u}));
  putgd::test::settle(250);
  bool overlapReady=false;QElapsedTimer overlapWait;overlapWait.start();
  const bool delayed=tray.dismissOwnBannersForCapture("desktop",[&]{overlapReady=true;});
  PUTGD_TRY_VERIFY(overlapReady);
  QVERIFY(delayed);
  QVERIFY2(overlapWait.elapsed()<420,qPrintable(QString("Remaining wait after 250 ms overlap was %1 ms").arg(overlapWait.elapsed())));
  operations.shutdown();
 }
 // #3884: the dbusmenu virtual object serves rotated subpaths for xapp-sn-watcher's
 // NewMenu reload, while non-xapp hosts stay untouched by closeMenu().
 void nativeTrayMenuSubPathAndNonXappCloseNoOp(){
  auto serverBus=QDBusConnection::connectToBus(QDBusConnection::SessionBus,"tray-subpath-server");
  auto clientBus=QDBusConnection::connectToBus(QDBusConnection::SessionBus,"tray-subpath-client");
  const auto leave=qScopeGuard([&]{
   QDBusConnection::disconnectFromBus("tray-subpath-client");
   QDBusConnection::disconnectFromBus("tray-subpath-server");
  });
  NativeTray tray(serverBus);
  QCOMPARE(tray.closeMenu(),false);
  auto findItem=[&]{
   QString found;
   auto call=QDBusMessage::createMethodCall("org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","ListNames");
   const auto reply=clientBus.call(call);
   for(const auto& name:reply.arguments().value(0).toStringList())
    if(name.startsWith("org.kde.StatusNotifierItem.putgd_")){found=name;break;}
   return found;
  };
  QString service;
  PUTGD_TRY_VERIFY(!(service=findItem()).isEmpty());
  for(const char* path:{"/Menu","/Menu/1"}){
   auto layout=QDBusMessage::createMethodCall(service,path,"com.canonical.dbusmenu","GetLayout");
   layout<<0<<-1<<QStringList{};
   QDBusPendingCallWatcher watcher(clientBus.asyncCall(layout,2000));
   PUTGD_TRY_VERIFY(watcher.isFinished());
   QCOMPARE(watcher.reply().type(),QDBusMessage::ReplyMessage);
  }
 }
private:
 QTemporaryDir home_;
};
QTEST_GUILESS_MAIN(TrayCapture)
#include "test_tray_capture.moc"
