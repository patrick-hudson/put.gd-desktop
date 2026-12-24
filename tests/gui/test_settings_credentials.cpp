#include "SettingsGuiFixture.h"
#include "storage/s3/S3Provider.h"
#include "storage/sftp/SftpCommon.h"
#include "storage/gcs/GcsCommon.h"
#include "storage/http/HttpImport.h"
#include "storage/catbox/CatboxCommon.h"
#include "storage/dav/DavCommon.h"
#include "ui/ViewState.h"
#include "ui/EncryptedLinksPanel.h"
#include "app/DestinationStatus.h"
#include "app/SetupService.h"
#include "core/DestinationCheck.h"
#include <QFormLayout>
#include <QHBoxLayout>
#include <QPushButton>
// Secrets typed, stored or revealed in Settings never reach the configuration,
// saved view state, a credential hint reply or another destination.
class SettingsGui:public QObject {
 Q_OBJECT
private slots:
 void destinationsUseFriendlyEnumsAndKeepCredentialsOutOfConfigAndCheckpoint(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider s3(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto settings){return s3.validateSettings(settings);});QVERIFY(service.save(Settings::developmentTemplate(),{}));UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  window.findChild<QLineEdit*>("credentialSecretKey")->setText("synthetic-never-export-me");window.findChild<QLineEdit*>("credentialAccessKey")->setText("synthetic-access");
  const auto encoded=QJsonDocument(window.settings()->saveViewState()).toJson();QVERIFY(!encoded.contains("synthetic-never-export-me"));QVERIFY(!encoded.contains("synthetic-access"));QVERIFY(!QJsonDocument(window.saveViewState()).toJson().contains("synthetic-never-export-me"));
  PUTGD_VERIFY_STEADY(!QJsonDocument(service.document()).toJson().contains("synthetic-never-export-me"),50);
 }
 void storedCredentialHintsNeverExportFullKeysOrOverwriteInputs(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider s3(secrets);auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();profile["credentials"]=QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}};profiles[0]=profile;doc["profiles"]=profiles;SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return s3.validateSettings(value);});QVERIFY(service.save(doc,{}));secrets.setSession("development-s3",{"AKIA-synthetic-full-access","synthetic-full-secret","synthetic-token"});UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.settings();auto* hint=window.findChild<QLabel*>("storedCredentialHint");PUTGD_TRY_VERIFY(hint->text().contains("AKIA"));
  QVERIFY(!hint->text().contains("synthetic-full-access"));QVERIFY(window.findChild<QLineEdit*>("credentialAccessKey")->text().isEmpty());QVERIFY(window.findChild<QLineEdit*>("credentialSecretKey")->text().isEmpty());
  const auto state=QJsonDocument(window.settings()->saveViewState()).toJson();QVERIFY(!state.contains("AKIA"));QVERIFY(!state.contains("synthetic-full-secret"));
  bool done=false;QJsonObject reply;fixture.session.request("setup.credentialHint",{{"profileId","development-s3"},{"expectedRevision",service.revision()}},this,[&](Error error,QJsonObject value){QVERIFY(!error);reply=value;done=true;});PUTGD_TRY_VERIFY(done);const auto encoded=QJsonDocument(reply).toJson();QVERIFY(!encoded.contains("synthetic-full-access"));QVERIFY(!encoded.contains("synthetic-full-secret"));QVERIFY(!encoded.contains("synthetic-token"));
 }
 // A revealed secret stays out of saved state and is never left showing for another destination.
 void savedSecretCanBeShownHiddenAndNeverRetainedAsAnInput(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();
  profile["credentials"]=QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}};profiles[0]=profile;
  auto second=profile;second["id"]="second";profiles.append(second);doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  secrets.setSession("development-s3",{"synthetic-access","synthetic-saved-secret",{}});
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* secret=window.findChild<QLineEdit*>("credentialSecretKey");QPushButton* show=nullptr;
  for(auto* button:window.findChildren<QPushButton*>())if(button->accessibleName()=="Show secret access key")show=button;
  QVERIFY(show);QVERIFY(secret->text().isEmpty());show->click();
  PUTGD_TRY_COMPARE(secret->text(),QString("synthetic-saved-secret"));
  QVERIFY(!window.settings()->hasCredentialInputs());
  QVERIFY(!QJsonDocument(window.saveViewState()).toJson().contains("synthetic-saved-secret"));
  QVERIFY(!QJsonDocument(window.settings()->saveViewState()).toJson().contains("synthetic-saved-secret"));
  QVERIFY(!QJsonDocument(service.document()).toJson().contains("synthetic-saved-secret"));
  auto* list=window.findChild<QListWidget*>("destinationList");list->setCurrentRow(1);QVERIFY(secret->text().isEmpty());list->setCurrentRow(0);QVERIFY(secret->text().isEmpty());
 }
 void uiStateStrictlyRejectsUnexpectedAndSecretFields(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"));CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);auto state=QJsonObject{{"schemaVersion",1},{"settings",window.settings()->saveViewState()},{"main",window.saveViewState()}};QVERIFY(!validateUiState(state));
  // A Test still running when Settings closes carries the fingerprint it started with (#1692).
  {auto settings=state["settings"].toObject();settings["setupJobs"]=QJsonArray{QJsonObject{{"setupId","job"},{"kind","testDestination"},{"profileId","p"},{"revision","1"},{"fingerprint",QString(64,'a')}}};auto withJob=state;withJob["settings"]=settings;QVERIFY(!validateUiState(withJob));
   settings["setupJobs"]=QJsonArray{QJsonObject{{"setupId","job"},{"kind","testDestination"},{"profileId","p"},{"fingerprint","https://example.invalid/bucket"}}};withJob["settings"]=settings;QVERIFY(validateUiState(withJob));
   settings["setupJobs"]=QJsonArray{QJsonObject{{"setupId","job"},{"kind","testDestination"},{"profileId","p"},{"fingerprint",QString(64,'a')+"\n"}}};withJob["settings"]=settings;QVERIFY(validateUiState(withJob));}
  // #2079: a destination's Encrypted links choice is part of its profile in the checkpoint; any other shape isn't.
  {auto settings=state["settings"].toObject();auto draft=settings["draft"].toObject();
   const auto profileWith=[](const QJsonValue& encrypt){return QJsonObject{{"id","p"},{"label","P"},{"provider","s3"},{"settings",QJsonObject{}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}},{"encrypt",encrypt}};};
   auto withEncrypt=state;draft["profiles"]=QJsonArray{profileWith(QJsonObject{{"mode","passphrase"},{"passphraseCredentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}})};settings["draft"]=draft;withEncrypt["settings"]=settings;
   QVERIFY2(!validateUiState(withEncrypt),qPrintable(validateUiState(withEncrypt).message));
   draft["profiles"]=QJsonArray{profileWith(QJsonObject{{"mode","on"},{"passphrase","not here"}})};settings["draft"]=draft;withEncrypt["settings"]=settings;QVERIFY(validateUiState(withEncrypt));
   draft["profiles"]=QJsonArray{profileWith(QJsonObject{{"mode","always"}})};settings["draft"]=draft;withEncrypt["settings"]=settings;QVERIFY(validateUiState(withEncrypt));}
  auto main=state["main"].toObject();main["secretKey"]="synthetic-secret";state["main"]=main;auto error=validateUiState(state);QVERIFY(error);QVERIFY(!QJsonDocument(error.toJson()).toJson().contains("synthetic-secret"));
 }
 // #2079: a profile whose Encrypted links mode isn't edited comes back exactly as saved, fields
 // the settings allow (a kept passphrase reference) included, so it never reads as an edit; a
 // typed passphrase goes when Settings clears its typed secrets.
 void encryptedLinksKeepAnUneditedProfile(){
  QWidget host;auto* form=new QFormLayout(&host);EncryptedLinksPanel panel(&host);
  panel.build(form,[](QFormLayout* rows,const QString& label,QWidget* control,const QString&){auto* row=new QWidget;auto* line=new QHBoxLayout(row);line->addWidget(control);rows->addRow(label,row);return row;});
  const QJsonObject reference{{"mode","session"},{"reference",QJsonValue::Null}};
  for(const auto* mode:{"off","on","passphrase"}){
   const QJsonObject profile{{"id","p"},{"provider","s3"},{"credentials",reference},{"encrypt",QJsonObject{{"mode",mode},{"passphraseCredentials",reference}}}};
   panel.load(profile,{{"encrypt",QJsonObject{{"state","passed"}}}},false,false);QCOMPARE(panel.apply(profile),profile);
  }
  auto* typed=host.findChild<QLineEdit*>("encryptedLinksPassphrase");QVERIFY(typed);typed->setText("typed but never saved");panel.clearPassphrase();QVERIFY(typed->text().isEmpty());
  // Closing Settings clears a passphrase typed and never saved, with the other typed secrets.
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* field=window.findChild<QLineEdit*>("encryptedLinksPassphrase");QVERIFY(field);field->setText("typed but never saved");
  window.settings()->close();QVERIFY(field->text().isEmpty());
 }
 // #2118: ui.encryptedLinks test answers once the resident accepted the test, and for the
 // destination it was asked about, even when another is shown by then.
 void encryptedLinksTestAnswersForTheDestinationAsked(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto profiles=doc["profiles"].toArray();auto first=profiles[0].toObject();first["credentials"]=QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}};profiles[0]=first;doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  const auto asked=first["id"].toString();secrets.setSession(asked,{"synthetic-access","synthetic-secret",{}});
  UiSessionFixture fixture(service,secrets);DestinationStatus checks(dir.filePath("destination-status.json"),service);fixture.server.setDestinationStatus(&checks);
  std::function<void(Error)> running;SetupService setup(service,secrets,[&](const QString&,const QJsonObject&,std::function<void(Error)> reply){running=std::move(reply);});setup.setDestinationStatus(&checks);fixture.server.setSetupService(&setup);
  MainWindow window(fixture.session);window.navigate("destinations");window.show();auto* settings=window.settings();
  QVERIFY(waitFor([&]{auto state=std::make_shared<QJsonObject>();settings->encryptedLinksCommand({{"action","inspect"},{"profileId",asked}},[state](Error,QJsonObject s){*state=s;});return waitFor([&]{return !state->isEmpty();})&&(*state)["testEnabled"].toBool();}));
  fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="setup.testDestination";};
  struct Answer{bool done=false;Error error;QJsonObject state;};auto answer=std::make_shared<Answer>();
  settings->encryptedLinksCommand({{"action","test"},{"profileId",asked}},[answer](Error e,QJsonObject s){answer->done=true;answer->error=e;answer->state=s;});
  QVERIFY(waitFor([&]{return fixture.client.held.size()==1;}));QVERIFY(!answer->done);
  // Another destination is shown before the resident takes the test.
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);
  fixture.client.hold={};QVERIFY(fixture.client.release());
  QVERIFY(waitFor([&]{return answer->done;},10000));QVERIFY2(!answer->error,qPrintable(answer->error.message));
  QCOMPARE(answer->state["profileId"].toString(),asked);QVERIFY(answer->state["testing"].toBool());
  // The test passes; back on the destination asked about, lastTest describes its own connection.
  QVERIFY(waitFor([&]{return bool(running);}));running({});
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(0);
  QVERIFY(waitFor([&]{auto state=std::make_shared<QJsonObject>();settings->encryptedLinksCommand({{"action","inspect"},{"profileId",asked}},[state](Error,QJsonObject s){*state=s;});
   return waitFor([&]{return !state->isEmpty();})&&(*state)["lastTest"].toObject()["state"]=="passed";},10000));
 }
 // #2103: ui.encryptedLinks answers a mode change only once the file has it, so an agent's next
 // call (setup.storeEncryptPassphrase reads the saved mode) never races the save. Two Capture
 // changes made from outside, as a second client makes them, come first; a conflict answers
 // settings_not_saved, never ok.
 void encryptedLinksModeAnswersOnlyOnceSaved(){
  QFETCH(bool,settle);QFETCH(bool,conflict);
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);DestinationStatus checks(dir.filePath("destination-status.json"),service);fixture.server.setDestinationStatus(&checks);
  const auto saved=[&]{return service.document()["profiles"].toArray().first().toObject();};
  checks.encryptChecked(saved()["id"].toString(),destinationcheck::fingerprint(saved()),true,{});fixture.session.invalidate();
  MainWindow window(fixture.session);window.navigate("destinations");window.show();auto* settings=window.settings();
  // The reply may come up to 8 s later; the shared state outlives a wait that times out.
  const auto drive=[&](const QJsonObject& command,Error* error,QJsonObject* state){struct Answer{bool done=false;Error error;QJsonObject state;};auto answer=std::make_shared<Answer>();settings->encryptedLinksCommand(command,[answer](Error e,QJsonObject s){answer->error=e;answer->state=s;answer->done=true;});if(!waitFor([&]{return answer->done;},10000))return false;*error=answer->error;*state=answer->state;return true;};
  const auto fileMode=[&]{return saved()["encrypt"].toObject()["mode"].toString("off");};
  const auto patch=[&](const QString& publication){bool done=false;Error error;fixture.server.dispatch({{"schemaVersion",1},{"requestId","outside-"+publication},{"session",fixture.server.socketPath()},{"method","settings.patch"},{"params",QJsonObject{{"patch",QJsonObject{{"captureDefaults",QJsonObject{{"publicationMode",publication}}}}},{"expectedRevision",service.revision()}}}},[&](Error e,QJsonObject){error=e;done=true;});return waitFor([&]{return done;})&&!error;};
  Error error;QJsonObject state;
  QVERIFY(waitFor([&]{return drive({{"action","inspect"}},&error,&state)&&state["available"].toBool();}));
  QVERIFY(drive({{"action","mode"},{"mode","on"}},&error,&state));QVERIFY2(!error,qPrintable(error.message));QCOMPARE(fileMode(),QStringLiteral("on"));QVERIFY(state["saved"].toBool());
  QVERIFY(patch("private"));QVERIFY(patch("default"));
  if(settle)QVERIFY(waitFor([&]{return settings->saveViewState()["baseRevision"].toString()==service.revision();}));
  // The resident refuses the next save as a conflict, as it does when the file changed under it.
  if(conflict)fixture.client.failOnce.insert("settings.save",{"config_conflict","Settings changed elsewhere.",{}});
  QVERIFY(drive({{"action","mode"},{"mode","passphrase"}},&error,&state));
  if(conflict){QCOMPARE(error.code,QStringLiteral("settings_not_saved"));QCOMPARE(fileMode(),QStringLiteral("on"));}
  else{QVERIFY2(!error,qPrintable(error.message));QCOMPARE(fileMode(),QStringLiteral("passphrase"));QVERIFY(state["saved"].toBool());}
  QCOMPARE(service.document()["captureDefaults"].toObject()["publicationMode"].toString(),QStringLiteral("default"));
 }
 // #2103: a window that hasn't yet read a change made elsewhere never answers from its stale copy:
 // with Off saved by another client, choosing the passphrase mode the window still shows isn't ok
 // until the resident confirms it.
 void encryptedLinksModeIsConfirmedByTheResident(){
  QFETCH(bool,late);
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);DestinationStatus checks(dir.filePath("destination-status.json"),service);fixture.server.setDestinationStatus(&checks);
  const auto saved=[&]{return service.document()["profiles"].toArray().first().toObject();};
  checks.encryptChecked(saved()["id"].toString(),destinationcheck::fingerprint(saved()),true,{});fixture.session.invalidate();
  MainWindow window(fixture.session);window.navigate("destinations");window.show();auto* settings=window.settings();
  struct Answer{bool done=false;Error error;};
  const auto drive=[&](const QString& mode){auto answer=std::make_shared<Answer>();settings->encryptedLinksCommand({{"action","mode"},{"mode",mode}},[answer](Error e,QJsonObject){answer->error=e;answer->done=true;});return answer;};
  const auto fileMode=[&]{return saved()["encrypt"].toObject()["mode"].toString("off");};
  QVERIFY(waitFor([&]{auto inspect=std::make_shared<QJsonObject>();settings->encryptedLinksCommand({{"action","inspect"}},[inspect](Error,QJsonObject s){*inspect=s;});return waitFor([&]{return !inspect->isEmpty();})&&(*inspect)["available"].toBool();}));
  {auto answer=drive("passphrase");QVERIFY(waitFor([&]{return answer->done;},10000));QVERIFY2(!answer->error,qPrintable(answer->error.message));QCOMPARE(fileMode(),QStringLiteral("passphrase"));}
  // Another client turns it off; the window doesn't read that until the held snapshots go, or
  // (late) a snapshot the resident read before the change answers after it. The resident tells a
  // window about a change with refreshSnapshot (UiApplicationController), which joins one in flight.
  QObject::disconnect(&service,&SettingsService::statusChanged,&fixture.session,&UiSession::invalidate);
  QObject::connect(&service,&SettingsService::statusChanged,&fixture.session,[&]{fixture.session.refreshSnapshot();});
  if(late){bool read=false;fixture.client.replyDelayMs.insert("ui.snapshot",300);fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method=="ui.snapshot")read=true;};fixture.session.refreshSnapshot();const bool dispatched=waitFor([&]{return read;});fixture.client.beforeDispatch={};QVERIFY(dispatched);}
  else fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="ui.snapshot";};
  auto off=service.document();auto profiles=off["profiles"].toArray();auto profile=profiles.first().toObject();profile["encrypt"]=QJsonObject{{"mode","off"}};profiles[0]=profile;off["profiles"]=profiles;
  bool done=false;fixture.server.dispatch({{"schemaVersion",1},{"requestId","outside-off"},{"session",fixture.server.socketPath()},{"method","settings.save"},{"params",QJsonObject{{"document",off},{"expectedRevision",service.revision()}}}},[&](Error e,QJsonObject){QVERIFY(!e);done=true;});QVERIFY(waitFor([&]{return done;}));QCOMPARE(fileMode(),QStringLiteral("off"));
  auto answer=drive("passphrase");
  PUTGD_VERIFY_STEADY(!answer->done||answer->error,100);
  fixture.client.hold={};while(fixture.client.release()){}
  QVERIFY(waitFor([&]{return answer->done;},10000));
  if(!answer->error)QCOMPARE(fileMode(),QStringLiteral("passphrase"));else QCOMPARE(answer->error.code,QStringLiteral("settings_not_saved"));
 }
 void encryptedLinksModeIsConfirmedByTheResident_data(){QTest::addColumn<bool>("late");QTest::newRow("snapshot held")<<false;QTest::newRow("snapshot read before the change, answered after")<<true;}
 void encryptedLinksModeAnswersOnlyOnceSaved_data(){
  QTest::addColumn<bool>("settle");QTest::addColumn<bool>("conflict");
  QTest::newRow("right after the outside changes")<<false<<false;QTest::newRow("once the window has them")<<true<<false;QTest::newRow("refused as a conflict")<<true<<true;
 }
 // #3769: a brand-new keychain destination has never saved credentials, so it never shows
 // "Unlock saved credentials" or "Locked in the system keychain". Once credentials have been
 // written to the keychain and aren't loaded yet, Unlock appears as before.
 void newKeychainDestinationNeverShowsUnlockSavedCredentials(){
  QTemporaryDir dir;CredentialStore secrets;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::defaults();
  QVERIFY(service.save(doc,{}));
  DestinationStatus checks(dir.filePath("destination-status.json"),service);
  checks.load();
  secrets.setKeychainKnown([&checks](const QString& ref){return checks.keychainSaved(ref);});
  // Add a brand-new keychain S3 destination AFTER startup (as Add destination does).
  auto profile=Settings::developmentTemplate()["profiles"].toArray().first().toObject();
  profile["id"]="brand-new-s3";
  profile["credentials"]=QJsonObject{{"mode","keychain"},{"reference","putgd/brand-new-s3"}};
  doc["profiles"]=QJsonArray{profile};
  QVERIFY(service.save(doc,service.revision()));

  UiSessionFixture fixture(service,secrets);
  fixture.server.setDestinationStatus(&checks);
  fixture.setup.setDestinationStatus(&checks);
  S3Provider s3(secrets);
  fixture.setup.setProviderSetup([&](const QString& kind,const Destination& dest,const QJsonObject&,JsonReply reply,auto){
   if(kind!="testDestination"){reply({"setup_unsupported","",{}},{});return;}
   if(auto err=s3.readiness(dest)){reply(err,{});return;}
   reply({},{{"publicReachable",true},{"cleanupStatus","removed"}});
  });

  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* unlock=window.findChild<QPushButton*>("unlockCredentials");
  auto* hint=window.findChild<QLabel*>("storedCredentialHint");
  QVERIFY(unlock&&hint);
  PUTGD_TRY_VERIFY(hint->text()==QStringLiteral("None stored"));
  QVERIFY(!unlock->isVisibleTo(&window));

  // Testing with empty fields on a brand-new destination never mentions Unlock saved credentials.
  window.findChild<QPushButton*>("testDestination")->click();
  auto* status=window.findChild<QLabel*>("destinationStatus");
  QVERIFY(status);
  PUTGD_TRY_VERIFY(!status->text().isEmpty()&&status->text().contains("No credentials are entered"));
  QVERIFY(!status->text().contains("Unlock saved credentials"));

  // Once put.gd has recorded a saved keychain entry (and it isn't cached), Unlock IS offered.
  checks.keychainWritten("putgd/brand-new-s3");
  bool hinted=false;QJsonObject hintReply;
  fixture.session.request("setup.credentialHint",{{"profileId","brand-new-s3"},{"expectedRevision",service.revision()}},this,[&](Error e,QJsonObject v){QVERIFY(!e);hintReply=v;hinted=true;});
  PUTGD_TRY_VERIFY(hinted);
  QCOMPARE(hintReply["locked"].toBool(),true);
  emit fixture.session.credentialsChanged();
  PUTGD_TRY_VERIFY(hint->text().contains("Locked in the system keychain"));
  QVERIFY(unlock->isVisibleTo(&window));
 }
 // #3769: typing credentials into the form and clicking Test upload / Test upload and link
 // tests those credentials in memory without saving them, falls back to saved values for empty
 // fields, and gives the real error for partial credentials.
 void testDestinationUsesTypedCredentialsInMemoryAndFallsBackToSaved(){
  QTemporaryDir dir;CredentialStore secrets;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto s3Profile=Settings::developmentTemplate()["profiles"].toArray().first().toObject();
  s3Profile["id"]="s3-new";
  s3Profile["credentials"]=QJsonObject{{"mode","keychain"},{"reference","putgd/s3-new"}};
  QJsonObject sftpProfile{
   {"id","sftp-new"},{"label","My SFTP"},{"provider","sftp"},
   {"settings",QJsonObject{{"server","127.0.0.1:2222"},{"user","demo"},{"folder","/uploads"},{"publicUrlBase",QJsonValue::Null},{"hostKeyFingerprint",QJsonValue::Null}}},
   {"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}
  };
  QJsonObject webdavProfile{
   {"id","dav-new"},{"label","My WebDAV"},{"provider","webdav"},
   {"settings",QJsonObject{{"address","http://127.0.0.1:8080/dav/"},{"linkBase",QJsonValue::Null},{"allowInsecureHttp",true}}},
   {"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/webdav/dav-new"}}}
  };
  auto catboxSettings=catbox::defaults(catbox::catboxId);
  catboxSettings["useUserhash"]=true;
  QJsonObject catboxProfile{
   {"id","catbox-new"},{"label","My Catbox"},{"provider","catbox"},
   {"settings",catboxSettings},
   {"credentials",QJsonObject{{"mode","keychain"},{"reference","putgd/catbox/catbox-new"}}}
  };
  auto doc=Settings::defaults();
  doc["profiles"]=QJsonArray{s3Profile,sftpProfile,webdavProfile,catboxProfile};
  QVERIFY(service.save(doc,{}));
  DestinationStatus checks(dir.filePath("destination-status.json"),service);
  checks.load();
  secrets.setKeychainKnown([&checks](const QString& ref){return checks.keychainSaved(ref);});
  // Reset keychain entries so all four act like freshly added destinations.
  checks.keychainErased("putgd/s3-new");
  checks.keychainErased("putgd/webdav/dav-new");
  checks.keychainErased("putgd/catbox/catbox-new");

  UiSessionFixture fixture(service,secrets);
  fixture.server.setDestinationStatus(&checks);
  fixture.setup.setDestinationStatus(&checks);
  fixture.setup.setNamedCredentials([](const QJsonObject& profile,const QMap<QString,QString>& values,QStringList* names){
   if(profile["provider"]=="sftp")return sftp::namedCredentials(profile,values,names);
   if(profile["provider"]=="gcs")return gcs::namedCredentials(profile,values,names);
   if(catbox::isCatboxFamily(profile["provider"].toString()))return catbox::namedCredentials(profile,values,names);
   return http::namedCredentials(profile,values,names);
  });

  QString lastProfile;QJsonObject lastInput;int testCalls=0;
  fixture.setup.setProviderSetup([&](const QString& kind,const Destination& dest,const QJsonObject& input,JsonReply reply,auto){
   if(kind!="testDestination"){reply({},{});return;}
   ++testCalls;lastProfile=dest.profileId;lastInput=input;
   if(dest.providerId=="sftp")reply({},{{"summary","Connected to 127.0.0.1:2222 as demo. Upload and cleanup succeeded."}});
   else if(dest.providerId=="catbox")reply({},{{"service","Catbox"},{"uploaded",false},{"reachable",true},{"userhash","format_ok"}});
   else reply({},{{"publicReachable",true},{"cleanupStatus","removed"}});
  });

  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* list=window.findChild<QListWidget*>("destinationList");
  auto* access=window.findChild<QLineEdit*>("credentialAccessKey");
  auto* secret=window.findChild<QLineEdit*>("credentialSecretKey");
  auto* testBtn=window.findChild<QPushButton*>("testDestination");
  auto* status=window.findChild<QLabel*>("destinationStatus");
  QVERIFY(list&&access&&secret&&testBtn&&status);

  // 1. S3: type access + secret without clicking Save to keychain -> test uses them in memory, never saves.
  access->setText("TYPED-S3-ACCESS");
  secret->setText("TYPED-S3-SECRET-CANARY");
  testBtn->click();
  PUTGD_TRY_COMPARE(testCalls,1);
  QCOMPARE(lastProfile,QStringLiteral("s3-new"));
  QCOMPARE(lastInput["accessKey"].toString(),QStringLiteral("TYPED-S3-ACCESS"));
  QCOMPARE(lastInput["secretKey"].toString(),QStringLiteral("TYPED-S3-SECRET-CANARY"));
  PUTGD_TRY_VERIFY(window.settings()->saveViewState()["setupJobs"].toArray().isEmpty());
  // Typed credentials stay in fields and were NEVER saved to CredentialStore, config, or DestinationStatus.
  QCOMPARE(access->text(),QStringLiteral("TYPED-S3-ACCESS"));
  QCOMPARE(secret->text(),QStringLiteral("TYPED-S3-SECRET-CANARY"));
  QVERIFY(!secrets.cached("s3-new",s3Profile["credentials"].toObject()).has_value());
  QVERIFY(!checks.keychainSaved("putgd/s3-new"));
  QCOMPARE(checks.publicJson()["s3-new"].toObject()["state"].toString(),QStringLiteral("untested"));
  QVERIFY(!QJsonDocument(service.document()).toJson().contains("TYPED-S3-SECRET-CANARY"));
  QVERIFY(!QJsonDocument(window.settings()->saveViewState()).toJson().contains("TYPED-S3-SECRET-CANARY"));

  // 2. S3 partial typed with NO saved credentials: real error naming the missing secret access key.
  secret->clear();
  testBtn->click();
  PUTGD_TRY_VERIFY(status->text().contains("Enter the secret access key"));
  QVERIFY(!status->text().contains("Unlock saved credentials"));
  QCOMPARE(testCalls,1);

  // 3. S3 partial typed WITH saved credentials: empty Access key ID falls back to saved one.
  access->clear();
  secrets.setSession("s3-new",{"SAVED-S3-ACCESS","SAVED-S3-SECRET","SAVED-S3-TOKEN"});
  // Use session mode so cached() finds the session entry.
  {
   auto d=service.document();auto p=d["profiles"].toArray();auto o=p[0].toObject();
   o["credentials"]=QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}};
   p[0]=o;d["profiles"]=p;QVERIFY(service.save(d,service.revision()));
  }
  PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave());
  secret->setText("NEW-TYPED-SECRET");
  testBtn->click();
  PUTGD_TRY_COMPARE(testCalls,2);
  QCOMPARE(lastInput["accessKey"].toString(),QStringLiteral("SAVED-S3-ACCESS"));
  QCOMPARE(lastInput["secretKey"].toString(),QStringLiteral("NEW-TYPED-SECRET"));
  QCOMPARE(lastInput["sessionToken"].toString(),QStringLiteral("SAVED-S3-TOKEN"));
  PUTGD_TRY_VERIFY(window.settings()->saveViewState()["setupJobs"].toArray().isEmpty());
  // Saved credential remains untouched!
  QCOMPARE(secrets.cached("s3-new",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}})->secretKey,QStringLiteral("SAVED-S3-SECRET"));

  // 4. SFTP: type password without saving, while a passphrase IS saved -> merges typed password + saved passphrase!
  Credentials savedSftp;savedSftp.values.insert("passphrase","SAVED-SSH-PASSPHRASE");
  secrets.setSession("sftp-new",savedSftp);
  list->setCurrentRow(1);
  auto* sftpPass=window.findChild<QLineEdit*>("sftpPassword");
  QVERIFY(sftpPass);
  sftpPass->setText("TYPED-SFTP-PASS-CANARY");
  testBtn->click();
  PUTGD_TRY_COMPARE(testCalls,3);
  QCOMPARE(lastProfile,QStringLiteral("sftp-new"));
  QCOMPARE(lastInput["values"].toObject()["password"].toString(),QStringLiteral("TYPED-SFTP-PASS-CANARY"));
  QCOMPARE(lastInput["values"].toObject()["passphrase"].toString(),QStringLiteral("SAVED-SSH-PASSPHRASE"));
  PUTGD_TRY_VERIFY(window.settings()->saveViewState()["setupJobs"].toArray().isEmpty());
  // Saved SFTP store still has no password!
  QVERIFY(secrets.cached("sftp-new",sftpProfile["credentials"].toObject())->values.value("password").isEmpty());
  QVERIFY(!QJsonDocument(window.settings()->saveViewState()).toJson().contains("TYPED-SFTP-PASS-CANARY"));

  // 5. WebDAV: typed user + password tested in memory without saving.
  list->setCurrentRow(2);
  access->setText("davuser");
  secret->setText("TYPED-DAV-PASS");
  testBtn->click();
  PUTGD_TRY_COMPARE(testCalls,4);
  QCOMPARE(lastProfile,QStringLiteral("dav-new"));
  QCOMPARE(lastInput["accessKey"].toString(),QStringLiteral("davuser"));
  QCOMPARE(lastInput["secretKey"].toString(),QStringLiteral("TYPED-DAV-PASS"));
  PUTGD_TRY_VERIFY(window.settings()->saveViewState()["setupJobs"].toArray().isEmpty());
  QVERIFY(!secrets.cached("dav-new",webdavProfile["credentials"].toObject()).has_value());

  // 6. Catbox with userhash: typed userhash tested in memory without saving.
  list->setCurrentRow(3);
  auto* catboxHash=window.findChild<QLineEdit*>("catboxUserhash");
  QVERIFY(catboxHash);
  catboxHash->setText("abcdef1234567890");
  testBtn->click();
  PUTGD_TRY_COMPARE(testCalls,5);
  QCOMPARE(lastProfile,QStringLiteral("catbox-new"));
  QCOMPARE(lastInput["values"].toObject()["userhash"].toString(),QStringLiteral("abcdef1234567890"));
  PUTGD_TRY_VERIFY(window.settings()->saveViewState()["setupJobs"].toArray().isEmpty());
  QVERIFY(!secrets.cached("catbox-new",catboxProfile["credentials"].toObject()).has_value());
 }
 // #3916: the Destinations list reports every destination's credential state on open without
 // selecting rows or touching the OS keyring, never claims "Ready to test" when credentials are
 // missing or locked, and never flickers a destination whose credentials are already loaded.
 void destinationListReportsCredentialsForAllRowsWithoutUnlocking(){
  struct CountingStore final:CredentialStore {
   int unlockCalls=0;
   void unlock(const QString&,const QJsonObject&,std::function<void(Error)> reply)override{++unlockCalls;reply({});}
   void loadKeychain(const QString& id,const QJsonObject& ref,Credentials value){rememberRead(id,ref,std::move(value));}
  };
  QTemporaryDir dir;CountingStore secrets;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::developmentTemplate();
  auto base=doc["profiles"].toArray().first().toObject();
  auto makeS3=[&](const QString& id,const QString& label,const QString& mode,const QJsonValue& ref){
   auto p=base;p["id"]=id;p["label"]=label;p["credentials"]=QJsonObject{{"mode",mode},{"reference",ref}};return p;
  };
  const QJsonObject storedRef{{"mode","keychain"},{"reference","putgd/stored-s3"}};
  doc["profiles"]=QJsonArray{
   makeS3("stored-s3","Stored S3","keychain","putgd/stored-s3"),
   makeS3("no-creds-s3","No Creds S3","keychain","putgd/no-creds-s3"),
   makeS3("session-s3","Session S3","session",QJsonValue::Null)
  };
  doc["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","stored-s3"},{"publicationMode","default"}};
  auto actions=doc["actions"].toObject();
  for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["destination"]="default";action["profileId"]=QJsonValue::Null;actions[name]=action;}
  doc["actions"]=actions;
  const auto saved=service.save(doc,{});QVERIFY2(saved,qPrintable(saved.error.code+": "+saved.error.message));
  DestinationStatus checks(dir.filePath("destination-status.json"),service);
  checks.load();
  checks.keychainWritten("putgd/stored-s3");
  checks.keychainErased("putgd/no-creds-s3");
  secrets.setKeychainKnown([&checks](const QString& ref){return checks.keychainSaved(ref);});

  // 1. Keyring locked (stored-s3 saved in keychain, not cached): no row says "Ready to test".
  {
   UiSessionFixture fixture(service,secrets);
   fixture.server.setDestinationStatus(&checks);
   fixture.setup.setDestinationStatus(&checks);
   MainWindow window(fixture.session);window.navigate("destinations");window.show();
   auto* list=window.findChild<QListWidget*>("destinationList");
   QVERIFY(list&&list->count()==3);
   QCOMPARE(list->item(0)->text(),QStringLiteral("Stored S3\nDefault · Locked in the system keychain"));
   QCOMPARE(list->item(1)->text(),QStringLiteral("No Creds S3\nNeeds credentials"));
   QCOMPARE(list->item(2)->text(),QStringLiteral("Session S3\nNeeds credentials"));
   QCOMPARE(secrets.unlockCalls,0);
   // After stored-s3 is unlocked and the snapshot refreshes, row 0 updates without touching rows 1-2.
   secrets.loadKeychain("stored-s3",storedRef,{"DEMOKEY1111","demo-secret",{}});
   fixture.session.refreshSnapshot();
   PUTGD_TRY_COMPARE(list->item(0)->text(),QStringLiteral("Stored S3\nDefault · Ready to test"));
   QCOMPARE(list->item(1)->text(),QStringLiteral("No Creds S3\nNeeds credentials"));
   QCOMPARE(list->item(2)->text(),QStringLiteral("Session S3\nNeeds credentials"));
   QCOMPARE(secrets.unlockCalls,0);
  }
  // 2. Keyring unlocked (stored-s3 already cached before Destinations opens): zero flicker on row 0,
  // and rows 1-2 immediately show "Needs credentials" before any click or credentialHint reply.
  {
   UiSessionFixture fixture(service,secrets);
   fixture.server.setDestinationStatus(&checks);
   fixture.setup.setDestinationStatus(&checks);
   MainWindow window(fixture.session);window.navigate("destinations");window.show();
   auto* list=window.findChild<QListWidget*>("destinationList");
   QVERIFY(list&&list->count()==3);
   QCOMPARE(list->item(0)->text(),QStringLiteral("Stored S3\nDefault · Ready to test"));
   QCOMPARE(list->item(1)->text(),QStringLiteral("No Creds S3\nNeeds credentials"));
   QCOMPARE(list->item(2)->text(),QStringLiteral("Session S3\nNeeds credentials"));
   PUTGD_COMPARE_STEADY(list->item(0)->text(),QStringLiteral("Stored S3\nDefault · Ready to test"),100);
   QCOMPARE(secrets.unlockCalls,0);
  }
 }
};
QTEST_MAIN(SettingsGui)
#include "test_settings_credentials.moc"
