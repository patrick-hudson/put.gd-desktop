#include "platform/x11/X11Shortcuts.h"
#include "platform/x11/X11SourceAdapter.h"
#include "platform/x11/X11Capture.h"
#include "platform/x11/NativeRegionOverlay.h"
#include "platform/x11/X11Reply.h"
#include "record/RaiseWatch.h"
#include "ui/WindowActivation.h"
#include "fixtures/Waits.h"
#include "fixtures/CinnamonFixture.h"
#include "fixtures/X11DesktopFixture.h"
#include <QDBusConnection>
#include <QScopeGuard>
#include <QTimer>
#include <QWidget>
#include <X11/keysym.h>
#include <future>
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

 // #3536: Cinnamon refuses a request that is older than the last key press in the window in use, and Qt takes the window
 // for focused all the same. This test is the window manager: it reads the request and says which window is active.
 void aRequestCarriesItsOwnTimeAndARefusalIsNoticed() {
  X11DesktopFixture desktop;auto* c=desktop.connection;const auto root=xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
  const auto active=x11::internAtom(c,"_NET_ACTIVE_WINDOW"),supported=x11::internAtom(c,"_NET_SUPPORTED");
  const auto inUse=[&](xcb_window_t window){xcb_change_property(c,XCB_PROP_MODE_REPLACE,root,active,XCB_ATOM_WINDOW,32,1,&window);xcb_flush(c);desktop.inputFocus();};
  const auto leave=qScopeGuard([&]{xcb_delete_property(c,root,active);xcb_delete_property(c,root,supported);xcb_flush(c);desktop.inputFocus();});
  const uint32_t events=XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;xcb_change_window_attributes(c,root,XCB_CW_EVENT_MASK,&events);
  xcb_change_property(c,XCB_PROP_MODE_REPLACE,root,supported,XCB_ATOM_ATOM,32,1,&active);
  QWidget window;window.resize(60,40);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  inUse(desktop.window);
  QList<QPair<xcb_window_t,quint32>> asked;
  const auto requests=[&]{desktop.inputFocus();while(const auto event=x11::reply(xcb_poll_for_event(c)))if((event->response_type&127)==XCB_CLIENT_MESSAGE){const auto* m=reinterpret_cast<const xcb_client_message_event_t*>(event.get());if(m->type==active)asked.append({m->window,m->data.data32[1]});}return asked;};
  requests();asked.clear();

  const auto before=x11ActivationTime(X11Shortcuts::activationToken());QVERIFY(before);
  const auto token=X11Shortcuts::activationToken();const auto now=x11ActivationTime(token);QVERIFY(now&&*now>=*before);QVERIFY(validActivationToken(token));
  QList<bool> said;record::RaiseWatch watch([&said](bool behind){said<<behind;},50);
  putgd::activateWindow(&window,token);watch.watch();
  PUTGD_TRY_COMPARE(requests().size(),1);
  QCOMPARE(asked.first().first,xcb_window_t(window.winId()));QCOMPARE(asked.first().second,*now);
  // Refused: the other window stays the active one, whatever Qt says about this one.
  window.activateWindow();
  PUTGD_TRY_COMPARE(said,QList<bool>{true});QVERIFY(!putgd::hasActiveWindow());
  inUse(window.winId());
  PUTGD_TRY_COMPARE(said,(QList<bool>{true,false}));QVERIFY(putgd::hasActiveWindow());
  watch.watch();PUTGD_COMPARE_STEADY(said.size(),2,200);
 }

 // #3884: while another client holds the X11 grab (such as an open menu),
 // NativeRegionOverlay must not draw the "Drag to select" hint pill before
 // input is actually grabbed.
 void hintWaitsUntilSelectionOwnsInput() {
  X11DesktopFixture desktop;
  X11Capture capture;Error error;
  const auto baseline=capture.freeze("desktop",error);QVERIFY(!error);
  const auto frame=capture.frames(baseline,error).first();QVERIFY(!error);
  const QRect hintBox=regionHintBox(QRect(QPoint{},frame.logicalRect.size().toSize()),QFontMetrics(nativeRegionFont()),regionHint());
  QVERIFY(!hintBox.isEmpty());
  const QPoint sample=hintBox.center();
  const QColor beforePixel=frame.pixels.pixelColor(sample);

  X11GrabbingClient menu(true);QVERIFY(menu.grabbed);
  std::promise<void> gate;bool released=false;
  auto releaseGate=[&]{if(!released){released=true;gate.set_value();}};
  auto fonts=NativeRegionOverlay::preloadFonts(std::thread([f=gate.get_future()]()mutable{f.wait();}));
  const auto joinFonts=qScopeGuard([&]{releaseGate();if(fonts.joinable())fonts.join();});
  NativeRegionOverlay selector(baseline.layout);
  bool ready=false;
  selector.setCursorObserver([&](int,int,int,int,const uint32_t*){ready=true;});
  auto samplePixel=[&]{
   Error err;const auto snap=capture.freeze("desktop",err);
   return err?QColor{}:capture.frames(snap,err).first().pixels.pixelColor(sample);
  };
  selector.start();
  PUTGD_VERIFY_STEADY(!ready,100);
  releaseGate();
  if(fonts.joinable())fonts.join();
  PUTGD_VERIFY_STEADY(!ready&&samplePixel()==beforePixel,150);

  menu.release();
  PUTGD_TRY_VERIFY(ready);
  selector.cancel();
 }
};
QTEST_MAIN(X11Test)
#include "test_x11.moc"
