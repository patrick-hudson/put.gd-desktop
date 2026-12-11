#include "platform/x11/X11Clipboard.h"
#include "platform/x11/X11Shortcuts.h"
#include "platform/x11/X11Capture.h"
#include "platform/x11/X11SourceAdapter.h"
#include "platform/x11/CinnamonRegionCapture.h"
#include "platform/x11/X11CompositorSettle.h"
#include <QDBusConnection>
#include <QDBusContext>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QtTest>
#include <QClipboard>
#include <QGuiApplication>
#include <QTimer>
#include <QTemporaryDir>
#include <QFile>
#include <QBuffer>
#include <QUrl>
#include <QApplication>
#include <QKeySequence>
#include <QPaintEvent>
#include "ui/RegionOverlay.h"
#include "ui/RegionSelection.h"
#include "ui/SelectionOutline.h"
#include "../../fixtures/X11SelectionFixture.h"
#include "../../fixtures/X11DesktopFixture.h"
#include "../../fixtures/X11MappingBarrier.h"
#include <X11/keysym.h>
#include <xcb/xcb_keysyms.h>
#include <xcb/xcb.h>
#include <xcb/xtest.h>
#include <functional>
#include <unistd.h>
#include <utility>
#include "fixtures/Waits.h"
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
class RegionPaintProbe final:public QObject {
public:
 QRegion painted;int count=0;
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::Paint){painted+=static_cast<QPaintEvent*>(event)->region();++count;}return false;}
};
class TimerDeliveryProbe final:public QObject {
public:
 std::function<void()> beforeDelivery;
 bool eventFilter(QObject*,QEvent* event)override{
  if(event->type()==QEvent::Timer&&beforeDelivery){auto callback=std::exchange(beforeDelivery,{});callback();}
  return false;
 }
};
// This service runs only on the disposable bus supplied by x11_isolated.
// It proves native transport/lifetime contracts, not compositor behavior.
class CinnamonScreenshotFixture:public QObject,protected QDBusContext {
 Q_OBJECT
 Q_CLASSINFO("D-Bus Interface","org.Cinnamon")
public:
 enum Mode {Open,WrongSize,WideDepth,Malformed,ServiceError,Slow};
 explicit CinnamonScreenshotFixture(Mode mode=Open):mode(mode){auto bus=QDBusConnection::sessionBus();registered=bus.registerObject("/org/Cinnamon",this,QDBusConnection::ExportAllSlots)&&bus.registerService("org.Cinnamon");}
 ~CinnamonScreenshotFixture(){close();auto bus=QDBusConnection::sessionBus();if(registered)bus.unregisterService("org.Cinnamon");bus.unregisterObject("/org/Cinnamon");}
 void close(){output.reset();}
 Mode mode;bool registered=false;int requests=0;QString path;QRect rectangle;QList<QRect> rectangles;bool cursor=true,flash=true;std::unique_ptr<QFile> output;
public slots:
 void ScreenshotArea(bool includeCursor,int x,int y,int width,int height,bool includeFlash,const QString& filename){
  ++requests;path=filename;rectangle={x,y,width,height};rectangles.append(rectangle);cursor=includeCursor;flash=includeFlash;
  if(mode==ServiceError){sendErrorReply("org.Cinnamon.SyntheticFailure","arbitrary synthetic payload must stay private");return;}
  output=std::make_unique<QFile>(filename);if(!output->open(QIODevice::WriteOnly))return;
  if(mode==Malformed)output->write("incomplete native image");
  else if(mode==Slow){
   // Half the PNG now and the rest later, as a slow writer would.
   QBuffer png;png.open(QIODevice::WriteOnly);QImage image(width,height,QImage::Format_RGB32);image.fill(Qt::cyan);image.save(&png,"PNG");
   const auto bytes=png.data();output->write(bytes.left(bytes.size()/2));output->flush();
   QTimer::singleShot(400,this,[filename,rest=bytes.mid(bytes.size()/2)]{QFile file(filename);if(file.open(QIODevice::Append))file.write(rest);});
  }
  else{QImage image(width+(mode==WrongSize),height,mode==WideDepth?QImage::Format_RGBA64:QImage::Format_RGB32);image.fill(Qt::cyan);image.save(output.get(),"PNG");}
  output->flush(); // Complete bytes are present while the writer is still open.
 }
};
// Owns the compositing-manager selection and paints override-redirect "scene"
// windows, standing in for a compositor's delayed presentation. Xvfb has no
// compositor; this proves the settle contract, not any compositor's timing.
class X11CompositorFixture {
public:
 X11CompositorFixture(){
  connection=xcb_connect(nullptr,nullptr);screen=xcb_setup_roots_iterator(xcb_get_setup(connection)).data;owner=xcb_generate_id(connection);
  xcb_create_window(connection,XCB_COPY_FROM_PARENT,owner,screen->root,0,0,1,1,0,XCB_WINDOW_CLASS_INPUT_ONLY,XCB_COPY_FROM_PARENT,0,nullptr);
  auto* atom=xcb_intern_atom_reply(connection,xcb_intern_atom(connection,0,strlen("_NET_WM_CM_S0"),"_NET_WM_CM_S0"),nullptr);xcb_set_selection_owner(connection,owner,atom->atom,XCB_CURRENT_TIME);free(atom);sync();
 }
 ~X11CompositorFixture(){for(auto window:scenes)xcb_destroy_window(connection,window);xcb_destroy_window(connection,owner);sync();xcb_disconnect(connection);}
 xcb_window_t scene(QRect r,uint32_t color){auto w=xcb_generate_id(connection);uint32_t values[]{color,1};xcb_create_window(connection,screen->root_depth,w,screen->root,r.x(),r.y(),r.width(),r.height(),0,XCB_WINDOW_CLASS_INPUT_OUTPUT,screen->root_visual,XCB_CW_BACK_PIXEL|XCB_CW_OVERRIDE_REDIRECT,values);xcb_map_window(connection,w);scenes.append(w);sync();return w;}
 void repaint(xcb_window_t w){xcb_clear_area(connection,0,w,0,0,0,0);sync();}
 void withdraw(xcb_window_t w){xcb_unmap_window(connection,w);sync();}
 void sync(){xcb_flush(connection);free(xcb_get_input_focus_reply(connection,xcb_get_input_focus(connection),nullptr));}
 xcb_connection_t* connection=nullptr;xcb_screen_t* screen=nullptr;xcb_window_t owner=0;QList<xcb_window_t> scenes;
};
class X11Test:public QObject {
 Q_OBJECT
private slots:
 // Text selects a region in either mode without creating Repeat's memory.
 // #331: three monitors of mixed sizes (a shorter middle one) at a tenth of
 // the reported layout. Every monitor is requested at once and decoded.
 static QList<CaptureFrame> mixedMonitorFrames(){
  return {{"DP-1-2",QRectF(0,0,256,144),QRect(0,0,256,144),1,0,{}},{"eDP-1",QRectF(256,0,192,108),QRect(256,0,192,108),1,0,{}},{"DP-3",QRectF(448,0,256,144),QRect(448,0,256,144),1,0,{}}};
 }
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
