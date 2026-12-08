#include <QComboBox>
#include <QAction>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QJsonDocument>
#include "app/OcrModelService.h"
#include "core/PaddleModel.h"
#include "SettingsGuiFixture.h"
// A resident whose PaddleOCR model service is real, with a downloader that waits (or fails) and an ONNX Runtime
// reported present or not; every text.downloadModel the window sends is counted.
struct PaddleSwitch {
 static SettingsService& saved(SettingsService& service,const QString& engine){
  auto doc=threeDestinations();if(!engine.isEmpty()){auto prefs=doc["preferences"].toObject();prefs["textRecognitionEngine"]=engine;doc["preferences"]=prefs;}
  if(!service.save(doc,{}))qFatal("settings not saved");return service;
 }
 QTemporaryDir dir;SettingsService service{dir.filePath("config.json"),[](auto,auto){return Error{};}};
 CredentialStore secrets;UiSessionFixture fixture;OcrModelService models;int requests=0;
 PaddleSwitch(const QString& engine,bool ort,const QStringList& downloader):fixture(saved(service,engine),secrets),models(service,QStringLiteral("/bin/sh"),{},dir.filePath("models/paddleocr")){
  models.setProgram(QStringLiteral("/bin/sh"),downloader);models.setOrtStatusForTesting(ort,ort?QStringLiteral("1.26.0"):QString(),ort?QString():QStringLiteral("ONNX Runtime not found"));
  fixture.server.setOcrModelService(&models);
  fixture.client.beforeDispatch=[this](const QString& method,const QJsonObject&){if(method=="text.downloadModel")++requests;};
  fixture.server.setUiDiagnostics([this]{
   auto diag=fixture.operations().diagnostics();auto caps=diag["capabilities"].toObject();auto text=caps["text"].toObject();
   text["paddle"]=models.status(false);caps["text"]=text;diag["capabilities"]=caps;return diag;
  });
 }
 ~PaddleSwitch(){fixture.server.setOcrModelService(nullptr);}
 QJsonObject download(){return models.status(false)["download"].toObject();}
 QString modelDir(){return dir.filePath("models/paddleocr");}
 bool refreshed(){auto done=std::make_shared<bool>(false);fixture.session.refreshSnapshot([done](Error){*done=true;});return putgd::test::waitFor([done]{return *done;},5000);}
};
class SettingsGui:public SettingsGuiFixture {
 Q_OBJECT
private slots:
 // Recording routed to its own destination with its own sharing mode: opening the
 // Capture page rewrites nothing, and changing the default keeps that route.
 void recordingOutputPreservesInheritanceAndExplicitRoutes(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});auto doc=threeDestinations();auto actions=doc["actions"].toObject();auto region=actions["region"].toObject();region["destination"]="upload";region["profileId"]="synthetic-alternate";region["publicationMode"]="private";actions["region"]=region;
  auto record=actions["record"].toObject();record["shortcut"]="Ctrl+Shift+9";record["destination"]="upload";record["profileId"]="synthetic-third";record["publicationMode"]="share";actions["record"]=record;doc["actions"]=actions;QVERIFY(service.save(doc,{}));const auto original=service.document();QFile stored(service.path());QVERIFY(stored.open(QIODevice::ReadOnly));const auto bytes=stored.readAll();stored.close();
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Output"));window.show();window.findChild<QToolButton*>("captureExceptionsToggle")->setChecked(true);
  PUTGD_COMPARE_STEADY(service.document(),original,500);QVERIFY(stored.open(QIODevice::ReadOnly));QCOMPARE(stored.readAll(),bytes);stored.close();
  auto* base=window.findChild<QComboBox*>("defaultCaptureDestination");base->setCurrentIndex(base->findData("synthetic-alternate"));PUTGD_TRY_COMPARE(service.document()["captureDefaults"].toObject()["profileId"].toString(),QString("synthetic-alternate"));QCOMPARE(service.document()["actions"].toObject()["record"].toObject(),record);
 }
 // #1729: the random-name rows show only for Random names, length and characters only for
 // Random characters, and each choice saves to naming.random*.
 void randomNameRowsFollowTheModeAndSave(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Output"));window.show();
  auto* mode=window.findChild<QComboBox*>("namingMode");auto* style=window.findChild<QComboBox*>("randomStyle");auto* length=window.findChild<QSpinBox*>("randomLength");auto* capitals=window.findChild<QCheckBox*>("randomUppercase");auto* digits=window.findChild<QCheckBox*>("randomDigits");
  QVERIFY(mode&&style&&length&&capitals&&digits);
  PUTGD_TRY_VERIFY(!style->isVisible()&&!length->isVisible());
  mode->setCurrentIndex(mode->findData("generated"));PUTGD_TRY_VERIFY(style->isVisible());QVERIFY(!length->isVisible());QVERIFY(!digits->isVisible());
  PUTGD_TRY_COMPARE(service.document()["naming"].toObject()["mode"].toString(),QString("generated"));QVERIFY(!service.document()["naming"].toObject().contains("randomStyle"));
  style->setCurrentIndex(style->findData("string"));PUTGD_TRY_VERIFY(length->isVisible()&&capitals->isVisible()&&digits->isVisible());
  PUTGD_TRY_COMPARE(service.document()["naming"].toObject()["randomStyle"].toString(),QString("string"));
  length->setValue(8);PUTGD_TRY_COMPARE(service.document()["naming"].toObject()["randomLength"].toInt(),8);
  capitals->setChecked(false);PUTGD_TRY_COMPARE(service.document()["naming"].toObject()["randomUppercase"].toBool(true),false);
  digits->setChecked(false);PUTGD_TRY_COMPARE(service.document()["naming"].toObject()["randomDigits"].toBool(true),false);
  // The kept view state accepts the new keys, or the dashboard refuses to close or capture.
  QVERIFY(!window.settings()->saveViewState().contains("stateError"));
  const auto random=Settings::fromValidated(service.document()).randomName;QCOMPARE(random.style,QString("string"));QCOMPARE(random.length,8);QVERIFY(!random.uppercase);QVERIFY(!random.digits);
  mode->setCurrentIndex(mode->findData("original"));PUTGD_TRY_VERIFY(!style->isVisible()&&!length->isVisible());
 }
 // #1804: turning the sensitive text check on saves it, and the kept view state still accepts the draft.
 void sensitiveTextCheckSavesAndKeepsTheViewState(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");QVERIFY(window.settings()->showPage("Text"));window.show();
  // #1820: one choice per kind, Off, Warn or Redact automatically.
  auto* check=window.findChild<QCheckBox*>("sensitiveTextCheck");auto* email=window.findChild<QComboBox*>("sensitiveTextKind_email");QVERIFY(check&&email);
  check->setChecked(true);PUTGD_TRY_VERIFY(email->isEnabled());email->setCurrentIndex(email->findData("warn"));
  PUTGD_TRY_VERIFY(Settings::fromValidated(service.document()).sensitiveTextCheck);
  PUTGD_TRY_COMPARE(Settings::fromValidated(service.document()).sensitiveTextCategories,(QStringList{"email","card","key","list"}));
  QJsonObject state;PUTGD_TRY_VERIFY((state=window.settings()->saveViewState(),!state.contains("stateError")));
  QVERIFY(state["draft"].toObject()["preferences"].toObject()["sensitiveTextCheck"].toObject()["enabled"].toBool());
  // Apply to all kinds sets all seven, saved as one change.
  auto* all=window.findChild<QAction*>("sensitiveTextApplyAll_redact");QVERIFY(all);all->trigger();
  PUTGD_TRY_COMPARE(Settings::fromValidated(service.document()).sensitiveTextCover,Settings::sensitiveTextCategoryNames());
  PUTGD_TRY_VERIFY((state=window.settings()->saveViewState(),!state.contains("stateError")));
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
 // #2151: the Capture page split into Capture, Save & share and Text & redaction. Pages are found
 // by key; each holds its cards in the planned order; agents show and read them without indexes.
 void capturePagesSplitByKeyWithTheirCards(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();auto* settings=window.settings();
  auto* rail=window.findChild<QListWidget*>("settingsNavigation");QVERIFY(rail);QStringList names;for(int row=0;row<rail->count();++row)names<<rail->item(row)->text();
  QCOMPARE(names,(QStringList{"General","Capture","Save & share","Text & redaction","Hotkeys","Advanced","Error log"}));
  const auto inspect=[&](const QJsonObject& params){QJsonObject answer;Error failed;bool done=false;settings->settingsPageCommand(params,[&](Error e,QJsonObject r){failed=e;answer=r;done=true;});return done&&!failed?answer:QJsonObject{};};
  const auto titles=[&](const QString& page){QStringList out;for(const auto& card:inspect({{"action","inspect"},{"page",page}})["cards"].toArray())out<<card.toObject()["title"].toString();return out;};
  QCOMPARE(titles("Capture"),(QStringList{"Region selection","Capture delay","Scrolling capture","Screen recording","Capture style"}));
  QCOMPARE(titles("Output"),(QStringList{"Capture output","Local copies","File names"}));
  QCOMPARE(titles("Text"),(QStringList{"Text recognition","My redaction list","Sensitive text"}));
  // inspect reads without moving; show moves as the rail does, and names stay keys.
  QCOMPARE(settings->currentPage(),QString("General"));
  const auto shown=inspect({{"action","show"},{"page","Output"}});QCOMPARE(shown["page"].toString(),QString("Output"));QCOMPARE(shown["name"].toString(),QString("Save & share"));QCOMPARE(settings->currentPage(),QString("Output"));QCOMPARE(rail->currentItem()->text(),QString("Save & share"));
  QCOMPARE(window.findChild<QWidget*>("settingsPageHeadingOutput")->property("text").toString(),QString("Save & share"));
  bool refused=false;settings->settingsPageCommand({{"action","show"},{"page","Save & share"}},[&](Error e,QJsonObject){refused=bool(e);});QVERIFY(refused);
  // The redaction boxes report a line count, never their words.
  window.findChild<QPlainTextEdit*>("quickRedactTerms")->setPlainText("Project Apollo\nbuild-host-7");
  const auto text=inspect({{"action","inspect"},{"page","Text"}});QCOMPARE(settings->currentPage(),QString("Output"));
  bool counted=false;for(const auto& card:text["cards"].toArray())for(const auto& value:card.toObject()["rows"].toArray()){const auto row=value.toObject();if(row["control"]=="quickRedactTerms"){counted=true;QCOMPARE(row["label"].toString(),QString("Words and phrases"));QCOMPARE(row["lines"].toInt(),2);QVERIFY(!QJsonDocument(row).toJson().contains("Apollo"));}}
  QVERIFY(counted);QVERIFY(!QJsonDocument(text).toJson().contains("Apollo"));
  // Rows opened inside a card, status lines and the Hotkeys editor are read too.
  const auto rowsOf=[&](const QJsonObject& page){QList<QJsonObject> rows;for(const auto& card:page["cards"].toArray())for(const auto& value:card.toObject()["rows"].toArray())rows<<value.toObject();return rows;};
  window.findChild<QToolButton*>("customFileNamePatternToggle")->setChecked(true);
  bool template_=false;for(const auto& row:rowsOf(inspect({{"action","inspect"},{"page","Output"}})))template_|=row["control"]=="fileTemplate"&&row["in"]=="customFileNamePattern"&&row["label"]=="Copied & uploaded files";QVERIFY(template_);
  bool status=false;for(const auto& row:rowsOf(text))for(const auto& note:row["notes"].toArray())status|=note.toObject()["name"]=="textRecognitionStatus";QVERIFY(status);
  bool hotkey=false;for(const auto& row:rowsOf(inspect({{"action","inspect"},{"page","Shortcuts"}})))hotkey|=row["control"]=="recordRegionShortcut"&&row["kind"]=="text";QVERIFY(hotkey);

  // The view state names the page by key; one saved before the split reads its old index.
  QJsonObject state;PUTGD_TRY_VERIFY((state=settings->saveViewState(),!state.contains("stateError")));QCOMPARE(state["section"].toString(),QString("Output"));
  state["section"]="Text";QVERIFY(settings->restoreViewState(state));QCOMPARE(settings->currentPage(),QString("Text"));
  state["section"]=2;QVERIFY(settings->restoreViewState(state));QCOMPARE(settings->currentPage(),QString("Shortcuts"));
  state["section"]=1;QVERIFY(settings->restoreViewState(state));QCOMPARE(settings->currentPage(),QString("Capture"));
  state["section"]="Nowhere";QVERIFY(!settings->restoreViewState(state));
  // Output openers land on Save & share; Reload from file… names each setting's page.
  window.showLocalCopySettings();QCOMPARE(settings->currentPage(),QString("Output"));settings->showPage("Capture");window.showCaptureSettings();QCOMPARE(settings->currentPage(),QString("Output"));
  for(const auto& [path,page]:QList<QPair<QString,QString>>{{"/naming/mode","Output"},{"/archive/keepUploads","Output"},{"/captureDefaults/profileId","Output"},{"/actions/record/profileId","Output"},{"/actions/region/shortcut","Shortcuts"},{"/preferences/uploadClipboardBehavior","Output"},{"/preferences/quickRedactTerms","Text"},{"/preferences/sensitiveTextCheck","Text"},{"/preferences/textRecognitionLanguages","Text"},{"/preferences/textRecognitionEngine","Text"},{"/preferences/captureStyle","Capture"},{"/preferences/scrollCaptureMaxHeight","Capture"},{"/preferences/recordingFrameRate","Capture"},{"/limits/maxFiles","Advanced"},{"/preferences/notifications","General"}})QCOMPARE(SettingsWindow::settingPage(path),page);
 }
 // #2151: the kinds hide while the check is off and come back with their saved choices; Custom
 // file-name pattern hides under Random names and keeps its open state; the no-output warning and
 // its two buttons are one block; the status band drops its output pill on Save & share only.
 void savedChoicesSurviveTheRowsThatHide(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();auto* settings=window.settings();
  const auto inspect=[&](const QJsonObject& params){QJsonObject answer;Error failed;bool done=false;settings->settingsPageCommand(params,[&](Error e,QJsonObject r){failed=e;answer=r;done=true;});return done&&!failed?answer:QJsonObject{};};
  const auto rowsOf=[&](const QJsonObject& page){QList<QJsonObject> rows;for(const auto& card:page["cards"].toArray())for(const auto& value:card.toObject()["rows"].toArray())rows<<value.toObject();return rows;};
  QVERIFY(settings->showPage("Output"));
  // An action with its own output: its header (summary and Remove), then its Destination and Sharing.
  PUTGD_TRY_VERIFY(settings->isEnabled());auto* add=window.findChild<QAction*>("addClipboardException");QVERIFY(add);add->trigger();PUTGD_TRY_VERIFY(window.findChild<QWidget*>("captureExceptionClipboard")->isVisibleTo(settings));
  bool header=false,fields=false;for(const auto& row:rowsOf(inspect({{"action","inspect"},{"page","Output"}}))){bool remove=false;for(const auto& b:row["buttons"].toArray())remove|=b.toObject()["name"]=="removeClipboardException";header|=row["in"]=="captureExceptionClipboard"&&remove;fields|=row["in"]=="captureEditorClipboard"&&row["control"]=="profileClipboard";}
  QVERIFY(header);QVERIFY(fields);
  QVERIFY(settings->showPage("Text"));auto* check=window.findChild<QCheckBox*>("sensitiveTextCheck");auto* email=window.findChild<QComboBox*>("sensitiveTextKind_email");auto* all=window.findChild<QWidget*>("sensitiveTextApplyAll");QVERIFY(check&&email&&all);
  PUTGD_TRY_VERIFY(!email->isVisible()&&!all->isVisible());
  check->setChecked(true);PUTGD_TRY_VERIFY(email->isVisible()&&all->isVisible());email->setCurrentIndex(email->findData("redact"));
  PUTGD_TRY_VERIFY(Settings::fromValidated(service.document()).sensitiveTextCover.contains("email"));
  check->setChecked(false);PUTGD_TRY_VERIFY(!email->isVisible());check->setChecked(true);PUTGD_TRY_VERIFY(email->isVisible());QCOMPARE(email->currentData().toString(),QString("redact"));
  QVERIFY(!window.findChild<QWidget*>("sensitiveTextUnavailable")->isVisible());
  QVERIFY(settings->showPage("Output"));auto* mode=window.findChild<QComboBox*>("namingMode");auto* toggle=window.findChild<QToolButton*>("customFileNamePatternToggle");auto* panel=window.findChild<QWidget*>("customFileNamePattern");QVERIFY(mode&&toggle&&panel);
  QCOMPARE(toggle->accessibleName(),QString("Custom file-name pattern"));toggle->setChecked(true);PUTGD_TRY_VERIFY(panel->isVisible());
  mode->setCurrentIndex(mode->findData("generated"));PUTGD_TRY_VERIFY(!toggle->isVisible()&&!panel->isVisible());
  mode->setCurrentIndex(mode->findData("original"));PUTGD_TRY_VERIFY(toggle->isVisible()&&panel->isVisible());
  // Tab follows the rows as shown: Naming, the pattern's help and chevron, its templates, then When a name exists;
  // Save to and Browse…, then Different folders by file type.
  const auto after=[](QWidget* from,int steps){QStringList names;for(QWidget* w=from;steps-->0;){do w=w->nextInFocusChain();while(!(w->focusPolicy()&Qt::TabFocus)||!w->isVisible());names<<w->objectName();}return names;};
  QCOMPARE(after(mode,3),(QStringList{"customFileNamePatternToggleHelp","customFileNamePatternToggle","fileTemplate"}));
  QCOMPARE(after(window.findChild<QWidget*>("textTemplate"),2),(QStringList{"collisionPolicyHelp","collisionPolicy"}));
  QVERIFY(after(window.findChild<QWidget*>("archiveRoot"),2).last()=="categoryFoldersToggle");
  // Tab leaves the rail for the page (the hidden tab bar never takes it).
  {window.activateWindow();auto* rail=window.findChild<QWidget*>("settingsNavigation");rail->setFocus(Qt::TabFocusReason);PUTGD_TRY_VERIFY(rail->hasFocus());QTest::keyClick(rail,Qt::Key_Tab);PUTGD_TRY_VERIFY(QApplication::focusWidget()&&QApplication::focusWidget()!=rail&&settings->isAncestorOf(QApplication::focusWidget()));}
  // A help click never toggles the row.
  auto* help=window.findChild<QToolButton*>("customFileNamePatternToggleHelp");QVERIFY(help);help->click();QVERIFY(toggle->isChecked());PUTGD_TRY_VERIFY(window.findChild<QLabel*>("customFileNamePatternToggleHelpText"));
  auto* note=window.findChild<QLabel*>("customFileNamePatternToggleHelpText");QTest::mouseClick(note,Qt::LeftButton);QVERIFY(toggle->isChecked());
  auto* destination=window.findChild<QComboBox*>("defaultCaptureDestination");destination->setCurrentIndex(destination->findData(QString{}));window.findChild<QCheckBox*>("keepUploadCopies")->setChecked(false);
  auto* block=window.findChild<QWidget*>("captureOutputBlock");PUTGD_TRY_VERIFY(block->isVisible());
  for(const auto* name:{"captureOutputNotice","enableLocalCopies","chooseCaptureDestination"})QVERIFY2(block->isAncestorOf(window.findChild<QWidget*>(name)),name);
  // Side by side while both fit; under each other when the block is too narrow for their measured widths.
  auto* keepButton=window.findChild<QWidget*>("enableLocalCopies");auto* chooseButton=window.findChild<QWidget*>("chooseCaptureDestination");PUTGD_TRY_COMPARE(keepButton->y(),chooseButton->y());
  // Labels three times as large no longer fit side by side in the row, so the block stacks them
  // (in the minimum window: a wide one's content column has room even for these).
  const auto wide=window.size();window.resize(window.minimumSize());
  const auto font=keepButton->font();auto large=font;large.setPixelSize(QFontInfo(font).pixelSize()*3);keepButton->setFont(large);chooseButton->setFont(large);PUTGD_TRY_VERIFY(chooseButton->y()>keepButton->y());QCOMPARE(chooseButton->x(),keepButton->x());
  // Stacked, the block grows: the warning, then each button below the last, nothing overlapping.
  auto* notice=window.findChild<QWidget*>("captureOutputNotice");PUTGD_TRY_VERIFY(block->height()>=block->heightForWidth(block->width())&&notice->geometry().bottom()<keepButton->y()&&keepButton->geometry().bottom()<chooseButton->y()&&chooseButton->geometry().bottom()<block->height());
  keepButton->setFont(font);chooseButton->setFont(font);window.resize(wide);PUTGD_TRY_COMPARE(keepButton->y(),chooseButton->y());  auto* pill=window.findChild<QWidget*>("captureOutputGroup");QVERIFY(pill);PUTGD_TRY_VERIFY(!pill->isVisible());
  settings->showPage("Capture");PUTGD_TRY_VERIFY(pill->isVisible());settings->showPage("Text");PUTGD_TRY_VERIFY(pill->isVisible());settings->showPage("Output");PUTGD_TRY_VERIFY(!pill->isVisible());
  // Keep a local copy, on the same page, turns the checkbox on.
  window.findChild<QPushButton*>("enableLocalCopies")->click();PUTGD_TRY_VERIFY(Settings::fromValidated(service.document()).archive.keepUploads);
 }
 // #2151: on Save & share the band's output warning hides only when the page states every reason inline.
 // No default output (stated under Destination) plus an action whose own output can't upload privately
 // (not stated there) keeps the warning.
 void outputWarningStaysForReasonsThePageDoesNotShow(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});auto doc=threeDestinations();
  doc["captureDefaults"]=QJsonObject{{"destination","local"},{"profileId",QJsonValue::Null},{"publicationMode","default"}};auto archive=doc["archive"].toObject();archive["keepUploads"]=false;doc["archive"]=archive;QVERIFY(service.save(doc,{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();auto* settings=window.settings();QVERIFY(settings->showPage("Output"));
  auto* warning=window.findChild<QWidget*>("commandOutputWarning");auto* block=window.findChild<QWidget*>("captureOutputBlock");QVERIFY(warning&&block);
  PUTGD_TRY_VERIFY(block->isVisible());PUTGD_VERIFY_STEADY(!warning->isVisible(),200);
  doc=service.document();auto actions=doc["actions"].toObject();auto clipboard=actions["clipboard"].toObject();clipboard["destination"]="upload";clipboard["profileId"]="synthetic-alternate";clipboard["publicationMode"]="private";actions["clipboard"]=clipboard;doc["actions"]=actions;QVERIFY(service.save(doc,service.revision()));
  fixture.session.refreshSnapshot();PUTGD_TRY_VERIFY(warning->isVisible());
  // Changed elsewhere while the page is open: a working output, then none again; the page and the band agree.
  doc=threeDestinations();QVERIFY(service.save(doc,service.revision()));fixture.session.refreshSnapshot();PUTGD_TRY_VERIFY(!block->isVisible()&&!warning->isVisible());
  doc["captureDefaults"]=QJsonObject{{"destination","local"},{"profileId",QJsonValue::Null},{"publicationMode","default"}};archive=doc["archive"].toObject();archive["keepUploads"]=false;doc["archive"]=archive;QVERIFY(service.save(doc,service.revision()));fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY(block->isVisible());PUTGD_VERIFY_STEADY(!warning->isVisible(),200);
  // A config from before captureDefaults: Capture region's output is the default, as on the page.
  doc=threeDestinations();doc.remove("captureDefaults");archive=doc["archive"].toObject();archive["keepUploads"]=false;doc["archive"]=archive;actions=doc["actions"].toObject();clipboard=actions["clipboard"].toObject();clipboard["destination"]="local";clipboard["profileId"]=QJsonValue::Null;actions["clipboard"]=clipboard;
  for(const auto& name:actions.keys())if(name!="clipboard"){auto route=actions[name].toObject();if(route["destination"]=="default"){route["destination"]="upload";route["profileId"]="development-s3";route["publicationMode"]="default";actions[name]=route;}}doc["actions"]=actions;
  {const auto saved=service.save(doc,service.revision());QVERIFY2(bool(saved),qPrintable(saved.error.message));}fixture.session.refreshSnapshot();PUTGD_TRY_VERIFY(!block->isVisible()&&warning->isVisible());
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
  // Recorder refusals (unsupported key, bare printable key, duplicate) keep recording active and reset "Press keys…".
  record->click();ready({});
  QKeyEvent unsupported(QEvent::KeyPress,Qt::Key_unknown,Qt::NoModifier);QApplication::sendEvent(record,&unsupported);
  QKeyEvent unsupportedRel(QEvent::KeyRelease,Qt::Key_unknown,Qt::NoModifier);QApplication::sendEvent(record,&unsupportedRel);
  QCOMPARE(transitions.size(),11);QCOMPARE(record->text(),QStringLiteral("Press keys\u2026"));
  QKeyEvent bareA(QEvent::KeyPress,Qt::Key_A,Qt::NoModifier);QApplication::sendEvent(record,&bareA);
  QKeyEvent bareARel(QEvent::KeyRelease,Qt::Key_A,Qt::NoModifier);QApplication::sendEvent(record,&bareARel);
  QCOMPARE(transitions.size(),11);QCOMPARE(record->text(),QStringLiteral("Press keys\u2026"));
  QVERIFY(editor.inspectState()["rows"].toArray()[0].toObject()["bindingNote"].toString().contains("Add Ctrl, Alt or Meta"));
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
 // The Hotkeys page is built hidden, when every row still has Qt's unplaced 100 px width. Its first
 // view put each caption above its key until some later refresh re-measured the rows; the rows are
 // side by side from the first frame they paint, with no snapshot or status refresh in between.
 void hotkeyRowsAreInlineOnTheFirstViewOfTheirPage(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);QSignalSpy status(&fixture.session,&UiSession::statusChanged);MainWindow window(fixture.session);window.resize(1440,880);window.navigate("settings");window.show();
  QVERIFY(putgd::test::waitForWindowExposed(&window));auto* settings=window.settings();QCOMPARE(settings->currentPage(),QString("General"));
  // The opening snapshot lands while General is shown, as it does long before anyone opens Hotkeys;
  // after it nothing refreshes the editor, so only the page's own layout can place its rows.
  PUTGD_TRY_VERIFY(status.count()>0);putgd::test::settle(200);const auto refreshes=status.count();
  auto* editor=settings->shortcutEditor();QVERIFY(editor);QVERIFY(!editor->isVisible());
  QList<QWidget*> rows;for(auto* row:editor->findChildren<QWidget*>())if(row->property("preferenceRow").toBool()&&row->objectName().startsWith("shortcutRow"))rows<<row;
  QVERIFY(rows.size()>=6);
  // How each row is arranged when it first paints: stacked, or its key not to the right of its caption.
  struct FirstPaint:QObject{QHash<QObject*,bool> stacked;bool eventFilter(QObject* o,QEvent* e)override{if(e->type()==QEvent::Paint&&!stacked.contains(o)){auto* row=static_cast<QWidget*>(o);auto* caption=row->findChild<QLabel*>(row->objectName().replace("shortcutRow","shortcutCaption"));auto* key=row->findChild<QPushButton*>("record"+row->objectName().mid(QString("shortcutRow").size())+"Shortcut");
   stacked.insert(o,row->property("stacked").toBool()||!caption||!key||key->mapTo(row,QPoint(0,0)).x()<=caption->geometry().right());}return false;}} firstPaint;
  for(auto* row:std::as_const(rows))row->installEventFilter(&firstPaint);
  auto* rail=window.findChild<QListWidget*>("settingsNavigation");QVERIFY(rail);int hotkeys=-1;for(int i=0;i<rail->count();++i)if(rail->item(i)->text()=="Hotkeys")hotkeys=i;QVERIFY(hotkeys>=0);
  rail->setCurrentRow(hotkeys);
  PUTGD_TRY_VERIFY(editor->isVisible()&&firstPaint.stacked.size()>=3);
  putgd::test::settle(100);
  for(auto it=firstPaint.stacked.cbegin();it!=firstPaint.stacked.cend();++it)QVERIFY2(!it.value(),qPrintable(it.key()->objectName()+" painted stacked first"));
  for(auto* row:std::as_const(rows)){
   QVERIFY2(row->width()>400,qPrintable(row->objectName()+" is "+QString::number(row->width())+" px"));
   QVERIFY2(!row->property("stacked").toBool(),qPrintable(row->objectName()+" is stacked"));
   auto* line=qobject_cast<QBoxLayout*>(row->layout()->itemAt(0)->layout());QVERIFY(line);QCOMPARE(line->direction(),QBoxLayout::LeftToRight);
  }
  QCOMPARE(editor->inspectState()["columns"].toInt(),2);
  QCOMPARE(status.count(),refreshes);
 }
 // A row too narrow for its caption beside its key stacks them, and goes back side by side once wide again.
 void hotkeyRowsStackWhenNarrowAndUnstackWhenWide(){
  ShortcutEditor editor;editor.resize(900,800);editor.show();QVERIFY(putgd::test::waitForWindowExposed(&editor));
  auto* row=editor.findChild<QWidget*>("shortcutRowRegion");QVERIFY(row);auto* line=qobject_cast<QBoxLayout*>(row->layout()->itemAt(0)->layout());QVERIFY(line);
  PUTGD_TRY_VERIFY(row->width()>400);QVERIFY(!row->property("stacked").toBool());QCOMPARE(line->direction(),QBoxLayout::LeftToRight);
  editor.resize(300,800);
  PUTGD_TRY_VERIFY(row->width()<330&&row->property("stacked").toBool());QCOMPARE(line->direction(),QBoxLayout::TopToBottom);
  // Stacked rows are taller, and the card grows to hold them: no row overlaps the next.
  PUTGD_TRY_VERIFY(row->height()>=row->minimumHeight()&&row->height()>2*Ui::scaled(Ui::Metric::control));
  editor.resize(900,800);
  PUTGD_TRY_VERIFY(row->width()>400&&!row->property("stacked").toBool());QCOMPARE(line->direction(),QBoxLayout::LeftToRight);
 }
 // Redesigned Hotkeys: 150 ms prepare flash guard, §6 command-readiness hidden on idle Not set rows,
 // and ui.hotkeys inspect/set/clear/check/restore agent path.
 void hotkeysPrepareGuardReadinessAndAgentCommands(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();auto* settings=window.settings();
  QVERIFY(settings->showPage("Shortcuts"));
  auto* editor=settings->shortcutEditor();QVERIFY(editor);
  // §6 command-readiness note is hidden on an idle Not set row, and appears once a key is set or while recording.
  const QJsonObject syntheticCaps{
   {"encryptedRegion",QJsonObject{{"shown",false},{"available",false},{"reason","Finish the Encrypted links check in Destinations first."},{"reasonCode","encrypt_check_required"}}},
   {"uploadFiles",QJsonObject{{"noDestination",false},{"encryptedCheckRequired",true},{"encryptedEntry",QJsonObject{{"shown",true}}}}},
   // "Other uploads go to": a command that can't work at all says so even without a key; one that still works for some content only with one.
   {"routes",QJsonObject{{"album",QJsonObject{{"available",false},{"reason","Pics only hosts images, so it can't show put.gd albums."},{"reasonCode","page_unavailable"}}},
    {"clipboard",QJsonObject{{"available",true},{"reason","Pics takes only PNG files, so copied text and other files can't upload."},{"reasonCode","destination_type_unsupported"}}}}}
  };
  const QJsonObject syntheticStatus{{"holder","kde"},{"available",true},{"bindings",QJsonObject{
   {"region",QJsonObject{{"requested","Ctrl+Shift+1"},{"actual",QJsonArray{"Ctrl+Shift+1"}},{"bound",true},{"state","bound"}}}
  }}};
  fixture.server.setUiDiagnostics([&]{return QJsonObject{{"shortcuts",syntheticStatus},{"capabilities",syntheticCaps}};});
  fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY(editor->inspectState()["holder"].toString()=="kde");
  auto rowFor=[&](const QString& action){
   for(const auto& item:editor->inspectState()["rows"].toArray()){const auto o=item.toObject();if(o["action"].toString()==action)return o;}
   return QJsonObject{};
  };
  QVERIFY(rowFor("regionencrypted")["commandNote"].toString().isEmpty());
  QVERIFY(rowFor("uploadencrypted")["commandNote"].toString().isEmpty());
  QCOMPARE(rowFor("album")["commandNote"].toString(),QString("Pics only hosts images, so it can't show put.gd albums."));
  QVERIFY(rowFor("clipboard")["commandNote"].toString().isEmpty());
  // Drive via settings->hotkeysCommand (set, inspect, clear, check).
  const auto drive=[&](const QJsonObject& params,Error* outErr=nullptr){
   QJsonObject out;Error err;bool done=false;
   settings->hotkeysCommand(params,[&](Error e,QJsonObject r){err=e;out=r;done=true;});
   (void)putgd::test::waitFor([&]{return done;},5000);
   if(outErr)*outErr=done?err:Error{"timeout","hotkeysCommand timed out",{}};return out;
  };
  Error err;
  auto res=drive({{"action","set"},{"hotkeyAction","regionencrypted"},{"shortcut","Ctrl+Shift+E"}},&err);
  QVERIFY2(!err,qPrintable(err.message));
  QVERIFY(rowFor("regionencrypted")["commandNote"].toString().contains("Finish the Encrypted links check"));
  drive({{"action","set"},{"hotkeyAction","clipboard"},{"shortcut","Ctrl+Alt+Shift+K"}},&err);
  QVERIFY2(!err,qPrintable(err.message));
  QVERIFY(rowFor("clipboard")["commandNote"].toString().startsWith("Pics takes only PNG files"));
  drive({{"action","clear"},{"hotkeyAction","clipboard"}},&err);
  // Bare printable key is rejected by agent set with shortcut_invalid.
  drive({{"action","set"},{"hotkeyAction","album"},{"shortcut","A"}},&err);
  QCOMPARE(err.code,QString("shortcut_invalid"));
  // Clear removes the key and hides the §6 command-readiness note again.
  drive({{"action","clear"},{"hotkeyAction","regionencrypted"}},&err);
  QVERIFY2(!err,qPrintable(err.message));
  QVERIFY(rowFor("regionencrypted")["key"].toString().isEmpty());
  QVERIFY(rowFor("regionencrypted")["commandNote"].toString().isEmpty());
  // 150 ms prepare timer suppresses "Preparing…" and "Pausing hotkeys…" on immediate start, shows after 150 ms.
  std::function<void(Error)> ready;
  editor->setRecordingControl([&](bool active,std::function<void(Error)> reply){if(active)ready=std::move(reply);else if(reply)reply({});});
  auto* btn=editor->findChild<QPushButton*>("recordRegionShortcut");QVERIFY(btn);
  btn->click();
  QVERIFY(btn->text()!=QStringLiteral("Preparing\u2026"));
  QVERIFY(!editor->inspectState()["holderText"].toString().contains("Pausing"));
  QVERIFY(putgd::test::waitFor([&]{return btn->text()==QStringLiteral("Preparing\u2026")&&editor->inspectState()["holderText"].toString().contains("Pausing");},600));
  if(ready)ready({});
  QCOMPARE(btn->text(),QStringLiteral("Press keys\u2026"));
  QVERIFY(editor->inspectState()["holderText"].toString().contains("Hotkeys are paused"));
  editor->cancelRecording();
  // Sol A3 + A4 + A2: re-setting original key on a changed row invokes restoreAction_; stale status stays pending;
  // backend clear error on an empty-config desktop-assigned row surfaces both in row and to agent.
  int restoreCalls=0,checkCalls=0;
  editor->setRestoreAction([&](const QString& act,auto cb){++restoreCalls;cb({},{{"holder","kde"},{"available",true},{"bindings",QJsonObject{{act,QJsonObject{{"requested","Ctrl+Shift+1"},{"actual",QJsonArray{"Ctrl+Shift+1"}},{"bound",true},{"state","bound"}}}}}});});
  editor->setRefreshAction([&](auto cb){++checkCalls;cb({},{});});
  editor->setStatus({{"holder","kde"},{"available",true},{"bindings",QJsonObject{
   {"region",QJsonObject{{"requested","Ctrl+Shift+1"},{"actual",QJsonArray{"Meta+F4"}},{"bound",true},{"state","changed"},{"previous","Ctrl+Shift+1"},{"settings","System Settings"}}}
  }}});
  Error setSameErr;bool setSameDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Shift+1",[&](Error e,bool){setSameErr=e;setSameDone=true;});
  QVERIFY(setSameDone);QVERIFY(!setSameErr);
  QCOMPARE(restoreCalls,1);QCOMPARE(checkCalls,0);
  // Stale backend report (even changed/conflict) for previous key stays pending until backend reports the new key (Sol A4).
  bool setNewDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+9",[&](Error,bool){setNewDone=true;});
  QVERIFY(setNewDone);
  editor->setStatus({{"holder","kde"},{"available",true},{"bindings",QJsonObject{
   {"region",QJsonObject{{"requested","Ctrl+Shift+1"},{"actual",QJsonArray{"Meta+F4"}},{"bound",true},{"state","changed"},{"previous","Ctrl+Shift+1"},{"settings","System Settings"}}}
  }}});
  QCOMPARE(rowFor("region")["state"].toString(),QString("pending"));
  // Portal-managed changed row retains Check again instead of calling unsupported Restore (Sol A3).
  editor->setStatus({{"holder","portal"},{"available",true},{"bindings",QJsonObject{
   {"region",QJsonObject{{"requested","Ctrl+Alt+9"},{"actual",QJsonArray{"Meta+F7"}},{"bound",true},{"managed",true},{"state","changed"}}}
  }}});
  int portalRestoreBefore=restoreCalls,portalCheckBefore=checkCalls;
  bool portalDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+9",[&](Error,bool){portalDone=true;});
  QVERIFY(portalDone);
  QCOMPARE(restoreCalls,portalRestoreBefore);QCOMPARE(checkCalls,portalCheckBefore+1);
  // Backend clear error on empty-config desktop-assigned row surfaces error in row and agent callback (Sol A2).
  editor->setClearBackendAction([&](const QString&,auto cb){cb({"shortcut_unavailable","Desktop refused clear",{}},{});});
  editor->setStatus({{"holder","kde"},{"available",true},{"bindings",QJsonObject{
   {"album",QJsonObject{{"requested",""},{"actual",QJsonArray{"Meta+F8"}},{"bound",true},{"state","changed"},{"settings","System Settings"}}}
  }}});
  Error clearErr;bool clearDone=false;
  editor->clearHotkeyFromAgent("album",[&](Error e,bool){clearErr=e;clearDone=true;});
  QVERIFY(clearDone);QCOMPARE(clearErr.code,QString("shortcut_unavailable"));
  QVERIFY(rowFor("album")["bindingNote"].toString().contains("Couldn't clear hotkey"));

  // Sol A3 delayed-resume contract: delayed completion, interruption by a new recording,
  // superseding edit on the same row, and backend resume failure.
  std::function<void(Error)> resumeReady;
  editor->setRecordingControl([&](bool active,std::function<void(Error)> reply){
   if(active){ready=std::move(reply);}else{resumeReady=std::move(reply);}
  });
  auto setChangedRegion=[&](const QString& configured){
   editor->setStatus({{"holder","kde"},{"available",true},{"bindings",QJsonObject{
    {"region",QJsonObject{{"requested",configured},{"actual",QJsonArray{"Meta+F4"}},{"bound",true},{"state","changed"},{"previous",configured},{"settings","System Settings"}}}
   }}});
  };
  const QString curKey=editor->editors().value("region")->text();
  // 1) Delayed resume -> Restore runs only after resume completes.
  setChangedRegion(curKey);
  btn->click();if(ready)ready({});
  int beforeRestore=restoreCalls;
  Error delayedErr;bool delayedDone=false;
  editor->setHotkeyFromAgent("region",curKey,[&](Error e,bool){delayedErr=e;delayedDone=true;});
  QVERIFY(!delayedDone);QCOMPARE(restoreCalls,beforeRestore);
  QVERIFY(bool(resumeReady));
  {auto cb=std::move(resumeReady);resumeReady={};cb({});}
  QVERIFY(delayedDone);QVERIFY(!delayedErr);QCOMPARE(restoreCalls,beforeRestore+1);
  // 2) Starting another recording before resume finishes settles pending continuation with shortcut_recording_interrupted.
  setChangedRegion(curKey);
  btn->click();if(ready)ready({});
  beforeRestore=restoreCalls;
  Error interErr;bool interDone=false;
  editor->setHotkeyFromAgent("region",curKey,[&](Error e,bool){interErr=e;interDone=true;});
  QVERIFY(!interDone);QVERIFY(bool(resumeReady));
  auto staleResume=std::move(resumeReady);resumeReady={};
  auto* albumBtn=editor->findChild<QPushButton*>("recordAlbumShortcut");QVERIFY(albumBtn);
  albumBtn->click();
  QVERIFY(interDone);QCOMPARE(interErr.code,QString("shortcut_recording_interrupted"));
  QCOMPARE(restoreCalls,beforeRestore);
  staleResume({});
  QCOMPARE(restoreCalls,beforeRestore);
  editor->cancelRecording();
  if(resumeReady){auto cb=std::move(resumeReady);resumeReady={};cb({});}
  // 3) Superseding edit on the same row while resume is delayed rejects the stale continuation.
  setChangedRegion(curKey);
  btn->click();if(ready)ready({});
  beforeRestore=restoreCalls;
  Error superErr;bool superDone=false;
  editor->setHotkeyFromAgent("region",curKey,[&](Error e,bool){superErr=e;superDone=true;});
  QVERIFY(!superDone);QVERIFY(bool(resumeReady));
  Error newerErr;bool newerDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+7",[&](Error e,bool){newerErr=e;newerDone=true;});
  QVERIFY(newerDone);QVERIFY(!newerErr);
  {auto cb=std::move(resumeReady);resumeReady={};cb({});}
  QVERIFY(superDone);QCOMPARE(superErr.code,QString("shortcut_recording_interrupted"));
  QCOMPARE(restoreCalls,beforeRestore);
  QCOMPARE(editor->editors().value("region")->text(),QString("Ctrl+Alt+7"));
  // 4) Backend resume error aborts Restore, clears pendingAnnouncement_, and surfaces the error to both row and agent.
  setChangedRegion("Ctrl+Alt+7");
  btn->click();if(ready)ready({});
  beforeRestore=restoreCalls;
  Error failResumeErr;bool failResumeDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+7",[&](Error e,bool){failResumeErr=e;failResumeDone=true;});
  QVERIFY(!failResumeDone);QVERIFY(bool(resumeReady));
  {auto cb=std::move(resumeReady);resumeReady={};cb({"shortcut_recording_failed","Backend refused resume",{}});}
  QVERIFY(failResumeDone);QCOMPARE(failResumeErr.code,QString("shortcut_recording_failed"));
  QCOMPARE(restoreCalls,beforeRestore);
  QVERIFY(rowFor("region")["bindingNote"].toString().contains("Couldn't restore hotkey"));
  // A subsequent changed-but-bound status must NOT announce a stale success after resume failure.
  auto* announcer=editor->findChild<QLabel*>("shortcutLiveAnnouncer");
  QVERIFY(announcer);
  setChangedRegion("Ctrl+Alt+7");
  QVERIFY2(!announcer->accessibleName().contains("hotkey set to"),qPrintable(announcer->accessibleName()));
  // 5) A second same-key agent request arriving while resume is still in flight waits for resume too (Sol R4).
  setChangedRegion("Ctrl+Alt+7");
  btn->click();if(ready)ready({});
  beforeRestore=restoreCalls;
  Error firstErr;bool firstDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+7",[&](Error e,bool){firstErr=e;firstDone=true;});
  QVERIFY(!firstDone);QVERIFY(bool(resumeReady));
  Error secondErr;bool secondDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+7",[&](Error e,bool){secondErr=e;secondDone=true;});
  QVERIFY(!secondDone);QCOMPARE(restoreCalls,beforeRestore);
  {auto cb=std::move(resumeReady);resumeReady={};cb({});}
  QVERIFY(firstDone);QCOMPARE(firstErr.code,QString("shortcut_recording_interrupted"));
  QVERIFY(secondDone);QVERIFY(!secondErr);
  QCOMPARE(restoreCalls,beforeRestore+1);
  // 6) Different-key edit ending a recording clears preserved Restore metadata so repeating the new key
  // during delayed resume does not restore the obsolete old key (Sol R5).
  setChangedRegion("Ctrl+Alt+7");
  btn->click();if(ready)ready({});
  beforeRestore=restoreCalls;
  int beforeCheck=checkCalls;
  Error diffKeyErr;bool diffKeyDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+6",[&](Error e,bool){diffKeyErr=e;diffKeyDone=true;});
  QVERIFY(diffKeyDone);QVERIFY(!diffKeyErr);QVERIFY(bool(resumeReady));
  Error repeatNewErr;bool repeatNewDone=false;
  editor->setHotkeyFromAgent("region","Ctrl+Alt+6",[&](Error e,bool){repeatNewErr=e;repeatNewDone=true;});
  QVERIFY(!repeatNewDone);
  {auto cb=std::move(resumeReady);resumeReady={};cb({});}
  QVERIFY(repeatNewDone);QVERIFY(!repeatNewErr);
  QCOMPARE(restoreCalls,beforeRestore);
  QCOMPARE(checkCalls,beforeCheck+1);
  QCOMPARE(editor->editors().value("region")->text(),QString("Ctrl+Alt+6"));
  // Restore synchronous recording control before autosave checks.
  editor->setRecordingControl([&](bool,std::function<void(Error)> reply){if(reply)reply({});});
  // Sol A1: autosave failure and external-edit conflict settle ui.hotkeys with the error and never report false success.
  {
   QTemporaryDir saveDir;SettingsService saveService(saveDir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(saveService.save(threeDestinations(),{}));
   CredentialStore saveSecrets;UiSessionFixture saveFixture(saveService,saveSecrets);MainWindow saveWindow(saveFixture.session);saveWindow.navigate("settings");saveWindow.show();auto* saveSettings=saveWindow.settings();
   QVERIFY(saveSettings->showPage("Shortcuts"));
   const auto driveSave=[&](const QJsonObject& params,Error* outErr=nullptr){
    QJsonObject out;Error e;bool done=false;
    saveSettings->hotkeysCommand(params,[&](Error errVal,QJsonObject r){e=errVal;out=r;done=true;});
    (void)putgd::test::waitFor([&]{return done;},5000);
    if(outErr)*outErr=done?e:Error{"timeout","hotkeysCommand timed out",{}};return out;
   };
   Error saveErr;
   saveFixture.client.failOnce["settings.save"]={"config_save_failed","Synthetic disk write refused",{}};
   driveSave({{"action","set"},{"hotkeyAction","album"},{"shortcut","Ctrl+Alt+8"}},&saveErr);
   QCOMPARE(saveErr.code,QString("config_save_failed"));
   QVERIFY(saveService.document()["actions"].toObject()["album"].toObject()["shortcut"].toString().isEmpty());
   // Repeating the same key while autosave is blocked (!needsSave draft match) must settle with settings_not_saved.
   driveSave({{"action","set"},{"hotkeyAction","album"},{"shortcut","Ctrl+Alt+8"}},&saveErr);
   QCOMPARE(saveErr.code,QString("settings_not_saved"));
   // External-edit conflict settles waiting ui.hotkeys with config_conflict.
   QTemporaryDir conflictDir;SettingsService conflictService(conflictDir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(conflictService.save(threeDestinations(),{}));
   CredentialStore conflictSecrets;UiSessionFixture conflictFixture(conflictService,conflictSecrets);MainWindow conflictWindow(conflictFixture.session);conflictWindow.navigate("settings");conflictWindow.show();auto* conflictSettings=conflictWindow.settings();
   QVERIFY(conflictSettings->showPage("Shortcuts"));
   conflictFixture.client.failOnce["settings.save"]={"config_conflict","Configuration changed on disk",{}};
   Error conflictErr;bool conflictDone=false;
   conflictSettings->hotkeysCommand({{"action","set"},{"hotkeyAction","album"},{"shortcut","Ctrl+Alt+8"}},[&](Error e,QJsonObject){conflictErr=e;conflictDone=true;});
   QVERIFY(putgd::test::waitFor([&]{return conflictDone;},5000));
   QCOMPARE(conflictErr.code,QString("config_conflict"));
  }
 }
 // Choosing PaddleOCR starts its model download at once, with the progress and Cancel the button gives. It starts
 // only on that switch: never on opening Settings with PaddleOCR saved, nor on a refresh, nor again after a cancel or
 // a failure; never for a damaged or unsafe folder or without ONNX Runtime, where Download model and the warning stay.
 void switchingToPaddleStartsTheModelDownloadOnce(){
  const QStringList waits{"-c","exec sleep 30","sh"},fails{"-c","exit 3","sh"};
  const auto open=[](PaddleSwitch& paddle){
   auto window=std::make_unique<MainWindow>(paddle.fixture.session);window->navigate("settings");window->show();
   if(!window->settings()->showPage("Text"))return std::unique_ptr<MainWindow>();
   return window;
  };
  {
   PaddleSwitch paddle("",true,waits);QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");auto* action=window->findChild<QPushButton*>("paddleModelAction");
   auto* progress=window->findChild<QProgressBar*>("paddleModelProgress");auto* warning=window->findChild<QLabel*>("paddleModelWarning");
   QVERIFY(engine&&action&&progress&&warning);
   PUTGD_COMPARE_STEADY(paddle.requests,0,300);
   engine->setCurrentIndex(engine->findData("paddle"));
   PUTGD_TRY_COMPARE(paddle.requests,1);
   PUTGD_TRY_VERIFY(paddle.download()["running"].toBool());
   PUTGD_TRY_VERIFY(progress->isVisible()&&action->text()==QString("Cancel")&&action->isEnabled());
   PUTGD_TRY_COMPARE(paddle.service.document()["preferences"].toObject()["textRecognitionEngine"].toString(),QString("paddle"));
   // Cancel ends it; refreshes and switching away and back leave it ended, with Download model there.
   action->click();
   PUTGD_TRY_COMPARE(paddle.download()["state"].toString(),QString("cancelled"));
   PUTGD_TRY_VERIFY(action->text()==QString("Download model")&&action->isEnabled()&&!progress->isVisible());
   QVERIFY(!warning->isVisible());
   for(int i=0;i<3;++i)QVERIFY(paddle.refreshed());
   engine->setCurrentIndex(engine->findData("tesseract"));engine->setCurrentIndex(engine->findData("paddle"));
   QVERIFY(paddle.refreshed());
   PUTGD_COMPARE_STEADY(paddle.requests,1,500);
   QCOMPARE(action->text(),QString("Download model"));QVERIFY(action->isEnabled());
   // The button still downloads after a cancel.
   action->click();PUTGD_TRY_COMPARE(paddle.requests,2);PUTGD_TRY_VERIFY(paddle.download()["running"].toBool());
   PUTGD_TRY_VERIFY(action->text()==QString("Cancel")&&action->isEnabled());
   action->click();PUTGD_TRY_COMPARE(paddle.download()["state"].toString(),QString("cancelled"));
  }
  {
   // A download that fails says so once; nothing tries again on its own.
   PaddleSwitch paddle("",true,fails);QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");auto* action=window->findChild<QPushButton*>("paddleModelAction");auto* warning=window->findChild<QLabel*>("paddleModelWarning");
   QVERIFY(engine&&action&&warning);
   engine->setCurrentIndex(engine->findData("paddle"));
   PUTGD_TRY_COMPARE(paddle.download()["state"].toString(),QString("failed"));
   QVERIFY(paddle.refreshed());
   PUTGD_TRY_VERIFY(warning->isVisible()&&warning->text().contains("Download failed"));
   engine->setCurrentIndex(engine->findData("tesseract"));engine->setCurrentIndex(engine->findData("paddle"));
   for(int i=0;i<3;++i)QVERIFY(paddle.refreshed());
   PUTGD_COMPARE_STEADY(paddle.requests,1,500);
   QCOMPARE(action->text(),QString("Download model"));QVERIFY(action->isEnabled());
  }
  {
   // Switching away and back while the status after the request is still on its way asks only once, even when
   // that download has already failed.
   PaddleSwitch paddle("",true,fails);QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");QVERIFY(engine);
   // A status read before the request is still on its way when the request is answered: it doesn't count.
   paddle.fixture.client.replyDelayMs["ui.snapshot"]=1500;paddle.fixture.session.refreshSnapshot();
   engine->setCurrentIndex(engine->findData("paddle"));
   PUTGD_TRY_COMPARE(paddle.requests,1);
   PUTGD_TRY_COMPARE(paddle.download()["state"].toString(),QString("failed"));
   PUTGD_COMPARE_STEADY(paddle.requests,1,1800);
   engine->setCurrentIndex(engine->findData("tesseract"));engine->setCurrentIndex(engine->findData("paddle"));
   paddle.fixture.client.replyDelayMs.clear();QVERIFY(paddle.refreshed());
   PUTGD_COMPARE_STEADY(paddle.requests,1,500);
  }
  {
   // The status after the request can't be read: switching stops downloading in this window, Download model still works.
   PaddleSwitch paddle("",true,fails);QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");auto* action=window->findChild<QPushButton*>("paddleModelAction");QVERIFY(engine&&action);
   paddle.fixture.client.beforeDispatch=[&paddle](const QString& method,const QJsonObject&){
    if(method=="text.downloadModel"){++paddle.requests;paddle.fixture.client.failOnce["ui.snapshot"]=Error{"ui_unavailable","synthetic snapshot failure",{}};}
   };
   engine->setCurrentIndex(engine->findData("paddle"));
   PUTGD_TRY_COMPARE(paddle.requests,1);
   PUTGD_TRY_VERIFY(!paddle.fixture.client.failOnce.contains("ui.snapshot"));
   PUTGD_TRY_COMPARE(paddle.download()["state"].toString(),QString("failed"));
   PUTGD_TRY_VERIFY(action->text()==QString("Download model")&&action->isEnabled());
   engine->setCurrentIndex(engine->findData("tesseract"));engine->setCurrentIndex(engine->findData("paddle"));
   PUTGD_COMPARE_STEADY(paddle.requests,1,500);
   action->click();PUTGD_TRY_COMPARE(paddle.requests,2);
  }
  {
   // PaddleOCR saved from outside Settings (an agent, putgd-cli or another window) is not a choice made here.
   PaddleSwitch paddle("",true,waits);QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");QVERIFY(engine);
   auto doc=paddle.service.document();auto prefs=doc["preferences"].toObject();prefs["textRecognitionEngine"]="paddle";doc["preferences"]=prefs;
   QVERIFY(paddle.service.save(doc,paddle.service.revision()));QVERIFY(paddle.refreshed());
   PUTGD_TRY_COMPARE(engine->currentData().toString(),QString("paddle"));
   PUTGD_COMPARE_STEADY(paddle.requests,0,500);
  }
  {
   // PaddleOCR already chosen: opening Settings and refreshing start nothing.
   PaddleSwitch paddle("paddle",true,waits);QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");auto* action=window->findChild<QPushButton*>("paddleModelAction");QVERIFY(engine&&action);
   PUTGD_TRY_COMPARE(engine->currentData().toString(),QString("paddle"));
   for(int i=0;i<3;++i)QVERIFY(paddle.refreshed());
   PUTGD_COMPARE_STEADY(paddle.requests,0,500);
   PUTGD_TRY_VERIFY(action->text()==QString("Download model")&&action->isEnabled());
  }
  {
   // No ONNX Runtime: the warning says so and nothing downloads.
   PaddleSwitch paddle("",false,waits);QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");auto* warning=window->findChild<QLabel*>("paddleModelWarning");QVERIFY(engine&&warning);
   engine->setCurrentIndex(engine->findData("paddle"));
   PUTGD_TRY_VERIFY(warning->isVisible()&&warning->text().contains("ONNX Runtime isn't installed"));
   PUTGD_COMPARE_STEADY(paddle.requests,0,500);
  }
  {
   // An unsafe folder (a symbolic link) or damaged files: Download model and the warning stay, nothing starts.
   for(const QString layout:{"unsafe","corrupt"}){
    PaddleSwitch paddle("",true,waits);
    if(layout=="unsafe"){QVERIFY(QDir().mkpath(paddle.dir.filePath("elsewhere")));QVERIFY(QDir().mkpath(paddle.dir.filePath("models")));QVERIFY(QFile::link(paddle.dir.filePath("elsewhere"),paddle.modelDir()));}
    else{QVERIFY(QDir().mkpath(paddle.modelDir()));QFile f(QDir(paddle.modelDir()).filePath("det.onnx"));QVERIFY(f.open(QIODevice::WriteOnly));f.write("truncated");}
    QCOMPARE(paddle.models.status(false)["model"].toObject()["state"].toString(),layout);
    QVERIFY(paddle.refreshed());
    auto window=open(paddle);QVERIFY(window);
    auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");auto* status=window->findChild<QLabel*>("paddleModelStatus");QVERIFY(engine&&status);
    engine->setCurrentIndex(engine->findData("paddle"));
    PUTGD_TRY_VERIFY(status->isVisible());
    PUTGD_COMPARE_STEADY(paddle.requests,0,500);
    QVERIFY2(status->text().contains(layout=="unsafe"?"safety checks":"incomplete or damaged"),qPrintable(status->text()));
   }
  }
  {
   // An older pack is replaced as a missing one is downloaded.
   PaddleSwitch paddle("",true,waits);QVERIFY(QDir().mkpath(paddle.modelDir()));
   for(const auto& [name,body]:QList<QPair<QString,QByteArray>>{{"det.onnx","old-v5-det"},{"rec.onnx","old-v5-rec"},{"ppocrv5_en_dict.txt","a\nb\n"},{"LICENSE","Apache-2.0\n"},{QString::fromLatin1(paddleModel::ownerSentinel),"ppocrv5-mobile-en\n"}}){
    QFile f(QDir(paddle.modelDir()).filePath(name));QVERIFY(f.open(QIODevice::WriteOnly));QCOMPARE(f.write(body),body.size());
   }
   QCOMPARE(paddle.models.status(false)["model"].toObject()["error"].toString(),QString("outdated_pack"));
   QVERIFY(paddle.refreshed());
   auto window=open(paddle);QVERIFY(window);
   auto* engine=window->findChild<QComboBox*>("textRecognitionEngine");QVERIFY(engine);
   engine->setCurrentIndex(engine->findData("paddle"));
   PUTGD_TRY_COMPARE(paddle.requests,1);PUTGD_TRY_VERIFY(paddle.download()["running"].toBool());
  }
 }
 // #2364: Recognition engine selection under Text & redaction keeps Tesseract as the
 // untouched default, progressively discloses the PaddleOCR Model row (missing,
 // ORT unavailable, downloading, ready), saves cleanly and warns on non-English languages.
 void textRecognitionEngineToggleShowsModelRowAndLanguageNote(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* settings=window.settings();QVERIFY(settings->showPage("Text"));
  auto* engine=window.findChild<QComboBox*>("textRecognitionEngine");
  auto* modelRow=window.findChild<QWidget*>("paddleModelRow");
  auto* status=window.findChild<QLabel*>("paddleModelStatus");
  auto* action=window.findChild<QPushButton*>("paddleModelAction");
  auto* progress=window.findChild<QProgressBar*>("paddleModelProgress");
  auto* warning=window.findChild<QLabel*>("paddleModelWarning");
  auto* langNote=window.findChild<QLabel*>("paddleLanguageNote");
  QVERIFY(engine&&modelRow&&status&&action&&progress&&warning&&langNote);

  // Untouched default: Tesseract selected, Paddle model row hidden, config clean & key omitted.
  QCOMPARE(engine->currentData().toString(),QString("tesseract"));
  PUTGD_TRY_VERIFY(!modelRow->isVisible());
  QJsonObject state;PUTGD_TRY_VERIFY((state=settings->saveViewState(),!state.contains("stateError")));
  QVERIFY(!state["dirty"].toBool());
  QVERIFY(!service.document()["preferences"].toObject().contains("textRecognitionEngine"));

  // The download a switch starts has its own test: here ONNX Runtime reads as missing, whatever this machine has.
  fixture.server.setUiDiagnostics([&]{
   auto diag=fixture.operations().diagnostics();auto caps=diag["capabilities"].toObject();auto text=caps["text"].toObject();auto paddle=text["paddle"].toObject();
   paddle["ort"]=QJsonObject{{"available",false}};text["paddle"]=paddle;caps["text"]=text;diag["capabilities"]=caps;return diag;
  });
  fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY((fixture.session.diagnostics()["capabilities"].toObject()["text"].toObject()["paddle"].toObject()["ort"].toObject()==QJsonObject{{"available",false}}));

  // Switch to PaddleOCR: saves "paddle", reveals Model row, view state remains valid.
  engine->setCurrentIndex(engine->findData("paddle"));
  PUTGD_TRY_COMPARE(service.document()["preferences"].toObject()["textRecognitionEngine"].toString(),QString("paddle"));
  PUTGD_TRY_VERIFY(modelRow->isVisible());
  PUTGD_TRY_VERIFY((state=settings->saveViewState(),!state.contains("stateError")));

  // Helper to push a diagnostics.capabilities.text.paddle snapshot through UiSession.
  const auto pushPaddle=[&](const QJsonObject& paddle){
   auto diag=fixture.session.diagnostics();
   auto caps=diag["capabilities"].toObject();
   auto text=caps["text"].toObject();
   text["engine"]="paddle";
   text["paddle"]=paddle;
   caps["text"]=text;
   diag["capabilities"]=caps;
   fixture.session.applySnapshot(QJsonObject{
    {"settings",QJsonObject{{"document",service.document()},{"metadata",service.metadata()}}},
    {"diagnostics",diag},
   });
  };

  const QJsonObject v6Pack{
   {"id","ppocrv6-tiny"},
   {"name","PP-OCRv6 Tiny"},
   {"totalBytes",6310176},
   {"languages",QJsonArray{"chi_sim","deu","eng","fra"}},
  };

  // State 1: ORT runtime missing -> warning visible, Download button disabled.
  pushPaddle({
   {"available",false},
   {"ort",QJsonObject{{"available",false},{"error","ONNX Runtime not found"},{"hint","Install libonnxruntime"}}},
   {"model",QJsonObject{{"state","missing"},{"installed",false},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",false},{"state","idle"}}},
   {"pack",v6Pack},
  });
  PUTGD_TRY_VERIFY(warning->isVisible());
  QVERIFY(warning->text().contains("Install libonnxruntime"));
  QVERIFY(!action->isEnabled());

  // State 2: ORT available, model missing -> warning hidden, Download model enabled.
  pushPaddle({
   {"available",false},
   {"ort",QJsonObject{{"available",true},{"version","1.21.0"}}},
   {"model",QJsonObject{{"state","missing"},{"installed",false},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",false},{"state","idle"}}},
   {"pack",v6Pack},
  });
  PUTGD_TRY_VERIFY(!warning->isVisible());
  QVERIFY(action->isEnabled());
  QCOMPARE(action->text(),QString("Download model"));
  QVERIFY(status->text().contains("PP-OCRv6 Tiny"));
  QVERIFY(!progress->isVisible());

  // State 3: Downloading -> progress bar visible, button offers Cancel.
  pushPaddle({
   {"available",false},
   {"ort",QJsonObject{{"available",true},{"version","1.21.0"}}},
   {"model",QJsonObject{{"state","missing"},{"installed",false},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",true},{"state","running"},{"phase","downloading"},{"bytes",3000000},{"total",6310176},{"file","rec.onnx"}}},
   {"pack",v6Pack},
  });
  PUTGD_TRY_VERIFY(progress->isVisible());
  QCOMPARE(action->text(),QString("Cancel"));

  // State 4: Ready -> progress bar hidden, Ready status + Delete model button.
  pushPaddle({
   {"available",true},
   {"ort",QJsonObject{{"available",true},{"version","1.21.0"}}},
   {"model",QJsonObject{{"state","installed"},{"installed",true},{"verified",true},{"bytes",6310176},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",false},{"state","idle"}}},
   {"pack",v6Pack},
  });
  PUTGD_TRY_VERIFY(!progress->isVisible());
  QVERIFY(status->text().contains("Ready"));
  QVERIFY(status->text().contains("PP-OCRv6 Tiny"));
  QCOMPARE(action->text(),QString("Delete model"));

  // Uncovered script configured (Russian) -> PaddleOCR language note appears.
  auto doc=service.document();auto prefs=doc["preferences"].toObject();
  prefs["textRecognitionLanguages"]=QJsonArray{"rus"};doc["preferences"]=prefs;
  QVERIFY(service.save(doc,service.revision()));
  fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY(langNote->isVisible());
  QVERIFY(langNote->text().contains("PP-OCRv6 Tiny"));

  // Covered Latin language configured (German) -> no language warning.
  prefs["textRecognitionLanguages"]=QJsonArray{"deu"};doc["preferences"]=prefs;
  QVERIFY(service.save(doc,service.revision()));
  fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY(!langNote->isVisible());

  // Sol S5: Automatic mode on covered locales (de_DE) shows German + English with
  // no warning; uncovered scripts (ru_RU, zu_ZA) keep Automatic at English and warn.
  prefs.remove("textRecognitionLanguages");doc["preferences"]=prefs;
  QVERIFY(service.save(doc,service.revision()));
  {
   auto diag=fixture.session.diagnostics();
   auto caps=diag["capabilities"].toObject();
   auto text=caps["text"].toObject();
   text["languages"]=QJsonArray{
    QJsonObject{{"id","deu"},{"kind","system"},{"bytes",1000}},
    QJsonObject{{"id","eng"},{"kind","system"},{"bytes",1000}},
    QJsonObject{{"id","rus"},{"kind","system"},{"bytes",1000}},
   };
   caps["text"]=text;
   diag["capabilities"]=caps;
   fixture.session.applySnapshot(QJsonObject{
    {"settings",QJsonObject{{"document",service.document()},{"metadata",service.metadata()}}},
    {"diagnostics",diag},
   });
  }
  settings->setLocaleForTesting(QStringLiteral("de_DE"));
  auto* firstLang=window.findChild<QComboBox*>("textRecognitionLanguage1");QVERIFY(firstLang);
  // PaddleOCR active on de_DE (covered) -> Automatic includes German and hides warning.
  QCOMPARE(firstLang->itemText(0),QStringLiteral("Automatic: German (deu), then English (eng)"));
  PUTGD_TRY_VERIFY(!langNote->isVisible());
  // PaddleOCR active on ru_RU (uncovered Cyrillic) -> Automatic says English only and warns.
  settings->setLocaleForTesting(QStringLiteral("ru_RU.UTF-8"));
  QCOMPARE(firstLang->itemText(0),QStringLiteral("Automatic: English (eng)"));
  PUTGD_TRY_VERIFY(langNote->isVisible());
  QVERIFY(langNote->text().contains("Russian"));
  // Unmapped uncovered locale (zu_ZA) must also warn instead of hiding the note.
  settings->setLocaleForTesting(QStringLiteral("zu_ZA.UTF-8"));
  QCOMPARE(firstLang->itemText(0),QStringLiteral("Automatic: English (eng)"));
  PUTGD_TRY_VERIFY(langNote->isVisible());
  QVERIFY(langNote->text().contains("Zulu"));
  // Neutral C locale hides the warning.
  settings->setLocaleForTesting(QStringLiteral("C"));
  PUTGD_TRY_VERIFY(!langNote->isVisible());
  // Switch back to Tesseract on ru_RU -> Automatic includes Russian and Paddle note hides.
  settings->setLocaleForTesting(QStringLiteral("ru_RU"));
  engine->setCurrentIndex(engine->findData("tesseract"));
  PUTGD_TRY_COMPARE(firstLang->itemText(0),QStringLiteral("Automatic: Russian (rus), then English (eng)"));
  PUTGD_TRY_VERIFY(!langNote->isVisible());

  // Sol S8: Navigating to Text & redaction through the visible Settings sidebar
  // (QListWidget) triggers the bounded ORT recheck when ORT was previously missing.
  auto* rail=window.findChild<QListWidget*>("settingsNavigation");QVERIFY(rail);
  int generalRow=-1,textRow=-1;
  for(int row=0;row<rail->count();++row){
   const auto key=rail->item(row)->data(Qt::UserRole).toString();
   if(key=="General")generalRow=row;
   if(key=="Text")textRow=row;
  }
  QVERIFY(generalRow>=0&&textRow>=0);
  rail->setCurrentRow(generalRow);
  engine->setCurrentIndex(engine->findData("paddle"));
  pushPaddle({
   {"available",false},
   {"ort",QJsonObject{{"available",false},{"error","ONNX Runtime not found"},{"hint","Install libonnxruntime"}}},
   {"model",QJsonObject{{"state","missing"},{"installed",false},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",false},{"state","idle"}}},
   {"pack",v6Pack},
  });
  QVERIFY(!action->isEnabled());
  // Now make the resident report ORT available on snapshot refresh after text.status.
  fixture.server.setUiDiagnostics([&]{
   auto diag=fixture.session.diagnostics();
   auto caps=diag["capabilities"].toObject();
   auto text=caps["text"].toObject();
   text["engine"]="paddle";
   text["paddle"]=QJsonObject{
    {"available",false},
    {"ort",QJsonObject{{"available",true},{"version","1.26.0"}}},
    {"model",QJsonObject{{"state","missing"},{"installed",false},{"totalBytes",6310176}}},
    {"download",QJsonObject{{"running",false},{"state","idle"}}},
    {"pack",v6Pack},
   };
   caps["text"]=text;
   diag["capabilities"]=caps;
   return diag;
  });
  // Select Text via the visible sidebar (not showPage) -> triggers text.status + refresh.
  rail->setCurrentRow(textRow);
  PUTGD_TRY_VERIFY(action->isEnabled());
  QVERIFY(!warning->isVisible());

  // Outdated prior v5 pack shows a clean Update available status with both Download and Delete.
  auto* delCorrupt=window.findChild<QPushButton*>("paddleModelDelete");QVERIFY(delCorrupt);
  QVERIFY(!delCorrupt->isVisible()); // hidden when model is missing
  pushPaddle({
   {"available",false},
   {"ort",QJsonObject{{"available",true},{"version","1.26.0"}}},
   {"model",QJsonObject{{"state","corrupt"},{"error","outdated_pack"},{"installed",false},{"directoryExists",true},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",false},{"state","idle"}}},
   {"pack",v6Pack},
  });
  PUTGD_TRY_VERIFY(delCorrupt->isVisible()&&delCorrupt->isEnabled());
  QVERIFY(status->text().contains("Update available"));
  QVERIFY(status->text().contains("PP-OCRv6 Tiny"));
  QVERIFY(action->isEnabled());
  QCOMPARE(action->text(),QString("Download model"));

  // Corrupt pack recovery (Sol Round 3 #5): when model state is "corrupt" (e.g. after
  // atomic_exchange_unsupported instructs the user to delete before re-downloading),
  // Settings offers BOTH Download model AND Delete model, and clicking Delete clears it.
  pushPaddle({
   {"available",false},
   {"ort",QJsonObject{{"available",true},{"version","1.26.0"}}},
   {"model",QJsonObject{{"state","corrupt"},{"installed",false},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",false},{"state","failed"},{"error",QJsonObject{{"code","ocr_model_io"},{"message","Atomic pack replacement isn't supported on this filesystem; delete the existing model before re-downloading."}}}}},
   {"pack",v6Pack},
  });
  PUTGD_TRY_VERIFY(delCorrupt->isVisible());
  QVERIFY(delCorrupt->isEnabled());
  QCOMPARE(action->text(),QString("Download model"));
  QVERIFY(action->isEnabled());
  QVERIFY(warning->isVisible());
  QVERIFY(warning->text().contains("delete the existing model"));
  // Unsafe state hides Delete model (never encourages deleting an unsafe folder).
  pushPaddle({
   {"available",false},
   {"ort",QJsonObject{{"available",true},{"version","1.26.0"}}},
   {"model",QJsonObject{{"state","unsafe"},{"installed",false},{"totalBytes",6310176}}},
   {"download",QJsonObject{{"running",false},{"state","idle"}}},
   {"pack",v6Pack},
  });
  PUTGD_TRY_VERIFY(!delCorrupt->isVisible());
  // Back to corrupt with a real damaged pack on disk: clicking Delete model invokes
  // text.deleteModel, removes the damaged directory on disk, and restores Download model.
  const auto corruptDir=dir.filePath("models/paddleocr");
  QVERIFY(QDir().mkpath(corruptDir));
  {QFile f(QDir(corruptDir).filePath("det.onnx"));QVERIFY(f.open(QIODevice::WriteOnly));f.write("truncated");}
  OcrModelService models(service,QStringLiteral("/bin/false"),{},corruptDir);
  models.setOrtStatusForTesting(true,QStringLiteral("1.26.0"));
  fixture.server.setOcrModelService(&models);
  fixture.server.setUiDiagnostics([&]{
   auto diag=fixture.session.diagnostics();
   auto caps=diag["capabilities"].toObject();
   auto text=caps["text"].toObject();
   text["engine"]="paddle";
   text["paddle"]=models.status(false);
   caps["text"]=text;
   diag["capabilities"]=caps;
   return diag;
  });
  pushPaddle(models.status(false));
  PUTGD_TRY_VERIFY(delCorrupt->isVisible()&&delCorrupt->isEnabled());
  delCorrupt->click();
  PUTGD_TRY_VERIFY(!QFileInfo::exists(corruptDir));
  PUTGD_TRY_VERIFY(!delCorrupt->isVisible());
  QVERIFY(action->isEnabled());
  QCOMPARE(action->text(),QString("Download model"));

  // Sol R4 #3: Empty existing model directory (state=="missing" with directoryExists==true)
  // also exposes Delete model recovery so users on filesystems without atomic exchange
  // can clear the empty folder before re-downloading.
  QVERIFY(QDir().mkpath(corruptDir));
  pushPaddle(models.status(false));
  QCOMPARE(models.status(false)["model"].toObject()["state"].toString(),QStringLiteral("missing"));
  QVERIFY(models.status(false)["model"].toObject()["directoryExists"].toBool());
  PUTGD_TRY_VERIFY(delCorrupt->isVisible()&&delCorrupt->isEnabled());
  delCorrupt->click();
  PUTGD_TRY_VERIFY(!QFileInfo::exists(corruptDir));
  PUTGD_TRY_VERIFY(!delCorrupt->isVisible());
  QVERIFY(action->isEnabled());
  fixture.server.setOcrModelService(nullptr);

  // Sol Round 1 #4: When PaddleOCR is selected on a system where Tesseract ONLY
  // has English installed, Paddle-covered languages (deu, chi_sim, fra) MUST be
  // selectable in the language dropdown and NOT flagged as "(not installed)",
  // while an uncovered saved language (rus) is flagged "(not covered)" with the
  // Paddle language note.
  auto* paddleLang1=window.findChild<QComboBox*>("textRecognitionLanguage1");QVERIFY(paddleLang1);
  fixture.server.setUiDiagnostics([&]{
   auto diag=fixture.session.diagnostics();
   auto caps=diag["capabilities"].toObject();
   auto text=caps["text"].toObject();
   text["engine"]="paddle";
   text["languages"]=QJsonArray{QJsonObject{{"id","eng"},{"kind","system"},{"bytes",4113088}}};
   text["paddle"]=QJsonObject{
    {"available",true},
    {"ort",QJsonObject{{"available",true},{"version","1.26.0"}}},
    {"model",QJsonObject{{"state","installed"},{"installed",true},{"verified",true},{"totalBytes",6310176}}},
    {"download",QJsonObject{{"running",false},{"state","installed"}}},
    {"pack",v6Pack},
   };
   caps["text"]=text;
   diag["capabilities"]=caps;
   return diag;
  });
  fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY(paddleLang1->findData(QStringLiteral("chi_sim"))>=0&&paddleLang1->findData(QStringLiteral("deu"))>=0);
  QVERIFY(!paddleLang1->itemText(paddleLang1->findData(QStringLiteral("deu"))).contains("not installed"));
  QVERIFY(!paddleLang1->itemText(paddleLang1->findData(QStringLiteral("chi_sim"))).contains("not installed"));
  // Selecting German (deu) works cleanly, saves automatically, and shows no uncovered-language warning.
  paddleLang1->setCurrentIndex(paddleLang1->findData(QStringLiteral("deu")));
  PUTGD_TRY_VERIFY(Settings::fromValidated(service.document()).textRecognitionLanguages==QStringList{QStringLiteral("deu")});
  QVERIFY(!langNote->isVisible());
  // Saving an uncovered language (rus) keeps it chosen as "(not covered)" and shows the note.
  {
   auto doc=service.document();
   auto prefs=doc["preferences"].toObject();
   prefs["textRecognitionEngine"]="paddle";
   prefs["textRecognitionLanguages"]=QJsonArray{"rus","eng"};
   doc["preferences"]=prefs;
   QVERIFY(service.save(doc,service.revision()));
  }
  fixture.session.refreshSnapshot();
  PUTGD_TRY_VERIFY(paddleLang1->currentData()==QStringLiteral("rus")&&langNote->isVisible());
  QVERIFY(paddleLang1->currentText().contains("not covered"));
  QVERIFY(!paddleLang1->currentText().contains("not installed"));
  QVERIFY(langNote->text().contains("Russian (rus)"));
 }
};
QTEST_MAIN(SettingsGui)
#include "test_settings_capture.moc"
