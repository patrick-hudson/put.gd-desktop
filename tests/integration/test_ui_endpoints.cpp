#include "fixtures/U2Fixtures.h"
#include "app/LocalServer.h"
#include "app/SetupService.h"
#include "app/DestinationStatus.h"
#include "core/DestinationCheck.h"
#include "core/BuildInfo.h"
#include <QLocalSocket>
#include <QElapsedTimer>
#include <QSignalSpy>
#include "fixtures/Waits.h"
using namespace putgd;
using namespace putgd::test;

class UiEndpointsTest : public QObject {
 Q_OBJECT
 struct Fixture {
  QTemporaryDir root;
  ProviderRegistry providers;
  SettingsService settings{root.filePath("config.json"),[](const QString& provider,const QJsonObject& value){
   if(provider=="opaque"&&value==QJsonObject{{"workspace","fixture-workspace"}})return Error{};
   return Error{"config_invalid","Synthetic provider settings required",{}};
  }};
  Source source;
  OperationService operations{root.filePath("data"),settings,providers,source};
  HistoryService history{operations};
  LocalServer server{settings,operations,history};
  bool saveProfiles(int count=1) {
   auto document=configuration(root.path(),true);QJsonArray profiles;
   for(int i=0;i<count;++i)profiles.append(QJsonObject{{"id",count==1?"test":QString("profile%1").arg(i)},{"label","Synthetic destination"},{"provider","opaque"},{"settings",QJsonObject{{"workspace","fixture-workspace"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});
   document["profiles"]=profiles;return bool(settings.save(document,settings.revision()));
  }
 };
 static void request(LocalServer& server,const QString& method,const QJsonObject& params,JsonReply reply) {
  server.dispatch({{"schemaVersion",1},{"requestId","ui-endpoint-test"},{"session",server.socketPath()},{"method",method},{"params",params}},std::move(reply));
 }
 static QJsonObject wire(LocalServer& server,const QString& method,const QJsonObject& params) {
  QLocalSocket socket;socket.connectToServer(server.socketPath());if(!socket.waitForConnected(1000))return {};
  socket.write(QJsonDocument(QJsonObject{{"schemaVersion",1},{"requestId","wire-setup-test"},{"session",server.socketPath()},{"method",method},{"params",params}}).toJson(QJsonDocument::Compact)+'\n');
  QElapsedTimer timer;timer.start();QByteArray response;
  while(timer.elapsed()<putgd::test::scaled(3000)&&!response.contains('\n')){QCoreApplication::processEvents();response+=socket.readAll();putgd::test::settle(1);}
  return QJsonDocument::fromJson(response).object();
 }
private slots:
 void previewRequestsRequireExplicitConsent(){
  Fixture f;QVERIFY(f.saveProfiles());PUTGD_TRY_VERIFY(f.operations.ready());
  const QList<QJsonObject> invalid{
   {{"action","clearAll"}},{{"action","clearDetails"},{"confirm",false}},
   {{"action","scan"},{"allowRemote",true}},{{"action","restore"}},
   {{"action","refresh"},{"id","fixture"},{"allowRemote","true"}}};
  for(const auto& params:invalid){
   QString code;
   request(f.server,"history.previews",params,[&](Error e,QJsonObject){code=e.code;});
   PUTGD_TRY_COMPARE(code,QString("invalid_request"));
  }
  QJsonObject job;
  request(f.server,"history.previews",{{"action","scan"}},[&](Error e,QJsonObject result){QVERIFY(!e);job=result;});
  PUTGD_TRY_VERIFY(!job["jobId"].toString().isEmpty());
  QString refusal;
  request(f.server,"history.previews",{{"action","restore"},{"jobId","stale"}},[&](Error e,QJsonObject){refusal=e.code;});
  PUTGD_TRY_VERIFY(refusal=="preview_busy"||refusal=="preview_scan_required");
 }

 // #2118: an SFTP destination's passed check is the session's only while the session holds its
 // password or key passphrase: a restart forgets it then, and keeps it for the SSH agent or a key
 // file, a secret cleared again, a store that failed, and a switch from keychain to session.
 // #2118: whether a check is the session's is decided when it is recorded. A check made with a
 // session password, then the destination switched to the keychain, then an unrelated save, a
 // restart and a switch back to this session: the check is gone, never written.
 // #1692: a passed Test is the resident's, on disk, so a new helper or a restarted resident
 // still shows it. A label change keeps it, a connection or credential change does not, and
 // uploads confirm it: a refused sign-in fails it, a network failure leaves it.
 // #293: update.status and update.check take no parameters and need the service.
 void sessionCredentialsBecomeResidentJobsWithoutPersistedSecrets() {
  Fixture f;QVERIFY(f.saveProfiles());CredentialStore credentials;SetupService setup(f.settings,credentials,{});
  QSignalSpy changed(&setup,&SetupService::changed);Error error;QJsonObject accepted;
  const QJsonObject input{{"accessKey","synthetic-access"},{"secretKey","synthetic-secret"},{"sessionToken","synthetic-token"}};
  setup.start("storeCredentials","test",f.settings.revision(),input,[&](Error e,QJsonObject value){error=e;accepted=value;});
  QVERIFY2(!error,qPrintable(error.code));QCOMPARE(accepted.keys(),QStringList{"setupId"});const auto id=accepted["setupId"].toString();QVERIFY(!id.isEmpty());
  QJsonObject record;setup.inspect(id,[&](Error e,QJsonObject value){error=e;record=value;});QVERIFY(!error);QCOMPARE(record["state"].toString(),QString("running"));
  setup.start("storeCredentials","test",f.settings.revision(),input,[&](Error e,QJsonObject){error=e;});QCOMPARE(error.code,QString("setup_busy"));
  PUTGD_TRY_VERIFY(changed.count()>=2);setup.inspect(id,[&](Error e,QJsonObject value){error=e;record=value;});QVERIFY(!error);QCOMPARE(record["state"].toString(),QString("completed"));
  QCOMPARE(record["kind"].toString(),QString("storeCredentials"));QCOMPARE(record["profileId"].toString(),QString("test"));QVERIFY(record["error"].isObject());
  const auto reference=f.settings.snapshot().profiles["test"]["credentials"].toObject();const auto cached=credentials.cached("test",reference);QVERIFY(cached);QCOMPARE(cached->sessionToken,QString("synthetic-token"));QVERIFY(!credentials.cached("other",reference));
  const auto bytes=QJsonDocument(record).toJson()+QJsonDocument(f.settings.document()).toJson();QVERIFY(!bytes.contains("synthetic-access"));QVERIFY(!bytes.contains("synthetic-secret"));QVERIFY(!bytes.contains("synthetic-token"));
  QFile saved(f.settings.path());QVERIFY(saved.open(QIODevice::ReadOnly));QVERIFY(!saved.readAll().contains("synthetic-secret"));
 }
 void credentialRevealRejectsStaleMissingAndNonS3Destinations() {
  Fixture f;QVERIFY(f.saveProfiles());CredentialStore credentials;SetupService setup(f.settings,credentials,{});f.server.setSetupService(&setup);
  Error error;QJsonObject result;
  auto reveal=[&](const QString& id,const QString& revision){
   request(f.server,"setup.revealCredentialSecret",{{"profileId",id},{"expectedRevision",revision}},[&](Error e,QJsonObject value){error=e;result=value;});
   QVERIFY(result.isEmpty());
  };
  reveal("test","stale");QCOMPARE(error.code,QString("config_conflict"));
  reveal("missing",f.settings.revision());QCOMPARE(error.code,QString("profile_not_found"));
  reveal("test",f.settings.revision());QCOMPARE(error.code,QString("setup_unsupported"));
 }
 void setupRequiresCurrentValidSavedProfileAndStrictCredentialInput() {
  Fixture f;QVERIFY(f.saveProfiles());CredentialStore credentials;int calls=0;
  SetupService setup(f.settings,credentials,[&](const QString&,const QJsonObject&,auto){++calls;});Error error;
  const auto reply=[&](Error e,QJsonObject){error=e;};
  setup.start("testDestination","test","stale",{},reply);QCOMPARE(error.code,QString("config_conflict"));
  setup.start("testDestination","missing",f.settings.revision(),{},reply);QCOMPARE(error.code,QString("profile_not_found"));
  for(const auto& input:QList<QJsonObject>{
       {{"accessKey","synthetic-access"},{"secretKey","synthetic-secret"},{"reference","arbitrary-reference"}},
       {{"accessKey",42},{"secretKey","synthetic-secret"}},
       {{"accessKey","synthetic-access"},{"secretKey","synthetic-secret"},{"sessionToken",42}},
       {{"accessKey","synthetic-access"},{"secretKey",QString(4097,'s')}}}) {
   setup.start("storeCredentials","test",f.settings.revision(),input,reply);QCOMPARE(error.code,QString("invalid_request"));
  }
  setup.start("unlockCredentials","test",f.settings.revision(),{{"reference","untrusted"}},reply);QCOMPARE(error.code,QString("invalid_request"));
  const auto accepted=f.settings.revision();QFile file(f.settings.path());QVERIFY(file.open(QIODevice::WriteOnly));file.write("{invalid");file.close();QVERIFY(f.settings.reload().error);
  setup.start("testDestination","test",accepted,{},reply);QVERIFY(error);QCOMPARE(calls,0);
 }
 void completionsAfterServiceDestructionAreSafe() {
  Fixture f;QVERIFY(f.saveProfiles());CredentialStore credentials;std::function<void(Error)> finish;
  auto setup=std::make_unique<SetupService>(f.settings,credentials,[&](const QString&,const QJsonObject&,auto cb){finish=std::move(cb);});
  Error error;setup->start("testDestination","test",f.settings.revision(),{},[&](Error e,QJsonObject){error=e;});QVERIFY(!error);QVERIFY(finish);setup.reset();
  std::thread worker([finish]{finish({});});worker.join();QCoreApplication::processEvents();
 }
 void wireValidatesSetupAndSaveFieldsAndDropsDestroyedService() {
  Fixture f;QVERIFY(f.saveProfiles());CredentialStore credentials;auto setup=std::make_unique<SetupService>(f.settings,credentials,SetupService::DestinationTester{});f.server.setSetupService(setup.get());
  const auto revision=f.settings.revision();
  const QList<QPair<QString,QJsonObject>> invalid{
   {"setup.testDestination",{{"profileId","test"},{"expectedRevision",revision},{"profile",QJsonObject{}}}},
   {"setup.unlockCredentials",{{"profileId","test"},{"expectedRevision",revision},{"reference","not-saved"}}},
   {"setup.storeCredentials",{{"profileId","test"},{"expectedRevision",revision},{"credentials",QJsonObject{{"accessKey","synthetic"},{"secretKey","synthetic"},{"reference","not-saved"}}}}},
   {"setup.inspect",{{"id",42}}},
   {"setup.revealCredentialSecret",{{"profileId","test"},{"expectedRevision",revision},{"reference","untrusted"}}},
   {"setup.revealCredentialSecret",{{"profileId",42},{"expectedRevision",revision}}},
   {"settings.save",{{"document",QJsonArray{}},{"expectedRevision",revision}}},
   {"settings.save",{{"document",f.settings.document()},{"expectedRevision",42}}}
  };
  Error error;for(const auto& [method,params]:invalid){request(f.server,method,params,[&](Error e,QJsonObject){error=e;});QCOMPARE(error.code,QString("invalid_request"));}
  setup.reset();request(f.server,"setup.inspect",{{"id","missing"}},[&](Error e,QJsonObject){error=e;});QCOMPARE(error.code,QString("setup_unavailable"));
 }
 // #3125: an upload refused because the credentials are locked has no receipt. The Error log's Unlock saved
 // credentials loads the ones of its destination, and its Retry upload then works. An uploaded file's entry still
 // unlocks what the file's receipt names.
 void errorLogUnlocksTheDestinationOfARefusedUpload() {
  struct Keychain final:CredentialStore {
   QStringList unlocked;
   void unlock(const QString& profileId,const QJsonObject& reference,std::function<void(Error)> reply) override {unlocked<<profileId+' '+reference["reference"].toString();reply({});}
  } credentials;
  Fixture f;const auto provider=std::make_shared<OpaqueProvider>();f.providers.add("opaque",provider);
  auto document=configuration(f.root.path());auto profile=document["profiles"].toArray().first().toObject();
  profile["credentials"]=QJsonObject{{"mode","keychain"},{"reference","synthetic-entry"}};document["profiles"]=QJsonArray{profile};
  QVERIFY(f.settings.save(document,f.settings.revision()));
  PUTGD_TRY_VERIFY(f.operations.ready());
  SetupService setup(f.settings,credentials,SetupService::DestinationTester{});f.server.setSetupService(&setup);
  ErrorLog errors(f.operations);f.server.setErrorLog(&errors);

  f.source.payload=textPayload();provider->failUpload=true;
  provider->uploadError={"credential_setup_required","Unlock the saved credentials in Destinations.",{{"reason","unlock_required"}}};
  f.operations.invoke("clipboard",[](Error error,QJsonObject){QVERIFY(!error);});
  QJsonObject entry;bool listing=false;
  const auto newest=[&](const QString& kind){
   if(!listing){listing=true;request(f.server,"errors.list",{},[&](Error,QJsonObject page){listing=false;entry=page["entries"].toArray().first().toObject();});}
   return entry["kind"]==kind;
  };
  PUTGD_TRY_VERIFY(newest("upload"));
  QVERIFY(!entry["historyId"].toString().isEmpty());QVERIFY(entry["nextSteps"].toArray().contains("unlock_credentials"));
  const auto upload=entry;
  const auto act=[&](const QJsonObject& on,const QString& action,Error& error,QJsonObject& answer){
   bool answered=false;request(f.server,"errors.act",{{"id",on["id"]},{"action",action}},[&](Error e,QJsonObject r){error=e;answer=r;answered=true;});
   PUTGD_TRY_VERIFY(answered);
  };
  Error error;QJsonObject answer;act(upload,"unlock_credentials",error,answer);
  QVERIFY2(!error,qPrintable(error.code));QCOMPARE(answer["method"].toString(),QString("setup.unlockCredentials"));
  QCOMPARE(credentials.unlocked,QStringList{"test synthetic-entry"});
  QJsonObject job;PUTGD_TRY_VERIFY((setup.inspect(answer["result"].toObject()["setupId"].toString(),[&](Error,QJsonObject r){job=r;}),job["state"]=="completed"));

  provider->failUpload=false;act(upload,"retry",error,answer);QVERIFY2(!error,qPrintable(error.code));
  PUTGD_TRY_VERIFY((newest("upload"),entry["resolved"].toBool()));

  ErrorLog::Entry link;link.subject="share:synthetic";link.historyId=upload["historyId"].toString();link.profileId="test";
  errors.record("share_link",{"credential_setup_required","Unlock the saved credentials in Destinations.",{}},link);
  PUTGD_TRY_VERIFY(newest("share_link"));
  act(entry,"unlock_credentials",error,answer);QCOMPARE(answer["method"].toString(),QString("history.unlockCredentials"));
  f.operations.shutdown();
 }
 // #3845: Remove from History only is offered in the Error log only when the record
 // can be forgotten, never touches the remote or local file, and resolves its entry.
 void errorLogRemoveFromHistoryRespectsRetentionAndLeavesFilesAlone() {
  Fixture f;
  const auto provider=std::make_shared<OpaqueProvider>();f.providers.add("opaque",provider);
  QVERIFY(f.saveProfiles());PUTGD_TRY_VERIFY(f.operations.ready());
  ErrorLog errors(f.operations);f.server.setErrorLog(&errors);
  QObject::connect(&f.history,&HistoryService::recordsForgotten,&errors,&ErrorLog::historyForgotten);

  const auto localPath=f.root.filePath("saved-copy.png");
  {QFile local(localPath);QVERIFY(local.open(QIODevice::WriteOnly));local.write("local-copy-bytes");}
  const auto saveUpload=[&](const QString& opId,const QString& historyId,const QString& name){
   Operation op;op.id=opId;op.action="clipboard";op.created="2026-12-24T08:00:00.000Z";
   op.restore(OperationState::Completed);op.settings=f.settings.snapshot();
   OperationItem item;item.artifact.id=historyId;item.artifact.name=name;item.uploadStatus="uploaded";
   item.local.status="saved";item.local.path=localPath;
   item.receipt.destination={"opaque","test","r1",{{"workspace","fixture-workspace"}},{{"mode","session"},{"reference",QJsonValue::Null}}};
   item.receipt.objectReference={{"schemaVersion",1},{"key",name}};item.receipt.publicationId="pub-"+historyId;item.receipt.directUrl="https://example.invalid/"+name;
   op.items={item};
   HistoryStore store(f.operations.databasePath());QVERIFY(!store.saveOperation(op));
  };
  saveUpload("op-free","item-free","free.png");
  saveUpload("op-kept","item-kept","kept.png");
  {
   HistoryStore store(f.operations.databasePath());
   QVERIFY(!store.saveDeletion({{"id","del-1"},{"state","completed"},{"items",QJsonArray{
    QJsonObject{{"historyId","item-free"},{"status","failed"},{"progress",QJsonObject{{"schemaVersion",1},{"target",QJsonObject{}}}}},
    QJsonObject{{"historyId","item-kept"},{"status","failed"},{"progress",QJsonObject{{"schemaVersion",1},{"phase","delete_intent"}}}}
   }}}));
  }
  // Remove the destination from Settings.
  auto doc=f.settings.document();doc["profiles"]=QJsonArray{};QVERIFY(f.settings.save(doc,f.settings.revision()));
  for(const auto* id:{"item-free","item-kept"}){
   ErrorLog::Entry ctx;ctx.subject=QString("deletion:")+id;ctx.historyId=id;ctx.itemId=id;ctx.deletionId="del-1";ctx.profileId="test";ctx.provider="opaque";
   errors.record("deletion",{"destination_removed","This file's destination was removed, so put.gd can't delete it there.",{{"historyId",id}}},ctx);
  }
  QJsonObject freeEntry,keptEntry;bool listing=false;
  PUTGD_TRY_VERIFY([&]{
   if(!listing){listing=true;request(f.server,"errors.list",{},[&](Error,QJsonObject page){
    listing=false;freeEntry={};keptEntry={};
    for(const auto& v:page["entries"].toArray()){
     const auto e=v.toObject();
     if(e["historyId"]=="item-free")freeEntry=e;
     if(e["historyId"]=="item-kept")keptEntry=e;
    }
   });}
   return !freeEntry.isEmpty()&&!keptEntry.isEmpty();
  }());
  QVERIFY(freeEntry["nextSteps"].toArray().contains(QJsonValue("remove_from_history")));
  QVERIFY(!keptEntry["nextSteps"].toArray().contains(QJsonValue("remove_from_history")));

  // Acting on the retained entry refuses remove_from_history.
  Error err;QJsonObject ans;bool done=false;
  request(f.server,"errors.act",{{"id",keptEntry["id"]},{"action","remove_from_history"}},[&](Error e,QJsonObject r){err=e;ans=r;done=true;});
  PUTGD_TRY_VERIFY(done);
  QCOMPARE(err.code,QString("error_action_unavailable"));

  // Acting on the forgettable entry removes only the History record, leaves remote and local files untouched, and resolves the error.
  err={};ans={};done=false;
  request(f.server,"errors.act",{{"id",freeEntry["id"]},{"action","remove_from_history"}},[&](Error e,QJsonObject r){err=e;ans=r;done=true;});
  PUTGD_TRY_VERIFY(done);
  QVERIFY2(!err,qPrintable(err.code+": "+err.message));
  QCOMPARE(provider->deletes.load(),0);
  QVERIFY(QFile::exists(localPath));
  {HistoryStore store(f.operations.databasePath());QVERIFY(store.detail("item-free").isEmpty());QVERIFY(!store.detail("item-kept").isEmpty());}
  PUTGD_TRY_VERIFY([&]{
   if(!listing){listing=true;request(f.server,"errors.inspect",{{"id",freeEntry["id"]}},[&](Error,QJsonObject e){listing=false;freeEntry=e;});}
   return freeEntry["resolved"].toBool();
  }());
  f.operations.shutdown();
 }
};
QTEST_GUILESS_MAIN(UiEndpointsTest)
#include "test_ui_endpoints.moc"
