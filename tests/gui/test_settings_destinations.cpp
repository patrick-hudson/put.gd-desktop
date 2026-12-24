#include "SettingsGuiFixture.h"
#include "ui/Theme.h"
#include "fixtures/WheelProbe.h"
#include "app/DestinationStatus.h"
#include "core/DestinationCheck.h"
#include "storage/b2/B2Common.h"
#include "storage/sftp/SftpProvider.h"
#include "storage/dav/DavCommon.h"
#include "storage/gcs/GcsProvider.h"
#include "storage/gdrive/GDriveProvider.h"
#include "storage/dropbox/DropboxProvider.h"
#include "storage/catbox/CatboxProvider.h"
#include "storage/imgur/ImgurProvider.h"
#include "ui/GDrivePanel.h"
#include "ui/DropboxPanel.h"
#include "storage/s3/S3Provider.h"
#include <atomic>
#include <QAbstractScrollArea>
#include <QInputDialog>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTimer>
#include <QRandomGenerator>
// Destination edits, credentials and routes stay with the destination they belong to.
class SettingsGui:public QObject {
 Q_OBJECT
private slots:
 void presignedDestinationShowsExpiry(){
  QTemporaryDir dir;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto profiles=doc["profiles"].toArray();
  auto profile=profiles.first().toObject();auto storage=profile["settings"].toObject();
  storage["linkMode"]="presigned";storage["linkValidityDays"]=7;
  profile["settings"]=storage;profiles[0]=profile;doc["profiles"]=profiles;
  QVERIFY(service.save(doc,{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* access=window.findChild<QLabel*>("destinationAccess");
  QVERIFY(access&&access->isVisible());
  QCOMPARE(access->text(),QString("Expiring links"));
 }
 // #26, #2117: the wheel over safety-relevant closed controls scrolls the pane and never
 // changes encryption, provider, ACL, or link-mode values.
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
  QScrollBar* page=nullptr;for(auto* p=encrypted->parentWidget();p&&!page;p=p->parentWidget())if(auto* area=qobject_cast<QAbstractScrollArea*>(p))page=area->verticalScrollBar();
  QVERIFY(page&&page->maximum()>0);page->setValue(page->minimum());
  putgd::test::wheelOver(encrypted,-120);
  QCOMPARE(encrypted->currentData().toString(),QString("off"));QVERIFY(page->value()>page->minimum());
  for(const auto* name:{"storageProvider","s3AclMode","b2LinkMode"}){
   auto* combo=window.findChild<QComboBox*>(name);
   QVERIFY2(combo&&combo->isEnabled()&&combo->count()>=2,name);
   const int before=combo->currentIndex();
   putgd::test::wheelOver(combo,-120);
   QCOMPARE(combo->currentIndex(),before);
  }
  auto* linkDays=window.findChild<QSpinBox*>("b2LinkDays");QVERIFY(linkDays);
  const int beforeDays=linkDays->value();
  putgd::test::wheelOver(linkDays,-120);
  QCOMPARE(linkDays->value(),beforeDays);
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
 // #1676: a destination saved with a Region and an Endpoint that today's rules both refuse.
 // Fixing Region, then Endpoint, saves both: neither fix is refused because of the other's
 // saved value and then left looking saved while uploads keep using the old pair.
 // #1676: a Region edit on a destination that isn't saved yet saves with the whole new
 // destination, never as a pair on its own that would drop it.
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
 // #1676: a Region edit right after a provider change saves with the whole changed destination.
 // #1676: a Region edit finished while a Bucket save is still in flight keeps that Bucket: the
 // pair carries only Region and Endpoint and is applied onto the latest saved settings.
 void removingDestinationBeforeDebounceNeverAppliesItsEditToNextDestination(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto second=profiles[0].toObject();second["id"]="second-destination";second["label"]="Second destination";auto fields=second["settings"].toObject();fields["bucket"]="second-bucket";second["settings"]=fields;profiles.append(second);doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();window.findChild<QLineEdit*>("s3Bucket")->setText("edited-first-bucket");QMetaObject::invokeMethod(window.findChild<QLineEdit*>("s3Bucket"),"editingFinished");QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QMessageBox*>(widget))dialog->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();PUTGD_TRY_COMPARE(service.document()["profiles"].toArray().size(),1);QCOMPARE(service.document()["profiles"].toArray()[0].toObject(),second);
 }
 // #3040: a refused value's message goes when the saved value is back, though nothing is sent then.
 void refusalGoesWhenTheSavedValueIsBack(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* link=window.findChild<QLineEdit*>("s3PublicUrlBase");auto* status=window.findChild<QLabel*>("destinationStatus");const auto saved=link->text();QVERIFY(!saved.isEmpty());
  const auto type=[&](const QString& text){link->setFocus();link->setText(text);emit link->editingFinished();};
  type("http://cdn.example.com");PUTGD_TRY_COMPARE(status->property("errorCode").toString(),QString("s3_settings_invalid"));
  type(saved);PUTGD_TRY_COMPARE(status->text(),QString());QCOMPARE(status->property("errorCode").toString(),QString());
  // The same when a refused switch to another service is taken back. Settings' own status line shows it too.
  auto* kind=window.findChild<QComboBox*>("storageProvider");auto* footer=window.findChild<QLabel*>("settingsStatus");const int before=kind->currentIndex();
  const int b2=kind->findData("backblaze-b2");QVERIFY(b2>=0);kind->setCurrentIndex(b2);PUTGD_TRY_VERIFY(!footer->property("errorCode").toString().isEmpty());
  kind->setCurrentIndex(before);PUTGD_TRY_COMPARE(footer->text(),QString());QCOMPARE(footer->property("errorCode").toString(),QString());
 }
 // #3105: a pause in a bucket name that isn't long enough yet: the finished name saves by itself, and nothing
 // waits for Retry saving.
 void aPauseInABucketNameDoesNotStopSaving_data(){
  QTest::addColumn<QString>("provider");QTest::addColumn<QString>("half");
  QTest::newRow("Backblaze B2")<<QString("backblaze-b2")<<QString("syn");QTest::newRow("Google Cloud Storage")<<gcs::providerId<<QString("sy");
 }
 void aPauseInABucketNameDoesNotStopSaving(){
  QFETCH(QString,provider);QFETCH(QString,half);
  QTemporaryDir dir;CredentialStore secrets;S3Provider s3(secrets);std::atomic<bool> tried=false;
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto value){if(value["bucket"].toString()==half)tried=true;return id=="backblaze-b2"?b2::validateSettings(value):id==gcs::providerId?gcs::validateSettings(value):s3.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* kind=window.findChild<QComboBox*>("storageProvider");kind->setCurrentIndex(kind->findData(provider));
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");auto* status=window.findChild<QLabel*>("destinationStatus");
  const auto type=[&](const QString& text){bucket->setFocus();bucket->setText(text);emit bucket->textEdited(text);};
  type(half);PUTGD_TRY_VERIFY(tried&&window.settings()->flushAutosave()&&!status->text().isEmpty());
  type("synthetic-shots");
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject();};
  PUTGD_TRY_COMPARE(saved()["settings"].toObject()["bucket"].toString(),QString("synthetic-shots"));QCOMPARE(saved()["provider"].toString(),provider);
  PUTGD_TRY_COMPARE(status->text(),QString());QVERIFY(window.findChild<QPushButton*>("retryDestinationAutosave")->isHidden());
 }
 // #3105: Settings closed with a refused value and opened again says why it isn't saved, and the saved destination
 // stays in use until the rest is typed. The destination was just switched to another service.
 void aHeldBackValueIsNamedAfterReopening(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider s3(secrets);std::atomic<bool> tried=false;
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto value){if(value["bucket"].toString()=="sy")tried=true;return id==gcs::providerId?gcs::validateSettings(value):s3.validateSettings(value);});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject();};const auto before=saved();
  UiSessionFixture fixture(service,secrets);QJsonObject closed;QString message;
  const auto type=[](MainWindow& window,const QString& text){auto* bucket=window.findChild<QLineEdit*>("s3Bucket");bucket->setFocus();bucket->setText(text);emit bucket->textEdited(text);};
  {MainWindow window(fixture.session);window.navigate("destinations");window.show();
   auto* kind=window.findChild<QComboBox*>("storageProvider");kind->setCurrentIndex(kind->findData(gcs::providerId));type(window,"sy");
   PUTGD_TRY_VERIFY(tried&&window.settings()->flushAutosave());message=window.findChild<QLabel*>("destinationStatus")->text();QVERIFY(!message.isEmpty());
   closed=window.settings()->saveViewState();QVERIFY2(!closed.contains("stateError"),qPrintable(closed.value("stateError").toString()));}
  QCOMPARE(saved(),before);
  MainWindow window(fixture.session);QVERIFY(window.settings()->restoreViewState(closed));window.navigate("destinations");window.show();
  auto* status=window.findChild<QLabel*>("destinationStatus");QCOMPARE(window.findChild<QLineEdit*>("s3Bucket")->text(),QString("sy"));
  PUTGD_TRY_COMPARE(status->text(),message);QCOMPARE(saved(),before);
  type(window,"synthetic-shots");
  PUTGD_TRY_COMPARE(saved()["settings"].toObject()["bucket"].toString(),QString("synthetic-shots"));QCOMPARE(saved()["provider"].toString(),gcs::providerId);
  PUTGD_TRY_COMPARE(status->text(),QString());
 }
 // #3105: a service that saves its settings together: the resident names the field it refused, and the next
 // value typed there is saved, not taken for the refused one.
 void aFieldRefusedByItsNameSavesOnceItIsRight(){
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add("sftp",std::make_shared<SftpProvider>(secrets,dir.filePath("known_hosts")));
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return values.value("server").toString()=="refused.example.com"?Error{"sftp_settings_invalid","Refused by this test",{{"field","server"}}}:registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.setup.setNamedCredentials(sftp::namedCredentials);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  const auto server=[&]{return service.document()["profiles"].toArray()[0].toObject()["settings"].toObject()["server"].toString();};
  auto* provider=window.findChild<QComboBox*>("storageProvider");provider->setCurrentIndex(provider->findData("sftp"));
  auto* address=window.findChild<QLineEdit*>("sftpServer");auto* status=window.findChild<QLabel*>("destinationStatus");QVERIFY(address);
  const auto type=[&](const QString& text){address->setFocus();address->setText(text);emit address->editingFinished();};
  type("files.example.com");PUTGD_TRY_COMPARE(server(),QString("files.example.com"));
  type("refused.example.com");PUTGD_TRY_COMPARE(status->property("errorCode").toString(),QString("sftp_settings_invalid"));QCOMPARE(server(),QString("files.example.com"));
  type("new.example.com");PUTGD_TRY_COMPARE(server(),QString("new.example.com"));PUTGD_TRY_COMPARE(status->property("errorCode").toString(),QString());
 }
 // #3105: a destination switched to another service, then removed elsewhere while Settings is closed, isn't added
 // again by Retry saving.
 void aSwitchedDestinationRemovedElsewhereStaysRemoved(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider s3(secrets);std::atomic<bool> tried=false,refuse=true;
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto value){if(id==gcs::providerId&&refuse){tried=true;return Error{"gcs_settings_invalid","Refused by this test",{{"field","bucket"}}};}return id==gcs::providerId?gcs::validateSettings(value):s3.validateSettings(value);});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto second=profiles[0].toObject();second["id"]="second";second["label"]="Second";profiles.append(second);doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  UiSessionFixture fixture(service,secrets);QJsonObject closed;
  {MainWindow window(fixture.session);window.navigate("destinations");window.show();
   window.findChild<QComboBox*>("destinationProfile")->setCurrentIndex(1);
   auto* kind=window.findChild<QComboBox*>("storageProvider");kind->setCurrentIndex(kind->findData(gcs::providerId));
   auto* bucket=window.findChild<QLineEdit*>("s3Bucket");bucket->setFocus();bucket->setText("synthetic-later");emit bucket->textEdited(bucket->text());
   PUTGD_TRY_VERIFY(tried&&window.settings()->flushAutosave());closed=window.settings()->saveViewState();QVERIFY2(!closed.contains("stateError"),qPrintable(closed.value("stateError").toString()));}
  refuse=false;auto without=service.document();profiles=without["profiles"].toArray();QCOMPARE(profiles.size(),2);profiles.removeAt(1);without["profiles"]=profiles;QVERIFY(service.save(without,service.revision()));
  UiSessionFixture reopened(service,secrets);MainWindow window(reopened.session);QVERIFY(window.settings()->restoreViewState(closed));window.navigate("destinations");window.show();
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&retry->isHidden());QCOMPARE(service.document()["profiles"].toArray().size(),1);
 }
 // The same for the message beside a WebDAV field.
 void refusalBesideAWebdavFieldGoesWithTheSavedValue(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider s3(secrets);SettingsService service(dir.filePath("config.json"),[&](auto provider,auto value){return provider==dav::webdavId?dav::validateSettings(provider,value):s3.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* kind=window.findChild<QComboBox*>("storageProvider");kind->setCurrentIndex(kind->findData(dav::webdavId));
  auto* address=window.findChild<QLineEdit*>("webdavAddress");auto* problem=window.findChild<QLabel*>("davProblem_address");QVERIFY(address&&problem);
  const auto type=[&](const QString& text){address->setFocus();address->setText(text);emit address->editingFinished();};
  const QString good="https://dav.example.com/uploads/";
  type(good);PUTGD_TRY_COMPARE(service.document()["profiles"].toArray()[0].toObject()["settings"].toObject()["address"].toString(),good);
  type("http://dav.example.com/uploads/");PUTGD_TRY_VERIFY(!problem->text().isEmpty());
  type(good);PUTGD_TRY_COMPARE(problem->text(),QString());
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
 // #1713: a move refused while a newer one waits leaves nothing unsaved once the newer one saves.
 // #1713: after a move's save fails, another writer reorders the file and the window finds the
 // change itself. The move not saved goes back, as when a save's answer is the conflict, so Retry
 // saving keeps the other writer's order.
 // #1713: the list going back after a conflict the window finds itself moves only the rows: the
 // name being typed in keeps its text, caret and undo history.
 // #1713: a move answered with a conflict because another client reordered meanwhile: once the
 // window has the file again, the list shows that client's order, not the one before the move.
 // #1704: a reply that arrives while another field is being typed in changes nothing there: its
 // text, its cursor and its message stay as they are.
 // #1704: an edit made while a connection test runs waits for it, then saves when it ends.
 // #1704: a save refused because the file changed elsewhere stops the queue and keeps it. Retry
 // saving applies the kept edit to the file as it is now: the other change stays, and the form
 // shows it.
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
  QJsonObject state;
  drive({{"action","add"},{"label","Catbox"}},state);
  QCOMPARE(state["provider"].toString(),QString("catbox"));
  QCOMPARE(state["uploads"].toString(),QString("anonymous"));
  QVERIFY(state["disclosure"].toString().startsWith("Public third-party host you don't control"));
  QCOMPARE(state["credentialsShown"].toBool(true),false);
  auto* disclosure=window.findChild<QWidget*>("catboxDisclosure");QVERIFY(disclosure&&disclosure->isVisibleTo(&window));
  auto* test=window.findChild<QPushButton*>("testDestination");QVERIFY(test);
  PUTGD_TRY_VERIFY(test->isVisibleTo(&window));
  QVERIFY(window.findChild<QLabel*>("destinationTestScope")->text().contains("Nothing is uploaded"));
  // An explanation that wrapped while the window was narrow goes back to its lines when the
  // window widens again, instead of keeping the narrow height (#2403).
  auto* userhashRow=window.findChild<QRadioButton*>("catboxUseUserhash")->parentWidget();
  const QSize wide=window.size();const int wideHeight=userhashRow->height();
  window.resize(window.minimumWidth(),wide.height());
  PUTGD_TRY_VERIFY2(userhashRow->height()>wideHeight,qPrintable(QString("narrow %1, wide %2").arg(userhashRow->height()).arg(wideHeight)));
  window.resize(wide);
  PUTGD_TRY_COMPARE(userhashRow->height(),wideHeight);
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
  drive({{"action","set"},{"field","expiry"},{"value","1h"}},state);
  QCOMPARE(state["expiry"].toString(),QString("1h"));
  PUTGD_TRY_VERIFY([&]{for(const auto& v:service.document()["profiles"].toArray())if(v.toObject()["provider"]=="litterbox")return v.toObject()["settings"].toObject()["expiry"].toString()=="1h";return false;}());
  // The saved Litterbox keeps no credential reference.
  for(const auto& v:service.document()["profiles"].toArray())if(v.toObject()["provider"]=="litterbox")QCOMPARE(v.toObject()["credentials"].toObject()["mode"].toString(),QString("session"));
  settings->catboxCommand({{"action","set"},{"field","uploads"},{"value","userhash"}},[&refused](Error e,QJsonObject){refused=e;});
  QCOMPARE(refused.code,QString("invalid_request"));
  if(encryptSection)QVERIFY(!encryptSection->isVisibleTo(&window));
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
 // #3770: adding a destination or switching to another starts at the top with its name and
 // first required field visible; going back to Destinations or saving the shown one stays put.
 void destinationScrollResetsOnAddAndSwitch(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider s3(secrets);
  SettingsService service(dir.filePath("config.json"),[&](const QString& provider,const QJsonObject& value){
   if(provider=="backblaze-b2")return b2::validateSettings(value);
   return s3.validateSettings(value);
  });
  QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.resize(1100,620);window.navigate("destinations");window.show();
  QVERIFY(putgd::test::waitForWindowExposed(&window));
  auto* scroll=window.findChild<QScrollArea*>("destinationScroll");
  auto* list=window.findChild<QListWidget*>("destinationList");
  auto* label=window.findChild<QLineEdit*>("destinationLabel");
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");
  auto* prefix=window.findChild<QLineEdit*>("s3ObjectPrefix");
  auto* addB2=window.findChild<QAction*>("addBackblazeB2");
  QVERIFY(scroll&&list&&label&&bucket&&prefix&&addB2);
  auto* bar=scroll->verticalScrollBar();
  PUTGD_TRY_VERIFY(bar->maximum()>0);
  const auto inViewport=[scroll](QWidget* w){
   if(!w||!w->isVisible())return false;
   const QRect box(w->mapTo(scroll->viewport(),QPoint()),w->size());
   return scroll->viewport()->rect().contains(box);
  };
  // Scroll down on the first destination so its heading and Bucket field are off-screen.
  PUTGD_TRY_VERIFY(bar->maximum()>0);
  const int target=qMax(1,bar->maximum()/2);
  bar->setValue(target);
  const int scrolled=bar->value();
  QVERIFY(scrolled>0);
  QVERIFY(!inViewport(label));
  QVERIFY(!inViewport(bucket));
  // Saving an edit on the destination you're on does not jump.
  prefix->setText("captures/");QMetaObject::invokeMethod(prefix,"editingFinished");
  PUTGD_TRY_VERIFY(service.document()["profiles"].toArray()[0].toObject()["settings"].toObject()["objectPrefix"]=="captures/"&&window.settings()->flushAutosave());
  PUTGD_COMPARE_STEADY(bar->value(),scrolled,50);
  // An external config refresh keeping the same destination does not jump either.
  {auto doc=service.document();auto prefs=doc["preferences"].toObject();prefs["notifications"]=!prefs["notifications"].toBool();doc["preferences"]=prefs;QVERIFY(service.save(doc,service.revision()));}
  PUTGD_COMPARE_STEADY(bar->value(),scrolled,50);
  // Leaving Destinations and going back keeps the scroll position on the shown destination.
  window.navigate("history");
  PUTGD_TRY_VERIFY(!scroll->isVisible());
  window.navigate("destinations");
  PUTGD_TRY_VERIFY(scroll->isVisible());
  PUTGD_COMPARE_STEADY(bar->value(),scrolled,50);
  // Cancelling Add destination does not jump.
  QTimer::singleShot(0,[]{for(auto* w:QApplication::topLevelWidgets())if(auto* d=qobject_cast<QInputDialog*>(w))d->reject();});
  addB2->trigger();
  PUTGD_COMPARE_STEADY(bar->value(),scrolled,50);
  // Adding a new destination opens at the top with its name and Bucket field visible.
  QTimer::singleShot(0,[]{for(auto* w:QApplication::topLevelWidgets())if(auto* d=qobject_cast<QInputDialog*>(w)){d->setTextValue("Backup B2");d->accept();}});
  addB2->trigger();
  PUTGD_TRY_COMPARE(label->text(),QString("Backup B2"));
  PUTGD_COMPARE_STEADY(bar->value(),0,50);
  QVERIFY(inViewport(label));
  QVERIFY(inViewport(bucket));
  // Switching to another destination while scrolled down also starts at the top.
  PUTGD_TRY_VERIFY(bar->maximum()>0);
  bar->setValue(bar->maximum());
  QVERIFY(bar->value()>0);
  list->setCurrentRow(1);
  PUTGD_TRY_COMPARE(window.findChild<QLineEdit*>("destinationId")->text(),QString("synthetic-alternate"));
  PUTGD_COMPARE_STEADY(bar->value(),0,50);
  QVERIFY(inViewport(label));
  QVERIFY(inViewport(bucket));
 }
};
QTEST_MAIN(SettingsGui)
#include "test_settings_destinations.moc"
