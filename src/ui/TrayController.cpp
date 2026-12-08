#include "TrayController.h"
#include "app/FileUploads.h"
#include "core/SensitiveText.h"
#include <QScopeGuard>
#include <QJsonDocument>
#include "app/FileManagerIntegration.h"
#include "Ui.h"
#include "Theme.h"
#include "core/ByteSize.h"
#include "core/CommandText.h"
#include "TrayMenu.h"
#include "core/Operation.h"
#include "core/Log.h"
#include "platform/HostOpen.h"
#include "core/HostEnvironment.h"
#include "core/NotificationServer.h"
#ifdef Q_OS_LINUX
#include "NativeTray.h"
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#endif
#include <QApplication>
#include <QCursor>
#include <QCoreApplication>
#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QWidgetAction>
#include <QLabel>
#include <QPointer>
#include <QSystemTrayIcon>
#include <QScreen>
#include <QDir>
#include <QDateTime>
#include <QHash>
#include <QFileInfo>
#include <QRegularExpression>
#include <utility>
#include <algorithm>

namespace putgd {
namespace {
bool meaningfulError(const QJsonObject& error) {
 const auto code=error["code"].toString();return !code.isEmpty()&&code!="copy_suppressed";
}
const QString idleTooltip = QStringLiteral("put.gd");
const QString seasonalTooltip = QStringLiteral("put.gd - Happy Holidays!");
// Which way a link or folder opened on the host (#326), never the target itself.
void logOpened(const QString& target,const QJsonObject& result) {
 auto fields=result;fields["target"]=target;
 if(result["opened"].toBool())logging::info(logUi(),"Opened on the host",fields);
 else logging::warning(logUi(),"Could not open on the host",fields);
}
int transferPercent(const QJsonObject& item) {
 const auto progress=UploadProgress::fromJson(item["uploadProgress"].toObject());
 const auto sourceBytes=item["artifact"].toObject()["bytes"].toInteger();
 const bool estimated=!progress||!progress->bytesTotal||*progress->bytesTotal==0;
 const auto total=estimated?sourceBytes:*progress->bytesTotal;
 if(total<=0)return -1;
 if(progress&&progress->phase=="finalizing")return 100;
 const auto sent=progress?progress->bytesTransferred.value_or(0):0;
 // Source size is a useful estimate for providers counting encrypted/network
 // bytes, but overhead must not make that estimate look finished early.
 return int(qBound(0.0L,100.0L*sent/total,estimated?99.0L:100.0L));
}
int uploadPercent(const QJsonArray& observations) {
 long double weighted=0,total=0;
 for(const auto& value:observations)for(const auto& v:value.toObject()["items"].toArray()) {
  const auto item=v.toObject();if(item["uploadStatus"]!="uploading")continue;
  const auto progress=UploadProgress::fromJson(item["uploadProgress"].toObject());
  if(progress&&progress->phase=="preparing")continue;
  const auto percent=transferPercent(item);if(percent<0)continue;
  const auto weight=qMax(qint64(1),item["artifact"].toObject()["bytes"].toInteger());
  weighted+=static_cast<long double>(weight)*percent;total+=weight;
 }
 return total>0?int(weighted/total):0;
}
// A recording operation is handed over once Upload is clicked: the helper's
// `encoding` export and every upload-pipeline state after it. Before that
// (capture, pause, review, Save copy) the icon keeps its idle colour.
bool recordingHandedOver(const QJsonObject& operation) {
 return operation["action"]=="record"&&(operation["phase"]=="encoding"||operation["state"]!="recording");
}
QString phaseLabel(const QJsonObject& operation) {
 const auto phase=operation["phase"].toString(operation["state"].toString());
 if(const auto recording=commandtext::recordingPhase(operation);!recording.isEmpty())return recording;
 if(phase=="preflight")return "Checking destination";
 if(phase=="saving_local")return "Saving local copy";
 if(phase=="checking")return "Checking for sensitive text"; // #1804
 if(phase=="sensitive_text_found")return "Review before uploading";
 if(phase=="sharing")return "Creating share link";
 if(phase=="reconciling")return "Checking previous upload";
 auto text=phase;text.replace('_',' ');
 return text.isEmpty()?QString("Preparing"):text.left(1).toUpper()+text.mid(1);
}
struct TransferCounts {
 int running=0,waiting=0,done=0,failed=0;qint64 sent=0,total=0;bool known=false;
 void add(const QJsonArray& items) {
  for(const auto& value:items) {
   const auto item=value.toObject();const auto status=item["uploadStatus"].toString();
   if(status=="failed"||status=="unknown")++failed;else if(QStringList{"uploaded","skipped","conflict"}.contains(status))++done;
   else if(item["phase"]=="queued")++waiting;else if(status=="uploading")++running;
   const auto progress=UploadProgress::fromJson(item["uploadProgress"].toObject());
   if(progress&&progress->bytesTransferred){sent+=*progress->bytesTransferred;known=true;}
   if(progress&&progress->bytesTotal)total+=*progress->bytesTotal;
  }
 }
 // ": 12 MB of 40 MB (30%) · 2 uploading, 3 waiting, 1 done"
 QString summary() const {
  QString text;
  if(total>0)text=": "+ByteSize::summary(sent)+" of "+ByteSize::summary(total)+QString(" (%1%)").arg(qBound(0,int(100.0*sent/total),100));
  else if(known)text=": "+ByteSize::summary(sent)+" transferred";
  QStringList parts{QString("%1 uploading").arg(running)};
  if(waiting)parts<<QString("%1 waiting").arg(waiting);
  if(done)parts<<QString("%1 done").arg(done);
  if(failed)parts<<QString("%1 failed").arg(failed);
  return text+" · "+parts.join(", ");
 }
};
QString activityLine(const QJsonObject& operation) {
 const auto phase=operation["phase"].toString(operation["state"].toString());
 auto text=phaseLabel(operation);const auto items=operation["items"].toArray();
 if(phase=="uploading"||phase=="finalizing"||phase=="preparing") {
  // Several files transferring at once (#28, #175): the count and the combined
  // bytes, the way History's active row reads.
  TransferCounts counts;counts.add(items);
  if(counts.running>1)return text+counts.summary();
  for(qsizetype index=0;index<items.size();++index) {
   const auto item=items[index].toObject();if(item["uploadStatus"]!="uploading")continue;
   if(items.size()>1)text+=QString(" file %1/%2").arg(index+1).arg(items.size());
   const auto progress=UploadProgress::fromJson(item["uploadProgress"].toObject());
   if(progress&&progress->bytesTransferred) {
    text+=": "+ByteSize::summary(*progress->bytesTransferred);
    if(progress->bytesTotal) {
     text+=" of "+ByteSize::summary(*progress->bytesTotal);
     if(*progress->bytesTotal>0)text+=QString(" (%1%)").arg(int(100.0 * *progress->bytesTransferred / *progress->bytesTotal));
    } else {
     text+=" transferred · Source size: "+ByteSize::summary(item["artifact"].toObject()["bytes"].toInteger());
     const auto estimate=transferPercent(item);if(estimate>=0)text+=QString(" · Estimated %1%").arg(estimate);
    }
   } else text+=" · Source size: "+ByteSize::summary(item["artifact"].toObject()["bytes"].toInteger());
   break;
  }
 }
 return text;
}
// shown, when given, receives the ids of the operations that have a line.
QString activityText(const QJsonArray& observations,QStringList* shown=nullptr) {
 auto earlier=[](const auto& a,const auto& b){
  const auto left=a["created"].toString(),right=b["created"].toString();return left==right?a["id"].toString()<b["id"].toString():left<right;
 };
 QList<QJsonObject> displayed;
 for(const auto& value:observations) {
  const auto operation=value.toObject();const auto position=std::lower_bound(displayed.begin(),displayed.end(),operation,earlier);
  if(position==displayed.end()&&displayed.size()==3)continue;
  displayed.insert(position,operation);if(displayed.size()>3)displayed.removeLast();
 }
 QStringList lines;for(const auto& operation:displayed){lines.append(activityLine(operation));if(shown)shown->append(operation["id"].toString());}
 if(observations.size()>3)lines.append(QString("%1 more in progress").arg(observations.size()-3));
 return lines.join('\n');
}
// The tooltip's title, its text and the icon's colour each switch on the one
// Activity, with no default: a new value fails to compile until all three say what it shows.
using Activity=TrayController::Activity;
bool workingStage(Activity activity){return activity==Activity::Capturing||activity==Activity::Processing||activity==Activity::Uploading;}
QString activityName(Activity activity) {
 switch(activity) {
 case Activity::Idle: return "idle";
 case Activity::Capturing: return "capturing";
 case Activity::Processing: return "processing";
 case Activity::Uploading: return "uploading";
 case Activity::Complete: return "complete";
 case Activity::Failed: return "failed";
 }
 return "idle";
}
// uploaded: the work that completed sent something to its destination, not only a local copy.
QString completeText(bool uploaded){return uploaded?QStringLiteral("Upload complete"):QStringLiteral("Saved");}
QString activityTitle(Activity activity,const QString& identity,bool uploaded) {
 switch(activity) {
 case Activity::Failed: return "Last action failed";
 case Activity::Complete: return completeText(uploaded);
 case Activity::Uploading: return "Uploading";
 case Activity::Processing: return "Processing";
 case Activity::Capturing: return "Capturing";
 case Activity::Idle: return identity;
 }
 return identity;
}
QString activityStatus(Activity activity,const QString& attentionLabel,const QString& lines,bool uploaded) {
 switch(activity) {
 case Activity::Failed: return attentionLabel+QString(". Open the tray menu to review.")+(lines.isEmpty()?QString{}:"\n"+lines);
 case Activity::Complete: return completeText(uploaded);
 case Activity::Capturing: case Activity::Processing: case Activity::Uploading: case Activity::Idle: return lines;
 }
 return lines;
}
// Uploading keeps the processing blue under the climbing upload fill, so a full
// fill is the finished glyph.
QColor activityColor(Activity activity,const Theme::TrayTints& tints) {
 switch(activity) {
 case Activity::Failed: return tints.error;
 case Activity::Complete: return tints.upload;
 case Activity::Uploading: case Activity::Processing: return tints.process;
 case Activity::Capturing: return tints.capture;
 case Activity::Idle: return tints.idle;
 }
 return tints.idle;
}
// The upload fill never starts empty: a sliver of green says bytes are going out.
constexpr int minimumUploadFill=10;
constexpr int finishingBoundMs=5000,startBoundMs=10000;
}

TrayController::Activity TrayController::stageOf(const QJsonObject& operation) {
 // A recording shows its own badge until Upload hands it over.
 if(operation["action"]=="record"&&!recordingHandedOver(operation))return Activity::Idle;
 const auto state=operation["state"].toString();
 // Once the source has handed over its picture (queued for import, or preparing it), it is processing.
 if(state=="accepted"||(state=="acquiring"&&!QStringList{"queued","preparing"}.contains(operation["phase"].toString())))return Activity::Capturing;
 // Only a running operation uploads: a stored one may still be "preparing" its artifact.
 if(state!="running")return Activity::Processing;
 if(operation["destination"].toObject()["providerId"].toString().isEmpty())return Activity::Processing;
 if(QStringList{"uploading","finalizing","preparing","sharing","reconciling"}.contains(operation["phase"].toString()))return Activity::Uploading;
 for(const auto& value:operation["items"].toArray())if(value.toObject()["uploadStatus"]=="uploading")return Activity::Uploading;
 return Activity::Processing;
}

TrayController::Activity TrayController::activityFor(const ActivityInputs& in) {
 if(workingStage(in.working))return in.working;
 if(in.failure)return Activity::Failed;
 if(in.complete)return Activity::Complete;
 return Activity::Idle;
}

TrayController::TrayController(OperationService& operations,
                               ViewOpener openView,
                               std::function<void()> quit, QObject* parent)
 : QObject(parent), operations_(operations), openView_(std::move(openView)),
   quit_(std::move(quit)) {
 // #1804, #1829: one notification leads back to a prompt another window may cover.
 connect(&operations_,&OperationService::sensitivePromptShown,this,[this](const QString& id){announceSensitivePrompt(id);});
 connect(&operations_.scroll(),&ScrollCaptureService::warning,this,[this](const QString&,const QString& message,const QString& reason){
  logError("capture",{"scroll_"+reason,message,{{"reason",reason}}},"scroll:"+reason,"scroll");
  if(reason=="top_not_reached")notifyMessage("scroll_top_not_reached","Scrolling capture incomplete",message,true);
  else if(reason=="lost_track")notifyMessage("scroll_lost_track","Scrolling capture incomplete",message,true);
  else if(reason=="done")notifyMessage("scroll_blank_stretch","Scrolling capture stopped",message,true);
  else if(reason=="found_again")notifyMessage("scroll_found_again","Scrolling capture may have gaps",message,true);
  else notifyMessage("scroll_height_cap","Scrolling capture stopped",message,true);});
 // put.gd's own notices stay out of a scroll capture: those on screen are
 // closed, later ones wait for the capture's end. The capture starts
 // noticeGoneMs after the server has reported them closed (a popup fades
 // out; Omarchy's card takes 200 ms to leave), and no later than that after
 // noticeConfirmMs when the server does not say.
 static constexpr int noticeGoneMs=500,noticeConfirmMs=NativeTray::closeConfirmMs+200;
 connect(&operations_.scroll(),&ScrollCaptureService::preparing,this,[this]{
  holdNotices_=true;
  const auto id=operations_.scroll().activeId();
  const int closed=closeOwnNotifications([this,id]{if(operations_.scroll().activeId()==id)operations_.scroll().holdStart(noticeGoneMs,true);});
  if(closed){
   operations_.scroll().holdStart(noticeConfirmMs+noticeGoneMs);
   logging::info(logUi(),"Notifications closed for a scroll capture",{{"count",closed}});
  }
 });
 connect(&operations_.scroll(),&ScrollCaptureService::ended,this,[this]{
  if(operations_.scroll().active())return;
  holdNotices_=false;
#ifdef Q_OS_LINUX
  for(const auto& n:std::exchange(heldTrayMessages_,{}))sendTrayMessage(n.title,n.message,n.warning,n.actions,n.transient);
#endif
  for(const auto& managers:std::exchange(heldFileManagerNotices_,{}))notifyFileManagerMenu(managers);
  // A prompt announced during the capture, if it still waits (#1829).
  for(const auto& id:std::exchange(heldSensitivePrompts_,{}))if(operations_.sensitivePromptWaiting(id))announceSensitivePrompt(id);
  for(const auto& view:std::exchange(heldRefusalViews_,{}))showView(view);
  for(const auto& n:std::exchange(heldNotices_,{}))notifyMessage(n.code,n.title,n.message,n.warning,n.link,n.diagnosticsOperation,n.revealPath,n.diagnosticsLabel,n.chooseProfile);
 },Qt::QueuedConnection);
 // A recording that ended itself on its byte budget says why (#225).
 connect(&operations_.recording(),&RecordingService::budgetStopped,this,[this](const QString&,const QJsonObject& stop) {
  logError("recording",{"recording_budget_stopped",stop["message"].toString(),{}},{},Settings::recordingActionName());
  if(available())notifyMessage("recording_budget_stopped","Recording stopped",stop["message"].toString(),true);
 });
 // History could not save some results; a restart's recovery saves them (#1579). Once per session.
 connect(&operations_,&OperationService::historyResultsUnsaved,this,[this]{
  logError("history",{"history_results_unsaved","Couldn't save recent items to History. Restart put.gd to finish saving them.",{}},"history_results_unsaved");
  if(operations_.settingsSnapshot().notifications)notifyMessage("history_results_unsaved","History not saved","Couldn't save recent items to History. Restart put.gd to finish saving them.",true);
 });
 // Uploads an automatic cleanup could not abort, once for each (#226).
 connect(&operations_,&OperationService::incompleteUploadsKept,this,[this](const QJsonObject& notice) {
  logError("upload",{"incomplete_uploads_kept",notice["message"].toString(),{{"count",notice["count"]},{"bytes",notice["bytes"]}}});
  if(available())notifyMessage("incomplete_uploads_kept","Incomplete uploads left",notice["message"].toString(),true);
 });
#ifdef Q_OS_LINUX
 if (!qobject_cast<QApplication*>(QCoreApplication::instance())) {
  native_ = std::make_unique<NativeTray>(this);
  connect(native_.get(), &NativeTray::notificationActivated,this,&TrayController::openNotificationLink);
  connect(native_.get(), &NativeTray::notificationAction,this,[this](const QString& key,const QString& value,const QString& token) {
   if(key=="save-diagnostics")saveDiagnostics(value);
   else if(key=="show-in-folder")showSavedPackage(value);
   else if(key.startsWith("restart-file-manager-"))restartFileManager(value);
   else if(key=="show-sensitive")operations_.raiseSensitivePrompt(value,token);
   else if(key==chooseOtherUploadsKey){activationToken_=token;const auto clear=qScopeGuard([this]{activationToken_.clear();});chooseOtherUploads(value);}
  });
  connect(native_.get(), &NativeTray::menuAboutToShow,this,&TrayController::refreshMenu);
  connect(native_.get(), &NativeTray::availabilityResolved, this, &TrayController::availabilityResolved);
  connect(native_.get(), &NativeTray::actionActivated, this, [this](const QString& action, const QString& token) {
   // Views opened for this click carry the host's token, so Wayland activates them.
   runMenuCommand(action, token);
  });
  connect(native_.get(), &NativeTray::menuShown, &menuSettle_, &TrayMenuSettle::menuShown);
  connect(native_.get(), &NativeTray::menuClosed, &menuSettle_, &TrayMenuSettle::menuClosed);
 } else
#endif
 {
 tray_ = new QSystemTrayIcon(Ui::trayIcon({Theme::trayTints(panel_.light()).idle,-1,0,calendar_.glyph()}), this);
 menu_ = std::make_unique<QMenu>();
 tray_->setToolTip(calendar_.glyph()==IconArt::TrayGlyph::Mark?idleTooltip:seasonalTooltip);
 // The same table as the native menu (TrayMenu); QAction text treats a single
 // & as a mnemonic marker, so refreshMenu doubles it.
 std::function<void(QMenu*,int)> build=[&](QMenu* into,int id){
  QActionGroup* choices=nullptr;
  for(const int child:traymenu::children(id)){
   QAction* entry=nullptr;const auto kind=traymenu::kind(child);
   if(kind==traymenu::Kind::Separator)entry=into->addSeparator();
   else if(kind==traymenu::Kind::Submenu){auto* submenu=into->addMenu(QString{});entry=submenu->menuAction();build(submenu,child);}
   else entry=into->addAction(QString{});
   entry->setObjectName(traymenu::name(child));entry->setData(traymenu::name(child));
   if(kind==traymenu::Kind::Info)entry->setProperty("visualRole","information");
   if(kind==traymenu::Kind::Choice){if(!choices)choices=new QActionGroup(into);entry->setCheckable(true);choices->addAction(entry);}
   if(const auto command=traymenu::action(child);!command.isEmpty())connect(entry,&QAction::triggered,this,[this,command]{runMenuCommand(command,{});});
   menuRows_.insert(child,entry);
  }
 };
 build(menu_.get(),0);
 connect(menu_.get(),&QMenu::aboutToShow,this,&TrayController::refreshMenu);
 // Qt's own menu always reports its hiding.
 connect(menu_.get(),&QMenu::aboutToShow,&menuSettle_,[this]{menuSettle_.menuShown(true);});
 connect(menu_.get(),&QMenu::aboutToHide,&menuSettle_,&TrayMenuSettle::menuClosed);
 retintMenu();
 tray_->setContextMenu(menu_.get());
 connect(tray_, &QSystemTrayIcon::activated, this, [this](auto reason) {
  if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
   {if(!operations_.raiseSensitivePrompt())showHistory();}
 });
 // Qt registers a visible icon when a desktop tray becomes available later.
 tray_->show();
 }
 // The icon's timers are children so a test can find them by name and shorten them.
 const auto timer=[this](QTimer& t,const char* name,int ms,std::function<void()> fired){
  t.setParent(this);t.setObjectName(QString::fromLatin1(name));t.setSingleShot(true);t.setTimerType(Qt::PreciseTimer);if(ms>0)t.setInterval(ms);
  connect(&t,&QTimer::timeout,this,[this,fired=std::move(fired)]{if(fired)fired();refreshActivity();});
 };
 timer(startTimer_,"trayStartTimer",startBoundMs,[this]{startPending_=0;});
 timer(dwellTimer_,"trayDwellTimer",0,{});
 timer(completeTimer_,"trayCompleteTimer",completeMs,[this]{completeShown_=false;});
 timer(failureTimer_,"trayFailureTimer",failureMs,[this]{failureShown_=false;});
 // "Finishing" holds the last stage while finished operations are inspected for
 // Complete; an inspection that never answers must not hold it for ever.
 timer(finishingTimer_,"trayFinishingTimer",finishingBoundMs,{});
 // The panel's colour, not the app theme, picks the tint (#60): re-tint the
 // icon and its menu glyphs when the desktop switches.
 connect(&panel_,&PanelTone::changed,this,[this]{iconColor_=QColor();retintMenu();refreshActivity();});
 // The calendar's glyph takes over at local midnight with no restart.
 connect(&calendar_,&TrayCalendar::glyphChanged,this,&TrayController::refreshActivity);
 connect(&operations_,&OperationService::operationError,this,[this](const QString& id,QJsonObject operation){operation["id"]=id;latchFailure({"archive_failed","Local save failed",{}},operation);});
 // Copy text (#1428): one notification after the clipboard has the text. It
 // carries counts only, never what was recognized, and has no action buttons.
 connect(&operations_,&OperationService::textFinished,this,[this](const QString& id,const QJsonObject& record,const QString& notification){
  refreshActivity();
  if(record["state"]=="failed") {
   const auto error=record["error"].toObject();const Error failure{error["code"].toString(),error["message"].toString(),error["details"].toObject()};
   latchFailure(failure,{{"id",id},{"action",Settings::textActionName()},{"state","failed"},{"error",error}});
   if(operations_.settingsSnapshot().notifications)notifyMessage("operation_failed","Text recognition failed",failure.message,true);
   return;
  }
  if(!notification.isEmpty()&&operations_.settingsSnapshot().notifications)notifyMessage("text_"+record["copyStatus"].toString(),"Copy text",notification,false);
 });
 // Copy image (#2178): one notification once the clipboard has the picture. It
 // names the size only and has no action buttons; there is no file to open.
 connect(&operations_,&OperationService::imageCopyFinished,this,[this](const QString& id,const QJsonObject& record){
  refreshActivity();
  const bool notify=operations_.settingsSnapshot().notifications;
  if(record["state"]=="failed") {
   const auto error=record["error"].toObject();const Error failure{error["code"].toString(),error["message"].toString(),error["details"].toObject()};
   latchFailure(failure,{{"id",id},{"action",Settings::imageCopyActionName()},{"state","failed"},{"error",error}});
   if(notify)notifyMessage("operation_failed","Copy image failed",failure.message,true);
   return;
  }
  if(record["state"]!="completed"||!notify)return;
  if(record["copyStatus"]=="copied")notifyMessage("image_copied","Copy image",QStringLiteral("Image copied to the clipboard (%1 × %2 px)").arg(record["width"].toInt()).arg(record["height"].toInt()),false);
  else if(record["copyStatus"]=="suppressed")notifyMessage("image_copy_suppressed","Copy image","Image not copied because your clipboard changed. Select Copy image from region again.",false);
 });
 connect(&operations_,&OperationService::storageActivityChanged,this,&TrayController::refreshActivity);
 // A file manager's request a destination rule refused before any operation existed (build note 3).
 connect(&operations_,&OperationService::ruleRefused,this,&TrayController::notifyRefusal);
 // Not every tray host asks before it shows the menu (Cinnamon's does not), so the
 // output summary, the shortcuts and the capture delay follow the configuration
 // when it changes, not when the menu opens.
 connect(&operations_,&OperationService::settingsAccepted,this,&TrayController::refreshMenu);
 connect(&operations_, &OperationService::observationsChanged, this, &TrayController::refreshActivity);
 refreshActivity();
 // Build note 1 (Sol A13): a split request's parts are gathered from each finished attempt's own record, as it ended,
 // never read back later from History, where a Retry may already have made it a request of its own. The last part to
 // end says the request's one notice.
 connect(&operations_,&OperationService::outcome,this,[this](const QJsonObject& operation){collectSplitPart(operation);});
 // Sol A18: a split part copied by hand while its sibling still uploads reports its final copy here, not as an outcome.
 connect(&operations_,&OperationService::copyFinished,this,[this](const QJsonObject& operation,const QJsonObject&){collectSplitPart(operation);});
 connect(&operations_, &OperationService::resultReady, this, [this](const QString& id) {
  operations_.inspect(id, [guard = QPointer<TrayController>(this)](Error error, QJsonObject operation) {
   if (!guard || error) return;
   for(const auto& value:operation["items"].toArray()){const auto item=value.toObject();if(item["uploadStatus"]=="uploaded")guard->failedItems_.remove(item["artifact"].toObject()["id"].toString());}if(guard->failedItems_.isEmpty()&&guard->attention_==Attention::FailedUploads)guard->errorPending_=false;
   const auto state = operation["state"].toString();
   // A part of a split request: the request's one notice says it (collectSplitPart). Forgotten here first, before any
   // early return, so a later Retry of that part notifies on its own (Sol A19).
   // Keyed to the attempt (its invocation): a Retry of a split part has a new one and notifies on its own (CodeRabbit).
   const bool splitPart=guard->splitOutcomes_.remove(operation["id"].toString()+':'+operation["invocation"].toString());
   // A destination rule stopped it before anything was stored: not a failure (image-only council 2026-12-08).
   // A part of a split request is counted as that part's outcome instead (Sol A3).
   if(refusedByRule(operation)&&!splitPart){
    guard->refreshActivity();
    const auto error=operation["error"].toObject();
    guard->notifyRefusal({error["code"].toString(),error["message"].toString(),error["details"].toObject()});
    return;
   }
   bool failed=meaningfulError(operation["error"].toObject())||state=="failed"||state=="partial"||state=="interrupted";
   for(const auto& value:operation["items"].toArray()) {
    const auto item=value.toObject();
    failed=failed||meaningfulError(item["error"].toObject())||meaningfulError(item["local"].toObject()["error"].toObject());
   }
   if(failed&&state!="cancelled"){const auto error=operation["error"].toObject();guard->latchFailure({error["code"].toString(),error["message"].toString(),error["details"].toObject()},operation);}
   guard->refreshActivity();
   // A result is announced whether or not a tray shows (#1105), unless notifications are off.
   if(!guard->operations_.settingsSnapshot().notifications)return;
   if ((state == "completed" || state == "partial") && operation["copyStatus"] == "pending")
    return;
   if(splitPart)return;

   QUrl link;
#ifdef Q_OS_LINUX
   const auto items=operation["items"].toArray();
   if(guard->native_&&items.size()==1) {
    // The link the operation gives out (Operation::publicJson): only one safe to open (#2436).
    if(const auto given=items.first().toObject()["link"].toString();!given.isEmpty())link=QUrl(given);
   }
#endif
   // A failed upload offers a diagnostics package for just that operation (#122).
   const auto diagnostics=state!="completed"&&guard->saveDiagnostics_?operation["id"].toString():QString{};
   if (QStringList{"completed", "partial", "failed", "interrupted"}.contains(state))
    guard->notifyMessage("operation_" + state,completionTitle(operation),completionMessage(operation,!link.isEmpty()),failed,link,diagnostics,{},diagnosticsActionText(operation));
  });
 });
}

// What went wrong, in plain words, from an operation or item error code (#152).
QString TrayController::failureReason(const QJsonObject& error) {
 const auto code=error["code"].toString();
 auto has=[&](std::initializer_list<const char*> parts){for(const auto* part:parts)if(code.contains(QLatin1String(part)))return true;return false;};
 if(code=="diagnostics_no_destination")return "no upload destination is set up";
 if(code=="diagnostics_destination_failing")return "the last upload to the destination failed with a credential or configuration error";
 if(code=="diagnostics_destination_unavailable")return "the destination's connection test failed";
 if(has({"permission_denied","access_denied","multipart_permission"}))return "access denied by the destination";
 if(has({"authentication_failed","credentials_invalid","credential_invalid"}))return "the destination rejected the saved credentials";
 if(has({"setup_required","account_changed"}))return "the destination needs to be set up again in Destinations";
 if(has({"credential_store_unavailable","keychain_unavailable"}))return "couldn't read the saved credentials from the keyring";
 if(has({"mfa_required"}))return "the destination requires multi-factor authentication";
 if(has({"bucket_not_found"}))return "the bucket doesn't exist";
 if(has({"region_mismatch"}))return "the bucket is in a different region than configured";
 if(has({"acl_incompatible"}))return "the bucket doesn't accept the destination's access setting";
 if(has({"object_too_large"}))return "the file is larger than the destination accepts";
 if(has({"folder_unavailable"}))return "the destination folder isn't available";
 if(has({"timeout","transport"}))return "couldn't reach the destination";
 auto message=error["message"].toString().trimmed();
 while(message.endsWith('.'))message.chop(1);
 if(message.isEmpty())return {};
 return message.left(1).toLower()+message.mid(1);
}
QString TrayController::diagnosticsActionText(const QJsonObject& operation) {
 // A failed acquisition has no items and never reached a destination. Local-only
 // captures also have items, so use their upload state rather than their count.
 bool uploaded=false;
 for(const auto& value:operation["items"].toArray()){
  const auto status=value.toObject()["uploadStatus"].toString();
  uploaded|=QStringList{"uploading","uploaded","failed","unknown","conflict","skipped"}.contains(status);
 }
 if(uploaded)return "Save diagnostics for this upload";
 // #2427: it names what the person did, never "operation" (voice rule 2).
 const auto action=operation["action"].toString();
 if(QStringList{"region","window","desktop","edit","monitor","scroll","scrolledit","regionencrypted","repeat"}.contains(action))return QStringLiteral("Save diagnostics for this capture");
 if(action=="record")return QStringLiteral("Save diagnostics for this recording");
 if(action=="text")return QStringLiteral("Save diagnostics for this text recognition");
 if(action=="copyimage")return QStringLiteral("Save diagnostics for this image copy");
 if(action=="page")return QStringLiteral("Save diagnostics for this album");
 // Upload clipboard, Upload with put.gd, Upload files… and a diagnostics upload: an upload, even one that stored nothing.
 return QStringLiteral("Save diagnostics for this upload");
}
QString TrayController::completionTitle(const QJsonObject& operation) {
 if(refusedByRule(operation))return refusalTitle();
 const auto items=operation["items"].toArray();bool localOnly=!items.isEmpty(),problem=operation["state"]!="completed"||meaningfulError(operation["error"].toObject()),localFailed=false;
 for(const auto& value:items){const auto item=value.toObject();const auto local=item["local"].toObject();localOnly&=item["uploadStatus"]=="local_only";localFailed|=local["status"]=="failed"||meaningfulError(local["error"].toObject());problem|=item["uploadStatus"]=="failed"||meaningfulError(item["error"].toObject())||localFailed;}
 // #2079: an encrypted link copied says so in the title, as the design words it.
 bool encrypted=!items.isEmpty();for(const auto& value:items)encrypted&=value.toObject()["encrypt"].toObject()["status"]=="encrypted";
 // #2127: what the clipboard commit held, when recorded; else the items' own state.
 const auto copyInfo=operation["copy"].toObject();
 const bool copiedEncrypted=copyInfo.contains("encrypted")?copyInfo["encrypted"].toBool():encrypted;
 const int copiedLinks=copyInfo.contains("copied")?copyInfo["copied"].toInt():int(items.size());
 // #2179: a page says "page" where an upload says "link"; not copied, it keeps the upload's wording.
 if(!problem&&operation["action"]=="page")return operation["copyStatus"]=="copied"?QString(copiedEncrypted?"Encrypted album link copied":"Album link copied"):QString("Upload complete");
 // #2428: files left out for their size: "4 of 5 files uploaded".
 if(const auto request=operation["request"].toObject();!problem&&!localOnly&&request.contains("skipped")&&!items.isEmpty()){
  int uploaded=0;for(const auto& value:items)uploaded+=value.toObject()["uploadStatus"]=="uploaded";
  return QStringLiteral("%1 of %2 files uploaded").arg(uploaded).arg(request["selected"].toInt());
 }
 if(!problem)return localOnly?QString("Saved locally"):copiedEncrypted&&operation["copyStatus"]=="copied"?QString(copiedLinks>1?"Encrypted links copied":"Encrypted link copied"):QString("Upload complete");
 if((localFailed&&localOnly)||operation["error"].toObject()["code"]=="archive_failed")return "Local save failed";
 return "Finished with errors";
}
QString TrayController::copySentence(const QJsonObject& operation) {
 const auto items=operation["items"].toArray();
 const auto copy=operation["copyStatus"].toString();
 bool localOnly=!items.isEmpty();
 for(const auto& value:items)localOnly=localOnly&&value.toObject()["uploadStatus"]=="local_only";
 // A suppressed copy (#473) is deliberate: the clipboard moved on, or a newer
 // copy took its place, between the capture and the link. Say so, and where
 // the link still is.
 bool encrypted=!items.isEmpty(),passphrase=false;
 for(const auto& value:items){const auto encrypt=value.toObject()["encrypt"].toObject();encrypted&=encrypt["status"]=="encrypted";passphrase|=encrypt["passphrase"].toBool();}
 // The notice counts the links the clipboard commits actually held (a removed or failed one isn't among
 // them), and what was to be copied. With "list" (#2127) several links went once, as one list; with
 // each_link (#2289) each went on its own as its file finished, so the clipboard holds the last.
 const auto copyInfo=operation["copy"].toObject();
 const int links=copyInfo.contains("copied")?copyInfo["copied"].toInt():1,wanted=copyInfo.contains("links")?copyInfo["links"].toInt():1;
 const bool copiedEncrypted=copyInfo.contains("encrypted")?copyInfo["encrypted"].toBool():encrypted;
 const QString oneAtATime=links>1&&copyInfo["separately"].toBool()?QStringLiteral(" one at a time"):QString();
 const bool page=operation["action"]=="page";
 // Every clipboard sentence is built whole from the copy's state; nothing is rewritten afterwards.
 // #2180: a Markdown or HTML copy says so, since the clipboard doesn't hold a bare link.
 const auto format=copyInfo["format"].toString();const bool asText=!localOnly&&(format=="markdown"||format=="html");
 const QString copiedTo=!asText?QStringLiteral("copied to clipboard"):format=="html"?QStringLiteral("copied as HTML"):QStringLiteral("copied as Markdown");
 const QString sendPassphrase=QStringLiteral(" Send the passphrase separately.");
 // #2289: links copied one at a time each replaced the one before, so a paste gives only the last.
 // Sr Manager 2026-12-08: said as its own sentence after the count, not as "one at a time".
 const QString holdsLast=copy=="copied"&&!oneAtATime.isEmpty()?QStringLiteral(" Each link was copied as it finished; the clipboard has the last one."):QString();
 // History's Copy link is the bare link, so the rest of a Markdown copy names the action that gives it back;
 // History has no HTML copy, so the rest of one is plain links.
 const QString rest=!asText?QStringLiteral("Copy the rest from History."):format=="markdown"?QStringLiteral("Use Copy as Markdown in History for the rest."):QStringLiteral("Copy the rest from History as plain links.");
 // History's Copy link is the bare link, so a Markdown copy that didn't land names the action that gives it back.
 const bool suppressedMarkdown=!localOnly&&format=="markdown";
 QString copied=copy=="copied"&&page?(copiedEncrypted?QStringLiteral("Encrypted album link %1.").arg(copiedTo):QStringLiteral("Album link %1.").arg(copiedTo))+(copiedEncrypted&&passphrase?sendPassphrase:QString()):
  copy=="copied"?(localOnly?QStringLiteral("Result copied to clipboard."):copiedEncrypted?(links>1?QStringLiteral("%1 encrypted links %2%3.").arg(links).arg(copiedTo,QString())+holdsLast:QStringLiteral("Encrypted link %1.").arg(copiedTo))+(passphrase?sendPassphrase:QString()):links>1?QStringLiteral("%1 links %2%3.").arg(links).arg(copiedTo,QString())+holdsLast:QStringLiteral("Link %1.").arg(copiedTo)):copy=="failed"?(localOnly?"Couldn't copy the result.":wanted>1?"Couldn't copy the links.":"Couldn't copy the link."):
  copy=="suppressed"?(localOnly?QStringLiteral("Result not copied because your clipboard changed. Copy it from History."):wanted>1?QStringLiteral("Links not copied because your clipboard changed. ")+(suppressedMarkdown?QStringLiteral("Use Copy as Markdown in History."):QStringLiteral("Copy them from History.")):QStringLiteral("Link not copied because your clipboard changed. ")+(suppressedMarkdown?QStringLiteral("Use Copy as Markdown in History."):QStringLiteral("Copy it from History."))):
  // #2289: each_link copied some of several links, then a clipboard change or a failed copy stopped the rest.
  copy=="partial"&&!localOnly&&!page&&links>0&&wanted>links?QStringLiteral("%1 of %2 %3 %4%5. ").arg(links).arg(wanted).arg(copiedEncrypted?QStringLiteral("encrypted links"):QStringLiteral("links"),copiedTo,oneAtATime)+rest+(copiedEncrypted&&passphrase?sendPassphrase:QString()):QString{};
 return copied;
}
void TrayController::collectSplitPart(const QJsonObject& operation) {
 const auto request=operation["request"].toObject();const auto parts=request["parts"].toArray();const auto requestId=request["id"].toString();
 const auto state=operation["state"].toString();const auto id=operation["id"].toString();
 if(parts.size()<2||requestId.isEmpty()||requestsDone_.contains(requestId)||!QStringList{"completed","partial","failed","interrupted","cancelled"}.contains(state))return;
 // Its own notice is the request's, whatever comes next for it.
 splitOutcomes_.insert(id+':'+operation["invocation"].toString());if(splitOutcomes_.size()>512)splitOutcomes_.erase(splitOutcomes_.begin());
 // Still copying (a hand copy of a part whose list waits): its copyFinished brings the final record (Sol A18).
 if((state=="completed"||state=="partial")&&operation["copyStatus"]=="pending")return;
 auto& finished=requestParts_[requestId];finished.insert(id,operation);
 QList<QJsonObject> ordered;for(const auto& part:parts)if(finished.contains(part.toString()))ordered.append(finished.value(part.toString()));
 if(ordered.size()<parts.size())return;
 requestParts_.remove(requestId);requestsDone_.insert(requestId);if(requestsDone_.size()>256)requestsDone_.erase(requestsDone_.begin());
 if(!operations_.settingsSnapshot().notifications)return;
 const auto snapshot=operations_.settingsSnapshot();
 const auto notice=requestNotice(ordered,[&snapshot](const QString& profileId){const auto label=snapshot.profiles.value(profileId).value("label").toString().trimmed();return label.isEmpty()?profileId:label;});
 if(notice.refusal){notifyRefusal(notice.refusal);return;}
 if(notice.message.isEmpty())return;
 notifyMessage("operation_request",notice.title,notice.message,notice.warning,{},saveDiagnostics_?notice.diagnosticsOperation:QString(),{},notice.diagnosticsOperation.isEmpty()?QString():QStringLiteral("Save diagnostics for this upload"));
}
// Image-only council 2026-12-08, build note 1 (Sol A3, A5, A15, A16, A20-A22): one notice for a split request, from
// every part's finished record. Each part is first reduced to what happened to it, then the request is said from those:
//   title     every part refused by a rule        -> the refusal itself ("Upload didn't start", Choose what happens)
//             a part failed, unknown, interrupted,
//             or uploaded with a lost link/copy   -> "Finished with errors", warning, diagnostics on that part
//             a part refused or cancelled         -> "N of M uploaded" (files across the request), normal urgency
//             everything uploaded                 -> the upload's own title ("Upload complete", encrypted variants)
//   body      what uploaded (one sentence when all did), each part's problems in its own words, failures (merged when
//             their reason is the same), unknown, interrupted, cancelled, refusals' causes, then the copy sentence.
//   copy      only parts that produced links count; anything copied beats suppressed or failed.
TrayController::RequestNotice TrayController::requestNotice(const QList<QJsonObject>& parts,const std::function<QString(const QString&)>& label) {
 struct Part {
  QString id,label,refusal,reason,failedName,unknownName,cancelledWord,operationReason;
  int requested=0,uploaded=0,failed=0,unknown=0,cancelled=0,skipped=0,conflicts=0,localFailed=0,linkProblems=0;
  bool interrupted=false;
  bool real() const {return failed||unknown||localFailed||linkProblems||interrupted||!operationReason.isEmpty();}
 };
 const auto files=[](int count){return count==1?QStringLiteral("1 file"):QStringLiteral("%1 files").arg(count);};
 QList<Part> said;QJsonArray items;
 // What the clipboard's commits held, from the parts that had links to copy.
 int links=0,copied=0;bool encrypted=true,separately=false,anyCopied=false,allCopied=true;QStringList otherStatuses;QString format;
 for(const auto& operation:parts){
  Part part;part.id=operation["id"].toString();
  const auto profileId=operation["destination"].toObject()["profileId"].toString();
  part.label=operation["request"].toObject()["label"].toString();if(part.label.isEmpty())part.label=label(profileId);part.label=part.label.left(120);
  const auto stored=int(operation["items"].toArray().size());
  part.requested=operation["request"].toObject()["files"].toInt(stored>0?stored:1);
  const auto error=operation["error"].toObject();const auto state=operation["state"].toString();
  if(refusedByRule(operation)){
   part.refusal=error["details"].toObject()["cause"].toString();if(part.refusal.isEmpty())part.refusal=error["message"].toString();
   said.append(part);continue;
  }
  for(const auto& value:operation["items"].toArray()){
   const auto item=value.toObject();items.append(item);
   const auto status=item["uploadStatus"].toString();const auto name=item["artifact"].toObject()["name"].toString();
   const auto share=item["shareStatus"].toString();const auto local=item["local"].toObject();
   if(status=="uploaded"){++part.uploaded;if(share=="failed"||share=="unknown"||share=="changed")++part.linkProblems;}
   else if(status=="unknown"){++part.unknown;if(part.unknownName.isEmpty())part.unknownName=name;}
   else if(status=="cancelled")++part.cancelled;
   // Sol A23: a file the collision policy skipped (its name exists) is neither uploaded nor failed.
   else if(status=="skipped")++part.skipped;
   // Two files of one upload with the same name, with overwrite on: neither uploads (CodeRabbit).
   else if(status=="conflict")++part.conflicts;
   else if(status=="failed"||meaningfulError(item["error"].toObject())){++part.failed;if(part.failedName.isEmpty())part.failedName=name;if(part.reason.isEmpty())part.reason=failureReason(item["error"].toObject());}
   if(local["status"]=="failed"||meaningfulError(local["error"].toObject()))++part.localFailed;
  }
  if(stored==0){
   // Ended before it stored anything: cancelled (Sol A20) or failed as a whole.
   if(state=="cancelled"||operation["cancelled"].toBool())part.cancelled=part.requested;
   else if(state!="completed"){part.failed=part.requested;part.reason=failureReason(error);}
  } else if(state=="cancelled"&&part.uploaded+part.failed+part.unknown+part.cancelled+part.skipped+part.conflicts<stored)part.cancelled=stored-part.uploaded-part.failed-part.unknown-part.skipped-part.conflicts;
  part.interrupted=state=="interrupted";
  if(part.reason.isEmpty()&&meaningfulError(error))part.reason=failureReason(error);
  // An operation error on a part that otherwise uploaded (a copy's error is the copy sentence's).
  if(!part.failed&&!part.unknown&&meaningfulError(error)&&!error["code"].toString().startsWith(QLatin1String("copy_"))&&state!="cancelled")part.operationReason=failureReason(error);
  // The copy: only a part with links to copy says anything about the clipboard (Sol A16).
  const auto copy=operation["copy"].toObject();const auto status=operation["copyStatus"].toString();
  if(copy["links"].toInt()>0){
   links+=copy["links"].toInt();copied+=copy["copied"].toInt();encrypted&=copy["encrypted"].toBool(false);
   if(copy.contains("format"))format=copy["format"].toString();
   if(copy["separately"].toBool()||(copy.contains("listed")&&!copy["listed"].toBool()&&copy["copied"].toInt()>0))separately=true;
   anyCopied|=copy["copied"].toInt()>0;allCopied&=status=="copied";
   if(status!="copied"&&status!="partial"&&!status.isEmpty())otherStatuses.append(status);
  }
  said.append(part);
 }
 RequestNotice notice;
 bool allRefused=true,real=false,anyRefusedOrCancelled=false;int requested=0,uploaded=0;
 for(const auto& part:std::as_const(said)){
  allRefused&=!part.refusal.isEmpty();real|=part.real();anyRefusedOrCancelled|=!part.refusal.isEmpty()||part.cancelled>0||part.skipped>0||part.conflicts>0;
  requested+=part.requested;uploaded+=part.uploaded;
  if(part.real()&&notice.diagnosticsOperation.isEmpty())notice.diagnosticsOperation=part.id;
 }
 if(allRefused){
  for(const auto& operation:parts){const auto error=operation["error"].toObject();notice.refusal={error["code"].toString(),error["message"].toString(),error["details"].toObject()};break;}
  notice.title=refusalTitle();notice.message=notice.refusal.message;return notice;
 }
 // The copy sentence (Sol A21): anything copied beats a suppressed or failed copy of another part.
 QJsonObject copy{{"links",links},{"copied",copied},{"encrypted",anyCopied&&encrypted}};
 if(!format.isEmpty())copy["format"]=format;if(separately&&copied>1)copy["separately"]=true;
 const auto copyStatus=links==0?QString():anyCopied?(allCopied&&copied>=links?QStringLiteral("copied"):QStringLiteral("partial")):otherStatuses.contains("suppressed")?QStringLiteral("suppressed"):otherStatuses.value(0);
 // #2428: files left out for their size, named once for the request.
 QJsonObject leftOut;for(const auto& operation:parts)if(const auto request=operation["request"].toObject();request.contains("leftOut")){leftOut=request;break;}
 QJsonObject merged{{"items",items},{"copy",copy},{"copyStatus",copyStatus},{"state",real||anyRefusedOrCancelled?"partial":"completed"},{"action",parts.value(0)["action"]}};
 if(!leftOut.isEmpty())merged["request"]=QJsonObject{{"skipped",leftOut["skipped"]},{"selected",leftOut["selected"]}};
 const auto copiedSentence=copySentence(merged);
 QStringList body;
 if(!real&&!anyRefusedOrCancelled){
  // "3 files uploaded to Imgur and 1 to Files."
  QStringList each;for(int i=0;i<said.size();++i)each.append(i==0?QStringLiteral("%1 uploaded to %2").arg(files(said[i].uploaded),said[i].label):QStringLiteral("%1 to %2").arg(said[i].uploaded).arg(said[i].label));
  body.append(each.join(QStringLiteral(" and "))+".");
  if(!leftOut.isEmpty())body.append(leftOut["leftOut"].toString());
  notice.title=completionTitle(merged);
 } else {
  // #2428: what the request named, files left out for their size included.
  notice.title=real?QStringLiteral("Finished with errors"):QStringLiteral("%1 of %2 uploaded").arg(uploaded).arg(qMax(leftOut.contains("selected")?leftOut["selected"].toInt():requested,uploaded));
  notice.warning=real;if(!real)notice.diagnosticsOperation.clear();
  // What uploaded, each with what went wrong after it (Sol A15, A22: every problem, not only the first).
  QStringList later;
  for(const auto& part:std::as_const(said)){
   if(!part.uploaded){
    // Sol A24: a part that uploaded nothing still says its lost local copies, naming its destination.
    if(part.localFailed)later.append(part.localFailed==1?QStringLiteral("The local copy for %1 couldn't be saved.").arg(part.label):QStringLiteral("%1 local copies for %2 couldn't be saved.").arg(part.localFailed).arg(part.label));
    continue;
   }
   body.append(QStringLiteral("%1 uploaded to %2.").arg(files(part.uploaded),part.label));
   if(part.linkProblems)body.append(part.linkProblems==1?QStringLiteral("Its share link couldn't be created or confirmed. Check it in History."):QStringLiteral("%1 share links couldn't be created or confirmed. Check them in History.").arg(part.linkProblems));
   if(part.localFailed)body.append(part.localFailed==1?QStringLiteral("Its local copy couldn't be saved."):QStringLiteral("%1 local copies couldn't be saved.").arg(part.localFailed));
   if(!part.operationReason.isEmpty())body.append(part.operationReason.left(1).toUpper()+part.operationReason.mid(1)+".");
  }
  // Failures, one sentence when their reason is the same.
  QList<Part> failing;for(const auto& part:std::as_const(said))if(part.failed)failing.append(part);
  bool sameReason=failing.size()>1;for(const auto& part:std::as_const(failing))sameReason&=part.reason==failing.first().reason;
  const auto because=[](const QString& reason){return reason.isEmpty()?QStringLiteral("."):QStringLiteral(" (%1).").arg(reason);};
  if(sameReason){
   QStringList each;for(int i=0;i<failing.size();++i)each.append(i==0?QStringLiteral("%1 couldn't upload to %2").arg(files(failing[i].failed),failing[i].label):QStringLiteral("%1 couldn't upload to %2").arg(failing[i].failed).arg(failing[i].label));
   body.append(each.join(QStringLiteral(" and "))+because(failing.first().reason));
  } else for(const auto& part:std::as_const(failing))
   body.append((part.failed==1&&!part.failedName.isEmpty()?QStringLiteral("%1 couldn't upload to %2").arg(part.failedName,part.label):QStringLiteral("%1 couldn't upload to %2").arg(files(part.failed),part.label))+because(part.reason));
  for(const auto& part:std::as_const(said)){
   if(part.unknown)body.append(QStringLiteral("Upload status unknown for %1 on %2. Check History before retrying.").arg(part.unknown==1&&!part.unknownName.isEmpty()?part.unknownName:files(part.unknown),part.label));
   if(part.interrupted)body.append(QStringLiteral("The upload to %1 was interrupted.").arg(part.label));
   // Cancelled is neither failed nor unknown (Sol A20).
   if(part.cancelled)body.append(part.cancelled==1?QStringLiteral("1 file for %1 was cancelled.").arg(part.label):QStringLiteral("%1 files for %2 were cancelled.").arg(part.cancelled).arg(part.label));
   if(part.conflicts)body.append(part.conflicts==1?QStringLiteral("1 file for %1 wasn't uploaded because another file in this upload has the same name.").arg(part.label):QStringLiteral("%1 files for %2 weren't uploaded because they share a name with another file in this upload.").arg(part.conflicts).arg(part.label));
   if(part.skipped)body.append(part.skipped==1?QStringLiteral("1 file for %1 was skipped because its name already exists there.").arg(part.label):QStringLiteral("%1 files for %2 were skipped because their names already exist there.").arg(part.skipped).arg(part.label));
  }
  body+=later;
  for(const auto& part:std::as_const(said))if(!part.refusal.isEmpty())body.append(part.refusal);
  if(!leftOut.isEmpty())body.append(leftOut["leftOut"].toString());
 }
 if(!copiedSentence.isEmpty())body.append(copiedSentence);
 notice.message=body.join(' ');
 return notice;
}
QString TrayController::completionMessage(const QJsonObject& operation,bool hasLink) {
 const auto error=operation["error"].toObject();const auto items=operation["items"].toArray();const auto state=operation["state"].toString();
 if(items.isEmpty()&&meaningfulError(error)&&!error["message"].toString().isEmpty())return error["message"].toString();
 const auto copy=operation["copyStatus"].toString();
 bool localOnly=!items.isEmpty();
 for(const auto& value:items)localOnly=localOnly&&value.toObject()["uploadStatus"]=="local_only";
 const QString copied=copySentence(operation);
 const bool page=operation["action"]=="page";
 // #1820: a covered upload whose original, before covering, couldn't be kept locally says so, whatever the upload's outcome.
 const QString originalNote=operation["sensitive"].toObject()["original"].toObject()["status"]=="failed"?QStringLiteral("Couldn't save the unredacted original locally."):QString();
 if(!QStringList{"failed","partial","interrupted"}.contains(state)) {
  if(localOnly)return "Saved locally"+(copy=="copied"?QString(" and copied to clipboard."):copy=="failed"?QString(", but couldn't copy the result."):copy=="suppressed"?QString(", but not copied because your clipboard changed. Copy it from History."):QString("."));
  QStringList parts{page?QString("Album uploaded."):items.size()>1?QString("%1 files uploaded.").arg(items.size()):QString("Uploaded.")};
  // Image-only council 2026-12-08: an upload its own destination sent to the linked one says where and why.
  if(const auto request=operation["request"].toObject();request.contains("routedFrom")){
   const auto to=request["label"].toString(),from=request["routedFrom"].toObject()["label"].toString();auto because=request["because"].toString();
   if(page)parts.first()=QStringLiteral("Album uploaded to %1 because %2 %3.").arg(to,from,because);
   else if(items.size()>1){if(request["reason"].toString("type")==QLatin1String("type"))because=QStringLiteral("doesn't accept them");parts.first()=QStringLiteral("%1 files uploaded to %2 because %3 %4.").arg(items.size()).arg(to,from,because);}
   else parts.first()=QStringLiteral("Uploaded to %1 because %2 %3.").arg(to,from,because);
  }
  // #2428: what was left out for its size takes the place of the count the title already gives.
  if(const auto request=operation["request"].toObject();request.contains("leftOut")){if(request.contains("routedFrom"))parts.append(request["leftOut"].toString());else parts.first()=request["leftOut"].toString();}
  // #1820: what the sensitive text check covered on its own, never after a check that couldn't finish.
  if(const auto sensitive=operation["sensitive"].toObject();sensitive["complete"].toBool(false))if(const auto covered=coveredSentence(sensitive["covered"].toObject());!covered.isEmpty())parts.append(covered);
  if(!originalNote.isEmpty())parts.append(originalNote);
  if(!copied.isEmpty())parts.append(copied);
  // #1871: an SFTP upload without a Link address says where the file went; the clipboard is left as it was.
  if(!hasLink&&items.size()==1){const auto receipt=items.first().toObject()["receipt"].toObject();const auto place=receipt["objectReference"].toObject()["location"].toString();if(receipt["destination"].toObject()["providerId"]=="sftp"&&!place.isEmpty())parts.append("Saved to "+place+".");}
  // #2436: a page whose link wasn't given out (plain http) says why, once.
  for(const auto& value:items)if(const auto error=value.toObject()["error"].toObject();error["code"]==QLatin1String("page_link_insecure")){parts.append(error["message"].toString());break;}
  if(hasLink)parts.append("Click to open in browser.");
  return parts.join(' ');
 }
 // Failed or partial: the first item error names the failure; the operation's own
 // error covers a failure before any item.
 int failed=0,uploaded=0,savedLocally=0;QJsonObject itemError;bool localFailed=false;
 for(const auto& value:items) {
  const auto item=value.toObject();const auto status=item["uploadStatus"].toString();
  if(status=="uploaded"){++uploaded;continue;}
  const auto local=item["local"].toObject();
  if(local["status"]=="saved")++savedLocally;
  if(status=="failed"||meaningfulError(item["error"].toObject())) {
   ++failed;if(itemError.isEmpty()&&meaningfulError(item["error"].toObject()))itemError=item["error"].toObject();
  } else if(meaningfulError(local["error"].toObject())) {
   ++failed;localFailed=true;if(itemError.isEmpty())itemError=local["error"].toObject();
  }
 }
 const auto cause=failureReason(!itemError.isEmpty()?itemError:meaningfulError(error)?error:QJsonObject{});
 const auto what=localFailed&&!uploaded&&failed==1?QString("Local save failed"):state=="interrupted"?QString("Upload interrupted"):QString("Upload failed");
 // An uploaded file whose link step did not finish is on the storage: say that,
 // and name the History action its link state offers (#1399).
 // A link still wanted (intent create, not confirmed or not yet made) is finished by
 // History's Finish share link, or by Retry upload while other files still need theirs (#1496).
 int unconfirmed=0,unmade=0,finishable=0,inspect=0,create=0;QString linkCause;
 for(const auto& value:items){const auto item=value.toObject();if(item["uploadStatus"]!="uploaded"||state=="interrupted")continue;const auto share=item["shareStatus"].toString();const bool wanted=item["shareIntent"]=="create";
  // Only a file still stored as uploaded gets Finish share link, as in History.
  if(share=="unknown"||share=="changed"){++unconfirmed;if(share=="unknown"&&wanted&&OperationItem::shareableRemote(item["remoteStatus"].toString()))++finishable;else ++inspect;}
  else if(share=="failed"||(share=="private"&&wanted)){++unmade;if(share=="failed"){++create;if(linkCause.isEmpty())linkCause=failureReason(item["error"].toObject());}else if(OperationItem::shareableRemote(item["remoteStatus"].toString()))++finishable;else ++inspect;}}
 QString link;
 if(const int links=unconfirmed+unmade){
  const auto subject=items.size()>1?QString(links==1?"1 share link ":"%1 share links ").arg(links):QString("the share link ");
  const auto outcome=unconfirmed&&unmade?QString("couldn't be created or confirmed"):unconfirmed?QString("couldn't be confirmed"):QString("couldn't be created");
  QStringList actions;if(finishable){bool stored=true;for(const auto& value:items)if(!QStringList{"uploaded","skipped","conflict","local_only"}.contains(value.toObject()["uploadStatus"].toString()))stored=false;// The label History shows: HistoryModel::finishShareLabel counts every link the retry may make.
   int made=0;for(const auto& value:items){const auto item=value.toObject();const auto share=item["shareStatus"].toString();
    if(item["uploadStatus"]=="uploaded"&&item["receipt"].toObject()["directUrl"].toString().isEmpty()&&((item["shareIntent"]=="create"&&QStringList{"unknown","private","failed"}.contains(share))||share=="not_requested"))++made;}
   actions<<(stored?QString(qMax(made,finishable)>1?"Finish share links":"Finish share link"):QString("Retry upload"));}if(inspect)actions<<"Inspect link";if(create)actions<<"Create share link";
  link=subject+outcome+(links==1&&unmade&&!linkCause.isEmpty()?": "+linkCause:QString{})+". Select "+actions.join(" or ")+" in History.";
 }
 QString text;
 if(!link.isEmpty()&&uploaded==items.size())text=(items.size()>1?QString("%1 files uploaded, but ").arg(uploaded):QString("Uploaded, but "))+link;
 else if(items.size()>1)text=QString("%1 of %2 files uploaded. ").arg(uploaded).arg(items.size())+QString("%1 failed").arg(items.size()-uploaded)+(cause.isEmpty()?".":": "+cause+".")+(link.isEmpty()?QString{}:" "+link);
 else text=what+(cause.isEmpty()?".":": "+cause+".");
 if(savedLocally)text+=savedLocally==1?" A local copy was saved.":QString(" %1 local copies were saved.").arg(savedLocally);
 if(!originalNote.isEmpty())text+=" "+originalNote;
 // #2428: what was left out for its size, after what went wrong with the rest.
 if(const auto request=operation["request"].toObject();request.contains("leftOut"))text+=" "+request["leftOut"].toString();
 if(!copied.isEmpty())text+=" "+copied;
 // #2436: an uploaded page whose link wasn't given out says why here too, in a batch that partly failed.
 for(const auto& value:items)if(const auto item=value.toObject();item["uploadStatus"]=="uploaded"&&item["error"].toObject()["code"]==QLatin1String("page_link_insecure")){text+=" "+item["error"].toObject()["message"].toString();break;}
 if(hasLink)text+=" Click to open in browser.";
 return text;
}

TrayController::~TrayController() {
 if (tray_) {
  tray_->hide();
  tray_->setContextMenu(nullptr);
 }
}

#ifdef Q_OS_LINUX
bool TrayController::available() const { return native_ ? native_->available() : QSystemTrayIcon::isSystemTrayAvailable(); }
bool TrayController::availabilityKnown() const { return !native_ || native_->availabilityKnown(); }
#else
bool TrayController::available() const { return QSystemTrayIcon::isSystemTrayAvailable(); }
bool TrayController::availabilityKnown() const { return true; }
#endif
void TrayController::retintMenu() {
 if(!menu_)return;
 const auto tint=Theme::trayTints(panel_.light()).idle;
 // Menu entry IDs name actions, not glyphs: map each one, so an ID without its
 // own IconArt glyph never falls back to the generic file.
 static const QHash<QString,QString> glyphs{{"region","region"},{"other-captures","desktop"},{"trayRegionEncrypted","lock"},{"repeat","refresh"},{"edit","edit"},{"edit-sources","edit"},{"window","window"},{"monitor","monitor"},{"desktop","desktop"},{"scroll","scroll"},{"scrolledit","scroll"},{"copy-sources","copy"},{"text","copy-text"},{"copyimage","copy-image"},{"record","record"},{"trayShowRecording","record"},{"clipboard","clipboard"},{"files-and-albums","upload"},{"preferences","preferences"},{"history","history"},{"update","download"},{"trayUploadFiles","upload"},{"trayUploadEncryptedFiles","lock"},{"trayAlbum","page-stack"},{"trayAlbumImages","images"},{"trayAlbumHost","preferences"}};
 for(auto* action:std::as_const(menuRows_))if(const auto glyph=glyphs.value(action->data().toString());!glyph.isEmpty())action->setIcon(Ui::icon(glyph,tint));
}
QJsonObject TrayController::trayTint()const {
 return {{"panel",panel_.light()?"light":"dark"},{"source",panel_.source()},{"color",Theme::trayTints(panel_.light()).idle.name()}};
}
QJsonObject TrayController::trayMenuState()const {
 auto state=native_?native_->menuActivity():QJsonObject{{"native",false}};
 state["settle"]=menuSettle_.state();
 // The unfinished album the Make an album row and the bar's badge count (council 2026-12-02), and the row's text.
 {traymenu::State album;album.albumItems=pageDraft_.value("rows").toInt();album.albumTyped=pageDraft_.value("typed").toBool();const auto label=traymenu::unfinishedAlbum(album);
  state["album"]=QJsonObject{{"items",album.albumItems},{"typed",album.albumTyped},{"label",label.isEmpty()?Settings::actionLabel("album"):label}};}
 return state;
}
QJsonObject TrayController::trayIconState()const {
 const QHash<IconArt::TrayGlyph,QString> names{{IconArt::TrayGlyph::Mark,"mark"},{IconArt::TrayGlyph::Turkey,"turkey"},{IconArt::TrayGlyph::Tree,"tree"}};
 // activity is the stage the icon shows; history its last changes, oldest first, so a lab
 // run can check the sequence on trays that expose nothing to accessibility tools.
 return {{"glyph",names.value(calendar_.glyph())},{"shown",names.value(iconRecording_||iconPercent_==-2?IconArt::TrayGlyph::Mark:iconGlyph_)},{"localDate",calendar_.date().toString(Qt::ISODate)},{"calendarOverride",calendar_.overridden()},
         {"activity",activityName(shown_)},{"history",stageHistory_}};
}
void TrayController::cancelUploads() {
 QStringList ids;for(const auto& value:operations_.activeObservations()){
  const auto op=value.toObject();if(op["destination"].toObject()["providerId"].toString().isEmpty()||(op["action"]=="record"&&!recordingHandedOver(op)))continue;ids<<op["id"].toString();
 }
 if(ids.size()>1){showView("historyCancelAll:"+QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(ids)).toJson(QJsonDocument::Compact)));return;}
 if(ids.size()==1)operations_.cancel(ids.first(),[guard=QPointer<TrayController>(this)](Error error,QJsonObject){if(guard&&error)guard->notifyFailure(error);});
}
void TrayController::acknowledgeFailures(){const auto view=attentionView_;failedItems_.clear();errorPending_=false;failureShown_=false;failureTimer_.stop();attentionOperation_.clear();refreshActivity();showView(view);}
void TrayController::refreshMenu() {
 QHash<QString,QString> shortcuts;const auto settings=operations_.settingsSnapshot();const auto shortcutStatus=operations_.shortcutStatus();
 // The key the desktop holds for the configured one, as the Hotkeys page names it (KDE reports Ctrl+Shift+1 as Ctrl+!).
 for(const auto& action:Settings::shortcutOrder())if(const auto key=commandtext::boundHotkey(shortcutStatus,action,settings.actions.value(action).shortcut);!key.isEmpty())shortcuts.insert(action,key);
 const auto attention=attention_==Attention::FailedUploads?QString("Failed uploads (%1)").arg(failedItems_.size()):attentionLabel();
 int files=0,uploads=0;bool uploading=false;for(const auto& value:operations_.activeObservations()){
  const auto op=value.toObject();if(op["destination"].toObject()["providerId"].toString().isEmpty()||(op["action"]=="record"&&!recordingHandedOver(op)))continue;uploading=true;++uploads;
  for(const auto& v:op["items"].toArray()){const auto item=v.toObject();if(item["uploadStatus"]=="uploading"||item["uploadStatus"]=="pending")++files;}
 }
 traymenu::State state;
 for(const auto& value:operations_.activeObservations())if(const auto phase=commandtext::recordingPhase(value.toObject());!phase.isEmpty()){const auto op=value.toObject();state.recording=phase;state.recordingPhase=op["phase"].toString(op["state"].toString());}
 state.upload=!uploading?QString{}:files?QString("Uploading %1 %2…").arg(files).arg(files==1?"file":"files"):QString("Preparing upload…");
 state.uploads=uploads;state.attention=errorPending_;state.attentionLabel=attention;state.shortcuts=shortcuts;
 // The words the window's status band and output popup use (commandtext::outputSummary).
 const auto output=commandtext::outputSummary(settings.document);state.output=output.tray;state.outputRows=output.rows;
 // "Other uploads go to": a default that takes only some types (an image host) says so, and where the rest go (council 2026-12-08).
 // Information only, like the rows around it: unmixed, right after "All actions: …", "PNG, JPEG and GIF only" or
 // "Other uploads: Files"; mixed, one line per image-only destination in use, naming it. Names elide on their own.
 {const auto name=[&](const QString& profileId){auto label=settings.profiles.value(profileId).value("label").toString().trimmed();if(label.isEmpty())label=profileId;return label.size()>32?label.left(31)+QChar(0x2026):label;};
  QStringList inUse;
  const auto used=[&](const QJsonObject& route){if(route.value("destination").toString()=="upload"){const auto id=route.value("profileId").toString();if(!id.isEmpty()&&!inUse.contains(id))inUse.append(id);}};
  used(settings.document.contains("captureDefaults")?settings.document.value("captureDefaults").toObject():Settings::effectiveAction(settings.document,"region"));
  for(const auto& action:Settings::presentationOrder())used(Settings::effectiveAction(settings.document,action));
  int at=1;
  for(const auto& id:std::as_const(inUse)){
   const auto types=FileUploads::acceptedTypes(settings,operations_.providers(),id);if(types.isEmpty()||state.outputRows.size()>=9)continue;
   auto phrase=FileUploads::typePhrase(types);phrase=phrase.left(1).toUpper()+phrase.mid(1);
   const auto link=FileUploads::otherUploads(settings,operations_.providers(),id);
   const auto row=output.mixed?(link.isEmpty()?QStringLiteral("%1: %2 only").arg(name(id),phrase):QStringLiteral("%1 · other uploads: %2").arg(name(id),name(link)))
                              :(link.isEmpty()?QStringLiteral("%1 only").arg(phrase):QStringLiteral("Other uploads: %1").arg(name(link)));
   if(output.mixed)state.outputRows.append(row);else state.outputRows.insert(qMin(at++,int(state.outputRows.size())),row);
  }}
 state.delay=settings.captureDelaySeconds;state.hotkeysDelay=settings.captureDelayShortcuts;state.update=updateLabel_;
 // #2118: the row also shows when the destination encrypts by default but its check no longer passes;
 // selecting it then opens that destination's Encrypted links card instead of capturing.
 state.encryptedRegion=operations_.encryptedRegionEntry()["shown"].toBool();
 // Council 2026-12-02: Upload encrypted files… shows where the file manager's encrypted entry does, and the
 // Make an album row counts the unfinished album.
 state.encryptedUpload=operations_.encryptedEntryState()["shown"].toBool();
 state.albumItems=pageDraft_.value("rows").toInt();state.albumTyped=pageDraft_.value("typed").toBool();
 state.albumsAvailable=operations_.albumEntry()["available"].toBool();
#ifdef Q_OS_LINUX
 if(native_){native_->setMenu(state);return;}
#endif
 if(!menu_)return;
 for(auto it=menuRows_.cbegin();it!=menuRows_.cend();++it){
  const auto shown=traymenu::shown(it.key(),state);auto* entry=it.value();
  if(traymenu::kind(it.key())!=traymenu::Kind::Separator){
   // Tab-separated menu text displays a shortcut without registering another key handler.
   const auto key=commandtext::hotkeyText(shown.shortcut);
   entry->setText(QString(shown.label).replace('&',QStringLiteral("&&"))+(key.isEmpty()?QString{}:"\t"+key));
  }
  entry->setVisible(shown.visible);entry->setEnabled(shown.enabled);if(shown.toggle>=0)entry->setChecked(shown.toggle==1);
 }
 if(auto* failed=menuRows_.value(22))failed->setProperty("operationId",attentionOperation_);
}
void TrayController::refreshActivity() {
 calendar_.check();
 refreshMenu();
 const auto observations=operations_.activeObservations();
 QSet<QString> activeIds;Activity working=Activity::Idle;bool transferring=false,outstanding=false,fresh=false;int uploadedItems=0;
 for(const auto& value:observations) {
  const auto op=value.toObject();const auto id=op["id"].toString();activeIds.insert(id);
  auto stage=stageOf(op);
  // A recording handed over to Upload is new work; one handed back to review (its
  // export failed) shows its badge again instead of the stage it had reached.
  if(const auto known=opStages_.constFind(id);known==opStages_.cend()){
   fresh=true;
   // Retry local save publishes a bare live observation (no items, saving_local): its own
   // attempt only saves, so the operation's earlier upload must not decide what it shows.
   if(op["phase"]=="saving_local"&&!op.contains("items"))localRetries_.insert(id);
  }
  else if(stage!=Activity::Idle){if(*known==Activity::Idle)fresh=true;else if(int(*known)>int(stage))stage=*known;}
  opStages_.insert(id,stage);if(int(stage)>int(working))working=stage;
  // Full only when no file of the uploading operations still waits, transfers or checks a
  // name (a skipped or failed file is settled): one finished file while another waits keeps below full.
  if(stage==Activity::Uploading)for(const auto& item:op["items"].toArray()){const auto status=item.toObject().value("uploadStatus").toString();transferring|=status=="uploading";outstanding|=status=="uploading"||status=="pending"||status=="stored";uploadedItems+=status=="uploaded";}
 }
 if(startPending_>0&&int(working)<int(Activity::Capturing))working=Activity::Capturing;
 // New work replaces a failure or a completion still on the icon.
 if(fresh){failureShown_=false;completeShown_=false;failureTimer_.stop();completeTimer_.stop();}
 QStringList finished;for(auto it=opStages_.begin();it!=opStages_.end();)if(activeIds.contains(it.key()))++it;else{finished.append(it.key());it=opStages_.erase(it);}
 const bool confirmed=uploadedItems>0&&!outstanding;const int ceiling=outstanding?99:100;
 for(const auto& id:finished) {
  ++pendingFinishes_;finishingTimer_.start();
  const bool localRetry=localRetries_.remove(id);
  operations_.inspect(id,[guard=QPointer<TrayController>(this),localRetry](Error error,QJsonObject operation) {
   if(!guard)return;
   if(--guard->pendingFinishes_==0)guard->finishingTimer_.stop();
   // Only the last work to finish shows Complete: an earlier one must not flash it after a later cancel.
   bool busy=guard->startPending_>0;for(const auto stage:std::as_const(guard->opStages_))busy|=workingStage(stage);
   // A completed operation with an item or local-copy error is a failure (resultReady latches it), never Complete.
   bool problem=meaningfulError(operation["error"].toObject());
   for(const auto& value:operation["items"].toArray()){const auto item=value.toObject();problem|=meaningfulError(item["error"].toObject())||meaningfulError(item["local"].toObject()["error"].toObject());}
   if(!error&&operation["state"]=="completed"&&!guard->failureShown_&&!busy&&!problem) {
    bool uploaded=false,saved=false;
    for(const auto& value:operation["items"].toArray()){const auto item=value.toObject();uploaded|=item["uploadStatus"]=="uploaded";saved|=item["local"].toObject()["status"]=="saved";}
    uploaded&=!localRetry;
    if(uploaded||saved){
     // Observations are batched, so a quick operation can end before its processing or upload
     // was seen; its outcome proves which stages ran, and the icon walks them before Complete.
     const auto ran=uploaded?Activity::Uploading:Activity::Processing;
     if(workingStage(guard->shown_)&&int(ran)>int(guard->reached_))guard->reached_=ran;
     guard->completeShown_=true;guard->completeUploaded_=uploaded;
    }
   }
   guard->refreshActivity();
  });
 }
 if(workingStage(working)&&int(working)>int(reached_))reached_=working;
 auto target=activityFor({working,failureShown_,completeShown_});
 // While finished operations are still being inspected, hold the stage the run
 // reached instead of dropping to Idle before Complete is known.
 if(target==Activity::Idle&&pendingFinishes_>0&&finishingTimer_.isActive()&&workingStage(reached_))target=reached_;
 auto next=target;
 if(workingStage(shown_)&&next!=shown_) {
  // Walk forward through each stage this run reached, so none is skipped.
  if(int(shown_)<int(reached_)&&(!workingStage(next)||int(next)>int(shown_)+1))next=Activity(int(shown_)+1);
  if(shownClock_.isValid()&&shownClock_.elapsed()<stageDwellMs)next=shown_;
 }
 if(next!=shown_)showStage(next);
 // A working stage that is not yet the target moves on when its dwell ends, even if
 // nothing else changes (a stage stepped through after the work already finished).
 if(workingStage(shown_)&&shown_!=target){if(!dwellTimer_.isActive())dwellTimer_.start(int(qMax(qint64(1),stageDwellMs-shownClock_.elapsed())));}
 else dwellTimer_.stop();
 const auto shown=shown_;
 QString recordingStatus,recordingId;int recording=0;for(const auto& value:observations){const auto op=value.toObject();if(op["action"]=="record"&&op["state"]=="recording"){recordingStatus=phaseLabel(op);recordingId=op["id"].toString();if(op["phase"]=="recording")recording=1;else if(op["phase"]=="paused"&&!recording)recording=2;}}
 // A recording without its own line (more than three operations run) gets one: whether it has a line is read from
 // the operations shown, never from the words of the lines.
 QStringList lined;auto activity=activityText(observations,&lined);if(!recordingStatus.isEmpty()&&!lined.contains(recordingId))activity+=(activity.isEmpty()?QString{}:"\n")+recordingStatus;
 auto text=activityStatus(shown,attentionLabel(),activity,completeUploaded_);
 const auto color=activityColor(shown,Theme::trayTints(panel_.light()));
 // Uploading fills with the real progress while bytes move. Once they are confirmed (a share
 // link being made, or the walk to Complete) it is full; in a gap between transfers it keeps its level.
 const int percent=shown==Activity::Failed?-2:shown!=Activity::Uploading?-1:transferring?qBound(minimumUploadFill,uploadPercent(observations),ceiling):
                   confirmed||completeShown_?100:qBound(minimumUploadFill,iconPercent_,ceiling);
 const bool done=shown==Activity::Complete;
 const auto glyph=calendar_.glyph();const bool seasonal=glyph!=IconArt::TrayGlyph::Mark;
 // Only an idle tray makes the greeting its title. Preparation, recording,
 // review and local saving keep their ordinary title above the activity rows.
 const auto& identity=seasonal&&text.isEmpty()?seasonalTooltip:idleTooltip;
 const auto tooltipTitle=activityTitle(shown,identity,completeUploaded_);
 // Status keeps the title; the greeting stays on as the last line, so the season doesn't hide it.
 if(seasonal&&tooltipTitle!=seasonalTooltip)text=text.isEmpty()||text==tooltipTitle?seasonalTooltip:text+"\n"+seasonalTooltip;
 if(tooltipTitle==activityTitle_&&color==iconColor_&&percent==iconPercent_&&recording==iconRecording_&&text==activityText_&&glyph==iconGlyph_&&done==iconDone_)return;
#ifdef Q_OS_LINUX
 if(native_)native_->setActivity(color,text,percent,recording,tooltipTitle,glyph,done);
 else
#endif
 if(tray_) {
  if(color!=iconColor_||percent!=iconPercent_||recording!=iconRecording_||glyph!=iconGlyph_||done!=iconDone_)tray_->setIcon(Ui::trayIcon({color,percent,recording,glyph,done}));
  if(text!=activityText_||tooltipTitle!=activityTitle_)tray_->setToolTip(tooltipTitle+(text.isEmpty()||text==tooltipTitle?QString{}:QString("\n")+text));
 }
 // The tooltip's title and activity lines as the tray now shows them (#250).
 if(text!=activityText_||tooltipTitle!=activityTitle_)logging::debug(logUi(),"Tray tooltip changed",{{"title",tooltipTitle},{"activity",text}});
 iconColor_=color;iconPercent_=percent;iconRecording_=recording;iconGlyph_=glyph;iconDone_=done;activityText_=text;activityTitle_=tooltipTitle;
}
QString TrayController::attentionLabel()const{
 switch(attention_){
  case Attention::Action:return QStringLiteral("Action failed");
  case Attention::FailedUploads:return QStringLiteral("Failed uploads");
  case Attention::LocalSave:return QStringLiteral("Local save failed");
  case Attention::Destination:return QStringLiteral("Destination error");
  case Attention::Capture:return QStringLiteral("Capture failed");
 }
 return {};
}
void TrayController::latchFailure(const Error& error,const QJsonObject& operation) {
 // A destination rule's refusal is not a failure: no badge, nothing under Failed uploads.
 if(isRuleRefusal(error)||refusedByRule(operation))return;
 auto cause=error;bool uploadFailed=false,localFailed=error.code=="archive_failed";
 for(const auto& value:operation["items"].toArray()){const auto item=value.toObject();const auto itemError=item["error"].toObject(),local=item["local"].toObject();uploadFailed|=item["uploadStatus"]!="uploaded"&&(item["uploadStatus"]=="failed"||meaningfulError(itemError)||operation["state"]=="interrupted")&&!operation["destination"].toObject()["providerId"].toString().isEmpty();localFailed|=local["status"]=="failed"||meaningfulError(local["error"].toObject());if(!cause&&meaningfulError(itemError))cause={itemError["code"].toString(),itemError["message"].toString(),itemError["details"].toObject()};}
 attentionOperation_=operation["id"].toString();attention_=Attention::Action;attentionView_="history";
 const bool setup=QStringList{"output_required","profile_not_found","provider_unavailable","invalid_destination","destination_unavailable","s3_settings_invalid","b2_settings_invalid","config_invalid","credential_setup_required"}.contains(cause.code);
 if(uploadFailed){for(const auto& value:operation["items"].toArray()){const auto item=value.toObject();if(item["uploadStatus"]!="uploaded"&&(item["uploadStatus"]=="failed"||item["uploadStatus"]=="unknown"||meaningfulError(item["error"].toObject())||operation["state"]=="interrupted"))failedItems_.insert(item["artifact"].toObject()["id"].toString(operation["id"].toString()));}attention_=Attention::FailedUploads;attentionView_="historyFailed";}
 else if(localFailed||setup){attention_=localFailed?Attention::LocalSave:Attention::Destination;const QJsonObject recovery{{"action",operation["action"].toString("region")},{"code",localFailed?"archive_failed":cause.code},{"message",localFailed&&cause.message.isEmpty()?"Couldn't save a local copy. Check the local-copy folder.":cause.message}};attentionView_="actionRecovery:"+QString::fromUtf8(QJsonDocument(recovery).toJson(QJsonDocument::Compact));}
 else if(!operation["id"].toString().isEmpty()&&operation["items"].toArray().isEmpty()&&QStringList{"region","window","desktop","edit","record"}.contains(operation["action"].toString()))attention_=Attention::Capture;
 flashError();
}
void TrayController::flashError() {
 completeShown_=false;completeTimer_.stop();
 errorPending_=true;failureShown_=true;
 // A second failure while the badge shows gives it its full time again.
 if(shown_==Activity::Failed)failureTimer_.start();
 refreshActivity();
}
void TrayController::showStage(Activity stage) {
 // A run that steps back (its furthest operation finished first) walks on only from here.
 if(!workingStage(stage))reached_=Activity::Idle;else if(int(stage)<int(shown_))reached_=stage;
 shown_=stage;shownClock_.start();
 if(stage==Activity::Complete)completeTimer_.start();
 if(stage==Activity::Failed)failureTimer_.start();
 stageHistory_.append(QJsonObject{{"activity",activityName(stage)},{"at",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}});
 while(stageHistory_.size()>16)stageHistory_.removeFirst();
 logging::debug(logUi(),"Tray activity changed",{{"activity",activityName(stage)}});
}
void TrayController::activate() { showSettings(); }
void TrayController::showSettings() { showView("settings"); }
void TrayController::showHistory() { showView("history"); }
void TrayController::runMenuCommand(const QString& action,const QString& token) {
 // #2081: work that reads the screen waits until the menu it was chosen from is gone.
 // Only the two menus call this; hotkeys, the main window and session methods never wait.
 const auto run=[guard=QPointer<TrayController>(this),action,token]{
  if(!guard)return;
  // Views opened for this click carry the host's token, so Wayland activates them.
  guard->activationToken_=token;
  const auto clear=qScopeGuard([guard]{if(guard)guard->activationToken_.clear();});
  guard->runCommand(action);
 };
 if(traysettle::readsScreen(action))menuSettle_.afterMenu(action,run);
 else run();
}
void TrayController::runCommand(const QString& action) {
 if (Settings::invocableActionNames().contains(action)) invokeAction(action);
 else if (action.startsWith("delay-")) operations_.setCaptureDelayPreference(action.mid(6).toInt());
 // Raises the recording's bar or review window; with none running (it ended
 // while the menu was open) it does nothing rather than start one.
 else if (action == "show-recording") { for(const auto& value:operations_.activeObservations())if(!commandtext::recordingPhase(value.toObject()).isEmpty()){invokeAction(Settings::recordingActionName());break;} }
 else if (action == "cancel-upload") cancelUploads();
 else if (action == "failed-uploads") acknowledgeFailures();
 else if (action == "edit-clipboard") invokeAction("edit", false, {{"source", "clipboard"}});
 // #2079: Capture region, encrypted whatever the destination's default; no dialog.
 // #2118: until the destination passed its encrypted-page check, it opens that destination's
 // Encrypted links card, which says why and offers Test upload and link; no capture starts.
 else if (action == "region-encrypted") {
  const auto encrypt = operations_.encryptStateFor("region");
  if (encrypt["checkRequired"].toBool() && !encrypt["profileId"].toString().isEmpty()) showView("encryptedLinks:" + encrypt["profileId"].toString());
  else invokeAction("region", false, {{"encrypt", true}});
 }
 else if (action == "edit-file") showView("editFile");
 // Council 2026-12-02: the picker for Upload files…, decided as ui.show decides it (OperationService::uploadFilesView):
 // an encrypted upload whose destination's check hasn't passed opens its Encrypted links card instead, and a route
 // that can't take the files says why; nothing uploads unencrypted.
 else if (action == "upload-files" || action == "upload-files-encrypted") {
  Error refusal;const auto view = operations_.uploadFilesView(action == "upload-files-encrypted", refusal);
  if (!view.isEmpty()) showView(view);
  else if (refusal) notifyFailure(refusal);
 }
 // The album composer on the current draft, and the image picker that adds to it. With no destination
 // that can show an album and nothing unfinished, the reason is shown instead (OperationService::albumEntry).
 else if ((action == "album" || action == "album-images") && albumRefused()) {}
 else if (action == "album") showView("page");
 else if (action == "album-images") showView("albumImages");
 // No destination can show an album: Destinations, to add one or link one for other uploads.
 else if (action == "album-host") showView("destinations");
 else if (action == "capture-settings") showView("captureSettings");
 else if (action == "settings") showSettings();
 else if (action == "history") showHistory();
 // A click on the icon brings a waiting sensitive text prompt forward before History (#1804).
 else if (action == "icon") {if(!operations_.raiseSensitivePrompt(activationToken_))showHistory();}
 // Lands on Settings → General → Updates with its action focused, not the first settings page.
 else if (action == "update") showView("updates");
 else if (action == "quit") { const auto quit = quit_; quit(); }
}
void TrayController::setPageDraft(const QJsonObject& snapshot) {
 if(snapshot==pageDraft_)return;
 pageDraft_=snapshot;refreshMenu();
}
void TrayController::showView(const QString& view) {
 const auto open = openView_;
 open(view, activationToken_);
}
void TrayController::invokeShortcut(const QString& action, const QString& activationToken) {
 // This tray's own open menu holds the keyboard and mouse a selection needs,
 // so close it first. A desktop or window capture keeps it in the picture (#341).
 if (menu_ && menu_->isVisible() && !QStringList{"desktop", "window", "monitor", "repeat"}.contains(action)) menu_->hide();
 const auto previousToken = std::exchange(activationToken_, activationToken);
 const auto restoreToken = qScopeGuard([this, previousToken] { activationToken_ = previousToken; });
 // The five hotkey-only commands dispatch with the tray's exact semantics, never falling back to unencrypted.
 if (action == Settings::regionEncryptedActionName()) {
  const auto encrypt = operations_.encryptStateFor("region");
  if (encrypt["checkRequired"].toBool() && !encrypt["profileId"].toString().isEmpty()) { showView("encryptedLinks:" + encrypt["profileId"].toString()); return; }
  invokeAction("region", true, {{"encrypt", true}});
  return;
 }
 if (action == Settings::uploadFilesActionName() || action == Settings::uploadEncryptedActionName()) {
  Error refusal;
  const auto view = operations_.uploadFilesView(action == Settings::uploadEncryptedActionName(), refusal);
  if (!view.isEmpty()) showView(view);
  else if (refusal) notifyFailure(refusal);
  return;
 }
 if ((action == Settings::albumActionName() || action == Settings::albumImagesActionName()) && albumRefused()) return;
 if (action == Settings::albumActionName()) { showView("page"); return; }
 if (action == Settings::albumImagesActionName()) { showView("albumImages"); return; }
 // A hotkey starts at once: only a row chosen in the menu waits for the menu to go (runMenuCommand, #2081).
 invokeAction(action, true);
}
bool TrayController::albumRefused() {
 if (pageDraft_.value("rows").toInt() > 0 || pageDraft_.value("typed").toBool()) return false;
 const auto entry = operations_.albumEntry();
 if (entry["available"].toBool()) return false;
 // A destination rule's refusal ("Imgur can't show albums."), with its Choose what happens.
 if (const auto refusal = entry["refusal"].toObject(); !refusal.isEmpty()) { notifyRefusal({refusal["code"].toString(), refusal["message"].toString(), refusal["details"].toObject()}); return true; }
 notifyFailure({entry["reasonCode"].toString(), entry["reason"].toString(), {}});
 return true;
}
void TrayController::invokeAction(const QString& action, bool fromShortcut, const QJsonObject& options) {
 // The tray opens or raises a recording; its shortcut toggles it.
 auto effective = action == Settings::recordingActionName() && options.isEmpty() ? QJsonObject{{"mode", fromShortcut ? "toggle" : "open"}} : options;
 // A click's token raises the editor that is already open (#657).
 if (action == "edit" && !activationToken_.isEmpty()) effective["activationToken"] = activationToken_;
 // The tray's captures start after the chosen delay (#1363). A shortcut waits
 // only when preferences.captureDelayShortcuts says so, and an edit only when it
 // captures the screen (the clipboard and a file have nothing to wait for).
 if (const auto settings = operations_.settingsSnapshot(); (!fromShortcut || settings.captureDelayShortcuts) && settings.captureDelaySeconds > 0 && Settings::delayableAction(action) && !effective.contains("delaySeconds") && (action != "edit" || Settings::delayableEditSource(effective.value("source").toString("region"))))
  effective["delaySeconds"] = settings.captureDelaySeconds;
 // The icon answers the press itself, before the service has accepted the work: a
 // recording has its own bar and badge instead.
 // A sensitive text finding (#1804) is answered by the person at the prompt.
 effective["sensitiveText"] = "prompt";
 const bool capture=action!=Settings::recordingActionName();
 // Drawn one event-loop turn later, still long before the journal accepts the
 // work: painting the icon and its menu first held the selector back by about
 // 3 ms on every desktop, more after the kernel had reclaimed that code.
 if(capture){++startPending_;startTimer_.start();failureShown_=false;completeShown_=false;failureTimer_.stop();completeTimer_.stop();QTimer::singleShot(0,this,&TrayController::refreshActivity);}
 operations_.invoke(action, [guard = QPointer<TrayController>(this), fromShortcut,action,capture](Error error, QJsonObject) {
  // Accepted work is an observation by now; a refusal ends the press.
  if (guard && capture) {guard->startPending_=qMax(0,guard->startPending_-1);if(!guard->startPending_)guard->startTimer_.stop();guard->refreshActivity();}
  if (guard && !error && guard->errorLog_) guard->errorLog_->resolve("action.invoke:"+action,"It worked when tried again");
  if (guard && error) {
   qWarning("Action rejected: %s", qPrintable(error.code));
   if (error.code != "busy_selecting") guard->logError(ErrorLog::kindForAction(action),error,"action.invoke:"+action,action);
   // A second Copy text press while one runs: say so and change nothing else.
   if (error.code == "text_busy") { if (guard->operations_.settingsSnapshot().notifications) guard->notifyMessage("text_busy", "Copy text", error.message, false); return; }
   if (error.code == "copy_image_busy") { if (guard->operations_.settingsSnapshot().notifications) guard->notifyMessage("copy_image_busy", "Copy image", error.message, false); return; }
   if (fromShortcut) {
    // Re-entry must not map a view over selection or startup recovery.
    if (error.code == "busy_selecting" || error.code == "initializing") return;
    if (guard->shortcutFeedbackClock_.isValid() && guard->lastShortcutError_ == error.code &&
        guard->shortcutFeedbackClock_.elapsed() < 2000) return;
    guard->lastShortcutError_ = error.code;
    guard->shortcutFeedbackClock_.start();
   }
   const bool configuration=QStringList{"output_required","profile_not_found","provider_unavailable","invalid_destination","destination_unavailable","s3_settings_invalid","b2_settings_invalid","config_invalid","archive_failed"}.contains(error.code);
   if(configuration&&!fromShortcut){const QJsonObject recovery{{"action",action},{"code",error.code},{"message",error.message}};guard->showView("actionRecovery:"+QString::fromUtf8(QJsonDocument(recovery).toJson(QJsonDocument::Compact)));}
   else if (!fromShortcut) guard->showHistory();
   if (guard){guard->notifyFailure(error);guard->latchFailure(error,{{"action",action}});}
  }
 }, effective);
}
void TrayController::openLink(const QUrl& link,const QString& target,std::function<void(const QJsonObject&)> done) {
 host::openLink(link,[target,done=std::move(done)](const QJsonObject& result){logOpened(target,result);if(done)done(result);});
}
#ifdef Q_OS_LINUX
void TrayController::openNotificationLink(const QUrl& link) {
 if(!link.isValid()||(link.scheme()!="https"&&link.scheme()!="http"))return;
 openLink(link,"notification-link");
}
#endif
int TrayController::closeOwnNotifications(std::function<void()> gone) {
#ifdef Q_OS_LINUX
 if(native_)return native_->closeNotifications(std::move(gone));
 ++trayNoticeGeneration_;
 auto bus=QDBusConnection::sessionBus();
 const auto open=std::exchange(trayOpen_,{});
 const bool balloon=std::exchange(trayBalloon_,false);
 if(balloon&&tray_){
  // Qt's X11 fallback removes its balloon when its tray icon is hidden.
  const bool visible=tray_->isVisible();tray_->hide();if(visible)tray_->show();disconnect(trayRestartClick_);
 }
 if(!bus.isConnected()&&!balloon)return 0;
 for(const uint id:open)closeTrayNotification(id);
 const int pending=trayMessagesInFlight_+trayClosesInFlight_+int(balloon);
 if(pending){
  const auto id=operations_.scroll().activeId();
  operations_.scroll().holdStart(5000,true);
  auto* waiting=new QTimer(this);waiting->setInterval(50);
  connect(waiting,&QTimer::timeout,this,[this,waiting,id,gone]{
   if(operations_.scroll().activeId()!=id){waiting->stop();waiting->deleteLater();return;}
   if(trayMessagesInFlight_||trayClosesInFlight_){operations_.scroll().holdStart(5000,true);return;}
   waiting->stop();waiting->deleteLater();if(gone)gone();
  });
  waiting->start();
 }
 return pending;
#else
 Q_UNUSED(gone);
 return 0;
#endif
}
void TrayController::notifyMessage(const QString& code, const QString& title, const QString& message, bool warning,const QUrl& link,const QString& diagnosticsOperation,const QString& revealPath,const QString& diagnosticsLabel,const QString& chooseProfile) {
 Q_UNUSED(link);Q_UNUSED(diagnosticsOperation);Q_UNUSED(revealPath);Q_UNUSED(diagnosticsLabel);
 if(holdNotices_&&operations_.scroll().active()){
  if(heldNotices_.size()<32)heldNotices_.append({code,title,message,warning,link,diagnosticsOperation,revealPath,diagnosticsLabel,chooseProfile});
  return;
 }
 // Each toast, so "a toast appeared" can be matched to its cause (#250). The
 // text can name files: diagnostics packages hash it unless --include-names.
 QJsonObject fields{{"notificationId",qint64(++notifications_)},{"summary",code},{"title",title},{"notificationText",message},{"warning",warning}};
 if(!diagnosticsOperation.isEmpty())fields["operationId"]=diagnosticsOperation;
 logging::info(logUi(),"Notification shown",fields);
#ifdef Q_OS_LINUX
 if (native_) {
  QList<NotificationAction> actions;
  if(!diagnosticsOperation.isEmpty())actions.append({"save-diagnostics",diagnosticsLabel.isEmpty()?QString("Save diagnostics"):diagnosticsLabel,diagnosticsOperation});
  if(!revealPath.isEmpty())actions.append({"show-in-folder","Show in folder",revealPath});
  // A rule refusal Other uploads can fix: the button and a click on the notice open the setting.
  if(!chooseProfile.isEmpty())actions.append({chooseOtherUploadsKey,chooseOtherUploadsLabel(),chooseProfile,true});
  // No notification server answered: a refusal opens the non-error dialog instead of being dropped.
  std::function<void()> undelivered;
  // Never into a scrolling capture's frames (CodeRabbit): the dialog waits for the capture's end, as notices do.
  if(code==refusalCode)undelivered=[guard=QPointer<TrayController>(this),title,message,chooseProfile]{if(!guard)return;
   const auto view="uploadRefused:"+QString::fromUtf8(QJsonDocument(QJsonObject{{"title",title},{"message",message},{"profileId",chooseProfile}}).toJson(QJsonDocument::Compact));
   if(guard->holdNotices_){if(guard->heldRefusalViews_.size()<8)guard->heldRefusalViews_.append(view);return;}
   guard->showView(view);};
  native_->notify(title, message, warning,link,actions,std::move(undelivered));
 }
 else if (tray_) showTrayMessage(title, message, warning, chooseProfile.isEmpty()?QList<NotificationAction>{}:QList<NotificationAction>{{chooseOtherUploadsKey,chooseOtherUploadsLabel(),chooseProfile,true}});
#else
 if (tray_) tray_->showMessage(title, message, warning ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information);
#endif
}
#ifdef Q_OS_LINUX
// Qt 6.11.2+'s D-Bus tray waits on this thread for Notify's reply. On Plasma X11 the
// server is plasmashell, whose Klipper is meanwhile waiting for this thread to
// hand over the link just copied: both stall until Klipper's clipboard reads
// time out, 10-20 s with every session request unanswered (#597). Send Qt's own
// request without waiting; only a bus with no notification server falls back to
// Qt, whose tray then shows the message itself.
// The urgency is a D-Bus byte: GNOME Shell shows no banner for an int or for 0 (#1105).
void TrayController::closeTrayNotification(uint id,int attempt) {
 if(trayKnownClosed_.contains(id)){trayClosingIds_.removeAll(id);return;}
 if(!trayClosingIds_.contains(id))trayClosingIds_.append(id);
 trayActions_.remove(id);
 auto close=QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","CloseNotification");
 close<<id;++trayClosesInFlight_;
 auto* pending=new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(close,1000),this);
 connect(pending,&QDBusPendingCallWatcher::finished,this,[this,id,attempt](QDBusPendingCallWatcher* p){
  const QDBusPendingReply<> reply=*p;p->deleteLater();
  if(reply.isError()&&!trayKnownClosed_.contains(id)&&operations_.scroll().active()){
   if(attempt>=2){
    --trayClosesInFlight_;trayClosingIds_.removeAll(id);trayOpen_.append(id);
    operations_.scroll().failPreparation({"notification_close_failed","Couldn't close a put.gd notification. Dismiss it and try capturing again.",{}});
    return;
   }
   QTimer::singleShot(500,this,[this,id,attempt]{--trayClosesInFlight_;if(operations_.scroll().active())closeTrayNotification(id,attempt+1);else {trayClosingIds_.removeAll(id);if(!trayKnownClosed_.contains(id))trayOpen_.append(id);}});
   return;
  }
  --trayClosesInFlight_;trayClosingIds_.removeAll(id);if(reply.isError()&&!trayKnownClosed_.contains(id))trayOpen_.append(id);
 });
}
void TrayController::trayNotificationClosed(uint id,uint reason) {
 Q_UNUSED(reason);
 trayOpen_.removeAll(id);trayActions_.remove(id);
 if(trayClosingIds_.contains(id)||trayMessagesInFlight_){
  if(!trayKnownClosed_.contains(id))trayKnownClosed_.append(id);
  if(trayKnownClosed_.size()>256)trayKnownClosed_.removeFirst();
 }
}
void TrayController::showTrayMessage(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions) {
 if(!trayMessagesInFlight_&&!trayClosesInFlight_)trayKnownClosed_.clear();
 auto bus=QDBusConnection::sessionBus();
 if(!trayClosedConnected_&&bus.isConnected())trayClosedConnected_=bus.connect("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","NotificationClosed",this,SLOT(trayNotificationClosed(uint,uint)));
 // A warning is transient only where the server would restore it after a restart (#1298): ask its name first.
 if(warning&&bus.isConnected()){
  auto* named=new QDBusPendingCallWatcher(bus.asyncCall(QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","GetServerInformation")),this);
  connect(named,&QDBusPendingCallWatcher::finished,this,[this,title,message,actions](QDBusPendingCallWatcher* p) {
   p->deleteLater();
   const QDBusPendingReply<QString,QString,QString,QString> server=*p;
   askCapabilities(title,message,true,actions,server.isValid()&&putgd::notifications::failuresTransient(server.argumentAt<0>()));
  });
  return;
 }
 askCapabilities(title,message,warning,actions,false);
}
void TrayController::askCapabilities(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions, bool transient) {
 auto bus=QDBusConnection::sessionBus();
 if(actions.isEmpty()||!bus.isConnected()){sendTrayMessage(title,message,warning,actions,transient);return;}
 // A server with no buttons, like UKUI's, would keep the notice up with nothing to press.
 auto* asked=new QDBusPendingCallWatcher(bus.asyncCall(QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","GetCapabilities")),this);
 connect(asked,&QDBusPendingCallWatcher::finished,this,[this,title,message,warning,actions,transient](QDBusPendingCallWatcher* p) {
  p->deleteLater();
  const QDBusPendingReply<QStringList> capabilities=*p;
  sendTrayMessage(title,message,warning,capabilities.isValid()&&!capabilities.value().contains("actions")?QList<NotificationAction>{}:actions,transient);
 });
}
void TrayController::sendTrayMessage(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions, bool transient) {
 if(holdNotices_){if(heldTrayMessages_.size()<32)heldTrayMessages_.append({title,message,warning,actions,transient});return;}
 static constexpr int balloonMs=30000;
 const auto fallback=[this,tray=QPointer<QSystemTrayIcon>(tray_),title,message,warning,actions]{
  if(!tray||holdNotices_)return;
  trayBalloon_=true;disconnect(trayRestartClick_);
  const auto icon=warning?QSystemTrayIcon::Warning:QSystemTrayIcon::Information;
  if(actions.isEmpty()){tray->showMessage(title,message,icon);return;}
  // A waiting sensitive text prompt (#1829): a click on the balloon brings it forward.
  // A rule refusal Other uploads can fix: a click on the balloon opens the setting, as the notice's button does (CodeRabbit).
  if(actions.first().key==QLatin1String(chooseOtherUploadsKey)){
   const auto clicked=trayRestartClick_=connect(tray,&QSystemTrayIcon::messageClicked,this,[this,tray,id=actions.first().value]{if(tray&&!tray->geometry().contains(QCursor::pos()))chooseOtherUploads(id);},Qt::SingleShotConnection);
   tray->showMessage(title,message,icon,balloonMs);
   QTimer::singleShot(balloonMs,this,[clicked]{disconnect(clicked);});
   return;
  }
  if(actions.first().key=="show-sensitive"){
   const auto clicked=trayRestartClick_=connect(tray,&QSystemTrayIcon::messageClicked,this,[this,tray,id=actions.first().value]{if(tray&&!tray->geometry().contains(QCursor::pos()))operations_.raiseSensitivePrompt(id,{});},Qt::SingleShotConnection);
   tray->showMessage(title,message+" Click to show it.",icon,balloonMs);
   QTimer::singleShot(balloonMs,this,[clicked]{disconnect(clicked);});
   return;
  }
  // No notification server, as on a plain LXDE: Qt's balloon has no buttons, so a click on it restarts.
  // Qt reports a click on the tray icon as a click on the balloon too; that one only dismisses it.
  const auto clicked=trayRestartClick_=connect(tray,&QSystemTrayIcon::messageClicked,this,[tray,name=actions.first().value]{if(tray&&!tray->geometry().contains(QCursor::pos()))restartFileManager(name);},Qt::SingleShotConnection);
  tray->showMessage(title,message+" Click to restart it.",icon,balloonMs);
  QTimer::singleShot(balloonMs,this,[clicked]{disconnect(clicked);});
 };
 auto bus=QDBusConnection::sessionBus();
 if(!bus.isConnected()){fallback();return;}
 if(trayMessagesInFlight_>=8)return;
 auto call=QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","Notify");
 QStringList names;QHash<QString,QString> values;QVariantMap hints{{"urgency",QVariant::fromValue(static_cast<uchar>(warning?2:1))}};
 if(transient)hints.insert("transient",true);
 for(const auto& action:actions){names<<action.key<<action.label;values.insert(action.key,action.value);}
 for(const auto& action:actions)if(action.onClick){names<<"default"<<action.label;values.insert("default",action.key+'\n'+action.value);break;}
 // Buttons stay until used, as NativeTray's do where the server has no list to keep them in.
 if(!values.isEmpty()){
  hints.insert("resident",true);
  if(!trayActionsConnected_)trayActionsConnected_=bus.connect("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","ActionInvoked",this,SLOT(trayNotificationAction(uint,QString)));
 }
 call.setArguments({QCoreApplication::applicationName(),uint(0),QString(warning?"dialog-warning":"dialog-information"),title,message,names,hints,values.isEmpty()?10000:0});
 const auto generation=trayNoticeGeneration_;
 ++trayMessagesInFlight_;
 auto* pending=new QDBusPendingCallWatcher(bus.asyncCall(call),this);
 connect(pending,&QDBusPendingCallWatcher::finished,this,[this,fallback,values,generation](QDBusPendingCallWatcher* p) {
  --trayMessagesInFlight_;p->deleteLater();
  const QDBusPendingReply<uint> reply=*p;
  if(generation!=trayNoticeGeneration_||holdNotices_){
   if(reply.isValid())closeTrayNotification(reply.value());
   return;
  }
  if(reply.isValid()&&trayKnownClosed_.contains(reply.value()))return;
  if(reply.isValid()&&!values.isEmpty())trayActions_.insert(reply.value(),values);
  if(reply.isValid()){trayOpen_.append(reply.value());if(trayOpen_.size()>16)trayOpen_.removeFirst();}
  const auto error=p->error().type();
  if(error==QDBusError::ServiceUnknown||error==QDBusError::UnknownObject||error==QDBusError::UnknownInterface||error==QDBusError::UnknownMethod)fallback();
 });
}
void TrayController::trayNotificationAction(uint id,const QString& key) {
 if(!trayActions_.value(id).contains(key))return;
 const auto value=trayActions_.take(id).value(key);
 // A resident notification isn't removed by its server when used; put.gd closes it.
 auto close=QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","CloseNotification");
 close<<id;QDBusConnection::sessionBus().asyncCall(close);
 if(key=="default"){const auto chosen=value.section('\n',0,0);if(chosen==chooseOtherUploadsKey)chooseOtherUploads(value.section('\n',1));return;}
 if(key.startsWith("restart-file-manager-"))restartFileManager(value);
 else if(key=="show-sensitive")operations_.raiseSensitivePrompt(value,{});
 else if(key==chooseOtherUploadsKey)chooseOtherUploads(value);
}
#endif
void TrayController::setUpdateStatus(const QJsonObject& status) {
 const auto result=status["result"].toObject();
 // Stable only; a repository install keeps the item although put.gd does not notify.
 const auto label=status["channel"]=="stable"&&result["updateAvailable"].toBool()?"Update: "+result["latest"].toString():QString();
 if(label==updateLabel_)return;
 updateLabel_=label;
 refreshMenu();
}
void TrayController::notifyUpdate(const QJsonObject& result) {
 if(!available())return;
 notifyMessage("update_available","Update available","put.gd "+result["latest"].toString()+" is available. Download it in Settings → General → Updates.",false,QUrl(result["notesUrl"].toString()));
}
void TrayController::notifyDesktopSetup(const QString& code, const QString& message) {
 if(code != "gnome_login_required" && code != "gnome_extension_updated")logError("desktop_setup",{code,message,{}},"desktop:"+code);
 notifyMessage(code, "Desktop setup", message, code != "gnome_login_required" && code != "gnome_extension_updated");
}
void TrayController::logError(const QString& kind,const Error& error,const QString& subject,const QString& action) {
 if(!errorLog_||!ErrorLog::userFacing(error))return;
 ErrorLog::Entry context;context.subject=subject;context.action=action;
 errorLog_->record(kind,error,context);
}
void TrayController::notifyFailure(const Error& error) {
 if(isRuleRefusal(error)){notifyRefusal(error);return;}
 if(error)latchFailure(error);
 if (error) notifyMessage(error.code,"Action failed", error.message, true);
}
void TrayController::notifyRefusal(const Error& error) {
 if(!error)return;
 logging::info(logUi(),"Upload refused by a destination rule",{{"code",error.code},{"profileId",error.details.value("profileId")},{"refusedBy",error.details.value("refusedBy")}});
 if(!operations_.settingsSnapshot().notifications)return;
 // "Choose what happens" only where Other uploads can fix it, and only while that destination is still saved.
 const auto profileId=error.details.value("profileId").toString();
 const bool choose=otherUploadsFixes(error.details)&&!profileId.isEmpty()&&operations_.settingsSnapshot().profiles.contains(profileId);
 notifyMessage(refusalCode,refusalTitle(),error.message,false,{},{},{},{},choose?profileId:QString());
}
void TrayController::chooseOtherUploads(const QString& profileId) {
 // Destinations → <name> with its Other uploads "Go to" box focused; Destinations alone when it has been removed.
 if(!profileId.isEmpty()&&operations_.settingsSnapshot().profiles.contains(profileId))showView("otherUploads:"+profileId);
 else showView("destinations");
}
void TrayController::saveDiagnostics(const QString& operationId) {
 if(!saveDiagnostics_||operationId.isEmpty())return;
 saveDiagnostics_(operationId,[guard=QPointer<TrayController>(this),operationId](Error error,QJsonObject result) {
  if(!guard)return;
  if(error)guard->logError("diagnostics",error,"diagnostics.bundle:"+operationId);
  if(error)guard->notifyMessage("diagnostics_not_saved","Diagnostics not saved",error.message,true);
  else guard->notifyDiagnosticsSaved(result);
 });
}
void TrayController::notifyDiagnosticsSaved(const QJsonObject& result) {
 const QFileInfo file(result["path"].toString());if(file.fileName().isEmpty())return;
 // With diagnostics.bundle upload (#123, #158) it also says where the package went.
 QString uploaded=" Nothing was uploaded.";
 const auto uploadError=result["uploadError"].toObject();
 if(result.contains("link"))uploaded=" Uploaded to "+result["upload"].toObject()["label"].toString()+(result["linkCopied"].toBool()?". Link copied.":".");
 else if(uploadError["code"]=="diagnostics_link_unavailable")uploaded=" Uploaded to "+result["upload"].toObject()["label"].toString()+" (no link available).";
 else if(!uploadError.isEmpty()){const auto reason=failureReason(uploadError);uploaded=" Not uploaded"+(reason.isEmpty()?QString("."):": "+reason+".");}
 notifyMessage("diagnostics_saved","Diagnostics saved",file.fileName()+" ("+ByteSize::summary(result["bytes"].toInteger())+") in "+QDir::toNativeSeparators(file.absolutePath())+"."+uploaded,false,{},{},file.absoluteFilePath());
}
namespace {
QString fileManagerName(const QString& name){
 static const QHash<QString,QString> names{{"pcmanfm","PCManFM"},{"pcmanfm-qt","PCManFM-Qt"}};
 return names.value(name,name);
}
}
void TrayController::notifyFileManagerMenu(const QStringList& restartable) {
 if(holdNotices_){heldFileManagerNotices_.append(restartable);return;}
 QString message=QStringLiteral("Added \"Upload with put.gd\" and \"Upload encrypted with put.gd\" to your file manager's right-click menu.");
 if(!restartable.isEmpty()){
  // Short, what matters first: some servers cut a body at about 80 characters.
  // "If it's missing": a file manager that hasn't shown a menu yet needs no restart.
  message=QStringLiteral("Added put.gd's upload entries to your right-click menu. Restart %1 if they're missing (closes its open windows).").arg(fileManagerName(restartable.first()));
 }
 logging::info(logUi(),"Notification shown",{{"notificationId",qint64(++notifications_)},{"summary","file_manager_menu"},{"title","File manager menu"},{"notificationText",message},{"warning",false}});
#ifdef Q_OS_LINUX
 // One button per file manager; each key is unique, its value names the file manager.
 QList<NotificationAction> actions;for(const auto& name:restartable)actions.append({"restart-file-manager-"+name,"Restart "+fileManagerName(name),name});
 if(native_){native_->notify("File manager menu",message,false,{},actions);return;}
 if(tray_)showTrayMessage("File manager menu",message,false,actions);
#else
 if(tray_)tray_->showMessage("File manager menu",message,QSystemTrayIcon::Information);
#endif
}
// #1804, #1829: one notice per prompt a person is shown, on every desktop: a tray host may open the menu on
// a click instead of activating put.gd (Ubuntu's AppIndicator). Show raises the prompt another window covers.
void TrayController::announceSensitivePrompt(const QString& id) {
 if(!operations_.settingsSnapshot().notifications)return;
 // Once per prompt: a file selection's later prompt is new, a repeat of one already announced is not.
 const int prompt=operations_.sensitivePromptNumber(id);
 // Already answered (0), or already announced: nothing to say. -1 is no check session (a test's signal).
 if(prompt==0||(prompt>0&&announcedSensitive_.value(id)>=prompt))return;
 // Never into a scrolling capture's frames: it goes out after the capture, if the prompt still waits.
 if(holdNotices_){if(!heldSensitivePrompts_.contains(id)&&heldSensitivePrompts_.size()<32)heldSensitivePrompts_.append(id);return;}
 if(prompt>0){announcedSensitive_.insert(id,prompt);while(announcedSensitive_.size()>64)announcedSensitive_.erase(announcedSensitive_.begin());}
 const auto message=QStringLiteral("A capture needs review before it uploads.");
 logging::info(logUi(),"Notification shown",{{"notificationId",qint64(++notifications_)},{"summary","sensitive_text_found"},{"title","Review before uploading"},{"notificationText",message},{"warning",false},{"operationId",id}});
#ifdef Q_OS_LINUX
 const QList<NotificationAction> actions{{"show-sensitive","Show",id}};
 if(native_){native_->notify("Review before uploading",message,false,{},actions);return;}
 if(tray_)showTrayMessage("Review before uploading",message,false,actions);
#else
 if(tray_)tray_->showMessage("Review before uploading",message,QSystemTrayIcon::Information);
#endif
}
void TrayController::notifyFileManagerProblem(const QString& message) {logError("other",{"file_manager_menu_problem",message,{}},"file_manager_menu");notifyMessage("file_manager_menu_problem","File manager menu",message,true);}
bool TrayController::restartFileManager(const QString& name) {
 const auto script=FileManagerIntegration::restartScript(name);
 if(script.isEmpty())return false;
 logging::info(logUi(),"File manager restart",{{"fileManager",name}});
 return host::startDetached("/bin/sh",{"-c",script,"putgd-restart",name});
}
// The button carries the path put.gd itself just saved, whatever its name (#223).
void TrayController::showSavedPackage(const QString& path) {
 const auto error=revealPackage(path,true);if(!error)return;
 qWarning("Show in folder refused: %s",qPrintable(error.code));
 logError("diagnostics",error);
 notifyMessage("show_in_folder_refused","Show in folder failed",error.message,true);
}
Error TrayController::revealPackage(const QString& path,bool savedHere) {
 static const QRegularExpression name("^putgd-diagnostics-[0-9]{8}-[0-9]{6}Z(-[0-9]+)?\\.zip$");
 const QFileInfo file(path);
 if(!QDir::isAbsolutePath(path)||(!savedHere&&!name.match(file.fileName()).hasMatch()))return {"invalid_request","Show in folder takes the absolute path of a saved put.gd diagnostics package",{}};
 if(!file.isFile()||file.isSymLink())return {"diagnostics_package_missing","Couldn't find the diagnostics package.",{{"path",path}}};
#ifdef Q_OS_LINUX
 // The file manager selects the package; without one, the portal or gio opens its folder.
 host::showInFolder(file.absoluteFilePath(),[](const QJsonObject& result){logOpened("diagnostics-folder",result);});
 return {};
#else
 return {"diagnostics_reveal_unsupported","Show in folder is not supported on this platform",{}};
#endif
}
}
