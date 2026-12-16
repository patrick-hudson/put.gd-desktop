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
};
QTEST_GUILESS_MAIN(UiEndpointsTest)
#include "test_ui_endpoints.moc"
