#include "platform/x11/NativeRegionOverlay.h"
#include "platform/x11/X11Capture.h"
#include "fixtures/Waits.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QGuiApplication>
#include <QScopeGuard>
#include <QTest>
#include <QThread>
using namespace putgd;
using Listener=std::pair<QString,QString>;

// The desktop's accessibility bus and registry with a screen reader on, on the test's own bus. In its own
// thread: Qt's bridge asks both with blocking calls from the main thread.
class AccessibilityBus final:public QDBusVirtualObject {
 Q_OBJECT
public:
 QString introspect(const QString&)const override{return {};}
 bool handleMessage(const QDBusMessage& message,const QDBusConnection& connection)override{
  const auto answer=[&](const QVariant& value){return connection.send(message.createReply(value));};
  if(message.member()=="Get")return answer(QVariant::fromValue(QDBusVariant(true)));
  if(message.member()=="GetAddress")return answer(qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS"));
  if(message.member()=="GetRegisteredEvents")return answer(QVariant::fromValue(QList<Listener>{{"screen.reader","Object:StateChanged:Focused"}}));
  return connection.send(message.createErrorReply(QDBusError::UnknownMethod,"Synthetic registry"));
 }
 Q_INVOKABLE bool start(){
  auto bus=QDBusConnection::connectToBus(QDBusConnection::SessionBus,"accessibility");
  return bus.registerVirtualObject("/org/a11y",this,QDBusConnection::SubPath)&&bus.registerService("org.a11y.atspi.Registry")&&bus.registerService("org.a11y.Bus")
   &&bus.connect({},{},"org.a11y.atspi.Event.Object","StateChanged",this,SLOT(stateChanged(QDBusMessage)));
 }
signals:
 void focused(const QString& service,const QString& path);
private slots:
 void stateChanged(const QDBusMessage& message){if(message.arguments().value(0)=="focused"&&message.arguments().value(1).toInt()==1)emit focused(message.service(),message.path());}
};
class X11SelectorAccessibility final:public QObject {
 Q_OBJECT
private slots:
 // The bridge starts with the selector's first event and connects later. That event was lost, and no other came.
 void theSelectorIsAnnounced(){
  qDBusRegisterMetaType<Listener>();qDBusRegisterMetaType<QList<Listener>>();
  QThread thread;AccessibilityBus desktop;QString service,path;
  connect(&desktop,&AccessibilityBus::focused,this,[&](const QString& from,const QString& object){service=from;path=object;});
  desktop.moveToThread(&thread);thread.start();
  const auto stop=qScopeGuard([&]{QMetaObject::invokeMethod(&desktop,[&]{desktop.moveToThread(qApp->thread());},Qt::BlockingQueuedConnection);thread.quit();thread.wait();});
  bool started=false;QVERIFY(QMetaObject::invokeMethod(&desktop,"start",Qt::BlockingQueuedConnection,Q_RETURN_ARG(bool,started)));QVERIFY(started);

  X11Capture capture;Error error;const auto frozen=capture.freeze("region",error);QVERIFY2(!error,qPrintable(error.message));
  NativeRegionOverlay selector(frozen.layout);
  selector.start();
  PUTGD_TRY_VERIFY(!path.isEmpty());

  auto ask=QDBusMessage::createMethodCall(service,path,"org.freedesktop.DBus.Properties","Get");ask<<QString("org.a11y.atspi.Accessible")<<QString("Name");
  QDBusPendingCallWatcher answer(QDBusConnection::sessionBus().asyncCall(ask));
  PUTGD_TRY_VERIFY(answer.isFinished());
  QCOMPARE(QDBusPendingReply<QDBusVariant>(answer).value().variant().toString(),QString("Capture region"));
 }
};
QTEST_MAIN(X11SelectorAccessibility)
#include "test_x11_selector_accessibility.moc"
