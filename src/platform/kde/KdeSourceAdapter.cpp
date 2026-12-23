#include "platform/ProcessStat.h"
#include "KdeSourceAdapter.h"
#include "platform/wayland/CaptureCompose.h"
#include "platform/wayland/CaptureSequence.h"
#include "platform/SessionLock.h"
#include <QGuiApplication>
#include <QCoreApplication>
#include <QScreen>
#include <QJsonArray>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QUuid>
#include <QFile>
#include <cmath>
#include "putgd/strings/platform.h"
namespace putgd {
namespace {
QList<CaptureFrame> graphicalLayout(){QList<CaptureFrame> out;for(auto* s:QGuiApplication::screens()){CaptureFrame frame;frame.identity=s->name();frame.logicalRect=s->geometry();frame.density=s->devicePixelRatio();frame.rotation=s->angleBetween(s->nativeOrientation(),s->orientation());frame.nativeRect=QRect(QPoint(qRound(s->geometry().x()*frame.density),qRound(s->geometry().y()*frame.density)),QSize(qRound(s->geometry().width()*frame.density),qRound(s->geometry().height()*frame.density)));out.append(frame);}return out;}

const QString cleanupMessage=putgd::strings::platform::failure::overlay_removal_unknown();
struct WindowSnapshot {QImage image;Error error;bool done=false;std::function<void(PayloadResult)> accepted;ResourceLimits acceptedLimits;};
PayloadResult imageResult(const QImage& image,const ResourceLimits& limits,Error error={}){if(error)return {{},error};if(image.isNull())return {{},{"capture_failed",putgd::strings::platform::kde_source_adapter::kwin_provided_no_image(),{}}};if(qint64(image.width())*image.height()>limits.imagePixels||image.sizeInBytes()>limits.imageBytes)return {{},{"input_excessive",putgd::strings::platform::failure::image_size_limit(),{}}};ClipboardPayload payload;payload.kind="image";payload.mime="image/png";payload.image=image;return {payload,{}};}
}
KdeSourceAdapter::KdeSourceAdapter(QObject* parent):QObject(parent),core_(!qobject_cast<QGuiApplication*>(QCoreApplication::instance())){connect(&outputs_,&WaylandOutputs::changed,this,[this]{if(region_.busy())region_.cancel({"display_changed",putgd::strings::platform::failure::selection_layout_changed(),{}});emit capabilitiesChanged();});connect(&capture_,&KWinCapture::changed,this,&KdeSourceAdapter::capabilitiesChanged);connect(&clipboard_,&DataControlClipboard::changed,this,&KdeSourceAdapter::capabilitiesChanged);connect(&shortcuts_,&KdeShortcuts::changed,this,&KdeSourceAdapter::capabilitiesChanged);connect(&shortcuts_,&KdeShortcuts::activated,this,&KdeSourceAdapter::shortcutActivated);connect(&clipboard_,&DataControlClipboard::keyboardChanged,this,[this]{shortcuts_.setKeyboardMap(clipboard_.keyboardMap());});shortcuts_.setKeyboardMap(clipboard_.keyboardMap());
#if defined(PUTGD_HAVE_LAYER_SHELL) && QT_VERSION >= QT_VERSION_CHECK(6,5,0)
 // Its own quiet Wayland connection, ready before the first press.
 if(core_){
  catcher_=std::make_unique<PressCatcher>();
  connect(catcher_.get(),&PressCatcher::pointer,this,[this](int kind,QPointF logical){
   if(kind==PressCatcher::Cancel){catcher_->stop();if(region_.busy())region_.cancel();return;}
   region_.relayPointer(PressCatcher::relayName(kind),logical);
  });
  connect(&region_,&WaylandRegionProcess::ended,this,[this]{catcher_->stop();});
 }
#endif
}
KdeSourceAdapter::~KdeSourceAdapter(){region_.shutdown();cancelAcquisition();clipboard_.cancel();for(auto* worker:workers_){worker->wait();delete worker;}const auto selectors=findChildren<LayerShellRegionOverlay*>(QString{},Qt::FindDirectChildrenOnly);for(auto* selector:selectors)delete selector;}
quint64 KdeSourceAdapter::clipboardRevision()const{return clipboard_.revision();}
QList<CaptureFrame> KdeSourceAdapter::layout()const{return core_?outputs_.layout():graphicalLayout();}
bool KdeSourceAdapter::unchanged(const QList<CaptureFrame>& before,quint64 revision)const{
 const auto now=layout();if(core_&&outputs_.revision()!=revision)return false;
 return sameOutputLayout(before,now);
}
QJsonObject KdeSourceAdapter::capabilities()const{
 auto region=capture_.status();auto desktop=capture_.status();auto window=capture_.status();
 const QJsonObject outputs=core_?outputs_.status():QJsonObject{{"available",!layout().isEmpty()},{"protocol","qt-screens"}};
 if(core_&&!outputs["available"].toBool()){const auto error=outputs["error"];for(auto* status:{&region,&desktop}){(*status)["available"]=false;(*status)["error"]=error;status->remove("code");}}
#if !defined(PUTGD_HAVE_LAYER_SHELL) || QT_VERSION < QT_VERSION_CHECK(6,5,0)
 region["available"]=false;region["error"]=putgd::strings::platform::failure::region_selector_missing();region.remove("code");
#endif
 if(core_&&region_.cleanupRequired()){for(auto* status:{&region,&window,&desktop}){(*status)["available"]=false;(*status)["error"]=cleanupMessage;(*status)["code"]="capture_cleanup_pending";}}
 const QJsonObject helper=region_.diagnostics();
 // One monitor and a repeat read outputs as a desktop capture does; neither needs the selector.
 auto monitor=desktop;auto repeat=desktop;repeat["remembered"]=lastRegion_.has_value();
 // The countdown pill is a layer surface of the region helper.
 QJsonObject delay{{"available",region["available"].toBool()},{"seconds",QJsonArray{3,5,10}},{"indicator","layer-surface"}};if(!region["available"].toBool())delay["error"]=region["error"];
 if(core_)region["helper"]=helper;
 QJsonObject shortcuts{{"holder","kde"},{"available",shortcuts_.available()},{"bindings",shortcuts_.status()}};
 if(!shortcuts_.available()&&!shortcuts_.error().isEmpty())shortcuts["error"]=shortcuts_.error();
 return {{"adapter","kde-wayland"},{"resident",core_?"qt-core":"qt-widgets"},{"captureHelper",helper},{"outputs",outputs},{"capture",QJsonObject{{"region",region},{"text",region},{"copyimage",region},{"window",window},{"desktop",desktop},{"monitor",monitor},{"repeat",repeat}}},{"delay",delay},{"clipboard",clipboard_.status()},{"shortcuts",shortcuts}};
}
SourceAdapter::PreparedAcquisition KdeSourceAdapter::prepareAcquisition(const QString& requested){
 // Copy text (#1428) selects exactly as a region does, with the same selector,
 // cleanup and fence; only Repeat's memory is left alone.
 const bool text=SourceAdapter::regionOnly(requested);const QString action=text?QStringLiteral("region"):requested;
 QPointer<KdeSourceAdapter> guard(this);
 if(action=="clipboard"){const auto revision=clipboard_.revision();return [guard,revision](const ResourceLimits& limits,std::function<void(PayloadResult)> cb){if(guard)guard->clipboard_.acquire(limits,std::move(cb),revision);else cb({{},{"source_unavailable",putgd::strings::platform::failure::adapter_closed(),{}}});};}
 if(action=="window"){
  if(core_&&region_.cleanupRequired())return [](const ResourceLimits&,std::function<void(PayloadResult)> cb){cb({{},{"capture_cleanup_pending",cleanupMessage,{}}});};
  if(region_.busy())return [](const ResourceLimits&,std::function<void(PayloadResult)> cb){cb({{},{"busy_selecting",putgd::strings::platform::failure::selection_active(),{}}});};
  if(!core_&&QGuiApplication::applicationState()==Qt::ApplicationActive&&QGuiApplication::focusWindow())return [](const ResourceLimits&,std::function<void(PayloadResult)> cb){cb({{},{"target_unavailable",putgd::strings::platform::failure::own_window(),{}}});};
  // ScreenShot2 freezes active focus at method invocation. Starting this bounded
  // request now prevents persistence or GUI focus changes from retargeting it.
  auto snapshot=std::make_shared<WindowSnapshot>();const auto generation=generation_;
  // Keep the invocation's helper state even if that process exits or restarts
  // while ScreenShot2 transfers the frozen window's pixels.
  const bool checkUi=uiProcess_!=0;
  auto complete=[guard,snapshot,generation](QImage image,Error error){
   snapshot->done=true;
   if(!guard||guard->generation_!=generation)snapshot->error={"cancelled",putgd::strings::platform::failure::window_cancelled(),{}};
   else{snapshot->error=std::move(error);if(!snapshot->error)snapshot->image=std::move(image);}
   if(snapshot->accepted){auto cb=std::move(snapshot->accepted);cb(imageResult(snapshot->image,snapshot->acceptedLimits,snapshot->error));}
  };
  capture_.request("CaptureActiveWindow",{},limits_,[guard,checkUi,complete](QImage image,QVariantMap metadata,Error error){
   if(error||!checkUi||!guard){complete(std::move(image),std::move(error));return;}
   // Inspect the returned UUID, never current focus. No image leaves this
   // adapter for persistence/publication until the native identity is checked.
   guard->verifyExternalWindow(metadata.value("windowId").toString(),[complete,image=std::move(image)](Error error)mutable{complete(std::move(image),std::move(error));});
  });
  return [guard,snapshot,generation](const ResourceLimits& limits,std::function<void(PayloadResult)> cb){if(!guard||guard->generation_!=generation){cb({{},{"cancelled",putgd::strings::platform::failure::window_cancelled(),{}}});return;}if(snapshot->done)cb(imageResult(snapshot->image,limits,snapshot->error));else{snapshot->acceptedLimits=limits;snapshot->accepted=std::move(cb);}};
 }
 const auto frozen=layout();const auto revision=core_?outputs_.revision():0;
 if(action=="monitor"){
  // The pointer's output is frozen now, at invocation, as a window's focus is.
  struct PointerSnapshot {QRectF selection;Error error;bool done=false;std::function<void()> ready;};
  auto snapshot=std::make_shared<PointerSnapshot>();const auto generation=generation_;
  windows_.pointer([snapshot,frozen](Error error,QPointF position){
   snapshot->done=true;
   if(error)snapshot->error={"capture_target",putgd::strings::platform::kde_source_adapter::kwin_did_not_report_the(),{{"reason",error.message}}};
   else if(const auto* frame=outputAt(frozen,position))snapshot->selection=frame->logicalRect;
   else snapshot->error={"capture_target",putgd::strings::platform::kde_source_adapter::the_pointer_is_not_over(),{}};
   if(auto ready=std::exchange(snapshot->ready,{}))ready();
  });
  return [guard,snapshot,frozen,revision,generation](const ResourceLimits& limits,std::function<void(PayloadResult)> cb){
   auto proceed=[guard,snapshot,frozen,revision,generation,limits,cb=std::move(cb)]()mutable{
    if(!guard||guard->generation_!=generation){cb({{},{"cancelled",putgd::strings::platform::failure::monitor_cancelled(),{}}});return;}
    if(snapshot->error){cb({{},snapshot->error});return;}
    guard->captureArea(frozen,revision,snapshot->selection,limits,std::move(cb));
   };
   if(snapshot->done)proceed();else snapshot->ready=std::move(proceed);
  };
 }
 if(action=="repeat"){
  Error error;QRectF selection;
  if(!lastRegion_)error=noLastRegion();
  else if(!sameOutputLayout(lastRegion_->layout,frozen))error=lastRegionLayoutChanged();
  else selection=lastRegion_->rectangle;
  return [guard,frozen,revision,error,selection](const ResourceLimits& limits,std::function<void(PayloadResult)> cb){
   if(error){cb({{},error});return;}
   if(!guard){cb({{},{"source_unavailable",putgd::strings::platform::failure::adapter_closed(),{}}});return;}
   guard->captureArea(frozen,revision,selection,limits,std::move(cb));
  };
 }
 return [guard,action,frozen,revision,text,outcome=captureOutcome_,screenshot=action=="region"&&regionScreenshotFirst_,delay=action=="region"&&!regionScreenshotFirst_?captureDelay_:0](const ResourceLimits& limits,std::function<void(PayloadResult)> cb){if(!guard){cb({{},{"source_unavailable",putgd::strings::platform::failure::adapter_closed(),{}}});return;}guard->capture(action,frozen,revision,limits,std::move(cb),outcome,screenshot,delay,!text);};
}
void KdeSourceAdapter::captureArea(QList<CaptureFrame> frozen,quint64 revision,QRectF selection,ResourceLimits limits,std::function<void(PayloadResult)> cb){
 if(core_&&region_.cleanupRequired()){cb({{},{"capture_cleanup_pending",cleanupMessage,{}}});return;}
 if(overlay_||region_.busy()){cb({{},{"busy_selecting",putgd::strings::platform::failure::selection_active(),{}}});return;}
 if(frozen.isEmpty()||!unchanged(frozen,revision)){cb({{},{"display_changed",putgd::strings::platform::failure::layout_changed_before_capture(),{}}});return;}
 captureScreens(std::move(frozen),revision,selection,limits,std::move(cb));
}
std::function<void(PayloadResult)> KdeSourceAdapter::remembering(QRectF selection,QList<CaptureFrame> layout,std::function<void(PayloadResult)> cb,bool remember){
 if(!remember)return cb;
 QPointer<KdeSourceAdapter> guard(this);for(auto& frame:layout)frame.pixels={};
 return [guard,selection,layout=std::move(layout),cb=std::move(cb)](PayloadResult result)mutable{
  if(guard&&!result.error)guard->lastRegion_=RegionMemory{selection,std::move(layout)};
  cb(std::move(result));
 };
}
void KdeSourceAdapter::lockGate(int delay,std::function<void(Error)> next){
 if(delay<=0){next({});return;}
 // The screen may lock while the picture still waits for the tray menu (#3331), so the check waits with it.
 if(pixelsHeld()){
  afterHold([guard=QPointer<KdeSourceAdapter>(this),generation=generation_,delay,next=std::move(next)]{
   if(!guard||guard->generation_!=generation){next({"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}});return;}
   guard->lockGate(delay,next);
  });
  return;
 }
 sessionLocked([next=std::move(next)](bool locked){next(locked?lockedError():Error{});});
}
void KdeSourceAdapter::countdown(int seconds,std::function<void(Error)> reply){
 if(overlay_||region_.busy()){reply({"busy_selecting",putgd::strings::platform::failure::selection_active(),{}});return;}
 CountdownProcess::Locate locate;
 if(const auto outputs=layout();outputs.size()>1)locate=[this,outputs](std::function<void(const QString&)> answer){
  windows_.pointer([outputs,answer=std::move(answer)](Error error,QPointF position){const auto* output=error?nullptr:outputAt(outputs,position);answer(output?output->identity:QString{});});
 };
 countdown_.start(seconds,captureAppearance_,std::move(reply),locate);
}
void KdeSourceAdapter::sessionLocked(std::function<void(bool)> reply){querySessionLocked(this,std::move(reply));}
void KdeSourceAdapter::shortcutActivated(const QString& action){
#if defined(PUTGD_HAVE_LAYER_SHELL) && QT_VERSION >= QT_VERSION_CHECK(6,5,0)
 const bool live=core_&&SourceAdapter::selectsRegion(action)&&!regionScreenshotFirst_&&!overlay_&&!region_.busy()&&!region_.cleanupRequired();
 if(live) {
  // First thing at the press, as X11's crosshair hold: the crosshair in about a
  // frame, and the selector's helper loading while the operation is accepted.
  QList<PressCatcher::Area> areas;for(const auto& frame:layout())areas.append({frame.identity,frame.logicalRect});
  // No keyboard: until the selector takes it, keys still reach the focused window.
  if(catcher_&&catcher_->start(areas,{.crosshair=true,.keyboard=false,.tiny=true,.handOver=true}))region_.armPointerRelay();
  region_.prestart();
 }
 emit actionRequested(action);
 // The press opened no selector (refused, or a countdown first): nothing waits.
 if(live&&!region_.busy()){if(catcher_)catcher_->stop();region_.disarmPointerRelay();region_.dropPrestart();}
#else
 emit actionRequested(action);
#endif
}
SourceAdapter::PreparedAcquisition KdeSourceAdapter::prepareAcquisition(const QString& requested,const ResourceLimits& acceptedLimits,std::function<void(Error)> terminal,std::function<void()> released){
 const bool text=SourceAdapter::regionOnly(requested);const QString action=text?QStringLiteral("region"):requested;
#if defined(PUTGD_HAVE_LAYER_SHELL) && QT_VERSION >= QT_VERSION_CHECK(6,5,0)
 // The selector returns geometry only, so it need not wait for the two journal
 // saves; the pixels still do. Every other case keeps its path through capture().
 const auto frozen=core_&&action=="region"&&!regionScreenshotFirst_?layout():QList<CaptureFrame>{};
 const auto revision=core_?outputs_.revision():0;
 if(!frozen.isEmpty()&&!overlay_&&!region_.busy()&&!region_.cleanupRequired()&&unchanged(frozen,revision)){
  QPointer<KdeSourceAdapter> guard(this);const auto generation=generation_;const int delay=captureDelay_;
  region_.setDelaySeconds(delay);
  auto ticket=region_.prepare(frozen,captureOutcome_,captureAppearance_,std::move(terminal),std::move(released));
  return [guard,ticket,frozen,revision,acceptedLimits,generation,delay,text](const ResourceLimits& limits,std::function<void(PayloadResult)> cb){
   if(!guard){cb({{},{"source_unavailable",putgd::strings::platform::failure::adapter_closed(),{}}});return;}
   if(limits.imagePixels!=acceptedLimits.imagePixels||limits.imageBytes!=acceptedLimits.imageBytes||limits.maxFileBytes!=acceptedLimits.maxFileBytes){guard->region_.discard(ticket);cb({{},{"input_excessive",putgd::strings::platform::failure::limits_changed(),{}}});return;}
   guard->region_.begin(ticket,CaptureSequence::afterSelection(guard,frozen,revision,limits,generation,delay,!text,std::move(cb)));
  };
 }
#else
 Q_UNUSED(acceptedLimits);Q_UNUSED(terminal);
#endif
 if(released)released();
 return prepareAcquisition(requested);
}
void KdeSourceAdapter::verifyExternalWindow(const QString& windowId,std::function<void(Error)> reply){
 const QUuid frozenId(windowId);
 if(frozenId.isNull()){reply({"target_unavailable",putgd::strings::platform::kde_source_adapter::kwin_did_not_identify_the(),{}});return;}
 auto message=QDBusMessage::createMethodCall("org.kde.KWin","/KWin","org.kde.KWin","getWindowInfo");message.setArguments({windowId});message.setAutoStartService(false);
 auto* call=new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message,1000),this);
 connect(call,&QDBusPendingCallWatcher::finished,this,[call,frozenId,reply=std::move(reply)]()mutable{
  const QDBusPendingReply<QVariantMap> result=*call;call->deleteLater();
  const auto info=result.isError()?QVariantMap{}:result.value();
  const auto text=[](const QVariant& value){return value.metaType().id()==QMetaType::QString||value.metaType().id()==QMetaType::QByteArray;};
  if(result.isError()||!text(info.value("uuid"))||QUuid(info.value("uuid").toString())!=frozenId||!text(info.value("resourceClass"))||!text(info.value("desktopFile"))){reply({"target_unavailable",putgd::strings::platform::kde_source_adapter::kwin_could_not_verify_the(),{}});return;}
  // Plasma 6.3/6.6 exposes the native xdg app ID here, not a verified PID.
  // The supervised helper sets this dedicated ID before creating any surface.
  if(info.value("resourceClass").toString()=="putgd-ui"||info.value("desktopFile").toString()=="putgd-ui"){reply({"target_unavailable",putgd::strings::platform::failure::own_window(),{}});return;}
  reply({});
 });
}
void KdeSourceAdapter::listWindows(RecordingWindows::Reply reply){
 const qint64 resident=QCoreApplication::applicationPid(),ui=uiProcess_;
 // KWin lists the native helper PID: UI/editor/recorder are direct QProcess
 // children (#1278), so preserve the direct-child rule shared with X11.
 constexpr int residentAncestorDepth=1;
 const auto parent=[residentAncestorDepth](qint64 pid)->qint64{return ancestorProcess(pid,residentAncestorDepth);};
 windows_.list([resident,ui,parent](const QJsonObject& w){
  const auto pid=qint64(w["pid"].toDouble());
  if(w["resourceClass"].toString()=="putgd-ui"||w["desktopFile"].toString()=="putgd-ui")return true;
  return pid>0&&(pid==resident||(ui>0&&pid==ui)||parent(pid)==resident);
 },std::move(reply));
}
void KdeSourceAdapter::acquire(const QString& action,const ResourceLimits& limits,std::function<void(PayloadResult)> cb){prepareAcquisition(action)(limits,std::move(cb));}
void KdeSourceAdapter::capture(QString action,QList<CaptureFrame> frozen,quint64 revision,ResourceLimits limits,std::function<void(PayloadResult)> cb,const QString& outcome,bool screenshotFirst,int delay,bool remember){
 if(action!="region"&&action!="desktop"){cb({{},{"source_unsupported",putgd::strings::platform::failure::unknown_capture(),{}}});return;}
 if(core_&&region_.cleanupRequired()){cb({{},{"capture_cleanup_pending",cleanupMessage,{}}});return;}
#if !defined(PUTGD_HAVE_LAYER_SHELL) || QT_VERSION < QT_VERSION_CHECK(6,5,0)
 if(action=="region"){cb({{},{"region_unavailable",putgd::strings::platform::failure::region_selector_missing(),{}}});return;}
#endif
 if(overlay_||region_.busy()){cb({{},{"busy_selecting",putgd::strings::platform::failure::selection_active(),{}}});return;}
 if(frozen.isEmpty()||!unchanged(frozen,revision)){cb({{},{"display_changed",putgd::strings::platform::failure::layout_changed_before_capture(),{}}});return;}
 if(action=="region"&&screenshotFirst){selectFrozen(std::move(frozen),revision,limits,std::move(cb),outcome,remember);return;}
 if(action=="region"){
  if(core_){
   const auto generation=generation_;QPointer<KdeSourceAdapter> guard(this);
   region_.setDelaySeconds(delay);
   region_.start(frozen,CaptureSequence::afterSelection(guard,frozen,revision,limits,generation,delay,remember,std::move(cb)),outcome,{},captureAppearance_);return;
  }
  auto* selector=new LayerShellRegionOverlay(frozen,this,false,outcome);overlay_=selector;auto reply=std::make_shared<std::function<void(PayloadResult)>>(std::move(cb));const auto generation=generation_;
  connect(selector,&LayerShellRegionOverlay::selected,this,[this,selector,frozen,revision,limits,reply,generation,delay,remember](QRectF selection){
   overlay_=nullptr;
   connect(selector,&QObject::destroyed,this,[this,frozen,revision,selection,limits,reply,generation,delay,remember]{
    if(generation!=generation_){(*reply)({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
    const auto read=[this,frozen,revision,selection,limits,reply,generation,remember](Error error){
     if(generation!=generation_){(*reply)({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
     if(error){(*reply)({{},std::move(error)});return;}
     captureScreens(frozen,revision,selection,limits,remembering(selection,frozen,std::move(*reply),remember));
    };
    // Area first, then the countdown, then the pixels (#1363).
    if(delay<=0){read({});return;}
    countdown(delay,[this,delay,read](Error error){if(error)read(std::move(error));else lockGate(delay,read);});
   });
   selector->deleteLater();
  });
  connect(selector,&LayerShellRegionOverlay::cancelled,this,[this,selector,reply](Error error){overlay_=nullptr;selector->deleteLater();(*reply)({{},error});});selector->start();return;
 }
 QRectF bounds;for(const auto& frame:std::as_const(frozen))bounds=bounds.united(frame.logicalRect);captureScreens(std::move(frozen),revision,bounds,limits,std::move(cb));
}
void KdeSourceAdapter::captureScreens(QList<CaptureFrame> frozen,quint64 revision,QRectF selection,ResourceLimits limits,std::function<void(PayloadResult)> cb){
 QPointer<KdeSourceAdapter> guard(this);auto layout=frozen;
 if(pixelsHeld()){
  const auto generation=generation_;
  afterHold([guard,frozen=std::move(frozen),revision,selection,limits,generation,cb=std::move(cb)]{
   if(!guard||guard->generation_!=generation){cb({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
   guard->captureScreens(frozen,revision,selection,limits,cb);
  });
  return;
 }
 // Only the outputs the selection touches are read; a desktop capture's selection is all of them.
 QList<CaptureFrame> needed;for(const auto& frame:std::as_const(frozen))if(frame.logicalRect.intersects(selection))needed.append(frame);
 if(needed.isEmpty()){cb({{},{"capture_geometry",putgd::strings::platform::failure::outside_outputs(),{}}});return;}
 captureFrames(std::move(needed),layout,revision,limits,[guard,layout,revision,selection,limits,cb=std::move(cb)](QList<CaptureFrame> frames,Error error)mutable{
  if(error){cb({{},error});return;}
  if(!guard){cb({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
  guard->compose(std::move(frames),std::move(layout),revision,selection,limits,std::move(cb));
 });
}
void KdeSourceAdapter::selectFrozen(QList<CaptureFrame> frozen,quint64 revision,ResourceLimits limits,std::function<void(PayloadResult)> cb,const QString& outcome,bool remember){
 QPointer<KdeSourceAdapter> guard(this);const auto generation=generation_;auto layout=frozen;
 // Read every output before any selector surface maps; open menus stay in frame.
 captureFrames(std::move(frozen),layout,revision,limits,[guard,layout,revision,limits,generation,outcome,remember,cb=std::move(cb)](QList<CaptureFrame> frames,Error error)mutable{
  if(error){if(!error.details.contains("stage"))error.details["stage"]="freeze";cb({{},error});return;}
  if(!guard||guard->generation_!=generation){cb({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
  auto pixels=std::make_shared<QList<CaptureFrame>>(std::move(frames));auto reply=std::make_shared<std::function<void(PayloadResult)>>(std::move(cb));
  // The result is cut from the same frames; nothing is read again.
  auto selected=[guard,layout,revision,limits,generation,pixels,reply,remember](QRectF selection,Error error){
   if(!guard||guard->generation_!=generation){(*reply)({{},{"cancelled",putgd::strings::platform::failure::desktop_cancelled(),{}}});return;}
   if(error){(*reply)({{},std::move(error)});return;}
   if(!guard->unchanged(layout,revision)){(*reply)({{},{"display_changed",putgd::strings::platform::failure::selection_layout_changed(),{}}});return;}
   guard->compose(std::move(*pixels),layout,revision,selection,limits,guard->remembering(selection,layout,std::move(*reply),remember));
  };
  if(guard->core_){guard->region_.start(layout,std::move(selected),outcome,*pixels,guard->captureAppearance_);return;}
  auto* selector=new LayerShellRegionOverlay(*pixels,guard,false,outcome,true);guard->overlay_=selector;
  connect(selector,&LayerShellRegionOverlay::selected,guard,[guard,selector,selected](QRectF selection){
   guard->overlay_=nullptr;connect(selector,&QObject::destroyed,guard,[selected,selection]{selected(selection,{});});selector->deleteLater();
  });
  connect(selector,&LayerShellRegionOverlay::cancelled,guard,[guard,selector,selected](Error error){guard->overlay_=nullptr;selector->deleteLater();selected({},std::move(error));});
  selector->start();
 });
}
void KdeSourceAdapter::captureFrames(QList<CaptureFrame> frames,QList<CaptureFrame> frozen,quint64 revision,ResourceLimits limits,std::function<void(QList<CaptureFrame>,Error)> cb){
 // frames: the outputs to read; frozen: the whole layout, which must not change.
 // Qt screen DPR may be rounded on fractional Wayland outputs. Enforce image
 // budgets against ScreenShot2 native metadata, never guessed Qt pixel counts.
 QPointer<KdeSourceAdapter> guard(this);
 CaptureSequence::readFrames(guard,std::move(frames),std::move(frozen),revision,limits,
  [guard](const CaptureFrame& frame,const ResourceLimits& remaining,CaptureSequence::FrameReply reply){
   guard->capture_.request("CaptureScreen",{frame.identity},remaining,[reply=std::move(reply)](QImage image,QVariantMap metadata,Error error){reply(std::move(image),std::move(metadata),std::move(error));});
  },
  [](CaptureFrame& frame,QImage image,const QVariantMap& metadata,const ResourceLimits& remaining)->Error{
   if(metadata.value("screen").toString()!=frame.identity)return {"capture_metadata",putgd::strings::platform::kde_source_adapter::kwin_returned_a_different_capture(),{}};
   const auto scale=metadata.value("scale").toDouble();
   if(std::abs(image.width()/scale-frame.logicalRect.width())>1.0||std::abs(image.height()/scale-frame.logicalRect.height())>1.0)return {"display_changed",putgd::strings::platform::failure::monitor_layout_changed(),{}};
   const auto pixels=qint64(image.width())*image.height();
   if(pixels>remaining.imagePixels)return {"input_excessive",putgd::strings::platform::kde_source_adapter::captured_desktop_exceeds_the_image(),{}};
   if(image.sizeInBytes()>remaining.imageBytes)return {"input_excessive",putgd::strings::platform::failure::desktop_image_limit(),{}};
   frame.pixels=std::move(image);frame.density=scale;
   frame.nativeRect=QRect(QPoint(qRound(frame.logicalRect.x()*scale),qRound(frame.logicalRect.y()*scale)),frame.pixels.size());
   return {};
  },std::move(cb));
}
void KdeSourceAdapter::compose(QList<CaptureFrame> frames,QList<CaptureFrame> frozen,quint64 revision,QRectF selection,const ResourceLimits& limits,std::function<void(PayloadResult)> cb){
 const auto generation=generation_;auto result=std::make_shared<PayloadResult>();auto* worker=QThread::create([frames=std::move(frames),selection,limits,result]{result->payload.image=composeOutputFrames(frames,selection,std::min(limits.imagePixels,limits.imageBytes/4),result->error);result->payload.kind="image";result->payload.mime="image/png";});workers_.append(worker);
 connect(worker,&QThread::finished,this,[this,worker,generation,frozen=std::move(frozen),revision,result,cb=std::move(cb)]()mutable{workers_.removeOne(worker);worker->deleteLater();if(generation!=generation_)cb({{},{"cancelled",putgd::strings::platform::failure::capture_cancelled(),{}}});else if(!unchanged(frozen,revision))cb({{},{"display_changed",putgd::strings::platform::failure::layout_changed(),{}}});else cb(std::move(*result));});worker->start();
}
void KdeSourceAdapter::cancelAcquisition(){countdown_.cancel();++generation_;capture_.cancel();clipboard_.cancel();region_.cancel();if(overlay_)overlay_->cancel();runHeldReads();}
void KdeSourceAdapter::copy(const CopyPayload& payload,std::function<void(Error)> cb){clipboard_.copy(payload,std::move(cb));}
void KdeSourceAdapter::invalidateCopyEligibility(){clipboard_.invalidateCopyEligibility();}
void KdeSourceAdapter::bindShortcuts(const QHash<QString,QString>& desired){shortcuts_.bind(desired);}
}
