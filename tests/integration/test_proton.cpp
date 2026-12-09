#include <QJsonDocument>
#include <QDateTime>
#include <QFile>
#include <memory>
#include <optional>
#include <QScopeGuard>
#include "storage/proton/ProtonProvider.h"
#include "core/HistoryStore.h"
#include <QTemporaryDir>
#include <QTest>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QLockFile>
#include <QCryptographicHash>
#include <QUuid>
#include "fixtures/U2Fixtures.h"
#include "app/LocalServer.h"
#include "fixtures/Waits.h"
using namespace putgd;
class SharingFixture final:public StorageProvider {
public:
 putgd::test::OpaqueProvider storage;std::atomic_int shares{0},inspections{0};bool privateDefault=false,loseShareReply=false,inspectPrivate=false,changedShareIdentity=false,protonSettings=false,draftConflict=false,explicitDraft=true,reconciliationFails=false;QString reservedCandidate;std::atomic_int draftCollisions{0};
 std::function<void(const UploadRequest&,std::function<void(StatResult)>)> reconciliationHook;QMutex captureMutex;QList<UploadRequest> capturedUploads,capturedReconciliations;
 std::function<void(const ShareRequest&)> beforeCompletion;QList<QJsonObject> createOptions;QString expiresAt;
 // #1872: a provider that records its share's ID in the step's progress, as Nextcloud's does, and
 // every request's progress as it arrived.
 QString recordShareId,sharedLink="https://example.invalid/recorded#secret";QList<QJsonObject> requestProgress;
 ProviderCapabilities capabilities(const Destination& d)const override{auto c=storage.capabilities(d);c.sharing=true;c.privateUploads=true;return c;}
 QString defaultPublicationMode(const Destination&)const override{return privateDefault?"private":"share";}
 QString serializationKey(const Destination& d,const QJsonObject& o,const QString& n)const override{return storage.serializationKey(d,o,n);}
 std::optional<int> retryRequestTimeout(const Destination& d,const QJsonObject& p)const override{return protonSettings?ProtonProvider().retryRequestTimeout(d,p):std::optional<int>{};}
 Error validateSettings(const QJsonObject& s)const override{return protonSettings?ProtonProvider().validateSettings(s):storage.validateSettings(s);}
 void checkName(const Destination& d,const QString& n,std::function<void(NameCheck)> cb, std::shared_ptr<std::atomic_bool> cancellation = {})override{storage.checkName(d,n,cb,cancellation);}
 void upload(const UploadRequest& r,std::function<void(UploadResult)> cb)override{{QMutexLocker lock(&captureMutex);capturedUploads.append(r);}if(draftConflict&&r.candidate==reservedCandidate){++draftCollisions;cb({"collision",{}, explicitDraft?Error{"upload_draft_conflict","An unfinished upload reserves this name",{}}:Error{}});return;}storage.upload(r,[cb](UploadResult result){result.receipt.directUrl.clear();cb(result);});}
 void stat(const StorageReceipt& r,std::function<void(StatResult)> cb)override{storage.stat(r,cb);}
 void reconcile(const UploadRequest& r,std::function<void(StatResult)> cb)override{{QMutexLocker lock(&captureMutex);capturedReconciliations.append(r);}if(reconciliationHook){reconciliationHook(r,cb);return;}if(reconciliationFails&&draftCollisions.load()>0){cb({"unknown",{}, {"proton_request_timeout","Synthetic reconciliation deadline",{{"reason","deadline"},{"timeoutMs",2000},{"method","reconcile"}}}});return;}storage.reconcile(r,cb);}
 void remove(const DeleteRequest& r,DurableCheckpoint d,std::function<void(DeleteResult)> cb)override{storage.remove(r,d,cb);}
 void share(const ShareRequest& r,DurableCheckpoint durable,std::function<void(ShareResult)> cb)override{
  requestProgress.append(r.progress);
  const QJsonObject recorded=recordShareId.isEmpty()||r.action!="create"?QJsonObject{}:QJsonObject{{"schemaVersion",1},{"phase","created"},{"shareId",recordShareId}};
  const auto complete=[this,r,cb,recorded](Error e){if(e){cb({"failed",r.receipt,{},e});return;}auto receipt=r.receipt;if(r.action=="inspect"){++inspections;receipt.directUrl=inspectPrivate?QString{}:QString("https://example.invalid/recorded#secret");cb({inspectPrivate?"private":"shared",receipt,{}, {},expiresAt});return;}++shares;if(r.action=="create")createOptions.append(r.options);if(r.action=="create")receipt.directUrl=sharedLink;else receipt.directUrl.clear();if(changedShareIdentity)receipt.concurrencyToken="different-revision";if(beforeCompletion)beforeCompletion(r);cb({loseShareReply?"unknown":r.action=="create"?"shared":"revoked",receipt,recorded, {},r.action=="create"?expiresAt:QString{}});};
  if(r.action=="inspect")complete({});else durable({{"schemaVersion",1},{"phase","intent"}},complete);
 }
};
class ProtonTest : public QObject {
 Q_OBJECT
 static Operation uploaded() {
  Operation op;op.id="operation";op.created="2026-10-13T00:00:00Z";
  OperationItem item;item.artifact.id="item";item.artifact.name="sample.txt";item.uploadStatus="uploaded";
  item.receipt.destination={"proton-drive","profile","revision",ProtonProvider::defaults(),{{"mode","keychain"},{"reference","putgd/proton/profile"}}};
  item.receipt.objectReference={{"nodeUid","synthetic-node"},{"revisionUid","synthetic-revision"}};item.receipt.publicationId="publication";item.receipt.concurrencyToken="synthetic-revision";item.receipt.directUrl="https://drive.proton.me/urls/synthetic#access";item.shareStatus="shared";op.items={item};return op;
 }
 static bool sql(const QString& path,const QString& statement) {
  const auto connection=QUuid::createUuid().toString();bool ok=false;
  {auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);if(db.open()){QSqlQuery q(db);ok=q.exec(statement);}db.close();}
  QSqlDatabase::removeDatabase(connection);return ok;
 }
private slots:
 // #2005: the helper is a compiled Bun program, so an inherited BUN_OPTIONS
 // (--experimental-http3-fetch) or BUN_FEATURE_FLAG_* variable could switch on
 // Bun's HTTP/3 client. No Bun switch, and no caller-set Proton variable, reaches it.
 void helperEnvironmentDropsBunAndProtonSwitches() {
  QProcessEnvironment host;
  host.insert("PATH","/usr/bin");host.insert("HOME","/home/synthetic");host.insert("DBUS_SESSION_BUS_ADDRESS","unix:path=/run/user/1000/bus");
  host.insert("BUN_OPTIONS","--experimental-http3-fetch");host.insert("BUN_FEATURE_FLAG_EXPERIMENTAL_HTTP3_CLIENT","1");
  host.insert("BUN_FEATURE_FLAG_DISABLE_IPV6","1");host.insert("BUN_BE_BUN","1");host.insert("BUN_CONFIG_VERBOSE_FETCH","curl");
  host.insert("PROTON_DRIVE_API","https://example.invalid");host.insert("PUTGD_PROTON_DATA_DIR","/tmp/elsewhere");
  const auto env=ProtonProvider::helperEnvironment(host,"/run/synthetic/proton");
  for(const auto& key:env.keys())QVERIFY2(!key.startsWith("BUN_")&&!key.startsWith("PROTON_DRIVE_"),qPrintable(key));
  QCOMPARE(env.value("PUTGD_PROTON_DATA_DIR"),QString("/run/synthetic/proton"));
  QCOMPARE(env.value("PATH"),QString("/usr/bin"));QCOMPARE(env.value("HOME"),QString("/home/synthetic"));
  QCOMPARE(env.value("DBUS_SESSION_BUS_ADDRESS"),QString("unix:path=/run/user/1000/bus"));
 }
 void credentialModesAreValidatedByProvider() {
  ProviderRegistry registry;registry.add("proton-drive",std::make_shared<ProtonProvider>());registry.add("opaque",std::make_shared<SharingFixture>());
  QTemporaryDir tmp;auto doc=putgd::test::configuration(tmp.path());
  auto profile=doc["profiles"].toArray().first().toObject();profile["provider"]="proton-drive";profile["settings"]=ProtonProvider::defaults();doc["profiles"]=QJsonArray{profile};
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);},nullptr,[&](auto id,auto value){return registry.validateCredentials(id,value);});
  QCOMPARE(settings.save(doc,{}).error.code,QString("config_invalid"));
  putgd::test::Source source;OperationService operations(tmp.filePath("data"),settings,registry,source);HistoryService history(operations);LocalServer server(settings,operations,history);Error validation;
  server.dispatch({{"schemaVersion",1},{"requestId","synthetic"},{"session",server.socketPath()},{"method","settings.validate"},{"params",QJsonObject{{"document",doc}}}},[&](Error e,QJsonObject){validation=e;});QCOMPARE(validation.code,QString("config_invalid"));
  profile["credentials"]=QJsonObject{{"mode","keychain"},{"reference","putgd/proton/synthetic"}};doc["profiles"]=QJsonArray{profile};QVERIFY(settings.save(doc,{}));
  doc=putgd::test::configuration(tmp.path());QVERIFY(settings.save(doc,settings.revision()));
 }
 // One Retry finishes an uncertain create (#1399): its inspection finds the file
 // unshared with the create intent kept, and the same run makes the link, once.
 void uncertainCreateIsFinishedByOneRetry() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->loseShareReply=true;provider->inspectPrivate=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());
  const auto original=store.operation(id).items.first().receipt;QCOMPARE(store.operation(id).items.first().shareIntent,QString("create"));
  provider->loseShareReply=false;bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  const auto item=store.operation(id).items.first();QCOMPARE(item.shareStatus,QString("shared"));QVERIFY(item.shareIntent.isEmpty());QCOMPARE(store.operation(id).stateName(),QString("completed"));QCOMPARE(item.receipt.objectReference,original.objectReference);QCOMPARE(item.receipt.concurrencyToken,original.concurrencyToken);QCOMPARE(provider->shares.load(),2);QCOMPARE(provider->inspections.load(),1);QCOMPARE(provider->storage.uploads.load(),1);
 }
 // Finish share link (#1496) is a retry with scope sharing: it makes the wanted link once,
 // reports a link that already exists, gives a file changed at the destination no link,
 // never uploads, and leaves a failed local save to Retry local save.
 void linkOnlyRetryOnlyFinishesTheWantedLink_data() {
  QTest::addColumn<QString>("variant");QTest::addColumn<int>("shares");QTest::addColumn<int>("inspections");QTest::addColumn<QString>("status");
  QTest::newRow("unconfirmed link is made once")<<"unconfirmed"<<2<<1<<"shared";
  QTest::newRow("existing link is not made twice")<<"exists"<<1<<1<<"shared";
  QTest::newRow("deleted file gets no link")<<"removed"<<1<<0<<"unknown";
  QTest::newRow("failed local save is left alone")<<"localSave"<<2<<1<<"shared";
 }
 void linkOnlyRetryOnlyFinishesTheWantedLink() {
  QFETCH(QString,variant);QFETCH(int,shares);QFETCH(int,inspections);QFETCH(QString,status);
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->loseShareReply=true;provider->inspectPrivate=variant!="exists";registry.add("opaque",provider);
  auto doc=putgd::test::configuration(tmp.path());if(variant=="localSave"){auto archive=doc["archive"].toObject();archive["keepUploads"]=true;doc["archive"]=archive;QFile blocker(tmp.filePath("archive"));QVERIFY(blocker.open(QIODevice::WriteOnly));}
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(doc,{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());
  const auto itemId=store.operation(id).items.first().artifact.id;QVERIFY(store.detail(itemId)["linkFinishable"].toBool());
  if(variant=="localSave"){QVERIFY(store.detail(itemId)["local"].toObject()["status"]!="saved");QVERIFY(QFile::remove(tmp.filePath("archive")));}
  if(variant=="removed")QVERIFY(sql(operations.databasePath(),"UPDATE item_state SET remote_status='removed',data=json_set(data,'$.remoteStatus','removed')"));
  provider->loseShareReply=false;bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.message));retried=true;},true);PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  const auto detail=store.detail(itemId);QCOMPARE(detail["shareStatus"].toString(),status);QVERIFY(!detail["linkFinishable"].toBool());QCOMPARE(provider->shares.load(),shares);QCOMPARE(provider->inspections.load(),inspections);QCOMPARE(provider->storage.uploads.load(),1);
  if(status=="shared"&&variant!="localSave")QCOMPARE(store.operation(id).stateName(),QString("completed"));
  if(variant=="localSave")QVERIFY(detail["local"].toObject()["status"]!="saved");
 }
 // The resident, not the History row, decides that nothing is uploaded: a filtered or
 // paged row cannot see every file of its upload (#1496).
 void linkOnlyRetryRefusesWhileAFileNeedsItsUpload() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->storage.failUpload=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);const int uploads=provider->storage.uploads.load();
  provider->storage.failUpload=false;Error refused;bool answered=false;operations.retry(id,[&](Error e,QJsonObject){refused=e;answered=true;},true);PUTGD_TRY_VERIFY(answered);QCOMPARE(refused.code,QString("retry_would_upload"));
  PUTGD_COMPARE_STEADY(provider->storage.uploads.load(),uploads,50);QCOMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
 }
 // #1872: a Nextcloud revoke from History carries the share ID the create recorded and a digest of
 // the link's token, never the link, and clients see neither. Other providers' progress is untouched.
 void nextcloudRevokeCarriesTheRecordedShare() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->recordShareId="7";provider->sharedLink="https://cloud.example.invalid/s/SyntheticShareToken1";registry.add("nextcloud",provider);
  auto doc=putgd::test::configuration(tmp.path());auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();profile["provider"]="nextcloud";profiles[0]=profile;doc["profiles"]=profiles;
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(doc,{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);HistoryService history(operations);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(id).items.first();
  QCOMPARE(item.shareStatus,QString("shared"));
  QJsonObject reply;QString revokeId;history.changeSharing(item.artifact.id,"revoke",{},[&](Error e,QJsonObject d){QVERIFY(!e);reply=d;revokeId=d["shareOperationId"].toString();});PUTGD_TRY_COMPARE(store.sharing(revokeId)["status"].toString(),QString("revoked"));
  const auto sent=provider->requestProgress.last();
  QCOMPARE(sent["shareId"].toString(),QString("7"));
  QCOMPARE(sent["tokenDigest"].toString(),QString::fromLatin1(QCryptographicHash::hash("SyntheticShareToken1",QCryptographicHash::Sha256).toHex()));
  QVERIFY(!QJsonDocument(sent).toJson().contains("SyntheticShareToken1"));
  QVERIFY(!reply["sharing"].toObject()["progress"].toObject().contains("tokenDigest"));QVERIFY(!reply["sharing"].toObject()["progress"].toObject().contains("shareId"));
  QJsonObject detail;history.detail(item.artifact.id,[&](Error e,QJsonObject d){QVERIFY(!e);detail=d;});PUTGD_TRY_VERIFY(!detail.isEmpty());
  QVERIFY(!detail["shareProgress"].toObject().contains("shareId"));QVERIFY(!detail["shareProgress"].toObject().contains("tokenDigest"));
  QJsonObject listed;history.list(HistoryQuery{},[&](Error e,QJsonObject d){QVERIFY(!e);listed=d;});PUTGD_TRY_VERIFY(!listed.isEmpty());
  QVERIFY(!listed["records"].toArray().isEmpty());
  for(const auto& record:listed["records"].toArray()){QVERIFY(!record.toObject()["shareProgress"].toObject().contains("shareId"));QVERIFY(!record.toObject()["shareProgress"].toObject().contains("tokenDigest"));}
  QJsonObject inspected;history.inspectSharing(revokeId,[&](Error e,QJsonObject d){QVERIFY(!e);inspected=d;});PUTGD_TRY_VERIFY(!inspected.isEmpty());QVERIFY(!inspected["progress"].toObject().contains("tokenDigest"));
  // A provider other than Nextcloud gets the request progress it always had.
  QVERIFY(HistoryService::recordedShare(item.receipt,QJsonObject{{"shareId","7"}},"revoke").contains("shareId"));
  auto other=item.receipt;other.destination.providerId="proton-drive";QVERIFY(HistoryService::recordedShare(other,QJsonObject{{"shareId","7"}},"revoke").isEmpty());
 }
 // Create share link without options keeps the options the upload asked for (#1496).
 void historyCreateKeepsTheRequestedLinkOptions() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->privateDefault=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);HistoryService history(operations);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(id).items.first();
  provider->loseShareReply=true;const QJsonObject options{{"expirationDays",2},{"passwordReference","synthetic-password-reference"}};QString shareId;history.changeSharing(item.artifact.id,"create",options,[&](Error e,QJsonObject d){QVERIFY(!e);shareId=d["shareOperationId"].toString();});PUTGD_TRY_COMPARE(store.sharing(shareId)["status"].toString(),QString("unknown"));
  provider->inspectPrivate=true;QString inspectId;history.changeSharing(item.artifact.id,"inspect",{},[&](Error e,QJsonObject d){QVERIFY(!e);inspectId=d["shareOperationId"].toString();});PUTGD_TRY_COMPARE(store.sharing(inspectId)["status"].toString(),QString("private"));
  provider->loseShareReply=false;QString createId;history.changeSharing(item.artifact.id,"create",{},[&](Error e,QJsonObject d){QVERIFY(!e);createId=d["shareOperationId"].toString();});PUTGD_TRY_COMPARE(store.sharing(createId)["status"].toString(),QString("shared"));QCOMPARE(provider->createOptions.last(),options);
 }
 void journalFailureStopsPollingAndCanBeInspected_data() {QTest::addColumn<bool>("runningFailure");QTest::newRow("running-transition")<<true;QTest::newRow("terminal-write")<<false;}
 void journalFailureStopsPollingAndCanBeInspected() {
  QFETCH(bool,runningFailure);QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->privateDefault=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(id).items.first();
  const auto path=operations.databasePath();const QString fail="CREATE TRIGGER fail_share BEFORE UPDATE ON sharing_operations BEGIN SELECT RAISE(FAIL,'synthetic journal failure'); END";
  if(!runningFailure)provider->beforeCompletion=[path,fail](const ShareRequest&){QVERIFY(sql(path,fail));};
  HistoryService history(operations);QString shareId;history.changeSharing(item.artifact.id,"create",{},[&](Error e,QJsonObject r){QVERIFY(!e);shareId=r["shareOperationId"].toString();if(runningFailure)QVERIFY(sql(path,fail));});PUTGD_TRY_VERIFY(!shareId.isEmpty());
  // One inspection at a time: each poll waits for its own reply instead of
  // queueing another request every few milliseconds on a loaded runner.
  const auto inspect=[&]{auto reply=std::make_shared<std::optional<QJsonObject>>();history.inspectSharing(shareId,[reply](Error e,QJsonObject d){QVERIFY(!e);*reply=d;});return putgd::test::waitFor([&]{return reply->has_value();})?**reply:QJsonObject{};};
  QJsonObject stopped;PUTGD_TRY_VERIFY((stopped=inspect())["state"]=="interrupted");
  QCOMPARE(stopped["status"].toString(),QString("unknown"));QCOMPARE(stopped["error"].toObject()["code"].toString(),QString("history_io"));QVERIFY(stopped["receipt"].toObject()["directUrl"].toString().isEmpty());QCOMPARE(provider->shares.load(),runningFailure?0:1);QVERIFY(!store.detail(item.artifact.id)["linkAvailable"].toBool());
  QVERIFY(sql(path,"DROP TRIGGER fail_share"));provider->beforeCompletion={};QString inspectId;history.changeSharing(item.artifact.id,"inspect",{},[&](Error e,QJsonObject d){QVERIFY(!e);inspectId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!inspectId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(inspectId)["state"].toString(),QString("completed"));
  QCOMPARE(store.sharing(shareId)["state"].toString(),QString("interrupted"));QCOMPARE(provider->shares.load(),runningFailure?0:1);QCOMPARE(provider->inspections.load(),1);QCOMPARE(provider->storage.uploads.load(),1);
 }
 void expiredPreviouslySharedLinkIsNotRecreatedByRetry() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);HistoryService history(operations);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(id).items.first();QCOMPARE(item.shareStatus,QString("shared"));
  provider->inspectPrivate=true;QString inspectId;history.changeSharing(item.artifact.id,"inspect",{},[&](Error e,QJsonObject d){QVERIFY(!e);inspectId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!inspectId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(inspectId)["status"].toString(),QString("private"));QVERIFY(store.operation(id).items.first().shareIntent.isEmpty());
  bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QCOMPARE(provider->shares.load(),1);QCOMPARE(provider->storage.uploads.load(),1);QVERIFY(!store.detail(item.artifact.id)["linkAvailable"].toBool());
 }
 void confirmedLinkExpiryIsKeptAndExpiredLinkIsNeverRecreated() {
  // The confirmed expiry reaches the share state, history.detail and share.inspect;
  // once it passes the link is reported expired and is not offered or recreated (#253).
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();const auto future=QDateTime::currentDateTimeUtc().addDays(7).toString(Qt::ISODateWithMs);provider->expiresAt=future;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);HistoryService history(operations);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(id).items.first();
  auto detail=store.detail(item.artifact.id);QCOMPARE(detail["shareStatus"].toString(),QString("shared"));QCOMPARE(detail["shareExpiresAt"].toString(),future);QVERIFY(detail["linkAvailable"].toBool());
  QJsonObject created;history.inspectSharing(detail["shareOperationId"].toString(),[&](Error e,QJsonObject d){QVERIFY(!e);created=d;});PUTGD_TRY_VERIFY(!created.isEmpty());QCOMPARE(created["expiresAt"].toString(),future);
  const auto past=QDateTime::currentDateTimeUtc().addSecs(-60).toString(Qt::ISODateWithMs);provider->expiresAt=past;provider->inspectPrivate=true;
  QString inspectId;history.changeSharing(item.artifact.id,"inspect",{},[&](Error e,QJsonObject d){QVERIFY(!e);inspectId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!inspectId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(inspectId)["status"].toString(),QString("private"));
  QJsonObject inspected;history.inspectSharing(inspectId,[&](Error e,QJsonObject d){QVERIFY(!e);inspected=d;});PUTGD_TRY_VERIFY(!inspected.isEmpty());QCOMPARE(inspected["expiresAt"].toString(),past);
  detail=store.detail(item.artifact.id);QCOMPARE(detail["shareExpiresAt"].toString(),past);QVERIFY(!detail["linkAvailable"].toBool());
  bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QCOMPARE(provider->shares.load(),1);QCOMPARE(provider->inspections.load(),1);QCOMPARE(provider->storage.uploads.load(),1);
  // A link whose recorded expiry passed on this clock is not offered, even before anyone inspects it.
  auto shared=store.sharing(detail["shareOperationId"].toString());shared["id"]="synthetic-clock-expired";shared["action"]="inspect";shared["status"]="shared";shared["expiresAt"]=past;auto receipt=shared["receipt"].toObject();receipt["directUrl"]="https://example.invalid/recorded#secret";shared["receipt"]=receipt;QVERIFY(!store.saveSharing(shared));
  detail=store.detail(item.artifact.id);QCOMPARE(detail["shareStatus"].toString(),QString("shared"));QVERIFY(!detail["linkAvailable"].toBool());
  // An uncertain result keeps the last confirmed expiry; a revocation clears it.
  shared["id"]="synthetic-uncertain";shared["status"]="unknown";shared.remove("expiresAt");QVERIFY(!store.saveSharing(shared));QCOMPARE(store.detail(item.artifact.id)["shareExpiresAt"].toString(),past);
  shared["id"]="synthetic-revoked";shared["action"]="revoke";shared["status"]="revoked";QVERIFY(!store.saveSharing(shared));QVERIFY(!store.detail(item.artifact.id).contains("shareExpiresAt"));
 }
 void retryPreservesExplicitLinkProtectionOptions() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->privateDefault=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);HistoryService history(operations);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(id).items.first();
  provider->loseShareReply=true;const QJsonObject options{{"expirationDays",2},{"passwordReference","synthetic-password-reference"}};QString shareId;history.changeSharing(item.artifact.id,"create",options,[&](Error e,QJsonObject d){QVERIFY(!e);shareId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!shareId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(shareId)["status"].toString(),QString("unknown"));
  provider->inspectPrivate=true;QString inspectId;history.changeSharing(item.artifact.id,"inspect",{},[&](Error e,QJsonObject d){QVERIFY(!e);inspectId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!inspectId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(inspectId)["status"].toString(),QString("private"));
  QCOMPARE(store.operation(id).items.first().shareIntentOptions,options);provider->loseShareReply=false;bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QCOMPARE(store.operation(id).items.first().shareStatus,QString("shared"));QCOMPARE(provider->createOptions.last(),options);QCOMPARE(provider->storage.uploads.load(),1);QCOMPARE(provider->shares.load(),2);QCOMPARE(provider->inspections.load(),1);
 }
 void automaticSharingJournalFailureCanBeInspected() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);HistoryService history(operations);PUTGD_TRY_VERIFY(operations.ready());
  const auto path=operations.databasePath();provider->beforeCompletion=[path](const ShareRequest&){QVERIFY(sql(path,"CREATE TRIGGER fail_share BEFORE UPDATE ON sharing_operations BEGIN SELECT RAISE(FAIL,'synthetic journal failure'); END"));};
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(path);const auto detail=store.detail(store.operation(id).items.first().artifact.id);const auto shareId=detail["shareOperationId"].toString();QVERIFY(!shareId.isEmpty());QCOMPARE(detail["shareStatus"].toString(),QString("pending"));QCOMPARE(source.copies,0);
  QJsonObject stopped;history.inspectSharing(shareId,[&](Error e,QJsonObject d){QVERIFY(!e);stopped=d;});PUTGD_TRY_COMPARE(stopped["state"].toString(),QString("interrupted"));
  QVERIFY(sql(path,"DROP TRIGGER fail_share"));provider->beforeCompletion={};QString inspectId;history.changeSharing(detail["id"].toString(),"inspect",{},[&](Error e,QJsonObject d){QVERIFY(!e);inspectId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!inspectId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(inspectId)["status"].toString(),QString("shared"));QCOMPARE(provider->storage.uploads.load(),1);QCOMPARE(provider->shares.load(),1);QCOMPARE(provider->inspections.load(),1);
 }
 void changedShareReceiptIsNeverExposed() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->changedShareIdentity=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(id).items.first();
  QCOMPARE(item.shareStatus,QString("unknown"));QVERIFY(item.receipt.directUrl.isEmpty());QCOMPARE(item.receipt.concurrencyToken,provider->storage.objects.value(item.receipt.objectReference["fileId"].toString()).concurrencyToken);QCOMPARE(source.copies,0);
  HistoryService history(operations);QString inspectId;history.changeSharing(item.artifact.id,"inspect",{},[&](Error e,QJsonObject d){QVERIFY(!e);inspectId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!inspectId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(inspectId)["status"].toString(),QString("shared"));
  QString shareId;history.changeSharing(item.artifact.id,"create",{},[&](Error e,QJsonObject d){QVERIFY(!e);shareId=d["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!shareId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(shareId)["status"].toString(),QString("unknown"));QCOMPARE(store.detail(item.artifact.id)["receipt"].toObject()["concurrencyToken"].toString(),item.receipt.concurrencyToken);QVERIFY(!store.detail(item.artifact.id)["linkAvailable"].toBool());QCOMPARE(provider->storage.uploads.load(),1);
 }
 void stoppedUploadIsDefiniteFailure() {
  ProtonProvider provider;provider.shutdown();UploadRequest request;request.condition="absent";UploadResult result;provider.upload(request,[&](UploadResult r){result=r;});QCOMPARE(result.status,QString("failed"));QCOMPARE(result.error.code,QString("operation_cancelled"));
 }
 void privateUploadSharesLaterWithoutReupload() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->privateDefault=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));
  putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString operationId;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);operationId=d["operationId"].toString();});PUTGD_TRY_VERIFY(!operationId.isEmpty());PUTGD_TRY_COMPARE(provider->storage.uploads.load(),1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  QCOMPARE(source.copies,0);QCOMPARE(provider->shares.load(),0);HistoryStore store(operations.databasePath());const auto item=store.operation(operationId).items.first();QCOMPARE(item.shareStatus,QString("private"));
  HistoryService history(operations);QString shareId;history.changeSharing(item.artifact.id,"create",{},[&](Error e,QJsonObject r){QVERIFY(!e);shareId=r["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!shareId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(shareId)["status"].toString(),QString("shared"));QVERIFY(store.detail(item.artifact.id)["linkAvailable"].toBool());QCOMPARE(provider->storage.uploads.load(),1);
  QString revokeId;history.changeSharing(item.artifact.id,"revoke",{},[&](Error e,QJsonObject r){QVERIFY(!e);revokeId=r["shareOperationId"].toString();});PUTGD_TRY_VERIFY(!revokeId.isEmpty());PUTGD_TRY_COMPARE(store.sharing(revokeId)["status"].toString(),QString("revoked"));QVERIFY(!store.detail(item.artifact.id)["linkAvailable"].toBool());
  bool retried=false;operations.retry(operationId,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QCOMPARE(provider->shares.load(),2);QCOMPARE(provider->storage.uploads.load(),1);QVERIFY(!store.detail(item.artifact.id)["linkAvailable"].toBool());
 }
 void uncertainShareInspectsWithoutReuploadOrNewMutation() {
  QTemporaryDir tmp;ProviderRegistry registry;auto provider=std::make_shared<SharingFixture>();provider->loseShareReply=true;registry.add("opaque",provider);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  QString id;operations.invoke("clipboard",[&](Error e,QJsonObject d){QVERIFY(!e);id=d["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());QCOMPARE(store.operation(id).items.first().shareStatus,QString("unknown"));QCOMPARE(source.copies,0);
  bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QCOMPARE(provider->storage.uploads.load(),1);QCOMPARE(provider->shares.load(),1);QCOMPARE(provider->inspections.load(),1);QCOMPARE(store.operation(id).items.first().shareStatus,QString("shared"));
 }
 void compiledRuntimeRejectsInvalidInputWithoutAccountAccess() {
#if PUTGD_TEST_PROTON_BUNDLED
  ProtonProvider provider;Destination destination{"proton-drive","synthetic","revision",ProtonProvider::defaults(),{{"mode","keychain"},{"reference","putgd/proton/synthetic-parser-test"}}};Error error;
  destination.settings["accountRootUid"]=QString(22,'a')+"~"+QString(22,'b');destination.settings["folderUid"]=QString(22,'a')+"~"+QString(22,'c');destination.settings["folderName"]="Synthetic folder";
  provider.setup("storeSharePassword",destination,{{"reference","synthetic-reference"},{"password",""}},error);
  QCOMPARE(error.code,QString("invalid_request"));QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
#else
  QSKIP("This build intentionally excludes the separately provisioned runtime");
#endif
 }
 void shutdownRejectsNewHelperWork() {
  ProtonProvider provider;provider.shutdown();Error error;provider.setup("connect",{}, {},error);QCOMPARE(error.code,QString("operation_cancelled"));QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
 void cancellationReachesBothReconciliationPaths_data(){QTest::addColumn<bool>("collision");QTest::newRow("unknown-retry")<<false;QTest::newRow("collision")<<true;}
 void cancellationReachesBothReconciliationPaths(){
  QFETCH(bool,collision);QTemporaryDir tmp;ProviderRegistry registry;auto fixture=std::make_shared<SharingFixture>();fixture->storage.loseReply=true;registry.add("opaque",fixture);SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());
  if(collision){auto op=store.operation(id);op.items.first().uploadStatus="stored";QVERIFY(!store.saveOperation(op));}
  UploadRequest request;std::function<void(StatResult)> complete;bool waiting=false;fixture->reconciliationHook=[this,&request,&complete,&waiting](const UploadRequest& r,auto cb){QMetaObject::invokeMethod(this,[&request,&complete,&waiting,r,cb]{request=r;complete=cb;waiting=true;},Qt::QueuedConnection);};auto drain=qScopeGuard([&]{if(complete){complete({"unknown",{}, {}});complete={};}(void)putgd::test::waitFor([&]{return !operations.diagnostics()["activeOperations"].toInt();},1000);});bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried&&waiting);QVERIFY(request.cancellation);bool cancelled=false;operations.cancel(id,[&](Error e,QJsonObject){QVERIFY(!e);cancelled=true;});PUTGD_TRY_VERIFY(cancelled&&request.cancellation->load());complete({"unknown",{}, {"operation_cancelled","Synthetic reconciliation cancelled",{}}});complete={};PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);QCOMPARE(store.operation(id).stateName(),QString("cancelled"));QCOMPARE(source.copies,0);
 }
 void explicitRetryUsesLongerCurrentBudgetWithoutChangingAcceptedDestination() {
  QTemporaryDir tmp;ProviderRegistry registry;auto fixture=std::make_shared<SharingFixture>();fixture->protonSettings=true;fixture->storage.loseReply=true;registry.add("proton-drive",fixture);
  SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});auto doc=putgd::test::configuration(tmp.path());auto profile=doc["profiles"].toArray().first().toObject();profile["provider"]="proton-drive";profile["settings"]=ProtonProvider::defaults();profile["credentials"]=QJsonObject{{"mode","keychain"},{"reference","putgd/proton/synthetic-retry"}};doc["profiles"]=QJsonArray{profile};QVERIFY(settings.save(doc,{}));
  putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto accepted=store.operation(id);QCOMPARE(accepted.items.first().uploadStatus,QString("unknown"));
  auto values=profile["settings"].toObject();values["requestTimeoutMs"]=3600000;profile["settings"]=values;doc["profiles"]=QJsonArray{profile};QVERIFY(settings.save(doc,settings.revision()));{QMutexLocker lock(&fixture->storage.mutex);fixture->storage.objects.clear();}bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  const auto after=store.operation(id);QCOMPARE(after.publicJson()["requestTimeoutMs"].toInt(),3600000);QCOMPARE(after.destination.toJson(),accepted.destination.toJson());QCOMPARE(after.settings.document,accepted.settings.document);QCOMPARE(after.items.first().uploadStatus,QString("unknown"));QCOMPARE(fixture->storage.uploads.load(),2);QCOMPARE(after.items.first().publicationId,accepted.items.first().publicationId);
  {QMutexLocker lock(&fixture->captureMutex);QCOMPARE(fixture->capturedUploads.last().requestTimeoutMs.value_or(0),3600000);QCOMPARE(fixture->capturedReconciliations.last().requestTimeoutMs.value_or(0),3600000);}
  values["requestTimeoutMs"]=1000;profile["settings"]=values;doc["profiles"]=QJsonArray{profile};QVERIFY(settings.save(doc,settings.revision()));QVERIFY(settings.reload());{QMutexLocker lock(&fixture->storage.mutex);fixture->storage.objects.clear();}fixture->storage.loseReply=false;retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);const auto final=store.operation(id);QCOMPARE(final.publicJson()["requestTimeoutMs"].toInt(),3600000);QCOMPARE(final.destination.toJson(),accepted.destination.toJson());QCOMPARE(final.settings.document,accepted.settings.document);QCOMPARE(final.items.first().uploadStatus,QString("uploaded"));QCOMPARE(fixture->storage.uploads.load(),3);
  {QMutexLocker lock(&fixture->captureMutex);QCOMPARE(fixture->capturedUploads.last().requestTimeoutMs.value_or(0),3600000);QCOMPARE(fixture->capturedReconciliations.last().requestTimeoutMs.value_or(0),3600000);}
 }
 void retryRenamesExplicitDraftCollisionOnlyAfterMissingPublicationIsConfirmed_data(){QTest::addColumn<bool>("explicitDraft");QTest::addColumn<bool>("lookupFailure");QTest::newRow("explicit-draft")<<true<<false;QTest::newRow("generic-collision")<<false<<false;QTest::newRow("reconciliation-deadline")<<true<<true;}
 void retryRenamesExplicitDraftCollisionOnlyAfterMissingPublicationIsConfirmed() {
  QFETCH(bool,explicitDraft);QFETCH(bool,lookupFailure);const bool recovered=explicitDraft&&!lookupFailure;
  QTemporaryDir tmp;ProviderRegistry registry;auto fixture=std::make_shared<SharingFixture>();fixture->storage.loseReply=true;registry.add("opaque",fixture);SettingsService settings(tmp.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(putgd::test::configuration(tmp.path()),{}));putgd::test::Source source;source.payload=putgd::test::textPayload();OperationService operations(tmp.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());QString id;operations.invoke("clipboard",[&](Error e,QJsonObject r){QVERIFY(!e);id=r["operationId"].toString();});PUTGD_TRY_VERIFY(!id.isEmpty());PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);HistoryStore store(operations.databasePath());const auto accepted=store.operation(id);fixture->reservedCandidate=accepted.items.first().candidate;fixture->draftConflict=true;fixture->explicitDraft=explicitDraft;fixture->reconciliationFails=lookupFailure;fixture->storage.loseReply=false;{QMutexLocker lock(&fixture->storage.mutex);fixture->storage.objects.clear();}
  bool retried=false;operations.retry(id,[&](Error e,QJsonObject){QVERIFY(!e);retried=true;});PUTGD_TRY_VERIFY(retried);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);const auto after=store.operation(id);QCOMPARE(after.stateName(),QString(recovered?"completed":"partial"));QCOMPARE(after.items.first().uploadStatus,QString(recovered?"uploaded":"unknown"));QCOMPARE(after.items.first().candidate!=fixture->reservedCandidate,recovered);QCOMPARE(after.items.first().publicationId,accepted.items.first().publicationId);QCOMPARE(fixture->draftCollisions.load(),1);QCOMPARE(fixture->storage.uploads.load(),recovered?2:1);QCOMPARE(fixture->storage.deletes.load(),0);QCOMPARE(source.reads,1);if(!recovered){QCOMPARE(after.items.first().phase,QString("unknown"));QCOMPARE(after.items.first().error.code,QString(lookupFailure?"proton_request_timeout":"publication_unknown"));if(lookupFailure)QCOMPARE(after.items.first().error.details["reason"].toString(),QString("deadline"));}
 }
 void retryBudgetRequiresMatchingAccountAndFolderAndNeverShortensAcceptedDeadline(){
  ProtonProvider provider;auto acceptedSettings=provider.defaults();acceptedSettings["requestTimeoutMs"]=600000;acceptedSettings["accountRootUid"]=QString(22,'a')+"~"+QString(22,'b');acceptedSettings["folderUid"]=QString(22,'a')+"~"+QString(22,'c');Destination accepted{"proton-drive","profile","revision",acceptedSettings,{{"mode","keychain"},{"reference","putgd/proton/synthetic-budget"}}};auto current=acceptedSettings;current["requestTimeoutMs"]=3600000;QJsonObject profile{{"id","profile"},{"provider","proton-drive"},{"settings",current},{"credentials",accepted.credentialReference}};QCOMPARE(provider.retryRequestTimeout(accepted,profile).value(),3600000);current["requestTimeoutMs"]=1000;profile["settings"]=current;QCOMPARE(provider.retryRequestTimeout(accepted,profile).value(),600000);
  for(const auto& field:QStringList{"id","provider","credentials","accountRootUid","folderUid"}){auto changed=profile;if(field=="credentials")changed[field]=QJsonObject{{"mode","keychain"},{"reference","putgd/proton/other-account"}};else if(field=="accountRootUid"||field=="folderUid"){auto other=current;other[field]=QString(22,'a')+"~"+QString(22,'d');QVERIFY(!provider.validateSettings(other));changed["settings"]=other;}else changed[field]="different";QVERIFY(!provider.retryRequestTimeout(accepted,changed));}
 }
 void extendedDeadlineAndRetryBudgetPreserveDestinationIdentity() {
  ProtonProvider provider;auto values=provider.defaults();values["requestTimeoutMs"]=86400000;QVERIFY(!provider.validateSettings(values));
  for(const auto invalid:QJsonArray{999,86400001,120000.5}){auto bad=values;bad["requestTimeoutMs"]=invalid;QVERIFY(provider.validateSettings(bad));}
 }
 void pureSettingsAndHonestCapabilities() {
  ProtonProvider provider;auto settings=provider.defaults();QVERIFY(!provider.validateSettings(settings));
  settings["password"]="must-not-be-settings";QVERIFY(provider.validateSettings(settings));
  const auto caps=provider.capabilities({});QVERIFY(caps.conditionalCreate);QVERIFY(caps.sharing);QVERIFY(caps.privateUploads);QVERIFY(!caps.conditionalReplace);QVERIFY(!caps.remove);QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }

 void optionalFolderDisplayNamePreservesExistingConfigurations() {
  ProtonProvider provider;auto settings=provider.defaults();QVERIFY(!provider.validateSettings(settings));
  settings["accountRootUid"]=QString(22,'a')+"~"+QString(22,'b');settings["folderUid"]=QString(22,'a')+"~"+QString(22,'c');
  settings["folderName"]=QString::fromUtf8("Synthetic folder – 📁");QVERIFY(!provider.validateSettings(settings));
  for(const auto& invalid:QJsonArray{42,QJsonValue::Null,"",QString(256,'x'),QString::fromUtf8("é").repeated(128),QString(QChar(0))}){auto bad=settings;bad["folderName"]=invalid;QVERIFY(provider.validateSettings(bad));}
  auto missing=settings;missing["folderUid"]="";QVERIFY(provider.validateSettings(missing));
 }
 void serializationIgnoresProfileEditsAndVersions() {
  ProtonProvider provider;Destination a{"proton-drive","a","r1",{{"accountRootUid","account"},{"folderUid","folder"}},{}};
  auto b=a;b.profileId="b";b.profileRevision="r2";
  const QJsonObject ref{{"accountRootUid","account"},{"folderUid","folder"},{"name","file.txt"},{"nodeUid","node"},{"revisionUid","revision"}};
  QCOMPARE(provider.serializationKey(a,{},"file.txt"),provider.serializationKey(b,ref,{}));
  // #2479: an unchecked capture's reference is the helper's checkName reference for a free name
  // (protocol.ts `reference`), so it serializes with the file it becomes; no folder, no reference.
  const QJsonObject absent{{"accountRootUid","account"},{"folderUid","folder"},{"name","file.txt"}};
  QCOMPARE(provider.absentReference(a,"file.txt"),absent);
  QCOMPARE(provider.serializationKey(a,provider.absentReference(a,"file.txt"),"other.txt"),provider.serializationKey(b,ref,{}));
  auto unset=a;unset.settings["folderUid"]="";QVERIFY(provider.absentReference(unset,"file.txt").isEmpty());
 }
 void failedCheckpointPreventsHelperStart() {
  ProtonProvider provider;ShareRequest req;req.id="share";req.action="revoke";req.receipt=uploaded().items.first().receipt;int callbacks=0;
  provider.share(req,[](const QJsonObject&,auto acknowledge){acknowledge({"history_io","Synthetic commit failure",{}});},[&](ShareResult r){++callbacks;QCOMPARE(r.status,QString("failed"));QCOMPARE(r.error.code,QString("history_io"));});
  QCOMPARE(callbacks,1);QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
 void revocationSurvivesOldOperationWrites() {
  QTemporaryDir tmp;HistoryStore store(tmp.filePath("history.sqlite"));auto op=uploaded();QVERIFY(!store.saveOperation(op));
  auto receipt=op.items.first().receipt;receipt.directUrl.clear();
  QJsonObject doc{{"id","share"},{"historyId","item"},{"action","revoke"},{"state","completed"},{"status","revoked"},{"receipt",receipt.toJson()},{"progress",QJsonObject{{"schemaVersion",1}}}};
  QVERIFY(!store.saveSharing(doc));QCOMPARE(StorageReceipt::fromJson(store.detail("item")["receipt"].toObject()).destination.toJson(),receipt.destination.toJson());QVERIFY(!store.saveOperation(op));
  auto item=store.detail("item");QVERIFY(!item["linkAvailable"].toBool());QCOMPARE(item["receipt"].toObject()["directUrl"].toString(),QString{});
  QVERIFY(!store.operation("operation").items.first().linkAvailable());
  QVERIFY(!store.recent(10).first().toObject()["items"].toArray().first().toObject()["receipt"].toObject()["directUrl"].toString().size());
 }
 void interruptedSharingRequiresInspection() {
  QTemporaryDir tmp;HistoryStore store(tmp.filePath("history.sqlite"));auto op=uploaded();QVERIFY(!store.saveOperation(op));
  QJsonObject doc{{"id","share"},{"historyId","item"},{"action","revoke"},{"state","running"},{"status","pending"},{"receipt",op.items.first().receipt.toJson()},{"progress",QJsonObject{{"schemaVersion",1}}}};
  QVERIFY(!store.saveSharing(doc));store.recover();
  QCOMPARE(store.sharing("share")["status"].toString(),QString("unknown"));QVERIFY(!store.detail("item")["linkAvailable"].toBool());
  QVERIFY(!store.clear());QCOMPARE(store.list({}).total,1);
 }
 void publicationOverridesRoundTrip() {
  auto doc=Settings::defaults();auto actions=doc["actions"].toObject();auto action=actions["clipboard"].toObject();action["publicationMode"]="private";actions["clipboard"]=action;doc["actions"]=actions;
  QVERIFY(!Settings::validate(doc));QCOMPARE(Settings::fromValidated(doc).actions["clipboard"].publicationMode,QString("private"));
 }
};
QTEST_GUILESS_MAIN(ProtonTest)
#include "test_proton.moc"
