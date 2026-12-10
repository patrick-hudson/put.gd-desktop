#include "SettingsGuiFixture.h"
#include "fixtures/WheelProbe.h"
#include "app/DestinationStatus.h"
#include "core/DestinationCheck.h"
#include <QRegularExpression>
#include "storage/s3/R2Provider.h"
#include "storage/s3/R2Settings.h"
#include "storage/sftp/SftpProvider.h"
#include "storage/gcs/GcsProvider.h"
#include "storage/gdrive/GDriveProvider.h"
#include "storage/dropbox/DropboxProvider.h"
#include "storage/uguu/UguuProvider.h"
#include "storage/catbox/CatboxProvider.h"
#include "storage/imgur/ImgurProvider.h"
#include "ui/SftpPanel.h"
#include "ui/GcsPanel.h"
#include "ui/GDrivePanel.h"
#include "ui/DropboxPanel.h"
#include "ui/UguuPanel.h"
#include "ui/CatboxPanel.h"
#include "ui/ImgurPanel.h"
#include "ui/OtherUploadsCard.h"
#include "core/ImageTypes.h"
#include "ui/ActivityStrip.h"
#include <QFormLayout>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QThread>
#include <QRandomGenerator>
#include <QContextMenuEvent>
#include <QMenu>
// Destination edits, credentials and routes stay with the destination they belong to.
class SettingsGui:public SettingsGuiFixture {
 Q_OBJECT
private slots:
 // #2149: while the Proton helper works for the shown destination, the strip at the top of its
 // page runs and says what it is loading; it ends with the answer, a failure or another
 // destination, and agents read the same state through ui.protonDestination.
 void protonLoadingStripFollowsTheHelper(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();
  profiles.prepend(QJsonObject{{"id","synthetic-proton"},{"label","Proton Drive"},{"provider","proton-drive"},{"settings",QJsonObject{{"accountRootUid","synthetic-root"},{"folderUid","synthetic-folder"},{"folderName","put.gd"},{"shareByDefault",true},{"linkExpirationDays",0},{"sharePasswordReference",QJsonValue::Null},{"requestTimeoutMs",120000}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});
  doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  UiSessionFixture fixture(service,secrets);
  fixture.server.setUiDiagnostics([]{return QJsonObject{{"capabilities",QJsonObject{{"providers",QJsonObject{{"proton-drive",QJsonObject{}}}}}}};});
  QStringList asked;JsonReply pending;
  fixture.setup.setProviderSetup([&](const QString& kind,const Destination&,const QJsonObject&,JsonReply reply,auto){asked.append(kind);pending=std::move(reply);});
  fixture.session.refreshSnapshot();QVERIFY(waitFor([&]{return fixture.session.diagnostics()["capabilities"].toObject()["providers"].toObject().contains("proton-drive");}));
  MainWindow window(fixture.session);window.navigate("destinations");window.show();auto* settings=window.settings();
  auto* strip=window.findChild<Ui::ActivityStrip*>("protonLoading");auto* list=window.findChild<QListWidget*>("destinationList");QVERIFY(strip&&list);
  const auto inspect=[&]{auto state=std::make_shared<QJsonObject>();settings->protonCommand({{"action","inspect"}},[state](Error e,QJsonObject s){*state=e?QJsonObject{{"error",e.code}}:s;});(void)waitFor([&]{return !state->isEmpty();});return *state;};
  const auto folders=QJsonObject{{"accountRootUid","synthetic-root"},{"folders",QJsonArray{QJsonObject{{"uid","synthetic-folder"},{"name","put.gd"}}}}};
  list->setCurrentRow(0);
  // Opening Destinations loads the account's folders: the strip runs at once, before any answer.
  QVERIFY(waitFor([&]{return strip->active();}));QCOMPARE(strip->text(),QString("Loading your Proton account and folders…"));
  QVERIFY(waitFor([&]{return bool(pending);}));QCOMPARE(asked,QStringList{"inspectAccount"});
  auto state=inspect();QCOMPARE(state["profileId"].toString(),QString("synthetic-proton"));QVERIFY(state["shown"].toBool());
  auto loading=state["loading"].toObject();QVERIFY(loading["active"].toBool());QCOMPARE(loading["kind"].toString(),QString("inspectAccount"));QCOMPARE(loading["text"].toString(),strip->text());QVERIFY(state["setupRunning"].toBool());
  // It opens to its full height, and goes when the helper answers.
  QVERIFY(waitFor([&]{return strip->isVisible()&&strip->height()==strip->sizeHint().height()&&strip->height()>0;}));
  std::exchange(pending,{})({},folders);
  QVERIFY(waitFor([&]{return !strip->active();}));QVERIFY(waitFor([&]{return strip->isHidden()&&strip->height()==0;}));
  state=inspect();QVERIFY(!state["loading"].toObject()["active"].toBool());QVERIFY(state["loading"].toObject()["kind"].isNull());QVERIFY(state["connected"].toBool());QCOMPARE(state["folder"].toString(),QString("put.gd"));
  // A failure ends it too.
  auto* refresh=window.findChild<QPushButton*>("inspectProtonAccount");QVERIFY(refresh);QVERIFY(waitFor([&]{return refresh->isEnabled();}));
  refresh->click();QVERIFY(waitFor([&]{return strip->active()&&bool(pending);}));
  std::exchange(pending,{})({"proton_unavailable","Synthetic helper failure.",{}},{});
  QVERIFY(waitFor([&]{return !strip->active();}));QVERIFY(waitFor([&]{return strip->isHidden();}));QVERIFY(!inspect()["loading"].toObject()["active"].toBool());
  // Connecting says so, and a refusal before the resident takes the step ends it.
  QVERIFY(waitFor([&]{return refresh->isEnabled();}));
  fixture.client.failOnce["setup.connectAccount"]={"setup_refused","Synthetic refusal.",{}};
  window.findChild<QPushButton*>("connectProtonAccount")->click();
  QVERIFY(waitFor([&]{return strip->active();}));QCOMPARE(strip->text(),QString("Connecting to Proton…"));QCOMPARE(inspect()["loading"].toObject()["kind"].toString(),QString("connectAccount"));
  QVERIFY(waitFor([&]{return !strip->active();}));QVERIFY(waitFor([&]{return strip->isHidden();}));
  // Another destination shown while the helper works: the strip stops at once and stays
  // stopped when the original answer arrives later.
  QVERIFY(waitFor([&]{return refresh->isEnabled();}));
  refresh->click();QVERIFY(waitFor([&]{return strip->active()&&bool(pending);}));
  list->setCurrentRow(1);QVERIFY(waitFor([&]{return window.findChild<QComboBox*>("storageProvider")->currentData()=="s3";}));
  QVERIFY(!strip->active());QVERIFY(waitFor([&]{return strip->isHidden();}));state=inspect();QVERIFY(!state["shown"].toBool());QVERIFY(!state["loading"].toObject()["active"].toBool());
  std::exchange(pending,{})({},folders);QVERIFY(waitFor([&]{return !inspect()["setupRunning"].toBool();}));
  list->setCurrentRow(0);QVERIFY(waitFor([&]{return inspect()["shown"].toBool();}));
  PUTGD_VERIFY_STEADY(!strip->active(),50);QVERIFY(strip->isHidden());
 }
 // #26, #2117: the wheel over a closed control scrolls the pane under it and never changes the
 // value. That covers every dropdown, spin box, slider and tab bar in History, Settings (Encrypted
 // links among them) and the main navigation, shown or not.
 void closedControlsLeaveTheWheelToThePane(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  // A passed encryption check, so the Encrypted links choice is enabled as it was where #2117 was found.
  DestinationStatus checks(dir.filePath("destination-status.json"),service);fixture.server.setDestinationStatus(&checks);
  const auto first=service.document()["profiles"].toArray().first().toObject();
  checks.encryptChecked(first["id"].toString(),destinationcheck::fingerprint(first),true,{});fixture.session.invalidate();
  MainWindow window(fixture.session);window.resize(960,560);window.navigate("destinations");window.show();
  QVERIFY(putgd::test::waitForWindowExposed(&window));
  auto* encrypted=window.findChild<QComboBox*>("encryptedLinksMode");QVERIFY(encrypted);
  PUTGD_TRY_VERIFY(encrypted->isEnabled());QCOMPARE(encrypted->currentData().toString(),QString("off"));
  // First on its own: the sweep may move a Region or ACL choice before it, which ends the passed check.
  QScrollBar* page=nullptr;for(auto* p=encrypted->parentWidget();p&&!page;p=p->parentWidget())if(auto* area=qobject_cast<QAbstractScrollArea*>(p))page=area->verticalScrollBar();
  QVERIFY(page&&page->maximum()>0);page->setValue(page->minimum());
  putgd::test::wheelOver(encrypted,-120);
  QCOMPARE(encrypted->currentData().toString(),QString("off"));QVERIFY(page->value()>page->minimum());
  const auto sweep=putgd::test::sweepClosedControls(&window);
  QVERIFY2(sweep.changed.isEmpty(),qPrintable(sweep.changed.join(", ")));
  for(const auto* name:{"encryptedLinksMode","historyRemoteState","historyItems","mainNavigation","b2LinkDays","scrollCaptureMaxHeight","protonExpiration"})QVERIFY2(sweep.checked.contains(name),name);
  QVERIFY(sweep.checked.filter(QRegularExpression("^historyChoice")).size()>=2);
  QVERIFY2(sweep.scrolled.contains("encryptedLinksMode"),qPrintable(sweep.scrolled.join(", ")));
 }
 // Moving a destination keeps its unstored credential input and every action's route.
 void reorderingDestinationsKeepsSelectionEditsAndRouting(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  auto routing=[&]{auto doc=service.document();doc.remove("profiles");return doc;};const auto routes=routing();
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* list=window.findChild<QListWidget*>("destinationList");auto* down=window.findChild<QAction*>("moveDestinationDown");QVERIFY(list&&down);
  list->setCurrentRow(1);auto* access=window.findChild<QLineEdit*>("credentialAccessKey");access->setText("SYNTHETICACCESSKEY");
  down->trigger();
  QCOMPARE(list->currentRow(),2);QCOMPARE(window.findChild<QLineEdit*>("destinationId")->text(),QString("synthetic-alternate"));QCOMPARE(access->text(),QString("SYNTHETICACCESSKEY"));
  PUTGD_TRY_COMPARE(profileIds(service.document()),QStringList({"development-s3","synthetic-third","synthetic-alternate"}));
  QCOMPARE(routing(),routes);QCOMPARE(service.snapshot().actions["clipboard"].profileId,QString("synthetic-third"));
 }
 // #1675: Test upload and link refused for a saved Region replaces its progress line with the
 // refusal, also while the footer was showing that Region's message; it never stays stuck.
 void refusedTestReplacesItsProgressLine(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();auto fields=profile["settings"].toObject();fields["region"]="fips-us-east-1";profile["settings"]=fields;profiles[0]=profile;
  auto valid=profiles[0].toObject();valid["id"]="valid-destination";valid["label"]="Valid destination";auto validFields=valid["settings"].toObject();validFields["region"]="us-east-2";valid["settings"]=validFields;profiles.append(valid);doc["profiles"]=profiles;
  QFile file(dir.filePath("config.json"));QVERIFY(file.open(QIODevice::WriteOnly));file.write(QJsonDocument(doc).toJson());file.close();
  SettingsService service(file.fileName(),[&](auto,auto value){return provider.validateSettings(value);},nullptr,{},[&](auto,auto value){return provider.validateStoredSettings(value);});
  UiSessionFixture fixture(service,secrets,[&](const QString&,const QJsonObject& profile,auto reply){reply(provider.validateSettings(profile["settings"].toObject()));});
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* status=window.findChild<QLabel*>("destinationStatus");QVERIFY(status);
  PUTGD_TRY_COMPARE(status->property("errorField").toString(),QString("region"));
  window.findChild<QPushButton*>("testDestination")->click();
  PUTGD_TRY_VERIFY(!status->text().contains("Testing upload")&&status->text().contains("fips"));
  // Showing a valid destination clears that refusal from both footers.
  auto* footer=window.findChild<QLabel*>("settingsStatus");QVERIFY(footer);QVERIFY(footer->text().contains("fips"));
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);
  PUTGD_TRY_VERIFY(!status->text().contains("fips")&&!footer->text().contains("fips"));
 }
 // #1676: a destination saved with a Region and an Endpoint that today's rules both refuse.
 // Fixing Region, then Endpoint, saves both: neither fix is refused because of the other's
 // saved value and then left looking saved while uploads keep using the old pair.
 void regionAndEndpointSaveAsOnePair(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();auto fields=profile["settings"].toObject();
  fields["endpoint"]="https://storage.example.net/my-bucket";fields["region"]="Western North America (WNAM)";profile["settings"]=fields;profiles[0]=profile;doc["profiles"]=profiles;
  QFile file(dir.filePath("config.json"));QVERIFY(file.open(QIODevice::WriteOnly));file.write(QJsonDocument(doc).toJson());file.close();
  SettingsService service(file.fileName(),[&](auto,auto value){return provider.validateSettings(value);},nullptr,{},[&](auto,auto value){return provider.validateStoredSettings(value);});
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject()["settings"].toObject();};QCOMPARE(saved()["region"].toString(),QString("Western North America (WNAM)"));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* region=window.findChild<QLineEdit*>("s3Region");auto* endpoint=window.findChild<QLineEdit*>("s3Endpoint");QVERIFY(region&&endpoint);
  region->setText("us-east-1");QMetaObject::invokeMethod(region,"editingFinished");
  // The Region save is tried and refused on the saved Endpoint path before Endpoint changes.
  PUTGD_VERIFY_STEADY(saved()["region"]=="Western North America (WNAM)",1500);
  endpoint->setText("https://storage.example.net");QMetaObject::invokeMethod(endpoint,"editingFinished");
  PUTGD_TRY_VERIFY(saved()["region"]=="us-east-1"&&saved()["endpoint"]=="https://storage.example.net");
 }
 // #1676: a Region edit on a destination that isn't saved yet saves with the whole new
 // destination, never as a pair on its own that would drop it.
 void newDestinationThenRegionSavesBoth(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  // Add destination asks for a name first.
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget))dialog->accept();});add->trigger();
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");auto* region=window.findChild<QLineEdit*>("s3Region");QVERIFY(bucket&&region);
  bucket->setText("new-bucket");QMetaObject::invokeMethod(bucket,"editingFinished");
  region->setText("eu-west-1");QMetaObject::invokeMethod(region,"editingFinished");
  PUTGD_TRY_VERIFY(service.document()["profiles"].toArray().size()==2&&service.document()["profiles"].toArray()[1].toObject()["settings"].toObject()["bucket"]=="new-bucket"&&service.document()["profiles"].toArray()[1].toObject()["settings"].toObject()["region"]=="eu-west-1");
 }
 // #1871: a pasted sftp:// address saves as Server, User and Folder on server, never as one Server
 // that would send the user's key to a host named "alice@…"; Store keeps the password under its
 // own name and the untyped passphrase empty, so neither answers the other's prompt.
 void sftpPasteFillsItsFieldsAndStoresTheSecretsByName(){
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add("sftp",std::make_shared<SftpProvider>(secrets,dir.filePath("known_hosts")));
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.setup.setNamedCredentials(sftp::namedCredentials);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject();};
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("sftp"));
  PUTGD_TRY_COMPARE(saved()["provider"].toString(),QString("sftp"));
  auto* server=window.findChild<QLineEdit*>("sftpServer");QVERIFY(server);
  server->setFocus();server->setText("sftp://alice@files.example.com:2222/srv/www/shots");emit server->textEdited(server->text());
  PUTGD_TRY_VERIFY(saved()["settings"].toObject()["server"]=="files.example.com:2222"&&saved()["settings"].toObject()["user"]=="alice"&&saved()["settings"].toObject()["folder"]=="/srv/www/shots");
  QCOMPARE(server->text(),QString("files.example.com:2222"));
  auto* password=window.findChild<QLineEdit*>("sftpPassword");QVERIFY(password);password->setText("synthetic-catalog-password");
  auto* store=window.findChild<QPushButton*>("storeCredentials");PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&store->isVisible()&&store->isEnabled());store->click();
  const auto stored=[&]{return secrets.cached(saved()["id"].toString(),saved()["credentials"].toObject());};
  PUTGD_TRY_VERIFY(stored().has_value());
  QCOMPARE(stored()->values.value("password"),QString("synthetic-catalog-password"));
  QVERIFY(stored()->values.contains("passphrase")&&stored()->values.value("passphrase").isEmpty());
  PUTGD_TRY_VERIFY(password->text().isEmpty());
 }
 // #1892: SSH key sits with Password and Key passphrase in the one Sign-in card; a .pub picked by
 // mistake saves as the private key next to it, a key others can read says how to fix it, and an
 // empty field leaves the setting out, as a destination saved before #1892 has it.
 void sftpKeyFileSitsInSignInAndSavesThePrivateKey(){
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add("sftp",std::make_shared<SftpProvider>(secrets,dir.filePath("known_hosts")));
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.setup.setNamedCredentials(sftp::namedCredentials);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject()["settings"].toObject();};
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("sftp"));
  PUTGD_TRY_COMPARE(service.document()["profiles"].toArray()[0].toObject()["provider"].toString(),QString("sftp"));
  auto* key=window.findChild<QLineEdit*>("sftpKeyFile");auto* card=window.findChild<QWidget*>("credentialsEditor");QVERIFY(key&&card);
  PUTGD_TRY_VERIFY(key->isVisible());
  for(const auto* name:{"sftpKeyFile","sftpPassword","sftpPassphrase","credentialMode","storeCredentials"})QVERIFY2(card->isAncestorOf(window.findChild<QWidget*>(name)),name);
  QVERIFY(!window.findChild<QWidget*>("sftpSignInSection"));
  QVERIFY(!saved().contains("keyFile"));
  QDir keys(dir.filePath("keys"));QVERIFY(QDir().mkpath(keys.path()));
  for(const auto* name:{"id_deploy","id_deploy.pub"}){QFile file(keys.filePath(name));QVERIFY(file.open(QIODevice::WriteOnly));file.write(QByteArray(name).endsWith(".pub")?"ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIA a@b\n":QByteArray("-----BEGIN OPENSSH ")+"PRIVATE "+"KEY-----\n");file.close();QVERIFY(file.setPermissions(QFile::ReadOwner|QFile::WriteOwner));}
  key->setFocus();key->setText(keys.filePath("id_deploy.pub"));emit key->editingFinished();
  PUTGD_TRY_COMPARE(saved()["keyFile"].toString(),keys.filePath("id_deploy"));
  QCOMPARE(key->text(),keys.filePath("id_deploy"));
  auto* problem=window.findChild<QLabel*>("sftpKeyFileBoxError");QVERIFY(problem);QVERIFY(!problem->isVisible());
  QVERIFY(QFile::setPermissions(keys.filePath("id_deploy"),QFile::ReadOwner|QFile::WriteOwner|QFile::ReadOther));
  key->setText(keys.filePath("id_deploy"));emit key->editingFinished();
  PUTGD_TRY_VERIFY(problem->isVisible()&&problem->text().contains("chmod 600"));
  key->clear();emit key->editingFinished();
  PUTGD_TRY_VERIFY(!saved().contains("keyFile"));
  QVERIFY(!problem->isVisible());
  provider->setCurrentIndex(provider->findData("s3"));
  PUTGD_TRY_VERIFY(!key->isVisible());
  // A destination saved with "keyFile": null reads back exactly, so it never shows as unsaved.
  SftpPanel panel;const auto rows=[&](QFormLayout*,const QString&,QWidget* control,const QString&){auto* row=new QWidget(&panel);control->setParent(row);return row;};
  panel.build(rows,rows);auto withNull=sftp::defaults();withNull["server"]="files.example.com";withNull["keyFile"]=QJsonValue::Null;
  panel.setSettings(withNull);QCOMPARE(panel.settings(),withNull);
 }
 // #1676: a Region edit right after a provider change saves with the whole changed destination.
 void providerChangeThenRegionSavesBoth(){
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add("custom-http",std::make_shared<HttpUploaderProvider>(secrets));
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.setup.setNamedCredentials(http::namedCredentials);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject();};
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("custom-http"));
  PUTGD_TRY_COMPARE(saved()["provider"].toString(),QString("custom-http"));
  provider->setCurrentIndex(provider->findData("s3"));
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");auto* region=window.findChild<QLineEdit*>("s3Region");QVERIFY(bucket&&region);
  bucket->setText("back-bucket");QMetaObject::invokeMethod(bucket,"editingFinished");
  region->setText("eu-west-1");QMetaObject::invokeMethod(region,"editingFinished");
  PUTGD_TRY_VERIFY(saved()["provider"]=="s3"&&saved()["settings"].toObject()["bucket"]=="back-bucket"&&saved()["settings"].toObject()["region"]=="eu-west-1");
 }
 // #1676: a Region edit finished while a Bucket save is still in flight keeps that Bucket: the
 // pair carries only Region and Endpoint and is applied onto the latest saved settings.
 void regionAfterBucketInFlightKeepsTheBucket(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);
  // Saving the new Bucket takes a while, so Region is finished while it is in flight.
  SettingsService service(dir.filePath("config.json"),[&](auto,auto value){if(value["bucket"]=="new-bucket"&&value["region"]!="eu-west-1")QThread::msleep(700);return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject()["settings"].toObject();};
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");auto* region=window.findChild<QLineEdit*>("s3Region");QVERIFY(bucket&&region);
  bucket->setText("new-bucket");QMetaObject::invokeMethod(bucket,"editingFinished");
  putgd::test::settle(600);
  region->setText("eu-west-1");QMetaObject::invokeMethod(region,"editingFinished");
  PUTGD_TRY_VERIFY(saved()["bucket"]=="new-bucket"&&saved()["region"]=="eu-west-1");
  PUTGD_VERIFY_STEADY(saved()["bucket"]=="new-bucket"&&saved()["region"]=="eu-west-1",1500);
 }
 void removingDestinationBeforeDebounceNeverAppliesItsEditToNextDestination(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto second=profiles[0].toObject();second["id"]="second-destination";second["label"]="Second destination";auto fields=second["settings"].toObject();fields["bucket"]="second-bucket";second["settings"]=fields;profiles.append(second);doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();window.findChild<QLineEdit*>("s3Bucket")->setText("edited-first-bucket");QMetaObject::invokeMethod(window.findChild<QLineEdit*>("s3Bucket"),"editingFinished");QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QMessageBox*>(widget))dialog->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();PUTGD_TRY_COMPARE(service.document()["profiles"].toArray().size(),1);QCOMPARE(service.document()["profiles"].toArray()[0].toObject(),second);
 }
 // #1704: random label, bucket and refused-bucket edits, adds, removes, moves, route changes and a
 // toggle, with each save the resident sees released at a random point, transport failures and
 // conflicts answered with Retry saving, and edits made elsewhere before the Retry: a destination
 // removed, the default route and a prefix changed, and a new destination's ID taken. Whatever the
 // timing, one request is in flight at most, every legal move succeeds, and the accepted document
 // ends as the last value given to each destination, in the order shown, with what changed
 // elsewhere and wasn't touched here kept.
 // Two seeds per run keep the suite inside its CI time; PUTGD_SAVE_QUEUE_SEED and
 // PUTGD_SAVE_QUEUE_SEEDS (a count) run more on a builder.
 void saveQueueEndsWithLastIntentPerDestination_data(){QTest::addColumn<int>("seed");const int first=qEnvironmentVariableIsSet("PUTGD_SAVE_QUEUE_SEED")?qEnvironmentVariableIntValue("PUTGD_SAVE_QUEUE_SEED"):1704;const int count=qEnvironmentVariableIsSet("PUTGD_SAVE_QUEUE_SEEDS")?qMax(1,qEnvironmentVariableIntValue("PUTGD_SAVE_QUEUE_SEEDS")):2;for(int seed=first;seed<first+count;++seed)QTest::newRow(qPrintable(QString::number(seed)))<<seed;}
 void saveQueueEndsWithLastIntentPerDestination(){
  QFETCH(int,seed);
  QRandomGenerator random{quint32(seed)};
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);
  SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* list=window.findChild<QListWidget*>("destinationList");auto* label=window.findChild<QLineEdit*>("destinationLabel");auto* bucket=window.findChild<QLineEdit*>("s3Bucket");
  auto* notifications=window.settings()->findChild<QCheckBox*>("notifications");auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");auto* banner=window.findChild<QWidget*>("destinationConflictBanner");
  auto* add=window.findChild<QAction*>("addS3");
  QVERIFY(list&&label&&bucket&&notifications&&route&&shown&&retry&&banner&&add);
  struct Intent{QString id,label,bucket,prefix;bool refused=false;};QList<Intent> model;
  const auto intentOf=[](const QJsonObject& p){const auto s=p["settings"].toObject();return Intent{p["id"].toString(),p["label"].toString(),s["bucket"].toString(),s["objectPrefix"].toString()};};
  for(const auto& value:service.document()["profiles"].toArray())model.append(intentOf(value.toObject()));
  QString routed=service.document()["captureDefaults"].toObject()["profileId"].toString();

  bool notify=notifications->isChecked();int added=0,elsewhere=0;
  // The order before the first move not saved yet: a conflict puts the list back to it.
  QStringList orderBaseline;
  const auto type=[](QLineEdit* field,const QString& text){field->setText(text);QMetaObject::invokeMethod(field,"editingFinished");};
  const auto shownIds=[&]{QStringList ids;for(int i=0;i<shown->count();++i)ids.append(shown->itemData(i).toString());return ids;};
  const auto where=[&](const QString& id){for(int i=0;i<model.size();++i)if(model[i].id==id)return i;return -1;};
  // A rename of some destination, sent and held, so the next answer can be made to fail.
  const auto oneInFlight=[&](int step){const int r=random.bounded(int(model.size()));list->setCurrentRow(r);model[r].label=QString("Held %1").arg(step);type(label,model[r].label);return putgd::test::waitFor([&]{return !fixture.client.held.isEmpty();},2000);};
  for(int step=0;step<80;++step){
   QVERIFY2(fixture.client.held.size()<=1,qPrintable(QString("seed %1: %2 requests in flight").arg(seed).arg(fixture.client.held.size())));
   const int row=random.bounded(int(model.size()));list->setCurrentRow(row);
   switch(random.bounded(11)){
   case 0:model[row].label=QString("Label %1").arg(step);type(label,model[row].label);break;
   case 1:model[row].bucket=QString("bucket-%1").arg(step);model[row].refused=false;type(bucket,model[row].bucket);break;
   // Too short: the resident refuses it, naming no field, and a later valid bucket replaces it.
   // The label given with it still saves. Both are sent before anything else replaces them.
   case 2:model[row].refused=true;type(bucket,"ab");model[row].label=QString("Kept %1").arg(step);type(label,model[row].label);for(int i=0;i<8;++i){fixture.client.release();putgd::test::settle(5);}break;
   case 3:if(model.size()<12){const auto name=QString("Added %1").arg(++added);QTimer::singleShot(0,[name]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue(name);dialog->accept();}});add->trigger();model.append({QString("added-%1").arg(added),name,{},{}});}break;
   // Removing the destination the default route uses leaves no destination there.
   case 4:if(model.size()>1){if(routed==model[row].id){
     // A route to an add the resident refused was never saved: the file's route stays.
     // Removing it cancels any route to it still queued: the route is what the file has, or no
     // destination if the file routes there too.
     // Nothing in flight either: a save already sent may still be on its way to the resident.
     PUTGD_TRY_VERIFY((fixture.client.release(),fixture.client.held.isEmpty()&&window.settings()->flushAutosave()));
     const auto filed=service.document()["captureDefaults"].toObject()["profileId"].toString();routed=filed==model[row].id?QString():filed;}QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();model.removeAt(row);}break;
   case 5:case 6:{const int delta=random.bounded(2)?1:-1;if(row+delta<0||row+delta>=model.size())break;QJsonObject result;if(orderBaseline.isEmpty())for(const auto& intent:std::as_const(model))orderBaseline.append(intent.id);const auto error=window.settings()->moveSelectedDestination(delta,model[row].id,result);QVERIFY2(!error,qPrintable(QString("seed %1: %2").arg(seed).arg(error.message)));model.move(row,row+delta);break;}
   case 7:{const int pick=random.bounded(int(model.size())+1);const auto id=pick<model.size()?model[pick].id:QString();const int index=route->findData(id);if(index>=0){route->setCurrentIndex(index);routed=id;}break;}
   case 8:{
    // A transport failure stops the queue; Retry saving sends it again.
    if(!oneInFlight(step))break;
    fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});QVERIFY(fixture.client.release());
    QVERIFY(putgd::test::waitFor([&]{return retry->isVisible();},3000));retry->click();break;}
   case 9:{
    // A conflict: the file changes elsewhere while a save is held. What was in flight lands first,
    // so no move waits to be saved; a conflicting move is put back, which a test of its own covers.
    PUTGD_TRY_VERIFY((retry->isVisible()?retry->click():void(),fixture.client.release(),fixture.client.held.isEmpty()&&!retry->isVisible()&&window.settings()->flushAutosave()));orderBaseline.clear();
    if(!oneInFlight(step))break;
    auto doc=service.document();auto profiles=doc["profiles"].toArray();const auto ids=profileIds(doc);
    // Removed elsewhere: any accepted destination this window keeps, the routed one included.
    QString gone;{QStringList candidates;for(const auto& id:ids)if(where(id)>=0)candidates.append(id);if(candidates.size()>1&&ids.size()>2)gone=candidates[random.bounded(int(candidates.size()))];}
    if(!gone.isEmpty()){for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]==gone){profiles.removeAt(i);break;}
     auto actions=doc["actions"].toObject();for(auto it=actions.begin();it!=actions.end();++it){auto action=it.value().toObject();if(action.value("profileId")==QJsonValue(gone)){action["destination"]="local";action["profileId"]=QJsonValue::Null;it.value()=action;}}doc["actions"]=actions;
     if(auto capture=doc.value("captureDefaults").toObject();capture.value("profileId")==QJsonValue(gone)){capture["destination"]="local";capture["profileId"]=QJsonValue::Null;doc["captureDefaults"]=capture;}
     // A route this window chose to it can't be saved: the file's route stays, no destination if
     // the file routed there too.
     if(routed==gone)routed=doc.value("captureDefaults").toObject().value("profileId").toString();
     model.removeAt(where(gone));}
    // A prefix changed elsewhere on a destination this window keeps.
    // There is always this one, so the file does change.
    {QList<int> kept;for(int i=0;i<profiles.size();++i)if(where(profiles[i].toObject()["id"].toString())>=0)kept.append(i);
     if(!kept.isEmpty()){const int i=kept[random.bounded(int(kept.size()))];auto p=profiles[i].toObject();auto settings=p["settings"].toObject();settings["objectPrefix"]=QString("elsewhere-%1/").arg(++elsewhere);p["settings"]=settings;profiles[i]=p;model[where(p["id"].toString())].prefix=settings["objectPrefix"].toString();}
     else{auto preferences=doc["preferences"].toObject();preferences["captureDelaySeconds"]=QList<int>{3,5,10}[++elsewhere%3];doc["preferences"]=preferences;}}
    // The default route changed elsewhere, while this window's own route is saved: it stays.
    {QStringList others;for(const auto& value:std::as_const(profiles))if(where(value.toObject()["id"].toString())>=0)others.append(value.toObject()["id"].toString());const auto capture=doc.value("captureDefaults").toObject();const bool mineSaved=capture.value("profileId")==(routed.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(routed));
     if(mineSaved&&!others.isEmpty()&&random.bounded(2)){const auto to=others[random.bounded(int(others.size()))];auto changed=capture;changed["destination"]="upload";changed["profileId"]=to;doc["captureDefaults"]=changed;routed=to;}}
    // A new destination's ID taken elsewhere before it was saved.
    QString taken;for(const auto& intent:std::as_const(model))if(!ids.contains(intent.id)&&intent.id!=gone){taken=intent.id;break;}
    if(!taken.isEmpty()){auto p=Settings::developmentTemplate()["profiles"].toArray().first().toObject();p["id"]=taken;p["label"]=QString("Elsewhere %1").arg(++elsewhere);auto settings=p["settings"].toObject();settings["bucket"]="elsewhere-bucket";settings["objectPrefix"]="";p["settings"]=settings;p["credentials"]=QJsonObject{{"mode","keychain"},{"reference","putgd/"+taken}};profiles.append(p);}
    doc["profiles"]=profiles;{const auto saved=service.save(doc,service.revision());QVERIFY2(saved,qPrintable(saved.error.message+" "+profileIds(doc).join(",")+" "+QJsonDocument(saved.error.details).toJson(QJsonDocument::Compact)));}
    // The saves held now meet the changed file; one that is invalid anyway is refused first.
    QVERIFY2(putgd::test::waitFor([&]{fixture.client.release();return banner->isVisible()&&retry->isVisible();},3000),qPrintable(QString("seed %1: no conflict").arg(seed)));
    retry->click();
    QVERIFY(putgd::test::waitFor([&]{return !banner->isVisible();},3000));
    // The form is the file as it is now with this window's edits on top: an ID taken elsewhere
    // went to the other destination, and this window's one has a fresh ID.
    QString renamed;
    if(!taken.isEmpty()){const auto now=shownIds();QString fresh;for(const auto& id:now)if(where(id)<0&&id!=taken)fresh=id;QVERIFY2(!fresh.isEmpty(),qPrintable(QString("seed %1: %2 not renamed").arg(seed).arg(taken)));model[where(taken)].id=fresh;renamed=fresh;if(routed==taken)routed=fresh;
     // The destination added elsewhere comes last in the file, after every one this window keeps.
     model.append(intentOf(profiles.last().toObject()));}
    // The order is the one this window had, less what went, with what came elsewhere at the end;
    // or, when moves weren't saved yet, the order before them, which a conflict puts back, with
    // destinations added since after it.
    {QStringList kept;for(const auto& intent:std::as_const(model))kept.append(intent.id);
     QStringList reverted;for(auto id:std::as_const(orderBaseline)){if(id==taken&&!renamed.isEmpty())id=renamed;if(kept.contains(id)&&!reverted.contains(id))reverted.append(id);}for(const auto& id:std::as_const(kept))if(!reverted.contains(id))reverted.append(id);
     const auto now=shownIds();QVERIFY2(now==kept,qPrintable(QString("seed %1: shown %2, expected %3 or %4").arg(seed).arg(now.join(','),kept.join(','),reverted.join(','))));
     QList<Intent> ordered;for(const auto& id:now)ordered.append(model[where(id)]);model=ordered;orderBaseline.clear();}
    break;}
   default:notifications->click();notify=!notify;
   }
   if(random.bounded(4)==0)fixture.client.release();
   putgd::test::settle(int(random.bounded(25)));
  }
  // A destination still without a saved bucket gets one: nothing in the model is refused at the end.
  for(int row=0;row<model.size();++row)if(model[row].bucket.isEmpty()||model[row].refused){list->setCurrentRow(row);model[row].bucket=QString("final-%1").arg(row);type(bucket,model[row].bucket);}
  PUTGD_TRY_VERIFY((fixture.client.release(),fixture.client.held.isEmpty()&&window.settings()->flushAutosave()));
  const auto profiles=service.document()["profiles"].toArray();QStringList ids;for(const auto& intent:std::as_const(model))ids.append(intent.id);
  QVERIFY2(profileIds(service.document())==ids,qPrintable(QString("seed %1: %2 != %3").arg(seed).arg(profileIds(service.document()).join(','),ids.join(','))));
  for(int row=0;row<model.size();++row){const auto p=profiles[row].toObject();const auto s=p["settings"].toObject();QVERIFY2(p["label"]==model[row].label&&s["bucket"]==model[row].bucket&&s["objectPrefix"]==model[row].prefix,qPrintable(QString("seed %1, %2: %3/%4/%5, expected %6/%7/%8").arg(seed).arg(model[row].id,p["label"].toString(),s["bucket"].toString(),s["objectPrefix"].toString(),model[row].label,model[row].bucket,model[row].prefix)));}
  QCOMPARE(service.document()["captureDefaults"].toObject()["profileId"],routed.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(routed));
  QCOMPARE(service.document()["preferences"].toObject()["notifications"].toBool(),notify);
 }
 // #1701: a Region that can't be saved on one destination never stops another from saving. The
 // new destination saves, the first keeps its accepted Region, and the footer names the first.
 void unsavableRegionNeverBlocksAnotherDestination(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  const auto first=service.document()["profiles"].toArray()[0].toObject();
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* region=window.findChild<QLineEdit*>("s3Region");QVERIFY(region);region->setText("Western North America (WNAM)");QMetaObject::invokeMethod(region,"editingFinished");
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Second");dialog->accept();}});add->trigger();
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");bucket->setText("second-bucket");QMetaObject::invokeMethod(bucket,"editingFinished");
  const auto profiles=[&]{return service.document()["profiles"].toArray();};
  PUTGD_TRY_VERIFY(profiles().size()==2&&profiles()[1].toObject()["settings"].toObject()["bucket"]=="second-bucket");
  QCOMPARE(profiles()[0].toObject()["settings"].toObject()["region"],first["settings"].toObject()["region"]);
  auto* footer=window.findChild<QLabel*>("settingsStatus");QVERIFY(footer);
  PUTGD_TRY_VERIFY2(footer->text().startsWith(first["label"].toString()+" wasn't saved:"),qPrintable(footer->text()));
 }
 // #1712: aws-global on an S3 destination whose Endpoint isn't Amazon S3 fails the check the form
 // shows, so it is never sent: the label typed with it saves, and the saved Region stays.
 void awsGlobalOffAmazonIsNeverSent(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();auto fields=profile["settings"].toObject();fields["endpoint"]="https://minio.example.com";fields["region"]="us-east-1";profile["settings"]=fields;profiles[0]=profile;doc["profiles"]=profiles;
  {const auto saved=service.save(doc,{});QVERIFY2(saved,qPrintable(saved.error.message));}
  UiSessionFixture fixture(service,secrets);int sentGlobal=0;
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& params){if(method=="settings.save"&&params["document"].toObject()["profiles"].toArray()[0].toObject()["settings"].toObject()["region"]==QJsonValue(QStringLiteral("aws-global")))++sentGlobal;};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* region=window.findChild<QLineEdit*>("s3Region");auto* label=window.findChild<QLineEdit*>("destinationLabel");auto* message=window.findChild<QLabel*>("s3RegionChoicesError");QVERIFY(region&&label&&message);
  region->setText("aws-global");QMetaObject::invokeMethod(region,"editingFinished");
  PUTGD_TRY_VERIFY(message->isVisible()&&message->text().contains("aws-global is only for Amazon S3"));
  label->setText("Renamed");QMetaObject::invokeMethod(label,"editingFinished");
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject();};
  PUTGD_TRY_COMPARE(saved()["label"].toString(),QString("Renamed"));
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave());
  QCOMPARE(sentGlobal,0);QCOMPARE(saved()["settings"].toObject()["region"].toString(),QString("us-east-1"));
 }
 // #1712: a restored draft holding that aws-global, replayed by Retry saving, sends the label
 // typed with it but not the Region, which stays as typed in the form.
 void restoredAwsGlobalOffAmazonIsNeverSent(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();auto fields=profile["settings"].toObject();fields["endpoint"]="https://minio.example.com";fields["region"]="us-east-1";profile["settings"]=fields;profiles[0]=profile;doc["profiles"]=profiles;
  {const auto saved=service.save(doc,{});QVERIFY2(saved,qPrintable(saved.error.message));}
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  int sentGlobal=0;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& params){if(method=="settings.save"&&params["document"].toObject()["profiles"].toArray()[0].toObject()["settings"].toObject()["region"]==QJsonValue(QStringLiteral("aws-global")))++sentGlobal;};
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();
   auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());
   auto* region=first.findChild<QLineEdit*>("s3Region");region->setText("aws-global");QMetaObject::invokeMethod(region,"editingFinished");
   checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));}
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  auto* retry=second.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject();};
  PUTGD_TRY_COMPARE(saved()["label"].toString(),QString("Renamed here"));
  PUTGD_TRY_VERIFY(second.settings()->flushAutosave());
  QCOMPARE(sentGlobal,0);QCOMPARE(saved()["settings"].toObject()["region"].toString(),QString("us-east-1"));
  QCOMPARE(second.findChild<QLineEdit*>("s3Region")->text(),QString("aws-global"));
 }
 // #1713: a move saved while a later one waits is the order the list goes back to when the later
 // move meets a conflict or is refused, so the list shows the file's order, not the one from before
 // both moves.
 void conflictingMoveGoesBackToTheSavedMove_data(){QTest::addColumn<bool>("refused");QTest::newRow("conflict")<<false;QTest::newRow("refused")<<true;}
 void conflictingMoveGoesBackToTheSavedMove(){
  QFETCH(bool,refused);
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");QVERIFY(shown);
  const auto shownIds=[&]{QStringList ids;for(int i=0;i<shown->count();++i)ids.append(shown->itemData(i).toString());return ids;};
  const auto before=profileIds(service.document());
  QJsonObject result;QVERIFY(!window.settings()->moveSelectedDestination(1,before[0],result));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  QVERIFY(!window.settings()->moveSelectedDestination(1,before[0],result));
  const QStringList saved{before[1],before[0],before[2]};
  QVERIFY(fixture.client.release());PUTGD_TRY_COMPARE(profileIds(service.document()),saved);
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  if(refused)fixture.client.failOnce.insert("settings.save",Error{"config_invalid","Synthetic refusal",{}});
  else{auto elsewhere=service.document();auto preferences=elsewhere["preferences"].toObject();preferences["captureDelaySeconds"]=5;elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));}
  QVERIFY(fixture.client.release());
  if(refused)PUTGD_TRY_VERIFY(fixture.client.held.isEmpty()&&!window.settings()->saveViewState()["stateError"].toString().contains("awaiting"));
  else{auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(banner->isVisible());}
  PUTGD_TRY_COMPARE(shownIds(),saved);QCOMPARE(profileIds(service.document()),saved);
 }
 // #1713: a destination added while a move is in flight, and moved up before that move saves, is
 // saved beside its neighbour. When the later order, from that and one more move, is refused, the list goes back to the file's
 // order, the added one in its saved place, not to the first move's order with it at the end.
 void refusedMoveAfterAnAddShowsTheFilesOrder(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");QVERIFY(shown);
  const auto shownIds=[&]{QStringList ids;for(int i=0;i<shown->count();++i)ids.append(shown->itemData(i).toString());return ids;};
  // A B C: A moves down (B A C) and that save is held; D is added (B A C D) and moved up (B A D C);
  // B moves down (A B D C). The add saves after B, its neighbour (B D A C).
  const auto ids=profileIds(service.document());
  QJsonObject result;QVERIFY(!window.settings()->moveSelectedDestination(1,ids[0],result));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Later");dialog->accept();}});add->trigger();
  QVERIFY(!window.settings()->moveSelectedDestination(-1,"later",result));
  QVERIFY(!window.settings()->moveSelectedDestination(1,ids[1],result));
  // The first move, then the add, save; the later order is refused.
  QVERIFY(fixture.client.release());PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  QVERIFY(fixture.client.release());PUTGD_TRY_VERIFY(profileIds(service.document()).contains("later")&&fixture.client.held.size()==1);
  const auto saved=profileIds(service.document());QVERIFY2(saved.last()!="later",qPrintable(saved.join(',')));
  fixture.client.failOnce.insert("settings.save",Error{"config_invalid","Synthetic refusal",{}});QVERIFY(fixture.client.release());
  PUTGD_TRY_COMPARE(shownIds(),saved);QCOMPARE(profileIds(service.document()),saved);
 }
 // #1713: a move refused while a newer one waits leaves nothing unsaved once the newer one saves.
 void refusedMoveIsForgottenWhenANewerOneSaves(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  const auto first=profileIds(service.document())[0];
  QJsonObject result;QVERIFY(!window.settings()->moveSelectedDestination(1,first,result));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  QVERIFY(!window.settings()->moveSelectedDestination(1,first,result));
  fixture.client.failOnce.insert("settings.save",Error{"config_invalid","Synthetic refusal",{}});QVERIFY(fixture.client.release());
  PUTGD_TRY_VERIFY((fixture.client.release(),fixture.client.held.isEmpty()&&window.settings()->flushAutosave()&&profileIds(service.document()).last()==first));
  PUTGD_TRY_VERIFY(!window.settings()->saveViewState()["dirty"].toBool());
 }
 // #1713: after a move's save fails, another writer reorders the file and the window finds the
 // change itself. The move not saved goes back, as when a save's answer is the conflict, so Retry
 // saving keeps the other writer's order.
 void watchedConflictPutsBackTheMove(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");QVERIFY(shown);
  const auto shownIds=[&]{QStringList ids;for(int i=0;i<shown->count();++i)ids.append(shown->itemData(i).toString());return ids;};
  const auto before=profileIds(service.document());
  QJsonObject result;QVERIFY(!window.settings()->moveSelectedDestination(1,before[0],result));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());
  auto elsewhere=service.document();QJsonArray reordered;const auto profiles=elsewhere["profiles"].toArray();for(int i=profiles.size()-1;i>=0;--i)reordered.append(profiles[i]);elsewhere["profiles"]=reordered;QVERIFY(service.save(elsewhere,service.revision()));
  const auto theirs=profileIds(service.document());
  auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(banner->isVisible());
  PUTGD_TRY_COMPARE(shownIds(),theirs);
  retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),!banner->isVisible()&&fixture.client.held.isEmpty()&&window.settings()->flushAutosave()));
  QCOMPARE(profileIds(service.document()),theirs);QCOMPARE(shownIds(),theirs);
 }
 // #1713: the list going back after a conflict the window finds itself moves only the rows: the
 // name being typed in keeps its text, caret and undo history.
 void conflictRollbackLeavesTheFieldBeingTyped(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();window.activateWindow();QVERIFY(putgd::test::waitForWindowActive(&window));
  auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");auto* label=window.findChild<QLineEdit*>("destinationLabel");QVERIFY(shown&&label);
  const auto shownIds=[&]{QStringList ids;for(int i=0;i<shown->count();++i)ids.append(shown->itemData(i).toString());return ids;};
  const auto before=profileIds(service.document());
  QJsonObject result;QVERIFY(!window.settings()->moveSelectedDestination(1,before[0],result));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());
  label->setFocus();PUTGD_TRY_VERIFY(label->hasFocus());label->end(false);QTest::keyClicks(label," edited");label->setCursorPosition(3);
  const auto text=label->text();QVERIFY(label->isUndoAvailable());
  auto elsewhere=service.document();auto preferences=elsewhere["preferences"].toObject();preferences["captureDelaySeconds"]=5;elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));
  auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(banner->isVisible());
  PUTGD_TRY_COMPARE(shownIds(),before);
  QCOMPARE(label->text(),text);QCOMPARE(label->cursorPosition(),3);QVERIFY(label->isUndoAvailable());
 }
 // #1713: a move answered with a conflict because another client reordered meanwhile: once the
 // window has the file again, the list shows that client's order, not the one before the move.
 void conflictAnsweredMoveShowsTheOtherWritersOrder(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");QVERIFY(shown);
  const auto shownIds=[&]{QStringList ids;for(int i=0;i<shown->count();++i)ids.append(shown->itemData(i).toString());return ids;};
  const auto before=profileIds(service.document());
  QJsonObject result;QVERIFY(!window.settings()->moveSelectedDestination(1,before[0],result));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto elsewhere=service.document();QJsonArray reversed;const auto profiles=elsewhere["profiles"].toArray();for(int i=profiles.size()-1;i>=0;--i)reversed.append(profiles[i]);elsewhere["profiles"]=reversed;QVERIFY(service.save(elsewhere,service.revision()));
  const auto theirs=profileIds(service.document());
  QVERIFY(fixture.client.release());
  auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(banner->isVisible());
  PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  PUTGD_TRY_COMPARE(shownIds(),theirs);
 }
 // #1704: a reply that arrives while another field is being typed in changes nothing there: its
 // text, its cursor and its message stay as they are.
 void replyWhileTypingLeavesTheField(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();window.activateWindow();QVERIFY(putgd::test::waitForWindowActive(&window));
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");auto* region=window.findChild<QLineEdit*>("s3Region");auto* message=window.findChild<QLabel*>("s3RegionChoicesError");QVERIFY(bucket&&region&&message);
  // Typed Bucket is sent once typing pauses; the resident hasn't answered yet.
  bucket->setFocus();bucket->selectAll();QTest::keyClicks(bucket,"typed-bucket");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  region->setFocus();region->selectAll();QTest::keyClicks(region,"Western North America (WNAM)");
  PUTGD_TRY_VERIFY(message->isVisible()&&!message->text().isEmpty());
  region->setCursorPosition(7);const auto text=region->text(),shown=message->text();
  QVERIFY(fixture.client.release());
  PUTGD_TRY_COMPARE(service.document()["profiles"].toArray()[0].toObject()["settings"].toObject()["bucket"].toString(),QString("typed-bucket"));
  PUTGD_VERIFY_STEADY(region->text()==text&&region->cursorPosition()==7&&message->isVisible()&&message->text()==shown&&bucket->text()=="typed-bucket",800);
 }
 // #1704: an edit made while a connection test runs waits for it, then saves when it ends.
 void editDuringConnectionTestSavesWhenItEnds(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  std::function<void(Error)> finish;UiSessionFixture fixture(service,secrets,[&](const QString&,const QJsonObject&,auto reply){finish=std::move(reply);});
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  window.findChild<QPushButton*>("testDestination")->click();PUTGD_TRY_VERIFY(bool(finish));
  auto* notifications=window.settings()->findChild<QCheckBox*>("notifications");QVERIFY(notifications);
  const auto saved=[&]{return service.document()["preferences"].toObject()["notifications"].toBool();};const bool before=saved();
  notifications->click();
  PUTGD_VERIFY_STEADY(saved()==before,800);
  finish({});
  PUTGD_TRY_COMPARE(saved(),!before);
 }
 // #1704: a save refused because the file changed elsewhere stops the queue and keeps it. Retry
 // saving applies the kept edit to the file as it is now: the other change stays, and the form
 // shows it.
 void conflictKeepsTheQueueForRetry(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  // A Region that can't be saved stays as typed through all of it.
  auto* region=window.findChild<QLineEdit*>("s3Region");const auto savedRegion=service.document()["profiles"].toArray()[0].toObject()["settings"].toObject().value("region");
  region->setText("Western North America (WNAM)");QMetaObject::invokeMethod(region,"editingFinished");
  const auto original=service.document()["profiles"].toArray()[0].toObject().value("label");
  auto* label=window.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed first");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto elsewhere=service.document();auto profiles=elsewhere["profiles"].toArray();auto second=profiles[1].toObject();auto fields=second["settings"].toObject();fields["bucket"]="changed-elsewhere";second["settings"]=fields;profiles[1]=second;elsewhere["profiles"]=profiles;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* banner=window.findChild<QWidget*>("destinationConflictBanner");auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");QVERIFY(banner&&retry);
  PUTGD_TRY_VERIFY(banner->isVisible()&&retry->isVisible());
  const auto saved=[&](int row){return service.document()["profiles"].toArray()[row].toObject();};
  QCOMPARE(saved(0)["label"],original);
  retry->click();
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));QVERIFY(fixture.client.release());
  PUTGD_TRY_VERIFY(saved(0)["label"]=="Renamed first"&&saved(1)["settings"].toObject()["bucket"]=="changed-elsewhere");
  PUTGD_TRY_VERIFY(!banner->isVisible());
  QCOMPARE(saved(0)["settings"].toObject()["region"],savedRegion);QCOMPARE(region->text(),QString("Western North America (WNAM)"));
  auto* status=window.findChild<QLabel*>("destinationStatus");PUTGD_TRY_VERIFY(status->isVisible()&&status->property("errorField").toString()=="region");
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);QCOMPARE(window.findChild<QLineEdit*>("s3Bucket")->text(),QString("changed-elsewhere"));
 }
 // #1704: after a conflict with a configuration file the resident refuses, Retry saving keeps
 // saving stopped and the file as it is: that file's revision never lets the queued edit replace it.
 void retryNeverOverwritesARefusedFile(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);const auto path=dir.filePath("config.json");
  SettingsService service(path,[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* label=window.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  // Edited elsewhere into a file the resident refuses.
  auto refused=service.document();auto profiles=refused["profiles"].toArray();auto profile=profiles[0].toObject();auto fields=profile["settings"].toObject();fields["bucket"]="x";profile["settings"]=fields;profile["label"]="Edited elsewhere";profiles[0]=profile;refused["profiles"]=profiles;
  {QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(refused).toJson());}
  QFile read(path);QVERIFY(read.open(QIODevice::ReadOnly));const auto written=read.readAll();read.close();
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");auto* banner=window.findChild<QWidget*>("destinationConflictBanner");auto* fileLine=window.findChild<QLabel*>("destinationConfigFileError");QVERIFY(retry&&banner&&fileLine);
  PUTGD_TRY_VERIFY(banner->isVisible()&&retry->isVisible());
  retry->click();
  PUTGD_TRY_VERIFY(fileLine->isVisible()&&fileLine->text().startsWith("Couldn't load the configuration file"));
  PUTGD_VERIFY_STEADY(banner->isVisible()&&fixture.client.held.isEmpty(),800);
  QVERIFY(read.open(QIODevice::ReadOnly));QCOMPARE(read.readAll(),written);
 }
 // #2339: Google Cloud Storage destination form in Destinations: bucket, link modes (public & V4 signed),
 // custom domain example link, storage class, and masked Service Account JSON input without leaking secrets.
 void gcsDestinationFormDrivesCleanlyAndHidesSecrets(){
  QTemporaryDir dir;CredentialStore secrets;GcsProvider gcs(secrets);S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){
   return provider==gcs::providerId?gcs.validateSettings(value):s3.validateSettings(value);
  });
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);
  fixture.setup.setNamedCredentials(gcs::namedCredentials);
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd,QJsonObject& out){
   Error err;
   settings->gcsCommand(cmd,[&out,&err](Error e,QJsonObject r){err=e;out=r;});
   QVERIFY2(!err,qPrintable(err.code+": "+err.message));
  };
  QJsonObject state;
  drive({{"action","add"},{"label","GCS Bucket"}},state);
  QCOMPARE(state["provider"].toString(),QString("gcs"));
  QCOMPARE(state["linkMode"].toString(),QString("public"));
  QCOMPARE(state["storageClass"].toString(),QString("DEFAULT"));

  drive({{"action","set"},{"field","bucket"},{"value","gcs.put.gd"}},state);
  QCOMPARE(state["bucket"].toString(),QString("gcs.put.gd"));
  QCOMPARE(state["exampleLink"].toString(),QString("https://storage.googleapis.com/gcs.put.gd/Screenshot.png"));

  drive({{"action","set"},{"field","publicUrlBase"},{"value","https://gcs.put.gd"}},state);
  QCOMPARE(state["exampleLink"].toString(),QString("https://gcs.put.gd/Screenshot.png"));

  drive({{"action","set"},{"field","linkMode"},{"value","signed"}},state);
  QCOMPARE(state["linkMode"].toString(),QString("signed"));
  QVERIFY(state["exampleLink"].toString().startsWith("https://storage.googleapis.com/gcs.put.gd/Screenshot.png?X-Goog-Algorithm=GOOG4-RSA-SHA256"));

  drive({{"action","set"},{"field","advanced"},{"value","open"}},state);
  QVERIFY(state["advancedOpen"].toBool());
  drive({{"action","set"},{"field","storageClass"},{"value","NEARLINE"}},state);
  QCOMPARE(state["storageClass"].toString(),QString("NEARLINE"));

  // Masked Service Account JSON input never exposes secrets in state or labels.
  auto* jsonInput=window.findChild<QLineEdit*>("gcsServiceAccountJson");
  QVERIFY(jsonInput);
  QCOMPARE(jsonInput->echoMode(),QLineEdit::Password);
 }
 // #2346: Google Drive destination form in Destinations: Cloud drives entry, share/private default toggle,
 // masked OAuth Desktop client JSON input without leaking secrets, and hidden Encrypted links card.
 void gdriveDestinationFormDrivesCleanlyAndHidesSecrets(){
  QTemporaryDir dir;CredentialStore secrets;GDriveProvider gdrive(secrets);S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){
   return provider==gdrive::providerId?gdrive.validateSettings(value):s3.validateSettings(value);
  });
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);
  fixture.setup.setNamedCredentials(gdrive::namedCredentials);
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd,QJsonObject& out){
   Error err;
   settings->gdriveCommand(cmd,[&out,&err](Error e,QJsonObject r){err=e;out=r;});
   QVERIFY2(!err,qPrintable(err.code+": "+err.message));
  };
  QJsonObject state;
  drive({{"action","add"},{"label","My Google Drive"}},state);
  QCOMPARE(state["provider"].toString(),QString("google-drive"));
  QCOMPARE(state["shareByDefault"].toBool(),true);
  QCOMPARE(state["signIn"].toString(),QString("idle"));

  // Toggle default sharing to Keep private (upload only) and back.
  drive({{"action","set"},{"field","shareByDefault"},{"value","false"}},state);
  QCOMPARE(state["shareByDefault"].toBool(),false);
  auto* testBtn=window.findChild<QPushButton*>("testDestination");
  QVERIFY(testBtn);
  QCOMPARE(testBtn->text(),QString("Test upload"));

  drive({{"action","set"},{"field","shareByDefault"},{"value","true"}},state);
  QCOMPARE(state["shareByDefault"].toBool(),true);
  QCOMPARE(testBtn->text(),QString("Test upload and link"));

  // Masked OAuth client JSON input never exposes secrets in state or labels.
  auto* clientInput=window.findChild<QLineEdit*>("gdriveClientJson");
  QVERIFY(clientInput);
  QCOMPARE(clientInput->echoMode(),QLineEdit::Password);

  // Encrypted links card stays hidden for Google Drive.
  auto* encryptSection=window.findChild<QWidget*>("encryptedLinksSection");
  if(encryptSection)QVERIFY(!encryptSection->isVisibleTo(&window));

  // SB6: invalid timeout range and unsupported advanced field are rejected cleanly.
  Error badTimeoutErr;
  settings->gdriveCommand({{"action","set"},{"field","connectTimeoutMs"},{"value","500"}},[&badTimeoutErr](Error e,QJsonObject){badTimeoutErr=e;});
  QCOMPARE(badTimeoutErr.code,QString("invalid_request"));
  Error badAdvErr;
  settings->gdriveCommand({{"action","set"},{"field","advanced"},{"value","open"}},[&badAdvErr](Error e,QJsonObject){badAdvErr=e;});
  QCOMPARE(badAdvErr.code,QString("invalid_request"));

  // SB4: switching to a second Google Drive destination clears the first destination's folders.
  auto* gdrivePanel=window.findChild<GDrivePanel*>("gdriveDestinationEditor");
  QVERIFY(gdrivePanel);
  gdrivePanel->setFolders(QJsonArray{QJsonObject{{"id","fld-acct-a"},{"name","Account A Only"}}});
  QJsonObject state2;
  drive({{"action","add"},{"label","Second Google Drive"}},state2);
  bool leakedFolder=false;
  for(const auto& f:state2["folders"].toArray())
   if(f.toObject()["id"].toString()=="fld-acct-a")leakedFolder=true;
  QVERIFY(!leakedFolder);

  // SB2: MainWindow capture buttons accept explicit publicationMode: "private" for Google Drive.
  auto doc=service.document();
  auto profiles=doc["profiles"].toArray();
  profiles.append(QJsonObject{
   {"id","gd-priv"},{"label","Private Drive"},{"provider","google-drive"},
   {"settings",gdrive::defaults()},
   {"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}},
   {"encrypt",QJsonObject{{"mode","off"}}}});
  doc["profiles"]=profiles;
  auto actions=doc["actions"].toObject();
  auto region=actions["region"].toObject();
  region["destination"]="upload";
  region["profileId"]="gd-priv";
  region["publicationMode"]="private";
  actions["region"]=region;
  doc["actions"]=actions;
  QVERIFY(service.save(doc,service.revision()));
  QVERIFY(waitFor([&]{
   auto* regionBtn=window.findChild<QWidget*>("captureRegionButton");
   return !regionBtn||!regionBtn->property("outputProblem").toString().contains("doesn't support private uploads");
  }));
 }
 // #2359: Dropbox destination form in Destinations: Cloud drives entry, App folder default,
 // share/private default toggle, masked App key override without leaking secrets, and hidden Encrypted links card.
 // Uguu: a self-hosted server with no credentials. The form saves only a usable base address,
 // keeps an unusable one typed with its reason, never shows Credentials, and tests in its Server card.
 void uguuDestinationFormSavesABaseAddressAndShowsNoCredentials(){
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add(uguu::providerId,std::make_shared<UguuProvider>());
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd){QJsonObject out;Error err;settings->uguuCommand(cmd,[&](Error e,QJsonObject r){err=e;out=r;});if(err)QTest::qFail(qPrintable(err.code+": "+err.message),__FILE__,__LINE__);return out;};
  const auto saved=[&]{for(const auto& value:service.document()["profiles"].toArray())if(value.toObject()["provider"]==uguu::providerId)return value.toObject();return QJsonObject{};};
  // Uguu is offered with the other servers people run themselves.
  QString group;for(const auto& type:SettingsWindow::destinationTypes())if(type.id==uguu::providerId)group=type.group;
  QCOMPARE(group,QString("File servers"));
  auto state=drive({{"action","add"},{"label","My Uguu"}});
  QCOMPARE(state["provider"].toString(),QString("uguu"));
  QCOMPARE(state["server"].toString(),QString());
  QCOMPARE(state["credentialsShown"].toBool(true),false);
  QVERIFY(state["testShown"].toBool());
  QVERIFY(state["disclosure"].toString().contains("can't delete")||state["disclosure"].toString().contains("no way for put.gd to delete"));
  QVERIFY(state["testScope"].toString().contains("Nothing is uploaded"));
  PUTGD_TRY_COMPARE(saved()["credentials"].toObject()["mode"].toString(),QString("session"));
  // The test sits in the Server card, not in a hidden Credentials card.
  auto* test=window.findChild<QPushButton*>("testDestination");QVERIFY(test);QVERIFY(test->isVisibleTo(&window));
  auto* section=window.findChild<QWidget*>("uguuServerSection");QVERIFY(section);QVERIFY(section->isAncestorOf(test));
  QCOMPARE(test->text(),QString("Test connection"));
  // A pasted upload address becomes the install's base and is saved.
  state=drive({{"action","set"},{"field","server"},{"value","files.example.com/upload"}});
  QCOMPARE(state["server"].toString(),QString("https://files.example.com"));
  QVERIFY(state["problem"].isNull());
  PUTGD_TRY_COMPARE(saved()["settings"].toObject()["server"].toString(),QString("https://files.example.com"));
  // Plain HTTP to another computer stays typed with its reason until the switch allows it.
  state=drive({{"action","set"},{"field","server"},{"value","http://192.168.1.20:8080"}});
  QVERIFY(!state["problem"].isNull());
  QVERIFY(state["plainHttpShown"].toBool());
  QCOMPARE(state["server"].toString(),QString("https://files.example.com"));
  // Test connection doesn't quietly test the last saved address instead of the one typed.
  state=drive({{"action","test"}});
  QVERIFY(!state["setupRunning"].toBool());
  QVERIFY2(state["status"].toString().contains("http://"),qPrintable(state["status"].toString()));
  state=drive({{"action","set"},{"field","allowInsecureHttp"},{"value","true"}});
  QVERIFY2(state["problem"].isNull(),qPrintable(state["problem"].toString()));
  QCOMPARE(state["server"].toString(),QString("http://192.168.1.20:8080"));
  PUTGD_TRY_VERIFY(saved()["settings"].toObject()["server"]=="http://192.168.1.20:8080"&&saved()["settings"].toObject()["allowInsecureHttp"].toBool());
  // Turning the switch off leaves that address unusable: it stays typed with its reason and
  // isn't kept, so nothing the destination refuses is ever saved; a corrected address saves.
  state=drive({{"action","set"},{"field","allowInsecureHttp"},{"value","false"}});
  QVERIFY(!state["problem"].isNull());
  QCOMPARE(state["typedServer"].toString(),QString("http://192.168.1.20:8080"));
  PUTGD_TRY_VERIFY(saved()["settings"].toObject()["server"]==""&&!saved()["settings"].toObject()["allowInsecureHttp"].toBool());
  state=drive({{"action","set"},{"field","server"},{"value","https://files.example.com"}});
  QVERIFY(state["problem"].isNull());
  PUTGD_TRY_COMPARE(saved()["settings"].toObject()["server"].toString(),QString("https://files.example.com"));
  // The same with something else unusable typed over the saved http:// address.
  // (the switch shows once an http:// address is typed, as a person sees it)
  state=drive({{"action","set"},{"field","server"},{"value","http://192.168.1.20:8080"}});
  state=drive({{"action","set"},{"field","allowInsecureHttp"},{"value","true"}});
  PUTGD_TRY_VERIFY(saved()["settings"].toObject()["server"]=="http://192.168.1.20:8080");
  state=drive({{"action","set"},{"field","server"},{"value","ftp://files.example.com"}});
  QVERIFY(!state["problem"].isNull());
  state=drive({{"action","set"},{"field","allowInsecureHttp"},{"value","false"}});
  PUTGD_TRY_VERIFY(saved()["settings"].toObject()["server"]==""&&!saved()["settings"].toObject()["allowInsecureHttp"].toBool());
  // No credential row, store button or Encrypted links card for a destination that can't use them.
  auto* store=window.findChild<QPushButton*>("storeCredentials");if(store)QVERIFY(!store->isVisibleTo(&window));
  auto* encryptSection=window.findChild<QWidget*>("encryptedLinksSection");if(encryptSection)QVERIFY(!encryptSection->isVisibleTo(&window));
  // Fields it doesn't have are refused, values it can't take too.
  Error refused;settings->uguuCommand({{"action","set"},{"field","userhash"},{"value","x"}},[&](Error e,QJsonObject){refused=e;});
  QCOMPARE(refused.code,QString("invalid_request"));
  settings->uguuCommand({{"action","set"},{"field","allowInsecureHttp"},{"value","maybe"}},[&](Error e,QJsonObject){refused=e;});
  QCOMPARE(refused.code,QString("invalid_request"));
 }
 void dropboxDestinationFormDrivesCleanlyAndHidesSecrets(){
  QTemporaryDir dir;CredentialStore secrets;DropboxProvider dropbox(secrets);S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){
   return provider==dropbox::providerId?dropbox.validateSettings(value):s3.validateSettings(value);
  });
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);
  fixture.setup.setNamedCredentials(dropbox::namedCredentials);
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd,QJsonObject& out){
   Error err;
   settings->dropboxCommand(cmd,[&out,&err](Error e,QJsonObject r){err=e;out=r;});
   QVERIFY2(!err,qPrintable(err.code+": "+err.message));
  };
  QJsonObject state;
  drive({{"action","add"},{"label","My Dropbox"}},state);
  QCOMPARE(state["provider"].toString(),QString("dropbox"));
  QCOMPARE(state["folderPath"].toString(),QString(""));
  QCOMPARE(state["folderDisplay"].toString(),QString("App folder (/Apps/put.gd)"));
  QCOMPARE(state["shareByDefault"].toBool(),true);
  QCOMPARE(state["signIn"].toString(),QString("idle"));

  // Toggle default sharing to Keep private (upload only) and back.
  drive({{"action","set"},{"field","shareByDefault"},{"value","false"}},state);
  QCOMPARE(state["shareByDefault"].toBool(),false);
  auto* testBtn=window.findChild<QPushButton*>("testDestination");
  QVERIFY(testBtn);
  QCOMPARE(testBtn->text(),QString("Test upload"));

  drive({{"action","set"},{"field","shareByDefault"},{"value","true"}},state);
  QCOMPARE(state["shareByDefault"].toBool(),true);
  QCOMPARE(testBtn->text(),QString("Test upload and link"));

  // Masked App key input never exposes secrets in state or labels.
  auto* appKeyInput=window.findChild<QLineEdit*>("dropboxAppKey");
  QVERIFY(appKeyInput);
  QCOMPARE(appKeyInput->echoMode(),QLineEdit::Password);

  // Encrypted links card stays hidden for Dropbox.
  auto* encryptSection=window.findChild<QWidget*>("encryptedLinksSection");
  if(encryptSection)QVERIFY(!encryptSection->isVisibleTo(&window));

  // Invalid timeout range and unsupported fields are rejected cleanly.
  Error badTimeoutErr;
  settings->dropboxCommand({{"action","set"},{"field","connectTimeoutMs"},{"value","500"}},[&badTimeoutErr](Error e,QJsonObject){badTimeoutErr=e;});
  QCOMPARE(badTimeoutErr.code,QString("invalid_request"));
  Error badFieldErr;
  settings->dropboxCommand({{"action","set"},{"field","appKey"},{"value","secret"}},[&badFieldErr](Error e,QJsonObject){badFieldErr=e;});
  QCOMPARE(badFieldErr.code,QString("invalid_request"));

  // Switching to a second Dropbox destination clears the first destination's folders.
  auto* dropboxPanel=window.findChild<DropboxPanel*>("dropboxDestinationEditor");
  QVERIFY(dropboxPanel);
  dropboxPanel->setFolders(QJsonArray{QJsonObject{{"path","/AccountA"},{"name","AccountA"}}});
  QJsonObject state2;
  drive({{"action","add"},{"label","Second Dropbox"}},state2);
  bool leakedFolder=false;
  for(const auto& f:state2["folders"].toArray())
   if(f.toObject()["path"].toString()=="/AccountA")leakedFolder=true;
  QVERIFY(!leakedFolder);

  // Stored OAuth session without saved account metadata still presents as signed in (U3).
  dropboxPanel->setStored(false,true,true);
  const auto recovered=dropboxPanel->state();
  QCOMPARE(recovered["sessionStored"].toBool(),true);
  QCOMPARE(recovered["account"].toString(),QString("Signed in"));
  QCOMPARE(recovered["actions"].toObject()["signOut"].toBool(),true);
  QCOMPARE(recovered["actions"].toObject()["refreshFolders"].toBool(),true);
  dropboxPanel->setStored(false,false,true);

  // MainWindow capture buttons accept explicit publicationMode: "private" for Dropbox.
  auto doc=service.document();
  auto profiles=doc["profiles"].toArray();
  profiles.append(QJsonObject{
   {"id","dbx-priv"},{"label","Private Dropbox"},{"provider","dropbox"},
   {"settings",dropbox::defaults()},
   {"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}},
   {"encrypt",QJsonObject{{"mode","off"}}}});
  doc["profiles"]=profiles;
  auto actions=doc["actions"].toObject();
  auto region=actions["region"].toObject();
  region["destination"]="upload";
  region["profileId"]="dbx-priv";
  region["publicationMode"]="private";
  actions["region"]=region;
  doc["actions"]=actions;
  QVERIFY(service.save(doc,service.revision()));
  QVERIFY(waitFor([&]{
   auto* regionBtn=window.findChild<QWidget*>("captureRegionButton");
   return !regionBtn||!regionBtn->property("outputProblem").toString().contains("doesn't support private uploads");
  }));
 }
 // Catbox and Litterbox: public file hosts the user doesn't control. Each panel says so first;
 // Catbox's Credentials (its userhash) show only for uploads with a userhash; the test uploads
 // nothing; neither offers Encrypted links; and no userhash leaves the window.
 void catboxAndLitterboxFormsDiscloseAndKeepTheUserhashInside(){
  QTemporaryDir dir;CredentialStore secrets;CatboxProvider catboxHost(secrets,catbox::catboxId),litterboxHost(secrets,catbox::litterboxId);S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){
   return provider==catbox::catboxId?catboxHost.validateSettings(value):provider==catbox::litterboxId?litterboxHost.validateSettings(value):s3.validateSettings(value);
  });
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);
  fixture.setup.setNamedCredentials(catbox::namedCredentials);
  // The helper's answer to Test connection, as putgd-catbox-worker gives it: the host answered, nothing was uploaded.
  fixture.setup.setProviderSetup([](const QString& kind,const Destination& destination,const QJsonObject&,JsonReply reply,std::function<void(QJsonObject)>){
   if(kind!="testDestination"){reply({"setup_unsupported","Not in this test",{}},{});return;}
   reply({},{{"service",catbox::serviceName(destination.providerId)},{"reachable",true},{"uploaded",false},{"userhash","anonymous"}});});
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd,QJsonObject& out){
   Error err;settings->catboxCommand(cmd,[&out,&err](Error e,QJsonObject r){err=e;out=r;});
   QVERIFY2(!err,qPrintable(err.code+": "+err.message));
  };
  // Add destination lists both under Public file hosts, after the user's own storage.
  auto* addMenu=window.findChild<QMenu*>("destinationAddMenu");QVERIFY(addMenu);
  QStringList seen;bool inHosts=false;
  for(auto* action:addMenu->actions()){if(action->isSeparator()){inHosts=action->text()=="Public file hosts";continue;}if(inHosts)seen<<action->objectName();}
  QCOMPARE(seen,QStringList({"addCatbox","addLitterbox"}));
  QJsonObject state;
  drive({{"action","add"},{"label","Catbox"}},state);
  QCOMPARE(state["provider"].toString(),QString("catbox"));
  QCOMPARE(state["uploads"].toString(),QString("anonymous"));
  QVERIFY(state["disclosure"].toString().startsWith("Public third-party host you don't control"));
  QCOMPARE(state["credentialsShown"].toBool(true),false);
  auto* disclosure=window.findChild<QWidget*>("catboxDisclosure");QVERIFY(disclosure&&disclosure->isVisibleTo(&window));
  auto* test=window.findChild<QPushButton*>("testDestination");QVERIFY(test);
  PUTGD_TRY_VERIFY(test->isVisibleTo(&window));
  QCOMPARE(test->text(),QString("Test connection"));
  QVERIFY(window.findChild<QLabel*>("destinationTestScope")->text().contains("Nothing is uploaded"));
  // The test sits in the Uploads card while Credentials is hidden.
  // Only Catbox's own card shows, heading and all: no Litterbox Expiry heading above or below it.
  const auto headingShown=[&](const QString& text){for(auto* label:window.findChild<CatboxPanel*>("catboxDestinationEditor")->findChildren<QLabel*>())if(label->text()==text&&label->isVisibleTo(&window))return true;return false;};
  QVERIFY(headingShown("Uploads"));QVERIFY(!headingShown("Expiry"));
  // Each choice is one compact row (title and one line of explanation), as Proton's are.
  auto* anonymousRow=window.findChild<QRadioButton*>("catboxAnonymous")->parentWidget();
  PUTGD_TRY_VERIFY2(anonymousRow->height()<100,qPrintable(QString::number(anonymousRow->height())));
  // An explanation that wrapped while the window was narrow goes back to its lines when the
  // window widens again, instead of keeping the narrow height (#2403).
  auto* userhashRow=window.findChild<QRadioButton*>("catboxUseUserhash")->parentWidget();
  const QSize wide=window.size();const int wideHeight=userhashRow->height();
  window.resize(window.minimumWidth(),wide.height());
  PUTGD_TRY_VERIFY2(userhashRow->height()>wideHeight,qPrintable(QString("narrow %1, wide %2").arg(userhashRow->height()).arg(wideHeight)));
  window.resize(wide);
  PUTGD_TRY_COMPARE(userhashRow->height(),wideHeight);
  auto* uploads=window.findChild<QWidget*>("catboxUploadsSection");QVERIFY(uploads);
  QVERIFY(uploads->isAncestorOf(window.findChild<QWidget*>("destinationTestSection")));
  auto* encryptSection=window.findChild<QWidget*>("encryptedLinksSection");
  if(encryptSection)QVERIFY(!encryptSection->isVisibleTo(&window));
  PUTGD_TRY_VERIFY([&]{for(const auto& v:service.document()["profiles"].toArray())if(v.toObject()["provider"]=="catbox")return true;return false;}());
  // Its success says what it checked, never that an upload or link worked.
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave());
  drive({{"action","test"}},state);
  PUTGD_TRY_VERIFY([&]{QJsonObject s;drive({{"action","inspect"}},s);return s["status"].toString().contains("Connection successful. Catbox answers.");}());
  {QJsonObject s;drive({{"action","inspect"}},s);QVERIFY2(s["status"].toString().contains("Nothing was uploaded")&&!s["status"].toString().contains("upload and link work"),qPrintable(s["status"].toString()));}
  // With a userhash: Credentials shows its masked row, and nothing typed leaves the window.
  drive({{"action","set"},{"field","uploads"},{"value","userhash"}},state);
  QCOMPARE(state["uploads"].toString(),QString("userhash"));
  PUTGD_TRY_VERIFY([&]{QJsonObject s;drive({{"action","inspect"}},s);return s["credentialsShown"].toBool();}());
  PUTGD_TRY_VERIFY([&]{for(const auto& v:service.document()["profiles"].toArray())if(v.toObject()["provider"]=="catbox")return v.toObject()["settings"].toObject()["useUserhash"].toBool();return false;}());
  auto* input=window.findChild<QLineEdit*>("catboxUserhash");QVERIFY(input&&input->isVisibleTo(&window));
  QCOMPARE(input->echoMode(),QLineEdit::Password);
  QVERIFY(window.findChild<QWidget*>("credentialsEditor")->isAncestorOf(window.findChild<QWidget*>("destinationTestSection")));
  input->setText("not a userhash!");
  drive({{"action","inspect"}},state);
  QCOMPARE(state["userhashInputValid"].toBool(true),false);
  QVERIFY(!state["userhashProblem"].toString().isEmpty());
  const QString typed="SyntheticUserhash0123456789";
  input->setText(typed);
  drive({{"action","inspect"}},state);
  QVERIFY(state["hasUserhashInput"].toBool());
  QVERIFY(state["userhashInputValid"].toBool());
  QVERIFY(!QJsonDocument(state).toJson().contains(typed.toUtf8()));
  QVERIFY(!QJsonDocument(settings->saveViewState()).toJson().contains(typed.toUtf8()));
  QVERIFY(!QJsonDocument(service.document()).toJson().contains(typed.toUtf8()));
  // A userhash never travels through the command, and a Catbox can't be given an expiry.
  Error refused;settings->catboxCommand({{"action","set"},{"field","expiry"},{"value","1h"}},[&refused](Error e,QJsonObject){refused=e;});
  QCOMPARE(refused.code,QString("invalid_request"));
  // Litterbox: its disclosure, the expiry choice (24 hours by default), and no Credentials at all.
  drive({{"action","add"},{"label","Litterbox"},{"provider","litterbox"}},state);
  QCOMPARE(state["provider"].toString(),QString("litterbox"));
  QCOMPARE(state["expiry"].toString(),QString("24h"));
  QVERIFY(state["disclosure"].toString().startsWith("Temporary anonymous public host you don't control"));
  QCOMPARE(state["credentialsShown"].toBool(true),false);
  QVERIFY(!state.contains("uploads"));
  auto* expiry=window.findChild<QComboBox*>("litterboxExpiry");QVERIFY(expiry&&expiry->isVisibleTo(&window));
  QVERIFY(headingShown("Expiry"));QVERIFY(!headingShown("Uploads"));
  QCOMPARE(expiry->currentText(),QString("24 hours"));
  QCOMPARE(expiry->count(),4);
  QVERIFY(window.findChild<QWidget*>("litterboxExpirySection")->isAncestorOf(window.findChild<QWidget*>("destinationTestSection")));
  drive({{"action","set"},{"field","expiry"},{"value","1h"}},state);
  QCOMPARE(state["expiry"].toString(),QString("1h"));
  PUTGD_TRY_VERIFY([&]{for(const auto& v:service.document()["profiles"].toArray())if(v.toObject()["provider"]=="litterbox")return v.toObject()["settings"].toObject()["expiry"].toString()=="1h";return false;}());
  // The saved Litterbox keeps no credential reference.
  for(const auto& v:service.document()["profiles"].toArray())if(v.toObject()["provider"]=="litterbox")QCOMPARE(v.toObject()["credentials"].toObject()["mode"].toString(),QString("session"));
  settings->catboxCommand({{"action","set"},{"field","uploads"},{"value","userhash"}},[&refused](Error e,QJsonObject){refused=e;});
  QCOMPARE(refused.code,QString("invalid_request"));
  if(encryptSection)QVERIFY(!encryptSection->isVisibleTo(&window));
 }
 // Imgur: what it takes, its account and browser fields saved as edited, Check browser and Sign in
 // as the helper answers them, and "Other uploads go to" offering only destinations that take every
 // type, with the line that says where other uploads go or that they're off. An image host's row
 // carries the Images only chip, and the clipboard row says (images only) until a link is set.
 void imgurFormRoundTripsAndOtherUploadsOffersOnlyEligibleDestinations(){
  QTemporaryDir dir;CredentialStore secrets;ImgurProvider imgurHost;S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){
   return provider==imgur::providerId?imgurHost.validateSettings(value):s3.validateSettings(value);
  });
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);
  const QJsonObject chromium{{"name","chromium"},{"path","/usr/bin/chromium"},{"kind","chromium"},{"snap",""}};
  const QJsonObject firefox{{"name","firefox"},{"path","/usr/bin/firefox"},{"kind","firefox"},{"snap",""}};
  // The helper's answers, as putgd-imgur-worker gives them.
  fixture.setup.setProviderSetup([&](const QString& kind,const Destination&,const QJsonObject&,JsonReply reply,std::function<void(QJsonObject)>){
   if(kind=="inspectAccount"){reply({},{{"uploaded",false},{"pageReady",true},{"signedIn",false},{"browser",chromium},{"browsers",QJsonArray{chromium,firefox}}});return;}
   if(kind=="connectAccount"){reply({},{{"signedIn",true}});return;}
   if(kind=="signOut"){reply({},{{"signedIn",false},{"profileRemoved",true}});return;}
   reply({"setup_unsupported","Not in this test",{}},{});});
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd){QJsonObject out;Error err;settings->imgurCommand(cmd,[&](Error e,QJsonObject r){err=e;out=r;});if(err)QTest::qFail(qPrintable(err.code+": "+err.message),__FILE__,__LINE__);return out;};
  const auto saved=[&](const QString& label){for(const auto& value:service.document()["profiles"].toArray())if(value.toObject()["label"]==label)return value.toObject();return QJsonObject{};};
  // Add destination lists Imgur alone under Image hosts.
  auto* addMenu=window.findChild<QMenu*>("destinationAddMenu");QVERIFY(addMenu);
  // Found by type and object name, never by the section's words: Imgur is alone in its group, and the
  // menu gives it its own section.
  QString group;for(const auto& type:SettingsWindow::destinationTypes())if(type.id==imgur::providerId)group=type.group;
  QStringList peers;for(const auto& type:SettingsWindow::destinationTypes())if(type.group==group)peers<<type.id;
  QVERIFY(!group.isEmpty());QCOMPARE(peers,QStringList({imgur::providerId}));
  const auto actions=addMenu->actions();int at=-1;for(int i=0;i<actions.size();++i)if(actions[i]->objectName()=="addImgur")at=i;
  QVERIFY(at>0);QVERIFY(actions[at-1]->isSeparator());QVERIFY(at+1==actions.size()||actions[at+1]->isSeparator());
  auto state=drive({{"action","add"},{"label","Pics"}});
  QCOMPARE(state["provider"].toString(),QString("imgur"));
  QCOMPARE(state["account"].toString(),QString("anonymous"));
  QCOMPARE(state["browser"].toString(),QString("auto"));
  QCOMPARE(state["scope"].toString(),QString("Takes PNG, JPEG and GIF images: up to 20 MB (GIFs 200 MB) anonymously, 50 MB (GIFs 400 MB) signed in."));
  QCOMPARE(state["removalNote"].toString(),QString("Imgur may remove anonymous images. Sign in to keep them."));
  // The warning leads the panel, above what Imgur takes and the Account card, and screen readers get it whole.
  QCOMPARE(state["apiNoteTitle"].toString(),QString("Imgur may stop working without notice"));
  QVERIFY(state["apiNote"].toString().startsWith("Imgur doesn't give apps like put.gd access to its upload API"));
  {auto* warning=window.findChild<QWidget*>("imgurReliabilityWarning");QVERIFY(warning);QVERIFY(warning->isVisibleTo(&window));
   QCOMPARE(warning->accessibleName(),state["apiNoteTitle"].toString());QCOMPARE(warning->accessibleDescription(),state["apiNote"].toString());
   auto* panel=window.findChild<QWidget*>("imgurDestinationEditor");auto* account=window.findChild<QWidget*>("imgurAccountSection");
   QVERIFY(warning->mapTo(panel,QPoint()).y()<window.findChild<QWidget*>("imgurScope")->mapTo(panel,QPoint()).y());
   QVERIFY(warning->mapTo(panel,QPoint()).y()<account->mapTo(panel,QPoint()).y());
   // Said once: the card with the checks no longer repeats it.
   for(auto* label:window.findChild<QWidget*>("imgurPageSection")->findChildren<QLabel*>())QVERIFY(!label->text().contains("upload API"));}
  QVERIFY(state["humanCheckNote"].toString().startsWith("If Imgur asks to check that a person is uploading"));
  QVERIFY(window.findChild<QLabel*>("imgurHumanCheckNote")->isVisibleTo(&window));
  PUTGD_TRY_COMPARE(saved("Pics")["credentials"].toObject()["mode"].toString(),QString("session"));
  // The test sits in Check and test, and says what it does. Imgur can't serve encrypted links, so that card stays away.
  {auto* encryptSection=window.findChild<QWidget*>("encryptedLinksSection");if(encryptSection)PUTGD_TRY_VERIFY(!encryptSection->isVisibleTo(&window));}
  auto* test=window.findChild<QPushButton*>("testDestination");QVERIFY(test);PUTGD_TRY_VERIFY(test->isVisibleTo(&window));
  QCOMPARE(test->text(),QString("Test upload and link"));
  QVERIFY(window.findChild<QWidget*>("imgurPageSection")->isAncestorOf(test));
  QCOMPARE(window.findChild<QLabel*>("destinationTestScope")->text(),QString("Uploads a small test image, fetches it back by its link, then deletes it and its album."));
  auto* credentials=window.findChild<QWidget*>("credentialsEditor");if(credentials)QVERIFY(!credentials->isVisibleTo(&window));
  // Each account choice is one compact row, as Catbox's are.
  auto* anonymousRow=window.findChild<QRadioButton*>("imgurAnonymous")->parentWidget();
  PUTGD_TRY_VERIFY2(anonymousRow->height()<100,qPrintable(QString::number(anonymousRow->height())));
  // Check browser lists what it found, Automatic first, and says what the page showed.
  state=drive({{"action","check"}});
  PUTGD_TRY_VERIFY([&]{const auto s=drive({{"action","inspect"}});return s["busy"]=="none"&&s["browsers"].toArray().size()==2;}());
  state=drive({{"action","inspect"}});
  QCOMPARE(state["checkResult"].toString(),QString("Uses Chromium, the first supported browser found. Imgur's upload page opened, not signed in. Nothing was uploaded."));
  QCOMPARE(state["signIn"].toString(),QString("signedOut"));
  auto* browser=window.findChild<QComboBox*>("imgurBrowser");QVERIFY(browser);
  QCOMPARE(browser->itemText(0),QString("Automatic"));QCOMPARE(browser->count(),3);QCOMPARE(browser->itemText(2),QString("Firefox"));
  // Fields round-trip: account, a found browser, its program, and back.
  state=drive({{"action","set"},{"field","account"},{"value","signedIn"}});
  QCOMPARE(state["account"].toString(),QString("signedIn"));
  QVERIFY(state["signInNote"].toString().contains("striped address bar"));
  QVERIFY(!state.contains("removalNote"));
  PUTGD_TRY_COMPARE(saved("Pics")["settings"].toObject()["account"].toString(),QString("signedIn"));
  state=drive({{"action","set"},{"field","browser"},{"value","firefox"}});
  QCOMPARE(state["browserChoice"].toString(),QString("Firefox"));
  PUTGD_TRY_COMPARE(saved("Pics")["settings"].toObject()["browser"].toString(),QString("firefox"));
  PUTGD_TRY_COMPARE(saved("Pics")["settings"].toObject()["browserPath"].toString(),QString("/usr/bin/firefox"));
  // A program put.gd can't use stays typed with its reason; the saved one is kept.
  state=drive({{"action","set"},{"field","browserPath"},{"value","relative/firefox"}});
  QVERIFY(!state["browserPathProblem"].toString().isEmpty());
  QCOMPARE(saved("Pics")["settings"].toObject()["browserPath"].toString(),QString("/usr/bin/firefox"));
  state=drive({{"action","set"},{"field","browser"},{"value","auto"}});
  PUTGD_TRY_COMPARE(saved("Pics")["settings"].toObject()["browser"].toString(),QString("auto"));
  PUTGD_TRY_COMPARE(saved("Pics")["settings"].toObject()["browserPath"].toString(),QString());
  // Sign in and Sign out answer with the state line; nothing about the sign-in is saved.
  drive({{"action","signIn"}});
  PUTGD_TRY_VERIFY([&]{return drive({{"action","inspect"}})["signInText"].toString()=="Signed in";}());
  drive({{"action","signOut"}});
  PUTGD_TRY_VERIFY([&]{return drive({{"action","inspect"}})["signInText"].toString()=="Not signed in";}());
  QVERIFY(!QJsonDocument(saved("Pics")).toJson().contains("signedIn\":true"));
  // A second image host: neither is offered to the other, only the destination that takes every type.
  drive({{"action","add"},{"label","Snaps"}});
  PUTGD_TRY_VERIFY(!saved("Snaps").isEmpty());
  state=drive({{"action","inspect"}});
  auto other=state["otherUploads"].toObject();
  QVERIFY(other["shown"].toBool());
  QCOMPARE(other["choices"].toArray().size(),1);
  QCOMPARE(other["choices"].toArray().first().toObject()["profileId"].toString(),QString("development-s3"));
  QVERIFY(other["otherUploads"].isNull());
  QCOMPARE(other["line"].toString(),QString("Snaps takes PNG, JPEG and GIF files only. An upload holding anything else, or copied text, doesn't start. Encrypted links and albums don't upload either."));
  auto* picker=window.findChild<QComboBox*>("otherUploads");QVERIFY(picker&&picker->isVisibleTo(&window));
  QVERIFY(window.findChild<QWidget*>("imgurDestinationEditor")->isAncestorOf(picker));
  QCOMPARE(picker->itemText(0),QString("Don't upload"));QCOMPARE(picker->itemText(picker->count()-1),QString("Add destination…"));QCOMPARE(picker->accessibleName(),QString("Other uploads go to"));
  // Linking saves profiles[].otherUploads and changes the help; Don't upload removes it again.
  state=drive({{"action","setOtherUploads"},{"otherUploads","development-s3"}});
  {const auto help=state["otherUploads"].toObject()["line"].toString();
   QVERIFY2(help.startsWith("Copied text and files Snaps doesn't take, such as WebP or video recordings, go to put.gd development destination without asking. ")&&help.endsWith(" Limits on put.gd development destination still apply, and images too large for Snaps aren't sent elsewhere."),qPrintable(help));}
  PUTGD_TRY_COMPARE(saved("Snaps")["otherUploads"].toString(),QString("development-s3"));
  // The linked S3 destination still takes Pics' other uploads; a linked image host is never offered.
  state=drive({{"action","inspect"},{"profileId",saved("Pics")["id"].toString()}});
  QCOMPARE(state["otherUploads"].toObject()["choices"].toArray().size(),1);
  // Only image hosts carry the chip.
  auto* list=window.findChild<QListWidget*>("destinationList");QVERIFY(list);
  QStringList chips;for(int i=0;i<list->count();++i)chips<<list->item(i)->data(Qt::AccessibleDescriptionRole).toString();
  QCOMPARE(chips,QStringList({QString(),"Images only","Images only"}));
  drive({{"action","setOtherUploads"},{"profileId",saved("Snaps")["id"].toString()},{"otherUploads",""}});
  PUTGD_TRY_VERIFY(!saved("Snaps").contains("otherUploads"));
  Error refused;settings->imgurCommand({{"action","setOtherUploads"},{"otherUploads",saved("Pics")["id"].toString()}},[&refused](Error e,QJsonObject){refused=e;});
  QCOMPARE(refused.code,QString("invalid_request"));
  // The clipboard row: an image host with nowhere for other uploads takes images only.
  auto* capture=window.findChild<QComboBox*>("defaultCaptureDestination");QVERIFY(capture);
  const int snaps=capture->findData(saved("Snaps")["id"].toString());QVERIFY(snaps>=0);
  capture->setCurrentIndex(snaps);emit capture->activated(snaps);
  auto* clipboard=window.findChild<QLabel*>("captureSummaryClipboard");QVERIFY(clipboard);
  PUTGD_TRY_VERIFY(clipboard->text().endsWith("(images only)"));
  drive({{"action","setOtherUploads"},{"profileId",saved("Snaps")["id"].toString()},{"otherUploads","development-s3"}});
  PUTGD_TRY_VERIFY(!clipboard->text().contains("images only"));
 }

 // The Other uploads help in the council's words (2026-12-08), built from the real acceptedTypes and
 // the linked destination's encrypted links and albums.
 void otherUploadsHelpFollowsTypesAndLinkedCapabilities(){
  OtherUploadsCard card;
  card.build([](QFormLayout* form,const QString& label,QWidget* control,const QString&){auto* row=new QWidget;auto* column=new QVBoxLayout(row);column->addWidget(control);form->addRow(label,row);return row;});
  const QStringList imgurTypes{"png","apng","jpg","jpeg","gif"};const auto known=destinationrules::imageTypes();
  QCOMPARE(destinationrules::typePhrase(imgurTypes),QString("PNG, JPEG and GIF"));
  const QList<OtherUploadsCard::Choice> files{{"files","Files",true,true}};
  card.setChoices("Imgur",imgurTypes,files,{});
  QCOMPARE(card.line(),QString("Imgur takes PNG, JPEG and GIF files only. An upload holding anything else, or copied text, doesn't start. Encrypted links and albums don't upload either."));
  card.setChoices("Imgur",imgurTypes,files,"files");
  const auto linked=card.line();
  QCOMPARE(linked,QString("Copied text and files Imgur doesn't take, such as WebP or video recordings, go to Files without asking. So do encrypted links and albums. Limits on Files still apply, and images too large for Imgur aren't sent elsewhere."));
  QVERIFY(linked.split(' ',Qt::SkipEmptyParts).size()<=40);
  card.setChoices("Imgur",imgurTypes,{{"files","Files",false,false}},"files");
  QVERIFY(card.line().contains(" Encrypted links and albums don't upload. "));
  card.setChoices("Imgur",imgurTypes,{{"files","Files",true,false}},"files");
  QVERIFY(card.line().contains(" So do encrypted links, but not albums. "));
  card.setChoices("Imgur",imgurTypes,{{"files","Files",false,true}},"files");
  QVERIFY(card.line().contains(" So do albums, but not encrypted links. "));
  // Every image type put.gd knows: "takes images only", and only video recordings as the example.
  card.setChoices("Shots",known,files,{});
  QVERIFY(card.line().startsWith("Shots takes images only. "));
  // Chosen from the types, not the phrase: every image type plus one more still reads "images only",
  // and one image type short names the types.
  {auto more=known;more.append("mp4");card.setChoices("Shots",more,files,{});QVERIFY(card.line().startsWith("Shots takes images only. "));
   auto fewer=known;fewer.removeAll("svg");card.setChoices("Shots",fewer,files,{});QVERIFY2(card.line().startsWith("Shots takes ")&&card.line().contains(" files only. "),qPrintable(card.line()));}
  card.setChoices("Shots",known,files,"files");
  QVERIFY(card.line().startsWith("Copied text and files Shots doesn't take, such as video recordings, go to Files without asking."));
  // A link that isn't offered shows as Don't upload; choosing one that isn't offered changes nothing.
  card.setChoices("Imgur",imgurTypes,files,"gone");
  QCOMPARE(card.current(),QString());QVERIFY(!card.choose("gone"));QCOMPARE(card.picker()->currentText(),QString("Don't upload"));
 }

 // Check browser says which browser it used and why: the desktop's default, a default put.gd can't drive, or none set.
 void imgurCheckBrowserNamesTheBrowserAndWhy(){
  const QJsonObject firefox{{"name","firefox"},{"path","/usr/bin/firefox"},{"kind","firefox"},{"snap",""},{"default",true}};
  const QJsonObject chromium{{"name","chromium"},{"path","/usr/bin/chromium"},{"kind","chromium"},{"snap",""}};
  QCOMPARE(ImgurPanel::browserChoiceText({{"browser",firefox},{"defaultBrowser",QJsonObject{{"desktopId","firefox.desktop"},{"name","Firefox"},{"usable",true}}}}),QString("Uses Firefox, your default browser."));
  QCOMPARE(ImgurPanel::browserChoiceText({{"browser",chromium},{"defaultBrowser",QJsonObject{{"desktopId","org.gnome.Epiphany.desktop"},{"name","Web"},{"usable",false}}}}),QString("Uses Chromium. Your default browser, Web, isn't one put.gd can drive."));
  QCOMPARE(ImgurPanel::browserChoiceText({{"browser",chromium}}),QString("Uses Chromium, the first supported browser found."));
 }

 // Add destination… links the new destination by saving only the host's otherUploads: a change made to
 // the host outside the window, landing as the add is accepted and before the form catches up (its
 // name here), is kept, never overwritten by the form's copy.
 void otherUploadsAddLinksOnlyTheHostField(){
  QTemporaryDir dir;CredentialStore secrets;ImgurProvider imgurHost;S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){return provider==imgur::providerId?imgurHost.validateSettings(value):s3.validateSettings(value);});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);
  QString host,added;bool renamed=false;
  // Connected before the window's own handler: it runs first on each accepted save.
  QObject::connect(&fixture.session,&UiSession::accepted,&fixture.session,[&]{
   if(renamed||added.isEmpty())return;bool has=false;for(const auto& v:service.document()["profiles"].toArray())has|=v.toObject()["id"]==added;if(!has)return;
   renamed=true;auto doc=service.document();auto profiles=doc["profiles"].toArray();for(int i=0;i<profiles.size();++i){auto p=profiles[i].toObject();if(p["id"]==host){p["label"]="Renamed elsewhere";profiles[i]=p;}}doc["profiles"]=profiles;QVERIFY(service.save(doc,service.revision()));fixture.session.invalidate();});
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd){QJsonObject out;Error err;settings->imgurCommand(cmd,[&](Error e,QJsonObject r){err=e;out=r;});if(err)QTest::qFail(qPrintable(err.code+": "+err.message),__FILE__,__LINE__);return out;};
  const auto saved=[&](const QString& id){for(const auto& value:service.document()["profiles"].toArray())if(value.toObject()["id"]==id)return value.toObject();return QJsonObject{};};
  host=drive({{"action","add"},{"label","Snaps"}})["profileId"].toString();
  PUTGD_TRY_VERIFY(!saved(host).isEmpty()&&settings->flushAutosave());
  added=drive({{"action","addOtherUploads"},{"provider","s3"},{"label","Backup"},{"profileId",host}})["profileId"].toString();
  QVERIFY(!added.isEmpty());
  // Linked once the new destination is saved, which takes a bucket.
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");QVERIFY(bucket);bucket->setText("backup-captures");emit bucket->editingFinished();
  // The write elsewhere stops saving until Retry saving, as for any edit; the link then lands alone.
  PUTGD_TRY_VERIFY(renamed);
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");QVERIFY(retry);
  PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_COMPARE(saved(host)["otherUploads"].toString(),added);
  PUTGD_TRY_VERIFY(settings->flushAutosave());
  QCOMPARE(saved(host)["label"].toString(),QString("Renamed elsewhere"));
 }
 // A sign-in or check belongs to the browser it ran with: changing the browser, account or program
 // starts over at "Not checked yet", and a check that ends after such a change doesn't speak for it.
 void imgurBrowserChangeForgetsSignInAndStaleChecks(){
  QTemporaryDir dir;CredentialStore secrets;ImgurProvider imgurHost;S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){return provider==imgur::providerId?imgurHost.validateSettings(value):s3.validateSettings(value);});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);
  const QJsonObject chromium{{"name","chromium"},{"path","/usr/bin/chromium"},{"kind","chromium"},{"snap",""}};
  const QJsonObject firefox{{"name","firefox"},{"path","/usr/bin/firefox"},{"kind","firefox"},{"snap",""}};
  JsonReply heldCheck;int checks=0;
  fixture.setup.setProviderSetup([&](const QString& kind,const Destination&,const QJsonObject&,JsonReply reply,std::function<void(QJsonObject)>){
   if(kind=="connectAccount"){reply({},{{"signedIn",true}});return;}
   if(kind=="inspectAccount"){if(++checks==2){heldCheck=reply;return;}reply({},{{"pageReady",true},{"signedIn",true},{"browser",chromium},{"browsers",QJsonArray{chromium,firefox}}});return;}
   reply({"setup_unsupported","Not in this test",{}},{});});
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* settings=window.settings();QVERIFY(settings);
  const auto drive=[&](const QJsonObject& cmd){QJsonObject out;Error err;settings->imgurCommand(cmd,[&](Error e,QJsonObject r){err=e;out=r;});if(err)QTest::qFail(qPrintable(err.code+": "+err.message),__FILE__,__LINE__);return out;};
  const QString unchecked("Not checked yet. Select Check browser to see.");
  drive({{"action","add"},{"label","Snaps"}});
  drive({{"action","set"},{"field","account"},{"value","signedIn"}});
  PUTGD_TRY_VERIFY(settings->flushAutosave());
  // The first check lists the browsers found.
  drive({{"action","check"}});
  PUTGD_TRY_VERIFY(drive({{"action","inspect"}})["browsers"].toArray().size()==2);
  drive({{"action","signIn"}});
  PUTGD_TRY_VERIFY(drive({{"action","inspect"}})["signInText"].toString()=="Signed in");
  // Another browser: its own profile, not signed in as far as anyone knows.
  auto state=drive({{"action","set"},{"field","browser"},{"value","firefox"}});
  QCOMPARE(state["signInText"].toString(),unchecked);QVERIFY(!state.contains("checkResult"));
  PUTGD_TRY_VERIFY(settings->flushAutosave());
  // A check started before the browser changes back answers for the earlier browser: dropped.
  drive({{"action","check"}});
  PUTGD_TRY_VERIFY(bool(heldCheck));
  // Saves wait for the running step; the form already holds the new browser.
  drive({{"action","set"},{"field","browser"},{"value","auto"}});
  heldCheck({},{{"pageReady",true},{"signedIn",true},{"browser",firefox},{"browsers",QJsonArray{chromium,firefox}}});
  PUTGD_TRY_VERIFY(drive({{"action","inspect"}})["busy"].toString()=="none"&&!drive({{"action","inspect"}})["setupRunning"].toBool());
  state=drive({{"action","inspect"}});
  QCOMPARE(state["signInText"].toString(),unchecked);QVERIFY(!state.contains("checkResult"));
  // The account switch forgets too.
  PUTGD_TRY_VERIFY(settings->flushAutosave());
  drive({{"action","check"}});
  PUTGD_TRY_VERIFY(drive({{"action","inspect"}})["signInText"].toString()=="Signed in");
  state=drive({{"action","set"},{"field","account"},{"value","anonymous"}});
  QVERIFY(!state.contains("checkResult"));
 }
};
QTEST_MAIN(SettingsGui)
#include "test_settings_destinations.moc"
