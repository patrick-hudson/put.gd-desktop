#include "platform/x11/X11Shortcuts.h"
#include "platform/x11/X11Capture.h"
#include "fixtures/Waits.h"
#include "fixtures/X11DesktopFixture.h"
#include <QDBusConnection>
#include <QWidget>
#include <X11/keysym.h>
using namespace putgd;
// A screen locker on the disposable bus that x11_isolated supplies (#341).
class ScreenSaverFixture:public QObject {
 Q_OBJECT
 Q_CLASSINFO("D-Bus Interface","org.freedesktop.ScreenSaver")
public:
 explicit ScreenSaverFixture(bool active):active(active){auto bus=QDBusConnection::sessionBus();registered=bus.registerObject("/org/freedesktop/ScreenSaver",this,QDBusConnection::ExportAllSlots)&&bus.registerService("org.freedesktop.ScreenSaver");}
 ~ScreenSaverFixture(){auto bus=QDBusConnection::sessionBus();if(registered)bus.unregisterService("org.freedesktop.ScreenSaver");bus.unregisterObject("/org/freedesktop/ScreenSaver");}
 bool active,registered=false;int calls=0;
public slots:
 bool GetActive(){++calls;return active;}
};
class X11Test:public QObject {
 Q_OBJECT
private slots:
 void residentWindowIsRejected() {
  QWidget window;window.resize(40,30);window.show();
  auto* c=xcb_connect(nullptr,nullptr);const auto root=xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
  auto* atom=xcb_intern_atom_reply(c,xcb_intern_atom(c,0,18,"_NET_ACTIVE_WINDOW"),nullptr);QVERIFY(atom);
  const xcb_window_t own=window.winId();xcb_change_property(c,XCB_PROP_MODE_REPLACE,root,atom->atom,XCB_ATOM_WINDOW,32,1,&own);xcb_flush(c);
  auto* sync=xcb_get_input_focus_reply(c,xcb_get_input_focus(c),nullptr);free(sync);
  X11Capture capture;Error error;capture.freeze("window",error);QCOMPARE(error.code,QString("capture_target"));
  xcb_delete_property(c,root,atom->atom);free(atom);xcb_disconnect(c);
 }

 void rawShortcutIsIgnoredWhileTheSessionIsLocked() {
  // A screen locker holds the keyboard too; the raw path must not capture
  // from a locked session (#341).
  X11DesktopFixture desktop;X11Shortcuts shortcuts;int activated=0;
  connect(&shortcuts,&X11Shortcuts::activated,this,[&](const QString&){++activated;});
  shortcuts.bind({{"region","Ctrl+Shift+1"}});QVERIFY(shortcuts.status()["region"].toObject()["bound"].toBool());
  ScreenSaverFixture saver(true);QVERIFY(saver.registered);
  X11GrabbingClient locker;QVERIFY(locker.grabbed);
  auto chord=[&]{desktop.key(XK_Control_L,true);desktop.key(XK_Shift_L,true);desktop.key(XK_1,true);desktop.key(XK_1,false);desktop.key(XK_Shift_L,false);desktop.key(XK_Control_L,false);desktop.inputFocus();};
  chord();
  PUTGD_TRY_COMPARE(shortcuts.keyPaths()["lastActivation"].toObject()["suppressed"].toString(),QString("session_locked"));
  QCOMPARE(activated,0);QVERIFY(saver.calls>=1);
  saver.active=false;chord();PUTGD_TRY_COMPARE(activated,1);
  QCOMPARE(shortcuts.keyPaths()["lastActivation"].toObject()["path"].toString(),QString("raw"));
  QVERIFY(!shortcuts.keyPaths()["lastActivation"].toObject().contains("suppressed"));
 }
};
QTEST_MAIN(X11Test)
#include "test_x11.moc"
