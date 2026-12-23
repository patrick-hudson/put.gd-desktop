#pragma once
#include "app/HistoryService.h"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QTest>
#include <QTemporaryDir>
#include <QFile>
#include <thread>
#include <chrono>
namespace putgd::test {
class Source final:public SourceAdapter {
public:
 quint64 revision=0;ClipboardPayload payload;int reads=0,copies=0;CopyPayload copied;QStringList copiedTexts;bool defer=false;QList<std::function<void(PayloadResult)>> acquisitions;
 std::optional<quint64> copiedRevision;
 quint64 clipboardRevision() const override {return revision;}
 std::optional<quint64> lastCopyRevision() const override {return copiedRevision;}
 // The desktop's hotkey report (capabilities()["shortcuts"]); left out while empty.
 QJsonObject shortcuts;
 QJsonObject capabilities() const override {QJsonObject c{{"region",true},{"clipboardImport",QJsonArray{"files","image","text"}},{"clipboardResult",QJsonArray{"files","image","text"}}};if(!shortcuts.isEmpty())c["shortcuts"]=shortcuts;return c;}
 // The region selection mode each acquisition saw (#629), in order.
 QList<bool> screenshotFirst;
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> cb) override {++reads;screenshotFirst.append(regionScreenshotFirst_);if(defer)acquisitions.append(cb);else cb({payload,{}});}
 void cancelAcquisition() override {if(!acquisitions.isEmpty()) {auto cb=acquisitions.takeFirst();cb({{}, {"source_cancelled","Selection cancelled",{}}});}}
 void copy(const CopyPayload& p,std::function<void(Error)> cb) override {++copies;copied=p;copiedTexts.append(p.text);++revision;copiedRevision=revision;cb({});}
};
class OpaqueProvider final:public StorageProvider {
public:
 mutable QMutex mutex;QHash<QString,StorageReceipt> objects;std::atomic_int uploads{0},deletes{0},checks{0};bool loseReply=false,failUpload=false,allowDelete=true,slowDelete=false,wrongStatDestination=false;QObject* dispatcher=nullptr;
 std::function<void()> capabilitiesGate;
 std::function<Error(const Artifact&)> previewDownload;
 Error downloadPreviewSource(const StorageReceipt&,const Artifact& target,std::shared_ptr<std::atomic_bool>)override{
  return previewDownload(target);
 }
 // Unlocking the saved credentials an item's receipt names (#3174) always succeeds here.
 std::atomic_int unlocks{0};
 void unlockLinkCredentials(const StorageReceipt&,std::function<void(Error)> reply) override {++unlocks;reply({});}
 bool prepareUploads=false,deferChecks=false;QList<std::function<void()>> checkCompletions;
 // Read on upload worker threads and set by tests: atomic.
 std::atomic_bool deferUploads{false};QList<std::function<void()>> completions;QList<UploadRequest> requests;
 // Resumable uploads: journal before an uncertain end, and record each journal received.
 qint64 maximumObjectBytes=0;bool journalThenUnknown=false,journalThenFail=false;QList<QJsonObject> resumes;
 // Retired journals (#146): each one abandoned, and the error to answer with.
 QList<QJsonObject> abandoned;Error abandonError;std::function<void()> beforeAbandon;
 void abandonUpload(const Destination&,const QJsonObject& journal,std::function<void(Error)> cb) override {if(beforeAbandon)beforeAbandon();Error error;{QMutexLocker lock(&mutex);abandoned.append(journal);error=abandonError;}cb(error);}
 // Concurrent uploads (#28): requests the destination accepts at once, and names that fail.
 int concurrency=1;QSet<QString> failCandidates;
 // What a failed upload answers (#1692), such as a refused sign-in; a generic failure without it.
 Error uploadError;
 int maximumConcurrentRequests(const Destination&) const override {return concurrency;}
 // The session one operation holds around its requests to a destination that takes one
 // at a time (Proton keeps a signed-in helper in it): how many were opened and are open,
 // and how many requests ran outside one or off the thread that opened it.
 std::atomic_int sessionsOpened{0},sessionsOpen{0},requestsOutsideSession{0};std::atomic<std::thread::id> sessionThread{};
 std::shared_ptr<void> openSession(const Destination&) override {++sessionsOpened;++sessionsOpen;sessionThread=std::this_thread::get_id();return std::shared_ptr<void>(this,[this](void*){--sessionsOpen;});}
 // What the provider was asked to ready ahead of an operation, and how much of it is still held.
 std::atomic_int anticipations{0},anticipationsHeld{0};
 std::shared_ptr<void> anticipate(const Destination&) override {++anticipations;++anticipationsHeld;return std::shared_ptr<void>(this,[this](void*){--anticipationsHeld;});}
 void countRequest() {if(concurrency==1&&(sessionsOpen.load()!=1||sessionThread.load()!=std::this_thread::get_id()))++requestsOutsideSession;}
 QHash<QString,QString> deletionResults;std::function<void(const DeleteRequest&)> checkpointObserver;
 static QString fileId(const QString& candidate) {return "opaque:α/%?#:"+QString::fromLatin1(QCryptographicHash::hash(candidate.toUtf8(),QCryptographicHash::Sha256).toHex());}
 bool reportsUploadProgress() const override {return prepareUploads;}
 ProviderCapabilities capabilities(const Destination&) const override {if(capabilitiesGate)capabilitiesGate();ProviderCapabilities c{true,true,true,true,true,allowDelete,true,255,"Remove only the recorded opaque file revision"};c.previewDownload=bool(previewDownload);c.maximumObjectBytes=maximumObjectBytes;if(encryptable)c.encryptUnavailable.clear();if(pageable)c.pageUnavailable.clear();c.acceptedTypes=acceptedTypes;return c;}
 // #2079: whether this destination type can take an encrypted page (its Test check still decides).
 bool encryptable=false;
 // #2179: whether this destination type can show a put.gd page.
 bool pageable=false;
 // The only file types it takes (an image host, "Other uploads go to"); empty takes any.
 QStringList acceptedTypes;
 QString serializationKey(const Destination& d,const QJsonObject& ref,const QString& name) const override {return d.settings["workspace"].toString()+":"+(ref.isEmpty()?fileId(name):ref["fileId"].toString());}
 // Set by a test to make this destination's saved settings unusable from then on.
 std::atomic_bool refuseSettings{false};
 Error validateSettings(const QJsonObject& s) const override {if(refuseSettings)return {"config_invalid","This synthetic destination's settings were made unusable",{}};if(s.size()!=1||!s["workspace"].isString())return {"config_invalid","A workspace is required",{}};return {};}
 void checkName(const Destination&,const QString& name,std::function<void(NameCheck)> cb, std::shared_ptr<std::atomic_bool> cancellation = {}) override {if(cancellation&&cancellation->load()){cb({"inconclusive",{},{},{"cancelled","Synthetic name check cancelled",{}}});return;}++checks;countRequest();QMutexLocker lock(&mutex);auto id=fileId(name);auto found=objects.value(id);NameCheck r{objects.contains(id)?"present":"absent",{{"format",1},{"fileId",id}},found.concurrencyToken,{}};lock.unlock();if(deferChecks)QMetaObject::invokeMethod(dispatcher,[this,cb,r]{checkCompletions.append([cb,r]{cb(r);});},Qt::QueuedConnection);else cb(r);}
 void upload(const UploadRequest& request,std::function<void(UploadResult)> cb) override {
  ++uploads;countRequest();
  {QMutexLocker lock(&mutex);resumes.append(request.resume);}
  if(journalThenFail&&request.checkpoint){request.checkpoint({{"schemaVersion",1},{"uploadId","opaque-upload"}},[cb](Error e){cb({"failed",{},e?e:Error{"fixture_failed","Synthetic failure",{}}});});return;}
  if(journalThenUnknown&&request.checkpoint){request.checkpoint({{"schemaVersion",1},{"upload","opaque-resumable"}},[cb](Error e){cb({"unknown",{},e?e:Error{"fixture_interrupted","Synthetic interruption",{}}});});return;}
  if(prepareUploads&&request.progress)request.progress({"preparing",0,request.artifact.bytes});
  auto complete=[this,request,cb] {
   if(failUpload||failCandidates.contains(request.candidate)) {cb({"failed",{},uploadError?uploadError:Error{"fixture_failed","Synthetic failure",{}}});return;}
   QMutexLocker lock(&mutex);const auto id=request.objectReference["fileId"].toString();const auto existing=objects.value(id);
   if((request.condition=="absent"&&objects.contains(id))||(request.condition=="match"&&existing.concurrencyToken!=request.concurrencyToken)) {lock.unlock();cb({"collision",{}, {"precondition_changed","Synthetic collision",{}}});return;}
   StorageReceipt r;r.destination=request.destination;r.publicationId=request.publicationId;r.objectReference={{"format",1},{"fileId",id},{"revisionId","opaque-version!"+request.publicationId}};r.concurrencyToken="opaque-token!"+request.publicationId;r.directUrl="https://example.invalid/direct?file="+request.publicationId+"#unrelated";objects.insert(id,r);lock.unlock();cb({loseReply?"unknown":"uploaded",r,{}});
  };
  if(deferUploads) {QMetaObject::invokeMethod(dispatcher,[this,complete,request] {requests.append(request);completions.append(complete);},Qt::QueuedConnection);}else complete();
 }
 void stat(const StorageReceipt& receipt,std::function<void(StatResult)> cb) override {QMutexLocker lock(&mutex);auto id=receipt.objectReference["fileId"].toString();auto r=objects.value(id);if(wrongStatDestination)r.destination.settings["workspace"]="different-namespace";QString status=!objects.contains(id)?"missing":r.publicationId==receipt.publicationId?"own":"foreign";lock.unlock();cb({status,r,{}});}
 void reconcile(const UploadRequest& request,std::function<void(StatResult)> cb) override {QMutexLocker lock(&mutex);auto id=request.objectReference["fileId"].toString();auto r=objects.value(id);QString status=!objects.contains(id)?"missing":r.publicationId==request.publicationId?"own":"foreign";lock.unlock();cb({status,r,{}});}
 // A test's own deletion driver, in place of the one below.
 std::function<void(const DeleteRequest&,DurableCheckpoint,std::function<void(DeleteResult)>)> removeOverride;
 void remove(const DeleteRequest& request,DurableCheckpoint checkpoint,std::function<void(DeleteResult)> cb) override {
  if(removeOverride) {removeOverride(request,checkpoint,cb);return;}
  const QJsonObject progress{{"schemaVersion",1},{"phase","recorded-intent"},{"opaqueMutationId",request.receipt.publicationId}};
  checkpoint(progress,[this,request,progress,cb](Error e) {if(e) {cb({"failed",{},e});return;}if(checkpointObserver)checkpointObserver(request);++deletes;QMutexLocker lock(&mutex);auto id=request.receipt.objectReference["fileId"].toString();auto status=deletionResults.value(id,"removed");if(status=="removed")objects.remove(id);lock.unlock();if(slowDelete)std::thread([cb,status,progress] {std::this_thread::sleep_for(std::chrono::milliseconds(250));cb({status,progress,{}});}).detach();else cb({status,progress,{}});});
 }
};
inline QJsonObject configuration(const QString& root,bool local=false) {
 auto doc=Settings::defaults();auto actions=doc["actions"].toObject();for(const auto& action:Settings::actionNames()) {auto a=actions[action].toObject();a["destination"]=local?"local":"upload";a["profileId"]=local?QJsonValue(QJsonValue::Null):QJsonValue("test");actions[action]=a;}doc["actions"]=actions;
 if(!local)doc["profiles"]=QJsonArray{QJsonObject{{"id","test"},{"label","Synthetic opaque provider"},{"provider","opaque"},{"settings",QJsonObject{{"workspace","fixture-workspace"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}}};
 auto archive=doc["archive"].toObject();archive["root"]=root+"/archive";archive["keepUploads"]=local;doc["archive"]=archive;return doc;
}
inline ClipboardPayload textPayload() {ClipboardPayload p;p.kind="text";p.bytes="synthetic source content";return p;}
inline QString fixture(const QString& root,const QString& name,const QByteArray& bytes) {QFile f(root+"/"+name);if(!f.open(QIODevice::WriteOnly))return {};f.write(bytes);return f.fileName();}
}
