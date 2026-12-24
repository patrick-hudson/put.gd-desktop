#include "ScrollCaptureService.h"
#include "core/EditorJob.h"
#include "core/CommandText.h"
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QFile>
#include <QJsonArray>
#include <QPointer>
#include <QTimer>
#include <QCryptographicHash>
#include <QtEndian>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include "putgd/strings/resident.h"
namespace putgd {
namespace {
Error invalid(){return {"invalid_request",putgd::strings::resident::scroll_capture_service::invalid_scrolling_capture_parameters(),{}};}
bool rect(const QJsonValue& v){if(!v.isArray()||v.toArray().size()!=4)return false;const auto a=v.toArray();for(const auto& n:a)if(!n.isDouble()||n.toDouble()!=n.toInteger()||qAbs(n.toDouble())>1000000)return false;return a[2].toInt()>=64&&a[3].toInt()>=64;}
bool fields(const QJsonObject& p,QStringList allowed){for(auto i=p.begin();i!=p.end();++i)if(!allowed.contains(i.key()))return false;return true;}
}
ScrollCaptureService::ScrollCaptureService(QString root,Host host,QObject* parent):QObject(parent),root_(std::move(root)),host_(std::move(host)){clock_.start();holdTimer_.setSingleShot(true);connect(&holdTimer_,&QTimer::timeout,this,&ScrollCaptureService::releaseHeld);QDir().mkpath(root_);QFile::setPermissions(root_,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);RecordingService::discardStaging(root_);setBackend(std::make_unique<UnavailableScrollBackend>());}
ScrollCaptureService::~ScrollCaptureService(){shutdown();}
void ScrollCaptureService::setBackend(std::unique_ptr<ScrollBackend> backend){if(active())return;backend_=std::move(backend);QPointer<ScrollCaptureService> g(this);backend_->setEventSink([g](QJsonObject e){if(g)QMetaObject::invokeMethod(g,[g,e]{if(g)g->event(e);},Qt::QueuedConnection);});}
QJsonObject ScrollCaptureService::capabilities()const{
 auto c=backend_->capabilities();
 if(c["reason"]=="scroll_not_probed"||c["reason"]=="scroll_probe_pending"||c["reason"]=="scroll_probe_failed"||c["reason"]=="scroll_probe_timeout")backend_->refreshCapabilities([]{},false);
 if(c["available"].toBool()&&shell_&&!shell_->selectsRegions()){
  const auto error=shell_->regionError();
  c["available"]=false;c["reason"]=error.code;c["message"]=error.message;c["error"]=error.toJson();
 }
 c["maxHeight"]=host_.settings().scrollCaptureMaxHeight;
 return c;
}
void ScrollCaptureService::update(QString state){
 // From the start of a capture, before its first progress: nothing is lost
 // yet and the bar offers Auto-scroll (#2708).
 if(state=="capturing"&&!view_.contains("autoScrollAvailable"))view_["autoScrollAvailable"]=true;
 if(shell_&&view_.contains("rect")&&(state=="capturing"||state=="ready")){
  const QJsonObject frame{{"rect",view_["rect"]},{"kind","region"},{"state",state=="capturing"?"recording":"ready"},{"pid",double(backend_->processId(id_))}};
  if(frame!=shownFrame_){shownFrame_=frame;shell_->showFrame(frame,[](Error,QJsonObject){});}
 }
 view_["state"]=state;op_.phase=state;host_.observe(op_);
}
void ScrollCaptureService::holdStart(int ms,bool fromNow){
 const qint64 until=clock_.elapsed()+std::clamp(ms,0,5000);
 notBefore_=fromNow?until:std::max(notBefore_,until);
 if(held_)holdTimer_.start(int(std::max<qint64>(0,notBefore_-clock_.elapsed())));
}
void ScrollCaptureService::failPreparation(Error error){
 if(!active()||view_["state"]=="capturing"||view_["state"]=="finishing")return;
 terminate(error);notBefore_=0;holdTimer_.stop();releaseHeld();
}
void ScrollCaptureService::maybeStartHelper(){
 if(!helperAutoStart_||!pending_.isEmpty()||view_["state"]!="ready"||!active())return;
 helperAutoStart_=false;command("start",{{"id",id_}},[](Error,QJsonObject){});
}
// The hold is over, or was moved: the command it kept back runs, or waits on.
void ScrollCaptureService::releaseHeld(){
 if(!heldRun_)return;
 if(clock_.elapsed()<notBefore_){holdTimer_.start(int(notBefore_-clock_.elapsed()));return;}
 held_=false;std::exchange(heldRun_,{})();
}
// Pressed again, an action's own key is Done; the other scroll action never finishes a capture that goes elsewhere (#2183).
void ScrollCaptureService::invoke(bool edit,JsonReply reply){if(active()){if(edit!=edit_){reply({"scroll_active",putgd::strings::resident::failure::scroll_active(),{{"operationId",id_}}},{});return;}command("stop",{{"id",id_}},reply);return;}prepare({},edit,true,reply);}
void ScrollCaptureService::prepare(QJsonObject p,bool edit,bool autoStart,JsonReply reply){
 QPointer<ScrollCaptureService> g(this);
 backend_->refreshCapabilities([g,p,edit,autoStart,reply]{if(g)QMetaObject::invokeMethod(g,[g,p,edit,autoStart,reply]{if(g)g->prepareProbed(p,edit,autoStart,reply);},Qt::QueuedConnection);});
}
void ScrollCaptureService::prepareProbed(QJsonObject p,bool edit,bool autoStart,JsonReply reply){
 if(!fields(p,{"rect","maxHeight","driver"})||(p.contains("driver")&&p["driver"]!="user"&&p["driver"]!="putgd")||(p.contains("rect")&&!rect(p["rect"]))||(p.contains("maxHeight")&&(!p["maxHeight"].isDouble()||p["maxHeight"].toDouble()!=p["maxHeight"].toInt()||p["maxHeight"].toInt()<2000||p["maxHeight"].toInt()>60000))){reply(invalid(),{});return;}
 if(active()){reply({"scroll_active",putgd::strings::resident::failure::scroll_active(),{{"operationId",id_}}},{});return;}
 const auto snapshot=host_.settings();const auto route=snapshot.actions.value(edit?"edit":"scroll");
 if(!(route.destination=="upload"&&!route.profileId.isEmpty())&&!snapshot.archive.keepUploads){reply({"output_required",putgd::strings::resident::failure::output_disabled(),{}},{});return;}
 const auto backend=backend_->capabilities();
 if(!backend["available"].toBool()){const auto message=backend["message"].toString();reply({"scroll_unavailable",message.isEmpty()?putgd::strings::resident::failure::scroll_unavailable():message,{{"reason",backend["reason"]}}},{});return;}
 // No selector in this build: no capture, for a caller that names the rectangle either (see probeScroll).
 if(!shell_&&backend["selection"]=="none"){reply({"scroll_unavailable",putgd::strings::resident::scroll_capture_service::desktop_doesnt_have_a_region(),{{"reason","region_unavailable"}}},{});return;}
 if(shell_&&!shell_->selectsRegions()){reply(shell_->regionError(),{});return;}
 op_={};op_.action=edit?"edit":"scroll";if(auto e=host_.accept(op_)){reply(e,{});return;}
 // A command an earlier session's hold still keeps back is answered now: its session has ended.
 notBefore_=0;holdTimer_.stop();releaseHeld();
 shownFrame_={};edit_=edit;id_=op_.id;held_=false;cancelling_=false;emit preparing();directory_=root_+"/"+id_;QDir().mkpath(directory_);QFile::setPermissions(directory_,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
 op_.advance(OperationState::Acquiring);view_={{"id",id_},{"operationId",id_},{"state","preparing"},{"height",0},{"steps",0},{"pixelsPerNotch",0},{"placed",0},{"skipped",0}};
 const auto settings=op_.settings;p["maxHeight"]=p["maxHeight"].toInt(settings.scrollCaptureMaxHeight);p["fromTop"]=settings.scrollCaptureFromTop;p["autoStart"]=autoStart;
 // #1515: who turns the page at the start (the setting, unless the caller says), and the key that finishes it here (the `scroll` hotkey pressed again).
 if(!p.contains("driver"))p["driver"]=settings.scrollCaptureAutoScroll?"putgd":"user";
 view_["driver"]=p["driver"];view_["paused"]=false;
 // An edit's own key (#2183) is Capture scrolling region & edit's.
 // The key the desktop confirms for it (commandtext::boundHotkey), else the configured one.
 {const auto action=edit?Settings::scrollEditActionName():QStringLiteral("scroll");const auto configured=settings.actions.value(action).shortcut;
  const auto bound=host_.shortcuts?commandtext::boundHotkey(host_.shortcuts(),action,configured):QString{};
  const auto key=commandtext::hotkeyText(bound.isEmpty()?configured:bound);if(!key.isEmpty())p["finishKey"]=key;}
 // #2183: the editor route captures the whole page too. A result over the editor's admission opens the
 // editor's Too large to edit panel instead, which offers it without editing; it is never cut to fit.
 p["maxPixels"]=double(std::min<qint64>(settings.limits.imagePixels,settings.limits.imageBytes/4));
 shellAutoStart_=shell_&&autoStart;helperAutoStart_=!shell_&&autoStart;shellPlacing_=false;
 if(shell_||helperAutoStart_)p["autoStart"]=false;
 p["selection"]=shell_?"shell":"helper";
 // GNOME (#1531): the Shell can tell the helper where the pointer moves while auto-scroll runs.
 if(shell_&&shell_->watchesPointer())p["shellPointer"]=true;
 requestedCap_=p["maxHeight"].toInt();const auto id=id_;QPointer<ScrollCaptureService> g(this);
 host_.persist(op_,[g,id,p,reply](Error e){if(!g)return;if(g->id_!=id){reply({"cancelled",putgd::strings::resident::scroll_capture_service::scrolling_capture_ended(),{}},{});return;}if(e){g->terminate(e);reply(e,{});return;}
 g->backend_->prepare(id,p,g->directory_,[g,id,p,reply](Error e,QJsonObject result){if(!g)return;QMetaObject::invokeMethod(g,[g,id,p,e,result,reply]{if(!g)return;if(g->id_!=id){reply({"cancelled",putgd::strings::resident::scroll_capture_service::scrolling_capture_ended(),{}},{});return;}if(e){g->terminate(e);reply(e,{});return;}g->update(result["state"].toString("selecting"));if(p.contains("rect")){g->view_["rect"]=p["rect"];if(g->shell_)g->placeShellBar();}reply({},g->view_);g->maybeStartHelper();
 if(g->shell_&&!p.contains("rect")){g->shellSelecting_=true;g->shell_->selectRegion([g,id](Error e,QJsonObject r){if(!g||g->id_!=id||!g->shellSelecting_)return;g->shellSelecting_=false;if(e){g->terminate(e,e.code=="cancelled");return;}g->command("select",{{"id",id},{"rect",r["rect"]}},[](Error,QJsonObject){});});}
 },Qt::QueuedConnection);});});
}
void ScrollCaptureService::command(const QString& cmd,const QJsonObject& p,JsonReply reply){
 if(cmd=="capabilities"){if(!p.isEmpty()){reply(invalid(),{});return;}QPointer<ScrollCaptureService> g(this);backend_->refreshCapabilities([g,reply]{if(g)QMetaObject::invokeMethod(g,[g,reply]{if(g)reply({},g->capabilities());},Qt::QueuedConnection);});return;}
 if(cmd=="prepare"){prepare(p,false,false,reply);return;}
 if(!QStringList{"select","start","autoScroll","pause","resume","stop","cancel","inspect"}.contains(cmd)||!fields(p,cmd=="select"?QStringList{"id","rect"}:cmd=="autoScroll"?QStringList{"id","on"}:QStringList{"id"})||!p["id"].isString()||p["id"].toString().isEmpty()||(cmd=="select"&&!rect(p["rect"]))||(cmd=="autoScroll"&&!p["on"].isBool())){reply(invalid(),{});return;}
 const auto id=p["id"].toString();if(cmd=="inspect"&&results_.contains(id)){reply({},results_[id]);return;}
 if(id!=id_){reply({"scroll_not_found",putgd::strings::resident::scroll_capture_service::no_scrolling_capture_has_id(),{}},{});return;}
 if(cmd=="inspect"){reply({},view_);return;}
 // What was taken off the screen for this capture gets its time to go before a frame can be read.
 if((cmd=="start"||cmd=="select")&&clock_.elapsed()<notBefore_){
  if(held_){reply({"scroll_busy",putgd::strings::resident::scroll_capture_service::a_scroll_command_is_pending(),{}},{});return;}
  held_=true;
  heldRun_=[this,id,cmd,p,reply]{if(id_!=id){const auto e=results_.value(id)["error"].toObject();if(!e["code"].toString().isEmpty())reply({e["code"].toString(),e["message"].toString(),e["details"].toObject()},{});else reply({"scroll_not_found",putgd::strings::resident::scroll_capture_service::session_ended(),{}},{});return;}notBefore_=0;command(cmd,p,reply);};
  holdTimer_.start(int(notBefore_-clock_.elapsed()));
  return;
 }
 // GNOME: `ready` is answered while the Shell still places the bar. A start
 // that arrives meanwhile waits for the placement; it is not refused.
 if(cmd=="start"&&shellPlacing_&&pending_.isEmpty()&&!startWaiting_&&view_["state"].toString()=="ready"){startWaiting_=std::move(reply);return;}
 // A toggle while the capture stops (Done on its way): it can never apply to this capture again, so it is the state's
 // refusal, as the helper's own, not "busy, try again" (#1515's acceptance found scroll_busy here on all five desktops).
 if((cmd=="autoScroll"||cmd=="pause"||cmd=="resume")&&!cancelling_&&(pending_=="stop"||view_["state"].toString()=="finishing")){reply({"scroll_state",putgd::strings::resident::scroll_capture_service::the_capture_is_stopping(),{}},{});return;}
 if(((!pending_.isEmpty()||cancelling_)&&cmd!="cancel")||(cmd=="start"&&shellPlacing_)){reply({"scroll_busy",putgd::strings::resident::scroll_capture_service::a_scroll_command_is_pending(),{}},{});return;}
 const auto state=view_["state"].toString();if((cmd=="start"&&state!="ready")||(cmd=="select"&&state!="selecting")||((cmd=="stop"||cmd=="autoScroll"||cmd=="pause"||cmd=="resume")&&state!="capturing")){reply({"scroll_state",putgd::strings::resident::scroll_capture_service::command_is_unavailable_in_state(),{}},{});return;}
 if(cmd=="select"&&shellSelecting_){shellSelecting_=false;shell_->cancelSelection();}
 if(cmd!="cancel")pending_=cmd;else cancelling_=true;if(cmd=="stop"){view_["autoScrollAvailable"]=false;update("finishing");}QPointer<ScrollCaptureService> g(this);
 auto controlParams=p;controlParams.remove("id");
 backend_->control(id,cmd,controlParams,[g,id,cmd,p,reply](Error e,QJsonObject r){if(!g)return;QMetaObject::invokeMethod(g,[g,id,cmd,p,e,r,reply]{if(!g)return;if(g->id_!=id){if(g->results_.contains(id))reply({},g->results_[id]);else reply({"scroll_not_found",putgd::strings::resident::scroll_capture_service::session_ended(),{}},{});return;}
  // The Cancel that is on its way decides (see cancelling_), not this answer.
  if(g->cancelling_&&cmd!="cancel"){reply({"cancelled",putgd::strings::resident::scroll_capture_service::scrolling_capture_cancelled(),{}},{});return;}
  g->pending_.clear();
  // A pause, resume or Auto-scroll the helper refuses (resume with nothing paused, a toggle while it stops) leaves the capture as it is.
  if(e&&(cmd=="pause"||cmd=="resume"||cmd=="autoScroll")&&e.code=="scroll_state"){reply(e,{});return;}
  if(e){g->terminate(e,e.code=="cancelled");reply(e,{});return;}if(cmd=="cancel")g->terminate({},true);else if(cmd=="stop"){if(r["state"]=="cancelled")g->terminate({},true);else g->complete(r);}else {if(cmd=="select")g->view_["rect"]=p["rect"];if(cmd=="autoScroll"||cmd=="pause"||cmd=="resume")g->paused(r);g->update(r["state"].toString(cmd=="start"||cmd=="autoScroll"||cmd=="pause"||cmd=="resume"?"capturing":"ready"));if(cmd=="select"&&g->shell_)g->placeShellBar();g->maybeStartHelper();}reply({},g->results_.contains(id)?g->results_[id]:g->view_);},Qt::QueuedConnection);});
}
void ScrollCaptureService::placeShellBar(){
 shellPlacing_=true;
 const auto id=id_;QPointer<ScrollCaptureService> g(this);
 shell_->showFrame({{"rect",view_["rect"]},{"kind","region"},{"state","ready"},{"pid",double(backend_->processId(id))}},[g,id](Error e,QJsonObject r){
  if(!g)return;QMetaObject::invokeMethod(g,[g,id,e,r]{if(!g||g->id_!=id)return;
   auto start=[g,id](Error error,QJsonObject){if(!g)return;QMetaObject::invokeMethod(g,[g,id,error]{if(!g||g->id_!=id)return;if(error){g->terminate(error);return;}g->shellPlacing_=false;
    if(auto waiting=std::exchange(g->startWaiting_,{}))g->command("start",{{"id",id}},waiting);
    else if(g->shellAutoStart_)g->command("start",{{"id",id}},[](Error,QJsonObject){});},Qt::QueuedConnection);};
   // Outside: the helper rests the pointer on the bar between wheel steps, where it sees the user's motion (#1514).
   // Inside the rectangle's corner (no room beside it): shown all the same, its rows kept out of the image (#1519).
   const auto bar=r["bar"].toObject();const bool placed=!e&&bar["rect"].isArray()&&bar["rect"].toArray().size()==4;
   if(!placed)g->backend_->control(id,"overlay",{{"visible",false}},start);
   else g->backend_->control(id,"overlay",{{"visible",true},{"rect",bar["rect"]},{"inside",!bar["outside"].toBool()}},start);
  },Qt::QueuedConnection);
 });
}
void ScrollCaptureService::event(QJsonObject e){if(e.value("id")!=id_||id_.isEmpty()||cancelling_)return;const auto type=e.take("event").toString();if(type=="finished")complete(e);
 // Left alone until the idle bound with nothing ever scrolled: ended like Cancel, without an image, and said why.
 else if(type=="cancelled"){if(e.value("reason")=="idle"){const auto note=putgd::strings::resident::scroll_capture_service::nothing_was_scrolled_10_minutes();op_.note=note;view_["note"]=note;}terminate({},true);}else if(type=="failed"){auto error=e["error"].toObject();terminate({error["code"].toString("scroll_failed"),error["message"].toString(),error["details"].toObject()});}else if(type=="selected"){view_["rect"]=e["rect"];update("ready");maybeStartHelper();}
 // The helper asks for the Shell's pointer watch for the length of an auto-scroll, and gives it up (#1531).
 else if(type=="pointerWatch"){if(!shell_||!shell_->watchesPointer())return;if(!e["on"].toBool()){shell_->unwatchPointer();return;}
  QPointer<ScrollCaptureService> g(this);const auto id=id_;
  shell_->watchPointer([g,id](QJsonObject at){if(!g||g->id_!=id||g->cancelling_)return;g->backend_->control(id,"pointer",at,[](Error,QJsonObject){});});}else if(type=="progress"){
  // Stopping: a progress already on its way says nothing about this capture any more, and
  // would put the view back to capturing with Auto-scroll on offer.
  if(pending_=="stop"||view_["state"]=="finishing")return;
  view_.remove("lostBy");
  for(auto i=e.begin();i!=e.end();++i)if(i.key()!="paused"&&i.key()!="pausedBy"&&i.key()!="state"&&i.key()!="picture"&&i.key()!="serial")view_[i.key()]=i.value();
  // What the bar says, as one word: waiting, following, lost, scrollingToTop, autoScrolling, paused, resuming.
  if(e["state"].isString())view_["activity"]=e["state"];paused(e);update("capturing");}}
// #1515: who turns the page ("user", "putgd"), and why auto-scroll handed the
// wheel back by itself ("pointer": the user moved the mouse; "scrolled",
// "pointer_unavailable", "lost", "no_movement").
void ScrollCaptureService::paused(const QJsonObject& r){if(r["driver"].isString())view_["driver"]=r["driver"];view_["paused"]=r["paused"].toBool();if(view_["paused"].toBool()&&r["pausedBy"].isString())view_["pausedBy"]=r["pausedBy"];else view_.remove("pausedBy");}
void ScrollCaptureService::complete(QJsonObject r){
 const auto path=r["path"].toString();const auto bytes=r["bytes"].toInteger();const int w=r["width"].toInt(),h=r["height"].toInt();const auto reason=r["endReason"].toString();const int cap=r["appliedMaxHeight"].toInt();
 Error bad{"scroll_output_invalid",putgd::strings::resident::scroll_capture_service::scrolling_capture_produced_an_invalid(),{}};
 if(QFileInfo(path).absolutePath()!=directory_||bytes<33||bytes>op_.settings.limits.imageBytes||w<1||h<1||qint64(w)*h>op_.settings.limits.imagePixels||cap<1||cap>requestedCap_||h>cap||qint64(w)*h*4>op_.settings.limits.imageBytes||!QStringList{"end_of_content","top_not_reached","height_cap","done","lost_track"}.contains(reason)||(r.contains("topReached")&&!r.value("topReached").isBool())||(reason=="top_not_reached"&&r.value("topReached")!=QJsonValue(false))||(reason=="end_of_content"&&!r.value("topReached").toBool(true))
  // How it was made (#1515), and what each end reason promises of it.
  ||!QStringList{"user","putgd","both","none"}.contains(r["scrolledBy"].toString())||!r["framesPlaced"].isDouble()||r["framesPlaced"].toInt()<1||!r["framesSkipped"].isDouble()||r["framesSkipped"].toInt()<0||!r["endedLost"].isBool()||!r["reachedEnd"].isBool()||(r.contains("foundAgain")&&(!r["foundAgain"].isDouble()||r["foundAgain"].toDouble()<0||r["foundAgain"].toDouble()>r["framesPlaced"].toDouble()+r["framesSkipped"].toDouble()))
  // toInt gives its default for anything but a whole number in an int's range.
  ||(r.contains("mismatched")&&r["mismatched"].toInt(-1)<0)||(r.contains("orderUnsure")&&r["orderUnsure"].toInt(-1)<0)
  ||((reason=="end_of_content"||reason=="top_not_reached")&&(!r["reachedEnd"].toBool()||r["framesSkipped"].toInt()!=0||r["endedLost"].toBool()))||(reason=="lost_track"&&!r["endedLost"].toBool())||(r.contains("lostBy")&&(r["lostBy"]!="video"||!r["endedLost"].toBool()))||r.value("truncated")!=QJsonValue(reason=="height_cap"||reason=="lost_track"||reason=="top_not_reached")){terminate(bad);return;}
 const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);struct stat st{};
 if(fd<0){terminate(bad);return;}QFile file;if(!file.open(fd,QIODevice::ReadOnly,QFileDevice::AutoCloseHandle)){::close(fd);terminate(bad);return;}
 if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=getuid()||st.st_size!=bytes){terminate(bad);return;}
 const auto png=file.read(bytes+1);if(png.size()!=bytes||!png.startsWith(QByteArray::fromHex("89504e470d0a1a0a0000000d49484452"))||qFromBigEndian<quint32>(png.constData()+16)!=quint32(w)||qFromBigEndian<quint32>(png.constData()+20)!=quint32(h)||QString::fromLatin1(QCryptographicHash::hash(png,QCryptographicHash::Sha256).toHex())!=r["sha256"].toString()){terminate(bad);return;}
 r.remove("path");view_.remove("paused");view_.remove("pausedBy");view_.remove("activity");view_.remove("autoScrollAvailable");view_["result"]=r;view_["endReason"]=reason;view_["truncated"]=r["truncated"];view_["height"]=h;
 view_.remove("lostBy");if(r.contains("lostBy"))view_["lostBy"]=r["lostBy"];
 for(const auto* key:{"scrolledBy","framesPlaced","framesSkipped","endedLost","reachedEnd"})view_[key]=r[key];const int foundAgain=r["foundAgain"].toInt();view_["foundAgain"]=foundAgain;const int mismatched=r["mismatched"].toInt();view_["mismatched"]=mismatched;const int orderUnsure=r["orderUnsure"].toInt();view_["orderUnsure"]=orderUnsure;view_["bytes"]=double(bytes);view_["stats"]=r.value("stats");const auto stats=r.value("stats").toObject();
 // Only the known statistics, and only numbers: the helper's output is not trusted to name view keys.
 for(const char* key:{"steps","pixelsPerNotch","lowConfidenceSteps","elapsedMs","frames","recovered","pinnedRegions","framesPerSecond","rowsAtDone"})if(stats.value(key).isDouble())view_[key]=stats.value(key);
 for(const char* key:{"hiddenCells","hiddenRows"})if(r.value(key).isDouble()&&r.value(key).toDouble()>=0)view_[key]=r.value(key);
 // The scroll-to-top step did not prove the top: said with every end reason, and the image is kept.
 if(r.contains("topReached"))view_["topReached"]=r.value("topReached");
 update("done");
 // What the person is told of the result: one note, and one notice when it is a warning.
 QString note,warn;
 if(reason=="height_cap"){note=putgd::strings::resident::scroll_capture_service::stopped_at_cap_px_the(QLocale(QLocale::English).toString(cap));warn=reason;}
 else if(reason=="top_not_reached"){note=putgd::strings::resident::scroll_capture_service::could_not_reach_the_top();warn=reason;}
 else if(reason=="lost_track"){note=r.contains("lostBy")?putgd::strings::resident::scroll_capture_service::lost_to_video():putgd::strings::resident::scroll_capture_service::lost_track_of_the_page();warn=reason;}
 else if(r["noteCode"]=="idle")note=putgd::strings::resident::scroll_capture_service::idle_timeout();
 // Auto-scroll stopped at a blank stretch it cannot tell from the end: said, as the page may go on.
 // The helper names its note with noteCode (protocol); its note's words are never read. The person reads the note set below.
 else if(reason=="done"&&!r["reachedEnd"].toBool()&&r["noteCode"]=="blank_end"){note=putgd::strings::resident::scroll_capture_service::scroll_stopped_where_the_page();warn=reason;}
 // The tracker lost the page while the person scrolled and found its place
 // again: a place among look-alike rows can be one repeat off, and the rows
 // between are then missing. Said with any end reason, which stays as it is.
 if(foundAgain>0){const auto again=putgd::strings::resident::scroll_capture_service::lost_track(foundAgain);
  note=note.isEmpty()?again:putgd::strings::resident::scroll_capture_service::notes(note,again);if(warn.isEmpty())warn="found_again";}
 // The image does not show what a frame showed at its place, though the
 // tracker never lost the page: rows taken for others that look alike, or
 // movement taken for standing still (#2828, #2819). Kept and sent as it is.
 // Not after a loss, whose note already asks for the same check.
 // Nor beside the warning below: screens in the wrong order fail this comparison too.
 else if(mismatched>0&&orderUnsure==0){const auto check=putgd::strings::resident::scroll_capture_service::mismatch();
  note=note.isEmpty()?check:putgd::strings::resident::scroll_capture_service::notes(note,check);if(warn.isEmpty())warn="mismatch";}
 // A piece of the page appears again, and a screen may have been joined on the
 // wrong side of the one before (#2804). Also after a loss, whose note asks
 // only for missing sections.
 if(orderUnsure>0){const auto order=putgd::strings::resident::scroll_capture_service::wrong_order();
  note=note.isEmpty()?order:putgd::strings::resident::scroll_capture_service::notes(note,order);if(warn.isEmpty())warn="wrong_order";}
 if(!note.isEmpty()){op_.note=note;view_["note"]=note;}
 if(!warn.isEmpty())emit warning(id_,note,warn);
 backend_->discard(id_);
 rememberResult();auto op=op_;const auto id=id_;id_.clear();pending_.clear();if(shell_){shell_->unwatchPointer();shell_->hideFrame();}emit ended();
 ClipboardPayload payload;if(edit_){payload.kind="files";payload.files={path};}else{payload.kind="png";payload.bytes=png;payload.mime="image/png";}
 QPointer<ScrollCaptureService> g(this);host_.admit(op,std::move(payload),[g,id,path]{if(g)QMetaObject::invokeMethod(g,[g,id,path]{if(g){QFile::remove(path);QDir(g->root_+"/"+id).removeRecursively();}},Qt::QueuedConnection);});
}
void ScrollCaptureService::terminate(Error e,bool cancelled){if(!active())return;const auto id=id_;view_.remove("paused");view_.remove("pausedBy");view_.remove("activity");view_.remove("lostBy");view_.remove("autoScrollAvailable");op_.error=e;view_["error"]=e.toJson();op_.cancelled=cancelled;op_.advance(cancelled?OperationState::Cancelled:OperationState::Failed);update(op_.stateName());rememberResult();id_.clear();pending_.clear();cancelling_=false;shellSelecting_=false;shellPlacing_=false;held_=false;if(shell_){shell_->cancelSelection();shell_->unwatchPointer();shell_->hideFrame();}backend_->discard(id);QDir(directory_).removeRecursively();host_.finish(op_);
 // A start that was waiting for the bar's placement ends with the session.
 if(auto waiting=std::exchange(startWaiting_,{}))waiting(e?e:Error{"cancelled",putgd::strings::resident::scroll_capture_service::scrolling_capture_ended(),{}},{});
 emit ended();}
void ScrollCaptureService::rememberResult(){results_[id_]=view_;resultOrder_.append(id_);while(resultOrder_.size()>32)results_.remove(resultOrder_.takeFirst());}
void ScrollCaptureService::shutdown(){if(active())terminate({"cancelled",putgd::strings::resident::failure::shutting_down(),{}},true);}
}
