// The layer-shell region selector's own state, on Qt's offscreen platform with
// two monitors: no compositor, so the test sends the events one would.
#include "platform/wayland/LayerShellRegionOverlay.h"
#include <QApplication>
#include <QEnterEvent>
#include <QScreen>
#include <QTest>
namespace putgd {
class WaylandRegionOverlayTest:public QObject {
 Q_OBJECT
 static QWidget* surfaceOn(QScreen* screen){
  for(auto* widget:QApplication::topLevelWidgets())if(widget->objectName()=="putgd-wayland-region-overlay"&&widget->geometry()==screen->geometry())return widget;
  return nullptr;
 }
 static void enter(QScreen* screen){const QPointF at(20,20);QEnterEvent event(at,at,at+screen->geometry().topLeft());QCoreApplication::sendEvent(surfaceOn(screen),&event);}
private slots:
 // #2860: a compositor says where the pointer is only once the surfaces are up.
 void enterSavesTheMonitorUnderThePointer(){
  const auto screens=QGuiApplication::screens();QCOMPARE(screens.size(),2);
  QList<CaptureFrame> frames;for(auto* screen:screens){CaptureFrame frame;frame.logicalRect=screen->geometry();frame.identity=screen->name();frames.append(frame);}
  {
   LayerShellRegionOverlay overlay(frames);overlay.start();
   QVERIFY(surfaceOn(screens[0])&&surfaceOn(screens[1]));
   enter(screens[1]);
   QCOMPARE(overlay.hintScreen_,1);
   // Moving on afterwards changes nothing: the monitor is the one it opened on.
   enter(screens[0]);
   QTest::keyClick(surfaceOn(screens[0]),Qt::Key_Return);
   QCOMPARE(overlay.selection_,QRectF(screens[1]->geometry()));
  }
  // A monitor already chosen with the keyboard is kept.
  LayerShellRegionOverlay overlay(frames);overlay.start();
  QTest::keyClick(surfaceOn(screens[0]),Qt::Key_Tab);
  const int chosen=overlay.keyboardScreen_;
  enter(screens[1-chosen]);
  QCOMPARE(overlay.keyboardScreen_,chosen);
 }
};
}
int main(int argc,char** argv){QApplication app(argc,argv);putgd::WaylandRegionOverlayTest test;return QTest::qExec(&test,argc,argv);}
#include "test_wayland_region_overlay.moc"
