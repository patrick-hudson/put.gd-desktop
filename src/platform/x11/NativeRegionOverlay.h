#pragma once
#include "ui/RegionSelector.h"
#include "ui/RegionSelection.h"
#include <QAccessible>
#include <QElapsedTimer>
#include <algorithm>
#include <QRegion>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <thread>
#include <xcb/xcb.h>
#include <xcb/xcb_keysyms.h>
#include "putgd/strings/platform.h"
class QSocketNotifier;
class QWindow;
namespace putgd {
// Capture-helper selector: native transparent drawables have no full-monitor
// Qt backing stores. The resident's themed cursor is optional; Qt remains the fallback.
class NativeRegionOverlay final:public RegionSelector,private QAccessible::ActivationObserver {
 Q_OBJECT
public:
 // frozen (#629): every frame carries the pixels captured before selection.
 // They become each surface's server-side background once input is grabbed.
 explicit NativeRegionOverlay(QList<CaptureFrame>,QObject* parent=nullptr,xcb_cursor_t residentCursor=XCB_CURSOR_NONE,QString outcome={},bool frozen=false);
 ~NativeRegionOverlay() override;
 static bool supportsLayout(const QList<CaptureFrame>&);
 // The first font metrics populate Qt's whole font database: about 30 ms on
 // a 4-core i5 (#1063). This does it on a worker; until it ends, frames draw
 // the outline without the hint and size pills, which follow when it does.
 // Call once after QGuiApplication; join the thread before it is destroyed.
 // fontconfig: a warmFontconfig() worker, joined first on the new worker.
 [[nodiscard]] static std::thread preloadFonts(std::thread fontconfig={});
 // How long selection waits for another client's grab, such as an open
 // menu's, to end before it explains why it cannot start (#341).
 static constexpr int grabWaitMs=3000,grabRetryMs=50;
 // A frozen selection already holds the menu's pixels, so it waits for the
 // menu to close instead of failing; the helper deadline still bounds it.
 static constexpr int frozenGrabWaitMs=60000;
 // Qt starts its AT-SPI bridge with the first accessibility event: 20-30 ms
 // of synchronous D-Bus in the capture helper (#1063). It waits for the first
 // outline frame, or this long after the grab if nothing is drawn.
 static constexpr int accessibilityDelayMs=100;
 void start() override;
 // The resident holds the pointer with this cursor until these surfaces exist.
 // After mapping them the overlay calls release and waits for pointerReleased(),
 // whose buttons, in native root coordinates, it acts on once it owns the input.
 void setPointerHandoff(xcb_cursor_t cursor,std::function<void()> release);
 struct HeldButton {bool press=false;int button=0;QPoint native;};
 void pointerReleased(QList<HeldButton> buttons);
 // Reports the exact cursor image shown once input is grabbed (the resident shows
 // it at the next press): pixels are ARGB as XFixes returns them.
 void setCursorObserver(std::function<void(int width,int height,int xhot,int yhot,const uint32_t* pixels)> observer);
 void cancel(Error error={"cancelled",putgd::strings::platform::failure::selection_cancelled(),{}}) override;
 // Presentation statistics for lab logs (PUTGD_REGION_DEBUG_LOG) and tests.
 // Pointer motions while dragging are coalesced into presents: one flush of
 // every changed surface, at most one per display refresh. wait: from the
 // first unpresented motion's arrival to the flush that showed it; present:
 // how long preparing and queueing one frame took on this side.
 struct Stats {
  qint64 motions=0,presents=0,fullRedraws=0,waits=0;
  double waitSumMs=0,waitMaxMs=0,presentSumMs=0,presentMaxMs=0;
  int frameIntervalMs=0;
 };
 const Stats& stats()const{return stats_;}
private:
 friend class NativeRegionAccessible;
 bool eventFilter(QObject*,QEvent*) override;
 void describe();
 // Raises the focus events held back until the first outline frame.
 void startAccessibility();
 void announce();
 void accessibilityActiveChanged(bool active) override;
 void initializeSurfaces();
 void grabInput();
 xcb_window_t activeWindow(xcb_get_property_cookie_t)const;
 void observeCursor();
 // False once a button has ended the selection.
 bool button(bool press,int button,QPoint native);
 // Only the compact hint and size pills are client raster images; a frozen
 // frame is uploaded once into a server pixmap and repainted by the server.
 struct Badge {QImage image;QString key;QPoint at;};
 // painted: the native pixels this surface currently shows (outline strips
 // and pill images); the next present clears only what it no longer covers.
 struct Surface {CaptureFrame frame;int index=0;xcb_window_t window=XCB_WINDOW_NONE;QRect outline;int pen=1;QImage frozen;xcb_pixmap_t background=XCB_NONE;Badge hint,size;QRegion painted;};
 // Reads every queued event, then presents their final state once.
 void events();
 void drain();
 QPointF logicalPoint(QPoint)const;
 void move(QPointF);
 void release(QPointF);
 void draw(Surface&,bool full);
 // One frame: describe, prepare and draw every surface, flush once.
 void present();
 // Present now when a frame interval has passed since the last one, else at
 // the end of the current interval; more presents could not be shown.
 void schedulePresent();
 int frameIntervalMs()const;
 void key(int,Qt::KeyboardModifiers,QPoint);
 int screenAt(QPoint)const;
 void prepareBadges(Surface&);
 // The worker from preloadFonts() finished: draw the pills it held back.
 void fontsLoaded();
 void prepareBadge(Surface&,Badge&,const QRect&,const QString&,qreal);
 void showFrozen();
 bool presenting()const{return grabs_.pointer()&&(!frozen_||frozenShown_);}
 bool outlined()const{return std::any_of(surfaces_.begin(),surfaces_.end(),[](const Surface& surface){return !surface.outline.isEmpty();});}
 void finish();
 bool checked(xcb_void_cookie_t);
 // The selection's lifecycle (#1436). Starting: between start() and the
 // native surfaces. AwaitingPointer: surfaces mapped, the resident still holds
 // the pointer. Armed: surfaces up, grabbing or holding input, no drag.
 // Dragging: the first button is down. Finished: everything released.
 enum class Phase {Idle,Starting,AwaitingPointer,Armed,Dragging,Finished};
 Phase phase_=Phase::Idle;
 // The pointer and keyboard grabs taken on connection_. release() is the one
 // way they end, pointer first; the destructor releases whatever is left.
 class InputGrabs {
 public:
  InputGrabs()=default;InputGrabs(const InputGrabs&)=delete;InputGrabs& operator=(const InputGrabs&)=delete;
  ~InputGrabs(){release();}
  // What the server granted on connection.
  void adopt(xcb_connection_t* connection,bool pointer,bool keyboard){connection_=connection;pointer_=pointer;keyboard_=keyboard;}
  bool pointer()const{return pointer_;}bool keyboard()const{return keyboard_;}
  // Queues the ungrabs; the caller flushes or fences.
  void release(){if(connection_){if(pointer_)xcb_ungrab_pointer(connection_,XCB_CURRENT_TIME);if(keyboard_)xcb_ungrab_keyboard(connection_,XCB_CURRENT_TIME);}connection_=nullptr;pointer_=keyboard_=false;}
 private:
  xcb_connection_t* connection_=nullptr;bool pointer_=false,keyboard_=false;
 };
 QList<CaptureFrame> frames_;
 QString outcome_;
 QList<Surface> surfaces_;
 xcb_connection_t* connection_=nullptr;
 xcb_window_t root_=XCB_WINDOW_NONE;
 xcb_atom_t activeAtom_=XCB_ATOM_NONE;
 xcb_window_t initialActive_=XCB_WINDOW_NONE;
 xcb_cursor_t residentCursor_=XCB_CURSOR_NONE,handoffCursor_=XCB_CURSOR_NONE;
 std::function<void()> releasePointer_;
 std::function<void(int,int,int,int,const uint32_t*)> cursorObserver_;
 QList<HeldButton> heldButtons_;
 xcb_colormap_t colormap_=XCB_COLORMAP_NONE;
 xcb_gcontext_t gc_=XCB_NONE;
 xcb_key_symbols_t* keys_=nullptr;
 QPointer<QSocketNotifier> notifier_;
 QWindow* cursorWindow_=nullptr;
 QWindow* foreignParent_=nullptr;
 xcb_connection_t* qtConnection_=nullptr;
 QRectF selection_;
 QPointF anchor_, pointer_;
 InputGrabs grabs_;
 bool accessible_=false;
 QElapsedTimer grabClock_;
 int grabAttempts_=0,keyboardScreen_=-1,hintScreen_=0;
 bool frozen_=false,frozenShown_=false;
 QTimer presentTimer_;
 QElapsedTimer presentClock_,pendingSince_;
 // draining_: events() is reading a queued batch; its presents wait for the end.
 bool pending_=false,draining_=false;
 Stats stats_;
 RegionHintFade hint_{[this]{schedulePresent();}};
};
}
