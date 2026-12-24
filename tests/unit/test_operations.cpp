#include <QCryptographicHash>
#include <QDirIterator>
#include "fixtures/U2Fixtures.h"
#include "core/LinkFormat.h"
#include "core/Log.h"
#include "core/SanitizedPng.h"
#include <QScopeGuard>
#include <utility>
#include <QSignalSpy>
#include <QRegularExpression>
#include <QSqlQuery>
#include <optional>
#include <QSqlDatabase>
#include <QUuid>
#include <QBuffer>
#include <QElapsedTimer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSemaphore>
#include <QImage>
#include <atomic>
#include <future>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "fixtures/Waits.h"
#endif
using namespace putgd;using namespace putgd::test;
class DeferredClipboardSource final:public SourceAdapter {
public:
 quint64 revision=0;std::optional<quint64> copiedRevision;int reads=0,copies=0;
 QString current="synthetic initial clipboard";CopyPayload proposed;ClipboardPayload payload=textPayload();
 bool workerReply=false,holdImports=false;QList<std::function<void(PayloadResult)>> imports;
 std::function<void(Error)> pending;
 quint64 clipboardRevision()const override{return revision;}
 std::optional<quint64> lastCopyRevision()const override{return copiedRevision;}
 QJsonObject capabilities()const override{return {};}
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> reply)override {
  ++reads;if(holdImports)imports.append(std::move(reply));else reply({payload,{}});
 }
 void cancelAcquisition()override{}
 void copy(const CopyPayload& payload,std::function<void(Error)> reply)override {
  QVERIFY2(!pending,"Two native clipboard commits overlapped");++copies;proposed=payload;pending=std::move(reply);
 }
 void acknowledge(Error error={}) {
  QVERIFY(pending);if(!error){current=proposed.text;copiedRevision=++revision;}
  auto reply=std::exchange(pending,{});
  if(workerReply){auto thread=QThread::create([reply,error]{reply(error);});thread->start();thread->wait();delete thread;}else reply(error);
 }
 void invalidateCopyEligibility()override {
  if(pending)std::exchange(pending,{})({"copy_suppressed","Synthetic unsent native commit cancelled",{}});
 }
};
// A destination whose link comes from a separate sharing step after the
// transfer, as Proton Drive's does (#478): uploads of `shareLater` names (or
// all of them) return no link, and share() waits until the test releases it.
class LateLinkProvider final:public StorageProvider {
public:
 OpaqueProvider storage;bool shareAll=false;QSet<QString> shareLater;QObject* dispatcher=nullptr;QList<std::function<void()>> shares;
 ProviderCapabilities capabilities(const Destination& d) const override {auto c=storage.capabilities(d);c.sharing=true;return c;}
 int maximumConcurrentRequests(const Destination& d) const override {return storage.maximumConcurrentRequests(d);}
 QString serializationKey(const Destination& d,const QJsonObject& o,const QString& n) const override {return storage.serializationKey(d,o,n);}
 Error validateSettings(const QJsonObject& s) const override {return storage.validateSettings(s);}
 void checkName(const Destination& d,const QString& n,std::function<void(NameCheck)> cb, std::shared_ptr<std::atomic_bool> cancellation = {}) override {storage.checkName(d,n,cb,cancellation);}
 void upload(const UploadRequest& r,std::function<void(UploadResult)> cb) override {
  const bool late=shareAll||shareLater.contains(r.candidate);
  storage.upload(r,[late,cb](UploadResult result){if(late)result.receipt.directUrl.clear();cb(result);});
 }
 void stat(const StorageReceipt& r,std::function<void(StatResult)> cb) override {storage.stat(r,cb);}
 void reconcile(const UploadRequest& r,std::function<void(StatResult)> cb) override {storage.reconcile(r,cb);}
 void remove(const DeleteRequest& r,DurableCheckpoint d,std::function<void(DeleteResult)> cb) override {storage.remove(r,d,cb);}
 void share(const ShareRequest& r,DurableCheckpoint durable,std::function<void(ShareResult)> cb) override {
  durable({{"schemaVersion",1},{"phase","intent"}},[this,r,cb](Error e){
   if(e){cb({"failed",r.receipt,{},e});return;}
   auto complete=[r,cb]{auto receipt=r.receipt;receipt.directUrl="https://example.invalid/shared#"+r.receipt.publicationId;cb({"shared",receipt,{},{}});};
   QMetaObject::invokeMethod(dispatcher,[this,complete]{shares.append(complete);},Qt::QueuedConnection);
  });
 }
};
class OperationsTest:public QObject {
 Q_OBJECT
private slots:
 void shutdownDiscardsLateBackgroundWork(){
  QTemporaryDir d;ProviderRegistry registry;registry.add("opaque",std::make_shared<OpaqueProvider>());
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});
  QVERIFY(settings.save(configuration(d.path()),{}));Source source;
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  operations.shutdown();
  auto called=std::make_shared<std::atomic_bool>(false);
  operations.background([called](Error&){called->store(true);return QJsonObject{};},
                        [called](Error,QJsonObject){called->store(true);});
  // Neither a worker nor a queued completion may retain the captures after shutdown.
  QCOMPARE(called.use_count(),1L);
  QVERIFY(!called->load());
 }
 void recoverPreviewsOnlyWithConsentAndVerifiedBytes(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});
  const auto config=configuration(d.path());QVERIFY(settings.save(config,{}));Source source;
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  HistoryService history(operations);HistoryStore journal(operations.databasePath());
  QByteArray png;QBuffer buffer(&png);QVERIFY(buffer.open(QIODevice::WriteOnly));
  QImage image(800,400,QImage::Format_RGB32);image.fill(Qt::blue);QVERIFY(image.save(&buffer,"PNG"));buffer.close();
  Operation op;op.id=QUuid::createUuid().toString(QUuid::WithoutBraces);op.created="2026-01-01T00:00:00.000Z";
  op.restore(OperationState::Completed);op.settings=settings.snapshot();
  const auto profile=config["profiles"].toArray().first().toObject();
  OperationItem item;auto& a=item.artifact;a.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
  a.category="images";a.name="synthetic.png";a.mime="image/png";a.bytes=png.size();a.sha256=QString::fromLatin1(QCryptographicHash::hash(png,QCryptographicHash::Sha256).toHex());
  item.uploadStatus="uploaded";item.receipt.destination={"opaque","test","rev",profile["settings"].toObject(),profile["credentials"].toObject()};
  item.receipt.publicationId="publication";item.receipt.objectReference={{"id","object"}};item.receipt.concurrencyToken="etag";
  item.local.status="saved";item.local.path=fixture(d.path(),"local.png",png);
  op.items={item};QVERIFY(!journal.saveOperation(op));
  int downloads=0;bool mismatch=true;QString temporary,refusal;
  provider->previewDownload=[&](const Artifact& target){
   ++downloads;temporary=target.path;if(!refusal.isEmpty())return Error{refusal,"synthetic refusal",{}};QFile file(temporary);auto bytes=png;if(mismatch)bytes[0]='!';
   if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size())return Error{"io","synthetic",{}};
   return Error{};
  };
  auto request=[&](QJsonObject params){
   QJsonObject answer;history.previewStorage(params,[&](Error e,QJsonObject result){QVERIFY2(!e,qPrintable(e.code));answer=result;});return answer;
  };
  auto status=[&]{return request({{"action","status"}});};
  auto run=[&](QJsonObject params){
   request(params);PUTGD_TRY_VERIFY(status()["state"]!="running");QCOMPARE(status()["state"].toString(),QString("done"));
  };
  const auto usage=request({{"action","usage"}});
  QCOMPARE(request({{"action","usage"}})["jobId"],usage["jobId"]);
  PUTGD_TRY_COMPARE(status()["state"].toString(),QString("done"));
  QCOMPARE(status()["missing"].toInt(),1);
  QCOMPARE(downloads,0);
  // Upload completion affects consent, but the stored byte counts stay valid.
  op.items[0].uploadStatus="failed";QVERIFY(!journal.saveOperation(op));
  QCOMPARE(status()["state"].toString(),QString("done"));
  run({{"action","scan"}});const auto oldTicket=status().value("jobId").toString();QVERIFY(!oldTicket.isEmpty());
  op.items[0].uploadStatus="uploaded";QVERIFY(!journal.saveOperation(op));
  QCOMPARE(status()["state"].toString(),QString("stale"));
  QString denied;
  history.previewStorage({{"action","restore"},{"jobId",oldTicket},{"allowRemote",true}},
   [&](Error e,QJsonObject){denied=e.code;});
  QCOMPARE(denied,QString("preview_scan_required"));
  // Losing a local file after the scan cannot silently add a download.
  run({{"action","scan"}});QCOMPARE(status()["local"].toInt(),1);
  QVERIFY(QFile::remove(item.local.path));
  run({{"action","restore"},{"jobId",status()["jobId"]},{"allowRemote",true}});
  QCOMPARE(downloads,0);QCOMPARE(status()["restored"].toInt(),0);
  QCOMPARE(fixture(d.path(),"local.png",png),item.local.path);
  run({{"action","scan"}});QCOMPARE(status()["local"].toInt(),1);
  run({{"action","restore"},{"jobId",status()["jobId"]}});QCOMPARE(status()["restored"].toInt(),1);
  const auto path=journal.detail(a.id)["previewPath"].toString();QCOMPARE(QImage(path).width(),256);
  run({{"action","clearDetails"},{"confirm",true}});QVERIFY(QFileInfo::exists(path));
  run({{"action","scan"}});QCOMPARE(status()["missing"].toInt(),0);
  // A same-length replacement never becomes a new preview. A corrupt
  // thumbnail counts as missing, and scan and local-only restore stay offline.
  auto replacement=png;replacement[0]='!';
  QCOMPARE(fixture(d.path(),"local.png",replacement),item.local.path);
  {QFile corrupt(path);QVERIFY(corrupt.open(QIODevice::WriteOnly));corrupt.write("broken");}
  run({{"action","scan"}});QCOMPARE(status()["remote"].toInt(),1);
  run({{"action","restore"},{"jobId",status()["jobId"]}});QCOMPARE(downloads,0);
  QVERIFY(QFile::remove(path));QVERIFY(QFile::remove(item.local.path));
  run({{"action","refresh"},{"id",a.id},{"allowRemote",true}});QCOMPARE(downloads,1);
  QVERIFY(!QFileInfo::exists(temporary));QVERIFY(!QFileInfo::exists(path));QCOMPARE(status()["failed"].toInt(),1);
  mismatch=false;run({{"action","refresh"},{"id",a.id},{"allowRemote",true}});
  QCOMPARE(downloads,2);QVERIFY(!QFileInfo::exists(temporary));QCOMPARE(QImage(path).width(),256);
  for(const auto* code:{"credential_setup_required","network_unavailable"}){
   refusal=code;
   run({{"action","refresh"},{"id",a.id},{"allowRemote",true}});
   QCOMPARE(status()["code"].toString(),refusal);QCOMPARE(QImage(path).width(),256);
  }
  const auto scan=request({{"action","scan"}});
  request({{"action","cancel"},{"jobId",scan["jobId"]}});
  PUTGD_TRY_COMPARE(status()["state"].toString(),QString("cancelled"));
  QCOMPARE(QImage(path).width(),256);
  run({{"action","scan"}});QCOMPARE(status()["missing"].toInt(),0);
  QCOMPARE(journal.list({}).total,1);QCOMPARE(provider->uploads.load(),0);
  // The old scan ticket cannot restore entries after a clear.
  const auto ticket=status().value("jobId").toString();QVERIFY(!ticket.isEmpty());
  QVERIFY(!journal.clear());QVERIFY(!QFileInfo::exists(path));
  QCOMPARE(status()["state"].toString(),QString("stale"));
  QVERIFY(!status().contains("missing"));
  QString reason;
  history.previewStorage({{"action","restore"},{"jobId",ticket},{"allowRemote",true}},
    [&](Error e,QJsonObject){reason=e.code;});
  QCOMPARE(reason,QString("preview_scan_required"));
  run({{"action","usage"}});QCOMPARE(status()["processed"].toInt(),0);
  // Change the journal before the queued completion can be delivered.
  a.id=QUuid::createUuid().toString(QUuid::WithoutBraces);op.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
  op.items={item};QVERIFY(!journal.saveOperation(op));
  QCOMPARE(status()["state"].toString(),QString("stale"));
  request({{"action","usage"}});QVERIFY(!journal.clear());
  PUTGD_TRY_COMPARE(status()["state"].toString(),QString("stale"));
  QVERIFY(!status().contains("missing"));
  run({{"action","usage"}});QCOMPARE(status()["processed"].toInt(),0);
  QCOMPARE(downloads,4);
 }

 void destinationAndLocalCopiesAreIndependent_data() {
  QTest::addColumn<bool>("destination");QTest::addColumn<bool>("localCopy");QTest::addColumn<bool>("inherit");QTest::addColumn<bool>("unconfiguredUpload");
  // A local-only action never uploads, whether set on the action or inherited, and an
  // unconfigured upload keeps its local copy without sending anything.
  QTest::newRow("local-only")<<false<<true<<false<<false;
  QTest::newRow("local-only-inherited")<<false<<true<<true<<false;
  QTest::newRow("unconfigured-with-local")<<false<<true<<false<<true;
 }
 void destinationAndLocalCopiesAreIndependent() {
  QFETCH(bool,destination);QFETCH(bool,localCopy);QFETCH(bool,inherit);QFETCH(bool,unconfiguredUpload);
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
  auto doc=configuration(d.path());auto archive=doc["archive"].toObject();archive["keepUploads"]=localCopy;doc["archive"]=archive;
  QJsonObject output{{"destination",destination||unconfiguredUpload?"upload":"local"},{"profileId",destination?QJsonValue("test"):QJsonValue(QJsonValue::Null)},{"publicationMode","default"}};
  auto actions=doc["actions"].toObject();for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["destination"]=inherit?QJsonValue("default"):output["destination"];action["profileId"]=inherit?QJsonValue(QJsonValue::Null):output["profileId"];actions[name]=action;}doc["actions"]=actions;if(inherit)doc["captureDefaults"]=output;QVERIFY(settings.save(doc,{}));
  Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());QString id;Error error;bool replied=false;operations.invoke("clipboard",[&](Error e,QJsonObject result){error=e;id=result["operationId"].toString();replied=true;});PUTGD_TRY_VERIFY(replied);
  if(!destination&&!localCopy){QCOMPARE(error.code,QString("output_required"));QVERIFY(id.isEmpty());QCOMPARE(source.reads,0);QCOMPARE(provider->uploads.load(),0);QCOMPARE(operations.diagnostics()["activeOperations"].toInt(),0);return;}
  QVERIFY2(!error,qPrintable(error.message));QVERIFY(!id.isEmpty());HistoryStore journal(operations.databasePath());PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);const auto op=journal.operation(id);QCOMPARE(op.items.size(),1);const auto item=op.items.first();QCOMPARE(provider->uploads.load(),destination?1:0);QCOMPARE(item.uploadStatus,destination?QString("uploaded"):QString("local_only"));QCOMPARE(item.local.status=="saved",localCopy);if(localCopy){QFile file(item.local.path);QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),source.payload.bytes);}
 }
 // Copy image from region (#2178) needs no output: with no destination and no
 // local copy, Capture region is refused, while Copy image puts the region's
 // pixels on the clipboard as a PNG without the source's metadata, and leaves no
 // file, journal row or History entry behind.
 void copyImageNeedsNoOutputAndLeavesNothingBehind() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
  auto doc=configuration(d.path());auto archive=doc["archive"].toObject();archive["keepUploads"]=false;doc["archive"]=archive;
  auto actions=doc["actions"].toObject();for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["destination"]="local";action["profileId"]=QJsonValue(QJsonValue::Null);actions[name]=action;}doc["actions"]=actions;QVERIFY(settings.save(doc,{}));
  Source source;source.payload.kind="image";source.payload.mime="image/png";source.payload.image=QImage(40,20,QImage::Format_ARGB32);source.payload.image.fill(QColor(10,200,30));source.payload.image.setPixelColor(3,4,QColor(250,1,2));
  source.payload.image.setText("Comment","CANARY-2178-metadata");
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  const auto invoke=[&](const QString& action,Error& error){QString id;bool replied=false;operations.invoke(action,[&](Error e,QJsonObject result){error=e;id=result["operationId"].toString();replied=true;});return waitFor([&]{return replied;})?id:QString();};
  Error refused;QVERIFY(invoke("region",refused).isEmpty());QCOMPARE(refused.code,QString("output_required"));QCOMPARE(source.reads,0);
  Error error;const auto id=invoke("copyimage",error);QVERIFY2(!error,qPrintable(error.message));QVERIFY(!id.isEmpty());
  QJsonObject record;const auto inspect=[&]{bool answered=false;operations.inspect(id,[&](Error e,QJsonObject result){QVERIFY(!e);record=result;answered=true;});return waitFor([&]{return answered;});};
  PUTGD_TRY_VERIFY(inspect()&&record["state"]=="completed");
  QCOMPARE(record["copyStatus"].toString(),QString("copied"));QCOMPARE(record["width"].toInt(),40);QCOMPARE(record["height"].toInt(),20);
  QCOMPARE(source.reads,1);QCOMPARE(source.copies,1);QCOMPARE(source.copied.kind,QString("image"));QCOMPARE(provider->uploads.load(),0);
  QVERIFY(source.copied.encodedImage.startsWith("\x89PNG"));QVERIFY(!source.copied.encodedImage.contains("CANARY-2178"));
  const auto copied=QImage::fromData(source.copied.encodedImage,"PNG");QCOMPARE(copied.size(),QSize(40,20));QCOMPARE(copied.pixelColor(3,4),QColor(250,1,2));QCOMPARE(copied.pixelColor(0,0),QColor(10,200,30));
  PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  // Nothing on disk: no journal row and no image file anywhere under the data or archive folders.
  {HistoryStore journal(operations.databasePath());Error missing;journal.operation(id,&missing);QVERIFY(missing);}
  QDirIterator files(d.path(),QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);
  while(files.hasNext()){QFile file(files.next());QVERIFY(file.open(QIODevice::ReadOnly));QVERIFY2(!file.readAll().contains("\x89PNG"),qPrintable(file.fileName()));}
 }
 // Cancel on a finished upload (#1433) is refused and leaves its row as it was:
 // a completed upload read as cancelled is hidden in History while its link is live.
 void cancellingAFinishedOperationKeepsItsOutcome() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject result){QVERIFY(!e);id=result["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());
  HistoryStore journal(operations.databasePath());PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  const auto before=journal.operation(id).toJson();QCOMPARE(provider->uploads.load(),1);
  Error error;bool replied=false;operations.cancel(id,[&](Error e,QJsonObject){error=e;replied=true;});PUTGD_TRY_VERIFY(replied);
  QCOMPARE(error.code,QString("operation_inactive"));QCOMPARE(journal.operation(id).toJson(),before);
 }
 void cancellingBeforeNativeCommitDoesNotWriteTheLink() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));DeferredClipboardSource source;
  source.payload.kind="files";for(int i=0;i<2;++i)source.payload.files.append(fixture(d.path(),QString("cancel-%1.txt").arg(i),"synthetic batch"));
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();if(source.pending)source.acknowledge();});QString id;
  // #2289: with each_link a batch's first link is copied as soon as its file finishes, before the second has.
  operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->completions.takeFirst()();PUTGD_TRY_COMPARE(source.copies,1);QVERIFY(source.pending);PUTGD_TRY_COMPARE(provider->completions.size(),1);
  operations.cancel(id,[](Error e,QJsonObject){QVERIFY(!e);});if(source.pending)source.acknowledge();provider->completions.takeFirst()();PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  QCOMPARE(source.current,QString("synthetic initial clipboard"));QCOMPARE(source.revision,quint64(0));QCOMPARE(journal.operation(id).stateName(),QString("cancelled"));QCOMPARE(journal.operation(id).copyStatus,QString("no_result"));QVERIFY(journal.operation(id).items.first().linkAvailable());
 }
 void cancelledListMemberIsRemovedFromAnUnsentNativeCommit() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});auto doc=configuration(d.path());auto prefs=doc["preferences"].toObject();prefs["uploadClipboardBehavior"]="list";doc["preferences"]=prefs;QVERIFY(settings.save(doc,{}));DeferredClipboardSource source;
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();if(source.pending)source.acknowledge();});QStringList ids;
  for(int i=0;i<2;++i){QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(source.reads,i+1);ids.append(id);}
  for(int i=0;i<2;++i){PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->completions.takeFirst()();}PUTGD_TRY_COMPARE(source.copies,1);QVERIFY(source.pending);
  operations.cancel(ids.first(),[](Error e,QJsonObject){QVERIFY(!e);});if(source.pending)source.acknowledge();
  PUTGD_TRY_VERIFY(source.copies==2||operations.diagnostics()["activeOperations"].toInt()==0);if(source.pending)source.acknowledge();PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  QCOMPARE(source.current,journal.operation(ids[1]).items.first().receipt.directUrl);QCOMPARE(journal.operation(ids[0]).copyStatus,QString("no_result"));QCOMPARE(journal.operation(ids[1]).copyStatus,QString("copied"));QCOMPARE(source.revision,quint64(1));
 }
 void resumedCopiesRecheckDurableRemoval_data() {QTest::addColumn<QString>("mode");QTest::newRow("each-link")<<QString("each_link");QTest::newRow("list")<<QString("list");}
 void resumedCopiesRecheckDurableRemoval() {
  QFETCH(QString,mode);QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});auto doc=configuration(d.path());auto prefs=doc["preferences"].toObject();prefs["uploadClipboardBehavior"]=mode;doc["preferences"]=prefs;QVERIFY(settings.save(doc,{}));DeferredClipboardSource source;
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryService history(operations);HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();for(auto imported:source.imports)imported({textPayload(),{}});source.imports.clear();if(source.pending)source.acknowledge();});QStringList ids;
  for(int i=0;i<2;++i){QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(source.reads,i+1);ids.append(id);}
  for(int i=0;i<2;++i){PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->completions.takeFirst()();}PUTGD_TRY_COMPARE(source.copies,1);QVERIFY(source.pending);PUTGD_TRY_COMPARE(journal.operation(ids[1]).stateName(),QString("completed"));
  source.holdImports=true;QString third;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);third=r["operationId"].toString();});PUTGD_TRY_COMPARE(source.imports.size(),1);QVERIFY(!source.pending);
  const QStringList removed{journal.operation(ids[0]).items.first().artifact.id};QJsonObject preview;history.prepareDelete(removed,[&](Error e,QJsonObject r){QVERIFY(!e);preview=r;});PUTGD_TRY_VERIFY(!preview.isEmpty());QVERIFY(!preview["acknowledgement"].toString().isEmpty());history.deleteConfirmed(removed,preview["acknowledgement"].toString(),[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(journal.detail(removed.first())["remoteStatus"].toString(),QString("removed"));
  source.imports.takeFirst()({textPayload(),{}});PUTGD_TRY_COMPARE(source.copies,2);QVERIFY(source.pending);QCOMPARE(source.proposed.text,journal.operation(ids[1]).items.first().receipt.directUrl);source.acknowledge();
  PUTGD_TRY_COMPARE(journal.operation(ids[0]).copyStatus,QString("no_result"));PUTGD_TRY_COMPARE(journal.operation(ids[1]).copyStatus,QString("copied"));PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->completions.takeFirst()();PUTGD_TRY_COMPARE(source.copies,3);source.acknowledge();PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QCOMPARE(source.current,journal.operation(third).items.first().receipt.directUrl);QCOMPARE(source.revision,quint64(2));QCOMPARE(provider->deletes.load(),1);
 }
 void deferredCopiesSerializeAndKeepPostCommitUserEdits_data() {
  QTest::addColumn<bool>("userChanged");QTest::addColumn<bool>("offThread");QTest::newRow("own-copies")<<false<<false;QTest::newRow("user-edit-before-callback-dispatch")<<true<<false;QTest::newRow("worker-reply")<<false<<true;QTest::newRow("worker-reply-with-user-edit")<<true<<true;
 }
 void deferredCopiesSerializeAndKeepPostCommitUserEdits() {
  QFETCH(bool,userChanged);QFETCH(bool,offThread);QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));DeferredClipboardSource source;source.workerReply=offThread;
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();if(source.pending)source.acknowledge();});QStringList ids;
  for(int i=0;i<2;++i){QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(source.reads,i+1);ids.append(id);}
  // The uploads share one name and its object lock, which either operation may take first
  // (#289): follow the operations in the order their uploads finish.
  QStringList finished;
  for(int i=0;i<2;++i) {
   PUTGD_TRY_COMPARE(provider->completions.size(),1);
   QString id;for(const auto& candidate:ids)if(provider->requests.last().artifact.path.contains(candidate))id=candidate;
   QVERIFY(!id.isEmpty());QVERIFY(!finished.contains(id));finished.append(id);provider->completions.takeFirst()();
   if(i==0){PUTGD_TRY_COMPARE(source.copies,1);QVERIFY(source.pending);}
   else {PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));QCOMPARE(source.copies,1);}
  }
  source.acknowledge();
  if(userChanged){++source.revision;source.current="synthetic user edit";}
  else {PUTGD_TRY_COMPARE(source.copies,2);source.acknowledge();}
  PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  QCOMPARE(journal.operation(finished[0]).copyStatus,QString("copied"));QCOMPARE(journal.operation(finished[1]).copyStatus,QString(userChanged?"suppressed":"copied"));
  QCOMPARE(source.copies,userChanged?1:2);QCOMPARE(source.current,userChanged?QString("synthetic user edit"):journal.operation(finished[1]).items.first().receipt.directUrl);
 }


 void cleanupBlocksRetriesUntilItsSnapshotFinishes() {
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  bool cleaned=false;operations.cleanup([&](Error e,QJsonObject){QVERIFY(!e);cleaned=true;});
  // No event dispatch between the snapshot and retry admission: even a fast
  // worker cannot deliver its session-thread completion yet.
  Error retryError,archiveError,secondCleanupError;operations.retry("synthetic-old-operation",[&](Error e,QJsonObject){retryError=e;});operations.retryLocalSave("synthetic-old-operation",[&](Error e,QJsonObject){archiveError=e;});operations.cleanup([&](Error e,QJsonObject){secondCleanupError=e;});
  QCOMPARE(retryError.code,QString("cleanup_busy"));QCOMPARE(archiveError.code,QString("cleanup_busy"));QCOMPARE(secondCleanupError.code,QString("cleanup_busy"));PUTGD_TRY_VERIFY(cleaned);
  bool retried=false;operations.retry("synthetic-old-operation",[&](Error e,QJsonObject){QCOMPARE(e.code,QString("operation_not_found"));retried=true;});PUTGD_TRY_VERIFY(retried);
 }


 void selectorCancellationIsTerminalWithoutPublication() {
  QTemporaryDir directory;ProviderRegistry registry;
  auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(directory.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
  QVERIFY(settings.save(configuration(directory.path()),{}));
  Source source;source.defer=true;
  OperationService operations(directory.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());QString id;
  operations.invoke("region",[&](Error error,QJsonObject response){QVERIFY(!error);id=response["operationId"].toString();});
  PUTGD_TRY_COMPARE(source.acquisitions.size(),1);
  source.acquisitions.takeFirst()({{}, {"cancelled","Selection cancelled",{}}});
  HistoryStore journal(operations.databasePath());
  PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("cancelled"));
  QVERIFY(journal.operation(id).cancelled);
  QCOMPARE(provider->uploads.load(),0);QCOMPARE(source.copies,0);
#ifdef __GLIBC__
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(operations.diagnostics()["memory"].toObject()["allocatorReclamationCount"].toInt(),1,5000);
#endif
 }
 void reconciliationCannotReplaceAcceptedDestination() {
  QTemporaryDir directory;
  ProviderRegistry registry;
  auto provider=std::make_shared<OpaqueProvider>();
  provider->loseReply=true;
  registry.add("opaque",provider);
  SettingsService settings(directory.filePath("config.json"),[&](auto id,auto value) {
   return registry.validate(id,value);
  });
  QVERIFY(settings.save(configuration(directory.path()),{}));
  Source source;
  source.payload=textPayload();
  OperationService operations(directory.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  QString id;
  operations.invoke("clipboard",[&](Error error,QJsonObject response) {
   QVERIFY(!error);
   id=response["operationId"].toString();
  });
  PUTGD_TRY_VERIFY(!id.isEmpty());
  HistoryStore journal(operations.databasePath());
  PUTGD_TRY_COMPARE(journal.operation(id).copyStatus,QString("no_result"));
  PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  const auto candidate=journal.operation(id).items[0].candidate;
  {
   QMutexLocker guard(&provider->mutex);
   QCOMPARE(provider->objects.size(),1);
   provider->objects.begin().value().destination.settings["workspace"]="different-destination";
  }
  bool accepted=false;
  operations.retry(id,[&](Error error,QJsonObject) {
   QVERIFY(!error);
   accepted=true;
  });
  PUTGD_TRY_VERIFY(accepted);
  PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  const auto item=journal.operation(id).items[0];
  QCOMPARE(item.uploadStatus,QString("unknown"));
  QCOMPARE(item.candidate,candidate);
  QVERIFY(item.receipt.directUrl.isEmpty());
  QCOMPARE(provider->uploads.load(),1);
  QCOMPARE(provider->deletes.load(),0);
 }
 void reverseCompletionCopiesBothLinksAndUserChangesRemainProtected() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;provider->concurrency=8;registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});auto doc=configuration(d.path());auto limits=doc["limits"].toObject();limits["concurrentUploads"]=2;doc["limits"]=limits;auto naming=doc["naming"].toObject();naming["mode"]="generated";doc["naming"]=naming;QVERIFY(settings.save(doc,{}));Source source;source.payload=textPayload();OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());QString older,newer;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);older=r["operationId"].toString();});ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);newer=r["operationId"].toString();});PUTGD_TRY_COMPARE(provider->completions.size(),2);HistoryStore journal(ops.databasePath());const auto marker=journal.operation(newer).items[0].publicationId;int newerIndex=provider->requests[0].publicationId==marker?0:1;auto complete=provider->completions.takeAt(newerIndex);provider->requests.removeAt(newerIndex);complete();PUTGD_TRY_COMPARE(source.copies,1);complete=provider->completions.takeFirst();complete();PUTGD_TRY_VERIFY_WITH_TIMEOUT(([&]{HistoryStore store(ops.databasePath());return store.operation(older).copyStatus=="copied";})(),5000);QCOMPARE(source.copies,2);HistoryStore store(ops.databasePath());QCOMPARE(store.operation(older).items[0].uploadStatus,QString("uploaded"));QCOMPARE(store.operation(newer).items[0].uploadStatus,QString("uploaded"));
  QString third;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);third=r["operationId"].toString();});PUTGD_TRY_COMPARE(provider->completions.size(),1);++source.revision;provider->completions.takeFirst()();PUTGD_TRY_VERIFY(([&]{HistoryStore s(ops.databasePath());return s.operation(third).copyStatus=="suppressed";})());QCOMPARE(source.copies,2);
 }
 void unknownRestartReconcilesWithoutNewUploadAndSnapshotsSettings() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->loseReply=true;registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();QString id,candidate;
  {OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_VERIFY(([&]{HistoryStore s(ops.databasePath());auto o=s.operation(id);return !o.items.isEmpty()&&o.items[0].uploadStatus=="unknown"&&o.copyStatus=="no_result";})());HistoryStore s(ops.databasePath());candidate=s.operation(id).items[0].candidate;}
  auto changed=configuration(d.path(),true);QVERIFY(settings.save(changed,settings.revision()));OperationService restarted(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(restarted.ready());QCOMPARE(provider->uploads.load(),1);bool accepted=false;restarted.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);accepted=true;});PUTGD_TRY_VERIFY(accepted);PUTGD_TRY_VERIFY(([&]{HistoryStore s(restarted.databasePath());auto o=s.operation(id);return o.items[0].uploadStatus=="uploaded";})());QCOMPARE(provider->uploads.load(),1);HistoryStore s(restarted.databasePath());auto op=s.operation(id);QCOMPARE(op.items[0].candidate,candidate);QCOMPARE(op.destination.profileId,QString("test"));QCOMPARE(op.items[0].receipt.destination.settings["workspace"].toString(),QString("fixture-workspace"));
 }
 void archiveFailureDoesNotStopUploadAndRetryUsesSpool() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});auto doc=configuration(d.path());auto archive=doc["archive"].toObject();archive["keepUploads"]=true;const auto blocker=fixture(d.path(),"blocked","synthetic");archive["root"]=blocker;doc["archive"]=archive;QVERIFY(settings.save(doc,{}));Source source;source.payload=textPayload();OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_COMPARE(source.copies,1);HistoryStore store(ops.databasePath());auto op=store.operation(id);QCOMPARE(op.items[0].uploadStatus,QString("uploaded"));QCOMPARE(op.items[0].local.status,QString("failed"));QVERIFY(QFile::remove(blocker));QVERIFY(QDir().mkpath(blocker));PUTGD_TRY_COMPARE(store.operation(id).copyStatus,QString("copied"));PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);bool done=false;ops.retryLocalSave(id,[&](Error e,QJsonObject){QVERIFY(!e);done=true;});PUTGD_TRY_VERIFY(done);op=store.operation(id);QCOMPARE(op.items[0].local.status,QString("saved"));QCOMPARE(provider->uploads.load(),1);QFile archived(op.items[0].local.path);QVERIFY(archived.open(QIODevice::ReadOnly));QCOMPARE(archived.readAll(),QByteArray("synthetic source content"));
 }
 void overwriteBatchMarksBothAndSkipsNeverCopy() {
  QTemporaryDir d;QDir().mkpath(d.filePath("a"));QDir().mkpath(d.filePath("b"));auto first=fixture(d.filePath("a"),"report.pdf","%PDF-1.4\nfixture-a"),second=fixture(d.filePath("b"),"report.pdf","%PDF-1.4\nfixture-b"),third=fixture(d.path(),"notes.txt","fixture-notes");ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});auto doc=configuration(d.path());doc["naming"]=QJsonObject{{"mode","original"},{"collisionPolicy","overwrite"}};QVERIFY(settings.save(doc,{}));Source source;source.payload.kind="files";source.payload.files={first,second,third};OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_COMPARE(source.copies,1);HistoryStore store(ops.databasePath());auto op=store.operation(id);QCOMPARE(op.items[0].uploadStatus,QString("conflict"));QCOMPARE(op.items[1].uploadStatus,QString("conflict"));QCOMPARE(op.items[2].uploadStatus,QString("uploaded"));QCOMPARE(provider->uploads.load(),1);QCOMPARE(source.copied.text,op.items[2].receipt.directUrl);
  doc["naming"]=QJsonObject{{"mode","original"},{"collisionPolicy","skip"}};QVERIFY(settings.save(doc,settings.revision()));source.payload.files={third};QString skipped;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);skipped=r["operationId"].toString();});PUTGD_TRY_VERIFY(([&]{auto o=store.operation(skipped);return o.copyStatus=="no_result";})());QCOMPARE(provider->uploads.load(),1);QCOMPARE(source.copies,1);QVERIFY(store.operation(skipped).items[0].receipt.publicationId.isEmpty());
 }
 void onlyTheResidentOwnerRecoversAbandonedStaging() {
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;const auto root=d.filePath("data"),staging=root+"/artifacts/.817effa3-cd94-4a25-b066-d85f7fbbdb9a-4c0b1d4a-13a3-46ba-9316-90859b0cfe4e";
  {OperationService owner(root,settings,registry,source);PUTGD_TRY_VERIFY(owner.ready());QVERIFY(QDir().mkpath(staging));const auto artifact=fixture(staging,"cad9f544-c88c-4d8e-875b-576db75867dd","unfinished synthetic bytes"),local=fixture(staging,"user-owned-copy.txt","user archive");OperationService second(root,settings,registry,source);QSignalSpy initialized(&second,&OperationService::initialized);PUTGD_TRY_COMPARE(initialized.count(),1);QVERIFY(!second.ready());QString code;second.invoke("clipboard",[&](Error e,QJsonObject){code=e.code;});QCOMPARE(code,QString("journal_busy"));QVERIFY(QFile::exists(artifact));QVERIFY(QFile::exists(local));}
  OperationService restarted(root,settings,registry,source);PUTGD_TRY_VERIFY(restarted.ready());QVERIFY(!QFile::exists(staging+"/cad9f544-c88c-4d8e-875b-576db75867dd"));QVERIFY(QFile::exists(staging+"/user-owned-copy.txt"));QCOMPARE(source.reads,0);QCOMPARE(source.copies,0);
 }
 // A failure that passes (a full disk, an I/O error, a database another tool holds) must not leave the resident unable to use its journal until
 // the next start, and until it recovers every reply names the real error (#1576).
 void failedJournalRecoveryIsRetriedAndNamesItsError() {
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;const auto root=d.filePath("data");
  QVERIFY(QDir().mkpath(root+"/history.sqlite"));  // the database cannot be opened: the first recovery fails
  OperationService operations(root,settings,registry,source);operations.setRecoveryRetryForTesting(40);
  PUTGD_TRY_VERIFY(operations.notReadyError().code=="history_io");QVERIFY(!operations.ready());
  QString code;operations.invoke("clipboard",[&](Error e,QJsonObject){code=e.code;});QCOMPARE(code,QString("history_io"));
  QVERIFY(QDir().rmdir(root+"/history.sqlite"));  // the fault passes
  PUTGD_TRY_VERIFY(operations.ready());QVERIFY(!operations.notReadyError());
 }
 // A lock that cannot be taken is retried too: QLockFile answers a stale lock it failed to remove (an I/O error) like a live owner, and a resident that
 // starts while its predecessor is still leaving must not stay refused for good (#1576).
 void journalLockHeldAtStartIsTakenOnceItIsReleased() {
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;const auto root=d.filePath("data");
  QVERIFY(QDir().mkpath(root));QLockFile owner(root+"/resident.lock");QVERIFY(owner.tryLock(0));
  OperationService second(root,settings,registry,source);second.setRecoveryRetryForTesting(40);
  PUTGD_TRY_VERIFY(second.notReadyError().code=="journal_busy");QVERIFY(!second.ready());
  owner.unlock();
  PUTGD_TRY_VERIFY(second.ready());
 }
 // A disk error can leave resident.lock empty or unreadable. Qt cannot verify such a lock as stale and put.gd adds no
 // reclaim of its own (a safe one needs a lock protocol across versions): it stays journal_busy, keeps retrying, and
 // tells the user the one manual step (#1576).
 void malformedJournalLockStaysBusyAndIsNeverRemoved() {
  QTemporaryDir d;ProviderRegistry registry;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));Source source;const auto root=d.filePath("data");
  QVERIFY(QDir().mkpath(root));const auto lockPath=root+"/resident.lock";
  {QFile f(lockPath);QVERIFY(f.open(QIODevice::WriteOnly|QIODevice::Truncate));QVERIFY(f.write("not a lock")>0);QVERIFY(f.flush());QVERIFY(f.setFileTime(QDateTime::currentDateTime().addSecs(-3600),QFileDevice::FileModificationTime));}
  QVERIFY(QFileInfo(lockPath).lastModified().secsTo(QDateTime::currentDateTime())>3000);   // the backdated time held
  OperationService ops(root,settings,registry,source);ops.setRecoveryRetryForTesting(40);
  PUTGD_TRY_VERIFY(ops.notReadyError().code=="journal_busy");
  const auto message=ops.notReadyError().message;
  QCOMPARE(message,QString("Couldn't lock put.gd's data folder. If no other put.gd is running, quit put.gd, remove %1 and start put.gd again.").arg(QDir::toNativeSeparators(lockPath)));
  QCOMPARE(ops.notReadyError().details["lockPath"].toString(),QDir::toNativeSeparators(lockPath));
  PUTGD_VERIFY_STEADY(!ops.ready(),500);   // several retries later: still busy
  QFile lock(lockPath);QVERIFY(lock.open(QIODevice::ReadOnly));QCOMPARE(lock.readAll(),QByteArray("not a lock"));
 }
 // A recovery that fails partway (here its deletion scan) is retried whole: the artifacts it recovered before the
 // failure are written, but that write must not clear the error and leave the resident ready with records unrecovered (#1576).
 void recoveryThatFailsAfterRecoveringArtifactsIsNotReady() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(configuration(d.path()),{}));const auto root=d.filePath("data"),id=QString("6f1d1f8e-5b0e-4f2b-9a51-0c7c2f0d6b11");
  {Operation accepted;accepted.id=id;accepted.action="clipboard";accepted.restore(OperationState::Acquiring);accepted.created="2026-10-07T00:00:00.000Z";accepted.settings=settings.snapshot();accepted.settingsRevision=settings.revision();accepted.destination={"opaque","test",settings.revision(),{{"workspace","fixture-workspace"}},{{"mode","session"},{"reference",QJsonValue::Null}}};HistoryStore store(root+"/history.sqlite");QVERIFY(!store.saveOperation(accepted));
   ArtifactStore artifacts(root+"/artifacts");QVERIFY(!artifacts.acquire(id,textPayload(),ResourceLimits{}).error);
  }
  // The deletion table's page becomes unreadable, as on a disk read error: its scan fails after the operations were recovered.
  const auto page=[&](bool readable){int rootPage=0;const auto name=QUuid::createUuid().toString();{auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(d.filePath("data/history.sqlite"));if(db.open()){QSqlQuery q(db);if(q.exec("SELECT rootpage FROM sqlite_master WHERE type='table' AND name='deletions'")&&q.next())rootPage=q.value(0).toInt();}}QSqlDatabase::removeDatabase(name);
   QFile file(d.filePath("data/history.sqlite"));if(rootPage<2||!file.open(QIODevice::ReadWrite))return false;file.seek(16);const auto size=file.read(2);const qint64 pageSize=size.size()==2?((uchar(size[0])<<8)|uchar(size[1])):0;if(pageSize<512)return false;
   file.seek((rootPage-1)*pageSize);return file.write(QByteArray(1,readable?char(0x0d):char(0)))==1&&file.flush();};
  QVERIFY(page(false));
  Source source;OperationService ops(root,settings,registry,source);ops.setRecoveryRetryForTesting(40);
  PUTGD_TRY_VERIFY(ops.notReadyError().code=="history_io");PUTGD_VERIFY_STEADY(!ops.ready(),200);
  QVERIFY(page(true));
  PUTGD_TRY_VERIFY(ops.ready());HistoryStore store(root+"/history.sqlite");const auto recovered=store.operation(id);QCOMPARE(recovered.stateName(),QString("interrupted"));QCOMPARE(recovered.items.size(),1);
 }
 void committedAcquisitionRecoversAfterMissingItemCheckpoint() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(configuration(d.path()),{}));const auto root=d.filePath("data"),id=QString("2e0c5cf4-ce1a-4c36-979d-e56c7d28c9e5");Operation accepted;accepted.id=id;accepted.action="clipboard";accepted.restore(OperationState::Acquiring);accepted.created="2026-10-07T00:00:00.000Z";accepted.settings=settings.snapshot();accepted.settingsRevision=settings.revision();accepted.destination={"opaque","test",settings.revision(),{{"workspace","fixture-workspace"}},{{"mode","session"},{"reference",QJsonValue::Null}}};HistoryStore store(root+"/history.sqlite");QVERIFY(!store.saveOperation(accepted));ArtifactStore artifacts(root+"/artifacts");auto acquired=artifacts.acquire(id,textPayload(),ResourceLimits{});QVERIFY(!acquired.error);Source source;source.payload=textPayload();OperationService ops(root,settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());auto recovered=store.operation(id);QCOMPARE(recovered.stateName(),QString("interrupted"));QCOMPARE(recovered.items.size(),1);QCOMPARE(recovered.items[0].artifact.sha256,acquired.artifacts[0].sha256);QCOMPARE(provider->uploads.load(),0);QCOMPARE(source.reads,0);bool retried=false;ops.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(store.operation(id).items[0].uploadStatus,QString("uploaded"));QVERIFY(!store.operation(id).items[0].candidate.isEmpty());QCOMPARE(provider->uploads.load(),1);QCOMPARE(source.reads,0);
 }
 void resumableUploadJournalSurvivesForRetry() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->journalThenUnknown=true;registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;source.payload=textPayload();OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
  HistoryStore store(ops.databasePath());bool earlyAnswered=false;Error earlyError;
  // Synchronously observe the durable result before finish() can release its
  // owner. This forces the ordering that the old inspect/poll occasionally saw
  // under contention, without sleeps or a production scheduling hook.
  const auto connection=connect(&ops,&OperationService::changed,this,[&](const QString& changed){
   if(earlyAnswered||store.operation(changed).stateName()!="partial")return;
   ops.retry(changed,[&](Error error,QJsonObject){earlyError=error;earlyAnswered=true;});
  });
  const auto disconnectEarly=qScopeGuard([&]{disconnect(connection);});
  QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
  PUTGD_TRY_VERIFY(earlyAnswered);disconnect(connection);
  QCOMPARE(earlyError.code,QString("operation_settling"));  // the outcome is out, the slot not yet free (#1578)
  QJsonObject op;PUTGD_TRY_VERIFY([&]{auto done=std::make_shared<bool>(false);ops.inspect(id,[&op,done](Error,QJsonObject r){op=r;*done=true;});if(!putgd::test::waitFor([&]{return *done;}))return false;return op["state"]=="partial";}());
  QCOMPARE(op["items"].toArray()[0].toObject()["uploadStatus"].toString(),QString("unknown"));
  // The journal is durable on the item but never part of the public operation.
  QVERIFY(!op["items"].toArray()[0].toObject().contains("uploadJournal"));
  Error error;const auto saved=store.operation(id,&error);QVERIFY(!error);
  QCOMPARE(saved.items[0].uploadJournal,QJsonObject({{"schemaVersion",1},{"upload","opaque-resumable"}}));
  // The worker's durable partial state precedes finish()/clipboard bookkeeping.
  // Wait for the owner to release the operation, rather than racing retry()
  // against that separate completion (which answers operation_settling).
  PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
  provider->journalThenUnknown=false;bool retried=false;ops.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);
  PUTGD_TRY_COMPARE(provider->uploads.load(),2);PUTGD_TRY_VERIFY(!ops.storageActive()&&ops.activeObservations().isEmpty());
  QMutexLocker lock(&provider->mutex);QVERIFY(provider->resumes[0].isEmpty());QCOMPARE(provider->resumes[1],saved.items[0].uploadJournal);
 }
 // History offers Retry once the outcome is stored, while the operation still holds its slot until its link copy is
 // recorded. A Retry in that gap is answered operation_settling (try again in a moment), the operation reports
 // settling meanwhile, and the same Retry succeeds once the slot is free. A running operation stays operation_busy (#1578).
 void retryWhileTheOutcomeSettlesIsAnsweredSettlingThenSucceeds() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));DeferredClipboardSource source;
  source.payload.kind="files";for(int i=0;i<2;++i)source.payload.files.append(fixture(d.path(),QString("settle-%1.txt").arg(i),"synthetic batch"));
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();if(source.pending)source.acknowledge();});
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
  PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->completions.takeFirst()();                         // the first file is uploaded
  PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->failUpload=true;provider->completions.takeFirst()();  // the second fails
  // The outcome is stored and visible; the link copy still waits, so the operation holds its slot.
  PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("partial"));PUTGD_TRY_VERIFY(source.pending);
  provider->failUpload=false;provider->deferUploads=false;
  const auto inspect=[&]{QJsonObject op;bool done=false;operations.inspect(id,[&](Error,QJsonObject r){op=r;done=true;});return putgd::test::waitFor([&]{return done;})?op:QJsonObject{};};
  QVERIFY(inspect()["settling"].toBool());
  Error early;bool answered=false;operations.retry(id,[&](Error e,QJsonObject){early=e;answered=true;});
  PUTGD_TRY_VERIFY(answered);QCOMPARE(early.code,QString("operation_settling"));QCOMPARE(provider->uploads.load(),2);
  source.acknowledge();PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QVERIFY(!inspect().contains("settling"));
  Error again;answered=false;operations.retry(id,[&](Error e,QJsonObject){again=e;answered=true;});PUTGD_TRY_VERIFY(answered);QVERIFY2(!again,qPrintable(again.code));
  PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));QCOMPARE(provider->uploads.load(),3);
  PUTGD_TRY_VERIFY([&]{if(source.pending)source.acknowledge();return operations.diagnostics()["activeOperations"].toInt()==0;}());
  // A Retry of an operation that is genuinely running is still operation_busy.
  provider->deferUploads=true;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_COMPARE(provider->completions.size(),1);
  Error running;answered=false;operations.retry(id,[&](Error e,QJsonObject){running=e;answered=true;});PUTGD_TRY_VERIFY(answered);QCOMPARE(running.code,QString("operation_busy"));
 }
 // A Retry of a settling operation is answered by that operation's own state before anything else: not queue_full when
 // the slots are full, and never queued behind an artifact cleanup to run later without a second request (#1578).
 void settlingRetryIsRefusedBeforeCapacityAndNeverQueuedBehindCleanup() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;provider->concurrency=8;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});
  auto document=configuration(d.path());auto limits=document["limits"].toObject();limits["pendingOperations"]=1;limits["concurrentUploads"]=1;document["limits"]=limits;QVERIFY(settings.save(document,{}));
  DeferredClipboardSource source;source.payload.kind="files";for(int i=0;i<2;++i)source.payload.files.append(fixture(d.path(),QString("order-%1.txt").arg(i),"synthetic batch"));
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();if(source.pending)source.acknowledge();});
  QString settlingId;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);settlingId=r["operationId"].toString();});
  PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->completions.takeFirst()();
  PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->failUpload=true;provider->completions.takeFirst()();provider->failUpload=false;
  PUTGD_TRY_COMPARE(journal.operation(settlingId).stateName(),QString("partial"));PUTGD_TRY_VERIFY(source.pending);   // settling: its link copy waits
  // A second operation fills the last slot.
  source.payload=textPayload();QString runningId;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);runningId=r["operationId"].toString();});PUTGD_TRY_COMPARE(provider->completions.size(),1);
  QCOMPARE(operations.diagnostics()["activeOperations"].toInt(),2);
  const auto ask=[&](auto call){Error error;bool answered=false;call([&](Error e,QJsonObject){error=e;answered=true;});return std::make_pair(answered,error);};
  {auto [answered,error]=ask([&](JsonReply r){operations.retry(settlingId,r);});QVERIFY(answered);QCOMPARE(error.code,QString("operation_settling"));}
  {auto [answered,error]=ask([&](JsonReply r){operations.retryLocalSave(settlingId,r);});QVERIFY(answered);QCOMPARE(error.code,QString("operation_settling"));}
  {auto [answered,error]=ask([&](JsonReply r){operations.retry(runningId,r);});QVERIFY(answered);QCOMPARE(error.code,QString("operation_busy"));}
  // An automatic cleanup pass is running: the Retry is still answered at once, not queued behind it.
  operations.cleanupExpired();
  {auto [answered,error]=ask([&](JsonReply r){operations.retry(settlingId,r);});QVERIFY(answered);QCOMPARE(error.code,QString("operation_settling"));}
  {auto [answered,error]=ask([&](JsonReply r){operations.retryLocalSave(settlingId,r);});QVERIFY(answered);QCOMPARE(error.code,QString("operation_settling"));}
  provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();
  PUTGD_TRY_VERIFY([&]{if(source.pending)source.acknowledge();return operations.diagnostics()["activeOperations"].toInt()==0;}());
  PUTGD_COMPARE_STEADY(provider->uploads.load(),3,300);   // nothing that was refused ran later
 }
 // #202: retention applies without the user, on the resident's own clock.
 void automaticCleanupAppliesRetentionWithoutTheUser() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->journalThenFail=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(configuration(d.path()),{}));
  QCOMPARE(settings.snapshot().failedArtifactDays,7);
  Source source;source.payload=textPayload();OperationService ops(d.filePath("data"),settings,registry,source);
  auto now=QDateTime::currentDateTimeUtc();ops.setClockForTesting([&]{return now;});ops.setCleanupScheduleForTesting({0,60*60*1000,60*1000,50});
  const auto last=[&]{return ops.diagnostics()["artifactCleanup"].toObject()["last"].toObject();};
  const auto passAt=[&](const QDateTime& at){return last()["finished"].toString()==at.toString(Qt::ISODateWithMs)&&!ops.diagnostics()["artifactCleanup"].toObject()["running"].toBool();};
  // A pass runs after journal recovery (a minute later by default), with nobody asking.
  PUTGD_TRY_VERIFY(ops.ready());PUTGD_TRY_VERIFY(passAt(now));QCOMPARE(last()["trigger"].toString(),QString("automatic"));QCOMPARE(last()["removedOperations"].toInt(),0);
  QCOMPARE(ops.diagnostics()["artifactCleanup"].toObject()["intervalMs"].toInt(),60*60*1000);
  QStringList ids;
  for(int i=0;i<4;++i){QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());
   PUTGD_TRY_VERIFY(([&]{HistoryStore store(ops.databasePath());return QStringList({"partial","failed"}).contains(store.operation(id).stateName());})());PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);ids<<id;}
  HistoryStore store(ops.databasePath());QStringList spools;for(const auto& id:ids)spools<<store.operation(id).items[0].artifact.path;
  // Manual cleanup drops the detailed preview and keeps the thumbnail.
  const auto name=store.operation(ids.first()).items.first().artifact.id+".png";
  const auto preview=d.filePath("data/previews/detail/"+name),thumbnail=d.filePath("data/previews/"+name);
  QVERIFY(QDir().mkpath(QFileInfo(preview).path()));
  for(const auto& path:{preview,thumbnail}){QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write("png");}
  // Six days on, every failed artifact stays for Retry.
  now=now.addDays(6);ops.cleanupExpired();PUTGD_TRY_VERIFY(passAt(now));
  QCOMPARE(last()["removedOperations"].toInt(),0);QVERIFY(provider->abandoned.isEmpty());for(const auto& spool:spools)QVERIFY(QFile::exists(spool));
  // Past retention a pass takes at most its batch, aborting each retained upload (#146).
  ops.setCleanupScheduleForTesting({0,60*60*1000,60*60*1000,1});now=now.addDays(2);ops.cleanupExpired();PUTGD_TRY_VERIFY(passAt(now));
  QCOMPARE(last()["removedOperations"].toInt(),1);QCOMPARE(last()["abortedUploads"].toInt(),1);QVERIFY(last()["more"].toBool());QCOMPARE(provider->abandoned.size(),1);
  QCOMPARE(int(std::count_if(spools.begin(),spools.end(),[](const QString& path){return !QFile::exists(path);})),1);QVERIFY(QFile::exists(preview));
  // A Retry during a pass stops it at the next operation and runs once it ends,
  // and a manual cleanup waits for it too instead of failing.
  ops.setCleanupScheduleForTesting({0,60*60*1000,60*60*1000,50});
  QSemaphore entered,release;std::atomic_bool block{true};provider->beforeAbandon=[&]{if(block.exchange(false)){entered.release();release.acquire();}};
  auto unblock=qScopeGuard([&]{release.release();});
  now=now.addSecs(60);ops.cleanupExpired();QVERIFY(entered.tryAcquire(1,10000));
  QStringList remaining;for(int i=0;i<ids.size();++i)if(QFile::exists(spools[i]))remaining<<ids[i];QCOMPARE(remaining.size(),3);std::sort(remaining.begin(),remaining.end());
  const auto retried=remaining.last();Error retryError;bool retryAnswered=false,manualAnswered=false;QJsonObject manual;
  ops.retry(retried,[&](Error e,QJsonObject){retryError=e;retryAnswered=true;});
  ops.cleanup([&](Error e,QJsonObject r){QVERIFY(!e);manual=r;manualAnswered=true;});
  putgd::test::settle(100);PUTGD_TRY_VERIFY(!retryAnswered);PUTGD_TRY_VERIFY(!manualAnswered);
  release.release();unblock.dismiss();
  PUTGD_TRY_VERIFY(retryAnswered);QVERIFY2(!retryError,qPrintable(retryError.message));PUTGD_TRY_VERIFY(manualAnswered);
  // The pass ended after the operation it was on; the Retry kept its own artifact.
  QCOMPARE(QFile::exists(spools[ids.indexOf(remaining.first())]),false);QVERIFY(QFile::exists(spools[ids.indexOf(retried)]));
  QCOMPARE(manual["trigger"].toString(),QString("manual"));QVERIFY(!QFile::exists(preview));QVERIFY(QFile::exists(thumbnail));
  PUTGD_TRY_VERIFY(ops.activeObservations().isEmpty());ops.shutdown();provider->beforeAbandon={};
 }
 // One request with several files (a file manager selection, a folder uploaded file by file) follows the
 // user's setting (#2289): each_link copies every file's link on its own as that file finishes, one link
 // per copy and never a joined list, so the clipboard ends with the last to finish; "list" copies one list
 // in file order once the last file is done (#2127).
 // #2180: a pasted link must render as what it is. Image syntax only where a browser draws the
 // linked bytes; a file name can never end the link text, start markup or split the line.
 void linkFormatWritesMarkdownAndHtmlSafely() {
  using namespace linkformat;
  auto item=[](const QString& provider,const QString& mime,const QString& url,const QString& name,bool encrypted=false){OperationItem i;i.uploadStatus="uploaded";i.receipt.directUrl=url;i.receipt.destination.providerId=provider;i.artifact.mime=mime;i.artifact.name=name;if(encrypted)i.encrypt={{"status","encrypted"},{"key","v1.synthetic"}};return i;};
  const auto png=item("s3","image/png","https://bucket.example/shot.png","shot.png");
  QCOMPARE(text(png,"link"),QString("https://bucket.example/shot.png"));
  QCOMPARE(text(png,"markdown"),QString("![shot.png](https://bucket.example/shot.png)"));
  QCOMPARE(text(png,"html"),QString("<img src=\"https://bucket.example/shot.png\" alt=\"shot.png\">"));
  // Share pages, players, put.gd's decrypting page and other files are links, not pictures.
  QCOMPARE(text(item("proton-drive","image/png","https://drive.example/urls/X#k","shot.png"),"markdown"),QString("[shot.png](https://drive.example/urls/X#k)"));
  QCOMPARE(text(item("nextcloud","image/png","https://cloud.example/s/X","shot.png"),"markdown"),QString("[shot.png](https://cloud.example/s/X)"));
  QCOMPARE(text(item("s3","video/mp4","https://bucket.example/clip.mp4","clip.mp4"),"html"),QString("<a href=\"https://bucket.example/clip.mp4\">clip.mp4</a>"));
  QCOMPARE(text(item("s3","image/png","https://bucket.example/k3Xq.html","shot.png",true),"markdown"),QString("[Encrypted file](https://bucket.example/k3Xq.html#v1.synthetic)"));
  QVERIFY(showsImage(item("custom-http","image/png","https://host.example/i/abc.PNG?x=1","a.png")));
  QVERIFY(!showsImage(item("custom-http","image/png","https://host.example/view/abc","a.png")));
  // #2213: a WebDAV link without a Link address is the file's own WebDAV address, which asks for the
  // sign-in, so it is a link; with a Link address elsewhere it is the picture.
  auto dav=[&](const QString& url){auto i=item("webdav","image/png",url,"shot.png");i.receipt.objectReference={{"target","https://dav.example:443/up/shot.png"}};return i;};
  QCOMPARE(text(dav("https://dav.example/up/shot.png"),"markdown"),QString("[shot.png](https://dav.example/up/shot.png)"));
  QCOMPARE(text(dav("https://cdn.example/up/shot.png"),"markdown"),QString("![shot.png](https://cdn.example/up/shot.png)"));
  const QJsonObject record{{"link","https://dav.example/up/shot.png"},{"name","shot.png"},{"mime","image/png"},{"receipt",QJsonObject{{"destination",QJsonObject{{"providerId","webdav"}}},{"objectReference",QJsonObject{{"target","https://dav.example:443/up/shot.png"}}}}}};
  QCOMPARE(recordText(record,"html"),QString("<a href=\"https://dav.example/up/shot.png\">shot.png</a>"));
  const QJsonObject shortened{{"link","https://short.example/x"},{"name","shot.png"},{"mime","image/png"},
   {"receipt",QJsonObject{{"directUrl","https://host.example/i/abc.png"},{"destination",QJsonObject{{"providerId","custom-http"}}}}}};
  QCOMPARE(recordText(shortened,"markdown"),QString("![shot.png](https://short.example/x)"));
  // Escaping: the name stays text, the URL stays one destination, the list stays one link per line.
  QCOMPARE(text("https://e.example/a.png","a]b*c_d`e<f&g!|h\\i[j",false,"markdown"),QString("[a\\]b\\*c\\_d\\`e\\<f\\&g\\!\\|h\\\\i\\[j](https://e.example/a.png)"));
  QCOMPARE(text("https://e.example/a b(1).png","x",true,"markdown"),QString("![x](<https://e.example/a b(1).png>)"));
  // A backslash in <…> would still escape the next character, or a final one the closing >.
  QCOMPARE(text("https://e.example/a\\_b\\","x",false,"markdown"),QString("[x](<https://e.example/a\\\\_b\\\\>)"));
  QCOMPARE(text("https://e.example/?a=1&b=\"2\"","<b> 'q' & \"z\"",true,"html"),QString("<img src=\"https://e.example/?a=1&amp;b=&quot;2&quot;\" alt=\"&lt;b&gt; &#39;q&#39; &amp; &quot;z&quot;\">"));
  QCOMPARE(text("https://e.example/a","line\nbreak here",false,"markdown"),QString("[line break here](https://e.example/a)"));
  QCOMPARE(text("https://e.example/a","",false,"markdown"),QString("[file](https://e.example/a)"));
  QVERIFY(text(QString(),"x",true,"markdown").isEmpty());
  // A destination decodes character references: one that is really part of the URL stays literal.
  QCOMPARE(text("https://e.example/a&amp;b.png?x=1&y=2","x",true,"markdown"),QString("![x](https://e.example/a\\&amp;b.png?x=1&y=2)"));
 }
 // #2180: automatic copies, Copy result and History's copies all write the chosen format: a single
 // upload's own copy, each_link's copy of every file in a batch (#2289), and list mode's one-list copy.
 // #478: Proton Drive's link arrives from the sharing step, after the file's
 // transfer has settled. each_link must still copy it.
 // With the sensitive text check on, the check's editor may still turn Encrypt on, and an encrypted
 // upload reaches nothing before it is encrypted (#2079): the destination's warm-up waits for enqueue.
 // A destination that can never encrypt (Proton Drive) gets it when the action is invoked, during the
 // capture; an upload that asks for encryption gets none at all.
 // Reads are not writes: a final row that was saved but could not be read back, or a Retry local save whose first read
 // fails, does not mark the operation (#1579).
 void failedHistoryReadsAreNotRemembered() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();
  OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
  ops.setFinalReadbackFailureForTesting(true);
  QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
  PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);ops.setFinalReadbackFailureForTesting(false);
  {HistoryStore journal(ops.databasePath());QCOMPARE(journal.operation(id).stateName(),QString("completed"));}   // the write landed
  PUTGD_COMPARE_STEADY(ops.diagnostics()["unsavedHistoryResults"].toInt(),0,200);
  // The operations table's page becomes unreadable: Retry local save's first read fails, and nothing is remembered.
  const auto path=ops.databasePath();
  const auto page=[&](bool readable){int rootPage=0;const auto name=QUuid::createUuid().toString();{auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(path);if(db.open()){QSqlQuery q(db);if(q.exec("SELECT rootpage FROM sqlite_master WHERE type='table' AND name='operations'")&&q.next())rootPage=q.value(0).toInt();}}QSqlDatabase::removeDatabase(name);
   QFile file(path);if(rootPage<2||!file.open(QIODevice::ReadWrite))return false;file.seek(16);const auto size=file.read(2);const qint64 pageSize=size.size()==2?((uchar(size[0])<<8)|uchar(size[1])):0;if(pageSize<512)return false;
   file.seek((rootPage-1)*pageSize);return file.write(QByteArray(1,readable?char(0x0d):char(0)))==1&&file.flush();};
  QVERIFY(page(false));auto restore=qScopeGuard([&]{page(true);});
  Error error;bool answered=false;ops.retryLocalSave(id,[&](Error e,QJsonObject){error=e;answered=true;});PUTGD_TRY_VERIFY(answered);QCOMPARE(error.code,QString("history_io"));
  PUTGD_COMPARE_STEADY(ops.diagnostics()["unsavedHistoryResults"].toInt(),0,200);
 }
 // A Retry local save whose outcome write is refused still reports the operation as it was, so the tray can name the
 // files that failed; the write failure is carried apart from it (#1579).
 void refusedLocalSaveWriteKeepsTheOperationSnapshot() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();
  OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
  QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
  QSignalSpy failures(&ops,&OperationService::operationError);
  // Another connection holds the write lock: the Retry local save can read the operation, and its write is refused
  // once the bounded 25 s write retry window ends.
  const auto name=QUuid::createUuid().toString();auto release=qScopeGuard([&]{QSqlDatabase::removeDatabase(name);});
  {auto holder=QSqlDatabase::addDatabase("QSQLITE",name);holder.setDatabaseName(ops.databasePath());QVERIFY(holder.open());QVERIFY(QSqlQuery(holder).exec("BEGIN IMMEDIATE"));}
  Error error;bool answered=false;ops.retryLocalSave(id,[&](Error e,QJsonObject){error=e;answered=true;});PUTGD_TRY_VERIFY_WITH_TIMEOUT(answered,30000);QCOMPARE(error.code,QString("history_io"));
  {auto holder=QSqlDatabase::database(name,false);QSqlQuery(holder).exec("ROLLBACK");holder.close();}
  QCOMPARE(failures.count(),1);const auto snapshot=failures.first().at(1).toJsonObject();
  QCOMPARE(snapshot["id"].toString(),id);QCOMPARE(snapshot["items"].toArray().size(),1);QVERIFY(!snapshot.contains("writeFailed"));
  QCOMPARE(ops.diagnostics()["unsavedHistoryResults"].toInt(),1);
 }
 void zeroRetentionAndActiveRetryPreserveArtifacts() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->failUpload=true;registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});auto doc=configuration(d.path());auto retention=doc["retention"].toObject();retention["failedArtifactDays"]=0;doc["retention"]=retention;QVERIFY(settings.save(doc,{}));Source source;source.payload=textPayload();OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(([&]{HistoryStore store(ops.databasePath());return store.operation(id).copyStatus=="no_result";})());HistoryStore store(ops.databasePath());auto op=store.operation(id);op.created="2000-01-01T00:00:00.000Z";QVERIFY(!store.saveOperation(op));const auto spool=op.items[0].artifact.path;bool cleaned=false;ops.cleanup([&](Error e,QJsonObject r){QVERIFY(!e);QCOMPARE(r["removedOperations"].toInt(),0);cleaned=true;});PUTGD_TRY_VERIFY(cleaned);QVERIFY(QFile::exists(spool));
  provider->failUpload=false;provider->deferUploads=true;provider->dispatcher=this;ops.retry(id,[](Error e,QJsonObject){QVERIFY(!e);});cleaned=false;ops.cleanup([&](Error e,QJsonObject r){QVERIFY(!e);QCOMPARE(r["removedOperations"].toInt(),0);cleaned=true;});PUTGD_TRY_VERIFY(cleaned);QVERIFY(QFile::exists(spool));PUTGD_TRY_COMPARE(provider->completions.size(),1);provider->completions.takeFirst()();PUTGD_TRY_VERIFY(([&]{return store.operation(id).items[0].uploadStatus=="uploaded";})());
 }

 // #3259: dropping pure-progress saves keeps every crash-recovery barrier intact across
 // plain uploads, cancellations, multi-destination splits and encrypted uploads; stored uploads
 // retry transient busy locks instead of failing; and shutdown flushes queued writes.
 void reducedSavesPreserveCrashRecoveryAcrossAllBoundaries() {
  const auto copyTree=[](const QString& from,const QString& to){
   QDir().mkpath(to);
   QDirIterator it(from,QDir::Files|QDir::NoDotAndDotDot,QDirIterator::Subdirectories);
   while(it.hasNext()){
    const auto src=it.next();
    const auto rel=QDir(from).relativeFilePath(src);
    // Simulate a dead process: never copy the live resident's resident.lock into the crash snapshot.
    if(QFileInfo(rel).fileName()==QLatin1String("resident.lock"))continue;
    const auto dst=to+"/"+rel;
    QDir().mkpath(QFileInfo(dst).absolutePath());
    QFile::remove(dst);
    if(!QFile::copy(src,dst))return false;
   }
   return true;
  };
  const auto makeConfig=[](const QString& root){
   auto doc=configuration(root,false);
   auto archive=doc["archive"].toObject();archive["keepUploads"]=true;doc["archive"]=archive;
   return doc;
  };

  // Helper: restore a simulated crash snapshot of data/+archive/+server objects into a brand-new OperationService,
  // run startup recovery and Retry, and assert exact post-recovery invariants.
  const auto recoverAndFinish=[&](const QString& snapData,const QString& snapArchive,const QHash<QString,StorageReceipt>& serverObjects,const QString& opId,const QByteArray& expectedBytes,bool expectUnknown,bool expectEncrypted,int expectedUploads){
   QTemporaryDir r;
   QVERIFY(copyTree(snapData,r.filePath("data")));
   if(QDir(snapArchive).exists())QVERIFY(copyTree(snapArchive,r.filePath("archive")));
   ProviderRegistry reg;auto prov=std::make_shared<OpaqueProvider>();prov->encryptable=expectEncrypted;prov->objects=serverObjects;reg.add("opaque",prov);
   SettingsService settings(r.filePath("config.json"),[&](auto id,auto doc){return reg.validate(id,doc);});
   auto doc=makeConfig(r.path());
   if(expectEncrypted){
    auto profiles=doc["profiles"].toArray();auto p=profiles[0].toObject();
    p["encrypt"]=QJsonObject{{"mode","on"}};
    profiles[0]=p;doc["profiles"]=profiles;
   }
   QVERIFY(settings.save(doc,{}));
   Source src;src.payload=textPayload();
   OperationService fresh(r.filePath("data"),settings,reg,src);
   if(expectEncrypted){
    fresh.setEncryptHelperForTesting(QCoreApplication::applicationDirPath()+"/putgd-cli");
    fresh.setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","passed"}};},[](const QString&,const QJsonObject&){return QString{};});
   }
   PUTGD_TRY_VERIFY(fresh.ready());

   HistoryStore journal(fresh.databasePath());
   auto recovered=journal.operation(opId);
   // An operation interrupted before storing any artifact cannot be retried (source_interrupted) and left no remote objects.
   if(recovered.items.isEmpty()){
    QCOMPARE(recovered.stateName(),QString("interrupted"));
    QCOMPARE(prov->objects.size(),0);
    return;
   }
   if(recovered.stateName()!="completed"){
    QVERIFY(recovered.stateName()=="interrupted"||recovered.stateName()=="partial");
    if(expectUnknown)QCOMPARE(recovered.items[0].uploadStatus,QString("unknown"));
    bool retried=false;Error retryErr;
    fresh.retry(opId,[&](Error e,QJsonObject){retryErr=e;retried=true;});
    PUTGD_TRY_VERIFY(retried);QVERIFY2(!retryErr,qPrintable(retryErr.code+": "+retryErr.message));
    PUTGD_TRY_COMPARE(fresh.diagnostics()["activeOperations"].toInt(),0);
   }
   const auto done=journal.operation(opId);
   QCOMPARE(done.stateName(),QString("completed"));
   QCOMPARE(done.items.size(),1);
   QCOMPARE(done.items[0].uploadStatus,QString("uploaded"));
   QVERIFY(done.items[0].linkAvailable());
   QCOMPARE(prov->uploads.load(),expectedUploads);
   // No orphaned remote object: every object on the server matches this History item's receipt.
   QCOMPARE(prov->objects.size(),1);
   QVERIFY(prov->objects.contains(done.items[0].receipt.objectReference["fileId"].toString()));
   // Local archive copy preserved intact (if archived before or after crash).
   QCOMPARE(done.items[0].local.status,QString("saved"));
   QFile localCopy(done.items[0].local.path);QVERIFY(localCopy.open(QIODevice::ReadOnly));
   QCOMPARE(localCopy.readAll(),expectedBytes);
   // History list has exactly one entry for this item.
   QCOMPARE(journal.list(HistoryQuery{}).total,qint64(1));
   if(expectEncrypted){
    QVERIFY(done.items[0].encrypted());
    QVERIFY(!done.items[0].encrypt.value("key").toString().isEmpty());
    QVERIFY(done.items[0].link().contains('#'));
   }
  };

  // 1) Plain upload: kill/snapshot between every pair of steps:
  //    (a) after Accepted (before acquisition finishes),
  //    (b) after Stored + LocalArchive + preflight (before uploading),
  //    (c) after uploading checkpoint BEFORE server stores object,
  //    (d) after uploading checkpoint AFTER server stored object (lost reply -> must reconcile, 0 second uploads!),
  //    (e) after uploaded checkpoint (before finish/copy).
  {
   QTemporaryDir d;ProviderRegistry reg;auto prov=std::make_shared<OpaqueProvider>();prov->deferChecks=true;prov->deferUploads=true;prov->dispatcher=this;reg.add("opaque",prov);
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return reg.validate(id,doc);});
   QVERIFY(settings.save(makeConfig(d.path()),{}));
   Source src;src.payload=textPayload();src.defer=true;
   auto ops=std::make_unique<OperationService>(d.filePath("data"),settings,reg,src);PUTGD_TRY_VERIFY(ops->ready());
   QString id;ops->invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
   PUTGD_TRY_COMPARE(src.acquisitions.size(),1);
   // Boundary (a): after Accepted, before acquisition completes.
   {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));
    recoverAndFinish(snap.filePath("data"),d.filePath("archive"),{},id,src.payload.bytes,false,false,0);}
   // Release acquisition -> stops in preflight checkName (after Stored + LocalArchive, before uploading).
   src.acquisitions.takeFirst()({src.payload,{}});
   PUTGD_TRY_COMPARE(prov->checkCompletions.size(),1);
   // Boundary (b): after Stored + LocalArchive, during preflight (before uploading).
   {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));
    QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
    recoverAndFinish(snap.filePath("data"),snap.filePath("archive"),{},id,src.payload.bytes,false,false,1);}
   // Release preflight -> stops inside provider->upload (after uploading checkpoint!).
   prov->checkCompletions.takeFirst()();
   PUTGD_TRY_COMPARE(prov->completions.size(),1);
   // Boundary (c): crashed mid-PUT before object landed on server.
   {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));
    QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
    recoverAndFinish(snap.filePath("data"),snap.filePath("archive"),{},id,src.payload.bytes,true,false,1);}
   // Boundary (d): crashed mid-PUT AFTER object landed on server -> restart must reconcile with 0 new uploads!
   {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));
    QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
    const auto req=prov->requests.first();
    const auto fid=req.objectReference["fileId"].toString();
    StorageReceipt landed;landed.destination=req.destination;landed.publicationId=req.publicationId;
    landed.objectReference={{"format",1},{"fileId",fid},{"revisionId","opaque-version!"+req.publicationId}};
    landed.concurrencyToken="opaque-token!"+req.publicationId;landed.directUrl="https://example.invalid/direct?file="+req.publicationId;
    QHash<QString,StorageReceipt> server{{fid,landed}};
    recoverAndFinish(snap.filePath("data"),snap.filePath("archive"),server,id,src.payload.bytes,true,false,0);}
   // Complete the live upload WITHOUT pumping the Qt event loop so finish() cannot run yet:
   // run() must persist the completed state on its own before returning (#3259 S1).
   const QString dbPath=ops->databasePath();
   prov->completions.takeFirst()();
   QElapsedTimer waitDone;waitDone.start();
   while(waitDone.elapsed()<5000){
    HistoryStore j(dbPath);
    if(j.operation(id).stateName()=="completed")break;
    QThread::msleep(10);
   }
   {HistoryStore j(dbPath);QCOMPARE(j.operation(id).stateName(),QString("completed"));}
   // Boundary (e): snapshot right after run()'s terminal save, before finish()/copy has run.
   {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));
    QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
    const auto req=prov->requests.first();const auto fid=req.objectReference["fileId"].toString();
    StorageReceipt landed;landed.destination=req.destination;landed.publicationId=req.publicationId;
    landed.objectReference={{"format",1},{"fileId",fid},{"revisionId","opaque-version!"+req.publicationId}};
    landed.concurrencyToken="opaque-token!"+req.publicationId;landed.directUrl="https://example.invalid/direct?file="+req.publicationId;
    recoverAndFinish(snap.filePath("data"),snap.filePath("archive"),{{fid,landed}},id,src.payload.bytes,false,false,0);}
   // Quit before finish() is ever dispatched -> restart must still see "completed", never "interrupted".
   ops->shutdown();ops.reset();
   {
    OperationService afterQuit(d.filePath("data"),settings,reg,src);PUTGD_TRY_VERIFY(afterQuit.ready());
    HistoryStore check(afterQuit.databasePath());
    const auto op=check.operation(id);
    QCOMPARE(op.stateName(),QString("completed"));
    QCOMPARE(op.items.size(),1);
    QCOMPARE(op.items[0].uploadStatus,QString("uploaded"));
   }
  }

  // 2) Cancelled upload: crash snapshot taken mid-cancel (before cancel settles) AND clean cancel + restart
  //    both recover cleanly with 0 orphaned remote objects and preserved local copy.
  {
   QTemporaryDir d;ProviderRegistry reg;auto prov=std::make_shared<OpaqueProvider>();prov->deferChecks=true;prov->dispatcher=this;reg.add("opaque",prov);
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return reg.validate(id,doc);});
   QVERIFY(settings.save(makeConfig(d.path()),{}));
   Source src;src.payload=textPayload();
   QString id;
   {
    OperationService ops(d.filePath("data"),settings,reg,src);PUTGD_TRY_VERIFY(ops.ready());
    ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
    PUTGD_TRY_COMPARE(prov->checkCompletions.size(),1);
    bool cancelled=false;ops.cancel(id,[&](Error e,QJsonObject){QVERIFY(!e);cancelled=true;});
    PUTGD_TRY_VERIFY(cancelled);
    // Crash snapshot taken mid-cancel (before checkName returns and before run() exits).
    {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));
     QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
     ProviderRegistry regMid;auto provMid=std::make_shared<OpaqueProvider>();regMid.add("opaque",provMid);
     OperationService freshMid(snap.filePath("data"),settings,regMid,src);PUTGD_TRY_VERIFY(freshMid.ready());
     HistoryStore midJournal(freshMid.databasePath());
     const auto midOp=midJournal.operation(id);
     QVERIFY(midOp.stateName()=="interrupted"||midOp.stateName()=="cancelled");
     QCOMPARE(provMid->objects.size(),0);
     QCOMPARE(midOp.items.size(),1);
     QCOMPARE(midOp.items[0].local.status,QString("saved"));}
    prov->checkCompletions.takeFirst()();
    PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
    QCOMPARE(prov->uploads.load(),0);
    QCOMPARE(prov->objects.size(),0);
   } // shutdown() flushes all pending writes and releases resident.lock
   // Restart fresh OperationService over the settled cancelled DB -> stays cancelled, 0 remote objects, local copy preserved.
   OperationService fresh(d.filePath("data"),settings,reg,src);PUTGD_TRY_VERIFY(fresh.ready());
   HistoryStore journal(fresh.databasePath());
   const auto op=journal.operation(id);
   QCOMPARE(op.stateName(),QString("cancelled"));
   QCOMPARE(op.items.size(),1);
   QCOMPARE(op.items[0].local.status,QString("saved"));
  }

   // 3) Multi-destination upload (upload.files split across an image host + "Other uploads go to" linked destination):
  //    crash while both sibling operations are in flight -> restart recovers both, finishes both, 0 duplicates/orphans.
  {
   QTemporaryDir d;ProviderRegistry reg;
   auto imgProv=std::make_shared<OpaqueProvider>();imgProv->acceptedTypes={"png","jpg"};imgProv->deferUploads=true;imgProv->dispatcher=this;
   auto fileProv=std::make_shared<OpaqueProvider>();fileProv->deferUploads=true;fileProv->dispatcher=this;
   reg.add("img",imgProv);reg.add("files",fileProv);
   auto drain=qScopeGuard([&]{
    imgProv->deferUploads=false;fileProv->deferUploads=false;
    while(!imgProv->completions.isEmpty())imgProv->completions.takeFirst()();
    while(!fileProv->completions.isEmpty())fileProv->completions.takeFirst()();
   });
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return reg.validate(id,doc);});
   auto doc=makeConfig(d.path());
   doc["profiles"]=QJsonArray{
    QJsonObject{{"id","img-host"},{"label","Image host"},{"provider","img"},{"settings",QJsonObject{{"workspace","w-img"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}},{"otherUploads","file-host"}},
    QJsonObject{{"id","file-host"},{"label","File host"},{"provider","files"},{"settings",QJsonObject{{"workspace","w-file"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}}
   };
   auto actions=doc["actions"].toObject();
   for(const auto& action:Settings::actionNames()){auto a=actions[action].toObject();a["destination"]="upload";a["profileId"]="img-host";actions[action]=a;}
   doc["actions"]=actions;
   doc["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","img-host"},{"publicationMode","default"}};
   QVERIFY(settings.save(doc,{}));
   QImage png(8,8,QImage::Format_ARGB32);png.fill(Qt::green);
   const auto imgPath=d.filePath("pic.png");QVERIFY(png.save(imgPath,"PNG"));
   const auto txtPath=fixture(d.path(),"notes.txt","hello multi-dest");
   Source src;OperationService ops(d.filePath("data"),settings,reg,src);PUTGD_TRY_VERIFY(ops.ready());
   QStringList ids;
   ops.uploadFiles({imgPath,txtPath},"img-host",{},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.code+": "+e.message));for(const auto& v:r["operations"].toArray())ids.append(v.toString());});
   PUTGD_TRY_COMPARE(ids.size(),2);
   PUTGD_TRY_VERIFY(imgProv->completions.size()==1&&fileProv->completions.size()==1);
   // Simulate crash right after both destinations recorded their "uploading" checkpoint (img already landed, txt did not).
   const auto imgReq=imgProv->requests.first();const auto imgFid=imgReq.objectReference["fileId"].toString();
   StorageReceipt imgLanded;imgLanded.destination=imgReq.destination;imgLanded.publicationId=imgReq.publicationId;
   imgLanded.objectReference={{"format",1},{"fileId",imgFid},{"revisionId","v1"}};imgLanded.concurrencyToken="t1";imgLanded.directUrl="https://example.invalid/img/"+imgReq.publicationId;
   QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
   // Unblock the original ops cleanly so shutdown doesn't hang.
   imgProv->completions.takeFirst()();fileProv->completions.takeFirst()();
   PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);

   // Recover the crash snapshot in a fresh resident: img reconciles (0 uploads), txt uploads once (1 upload).
   ProviderRegistry reg2;auto img2=std::make_shared<OpaqueProvider>();img2->acceptedTypes={"png","jpg"};img2->objects.insert(imgFid,imgLanded);
   auto file2=std::make_shared<OpaqueProvider>();reg2.add("img",img2);reg2.add("files",file2);
   OperationService fresh(snap.filePath("data"),settings,reg2,src);PUTGD_TRY_VERIFY(fresh.ready());
   for(const auto& opId:ids){
    bool retried=false;fresh.retry(opId,[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.code+": "+e.message));retried=true;});
    PUTGD_TRY_VERIFY(retried);
   }
   PUTGD_TRY_COMPARE(fresh.diagnostics()["activeOperations"].toInt(),0);
   QCOMPARE(img2->uploads.load(),0);
   QCOMPARE(file2->uploads.load(),1);
   QCOMPARE(img2->objects.size(),1);
   QCOMPARE(file2->objects.size(),1);
   HistoryStore journal(fresh.databasePath());
   QCOMPARE(journal.list(HistoryQuery{}).total,qint64(2));
   for(const auto& opId:ids)QCOMPARE(journal.operation(opId).stateName(),QString("completed"));
  }

  // 4) Encrypted upload: crash between encryptItems -> uploading -> uploaded preserves key & random name and reconciles with 0 duplicate uploads.
  {
   QTemporaryDir d;ProviderRegistry reg;auto prov=std::make_shared<OpaqueProvider>();prov->encryptable=true;prov->deferChecks=true;prov->deferUploads=true;prov->dispatcher=this;reg.add("opaque",prov);
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return reg.validate(id,doc);});
   auto doc=makeConfig(d.path());
   auto profiles=doc["profiles"].toArray();auto p=profiles[0].toObject();
   p["encrypt"]=QJsonObject{{"mode","on"}};
   profiles[0]=p;doc["profiles"]=profiles;
   QVERIFY(settings.save(doc,{}));
   Source src;src.payload=textPayload();
   OperationService ops(d.filePath("data"),settings,reg,src);
   ops.setEncryptHelperForTesting(QCoreApplication::applicationDirPath()+"/putgd-cli");
   ops.setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","passed"}};},[](const QString&,const QJsonObject&){return QString{};});
   PUTGD_TRY_VERIFY(ops.ready());
   auto drainEnc=qScopeGuard([&]{
    prov->deferChecks=false;prov->deferUploads=false;
    while(!prov->checkCompletions.isEmpty())prov->checkCompletions.takeFirst()();
    while(!prov->completions.isEmpty())prov->completions.takeFirst()();
   });
   QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.code+": "+e.message));id=r["operationId"].toString();},{{"encrypt",true}});
   PUTGD_TRY_COMPARE(prov->checkCompletions.size(),1);
   // Boundary after encryptItems + LocalArchive (before uploading): key and random name are already durable!
   {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
    recoverAndFinish(snap.filePath("data"),snap.filePath("archive"),{},id,src.payload.bytes,false,true,1);}
   prov->checkCompletions.takeFirst()();
   PUTGD_TRY_COMPARE(prov->completions.size(),1);
   // Boundary mid-PUT after encrypted page landed on server: restart reconciles with 0 duplicate uploads and keeps key!
   {QTemporaryDir snap;QVERIFY(copyTree(d.filePath("data"),snap.filePath("data")));QVERIFY(copyTree(d.filePath("archive"),snap.filePath("archive")));
    const auto req=prov->requests.first();const auto fid=req.objectReference["fileId"].toString();
    StorageReceipt landed;landed.destination=req.destination;landed.publicationId=req.publicationId;
    landed.objectReference={{"format",1},{"fileId",fid},{"revisionId","opaque-version!"+req.publicationId}};
    landed.concurrencyToken="opaque-token!"+req.publicationId;landed.directUrl="https://example.invalid/direct?file="+req.publicationId;
    recoverAndFinish(snap.filePath("data"),snap.filePath("archive"),{{fid,landed}},id,src.payload.bytes,true,true,0);}
   prov->completions.takeFirst()();
   PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
  }
 }

 // #3259 Condition #4: an upload whose file is already stored keeps trying when History is briefly busy
 // longer than one busy_timeout instead of ending as failed with history_io.
 void busyHistoryWriteRetriesWithoutFailingStoredUpload() {
  auto restore=qScopeGuard([]{HistoryStore::setBusyHandlingForTesting(-1,-1);});
  HistoryStore::setBusyHandlingForTesting(120,1200);
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->deferUploads=true;provider->dispatcher=this;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});
  QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;source.payload=textPayload();
  OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
  QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
  PUTGD_TRY_COMPARE(provider->completions.size(),1);
  // Hold an external SQLite write lock for 320 ms (> 120 ms single busy_timeout, < 1200 ms write retry window)
  // right as the upload finishes and writes its uploaded receipt + finish state.
  std::promise<bool> locked;auto lockedFuture=locked.get_future();
  std::thread holder([&]{
   const auto conn=QUuid::createUuid().toString();
   {auto db=QSqlDatabase::addDatabase("QSQLITE",conn);db.setDatabaseName(ops.databasePath());
    const bool ok=db.open()&&QSqlQuery(db).exec("BEGIN IMMEDIATE");locked.set_value(ok);
    if(ok){std::this_thread::sleep_for(std::chrono::milliseconds(320));QSqlQuery(db).exec("ROLLBACK");}
    db.close();}
   QSqlDatabase::removeDatabase(conn);
  });
  QVERIFY(lockedFuture.get());
  provider->completions.takeFirst()();
  PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
  holder.join();
  HistoryStore check(ops.databasePath());
  const auto op=check.operation(id);
  QCOMPARE(op.stateName(),QString("completed"));
  QCOMPARE(op.items.size(),1);
  QCOMPARE(op.items[0].uploadStatus,QString("uploaded"));
  QCOMPARE(ops.diagnostics()["unsavedHistoryResults"].toInt(),0);
 }

 // #3760 PR B: a local-only image capture reuses verified encodedPng without
 // re-encoding, copies to the clipboard before History previews run asynchronously,
 // still reports a local-save failure without copying, and Copy image only reuses
 // clean bytes while zeroing hidden RGB under transparent pixels on fallback.
 void localImageCaptureCopiesBeforePreviewAndSurfacesSaveFailure() {
  auto encode=[](const QImage& img){QByteArray png;QBuffer b(&png);b.open(QIODevice::WriteOnly);img.save(&b,"PNG");return png;};
  // 1) Local-only region capture with verified encodedPng: exact passthrough to
  //    saved file & clipboard, clipboard delivery starts BEFORE History preview is
  //    generated, and History preview arrives asynchronously afterwards.
  {
   QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
   auto doc=configuration(d.path(),true);QVERIFY(settings.save(doc,{}));
   QImage img(64,48,QImage::Format_RGB32);img.fill(QColor(30,90,150));img.setPixelColor(5,6,QColor(220,40,80));
   const QByteArray cleanPng=sanitizePngBytes(encode(img),img);QVERIFY(!cleanPng.isEmpty());
   DeferredClipboardSource source;source.payload={};source.payload.kind="image";source.payload.mime="image/png";source.payload.image=img;source.payload.encodedPng=cleanPng;
   OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
   auto drain=qScopeGuard([&]{if(source.pending)source.acknowledge();});
   QString id;ops.invoke("region",[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.code+": "+e.message));id=r["operationId"].toString();});
   PUTGD_TRY_VERIFY(!id.isEmpty());
   HistoryStore journal(ops.databasePath());
   // Clipboard delivery starts while History preview has NOT been generated yet.
   PUTGD_TRY_VERIFY(bool(source.pending));
   QCOMPARE(source.copies,1);QCOMPARE(source.proposed.kind,QString("image"));
   QCOMPARE(source.proposed.encodedImage,cleanPng);
   const auto op=journal.operation(id);QCOMPARE(op.stateName(),QString("completed"));QCOMPARE(op.items.size(),1);
   QCOMPARE(op.items[0].uploadStatus,QString("local_only"));QCOMPARE(op.items[0].local.status,QString("saved"));
   QVERIFY(journal.detail(op.items[0].artifact.id)["previewPath"].toString().isEmpty());
   {QFile saved(op.items[0].local.path);QVERIFY(saved.open(QIODevice::ReadOnly));QCOMPARE(saved.readAll(),cleanPng);}
   // Acknowledge clipboard copy -> deferred History preview runs asynchronously and attaches.
   source.acknowledge();drain.dismiss();
   PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
   PUTGD_TRY_VERIFY(!journal.detail(op.items[0].artifact.id)["previewPath"].toString().isEmpty());
   QVERIFY(QFileInfo::exists(journal.detail(op.items[0].artifact.id)["previewPath"].toString()));
   ops.shutdown();
  }
  // 1b) A capture with verified encodedPng near pendingImageBytes (like a 5K monitor
  //     whose raw raster + PNG together would exceed 64 MiB) drops the duplicate raw
  //     raster on enqueue and succeeds instead of failing with image_memory_limit.
  {
   QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
   auto doc=configuration(d.path(),true);
   // 256x256 noisy RGB32 image: 256 KiB raw; PNG > 100 KiB. Limit = 300 KiB (< raw + PNG, > raw).
   QImage noisy(256,256,QImage::Format_RGB32);
   quint32 s=0x12345678U;
   for(int y=0;y<256;++y)for(int x=0;x<256;++x){s=s*1664525U+1013904223U;noisy.setPixel(x,y,qRgb((s>>16)&255,(s>>8)&255,s&255));}
   const QByteArray noisyPng=sanitizePngBytes(encode(noisy),noisy);QVERIFY(!noisyPng.isEmpty());
   QVERIFY(qint64(noisy.sizeInBytes())+noisyPng.size()>300*1024);
   auto limits=doc["limits"].toObject();limits["pendingImageBytes"]=double(300*1024);doc["limits"]=limits;
   QVERIFY(settings.save(doc,{}));
   Source source;source.payload.kind="image";source.payload.mime="image/png";source.payload.image=noisy;source.payload.encodedPng=noisyPng;
   OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
   QString id;ops.invoke("region",[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.code+": "+e.message));id=r["operationId"].toString();});
   PUTGD_TRY_VERIFY(!id.isEmpty());
   HistoryStore journal(ops.databasePath());
   PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));
   PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
   QCOMPARE(source.copies,1);QCOMPARE(source.copied.encodedImage,noisyPng);
   ops.shutdown();
  }
  // 2) Local-save failure still surfaces to the user and never copies to clipboard.
  {
   QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
   // Blocking file where the archive folder would be created fails LocalArchive::save even as root.
   const QString blocker=d.filePath("archive-is-a-file");
   {QFile f(blocker);QVERIFY(f.open(QIODevice::WriteOnly));f.write("block");}
   auto doc=configuration(d.path(),true);auto archive=doc["archive"].toObject();archive["root"]=blocker;doc["archive"]=archive;
   QVERIFY(settings.save(doc,{}));
   QImage img(32,24,QImage::Format_RGB32);img.fill(QColor(80,120,40));
   Source source;source.payload.kind="image";source.payload.mime="image/png";source.payload.image=img;source.payload.encodedPng=encode(img);
   OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
   QJsonObject lastOutcome;QObject::connect(&ops,&OperationService::outcome,&ops,[&](QJsonObject o){lastOutcome=o;});
   QString id;ops.invoke("region",[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.code+": "+e.message));id=r["operationId"].toString();});
   PUTGD_TRY_VERIFY(!id.isEmpty());
   HistoryStore journal(ops.databasePath());
   PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("failed"));
   PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
   QCOMPARE(source.copies,0);
   QCOMPARE(lastOutcome["state"].toString(),QString("failed"));
   const auto item=journal.operation(id).items.first();
   QCOMPARE(item.local.status,QString("failed"));
   ops.shutdown();
  }
  // 3) Copy image only reuses verified encodedPng, refuses hidden RGB under alpha == 0
  //    (zeroing it on fallback), and still leaves zero files and zero History rows.
  {
   QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
   SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
   QVERIFY(settings.save(configuration(d.path()),{}));
   QImage img(40,20,QImage::Format_RGB32);img.fill(QColor(15,125,215));
   const QByteArray cleanPng=encode(img);
   Source source;source.payload.kind="image";source.payload.mime="image/png";source.payload.image=img;source.payload.encodedPng=cleanPng;
   OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());
   QString id1;ops.invoke("copyimage",[&](Error e,QJsonObject r){QVERIFY(!e);id1=r["operationId"].toString();});
   PUTGD_TRY_COMPARE(source.copies,1);
   PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
   QCOMPARE(source.copied.encodedImage,sanitizePngBytes(cleanPng,img));
   QVERIFY(!source.copied.encodedImage.contains("pHYs"));
   // Hidden colour under alpha == 0 is rejected from passthrough and zeroed in fallback output.
   QImage hidden(40,20,QImage::Format_ARGB32);hidden.fill(qRgba(10,20,30,255));hidden.setPixel(4,5,qRgba(210,140,70,0));
   const QByteArray hiddenPng=encode(hidden);
   source.payload.image=hidden;source.payload.encodedPng=hiddenPng;
   QString id2;ops.invoke("copyimage",[&](Error e,QJsonObject r){QVERIFY(!e);id2=r["operationId"].toString();});
   PUTGD_TRY_COMPARE(source.copies,2);
   PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
   QVERIFY(source.copied.encodedImage!=hiddenPng);
   const QImage decoded=QImage::fromData(source.copied.encodedImage,"PNG").convertToFormat(QImage::Format_ARGB32);
   QCOMPARE(decoded.size(),hidden.size());
   QCOMPARE(decoded.pixel(4,5),qRgba(0,0,0,0));
   QCOMPARE(decoded.pixel(0,0),qRgba(10,20,30,255));
   {HistoryStore journal(ops.databasePath());Error e1,e2;journal.operation(id1,&e1);journal.operation(id2,&e2);QVERIFY(e1);QVERIFY(e2);}
   QDirIterator files(d.path(),QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);
   while(files.hasNext()){QFile f(files.next());QVERIFY(f.open(QIODevice::ReadOnly));QVERIFY(!f.readAll().contains("\x89PNG"));}
   ops.shutdown();
  }
 }
};
QTEST_GUILESS_MAIN(OperationsTest)
#include "test_operations.moc"
