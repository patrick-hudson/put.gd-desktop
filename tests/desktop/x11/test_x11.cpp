#include "platform/x11/X11Shortcuts.h"
#include "platform/x11/X11SourceAdapter.h"
#include "platform/x11/X11Capture.h"
#include "platform/x11/NativeRegionOverlay.h"
#include "platform/x11/X11Reply.h"
#include "fixtures/Waits.h"
#include "fixtures/X11DesktopFixture.h"
#include <QDBusConnection>
#include <QTimer>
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
// Cinnamon on the disposable bus and display. A drawing reaches the screen only after
// its picture is written; until then the screen shows a window that has already closed.
class CinnamonFixture:public QObject {
 Q_OBJECT
 Q_CLASSINFO("D-Bus Interface","org.Cinnamon")
public:
 explicit CinnamonFixture(X11DesktopFixture& closed):closed_(closed),c_(closed.connection){
  root_=xcb_setup_roots_iterator(xcb_get_setup(c_)).data->root;leader_=xcb_generate_id(c_);
  xcb_create_window(c_,XCB_COPY_FROM_PARENT,leader_,root_,-10,-10,1,1,0,XCB_WINDOW_CLASS_INPUT_OUTPUT,XCB_COPY_FROM_PARENT,0,nullptr);
  const auto supporting=x11::internAtom(c_,"_NET_SUPPORTING_WM_CHECK");
  for(const auto window:{root_,leader_})xcb_change_property(c_,XCB_PROP_MODE_REPLACE,window,supporting,XCB_ATOM_WINDOW,32,1,&leader_);
  xcb_change_property(c_,XCB_PROP_MODE_REPLACE,leader_,x11::internAtom(c_,"_MUFFIN_VERSION"),x11::internAtom(c_,"UTF8_STRING"),8,5,"6.6.0");
  xcb_set_selection_owner(c_,leader_,x11::internAtom(c_,"_NET_WM_CM_S0"),XCB_CURRENT_TIME);closed_.inputFocus();
  auto bus=QDBusConnection::sessionBus();registered=bus.registerObject("/org/Cinnamon",this,QDBusConnection::ExportAllSlots)&&bus.registerService("org.Cinnamon");
 }
 ~CinnamonFixture(){
  auto bus=QDBusConnection::sessionBus();bus.unregisterService("org.Cinnamon");bus.unregisterObject("/org/Cinnamon");
  xcb_delete_property(c_,root_,x11::internAtom(c_,"_NET_SUPPORTING_WM_CHECK"));xcb_destroy_window(c_,leader_);closed_.inputFocus();
 }
 bool registered=false,draws=true;
public slots:
 void ScreenshotArea(bool,int,int,int width,int height,bool,const QString& path){
  if(!draws)return;
  QTimer::singleShot(0,this,[this,width,height,path]{
   if(drawn_){xcb_unmap_window(c_,closed_.window);closed_.inputFocus();}
   drawn_=true;QImage picture(width,height,QImage::Format_RGB32);picture.fill(Qt::black);picture.save(path,"PNG");
  });
 }
private:
 X11DesktopFixture& closed_;xcb_connection_t* c_;xcb_window_t root_=0,leader_=0;bool drawn_=false;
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

 void desktopCaptureWaitsForCinnamonToDrawWithoutAClosedWindow() {
  X11DesktopFixture closed;CinnamonFixture cinnamon(closed);QVERIFY(cinnamon.registered);
  X11Capture screen;QVERIFY(screen.cinnamonCompositor());
  Error error;const auto target=screen.freeze("desktop",error);QVERIFY(!error);
  const QColor green(0,255,0);
  QCOMPARE(screen.frames(target,error).first().pixels.pixelColor(40,40),green);
  std::optional<PayloadResult> captured;X11SourceAdapter source;
  source.acquireFrozen(target,{},[&](PayloadResult result){captured=std::move(result);});
  PUTGD_TRY_VERIFY(captured);
  QVERIFY2(!captured->error,qPrintable(captured->error.message));
  QVERIFY(captured->payload.image.pixelColor(40,40)!=green);
 }
 void desktopCaptureGoesAheadWhenCinnamonDoesNotDraw() {
  X11DesktopFixture window;CinnamonFixture cinnamon(window);QVERIFY(cinnamon.registered);cinnamon.draws=false;
  X11Capture screen;Error error;const auto target=screen.freeze("desktop",error);QVERIFY(!error);
  std::optional<PayloadResult> captured;X11SourceAdapter source;
  source.acquireFrozen(target,{},[&](PayloadResult result){captured=std::move(result);});
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(captured,5000);
  QVERIFY2(!captured->error,qPrintable(captured->error.message));
  QCOMPARE(captured->payload.image.pixelColor(40,40),QColor(0,255,0));
 }

 void activationDuringRegionSelection() {
  X11DesktopFixture other,desktop;
  auto* c=desktop.connection;
  const auto root=xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
  const auto active=x11::internAtom(c,"_NET_ACTIVE_WINDOW");
  auto announce=[&](xcb_window_t window){
   xcb_change_property(c,XCB_PROP_MODE_REPLACE,root,active,XCB_ATOM_WINDOW,32,1,&window);
  };
  announce(desktop.window);
  QCOMPARE(desktop.inputFocus(),desktop.window);
  X11Capture capture;Error error;
  const auto frozen=capture.freeze("window",error);
  QVERIFY(!error);
  QCOMPARE(frozen.window,desktop.window);
  NativeRegionOverlay selector(frozen.layout);
  bool ready=false;
  selector.setCursorObserver([&](int,int,int,int,const uint32_t*){ready=true;});
  QSignalSpy selected(&selector,&RegionSelector::selected);
  QStringList cancellations;
  connect(&selector,&RegionSelector::cancelled,this,[&](const Error& error){cancellations<<error.code;});
  selector.start();
  PUTGD_TRY_VERIFY(ready);

  // Focus a child, repeat the WM announcement and prove input still reaches
  // the selector by starting a drag after these events.
  const auto child=xcb_generate_id(c);
  xcb_create_window(c,XCB_COPY_FROM_PARENT,child,desktop.window,0,0,20,20,0,XCB_WINDOW_CLASS_INPUT_OUTPUT,XCB_COPY_FROM_PARENT,0,nullptr);
  xcb_map_window(c,child);
  xcb_set_input_focus(c,XCB_INPUT_FOCUS_POINTER_ROOT,child,XCB_CURRENT_TIME);
  announce(desktop.window);
  QCOMPARE(desktop.inputFocus(),child);
  xcb_test_fake_input(c,XCB_MOTION_NOTIFY,0,0,root,40,40,0);
  xcb_test_fake_input(c,XCB_BUTTON_PRESS,1,0,root,0,0,0);
  xcb_test_fake_input(c,XCB_MOTION_NOTIFY,0,0,root,120,100,0);
  xcb_flush(c);
  PUTGD_TRY_VERIFY(selector.stats().motions>=2);
  QVERIFY(cancellations.isEmpty());

  const uint32_t x=250;
  xcb_configure_window(c,other.window,XCB_CONFIG_WINDOW_X,&x);
  xcb_set_input_focus(c,XCB_INPUT_FOCUS_POINTER_ROOT,other.window,XCB_CURRENT_TIME);
  announce(other.window);
  QCOMPARE(desktop.inputFocus(),other.window);
  PUTGD_TRY_COMPARE(cancellations,QStringList{"cancelled"});
  xcb_test_fake_input(c,XCB_BUTTON_RELEASE,1,0,root,0,0,0);
  xcb_delete_property(c,root,active);
  QCOMPARE(desktop.inputFocus(),other.window);
  QCOMPARE(selected.size(),0);
  // A separate window request still crops to its original target.
  const auto frames=capture.frames(frozen,error);
  QCOMPARE(frames.size(),1);
  QCOMPARE(frames.first().nativeRect,frozen.nativeWindowRect);
  X11GrabbingClient next(true);
  QVERIFY(next.grabbed);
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
