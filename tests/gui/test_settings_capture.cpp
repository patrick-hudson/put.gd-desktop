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
 // #1729: the random-name rows show only for Random names, length and characters only for
 // Random characters, and each choice saves to naming.random*.
 // #1804: turning the sensitive text check on saves it, and the kept view state still accepts the draft.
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
 // #2151: the kinds hide while the check is off and come back with their saved choices; Custom
 // file-name pattern hides under Random names and keeps its open state; the no-output warning and
 // its two buttons are one block; the status band drops its output pill on Save & share only.
 // #2151: on Save & share the band's output warning hides only when the page states every reason inline.
 // No default output (stated under Destination) plus an action whose own output can't upload privately
 // (not stated there) keeps the warning.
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
 // A row too narrow for its caption beside its key stacks them, and goes back side by side once wide again.
 // Redesigned Hotkeys: 150 ms prepare flash guard, §6 command-readiness hidden on idle Not set rows,
 // and ui.hotkeys inspect/set/clear/check/restore agent path.
 // Choosing PaddleOCR starts its model download at once, with the progress and Cancel the button gives. It starts
 // only on that switch: never on opening Settings with PaddleOCR saved, nor on a refresh, nor again after a cancel or
 // a failure; never for a damaged or unsafe folder or without ONNX Runtime, where Download model and the warning stay.
 // #2364: Recognition engine selection under Text & redaction keeps Tesseract as the
 // untouched default, progressively discloses the PaddleOCR Model row (missing,
 // ORT unavailable, downloading, ready), saves cleanly and warns on non-English languages.
};
QTEST_MAIN(SettingsGui)
#include "test_settings_capture.moc"
