#include "PageService.h"
#include "core/Log.h"
#include "core/UploadNaming.h"
#include "encrypt/PageBundle.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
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
      // A covered copy that was never saved (Sol CR-04) says so; one that was saved and is gone, that.
      if(entry.value("covered").toBool()){out.reason=entry.value("sha256").toString()==QLatin1String(OperationService::coveredCopyLost)?QStringLiteral("covered_lost"):QStringLiteral("covered_gone");return out;}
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
  // A row added before #2288 may carry the stored name with put.gd's UUID suffix: it shows the item's own name too.
  if(source.name.isEmpty()||source.name==record.value("candidate").toString())source.name=PageService::pageName(record,settings_);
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
 if(reason=="covered_lost")return item+QStringLiteral(" has no copy left: its covered copy couldn't be saved, so it can't go on a page. Remove it, or add the item again to cover it again.");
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
  if(!id.isEmpty()&&!used.contains(id)&&allowed.contains(id)&&allowed.value(id)==rowSource(row)){used.insert(id);continue;}
  QString made;do made=QStringLiteral("r%1").arg(nextRowId_++);while(used.contains(made));
  row["rowId"]=made;used.insert(made);rows[i]=row;any=true;
 }
 if(any)draft["rows"]=rows;if(assigned)*assigned=any;return draft;
}
QString PageService::pageName(const QJsonObject& record,const Settings& settings) {
 Artifact artifact;artifact.id=record.value("id").toString();artifact.name=record.value("name").toString();artifact.mime=record.value("mime").toString();
 artifact.category=record.value("category").toString();artifact.bytes=qint64(record.value("bytes").toDouble());artifact.namingPrepared=record.value("namingPrepared").toBool();
 // The name its upload would get now under File names.
 const auto own=[&]{const auto fresh=UploadNaming::candidate(artifact,settings.namingMode,false,255,settings.randomName);return fresh.isEmpty()?artifact.name:fresh;};
 QString name;
 // An encrypted upload went out under a random .html name: the item's own name is the one a page shows.
 if(!record.value("encrypted").toBool()&&record.value("uploadStatus").toString()=="uploaded"){
  name=record.value("candidate").toString();
  // #2288: an upload whose name was already taken at the destination went out as NAME-<UUID>.EXT. The page holds its
  // own copy, so it shows NAME.EXT, as History does, when that is the name File names gives the item: never the UUID
  // put.gd added only to step around the taken name, and never a name File names wouldn't give (Random names stays random).
  static const QRegularExpression taken(QStringLiteral("^(.+)-[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}(\\.[^.]*)?$"));
  // Under Random names the stored name stays as it is (Sol S2).
  if(const auto match=taken.match(name);match.hasMatch()&&settings.namingMode!=QLatin1String("generated"))if(const auto base=match.captured(1)+match.captured(2);base==own())name=base;
 }
 if(name.isEmpty())name=own();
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
 for(const auto& v:draft.value("rows").toArray()){const auto id=v.toObject().value("rowId").toString();bool ok=false;const auto n=id.mid(1).toLongLong(&ok);if(id.startsWith('r')&&ok&&n>=nextRowId_)nextRowId_=n+1;}
 // A draft saved before rows had rowIds gets them now, and keeps them (saved again).
 if(!draft.isEmpty()&&!validateDraft(draft)){bool assigned=false;draft_=withRowIds(draft,rowIdsOf(draft),&assigned);if(assigned&&persist(draft_,revision_))logging::warning(logOperation(),"Page draft row IDs not saved",{{"path",path_}});}
 else if(!draft.isEmpty())logging::warning(logOperation(),"Page draft not read",{{"path",path_}});
}
Error PageService::persist(const QJsonObject& draft,qint64 revision) const {
 QSaveFile file(path_);
 if(!file.open(QIODevice::WriteOnly)||!file.setPermissions(QFile::ReadOwner|QFile::WriteOwner)||file.write(QJsonDocument(QJsonObject{{"revision",double(revision)},{"draft",draft},{"nextRowId",double(nextRowId_)}}).toJson(QJsonDocument::Compact))<0||!file.commit()){
  logging::warning(logOperation(),"Page draft not saved",{{"path",path_}});
  return {"history_io","Couldn't save the page draft. Check free disk space and try again.",{}};
 }
 return {};
}
void PageService::replace(const QJsonObject& given,std::function<void(Error,qint64,const QJsonObject&)> done) {
 // Only the rows the draft holds now keep their rowIds; every other row (Edit page's too) gets a new one.
 const auto draft=withRowIds(given,rowIdsOf(draft_));
 // From before the draft is written until its pins are taken, cleanup removes nothing (#2179 Sol P6).
 operations_.beginPinning();
 // Saved first: a draft that isn't on disk would come back as the old one after a restart.
 if(auto error=persist(draft,revision_+1)){operations_.endPinning();if(done)done(error,revision_,draft_);return;}
 draft_=draft;++revision_;emit draftChanged(revision_);
 // The change is acknowledged once its sources are pinned, so cleanup can't take them in between. The hold ends there,
 // before the answer is built: that answer reads files (a dead mount can stall it), and cleanup of everything else must
 // never wait on it (#2280 Sol). The answer needs no hold of its own:
 //  - a row the draft still holds is pinned: by this change, or, when a later change superseded these pins (a newer
 //    repin generation), by that change, whose own hold runs from before its write until its pins are taken;
 //  - a row a later change removed (a discard before these pins were taken, #2280 cubic) is no longer the draft's, so
 //    cleanup may take it, and the answer says what is true when it is read: that row's copy is gone. The answer still
 //    names this change's revision and rows; the later change reaches the caller as a newer revision.
 repin([this,done,committed=revision_,saved=draft_]{operations_.endPinning();if(done)done({},committed,saved);});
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
void PageService::answerDraft(QJsonObject extra,JsonReply reply) {answerDraft(std::move(extra),std::move(reply),draft_,revision_);}
void PageService::answerDraft(QJsonObject extra,JsonReply reply,const QJsonObject& draft,qint64 revision) {
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
 const auto rows=draft.value("rows").toArray();const auto database=operations_.databasePath();
 const auto activeIds=operations_.activeOperationIds();const auto active=QSet<QString>(activeIds.cbegin(),activeIds.cend());const auto settings=operations_.settingsSnapshot();
 extra["destinations"]=operations_.pageDestinations();extra["defaultProfileId"]=operations_.defaultProfileId();
 operations_.background([database,rows,active,settings,gate=answerGateForTesting_](Error&){
  if(gate)gate();
  Sources sources(database,active,settings);QJsonArray resolved;
  for(const auto& value:rows){
   const auto row=value.toObject();const auto found=sources.resolve(row);const auto& record=found.record;
   QJsonObject out{{"available",found.reason.isEmpty()},{"uploadedName",found.source.name.isEmpty()?row.value("name").toString():found.source.name}};
   if(!found.reason.isEmpty())out["reason"]=found.reason;
   // A row the page holds redacted never shows the original's preview: the window draws a placeholder.
   // Never for a covered item with no copy, gone (covered_gone) or never saved (covered_lost): the preview is the original's.
   if(const auto preview=record.value("previewPath").toString();!found.source.covered&&found.reason!="covered_gone"&&found.reason!="covered_lost"&&!preview.isEmpty()&&QFileInfo::exists(preview))out["previewPath"]=preview;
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
void PageService::conflict(JsonReply reply) {
 answerDraft({},[reply](Error e,QJsonObject current){if(e){reply(e,{});return;}reply({"page_draft_conflict","The page draft changed since it was read. Check it, then share again.",{{"revision",current.value("revision")},{"current",current}}},{});});
}
bool PageService::moved(const QJsonObject& snapshot,qint64 revision) const {
 if(revision_!=revision)return true;
 const auto now=draft_.value("rows").toArray(),then=snapshot.value("rows").toArray();if(now.size()!=then.size())return true;
 for(qsizetype i=0;i<now.size();++i){const auto a=now[i].toObject(),b=then[i].toObject();if(a.value("rowId")!=b.value("rowId")||rowSource(a)!=rowSource(b))return true;}
 return false;
}
void PageService::draft(const QString& action,const QJsonObject& params,JsonReply reply) {
 if(action=="get"){answerDraft({},std::move(reply));return;}
 const auto draft=params.value("draft").toObject();
 if(action=="set")if(auto error=validateDraft(draft)){reply(error,{});return;}
 // A change based on an older draft is refused with the current draft's whole answer, so the window can rebase on it.
 // Discard checks it too when it names one, so a stale window never clears a draft it hasn't seen.
 // expectRevision is the same check under its documented name (#2179 round 6); a caller that sends neither keeps
 // the old behaviour (discard without one empties whatever the draft is).
 const auto expected=params.contains("expectRevision")?params.value("expectRevision"):params.value("revision");
 if((action=="set"||params.contains("revision")||params.contains("expectRevision"))&&qint64(expected.toDouble())!=revision_){answerDraft({},[reply](Error e,QJsonObject current){if(e){reply(e,{});return;}reply({"page_draft_conflict","The page draft changed since it was read. Read it again, then make the change.",{{"revision",current.value("revision")},{"current",current}}},{});});return;}
 // A change that was saved is answered as done, with the revision and draft it committed (#2279). Another writer's
 // change that lands before its pins are taken comes after it, built on it, and reaches the caller as a draft-change
 // notice; it is never this change's answer, and never turns it into a conflict that a retry would repeat.
 if(action=="discard"){replace({},[reply](Error e,qint64 committed,const QJsonObject&){if(e){reply(e,{});return;}reply({},{{"revision",double(committed)}});});return;}
 replace(draft,[this,reply](Error e,qint64 committed,const QJsonObject& saved){if(e){reply(e,{});return;}answerDraft({},reply,saved,committed);});
}
void PageService::addToDraft(const QStringList& ids,JsonReply reply) {
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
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
  auto draft=draft_;auto rows=draft.value("rows").toArray();QJsonArray overLimit;int added=0;
  for(const auto& value:result.value("rows").toArray()){
   if(rows.size()>=maximumItems){const auto row=value.toObject();overLimit.append(QJsonObject{{"historyId",row.value("historyId")},{"name",row.value("name")}});continue;}
   rows.append(value);++added;
  }
  const QJsonObject extra{{"added",added},{"leftOut",result.value("leftOut").toArray()},{"overLimit",overLimit}};
  if(!added){answerDraft(extra,reply);return;}
  // The rows are on the draft once it is saved: the add answers with that draft, never a conflict a retry would
  // repeat, so no item goes in twice (#2279).
  draft["rows"]=rows;replace(draft,[this,extra,reply](Error e,qint64 committed,const QJsonObject& saved){if(e){reply(e,{});return;}answerDraft(extra,reply,saved,committed);});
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
  QJsonArray items;
  for(qsizetype i=0;i<shown.size();++i){
   const auto entry=shown[i].toObject();const auto source=sources.at(i).toObject();
   QJsonObject item{{"name",entry.value("name")},{"type",entry.value("type")},{"size",entry.value("size")},{"sha256",source.value("sha256")},{"caption",entry.value("caption")}};
   if(const auto history=source.value("historyId").toString();!history.isEmpty())item["historyId"]=history;
   items.append(item);
  }
  QJsonObject out{{"title",manifest.value("title").toString()},{"items",items},{"encrypted",page.value("encrypted").toBool()},{"contentBytes",page.value("contentBytes")}};
  out["pageBytes"]=page.contains("pageBytes")?page.value("pageBytes"):QJsonValue(QJsonValue::Null);
  // The Encrypt choice the page was shared with, built or not: Edit page opens with it.
  out["encryptRequested"]=page.value("encryptRequested").toBool(page.value("encrypted").toBool());
  return out;
 },[reply](Error e,QJsonObject out){reply(e,out);});
}
void PageService::share(const QJsonObject& params,JsonReply reply) {
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
 // A page that starts while automatic cleanup runs stops it and waits, as Retry does.
 operations_.afterAutomaticCleanup([guarded=QPointer<PageService>(this),params,reply]{if(guarded)guarded->admit(params,reply);else reply({"cancelled","put.gd is shutting down.",{}},{});});
}
void PageService::admit(const QJsonObject& params,JsonReply given) {
 const bool fromDraft=params.value("fromDraft").toBool();
 // The draft is never held while a share of it is checked: set, add and discard go on, and the share is admitted only
 // if the draft is still exactly the one checked (the compare-and-swap below).
 auto reply=given;
 QJsonArray rows;QJsonObject draftAtAdmission;QString title=params.value("title").toString();QString profileId=params.value("profileId").toString();QJsonValue choice=QJsonValue::Null;
 if(params.contains("encrypt"))choice=params.value("encrypt").toObject().value("enabled").toBool();
 if(fromDraft){
  // The window names the revision it showed: a draft changed since then (by an agent or History) is not shared,
  // so a page never holds content the person didn't look at.
  // expectRevision (#2179 round 6) or the older name revision: the draft must still be exactly what the caller saw.
  const auto expected=params.contains("expectRevision")?params.value("expectRevision"):params.value("revision");
  if((params.contains("expectRevision")||params.contains("revision"))&&expected.toInteger(-1)!=revision_){conflict(reply);return;}
  // One share of a revision at a time: two at once (an agent's and the window's) would both pass the compare-and-swap
  // on the same revision and make two pages. The reservation ends with the answer, whichever it is; it never stops a
  // change to the draft.
  if(sharing_.contains(revision_)){reply({"operation_busy","This page draft is already being shared. Wait a moment, then check it.",{}},{});return;}
  sharing_.insert(revision_);reply=[this,given,held=revision_](Error e,QJsonObject r){sharing_.remove(held);given(e,r);};
  // The draft as it was checked: an immutable snapshot. The share and its stored draft are this copy (rows, captions,
  // order, title, destination and Encrypt), never one read again later.
  draftAtAdmission=draft_;rows=draftAtAdmission.value("rows").toArray();
  if(rows.isEmpty()){reply({"page_draft_empty","The page draft has no items. Add items from History first.",{}},{});return;}
  if(!params.contains("title"))title=draftAtAdmission.value("title").toString();
  if(profileId.isEmpty())profileId=draftAtAdmission.value("profileId").toString();
  if(!params.contains("encrypt"))choice=draftAtAdmission.value("encrypt");
 } else for(const auto& value:params.value("items").toArray()){const auto item=value.toObject();rows.append(QJsonObject{{"historyId",item.value("historyId")},{"caption",item.value("caption").toString()}});}
 if(profileId.isEmpty())profileId=operations_.defaultProfileId();
 const auto passphrase=params.value("encrypt").toObject().value("passphrase").toString();
 const auto sensitive=params.value("sensitiveText").toString(fromDraft?QStringLiteral("prompt"):QStringLiteral("report"));
 const auto startRevision=revision_;const bool cleanupAtStart=operations_.manualCleanupRunning();
 const auto database=operations_.databasePath();const auto settings=operations_.settingsSnapshot();
 const auto activeIds=operations_.activeOperationIds();const auto active=QSet<QString>(activeIds.cbegin(),activeIds.cend());
 auto found=std::make_shared<QJsonArray>();
 // The items are looked up for as long as that takes (a source on a dead mount may stall it); the draft stays free.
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
 },[this,fromDraft,draftAtAdmission,title,profileId,choice,passphrase,sensitive,startRevision,cleanupAtStart,found,reply,shownFingerprint=params.value("destinationFingerprint").toString()](Error e,QJsonObject) mutable {
  // Compare-and-swap (Sol S33, S36): the draft must still be the snapshot checked, at its revision and with the same
  // rows (rowId and source) in the same order; otherwise nothing is admitted. From here to sharePage everything runs
  // on this thread, where every draft write commits, so the draft can't move in between; it is checked again there.
  if(fromDraft&&moved(draftAtAdmission,startRevision)){conflict(reply);return;}
  const bool cleaning=cleanupAtStart||operations_.manualCleanupRunning();
  const Error busy{"cleanup_busy","Temporary files are being cleared. Wait a moment, then select Share again.",{}};
  if(e){reply(cleaning&&e.code=="page_item_unavailable"?busy:e,{});return;}
  if(profileId.isEmpty()){reply({"destination_required","Choose a destination for the page, or add one in Settings → Destinations.",{}},{});return;}
  QJsonObject destination;for(const auto& value:operations_.pageDestinations())if(value.toObject().value("profileId").toString()==profileId)destination=value.toObject();
  if(destination.isEmpty()){reply({"profile_not_found","No destination has this ID",{{"profileId",profileId}}},{});return;}
  // A destination changed since the window showed it is a changed draft, before anything about the changed one (its
  // check gone stale, say) is said (Sol CR-08). Checked again with the draft below, at admission.
  const auto destinationMoved=[&]{return !shownFingerprint.isEmpty()&&destination.value("fingerprint").toString()!=shownFingerprint;};
  if(fromDraft&&destinationMoved()){conflict(reply);return;}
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
  // The same check names the destination too: one changed since the window showed it (another bucket, say) is not
  // where the person meant the page to go. sharePage reads that same profile below, on this thread.
  if(fromDraft&&(moved(draftAtAdmission,startRevision)||destinationMoved())){conflict(reply);return;}
  operations_.pinSources(pins);admission.pins=pins;
  operations_.sharePage(std::move(admission),[this,fromDraft,startRevision,reply](Error error,QJsonObject result){
   // Accepted: the draft moves into the page operation and is cleared here, unless it changed meanwhile.
   bool cleared=false;
   if(!error&&fromDraft&&revision_==startRevision){replace({},[](Error e,qint64,const QJsonObject&){if(e)logging::warning(logOperation(),"Shared page draft not cleared",{{"error",logging::errorFields(e)}});});cleared=revision_!=startRevision;}
   if(error){reply(error,{});return;}
   // The window adopts the emptied draft by its revision, like any other answer (#2179 round 6).
   QJsonObject answer{{"operationId",result.value("operationId")}};if(cleared)answer["draftRevision"]=double(revision_);
   reply({},answer);
  });
 });
}
}
