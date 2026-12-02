#include "PageService.h"
#include "core/Log.h"
#include "client/SessionProtocol.h"
#include "core/UploadNaming.h"
#include "encrypt/PageBundle.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QSaveFile>
#include <QTimer>
#include <algorithm>
namespace putgd {
namespace {
bool fields(const QJsonObject& object,const QStringList& required,const QStringList& optional={}) {
 for(auto it=object.begin();it!=object.end();++it)if(!required.contains(it.key())&&!optional.contains(it.key()))return false;
 for(const auto& key:required)if(!object.contains(key))return false;
 return true;
}
Error invalid() {return {"invalid_request","Invalid request fields or parameter types",{}};}
Error draftBusy() {return {"page_draft_busy","The page draft is being shared. Wait a moment, then try again.",{}};}
// One row's source, found without hashing: the page job checks every size and SHA-256 while it reads.
struct Resolved {OperationService::PageSource source;QString reason;bool ineligible=false;QJsonObject record;QStringList operations;};
class Sources {
public:
 Sources(const QString& database,QSet<QString> active,Settings settings):store_(database),active_(std::move(active)),settings_(std::move(settings)) {}
 HistoryStore& store() {return store_;}
 const Operation& operation(const QString& id) {
  if(!operations_.contains(id)){Error ignored;operations_.insert(id,store_.operation(id,&ignored));}
  return operations_[id];
 }
 Resolved resolve(const QJsonObject& row) {
  Resolved out;const auto id=row.value("historyId").toString();const auto expected=row.value("sha256").toString();
  Error missing;if(id.isEmpty())missing={"history_not_found","History record not found",{}};else out.record=store_.detail(id,&missing);
  auto& source=out.source;source.historyId=id;source.caption=row.value("caption").toString();
  source.name=row.value("name").toString();source.type=row.value("type").toString();source.sha256=expected;source.bytes=qint64(row.value("bytes").toDouble());
  // Edit as new page: the page's own copy of this item first. A covered copy is the only source of a redacted item:
  // when it's gone the row has no copy, and the original never comes back in its place.
  if(const auto pageId=row.value("pageSource").toString();!pageId.isEmpty()){
   source.pageSource=pageId;
   Error ignored;const auto page=store_.detail(pageId,&ignored);const auto pageOperation=page.value("operationId").toString();
   if(!pageOperation.isEmpty()){
    out.operations.append(pageOperation);
    const auto& op=operation(pageOperation);bool matched=false;
    for(const auto& item:op.items){
     const auto entries=item.page.value("items").toArray();const auto shown=item.page.value("manifest").toObject().value("items").toArray();
     for(qsizetype k=0;k<entries.size();++k){
      const auto entry=entries[k].toObject();
      if((!id.isEmpty()&&entry.value("historyId").toString()!=id)||entry.value("sha256").toString()!=expected)continue;
      matched=true;
      const auto bytes=qint64(entry.value("bytes").toDouble());
      const auto found=[&](const QString& path,qint64 offset){
       // Either way the new page copies these bytes into its own folder (a whole kept file is a slice at 0).
       source.path=path;source.offset=offset<0?0:offset;source.bytes=bytes;source.operationId=pageOperation;
       source.covered=entry.value("covered").toBool();
       if(source.name.isEmpty())source.name=entry.value("name").toString();if(source.type.isEmpty())source.type=entry.value("type").toString();
       source.video=source.type.startsWith("video/");
      };
      // 1. The page's own retained bundle, sliced by the manifest's sizes: no key and no decryption, and it holds
      //    exactly what the page showed (a redacted item's covered bytes).
      if(const auto slice=bundleSlice(item,shown,k);slice>=0){found(item.artifact.path,slice);return out;}
      // 2. The copy the page kept in its own folder (a covered item's redacted copy).
      if(const auto path=entry.value("path").toString();!path.isEmpty()&&QFileInfo(path).size()==bytes){found(path,-1);return out;}
      // A redacted item has no other source: its original never comes back in its place.
      if(entry.value("covered").toBool()){out.reason="covered_gone";return out;}
      // 3. The item's own sources, below, only when they are still the bytes the page held.
      break;
     }
    }
    // A row that names this page's item with other bytes (or none) than the page held: when the page held that item
    // redacted, there is no copy, whatever the row says. Its original never stands in for it.
    if(!matched&&!id.isEmpty())for(const auto& item:op.items)for(const auto& value:item.page.value("items").toArray())
     if(value.toObject().value("historyId").toString()==id&&value.toObject().value("covered").toBool()){out.reason="covered_gone";return out;}
   }
  }
  if(missing){out.reason="history_removed";return out;}
  const auto& record=out.record;
  if(record.value("mime").toString()==QLatin1String(OperationService::pageMime)){out.reason="page";out.ineligible=true;return out;}
  const auto operationId=record.value("operationId").toString();out.operations.append(operationId);
  if(active_.contains(operationId)||QStringList{"uploading"}.contains(record.value("uploadStatus").toString())){out.reason="running";out.ineligible=true;return out;}
  const auto sha=record.value("sha256").toString();const auto bytes=qint64(record.value("bytes").toDouble());
  if(sha.isEmpty()){out.reason="no_file";out.ineligible=true;return out;}
  // A row that came from a page must still be the bytes the page held (a redacted item's original never is).
  if(!expected.isEmpty()&&expected!=sha){out.reason="covered_gone";return out;}
  source.operationId=operationId;source.sha256=sha;source.bytes=bytes;source.type=record.value("mime").toString();
  if(source.name.isEmpty())source.name=PageService::pageName(record,settings_);
  source.video=source.type.startsWith("video/");
  const auto& op=operation(operationId);
  for(const auto& item:op.items){
   if(item.artifact.id!=id)continue;
   if(!item.artifact.path.isEmpty()&&QFileInfo(item.artifact.path).size()==bytes&&item.artifact.sha256==sha){source.path=item.artifact.path;return out;}
   if(item.local.status=="saved"){
    const QFileInfo local(item.local.path);
    if(local.isFile()&&local.size()==bytes){source.path=item.local.path;return out;}
    out.reason=local.exists()?QStringLiteral("local_changed"):QStringLiteral("local_moved");return out;
   }
  }
  out.reason="cleaned_up";return out;
 }
private:
 // Where item k's bytes start in a page's retained bundle (4 + manifest + the items before it), or -1 when the
 // bundle is gone or doesn't add up to its manifest. Reads 4 bytes; the SHA-256 is checked when the slice is copied.
 static qint64 bundleSlice(const OperationItem& item,const QJsonArray& shown,qsizetype k) {
  if(item.page.value("file").toObject().isEmpty()||item.artifact.path.isEmpty()||k>=shown.size())return -1;
  QFile bundle(item.artifact.path);if(!bundle.open(QIODevice::ReadOnly)||bundle.size()!=item.artifact.bytes)return -1;
  // The format's own reader: the manifest's exact bytes and rules, and sizes that fill the bundle exactly.
  encrypt::PageManifest manifest;if(encrypt::readPageBundleHead(bundle,bundle.size(),manifest)||manifest.items.size()!=shown.size())return -1;
  qint64 offset=bundle.pos();
  for(qsizetype j=0;j<k;++j)offset+=manifest.items[j].size;
  return manifest.items[k].size==qint64(shown[k].toObject().value("size").toDouble())?offset:-1;
 }
 HistoryStore store_;QSet<QString> active_;Settings settings_;QHash<QString,Operation> operations_;
};
QString unavailableMessage(int index,const QString& name,const QString& reason) {
 const auto item=QStringLiteral("Item %1 (%2)").arg(index+1).arg(name);
 if(reason=="cleaned_up")return item+QStringLiteral(" has no copy left on this computer. put.gd keeps uploaded files for a limited time unless Keep a local copy is on, and can't download them back.");
 if(reason=="local_moved")return item+QStringLiteral(" has no copy left: its local copy moved.");
 if(reason=="local_changed")return item+QStringLiteral(" has no copy left: its local copy changed.");
 if(reason=="covered_gone")return item+QStringLiteral(" has no copy left: the redacted copy the page held is gone.");
 return item+QStringLiteral(" is no longer in History.");
}
QString ineligibleMessage(int index,const QString& name,const QString& reason) {
 const auto item=QStringLiteral("Item %1 (%2)").arg(index+1).arg(name);
 if(reason=="page")return item+QStringLiteral(" is a page. Pages can't go on a page.");
 if(reason=="running")return item+QStringLiteral(" is still uploading. Wait for it to finish.");
 return item+QStringLiteral(" has no file.");
}
QJsonObject sourceJson(const OperationService::PageSource& s) {
 QJsonObject out{{"historyId",s.historyId},{"operationId",s.operationId},{"path",s.path},{"sha256",s.sha256},{"name",s.name},{"type",s.type},{"caption",s.caption},{"bytes",double(s.bytes)},{"video",s.video},{"covered",s.covered},{"offset",double(s.offset)}};
 if(!s.pageSource.isEmpty())out["pageSource"]=s.pageSource;if(!s.coveredPath.isEmpty())out["coveredPath"]=s.coveredPath;
 return out;
}
OperationService::PageSource sourceFrom(const QJsonObject& o) {
 OperationService::PageSource s;s.historyId=o.value("historyId").toString();s.operationId=o.value("operationId").toString();s.path=o.value("path").toString();s.sha256=o.value("sha256").toString();
 s.name=o.value("name").toString();s.type=o.value("type").toString();s.caption=o.value("caption").toString();s.bytes=qint64(o.value("bytes").toDouble());s.offset=qint64(o.value("offset").toDouble(-1));s.video=o.value("video").toBool();s.covered=o.value("covered").toBool();
 s.pageSource=o.value("pageSource").toString();s.coveredPath=o.value("coveredPath").toString();return s;
}
}
PageService::PageService(OperationService& operations,QObject* parent):QObject(parent),operations_(operations),path_(QFileInfo(operations.databasePath()).absolutePath()+"/page-draft.json") {
 load();
 operations_.setPageDraftReturn([this](const QJsonObject& draft){
  // A draft comes back only into an empty composer: a newer draft with items or a typed title keeps its place, and
  // the page's History row keeps the returned one behind Edit page.
  if(!empty()||draft.value("rows").toArray().isEmpty())return false;
  // Only a draft that was saved comes back; otherwise it stays on the page's History row (Edit page). Saved once:
  // what is on disk and what the resident holds are the same draft (#2179 cubic).
  operations_.beginPinning();const auto stamped=withRowIds(draft,rowIdsOf(draft_));
  if(persist(stamped,revision_+1)){operations_.endPinning();return false;}
  draft_=stamped;++revision_;emit draftChanged(revision_);
  repin([this]{operations_.endPinning();});
  if(activate_)activate_(QStringLiteral("page:returned"));
  return true;
 },[this]{return empty();});
 // The draft's sources are pinned once the journal can say which operations hold them.
 // A draft read back at startup holds cleanup off the same way until its pins are taken.
 if(!draft_.value("rows").toArray().isEmpty()){operations_.beginPinning();startupPinning_=true;}
 // At initialization the current draft, whenever it was written (even before), holds cleanup off until pinned.
 const auto pinStartup=[this]{
  if(!startupPinning_&&!draft_.value("rows").toArray().isEmpty()){operations_.beginPinning();startupPinning_=true;}
  repin([this]{if(std::exchange(startupPinning_,false))operations_.endPinning();});
 };
 connect(&operations_,&OperationService::initialized,this,pinStartup);
 if(operations_.ready())pinStartup();
}
QString PageService::rowSource(const QJsonObject& row) {
 // A row kept from an earlier page without a History item of its own is that page's copy: the page names it.
 const auto history=row.value("historyId").toString();
 return (history.isEmpty()?QStringLiteral("page:")+row.value("pageSource").toString():history)+QLatin1Char('|')+row.value("sha256").toString();
}
QHash<QString,QString> PageService::rowIdsOf(const QJsonObject& draft) {
 QHash<QString,QString> out;for(const auto& v:draft.value("rows").toArray()){const auto row=v.toObject();const auto id=row.value("rowId").toString();if(!id.isEmpty())out.insert(id,rowSource(row));}return out;
}
QJsonObject PageService::withRowIds(QJsonObject draft,const QHash<QString,QString>& allowed,bool* assigned) {
 auto rows=draft.value("rows").toArray();QSet<QString> used;bool any=false;
 for(qsizetype i=0;i<rows.size();++i){
  auto row=rows[i].toObject();const auto id=row.value("rowId").toString();
  if(!id.isEmpty()&&!used.contains(id)&&!retired_.contains(id)&&allowed.contains(id)&&allowed.value(id)==rowSource(row)){used.insert(id);continue;}
  QString made;do made=QStringLiteral("r%1").arg(nextRowId_++);while(used.contains(made));
  row["rowId"]=made;used.insert(made);rows[i]=row;any=true;
 }
 if(any)draft["rows"]=rows;if(assigned)*assigned=any;return draft;
}
QString PageService::pageName(const QJsonObject& record,const Settings& settings) {
 QString name;
 // An encrypted upload went out under a random .html name: the item's own name is the one a page shows.
 if(!record.value("encrypted").toBool()&&record.value("uploadStatus").toString()=="uploaded")name=record.value("candidate").toString();
 if(name.isEmpty()){
  Artifact artifact;artifact.id=record.value("id").toString();artifact.name=record.value("name").toString();artifact.mime=record.value("mime").toString();
  artifact.category=record.value("category").toString();artifact.bytes=qint64(record.value("bytes").toDouble());artifact.namingPrepared=record.value("namingPrepared").toBool();
  name=UploadNaming::candidate(artifact,settings.namingMode,false,255,settings.randomName);
  if(name.isEmpty())name=artifact.name;
 }
 name=encrypt::pageItemName(name);
 return name.isEmpty()?QStringLiteral("item"):name;
}
void PageService::load() {
 QFile file(path_);if(!file.open(QIODevice::ReadOnly))return;
 const auto saved=QJsonDocument::fromJson(file.read(4*1024*1024)).object();
 revision_=qint64(saved.value("revision").toDouble());
 const auto draft=saved.value("draft").toObject();
 // The counter never goes back below a number it gave out (a draft saved before it was kept: past every rN in it).
 nextRowId_=std::max<qint64>(1,qint64(saved.value("nextRowId").toDouble()));
 for(const auto& id:saved.value("retiredRowIds").toArray())retired_<<id.toString();
 for(const auto& v:draft.value("rows").toArray()){const auto id=v.toObject().value("rowId").toString();bool ok=false;const auto n=id.mid(1).toLongLong(&ok);if(id.startsWith('r')&&ok&&n>=nextRowId_)nextRowId_=n+1;}
 // A draft saved before rows had rowIds gets them now, and keeps them (saved again).
 if(!draft.isEmpty()&&!validateDraft(draft)){bool assigned=false;draft_=withRowIds(draft,rowIdsOf(draft),&assigned);if(assigned&&persist(draft_,revision_))logging::warning(logOperation(),"Page draft row IDs not saved",{{"path",path_}});}
 else if(!draft.isEmpty())logging::warning(logOperation(),"Page draft not read",{{"path",path_}});
}
Error PageService::persist(const QJsonObject& draft,qint64 revision) const {
 QSaveFile file(path_);
 if(!file.open(QIODevice::WriteOnly)||!file.setPermissions(QFile::ReadOwner|QFile::WriteOwner)||file.write(QJsonDocument(QJsonObject{{"revision",double(revision)},{"draft",draft},{"nextRowId",double(nextRowId_)},{"retiredRowIds",QJsonArray::fromStringList(retired_)}}).toJson(QJsonDocument::Compact))<0||!file.commit()){
  logging::warning(logOperation(),"Page draft not saved",{{"path",path_}});
  return {"history_io","Couldn't save the page draft. Check free disk space and try again.",{}};
 }
 return {};
}
void PageService::replace(const QJsonObject& given,std::function<void(Error,qint64)> done,bool retire) {
 // The rows the draft holds keep their rowIds; Edit page of a page keeps the ones that page's draft had.
 auto allowed=rowIdsOf(draft_);
 if(given.value("editKind").toString()=="edit"){const auto page=inspected_.value(given.value("fromPage").toString());for(auto it=page.cbegin();it!=page.cend();++it)if(!allowed.contains(it.key()))allowed.insert(it.key(),*it);}
 const auto draft=withRowIds(given,allowed);
 // Rows this change takes out retire their rowIds (written with the draft below); on a failed save nothing changes.
 const auto before=retired_;
 if(retire){const auto kept=rowIdsOf(draft);for(const auto& id:rowIdsOf(draft_).keys())if(!kept.contains(id)&&!retired_.contains(id))retired_<<id;
}
 // From before the draft is written until its pins are taken, cleanup removes nothing (#2179 Sol P6).
 operations_.beginPinning();
 // Saved first: a draft that isn't on disk would come back as the old one after a restart.
 if(auto error=persist(draft,revision_+1)){retired_=before;operations_.endPinning();if(done)done(error,revision_);return;}
 draft_=draft;++revision_;emit draftChanged(revision_);
 // The change is acknowledged once its sources are pinned, so cleanup can't take them in between.
 repin([this,done,committed=revision_]{operations_.endPinning();if(done)done({},committed);});
}
void PageService::repin(std::function<void()> done) {
 const auto generation=++pinGeneration_;
 if(!operations_.ready()){if(done)done();return;}
 const auto rows=draft_.value("rows").toArray();
 if(rows.isEmpty()){operations_.unpinSources(draftPins_);draftPins_.clear();if(std::exchange(pinsUnknown_,false))operations_.endPinning();if(done)done();return;}
 // The new set is pinned before the old one is released, so rows kept across a change stay pinned throughout.
 const auto database=operations_.databasePath();
 operations_.background([database,rows,gate=repinGateForTesting_](Error& e){
  if(gate){gate(e);if(e)return QJsonObject{};}
  HistoryStore store(database);QJsonArray ids;
  for(const auto& value:rows){const auto row=value.toObject();
   for(const auto& key:{"historyId","pageSource"}){const auto id=row.value(key).toString();if(id.isEmpty())continue;
    // An item no longer in History holds nothing; any other failed read leaves the draft's sources unknown.
    Error lookup;const auto operation=store.detail(id,&lookup).value("operationId").toString();if(lookup&&lookup.code!="history_not_found"){e=lookup;return QJsonObject{};}
    if(!operation.isEmpty()&&!ids.contains(operation))ids.append(operation);}}
  return QJsonObject{{"operations",ids}};
 },[this,generation,done](Error error,QJsonObject result){
  // A newer change pins its own set; this one only answers.
  if(generation==pinGeneration_&&error){
   // The draft's sources couldn't be read: its earlier pins stay, and cleanup removes nothing until a later change
   // pins them, so it never deletes what the saved draft still holds (#2179 cubic).
   logging::warning(logOperation(),"Page draft sources not pinned",{{"error",logging::errorFields(error)}});
   if(!std::exchange(pinsUnknown_,true))operations_.beginPinning();
   // Looked up again on its own, sooner at first, then at most once a minute, so cleanup comes back without another
   // change to the draft; the hold stays until a lookup succeeds.
   QTimer::singleShot(repinRetryMs_,this,[this,generation]{if(pinsUnknown_&&generation==pinGeneration_)repin();});
   repinRetryMs_=std::min(repinRetryMs_*2,60000);
  }else if(generation==pinGeneration_){
   QStringList pins;for(const auto& id:result.value("operations").toArray())pins.append(id.toString());
   operations_.pinSources(pins);operations_.unpinSources(draftPins_);draftPins_=pins;
   if(std::exchange(pinsUnknown_,false))operations_.endPinning();
   repinRetryMs_=500;
  }
  if(done)done();
 });
}
Error PageService::validateDraft(const QJsonObject& draft) {
 if(!fields(draft,{},{"title","profileId","encrypt","rows","fromPage","editKind"}))return invalid();
 const auto title=draft.value("title");
 if(draft.contains("title")&&(!title.isString()||title.toString().size()>maximumTitle||title.toString().contains('\n')||title.toString().contains('\r')))return invalid();
 for(const auto* key:{"profileId","fromPage"})if(draft.contains(key)&&(!draft.value(key).isString()||draft.value(key).toString().size()>128))return invalid();
 if(draft.contains("encrypt")&&!draft.value("encrypt").isNull()&&!draft.value("encrypt").isBool())return invalid();
 if(draft.contains("editKind")&&!QStringList{"","edit","editAsNew"}.contains(draft.value("editKind").toString()))return invalid();
 if(draft.contains("editKind")&&!draft.value("editKind").isString())return invalid();
 if(draft.contains("rows")&&!draft.value("rows").isArray())return invalid();
 const auto rows=draft.value("rows").toArray();if(rows.size()>maximumItems)return invalid();
 for(const auto& value:rows){
  if(!value.isObject())return invalid();const auto row=value.toObject();
  if(!fields(row,{"historyId"},{"caption","name","type","bytes","sha256","pageSource","rowId"}))return invalid();
  if(row.contains("rowId")&&(!row.value("rowId").isString()||row.value("rowId").toString().size()>64))return invalid();
  // A row from a page's manifest whose item page.inspect couldn't name has an empty History ID and its page.
  if(!row.value("historyId").isString()||row.value("historyId").toString().size()>128)return invalid();
  if(row.value("historyId").toString().isEmpty()&&(row.value("pageSource").toString().isEmpty()||row.value("sha256").toString().isEmpty()))return invalid();
  if(row.contains("caption")&&(!row.value("caption").isString()||row.value("caption").toString().size()>maximumCaption))return invalid();
  for(const auto* key:{"name","type","sha256","pageSource"})if(row.contains(key)&&(!row.value(key).isString()||row.value(key).toString().size()>256))return invalid();
  if(row.contains("bytes")&&(!row.value("bytes").isDouble()||row.value("bytes").toDouble()<0))return invalid();
 }
 return {};
}
void PageService::answerDraft(QJsonObject extra,JsonReply reply) {
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
 const auto rows=draft_.value("rows").toArray();const auto database=operations_.databasePath();
 const auto activeIds=operations_.activeOperationIds();const auto active=QSet<QString>(activeIds.cbegin(),activeIds.cend());const auto settings=operations_.settingsSnapshot();
 const auto revision=revision_;const auto draft=draft_;
 extra["destinations"]=operations_.pageDestinations();extra["defaultProfileId"]=operations_.defaultProfileId();
 operations_.background([database,rows,active,settings](Error&){
  Sources sources(database,active,settings);QJsonArray resolved;
  for(const auto& value:rows){
   const auto row=value.toObject();const auto found=sources.resolve(row);const auto& record=found.record;
   QJsonObject out{{"available",found.reason.isEmpty()},{"uploadedName",found.source.name.isEmpty()?row.value("name").toString():found.source.name}};
   if(!found.reason.isEmpty())out["reason"]=found.reason;
   // A row the page holds redacted never shows the original's preview: the window draws a placeholder.
   if(const auto preview=record.value("previewPath").toString();!found.source.covered&&found.reason!="covered_gone"&&!preview.isEmpty()&&QFileInfo::exists(preview))out["previewPath"]=preview;
   out["encryptedSource"]=record.value("encrypted").toBool();
   out["protonSource"]=record.value("receipt").toObject().value("destination").toObject().value("providerId").toString()=="proton-drive";
   out["isVideo"]=(found.source.type.isEmpty()?row.value("type").toString():found.source.type).startsWith("video/");
   resolved.append(out);
  }
  return QJsonObject{{"rows",resolved}};
 },[reply,extra,revision,draft](Error e,QJsonObject result) mutable {
  if(e){reply(e,{});return;}
  extra["revision"]=double(revision);extra["draft"]=draft;extra["rows"]=result.value("rows").toArray();reply({},extra);
 });
}
void PageService::draft(const QString& action,const QJsonObject& params,JsonReply reply) {
 if(action=="get"){answerDraft({},std::move(reply));return;}
 // From the share's revision check until it is admitted or refused, the draft holds still: a change is refused, and the
 // caller tries again once the share settled (Sol S29).
 if(sharingDraft_){reply(draftBusy(),{});return;}
 const auto draft=params.value("draft").toObject();
 if(action=="set")if(auto error=validateDraft(draft)){reply(error,{});return;}
 // A change based on an older draft is refused with the current draft's whole answer, so the window can rebase on it.
 // Discard checks it too when it names one, so a stale window never clears a draft it hasn't seen.
 // expectRevision is the same check under its documented name (#2179 round 6); a caller that sends neither keeps
 // the old behaviour (discard without one empties whatever the draft is).
 const auto expected=params.contains("expectRevision")?params.value("expectRevision"):params.value("revision");
 if((action=="set"||params.contains("revision")||params.contains("expectRevision"))&&qint64(expected.toDouble())!=revision_){answerDraft({},[reply](Error e,QJsonObject current){if(e){reply(e,{});return;}reply({"page_draft_conflict","The page draft changed since it was read. Read it again, then make the change.",{{"revision",current.value("revision")},{"current",current}}},{});});return;}
 if(action=="discard"){replace({},[this,reply](Error e,qint64 committed){if(e){reply(e,{});return;}
  // Answered with exactly what this change committed; one that another writer replaced meanwhile is a conflict.
  if(committed!=revision_){answerDraft({},[reply](Error e,QJsonObject current){if(e){reply(e,{});return;}reply({"page_draft_conflict","The page draft changed since it was read. Read it again, then make the change.",{{"revision",current.value("revision")},{"current",current}}},{});});return;}
  reply({},{{"revision",double(committed)}});});return;}
 replace(draft,[this,reply](Error e,qint64 committed){if(e){reply(e,{});return;}
  // Answered with exactly what this change committed; one that another writer replaced meanwhile is a conflict.
  if(committed!=revision_){answerDraft({},[reply](Error e,QJsonObject current){if(e){reply(e,{});return;}reply({"page_draft_conflict","The page draft changed since it was read. Read it again, then make the change.",{{"revision",current.value("revision")},{"current",current}}},{});});return;}
  answerDraft({},reply);});
}
void PageService::addToDraft(const QStringList& ids,JsonReply reply) {
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
 if(sharingDraft_){reply(draftBusy(),{});return;}
 const auto database=operations_.databasePath();const auto settings=operations_.settingsSnapshot();
 const auto activeIds=operations_.activeOperationIds();const auto active=QSet<QString>(activeIds.cbegin(),activeIds.cend());
 operations_.background([database,ids,active,settings](Error&){
  Sources sources(database,active,settings);
  struct Entry {QString created;int place=0,order=0;QJsonObject row;QString reason,name,id;};
  QList<Entry> entries;
  for(int order=0;order<ids.size();++order){
   Entry entry;entry.id=ids[order];entry.order=order;
   const auto found=sources.resolve({{"historyId",ids[order]}});
   entry.created=found.record.value("created").toString();entry.reason=found.reason;
   entry.name=found.source.name.isEmpty()?found.record.value("name").toString():found.source.name;
   const auto& op=sources.operation(found.record.value("operationId").toString());
   for(int index=0;index<op.items.size();++index)if(op.items[index].artifact.id==ids[order])entry.place=index;
   if(found.reason.isEmpty())entry.row={{"historyId",ids[order]},{"caption",""},{"name",found.source.name},{"type",found.source.type},{"bytes",double(found.source.bytes)},{"sha256",found.source.sha256}};
   entries.append(entry);
  }
  // Capture order, oldest first; files within a row in their own order.
  std::stable_sort(entries.begin(),entries.end(),[](const Entry& a,const Entry& b){return a.created!=b.created?a.created<b.created:a.place!=b.place?a.place<b.place:a.order<b.order;});
  QJsonArray rows,leftOut;
  for(const auto& entry:entries){if(entry.reason.isEmpty())rows.append(entry.row);else leftOut.append(QJsonObject{{"historyId",entry.id},{"name",entry.name},{"reason",entry.reason}});}
  return QJsonObject{{"rows",rows},{"leftOut",leftOut}};
 },[this,reply](Error e,QJsonObject result){
  if(e){reply(e,{});return;}
  // A share that began while the items were looked up holds the draft (Sol S29).
  if(sharingDraft_){reply(draftBusy(),{});return;}
  auto draft=draft_;auto rows=draft.value("rows").toArray();QJsonArray overLimit;int added=0;
  for(const auto& value:result.value("rows").toArray()){
   if(rows.size()>=maximumItems){const auto row=value.toObject();overLimit.append(QJsonObject{{"historyId",row.value("historyId")},{"name",row.value("name")}});continue;}
   rows.append(value);++added;
  }
  const QJsonObject extra{{"added",added},{"leftOut",result.value("leftOut").toArray()},{"overLimit",overLimit}};
  if(!added){answerDraft(extra,reply);return;}
  draft["rows"]=rows;replace(draft,[this,extra,reply](Error e,qint64 committed){if(e){reply(e,{});return;}
   if(committed!=revision_){answerDraft({},[reply](Error e,QJsonObject current){if(e){reply(e,{});return;}reply({"page_draft_conflict","The page draft changed while the items were added. Check it, then add them again.",{{"revision",current.value("revision")},{"current",current}}},{});});return;}
   answerDraft(extra,reply);});
 });
}
void PageService::inspect(const QString& id,JsonReply reply) {
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
 const auto database=operations_.databasePath();
 operations_.background([database,id](Error& e){
  HistoryStore store(database);const auto record=store.detail(id,&e);if(e)return QJsonObject{};
  if(record.value("mime").toString()!=QLatin1String(OperationService::pageMime)){e={"history_not_page","This History entry isn't a page.",{{"historyId",id}}};return QJsonObject{};}
  const auto page=record.value("page").toObject();const auto manifest=page.value("manifest").toObject();
  const auto shown=manifest.value("items").toArray();const auto sources=page.value("items").toArray();
  // The draft the page was admitted from is private to its operation (History's record doesn't carry it).
  QJsonObject admitted;{Error ignored;const auto op=store.operation(record.value("operationId").toString(),&ignored);for(const auto& item:op.items)if(item.artifact.id==id)admitted=item.page.value("draft").toObject();}
  QJsonArray items;
  for(qsizetype i=0;i<shown.size();++i){
   const auto entry=shown[i].toObject();const auto source=sources.at(i).toObject();
   QJsonObject item{{"name",entry.value("name")},{"type",entry.value("type")},{"size",entry.value("size")},{"sha256",source.value("sha256")},{"caption",entry.value("caption")}};
   if(const auto history=source.value("historyId").toString();!history.isEmpty())item["historyId"]=history;
   // The rowId the row had in the draft this page was shared from: Edit page keeps it (Sol S28).
   // Only for the same source: a covered copy the page holds instead of the original (or other bytes than the draft
   // named) is another row, so it gets a new rowId.
   if(const auto row=admitted.value("rows").toArray().at(i).toObject();!row.value("rowId").toString().isEmpty()&&row.value("historyId").toString()==source.value("historyId").toString()
      &&!source.value("covered").toBool()&&(row.value("sha256").toString().isEmpty()||row.value("sha256").toString()==source.value("sha256").toString()))item["rowId"]=row.value("rowId");
   items.append(item);
  }
  QJsonObject out{{"title",manifest.value("title").toString()},{"items",items},{"encrypted",page.value("encrypted").toBool()},{"contentBytes",page.value("contentBytes")}};
  out["pageBytes"]=page.contains("pageBytes")?page.value("pageBytes"):QJsonValue(QJsonValue::Null);
  // The Encrypt choice the page was shared with, built or not: Edit page opens with it.
  out["encryptRequested"]=page.value("encryptRequested").toBool(page.value("encrypted").toBool());
  return out;
 },[this,id,reply](Error e,QJsonObject out){
  // Remembered for Edit page's set: those rowIds, on the same sources, are this page's rows coming back.
  if(!e){QHash<QString,QString> ids;for(const auto& v:out.value("items").toArray()){const auto item=v.toObject();if(item.contains("rowId"))ids.insert(item.value("rowId").toString(),rowSource(item));}
   if(inspected_.size()>64)inspected_.clear();inspected_.insert(id,ids);}
  reply(e,out);
 });
}
void PageService::share(const QJsonObject& params,JsonReply reply) {
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
 // A page that starts while automatic cleanup runs stops it and waits, as Retry does.
 auto started=std::make_shared<QElapsedTimer>();started->start();
 operations_.afterAutomaticCleanup([guarded=QPointer<PageService>(this),params,reply,started]{if(guarded)guarded->admit(params,reply,started);else reply({"cancelled","put.gd is shutting down.",{}},{});});
}
void PageService::admit(const QJsonObject& params,JsonReply given,std::shared_ptr<QElapsedTimer> started) {
 const bool fromDraft=params.value("fromDraft").toBool();
 // One share of the draft at a time: two at once (an agent's and the window's) would both pass admission on the same
 // revision and make two pages. The reservation ends with the answer, whichever it is.
 if(fromDraft&&sharingDraft_){given({"operation_busy","This page draft is already being shared. Wait a moment, then check it.",{}},{});return;}
 if(fromDraft)sharingDraft_=true;
 // Answered once. A lookup of the items that stalls (a source on a dead mount) is abandoned at the deadline: the draft
 // is free again, the caller hears why, and the late result admits nothing (Sol S33).
 struct Admission {bool settled=false,abandoned=false,looked=false;};auto state=std::make_shared<Admission>();
 JsonReply reply([this,given,fromDraft,state](Error e,QJsonObject r){if(std::exchange(state->settled,true))return;if(fromDraft)sharingDraft_=false;given(e,r);});
 QJsonArray rows;QJsonObject draftAtAdmission;QString title=params.value("title").toString();QString profileId=params.value("profileId").toString();QJsonValue choice=QJsonValue::Null;
 if(params.contains("encrypt"))choice=params.value("encrypt").toObject().value("enabled").toBool();
 if(fromDraft){
  // The window names the revision it showed: a draft changed since then (by an agent or History) is not shared,
  // so a page never holds content the person didn't look at.
  // expectRevision (#2179 round 6) or the older name revision: the draft must still be exactly what the caller saw.
  const auto expected=params.contains("expectRevision")?params.value("expectRevision"):params.value("revision");
  if((params.contains("expectRevision")||params.contains("revision"))&&expected.toInteger(-1)!=revision_){answerDraft({},[reply](Error e,QJsonObject current){if(e){reply(e,{});return;}reply({"page_draft_conflict","The page draft changed since it was read. Check it, then share again.",{{"revision",current.value("revision")},{"current",current}}},{});});return;}
  // The draft as it was checked: the share and its stored draft are this copy, not one read again later.
  draftAtAdmission=draft_;rows=draftAtAdmission.value("rows").toArray();
  if(rows.isEmpty()){reply({"page_draft_empty","The page draft has no items. Add items from History first.",{}},{});return;}
  if(!params.contains("title"))title=draft_.value("title").toString();
  if(profileId.isEmpty())profileId=draft_.value("profileId").toString();
  if(!params.contains("encrypt"))choice=draft_.value("encrypt");
 } else for(const auto& value:params.value("items").toArray()){const auto item=value.toObject();rows.append(QJsonObject{{"historyId",item.value("historyId")},{"caption",item.value("caption").toString()}});}
 if(profileId.isEmpty())profileId=operations_.defaultProfileId();
 const auto passphrase=params.value("encrypt").toObject().value("passphrase").toString();
 const auto sensitive=params.value("sensitiveText").toString(fromDraft?QStringLiteral("prompt"):QStringLiteral("report"));
 const auto startRevision=revision_;const bool cleanupAtStart=operations_.manualCleanupRunning();
 const auto database=operations_.databasePath();const auto settings=operations_.settingsSnapshot();
 const auto activeIds=operations_.activeOperationIds();const auto active=QSet<QString>(activeIds.cbegin(),activeIds.cend());
 auto found=std::make_shared<QJsonArray>();
 // The deadline runs over the item lookup only (a stale revision or an empty draft has already answered), and counts
 // from when the request arrived, so the caller hears page_share_timeout before its own request deadline.
 {const qint64 budget=admissionDeadlineMs_>0?admissionDeadlineMs_:pageShareReplyMs-5000;const auto left=std::max<qint64>(0,budget-(started?started->elapsed():0));
  QTimer::singleShot(int(left),this,[state,reply]{
   if(state->settled||state->looked)return;state->abandoned=true;
   reply({"page_share_timeout","Checking the page's items took too long, so nothing was shared. A drive holding one of them may be disconnected. Try again.",{}},{});});}
 operations_.background([database,rows,active,settings,found,gate=admissionGateForTesting_](Error& e){
  if(gate)gate();
  Sources sources(database,active,settings);
  for(int index=0;index<rows.size();++index){
   const auto row=rows[index].toObject();const auto resolved=sources.resolve(row);
   const auto name=resolved.source.name.isEmpty()?row.value("name").toString(resolved.record.value("name").toString(row.value("historyId").toString())):resolved.source.name;
   if(resolved.ineligible){e={"page_item_ineligible",ineligibleMessage(index,name,resolved.reason),{{"index",index},{"reason",resolved.reason},{"historyId",row.value("historyId")}}};return QJsonObject{};}
   if(!resolved.reason.isEmpty()){e={"page_item_unavailable",unavailableMessage(index,name,resolved.reason),{{"index",index},{"reason",resolved.reason},{"historyId",row.value("historyId")}}};return QJsonObject{};}
   auto source=sourceJson(resolved.source);QJsonArray operations;for(const auto& id:resolved.operations)operations.append(id);source["operations"]=operations;
   found->append(source);
  }
  return QJsonObject{};
 },[this,fromDraft,draftAtAdmission,title,profileId,choice,passphrase,sensitive,startRevision,cleanupAtStart,found,reply,state](Error e,QJsonObject) mutable {
  // A lookup the deadline already gave up on admits nothing.
  if(state->abandoned)return;state->looked=true;
  const bool cleaning=cleanupAtStart||operations_.manualCleanupRunning();
  const Error busy{"cleanup_busy","Temporary files are being cleared. Wait a moment, then select Share again.",{}};
  if(e){reply(cleaning&&e.code=="page_item_unavailable"?busy:e,{});return;}
  if(profileId.isEmpty()){reply({"destination_required","Choose a destination for the page, or add one in Settings → Destinations.",{}},{});return;}
  QJsonObject destination;for(const auto& value:operations_.pageDestinations())if(value.toObject().value("profileId").toString()==profileId)destination=value.toObject();
  if(destination.isEmpty()){reply({"profile_not_found","No destination has this ID",{{"profileId",profileId}}},{});return;}
  if(destination.contains("pageUnavailable")){reply({"page_unavailable",destination.value("pageUnavailable").toString(),{{"profileId",profileId}}},{});return;}
  const auto label=destination.value("label").toString();const auto check=destination.value("check").toObject();
  if(check.value("state").toString()!="passed"){
   const auto reason=check.value("state")=="failed"?QStringLiteral("%1 can't show a page: %2").arg(label,check.value("reason").toString()):QStringLiteral("%1 needs a passed Test upload and link before it can show a page.").arg(label);
   reply({"page_check_required",reason,{{"profileId",profileId},{"state",check.value("state")}}},{});return;
  }
  // The manifest and the 64 MB limit, counted exactly as the bundle will hold them.
  QList<OperationService::PageSource> sources;QJsonArray shown;QStringList pins;
  for(const auto& value:*found){const auto o=value.toObject();sources.append(sourceFrom(o));for(const auto& id:o.value("operations").toArray())if(!pins.contains(id.toString()))pins.append(id.toString());}
  for(const auto& s:sources)shown.append(QJsonObject{{"name",s.name},{"type",s.type},{"size",double(s.bytes)},{"caption",s.caption}});
  title=encrypt::pageTitle(title);
  const QJsonObject manifest{{"v",1},{"title",title},{"items",shown}};
  const auto manifestBytes=OperationService::pageManifestBytes(manifest).size();
  const auto content=OperationService::pageBundleBytes(manifest);const auto limit=operations_.pageLimit();
  if(manifestBytes>encrypt::maximumManifestBytes){reply({"page_too_large","The captions and names are too long for one page. Shorten some captions.",{{"manifestBytes",double(manifestBytes)},{"limitBytes",double(encrypt::maximumManifestBytes)},{"contentBytes",double(content)}}},{});return;}
  if(content>limit){
   // The items that push it over: the largest first, until what is left fits.
   QList<int> order;for(int i=0;i<sources.size();++i)order.append(i);
   std::stable_sort(order.begin(),order.end(),[&](int a,int b){return sources[a].bytes>sources[b].bytes;});
   QJsonArray over;qint64 left=content;
   for(int i:order){if(left<=limit)break;over.append(QJsonObject{{"index",i},{"name",sources[i].name},{"bytes",double(sources[i].bytes)}});left-=sources[i].bytes;}
   reply({"page_too_large",QStringLiteral("This page holds %1, %2 over the %3 limit. Remove an item, or share it on its own.").arg(ArtifactStore::sizeText(content),ArtifactStore::sizeText(content-limit),ArtifactStore::sizeText(limit)),
    {{"contentBytes",double(content)},{"limitBytes",double(limit)},{"over",over}}},{});return;
  }
  // Every other rule of the format (names, types, captions), as the viewer will check them, after the size, so an item
  // too large for any page is named as too large.
  if(auto error=OperationService::checkPageManifest(manifest)){reply(error,{});return;}
  if(cleaning){reply(busy,{});return;}
  const auto encryptState=destination.value("encrypt").toObject();
  const bool encrypt=choice.isBool()?choice.toBool():encryptState.value("mode").toString()!="off";
  if(encrypt){
   if(!encryptState.value("available").toBool()){reply({"encrypt_unavailable",encryptState.value("reason").toString()+QStringLiteral(" Turn off Encrypt to share the page."),{{"profileId",profileId}}},{});return;}
   if(encryptState.value("mode")=="passphrase"&&!encryptState.value("passphraseLoaded").toBool()&&passphrase.isEmpty()){reply({"encrypt_passphrase_locked","The Encrypted links passphrase isn't loaded. Unlock it in Destinations.",{{"profileId",profileId}}},{});return;}
  }
  OperationService::PageAdmission admission;
  admission.sources=sources;admission.manifest=manifest;admission.title=title;admission.profileId=profileId;admission.contentBytes=content;
  admission.encrypt={{"enabled",encrypt}};admission.passphrase=passphrase;admission.sensitiveMode=sensitive;admission.composer=fromDraft;
  if(fromDraft)admission.draft=draftAtAdmission;
  else{
   // Kept with the page, so Edit page can open what was shared.
   QJsonArray kept;for(const auto& s:sources)kept.append(QJsonObject{{"historyId",s.historyId},{"caption",s.caption},{"name",s.name},{"type",s.type},{"bytes",double(s.bytes)},{"sha256",s.sha256}});
   admission.draft={{"title",title},{"profileId",profileId},{"encrypt",encrypt},{"rows",kept},{"fromPage",""},{"editKind",""}};
  }
  operations_.pinSources(pins);admission.pins=pins;
  operations_.sharePage(std::move(admission),[this,fromDraft,startRevision,reply](Error error,QJsonObject result){
   // Accepted: the draft moves into the page operation and is cleared here, unless it changed meanwhile.
   bool cleared=false;
   if(!error&&fromDraft&&revision_==startRevision){replace({},[](Error e,qint64){if(e)logging::warning(logOperation(),"Shared page draft not cleared",{{"error",logging::errorFields(e)}});},false);cleared=revision_!=startRevision;}
   if(error){reply(error,{});return;}
   // The window adopts the emptied draft by its revision, like any other answer (#2179 round 6).
   QJsonObject answer{{"operationId",result.value("operationId")}};if(cleared)answer["draftRevision"]=double(revision_);
   reply({},answer);
  });
 });
}
}
