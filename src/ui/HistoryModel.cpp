#include "HistoryModel.h"
#include "HistoryDrag.h"
#include "core/ByteSize.h"
#include "core/Operation.h"
#include "PreviewReader.h"
#include "Ui.h"
#include "putgd/strings/history.h"
#include <QDateTime>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonDocument>
#include <QLocale>
#include <QPointer>
#include <algorithm>
#include <utility>
#include <tuple>
namespace putgd {
namespace {


QDateTime created(const QJsonObject& r){auto d=QDateTime::fromString(r["created"].toString(),Qt::ISODateWithMs);if(!d.isValid())d=QDateTime::fromString(r["created"].toString(),Qt::ISODate);return d.toLocalTime();}
// A day section's heading, in sentence case: the year only when it is not this one.
QString day(const QDateTime& created){const auto date=created.date();const auto today=QDate::currentDate();if(date==today)return strings::history::model::today();if(date==today.addDays(-1))return strings::history::model::yesterday();return date.isValid()?QLocale().toString(date,date.year()==today.year()?QStringLiteral("dddd, MMMM d"):QStringLiteral("dddd, MMMM d, yyyy")):strings::history::model::earlier();}
// The page keeps "failed" as its Failed uploads state; the store lists that view as failed and unknown-outcome uploads, as the tray counts them.
QString storeUploadStatus(const QString& status){return status=="failed"?QStringLiteral("failed+unknown"):status;}
QString itemCount(qint64 count){return strings::history::model::items(count);}
struct AggregateProgress {
 qint64 sent=0,total=0;bool known=false;
 int percent()const{return total>0?qBound(0,int(100.0*sent/total),100):-1;}
};
AggregateProgress aggregateProgress(const QJsonObject& operation){
 AggregateProgress result;
 for(const auto& value:operation["items"].toArray()){
  const auto progress=UploadProgress::fromJson(value.toObject()["uploadProgress"].toObject());
  if(progress&&progress->bytesTransferred){result.sent+=*progress->bytesTransferred;result.known=true;}
  if(progress&&progress->bytesTotal)result.total+=*progress->bytesTotal;
 }
 return result;
}
bool localSaveFailed(const QJsonObject& r){
 if(r["local"].toObject()["status"]=="failed")return true;
 for(const auto& value:r["records"].toArray())if(value.toObject()["local"].toObject()["status"]=="failed")return true;
 return false;
}
bool active(const QJsonObject& r){return Operation::activeState(r["operation"].toObject()["state"].toString());}
// #2287: each stored file has its own row. A file of a batch (`item`, its own operation item) shows its operation as
// that one file lived it: while its work goes on, its own phase once the batch is uploading; once it settled, its own
// outcome, whatever its siblings did. Retry, Finish share link and Cancel still act on the real operation (`active`).
// A file is still being worked on while its upload status is unsettled, while it is being reconciled or getting its
// link, or, failed or unknown, while a Retry takes it through preflight, a slot and its transfer again (it keeps that
// status until it settles anew). An item's phase alone can be stale: a skipped file left in preflight, an uploaded one
// left at "shared" are settled. A first-run failure left in preflight reads as running until its batch ends.
// #2296: whether a file's phase is work going on now. OperationService sets "queued" right before a file waits for an
// upload slot, whatever its status (pending, unknown or cancelled files are sent again), and "sharing" while it makes
// its link; both are live. "reconciling" is left behind when the outcome settles, so it is live only while the status
// is unsettled or unknown (a Retry reconciling an unknown upload). Any other working phase is live only while unsettled.
bool liveWork(const QString& status,const QString& phase){
 static const QStringList settled{"uploaded","skipped","conflict","local_only","failed","unknown","cancelled"};
 static const QStringList working{"stored","preflight","preparing","uploading","finalizing","saving_local","encrypting"};
 if(phase=="queued"||phase=="sharing")return true;
 if(phase=="reconciling")return !settled.contains(status)||status=="unknown";
 return !settled.contains(status)&&working.contains(phase);
}
QJsonObject shownOperation(const QJsonObject& r){
 auto op=r.value("operation").toObject();const auto item=r.value("item").toObject();if(item.isEmpty())return op;
 op["items"]=QJsonArray{item};
 const auto status=item.value("uploadStatus").toString(),phase=item.value("phase").toString(status);
 static const QStringList settled{"uploaded","skipped","conflict","local_only","failed","unknown","cancelled"};
 const bool batchRunning=Operation::activeState(op.value("state").toString());
 static const QStringList retrying{"stored","queued","preflight","preparing","uploading","finalizing"};
 // A Retry queued to start (or waiting for its destination) moves only the operation's phase to "queued", every file
 // still at its settled phase: its failed and unknown files wait with it. A file's own wait for an upload slot marks
 // that file "queued" (OperationService skips failed files there), so a failed file then stays settled.
 bool retryQueued=(status=="failed"||status=="unknown")&&op.value("phase").toString()=="queued";
 // #2296: only a sibling's live work counts, never a phase a settled sibling kept (a skipped file left in preflight).
 if(retryQueued)for(const auto& value:r.value("operation").toObject().value("items").toArray()){
  const auto sibling=value.toObject();if(liveWork(sibling.value("uploadStatus").toString(),sibling.value("phase").toString()))retryQueued=false;
 }
 if(batchRunning&&(!settled.contains(status)||liveWork(status,phase)||retryQueued||((status=="failed"||status=="unknown")&&retrying.contains(phase)))){
  // Before the batch uploads (copying, checking, a prompt) the batch's phase is every file's.
  static const QStringList uploadStage{"queued","preflight","preparing","uploading","finalizing","reconciling","sharing","saving_local","encrypting"};
  static const QHash<QString,QString> shown{{"stored","queued"},{"queued","queued"},{"preflight","preflight"},{"preparing","uploading"},{"uploading","uploading"},{"finalizing","uploading"},{"reconciling","uploading"},{"encrypting","uploading"},{"sharing","sharing"},{"saving_local","saving_local"}};
  if(uploadStage.contains(op.value("phase").toString())&&shown.contains(phase))op["phase"]=shown.value(phase);
  return op;
 }
 if(!batchRunning&&!settled.contains(status))return op;
 // An uploaded file whose link didn't settle as wanted is partial, as OperationService judges a single upload's
 // (failed, unknown or changed link, or a link still to create): Save diagnostics and Finish share link stay.
 const auto share=item.value("shareStatus").toString();
 const bool linkFailed=status=="uploaded"&&(share=="failed"||share=="unknown"||share=="changed"||item.value("shareIntent").toString()=="create")&&!batchRunning&&QStringList{"failed","partial"}.contains(op.value("state").toString());
 op["state"]=linkFailed?QStringLiteral("partial"):status=="cancelled"?QStringLiteral("cancelled"):status=="failed"||status=="unknown"?QStringLiteral("failed"):QStringLiteral("completed");
 op["cancelled"]=status=="cancelled";op["phase"]=status;
 if(item.value("error").isObject()&&!item.value("error").toObject().isEmpty())op["error"]=item.value("error");else if(!linkFailed)op.remove("error");
 return op;
}
bool rowActive(const QJsonObject& r){return Operation::activeState(shownOperation(r).value("state").toString());}
// The row's operation has finished but still holds its slot: Retry and Finish share link wait until it clears (#1578).
// The resident marks the History rows themselves, so a row older than the recent list is covered too.
// The name of a row for work that stored no file ("Region capture", "File manager upload"), from its action as
// friendlyAction reads it.
QString operationName(const QString& action){
 if(action=="page")return strings::history::model::name_album();if(action=="region")return strings::history::model::name_region();if(action=="window")return strings::history::model::name_window();
 if(action=="desktop")return strings::history::model::name_desktop();if(action=="monitor")return strings::history::model::name_monitor();if(action=="clipboard")return strings::history::model::name_clipboard();
 if(action=="files")return strings::history::model::name_files();if(action=="edit")return strings::history::model::name_edit();if(action=="scroll")return strings::history::model::name_scroll();
 if(action=="record")return strings::history::model::name_record();if(action=="images"||action=="image")return strings::history::model::name_image();if(action=="text")return strings::history::model::name_text();
 if(action=="videos"||action=="video")return strings::history::model::name_video();return strings::history::model::name_file();
}
// The display name of an activity-only row (one with no stored file yet, or refused before storing one).
QString noFileName(const QJsonObject& op){
 auto name=operationName(op["action"].toString());
 // A refused clipboard request names what was copied: "Copied text", "Copied file" or "Copied files".
 // A refused file selection (#2430): "Selected file" or "Selected files".
 if(putgd::refusedByRule(op)){const auto details=op["error"].toObject().value("details").toObject();const auto copied=details["copied"].toObject();const auto kind=copied["kind"].toString();
  if(kind=="files")name=strings::history::model::name_copied_files(copied["count"].toInt());else if(kind=="image")name=strings::history::model::name_copied_image();else if(!kind.isEmpty())name=strings::history::model::name_copied_text();
  else if(details.contains("selected"))name=strings::history::model::name_selected_files(details["selected"].toObject().value("count").toInt());}
 return name;
}
bool settlingRow(const QJsonObject& r){if(r["settling"].toBool()||r["operation"].toObject()["settling"].toBool())return true;for(const auto& v:r["records"].toArray())if(v.toObject()["settling"].toBool())return true;return false;}
}
// The locale's short time of day, never with seconds (the C locale's short form has them).
static QString shortTime(const QTime& time){auto format=QLocale().timeFormat(QLocale::ShortFormat);format.remove(QStringLiteral(":ss"));format.remove(QStringLiteral(".ss"));return QLocale().toString(time,format);}
QString HistoryModel::longTimestamp(const QDateTime& when){if(!when.isValid())return {};const auto local=when.toLocalTime();return strings::history::model::date_time(QLocale().toString(local.date(),QStringLiteral("MMMM d, yyyy")),shortTime(local.time()));}
// The time column: relative within the last hour, else the locale's short
// time; with the date (and a year that is not this one) where there are no
// day headings to carry it.
QString HistoryModel::timeColumn(const QDateTime& when,bool withDate){
 if(!when.isValid())return {};const auto local=when.toLocalTime();const auto seconds=local.secsTo(QDateTime::currentDateTime());
 if(seconds<60)return strings::history::model::just_now();if(seconds<3600)return strings::history::model::minutes_ago(seconds/60);
 const auto time=shortTime(local.time());if(!withDate)return time;
 return strings::history::model::date_time(QLocale().toString(local.date(),local.date().year()==QDate::currentDate().year()?QStringLiteral("MMM d"):QStringLiteral("MMM d, yyyy")),time);
}
QString HistoryModel::dayLabel(int row)const{
 // Today and Yesterday move at midnight; the labels follow the date.
 const auto today=QDate::currentDate();
 if(dayLabelsFor_!=today){dayLabels_.clear();for(const auto& created:createdAt_)dayLabels_.append(day(created));dayLabelsFor_=today;}
 return dayLabels_.at(row);
}
// Work in progress sorts first under its own heading; a page that starts in
// the middle of a day says so.
QString HistoryModel::section(int row)const{
 if(facts_.at(row).active)return strings::history::model::in_progress();
 const auto label=dayLabel(row);return continued_.isValid()&&createdAt_.at(row).date()==continued_?strings::history::model::continued(label):label;
}
QString HistoryModel::sectionKey(int row)const{return facts_.at(row).active?QStringLiteral("active"):createdAt_.at(row).date().toString(Qt::ISODate);}
QJsonObject HistoryModel::categoryTotals()const{
 if(!categoryTotals_.contains(QLatin1String("all")))return categoryTotals_;
 auto totals=categoryTotals_;
 totals[QStringLiteral("all")]=double(totals.value(QStringLiteral("all")).toInteger()+allNoFileRows_);
 return totals;
}
QJsonArray HistoryModel::dayCounts()const{
 QJsonArray result;QList<QDate> seen;
 for(int row=0;row<rows_.size();++row){if(facts_.at(row).active)continue;const auto date=createdAt_.at(row).date();if(seen.contains(date))continue;seen.append(date);
  result.append(QJsonObject{{"day",date.toString(Qt::ISODate)},{"heading",section(row)},{"files",dayCounts_.contains(date)?QJsonValue(double(dayCounts_.value(date)+noFileRows(date))):QJsonValue()}});}
 return result;
}
// Where a row's result went or was going: this device for a local-only
// result, else the destination's current name, or its provider when the
// destination was since removed.
QString HistoryModel::destination(int row,bool* onDevice)const{
 const auto r=record(row);const auto op=r["operation"].toObject();if(onDevice)*onDevice=false;
 if(r["kind"]=="shortenedLink")return r["shortening"].toObject()["label"].toString();
 if(r["uploadStatus"]=="local_only"){if(onDevice)*onDevice=true;return strings::history::model::this_device();}
 const auto profileId=r["profileId"].toString(op["destination"].toObject()["profileId"].toString());
 for(const auto& value:history_.document()["profiles"].toArray())if(value.toObject()["id"]==profileId&&!profileId.isEmpty())return value.toObject()["label"].toString();
 auto provider=r["receipt"].toObject()["destination"].toObject()["providerId"].toString();if(provider.isEmpty())provider=op["destination"].toObject()["providerId"].toString();
 if(provider=="proton-drive")return QStringLiteral("Proton Drive");if(provider=="backblaze-b2")return QStringLiteral("Backblaze B2");if(provider=="cloudflare-r2")return QStringLiteral("Cloudflare R2");if(provider=="custom-http")return strings::history::model::custom_uploader();if(provider=="nextcloud")return QStringLiteral("Nextcloud");if(provider=="webdav")return QStringLiteral("WebDAV");if(provider=="sftp")return QStringLiteral("SFTP");if(provider=="gcs")return QStringLiteral("Google Cloud Storage");if(provider=="google-drive")return QStringLiteral("Google Drive");if(provider=="dropbox")return QStringLiteral("Dropbox");if(provider=="uguu")return QStringLiteral("Uguu");if(provider=="catbox")return QStringLiteral("Catbox");if(provider=="litterbox")return QStringLiteral("Litterbox");if(provider=="imgur")return QStringLiteral("Imgur");if(provider=="s3")return strings::history::model::s3_destination();
 if(r["local"].toObject()["status"]!="saved")return {};
 if(onDevice)*onDevice=true;return strings::history::model::this_device();
}
HistoryModel::RowFacts HistoryModel::rowFacts(const QJsonObject& r){
 RowFacts facts;facts.active=rowActive(r);facts.failed=failed(r);facts.draggable=historydrag::draggable(r);
 if(facts.active)return facts;
 if(r["remoteStatus"]=="failed"&&!r["deleteOperationId"].toString().isEmpty())facts.action=RowAction::RetryDeletion;
 // #2179: a failed or cancelled page offers Edit page or Retry upload; one shared again as a new page offers neither.
 else if(isPage(r)&&page(r).value("sharedAgain").toBool()){return facts;}
 else if(pageRecoveryAction(r)!=RowAction::None)facts.action=pageRecoveryAction(r);
 else if(copyLocalResult(r))facts.action=RowAction::CopyResult;else if(retryUpload(r))facts.action=RowAction::RetryUpload;else if(finishShareLink(r))facts.action=RowAction::FinishShareLink;else if(retryLocalSave(r))facts.action=RowAction::RetryLocalSave;else if(r["linkAvailable"].toBool()||r["linkRefreshable"].toBool())facts.action=RowAction::CopyLink;
 facts.primary=actionLabel(facts.action,r);
 return facts;
}
QString HistoryModel::fileSize(qint64 bytes){return ByteSize::fileSummary(bytes);}
bool HistoryModel::isPage(const QJsonObject& r){return r.value("mime").toString()==QLatin1String(pageMime)||r.value("page").isObject();}
QJsonArray HistoryModel::pageItems(const QJsonObject& r){
 const auto data=page(r);const auto listed=data.value("manifest").toObject().value("items").toArray();if(!listed.isEmpty())return listed;
 // Read defensively: a record without its manifest still names its sources.
 QJsonArray items;for(const auto& value:data.value("items").toArray()){const auto item=value.toObject();items.append(QJsonObject{{"name",item.value("name")},{"type",item.value("type")},{"size",item.value("bytes")},{"caption",item.value("caption")}});}return items;
}
int HistoryModel::pageItemCount(const QJsonObject& r){const auto items=pageItems(r);if(!items.isEmpty())return int(items.size());return page(r).value("itemCount").toInt();}
QString HistoryModel::pageRecovery(const QJsonObject& r){const auto action=pageRecoveryAction(r);return action==RowAction::RetryUpload?strings::history::model::retry_upload():actionLabel(action,r);}
QString HistoryModel::actionLabel(RowAction action,const QJsonObject& r){
 switch(action){
  case RowAction::None:return {};
  case RowAction::RetryDeletion:return strings::history::model::retry_deletion();
  case RowAction::EditAlbum:return strings::history::model::edit_album();
  // A page's own Retry upload sends that one page.
  case RowAction::RetryUpload:return pageRecoveryAction(r)==RowAction::RetryUpload?strings::history::model::retry_upload():retryUploadLabel(r);
  case RowAction::CopyResult:return copyResultLabel(r);
  case RowAction::FinishShareLink:return finishShareLabel(r);
  case RowAction::RetryLocalSave:return strings::history::model::retry_local_save();
  case RowAction::CopyLink:return strings::history::model::copy_link();
 }
 return {};
}
HistoryModel::RowAction HistoryModel::pageRecoveryAction(const QJsonObject& r){
 using enum RowAction;
 if(!isPage(r)||page(r).value("sharedAgain").toBool()||active(r)||settlingRow(r))return None;
 // A cancelled page that never uploaded is edited again, like one that failed before its upload. A page whose
 // upload finished before the cancel is a shared page: Edit as new page, not this.
 const auto op=r["operation"].toObject();if(r["uploadStatus"]!="uploaded"&&(op["state"]=="cancelled"||op["cancelled"].toBool()||r["uploadStatus"]=="cancelled"))return EditAlbum;
 // Interrupted before its upload (put.gd quit): a built page goes up as it is; one that never built is edited again.
 if(r["uploadStatus"]!="uploaded"&&r["uploadStatus"]!="unknown"&&op["state"]=="interrupted")return page(r).value("built").toBool()?RetryUpload:EditAlbum;
 if(!retryUpload(r))return None;
 return page(r).value("built").toBool()?RetryUpload:EditAlbum;
}
bool HistoryModel::pageEditableAsNew(const QJsonObject& r){return isPage(r)&&r["uploadStatus"]=="uploaded"&&!page(r).value("sharedAgain").toBool()&&!active(r)&&!settlingRow(r);}
// Legacy: a row stored before albums were called that holds the English name "Page · N items"; only that stored
// name is rewritten, for display. Whether an album is untitled never reads its name.
QString HistoryModel::shownName(const QJsonObject& r){auto name=r.value("name").toString();if(untitledPage(r)&&name.startsWith(QStringLiteral("Page · ")))name=strings::history::model::legacy_album_name(name.mid(7));return name;}
// An album is named for its item count exactly when its title is empty (OperationService::sharePage), so the title decides.
bool HistoryModel::untitledPage(const QJsonObject& r){return isPage(r)&&page(r).value("manifest").toObject().value("title").toString().isEmpty();}
QString HistoryModel::pageUnaddable(const QJsonObject& file){
 if(file.value("pageAddable").isObject()){const auto addable=file.value("pageAddable").toObject();if(addable.value("ok").toBool())return {};const auto reason=addable.value("reason").toString();return reason.isEmpty()?strings::history::model::item_not_addable():reason;}
 // A resident that doesn't say: pages and work still running are never addable; the resident decides the rest.
 if(isPage(file))return strings::history::model::album_not_addable();
 if(file.value("uploadStatus")=="uploading"||file.value("uploadStatus")=="pending")return strings::history::model::upload_running();
 return {};
}
QString HistoryModel::pageRowUnaddable(const QJsonObject& row){
 const auto files=row.value("records").toArray();if(files.isEmpty())return strings::history::model::entry_no_file();
 if(Operation::activeState(row.value("operation").toObject().value("state").toString()))return strings::history::model::upload_running();
 QString first;for(const auto& value:files){const auto reason=pageUnaddable(value.toObject());if(reason.isEmpty())return {};if(first.isEmpty())first=reason;}
 return first;
}
QString HistoryModel::duration(qint64 ms){if(ms<=0)return {};const qint64 s=(ms+999)/1000;return s>=3600?QString("%1:%2:%3").arg(s/3600).arg(s/60%60,2,10,QChar('0')).arg(s%60,2,10,QChar('0')):QString("%1:%2").arg(s/60).arg(s%60,2,10,QChar('0'));}
HistoryModel::HistoryModel(UiSession& history,QObject* parent):QAbstractListModel(parent),history_(history){}
int HistoryModel::rowCount(const QModelIndex& parent)const{return parent.isValid()?0:rows_.size();}
Qt::ItemFlags HistoryModel::flags(const QModelIndex& i)const{auto flags=QAbstractListModel::flags(i);if(i.isValid()&&i.row()<facts_.size()&&facts_.at(i.row()).draggable)flags|=Qt::ItemIsDragEnabled;return flags;}
QJsonObject HistoryModel::record(int row)const{return row>=0&&row<rows_.size()?rows_.at(row):QJsonObject{};}
QJsonArray HistoryModel::activeOperations()const{QJsonArray result;for(const auto& v:operations_)if(Operation::activeState(v.toObject()["state"].toString()))result.append(v);return result;}
int HistoryModel::operationProgress(const QJsonObject& operation){return aggregateProgress(operation).percent();}
bool HistoryModel::linkAvailable(int row)const{return record(row)["linkAvailable"].toBool();}
bool HistoryModel::scanDestinations()const{
 QSet<QString> destinations;
 for(const auto& row:rows_){auto files=row["records"].toArray();if(files.isEmpty())files.append(row);for(const auto& value:std::as_const(files)){const auto file=value.toObject(),destination=file["receipt"].toObject()["destination"].toObject();auto id=file["profileId"].toString();if(id.isEmpty())id=destination["profileId"].toString();if(id.isEmpty())id=row["operation"].toObject()["destination"].toObject()["profileId"].toString();id=file["uploadStatus"]=="local_only"?QString("local:"):!id.isEmpty()?"profile:"+id:"receipt:"+QString::fromUtf8(QJsonDocument(destination).toJson(QJsonDocument::Compact));destinations.insert(id);if(destinations.size()>1)return true;}}
 return false;
}
QString HistoryModel::friendlyAction(const QString& action){if(action=="page")return strings::history::model::kind_album();if(action=="region")return strings::history::model::kind_region();if(action=="window")return strings::history::model::kind_window();if(action=="desktop")return strings::history::model::kind_full_desktop();if(action=="monitor")return strings::history::model::kind_monitor();if(action=="clipboard")return strings::history::model::kind_clipboard();if(action=="files")return strings::history::model::kind_file_manager();if(action=="edit")return strings::history::model::kind_region_edit();if(action=="scroll")return strings::history::model::kind_scrolling_region();if(action=="record")return strings::history::model::kind_recording();if(action=="images"||action=="image")return strings::history::model::kind_image();if(action=="text")return strings::history::model::kind_text();if(action=="videos"||action=="video")return strings::history::model::kind_video();return strings::history::model::kind_file();}
bool HistoryModel::storedNothing(const QJsonObject& r){return r["records"].toArray().isEmpty()&&r["operation"].toObject()["items"].toArray().isEmpty();}
bool HistoryModel::refusedByRule(const QJsonObject& r){return storedNothing(r)&&putgd::refusedByRule(r["operation"].toObject());}
QString HistoryModel::refusalCause(const QJsonObject& r){
 const auto error=r["operation"].toObject()["error"].toObject();
 // The notice's cause sentence without the recovery sentence.
 const auto cause=error["details"].toObject()["cause"].toString();return cause.isEmpty()?error["message"].toString():cause;
}
QString HistoryModel::refusalProfile(const QJsonObject& r){
 if(!refusedByRule(r))return {};
 const auto details=r["operation"].toObject()["error"].toObject()["details"].toObject();
 return otherUploadsFixes(details)?details["profileId"].toString():QString();
}
QString HistoryModel::encryptedLabel(const QJsonObject& r){
 if(!r["encrypted"].toBool())return {};
 return r["encrypt"].toObject()["keyForgotten"].toBool()?strings::history::model::encrypted_key_forgotten():strings::history::model::encrypted();
}
HistoryModel::Failure HistoryModel::failure(const QJsonObject& r){
 if(localSaveFailed(r)&&r["uploadStatus"]!="failed")return Failure::LocalSave;
 // #2179: a page that failed before it was built was never shared at all.
 if(isPage(r)&&r.value("uploadStatus").toString()=="failed"&&!page(r).value("built").toBool())return Failure::AlbumNotShared;
 if(!storedNothing(r)||r["operation"].toObject().isEmpty())return Failure::Upload;
 const auto action=r["operation"].toObject()["action"].toString();
 return action=="edit"?Failure::Edit:action=="text"?Failure::TextRecognition:action=="clipboard"||action=="files"?Failure::Upload:Failure::Capture;
}
QString HistoryModel::failureLabel(const QJsonObject& r){
 switch(failure(r)){
  case Failure::LocalSave:return strings::history::model::local_save_failed();
  case Failure::AlbumNotShared:return strings::history::model::album_not_shared();
  case Failure::Upload:return strings::history::model::upload_failed();
  case Failure::Edit:return strings::history::model::edit_failed();
  case Failure::TextRecognition:return strings::history::model::text_recognition_failed();
  case Failure::Capture:return strings::history::model::capture_failed();
 }
 return {};
}
bool HistoryModel::failed(const QJsonObject& r){if(r["uploadStatus"]=="local_only")return localSaveFailed(r);if(refusedByRule(r))return false;const auto state=shownOperation(r).value("state");return localSaveFailed(r)||r["uploadStatus"]=="failed"||r["uploadStatus"]=="unknown"||state=="failed"||state=="partial";}
// An unknown outcome is retried like a failure, also after a crash left its operation interrupted: operation.retry accepts any non-active state (OperationService::retry).
bool HistoryModel::retryUpload(const QJsonObject& r){const auto state=shownOperation(r).value("state");
 // #2287: a file cancelled on its own while its batch ran is sent again by the batch's Retry (OperationService::retry).
 const auto batchState=r.value("item").isObject()?r["operation"].toObject()["state"].toString():r["batch"].toObject()["state"].toString();
 const bool cancelledInBatch=(r.value("item").isObject()||r.value("batch").isObject())&&r["uploadStatus"]=="cancelled"&&QStringList{"failed","partial"}.contains(batchState);
 return !settlingRow(r)&&(r["uploadStatus"]=="failed"||r["uploadStatus"]=="unknown"||state=="failed"||state=="partial"||cancelledInBatch)&&!active(r)&&r["uploadStatus"]!="local_only"&&r["uploadStatus"]!="uploaded"&&!r["operationId"].toString().isEmpty()&&!storedNothing(r);}
namespace {
bool terminalUpload(const QString& s){return s=="uploaded"||s=="skipped"||s=="conflict"||s=="local_only";}
// The operation's own items when History has them (a filter or page can hide some files), else the row's files.
QJsonArray operationFiles(const QJsonObject& r){auto items=r["operation"].toObject()["items"].toArray();if(!items.isEmpty())return items;auto files=r["records"].toArray();if(files.isEmpty())files.append(r);return files;}
QJsonArray rowFiles(const QJsonObject& r){auto files=r["records"].toArray();if(files.isEmpty())files.append(r);return files;}
}
// The resident refuses the link-only retry when any file of the operation still needs
// its upload, so a row this rule misjudges never uploads anything.
bool HistoryModel::settling(const QJsonObject& r){return settlingRow(r);}
bool HistoryModel::finishShareLink(const QJsonObject& r){
 if(active(r)||settlingRow(r)||r["operationId"].toString().isEmpty()||retryUpload(r))return false;
 for(const auto& v:operationFiles(r))if(!terminalUpload(v.toObject()["uploadStatus"].toString()))return false;
 // #2287: a file's row holds only that file; the resident's `batch` counts its siblings when the operation isn't loaded.
 if(r["operation"].toObject()["items"].toArray().isEmpty()&&r["batch"].toObject()["retry"].toInt()>0)return false;
 bool finishable=false;for(const auto& v:rowFiles(r)){const auto f=v.toObject();if(!terminalUpload(f["uploadStatus"].toString()))return false;if(f["shareStatus"]=="pending")return false;finishable|=f["linkFinishable"].toBool();}
 return finishable;
}
QString HistoryModel::finishShareLabel(const QJsonObject& r){
 if(!finishShareLink(r))return {};
 // Count every link the retry may make: in share mode it also makes an uploaded file's
 // missing or failed link, so err towards the plural.
 int links=0;for(const auto& v:operationFiles(r)){const auto f=v.toObject();const auto share=f["shareStatus"].toString();
  if(f["uploadStatus"]=="uploaded"&&f["receipt"].toObject()["directUrl"].toString().isEmpty()&&(f["linkFinishable"].toBool()||(f["shareIntent"]=="create"&&QStringList{"unknown","private","failed"}.contains(share))||share=="not_requested"))++links;}
 if(r["operation"].toObject()["items"].toArray().isEmpty()&&r["batch"].isObject())links=r["batch"].toObject()["links"].toInt();
 return links>1?strings::history::model::finish_share_links():strings::history::model::finish_share_link();
}
namespace {
QString itemName(const QJsonObject& f){const auto artifact=f.value("artifact").toObject();return artifact.isEmpty()?f.value("name").toString():artifact.value("name").toString();}
QString itemId(const QJsonObject& f){const auto artifact=f.value("artifact").toObject();return artifact.isEmpty()?f.value("id").toString():artifact.value("id").toString();}
// The files a Retry upload sends: every file of the operation that didn't upload (OperationService::retry). From the
// operation when it is loaded, else from the resident's `batch` (a count and at most its first names).
struct Retried {int count=0;QStringList names;QStringList ids;};
Retried retriedFiles(const QJsonObject& r){
 Retried out;const auto items=r["operation"].toObject()["items"].toArray();
 if(items.isEmpty()&&r["batch"].isObject()){const auto batch=r["batch"].toObject();out.count=batch["retry"].toInt();for(const auto& v:batch["retryFiles"].toArray()){out.names.append(v.toObject()["name"].toString());out.ids.append(v.toObject()["id"].toString());}return out;}
 for(const auto& v:operationFiles(r))if(!terminalUpload(v.toObject()["uploadStatus"].toString())){++out.count;out.names.append(itemName(v.toObject()));out.ids.append(itemId(v.toObject()));}
 return out;
}
}
QString HistoryModel::retryUploadLabel(const QJsonObject& r){
 const auto files=retriedFiles(r).count;return files>1?strings::history::model::retry_uploads(files):strings::history::model::retry_upload();
}
QString HistoryModel::retryScope(const QJsonObject& r){
 if(!retryUpload(r))return {};
 const auto files=retriedFiles(r);const auto id=r.value("id").toString();
 if(files.count==0||(files.count==1&&files.ids.value(0)==id))return {};
 auto names=files.names.mid(0,10);if(files.count>names.size())names.append(strings::history::model::retry_more(files.count-names.size()));
 if(files.count==1)return strings::history::model::retry_scope_one(names.value(0));
 auto listed=names.value(0);for(qsizetype i=1;i<names.size();++i)listed=strings::history::model::comma_list(listed,names[i]);
 return strings::history::model::retry_scope(files.count,listed);
}
// #2287: Copy result copies every saved local result of the operation (OperationService::performCopy).
QString HistoryModel::copyResultLabel(const QJsonObject& r){
 int results=0;const auto items=r["operation"].toObject()["items"].toArray();
 if(items.isEmpty())results=r["batch"].toObject()["localResults"].toInt();
 else for(const auto& v:items){const auto f=v.toObject();if(f["uploadStatus"]=="local_only"&&f["local"].toObject()["status"]=="saved")++results;}
 return results>1?strings::history::model::copy_results(results):strings::history::model::copy_result();
}
bool HistoryModel::cancellable(const QJsonObject& r){return rowActive(r);}
QString HistoryModel::cancelLabel(const QJsonObject& r,bool menu){return r.value("item").isObject()?strings::history::model::cancel_file():menu?strings::history::model::cancel_operation():strings::history::model::cancel_upload();}
QString HistoryModel::cancelFeedback(bool oneFile){return oneFile?strings::history::model::cancelling_file():strings::history::model::cancellation_requested();}
// Any failed local copy can be saved again from the retained artifact,
// including one whose upload succeeded.
bool HistoryModel::retryLocalSave(const QJsonObject& r){return !settlingRow(r)&&localSaveFailed(r)&&!active(r)&&!r["operationId"].toString().isEmpty();}
bool HistoryModel::copyLocalResult(const QJsonObject& r){return r["uploadStatus"]=="local_only"&&!localSaveFailed(r)&&r["local"].toObject()["status"]=="saved"&&!active(r)&&!r["operationId"].toString().isEmpty();}
// delete.prepare accepts confirmed uploads whose remote outcome is settled;
// a target already gone has nothing left to delete.
// An earlier deletion's saved progress is retried, not replaced (#1763).
bool HistoryModel::remoteDeletable(const QJsonObject& f){return f["uploadStatus"]=="uploaded"&&!QStringList{"pending","deleting","unknown","changed","hidden_version_retained","removed","already_missing"}.contains(f["remoteStatus"].toString())&&!f["deleteProgress"].toObject().contains("phase");}
namespace {
// The states that outrank an upload's own outcome, first match first: the field, its value, the state's key and words.
struct RemoteOutcome {const char* field;const char* value;const char* key;QString (*words)();};
const RemoteOutcome remoteOutcomes[]{
 {"remoteStatus","failed","deletion_failed",[](){return strings::history::remote::deletion_failed();}},{"remoteStatus","unknown","remote_unknown",[](){return strings::history::remote::unknown();}},
 {"remoteStatus","changed","remote_changed",[](){return strings::history::remote::changed();}},{"remoteStatus","deleting","deleting",[](){return strings::history::remote::deleting();}},
 {"remoteStatus","pending","deletion_pending",[](){return strings::history::remote::pending();}},{"remoteStatus","removed","deleted",[](){return strings::history::remote::deleted();}},
 {"remoteStatus","already_missing","deleted",[](){return strings::history::remote::deleted();}},{"shareStatus","failed","sharing_failed",[](){return strings::history::remote::sharing_failed();}},
 {"shareStatus","unfinished","link_unfinished",[](){return strings::history::remote::link_unfinished();}},{"shareStatus","unknown","link_unknown",[](){return strings::history::remote::link_unknown();}},
 {"shareStatus","changed","link_changed",[](){return strings::history::remote::link_changed();}},{"shareStatus","pending","link_pending",[](){return strings::history::remote::link_pending();}},
 {"shareStatus","revoked","link_revoked",[](){return strings::history::remote::link_revoked();}},{"remoteStatus","hidden_version_retained","hidden_version",[](){return strings::history::remote::hidden_version();}},
 {"remoteStatus","version_retained","version_retained",[](){return strings::history::remote::version_retained();}},{"remoteStatus","unsupported_safe_removal","no_safe_delete",[](){return strings::history::remote::no_safe_delete();}},
 {"remoteStatus","superseded","superseded",[](){return strings::history::remote::superseded();}}};
const RemoteOutcome* remoteOutcome(const QJsonObject& r){
 // Current outcomes outrank an earlier clipboard success, including in a batch.
 auto files=r["records"].toArray();files.prepend(r);
 // #1759: its destination is gone from Settings; that, not a deletion needing attention, is its state.
 static const RemoteOutcome removed{"","","destination_removed",[](){return strings::history::remote::destination_removed();}};
 for(const auto& value:std::as_const(files))if(value.toObject()["destinationRemoved"].toBool())return &removed;
 QList<std::pair<QString,QString>> states;for(const auto& value:std::as_const(files)){const auto file=value.toObject();
  // A wanted link not confirmed or not yet made reads the same before and after Inspect link (#1496).
  states.append({file["remoteStatus"].toString(),file["linkFinishable"].toBool()?QStringLiteral("unfinished"):file["shareStatus"].toString()});}
 for(const auto& outcome:remoteOutcomes)
  for(const auto& [remote,share]:states)if((qstrcmp(outcome.field,"remoteStatus")==0?remote:share)==QLatin1String(outcome.value))return &outcome;
 return nullptr;
}
}
QString HistoryModel::remoteState(const QJsonObject& r){const auto* outcome=remoteOutcome(r);return outcome?QString::fromLatin1(outcome->key):QString();}
QString HistoryModel::remoteStateText(const QJsonObject& r){const auto* outcome=remoteOutcome(r);return outcome?outcome->words():QString();}
QSet<QString> HistoryModel::saidKeys(const QList<Fact>& facts,const QJsonObject& r){
 QSet<QString> said;
 for(const auto& fact:facts){said.insert(fact.key);
  if(fact.role==FactRole::Label){const auto kind=failure(r);if(kind==Failure::Upload)said.insert(QStringLiteral("failure:upload"));else if(kind==Failure::LocalSave)said.insert(QStringLiteral("failure:local_save"));}}
 return said;
}
QString HistoryModel::inspectorLink(const QJsonObject& r){
 if(r["uploadStatus"]=="failed"&&r["receipt"].toObject()["objectReference"].toObject().isEmpty())return QStringLiteral("not_created");
 if(r["linkRefreshable"].toBool())return QStringLiteral("expired");
 if(r["linkAvailable"].toBool())return QStringLiteral("created");
 if(r["uploadStatus"]=="uploaded"&&r["error"].toObject()["code"]=="page_link_insecure")return QStringLiteral("not_given_out");
 if(r["linkFinishable"].toBool())return QStringLiteral("not_finished");
 return QStringLiteral("share:")+r["shareStatus"].toString();
}
bool HistoryModel::inspectorRowSaid(InspectorRow row,const QJsonObject& r,const QSet<QString>& said,const QString& link){
 const auto any=[&said](std::initializer_list<const char*> keys){for(const auto* key:keys)if(said.contains(QLatin1String(key)))return true;return false;};
 const auto remote=remoteState(r);const bool remoteSaid=!remote.isEmpty()&&said.contains(QStringLiteral("remote:")+remote);
 switch(row){
  case InspectorRow::Upload:{
   // "note:uploaded": the no-local-copy note talks about the uploaded file.
   const auto status=r["uploadStatus"].toString();
   if(status=="uploaded")return any({"uploaded","note:uploaded"});
   if(status=="pending")return any({"waiting"});
   // "Review before uploading" says it is on its way too.
   if(status=="uploading")return any({"uploading","review"});
   if(status=="failed")return any({"failure:upload"});
   return false;}
  case InspectorRow::LocalCopy:{
   const auto status=r["local"].toObject()["status"].toString();
   if(status=="saved")return any({"saved_locally","saved_previously"});
   if(status=="failed")return any({"failure:local_save"});
   return false;}
  case InspectorRow::Link:{
   if(any({"failure:upload"})||remoteSaid)return true;
   if(link==QLatin1String("not_given_out"))return any({"link_not_given_out"});
   if(link==QLatin1String("not_finished"))return any({"remote:link_unfinished"});
   if(link==QLatin1String("share:pending"))return any({"remote:link_pending","creating_link"});
   if(link==QLatin1String("share:revoked"))return any({"remote:link_revoked"});
   if(link==QLatin1String("share:failed"))return any({"remote:sharing_failed"});
   if(link==QLatin1String("share:unknown"))return any({"remote:link_unknown"});
   if(link==QLatin1String("share:changed"))return any({"remote:link_changed"});
   return false;}
  case InspectorRow::Remote:return remoteSaid;
 }
 return false;
}
bool HistoryModel::localCopyUnavailable(const QJsonObject& r){return (r["local"].toObject()["status"]=="saved"||r["uploadStatus"]=="local_only")&&!QFileInfo(r["local"].toObject()["path"].toString()).isFile();}
QString HistoryModel::joined(const QList<Fact>& facts){QStringList words;for(const auto& fact:facts)words.append(fact.text);return words.join(QStringLiteral(" · "));}
QString HistoryModel::statusText(const QJsonObject& r){return joined(statusFacts(r));}
QString HistoryModel::statusText(const QJsonObject& r,bool* failureLead){
 const auto facts=statusFacts(r);if(failureLead)*failureLead=!facts.isEmpty()&&facts.first().key==QLatin1String("failure_lead");
 return joined(facts);
}
QList<HistoryModel::Fact> HistoryModel::statusFacts(const QJsonObject& r,const QString& failedTarget,Presentation presentation){
 auto facts=statusFactsOf(r,failedTarget,presentation);
 // A failed row colours only its failure label, whatever the facts after it say.
 if(failed(r))for(auto& fact:facts)if(fact.role!=FactRole::Label)fact.tone=Tone::Neutral;
 return facts;
}
QList<HistoryModel::Fact> HistoryModel::statusFactsOf(const QJsonObject& r,const QString& failedTarget,Presentation presentation){
 using F=Fact;const auto state_=[](const QString& text,const char* key){return F{text,FactRole::State,Tone::Neutral,QString::fromLatin1(key)};};
 if(r["kind"]=="shortenedLink"){
  QList<F> facts{{strings::history::shorteners::link(),FactRole::Kind},
                 {r["shortening"].toObject()["label"].toString(),FactRole::Destination}};
  if(r["remoteStatus"]=="removed")facts<<state_(strings::history::shorteners::deleted(),"remote:removed");
  if(r["remoteStatus"]=="unknown")facts<<state_(strings::history::shorteners::uncertain(),"remote:unknown");
  return facts;
 }
 const auto op=shownOperation(r);
 // A request a destination rule stopped before anything was stored (image-only council 2026-12-08): muted, not failed.
 if(refusedByRule(r))return {state_(strings::history::status::didnt_start(),"didnt_start"),state_(refusalCause(r),"cause")};
 // A note says why, after the state words, never in their place: the row's own state says whether the upload succeeded.
 if(!op["note"].toString().isEmpty()){
  auto plain=r;auto operation=op;operation.remove("note");plain["operation"]=operation;
  auto facts=statusFactsOf(plain,failedTarget,presentation);facts.append(state_(op["note"].toString(),"note"));return facts;
 }const auto state=op["state"].toString();const auto phase=op["phase"].toString();
 if(rowActive(r)){
  if(op["action"]=="record"){
   if(phase=="preparing")return {state_(strings::history::status::record_setting_up(),"recording")};
   if(phase=="ready")return {state_(strings::history::status::record_ready(),"recording")};
   if(phase=="recording")return {state_(strings::history::status::record_recording(),"recording")};
   if(phase=="paused")return {state_(strings::history::status::record_paused(),"recording")};
   if(phase=="stopping")return {state_(strings::history::status::record_stopping(),"recording")};
   if(phase=="reviewing")return {state_(strings::history::status::record_reviewing(),"recording")};
   if(phase=="exporting")return {state_(strings::history::status::record_exporting(),"recording")};
   if(phase=="encoding")return {state_(strings::history::status::record_encoding(),"recording")};
  }
  // A retry with every upload done only finishes links (#1496).
  {const auto items=op["items"].toArray();bool linksOnly=!items.isEmpty();for(const auto& v:items)linksOnly&=terminalUpload(v.toObject()["uploadStatus"].toString());
   if(linksOnly&&QStringList{"queued","preflight","sharing"}.contains(phase))return {state_(strings::history::status::creating_link(),"creating_link")};}
  if(phase=="queued")return {state_(strings::history::status::waiting(),"waiting")};
  if(state=="editing"||phase=="editing")return {state_(strings::history::status::editing(),"working"),state_(strings::history::status::editing_hint(),"hint")};
  if(op["action"]=="edit"&&(state=="acquiring"||phase=="acquiring"))return {state_(strings::history::status::choose_edit(),"working"),state_(strings::history::status::esc_hint(),"hint")};
  if(state=="acquiring"||phase=="acquiring")return op["action"]=="region"?QList<F>{state_(strings::history::status::selecting_region(),"working"),state_(strings::history::status::esc_hint(),"hint")}
   :QList<F>{state_(op["action"]=="clipboard"?strings::history::status::reading_clipboard():op["action"]=="files"?strings::history::status::copying_files():strings::history::status::capturing(),"working")};
  if(phase=="uploading"){
   // Batch files upload side by side (#28): say how many run, wait, finished or stopped.
   QString files;const auto items=op["items"].toArray();
   if(items.size()>1){int running=0,waiting=0,done=0,failed=0,cancelled=0;
    for(const auto& value:items){const auto item=value.toObject();const auto status=item["uploadStatus"].toString(),itemPhase=item["phase"].toString();
     if(status=="cancelled")++cancelled;else if(status=="failed"||status=="unknown")++failed;else if(QStringList{"uploaded","skipped","conflict"}.contains(status))++done;else if(itemPhase=="queued")++waiting;else if(status=="uploading")++running;}
    const auto add=[&files](const QString& count){files=files.isEmpty()?count:strings::history::status::counts_next(files,count);};
    if(running)add(strings::history::status::uploading_count(running));if(waiting)add(strings::history::status::waiting_count(waiting));if(done)add(strings::history::status::done_count(done));if(failed)add(strings::history::status::failed_count(failed));if(cancelled)add(strings::history::status::cancelled_count(cancelled));}
   QList<F> facts;const auto progress=aggregateProgress(op);
   if(progress.total>0)facts={state_(strings::history::status::uploading(),"uploading"),state_(strings::history::status::percent(progress.percent()),"percent")};
   else if(progress.known)facts={state_(strings::history::status::uploading(),"uploading"),state_(strings::history::status::transferred(ByteSize::summary(progress.sent)),"transferred")};
   else facts={state_(strings::history::status::uploading_ellipsis(),"uploading")};
   if(!files.isEmpty())facts.append(state_(files,"counts"));
   return facts;}
  if(phase=="preflight")return {state_(strings::history::status::checking_destination(),"working")};
  if(phase=="saving_local")return {state_(strings::history::status::saving_locally(),"working")};
  // #2179: a page builds (and encrypts) before its upload.
  if(phase=="building_page")return {state_(strings::history::status::building_album(),"working")};
  if(phase=="encrypting_page")return {state_(strings::history::status::encrypting_album(),"working")};
  if(phase=="checking")return {state_(strings::history::status::checking_text(),"working")};
  if(phase=="sensitive_text_found")return {state_(strings::history::status::review(),"review")};
  return {state_(strings::history::status::preparing(),"working")};
 }
 const auto label=[&r](){return F{failureLabel(r),FactRole::Label,Tone::Danger,QStringLiteral("failure")};};
 const auto savedLocally=[&](){return state_(strings::history::status::saved_locally(),"saved_locally");};
 const auto copied=[&](){return F{strings::history::status::copied_to_clipboard(),FactRole::State,Tone::Success,QStringLiteral("copied_to_clipboard")};};
 auto error=r["error"].toObject();if(error["message"].toString().isEmpty())error=op["error"].toObject();auto message=error["message"].toString();
 if(const auto remote=remoteState(r);!remote.isEmpty())
  return {F{remoteStateText(r),FactRole::State,remote=="deletion_failed"||remote=="sharing_failed"?Tone::Danger:Tone::Neutral,"remote:"+remote}};
 const QList<F> unavailable{state_(strings::history::status::saved_previously(),"saved_previously"),state_(strings::history::status::file_unavailable(),"file_unavailable")};
 if(r["uploadStatus"]=="local_only"&&localCopyUnavailable(r)&&!localSaveFailed(r))return unavailable;
 if(r["uploadStatus"]=="local_only")return localSaveFailed(r)?QList<F>{label()}:op["copyStatus"]=="copied"?QList<F>{savedLocally(),copied()}
  :op["copyStatus"]=="suppressed"?QList<F>{savedLocally(),state_(strings::history::status::not_copied_changed(),"not_copied_changed")}:QList<F>{savedLocally()};
 if(localSaveFailed(r)&&r["uploadStatus"]!="failed")return {label()};
 if(r["uploadStatus"]=="failed"||r["uploadStatus"]=="unknown"||state=="failed"||state=="partial"){
  // A recovery button supplies the next step. Older records have only the
  // original message, which stays intact even when it names the button.
  if(presentation==Presentation::Row&&isPage(r)&&pageRecoveryAction(r)!=RowAction::None){
   const auto reason=error["details"].toObject()["recovery"].toObject()["reason"].toString();
   if(!reason.isEmpty())message=reason;
  }
  // #2179: a failed page whose draft was shared again says so in place of its old error.
  if(isPage(r)&&page(r).value("sharedAgain").toBool())message=strings::history::status::shared_again();
  auto lead=label();lead.key=QStringLiteral("failure_lead");
  if(failure(r)==Failure::Upload&&!failedTarget.isEmpty())lead.text=strings::history::model::upload_to_failed(failedTarget);
  QList<F> facts{lead};
  // Suppress an identical adjacent fact without changing the message or inferring its meaning.
  const bool bareTextFailure=error["code"]=="text_job_failed"&&failure(r)==Failure::TextRecognition;
  if(!bareTextFailure&&!message.isEmpty()&&message!=lead.text)facts.append(state_(message,"error"));
  if(r["local"].toObject()["status"]=="saved")facts+=localCopyUnavailable(r)?unavailable:QList<F>{savedLocally()};
  return facts;
 }
 if(state=="cancelled"||op["cancelled"].toBool()||r["uploadStatus"]=="cancelled")return {state_(strings::history::status::cancelled(),"cancelled")};
 const auto uploaded=state_(strings::history::status::uploaded(),"uploaded");
 // #2436: a page whose link wasn't given out (the destination answered with plain http) says so, with the reason.
 if(r["uploadStatus"]=="uploaded"&&r["error"].toObject()["code"]=="page_link_insecure")return {uploaded,state_(strings::history::status::link_not_given_out(),"link_not_given_out")};
 if(r["uploadStatus"]=="uploaded"&&op["copyStatus"]=="failed")return {uploaded,F{strings::history::status::couldnt_copy_link(),FactRole::State,Tone::Danger,QStringLiteral("couldnt_copy_link")}};
 // The automatic copy was refused because the clipboard moved on (#473); Copy link is the way back.
 if(r["uploadStatus"]=="uploaded"&&op["copyStatus"]=="suppressed")return {uploaded,state_(strings::history::status::link_not_copied_changed(),"link_not_copied")};
 if(r["uploadStatus"]=="uploaded")return op["copyStatus"]=="copied"?QList<F>{uploaded,F{strings::history::status::shared_link(),FactRole::State,Tone::Success,QStringLiteral("shared_link")}}:QList<F>{uploaded};
 if(r["local"].toObject()["status"]=="saved"||r["uploadStatus"]=="local_only")return op["copyStatus"]=="copied"?QList<F>{savedLocally(),copied()}
  :op["copyStatus"]=="suppressed"?QList<F>{savedLocally(),state_(strings::history::status::not_copied_changed(),"not_copied_changed")}:QList<F>{savedLocally()};
 return {state_(strings::history::status::capture_complete(),"capture_complete")};
}
QList<HistoryModel::Fact> HistoryModel::subtitleFacts(int row)const{
 using F=Fact;const auto r=record(row);const auto op=shownOperation(r);
 const auto files=r["records"].toArray();bool onDevice=false;const auto where=destination(row,&onDevice);
 const auto outcomes=[](QList<F> facts){for(auto& fact:facts)fact.outcome=true;return facts;};
 if(facts_.at(row).failed)return outcomes(statusFacts(r,failure(r)==Failure::Upload&&!where.isEmpty()&&!onDevice?where:QString(),Presentation::Row));
 if(files.isEmpty()||r["kind"]=="shortenedLink")return outcomes(statusFacts(r));
 QList<F> facts{F{friendlyAction(isPage(r)?QStringLiteral("page"):op["action"].toString(r["category"].toString())),FactRole::Kind},F{fileSize(r["bytes"].toInteger()),FactRole::Size}};
 if(files.size()>1)facts.append(F{strings::history::model::files_chip(files.size()),FactRole::Count});
 // #2179: a page counts its items before its size, as everywhere else; an untitled page's name already says
 // "Album · N items", so its line starts at the size.
 if(isPage(r)){const int items=pageItemCount(r);
  if(untitledPage(r))facts.removeFirst();else if(items>0)facts.insert(1,F{itemCount(items),FactRole::Count});}if(!where.isEmpty())facts.append(F{where,FactRole::Destination});
 if(rowActive(r)||op["state"]=="cancelled"||(r["uploadStatus"]=="local_only"&&localCopyUnavailable(r)))return facts+outcomes(statusFacts(r));
 // A fact the row's status also says is an outcome.
 QSet<QString> said_;for(const auto& fact:statusFacts(r))said_.insert(fact.key);
 const auto state=[&](const QString& text,const QString& key,Tone tone=Tone::Neutral){return F{text,FactRole::State,tone,key,said_.contains(key)};};
 if(op["action"]=="scroll"&&!op["note"].toString().isEmpty())facts.append(state(op["note"].toString(),QStringLiteral("note")));
 const auto success=r["uploadStatus"]=="local_only"||op["copyStatus"]!="copied"?Tone::Neutral:Tone::Success;
 if(const auto remote=remoteState(r);!remote.isEmpty())facts.append(state(remoteStateText(r),"remote:"+remote,remote=="deletion_failed"||remote=="sharing_failed"?Tone::Danger:Tone::Neutral));
 // #2436: this item's link wasn't given out, whatever a sibling's copy did.
 else if(r["uploadStatus"]=="uploaded"&&r["error"].toObject()["code"]=="page_link_insecure")facts.append(state(strings::history::status::link_not_given_out(),QStringLiteral("link_not_given_out")));
 else if(op["copyStatus"]=="copied")facts.append(r["uploadStatus"]=="local_only"?state(strings::history::status::copied_to_clipboard(),QStringLiteral("copied_to_clipboard"),Tone::Success):state(strings::history::status::shared_link(),QStringLiteral("shared_link"),success));
 else if(op["copyStatus"]=="failed")facts.append(r["uploadStatus"]=="local_only"?state(strings::history::status::couldnt_copy_result(),QStringLiteral("couldnt_copy_result"),Tone::Danger):state(strings::history::status::couldnt_copy_link(),QStringLiteral("couldnt_copy_link"),Tone::Danger));
 else if(op["copyStatus"]=="suppressed")facts.append(r["uploadStatus"]=="local_only"?state(strings::history::status::result_not_copied(),QStringLiteral("result_not_copied")):state(strings::history::status::link_not_copied(),QStringLiteral("link_not_copied")));
 return facts;
}
QVariant HistoryModel::data(const QModelIndex& i,int role)const{
 if(!i.isValid()||i.row()<0||i.row()>=rows_.size())return {};
 const auto r=record(i.row());const auto op=shownOperation(r);
 if(role==RecordRole)return r;
 if(role==Qt::DisplayRole){const auto name=r["name"].toString();return r["mime"].toString().startsWith("image/")?QFileInfo(name).completeBaseName():name;}
 // #2079: an encrypted link says so, as its lock glyph shows. Whole sentences, said in order.
 const QString encrypted=!r["encrypted"].toBool()?QString():r["encrypt"].toObject()["keyForgotten"].toBool()?strings::history::model::key_forgotten_sentence():strings::history::model::encrypted_sentence();
 const auto sentences=[](const QStringList& said){QStringList shown;for(const auto& sentence:said)if(!sentence.isEmpty())shown.append(sentence);return shown.join(' ');};
 if(role==Qt::AccessibleTextRole)return sentences({strings::history::model::a11y_name(r["name"].toString()),isPage(r)?strings::history::model::a11y_album(pageItemCount(r)):QString(),encrypted,statusText(r)});
 if(role==Qt::ToolTipRole){const auto scope=retryScope(r);return Ui::tooltipText(r["name"].toString()+"\n"+sentences({encrypted,statusText(r)})+(scope.isEmpty()?QString():"\n"+scope));}
 // A section starts where the row's section differs from the row above's, decided by state, never by the heading.
 if(role==DayRole){if(!daySections())return QString{};return i.row()==0||sectionKey(i.row())!=sectionKey(i.row()-1)?section(i.row()):QString{};}
 if(role==SectionRole)return daySections()?section(i.row()):QString{};
 if(role==DayCountRole){if(!daySections()||facts_.at(i.row()).active)return QString{};const auto date=createdAt_.at(i.row()).date();return dayCounts_.contains(date)?itemCount(dayCounts_.value(date)+noFileRows(date)):QString{};}
 if(role==CreatedTipRole)return longTimestamp(createdAt_.at(i.row()));
 if(role==ActiveRole)return facts_.at(i.row()).active;
 if(role==FailedRole)return facts_.at(i.row()).failed;
 if(role==PrimaryActionRole)return facts_.at(i.row()).primary;
 if(role==PrimaryKindRole)return int(facts_.at(i.row()).action);
 if(role==ProgressRole)return aggregateProgress(op).percent();
 if(role==CreatedRole)return timeColumn(createdAt_.at(i.row()),!daySections());
 if(role==OutputRole)return destination(i.row());
 // The detail line: kind · size · destination · state. A failure names where
 // the upload was going, then its stored error text; live work keeps its
 // phase words. The time is a column of its own (CreatedRole).
 if(role==SubtitleRole)return joined(subtitleFacts(i.row()));
 if(role==FactsRole)return QVariant::fromValue(subtitleFacts(i.row()));
 if(role==ThumbnailRole){const auto path=r["previewPath"].toString();if(path.isEmpty())return {};if(auto* img=thumbnails_.object(path))return *img;loadThumbnail(path);}
 return {};
}
void HistoryModel::setQuery(const UiHistoryQuery& query){query_=query;query_.limit=qBound(1,query.limit,200);query_.offset=qMax(0,query.offset);++request_;queryBusy_=true;initialLoading_=false;emit busyChanged(true);beginResetModel();rows_.clear();createdAt_.clear();facts_.clear();dayLabelsFor_={};multipleDestinations_=false;records_={};total_=0;noFileRows_=0;noFileByDate_.clear();dayCounts_.clear();continued_={};countsKey_.clear();++countsRequest_;endResetModel();refresh();}
void HistoryModel::retryLoad(bool filtered){if(!rows_.isEmpty()&&!busy()){refresh();return;}if(filtered){queryBusy_=true;initialLoading_=false;}else{initialLoading_=true;queryBusy_=false;}emit busyChanged(true);refresh();}
void HistoryModel::setShowCancelled(bool show){if(showCancelled_==show)return;showCancelled_=show;if(!busy())rebuild();}
void HistoryModel::refresh(){
 if(loadInFlight_){loadPending_=true;return;}const auto seq=request_;loadInFlight_=true;
 // Show "Loading history…" only once a real initial load is dispatched (never if HistoryWindow returned early on a journal error, #3259).
 if(!hasLoadedOnce_&&!queryBusy_&&!initialLoading_){initialLoading_=true;emit busyChanged(true);}
 // Read the operation snapshot first: its ledger rows must already exist when
 // the following history snapshot runs. Reading in the opposite order could
 // briefly erase an acquiring row as its new operation became terminal.
 history_.request("operation.recent",{},this,[g=QPointer<HistoryModel>(this),seq](Error operationError,QJsonObject recent){
  if(!g)return;
  if(!operationError){g->operations_=recent["operations"].toArray();emit g->activityChanged();}
  const auto query=g->query_;
  g->history_.request("history.list",{{"limit",query.limit},{"offset",query.offset},{"search",query.search},{"category",query.category},{"mime",query.mime},{"profileId",query.profileId},{"uploadStatus",storeUploadStatus(query.uploadStatus)},{"localStatus",query.localStatus},{"remoteStatus",query.remoteStatus},{"from",query.from},{"to",query.to}},g,[g,seq,operationError](Error e,QJsonObject data){
   if(!g)return;
   g->loadInFlight_=false;const bool again=std::exchange(g->loadPending_,false);
   if(g->request_==seq){g->hasLoadedOnce_=true;if(g->queryBusy_||g->initialLoading_){g->queryBusy_=false;g->initialLoading_=false;emit g->busyChanged(false);}if(e)emit g->error(e.message);else{g->records_=data["records"].toArray();g->total_=data["total"].toInteger();g->rebuild();if(operationError)emit g->error(strings::history::model::recent_unavailable(operationError.message));}}
   if(again)g->refresh();
  });
 });
}
void HistoryModel::rebuild(){
 // #2287: one row per stored file. Several files from one upload (a file manager selection, copied files on the
 // clipboard) are several rows, as the user chose several files; a page of History is then a page of rows too.
 // Only an operation with no stored file yet (still copying or checking, or failed before storing one) has a row
 // of its own, from the recent operations.
 QList<QJsonObject> groups;QHash<QString,QList<int>> byOperation;
 // An untitled album recorded before albums were called that ("Page · 3 items") shows as "Album · 3 items".
 for(const auto& v:std::as_const(records_)){auto r=v.toObject();r["name"]=shownName(r);auto row=r;row["records"]=QJsonArray{r};const auto operation=r["operationId"].toString();if(!operation.isEmpty())byOperation[operation].append(groups.size());groups.append(row);}
 const bool specific=!query_.category.isEmpty()||!query_.mime.isEmpty()||!query_.profileId.isEmpty()||!query_.localStatus.isEmpty()||!query_.remoteStatus.isEmpty()||!query_.from.isEmpty()||!query_.to.isEmpty();
 const bool countNoFile=!specific&&query_.uploadStatus.isEmpty();
 // The ended no-file rows All items shows (allNoFileRows_) and the ones matching this query (noFileRows_/noFileByDate_).
 const auto noFileBefore=std::make_tuple(allNoFileRows_,noFileRows_,noFileByDate_);
 allNoFileRows_=0;noFileRows_=0;noFileByDate_.clear();
 for(const auto& v:operations_){const auto op=v.toObject();const auto id=op["id"].toString();
  if(byOperation.contains(id)){
   // A file of a batch also carries its own item, which its row shows while the batch runs.
   const auto items=op["items"].toArray();
   for(int index:byOperation.value(id)){auto& row=groups[index];row["operation"]=op;if(items.size()<2)continue;const auto file=row["id"].toString();
    for(const auto& item:items)if(item.toObject()["artifact"].toObject()["id"].toString()==file){row["item"]=item;break;}}
   continue;}
  const auto state=op["state"].toString();
  const bool activeOp=Operation::activeState(state);
  const bool cancelledOp=state=="cancelled"||op["cancelled"].toBool();
  const bool itemless=op["items"].toArray().isEmpty();
  const bool endedNoFile=!activeOp&&itemless&&(state=="failed"||state=="cancelled")&&(!cancelledOp||showCancelled_);
  // A cleared history stays clear. Only a live or no-file failed/cancelled capture
  // needs an activity-only row; completed captures come from the durable ledger.
  const bool uploading=query_.uploadStatus=="uploading"&&activeOp&&op["phase"]=="uploading";
  const bool showActivity=!query_.offset&&!specific&&(query_.uploadStatus.isEmpty()||uploading)&&(activeOp||(itemless&&(state=="failed"||state=="cancelled")));
  if(!endedNoFile&&!showActivity)continue;
  const auto name=noFileName(op);
  const bool matchesSearch=query_.search.isEmpty()||name.contains(query_.search,Qt::CaseInsensitive);
  if(endedNoFile){
   ++allNoFileRows_;
   if(countNoFile&&matchesSearch){++noFileRows_;++noFileByDate_[created(QJsonObject{{"created",op["created"]}}).date()];}
  }
  if(!showActivity||!matchesSearch)continue;
  groups.append(QJsonObject{{"id","operation:"+id},{"operationId",id},{"created",op["created"]},{"operation",op},{"name",name},{"records",QJsonArray{}}});
 }
 // The counts that add these rows follow them: a refusal arriving, or Include cancelled, changes no stored file (S14).
 if(noFileBefore!=std::make_tuple(allNoFileRows_,noFileRows_,noFileByDate_))QMetaObject::invokeMethod(this,[g=QPointer<HistoryModel>(this)]{if(g){if(g->rowCount())emit g->dataChanged(g->index(0),g->index(g->rowCount()-1),{DayCountRole});emit g->countsChanged();}},Qt::QueuedConnection);
 std::stable_sort(groups.begin(),groups.end(),[](const auto& a,const auto& b){if(rowActive(a)!=rowActive(b))return rowActive(a);return a["created"].toString()>b["created"].toString();});
 QList<QJsonObject> rows;QList<QDateTime> createdAt;QList<RowFacts> facts;
 for(auto group:std::as_const(groups)){const auto op=shownOperation(group);const bool cancelled=op["state"]=="cancelled"||op["cancelled"].toBool()||group["uploadStatus"]=="cancelled";if(cancelled&&!showCancelled_)continue;rows.append(group);createdAt.append(created(group));facts.append(rowFacts(group));}
 // A live operation republishes up to four times a second, usually without
 // moving anything a row is laid out from. Update such rows where they are: a
 // reset repaints every visible tile and drops a press, for one row's facts.
 QList<int> changed;bool keep=rows.size()==rows_.size();
 for(int row=0;keep&&row<rows.size();++row)if(rows[row]!=rows_[row]){const auto key=[](const QJsonObject& r){return r["id"].toString();};keep=key(rows[row])==key(rows_[row])&&rows[row]["name"]==rows_[row]["name"]&&createdAt[row]==createdAt_[row]&&facts[row]==facts_[row];changed.append(row);}
 if(keep)for(int row:changed){const auto before=data(index(row),SubtitleRole);rows_[row]=rows[row];keep=keep&&before==data(index(row),SubtitleRole);}
 const bool destinations=keep?scanDestinations():false;
 const qint64 minute=QDateTime::currentSecsSinceEpoch()/60;const bool timesMoved=std::exchange(timesMinute_,minute)!=minute;
 if(keep&&destinations==multipleDestinations_&&(!dayLabelsFor_.isValid()||dayLabelsFor_==QDate::currentDate())){
  // A row whose record is unchanged can still have become draggable (its local copy came back, #2182).
  facts_=facts;
  for(int row:changed)emit dataChanged(index(row),index(row),{RecordRole,SubtitleRole,ThumbnailRole,ProgressRole,OutputRole,Qt::ToolTipRole,Qt::AccessibleTextRole});
  // Nothing else repaints the rows that didn't change, so their ages would stop.
  if(timesMoved&&!rows_.isEmpty())emit dataChanged(index(0),index(rows_.size()-1),{CreatedRole});
  emit loaded();requestCounts();return;
 }
 // Paths queued for the old rows mustn't crowd out the ones the new rows ask for.
 for(const auto& path:std::as_const(thumbnailQueue_))thumbnailRequested_.remove(path);thumbnailQueue_.clear();
 thumbnails_.setMaxCost(thumbnailCacheCost(rows.size()));
 beginResetModel();rows_=rows;createdAt_=createdAt;facts_=facts;dayLabelsFor_={};
 multipleDestinations_=scanDestinations();endResetModel();emit loaded();requestCounts();
}
void HistoryModel::requestCounts(){
 // The page's files decide every count; live progress never does.
 QStringList key{query_.search,query_.category,query_.mime,query_.profileId,query_.uploadStatus,query_.localStatus,query_.remoteStatus,query_.from,query_.to,QString::number(query_.offset),QString::number(query_.limit),QString::number(total_),QDate::currentDate().toString(Qt::ISODate)};
 for(const auto& value:std::as_const(records_)){const auto file=value.toObject();key<<file["id"].toString()+'/'+file["uploadStatus"].toString();}
 // Totals also move when something outside this page changes (an upload into
 // another category, expiry): an operation changing state is part of the key,
 // and a count older than half a minute is asked for again on the next refresh.
 for(const auto& value:std::as_const(operations_)){const auto operation=value.toObject();key<<operation["id"].toString()+'/'+operation["state"].toString();}
 QList<QDate> dates;QDateTime first;
 for(int row=0;row<rows_.size();++row){if(facts_.at(row).active)continue;const auto date=createdAt_.at(row).date();if(!first.isValid())first=createdAt_.at(row);if(date.isValid()&&!dates.contains(date))dates.append(date);}
 // The days shown are asked for: a row that stored no file can show a day no file does (Include cancelled, S15).
 for(const auto& date:std::as_const(dates))key<<date.toString(Qt::ISODate);
 const auto joined=key.join(QChar(0x1f));if(joined==countsKey_&&countsAge_.isValid()&&countsAge_.elapsed()<30000)return;countsKey_=joined;countsAge_.start();
 QJsonArray days;if(daySections())for(const auto& date:std::as_const(dates).mid(0,64))days.append(QJsonObject{{"from",QDateTime(date,QTime(0,0)).toUTC().toString(Qt::ISODateWithMs)},{"to",QDateTime(date,QTime(23,59,59,999)).toUTC().toString(Qt::ISODateWithMs)}});
 const auto query=query_;const auto seq=++countsRequest_;
 QJsonObject params{{"search",query.search},{"category",query.category},{"mime",query.mime},{"profileId",query.profileId},{"uploadStatus",storeUploadStatus(query.uploadStatus)},{"localStatus",query.localStatus},{"remoteStatus",query.remoteStatus},{"from",query.from},{"to",query.to},{"days",days}};
 history_.request("history.counts",params,this,[g=QPointer<HistoryModel>(this),seq,dates,query,first](Error e,QJsonObject data){
  if(!g||g->countsRequest_!=seq)return;
  if(e){g->countsKey_.clear();g->categoryTotals_={};g->dayCounts_.clear();g->continued_={};g->dayLabelsFor_={};emit g->countsChanged();return;}
  g->categoryTotals_=data["categories"].toObject();g->dayCounts_.clear();const auto counts=data["days"].toArray();for(int i=0;i<counts.size()&&i<dates.size();++i)g->dayCounts_.insert(dates[i],counts[i].toInteger());
  auto finish=[g](const QDate& continued){g->continued_=continued;g->dayLabelsFor_={};if(g->rowCount())emit g->dataChanged(g->index(0),g->index(g->rowCount()-1),{DayRole,SectionRole,DayCountRole});emit g->countsChanged();};
  // Whether the first day began on an earlier page: the stored file just before this page.
  if(query.offset<=0||!first.isValid()||!g->daySections()){finish({});return;}
  g->history_.request("history.list",{{"limit",1},{"offset",query.offset-1},{"search",query.search},{"category",query.category},{"mime",query.mime},{"profileId",query.profileId},{"uploadStatus",storeUploadStatus(query.uploadStatus)},{"localStatus",query.localStatus},{"remoteStatus",query.remoteStatus},{"from",query.from},{"to",query.to}},g,[g,seq,first,finish](Error e,QJsonObject page){
   if(!g||g->countsRequest_!=seq)return;const auto before=page["records"].toArray();finish(!e&&!before.isEmpty()&&created(before.first().toObject()).date()==first.date()?first.date():QDate{});
  });
 });
}
void HistoryModel::loadThumbnail(const QString& path)const{if(thumbnailRequested_.contains(path)||thumbnailQueue_.size()>=qMax(32,rowCount()))return;thumbnailRequested_.insert(path);thumbnailQueue_.append(path);nextThumbnail();}
void HistoryModel::nextThumbnail()const{
 // One decode at a time, or as many as the preview pool runs in Unhinged mode (#1937).
 if(thumbnailsLoading_>=history_.previewWorkers()||thumbnailQueue_.isEmpty())return;
 ++thumbnailsLoading_;const auto path=thumbnailQueue_.takeFirst();const auto generation=thumbnailGeneration_;
 // Decodes of one path can overlap when it is reloaded mid-decode: only the newest lands.
 const auto ticket=++thumbnailTicket_;thumbnailTickets_[path]=ticket;auto image=std::make_shared<QImage>();
 history_.background([path,image](Error&){QFileInfo file(path);if(!file.isFile()||file.size()>8*1024*1024)return QJsonObject{};QImageReader reader(path);preparePreviewReader(reader,path);const auto s=reader.size();if(!s.isValid()||qint64(s.width())*s.height()>16000000)return QJsonObject{};reader.setScaledSize(s.scaled(360,220,Qt::KeepAspectRatio).expandedTo(QSize(1,1)));const auto length=reader.text(durationKey);*image=reader.read();if(image->depth()>32)*image=image->convertToFormat(QImage::Format_ARGB32);if(!length.isEmpty())image->setText(durationKey,length);return QJsonObject{};},const_cast<HistoryModel*>(this),[g=QPointer<HistoryModel>(const_cast<HistoryModel*>(this)),path,generation,ticket,image](Error,QJsonObject){if(!g)return;--g->thumbnailsLoading_;if(generation==g->thumbnailGeneration_&&g->thumbnailTickets_.value(path)==ticket){g->thumbnailTickets_.remove(path);g->thumbnailRequested_.remove(path);g->thumbnails_.insert(path,new QImage(*image),qMax(1,int(image->sizeInBytes()/1024)));for(int row=0;row<g->rowCount();++row)if(g->record(row)["previewPath"]==path)emit g->dataChanged(g->index(row),g->index(row),{ThumbnailRole});}g->nextThumbnail();});
}
void HistoryModel::reloadThumbnail(const QString& path){if(path.isEmpty())return;thumbnails_.remove(path);thumbnailRequested_.remove(path);thumbnailTickets_.remove(path);for(int row=0;row<rowCount();++row)if(record(row)["previewPath"]==path)emit dataChanged(index(row),index(row),{ThumbnailRole});}
void HistoryModel::releaseThumbnails(){++thumbnailGeneration_;thumbnailTickets_.clear();thumbnailQueue_.clear();thumbnailRequested_.clear();thumbnails_.clear();}
}
