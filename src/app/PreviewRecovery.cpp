#include "HistoryService.h"
#include "core/PreviewSize.h"
#include "putgd/strings/resident.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>

namespace putgd {
namespace {
namespace labels=strings::resident::history_service;
constexpr qint64 maximumSource=32*1024*1024;
bool validPreview(const QString& path,bool decode){
 const QFileInfo info(path);
 if(!info.isFile()||info.isSymLink()||QFileInfo(info.path()).isSymLink()||info.size()>preview::maxBytes)return false;
 QImageReader reader(path,"png");reader.setAutoDetectImageFormat(false);
 const auto size=reader.size();
 return size.isValid()&&qMax(size.width(),size.height())<=preview::highEdge&&(!decode||!reader.read().isNull());
}
// Hash a bounded snapshot. A replacement at the original pathname between
// verification and decoding can never supply the pixels we keep.
bool verified(const Artifact& source,const QString& path,const QString& copy,const std::atomic_bool& cancel){
 const QFileInfo info(path);
 if(path.isEmpty()||!info.isFile()||info.isSymLink()||info.size()!=source.bytes)return false;
 QFile input(path),output(copy);
 if(!input.open(QIODevice::ReadOnly)||(!copy.isEmpty()&&!output.open(QIODevice::WriteOnly|QIODevice::Truncate)))return false;
 QCryptographicHash digest(QCryptographicHash::Sha256);
 qint64 remaining=source.bytes;
 while(remaining>0&&!cancel.load()){
  const auto chunk=input.read(qMin<qint64>(remaining,256*1024));
  if(chunk.isEmpty()||(!copy.isEmpty()&&output.write(chunk)!=chunk.size()))return false;
  digest.addData(chunk);remaining-=chunk.size();
 }
 return remaining==0&&input.atEnd()&&(copy.isEmpty()||output.flush())&&digest.result().toHex()==source.sha256.toLatin1();
}
std::shared_ptr<StorageProvider> recoveryProvider(const OperationItem& item,const ProviderRegistry& providers,const QJsonArray& profiles){
 const auto& receipt=item.receipt;
 if(item.encrypted()||item.uploadStatus!="uploaded"||item.remoteStatus!="not_requested"||receipt.validate())return {};
 const auto& destination=receipt.destination;
 const auto profile=Settings::profileForDestination(destination.toJson(),profiles);
 if(profile.isEmpty()||profile["id"]!=destination.profileId||profile["settings"].toObject()!=destination.settings||
    profile["credentials"].toObject()!=destination.credentialReference)return {};
 auto provider=providers.find(destination.providerId);
 if(!provider||!provider->receiptCapabilities(receipt).previewDownload)return {};
 return provider;
}
}
void HistoryService::maintainPreviews(){
 if(!operations_.ready())return;
 const auto settings=operations_.settingsSnapshot();
 const auto path=operations_.databasePath();
 if(previousBudget_==settings.previewCacheBytes&&previousKeep_==settings.keepHistoryThumbnails&&previousHigh_==settings.highResolutionPreviews)return;
 previousBudget_=settings.previewCacheBytes;previousHigh_=settings.highResolutionPreviews;previousKeep_=settings.keepHistoryThumbnails;
 {
  std::lock_guard lock(previewStateMutex_);
  if(previewCancel_&&previewState_["action"]!="usage")previewCancel_->store(true);
 }
 if(migrationCancel_)migrationCancel_->store(true);
 if(!settings.previewCacheBytes)return;
 const auto before=preview::storageRevision.load();
 auto cancel=migrationCancel_=std::make_shared<std::atomic_bool>(false);
 operations_.background([path,settings,cancel](Error& error){
  QThread::currentThread()->setPriority(QThread::LowPriority);
  HistoryStore history(path);ArtifactStore cache(QFileInfo(path).path()+"/artifacts");
  QFile marker(QFileInfo(path).path()+"/.preview-layout-v2");
  bool complete=true;
  QString after;
  while(!marker.exists()&&!error&&!cancel->load()){
   const auto ids=history.previewIds(after,error,true);if(ids.isEmpty())break;
   for(const auto& id:ids){
    if(cancel->load())break;
    after=id;
    if(!cache.adoptPreview(id,settings.previewCacheBytes,settings.keepHistoryThumbnails,settings.highResolutionPreviews))complete=false;
   }
  }
  // Interrupted or low-space migrations retry on the next start.
  if(complete&&!error&&!cancel->load()&&!marker.exists())marker.open(QIODevice::NewOnly|QIODevice::WriteOnly);
  if(!cancel->load())cache.trimPreviews(settings.previewCacheBytes,settings.keepHistoryThumbnails);
  return QJsonObject{};
 },[this,before](Error,QJsonObject){if(preview::storageRevision.load()!=before)notifyChanged();});
}

void HistoryService::previewStorage(const QJsonObject& params,JsonReply reply){
 if(!operations_.ready()){reply(operations_.notReadyError(),{});return;}
 const auto action=params["action"].toString(),id=params["id"].toString();
 const auto settings=operations_.settingsSnapshot();
 const auto path=operations_.databasePath(),root=QFileInfo(path).path();
 QJsonObject previous;
 {std::lock_guard lock(previewStateMutex_);previous=previewState_;}
 const auto revision=preview::storageRevision.load();
 const auto sources=preview::sourceRevision.load();
 const bool measured=previous["action"]=="usage"||previous["action"]=="scan";
 if(measured&&previous["state"]=="done"&&(previewRevision_!=revision||(previous["action"]=="scan"&&sourceRevision_!=sources))){
  // Never expose totals or a restore ticket computed before a History change.
  previous={{"action",previous["action"]},{"jobId",previous["jobId"]},{"state","stale"}};
 }
 if(action=="status"||(action=="usage"&&previewCancel_&&previous["action"]=="usage")){
  reply({},previous);return;
 }
 if(action=="cancel"&&previewCancel_&&previous["jobId"]==params["jobId"]){
  previewCancel_->store(true);reply({},previous);return;
 }
 if(previewCancel_){reply({"preview_busy",labels::preview_busy(),{}},{});return;}
 if(action=="cancel"||(action=="restore"&&(previous["action"]!="scan"||previous["state"]!="done"||previous["jobId"]!=params["jobId"]))){
  reply({"preview_scan_required",labels::preview_scan_required(),{}},{});return;
 }
 const bool clear=action=="clearAll"||action=="clearDetails",scan=action=="scan"||action=="usage";
 if(clear&&migrationCancel_)migrationCancel_->store(true);
 if(!clear&&!scan&&settings.previewCacheBytes<=0){
  reply({"previews_disabled",strings::resident::operation_service::thumbnails_are_turned_off_raise(),{}},{});return;
 }
 previewRevision_=revision;sourceRevision_=sources;
 // A local original can disappear without a journal update. Never expand
 // the set of downloads beyond the entries shown by the consent scan.
 auto downloads=std::make_shared<QSet<QString>>();
 if(action=="restore"&&params["allowRemote"].toBool())downloads->swap(scannedDownloads_);
 scannedDownloads_.clear();
 const auto changed=[revision,sources,checkSources=action=="scan"]{
  return preview::storageRevision.load()!=revision||(checkSources&&preview::sourceRevision.load()!=sources);
 };
 auto cancel=previewCancel_=std::make_shared<std::atomic_bool>(false);
 QJsonObject state{{"jobId",QUuid::createUuid().toString(QUuid::WithoutBraces)},{"action",action},{"state","running"},
                   {"processed",0},{"missing",0},{"local",0},{"remote",0},{"unavailable",0},{"restored",0},{"failed",0},
                   {"thumbnailBytes",0},{"detailBytes",0},{"thumbnails",0},{"details",0}};
 {std::lock_guard lock(previewStateMutex_);previewState_=state;}
 if(action!="usage")notifyChanged();
 const bool remote=params["allowRemote"].toBool();
 operations_.background([this,settings,path,root,action,id,scan,clear,remote,cancel,state,changed,downloads,sources](Error& error)mutable{
  QThread::currentThread()->setPriority(QThread::LowPriority);
  HistoryStore history(path);ArtifactStore cache(root+"/artifacts");
  if(clear){cache.clearPreviews(action=="clearAll");return state;}
  auto add=[&](const QString& key,qint64 n=1){state[key]=state.value(key).toInteger()+n;};
  auto failure=[&](const Error& e){add("failed");state["message"]=e.message;state["code"]=e.code;};
  const Error missing{"preview_source_missing",strings::core::storage_provider::preview_download_unavailable(),{}};
  QString after;
  const auto stale=[&]{return scan&&changed();};
  while(!cancel->load()&&!error&&!stale()){
   const auto ids=id.isEmpty()?history.previewIds(after,error):QStringList{id};
   if(ids.isEmpty())break;
   for(const auto& itemId:ids){
    if(cancel->load()||stale())break;
    after=itemId;
    if(state["processed"].toInt()%16==0){std::lock_guard lock(previewStateMutex_);previewState_=state;}
    add("processed");
    if(!preview::validId(itemId)){add("unavailable");continue;}
    const auto thumb=root+"/previews/"+itemId+".png",detail=root+"/previews/detail/"+itemId+".png";
    const bool intact=validPreview(thumb,action!="usage");
    // Reading headers suffices for usage. Only decode a detail when it
    // could supply a missing thumbnail.
    const bool hasDetail=(!intact||scan)&&validPreview(detail,!intact&&action!="usage");
    if(intact){add("thumbnails");add("thumbnailBytes",QFileInfo(thumb).size());}
    else add("missing");
    if(hasDetail){add("details");add("detailBytes",QFileInfo(detail).size());}
    if(action=="usage"||(intact&&id.isEmpty()))continue;
    Error e;
    const auto record=history.detail(itemId,&e);
    if(e){failure(e);continue;}
    if(hasDetail&&!intact&&record["category"]=="images"){
     add("local");
     if(!scan){
      Artifact cached;cached.path=detail;cached.id=itemId;cached.category="images";
      // Only rebuild the missing thumbnail. Reading the existing detail
      // must not make it younger in the eviction queue.
      if(!cache.restoreThumbnail(cached,settings.previewCacheBytes,settings.keepHistoryThumbnails))failure(missing);
      else if(const auto attached=history.attachPreview(itemId,thumb))failure(attached);
      else add("restored");
     }
     continue;
    }
    const auto op=history.operation(record["operationId"].toString(),&e);
    const auto found=std::find_if(op.items.cbegin(),op.items.cend(),[&](const auto& item){return item.artifact.id==itemId;});
    if(e||op.active()||found==op.items.cend()||found->artifact.bytes<=0||(found->artifact.category=="images"&&found->artifact.bytes>settings.limits.imageBytes)||
       found->artifact.sha256.size()!=64||!QStringList{"images","videos"}.contains(found->artifact.category)){
     add("unavailable");if(!scan)failure(missing);continue;
    }
    auto source=found->artifact;
    const bool video=source.category=="videos";
    const auto hold=scan?std::shared_ptr<void>{}:ArtifactStore::reserveDisk(root,video?1:source.bytes);
    if(!scan&&!hold){error={"preview_paused",labels::preview_paused(),{}};break;}
    std::unique_ptr<QTemporaryDir> temp;
    if(!scan&&!video)temp=std::make_unique<QTemporaryDir>(root+"/.preview-XXXXXX");
    if(temp&&!temp->isValid()){failure(missing);continue;}
    const auto snapshot=temp?temp->filePath("original"):QString{};
    bool local=verified(source,source.path,snapshot,*cancel);
    if(!local&&found->local.status=="saved"){
     source.path=found->local.path;
     local=verified(source,source.path,snapshot,*cancel);
    }
    const auto provider=(local||video||source.bytes>maximumSource)?nullptr:recoveryProvider(*found,operations_.providers(),currentProfiles());
    add(local?"local":provider?"remote":"unavailable");
    if(action=="scan"&&provider)downloads->insert(itemId);
    if(scan||cancel->load())continue;
    if(!local){
     const bool approved=action=="refresh"||(downloads->contains(itemId)&&preview::sourceRevision.load()==sources);
     if(!provider||!remote||!approved){if(!id.isEmpty()||remote)failure(missing);continue;}
     if(!snapshot.isEmpty()&&QFileInfo::exists(snapshot))QFile::remove(snapshot);
     source.path=temp->filePath("download");
     e=provider->downloadPreviewSource(found->receipt,source,cancel);
     if(e||!verified(source,source.path,{},*cancel)){failure(e?e:missing);continue;}
    }else if(!video)source.path=snapshot;
    if(cancel->load())break;
    const auto made=source.category=="videos"?
      cache.poster(source,settings.previewCacheBytes,settings.limits.imagePixels,cancel,&e,false,settings.keepHistoryThumbnails):
      cache.preview(source,settings.previewCacheBytes,settings.limits.imagePixels,settings.highResolutionPreviews,settings.keepHistoryThumbnails);
    if(made.isEmpty()){failure({"preview_failed",strings::resident::operation_service::the_image_preview_could_not(),{}});continue;}
    e=history.attachPreview(itemId,made);
    if(e)failure(e);else add("restored");
   }
   if(!id.isEmpty())break;
  }
  if(ArtifactStore::diskBudget(root).available()==0)state["message"]=labels::preview_paused();
  return state;
 },[this,cancel,changed,scan,downloads](Error error,QJsonObject result){
  result["state"]=error?"failed":cancel->load()?"cancelled":"done";
  if(error){result["message"]=error.message;result["code"]=error.code;}
  if(scan&&!error&&!cancel->load()&&changed())
   result={{"jobId",result["jobId"]},{"action",result["action"]},{"state","stale"}};
  if(result["action"]=="scan"&&result["state"]=="done")scannedDownloads_.swap(*downloads);
  {std::lock_guard lock(previewStateMutex_);previewState_=result;}
  previewCancel_.reset();notifyChanged();
 });
 reply({},state);
}
}
