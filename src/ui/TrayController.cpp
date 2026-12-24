#include "TrayController.h"
#include "core/StringsList.h"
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
#include "ScrollNotice.h"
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
#include <optional>
#include <algorithm>
#include "putgd/strings/tray.h"
#include "putgd/strings/core.h"

namespace putgd {
namespace {
bool meaningfulError(const QJsonObject& error) {
 const auto code=error["code"].toString();return !code.isEmpty()&&code!="copy_suppressed";
}

// put.gd's list style ("A and B", "A, B and C").
QString andList(const QStringList& items){return strings::list(items,strings::Conjunction::And);}
QString orList(const QStringList& items){return strings::list(items,strings::Conjunction::Or);}
const QString idleTooltip = strings::core::name::product();
const QString seasonalTooltip = strings::tray::tooltip::seasonal();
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
 
 // checking: #1804. Each phase id the operations use has its words; the id picks them, never the reverse.
 static const QHash<QString,QString(*)()> phases{{"preflight",[](){return strings::tray::phase::preflight();}},{"saving_local",[](){return strings::tray::phase::saving_local();}},
  {"checking",[](){return strings::tray::phase::checking();}},{"sensitive_text_found",[](){return strings::tray::phase::review();}},{"sharing",[](){return strings::tray::phase::sharing();}},{"reconciling",[](){return strings::tray::phase::reconciling();}},
  {"preparing",[](){return strings::tray::phase::preparing();}},{"queued",[](){return strings::tray::phase::queued();}},{"acquiring",[](){return strings::tray::phase::acquiring();}},{"accepted",[](){return strings::tray::phase::accepted();}},
  {"uploading",[](){return strings::tray::phase::uploading();}},{"finalizing",[](){return strings::tray::phase::finalizing();}},{"encrypting",[](){return strings::tray::phase::encrypting();}},{"starting",[](){return strings::tray::phase::starting();}},
  {"editing",[](){return strings::tray::phase::editing();}},{"running",[](){return strings::tray::phase::running();}}};
 if(phase.isEmpty())return strings::tray::phase::preparing();
 if(const auto words=phases.value(phase))return words();
 return strings::tray::phase::running();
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
 // "Uploading: 12 MB of 40 MB (30%) · 2 uploading, 3 waiting, 1 done"
 QString summary(const QString& phase) const {
  auto text=phase;
  if(total>0)text=strings::tray::activity::sent_of_total(phase,ByteSize::summary(sent),ByteSize::summary(total),qBound(0,int(100.0*sent/total),100));
  else if(known)text=strings::tray::activity::sent_transferred(phase,ByteSize::summary(sent));
  auto counts=strings::tray::activity::uploading_count(running);
  if(waiting)counts=strings::tray::activity::counts_next(counts,strings::tray::activity::waiting_count(waiting));
  if(done)counts=strings::tray::activity::counts_next(counts,strings::tray::activity::done_count(done));
  if(failed)counts=strings::tray::activity::counts_next(counts,strings::tray::activity::failed_count(failed));
  return strings::tray::activity::with_counts(text,counts);
 }
};
QString activityLine(const QJsonObject& operation) {
 const auto phase=operation["phase"].toString(operation["state"].toString());
 auto text=phaseLabel(operation);const auto items=operation["items"].toArray();
 if(phase=="uploading"||phase=="finalizing"||phase=="preparing") {
  // Several files transferring at once (#28, #175): the count and the combined
  // bytes, the way History's active row reads.
  TransferCounts counts;counts.add(items);
  if(counts.running>1)return counts.summary(text);
  for(qsizetype index=0;index<items.size();++index) {
   const auto item=items[index].toObject();if(item["uploadStatus"]!="uploading")continue;
   if(items.size()>1)text=strings::tray::activity::file_of(text,index+1,items.size());
   const auto progress=UploadProgress::fromJson(item["uploadProgress"].toObject());
   const auto source=ByteSize::summary(item["artifact"].toObject()["bytes"].toInteger());
   if(progress&&progress->bytesTransferred) {
    const auto sent=ByteSize::summary(*progress->bytesTransferred);
    if(progress->bytesTotal) {
     const auto total=ByteSize::summary(*progress->bytesTotal);
     text=*progress->bytesTotal>0?strings::tray::activity::sent_of_total(text,sent,total,int(100.0 * *progress->bytesTransferred / *progress->bytesTotal))
                                 :strings::tray::activity::sent_of_unknown_total(text,sent,total);
    } else {
     text=strings::tray::activity::sent_source_size(text,sent,source);
     const auto estimate=transferPercent(item);if(estimate>=0)text=strings::tray::activity::estimated(text,estimate);
    }
   } else text=strings::tray::activity::source_size(text,source);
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
 if(observations.size()>3)lines.append(strings::tray::activity::more_in_progress(observations.size()-3));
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
QString completeText(bool uploaded){return uploaded?strings::tray::activity::title_uploaded():strings::tray::activity::title_saved();}
QString activityTitle(Activity activity,const QString& identity,bool uploaded) {
 switch(activity) {
 case Activity::Failed: return strings::tray::activity::title_failed();
 case Activity::Complete: return completeText(uploaded);
 case Activity::Uploading: return strings::tray::activity::title_uploading();
 case Activity::Processing: return strings::tray::activity::title_processing();
 case Activity::Capturing: return strings::tray::activity::title_capturing();
 case Activity::Idle: return identity;
 }
 return identity;
}
// attentionStatus: TrayController::attentionStatus(), the failure's sentence.
QString activityStatus(Activity activity,const QString& attentionStatus,const QString& lines,bool uploaded) {
 switch(activity) {
 case Activity::Failed: return attentionStatus+(lines.isEmpty()?QString{}:"\n"+lines);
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
 connect(&operations_.recording(),&RecordingService::reviewBehind,this,&TrayController::announceRecordingReview);
 connect(&operations_.recording(),&RecordingService::changed,this,[this]{if(!operations_.recording().reviewing())closeRecordingReviewNotice();});
 connect(&operations_.scroll(),&ScrollCaptureService::warning,this,[this](const QString&,const QString& message,const QString& reason){
  logError("capture",{"scroll_"+reason,message,{{"reason",reason}}},"scroll:"+reason,"scroll");
  if(const auto notice=scrollnotice::forWarning(reason,operations_.settingsSnapshot().notifications))notifyMessage(notice->code,notice->title,message,true);});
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
  for(const auto& n:std::exchange(heldTrayMessages_,{}))sendTrayMessage(n.title,n.message,n.warning,n.actions);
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
  if(available())notifyMessage("recording_budget_stopped",putgd::strings::tray::tray_controller::recording_stopped(),stop["message"].toString(),true);
 });
 // History could not save some results; a restart's recovery saves them (#1579). Once per session.
 connect(&operations_,&OperationService::historyResultsUnsaved,this,[this]{
  logError("history",{"history_results_unsaved",putgd::strings::tray::tray_controller::history_results_unsaved(),{}},"history_results_unsaved");
  if(operations_.settingsSnapshot().notifications)notifyMessage("history_results_unsaved",putgd::strings::tray::tray_controller::history_not_saved(),putgd::strings::tray::tray_controller::history_results_unsaved(),true);
 });
 // Uploads an automatic cleanup could not abort, once for each (#226).
 connect(&operations_,&OperationService::incompleteUploadsKept,this,[this](const QJsonObject& notice) {
  logError("upload",{"incomplete_uploads_kept",notice["message"].toString(),{{"count",notice["count"]},{"bytes",notice["bytes"]}}});
  if(available())notifyMessage("incomplete_uploads_kept",putgd::strings::tray::tray_controller::incomplete_uploads_left(),notice["message"].toString(),true);
 });
#ifdef Q_OS_LINUX
 if (!qobject_cast<QApplication*>(QCoreApplication::instance())) {
  native_ = std::make_unique<NativeTray>(this);
  connect(native_.get(), &NativeTray::notificationActivated,this,&TrayController::openNotificationLink);
  connect(native_.get(), &NativeTray::notificationAction,this,[this](const QString& key,const QString& value,const QString& token) {
   if(key=="save-diagnostics")saveDiagnostics(value);
   else if(key=="show-in-folder")showSavedPackage(value);
   else if(key.startsWith("restart-file-manager-"))restartFileManager(value);
   else if(key=="show-sensitive")operations_.raiseSensitivePrompt(value,!token.isEmpty()?token:(makeActivationTokenForViews_&&makeActivationToken_?makeActivationToken_():QString{}));
   else if(key==showRecordingKey)showWaitingRecording(value,token);
   else if(key==chooseOtherUploadsKey){
    const auto previousToken=std::exchange(activationToken_,token);const auto previousUser=std::exchange(userInitiated_,true);
    const auto restore=qScopeGuard([this,previousToken,previousUser]{activationToken_=previousToken;userInitiated_=previousUser;});
    chooseOtherUploads(value);
   }
  });
  connect(native_.get(), &NativeTray::menuAboutToShow,this,&TrayController::refreshMenu);
  connect(native_.get(), &NativeTray::availabilityChanged, this, &TrayController::availabilityChanged);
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
 connect(&operations_,&OperationService::operationError,this,[this](const QString& id,QJsonObject operation){operation["id"]=id;latchFailure({"archive_failed",putgd::strings::tray::tray_controller::local_save_failed(),{}},operation);});
 // Copy text (#1428): one notification after the clipboard has the text. It
 // carries counts only, never what was recognized, and has no action buttons.
 connect(&operations_,&OperationService::textFinished,this,[this](const QString& id,const QJsonObject& record,const QString& notification){
  refreshActivity();
  if(record["state"]=="failed") {
   const auto error=record["error"].toObject();const Error failure{error["code"].toString(),error["message"].toString(),error["details"].toObject()};
   latchFailure(failure,{{"id",id},{"action",Settings::textActionName()},{"state","failed"},{"error",error}});
   if(operations_.settingsSnapshot().notifications)notifyMessage("operation_failed",putgd::strings::tray::tray_controller::text_recognition_failed(),failure.message,true);
   return;
  }
  if(!notification.isEmpty()&&operations_.settingsSnapshot().notifications)notifyMessage("text_"+record["copyStatus"].toString(),putgd::strings::tray::tray_controller::copy_text(),notification,false);
 });
 // Copy image (#2178): one notification once the clipboard has the picture. It
 // names the size only and has no action buttons; there is no file to open.
 connect(&operations_,&OperationService::imageCopyFinished,this,[this](const QString& id,const QJsonObject& record){
  refreshActivity();
  const bool notify=operations_.settingsSnapshot().notifications;
  if(record["state"]=="failed") {
   const auto error=record["error"].toObject();const Error failure{error["code"].toString(),error["message"].toString(),error["details"].toObject()};
   latchFailure(failure,{{"id",id},{"action",Settings::imageCopyActionName()},{"state","failed"},{"error",error}});
   if(notify)notifyMessage("operation_failed",putgd::strings::tray::tray_controller::copy_image_failed(),failure.message,true);
   return;
  }
  if(record["state"]!="completed"||!notify)return;
  if(record["copyStatus"]=="copied")notifyMessage("image_copied",putgd::strings::tray::tray_controller::copy_image(),strings::tray::notice::image_copied(record["width"].toInt(),record["height"].toInt()),false);
  else if(record["copyStatus"]=="suppressed")notifyMessage("image_copy_suppressed",putgd::strings::tray::tray_controller::copy_image(),putgd::strings::tray::tray_controller::image_not_copied_clipboard_changed(),false);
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

namespace {
// What went wrong, in plain words, from an operation or item error code (#152): a clause to follow
// "Upload failed: " or sit in brackets, and the same reason as a sentence of its own. First match wins.
struct Reason { QString (*clause)(); QString (*sentence)(); };
std::optional<Reason> knownReason(const QJsonObject& error) {
 const auto code=error["code"].toString();const auto details=error["details"].toObject();
 auto has=[&](std::initializer_list<const char*> parts){for(const auto* part:parts)if(code.contains(QLatin1String(part)))return true;return false;};
 if(code=="diagnostics_no_destination")return Reason{[](){return strings::tray::reason::no_destination();},[](){return strings::tray::reason_sentence::no_destination();}};
 if(code=="diagnostics_destination_failing")return Reason{[](){return strings::tray::reason::destination_failing();},[](){return strings::tray::reason_sentence::destination_failing();}};
 if(code=="diagnostics_destination_unavailable")return Reason{[](){return strings::tray::reason::connection_test_failed();},[](){return strings::tray::reason_sentence::connection_test_failed();}};
 if(has({"permission_denied","access_denied","multipart_permission"}))return Reason{[](){return strings::tray::reason::access_denied();},[](){return strings::tray::reason_sentence::access_denied();}};
 if(has({"authentication_failed","credentials_invalid","credential_invalid"}))return Reason{[](){return strings::tray::reason::credentials_rejected();},[](){return strings::tray::reason_sentence::credentials_rejected();}};
 // Locked is neither lost nor broken (#3057, #3058): name it and what unlocks it.
 if(code=="keychain_unavailable"&&details["locked"].toBool())return Reason{[](){return strings::tray::reason::keyring_locked();},[](){return strings::tray::reason_sentence::keyring_locked();}};
 if(code=="credential_setup_required"&&details["reason"]=="unlock_required")return Reason{[](){return strings::tray::reason::credentials_locked();},[](){return strings::tray::reason_sentence::credentials_locked();}};
 if(has({"setup_required","account_changed"}))return Reason{[](){return strings::tray::reason::setup_again();},[](){return strings::tray::reason_sentence::setup_again();}};
 if(has({"credential_store_unavailable","keychain_unavailable"}))return Reason{[](){return strings::tray::reason::keyring_unreadable();},[](){return strings::tray::reason_sentence::keyring_unreadable();}};
 if(has({"mfa_required"}))return Reason{[](){return strings::tray::reason::mfa_required();},[](){return strings::tray::reason_sentence::mfa_required();}};
 if(has({"bucket_not_found"}))return Reason{[](){return strings::tray::reason::bucket_missing();},[](){return strings::tray::reason_sentence::bucket_missing();}};
 if(has({"region_mismatch"}))return Reason{[](){return strings::tray::reason::region_mismatch();},[](){return strings::tray::reason_sentence::region_mismatch();}};
 if(has({"acl_incompatible"}))return Reason{[](){return strings::tray::reason::acl_incompatible();},[](){return strings::tray::reason_sentence::acl_incompatible();}};
 if(has({"object_too_large"}))return Reason{[](){return strings::tray::reason::too_large();},[](){return strings::tray::reason_sentence::too_large();}};
 if(has({"folder_unavailable"}))return Reason{[](){return strings::tray::reason::folder_unavailable();},[](){return strings::tray::reason_sentence::folder_unavailable();}};
 if(has({"timeout","transport"}))return Reason{[](){return strings::tray::reason::unreachable();},[](){return strings::tray::reason_sentence::unreachable();}};
 return std::nullopt;
}
// The reason as a sentence of its own: a known code's sentence, else the error's own message, already one.
QString failureSentence(const QJsonObject& error) {
 if(const auto known=knownReason(error))return known->sentence();
 return error["message"].toString();
}
// Only mapped codes have a clause. Keep an unrecognised producer's message
// separate so a surrounding sentence never supplies punctuation for it.
struct FailureText {
 QString clause, detail;
 bool isEmpty() const {return clause.isEmpty()&&detail.isEmpty();}
 bool operator==(const FailureText&) const = default;
 QString after(const QString& summary) const {
  return detail.isEmpty()?summary:strings::tray::completion::with_detail(summary,detail);
 }
};
FailureText failureReason(const QJsonObject& error) {
 if(const auto known=knownReason(error))return {known->clause(),{}};
 return {{},error["message"].toString()};
}
}
QString TrayController::diagnosticsActionText(const QJsonObject& operation) {
 // A failed acquisition has no items and never reached a destination. Local-only
 // captures also have items, so use their upload state rather than their count.
 bool uploaded=false;
 for(const auto& value:operation["items"].toArray()){
  const auto status=value.toObject()["uploadStatus"].toString();
  uploaded|=QStringList{"uploading","uploaded","failed","unknown","conflict","skipped"}.contains(status);
 }
 if(uploaded)return putgd::strings::tray::tray_controller::save_diagnostics_upload();
 // #2427: it names what the person did, never "operation" (voice rule 2).
 const auto action=operation["action"].toString();
 if(QStringList{"region","window","desktop","edit","monitor","scroll","scrolledit","regionencrypted","repeat"}.contains(action))return putgd::strings::tray::tray_controller::save_diagnostics_capture();
 if(action=="record")return putgd::strings::tray::tray_controller::save_diagnostics_recording();
 if(action=="text")return putgd::strings::tray::tray_controller::save_diagnostics_text_recognition();
 if(action=="copyimage")return putgd::strings::tray::tray_controller::save_diagnostics_image_copy();
 if(action=="page")return putgd::strings::tray::tray_controller::save_diagnostics_album();
 // Upload clipboard, Upload with put.gd, Upload files… and a diagnostics upload: an upload, even one that stored nothing.
 return putgd::strings::tray::tray_controller::save_diagnostics_upload();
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
 
 if(!problem&&operation["action"]=="page")return operation["copyStatus"]=="copied"?(copiedEncrypted?strings::tray::completion::album_link_copied_encrypted():strings::tray::completion::album_link_copied()):strings::tray::completion::upload_complete();
 // #2428: files left out for their size: "4 of 5 files uploaded".
 if(const auto request=operation["request"].toObject();!problem&&!localOnly&&request.contains("skipped")&&!items.isEmpty()){
  int uploaded=0;for(const auto& value:items)uploaded+=value.toObject()["uploadStatus"]=="uploaded";
  return strings::tray::completion::some_files_uploaded(uploaded,request["selected"].toInt());
 }
 if(!problem)return localOnly?strings::tray::completion::saved_locally_title():copiedEncrypted&&operation["copyStatus"]=="copied"?(copiedLinks>1?strings::tray::completion::encrypted_links_copied():strings::tray::completion::encrypted_link_copied()):strings::tray::completion::upload_complete();
 const auto error=operation["error"].toObject();
 if((localFailed&&localOnly)||error["code"]=="archive_failed")return strings::tray::completion::local_save_failed();
 if(error["code"]=="helper_outdated"&&error["details"].toObject()["loginRequired"].toBool())return strings::tray::completion::gnome_extension_updated();
 return strings::tray::completion::finished_with_errors();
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
 const bool oneAtATime=links>1&&copyInfo["separately"].toBool();
 const bool page=operation["action"]=="page";
 // Every clipboard sentence is a whole catalog sentence picked from the copy's state; a notice says them in order.
 // #2180: a Markdown or HTML copy says so, since the clipboard doesn't hold a bare link.
 const auto format=copyInfo["format"].toString();const bool asText=!localOnly&&(format=="markdown"||format=="html");
 const int as=!asText?0:format=="html"?1:2;
 const auto pick=[as](const QString& clipboard,const QString& html,const QString& markdown){return as==0?clipboard:as==1?html:markdown;};
 // History's Copy link is the bare link, so a Markdown copy that didn't land names the action that gives it back.
 const bool suppressedMarkdown=!localOnly&&format=="markdown";
 QStringList said;
 if(copy=="copied"&&page){
  said<<(copiedEncrypted?pick(strings::tray::copy::album_encrypted(),strings::tray::copy::album_encrypted_html(),strings::tray::copy::album_encrypted_markdown()):pick(strings::tray::copy::album(),strings::tray::copy::album_html(),strings::tray::copy::album_markdown()));
  if(copiedEncrypted&&passphrase)said<<strings::tray::copy::send_passphrase();
 } else if(copy=="copied"&&localOnly)said<<strings::tray::copy::result();
 else if(copy=="copied"){
  if(links>1)said<<(copiedEncrypted?pick(strings::tray::copy::links_encrypted(links),strings::tray::copy::links_encrypted_html(links),strings::tray::copy::links_encrypted_markdown(links)):pick(strings::tray::copy::links(links),strings::tray::copy::links_html(links),strings::tray::copy::links_markdown(links)));
  else said<<(copiedEncrypted?pick(strings::tray::copy::link_encrypted(),strings::tray::copy::link_encrypted_html(),strings::tray::copy::link_encrypted_markdown()):pick(strings::tray::copy::link(),strings::tray::copy::link_html(),strings::tray::copy::link_markdown()));
  // #2289: links copied one at a time each replaced the one before, so a paste gives only the last.
  // Sr Manager 2026-12-08: said as its own sentence after the count, not as "one at a time".
  if(oneAtATime)said<<strings::tray::copy::holds_last();
  if(copiedEncrypted&&passphrase)said<<strings::tray::copy::send_passphrase();
 } else if(copy=="failed")said<<(localOnly?strings::tray::copy::result_failed():wanted>1?strings::tray::copy::links_failed():strings::tray::copy::link_failed());
 else if(copy=="suppressed")said<<(localOnly?strings::tray::copy::result_suppressed():wanted>1?(suppressedMarkdown?strings::tray::copy::links_suppressed_markdown():strings::tray::copy::links_suppressed())
                                                                  :(suppressedMarkdown?strings::tray::copy::link_suppressed_markdown():strings::tray::copy::link_suppressed()));
 // #2289: each_link copied some of several links, then a clipboard change or a failed copy stopped the rest.
 else if(copy=="partial"&&!localOnly&&!page&&links>0&&wanted>links){
  if(copiedEncrypted)said<<(oneAtATime?pick(strings::tray::copy::partial_encrypted_separately(links,wanted),strings::tray::copy::partial_encrypted_html_separately(links,wanted),strings::tray::copy::partial_encrypted_markdown_separately(links,wanted))
                                       :pick(strings::tray::copy::partial_encrypted(links,wanted),strings::tray::copy::partial_encrypted_html(links,wanted),strings::tray::copy::partial_encrypted_markdown(links,wanted)));
  else said<<(oneAtATime?pick(strings::tray::copy::partial_separately(links,wanted),strings::tray::copy::partial_html_separately(links,wanted),strings::tray::copy::partial_markdown_separately(links,wanted))
                        :pick(strings::tray::copy::partial(links,wanted),strings::tray::copy::partial_html(links,wanted),strings::tray::copy::partial_markdown(links,wanted)));
  // History's Copy link is the bare link, so the rest of a Markdown copy names the action that gives it back;
  // History has no HTML copy, so the rest of one is plain links.
  said<<pick(strings::tray::copy::rest(),strings::tray::copy::rest_html(),strings::tray::copy::rest_markdown());
  if(copiedEncrypted&&passphrase)said<<strings::tray::copy::send_passphrase();
 }
 for(const auto& value:items){
  const auto result=value.toObject()["shortening"].toObject();
  if(result["status"]!="failed"&&result["status"]!="unknown")continue;
  if(copy=="copied"&&items.size()==1&&as==0)said=QStringList{strings::tray::shorteners::single()};
  else said<<strings::tray::shorteners::fallback();
  if(result["error"].toObject()["code"]=="shortener_limit")said<<strings::tray::shorteners::limit();
  break;
 }
 return said.join(' ');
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
 notifyMessage("operation_request",notice.title,notice.message,notice.warning,{},saveDiagnostics_?notice.diagnosticsOperation:QString(),{},notice.diagnosticsOperation.isEmpty()?QString():strings::tray::tray_controller::save_diagnostics_upload());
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
  QString id,label,refusal,failedName,unknownName,cancelledWord,operationReason;
  FailureText reason;
  int requested=0,uploaded=0,failed=0,unknown=0,cancelled=0,skipped=0,conflicts=0,localFailed=0,linkProblems=0;
  bool interrupted=false;
  bool real() const {return failed||unknown||localFailed||linkProblems||interrupted||!operationReason.isEmpty();}
 };
 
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
  if(!part.failed&&!part.unknown&&meaningfulError(error)&&!error["code"].toString().startsWith(QLatin1String("copy_"))&&state!="cancelled")part.operationReason=failureSentence(error);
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
  QStringList each;for(int i=0;i<said.size();++i)each.append(i==0?strings::tray::request::first_uploaded_to(said[i].uploaded,said[i].label):strings::tray::request::next_uploaded_to(said[i].uploaded,said[i].label));
  body.append(strings::tray::request::uploaded(andList(each)));
  if(!leftOut.isEmpty())body.append(leftOut["leftOut"].toString());
  notice.title=completionTitle(merged);
 } else {
  // #2428: what the request named, files left out for their size included.
  notice.title=real?strings::tray::completion::finished_with_errors():strings::tray::request::some_uploaded(uploaded,qMax(leftOut.contains("selected")?leftOut["selected"].toInt():requested,uploaded));
  notice.warning=real;if(!real)notice.diagnosticsOperation.clear();
  // What uploaded, each with what went wrong after it (Sol A15, A22: every problem, not only the first).
  QStringList later;
  for(const auto& part:std::as_const(said)){
   if(!part.uploaded){
    // Sol A24: a part that uploaded nothing still says its lost local copies, naming its destination.
    if(part.localFailed)later.append(strings::tray::request::local_failed_for(part.localFailed,part.label));
    continue;
   }
   body.append(strings::tray::request::part_uploaded(part.uploaded,part.label));
   if(part.linkProblems)body.append(strings::tray::request::link_problems(part.linkProblems));
   if(part.localFailed)body.append(strings::tray::request::local_failed(part.localFailed));
   if(!part.operationReason.isEmpty())body.append(part.operationReason);
  }
  // Failures, one sentence when their reason is the same.
  QList<Part> failing;for(const auto& part:std::as_const(said))if(part.failed)failing.append(part);
  bool sameReason=failing.size()>1;for(const auto& part:std::as_const(failing))sameReason&=part.reason==failing.first().reason;
  if(sameReason){
   QStringList each;for(int i=0;i<failing.size();++i)each.append(i==0?strings::tray::request::first_failed_to(failing[i].failed,failing[i].label):strings::tray::request::next_failed_to(failing[i].failed,failing[i].label));
   const auto& reason=failing.first().reason;
   body.append(reason.clause.isEmpty()?reason.after(strings::tray::request::failed(andList(each))):strings::tray::request::failed_because(andList(each),reason.clause));
  } else for(const auto& part:std::as_const(failing)){
   if(part.failed==1&&!part.failedName.isEmpty())body.append(part.reason.clause.isEmpty()?part.reason.after(strings::tray::request::named_failed(part.failedName,part.label)):strings::tray::request::named_failed_because(part.failedName,part.label,part.reason.clause));
   else body.append(part.reason.clause.isEmpty()?part.reason.after(strings::tray::request::files_failed(part.failed,part.label)):strings::tray::request::files_failed_because(part.failed,part.label,part.reason.clause));
  }
  for(const auto& part:std::as_const(said)){
   if(part.unknown)body.append(part.unknown==1&&!part.unknownName.isEmpty()?strings::tray::request::named_unknown(part.unknownName,part.label):strings::tray::request::files_unknown(part.unknown,part.label));
   if(part.interrupted)body.append(strings::tray::request::interrupted(part.label));
   // Cancelled is neither failed nor unknown (Sol A20).
   if(part.cancelled)body.append(strings::tray::request::cancelled(part.cancelled,part.label));
   if(part.conflicts)body.append(strings::tray::request::conflicts(part.conflicts,part.label));
   if(part.skipped)body.append(strings::tray::request::skipped(part.skipped,part.label));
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
 
 const QString originalNote=operation["sensitive"].toObject()["original"].toObject()["status"]=="failed"?strings::tray::completion::original_not_saved():QString();
 if(!QStringList{"failed","partial","interrupted"}.contains(state)) {
  if(localOnly)return copy=="copied"?strings::tray::completion::saved_locally_copied():copy=="failed"?strings::tray::completion::saved_locally_copy_failed():copy=="suppressed"?strings::tray::completion::saved_locally_copy_suppressed():strings::tray::completion::saved_locally();
  // Whole sentences, said in order.
  QStringList parts{page?strings::tray::completion::album_uploaded():items.size()>1?strings::tray::completion::files_uploaded(items.size()):strings::tray::completion::uploaded()};
  // Image-only council 2026-12-08: an upload its own destination sent to the linked one says where and why.
  if(const auto request=operation["request"].toObject();request.contains("routedFrom")){
   const auto to=request["label"].toString(),from=request["routedFrom"].toObject()["label"].toString();const auto because=request["because"].toString();
   // because is the route's own clause, said after the destination it names ("takes only images").
   if(page)parts.first()=strings::tray::completion::routed_album(to,from,because);
   else if(items.size()>1)parts.first()=request["reason"].toString("type")==QLatin1String("type")?strings::tray::completion::routed_files_type(items.size(),to,from):strings::tray::completion::routed_files(items.size(),to,from,because);
   else parts.first()=strings::tray::completion::routed_one(to,from,because);
  }
  // #2428: what was left out for its size takes the place of the count the title already gives.
  if(const auto request=operation["request"].toObject();request.contains("leftOut")){if(request.contains("routedFrom"))parts.append(request["leftOut"].toString());else parts.first()=request["leftOut"].toString();}
  // #1820: what the sensitive text check covered on its own, never after a check that couldn't finish.
  if(const auto sensitive=operation["sensitive"].toObject();sensitive["complete"].toBool(false))if(const auto covered=coveredSentence(sensitive["covered"].toObject());!covered.isEmpty())parts.append(covered);
  if(!originalNote.isEmpty())parts.append(originalNote);
  if(!copied.isEmpty())parts.append(copied);
  // #1871: an SFTP upload without a Link address says where the file went; the clipboard is left as it was.
  if(!hasLink&&items.size()==1){const auto receipt=items.first().toObject()["receipt"].toObject();const auto place=receipt["objectReference"].toObject()["location"].toString();if(receipt["destination"].toObject()["providerId"]=="sftp"&&!place.isEmpty())parts.append(strings::tray::completion::saved_to(place));}
  // #2436: a page whose link wasn't given out (plain http) says why, once.
  for(const auto& value:items)if(const auto error=value.toObject()["error"].toObject();error["code"]==QLatin1String("page_link_insecure")){parts.append(error["message"].toString());break;}
  if(hasLink)parts.append(strings::tray::completion::click_to_open());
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
 // What failed, with its cause when known.
 const auto what=[&]{
  if(localFailed&&!uploaded&&failed==1)return cause.clause.isEmpty()?cause.after(strings::tray::completion::local_failed()):strings::tray::completion::local_failed_because(cause.clause);
  if(state=="interrupted")return cause.clause.isEmpty()?cause.after(strings::tray::completion::upload_interrupted()):strings::tray::completion::upload_interrupted_because(cause.clause);
  return cause.clause.isEmpty()?cause.after(strings::tray::completion::upload_failed()):strings::tray::completion::upload_failed_because(cause.clause);
 };
 // An uploaded file whose link step did not finish is on the storage: say that,
 // and name the History action its link state offers (#1399).
 // A link still wanted (intent create, not confirmed or not yet made) is finished by
 // History's Finish share link, or by Retry upload while other files still need theirs (#1496).
 int unconfirmed=0,unmade=0,finishable=0,inspect=0,create=0;FailureText linkCause;
 for(const auto& value:items){const auto item=value.toObject();if(item["uploadStatus"]!="uploaded"||state=="interrupted")continue;const auto share=item["shareStatus"].toString();const bool wanted=item["shareIntent"]=="create";
  // Only a file still stored as uploaded gets Finish share link, as in History.
  if(share=="unknown"||share=="changed"){++unconfirmed;if(share=="unknown"&&wanted&&OperationItem::shareableRemote(item["remoteStatus"].toString()))++finishable;else ++inspect;}
  else if(share=="failed"||(share=="private"&&wanted)){++unmade;if(share=="failed"){++create;if(linkCause.isEmpty())linkCause=failureReason(item["error"].toObject());}else if(OperationItem::shareableRemote(item["remoteStatus"].toString()))++finishable;else ++inspect;}}
 // problem: a tray.share_problem clause; actions: the History actions that fix it, as an or-list.
 QString problem,actionList;
 if(const int links=unconfirmed+unmade){
  
  // The cause is named for one link that couldn't be made (unconfirmed is then 0).
  const bool because=links==1&&unmade&&!linkCause.clause.isEmpty();
  if(items.size()<=1)problem=unconfirmed?strings::tray::share_problem::the_confirmed():because?strings::tray::share_problem::the_created_because(linkCause.clause):strings::tray::share_problem::the_created();
  else if(links==1)problem=unconfirmed?strings::tray::share_problem::one_confirmed():because?strings::tray::share_problem::one_created_because(linkCause.clause):strings::tray::share_problem::one_created();
  else problem=unconfirmed&&unmade?strings::tray::share_problem::many_created_or_confirmed(links):unconfirmed?strings::tray::share_problem::many_confirmed(links):strings::tray::share_problem::many_created(links);
  
  QStringList actions;if(finishable){bool stored=true;for(const auto& value:items)if(!QStringList{"uploaded","skipped","conflict","local_only"}.contains(value.toObject()["uploadStatus"].toString()))stored=false;// The label History shows: HistoryModel::finishShareLabel counts every link the retry may make.
   int made=0;for(const auto& value:items){const auto item=value.toObject();const auto share=item["shareStatus"].toString();
    if(item["uploadStatus"]=="uploaded"&&item["receipt"].toObject()["directUrl"].toString().isEmpty()&&((item["shareIntent"]=="create"&&QStringList{"unknown","private","failed"}.contains(share))||share=="not_requested"))++made;}
   actions<<(stored?(qMax(made,finishable)>1?strings::tray::history_action::finish_links():strings::tray::history_action::finish_link()):strings::tray::history_action::retry_upload());}if(inspect)actions<<strings::tray::history_action::inspect_link();if(create)actions<<strings::tray::history_action::create_link();
  actionList=orList(actions);
 }
 // Whole sentences, said in order.
 QStringList text;
 if(!problem.isEmpty()&&uploaded==items.size())text<<(items.size()>1?strings::tray::completion::files_uploaded_link_problem(uploaded,problem,actionList):strings::tray::completion::uploaded_link_problem(problem,actionList));
 else if(items.size()>1){
  const int total=int(items.size());
  text<<(cause.clause.isEmpty()?cause.after(strings::tray::completion::some_failed(uploaded,total,total-uploaded)):strings::tray::completion::some_failed_because(uploaded,total,total-uploaded,cause.clause));
  if(!problem.isEmpty())text<<strings::tray::completion::link_problem(problem,actionList);
 }
 else text<<what();
 if(unconfirmed+unmade==1&&!linkCause.detail.isEmpty())text<<linkCause.detail;
 if(savedLocally)text<<strings::tray::completion::local_copies_saved(savedLocally);
 if(!originalNote.isEmpty())text<<originalNote;
 // #2428: what was left out for its size, after what went wrong with the rest.
 if(const auto request=operation["request"].toObject();request.contains("leftOut"))text<<request["leftOut"].toString();
 if(!copied.isEmpty())text<<copied;
 // #2436: an uploaded page whose link wasn't given out says why here too, in a batch that partly failed.
 for(const auto& value:items)if(const auto item=value.toObject();item["uploadStatus"]=="uploaded"&&item["error"].toObject()["code"]==QLatin1String("page_link_insecure")){text<<item["error"].toObject()["message"].toString();break;}
 if(hasLink)text<<strings::tray::completion::click_to_open();
 return text.join(' ');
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
 static const QHash<QString,QString> glyphs{{"region","region"},{"other-captures","desktop"},{"trayRegionEncrypted","lock"},{"repeat","refresh"},{"edit","edit"},{"edit-sources","edit"},{"window","window"},{"monitor","monitor"},{"desktop","desktop"},{"scroll","scroll"},{"scrolledit","scroll"},{"copy-sources","copy"},{"text","copy-text"},{"copyimage","copy-image"},{"record","record"},{"trayShowRecording","record"},{"clipboard","clipboard"},{"files-and-albums","upload"},{"preferences","preferences"},{"history","history"},{"update","download"},{"trayShortenClipboard","open-external"},{"trayUploadFiles","upload"},{"trayUploadEncryptedFiles","lock"},{"trayAlbum","page-stack"},{"trayAlbumImages","images"},{"trayAlbumHost","preferences"}};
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
 const auto attention=attention_==Attention::FailedUploads?strings::tray::menu::failed_uploads_count(failedItems_.size()):attentionLabel();
 int files=0,uploads=0;bool uploading=false;for(const auto& value:operations_.activeObservations()){
  const auto op=value.toObject();if(op["destination"].toObject()["providerId"].toString().isEmpty()||(op["action"]=="record"&&!recordingHandedOver(op)))continue;uploading=true;++uploads;
  for(const auto& v:op["items"].toArray()){const auto item=v.toObject();if(item["uploadStatus"]=="uploading"||item["uploadStatus"]=="pending")++files;}
 }
 traymenu::State state;
 for(const auto& value:operations_.activeObservations())if(const auto phase=commandtext::recordingPhase(value.toObject());!phase.isEmpty()){const auto op=value.toObject();state.recording=phase;state.recordingPhase=op["phase"].toString(op["state"].toString());}
 state.upload=!uploading?QString{}:files?strings::tray::menu::uploading_files(files):strings::tray::menu::preparing_upload();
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
   // These rows start with the phrase: its line-start form ("Images").
   const auto phrase=FileUploads::typePhrase(types,true);
   const auto link=FileUploads::otherUploads(settings,operations_.providers(),id);
   
   const auto row=output.mixed?(link.isEmpty()?strings::tray::menu::types_only_named(name(id),phrase):strings::tray::menu::other_uploads_named(name(id),name(link)))
                              :(link.isEmpty()?strings::tray::menu::types_only(phrase):strings::tray::menu::other_uploads(name(link)));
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
 auto text=activityStatus(shown,attentionStatus(),activity,completeUploaded_);
 const auto color=activityColor(shown,Theme::trayTints(panel_.light()));
 // Uploading fills with the real progress while bytes move. Once they are confirmed (a share
 // link being made, or the walk to Complete) it is full; in a gap between transfers it keeps its level.
 const int percent=shown==Activity::Failed?-2:shown!=Activity::Uploading?-1:transferring?qBound(minimumUploadFill,uploadPercent(observations),ceiling):
                   confirmed||completeShown_?100:qBound(minimumUploadFill,iconPercent_,ceiling);
 const bool done=shown==Activity::Complete;
 const auto glyph=calendar_.glyph();const bool seasonal=glyph!=IconArt::TrayGlyph::Mark;
 // Only an idle tray makes the greeting its title. Preparation, recording,
 // review and local saving keep their ordinary title above the activity rows.
 const bool greetingTitle=shown==Activity::Idle&&seasonal&&text.isEmpty();
 const auto& identity=greetingTitle?seasonalTooltip:idleTooltip;
 const auto tooltipTitle=activityTitle(shown,identity,completeUploaded_);
 // Status keeps the title; the greeting stays on as the last line, so the season doesn't hide it.
 if(seasonal&&!greetingTitle)text=text.isEmpty()||text==tooltipTitle?seasonalTooltip:text+"\n"+seasonalTooltip;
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
QString TrayController::attentionStatus()const{
 
 switch(attention_){
  case Attention::Action:return strings::tray::attention::action();
  case Attention::FailedUploads:return strings::tray::attention::failed_uploads();
  case Attention::LocalSave:return strings::tray::attention::local_save();
  case Attention::Destination:return strings::tray::attention::destination();
  case Attention::Capture:return strings::tray::attention::capture();
 }
 return {};
}
QString TrayController::attentionLabel()const{
 switch(attention_){
  case Attention::Action:return putgd::strings::tray::tray_controller::action_failed();
  case Attention::FailedUploads:return strings::tray::menu::failed_uploads();
  case Attention::LocalSave:return putgd::strings::tray::tray_controller::local_save_failed();
  case Attention::Destination:return putgd::strings::tray::tray_controller::destination_error();
  case Attention::Capture:return putgd::strings::tray::tray_controller::capture_failed();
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
 else if(localFailed||setup){attention_=localFailed?Attention::LocalSave:Attention::Destination;const QJsonObject recovery{{"action",operation["action"].toString("region")},{"code",localFailed?"archive_failed":cause.code},{"message",localFailed&&cause.message.isEmpty()?putgd::strings::tray::tray_controller::local_copy_failed():cause.message}};attentionView_="actionRecovery:"+QString::fromUtf8(QJsonDocument(recovery).toJson(QJsonDocument::Compact));}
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
  const auto previousToken=std::exchange(guard->activationToken_,token);
  const auto previousUser=std::exchange(guard->userInitiated_,true);
  const auto restore=qScopeGuard([guard,previousToken,previousUser]{if(guard){guard->activationToken_=previousToken;guard->userInitiated_=previousUser;}});
  guard->runCommand(action);
 };
 if(!traysettle::readsScreen(action))run();
 else {
  if(operations_.settingsSnapshot().captureDelaySeconds<=0)beginOwnBannerDismissal(action);
  // #3331: where the picture can wait for the menu on its own, the selector opens at once.
  if(operations_.holdMenuCapture(action)){
   menuSettle_.afterMenu(action,[guard=QPointer<TrayController>(this)]{if(guard)guard->operations_.releaseMenuCapture();});run();
  }
  else menuSettle_.afterMenu(action,run);
 }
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
 else if (action == "icon") {if(!operations_.raiseSensitivePrompt(effectiveActivationToken({},true)))showHistory();}
 // Lands on Settings → General → Updates with its action focused, not the first settings page.
 else if (action == "update") showView("updates");
 else if (action == "quit") { const auto quit = quit_; quit(); }
}
void TrayController::setPageDraft(const QJsonObject& snapshot) {
 if(snapshot==pageDraft_)return;
 pageDraft_=snapshot;refreshMenu();
}
QString TrayController::effectiveActivationToken(const QString& token, bool forView) const {
 const QString& given = token.isEmpty() ? activationToken_ : token;
 if (!given.isEmpty()) return given;
 if (!userInitiated_ || !makeActivationToken_) return {};
 return (!forView || makeActivationTokenForViews_) ? makeActivationToken_() : QString{};
}
void TrayController::showView(const QString& view) {
 const auto open = openView_;
 open(view, effectiveActivationToken({}, true));
}
void TrayController::invokeShortcut(const QString& action, const QString& activationToken) {
 // This tray's own open menu holds the keyboard and mouse a selection needs,
 // so close it first. A desktop or window capture keeps it in the picture (#341).
 if (menu_ && menu_->isVisible() && !QStringList{"desktop", "window", "monitor", "repeat"}.contains(action)) menu_->hide();
 const auto previousToken = std::exchange(activationToken_, activationToken);
 const auto previousUser = std::exchange(userInitiated_, true);
 const auto restoreToken = qScopeGuard([this, previousToken, previousUser] { activationToken_ = previousToken; userInitiated_ = previousUser; });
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
 // And the recording's review window (#3156).
 if (action == "edit" || action == Settings::recordingActionName())
  if (const auto token = effectiveActivationToken(); !token.isEmpty()) effective["activationToken"] = token;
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
 if(capture){
  if(effective.value("delaySeconds").toInt()<=0&&(action!="edit"||!QStringList{"clipboard","file"}.contains(effective.value("source").toString("region"))))
   beginOwnBannerDismissal(action);
  ++startPending_;startTimer_.start();failureShown_=false;completeShown_=false;failureTimer_.stop();completeTimer_.stop();QTimer::singleShot(0,this,&TrayController::refreshActivity);
 }
 operations_.invoke(action, [guard = QPointer<TrayController>(this), fromShortcut,action,capture](Error error, QJsonObject result) {
  // Accepted work is an observation by now; a refusal ends the press.
  if (guard && capture) {guard->startPending_=qMax(0,guard->startPending_-1);if(!guard->startPending_)guard->startTimer_.stop();guard->refreshActivity();}
  if (guard && !error && action == Settings::shortenActionName() && guard->operations_.settingsSnapshot().notifications)
   guard->notifyMessage("short_link", Settings::actionLabel(action), result["copied"].toBool() ? strings::tray::tray_controller::short_link_copied() : result["message"].toString(), !result["copied"].toBool());
  if (guard && !error && guard->errorLog_) guard->errorLog_->resolve("action.invoke:"+action,putgd::strings::tray::tray_controller::it_worked_when_tried_again());
  if (guard && error) {
   if(action==Settings::shortenActionName()){
    // No upload to inspect. Routine input refusals need a hint, not an attention badge.
    const bool failure=ErrorLog::userFacing(error);
    if(failure)guard->logError("copy",error,"action.invoke:"+action,action);
    if(guard->operations_.settingsSnapshot().notifications)
     guard->notifyMessage("short_link",Settings::actionLabel(action),error.message,failure);
    return;
   }
   qWarning("Action rejected: %s", qPrintable(error.code));
   if (error.code != "busy_selecting") guard->logError(ErrorLog::kindForAction(action),error,"action.invoke:"+action,action);
   // A second Copy text press while one runs: say so and change nothing else.
   if (error.code == "text_busy") { if (guard->operations_.settingsSnapshot().notifications) guard->notifyMessage("text_busy", putgd::strings::tray::tray_controller::copy_text(), error.message, false); return; }
   if (error.code == "copy_image_busy") { if (guard->operations_.settingsSnapshot().notifications) guard->notifyMessage("copy_image_busy", putgd::strings::tray::tray_controller::copy_image(), error.message, false); return; }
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
   if (guard){guard->notifyFailure(error,true);guard->latchFailure(error,{{"action",action}});}
  }
 }, effective);
}
void TrayController::openLink(const QUrl& link,const QString& target,std::function<void(const QJsonObject&)> done,const QString& activationToken) {
 host::openLink(link,[target,done=std::move(done)](const QJsonObject& result){logOpened(target,result);if(done)done(result);},activationToken);
}
#ifdef Q_OS_LINUX
void TrayController::openNotificationLink(const QUrl& link,const QString& activationToken) {
 if(!link.isValid()||(link.scheme()!="https"&&link.scheme()!="http"))return;
 openLink(link,"notification-link",{},activationToken);
}
#endif
QList<uint> TrayController::openNotificationIds() const {
#ifdef Q_OS_LINUX
 if(native_)return native_->openNotificationIds();
 return trayOpen_;
#else
 return {};
#endif
}
void TrayController::beginOwnBannerDismissal(const QString& source) {
#ifdef Q_OS_LINUX
 static const QStringList screenSources{"region","region-encrypted","repeat","monitor","desktop","edit","text","copyimage"};
 if(!screenSources.contains(source)||!operations_.hasBannerGate()||operations_.sourceHidesOwnBanners()||!native_)return;
 const int windowMs=qMax(NativeTray::recentBannerWindowMs,NativeTray::notificationTimeoutMs(native_->notificationServer(),false)+1000);
 const quint64 generation=bannerDismissGeneration_+1;
 const int closed=native_->closeRecentBanners([guard=QPointer<TrayController>(this),generation,source]() mutable {
  if(!guard||guard->bannerDismissGeneration_!=generation)return;
  guard->bannerClosing_=false;
  guard->bannerClosedAt_.start();
  guard->bannerFade_=closingfade::notificationFade(closingfade::readInputs(),guard->native_?guard->native_->notificationServer():QString{});
  const int rest=closingfade::remainingMs(guard->bannerFade_,guard->bannerClosedAt_.elapsed());
  logging::info(logUi(),"Notification banner fade started before capture",{{"source",source},{"fadeMs",guard->bannerFade_.ms},{"remainingMs",rest},{"fadeSource",guard->bannerFade_.source}});
  auto waiters=std::exchange(guard->bannerWaiters_,{});
  for(auto& ready:waiters){
   if(!ready)continue;
   if(rest<=0)ready();
   else QTimer::singleShot(rest,Qt::PreciseTimer,guard,std::move(ready));
  }
 },windowMs);
 if(closed>0){
  bannerDismissGeneration_=generation;
  bannerClosing_=true;
  bannerClosedAt_.invalidate();
  bannerFade_={};
  logging::info(logUi(),"Recent notifications closed before capture",{{"count",closed},{"source",source}});
 }
#else
 Q_UNUSED(source);
#endif
}
bool TrayController::dismissOwnBannersForCapture(const QString& source, std::function<void()> ready) {
#ifdef Q_OS_LINUX
 if(source=="clipboard"||source=="file"||source=="window")return false;
 if(operations_.sourceHidesOwnBanners()||!native_)return false;
 beginOwnBannerDismissal(source);
 if(bannerClosing_){
  if(ready)bannerWaiters_.append(std::move(ready));
  return true;
 }
 if(bannerClosedAt_.isValid()){
  const int rest=closingfade::remainingMs(bannerFade_,bannerClosedAt_.elapsed());
  if(rest>0){
   QTimer::singleShot(rest,Qt::PreciseTimer,this,std::move(ready));
   return true;
  }
 }
 return false;
#else
 Q_UNUSED(source);Q_UNUSED(ready);
 return false;
#endif
}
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
  if(!diagnosticsOperation.isEmpty())actions.append({"save-diagnostics",diagnosticsLabel.isEmpty()?putgd::strings::tray::tray_controller::save_diagnostics():diagnosticsLabel,diagnosticsOperation});
  if(!revealPath.isEmpty())actions.append({"show-in-folder",putgd::strings::tray::tray_controller::show_in_folder(),revealPath});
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
    operations_.scroll().failPreparation({"notification_close_failed",putgd::strings::tray::tray_controller::notification_close_failed(),{}});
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
 askCapabilities(title,message,warning,actions);
}
void TrayController::askCapabilities(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions) {
 auto bus=QDBusConnection::sessionBus();
 if(actions.isEmpty()||!bus.isConnected()){sendTrayMessage(title,message,warning,actions);return;}
 // A server with no buttons, like UKUI's, would keep the notice up with nothing to press.
 auto* asked=new QDBusPendingCallWatcher(bus.asyncCall(QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","GetCapabilities")),this);
 connect(asked,&QDBusPendingCallWatcher::finished,this,[this,title,message,warning,actions](QDBusPendingCallWatcher* p) {
  p->deleteLater();
  const QDBusPendingReply<QStringList> capabilities=*p;
  sendTrayMessage(title,message,warning,capabilities.isValid()&&!capabilities.value().contains("actions")?QList<NotificationAction>{}:actions);
 });
}
void TrayController::sendTrayMessage(const QString& title, const QString& message, bool warning, const QList<NotificationAction>& actions) {
 if(holdNotices_){if(heldTrayMessages_.size()<32)heldTrayMessages_.append({title,message,warning,actions});return;}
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
   tray->showMessage(title,message+' '+strings::tray::notice::click_to_show(),icon,balloonMs);
   QTimer::singleShot(balloonMs,this,[clicked]{disconnect(clicked);});
   return;
  }
  // No notification server, as on a plain LXDE: Qt's balloon has no buttons, so a click on it restarts.
  // Qt reports a click on the tray icon as a click on the balloon too; that one only dismisses it.
  const auto clicked=trayRestartClick_=connect(tray,&QSystemTrayIcon::messageClicked,this,[tray,name=actions.first().value]{if(tray&&!tray->geometry().contains(QCursor::pos()))restartFileManager(name);},Qt::SingleShotConnection);
  tray->showMessage(title,message+' '+strings::tray::notice::click_to_restart(),icon,balloonMs);
  QTimer::singleShot(balloonMs,this,[clicked]{disconnect(clicked);});
 };
 auto bus=QDBusConnection::sessionBus();
 if(!bus.isConnected()){fallback();return;}
 if(trayMessagesInFlight_>=8)return;
 auto call=QDBusMessage::createMethodCall("org.freedesktop.Notifications","/org/freedesktop/Notifications","org.freedesktop.Notifications","Notify");
 QStringList names;QHash<QString,QString> values;auto hints=putgd::notifications::noticeHints(warning);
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
 if(key=="default"){
  const auto chosen=value.section('\n',0,0),argument=value.section('\n',1);
  if(chosen==chooseOtherUploadsKey)chooseOtherUploads(argument);
  else if(chosen=="show-sensitive")operations_.raiseSensitivePrompt(argument,{});
  return;
 }
 if(key.startsWith("restart-file-manager-"))restartFileManager(value);
 else if(key=="show-sensitive")operations_.raiseSensitivePrompt(value,{});
 else if(key==chooseOtherUploadsKey)chooseOtherUploads(value);
}
#endif
void TrayController::setUpdateStatus(const QJsonObject& status) {
 const auto result=status["result"].toObject();
 // Stable only; a repository install keeps the item although put.gd does not notify.
 const auto label=status["channel"]=="stable"&&result["updateAvailable"].toBool()?strings::tray::menu::update_version(result["latest"].toString()):QString();
 if(label==updateLabel_)return;
 updateLabel_=label;
 refreshMenu();
}
void TrayController::notifyUpdate(const QJsonObject& result) {
 if(!available())return;
 notifyMessage("update_available",strings::tray::update::title(),strings::tray::update::body(result["latest"].toString()),false,QUrl(result["notesUrl"].toString()));
}
void TrayController::notifyDesktopSetup(const QString& code, const QString& message) {
 if(code != "gnome_login_required" && code != "gnome_extension_updated")logError("desktop_setup",{code,message,{}},"desktop:"+code);
 notifyMessage(code, strings::tray::notice::desktop_setup(), message, code != "gnome_login_required" && code != "gnome_extension_updated");
}
void TrayController::notifyNoTrayRunning() {
 notifyMessage("no_tray_running", strings::tray::notice::no_tray_running_title(), strings::tray::notice::no_tray_running_body(), false);
}
bool TrayController::notifyHandoverDeferred(const QString& title, const QString& message) {
#ifdef Q_OS_LINUX
 const bool deliverable=bool(native_)||bool(tray_);
#else
 const bool deliverable=bool(tray_);
#endif
 if(!deliverable)return false;
 notifyMessage("appimage_handover_deferred",title,message,false);
 return true;
}
void TrayController::logError(const QString& kind,const Error& error,const QString& subject,const QString& action) {
 if(!errorLog_||!ErrorLog::userFacing(error))return;
 ErrorLog::Entry context;context.subject=subject;context.action=action;
 errorLog_->record(kind,error,context);
}
void TrayController::notifyFailure(const Error& error,bool logged) {
 if(isRuleRefusal(error)){notifyRefusal(error);return;}
 if(!logged)logError("other",error,"notice:"+error.code);
 if(error)latchFailure(error);
 const auto title=error.code=="helper_outdated"&&error.details["loginRequired"].toBool()
  ?strings::tray::completion::gnome_extension_updated():strings::tray::tray_controller::action_failed();
 if (error) notifyMessage(error.code,title, error.message, true);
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
  if(error)guard->notifyMessage("diagnostics_not_saved",strings::tray::diagnostics::not_saved(),error.message,true);
  else guard->notifyDiagnosticsSaved(result);
 });
}
void TrayController::notifyDiagnosticsSaved(const QJsonObject& result) {
 const QFileInfo file(result["path"].toString());if(file.fileName().isEmpty())return;
 // With diagnostics.bundle upload (#123, #158) it also says where the package went.
 
 auto uploaded=strings::tray::diagnostics::nothing_uploaded();
 const auto uploadError=result["uploadError"].toObject();const auto label=result["upload"].toObject()["label"].toString();
 if(result.contains("link"))uploaded=result["linkCopied"].toBool()?strings::tray::diagnostics::uploaded_link_copied(label):strings::tray::diagnostics::uploaded(label);
 else if(uploadError["code"]=="diagnostics_link_unavailable")uploaded=strings::tray::diagnostics::uploaded_no_link(label);
 else if(!uploadError.isEmpty()){const auto reason=failureReason(uploadError);uploaded=reason.clause.isEmpty()?reason.after(strings::tray::diagnostics::not_uploaded()):strings::tray::diagnostics::not_uploaded_because(reason.clause);}
 const auto where=strings::tray::diagnostics::saved_in(file.fileName(),ByteSize::summary(result["bytes"].toInteger()),QDir::toNativeSeparators(file.absolutePath()));
 notifyMessage("diagnostics_saved",strings::tray::diagnostics::saved(),where+' '+uploaded,false,{},{},file.absoluteFilePath());
}
namespace {
QString fileManagerName(const QString& name){
 static const QHash<QString,QString> names{{"pcmanfm","PCManFM"},{"pcmanfm-qt","PCManFM-Qt"}};
 return names.value(name,name);
}
}
void TrayController::notifyFileManagerMenu(const QStringList& restartable) {
 if(holdNotices_){heldFileManagerNotices_.append(restartable);return;}
 
 auto message=strings::tray::notice::file_manager_added();
 if(!restartable.isEmpty()){
  // Short, what matters first: some servers cut a body at about 80 characters.
  // "If it's missing": a file manager that hasn't shown a menu yet needs no restart.
  message=strings::tray::notice::file_manager_restart(fileManagerName(restartable.first()));
 }
 logging::info(logUi(),"Notification shown",{{"notificationId",qint64(++notifications_)},{"summary","file_manager_menu"},{"title",strings::tray::notice::file_manager_menu()},{"notificationText",message},{"warning",false}});
#ifdef Q_OS_LINUX
 // One button per file manager; each key is unique, its value names the file manager.
 QList<NotificationAction> actions;for(const auto& name:restartable)actions.append({"restart-file-manager-"+name,strings::tray::notice::restart_file_manager(fileManagerName(name)),name});
 if(native_){native_->notify(strings::tray::notice::file_manager_menu(),message,false,{},actions);return;}
 if(tray_)showTrayMessage(strings::tray::notice::file_manager_menu(),message,false,actions);
#else
 if(tray_)tray_->showMessage(strings::tray::notice::file_manager_menu(),message,QSystemTrayIcon::Information);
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
 const auto message=strings::tray::notice::review_message();const auto title=strings::tray::phase::review();
 logging::info(logUi(),"Notification shown",{{"notificationId",qint64(++notifications_)},{"summary","sensitive_text_found"},{"title",title},{"notificationText",message},{"warning",false},{"operationId",id}});
#ifdef Q_OS_LINUX
 const QList<NotificationAction> actions{{"show-sensitive",strings::tray::notice::show(),id,true}};
 if(native_){native_->notify(title,message,false,{},actions);return;}
 if(tray_)showTrayMessage(title,message,false,actions);
#else
 if(tray_)tray_->showMessage(title,message,QSystemTrayIcon::Information);
#endif
}
void TrayController::closeRecordingReviewNotice() {
#ifdef Q_OS_LINUX
 if(std::exchange(recordingReviewNotice_,false)&&native_)native_->closeNotificationsWith(showRecordingKey);
#endif
}
void TrayController::announceRecordingReview(const QString& id,bool behind) {
 closeRecordingReviewNotice();
 if(!behind||holdNotices_||!operations_.settingsSnapshot().notifications)return;
#ifdef Q_OS_LINUX
 // The Qt tray (X11, where the window comes forward, and desktops without an adapter) has no permission to hand on.
 if(!native_)return;
 recordingReviewNotice_=true;
 const auto message=strings::tray::notice::recording_waiting();const auto title=strings::tray::notice::recording();
 logging::info(logUi(),"Notification shown",{{"notificationId",qint64(++notifications_)},{"summary","recording_waiting"},{"title",title},{"notificationText",message},{"warning",false},{"operationId",id}});
 native_->notify(title,message,false,{},{{showRecordingKey,strings::tray::notice::show(),id,true}});
#endif
}
void TrayController::showWaitingRecording(const QString& id,const QString& activationToken) {
 // Never a new recording: the one this notice was about may be gone by now.
 if(!operations_.recording().reviewing()||operations_.recording().activeId()!=id)return;
 const auto previous=std::exchange(activationToken_,activationToken);
 const auto previousUser=std::exchange(userInitiated_,true);
 const auto restore=qScopeGuard([this,previous,previousUser]{activationToken_=previous;userInitiated_=previousUser;});
 invokeAction(Settings::recordingActionName());
}
void TrayController::notifyFileManagerProblem(const QString& message) {logError("other",{"file_manager_menu_problem",message,{}},"file_manager_menu");notifyMessage("file_manager_menu_problem",strings::tray::notice::file_manager_menu(),message,true);}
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
 notifyMessage("show_in_folder_refused",strings::tray::diagnostics::show_failed(),error.message,true);
}
Error TrayController::revealPackage(const QString& path,bool savedHere) {
 static const QRegularExpression name("^putgd-diagnostics-[0-9]{8}-[0-9]{6}Z(-[0-9]+)?\\.zip$");
 const QFileInfo file(path);
 if(!QDir::isAbsolutePath(path)||(!savedHere&&!name.match(file.fileName()).hasMatch()))return {"invalid_request",strings::tray::diagnostics::reveal_invalid(),{}};
 if(!file.isFile()||file.isSymLink())return {"diagnostics_package_missing",strings::tray::diagnostics::package_missing(),{{"path",path}}};
#ifdef Q_OS_LINUX
 // The file manager selects the package; without one, the portal or gio opens its folder.
 host::showInFolder(file.absoluteFilePath(),[](const QJsonObject& result){logOpened("diagnostics-folder",result);});
 return {};
#else
 return {"diagnostics_reveal_unsupported",strings::tray::diagnostics::reveal_unsupported(),{}};
#endif
}
}
