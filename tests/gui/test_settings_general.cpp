#include <QLibraryInfo>
#include <QVersionNumber>
#include <QSpinBox>
#include "Announcements.h"
#include "SettingsGuiFixture.h"
#include "ui/Theme.h"
#include "app/DiagnosticsBundle.h"
#include "app/UpdateService.h"
#include "core/Log.h"
#include "core/SystemUpdates.h"
#include "storage/b2/B2Provider.h"
#include "storage/proton/ProtonProvider.h"
#include "ui/ShortcutEditor.h"
#include "ui/Ui.h"
#include "ui/ViewState.h"
#include <limits>
#include "putgd/strings/settings.h"
#include <QAccessible>
#include <QClipboard>
#include <QDialog>
#include <QKeyEvent>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QToolButton>
namespace {
// A value the configuration schema allows; an object gets every property it lists.
QJsonValue schemaSample(const QJsonObject& root,QJsonObject schema){
 if(schema.contains("$ref"))schema=root["$defs"].toObject()[schema["$ref"].toString().section('/',-1)].toObject();
 if(schema.contains("default"))return schema["default"];
 if(schema.contains("enum"))return schema["enum"].toArray().first();
 if(!schema.contains("type"))return schemaSample(root,schema["anyOf"].toArray().first().toObject());
 const auto type=schema["type"].isArray()?schema["type"].toArray().first().toString():schema["type"].toString();
 if(type=="object"){QJsonObject all;const auto properties=schema["properties"].toObject();for(auto it=properties.begin();it!=properties.end();++it)all[it.key()]=schemaSample(root,it.value().toObject());return all;}
 if(type=="array")return QJsonArray{schemaSample(root,schema["items"].toObject())};
 if(type=="boolean")return true;
 if(type=="integer")return schema["minimum"];
 for(const auto* text:{"/sample","eng","#dc2626"})if(QRegularExpression(schema["pattern"].toString()).match(text).hasMatch())return text;
 return {};
}
}
class SettingsGui:public QObject {
 Q_OBJECT
private slots:
 void appearanceControlsFollowOneBoundChoice(){
  QTemporaryDir dir;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* setting=window.findChild<QComboBox*>("appearanceTheme");
  QVERIFY(setting);
  const auto checkThemeRow=[&]{
   QJsonObject page,theme;
   window.settings()->settingsPageCommand({{"action","inspect"},{"page","General"}},[&](Error e,QJsonObject result){QVERIFY(!e);page=result;});
   for(const auto& card:page["cards"].toArray())
    for(const auto& row:card.toObject()["rows"].toArray())
     if(row.toObject()["control"]=="appearanceTheme")theme=row.toObject();
   QCOMPARE(theme["kind"].toString(),QString("choice"));
   QCOMPARE(theme["value"].toString(),setting->currentText());
   QVERIFY(theme["enabled"].toBool());
  };
  checkThemeRow();
  QVERIFY(setting->isHidden());
  auto* dark=window.findChild<QRadioButton*>("schemeCard_dark");
  auto* light=window.findChild<QRadioButton*>("schemeCard_light");
  QVERIFY(dark&&light&&dark->isVisible()&&light->isVisible());
  dark->setFocus();QTest::keyClick(dark,Qt::Key_Space);
  QCOMPARE(setting->currentData().toString(),QString("dark"));
  setting->setCurrentIndex(setting->findData("light"));
  QVERIFY(light->isChecked()&&!dark->isChecked());
  checkThemeRow();
  PUTGD_TRY_COMPARE(service.document()["preferences"].toObject()["appearance"].toObject()["theme"].toString(),QString("light"));
 }
 // #2816: a setting kept in an optional group goes back to its default after a change, whether the
 // change was saved first or is still being saved. Without its key the file would be refused.
 void aGroupedSettingGoesBackToItsDefault_data(){
  QTest::addColumn<QString>("changed");QTest::addColumn<QString>("original");QTest::addColumn<QString>("group");QTest::addColumn<QJsonObject>("before");QTest::addColumn<QJsonObject>("after");QTest::addColumn<bool>("saved");
  for(const bool saved:{true,false}){
   const char* when=saved?"after saving":"while saving";
   for(const char* theme:{"dark","light"})QTest::addRow("%s theme, %s",theme,when)<<QString("schemeCard_%1").arg(theme)<<"schemeCard_system"<<"appearance"<<QJsonObject{{"theme",theme}}<<QJsonObject{{"theme","system"}}<<saved;
   QTest::addRow("debug logging, %s",when)<<"debugLogging"<<"debugLogging"<<"diagnostics"<<QJsonObject{{"debugLogging",true}}<<QJsonObject{{"debugLogging",false}}<<saved;
  }
 }
 void aGroupedSettingGoesBackToItsDefault(){
  QFETCH(QString,changed);QFETCH(QString,original);QFETCH(QString,group);QFETCH(QJsonObject,before);QFETCH(QJsonObject,after);QFETCH(bool,saved);
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  const auto stored=[&]{return service.document()["preferences"].toObject()[group].toObject();};
  QVERIFY(!service.document()["preferences"].toObject().contains(group));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);QJsonObject checkpoint;
  // The first window starts from a file without the group; the second opens from the first one's
  // checkpoint, as Settings does when it was closed and opened again.
  for(int opened=0;opened<2;++opened){
   MainWindow window(fixture.session);auto* settings=window.settings();if(opened)QVERIFY(settings->restoreViewState(checkpoint));
   window.navigate("settings");window.show();
   auto* change=window.findChild<QAbstractButton*>(changed);auto* back=window.findChild<QAbstractButton*>(original);auto* status=window.findChild<QLabel*>("settingsStatus");QVERIFY(change&&back&&status);
   const auto settled=[&]{
    QVERIFY2(status->property("feedbackTone").toString()!="error",qPrintable(status->text()));
    const auto unsaved=settings->actionSaveError();QVERIFY2(!unsaved,qPrintable(unsaved.message));
    QCOMPARE(back->isChecked(),change!=back);
   };
   if(opened)settled();
   if(QTest::currentTestFailed())return;
   for(int round=0;round<2;++round){
    change->click();
    if(saved)PUTGD_TRY_COMPARE(stored(),before);
    back->click();
    PUTGD_TRY_VERIFY(settings->flushAutosave());
    settled();if(QTest::currentTestFailed())return;
    QCOMPARE(stored(),after);
   }
   checkpoint=settings->saveViewState();
  }
 }
 // #2803: a change made while the file can't be loaded keeps that file, and Settings says where.
 void aChangeKeepsAnUnreadableFileAndSaysWhere(){
  QTemporaryDir dir;const auto path=dir.filePath("config.json");
  auto old=Settings::defaults();auto actions=old["actions"].toObject();actions["fromanewerversion"]=QJsonObject{{"shortcut",""}};old["actions"]=actions;
  const auto bytes=QJsonDocument(old).toJson();{QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));QCOMPARE(file.write(bytes),bytes.size());}
  SettingsService service(path,[](auto,auto){return Error{};});CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* line=window.findChild<QLabel*>("configFileError");QVERIFY(line&&line->isVisible());
  QVERIFY(line->text().startsWith("Couldn't load the configuration file")&&line->text().endsWith(strings::settings::settings_window::config_copied_before_saving()));
  auto* notifications=window.findChild<QCheckBox*>("notifications");QVERIFY(notifications);notifications->click();
  PUTGD_TRY_VERIFY(!service.snapshot().notifications&&window.settings()->flushAutosave());
  const auto copies=QDir(dir.path()).entryInfoList({"config.unreadable-*.json"},QDir::Files);QCOMPARE(copies.size(),1);
  QFile copy(copies.first().filePath());QVERIFY(copy.open(QIODevice::ReadOnly));QCOMPARE(copy.readAll(),bytes);
  PUTGD_TRY_COMPARE(line->accessibleName(),strings::settings::settings_window::config_copy_kept(copies.first().filePath()));
  QVERIFY(line->isVisible());QCOMPARE(line->property("visualRole").toString(),QString("secondary"));
  // Once the user moves or removes the copy, nothing names it.
  QVERIFY(QFile::remove(copies.first().filePath()));PUTGD_TRY_VERIFY(line->isHidden());QVERIFY(!service.metadata().contains("unreadableCopy"));
 }
 // #2803: back on this version after an older one saved its defaults, Updates still says where the
 // settings from before the switch are, until that copy is gone.
 void updatesNamesTheCopyFromBeforeAnOlderVersion(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  const auto old=[&]{QFile f(service.path());return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();}();
  QVERIFY(!service.copyForOlderVersion());QVERIFY(service.save(Settings::defaults(),service.revision()));
  SettingsService returned(service.path(),[](auto,auto){return Error{};});CredentialStore secrets;UiSessionFixture fixture(returned,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* line=window.findChild<QLabel*>("olderVersionCopy");QVERIFY(line);
  const auto copies=QDir(dir.path()).entryInfoList({"config.before-older-version-*.json"},QDir::Files);QCOMPARE(copies.size(),1);const auto path=copies.first().filePath();
  PUTGD_TRY_COMPARE(line->accessibleName(),strings::settings::settings_window::older_version_copy(path));QVERIFY(!line->isHidden());
  {QFile copy(path);QVERIFY(copy.open(QIODevice::ReadOnly));QCOMPARE(copy.readAll(),old);}
  QVERIFY(QFile::remove(path));PUTGD_TRY_VERIFY(line->isHidden());
 }
 // #2803: the switch shows that line while Settings is open. Its row is as tall as its text at the
 // width it gets, like the rows around it.
 void theCopyLineAppearsWithoutEmptySpace(){
  QTemporaryDir dir;const auto folder=dir.filePath(QString("a-long-folder-name-").repeated(5));QVERIFY(QDir().mkpath(folder));
  SettingsService service(folder+"/config.json",[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.resize(1440,880);window.navigate("settings");QVERIFY(window.settings()->showPage("General"));window.show();
  auto* line=window.findChild<QLabel*>("olderVersionCopy");QVERIFY(line);QVERIFY(line->isHidden());QVERIFY(!service.copyForOlderVersion());PUTGD_TRY_VERIFY(line->isVisible());
  // Two lines or more, so the width matters.
  PUTGD_TRY_VERIFY(line->heightForWidth(line->width())>line->minimumHeight());
  PUTGD_TRY_COMPARE(line->height(),line->heightForWidth(line->width()));
 }
 // #2803: 26.1220.8990 could save an empty shortener list. A save drops it, and the window must
 // not take its own older draft for an unsaved change that conflicts with the next one.
 void droppingAnEmptyShortenerListLeavesNothingUnsaved(){
  QTemporaryDir dir;const auto path=dir.filePath("config.json");
  auto old=Settings::defaults();old["shorteners"]=QJsonArray{};old["clipboardShortener"]=QJsonValue::Null;
  {QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));QVERIFY(file.write(QJsonDocument(old).toJson())>0);}
  SettingsService service(path,[](auto,auto){return Error{};});QVERIFY(!service.revision().isEmpty());CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* notifications=window.findChild<QCheckBox*>("notifications");QVERIFY(notifications);notifications->click();
  PUTGD_TRY_VERIFY(!service.snapshot().notifications&&window.settings()->flushAutosave());
  QVERIFY(!window.settings()->saveViewState()["dirty"].toBool());
  QVERIFY(service.patch({{"preferences",QJsonObject{{"notifications",true}}}},service.revision()));
  PUTGD_TRY_VERIFY(notifications->isChecked());QVERIFY(!window.settings()->saveViewState()["conflict"].toBool());
 }
 // #3140: clicking the share choice that is already selected keeps it selected.
 void protonShareChoiceStaysSelectedWhenClickedAgain(){
  QTemporaryDir dir;CredentialStore secrets;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto proton=profiles[0].toObject();auto settings=ProtonProvider::defaults();settings["shareByDefault"]=false;proton["provider"]="proton-drive";proton["settings"]=settings;profiles[0]=proton;doc["profiles"]=profiles;QVERIFY(service.save(doc,{}));
  UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("destinations");window.show();
  auto* share=window.findChild<QRadioButton*>("protonCreateShareLink");auto* keep=window.findChild<QRadioButton*>("protonKeepPrivate");QVERIFY(share&&keep);
  QVERIFY(keep->isChecked()&&!share->isChecked());
  for(auto* choice:{keep,share}){for(int n=0;n<2;++n){choice->click();QVERIFY(choice->isChecked());QCOMPARE(share->isChecked(),choice==share);QCOMPARE(keep->isChecked(),choice==keep);}}
 }
 // Opening Settings on an existing configuration (mixed providers, an action
 // routed to a non-default destination) rewrites nothing: routes stay as saved.
 void openingExistingConfigurationPreservesExactFileAndRoutes(){
  QTemporaryDir dir;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto profiles=doc["profiles"].toArray();
  auto proton=profiles[1].toObject();proton["provider"]="proton-drive";proton["settings"]=ProtonProvider::defaults();profiles[1]=proton;
  auto backblaze=profiles[2].toObject();backblaze["provider"]="backblaze-b2";auto settings=b2::defaults();settings["bucket"]="synthetic-bucket";backblaze["settings"]=settings;profiles[2]=backblaze;
  doc["profiles"]=profiles;
  QVERIFY(service.save(doc,{}));
  QFile file(service.path());QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();file.close();
  const auto revision=service.revision();
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  int writes=0;
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method=="settings.save"||method=="settings.patch")++writes;};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  QCOMPARE(window.findChild<QListWidget*>("destinationList")->count(),doc["profiles"].toArray().size());
  const auto state=window.settings()->saveViewState();QVERIFY(!state.contains("stateError"));
  MainWindow reopened(fixture.session);QVERIFY(reopened.settings()->restoreViewState(state));
  fixture.session.invalidate();PUTGD_COMPARE_STEADY(writes,0,650);
  QCOMPARE(writes,0);QCOMPARE(service.document(),doc);QCOMPARE(service.revision(),revision);
  QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),bytes);
 }
 void storageReusesUnchangedTotalsAndRecountsAfterClear(){
  namespace labels=putgd::strings::settings::settings_window;
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  PUTGD_TRY_VERIFY(fixture.operations().ready());
  HistoryStore journal(fixture.operations().databasePath());
  Operation op;op.id=QUuid::createUuid().toString(QUuid::WithoutBraces);op.created="2026-01-01T00:00:00.000Z";
  op.restore(OperationState::Completed);op.settings=service.snapshot();
  OperationItem item;item.artifact.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
  item.artifact.name="one.png";item.artifact.category="images";item.artifact.mime="image/png";item.uploadStatus="local_only";
  op.items={item};QVERIFY(!journal.saveOperation(op));
  int checks=0,other=0;
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& params){
   if(method!="history.previews")return;
   if(params["action"]=="usage")++checks;else if(params["action"]!="status")++other;
  };
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* label=window.findChild<QLabel*>("previewUsage");
  auto* cancel=window.findChild<QPushButton*>("cancelPreviews");QVERIFY(label&&cancel);
  auto reopen=[&]{window.settings()->showPage("Capture");window.settings()->showPage("Advanced");};
  for(int i=0;i<4;++i)reopen();
  PUTGD_TRY_VERIFY(cancel->isVisible());
  QCOMPARE(cancel->text(),labels::preview_cancel_check());
  QCOMPARE(label->text(),labels::preview_check_storage("0"));
  auto totals=[](const QString& missing){const auto none=ByteSize::fileSummary(0);return labels::preview_usage("0",none,"0",none,missing);};
  PUTGD_TRY_COMPARE(label->text(),totals("1"));QCOMPARE(checks,1);
  reopen();PUTGD_VERIFY_STEADY(checks==1,250);
  window.settings()->showPage("Capture");
  bool cleared=false;
  fixture.session.request("history.clear",{},&window,[&](Error e,QJsonObject){cleared=!e;});
  PUTGD_TRY_VERIFY(cleared);
  for(int i=0;i<4;++i)reopen();
  PUTGD_TRY_COMPARE(label->text(),totals("0"));
  QCOMPARE(checks,2);QCOMPARE(other,0);
  // A different client can replace the displayed job while Advanced stays open.
  bool accepted=false;
  fixture.session.request("history.previews",{{"action","clearDetails"},{"confirm",true}},&window,
    [&](Error e,QJsonObject){accepted=!e;});
  PUTGD_TRY_VERIFY(accepted);
  PUTGD_TRY_COMPARE(checks,3);
  PUTGD_TRY_COMPARE(label->text(),totals("0"));
  QCOMPARE(other,1);
 }
 void managePreviewStorage(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Capture"));window.show();
  auto* keep=window.findChild<QCheckBox*>("keepHistoryThumbnails");
  auto* manage=window.findChild<QPushButton*>("manageHistoryPreviews");
  QVERIFY(keep&&keep->isChecked()&&manage);keep->click();
  PUTGD_TRY_VERIFY(!service.snapshot().keepHistoryThumbnails);
  manage->click();
  auto* scan=window.findChild<QPushButton*>("scanPreviews");
  auto* usage=window.findChild<QLabel*>("previewUsage");
  auto* remote=window.findChild<QCheckBox*>("downloadPreviews");
  QVERIFY(scan&&usage&&remote);PUTGD_TRY_VERIFY(scan->isVisible()&&scan->isEnabled()&&!usage->text().isEmpty());
  QVERIFY(!remote->isChecked());scan->click();PUTGD_TRY_VERIFY(scan->isEnabled());
  auto* unlimited=window.findChild<QCheckBox*>("unlimitedPreviews");QVERIFY(unlimited);
  unlimited->click();PUTGD_TRY_COMPARE(service.snapshot().previewCacheBytes,std::numeric_limits<qint64>::max());
  auto* choice=window.findChild<QComboBox*>("previewCacheChoice");QVERIFY(choice);
  for(int mb:{0,256,512,1024,2048}){
   const int index=choice->findData(QString::number(mb));QVERIFY(index>=0);
   choice->setCurrentIndex(index);choice->activated(index);
   PUTGD_TRY_COMPARE(service.snapshot().previewCacheBytes,qint64(mb)*1024*1024);
   QCOMPARE(unlimited->isEnabled(),mb>0);QVERIFY(!unlimited->isChecked());
  }
  choice->setCurrentIndex(choice->count()-1);choice->activated(choice->currentIndex());
  QCOMPARE(choice->currentText(),QString("2048"));
  choice->setEditText("321");choice->lineEdit()->editingFinished();
  PUTGD_TRY_COMPARE(service.snapshot().previewCacheBytes,qint64(321)*1024*1024);
 }
 void historyPreviewQualityChangesWithoutEnablingLocalCopies(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  QVERIFY(service.save(Settings::developmentTemplate(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Capture"));window.show();
  auto* quality=window.findChild<QComboBox*>("historyPreviewQuality");QVERIFY(quality);
  QCOMPARE(quality->currentData().toString(),QString("high"));
  const auto budget=service.snapshot().previewCacheBytes;
  for(const QString id:{"low","high"}){
   quality->setCurrentIndex(quality->findData(id));
   PUTGD_TRY_COMPARE(service.snapshot().highResolutionPreviews,id=="high");
   QCOMPARE(service.snapshot().previewCacheBytes,budget);
   QVERIFY(!service.snapshot().archive.keepUploads);
  }
 }
 // Recording routed to its own destination with its own sharing mode: opening the
 // Capture page rewrites nothing, and changing the default keeps that route.
 void recordingOutputPreservesInheritanceAndExplicitRoutes(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});auto doc=threeDestinations();auto actions=doc["actions"].toObject();auto region=actions["region"].toObject();region["destination"]="upload";region["profileId"]="synthetic-alternate";region["publicationMode"]="private";actions["region"]=region;
  auto record=actions["record"].toObject();record["shortcut"]="Ctrl+Shift+9";record["destination"]="upload";record["profileId"]="synthetic-third";record["publicationMode"]="share";actions["record"]=record;doc["actions"]=actions;QVERIFY(service.save(doc,{}));const auto original=service.document();QFile stored(service.path());QVERIFY(stored.open(QIODevice::ReadOnly));const auto bytes=stored.readAll();stored.close();
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Output"));window.show();window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(true);
  PUTGD_COMPARE_STEADY(service.document(),original,500);QVERIFY(stored.open(QIODevice::ReadOnly));QCOMPARE(stored.readAll(),bytes);stored.close();
  auto* base=window.findChild<QComboBox*>("defaultCaptureDestination");base->setCurrentIndex(base->findData("synthetic-alternate"));PUTGD_TRY_COMPARE(service.document()["captureDefaults"].toObject()["profileId"].toString(),QString("synthetic-alternate"));QCOMPARE(service.document()["actions"].toObject()["record"].toObject(),record);
 }
 void availabilityWithoutPerEngineDetails_data(){
  QTest::addColumn<QString>("engine");
  QTest::newRow("default")<<QString();
  QTest::newRow("paddle")<<QString("paddle");
  QTest::newRow("tesseract")<<QString("tesseract");
 }
 void availabilityWithoutPerEngineDetails(){
  QFETCH(QString,engine);
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto prefs=doc["preferences"].toObject();
  if(!engine.isEmpty())prefs["textRecognitionEngine"]=engine;
  doc["preferences"]=prefs;QVERIFY(service.save(doc,{}));
  QJsonObject text{{"available",false}};
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  fixture.server.setUiDiagnostics([&]{return QJsonObject{{"capabilities",QJsonObject{{"text",text}}}};});
  MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Text"));window.show();
  auto* check=window.findChild<QCheckBox*>("sensitiveTextCheck");QVERIFY(check);
  fixture.session.refreshSnapshot();PUTGD_TRY_VERIFY(!check->isEnabled());
  text["available"]=true;fixture.session.refreshSnapshot();PUTGD_TRY_VERIFY(check->isEnabled());
  QVERIFY(!check->isChecked());
  for(const auto* code:{"text_helper_missing","helper_sandbox_unavailable"}){
   text["error"]=QJsonObject{{"code",code}};fixture.session.refreshSnapshot();PUTGD_TRY_VERIFY(!check->isEnabled());
   text.remove("error");fixture.session.refreshSnapshot();PUTGD_TRY_VERIFY(check->isEnabled());
  }
  QCOMPARE(service.document()["preferences"].toObject()["textRecognitionEngine"].toString(),engine);
 }
 // #1820: #1804's {enabled, categories} stays as saved while its controls are untouched, so the window is not left dirty.
 void anOlderSensitiveTextCheckStaysAsSaved(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto document=threeDestinations();auto preferences=document["preferences"].toObject();
  const QJsonObject older{{"enabled",true},{"categories",QJsonArray{"card"}}};preferences["sensitiveTextCheck"]=older;document["preferences"]=preferences;QVERIFY(service.save(document,{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Text"));window.show();
  auto* card=window.findChild<QComboBox*>("sensitiveTextKind_card");QVERIFY(card);PUTGD_TRY_COMPARE(card->currentData().toString(),QString("warn"));
  QJsonObject state;PUTGD_TRY_VERIFY((state=window.settings()->saveViewState(),!state.contains("stateError")));
  QCOMPARE(state["draft"].toObject()["preferences"].toObject()["sensitiveTextCheck"].toObject(),older);QVERIFY(!state["dirty"].toBool());
 }
 // Global hotkeys are suspended while one is recorded; every way a recording
 // ends or fails gives them back, while recorder refusals keep recording active.
 void shortcutRecordingCancellationAndFailuresReleaseSuspension(){
  QList<bool> transitions;std::function<void(Error)> ready;ShortcutEditor editor;
  editor.setRecordingControl([&](bool active,auto reply){transitions.append(active);if(active)ready=reply;else reply({});});
  editor.setActions(Settings::defaults()["actions"].toObject());
  editor.setStatus({{"holder","x11"},{"available",true},{"bindings",QJsonObject{}}});
  editor.show();putgd::test::settle(1);
  auto* record=editor.findChild<QPushButton*>("recordRegionShortcut");
  auto* windowRecord=editor.findChild<QPushButton*>("recordWindowShortcut");
  QVERIFY(record&&windowRecord);
  record->click();QTest::keyClick(record,Qt::Key_Escape);QCOMPARE(transitions,QList<bool>({true,false}));ready({});
  record->click();ready({"shortcut_unavailable","Synthetic suspension failure",{}});QCOMPARE(transitions,QList<bool>({true,false,true,false}));
  record->click();ready({});QTest::keyPress(record,Qt::Key_Control);QTest::mouseClick(record,Qt::LeftButton);QCOMPARE(transitions,QList<bool>({true,false,true,false,true,false}));
  record->click();ready({});windowRecord->setFocus();QCOMPARE(transitions.size(),8);QCOMPARE(transitions.last(),false);
  record->click();ready({});QEvent deactivate(QEvent::WindowDeactivate);QApplication::sendEvent(&editor,&deactivate);QCOMPARE(transitions.size(),10);QCOMPARE(transitions.last(),false);
  // Recorder refusals (unsupported key, bare printable key, duplicate) keep recording active.
  record->click();ready({});
  QKeyEvent unsupported(QEvent::KeyPress,Qt::Key_unknown,Qt::NoModifier);QApplication::sendEvent(record,&unsupported);
  QKeyEvent unsupportedRel(QEvent::KeyRelease,Qt::Key_unknown,Qt::NoModifier);QApplication::sendEvent(record,&unsupportedRel);
  QCOMPARE(transitions.size(),11);
  QKeyEvent bareA(QEvent::KeyPress,Qt::Key_A,Qt::NoModifier);QApplication::sendEvent(record,&bareA);
  QKeyEvent bareARel(QEvent::KeyRelease,Qt::Key_A,Qt::NoModifier);QApplication::sendEvent(record,&bareARel);
  QCOMPARE(transitions.size(),11);
  QVERIFY(editor.inspectState()["rows"].toArray()[0].toObject()["bindingNote"].toString().size()>0);
  // Overlapping keys (Ctrl+K, L, release L, press M while K is still held) must not commit Ctrl+M until K is released.
  QKeyEvent ctrlP(QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier);QApplication::sendEvent(record,&ctrlP);
  QKeyEvent kP(QEvent::KeyPress,Qt::Key_K,Qt::ControlModifier);QApplication::sendEvent(record,&kP);
  QKeyEvent lP(QEvent::KeyPress,Qt::Key_L,Qt::ControlModifier);QApplication::sendEvent(record,&lP);
  QKeyEvent lR(QEvent::KeyRelease,Qt::Key_L,Qt::ControlModifier);QApplication::sendEvent(record,&lR);
  QKeyEvent mP(QEvent::KeyPress,Qt::Key_M,Qt::ControlModifier);QApplication::sendEvent(record,&mP);
  QKeyEvent mR(QEvent::KeyRelease,Qt::Key_M,Qt::ControlModifier);QApplication::sendEvent(record,&mR);
  QKeyEvent kR(QEvent::KeyRelease,Qt::Key_K,Qt::ControlModifier);QApplication::sendEvent(record,&kR);
  QKeyEvent ctrlR(QEvent::KeyRelease,Qt::Key_Control,Qt::NoModifier);QApplication::sendEvent(record,&ctrlR);
  QCOMPARE(transitions.size(),11);QVERIFY(editor.editors().value("region")->text()!=QStringLiteral("Ctrl+M"));
  QTest::keyClick(record,Qt::Key_Escape);QCOMPARE(transitions.size(),12);QCOMPARE(transitions.last(),false);
  // Clicking × while another row is recording cancels recording, clears the clicked row, and focuses its key control.
  record->click();ready({});
  auto* clearWindow=editor.findChild<QPushButton*>("clearWindowShortcut");QVERIFY(clearWindow&&clearWindow->isVisible());
  clearWindow->click();
  QCOMPARE(transitions.size(),14);QCOMPARE(transitions.last(),false);
  QVERIFY(editor.editors().value("window")->text().isEmpty());
  QVERIFY(windowRecord->hasFocus());
  record->click();ready({});editor.hide();QCOMPARE(transitions.size(),16);QCOMPARE(transitions.last(),false);
 }
 void annotationPreferencesSaveOnlyTheChosenEditor(){
  QTemporaryDir dir;
  const auto path=dir.filePath("config.json");
  auto validate=[](auto,auto){return Error{};};
  SettingsService service(path,validate);
  auto doc=threeDestinations();
  auto prefs=doc["preferences"].toObject();
  prefs["annotationDefaults"]=QJsonObject{{"photo",QJsonObject{{"step",QJsonObject{{"color","#2563eb"}}}}}};
  doc["preferences"]=prefs;
  QVERIFY(service.save(doc,{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  window.settings()->showPage("Advanced");
  auto* editor=window.findChild<QComboBox*>("annotationEditor");
  auto* tool=window.findChild<QComboBox*>("annotationTool");
  auto* size=window.findChild<QSpinBox*>("annotationSize");
  auto* mirror=window.findChild<QPushButton*>("mirrorAnnotations");
  auto* reset=window.findChild<QPushButton*>("resetAnnotations");
  auto* preview=window.findChild<QLabel*>("annotationPreview");
  QVERIFY(editor&&tool&&size&&mirror&&reset&&preview);
  PUTGD_TRY_VERIFY(editor->isVisible());
  const auto stored=[&](const QString& key){return service.snapshot().annotationDefaults.value(key).toObject()["step"].toObject()["size"].toInt();};
  QJsonObject page;
  window.settings()->settingsPageCommand({{"action","inspect"},{"page","Advanced"}},[&](Error e,QJsonObject result){QVERIFY(!e);page=result;});
  QStringList controls;
  for(const auto& card:page["cards"].toArray())
   for(const auto& row:card.toObject()["rows"].toArray())controls<<row.toObject()["control"].toString();
  QVERIFY(controls.contains("annotationEditor")&&controls.contains("annotationSize")&&controls.contains("annotationColor"));
  const auto before=preview->pixmap().toImage();
  size->setValue(56);
  PUTGD_TRY_COMPARE(stored("photo"),56);
  QVERIFY(before!=preview->pixmap().toImage());
  editor->setCurrentIndex(1);
  QCOMPARE(size->value(),40);
  mirror->click();
  PUTGD_TRY_COMPARE(stored("video"),56);
  size->setValue(70);
  PUTGD_TRY_COMPARE(stored("video"),70);
  QCOMPARE(stored("photo"),56);
  editor->setCurrentIndex(0);
  mirror->click();
  PUTGD_TRY_COMPARE(stored("photo"),70);
  reset->click();
  PUTGD_TRY_COMPARE(stored("photo"),0);
  QCOMPARE(size->value(),40);
  QCOMPARE(stored("video"),70);
  tool->setCurrentIndex(tool->findData("highlighter"));
  QVERIFY(size->isHidden());
  QVERIFY(!validateUiState({{"schemaVersion",1},{"settings",window.settings()->saveViewState()}}));
  QCOMPARE(SettingsService(path,validate).snapshot().annotationDefaults,service.snapshot().annotationDefaults);
 }
 void advancedHasNoLayoutSwitchAndStillSavesPreferences(){
  QTemporaryDir dir;
  const auto path=dir.filePath("config.json");
  auto validate=[](auto,auto){return Error{};};
  SettingsService service(path,validate);
  QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  MainWindow window(fixture.session);window.navigate("settings");window.show();
  window.settings()->showPage("Advanced");
  QVERIFY(!window.findChild<QWidget*>("silverUi"));
  QVERIFY(!window.findChild<QWidget*>("silverUiHint"));
  auto* control=window.findChild<QCheckBox*>("unhingedMode");
  QVERIFY(control);PUTGD_TRY_VERIFY(control->isVisible());
  fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="settings.save";};
  QTest::keyClick(control,Qt::Key_Space);
  PUTGD_TRY_COMPARE(fixture.client.held.size(),1);
  QTest::keyClick(control,Qt::Key_Space);
  QVERIFY(fixture.client.release());
  PUTGD_TRY_COMPARE(fixture.client.held.size(),1);
  QVERIFY(service.snapshot().unhingedMode);
  QVERIFY(fixture.client.release());
  PUTGD_TRY_VERIFY(!service.snapshot().unhingedMode);
  SettingsService reopened(path,validate);
  QVERIFY(!reopened.snapshot().unhingedMode);
  QVERIFY(!reopened.document()["preferences"].toObject().contains("silverUi"));
  QVERIFY(!validateUiState({{"schemaVersion",1},{"settings",window.settings()->saveViewState()}}));
 }
 // #2844: Settings and the window-state check each list the settings they know. One missing from the
 // second list kept the window from closing.
 void theWindowStateTakesEverySettingTheConfigurationDoes(){
  QFile file(QStringLiteral(PUTGD_SOURCE_DIR "/schemas/config.schema.json"));QVERIFY(file.open(QIODevice::ReadOnly));
  const auto schema=QJsonDocument::fromJson(file.readAll()).object();
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"));CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);
  auto state=window.settings()->saveViewState();QStringList refused;
  for(const auto& section:{"limits","naming","preferences","retention"}){
   const auto properties=schema["properties"].toObject()[section].toObject()["properties"].toObject();QVERIFY(!properties.isEmpty());
   for(auto it=properties.begin();it!=properties.end();++it){
    auto draft=Settings::defaults();auto values=draft[section].toObject();values[it.key()]=schemaSample(schema,it.value().toObject());draft[section]=values;
    const auto error=Settings::validate(draft,{},{});QVERIFY2(!error,qPrintable(it.key()+": "+error.message));
    state["draft"]=draft;
    if(validateUiState({{"schemaVersion",1},{"settings",state}}))refused.append(QString(section)+"."+it.key());
   }
  }
  QVERIFY2(refused.isEmpty(),qPrintable(refused.join(", ")));
 }
 // #2951: a screen reader calls a button that opens and closes something a button, not a check box that isn't checked.
 void helpAndDisclosuresAreButtonsThatExpand(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  QAccessible::setActive(true);const auto restore=qScopeGuard([]{QAccessible::setActive(false);});
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  for(const auto& [name,title]:{std::pair{"uploadClipboardBehaviorHelp","Help for After uploading"},{"desktopSupportDetailsToggle","Desktop support details"},{"advancedSettings","Advanced connection settings"}}){
   auto* button=window.findChild<QToolButton*>(name);QVERIFY2(button,name);auto* spoken=QAccessible::queryAccessibleInterface(button);QVERIFY2(spoken,name);
   QCOMPARE(spoken->role(),QAccessible::Button);QCOMPARE(spoken->text(QAccessible::Name),QString(title));
   for(const bool open:{true,false}){
    spoken->actionInterface()->doAction(QAccessibleActionInterface::pressAction());PUTGD_TRY_COMPARE(button->isChecked(),open);
    const auto state=spoken->state();QVERIFY(state.expandable&&!state.checkable&&!state.checked);QCOMPARE(bool(state.expanded),open);
    // Orca says "collapsed" on opening when both states are used.
    QVERIFY(!state.collapsed);
   }
  }
  // A row with an explanation of its own keeps it when it opens. Qt before 6.12 keeps the change of state to itself, so the word is announced.
  auto* pattern=window.findChild<QToolButton*>("customFileNamePatternToggle");QVERIFY(pattern);const auto explanation=pattern->accessibleDescription();QVERIFY(!explanation.isEmpty());
  QVERIFY(window.settings()->showPage("Output"));window.activateWindow();pattern->setFocus();PUTGD_TRY_VERIFY(pattern->hasFocus());
  static QStringList announced;announced.clear();const auto before=QAccessible::installUpdateHandler([](QAccessibleEvent* event){
#if QT_VERSION>=QT_VERSION_CHECK(6,8,0)
   if(event->type()==QAccessible::Announcement)announced.append(static_cast<QAccessibleAnnouncementEvent*>(event)->message());
#else
   Q_UNUSED(event);
#endif
  });
  pattern->toggle();pattern->toggle();QAccessible::installUpdateHandler(before);QCOMPARE(pattern->accessibleDescription(),explanation);
  const bool spoken=QT_VERSION>=QT_VERSION_CHECK(6,8,0)&&QLibraryInfo::version()<QVersionNumber(6,12);QCOMPARE(announced,spoken?QStringList({"Expanded","Collapsed"}):QStringList());
 }
 // History retention's Forever choice is known by the state the choice leaves, never by the words in the field.
 void retentionForeverFollowsTheChoiceNotItsWords(){
  QTemporaryDir dir;ProviderRegistry providers;auto provider=std::make_shared<test::OpaqueProvider>();providers.add("opaque",provider);
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto value){return providers.validate(id,value);});QVERIFY(service.save(test::configuration(dir.path()),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* combo=window.findChild<QComboBox*>("historyRetentionChoice");auto* edit=window.findChild<QLineEdit*>("historyRetentionDays");QVERIFY(combo&&edit);
  const auto stored=[&]{return service.document()["retention"].toObject().value("historyRetentionDays");};
  const auto pick=[&](int index){combo->setCurrentIndex(index);emit combo->activated(index);PUTGD_TRY_VERIFY(window.settings()->flushAutosave());};
  pick(combo->findData("30"));PUTGD_TRY_COMPARE(stored().toInteger(),qint64(30));QVERIFY(!edit->property("forever").toBool());
  pick(0);PUTGD_TRY_VERIFY(stored().isNull()||stored().isUndefined());QVERIFY(edit->property("forever").toBool());QCOMPARE(edit->text(),combo->itemText(0));
  edit->setText("90");QVERIFY(!edit->property("forever").toBool());
  // An emptied field is Forever again, as the choice shows it.
  edit->setText({});QVERIFY(edit->property("forever").toBool());QCOMPARE(combo->currentIndex(),0);
 }
 // #2855: picking a choice from an editable number list saves it at once. Qt puts the choice's words in the
 // field first; saving those was refused, logged and left the field marked. "No limit" goes the same way.
 void pickingAListedNumberIsNeverRefused(){
  QTemporaryDir dir;ProviderRegistry providers;auto provider=std::make_shared<test::OpaqueProvider>();providers.add("opaque",provider);
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto value){return providers.validate(id,value);});QVERIFY(service.save(test::configuration(dir.path()),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  const auto pick=[&](const char* list,const char* field,int index,const QJsonValue& stored){
   auto* combo=window.findChild<QComboBox*>(list);auto* edit=window.findChild<QLineEdit*>(field);QVERIFY(combo&&edit);
   auto* error=window.findChild<QLabel*>(QString(list)+"Error");QVERIFY(error);
   combo->setCurrentIndex(index);emit combo->activated(index);PUTGD_TRY_VERIFY(window.settings()->flushAutosave());
   const auto document=service.document();const auto group=document["retention"].toObject().contains(field)?document["retention"].toObject():document["limits"].toObject();
   QCOMPARE(group.value(field),stored);QVERIFY(!edit->property("invalid").toBool());QVERIFY2(error->text().isEmpty(),qPrintable(error->text()));
  };
  for(const int days:{30,90,365}){pick("historyRetentionChoice","historyRetentionDays",window.findChild<QComboBox*>("historyRetentionChoice")->findData(QString::number(days)),days);if(QTest::currentTestFailed())return;}
  pick("maxFileBytesChoice","maxFileBytes",1,QJsonValue::Null);
 }
 // #2962: the error log's filter has no label a screen reader could find, so its description says what it's for.
 void errorLogFilterSaysWhatItIsFor(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* kind=window.findChild<QComboBox*>("errorLogKind");QVERIFY(kind);QCOMPARE(QAccessible::queryAccessibleInterface(kind)->text(QAccessible::Description),QString("Kind of action"));
 }
 // #3106: each backdrop color button is read by its own name, not by the name of the row they share.
 void backdropColorButtonsAreReadByTheirOwnNames(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  const auto spoken=[&](const char* name){auto* button=window.findChild<QToolButton*>(name);return button?QAccessible::queryAccessibleInterface(button)->text(QAccessible::Name):QString();};
  QCOMPARE(spoken("captureStyleColor"),QString("Backdrop color"));QCOMPARE(spoken("captureStyleColorEnd"),QString("Gradient end color"));
  QVERIFY(QAccessible::queryAccessibleInterface(window.findChild<QToolButton*>("captureStyleColor"))->relations(QAccessible::Label).isEmpty());
 }
 // #2862: a text label with a name of its own is read as that name, never as its text.
 void statusLinesAreReadAloudAsTheirText(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  for(const auto* name:{"updateStatus","updateInstallStatus","uncleanExit","logSummary","settingsStatus","destinationStatus","autosaveStatus","historyStatus"}){
   auto* label=window.findChild<QLabel*>(name);QVERIFY2(label,name);label->setText("What the line says");
   auto* spoken=QAccessible::queryAccessibleInterface(label);QVERIFY2(spoken,name);QCOMPARE(spoken->text(QAccessible::Name),QString("What the line says"));
  }
 }
 // #2977: a screen reader hears a notice once, however often it is set again while it shows, and never from a page
 // nobody sees.
 void aNoticeIsSaidOnceWhileItShows(){
  if(!Announcements::supported)QSKIP("Qt before 6.8 has no announcement event");
  Announcements heard;QWidget window;window.resize(600,400);auto* notice=new Ui::Banner(Ui::Banner::Tone::Error,{},&window);notice->hide();
  auto* line=Ui::floatingFeedback(&window,{notice});
  const auto fail=[&]{notice->setText("Upload failed");notice->show();notice->announce("Upload failed");};
  Ui::success(line,"Copied");PUTGD_VERIFY_STEADY(Announcements::said().isEmpty(),20);
  Ui::feedback(line,{});window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  for(int i=0;i<3;++i){Ui::success(line,"Copied");PUTGD_COMPARE_STEADY(Announcements::said(),QStringList{"Copied"},20);}
  Ui::feedback(line,{});Ui::success(line,"Copied");PUTGD_COMPARE_STEADY(Announcements::said(),(QStringList{"Copied","Copied"}),20);
  Announcements::said().clear();for(int i=0;i<2;++i){fail();PUTGD_COMPARE_STEADY(Announcements::said(),QStringList{"Upload failed"},20);}
  notice->hide();fail();PUTGD_COMPARE_STEADY(Announcements::said(),(QStringList{"Upload failed","Upload failed"}),20);
 }
 // #2977: "Recording cancelled" is said each time, but not when the page or window with it goes away.
 void theShortcutEditorSaysWhatHappenedWhileItShows(){
  if(!Announcements::supported)QSKIP("Qt before 6.8 has no announcement event");
  ShortcutEditor editor;editor.setRecordingControl([](bool,auto reply){reply({});});
  editor.setActions(Settings::defaults()["actions"].toObject());editor.setStatus({{"holder","x11"},{"available",true},{"bindings",QJsonObject{}}});
  editor.show();putgd::test::settle(1);auto* record=editor.findChild<QPushButton*>("recordRegionShortcut");QVERIFY(record);
  Announcements heard;const auto cancelled=putgd::strings::settings::shortcut_editor::recording_cancelled();
  for(int i=1;i<=2;++i){record->click();QTest::keyClick(record,Qt::Key_Escape);PUTGD_COMPARE_STEADY(Announcements::said(),QStringList(i,cancelled),20);}
  record->click();editor.hide();PUTGD_COMPARE_STEADY(Announcements::said().size(),2,20);
 }
 // #2977: Settings and Destinations both hold the line at the bottom; only the one that shows is said.
 void theStatusLineIsSaidOnThePageThatShows(){
  if(!Announcements::supported)QSKIP("Qt before 6.8 has no announcement event");
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Output"));window.show();
  Announcements heard;auto* folder=window.findChild<QLineEdit*>("archiveRoot");auto* status=window.findChild<QLabel*>("settingsStatus");
  folder->setText("not/a/full/path");emit folder->editingFinished();
  PUTGD_TRY_VERIFY(status->isVisible()&&!status->text().isEmpty());
  QCOMPARE(window.findChild<QLabel*>("destinationStatus")->text(),status->text());PUTGD_COMPARE_STEADY(Announcements::said().count(status->text()),1,50);
  // A change made elsewhere moves the words from the line to a banner, which says them then.
  auto* banner=window.findChild<QWidget*>("settingsConflictBanner");QVERIFY(banner);
  fixture.client.failOnce.insert("settings.save",{"config_conflict","Synthetic: changed elsewhere",{}});
  folder->setText(dir.filePath("captures"));emit folder->editingFinished();PUTGD_TRY_VERIFY(banner->isVisible());
  PUTGD_COMPARE_STEADY(Announcements::said().count(banner->accessibleName()),1,50);
 }
 // #3009: the Settings and Destinations status labels stay visible with zero height when empty so Orca 46.1 does
 // not cache them as invisible before an error appears, without leaving an empty footer strip.
 void statusLinesStayShownAndCollapseWhenEmpty(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Output"));window.show();
  auto* status=window.findChild<QLabel*>("settingsStatus");auto* row=window.findChild<QWidget*>("settingsStatusRow");
  auto* destStatus=window.findChild<QLabel*>("destinationStatus");auto* destRow=window.findChild<QWidget*>("destinationStatusRow");
  auto* folder=window.findChild<QLineEdit*>("archiveRoot");QVERIFY(status&&row&&destStatus&&destRow&&folder);
  PUTGD_TRY_VERIFY(status->isVisible()&&status->text().isEmpty()&&row->height()==0);
  window.navigate("destinations");PUTGD_TRY_VERIFY(destStatus->isVisible()&&destStatus->text().isEmpty()&&destRow->height()==0);
  window.navigate("settings");folder->setText("not/a/full/path");emit folder->editingFinished();
  PUTGD_TRY_VERIFY(status->isVisible()&&!status->text().isEmpty()&&row->height()>0);
  window.navigate("destinations");PUTGD_TRY_VERIFY(destStatus->isVisible()&&!destStatus->text().isEmpty()&&destRow->height()>0);
  window.navigate("settings");folder->setText(dir.filePath("captures"));emit folder->editingFinished();
  PUTGD_TRY_VERIFY(status->isVisible()&&status->text().isEmpty()&&row->height()==0);
  window.navigate("destinations");PUTGD_TRY_VERIFY(destStatus->isVisible()&&destStatus->text().isEmpty()&&destRow->height()==0);
 }
 // #2956: a screen reader says what Check now found, and the button keeps the keyboard focus while put.gd looks.
 void checkNowSaysWhatItFound(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  UpdateService updates(service,dir.path(),"/bin/sh");
  updates.setProgram("/bin/sh",{"-c",R"sh(echo '{"schemaVersion":1,"ok":true,"error":{},"result":{"channel":"stable","current":"0.1.0","latest":"0.1.1","updateAvailable":true,"checkedAt":"2026-10-20T12:00:00Z"}}')sh"});
  updates.setBuild(update::build(QJsonObject{{"version","0.1.0"},{"gitCommit","528fe444b0cb0123456789abcdef0123456789ab"},{"dirty",false},{"sourceProvenance","git"}},"appimage",true));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);fixture.server.setUpdateService(&updates);fixture.server.setUiDiagnostics([&]{return QJsonObject{{"update",updates.status()}};});fixture.session.refreshSnapshot();
  MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("General"));window.show();window.activateWindow();
  auto* now=window.findChild<QPushButton*>("checkForUpdatesNow");auto* status=window.findChild<QLabel*>("updateStatus");QVERIFY(now&&status);PUTGD_TRY_VERIFY(now->isVisible()&&now->isEnabled());
  Announcements heard;
  fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="update.check";};
  now->setFocus();now->click();PUTGD_TRY_COMPARE(fixture.client.held.size(),1);
  QCOMPARE(window.focusWidget(),now);
  fixture.client.hold={};fixture.client.release();PUTGD_TRY_VERIFY(status->text().contains("0.1.1"));
  QCOMPARE(window.focusWidget(),now);
  if(Announcements::supported)PUTGD_TRY_COMPARE(Announcements::said(),QStringList{status->text()});
 }
 // #158: a diagnostics package (logs and history) is uploaded only when Upload is
 // ticked for that save; the box never starts ticked, so a plain Save stays local.
 void diagnosticsPackageOffersAWorkingUpload(){
  QTemporaryDir dir;logging::open(dir.filePath("state/logs"),{},"putgd-test");auto closeLog=qScopeGuard([]{logging::close();});
  logging::info(logApp(),"Synthetic diagnostics record");logging::flush();
  ProviderRegistry providers;auto provider=std::make_shared<test::OpaqueProvider>();providers.add("opaque",provider);
  SettingsService service(dir.filePath("config.json"),[&](auto id,auto value){return providers.validate(id,value);});QVERIFY(service.save(test::configuration(dir.path()),{}));
  test::Source source;OperationService operations(dir.filePath("data"),service,providers,source);PUTGD_TRY_VERIFY(operations.ready());HistoryService history(operations);
  UiSessionFixture fixture(service,operations,history);
  DiagnosticsBundles bundles(operations,dir.filePath("state"));fixture.server.setDiagnosticsBundles(&bundles);
  bundles.setDestinationTest([&](const QString&,std::function<void(Error)> done){done({});});
  MainWindow window(fixture.session);window.navigate("settings");window.show();fixture.session.refreshSnapshot();auto* settings=window.settings();
  auto command=[&](const QJsonObject& params)->std::pair<Error,QJsonObject>{bool done=false;Error error{"test_timeout","No answer",{}};QJsonObject result;settings->diagnosticsCommand(params,[&](Error e,QJsonObject r){error=e;result=r;done=true;});if(!putgd::test::waitFor([&]{return done;},15000))qWarning("diagnostics command timed out");return {error,result};};
  auto package=[&]{return settings->diagnosticsState()["package"].toObject();};
  const int uploadsBefore=provider->uploads.load();
  command({{"action","openPackage"}});PUTGD_TRY_VERIFY(package()["uploadTarget"].toObject()["available"].toBool());
  auto* dialog=settings->findChild<QDialog*>("diagnosticsPackageDialog");auto* upload=dialog->findChild<QCheckBox*>("uploadPackage");QVERIFY(upload);QVERIFY(!upload->isChecked());QVERIFY(!package()["upload"].toBool());
  putgd::test::settle(50);const int height=dialog->height();
  auto [local,localState]=command({{"action","savePackage"}});QVERIFY2(!local,qPrintable(local.message));QVERIFY(!localState["package"].toObject()["saved"].toObject().contains("link"));QCOMPARE(provider->uploads.load(),uploadsBefore);
  command({{"action","closePackage"}});
  command({{"action","openPackage"}});PUTGD_TRY_VERIFY(package()["uploadTarget"].toObject()["available"].toBool());upload->click();QVERIFY(package()["upload"].toBool());
  auto [started,startedState]=command({{"action","savePackage"}});QVERIFY2(!started,qPrintable(started.message));
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(package().contains("saved"),20000);QVERIFY(package()["saved"].toObject()["link"].toString().startsWith("https://"));QCOMPARE(provider->uploads.load(),uploadsBefore+1);
  command({{"action","closePackage"}});
  command({{"action","openPackage"}});PUTGD_TRY_VERIFY(package()["uploadTarget"].toObject()["available"].toBool());
  QVERIFY(!upload->isChecked());QVERIFY(!package()["upload"].toBool());
  auto [plain,plainState]=command({{"action","savePackage"}});QVERIFY(!plain);QVERIFY(!plainState["package"].toObject()["saved"].toObject().contains("link"));PUTGD_COMPARE_STEADY(provider->uploads.load(),uploadsBefore+1,50);
  command({{"action","closePackage"}});
  // #2970: however the window was closed, opened again it is as tall as before and Return saves.
  auto* close=dialog->findChild<QPushButton*>("closePackage");auto* save=dialog->findChild<QPushButton*>("savePackage");QVERIFY(close&&save);
  const auto open=[&]{command({{"action","openPackage"}});return putgd::test::waitFor([&]{return save->isEnabled()&&package()["uploadTarget"].toObject()["available"].toBool();},15000);};
  QVERIFY(open());
  // #2986: it opens with a marked control, and Tab only stops at controls.
  PUTGD_TRY_VERIFY(dialog->testAttribute(Qt::WA_KeyboardFocusChange));PUTGD_TRY_COMPARE(dialog->focusWidget(),dialog->findChild<QWidget*>("includeFileNames"));
  auto* first=dialog->focusWidget();int stops=0;
  do{QTest::keyClick(dialog->focusWidget(),Qt::Key_Tab);QVERIFY(qobject_cast<QAbstractButton*>(dialog->focusWidget()));}while(dialog->focusWidget()!=first&&++stops<20);
  QCOMPARE(dialog->focusWidget(),first);QVERIFY(stops>0);
  for(const bool saved:{false,true}){
   if(saved){save->click();PUTGD_TRY_VERIFY(package().contains("saved"));}
   close->setFocus();close->click();QVERIFY(!dialog->isVisible());
   QVERIFY(open());PUTGD_TRY_COMPARE(dialog->height(),height);
   QTest::keyClick(dialog->focusWidget()?dialog->focusWidget():dialog,Qt::Key_Return);PUTGD_TRY_VERIFY(package().contains("saved"));
   close->click();QVERIFY(open());
  }
  command({{"action","closePackage"}});
  // #3223: opened over put.gd's window, it never grows past that window's lower edge, whatever it shows; the text scrolls.
  auto* over=dialog->parentWidget()->window();const int tall=qMax(over->minimumHeight(),height+100);over->resize(over->width(),tall);PUTGD_TRY_COMPARE(over->height(),tall);
  QVERIFY(open());const int opened=dialog->height();const int lowest=(opened+over->height())/2;
  auto* contents=dialog->findChild<QToolButton*>("packageContentsToggle");auto* operationList=dialog->findChild<QLabel*>("packageOperations");auto* result=dialog->findChild<QLabel*>("packageResult");auto* scroll=dialog->findChild<QScrollArea*>("diagnosticsPackageScroll");QVERIFY(contents&&operationList&&result&&scroll);
  const auto inView=[&](QWidget* widget){return scroll->viewport()->rect().contains(QRect(widget->mapTo(scroll->viewport(),QPoint()),widget->size()));};
  contents->click();QVERIFY(contents->isChecked());PUTGD_TRY_VERIFY(inView(operationList)&&inView(contents));QVERIFY2(dialog->height()<=lowest,qPrintable(QString("%1 > %2, opened %3").arg(dialog->height()).arg(lowest).arg(opened)));
  // #3311: Hyprland makes an open window taller only for its minimum; at the size it had, the buttons were cut off.
  QVERIFY(dialog->height()>opened);QCOMPARE(dialog->minimumHeight(),dialog->height());
  // On another screen it is fitted again: a minimum from a taller one would keep the buttons below a shorter one's edge.
  {const int fitted=dialog->minimumHeight();dialog->setMinimumHeight(fitted+40);auto* handle=dialog->windowHandle();QVERIFY(handle);emit handle->screenChanged(handle->screen());QCOMPARE(dialog->minimumHeight(),fitted);dialog->resize(dialog->width(),fitted);}
  // #2986: the scroll area takes no focus, so Page Down on a control in it scrolls the text.
  {auto* bar=scroll->verticalScrollBar();QVERIFY(bar->maximum()>0);bar->setValue(0);contents->setFocus();bar->setValue(0);QTest::keyClick(contents,Qt::Key_PageDown);QVERIFY(bar->value()>0);}
  save->click();PUTGD_TRY_VERIFY(package().contains("saved"));PUTGD_TRY_VERIFY(inView(result));QVERIFY2(dialog->height()<=lowest,qPrintable(QString("%1 > %2").arg(dialog->height()).arg(lowest)));
  command({{"action","closePackage"}});QVERIFY(open());PUTGD_TRY_VERIFY(dialog->testAttribute(Qt::WA_KeyboardFocusChange));QCOMPARE(dialog->focusWidget(),first);QVERIFY(inView(first));
  command({{"action","closePackage"}});
  operations.shutdown();
 }
 // #3773: repository channel-switch instructions and commands stay left-aligned, fit at 620 px
 // and enlarged text, and Copy places the exact command lines on the clipboard.
 void otherChannelCommandsAlignAndWrap(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  QString manager="apt",target="nightly",repoFile="/etc/apt/sources.list.d/putgd.sources",updateCmd="sudo apt update && sudo apt upgrade";
  fixture.server.setUiDiagnostics([&]{
   const QString current=target=="nightly"?"stable":"nightly";
   return QJsonObject{{"update",QJsonObject{
    {"supported",true},{"check",true},{"checkedAt",QJsonValue::Null},{"nextCheckAt",QJsonValue::Null},
    {"channelSource","repository"},{"channel",current},
    {"build",QJsonObject{{"version","26.1224.11138"},{"channel",current},{"supported",true}}},
    {"result",QJsonObject{{"updateAvailable",false},{"latest","26.1224.11138"}}},
    {"action",QJsonObject{{"kind","software-updates"},{"manager",manager},{"repository","managed"},{"file",repoFile},{"channel",current},{"command",updateCmd},
     {"otherChannel",QJsonObject{{"channel",target},{"commands",QJsonArray::fromStringList(update::moveCommands(manager,target))},{"docs",update::channelDocs()}}}}}
   }}};
  });
  MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("General"));window.show();
  auto* otherText=window.findChild<QLabel*>("otherChannelText");
  auto* otherCommands=window.findChild<QLabel*>("otherChannelCommands");
  auto* copyOther=window.findChild<QPushButton*>("copyOtherChannelCommands");
  auto* otherDocs=window.findChild<QPushButton*>("otherChannelDocs");
  auto* tabs=window.findChild<QTabWidget*>("settingsTabs");
  auto* scroll=qobject_cast<QScrollArea*>(tabs?tabs->currentWidget():nullptr);
  QVERIFY(otherText&&otherCommands&&copyOther&&otherDocs&&scroll);
  QWidget* card=nullptr;for(auto* up=otherCommands->parentWidget();up&&!card;up=up->parentWidget())if(up->property("preferenceCard").toBool())card=up;
  QVERIFY(card);

  struct Case { const char* manager; const char* file; const char* cmd; const char* target; };
  const QList<Case> cases{
   {"apt","/etc/apt/sources.list.d/putgd.sources","sudo apt update && sudo apt upgrade","nightly"},
   {"apt","/etc/apt/sources.list.d/putgd.sources","sudo apt update && sudo apt upgrade","stable"},
   {"dnf","/etc/yum.repos.d/putgd.repo","sudo dnf upgrade --refresh","nightly"},
   {"pacman","/etc/pacman.d/putgd.conf","sudo pacman -Syu","nightly"}
  };
  for(const QSize size:{QSize{1440,880},QSize{620,760}}){
   window.resize(size);
   for(const auto& item:cases){
    manager=item.manager;repoFile=item.file;updateCmd=item.cmd;target=item.target;
    const auto commands=update::moveCommands(manager,target);
    const QString expected=commands.join(" &&\n");
    fixture.session.refreshSnapshot();
    const QString ctx=QString("%1->%2 @ %3x%4 (scale %5)").arg(manager,target).arg(size.width()).arg(size.height()).arg(Ui::textScale());
    const auto rectInCard=[&](QWidget* w){return QRect(w->mapTo(card,QPoint(0,0)),w->size());};
    const auto rectInView=[&](QWidget* w){return QRect(w->mapTo(scroll->viewport(),QPoint(0,0)),w->size());};
    QWidget* otherRow=otherText->parentWidget();
    for(auto* up=otherRow;up&&up!=card;up=up->parentWidget())if(up->property("preferenceRow").toBool()){otherRow=up;break;}
    PUTGD_TRY_VERIFY2(
     otherCommands->isVisible()&&otherCommands->accessibleName()==expected&&window.width()==size.width()
      &&(size.width()!=620||otherRow->property("stacked").toBool())
      &&rectInView(otherText).right()<scroll->viewport()->width()
      &&rectInView(otherCommands).right()<scroll->viewport()->width()
      &&otherCommands->height()>=otherCommands->heightForWidth(otherCommands->width())
      &&otherText->height()>=otherText->heightForWidth(otherText->width()),
     qPrintable(ctx));

    QVERIFY2((otherText->alignment()&Qt::AlignLeft)&&!(otherText->alignment()&Qt::AlignRight),qPrintable(ctx));
    QVERIFY2((otherCommands->alignment()&Qt::AlignLeft)&&!(otherCommands->alignment()&Qt::AlignRight),qPrintable(ctx));
    QVERIFY2(!otherText->property("preferenceReadoutText").toBool(),qPrintable(ctx));
    QVERIFY2(!otherCommands->property("preferenceReadoutText").toBool(),qPrintable(ctx));

    const QRect textRect=rectInCard(otherText),cmdRect=rectInCard(otherCommands),copyRect=rectInCard(copyOther),docsRect=rectInCard(otherDocs);
    QVERIFY2(textRect.left()==cmdRect.left(),qPrintable(QString("%1: text left %2 != cmd left %3").arg(ctx).arg(textRect.left()).arg(cmdRect.left())));
    QVERIFY2(docsRect.left()==textRect.left(),qPrintable(QString("%1: docs left %2 != text left %3").arg(ctx).arg(docsRect.left()).arg(textRect.left())));
    QVERIFY2(!cmdRect.intersects(copyRect),qPrintable(ctx+": commands overlap Copy button"));
    for(auto* w:QList<QWidget*>{otherText,otherCommands,copyOther,otherDocs}){
     const QRect inCard=rectInCard(w);
     QVERIFY2(inCard.left()>=0&&inCard.right()<card->width(),qPrintable(QString("%1: %2 [%3..%4] outside card %5").arg(ctx,w->objectName()).arg(inCard.left()).arg(inCard.right()).arg(card->width())));
     const QRect inView=rectInView(w);
     QVERIFY2(inView.left()>=0&&inView.right()<scroll->viewport()->width(),qPrintable(QString("%1: %2 [%3..%4] outside viewport %5").arg(ctx,w->objectName()).arg(inView.left()).arg(inView.right()).arg(scroll->viewport()->width())));
    }

    // Both Copy button and selecting + Ctrl+C return the exact commands without display break characters.
    QApplication::clipboard()->clear();
    copyOther->click();
    QCOMPARE(QApplication::clipboard()->text(),expected);
    QVERIFY(!QApplication::clipboard()->text().contains(QChar(0x200B)));
    QApplication::clipboard()->clear();
    otherCommands->setSelection(0,int(otherCommands->text().size()));
    QKeyEvent copyKey(QEvent::KeyPress,Qt::Key_C,Qt::ControlModifier);
    QApplication::sendEvent(otherCommands,&copyKey);
    QCOMPARE(QApplication::clipboard()->text(),expected);
    QVERIFY(!QApplication::clipboard()->text().contains(QChar(0x200B)));
   }
  }
 }
 // #3102: when app hotkeys are unavailable, the notice mentions captures only if capabilities report capture available.
 void hotkeysUnavailableNoticeFollowsCaptureCapabilities(){
  const QJsonObject noHotkeys{{"holder","none"},{"available",false}};
  const QJsonObject unavailable{{"available",false},{"error","Capture is not available on this desktop"}};
  const QJsonObject available{{"available",true}};
  const QJsonObject noCaptureCaps{{"source",QJsonObject{{"capture",QJsonObject{{"region",unavailable},{"window",unavailable},{"desktop",unavailable},{"copyimage",unavailable},{"text",unavailable}}},{"shortcuts",noHotkeys}}}};
  const QJsonObject withCaptureCaps{{"source",QJsonObject{{"capture",QJsonObject{{"region",available},{"window",unavailable},{"desktop",unavailable}}},{"shortcuts",noHotkeys}}}};
  const QJsonObject legacyNoCaptureCaps{{"source",QJsonObject{{"region",false},{"window",false},{"desktop",false},{"shortcuts",false}}}};
  const auto withCaptures=putgd::strings::settings::shortcut_editor::desktop_doesnt_let_apps_hotkeys();
  const auto uploadsOnly=putgd::strings::settings::shortcut_editor::desktop_doesnt_let_apps_hotkeys_no_capture();

  // Direct ShortcutEditor coverage, including live capability updates and legacy top-level source flags.
  ShortcutEditor editor;
  editor.setActions(Settings::defaults()["actions"].toObject());
  editor.setStatus(noHotkeys);
  QCOMPARE(editor.inspectState()["banner"].toObject()["text"].toString(),withCaptures);
  editor.setCommandReadiness(noCaptureCaps);
  QCOMPARE(editor.inspectState()["banner"].toObject()["text"].toString(),uploadsOnly);
  editor.setCommandReadiness(withCaptureCaps);
  QCOMPARE(editor.inspectState()["banner"].toObject()["text"].toString(),withCaptures);
  editor.setCommandReadiness(legacyNoCaptureCaps);
  QCOMPARE(editor.inspectState()["banner"].toObject()["text"].toString(),uploadsOnly);

  // Wired through SettingsWindow diagnostics (the same capabilities object `putgd-cli capabilities` returns).
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  QJsonObject caps=noCaptureCaps;
  fixture.server.setUiDiagnostics([&]{return QJsonObject{{"shortcuts",noHotkeys},{"capabilities",caps}};});
  fixture.session.refreshSnapshot();
  MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Shortcuts"));window.show();
  PUTGD_TRY_COMPARE(window.settings()->shortcutEditor()->inspectState()["banner"].toObject()["text"].toString(),uploadsOnly);
  caps=withCaptureCaps;
  fixture.session.refreshSnapshot();
  PUTGD_TRY_COMPARE(window.settings()->shortcutEditor()->inspectState()["banner"].toObject()["text"].toString(),withCaptures);
 }
 // #3921: Settings → General explains when the desktop has no tray icon, and hides once one appears.
 void noTrayNoticeFollowsTrayAvailability(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  bool known=false,available=false;QString adapter="gnome-wayland";
  fixture.server.setUiDiagnostics([&]{return QJsonObject{{"trayAvailabilityKnown",known},{"trayAvailable",available},{"capabilities",QJsonObject{{"source",QJsonObject{{"adapter",adapter}}}}}};});
  fixture.session.refreshSnapshot();
  MainWindow window(fixture.session);window.navigate("settings");window.resize(1280,800);window.show();
  auto* notice=window.findChild<QLabel*>("noTrayNotice");QVERIFY(notice);
  const auto inspectNote=[&]{
   QString found;
   window.settings()->settingsPageCommand({{"action","inspect"},{"page","General"}},[&](Error e,QJsonObject page){
    QVERIFY(!e);
    for(const auto& card:page["cards"].toArray())
     for(const auto& row:card.toObject()["rows"].toArray())
      for(const auto& note:row.toObject()["notes"].toArray())
       if(note.toObject()["name"]=="noTrayNotice")found=note.toObject()["text"].toString();
   });
   return found;
  };
  PUTGD_TRY_VERIFY(notice->isHidden());QCOMPARE(inspectNote(),QString());
  known=true;fixture.session.refreshSnapshot();
  PUTGD_TRY_COMPARE(notice->text(),putgd::strings::settings::settings_window::no_tray_gnome());
  QVERIFY(!notice->isHidden());QCOMPARE(inspectNote(),putgd::strings::settings::settings_window::no_tray_gnome());
  adapter="hyprland-wayland";fixture.session.refreshSnapshot();
  PUTGD_TRY_COMPARE(notice->text(),putgd::strings::settings::settings_window::no_tray());
  QVERIFY(!notice->isHidden());QCOMPARE(inspectNote(),putgd::strings::settings::settings_window::no_tray());
  available=true;fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY(notice->isHidden());QCOMPARE(inspectNote(),QString());
 }
};
QTEST_MAIN(SettingsGui)
#include "test_settings_general.moc"
