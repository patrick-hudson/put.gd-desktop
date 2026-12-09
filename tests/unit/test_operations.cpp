#include <QDirIterator>
#include "fixtures/U2Fixtures.h"
#include "core/LinkFormat.h"
#include "core/Log.h"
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
#include <atomic>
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
// A destination whose upload waits for the test, which can then make the provider's own durable checkpoint on the
// test thread and answer the upload afterwards, so a History fault can be lifted exactly between the two (#1579).
class CheckpointStepProvider final:public StorageProvider {
public:
 OpaqueProvider storage;QObject* dispatcher=nullptr;std::optional<UploadRequest> request;std::function<void(UploadResult)> done;
 ProviderCapabilities capabilities(const Destination& d)const override{return storage.capabilities(d);}
 QString serializationKey(const Destination& d,const QJsonObject& o,const QString& n)const override{return storage.serializationKey(d,o,n);}
 Error validateSettings(const QJsonObject& s)const override{return storage.validateSettings(s);}
 void checkName(const Destination& d,const QString& n,std::function<void(NameCheck)> cb,std::shared_ptr<std::atomic_bool> c={})override{storage.checkName(d,n,cb,c);}
 void upload(const UploadRequest& r,std::function<void(UploadResult)> cb)override{QMetaObject::invokeMethod(dispatcher,[this,r,cb]{request=r;done=cb;},Qt::QueuedConnection);}
 void stat(const StorageReceipt& r,std::function<void(StatResult)> cb)override{storage.stat(r,cb);}
 void reconcile(const UploadRequest& r,std::function<void(StatResult)> cb)override{storage.reconcile(r,cb);}
 void remove(const DeleteRequest& r,DurableCheckpoint d,std::function<void(DeleteResult)> cb)override{storage.remove(r,d,cb);}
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
 // #2479: a capture's name, made from its time, goes to the upload without a name check first.
 // A taken one is refused by the upload and ends as the check would have ended it: renamed or skipped.
 struct CaptureRun{QString status,name,error;int checks=0,uploads=0;};
 static CaptureRun capture(bool absentReferences,const QString& action,const QString& policy,const QString& format,bool taken) {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->absentReferences=absentReferences;provider->collisionError={};registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});
  auto doc=configuration(d.path());auto naming=doc["naming"].toObject();naming["collisionPolicy"]=policy;naming["captureTemplate"]=format;naming["imageTemplate"]=format;doc["naming"]=naming;
  if(!settings.save(doc,{}))return {"settings_refused"};
  // Someone else's file under every name the template can make this minute.
  if(taken)for(int second=0;second<60;++second){StorageReceipt other;other.publicationId="someone-else";other.concurrencyToken="other-token";
   provider->objects.insert(OpaqueProvider::fileId(QString(format).replace("{ss}",QStringLiteral("%1").arg(second,2,10,QChar('0'))).replace("{ext}","png")),other);}
  Source source;source.payload.kind="image";source.payload.mime="image/png";source.payload.image=QImage(8,8,QImage::Format_ARGB32);source.payload.image.fill(Qt::red);
  OperationService operations(d.filePath("data"),settings,registry,source);if(!waitFor([&]{return operations.ready();}))return {"not_ready"};
  QString id;bool replied=false;operations.invoke(action,[&](Error,QJsonObject result){id=result["operationId"].toString();replied=true;});
  if(!waitFor([&]{return replied;})||id.isEmpty())return {"not_accepted"};
  if(!waitFor([&]{return operations.diagnostics()["activeOperations"].toInt()==0;}))return {"not_finished"};
  const auto item=HistoryStore(operations.databasePath()).operation(id).items.value(0);
  return {item.uploadStatus,item.candidate,item.error.code,provider->checks.load(),provider->uploads.load()};
 }
 void captureNameGoesUncheckedAndATakenOneEndsAsBefore_data() {
  QTest::addColumn<QString>("policy");QTest::addColumn<bool>("taken");QTest::addColumn<QString>("status");QTest::addColumn<QString>("name");
  QTest::addColumn<int>("checks");QTest::addColumn<int>("uploads");QTest::addColumn<int>("checkedUploads");
  // checks and uploads without the check first, then the uploads with it (which always checks once).
  QTest::newRow("free")<<"rename"<<false<<"uploaded"<<"^Shot-\\d\\d\\.png$"<<0<<1<<1;
  QTest::newRow("taken-rename")<<"rename"<<true<<"uploaded"<<"^Shot-\\d\\d-[0-9a-f-]{36}\\.png$"<<1<<2<<1;
  QTest::newRow("taken-skip")<<"skip"<<true<<"skipped"<<"^Shot-\\d\\d\\.png$"<<0<<1<<0;
 }
 void captureNameGoesUncheckedAndATakenOneEndsAsBefore() {
  QFETCH(QString,policy);QFETCH(bool,taken);QFETCH(QString,status);QFETCH(QString,name);QFETCH(int,checks);QFETCH(int,uploads);QFETCH(int,checkedUploads);
  const auto unchecked=capture(true,"region",policy,"Shot-{ss}.{ext}",taken),checked=capture(false,"region",policy,"Shot-{ss}.{ext}",taken);
  // The same outcome either way: status, error and the shape of the name the file got.
  for(const auto& run:{unchecked,checked}){QCOMPARE(run.status,status);QVERIFY2(QRegularExpression(name).match(run.name).hasMatch(),qPrintable(run.name));QCOMPARE(run.error,QString());}
  QCOMPARE(unchecked.checks,checks);QCOMPARE(unchecked.uploads,uploads);
  QCOMPARE(checked.checks,taken&&policy=="rename"?2:1);QCOMPARE(checked.uploads,checkedUploads);
 }
 // A name put.gd didn't make from a capture's time is still checked: the clipboard's,
 // a template without the seconds (a name the person chose), and random names.
 void namesNotMadeFromACaptureTimeAreStillChecked_data() {
  QTest::addColumn<QString>("action");QTest::addColumn<QString>("format");
  QTest::newRow("clipboard")<<"clipboard"<<"Shot-{ss}.{ext}";
  QTest::newRow("chosen-name")<<"region"<<"Shot.{ext}";
  QTest::newRow("minutes-only")<<"region"<<"Shot-{HH}-{mm}.{ext}";
 }
 void namesNotMadeFromACaptureTimeAreStillChecked() {
  QFETCH(QString,action);QFETCH(QString,format);
  const auto run=capture(true,action,"rename",format,false);
  QCOMPARE(run.status,QString("uploaded"));QCOMPARE(run.checks,1);QCOMPARE(run.uploads,1);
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
  // A preview the user's cache holds is left to Clean artifacts.
  const auto preview=d.filePath("data/previews/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".png");QVERIFY(QDir().mkpath(QFileInfo(preview).path()));
  {QFile file(preview);QVERIFY(file.open(QIODevice::WriteOnly));file.write("png");}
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
  QCOMPARE(manual["trigger"].toString(),QString("manual"));QVERIFY(!QFile::exists(preview));
  PUTGD_TRY_VERIFY(ops.activeObservations().isEmpty());ops.shutdown();provider->beforeAbandon={};
 }
 // One request with several files (a file manager selection, a folder uploaded file by file) follows the
 // user's setting (#2289): each_link copies every file's link on its own as that file finishes, one link
 // per copy and never a joined list, so the clipboard ends with the last to finish; "list" copies one list
 // in file order once the last file is done (#2127).
 void oneRequestsLinksFollowTheClipboardSetting_data() {QTest::addColumn<QString>("mode");QTest::newRow("each-link")<<QString("each_link");QTest::newRow("list")<<QString("list");}
 void oneRequestsLinksFollowTheClipboardSetting() {
  QFETCH(QString,mode);QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;provider->concurrency=4;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});auto doc=configuration(d.path());auto prefs=doc["preferences"].toObject();prefs["uploadClipboardBehavior"]=mode;doc["preferences"]=prefs;
  auto limits=doc["limits"].toObject();limits["concurrentUploads"]=4;doc["limits"]=limits;QVERIFY(settings.save(doc,{}));
  Source source;source.payload.kind="files";for(int i=0;i<4;++i)source.payload.files.append(fixture(d.path(),QString("list-%1.txt").arg(i),QByteArray("synthetic list ")+QByteArray::number(i)));
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{provider->deferUploads=false;for(auto complete:provider->completions)complete();provider->completions.clear();});
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
  // All four transfer at once; they finish last file first, whatever order they started in.
  PUTGD_TRY_COMPARE(provider->completions.size(),4);
  for(int done=0;done<4;++done) {
   int next=0;for(int i=1;i<provider->requests.size();++i)if(provider->requests[i].artifact.name>provider->requests[next].artifact.name)next=i;
   const auto request=provider->requests.takeAt(next);provider->completions.takeAt(next)();
   if(mode=="list"){if(done<3)PUTGD_COMPARE_STEADY(source.copies,0,100);continue;}
   // each_link: this file's own link, alone, as soon as it finished.
   PUTGD_TRY_COMPARE(source.copiedTexts.size(),done+1);
   QVERIFY2(!source.copiedTexts.last().contains('\n')&&source.copiedTexts.last().contains("file="+request.publicationId+"#"),qPrintable(source.copiedTexts.last()));
  }
  PUTGD_TRY_COMPARE(journal.operation(id).copyStatus,QString("copied"));
  const auto op=journal.operation(id);QCOMPARE(op.items.size(),4);QStringList links;for(const auto& item:op.items)links.append(item.link());
  QCOMPARE(op.copy["links"].toInt(),4);QCOMPARE(op.copy["copied"].toInt(),4);
  if(mode=="list"){QCOMPARE(source.copiedTexts,QStringList{links.join('\n')});QVERIFY(!op.copy.contains("separately"));return;}
  // Every file's link once, in finish order; the clipboard ends with the file that finished last, the first.
  QStringList finishOrder;for(auto it=links.crbegin();it!=links.crend();++it)finishOrder.append(*it);
  QCOMPARE(source.copiedTexts,finishOrder);QCOMPARE(source.copied.text,links.first());QVERIFY(op.copy["separately"].toBool());
 }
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
 void copiedLinksFollowTheLinkFormat() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});auto doc=configuration(d.path());auto prefs=doc["preferences"].toObject();prefs["linkFormat"]="markdown";doc["preferences"]=prefs;QVERIFY(settings.save(doc,{}));
  Source source;source.payload=textPayload();
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryService history(operations);HistoryStore journal(operations.databasePath());
  auto markdown=[](const OperationItem& item){return "["+item.artifact.name+"]("+item.link()+")";};
  QString single;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);single=r["operationId"].toString();});
  PUTGD_TRY_COMPARE(journal.operation(single).copyStatus,QString("copied"));
  const auto one=journal.operation(single).items.first();QVERIFY(!one.artifact.name.contains(QRegularExpression("[\\\\`*_\\[\\]<>&!|~#]")));
  QCOMPARE(source.copied.text,markdown(one));
  source.payload.kind="files";source.payload.bytes.clear();for(int i=0;i<3;++i)source.payload.files.append(fixture(d.path(),QString("format-%1.txt").arg(i),QByteArray("synthetic format ")+QByteArray::number(i)));
  source.copiedTexts.clear();QString batch;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);batch=r["operationId"].toString();});
  PUTGD_TRY_COMPARE(journal.operation(batch).copyStatus,QString("copied"));
  const auto op=journal.operation(batch);QCOMPARE(op.items.size(),3);QStringList lines;for(const auto& item:op.items)lines.append(markdown(item));
  {auto copied=source.copiedTexts;copied.sort();auto expected=lines;expected.sort();QCOMPARE(copied,expected);}
  // With "list", the same kind of batch is one Markdown list in file order.
  {auto listed=settings.document();auto prefs=listed["preferences"].toObject();prefs["uploadClipboardBehavior"]="list";listed["preferences"]=prefs;QVERIFY(settings.save(listed,settings.revision()));}
  source.copiedTexts.clear();QString joined;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);joined=r["operationId"].toString();});
  PUTGD_TRY_COMPARE(journal.operation(joined).copyStatus,QString("copied"));
  {const auto list=journal.operation(joined);QCOMPARE(list.items.size(),3);QStringList expected;for(const auto& item:list.items)expected.append(markdown(item));QCOMPARE(source.copiedTexts,QStringList{expected.join('\n')});}
  // Copy result writes the upload's own format again.
  PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  source.copied={};bool replied=false;operations.copyResult(single,[&](Error e,QJsonObject){QVERIFY(!e);replied=true;});PUTGD_TRY_VERIFY(replied);QCOMPARE(source.copied.text,markdown(one));
  // #2207: with no automatic copy recorded (an upload detached from a pending list), Copy result's own record
  // still counts every link it copied and names the format, so the notice doesn't say "Link copied".
  {auto cleared=journal.operation(batch);cleared.copy={};QVERIFY(!journal.saveOperation(cleared));}
  replied=false;operations.copyResult(batch,[&](Error e,QJsonObject){QVERIFY(!e);replied=true;});PUTGD_TRY_VERIFY(replied);
  PUTGD_TRY_COMPARE(journal.operation(batch).copy.value("copied").toInt(),3);
  QCOMPARE(journal.operation(batch).copy.value("format").toString(),QString("markdown"));QCOMPARE(source.copied.text,lines.join('\n'));
  // History: Copy link stays the bare link whatever the setting; Copy as Markdown and HTML on request.
  replied=false;history.copyLink(one.artifact.id,[&](Error e,QJsonObject r){QVERIFY(!e);QCOMPARE(r["format"].toString(),QString("link"));replied=true;});PUTGD_TRY_VERIFY(replied);QCOMPARE(source.copied.text,one.link());
  replied=false;history.copyLink(one.artifact.id,[&](Error e,QJsonObject){QVERIFY(!e);replied=true;},"markdown");PUTGD_TRY_VERIFY(replied);QCOMPARE(source.copied.text,markdown(one));
  replied=false;history.copyLinks({op.items[0].artifact.id,op.items[1].artifact.id},[&](Error e,QJsonObject){QVERIFY(!e);replied=true;},"html");PUTGD_TRY_VERIFY(replied);
  QCOMPARE(source.copied.text,QString("<a href=\"%1\">%2</a>\n<a href=\"%3\">%4</a>").arg(op.items[0].link(),op.items[0].artifact.name,op.items[1].link(),op.items[1].artifact.name));
 }
 // #478: Proton Drive's link arrives from the sharing step, after the file's
 // transfer has settled. each_link must still copy it.
 void linkThatFollowsTheTransferIsCopied() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<LateLinkProvider>();provider->dispatcher=this;provider->shareAll=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryStore journal(operations.databasePath());
  auto drain=qScopeGuard([&]{(void)putgd::test::waitFor([&]{while(!provider->shares.isEmpty())provider->shares.takeFirst()();return operations.diagnostics()["activeOperations"].toInt()==0;},10000);});
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
  // The transfer has ended without a link; the sharing step is still running.
  PUTGD_TRY_COMPARE(provider->shares.size(),1);
  {const auto op=journal.operation(id);QCOMPARE(op.items[0].uploadStatus,QString("uploaded"));QVERIFY(op.items[0].receipt.directUrl.isEmpty());QCOMPARE(op.copyStatus,QString("pending"));}
  PUTGD_COMPARE_STEADY(source.copies,0,100);
  provider->shares.takeFirst()();
  PUTGD_TRY_COMPARE(journal.operation(id).copyStatus,QString("copied"));
  const auto op=journal.operation(id);QCOMPARE(op.stateName(),QString("completed"));QCOMPARE(op.items[0].shareStatus,QString("shared"));QVERIFY(!op.error);
  QCOMPARE(source.copies,1);QVERIFY(op.items[0].receipt.directUrl.startsWith("https://example.invalid/shared#"));QCOMPARE(source.copied.text,op.items[0].receipt.directUrl);
 }
 // With the sensitive text check on, the check's editor may still turn Encrypt on, and an encrypted
 // upload reaches nothing before it is encrypted (#2079): the destination's warm-up waits for enqueue.
 // A destination that can never encrypt (Proton Drive) gets it when the action is invoked, during the
 // capture; an upload that asks for encryption gets none at all.
 void warmUpWithTheTextCheckWaitsOnlyWhereEncryptCanStillBeTurnedOn_data() {
  QTest::addColumn<bool>("encryptable");QTest::addColumn<bool>("encrypt");QTest::addColumn<QString>("check");QTest::addColumn<QString>("publication");
  QTest::addColumn<bool>("profileEncrypt");QTest::addColumn<int>("atInvoke");QTest::addColumn<int>("atEnqueue");
  QTest::newRow("destination that cannot encrypt")<<false<<false<<"passed"<<"default"<<false<<1<<1;
  QTest::newRow("destination that can encrypt")<<true<<false<<"passed"<<"default"<<false<<0<<1;
  QTest::newRow("upload that asks for encryption")<<true<<true<<"passed"<<"default"<<false<<0<<0;
  // Its encrypt check hasn't passed: passing it is a way to turn Encrypt on from the editor.
  QTest::newRow("encrypt check not passed")<<true<<false<<"untested"<<"default"<<false<<0<<1;
  // A private upload has no link to encrypt: the editor refuses On.
  QTest::newRow("private upload")<<true<<false<<"passed"<<"private"<<false<<1<<1;
  // The destination encrypts by default: nothing is reached before the upload is encrypted.
  QTest::newRow("profile with encryption on")<<true<<false<<"passed"<<"default"<<true<<0<<0;
 }
 void warmUpWithTheTextCheckWaitsOnlyWhereEncryptCanStillBeTurnedOn() {
  QFETCH(bool,encryptable);QFETCH(bool,encrypt);QFETCH(QString,check);QFETCH(QString,publication);QFETCH(bool,profileEncrypt);QFETCH(int,atInvoke);QFETCH(int,atEnqueue);
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->encryptable=encryptable;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});
  auto doc=configuration(d.path());auto preferences=doc["preferences"].toObject();preferences["sensitiveTextCheck"]=QJsonObject{{"enabled",true},{"categories",QJsonArray{"card","key"}}};doc["preferences"]=preferences;
  auto actions=doc["actions"].toObject();auto clipboard=actions["clipboard"].toObject();clipboard["publicationMode"]=publication;actions["clipboard"]=clipboard;doc["actions"]=actions;
  if(profileEncrypt){auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();profile["encrypt"]=QJsonObject{{"mode","on"}};profiles[0]=profile;doc["profiles"]=profiles;}
  QVERIFY(settings.save(doc,{}));
  Source source;source.payload=textPayload();source.defer=true;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  operations.setEncryptHooks([check](const QString&,const QJsonObject&){return QJsonObject{{"state",check}};},[](const QString&,const QJsonObject&){return QString();});
  operations.invoke("clipboard",[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.message));},encrypt?QJsonObject{{"encrypt",true}}:QJsonObject{});
  // The content is still being read: only the invocation has happened.
  PUTGD_TRY_COMPARE(source.acquisitions.size(),1);
  QCOMPARE(provider->anticipations.load(),atInvoke);
  source.acquisitions.takeFirst()({source.payload,{}});
  PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  // Readied once at most, and what was readied ended with the operation.
  QCOMPARE(provider->anticipations.load(),atEnqueue);QCOMPARE(provider->anticipationsHeld.load(),0);
 }
 // When History cannot save an upload's result (a full disk, an I/O error; here SQLite cannot create its rollback
 // journal where a directory stands), put.gd remembers the operation, says so once per session, and refuses its Retry
 // before taking a slot or starting anything, since the saved row is stale. A restart's recovery fixes the row, and
 // Retry then reconciles the upload instead of sending it again (#1579).
 void unsavedHistoryResultIsRememberedAndFixedByARestart() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();provider->dispatcher=this;provider->deferUploads=true;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();
  const auto root=d.filePath("data");QStringList ids;QString itemId;
  {OperationService ops(root,settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());QSignalSpy notified(&ops,&OperationService::historyResultsUnsaved);
   const auto fault=ops.databasePath()+"-journal";
   for(int n=0;n<2;++n){
    ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);ids<<r["operationId"].toString();});PUTGD_TRY_COMPARE(provider->completions.size(),1);
    QVERIFY(QDir().mkdir(fault));provider->completions.takeFirst()();
    PUTGD_TRY_COMPARE(ops.diagnostics()["unsavedHistoryResults"].toInt(),n+1);PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);
    QVERIFY(QDir().rmdir(fault));
   }
   QCOMPARE(notified.count(),1);   // once per session, not once per operation
   // Retry and Retry local save answer at once, with nothing started and no slot taken.
   for(int local=0;local<2;++local){Error error;bool answered=false;const auto reply=[&](Error e,QJsonObject){error=e;answered=true;};
    if(local)ops.retryLocalSave(ids.first(),reply);else ops.retry(ids.first(),reply);
    QVERIFY(answered);QCOMPARE(error.code,QString("history_io"));QCOMPARE(ops.diagnostics()["activeOperations"].toInt(),0);}
   PUTGD_COMPARE_STEADY(provider->uploads.load(),2,300);QCOMPARE(source.copies,0);
   HistoryStore journal(ops.databasePath());QCOMPARE(journal.operation(ids.first()).items[0].uploadStatus,QString("uploading"));   // the known stale row
   itemId=journal.operation(ids.first()).items[0].artifact.id;QCOMPARE(journal.detail(itemId)["uploadStatus"].toString(),QString("uploading"));   // the History window's row too
  }
  // The restart's recovery turns the stale row into its real state, and Retry reconciles it without sending it again.
  provider->deferUploads=false;OperationService restarted(root,settings,registry,source);PUTGD_TRY_VERIFY(restarted.ready());
  QCOMPARE(restarted.diagnostics()["unsavedHistoryResults"].toInt(),0);
  HistoryStore journal(restarted.databasePath());const auto recovered=journal.operation(ids.first());QCOMPARE(recovered.stateName(),QString("interrupted"));QCOMPARE(recovered.items[0].uploadStatus,QString("unknown"));
  QCOMPARE(journal.detail(itemId)["uploadStatus"].toString(),QString("unknown"));
  bool answered=false;restarted.retry(ids.first(),[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.code));answered=true;});PUTGD_TRY_VERIFY(answered);
  PUTGD_TRY_COMPARE(journal.operation(ids.first()).items[0].uploadStatus,QString("uploaded"));QCOMPARE(journal.detail(itemId)["uploadStatus"].toString(),QString("uploaded"));QCOMPARE(provider->uploads.load(),2);
 }
 // A History write the run needed fails and a later one succeeds: the operation is still remembered, since the
 // skipped checkpoint can leave a row only a restart's recovery fixes (#1579).
 void historyWriteRefusedDuringTheRunIsRememberedEvenIfLaterWritesSucceed() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<CheckpointStepProvider>();provider->dispatcher=this;registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();
  OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());const auto fault=ops.databasePath()+"-journal";auto lift=qScopeGuard([&]{QDir().rmdir(fault);});
  QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(provider->request.has_value());
  QVERIFY(QDir().mkdir(fault));Error ack;provider->request->checkpoint({{"schemaVersion",1},{"upload","synthetic-resumable"}},[&](Error e){ack=e;});QCOMPARE(ack.code,QString("history_io"));
  QVERIFY(QDir().rmdir(fault));provider->done({"failed",{},{"fixture_failed","Synthetic failure",{}}});   // the final save then succeeds
  PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);PUTGD_TRY_COMPARE(ops.diagnostics()["unsavedHistoryResults"].toInt(),1);
  Error retried;bool answered=false;ops.retry(id,[&](Error e,QJsonObject){retried=e;answered=true;});QVERIFY(answered);QCOMPARE(retried.code,QString("history_io"));
 }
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
 // The automatic copy's outcome is the only History write that fails: it still marks the operation, sends the notice
 // and makes Retry refuse it (#1579).
 void refusedCopyOutcomeWriteIsRemembered() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));DeferredClipboardSource source;
  OperationService ops(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(ops.ready());QSignalSpy notified(&ops,&OperationService::historyResultsUnsaved);HistoryStore journal(ops.databasePath());
  const auto fault=ops.databasePath()+"-journal";auto lift=qScopeGuard([&]{QDir().rmdir(fault);if(source.pending)source.acknowledge();});
  QString id;ops.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});
  PUTGD_TRY_VERIFY(source.pending);PUTGD_TRY_COMPARE(journal.operation(id).stateName(),QString("completed"));QCOMPARE(ops.diagnostics()["unsavedHistoryResults"].toInt(),0);
  QVERIFY(QDir().mkdir(fault));source.acknowledge();
  PUTGD_TRY_COMPARE(ops.diagnostics()["activeOperations"].toInt(),0);PUTGD_TRY_COMPARE(ops.diagnostics()["unsavedHistoryResults"].toInt(),1);QCOMPARE(notified.count(),1);
  QVERIFY(QDir().rmdir(fault));
  Error retried;bool answered=false;ops.retry(id,[&](Error e,QJsonObject){retried=e;answered=true;});QVERIFY(answered);QCOMPARE(retried.code,QString("history_io"));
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
  // once SQLite's 10 s busy wait ends.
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
};
QTEST_GUILESS_MAIN(OperationsTest)
#include "test_operations.moc"
