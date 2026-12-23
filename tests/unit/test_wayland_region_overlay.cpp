// The layer-shell region selector's own state, on Qt's offscreen platform with
// two monitors: no compositor, so the test sends the events one would.
#include "platform/wayland/LayerShellRegionOverlay.h"
#include <QApplication>
#include <QCursor>
#include <QEnterEvent>
#include <QScreen>
#include <QTest>
#include "fixtures/Waits.h"
namespace putgd {
class WaylandRegionOverlayTest:public QObject {
 Q_OBJECT
 static QWidget* surfaceOn(QScreen* screen){
  for(auto* widget:QApplication::topLevelWidgets())if(widget->objectName()=="putgd-wayland-region-overlay"&&widget->geometry()==screen->geometry())return widget;
  return nullptr;
 }
 static void enter(QScreen* screen){const QPointF at(20,20);QEnterEvent event(at,at,at+screen->geometry().topLeft());QCoreApplication::sendEvent(surfaceOn(screen),&event);}
 static QList<CaptureFrame> layout(){
  QList<CaptureFrame> frames;for(auto* screen:QGuiApplication::screens()){CaptureFrame frame;frame.logicalRect=screen->geometry();frame.identity=screen->name();frames.append(frame);}
  return frames;
 }
 struct Paints:QObject {int count=0;bool eventFilter(QObject*,QEvent* event)override{count+=event->type()==QEvent::Paint;return false;}};
private slots:
 // The offscreen platform has a pointer of its own on the first monitor and would report it there.
 void init(){QCursor::setPos(9000,9000);}
 // #2860: a compositor says where the pointer is only once the surfaces are up.
 void enterSavesTheMonitorUnderThePointer(){
  const auto screens=QGuiApplication::screens();QCOMPARE(screens.size(),2);const auto frames=layout();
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
 // Hyprland: the press catcher keeps the pointer and the keyboard until the pointer moves, and relays both.
 void aRelayedPointerAndKeySaveTheMonitorUnderThePointer(){
  const auto screens=QGuiApplication::screens();
  LayerShellRegionOverlay overlay(layout());overlay.setDeferKeyboard(true);overlay.start();
  overlay.relayPointer("enter",screens[1]->geometry().topLeft());
  overlay.takeKeyboard(Qt::Key_Return,0);
  QCOMPARE(overlay.selection_,QRectF(screens[1]->geometry()));
 }
 // A slip of the hand is no area to record, but a still image can be one pixel (#2891).
 void aSlipCancelsARecordingArea(){
  for(const auto& [recording,size,accepted]:{std::tuple(true,3,false),std::tuple(true,4,true),std::tuple(false,1,true)}){
   LayerShellRegionOverlay overlay(layout(),nullptr,recording);overlay.start();int cancelled=0;
   connect(&overlay,&LayerShellRegionOverlay::cancelled,&overlay,[&]{++cancelled;});
   overlay.press({100,100});overlay.release({100.0+size,100.0+size});
   QCOMPARE(cancelled,accepted?0:1);
   if(accepted)QCOMPARE(overlay.selection_,QRectF(100,100,size,size));
  }
 }
 // The first monitor may have drawn the hint before the pointer was known.
 void theHintLeavesTheMonitorItMovesFrom(){
  const auto screens=QGuiApplication::screens();
  LayerShellRegionOverlay overlay(layout());overlay.start();
  auto* first=surfaceOn(screens[0]);QVERIFY(putgd::test::waitForWindowExposed(first));QCoreApplication::processEvents();
  Paints paints;first->installEventFilter(&paints);
  enter(screens[1]);
  PUTGD_TRY_VERIFY(paints.count>0);
 }
};
}
int main(int argc,char** argv){QApplication app(argc,argv);putgd::WaylandRegionOverlayTest test;return QTest::qExec(&test,argc,argv);}
#include "test_wayland_region_overlay.moc"
