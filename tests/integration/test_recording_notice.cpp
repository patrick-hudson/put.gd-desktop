#include "fixtures/U2Fixtures.h"
#include "fixtures/FakeRecordingBackend.h"
#include "fixtures/Waits.h"
#include "ui/NativeTray.h"
#include "ui/TrayController.h"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QScopeGuard>
#include <QTest>
using namespace putgd;using namespace putgd::test;

// The desktop's notification server: what it shows now, in order.
class Notifications final:public QDBusVirtualObject {
public:
 struct Shown {uint id;QString title,message;QStringList actions;};
 QList<Shown> shown;uint last=0;
 QString introspect(const QString&) const override {return {};}
 bool handleMessage(const QDBusMessage& message,const QDBusConnection& connection) override {
  const auto args=message.arguments();
  if(message.member()=="GetServerInformation")return connection.send(message.createReply(QVariantList{"gnome-shell","","",""}));
  if(message.member()=="Notify"){shown.append({++last,args.value(3).toString(),args.value(4).toString(),args.value(5).toStringList()});return connection.send(message.createReply(QVariantList{last}));}
  if(message.member()=="CloseNotification"){
   const uint id=args.value(0).toUInt();shown.removeIf([id](const Shown& n){return n.id==id;});
   auto closed=QDBusMessage::createSignal("/org/freedesktop/Notifications","org.freedesktop.Notifications","NotificationClosed");closed<<id<<3u;
   return connection.send(message.createReply())&&connection.send(closed);
  }
  return false;
 }
};
class RecordingNoticeTest final:public QObject {
 Q_OBJECT
private slots:
 // #3156: GNOME and Plasma keep the review window behind the one in use when the recording shortcut asks for it.
 void aRecordingKeptBehindIsAnnouncedOnceWithShow(){
  auto bus=QDBusConnection::connectToBus(QDBusConnection::SessionBus,"desktop");
  Notifications desktop;
  QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications",&desktop)&&bus.registerService("org.freedesktop.Notifications"));
  QTemporaryDir dir;ProviderRegistry registry;SettingsService settings(dir.filePath("config.json"),[&registry](auto id,auto value){return registry.validate(id,value);});Source source;
  QVERIFY(settings.save(configuration(dir.path(),true),{}));
  OperationService operations(dir.filePath("data"),settings,registry,source);
  auto fake=std::make_unique<FakeRecordingBackend>();auto* backend=fake.get();operations.setRecordingBackend(std::move(fake));
  QList<QPair<QString,QString>> openedViews;
  TrayController tray(operations,[&](const QString& view,const QString& token){openedViews.append({view,token});},[]{});
  PUTGD_TRY_VERIFY(operations.ready());
  auto& recording=operations.recording();
  const auto step=[&](const char* command,QJsonObject params){if(recording.active())params["id"]=recording.activeId();bool ok=false;recording.command(command,params,[&ok](Error error,QJsonObject){ok=!error;});return waitFor([&]{return ok;});};
  QVERIFY(step("prepare",{{"target",QJsonObject{{"kind","region"},{"rect",QJsonArray{100,100,1280,720}}}},{"format","mp4"}}));
  QVERIFY(step("start",{})&&step("stop",{}));PUTGD_TRY_VERIFY(recording.reviewing());
  const auto id=recording.activeId();
  const auto behind=[&](bool value){backend->sink({{"id",id},{"event","reviewBehind"},{"behind",value}});};

  // The shortcut asks the helper to watch; a window that came forward is never announced.
  backend->log.clear();tray.invokeShortcut(Settings::recordingActionName());
  PUTGD_TRY_VERIFY(backend->log.contains("raise"));
  QVERIFY(backend->lastControlParams["watch"].toBool());QVERIFY(!backend->lastControlParams.contains("activationToken"));
  QVERIFY(desktop.shown.isEmpty());

  behind(true);PUTGD_TRY_COMPARE(desktop.shown.size(),1);
  QCOMPARE(desktop.shown.first().title,QString("Recording"));QCOMPARE(desktop.shown.first().message,QString("Your recording is waiting for review."));
  QCOMPARE(desktop.shown.first().actions,(QStringList{"show-recording","Show","default","Show"}));
  // Pressed again: the new notice takes the first one's place. Twice at once: the first is closed when its id arrives.
  behind(true);PUTGD_TRY_COMPARE(desktop.last,2u);PUTGD_TRY_COMPARE(desktop.shown.size(),1);
  behind(true);behind(true);PUTGD_TRY_COMPARE(desktop.last,4u);PUTGD_TRY_COMPARE(desktop.shown.size(),1);QCOMPARE(desktop.shown.first().id,4u);
  PUTGD_TRY_VERIFY(tray.openNotificationIds().contains(4u));

  // Show hands the desktop's permission to the helper, and a follow-up default click for the same id does not fire twice.
  backend->log.clear();
  for(const auto& [name,value]:{std::pair{"ActivationToken","synthetic-token"},std::pair{"ActionInvoked","show-recording"},std::pair{"ActionInvoked","default"}}){
   auto signal=QDBusMessage::createSignal("/org/freedesktop/Notifications","org.freedesktop.Notifications",name);signal<<4u<<QString(value);QVERIFY(bus.send(signal));
  }
  PUTGD_TRY_VERIFY(backend->log.contains("raise"));
  QCOMPARE(backend->lastControlParams["activationToken"].toString(),QString("synthetic-token"));
  PUTGD_COMPARE_STEADY(backend->log.count("raise"),1,150);

  // A plain click on the notification itself ("default") brings the waiting recording forward once.
  desktop.shown.clear();
  behind(true);PUTGD_TRY_COMPARE(desktop.shown.size(),1);
  const uint clickId=desktop.shown.first().id;
  PUTGD_TRY_VERIFY(tray.openNotificationIds().contains(clickId));
  backend->log.clear();
  for(const auto& [name,value]:{std::pair{"ActivationToken","click-token"},std::pair{"ActionInvoked","default"},std::pair{"ActionInvoked","show-recording"}}){
   auto signal=QDBusMessage::createSignal("/org/freedesktop/Notifications","org.freedesktop.Notifications",name);signal<<clickId<<QString(value);QVERIFY(bus.send(signal));
  }
  PUTGD_TRY_VERIFY(backend->log.contains("raise"));
  QCOMPARE(backend->lastControlParams["activationToken"].toString(),QString("click-token"));
  PUTGD_COMPARE_STEADY(backend->log.count("raise"),1,150);

  // X11 hands no permission with a press: put.gd makes one, and the desktop's own still goes first (#3536).
  // Hyprland uses the same generator for hotkeys and tokenless clicks, never for views opened by themselves (#3550).
  tray.setActivationTokens([]{return QString("made-token");});
  for(const auto& [given,used]:{std::pair{"","made-token"},std::pair{"synthetic-token","synthetic-token"}}){
   backend->log.clear();tray.invokeShortcut(Settings::recordingActionName(),given);
   PUTGD_TRY_VERIFY(backend->log.contains("raise"));QCOMPARE(backend->lastControlParams["activationToken"].toString(),QString(used));
  }
  // A Show click with no desktop token still gets the generated marker.
  desktop.shown.clear();
  behind(true);PUTGD_TRY_COMPARE(desktop.shown.size(),1);
  backend->log.clear();
  {auto signal=QDBusMessage::createSignal("/org/freedesktop/Notifications","org.freedesktop.Notifications","ActionInvoked");signal<<desktop.shown.first().id<<QString("show-recording");QVERIFY(bus.send(signal));}
  PUTGD_TRY_VERIFY(backend->log.contains("raise"));
  QCOMPARE(backend->lastControlParams["activationToken"].toString(),QString("made-token"));
  // A view opened by itself (not a click or hotkey) carries no activation token, even with a generator installed.
  tray.setPageDraft({{"rows",1}});
  // Without forViews (X11), a hotkey opening a view does not call the generator.
  openedViews.clear();tray.invokeShortcut(Settings::albumActionName());
  QCOMPARE(openedViews.size(),1);QCOMPARE(openedViews.first().first,QString("page"));QVERIFY(openedViews.first().second.isEmpty());
  // With forViews (Hyprland), a hotkey opening a view carries the marker, while a view opened by itself still carries none.
  tray.setActivationTokens([]{return QString("made-token");},true);
  openedViews.clear();tray.showHistory();
  QCOMPARE(openedViews.size(),1);QCOMPARE(openedViews.first().first,QString("history"));QVERIFY(openedViews.first().second.isEmpty());
  openedViews.clear();tray.invokeShortcut(Settings::albumActionName());
  QCOMPARE(openedViews.size(),1);QCOMPARE(openedViews.first().first,QString("page"));QCOMPARE(openedViews.first().second,QString("made-token"));
  // Gone once the window comes forward, and once the recording is discarded.
  desktop.shown.clear();
  behind(true);PUTGD_TRY_COMPARE(desktop.shown.size(),1);behind(false);PUTGD_TRY_VERIFY(desktop.shown.isEmpty());
  behind(true);PUTGD_TRY_COMPARE(desktop.shown.size(),1);QVERIFY(step("cancel",{}));PUTGD_TRY_VERIFY(desktop.shown.isEmpty());

  bus.unregisterObject("/org/freedesktop/Notifications");QDBusConnection::disconnectFromBus("desktop");
 }
 // #3828: "Review before uploading" offers a default click action (for servers like mako that draw no buttons)
 // that dispatches show-sensitive once and never fires twice if both button and default arrive.
 void sensitivePromptNoticeBringsPromptForwardOnClick(){
  auto bus=QDBusConnection::connectToBus(QDBusConnection::SessionBus,"desktop-sensitive");
  Notifications desktop;
  const auto leave=qScopeGuard([&bus]{
   bus.unregisterService("org.freedesktop.Notifications");
   bus.unregisterObject("/org/freedesktop/Notifications");
   QDBusConnection::disconnectFromBus("desktop-sensitive");
  });
  QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications",&desktop)&&bus.registerService("org.freedesktop.Notifications"));
  QTemporaryDir dir;ProviderRegistry registry;SettingsService settings(dir.filePath("config.json"),[&registry](auto id,auto value){return registry.validate(id,value);});Source source;
  QVERIFY(settings.save(configuration(dir.path(),true),{}));
  OperationService operations(dir.filePath("data"),settings,registry,source);
  TrayController tray(operations,[](const QString&,const QString&){},[]{});
  PUTGD_TRY_VERIFY(operations.ready());
  auto* native=tray.findChild<NativeTray*>();QVERIFY(native);
  struct Received {QString key,value,token;};
  QList<Received> received;
  connect(native,&NativeTray::notificationAction,this,[&](const QString& key,const QString& value,const QString& token){
   received.append({key,value,token});
  });
  int generatedTokens=0;
  tray.setActivationTokens([&]{++generatedTokens;return QString("made-token");},true);
  const auto send=[&](const char* member,uint id,const QString& arg){
   auto signal=QDBusMessage::createSignal("/org/freedesktop/Notifications","org.freedesktop.Notifications",member);
   signal<<id<<arg;return bus.send(signal);
  };

  // Plain click ("default") with no desktop token (as on mako): dispatches show-sensitive once and generates a token.
  emit operations.sensitivePromptShown("op-sensitive-1");
  PUTGD_TRY_COMPARE(desktop.shown.size(),1);
  QCOMPARE(desktop.shown.first().title,QString("Review before uploading"));
  QCOMPARE(desktop.shown.first().actions,(QStringList{"show-sensitive","Show","default","Show"}));
  const uint firstId=desktop.shown.first().id;
  PUTGD_TRY_VERIFY(tray.openNotificationIds().contains(firstId));
  QVERIFY(send("ActionInvoked",firstId,"default")&&send("ActionInvoked",firstId,"show-sensitive"));
  PUTGD_TRY_COMPARE(received.size(),1);
  QCOMPARE(received.last().key,QString("show-sensitive"));
  QCOMPARE(received.last().value,QString("op-sensitive-1"));
  QVERIFY(received.last().token.isEmpty());
  PUTGD_COMPARE_STEADY(received.size(),1,150);
  QCOMPARE(generatedTokens,1);

  // Plain click with a desktop ActivationToken forwards that token without generating one.
  desktop.shown.clear();
  emit operations.sensitivePromptShown("op-sensitive-2");
  PUTGD_TRY_COMPARE(desktop.shown.size(),1);
  const uint secondId=desktop.shown.first().id;
  PUTGD_TRY_VERIFY(tray.openNotificationIds().contains(secondId));
  QVERIFY(send("ActivationToken",secondId,"synthetic-token")&&send("ActionInvoked",secondId,"default")&&send("ActionInvoked",secondId,"show-sensitive"));
  PUTGD_TRY_COMPARE(received.size(),2);
  QCOMPARE(received.last().key,QString("show-sensitive"));
  QCOMPARE(received.last().value,QString("op-sensitive-2"));
  QCOMPARE(received.last().token,QString("synthetic-token"));
  PUTGD_COMPARE_STEADY(received.size(),2,150);
  QCOMPARE(generatedTokens,1);

  // Show button click followed by default on a desktop that draws buttons only dispatches once.
  desktop.shown.clear();
  emit operations.sensitivePromptShown("op-sensitive-3");
  PUTGD_TRY_COMPARE(desktop.shown.size(),1);
  const uint thirdId=desktop.shown.first().id;
  PUTGD_TRY_VERIFY(tray.openNotificationIds().contains(thirdId));
  QVERIFY(send("ActionInvoked",thirdId,"show-sensitive")&&send("ActionInvoked",thirdId,"default"));
  PUTGD_TRY_COMPARE(received.size(),3);
  QCOMPARE(received.last().key,QString("show-sensitive"));
  QCOMPARE(received.last().value,QString("op-sensitive-3"));
  PUTGD_COMPARE_STEADY(received.size(),3,150);
  QCOMPARE(generatedTokens,2);
  operations.shutdown();
 }
};
QTEST_GUILESS_MAIN(RecordingNoticeTest)
#include "test_recording_notice.moc"
