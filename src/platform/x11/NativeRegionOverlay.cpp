#include "NativeRegionOverlay.h"
#include "X11Reply.h"
#include "ui/RegionSelection.h"
#include <QAccessibleObject>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QScreen>
#include <QSocketNotifier>
#include <QWindow>
#include <QTimer>
#include <QSurfaceFormat>
#include <QtGui/qguiapplication_platform.h>
#include <X11/keysym.h>
#include <xcb/xfixes.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <unistd.h>
#include <utility>
#include "putgd/strings/platform.h"
namespace putgd {
namespace {
// Pill fonts in this process: 0 load on first use, 1 loading on a worker, 2 loaded.
std::atomic_int pillFonts{0};
// Overlays that drew frames without pills meanwhile; GUI thread only.
QList<QPointer<NativeRegionOverlay>> fontWaiters;
}
class NativeRegionAccessible final:public QAccessibleObject {
public:
 explicit NativeRegionAccessible(NativeRegionOverlay* overlay):QAccessibleObject(overlay){}
 QWindow* window()const override{return static_cast<NativeRegionOverlay*>(object())->cursorWindow_;}
 QAccessibleInterface* parent()const override{return QAccessible::queryAccessibleInterface(qGuiApp);}
 QAccessibleInterface* child(int)const override{return nullptr;}
 int childCount()const override{return 0;}
 int indexOfChild(const QAccessibleInterface*)const override{return -1;}
 QString text(QAccessible::Text type)const override{
  const auto* overlay=static_cast<NativeRegionOverlay*>(object());
  if(type==QAccessible::Name)return putgd::strings::platform::native_region_overlay::capture_region();
  if(type==QAccessible::Description)return regionDescription(overlay->selection_,false,putgd::strings::platform::native_region_overlay::display_keyboard_screen(std::max(0,overlay->keyboardScreen_)+1),overlay->frames_[std::max(0,overlay->keyboardScreen_)].logicalRect,overlay->frames_,overlay->phase_==NativeRegionOverlay::Phase::Dragging,overlay->outcome_);
  return {};
 }
 QRect rect()const override{
  const auto* overlay=static_cast<NativeRegionOverlay*>(object());QRectF bounds;
  for(const auto& frame:overlay->frames_)bounds=bounds.united(frame.logicalRect);
  return (overlay->selection_.isEmpty()?bounds:overlay->selection_).toAlignedRect();
 }
 QAccessible::Role role()const override{return QAccessible::Pane;}
 QAccessible::State state()const override{
  const auto* overlay=static_cast<NativeRegionOverlay*>(object());QAccessible::State state;
  state.focusable=true;state.focused=overlay->grabs_.keyboard()&&overlay->phase_!=NativeRegionOverlay::Phase::Finished;state.invisible=overlay->phase_==NativeRegionOverlay::Phase::Idle||overlay->phase_==NativeRegionOverlay::Phase::Finished;return state;
 }
};
namespace {
QAccessibleInterface* accessibleRegion(const QString& name,QObject* object){
 if(name==QLatin1String("putgd::NativeRegionOverlay"))return new NativeRegionAccessible(static_cast<NativeRegionOverlay*>(object));
 return nullptr;
}
Error unavailable(){return {"capture_unavailable",putgd::strings::platform::native_region_overlay::cannot_initialize_region_selection(),{}};}
// The capture helper protocol carries this reason to the notification.
Error inputHeld(int waited,int attempts,bool pointer,bool keyboard){
 return {"capture_unavailable",putgd::strings::platform::native_region_overlay::region_selection_couldnt_start_because(),{{"stage","select"},{"check","input_grab"},{"waitedMs",waited},{"attempts",attempts},{"pointerHeld",pointer},{"keyboardHeld",keyboard}}};
}
bool held(uint8_t status){return status==XCB_GRAB_STATUS_ALREADY_GRABBED||status==XCB_GRAB_STATUS_FROZEN;}
bool nativeGeometry(const QRect& r){
 // Core input reports signed16 root coordinates; core drawing also uses
 // signed16 local origins. Both complete rectangles must be representable.
 return r.width()>0&&r.height()>0&&r.width()<=32768&&r.height()<=32768&&r.x()>=-32768&&r.y()>=-32768&&qint64(r.x())+r.width()-1<=32767&&qint64(r.y())+r.height()-1<=32767;
}
}
NativeRegionOverlay::NativeRegionOverlay(QList<CaptureFrame> frames,QObject* parent,xcb_cursor_t residentCursor,QString outcome,bool frozen):RegionSelector(parent),frames_(std::move(frames)),outcome_(std::move(outcome)),residentCursor_(residentCursor),frozen_(frozen){
 static const bool installed=[] {QAccessible::installFactory(accessibleRegion);return true;}();Q_UNUSED(installed);
 presentTimer_.setSingleShot(true);presentTimer_.setTimerType(Qt::PreciseTimer);
 connect(&presentTimer_,&QTimer::timeout,this,[this]{if(pending_)present();});
}
NativeRegionOverlay::~NativeRegionOverlay(){QAccessible::removeActivationObserver(this);finish();}
bool NativeRegionOverlay::supportsLayout(const QList<CaptureFrame>& frames){
 if(frames.isEmpty())return false;
 for(const auto& frame:frames){
  const auto& logical=frame.logicalRect;
  if(!nativeGeometry(frame.nativeRect)||!std::isfinite(logical.x())||!std::isfinite(logical.y())||!std::isfinite(logical.width())||!std::isfinite(logical.height())||!std::isfinite(logical.right())||!std::isfinite(logical.bottom())||logical.width()<=0||logical.height()<=0||!std::isfinite(frame.density)||frame.density<=0||frame.density>32768)return false;
  if(logical.x()<std::numeric_limits<int>::min()||logical.x()>std::numeric_limits<int>::max()||logical.y()<std::numeric_limits<int>::min()||logical.y()>std::numeric_limits<int>::max())return false;
  if(!std::isfinite(frame.nativeRect.width()/logical.width())||!std::isfinite(frame.nativeRect.height()/logical.height()))return false;
 }
 return true;
}
void NativeRegionOverlay::setPointerHandoff(xcb_cursor_t cursor,std::function<void()> release){handoffCursor_=cursor;releasePointer_=std::move(release);}
void NativeRegionOverlay::setCursorObserver(std::function<void(int,int,int,int,const uint32_t*)> observer){cursorObserver_=std::move(observer);}
bool NativeRegionOverlay::checked(xcb_void_cookie_t cookie){auto* error=xcb_request_check(connection_,cookie);const bool ok=!error;std::free(error);return ok;}
void NativeRegionOverlay::start(){
 if(phase_!=Phase::Idle)return;
 phase_=Phase::Starting;
 if(!supportsLayout(frames_)){cancel(unavailable());return;}
 if(frozen_)for(const auto& frame:frames_)if(frame.pixels.isNull()||frame.pixels.size()!=frame.nativeRect.size()){cancel({"capture_geometry",putgd::strings::platform::native_region_overlay::frozen_frame_dimensions_disagree_with(),{{"stage","select"},{"check","frozen_frame"}}});return;}
 connection_=xcb_connect(nullptr,nullptr);
 if(!connection_||xcb_connection_has_error(connection_)){cancel(unavailable());return;}
 root_=xcb_setup_roots_iterator(xcb_get_setup(connection_)).data->root;
 // A native Qt raster window supplies the themed cursor without constructing
 // a QWidget, style or backing store. It remains unmapped until embedded.
#if QT_CONFIG(xcb)
 auto* native=qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
 qtConnection_=native?native->connection():nullptr;
#endif
 if(!qtConnection_){cancel(unavailable());return;}
 cursorWindow_=new QWindow;
 cursorWindow_->setSurfaceType(QSurface::RasterSurface);
 QSurfaceFormat format;format.setAlphaBufferSize(8);cursorWindow_->setFormat(format);
 cursorWindow_->setFlags(Qt::FramelessWindowHint|Qt::WindowDoesNotAcceptFocus|Qt::WindowTransparentForInput);
 for(auto* screen:QGuiApplication::screens())if(screen->name()==frames_.first().identity){cursorWindow_->setScreen(screen);break;}
 cursorWindow_->setGeometry(QRect(frames_.first().logicalRect.topLeft().toPoint(),QSize(1,1)));
 if(!residentCursor_)cursorWindow_->setCursor(Qt::CrossCursor);
 cursorWindow_->installEventFilter(this);
 cursorWindow_->create();
 // Monitor changes must cancel while the cursor child and native surfaces initialize.
 connect(qGuiApp,&QGuiApplication::screenAdded,this,[this]{cancel({"display_changed",putgd::strings::platform::native_region_overlay::display_changed_during_region_selection(),{}});});
 connect(qGuiApp,&QGuiApplication::screenRemoved,this,[this]{cancel({"display_changed",putgd::strings::platform::native_region_overlay::display_changed_during_region_selection(),{}});});
 for(auto* screen:QGuiApplication::screens()){
  connect(screen,&QScreen::geometryChanged,this,[this]{cancel({"display_changed",putgd::strings::platform::native_region_overlay::display_geometry_changed_during_region(),{}});});
  connect(screen,&QScreen::logicalDotsPerInchChanged,this,[this]{cancel({"display_changed",putgd::strings::platform::native_region_overlay::display_scale_changed_during_region(),{}});});
  connect(screen,&QScreen::orientationChanged,this,[this]{cancel({"display_changed",putgd::strings::platform::native_region_overlay::display_rotation_changed_during_region(),{}});});
 }
 // Defer once without pumping events, so cancellation or display changes
 // queued by the caller can release the unmapped Qt resource first.
 QTimer::singleShot(0,this,[this]{if(phase_!=Phase::Finished)initializeSurfaces();});
}
void NativeRegionOverlay::initializeSurfaces(){
 if(phase_!=Phase::Starting)return;
 phase_=Phase::Armed;
 const auto input=xcb_window_t(cursorWindow_->winId());
 // Flush Qt's cursor/window creation on its own public native connection.
 auto* qtFence=xcb_get_input_focus_reply(qtConnection_,xcb_get_input_focus(qtConnection_),nullptr);std::free(qtFence);
 const auto geometryCookie=xcb_get_geometry(connection_,input);
 const auto attributesCookie=xcb_get_window_attributes(connection_,input);
 auto* geometry=xcb_get_geometry_reply(connection_,geometryCookie,nullptr);
 auto* attributes=xcb_get_window_attributes_reply(connection_,attributesCookie,nullptr);
 const bool visualOk=geometry&&attributes&&geometry->depth==32&&!attributes->override_redirect&&attributes->map_state==XCB_MAP_STATE_UNMAPPED;
 const auto visual=attributes?attributes->visual:xcb_visualid_t{};
 std::free(geometry);std::free(attributes);
 if(!visualOk){cancel(unavailable());return;}
 colormap_=xcb_generate_id(connection_);
 if(!checked(xcb_create_colormap_checked(connection_,XCB_COLORMAP_ALLOC_NONE,colormap_,root_,visual))){cancel(unavailable());return;}
 auto* pointer=xcb_query_pointer_reply(connection_,xcb_query_pointer(connection_,root_),nullptr);
 keyboardScreen_=hintScreen_=pointer?screenAt({pointer->root_x,pointer->root_y}):0;std::free(pointer);
 // The override-redirect selector never becomes the active client. Watch the
 // WM's top-level identity on our private connection, not grab FocusOuts or
 // input focus moving between children of the same client.
 activeAtom_=x11::internAtom(connection_,"_NET_ACTIVE_WINDOW");
 const uint32_t mask=XCB_EVENT_MASK_PROPERTY_CHANGE;
 xcb_change_window_attributes(connection_,root_,XCB_CW_EVENT_MASK,&mask);
 const auto pidCookie=xcb_intern_atom(connection_,false,11,"_NET_WM_PID");
 auto* pidAtom=xcb_intern_atom_reply(connection_,pidCookie,nullptr);
 if(!pidAtom){cancel(unavailable());return;}
 const auto pidProperty=pidAtom->atom;std::free(pidAtom);
 QList<xcb_void_cookie_t> creates;
 for(const auto& frame:std::as_const(frames_)){
  Surface surface;surface.frame=frame;surface.frame.pixels={};surface.index=int(surfaces_.size());surface.window=xcb_generate_id(connection_);surface.pen=std::max(1,qRound(frame.density));
  // RGB32 keeps an opaque alpha byte, matching the 32-bit ARGB visual.
  if(frozen_)surface.frozen=frame.pixels.convertToFormat(QImage::Format_RGB32);
  // The held crosshair stays up across the moment between the two grabs.
  const uint32_t values[]={0,0,1,XCB_EVENT_MASK_EXPOSURE|XCB_EVENT_MASK_BUTTON_PRESS|XCB_EVENT_MASK_BUTTON_RELEASE|XCB_EVENT_MASK_POINTER_MOTION|XCB_EVENT_MASK_KEY_PRESS,colormap_,handoffCursor_};
  creates.append(xcb_create_window_checked(connection_,32,surface.window,root_,int16_t(frame.nativeRect.x()),int16_t(frame.nativeRect.y()),uint16_t(frame.nativeRect.width()),uint16_t(frame.nativeRect.height()),0,XCB_WINDOW_CLASS_INPUT_OUTPUT,visual,XCB_CW_BACK_PIXEL|XCB_CW_BORDER_PIXEL|XCB_CW_OVERRIDE_REDIRECT|XCB_CW_EVENT_MASK|XCB_CW_COLORMAP|XCB_CW_CURSOR,values));
  const uint32_t pid=uint32_t(getpid());xcb_change_property(connection_,XCB_PROP_MODE_REPLACE,surface.window,pidProperty,XCB_ATOM_CARDINAL,32,1,&pid);
  surfaces_.append(std::move(surface));
 }
 for(const auto cookie:creates)if(!checked(cookie)){cancel(unavailable());return;}
 gc_=xcb_generate_id(connection_);const uint32_t gcValues[]={0xffffffff,0};
 if(!checked(xcb_create_gc_checked(connection_,gc_,surfaces_.first().window,XCB_GC_FOREGROUND|XCB_GC_GRAPHICS_EXPOSURES,gcValues))){cancel(unavailable());return;}
 if(frozen_){
  // Upload each frozen frame once; the surfaces stay transparent until the
  // grab succeeds, so an open menu stays visible and can still be closed.
  const int maximum=int(xcb_get_maximum_request_length(connection_)*4-64);
  for(auto& surface:surfaces_){
   surface.background=xcb_generate_id(connection_);
   if(!checked(xcb_create_pixmap_checked(connection_,32,surface.background,surface.window,uint16_t(surface.frozen.width()),uint16_t(surface.frozen.height())))){surface.background=XCB_NONE;cancel(unavailable());return;}
   const int rows=std::max(1,maximum/int(surface.frozen.bytesPerLine()));
   for(int y=0;y<surface.frozen.height();y+=rows){const int count=std::min(rows,surface.frozen.height()-y);
    xcb_put_image(connection_,XCB_IMAGE_FORMAT_Z_PIXMAP,surface.background,gc_,uint16_t(surface.frozen.width()),uint16_t(count),0,int16_t(y),0,32,uint32_t(count*surface.frozen.bytesPerLine()),surface.frozen.constScanLine(y));
   }
  }
  for(auto& frame:frames_)frame.pixels={};
 }
 for(auto& surface:surfaces_)prepareBadges(surface);
 keys_=xcb_key_symbols_alloc(connection_);
 if(!keys_){cancel(unavailable());return;}
 // fromWinId is used solely for its documented embedding/parenting purpose;
 // the wrapper never maps, modifies or owns the native monitor parent.
 foreignParent_=QWindow::fromWinId(surfaces_.first().window);
 if(!foreignParent_){cancel(unavailable());return;}
 cursorWindow_->setParent(foreignParent_);
 cursorWindow_->setGeometry(0,0,1,1);
 const uint32_t transparent=0;
 if(!checked(xcb_change_window_attributes_checked(connection_,input,XCB_CW_BACK_PIXEL,&transparent))){cancel(unavailable());return;}
 // The child maps immediately, but stays unviewable while its parent is
 // unmapped. Qt's empty input shape lets early clicks reach the native parent.
 cursorWindow_->show();
 qtFence=xcb_get_input_focus_reply(qtConnection_,xcb_get_input_focus(qtConnection_),nullptr);std::free(qtFence);
 auto* parent=xcb_query_tree_reply(connection_,xcb_query_tree(connection_,input),nullptr);
 const bool embedded=parent&&parent->parent==surfaces_.first().window;std::free(parent);
 if(!embedded){cancel(unavailable());return;}
 // Map every monitor, then request both grabs in one ordered XCB batch. Any
 // pre-grab parent input and subsequent child-grab input are delivered to this
 // same connection, preserving event order without a Qt logical-input fallback.
 for(const auto& surface:std::as_const(surfaces_))xcb_map_window(connection_,surface.window);
 if(releasePointer_){
  // The maps must have taken effect before the resident lets go: the server
  // replays what it held at that moment, onto whatever is under the pointer.
  auto* fence=xcb_get_input_focus_reply(connection_,xcb_get_input_focus(connection_),nullptr);std::free(fence);
  // The resident is told to let go even if this selection already ended.
  if(phase_==Phase::Armed)phase_=Phase::AwaitingPointer;
  std::exchange(releasePointer_,{})();
  return;
 }
 grabClock_.start();
 grabInput();
}
void NativeRegionOverlay::pointerReleased(QList<HeldButton> buttons){
 if(phase_!=Phase::AwaitingPointer)return;
 phase_=Phase::Armed;heldButtons_=std::move(buttons);grabClock_.start();grabInput();
}
bool NativeRegionOverlay::button(bool press,int button,QPoint native){
 QPointer<NativeRegionOverlay> guard(this);
 if(press){
  if(button==3){cancel();return false;}
  // A drag starts only from Armed, or from Dragging, which re-anchors as before.
  // Events are read once both grabs are held, so nothing earlier arrives here;
  // a press that did would overwrite AwaitingPointer or Starting and leave the
  // overlay on screen with no way to take its grabs.
  if(button==1&&(phase_==Phase::Armed||phase_==Phase::Dragging)){keyboardScreen_=-1;anchor_=logicalPoint(native);selection_=QRectF(anchor_,QSizeF{});phase_=Phase::Dragging;move(anchor_);}
 }else if(button==1){release(logicalPoint(native));if(!guard||phase_==Phase::Finished)return false;}
 return guard&&phase_!=Phase::Finished;
}
void NativeRegionOverlay::observeCursor(){
 if(!cursorObserver_)return;
 auto observer=std::exchange(cursorObserver_,{});
 auto* version=xcb_xfixes_query_version_reply(connection_,xcb_xfixes_query_version(connection_,1,0),nullptr);
 const bool supported=version&&version->major_version>=1;std::free(version);
 if(!supported)return;
 auto* image=xcb_xfixes_get_cursor_image_reply(connection_,xcb_xfixes_get_cursor_image(connection_),nullptr);
 if(image&&image->width>=1&&image->height>=1&&image->width<=64&&image->height<=64&&image->xhot<image->width&&image->yhot<image->height)observer(image->width,image->height,image->xhot,image->yhot,xcb_xfixes_get_cursor_image_cursor_image(image));
 std::free(image);
}
xcb_window_t NativeRegionOverlay::activeWindow(xcb_get_property_cookie_t cookie)const{
 auto property=x11::reply(xcb_get_property_reply(connection_,cookie,nullptr));
 if(!property||property->type!=XCB_ATOM_WINDOW||property->format!=32||property->bytes_after||xcb_get_property_value_length(property.get())!=4)return XCB_WINDOW_NONE;
 const auto window=*static_cast<const xcb_window_t*>(xcb_get_property_value(property.get()));
 if(window==root_||window==cursorWindow_->winId())return XCB_WINDOW_NONE;
 for(const auto& surface:surfaces_)if(window==surface.window)return XCB_WINDOW_NONE;
 return window;
}
void NativeRegionOverlay::grabInput(){
 if(phase_==Phase::Finished)return;
 ++grabAttempts_;
 const auto input=xcb_window_t(cursorWindow_->winId());
 // Refresh the baseline on each retry. A menu can change activation before
 // releasing input. Queue the read before both grabs in the same batch.
 const auto active=xcb_get_property(connection_,false,root_,activeAtom_,XCB_ATOM_WINDOW,0,1);
 const auto pointerCookie=xcb_grab_pointer(connection_,false,input,XCB_EVENT_MASK_BUTTON_PRESS|XCB_EVENT_MASK_BUTTON_RELEASE|XCB_EVENT_MASK_POINTER_MOTION,XCB_GRAB_MODE_ASYNC,XCB_GRAB_MODE_ASYNC,XCB_WINDOW_NONE,residentCursor_,XCB_CURRENT_TIME);
 const auto keyboardCookie=xcb_grab_keyboard(connection_,false,input,XCB_CURRENT_TIME,XCB_GRAB_MODE_ASYNC,XCB_GRAB_MODE_ASYNC);
 xcb_flush(connection_);
 initialActive_=activeWindow(active);
 auto* pointer=xcb_grab_pointer_reply(connection_,pointerCookie,nullptr);
 const uint8_t pointerStatus=pointer?pointer->status:uint8_t(XCB_GRAB_STATUS_INVALID_TIME);std::free(pointer);
 auto* keyboard=xcb_grab_keyboard_reply(connection_,keyboardCookie,nullptr);
 const uint8_t keyboardStatus=keyboard?keyboard->status:uint8_t(XCB_GRAB_STATUS_INVALID_TIME);std::free(keyboard);
 grabs_.adopt(connection_,pointerStatus==XCB_GRAB_STATUS_SUCCESS,keyboardStatus==XCB_GRAB_STATUS_SUCCESS);
 if(!grabs_.pointer()||!grabs_.keyboard()){
  // An open menu holds both grabs. Release a partial grab so a click or Esc
  // still reaches the menu and closes it, then retry for a bounded time.
  grabs_.release();xcb_flush(connection_);
  const bool busy=(pointerStatus==XCB_GRAB_STATUS_SUCCESS||held(pointerStatus))&&(keyboardStatus==XCB_GRAB_STATUS_SUCCESS||held(keyboardStatus));
  if(!busy){cancel(unavailable());return;}
  const int waited=int(grabClock_.elapsed());
  if(waited>=(frozen_?frozenGrabWaitMs:grabWaitMs)){cancel(inputHeld(waited,grabAttempts_,held(pointerStatus),held(keyboardStatus)));return;}
  QPointer<NativeRegionOverlay> guard(this);
  QTimer::singleShot(grabRetryMs,this,[guard]{if(guard)guard->grabInput();});
  return;
 }
 QPointer<NativeRegionOverlay> accessibility(this);
 QTimer::singleShot(accessibilityDelayMs,this,[accessibility]{if(accessibility)accessibility->startAccessibility();});
 observeCursor();
 if(frozen_)showFrozen();
 hint_.start();
 notifier_=new QSocketNotifier(xcb_get_file_descriptor(connection_),QSocketNotifier::Read,this);
 connect(notifier_,&QSocketNotifier::activated,this,[this]{events();});
 // Clicks from the resident's hold came first; they end before anything queued here.
 QPointer<NativeRegionOverlay> guard(this);
 draining_=true;
 for(const auto& held:std::exchange(heldButtons_,{})){if(!button(held.press,held.button,held.native)){if(guard)draining_=false;return;}}
 draining_=false;
 // A drag still in progress continues from where the pointer is now.
 if(phase_==Phase::Dragging){auto* pointer=xcb_query_pointer_reply(connection_,xcb_query_pointer(connection_,root_),nullptr);if(pointer)move(logicalPoint({pointer->root_x,pointer->root_y}));std::free(pointer);}
 // Replies above may already have buffered events; do not depend on another
 // socket wakeup to consume an initial button/key event.
 events();
}
QPointF NativeRegionOverlay::logicalPoint(QPoint native)const {
 const auto& chosen=frames_[screenAt(native)];
 return chosen.logicalRect.topLeft()+QPointF(qreal(native.x()-chosen.nativeRect.x())*chosen.logicalRect.width()/chosen.nativeRect.width(),qreal(native.y()-chosen.nativeRect.y())*chosen.logicalRect.height()/chosen.nativeRect.height());
}

void NativeRegionOverlay::events(){
 // A press and the motions already queued behind it draw one outline at the
 // latest pointer, not the press point now and the drag a frame later (#1063).
 QPointer<NativeRegionOverlay> guard(this);
 draining_=true;drain();if(!guard)return;draining_=false;
 if(pending_)schedulePresent();
}
void NativeRegionOverlay::drain(){
 QPointer<NativeRegionOverlay> guard(this);
 while(connection_&&phase_!=Phase::Finished){
  auto* raw=xcb_poll_for_event(connection_);if(!raw)break;
  const auto type=raw->response_type&127;
  if(type==XCB_BUTTON_PRESS||type==XCB_BUTTON_RELEASE){const auto event=*reinterpret_cast<xcb_button_press_event_t*>(raw);std::free(raw);if(!button(type==XCB_BUTTON_PRESS,event.detail,{event.root_x,event.root_y}))return;}
  else if(type==XCB_MOTION_NOTIFY){const auto event=*reinterpret_cast<xcb_motion_notify_event_t*>(raw);std::free(raw);move(logicalPoint({event.root_x,event.root_y}));}
  else if(type==XCB_KEY_PRESS){const auto event=*reinterpret_cast<xcb_key_press_event_t*>(raw);std::free(raw);const auto symbol=xcb_key_symbols_get_keysym(keys_,event.detail,0);int qtKey=0;
   switch(symbol){case XK_Tab:case XK_ISO_Left_Tab:qtKey=Qt::Key_Tab;break;case XK_Escape:qtKey=Qt::Key_Escape;break;case XK_Return:case XK_KP_Enter:qtKey=Qt::Key_Return;break;
   case XK_Left:case XK_KP_Left:qtKey=Qt::Key_Left;break;case XK_Right:case XK_KP_Right:qtKey=Qt::Key_Right;break;
   case XK_Up:case XK_KP_Up:qtKey=Qt::Key_Up;break;case XK_Down:case XK_KP_Down:qtKey=Qt::Key_Down;break;default:break;}
   Qt::KeyboardModifiers modifiers;if(event.state&XCB_MOD_MASK_CONTROL)modifiers|=Qt::ControlModifier;if(event.state&XCB_MOD_MASK_SHIFT)modifiers|=Qt::ShiftModifier;
   key(qtKey,modifiers,{event.root_x,event.root_y});if(!guard||phase_==Phase::Finished)return;}
  else if(type==XCB_PROPERTY_NOTIFY){
   const auto event=*reinterpret_cast<xcb_property_notify_event_t*>(raw);std::free(raw);
   if(event.window==root_&&event.atom==activeAtom_){
    const auto current=activeWindow(xcb_get_property(connection_,false,root_,activeAtom_,XCB_ATOM_WINDOW,0,1));
    // Ignore transient None and repeated announcements. Without an EWMH
    // baseline, the first known client establishes one.
    if(current&&initialActive_&&current!=initialActive_){cancel();return;}
    if(current)initialActive_=current;
   }
  }
  else if(type==XCB_EXPOSE){const auto event=*reinterpret_cast<xcb_expose_event_t*>(raw);std::free(raw);for(auto& surface:surfaces_)if(surface.window==event.window){prepareBadges(surface);draw(surface,true);break;}}
  else {std::free(raw);if(type==0){cancel(unavailable());return;}}
  if(!guard)return;
 }
 if(connection_&&phase_!=Phase::Finished){if(xcb_connection_has_error(connection_)){cancel(unavailable());return;}xcb_flush(connection_);}
}
int NativeRegionOverlay::screenAt(QPoint native)const{
 int chosen=0;qreal nearest=std::numeric_limits<qreal>::max();
 for(int i=0;i<frames_.size();++i){
  const auto r=frames_[i].nativeRect;if(r.contains(native))return i;
  const qreal dx=std::max({qreal(r.left()-native.x()),qreal(native.x()-r.right()),qreal(0)}),dy=std::max({qreal(r.top()-native.y()),qreal(native.y()-r.bottom()),qreal(0)});
  const qreal distance=dx*dx+dy*dy;if(distance<nearest){nearest=distance;chosen=i;}
 }
 return chosen;
}

void NativeRegionOverlay::key(int key,Qt::KeyboardModifiers modifiers,QPoint native){
 int screen=keyboardScreen_<0?screenAt(native):keyboardScreen_;
 QList<QRectF> screens;for(const auto& frame:std::as_const(frames_))screens.append(frame.logicalRect);
 const bool switched=switchRegionDisplay(selection_,screens,screen,key,modifiers);
 switch(switched?RegionKeyAction::Change:regionKey(selection_,frames_[screen].logicalRect,key,modifiers)){
 case RegionKeyAction::Cancel:cancel();break;
 case RegionKeyAction::Accept:{const auto result=selection_;QPointer<NativeRegionOverlay> guard(this);finish();if(guard)emit selected(result);break;}
 case RegionKeyAction::Change:
  // Only a drag gives way to the keyboard region; any other phase stays.
  keyboardScreen_=screen;if(phase_==Phase::Dragging)phase_=Phase::Armed;schedulePresent();
  break;
 case RegionKeyAction::Ignore:break;
 }
}
void NativeRegionOverlay::describe(){if(!accessible_)return;QAccessibleEvent changed(this,QAccessible::DescriptionChanged);QAccessible::updateAccessibility(&changed);}
bool NativeRegionOverlay::eventFilter(QObject* object,QEvent* event){
 // QWindow's own focus handling would start the bridge at the grab.
 if(object==cursorWindow_&&!accessible_&&(event->type()==QEvent::FocusIn||event->type()==QEvent::FocusOut))return true;
 return RegionSelector::eventFilter(object,event);
}
void NativeRegionOverlay::startAccessibility(){
 if(accessible_||phase_==Phase::Finished)return;
 accessible_=true;
 // The first question starts the bridge. It connects to the accessibility bus in a later turn and drops every
 // event until then, so the selector announces itself once the bridge is there (#3234).
 if(QAccessible::isActive())announce();else QAccessible::installActivationObserver(this);
}
void NativeRegionOverlay::accessibilityActiveChanged(bool active){
 // Qt tells its observers just before the bridge can send.
 if(active)QTimer::singleShot(0,this,[this]{announce();});
}
void NativeRegionOverlay::announce(){
 if(phase_==Phase::Finished)return;
 // The activation QWindow raises on FocusIn, which AT-SPI reports as window:activate.
 if(cursorWindow_&&QGuiApplication::focusWindow()==cursorWindow_){QAccessible::State active;active.active=true;QAccessibleStateChangeEvent activated(cursorWindow_,active);QAccessible::updateAccessibility(&activated);}
 QAccessibleEvent focused(this,QAccessible::Focus);QAccessible::updateAccessibility(&focused);
}
void NativeRegionOverlay::showFrozen(){
 if(frozenShown_||!connection_)return;
 frozenShown_=true;
 for(auto& surface:surfaces_){
  xcb_change_window_attributes(connection_,surface.window,XCB_CW_BACK_PIXMAP,&surface.background);
  // The window keeps its own reference to a background pixmap.
  xcb_free_pixmap(connection_,surface.background);surface.background=XCB_NONE;
  prepareBadges(surface);draw(surface,true);
 }
 xcb_flush(connection_);
}
std::thread NativeRegionOverlay::preloadFonts(std::thread fontconfig){
 pillFonts=1;
 return std::thread([fontconfig=std::move(fontconfig)]()mutable{
  if(fontconfig.joinable())fontconfig.join();
  // Qt shares the font database under its own lock; engines stay per thread.
  QFontMetricsF(nativeRegionFont()).horizontalAdvance(regionHint());
  pillFonts=2;
  QMetaObject::invokeMethod(qApp,[]{for(const auto& overlay:std::exchange(fontWaiters,{}))if(overlay)overlay->fontsLoaded();},Qt::QueuedConnection);
 });
}
void NativeRegionOverlay::fontsLoaded(){
 if(phase_==Phase::Idle||phase_==Phase::Starting||phase_==Phase::Finished||!connection_)return;
 if(grabs_.pointer()){schedulePresent();return;}
 for(auto& surface:surfaces_){prepareBadges(surface);draw(surface,false);}
 xcb_flush(connection_);
}
void NativeRegionOverlay::prepareBadges(Surface& surface){
 if(pillFonts.load()==1){surface.hint={};surface.size={};if(!fontWaiters.contains(this))fontWaiters.append(this);return;}
 const QRect bounds(QPoint{},surface.frame.logicalRect.size().toSize());
 const QFontMetrics metrics(nativeRegionFont());
 const auto local=selection_.translated(-surface.frame.logicalRect.topLeft());
 prepareBadge(surface,surface.hint,regionHintBox(bounds,metrics,regionHint(),local),regionHint(),surface.index==hintScreen_?hint_.opacity():0);
 QList<QRectF> displays;for(const auto& frame:std::as_const(frames_))displays.append(frame.logicalRect);
 const bool label=regionLabelDisplay(displays,selection_)==surface.index;
 const auto text=label?regionSizeLabel(selection_,frames_):QString();
 prepareBadge(surface,surface.size,label?regionSizeBox(bounds,metrics,text,local):QRect{},text,1);
}
void NativeRegionOverlay::prepareBadge(Surface& surface,Badge& badge,const QRect& box,const QString& text,qreal opacity){
 if(box.isEmpty()||text.isEmpty()||opacity<=0){badge={};return;}
 const auto key=text+QStringLiteral("/%1/%2/%3/%4/%5").arg(box.x()).arg(box.y()).arg(box.width()).arg(box.height()).arg(opacity);
 if(badge.key==key&&!badge.image.isNull())return;
 badge.key=key;
 const qreal sx=qreal(surface.frame.nativeRect.width())/surface.frame.logicalRect.width(),sy=qreal(surface.frame.nativeRect.height())/surface.frame.logicalRect.height();
 const auto native=QRectF(box.x()*sx,box.y()*sy,box.width()*sx,box.height()*sy).toAlignedRect().intersected(QRect(QPoint{},surface.frame.nativeRect.size()));
 if(native.isEmpty()){badge={};return;}
 // PutImage replaces pixels: over a frozen frame, composite the pill onto a
 // copy of the frame's own pixels; over a live desktop, onto transparency.
 if(surface.frozen.isNull()){badge.image=QImage(native.size(),QImage::Format_ARGB32_Premultiplied);badge.image.fill(Qt::transparent);}
 else badge.image=surface.frozen.copy(native).convertToFormat(QImage::Format_ARGB32_Premultiplied);
 badge.at=native.topLeft();
 QPainter painter(&badge.image);painter.translate(-native.topLeft());painter.scale(sx,sy);painter.setFont(nativeRegionFont());
 paintRegionPill(painter,box,text,opacity);
}
void NativeRegionOverlay::draw(Surface& surface,bool full){
 // A frozen selection stays transparent until it owns input (#629).
 if(!presenting()){xcb_clear_area(connection_,false,surface.window,0,0,0,0);surface.painted={};return;}
 const auto clipped=selection_.intersected(surface.frame.logicalRect);
 const auto local=clipped.translated(-surface.frame.logicalRect.topLeft());const qreal sx=qreal(surface.frame.nativeRect.width())/surface.frame.logicalRect.width(),sy=qreal(surface.frame.nativeRect.height())/surface.frame.logicalRect.height();
 const QRect bounds(QPoint{},surface.frame.nativeRect.size());
 surface.outline=clipped.isEmpty()?QRect{}:QRectF(local.x()*sx,local.y()*sy,local.width()*sx,local.height()*sy).toAlignedRect().intersected(bounds);
 // What this frame paints: the outline's strips and the pill images. No scrim
 // on any display (#629). Everything else the window shows is background: the
 // frozen frame's server-side pixmap or transparency, restored by ClearArea.
 QRegion next;
 const int width=3*surface.pen;
 if(!surface.outline.isEmpty()){const QRect inner=surface.outline.adjusted(width,width,-width,-width);next=inner.isEmpty()?QRegion(surface.outline):QRegion(surface.outline).subtracted(QRegion(inner));}
 for(const Badge* badge:{&surface.hint,&surface.size})if(!badge->image.isNull())next+=QRect(badge->at,badge->image.size());
 // A full redraw (expose, first frozen frame) restores the whole background
 // first. Otherwise the new state is drawn first and only the pixels it no
 // longer covers are cleared afterwards: a compositor sampling between the
 // two sees at worst both outlines for a frame, never a missing edge, and the
 // server copies a few strips per pointer event instead of a monitor.
 if(full){xcb_clear_area(connection_,false,surface.window,0,0,0,0);++stats_.fullRedraws;}
 const auto put=[&](const Badge& badge){
  if(badge.image.isNull())return;
  // Bound each request even on servers without a large BIG-REQUESTS limit.
  const int rows=std::max(1,int((xcb_get_maximum_request_length(connection_)*4-64)/badge.image.bytesPerLine()));
  for(int y=0;y<badge.image.height();y+=rows){const int count=std::min(rows,badge.image.height()-y);
   xcb_put_image(connection_,XCB_IMAGE_FORMAT_Z_PIXMAP,surface.window,gc_,uint16_t(badge.image.width()),uint16_t(count),int16_t(badge.at.x()),int16_t(badge.at.y()+y),0,32,uint32_t(count*badge.image.bytesPerLine()),badge.image.constScanLine(y));
  }
 };
 put(surface.hint);put(surface.size);
 if(!surface.outline.isEmpty()){
  // Integer filled strips stay within the selection even for one-pixel drags.
  auto ring=[&](QRect r,int width,uint32_t color){
   if(r.isEmpty())return;
   const int x=std::min(width,r.width()),y=std::min(width,r.height());
   const xcb_rectangle_t strips[]={
    {int16_t(r.x()),int16_t(r.y()),uint16_t(r.width()),uint16_t(y)},
    {int16_t(r.x()),int16_t(r.y()+r.height()-y),uint16_t(r.width()),uint16_t(y)},
    {int16_t(r.x()),int16_t(r.y()),uint16_t(x),uint16_t(r.height())},
    {int16_t(r.x()+r.width()-x),int16_t(r.y()),uint16_t(x),uint16_t(r.height())}};
   xcb_change_gc(connection_,gc_,XCB_GC_FOREGROUND,&color);
   xcb_poly_fill_rectangle(connection_,surface.window,gc_,4,strips);
  };
  ring(surface.outline,width,0xff000000);
  const int inset=surface.pen;
  ring(surface.outline.adjusted(inset,inset,-inset,-inset),surface.pen,0xffffffff);
 }
 if(!full)for(const QRect& stale:surface.painted.subtracted(next))xcb_clear_area(connection_,false,surface.window,int16_t(stale.x()),int16_t(stale.y()),uint16_t(stale.width()),uint16_t(stale.height()));
 surface.painted=next;
}
int NativeRegionOverlay::frameIntervalMs()const{
 qreal rate=0;
 if(auto* screen=QGuiApplication::screenAt(pointer_.toPoint()))rate=screen->refreshRate();
 if(rate<=0&&QGuiApplication::primaryScreen())rate=QGuiApplication::primaryScreen()->refreshRate();
 if(rate<=0)rate=60;
 return std::clamp(qRound(1000.0/rate),4,33);
}
void NativeRegionOverlay::schedulePresent(){
 if(phase_==Phase::Finished||!connection_||!grabs_.pointer())return;
 if(!pending_){pending_=true;pendingSince_.start();}
 if(draining_)return;
 // Pacing spaces outline frames. A press, or a hint frame, shows no outline,
 // so the drag's first outline is never held a frame interval behind it.
 if(!selection_.isEmpty()&&!outlined()){presentTimer_.stop();present();return;}
 if(presentTimer_.isActive())return;
 const int interval=frameIntervalMs();
 const qint64 since=presentClock_.isValid()?presentClock_.elapsed():interval;
 if(since>=interval){present();return;}
 presentTimer_.start(int(interval-since));
}
void NativeRegionOverlay::present(){
 if(phase_==Phase::Finished||!connection_){pending_=false;return;}
 QElapsedTimer work;work.start();
 describe();
 for(auto& surface:surfaces_){prepareBadges(surface);draw(surface,false);}
 xcb_flush(connection_);
 // The flush can read events that arrived meanwhile into xcb's queue, where
 // no socket notification announces them. Read them on the next turn.
 QTimer::singleShot(0,this,[this]{events();});
 if(!accessible_&&outlined())QTimer::singleShot(0,this,[this]{startAccessibility();});
 presentClock_.start();
 const double took=work.nsecsElapsed()/1e6;
 ++stats_.presents;stats_.presentSumMs+=took;stats_.presentMaxMs=std::max(stats_.presentMaxMs,took);
 stats_.frameIntervalMs=frameIntervalMs();
 if(pending_){const double waited=pendingSince_.nsecsElapsed()/1e6;++stats_.waits;stats_.waitSumMs+=waited;stats_.waitMaxMs=std::max(stats_.waitMaxMs,waited);}
 pending_=false;
}
void NativeRegionOverlay::move(QPointF point){
 pointer_=point;if(phase_!=Phase::Dragging)return;selection_=QRectF(anchor_,point).normalized();++stats_.motions;schedulePresent();}
void NativeRegionOverlay::release(QPointF point){if(phase_!=Phase::Dragging)return;move(point);if(selection_.width()<1||selection_.height()<1){cancel();return;}const auto result=selection_;QPointer<NativeRegionOverlay> guard(this);finish();if(guard)emit selected(result);}
void NativeRegionOverlay::finish(){
 if(phase_==Phase::Finished)return;
 phase_=Phase::Finished;hint_.stop();presentTimer_.stop();pending_=false;
 if(stats_.presents)regionDebugLog(QStringLiteral("native region: %1 motions, %2 presents, %3 full redraws, frame interval %4 ms, wait %5/%6 ms, present %7/%8 ms (avg/max)")
  .arg(stats_.motions).arg(stats_.presents).arg(stats_.fullRedraws).arg(stats_.frameIntervalMs)
  .arg(stats_.waits?stats_.waitSumMs/stats_.waits:0,0,'f',1).arg(stats_.waitMaxMs,0,'f',1).arg(stats_.presentSumMs/stats_.presents,0,'f',2).arg(stats_.presentMaxMs,0,'f',2));
 if(notifier_){notifier_->setEnabled(false);delete notifier_;notifier_=nullptr;}
 // Destroy the Qt-owned child on Qt's connection before its native parent.
 // A native fence flushes destruction without running application callbacks.
 if(cursorWindow_){cursorWindow_->hide();delete cursorWindow_;cursorWindow_=nullptr;}
 delete foreignParent_;foreignParent_=nullptr;
 if(qtConnection_){auto* fence=xcb_get_input_focus_reply(qtConnection_,xcb_get_input_focus(qtConnection_),nullptr);std::free(fence);qtConnection_=nullptr;}
 if(connection_){
  grabs_.release();
  for(const auto& surface:std::as_const(surfaces_)){xcb_unmap_window(connection_,surface.window);xcb_destroy_window(connection_,surface.window);if(surface.background)xcb_free_pixmap(connection_,surface.background);}
  surfaces_.clear();
  if(gc_)xcb_free_gc(connection_,gc_);
  if(colormap_)xcb_free_colormap(connection_,colormap_);
  // Wait until all native surfaces/grabs are gone before reporting a result.
  auto* fence=xcb_get_input_focus_reply(connection_,xcb_get_input_focus(connection_),nullptr);std::free(fence);
  if(keys_)xcb_key_symbols_free(keys_);
  xcb_disconnect(connection_);connection_=nullptr;keys_=nullptr;
 }
}
void NativeRegionOverlay::cancel(Error error){if(phase_==Phase::Finished)return;QPointer<NativeRegionOverlay> guard(this);finish();if(guard)emit cancelled(error);}
}
