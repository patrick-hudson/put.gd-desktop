#include "SettingsGuiFixture.h"
#include "fixtures/WheelProbe.h"
#include "app/DestinationStatus.h"
#include "core/DestinationCheck.h"
#include <QRegularExpression>
#include "storage/s3/R2Provider.h"
#include "storage/s3/R2Settings.h"
#include "storage/sftp/SftpProvider.h"
#include "ui/SftpPanel.h"
#include "ui/ActivityStrip.h"
#include <QFormLayout>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QThread>
#include <QRandomGenerator>
#include <QContextMenuEvent>
#include <QMenu>
#include <QInputDialog>
#include <QTimer>
// Removing destinations, restored drafts and checkpoints, routes, and the R2, uploader and help
// forms: the second half of the destination edits (split from test_settings_destinations.cpp, #2265).
class SettingsGui:public SettingsGuiFixture {
 Q_OBJECT
private slots:
 // #1762: removing the default destination leaves no unsaved edits behind, so a change made
 // elsewhere afterwards updates the window quietly instead of showing "Settings changed elsewhere".
 // Each file holds routes the form would write differently: actions naming the destination with no
 // default output, and a shared-link default that inheriting actions don't repeat.
 void removingTheDefaultLeavesNothingUnsaved_data(){QTest::addColumn<bool>("sharedDefault");QTest::newRow("no default output")<<false;QTest::newRow("shared-link default")<<true;}
 void removingTheDefaultLeavesNothingUnsaved(){
  QFETCH(bool,sharedDefault);
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();if(sharedDefault)doc["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","development-s3"},{"publicationMode","share"}};
  else{doc.remove("captureDefaults");auto actions=doc["actions"].toObject();for(const auto& name:Settings::actionNames())if(name!="record"){auto action=actions[name].toObject();action["destination"]="upload";action["profileId"]="development-s3";actions[name]=action;}doc["actions"]=actions;}
  QVERIFY(service.save(doc,{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  PUTGD_TRY_VERIFY(!profileIds(service.document()).contains("development-s3")&&window.settings()->flushAutosave());
  auto elsewhere=service.document();auto preferences=elsewhere["preferences"].toObject();preferences["captureDelaySeconds"]=5;elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));
  auto* delay=window.settings()->findChild<QComboBox*>("captureDelaySeconds");QVERIFY(delay);
  PUTGD_TRY_COMPARE(delay->currentData().toInt(),5);
  PUTGD_VERIFY_STEADY(!window.settings()->saveViewState()["conflict"].toBool()&&!window.findChild<QWidget*>("destinationConflictBanner")->isVisible(),500);
 }
 // #1704: removing the destination the default route uses falls back only the routes the file still
 // has on it when the removal is sent: a route changed elsewhere to another destination meanwhile
 // stays after Retry saving.
 void removalFallbackKeepsARouteChangedElsewhere(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  QCOMPARE(service.document()["captureDefaults"].toObject()["profileId"].toString(),QString("development-s3"));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  // A rename of another destination is in flight, so the removal waits behind it.
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);auto* label=window.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed alternate");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(0);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  // Elsewhere the default route moves to the third destination.
  auto elsewhere=service.document();auto capture=elsewhere["captureDefaults"].toObject();capture["profileId"]="synthetic-third";elsewhere["captureDefaults"]=capture;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible()&&window.findChild<QWidget*>("destinationConflictBanner")->isVisible());
  retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),!profileIds(service.document()).contains("development-s3")&&service.document()["profiles"].toArray()[0].toObject()["label"]=="Renamed alternate"));
  PUTGD_VERIFY_STEADY((fixture.client.release(),service.document()["captureDefaults"].toObject()["profileId"]=="synthetic-third"),800);
 }
 // #1704: a destination removed while a save is in flight and one added straight after under the same
 // name: the new one gets an ID the file doesn't have, so it is saved as an add, not dropped as an
 // edit of the one going away.
 void removeThenAddTheSameNameSavesTheNewOne(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* list=window.findChild<QListWidget*>("destinationList");auto* label=window.findChild<QLineEdit*>("destinationLabel");
  list->setCurrentRow(2);label->setText("Third renamed");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  list->setCurrentRow(1);QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Synthetic alternate");dialog->accept();}});add->trigger();
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");bucket->setText("replacement-bucket");QMetaObject::invokeMethod(bucket,"editingFinished");
  PUTGD_TRY_VERIFY((fixture.client.release(),profileIds(service.document())==QStringList({"development-s3","synthetic-third","synthetic-alternate-2"})));
  const auto added=service.document()["profiles"].toArray()[2].toObject();
  QCOMPARE(added["label"].toString(),QString("Synthetic alternate"));QCOMPARE(added["settings"].toObject()["bucket"].toString(),QString("replacement-bucket"));
 }
 // #1704: an edit of a destination whose saved Region today's rules refuse is refused however often
 // it is sent. It is sent once, said so, and the rest of the queue saves.
 void editRefusedForAnOldRegionIsNotResent(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();auto fields=profile["settings"].toObject();fields["region"]="fips-us-east-1";profile["settings"]=fields;profiles[0]=profile;doc["profiles"]=profiles;
  QFile file(dir.filePath("config.json"));QVERIFY(file.open(QIODevice::WriteOnly));file.write(QJsonDocument(doc).toJson());file.close();
  SettingsService service(file.fileName(),[&](auto,auto value){return provider.validateSettings(value);},nullptr,{},[&](auto,auto value){return provider.validateStoredSettings(value);});
  // Saves of the Prefix edit, told apart by the value they carry.
  UiSessionFixture fixture(service,secrets);int prefixSaves=0;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& params){if(method=="settings.save"&&params["document"].toObject()["profiles"].toArray()[0].toObject()["settings"].toObject()["objectPrefix"]=="screens/")++prefixSaves;};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* prefix=window.findChild<QLineEdit*>("s3ObjectPrefix");QVERIFY(prefix);prefix->setText("screens/");QMetaObject::invokeMethod(prefix,"editingFinished");
  auto* notifications=window.settings()->findChild<QCheckBox*>("notifications");const bool before=service.document()["preferences"].toObject()["notifications"].toBool();notifications->click();
  PUTGD_TRY_COMPARE(service.document()["preferences"].toObject()["notifications"].toBool(),!before);
  PUTGD_VERIFY_STEADY(prefixSaves==1,1000);
  QCOMPARE(service.document()["profiles"].toArray()[0].toObject()["settings"].toObject()["objectPrefix"].toString(),QString());
  auto* status=window.findChild<QLabel*>("settingsStatus");PUTGD_TRY_VERIFY(status->text().contains("fips"));
 }
 // #1704: a destination added and removed before its add was sent leaves nothing to remove, so an
 // ID someone else uses meanwhile is never removed by Retry saving.
 void cancelledUnsentAddNeverRemovesAnotherDestination(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* list=window.findChild<QListWidget*>("destinationList");auto* label=window.findChild<QLineEdit*>("destinationLabel");
  list->setCurrentRow(0);label->setText("First renamed");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Later");dialog->accept();}});add->trigger();
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  // Elsewhere, a destination with the ID the cancelled one had.
  auto elsewhere=service.document();auto profiles=elsewhere["profiles"].toArray();auto theirs=profiles[0].toObject();theirs["id"]="later";theirs["label"]="Theirs";theirs["credentials"]=QJsonObject{{"mode","keychain"},{"reference","putgd/later"}};profiles.append(theirs);elsewhere["profiles"]=profiles;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),fixture.client.held.isEmpty()&&service.document()["profiles"].toArray()[0].toObject()["label"]=="First renamed"));
  PUTGD_VERIFY_STEADY((fixture.client.release(),profileIds(service.document()).contains("later")),800);
 }
 // A move whose save meets a file changed elsewhere isn't kept: the list goes back to the saved
 // order and says so, and Retry saving doesn't send the move again.
 void conflictingMovePutsTheSavedOrderBack(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  const auto saved=profileIds(service.document());
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  QJsonObject result;QVERIFY(!window.settings()->moveSelectedDestination(1,saved[0],result));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto elsewhere=service.document();auto preferences=elsewhere["preferences"].toObject();preferences["captureDelaySeconds"]=5;elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* status=window.findChild<QLabel*>("destinationStatus");auto* banner=window.findChild<Ui::Banner*>("destinationConflictBanner");QVERIFY(banner);
  PUTGD_TRY_VERIFY(banner->isVisible()&&banner->textLabel()->text().contains("previous destination order is restored"));
  QStringList shown;auto* combo=window.settings()->findChild<QComboBox*>("destinationProfile");for(int i=0;i<combo->count();++i)shown.append(combo->itemData(i).toString());QCOMPARE(shown,saved);
  window.findChild<QPushButton*>("retryDestinationAutosave")->click();
  PUTGD_VERIFY_STEADY((fixture.client.release(),!banner->isVisible()&&profileIds(service.document())==saved),800);
  Q_UNUSED(status);
 }
 // #1704: a draft restored from a checkpoint, checkpointed again and restored again still replays
 // only its own changes, against the configuration it was first based on: a destination added
 // elsewhere meanwhile stays, and a destination added here whose ID was taken is saved anew.
 void twiceRestoredDraftReplaysOnlyItsOwnChanges(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();
   auto* add=first.findChild<QAction*>("addS3");QVERIFY(add);
   QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Later");dialog->accept();}});add->trigger();
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());
   first.findChild<QListWidget*>("destinationList")->setCurrentRow(0);auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
   checkpoint=first.settings()->saveViewState();QVERIFY2(!checkpoint.contains("stateError"),qPrintable(checkpoint.value("stateError").toString()));}
  // Elsewhere: a destination added, and another one under the ID this window's new one has.
  auto elsewhere=service.document();auto profiles=elsewhere["profiles"].toArray();
  for(const auto* id:{"elsewhere-added","later"}){auto p=profiles.first().toObject();p["id"]=id;p["label"]=QString("Theirs ")+id;p["credentials"]=QJsonObject{{"mode","keychain"},{"reference",QString("putgd/")+id}};profiles.append(p);}
  elsewhere["profiles"]=profiles;QVERIFY(service.save(elsewhere,service.revision()));
  // A helper that restores a checkpoint has the current file already.
  PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  QJsonObject again;
  {MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));again=second.settings()->saveViewState();QVERIFY2(!again.contains("stateError"),qPrintable(again.value("stateError").toString()));}
  MainWindow third(fixture.session);QVERIFY(third.settings()->restoreViewState(again));third.navigate("destinations");third.show();
  auto* retry=third.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  const auto label=[&](const QString& id){for(const auto& value:service.document()["profiles"].toArray())if(value.toObject()["id"]==id)return value.toObject()["label"].toString();return QString();};
  PUTGD_TRY_VERIFY(label("development-s3")=="Renamed here"&&label("later-2")=="Later");
  PUTGD_VERIFY_STEADY(label("elsewhere-added")=="Theirs elsewhere-added"&&label("later")=="Theirs later",800);
 }
 // #1716: a destination order kept in a checkpoint is never restored. A move not saved yet is kept
 // with a rename, then another client reorders the file or changes something else. The restored
 // window shows the file's order at once, the kept order is never sent, and Retry saving still
 // saves the rename.
 void restoredMoveYieldsToAnotherClientsReorder_data(){QTest::addColumn<bool>("reordered");QTest::newRow("reordered elsewhere")<<true;QTest::newRow("other change elsewhere")<<false;}
 void restoredMoveYieldsToAnotherClientsReorder(){
  QFETCH(bool,reordered);
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  const auto before=profileIds(service.document());const QStringList kept{before[1],before[0],before[2]};
  int sentKept=0;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& params){if(method=="settings.save"&&profileIds(params["document"].toObject())==kept)++sentKept;};
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();
   auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());
   QJsonObject result;QVERIFY(!first.settings()->moveSelectedDestination(1,before[0],result));
   checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));QVERIFY(checkpoint.contains("baseDocument"));}
  QCOMPARE(sentKept,0);
  auto elsewhere=service.document();
  if(reordered){QJsonArray reversed;const auto profiles=elsewhere["profiles"].toArray();for(int i=profiles.size()-1;i>=0;--i)reversed.append(profiles[i]);elsewhere["profiles"]=reversed;}
  else{auto preferences=elsewhere["preferences"].toObject();preferences["captureDelaySeconds"]=5;elsewhere["preferences"]=preferences;}
  QVERIFY(service.save(elsewhere,service.revision()));
  const auto filed=profileIds(service.document());
  PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  auto* shown=second.settings()->findChild<QComboBox*>("destinationProfile");QVERIFY(shown);
  const auto shownIds=[&]{QStringList ids;for(int i=0;i<shown->count();++i)ids.append(shown->itemData(i).toString());return ids;};
  QCOMPARE(shownIds(),filed);
  auto* retry=second.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  const auto renamed=[&]{for(const auto& value:service.document()["profiles"].toArray())if(value.toObject()["id"]==before[0])return value.toObject()["label"].toString();return QString();};
  PUTGD_TRY_COMPARE(renamed(),QString("Renamed here"));
  PUTGD_TRY_VERIFY(second.settings()->flushAutosave());
  QCOMPARE(sentKept,0);QCOMPARE(profileIds(service.document()),filed);QCOMPARE(shownIds(),filed);
 }
 // #1716: replaying a checkpoint never queues an order. Its rename fails on the first Retry, another
 // client reorders again, and the second Retry saves the rename over that client's order intact.
 void restoredReplayQueuesNoOrderAcrossRetries(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  const auto before=profileIds(service.document());
  const auto reorder=[&](const QStringList& ids){auto doc=service.document();QHash<QString,QJsonValue> byId;for(const auto& value:doc["profiles"].toArray())byId.insert(value.toObject()["id"].toString(),value);QJsonArray ordered;for(const auto& id:ids)ordered.append(byId.value(id));doc["profiles"]=ordered;return service.save(doc,service.revision());};
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();
   auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());
   QJsonObject result;QVERIFY(!first.settings()->moveSelectedDestination(1,before[0],result));
   checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));}
  QVERIFY(reorder({before[2],before[1],before[0]}));PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  auto* retry=second.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());
  fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});retry->click();
  PUTGD_TRY_VERIFY(retry->isVisible()&&retry->isEnabled()&&!fixture.client.failOnce.contains("settings.save"));
  const QStringList theirs{before[0],before[2],before[1]};QVERIFY(reorder(theirs));
  auto* banner=second.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(banner->isVisible());retry->click();
  const auto renamed=[&]{for(const auto& value:service.document()["profiles"].toArray())if(value.toObject()["id"]==before[0])return value.toObject()["label"].toString();return QString();};
  PUTGD_TRY_COMPARE(renamed(),QString("Renamed here"));PUTGD_TRY_VERIFY(second.settings()->flushAutosave());
  QCOMPARE(profileIds(service.document()),theirs);
 }
 // #1716: a checkpoint that held only a move holds nothing once the move isn't restored: Settings
 // opens saved, with no Retry saving offered.
 void moveOnlyCheckpointRestoresAsSaved(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  const auto before=profileIds(service.document());
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();
   QJsonObject result;QVERIFY(!first.settings()->moveSelectedDestination(1,before[0],result));
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());
   checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));QVERIFY(checkpoint["dirty"].toBool());}
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  PUTGD_VERIFY_STEADY(!second.findChild<QPushButton*>("retryDestinationAutosave")->isVisible()&&!second.settings()->saveViewState()["dirty"].toBool(),500);
  QCOMPARE(profileIds(service.document()),before);
 }
 // #1732 (Sol S3): a restored draft without an Updates object retries its own edit only: daily
 // checks turned off by another client stay off.
 void restoredDraftKeepsUpdatesChangedElsewhere(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto preferences=doc["preferences"].toObject();preferences.remove("updates");doc["preferences"]=preferences;QVERIFY(service.save(doc,{}));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));}
  auto elsewhere=service.document();preferences=elsewhere["preferences"].toObject();preferences["updates"]=QJsonObject{{"check",false}};elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));
  PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  auto* retry=second.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY(service.document()["profiles"].toArray()[0].toObject()["label"].toString()=="Renamed here");
  PUTGD_VERIFY_STEADY(service.document()["preferences"].toObject()["updates"].toObject()["check"]==QJsonValue(false),300);
 }
 // #1732 (Sol S4): daily checks saved off and back on here, then turned off elsewhere before the
 // checkpoint: the retried rename leaves them off.
 void checkpointAfterUpdatesSavedHereKeepsChangeElsewhere(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto preferences=doc["preferences"].toObject();preferences.remove("updates");doc["preferences"]=preferences;QVERIFY(service.save(doc,{}));
  UiSessionFixture fixture(service,secrets);
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("settings");first.show();
   auto* check=first.settings()->findChild<QCheckBox*>("checkForUpdates");QVERIFY(check&&check->isChecked());
   check->click();PUTGD_TRY_VERIFY(service.document()["preferences"].toObject()["updates"].toObject()["check"]==QJsonValue(false));
   check->click();PUTGD_TRY_VERIFY(service.document()["preferences"].toObject()["updates"].toObject()["check"]!=QJsonValue(false));
   PUTGD_TRY_VERIFY(first.settings()->flushAutosave()&&!first.settings()->actionSaveError());
   fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
   first.navigate("destinations");auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());
   auto elsewhere=service.document();preferences=elsewhere["preferences"].toObject();preferences["updates"]=QJsonObject{{"check",false}};elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));
   PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
   checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));}
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  auto* retry=second.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY(service.document()["profiles"].toArray()[0].toObject()["label"].toString()=="Renamed here");
  PUTGD_VERIFY_STEADY(service.document()["preferences"].toObject()["updates"].toObject()["check"]==QJsonValue(false),300);
 }
 // #1735: a same-revision checkpoint taken mid-rename, with no Updates object in the file. The
 // rename is finished in the restored window, then daily checks go off and back on: each save is
 // accepted, and the window ends saved instead of refusing actions until Reload.
 void restoredRenameThenUpdatesToggleEndsSaved(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto preferences=doc["preferences"].toObject();preferences.remove("updates");doc["preferences"]=preferences;QVERIFY(service.save(doc,{}));
  UiSessionFixture fixture(service,secrets);const auto revision=service.revision();
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();first.activateWindow();QVERIFY(putgd::test::waitForWindowActive(&first));
   auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setFocus();PUTGD_TRY_VERIFY(label->hasFocus());label->selectAll();QTest::keyClicks(label,"Renamed");
   checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));QVERIFY(checkpoint["dirty"].toBool());
   // The window goes away without sending the typed name, as when its process ends mid-rename.
   fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});}
  PUTGD_TRY_VERIFY(!fixture.client.failOnce.contains("settings.save"));PUTGD_VERIFY_STEADY(service.revision()==revision,300);
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();second.activateWindow();QVERIFY(putgd::test::waitForWindowActive(&second));
  auto* label=second.findChild<QLineEdit*>("destinationLabel");QCOMPARE(label->text(),QString("Renamed"));
  label->setFocus();PUTGD_TRY_VERIFY(label->hasFocus());label->end(false);QTest::keyClicks(label," here");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_VERIFY(service.document()["profiles"].toArray()[0].toObject()["label"].toString()=="Renamed here");
  PUTGD_TRY_VERIFY(second.settings()->flushAutosave()&&!second.settings()->actionSaveError());
  second.navigate("settings");auto* check=second.settings()->findChild<QCheckBox*>("checkForUpdates");QVERIFY(check&&check->isChecked());
  check->click();PUTGD_TRY_VERIFY(service.document()["preferences"].toObject()["updates"].toObject()["check"]==QJsonValue(false));
  PUTGD_TRY_VERIFY(second.settings()->flushAutosave()&&!second.settings()->actionSaveError());
  check->click();PUTGD_TRY_VERIFY(service.document()["preferences"].toObject()["updates"].toObject()["check"]!=QJsonValue(false));
  PUTGD_TRY_VERIFY(second.settings()->flushAutosave()&&!second.settings()->actionSaveError());
  QVERIFY(!second.settings()->saveViewState()["dirty"].toBool());
 }
 // #1704: an older checkpoint has no base, and the file has changed since: Retry saving says the
 // changes can't be merged and writes nothing; the draft stays visible.
 void legacyCheckpointIsNotMergedIntoAChangedFile(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();auto* label=first.findChild<QLineEdit*>("destinationLabel");label->setText("Renamed here");QMetaObject::invokeMethod(label,"editingFinished");
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));}
  checkpoint.remove("baseDocument");
  auto elsewhere=service.document();auto preferences=elsewhere["preferences"].toObject();preferences["captureDelaySeconds"]=5;elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));
  const auto saved=service.document();
  PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  auto* retry=second.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  auto* status=second.findChild<QLabel*>("settingsStatus");
  PUTGD_TRY_VERIFY(status->text().contains("can't be merged automatically")||second.findChild<Ui::Banner*>("destinationConflictBanner")->textLabel()->text().contains("can't be merged automatically"));
  PUTGD_VERIFY_STEADY(service.document()==saved&&second.findChild<QLineEdit*>("destinationLabel")->text()=="Renamed here",800);
 }
 // #1704: an add removed while it was in flight, whose save then meets a conflict, is never removed
 // by its ID after Retry saving: that ID may be someone else's now.
 void cancelledInFlightAddNeverRemovesById(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Later");dialog->accept();}});add->trigger();
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  auto elsewhere=service.document();auto profiles=elsewhere["profiles"].toArray();auto theirs=profiles[0].toObject();theirs["id"]="later";theirs["label"]="Theirs";theirs["credentials"]=QJsonObject{{"mode","keychain"},{"reference","putgd/later"}};profiles.append(theirs);elsewhere["profiles"]=profiles;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  // Everything Retry saving sends has gone through.
  PUTGD_TRY_VERIFY((fixture.client.release(),!banner->isVisible()&&fixture.client.held.isEmpty()&&window.settings()->flushAutosave()));
  QVERIFY(profileIds(service.document()).contains("later"));
 }
 // #1704: with no default output in the file, setting one sends only its destination and profile;
 // another writer's sharing mode for it, set meanwhile, is kept after Retry saving.
 void newDefaultOutputKeepsSharingSetElsewhere(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  QVERIFY(!service.document().contains("captureDefaults"));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");QVERIFY(route);route->setCurrentIndex(route->findData(QString()));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto elsewhere=service.document();elsewhere["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","development-s3"},{"publicationMode","share"}};QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),service.document()["captureDefaults"].toObject()["destination"]=="local"));
  QCOMPARE(service.document()["captureDefaults"].toObject()["profileId"],QJsonValue(QJsonValue::Null));
  QCOMPARE(service.document()["captureDefaults"].toObject()["publicationMode"].toString(),QString("share"));
 }
 // #1704: a route to an add the resident refuses outright waits for nothing, whether it was chosen
 // before the refusal (as reported) or after it. With no default output in the file, choosing one
 // also makes the actions inherit it; none of that is sent while the add can't be saved. Credential
 // setup stays available, and once the add is saved the route and the inheritance go with it.
 void routeToRefusedAddWaitsForNothing_data(){QTest::addColumn<bool>("beforeRefusal");QTest::newRow("before refusal")<<true;QTest::newRow("after refusal")<<false;}
 void routeToRefusedAddWaitsForNothing(){
  QFETCH(bool,beforeRefusal);
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));QVERIFY(!service.document().contains("captureDefaults"));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Second");dialog->accept();}});add->trigger();
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");QVERIFY(route->findData("second")>=0);
  // Before: chosen while the add is still in flight, so queued before the refusal.
  if(beforeRefusal)route->setCurrentIndex(route->findData("second"));
  QVERIFY(fixture.client.release());
  // The refusal is answered when nothing is in flight.
  PUTGD_TRY_VERIFY(fixture.client.held.isEmpty()&&window.settings()->flushAutosave());
  if(!beforeRefusal)route->setCurrentIndex(route->findData("second"));
  // Nothing goes while the add can't be saved: anything sent now would be held.
  PUTGD_VERIFY_STEADY(fixture.client.held.isEmpty(),500);fixture.client.hold={};
  auto* status=window.findChild<QLabel*>("settingsStatus");QVERIFY2(status->text().startsWith("Capture settings for "),qPrintable(status->text()));
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(0);
  window.findChild<QLineEdit*>("credentialAccessKey")->setText("SYNTHETICACCESSKEY");window.findChild<QLineEdit*>("credentialSecretKey")->setText("synthetic-secret");
  PUTGD_TRY_VERIFY(window.findChild<QPushButton*>("storeCredentials")->isEnabled());
  window.findChild<QLineEdit*>("credentialAccessKey")->clear();window.findChild<QLineEdit*>("credentialSecretKey")->clear();
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);auto* bucket=window.findChild<QLineEdit*>("s3Bucket");bucket->setText("second-bucket");QMetaObject::invokeMethod(bucket,"editingFinished");
  const auto action=[&](const QString& name){return service.document().value("actions").toObject().value(name).toObject().value("destination");};
  PUTGD_TRY_VERIFY(service.document().value("captureDefaults").toObject().value("profileId")==QJsonValue(QStringLiteral("second"))&&action("region")==QJsonValue(QStringLiteral("default")));
 }
 // #1704: Paste from a field's context menu saves at once, like a paste from the keyboard.
 void contextMenuPasteSavesAtOnce(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);QList<QJsonObject> held;fixture.client.hold=[&held](const QString& method,const QJsonObject& params){if(method!="settings.save")return false;held.append(params);return true;};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();window.activateWindow();QVERIFY(putgd::test::waitForWindowActive(&window));
  // The paste replaces the selected text, so no edit of its own comes before it.
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");QVERIFY(bucket&&!bucket->text().isEmpty());bucket->setFocus();bucket->selectAll();PUTGD_TRY_VERIFY(bucket->hasFocus());
  QGuiApplication::clipboard()->setText("pasted-bucket");
  QTimer::singleShot(0,[]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* action:menu->actions())if(action->text().section('\t',0,0)==QCoreApplication::translate("QLineEdit","&Paste"))action->trigger();menu->close();});
  QContextMenuEvent event(QContextMenuEvent::Mouse,QPoint(4,4),bucket->mapToGlobal(QPoint(4,4)));QApplication::sendEvent(bucket,&event);
  QCOMPARE(bucket->text(),QString("pasted-bucket"));
  // Sent at once, not after the typing pause: the save in flight is the paste's.
  QCOMPARE(window.settings()->saveViewState()["stateError"].toString(),QString("request_awaiting_acceptance"));
  PUTGD_TRY_COMPARE(held.size(),qsizetype(1));
  QCOMPARE(held.first()["document"].toObject()["profiles"].toArray()[0].toObject()["settings"].toObject()["bucket"].toString(),QString("pasted-bucket"));
 }
 // #1704 (Sol T6): removing the destination an explicit recording route uses leaves no route to it
 // behind: a later route edit doesn't queue one that would wait forever, and nothing stays unsaved.
 void removingRecordingDestinationStrandsNoRoute(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto actions=doc["actions"].toObject();auto record=actions["record"].toObject();record["destination"]="upload";record["profileId"]="synthetic-third";actions["record"]=record;doc["actions"]=actions;
  {const auto saved=service.save(doc,{});QVERIFY2(saved,qPrintable(saved.error.message));}
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(2);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  PUTGD_TRY_VERIFY(!profileIds(service.document()).contains("synthetic-third"));
  auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");route->setCurrentIndex(route->findData("synthetic-alternate"));
  PUTGD_TRY_COMPARE(service.document()["captureDefaults"].toObject()["profileId"].toString(),QString("synthetic-alternate"));
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&!window.settings()->actionSaveError());
  QCOMPARE(service.document()["actions"].toObject()["record"].toObject()["destination"].toString(),QString("local"));
 }
 // #1704 (Sol T5): a restored draft that switched the default output from one destination to
 // another replays the destination with the profile, so it isn't left local by a writer elsewhere.
 void restoredRouteSwitchKeepsItsDestination(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("destinations");first.show();auto* route=first.settings()->findChild<QComboBox*>("defaultCaptureDestination");route->setCurrentIndex(route->findData("synthetic-alternate"));
   PUTGD_TRY_VERIFY(first.findChild<QPushButton*>("retryDestinationAutosave")->isVisible());checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));}
  auto elsewhere=service.document();elsewhere["captureDefaults"]=QJsonObject{{"destination","local"},{"profileId",QJsonValue::Null},{"publicationMode","default"}};QVERIFY(service.save(elsewhere,service.revision()));
  PUTGD_TRY_COMPARE(fixture.session.revision(),service.revision());
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("destinations");second.show();
  auto* retry=second.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY(service.document()["captureDefaults"].toObject()["profileId"]=="synthetic-alternate");
  QCOMPARE(service.document()["captureDefaults"].toObject()["destination"].toString(),QString("upload"));
 }
 // #1704 (Sol T7): a route to an add the resident refused, then a conflict and Retry saving: once
 // the add is fixed and saved, the route goes too.
 void routeToRefusedAddSurvivesRetry(){
  QTemporaryDir dir;CredentialStore secrets;S3Provider provider(secrets);SettingsService service(dir.filePath("config.json"),[&](auto,auto value){return provider.validateSettings(value);});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Second");dialog->accept();}});add->trigger();
  auto* status=window.findChild<QLabel*>("destinationStatus");PUTGD_TRY_VERIFY(status->text().contains("bucket"));
  auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");route->setCurrentIndex(route->findData("second"));
  auto elsewhere=service.document();auto preferences=elsewhere["preferences"].toObject();preferences["captureDelaySeconds"]=5;elsewhere["preferences"]=preferences;QVERIFY(service.save(elsewhere,service.revision()));
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY(!window.findChild<QWidget*>("destinationConflictBanner")->isVisible());
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);auto* bucket=window.findChild<QLineEdit*>("s3Bucket");bucket->setText("second-bucket");QMetaObject::invokeMethod(bucket,"editingFinished");
  PUTGD_TRY_COMPARE(service.document()["captureDefaults"].toObject()["profileId"].toString(),QString("second"));
 }
 // #1704 (Sol T9): a restored draft that makes an action inherit a new default output replays the
 // default output first, so the inheritance isn't refused and dropped.
 void restoredInheritanceReplaysDefaultFirst(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));
  QVERIFY(!service.document().contains("captureDefaults"));
  UiSessionFixture fixture(service,secrets);fixture.client.failOnce.insert("settings.save",Error{"synthetic_transport","Synthetic transport failure",{}});
  QJsonObject checkpoint;
  {MainWindow first(fixture.session);first.navigate("settings");first.show();auto* inherit=first.settings()->findChild<QCheckBox*>("useDefaultRegion");QVERIFY(inherit);if(inherit->isChecked())inherit->click();inherit->click();
   PUTGD_TRY_VERIFY(first.settings()->findChild<QPushButton*>("retryAutosave")->isVisible());checkpoint=first.settings()->saveViewState();QVERIFY(!checkpoint.contains("stateError"));
   QCOMPARE(checkpoint["draft"].toObject()["actions"].toObject()["region"].toObject()["destination"].toString(),QString("default"));}
  MainWindow second(fixture.session);QVERIFY(second.settings()->restoreViewState(checkpoint));second.navigate("settings");second.show();
  auto* retry=second.settings()->findChild<QPushButton*>("retryAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY(service.document()["actions"].toObject()["region"].toObject()["destination"]=="default"&&service.document().contains("captureDefaults"));
  PUTGD_TRY_VERIFY(second.settings()->flushAutosave()&&!second.settings()->actionSaveError());
 }
 // #1704 (CodeRabbit): removing the destination Clipboard uploads to, while another save is held,
 // then another writer moving Clipboard to a third destination: after Retry saving it stays there.
 void removedDestinationsRouteMovedElsewhereStays(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  QCOMPARE(service.document()["actions"].toObject()["clipboard"].toObject()["profileId"].toString(),QString("synthetic-third"));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* list=window.findChild<QListWidget*>("destinationList");auto* label=window.findChild<QLineEdit*>("destinationLabel");
  list->setCurrentRow(0);label->setText("First renamed");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  list->setCurrentRow(2);QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  auto elsewhere=service.document();auto actions=elsewhere["actions"].toObject();auto clipboard=actions["clipboard"].toObject();clipboard["profileId"]="synthetic-alternate";actions["clipboard"]=clipboard;elsewhere["actions"]=actions;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),!banner->isVisible()&&fixture.client.held.isEmpty()&&window.settings()->flushAutosave()&&!profileIds(service.document()).contains("synthetic-third")));
  QCOMPARE(service.document()["actions"].toObject()["clipboard"].toObject()["profileId"].toString(),QString("synthetic-alternate"));
 }
 // #1704 (CodeRabbit): an add queued behind another save, the default output routed to it, and the
 // add removed before it is sent: nothing of either goes. Another writer then routes the default
 // output to a third destination, and after Retry saving it stays there.
 void unsentAddsRouteMovedElsewhereStays(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* label=window.findChild<QLineEdit*>("destinationLabel");auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");QVERIFY(label&&route);
  label->setText("First renamed");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Later");dialog->accept();}});add->trigger();
  QVERIFY(route->findData("later")>=0);route->setCurrentIndex(route->findData("later"));
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  QVERIFY(route->findData("later")<0);
  auto elsewhere=service.document();auto capture=elsewhere["captureDefaults"].toObject();capture["profileId"]="synthetic-third";elsewhere["captureDefaults"]=capture;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),!banner->isVisible()&&fixture.client.held.isEmpty()&&window.settings()->flushAutosave()&&service.document()["profiles"].toArray()[0].toObject()["label"]=="First renamed"));
  QCOMPARE(service.document().value("captureDefaults").toObject().value("profileId"),QJsonValue(QStringLiteral("synthetic-third")));
  QVERIFY(!profileIds(service.document()).contains("later"));
 }
 // #1704 (CodeRabbit): an add removed while in flight that the resident saved, though its answer
 // was lost. The removal waits until the window has read the file again, so Retry saving clicked
 // before that read answers, or after it fails, never drops it; once the file shows the add as it
 // was sent, it is removed.
 void lostAddAnswerRemovalWaitsForTheFile_data(){QTest::addColumn<bool>("readFails");QTest::newRow("read held")<<false;QTest::newRow("read fails")<<true;}
 void lostAddAnswerRemovalWaitsForTheFile(){
  QFETCH(bool,readFails);
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);
  // The held requests' methods, in the order the fake resident holds them.
  QStringList methods;QJsonObject sent;bool holdReads=false;
  fixture.client.hold=[&](const QString& method,const QJsonObject& params){const bool hold=method=="settings.save"||(holdReads&&method=="ui.snapshot");if(hold){methods.append(method);if(method=="settings.save"&&sent.isEmpty())sent=params;}return hold;};
  const auto releaseFirst=[&](const QString& method){const int i=methods.indexOf(method);if(i<0)return false;methods.removeAt(i);return fixture.client.release(i);};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* add=window.findChild<QAction*>("addS3");QVERIFY(add);
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget)){dialog->setTextValue("Later");dialog->accept();}});add->trigger();
  PUTGD_TRY_COMPARE(methods.count("settings.save"),qsizetype(1));
  QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<QMessageBox*>(widget))message->button(QMessageBox::Yes)->click();});window.findChild<QPushButton*>("removeDestination")->click();
  // The resident saves the add, but its answer is lost, and the window's reads of the file wait.
  holdReads=true;
  {const auto saved=service.save(sent["document"].toObject(),service.revision());QVERIFY2(saved,qPrintable(saved.error.message));}QVERIFY(profileIds(service.document()).contains("later"));
  fixture.client.failOnce.insert("settings.save",Error{"client_unavailable","Synthetic lost answer",{}});QVERIFY(releaseFirst("settings.save"));
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible()&&methods.contains("ui.snapshot"));
  retry->click();
  if(readFails){
   fixture.client.failOnce.insert("ui.snapshot",Error{"client_unavailable","Synthetic read failure",{}});QVERIFY(releaseFirst("ui.snapshot"));
   // The removal stays pending: nothing is removed, and Retry saving is offered again.
   PUTGD_TRY_VERIFY(retry->isVisible()&&retry->isEnabled());
   PUTGD_VERIFY_STEADY(profileIds(service.document()).contains("later")&&!methods.contains("settings.save"),500);
   retry->click();
  }else PUTGD_VERIFY_STEADY(profileIds(service.document()).contains("later")&&!methods.contains("settings.save"),500);
  holdReads=false;
  PUTGD_TRY_VERIFY((releaseFirst("ui.snapshot")||releaseFirst("settings.save"),!profileIds(service.document()).contains("later")));
  PUTGD_TRY_VERIFY((releaseFirst("ui.snapshot")||releaseFirst("settings.save"),fixture.client.held.isEmpty()&&!retry->isVisible()&&window.settings()->flushAutosave()));
 }
 // #1704: the default route goes to a destination another writer then removes and routes past.
 // After Retry saving the form shows the file's route, not an empty choice, so picking "No
 // destination" is a change and saves.
 void routeToDestinationRemovedElsewhereShowsTheFilesRoute(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");auto* label=window.findChild<QLineEdit*>("destinationLabel");QVERIFY(route&&label);
  const auto filed=[&]{return service.document().value("captureDefaults").toObject().value("profileId");};
  route->setCurrentIndex(route->findData("synthetic-alternate"));
  PUTGD_TRY_VERIFY((fixture.client.release(),filed()==QJsonValue(QStringLiteral("synthetic-alternate"))));
  label->setText("First renamed");QMetaObject::invokeMethod(label,"editingFinished");
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto elsewhere=service.document();auto profiles=elsewhere["profiles"].toArray();for(int i=0;i<profiles.size();++i)if(profiles[i].toObject()["id"]=="synthetic-alternate"){profiles.removeAt(i);break;}elsewhere["profiles"]=profiles;
  auto capture=elsewhere["captureDefaults"].toObject();capture["profileId"]="synthetic-third";elsewhere["captureDefaults"]=capture;QVERIFY(service.save(elsewhere,service.revision()));
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");auto* banner=window.findChild<QWidget*>("destinationConflictBanner");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),!banner->isVisible()&&fixture.client.held.isEmpty()&&window.settings()->flushAutosave()));
  QCOMPARE(route->currentData().toString(),QString("synthetic-third"));
  route->setCurrentIndex(route->findData(QString()));
  PUTGD_TRY_VERIFY((fixture.client.release(),filed().isNull()));
 }
 // #1704 (CodeRabbit): with no default output in the file, the sharing mode shown is the Region
 // action's. Choosing only a destination doesn't send it, so a default output another writer
 // creates meanwhile keeps its own sharing mode after Retry saving.
 void legacySharingShownIsNoEdit(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::developmentTemplate();auto actions=doc["actions"].toObject();auto region=actions["region"].toObject();region["publicationMode"]="share";actions["region"]=region;doc["actions"]=actions;
  {const auto saved=service.save(doc,{});QVERIFY2(saved,qPrintable(saved.error.message));}QVERIFY(!service.document().contains("captureDefaults"));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* route=window.settings()->findChild<QComboBox*>("defaultCaptureDestination");route->setCurrentIndex(route->findData(QString()));
  PUTGD_TRY_COMPARE(fixture.client.held.size(),qsizetype(1));
  auto elsewhere=service.document();elsewhere["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","development-s3"},{"publicationMode","private"}};{const auto saved=service.save(elsewhere,service.revision());QVERIFY2(saved,qPrintable(saved.error.message));}
  QVERIFY(fixture.client.release());
  auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");PUTGD_TRY_VERIFY(retry->isVisible());retry->click();
  PUTGD_TRY_VERIFY((fixture.client.release(),service.document()["captureDefaults"].toObject()["destination"]=="local"));
  QCOMPARE(service.document()["captureDefaults"].toObject()["publicationMode"].toString(),QString("private"));
 }
 // #1678: the dashboard's S3 API address fills Account ID, Jurisdiction and Bucket, saved as one
 // edit. A refused fill saves none of it and leaves what was pasted showing, so the saved bucket
 // never pairs with an account it was not pasted with; nothing is saved just because it was shown.
 void cloudflareR2PasteSavesAccountJurisdictionAndBucketTogether(){
  QTemporaryDir dir;CredentialStore secrets;auto s3=std::make_shared<S3Provider>(secrets);R2Provider r2(s3);
  SettingsService service(dir.filePath("config.json"),[&](const QString& id,const QJsonObject& value){
   if(id==r2::providerId&&value["bucket"]=="refused-bucket")return Error{"s3_settings_invalid","Synthetic refusal of this bucket",{{"field","bucket"}}};
   return id==r2::providerId?r2.validateSettings(value):s3->validateSettings(value);});
  const QString oldAccount="0123456789abcdef0123456789abcdef",pastedAccount="fedcba9876543210fedcba9876543210",nextAccount="00112233445566778899aabbccddeeff";
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto settings=r2::defaults();settings["accountId"]=oldAccount;settings["bucket"]="old-bucket";
  profiles.append(QJsonObject{{"id","r2-lab"},{"label","R2 lab"},{"provider",r2::providerId},{"settings",settings},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});
  doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  const auto saved=[&]{for(const auto& profile:service.document()["profiles"].toArray())if(profile.toObject()["id"]=="r2-lab")return profile.toObject()["settings"].toObject();return QJsonObject{};};
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);
  auto* account=window.findChild<QLineEdit*>("r2AccountId");auto* bucket=window.findChild<QLineEdit*>("s3Bucket");auto* jurisdiction=window.findChild<QComboBox*>("r2Jurisdiction");
  auto* unitLine=window.findChild<QLabel*>("r2UnitStatus");QVERIFY(unitLine);
  PUTGD_TRY_COMPARE(account->text(),oldAccount);
  const auto shown=service.revision();PUTGD_COMPARE_STEADY(service.revision(),shown,300);
  // Ctrl+V over a selection fills all three at once; the save is refused, so none of them is saved.
  QGuiApplication::clipboard()->setText("https://"+pastedAccount.toUpper()+".eu.r2.cloudflarestorage.com/refused-bucket");
  account->setFocus();account->selectAll();QTest::keyClick(account,Qt::Key_V,Qt::ControlModifier);
  QCOMPARE(account->text(),pastedAccount);QCOMPARE(jurisdiction->currentData().toString(),QString("eu"));QCOMPARE(bucket->text(),QString("refused-bucket"));
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&unitLine->isVisible()&&unitLine->text().contains("Synthetic refusal"));
  QCOMPARE(saved()["accountId"].toString(),oldAccount);QCOMPARE(saved()["jurisdiction"].toString(),QString("default"));QCOMPARE(saved()["bucket"].toString(),QString("old-bucket"));
  QCOMPARE(account->text(),pastedAccount);QCOMPARE(bucket->text(),QString("refused-bucket"));
  // The answer writes no field message: the values are valid, and only the unit line says why they aren't saved.
  QVERIFY(!window.findChild<QLabel*>("s3BucketError")->isVisible());
  // Leaving the unchanged field does nothing.
  emit account->editingFinished();
  PUTGD_COMPARE_STEADY(saved()["bucket"].toString(),QString("old-bucket"),300);QVERIFY(unitLine->isVisible());
  // The context menu's Paste over a selection: a valid address saves all three together.
  QGuiApplication::clipboard()->setText("https://"+nextAccount+".r2.cloudflarestorage.com/good-bucket");
  account->selectAll();
  QTimer::singleShot(0,[]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* action:menu->actions())if(action->text().section('\t',0,0)==QCoreApplication::translate("QLineEdit","&Paste"))action->trigger();menu->close();});
  QContextMenuEvent event(QContextMenuEvent::Mouse,QPoint(4,4),account->mapToGlobal(QPoint(4,4)));QApplication::sendEvent(account,&event);
  PUTGD_TRY_COMPARE(saved()["bucket"].toString(),QString("good-bucket"));
  QCOMPARE(saved()["accountId"].toString(),nextAccount);QCOMPARE(saved()["jurisdiction"].toString(),QString("default"));
  PUTGD_TRY_VERIFY(!unitLine->isVisible());
  // #1699 Q5: an address with no bucket, for another account, empties Bucket: the bucket shown is the
  // old account's, and nothing is saved until one is entered for this account.
  QGuiApplication::clipboard()->setText("https://"+oldAccount+".r2.cloudflarestorage.com");
  account->setFocus();account->selectAll();QTest::keyClick(account,Qt::Key_V,Qt::ControlModifier);
  QCOMPARE(account->text(),oldAccount);QVERIFY(bucket->text().isEmpty());
  PUTGD_COMPARE_STEADY(saved()["accountId"].toString(),nextAccount,300);QCOMPARE(saved()["bucket"].toString(),QString("good-bucket"));
  PUTGD_TRY_VERIFY(unitLine->isVisible());
  QVERIFY(service.revision()!=shown);
 }
 // #1699: a Cloudflare R2 destination saves as one profile, latest state winning. A revert typed
 // while a save is in flight is sent once that save is answered, so what is saved ends as what is
 // shown; a second R2 destination saves on its own while the first's draft can't be saved.
 void cloudflareR2SavesLatestStateAndAddsBesideAnIncompleteDraft(){
  QTemporaryDir dir;CredentialStore secrets;auto s3=std::make_shared<S3Provider>(secrets);R2Provider r2(s3);
  SettingsService service(dir.filePath("config.json"),[&](const QString& id,const QJsonObject& value){return id==r2::providerId?r2.validateSettings(value):s3->validateSettings(value);});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto settings=r2::defaults();settings["accountId"]="0123456789abcdef0123456789abcdef";settings["bucket"]="old-bucket";
  profiles.append(QJsonObject{{"id","r2-lab"},{"label","R2 lab"},{"provider",r2::providerId},{"settings",settings},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});
  doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  const auto saved=[&](const QString& id){for(const auto& profile:service.document()["profiles"].toArray())if(profile.toObject()["id"]==id)return profile.toObject();return QJsonObject{};};
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  window.findChild<QListWidget*>("destinationList")->setCurrentRow(1);
  auto* bucket=window.findChild<QLineEdit*>("s3Bucket");PUTGD_TRY_COMPARE(bucket->text(),QString("old-bucket"));
  const auto type=[&](const QString& text){bucket->setFocus();bucket->setText(text);bucket->setModified(true);emit bucket->editingFinished();};
  fixture.client.replyDelayMs["settings.save"]=400;const auto before=service.revision();
  type("new-bucket");type("old-bucket");
  PUTGD_TRY_VERIFY(service.revision()!=before);PUTGD_TRY_VERIFY(window.settings()->flushAutosave());
  QCOMPARE(saved("r2-lab")["settings"].toObject()["bucket"].toString(),bucket->text());
  fixture.client.replyDelayMs.remove("settings.save");
  // An incomplete draft is not sent and says why; the new destination doesn't wait for it or carry it.
  type("");auto* unitLine=window.findChild<QLabel*>("r2UnitStatus");PUTGD_TRY_VERIFY(unitLine->isVisible());
  // #1699 Q4: an R2 destination isn't added until Account ID, Jurisdiction and Bucket are valid, so the
  // resident is never sent one it must refuse.
  QStringList sent;fixture.client.hold=[&](const QString& method,const QJsonObject& params){if(method=="settings.save")sent.append(QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact)));return false;};
  QJsonObject added;window.settings()->r2Command({{"action","add"},{"label","Second R2"}},[&](Error error,QJsonObject state){QVERIFY2(!error,qPrintable(error.message));added=state;});
  const auto second=added["profileId"].toString();QVERIFY(!second.isEmpty());
  PUTGD_COMPARE_STEADY(std::any_of(sent.cbegin(),sent.cend(),[&](const QString& doc){return doc.contains("\""+second+"\"");}),false,300);
  window.settings()->r2Command({{"action","paste"},{"text","https://00112233445566778899aabbccddeeff.eu.r2.cloudflarestorage.com/second-bucket"}},[](Error error,QJsonObject){QVERIFY2(!error,qPrintable(error.message));});
  PUTGD_TRY_COMPARE(saved(second)["settings"].toObject()["bucket"].toString(),QString("second-bucket"));
  QCOMPARE(saved(second)["provider"].toString(),r2::providerId);
  QCOMPARE(saved("r2-lab")["settings"].toObject()["bucket"].toString(),QString("old-bucket"));
 }
 // #1699 Q1: a destination another writer converted to Cloudflare R2 while this window showed it as
 // S3 is never converted back from here: an edit made in the stale form sends that edit, not the
 // whole old destination, even after the conflict and Retry saving.
 void conversionElsewhereIsNeverUndoneFromAStaleForm(){
  QTemporaryDir dir;CredentialStore secrets;auto s3=std::make_shared<S3Provider>(secrets);R2Provider r2(s3);
  SettingsService service(dir.filePath("config.json"),[&](const QString& id,const QJsonObject& value){return id==r2::providerId?r2.validateSettings(value):s3->validateSettings(value);});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* label=window.findChild<QLineEdit*>("destinationLabel");auto* retry=window.findChild<QPushButton*>("retryDestinationAutosave");QVERIFY(label&&retry);
  label->setFocus();label->setText("Renamed once");emit label->editingFinished();
  PUTGD_TRY_VERIFY(!fixture.client.held.isEmpty());
  // Elsewhere: the destination becomes Cloudflare R2 while this window's rename is in flight.
  auto doc=service.document();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();auto settings=r2::defaults();
  settings["accountId"]="0123456789abcdef0123456789abcdef";settings["bucket"]="elsewhere-bucket";profile["provider"]=r2::providerId;profile["settings"]=settings;profiles[0]=profile;doc["profiles"]=profiles;
  QVERIFY(service.save(doc,service.revision()));
  // The window learns of it as the resident's notice makes it: the accepted document is R2 now, while
  // the form still shows the S3 destination with this window's rename on top.
  fixture.client.hold={};QVERIFY(fixture.client.release());
  bool refreshed=false;fixture.session.refreshSnapshot([&](Error){refreshed=true;});PUTGD_TRY_VERIFY(refreshed);
  QCOMPARE(window.findChild<QComboBox*>("storageProvider")->currentData().toString(),QString("s3"));
  label->setFocus();label->setText("Renamed twice");emit label->editingFinished();
  PUTGD_TRY_VERIFY((retry->isVisible()?retry->click():void(),!retry->isVisible()&&window.settings()->flushAutosave()));
  const auto saved=service.document()["profiles"].toArray()[0].toObject();
  QCOMPARE(saved["provider"].toString(),r2::providerId);QCOMPARE(saved["settings"].toObject()["bucket"].toString(),QString("elsewhere-bucket"));
 }
 // #1678: an S3 destination on Cloudflare R2 becomes a Cloudflare R2 destination only when Move to
 // Cloudflare R2 is pressed, keeping its ID, routes and credentials; showing it saves nothing.
 void moveToCloudflareR2KeepsIdRoutesAndCredentials(){
  QTemporaryDir dir;CredentialStore secrets;auto s3=std::make_shared<S3Provider>(secrets);R2Provider r2(s3);
  SettingsService service(dir.filePath("config.json"),[&](const QString& id,const QJsonObject& value){return id==r2::providerId?r2.validateSettings(value):s3->validateSettings(value);});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();auto settings=profile["settings"].toObject();
  settings["endpoint"]="https://0123456789abcdef0123456789abcdef.eu.r2.cloudflarestorage.com";settings["region"]="Western North America (WNAM)";settings["bucket"]="lab-bucket";settings["aclMode"]="omit";settings["storageClass"]="STANDARD";
  // A Link domain S3 accepts (plain HTTP on loopback) and R2 refuses.
  settings["linkMode"]="public";settings["publicUrlBase"]="http://127.0.0.1:9000/pub";
  profile["settings"]=settings;profiles[0]=profile;doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  auto before=service.document();
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* move=window.findChild<QPushButton*>("moveToCloudflareR2");QVERIFY(move);PUTGD_TRY_VERIFY(move->isVisibleTo(&window));
  PUTGD_COMPARE_STEADY(service.document(),before,300);
  // #1699 Q2: what R2 would refuse is said first and nothing moves, so the move never saves without it.
  move->click();
  PUTGD_COMPARE_STEADY(service.document(),before,300);
  QVERIFY2(window.findChild<QLabel*>("destinationStatus")->text().startsWith("Before moving to Cloudflare R2:"),qPrintable(window.findChild<QLabel*>("destinationStatus")->text()));
  auto* link=window.findChild<QLineEdit*>("s3PublicUrlBase");link->setFocus();link->setText("https://pub-0123456789abcdef.r2.dev");emit link->editingFinished();
  PUTGD_TRY_COMPARE(service.document()["profiles"].toArray()[0].toObject()["settings"].toObject()["publicUrlBase"].toString(),QString("https://pub-0123456789abcdef.r2.dev"));
  settings["publicUrlBase"]="https://pub-0123456789abcdef.r2.dev";before=service.document();
  move->click();
  const auto moved=[&]{return service.document()["profiles"].toArray()[0].toObject();};
  PUTGD_TRY_COMPARE(moved()["provider"].toString(),r2::providerId);
  QCOMPARE(moved()["id"],profile["id"]);QCOMPARE(moved()["label"],profile["label"]);QCOMPARE(moved()["credentials"],profile["credentials"]);
  QCOMPARE(service.document()["actions"],before["actions"]);
  QCOMPARE(moved()["settings"].toObject()["accountId"].toString(),QString("0123456789abcdef0123456789abcdef"));
  QCOMPARE(r2::s3Settings(moved()["settings"].toObject())["endpoint"],settings["endpoint"]);
  QVERIFY(!move->isVisibleTo(&window));
 }
 // An import names a destination whose saved name is still the one Add destination offers a Custom uploader; a name
 // set since stays. Decided by the saved profile, never by reading the name field.
 void customUploaderImportNamesOnlyAFreshDestination(){
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;
  registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add("custom-http",std::make_shared<HttpUploaderProvider>(secrets));
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.setup.setNamedCredentials(http::namedCredentials);
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* addMenu=window.findChild<QMenu*>("destinationAddMenu");QVERIFY(addMenu);
  QAction* custom=nullptr;for(auto* action:addMenu->findChildren<QAction*>())if(action->data().toString()=="custom-http")custom=action;
  QVERIFY(custom);
  // Add destination asks for the name, offering the type's own: accepted as offered here, typed below.
  const auto answer=[](const QString& typed){QTimer::singleShot(0,[typed]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget);dialog&&dialog->isVisible()){if(!typed.isNull())dialog->setTextValue(typed);dialog->accept();}});};
  answer({});custom->trigger();
  auto* label=window.findChild<QLineEdit*>("destinationLabel");QVERIFY(label);
  const auto offered=std::find_if(SettingsWindow::destinationTypes().cbegin(),SettingsWindow::destinationTypes().cend(),[](const auto& type){return type.id=="custom-http";})->defaultName;
  PUTGD_TRY_COMPARE(label->text(),offered);
  auto* panel=window.findChild<CustomUploaderPanel*>("customUploaderEditor");PUTGD_TRY_VERIFY(panel&&panel->isVisible());
  const auto file=[](const char* name){return QByteArray("{\"Version\":\"16.1.0\",\"Name\":\"")+name+"\",\"DestinationType\":\"FileUploader\",\"RequestMethod\":\"POST\",\"RequestURL\":\"https://media.example.test/upload\",\"Body\":\"MultipartFormData\",\"FileFormName\":\"file\",\"URL\":\"{json:url}\"}";};
  QVERIFY(!panel->importBytes(file("Lab media")));
  QCOMPARE(label->text(),QString("Lab media"));
  // Named now: a second import keeps it. Named back to the offered name, it is a default destination again,
  // as before #2482.
  QVERIFY(!panel->importBytes(file("Other media")));
  QCOMPARE(label->text(),QString("Lab media"));
  label->setText(offered);
  QVERIFY(!panel->importBytes(file("Third media")));
  QCOMPARE(label->text(),QString("Third media"));
  // A name typed in the Add destination dialog stays too.
  answer(QStringLiteral("My uploader"));custom->trigger();
  PUTGD_TRY_COMPARE(label->text(),QString("My uploader"));
  QVERIFY(!panel->importBytes(file("Fourth media")));
  QCOMPARE(label->text(),QString("My uploader"));
 }
 // #2483: an import names a destination whose saved name is still the one Add destination offers, after the person
 // looks at another destination and comes back, after Settings reopens, and in a file saved by an older put.gd;
 // one renamed stays.
 void customUploaderImportNamesADefaultDestinationAfterSwitchingAway(){
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;
  registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add("custom-http",std::make_shared<HttpUploaderProvider>(secrets));
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});
  const auto offered=std::find_if(SettingsWindow::destinationTypes().cbegin(),SettingsWindow::destinationTypes().cend(),[](const auto& type){return type.id=="custom-http";})->defaultName;
  // A file from an older put.gd: a Custom uploader with the offered name and nothing else to say so.
  auto document=Settings::developmentTemplate();auto profiles=document["profiles"].toArray();
  profiles.append(QJsonObject{{"id","old-uploader"},{"label",offered},{"provider","custom-http"},{"settings",http::defaults()},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});
  document["profiles"]=profiles;QVERIFY(service.save(document,{}));
  UiSessionFixture fixture(service,secrets);fixture.setup.setNamedCredentials(http::namedCredentials);
  const auto file=[](const char* name){return QByteArray("{\"Version\":\"16.1.0\",\"Name\":\"")+name+"\",\"DestinationType\":\"FileUploader\",\"RequestMethod\":\"POST\",\"RequestURL\":\"https://media.example.test/upload\",\"Body\":\"MultipartFormData\",\"FileFormName\":\"file\",\"URL\":\"{json:url}\"}";};
  const auto saved=[&](const QString& id){for(const auto& value:service.document()["profiles"].toArray())if(value.toObject().value("id")==id)return value.toObject();return QJsonObject{};};
  QString first,kept,renamed;
  {
   MainWindow window(fixture.session);window.navigate("destinations");window.show();
   auto* addMenu=window.findChild<QMenu*>("destinationAddMenu");QVERIFY(addMenu);
   QAction* custom=nullptr;for(auto* action:addMenu->findChildren<QAction*>())if(action->data().toString()=="custom-http")custom=action;
   QVERIFY(custom);
   auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");auto* label=window.findChild<QLineEdit*>("destinationLabel");QVERIFY(shown&&label);
   const auto keepOffered=[]{QTimer::singleShot(0,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QInputDialog*>(widget);dialog&&dialog->isVisible())dialog->accept();});};
   // Two added with the name offered; the second is renamed afterwards.
   keepOffered();custom->trigger();PUTGD_TRY_COMPARE(label->text(),offered);first=shown->currentData().toString();
   keepOffered();custom->trigger();PUTGD_TRY_COMPARE(label->text(),offered);renamed=shown->currentData().toString();QVERIFY(renamed!=first);
   label->setText("Team uploads");
   // Away to the starting destination and back to the first: the import still names it.
   shown->setCurrentIndex(shown->findData("development-s3"));PUTGD_TRY_COMPARE(label->text(),saved("development-s3").value("label").toString());
   shown->setCurrentIndex(shown->findData(first));PUTGD_TRY_COMPARE(label->text(),offered);
   auto* panel=window.findChild<CustomUploaderPanel*>("customUploaderEditor");PUTGD_TRY_VERIFY(panel&&panel->isVisible());
   QVERIFY(!panel->importBytes(file("Lab media")));
   QCOMPARE(label->text(),QString("Lab media"));
   // The renamed one keeps its name across the same trip.
   shown->setCurrentIndex(shown->findData(renamed));PUTGD_TRY_COMPARE(label->text(),QString("Team uploads"));
   QVERIFY(!panel->importBytes(file("Other media")));
   QCOMPARE(label->text(),QString("Team uploads"));
   // A third, still named as offered, is left for a reopened Settings.
   keepOffered();custom->trigger();PUTGD_TRY_COMPARE(label->text(),offered);kept=shown->currentData().toString();
   PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&saved(kept).value("label").toString()==offered&&saved(renamed).value("label").toString()=="Team uploads"&&saved(first).value("label").toString()=="Lab media");
   // A default-named destination adds nothing the window's own checkpoint refuses (no stateError, which would block
   // closing the window and screen actions).
   const auto checkpoint=window.settings()->saveViewState();
   QVERIFY2(!checkpoint.contains("stateError"),qPrintable(checkpoint.value("stateError").toString()));
  }
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* shown=window.settings()->findChild<QComboBox*>("destinationProfile");auto* label=window.findChild<QLineEdit*>("destinationLabel");QVERIFY(shown&&label);
  shown->setCurrentIndex(shown->findData(kept));PUTGD_TRY_COMPARE(label->text(),offered);
  auto* panel=window.findChild<CustomUploaderPanel*>("customUploaderEditor");PUTGD_TRY_VERIFY(panel&&panel->isVisible());
  QVERIFY(!panel->importBytes(file("Third media")));
  QCOMPARE(label->text(),QString("Third media"));
  shown->setCurrentIndex(shown->findData(renamed));PUTGD_TRY_COMPARE(label->text(),QString("Team uploads"));
  QVERIFY(!panel->importBytes(file("Fourth media")));
  QCOMPARE(label->text(),QString("Team uploads"));
  // The older file's destination is named too.
  shown->setCurrentIndex(shown->findData("old-uploader"));PUTGD_TRY_COMPARE(label->text(),offered);
  QVERIFY(!panel->importBytes(file("Old media")));
  QCOMPARE(label->text(),QString("Old media"));
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&saved(kept).value("label").toString()=="Third media"&&saved("old-uploader").value("label").toString()=="Old media"&&saved(renamed).value("label").toString()=="Team uploads");
 }
 void customUploaderImportKeepsItsTokenOutOfSettingsAndCheckpoints(){
  const QByteArray token="PUTGD-SYNTHETIC-GUI-TOKEN-0123456789abcdef";
  QTemporaryDir dir;CredentialStore secrets;ProviderRegistry registry;
  registry.add("s3",std::make_shared<S3Provider>(secrets));registry.add("custom-http",std::make_shared<HttpUploaderProvider>(secrets));
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto values){return registry.validate(id,values);},nullptr,[&](auto id,auto reference){return registry.validateCredentials(id,reference);});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);fixture.setup.setNamedCredentials(http::namedCredentials);
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* provider=window.findChild<QComboBox*>("storageProvider");
  QVERIFY(provider->findData("custom-http")>=0);
  provider->setCurrentIndex(provider->findData("custom-http"));
  const auto saved=[&]{return service.document()["profiles"].toArray()[0].toObject();};
  PUTGD_TRY_COMPARE(saved()["provider"].toString(),QString("custom-http"));
  // A new one is saved with its defaults and says what it still needs.
  QCOMPARE(saved()["settings"].toObject(),http::defaults());
  auto* panel=window.findChild<CustomUploaderPanel*>("customUploaderEditor");QVERIFY(panel&&panel->isVisible());
  QVERIFY(!window.findChild<QLineEdit*>("credentialAccessKey")->isVisible());
  auto* mode=window.findChild<QComboBox*>("credentialMode");mode->setCurrentIndex(mode->findData("session"));emit mode->activated(mode->currentIndex());
  PUTGD_TRY_COMPARE(saved()["credentials"].toObject()["mode"].toString(),QString("session"));
  // The file repeats its token in the deletion URL, as XBackBone's does.
  const QByteArray file="{\"Version\":\"16.1.0\",\"Name\":\"Lab media\",\"DestinationType\":\"ImageUploader, FileUploader\",\"RequestMethod\":\"POST\",\"RequestURL\":\"https://media.example.test/upload\",\"Body\":\"MultipartFormData\",\"Arguments\":{\"file\":\"{filename}\",\"token\":\""+token+"\"},\"FileFormName\":\"upload\",\"URL\":\"{json:url}\",\"DeletionURL\":\"{json:url}/delete/"+token+"\"}";
  QVERIFY(!panel->importBytes(file));
  // The notice says what happened and never repeats the file's Name (#1614).
  auto* notice=window.findChild<QLabel*>("uploaderNotice");QVERIFY(notice);
  QVERIFY2(notice->text().startsWith("Imported uploader.")&&!notice->text().contains("Lab media"),qPrintable(notice->text()));
  PUTGD_TRY_COMPARE(saved()["settings"].toObject()["requestUrl"].toString(),QString("https://media.example.test/upload"));
  const auto settings=saved()["settings"].toObject();
  QCOMPARE(settings["arguments"].toArray(),QJsonArray({QJsonObject{{"name","file"},{"secret",false},{"value","{filename}"}},QJsonObject{{"name","token"},{"secret",true}}}));
  QCOMPARE(settings["deletionUrl"].toString(),QString("{json:url}/delete/{secret:arguments/token}"));
  QCOMPARE(settings["accepts"].toArray(),QJsonArray({"image","file"}));
  // Held in the window, masked, and nowhere else.
  QCOMPARE(panel->typedSecrets().value("arguments/token"),QString::fromLatin1(token));
  auto* value=window.findChild<QLineEdit*>("uploaderFieldValue1");QVERIFY(value);
  QCOMPARE(value->echoMode(),QLineEdit::Password);
  QVERIFY(window.settings()->hasCredentialInputs());
  QFile config(dir.filePath("config.json"));QVERIFY(config.open(QIODevice::ReadOnly));QVERIFY(!config.readAll().contains(token));config.close();
  const auto checkpoint=window.settings()->saveViewState();
  QVERIFY2(!checkpoint.contains("stateError"),qPrintable(checkpoint.value("stateError").toString()));
  QVERIFY(!QJsonDocument(checkpoint).toJson().contains(token));
  QVERIFY(!QJsonDocument(panel->state()).toJson().contains(token));
  QCOMPARE(panel->missingSecrets(),QStringList());
  // Stored for the session: the field empties and shows the value as stored.
  auto* store=window.findChild<QPushButton*>("storeCredentials");PUTGD_TRY_VERIFY(store->isEnabled());store->click();
  PUTGD_TRY_VERIFY(panel->typedSecrets().isEmpty());
  QVERIFY(value->text().isEmpty());
  const auto cached=secrets.cached("development-s3",saved()["credentials"].toObject());
  QVERIFY(cached);QCOMPARE(cached->values.value("arguments/token"),QString::fromLatin1(token));
  QVERIFY(!window.settings()->hasCredentialInputs());
  QVERIFY(config.open(QIODevice::ReadOnly));QVERIFY(!config.readAll().contains(token));config.close();
  QVERIFY(!QJsonDocument(window.settings()->saveViewState()).toJson().contains(token));
  // Plain HTTP beyond loopback is refused beside the address until the destination allows it.
  auto* url=window.findChild<QLineEdit*>("uploaderUrl");url->setText("http://media.example.test/upload");emit url->editingFinished();
  auto* problem=window.findChild<QLabel*>("uploaderUrlError");QVERIFY(problem);
  PUTGD_TRY_VERIFY(problem->isVisible()&&problem->text().contains("plain HTTP"));
  QCOMPARE(saved()["settings"].toObject()["requestUrl"].toString(),QString("https://media.example.test/upload"));
  auto* allow=window.findChild<QCheckBox*>("uploaderAllowHttp");QVERIFY(allow->isVisible());allow->click();
  PUTGD_TRY_COMPARE(saved()["settings"].toObject()["requestUrl"].toString(),QString("http://media.example.test/upload"));
  QCOMPARE(saved()["settings"].toObject()["allowInsecureHttp"].toBool(),true);
  // The deletion URL names this value, so it cannot stop being a secret: the change is
  // refused beside the form and the saved row stays as it was.
  auto* secret=window.findChild<QCheckBox*>("uploaderFieldSecret1");secret->click();
  auto* refused=window.findChild<QLabel*>("uploaderSecretsError");QVERIFY(refused);
  PUTGD_TRY_VERIFY(refused->isVisible()&&refused->text().contains("isn't stored"));
  QCOMPARE(saved()["settings"].toObject()["arguments"].toArray()[1].toObject(),QJsonObject({{"name","token"},{"secret",true}}));
 }
 // #1787: every ⓘ in Settings opens its explanation directly under its own field and a second
 // click hides it, including the boxed rows of Advanced connection settings.
 void helpOpensUnderItsOwnField(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(Settings::developmentTemplate(),{}));CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.resize(1100,800);window.show();
  QStringList checked,misplaced;
  auto check=[&](QScrollArea* scroll){
   for(auto* help:scroll->widget()->findChildren<QToolButton*>()){
    const auto controlName=help->property("settingHelpFor").toString();if(controlName.isEmpty()||!help->isVisible())continue;
    QWidget* control=nullptr;for(auto* candidate:scroll->widget()->findChildren<QWidget*>(controlName))if(candidate->isVisible()){control=candidate;break;}
    if(!control)continue;
    scroll->ensureWidgetVisible(control,0,200);help->setChecked(true);putgd::test::settle(30);
    auto* note=help->property("inlineHelp").value<QLabel*>();
    const auto top=[&](QWidget* w){return w->mapTo(scroll->widget(),QPoint(0,0)).y();};
    // Directly under the field: below it, before the next row's control, and in the field's column.
    QString problem;
    if(!note||!note->isVisible())problem="not shown";
    else{
     const int below=top(note)-(top(control)+control->height());
     const int left=note->mapTo(scroll->widget(),QPoint(0,0)).x(),controlLeft=control->mapTo(scroll->widget(),QPoint(0,0)).x();
     if(below<-1||below>Ui::scaled(40))problem=QString("%1 px below the field").arg(below);
     else if(left+note->width()<controlLeft||left>controlLeft+control->width())problem="outside the field's column";
     else if(note->width()<Ui::scaled(160))problem=QString("only %1 px wide").arg(note->width());
     // #1793: no blank line around the text. The custom endpoint's note was 85 px taller than
     // its wrapped lines and the file-name pattern's 17 px, because a form row without a label
     // never shrinks below its size hint.
     else if(const int extra=note->height()-note->heightForWidth(note->width());extra>=note->fontMetrics().lineSpacing())problem=QString("%1 px taller than its text").arg(extra);
     // Its own row: a form row of its own, or a container that holds no other setting with an ⓘ.
     else if(const auto forms=note->parentWidget()->findChildren<QFormLayout*>();std::none_of(forms.cbegin(),forms.cend(),[&](auto* form){return form->indexOf(note)>=0;}))for(auto* other:scroll->widget()->findChildren<QToolButton*>())if(const auto name=other->property("settingHelpFor").toString();!name.isEmpty()&&name!=controlName)
      for(auto* field:scroll->widget()->findChildren<QWidget*>(name))if(note->parentWidget()->isAncestorOf(field)){problem="shares a row with "+name;break;}
    }
    if(!problem.isEmpty()){QStringList chain;for(auto* w=note?note->parentWidget():nullptr;w&&w!=scroll->widget();w=w->parentWidget())chain<<(w->objectName().isEmpty()?QString(w->metaObject()->className()):w->objectName());misplaced<<controlName+": "+problem+" ["+chain.join(" < ")+"]";}
    help->setChecked(false);putgd::test::settle(10);if(note&&note->isVisible())misplaced<<controlName+": still shown after a second click";
    checked<<controlName;
   }
  };
  window.navigate("destinations");
  auto* advanced=window.findChild<QToolButton*>("advancedSettings");QVERIFY(advanced);advanced->setChecked(true);putgd::test::settle(30);
  auto* destinations=qobject_cast<QScrollArea*>(window.findChild<QWidget*>("s3StorageClass")->parentWidget());
  for(auto* w=window.findChild<QWidget*>("s3StorageClass");w&&!destinations;w=w->parentWidget())destinations=qobject_cast<QScrollArea*>(w);
  QVERIFY(destinations);check(destinations);
  QVERIFY2(window.findChild<QToolButton*>("s3StorageClassHelp"),"Storage class has an ⓘ");
  window.navigate("settings");auto* tabs=window.findChild<QTabWidget*>("settingsTabs");QVERIFY(tabs);
  for(int i=0;i<tabs->count();++i)if(auto* scroll=qobject_cast<QScrollArea*>(tabs->widget(i))){tabs->setCurrentIndex(i);putgd::test::settle(30);check(scroll);}
  for(const auto* name:{"s3StorageClass","s3ConnectTimeoutMsControl","s3RequestTimeoutMsControl","s3LowSpeedBytesPerSecondControl","s3LowSpeedTimeSecondsControl","s3Addressing","credentialReference","customEndpoint","customFileNamePatternToggle"})QVERIFY2(checked.contains(name),qPrintable(QString("%1 checked; got %2").arg(name,checked.join(", "))));
  QVERIFY2(checked.size()>=20,qPrintable("only checked "+checked.join(", ")));
  QVERIFY2(misplaced.isEmpty(),qPrintable(misplaced.join("\n")));
 }
 // #2088: Add destination, Storage service and the backing provider selector share one grouped,
 // alphabetically ordered list; section headers render visibly and keyboard navigation skips them.
 void addDestinationAndServiceMenusMatchSingleOrderedCatalog(){
  const auto& types=SettingsWindow::destinationTypes();
  QCOMPARE(types.size(),15);
  const QStringList expectedIds{"s3","backblaze-b2","cloudflare-r2","gcs","dropbox","google-drive","nextcloud","proton-drive","sftp","uguu","webdav","catbox","litterbox","imgur","custom-http"};
  const QStringList expectedLabels{"Amazon S3 / S3-compatible","Backblaze B2","Cloudflare R2","Google Cloud Storage","Dropbox","Google Drive","Nextcloud","Proton Drive","SFTP","Uguu","WebDAV","Catbox","Litterbox (temporary)","Imgur","Custom uploader (HTTP)"};
  const QStringList expectedGroups{"Object storage","Object storage","Object storage","Object storage","Cloud drives","Cloud drives","Cloud drives","Cloud drives","File servers","File servers","File servers","Public file hosts","Public file hosts","Image hosts",{}};
  QStringList ids,labels,groups;
  for(const auto& t:types){ids<<t.id;labels<<t.label;groups<<t.group;}
  QCOMPARE(ids,expectedIds);
  QCOMPARE(labels,expectedLabels);
  QCOMPARE(groups,expectedGroups);
  // Every group is sorted alphabetically by label.
  for(int i=1;i<types.size();++i)if(types[i].group==types[i-1].group)QVERIFY2(types[i-1].label.compare(types[i].label,Qt::CaseInsensitive)<0,qPrintable(types[i-1].label+" vs "+types[i].label));

  QTemporaryDir dir;CredentialStore secrets;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();

  auto* addButton=window.findChild<QPushButton*>("addS3Destination");QVERIFY(addButton&&addButton->menu());
  auto* addMenu=addButton->menu();QCOMPARE(addMenu->objectName(),QString("destinationAddMenu"));
  auto* serviceMenu=window.findChild<QMenu*>("storageServiceMenu");QVERIFY(serviceMenu);
  auto* providerCombo=window.findChild<QComboBox*>("storageProvider");QVERIFY(providerCombo);

  const auto menuEntries=[](QMenu* menu){
   QStringList entries;
   for(auto* action:menu->actions()){
    if(action->text()=="Import development S3")break;
    entries<<(action->isSeparator()?(action->text().isEmpty()?QStringLiteral("---"):QStringLiteral("[%1]").arg(action->text())):action->text());
   }
   while(!entries.isEmpty()&&entries.last()=="---")entries.removeLast();
   return entries;
  };
  const QStringList expectedMenu{
   "[Object storage]","Amazon S3 / S3-compatible","Backblaze B2","Cloudflare R2","Google Cloud Storage",
   "[Cloud drives]","Dropbox","Google Drive","Nextcloud","Proton Drive",
   "[File servers]","SFTP","Uguu","WebDAV",
   "[Public file hosts]","Catbox","Litterbox (temporary)",
   "[Image hosts]","Imgur",
   "---","Custom uploader (HTTP)"
  };
  QCOMPARE(menuEntries(addMenu),expectedMenu);
  QCOMPARE(menuEntries(serviceMenu),expectedMenu);

  QStringList comboIds,comboLabels;
  for(int i=0;i<providerCombo->count();++i){comboIds<<providerCombo->itemData(i).toString();comboLabels<<providerCombo->itemText(i);}
  QCOMPARE(comboIds,expectedIds);
  QCOMPARE(comboLabels,expectedLabels);

  // Section headers render visibly in both dark and light schemes, are taller than plain 9 px
  // separators, and keyboard navigation skips them straight to the first real entry.
  for(const auto scheme:{Theme::Scheme::Dark,Theme::Scheme::Light}){
   Theme::setScheme(scheme);
   addMenu->popup(window.mapToGlobal(QPoint(20,20)));
   putgd::test::settle(40);
   const auto actions=addMenu->actions();
   QVERIFY(actions.size()>=21);
   const QRect firstSection=addMenu->actionGeometry(actions[0]);
   const QRect laterSection=addMenu->actionGeometry(actions[5]);
   const QRect plainSep=addMenu->actionGeometry(actions[19]);
   QVERIFY2(firstSection.height()>plainSep.height(),qPrintable(QString("first %1 <= plain %2").arg(firstSection.height()).arg(plainSep.height())));
   QVERIFY2(laterSection.height()>firstSection.height(),qPrintable(QString("later %1 <= first %2").arg(laterSection.height()).arg(firstSection.height())));
   const QImage rendered=addMenu->grab().toImage().convertToFormat(QImage::Format_ARGB32);
   const auto bg=Theme::current().surfaceRaised.rgb();
   auto inkCount=[&](const QRect& rect){
    int ink=0;
    for(int y=qMax(0,rect.top());y<=qMin(rendered.height()-1,rect.bottom());++y)
     for(int x=qMax(0,rect.left());x<=qMin(rendered.width()-1,rect.right());++x)
      if(rendered.pixel(x,y)!=bg)++ink;
    return ink;
   };
   QVERIFY2(inkCount(firstSection)>30,qPrintable(QString("scheme %1: Object storage header drew only %2 ink px").arg(int(scheme)).arg(inkCount(firstSection))));
   QVERIFY2(inkCount(laterSection)>30,qPrintable(QString("scheme %1: Cloud drives header drew only %2 ink px").arg(int(scheme)).arg(inkCount(laterSection))));
   QTest::keyClick(addMenu,Qt::Key_Down);
   QVERIFY(addMenu->activeAction());
   QCOMPARE(addMenu->activeAction()->text(),QString("Amazon S3 / S3-compatible"));
   addMenu->close();
  }
  Theme::setScheme(Theme::Scheme::Dark);

  // Triggering a non-S3 entry creates that provider directly with its expected default name.
  auto* addB2=addMenu->findChild<QAction*>("addBackblazeB2");QVERIFY(addB2);
  QString offeredDefault;
  QTimer::singleShot(0,[&]{for(auto* w:QApplication::topLevelWidgets())if(auto* d=qobject_cast<QInputDialog*>(w)){offeredDefault=d->textValue();d->setTextValue("My B2");d->accept();}});
  addB2->trigger();
  QCOMPARE(offeredDefault,QString("Backblaze B2"));
  QCOMPARE(providerCombo->currentData().toString(),QString("backblaze-b2"));
  QCOMPARE(window.findChild<QLineEdit*>("destinationLabel")->text(),QString("My B2"));
 }
};
QTEST_MAIN(SettingsGui)
#include "test_settings_destination_drafts.moc"
