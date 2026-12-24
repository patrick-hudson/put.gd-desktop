// The editor window never uploads without an explicit action, and uploads what the user cropped to.
#include "Announcements.h"
#include "ui/EditorWindow.h"
#include "ui/SensitivePrompt.h"
#include "ui/TooLargePrompt.h"
#include "core/PaddleModel.h"
#include "ui/FileDialog.h"
#include "ui/ScreenFit.h"
#include "ui/Theme.h"
#include "ui/BlurRadius.h"
#include "editor/EditorCommands.h"
#include "platform/HostOpen.h"
#include <QApplication>
#include <QPainter>
#include <QAccessible>
#ifdef Q_OS_LINUX
#include <QDBusConnection>
#include <QDBusMessage>
#endif
#include <algorithm>
#include <QClipboard>
#include <QColorDialog>
#include <QComboBox>
#include <QFileDialog>
#include <QImageReader>
#include <QDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QLabel>
#include <QMenu>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QRegularExpression>
#include <tuple>
#include <QScopeGuard>
#include <QScrollArea>
#include <QTemporaryDir>
#include <QLineEdit>
#include <QPushButton>
#include <QShortcut>
#include <QToolButton>
#include <QSpinBox>
#include <QSplitter>
#include <QSlider>
#include <QProgressBar>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStyleOptionSlider>
#include <QStyleOptionComboBox>
#include <QStyleOptionFrame>
#include <QTimer>
#include <QFontComboBox>
#include <QSignalSpy>
#include <cstdlib>
#include <QTest>
#include "fixtures/Waits.h"
#include "fixtures/WheelProbe.h"
using namespace putgd;using namespace putgd::editor;

static QByteArray writeCopy(EditorWindow& window,const QString& path,QString& reason){
 QByteArray png;bool finished=false;
 if(!window.writeCopy(path,[&](const QByteArray& bytes,const QString& error){png=bytes;reason=error;finished=true;})){reason="save not started";return {};}
 if(!putgd::test::waitFor([&]{return finished;},10000))reason="save timed out";
 return png;
}

class EditorWindowTest:public QObject {
 Q_OBJECT
 static QImage canvasImage(){QImage image(400,260,QImage::Format_RGB32);image.fill(QColor("#20242c"));return image;}
private slots:
 void photoStylesOnlyAffectNewMarks(){
  EditDocument doc(canvasImage());EditorWindow window(doc);
  window.setAnnotationDefaults({{"step",QJsonObject{{"color","#228844"},{"size",52}}},
                                {"arrow",QJsonObject{{"color","#0066cc"},{"size",7}}},
                                {"blur",QJsonObject{{"size",24},{"pixelate",true}}}});
  window.selectTool(Tool::Step);
  QVERIFY(window.canvas().placeMark());
  QCOMPARE(doc.shapes().last().number,1);
  QCOMPARE(doc.shapes().last().rect.width(),52);
  QCOMPARE(doc.shapes().last().color,QColor("#228844"));
  const auto first=doc.render();
  window.selectTool(Tool::Arrow);
  QCOMPARE(doc.render(),first);
  window.canvas().select(doc.shapes().first().id);
  window.findChild<QToolButton*>("colorSwatchBlue")->click();
  window.canvas().select(0);
  QCOMPARE(window.canvas().style().color,QColor("#0066cc"));
  QCOMPARE(window.canvas().style().width,7);
  QVERIFY(doc.undo());
  window.canvas().select(doc.shapes().first().id);
  QVERIFY(window.canvas().placeMark());
  QCOMPARE(doc.shapes().last().width,7);
  QCOMPARE(doc.shapes().last().color,QColor("#0066cc"));
  const auto both=doc.render();
  QVERIFY(doc.undo());QCOMPARE(doc.render(),first);
  QVERIFY(doc.redo());QCOMPARE(doc.render(),both);
  window.selectTool(Tool::Step);
  QVERIFY(window.canvas().placeMark());
  QCOMPARE(doc.shapes().last().number,2);
  window.selectTool(Tool::Blur);
  QVERIFY(window.canvas().placeMark());
  QVERIFY(doc.shapes().last().pixelate);
  QCOMPARE(doc.shapes().last().strength,24);
  QString code,message;
  const QJsonObject arrow{{"kind","arrow"},{"from",QJsonArray{20,30}},{"to",QJsonArray{90,60}},{"color","#ffffff"}};
  window.applyCommands({QJsonObject{{"op","add"},{"shape",arrow}}},code,message);
  QVERIFY2(code.isEmpty(),qPrintable(message));
  QCOMPARE(doc.shapes().last().color,QColor(Qt::white));
  QCOMPARE(doc.shapes().last().width,7);
 }
 // #3042: sized on a large screen and shown on a 1366x768 one at 125%, the editor and its Upload button stay on it.
 void fitsTheScreenItOpensOn(){
  Ui::setScreenRoomOverride({1069,566});const auto anyScreen=qScopeGuard([]{Ui::setScreenRoomOverride({});});
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1180,820);window.show();QCOMPARE(window.size(),QSize(1069,566));
  auto* upload=window.findChild<QPushButton*>("editorUpload");QVERIFY(upload);PUTGD_TRY_VERIFY(window.rect().contains(QRect(upload->mapTo(&window,QPoint()),upload->size())));
 }
 // #3044: on a 1280x720 screen at 150% the bottom row keeps its height, and the text beside the buttons its own place.
 void bottomRowKeepsItsHeightOnASmallScreen(){
  Ui::setScreenRoomOverride({767,444});const auto anyScreen=qScopeGuard([]{Ui::setScreenRoomOverride({});});
  EditDocument doc(canvasImage());EditorWindow window(doc);window.setDestination("Project archive","Project archive","private",false);window.resize(1180,820);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));QCOMPARE(window.size(),QSize(767,444));
  const auto place=[&](const char* name){auto* widget=window.findChild<QWidget*>(name);return QRect(widget->mapTo(&window,QPoint()),widget->size());};
  const auto text=place("editorDocument");
  for(const auto* name:{"editorCopyImage","editorSaveCopy","editorCancel","editorUpload"}){
   auto* button=window.findChild<QPushButton*>(name);QVERIFY2(button&&button->isVisible(),name);
   QVERIFY2(button->height()>=button->sizeHint().height(),name);QVERIFY2(window.rect().contains(place(name)),name);QVERIFY2(!place(name).intersects(text),name);
  }
  QVERIFY(!place("editorFooter").intersects(QRect(window.canvas().mapTo(&window,QPoint()),window.canvas().size())));
 }
 // #2117: the wheel over a toolbar control changes nothing: not its value, and not the canvas
 // beside it, which pans and zooms only under the pointer.
 void toolbarControlsIgnoreTheWheel(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QSignalSpy view(&window.canvas(),&EditorCanvas::viewChanged);
  const auto sweep=putgd::test::sweepClosedControls(&window);
  QVERIFY2(sweep.changed.isEmpty(),qPrintable(sweep.changed.join(", ")));
  for(const auto* name:{"stepNumber","textFont","textSize","geometryWidth","blurStrength","blurStrengthValue"})QVERIFY2(sweep.checked.contains(name),name);
  QCOMPARE(view.size(),0);
 }
 void keyboardContractNeverUploadsOnPlainEnter(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QSignalSpy uploads(&window,&EditorWindow::uploadRequested);
  // Plain Enter is never an upload shortcut.
  for(auto* shortcut:window.findChildren<QShortcut*>())QVERIFY(shortcut->key()!=QKeySequence(Qt::Key_Return));
  window.activateWindow();window.canvas().setFocus();
  QTest::keyClick(&window.canvas(),Qt::Key_C);QCOMPARE(window.canvas().tool(),Tool::Crop);
  QTest::keyClick(&window.canvas(),Qt::Key_Return);QCOMPARE(uploads.size(),0);QCOMPARE(window.canvas().tool(),Tool::Select);
  QTest::keyClick(&window.canvas(),Qt::Key_T);QCOMPARE(window.canvas().tool(),Tool::Text);
  QTest::mouseClick(&window.canvas(),Qt::LeftButton,{},window.canvas().rect().center());
  auto* text=window.canvas().findChild<QLineEdit*>("annotationText");QVERIFY(text);QVERIFY(text->isVisible());
  QTest::keyClicks(text,"Ready");
  QTest::keyClick(text,Qt::Key_Return);QCOMPARE(uploads.size(),0);QCOMPARE(doc.shapes().size(),1);QCOMPARE(doc.shapes().first().text,QString("Ready"));
  QTest::keyClick(&window,Qt::Key_Return,Qt::ControlModifier);QCOMPARE(uploads.size(),1);
 }
 // #2857: the crop fields follow a crop drawn, moved or resized with the mouse. Stale, they put the old area
 // back over the drag as soon as one of them was changed.
 void cropFieldsFollowTheMouseAndKeepTheDrag(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QString code,message;window.viewCommand({{"action","tool"},{"tool","crop"}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  auto& canvas=window.canvas();QList<QSpinBox*> fields;for(const auto* name:{"geometryX","geometryY","geometryWidth","geometryHeight"})fields<<window.findChild<QSpinBox*>(name);
  const auto shown=[&]{return QRect(fields[0]->value(),fields[1]->value(),fields[2]->value(),fields[3]->value());};
  const auto drag=[&](QPoint from,QPoint to){QTest::mousePress(&canvas,Qt::LeftButton,{},from);QTest::mouseMove(&canvas,to);QTest::mouseRelease(&canvas,Qt::LeftButton,{},to);};
  const auto center=canvas.rect().center();QCOMPARE(shown(),doc.imageRect());
  drag(center-QPoint(60,40),center+QPoint(60,40));const auto drawn=*canvas.selectionGeometry();QVERIFY(drawn!=doc.imageRect());QCOMPARE(shown(),drawn);
  drag(center,center+QPoint(20,10));const auto moved=*canvas.selectionGeometry();QVERIFY(moved!=drawn);QCOMPARE(shown(),moved);
  drag(center+QPoint(80,50),center+QPoint(50,30));const auto resized=*canvas.selectionGeometry();QVERIFY(resized.size()!=moved.size());QCOMPARE(shown(),resized);
  fields[0]->setValue(resized.x()+1);QCOMPARE(*canvas.selectionGeometry(),resized.translated(1,0));
 }
 // Round 2 (U1): switching tools while a mark is being drawn abandons the drag, and its document gesture with it.
 // Left open, the gesture would hold every later edit (Quick redact's marks among them) out of the undo history.
 void switchingToolsDuringADragEndsTheDocumentGesture(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QString code,message;window.viewCommand({{"action","tool"},{"tool","redact"}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  const auto center=window.canvas().rect().center();
  QTest::mousePress(&window.canvas(),Qt::LeftButton,{},center);QTest::mouseMove(&window.canvas(),center+QPoint(60,30));
  QVERIFY(doc.inGesture()); // the half-drawn mark is a gesture of the document
  window.viewCommand({{"action","tool"},{"tool","select"}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  QVERIFY(!doc.inGesture());QVERIFY(doc.shapes().isEmpty()); // abandoned, not kept
  QTest::mouseRelease(&window.canvas(),Qt::LeftButton,{},center+QPoint(60,30));
  QVERIFY(!doc.inGesture());QVERIFY(doc.shapes().isEmpty());
 }
 // Round 3 (U1): a middle-button press during a left-button drag turns it into a pan; the document gesture ends with the drag.
 void middleButtonPanDuringADragEndsTheDocumentGesture(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QString code,message;window.viewCommand({{"action","tool"},{"tool","redact"}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  const auto center=window.canvas().rect().center();
  QTest::mousePress(&window.canvas(),Qt::LeftButton,{},center);QTest::mouseMove(&window.canvas(),center+QPoint(60,30));
  QVERIFY(doc.inGesture());
  QTest::mousePress(&window.canvas(),Qt::MiddleButton,{},center+QPoint(60,30));
  QVERIFY(!doc.inGesture());QVERIFY(doc.shapes().isEmpty());
  QTest::mouseRelease(&window.canvas(),Qt::MiddleButton,{},center+QPoint(60,30));
  QTest::mouseRelease(&window.canvas(),Qt::LeftButton,{},center+QPoint(60,30));
  QVERIFY(!doc.inGesture());
  // The document edits normally afterwards: one undo step per change.
  QVERIFY(doc.add(Shape{})>0);QVERIFY(doc.undo());
 }
 // Round 3 (U13): while a mark is being dragged, every change an agent asks for answers editor_busy, and the drag
 // still completes normally. Without it, abandoning the drag would roll back an edit the agent was told succeeded.
 void agentChangesDuringADragAnswerBusyAndTheDragCompletes(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QString code,message;window.viewCommand({{"action","tool"},{"tool","redact"}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  const auto center=window.canvas().rect().center();
  QTest::mousePress(&window.canvas(),Qt::LeftButton,{},center);QTest::mouseMove(&window.canvas(),center+QPoint(60,30));
  QVERIFY(doc.inGesture());
  const auto refused=[&](const QJsonObject& command){QString c,m;const auto result=window.applyCommands(QJsonArray{command},c,m);return c==QString("editor_busy")&&result.isEmpty();};
  const QJsonObject rect{{"kind","redact"},{"rect",QJsonArray{5,5,20,20}}};
  QVERIFY(refused({{"op","add"},{"shape",rect}}));
  QVERIFY(refused({{"op","update"},{"shapeId",1},{"shape",QJsonObject{{"rect",QJsonArray{6,6,20,20}}}}}));
  QVERIFY(refused({{"op","remove"},{"shapeId",1}}));
  QVERIFY(refused({{"op","crop"},{"rect",QJsonArray{0,0,100,100}}}));
  QVERIFY(refused({{"op","resetCrop"}}));
  QVERIFY(refused({{"op","undo"}}));
  for(const auto* action:{"removeMark","removeSuggestions","place","geometry","applyCrop","blurStyle","stepNumber"}){
   code.clear();window.viewCommand({{"action",action}},code,message);QCOMPARE(code,QString("editor_busy"));
  }
  Error asked{"pending","",{}};window.quickRedact({"email"},[&](Error e,QJsonObject){asked=e;});QCOMPARE(asked.code,QString("editor_busy"));
  // Views that change nothing still answer.
  code.clear();window.viewCommand({{"action","zoom"},{"percent",150}},code,message);QVERIFY2(code.isEmpty(),qPrintable(code+": "+message));
  // The drag completes as if nothing had been asked: one new mark, and one undo removes it.
  QTest::mouseRelease(&window.canvas(),Qt::LeftButton,{},center+QPoint(60,30));
  QVERIFY(!doc.inGesture());QCOMPARE(doc.shapes().size(),1);
  QString c,m;QVERIFY(!window.applyCommands(QJsonArray{QJsonObject{{"op","add"},{"shape",rect}}},c,m).isEmpty());QCOMPARE(doc.shapes().size(),2);
  QVERIFY(doc.undo());QVERIFY(doc.undo());QVERIFY(doc.shapes().isEmpty());
 }
 // Round 4 (U13): an agent cannot change the selection in the middle of a drag. Selecting another shape while a pen
 // stroke was being drawn made the next pointer move read that shape's (empty) point list.
 void selectionViewsDuringAPenDragAnswerBusyAndTheStrokeCompletes(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  Shape box;box.kind=Shape::Kind::Rectangle;box.rect=QRect(5,5,40,30);const auto boxId=doc.add(box);
  QString code,message;window.viewCommand({{"action","tool"},{"tool","pen"}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  const auto start=window.canvas().rect().center();
  QTest::mousePress(&window.canvas(),Qt::LeftButton,{},start);QTest::mouseMove(&window.canvas(),start+QPoint(20,10));
  QVERIFY(doc.inGesture());
  const auto before=window.canvas().selected();QVERIFY(before!=boxId);
  for(const auto& params:{QJsonObject{{"action","select"},{"shapeId",double(boxId)}},QJsonObject{{"action","select"},{"shapeId",QJsonValue()}},QJsonObject{{"action","selectNext"}},QJsonObject{{"action","selectPrevious"}},QJsonObject{{"action","selectAffectedText"}}}){
   code.clear();window.viewCommand(params,code,message);QCOMPARE(code,QString("editor_busy"));
  }
  QCOMPARE(window.canvas().selected(),before); // nothing changed
  QTest::mouseMove(&window.canvas(),start+QPoint(40,25));QTest::mouseMove(&window.canvas(),start+QPoint(60,20));
  QTest::mouseRelease(&window.canvas(),Qt::LeftButton,{},start+QPoint(60,20));
  QVERIFY(!doc.inGesture());QCOMPARE(doc.shapes().size(),2);
  const auto& pen=doc.shapes().last();QCOMPARE(pen.kind,Shape::Kind::Pen);QVERIFY(pen.points.size()>=3);
  QVERIFY(doc.find(boxId)->points.isEmpty()); // the rectangle was never treated as the stroke
  QVERIFY(doc.undo());QCOMPARE(doc.shapes().size(),1); // one stroke, one undo step
 }
 // CodeRabbit 4613753548: keys that edit or change the selection wait for a pointer drag, so a nudge cannot join the drag's
 // undo step and be rolled back with it when the drag is abandoned.
 void keysDuringAPointerDragWaitForIt(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  Shape box;box.kind=Shape::Kind::Rectangle;box.rect=QRect(5,5,40,30);const auto boxId=doc.add(box);
  QString code,message;window.viewCommand({{"action","tool"},{"tool","arrow"}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  window.canvas().setFocus();
  const auto start=window.canvas().rect().center();
  QTest::mousePress(&window.canvas(),Qt::LeftButton,{},start);QTest::mouseMove(&window.canvas(),start+QPoint(60,30));
  QVERIFY(doc.inGesture());const auto drawing=window.canvas().selected();
  QTest::keyClick(&window.canvas(),Qt::Key_BracketLeft);QTest::keyClick(&window.canvas(),Qt::Key_Right);QTest::keyClick(&window.canvas(),Qt::Key_Delete);
  QCOMPARE(window.canvas().selected(),drawing);QCOMPARE(doc.find(boxId)->rect,QRect(5,5,40,30)); // not selected, not moved, not deleted
  // A middle-button pan then drops only the unfinished arrow.
  QTest::mousePress(&window.canvas(),Qt::MiddleButton,{},start+QPoint(60,30));
  QVERIFY(!doc.inGesture());QCOMPARE(doc.shapes().size(),1);QCOMPARE(doc.shapes().first().id,boxId);QCOMPARE(doc.shapes().first().rect,QRect(5,5,40,30));
  QTest::mouseRelease(&window.canvas(),Qt::MiddleButton,{},start+QPoint(60,30));QTest::mouseRelease(&window.canvas(),Qt::LeftButton,{},start+QPoint(60,30));
  // Keys work again once nothing is being dragged.
  window.canvas().select(boxId);QTest::keyClick(&window.canvas(),Qt::Key_Right);QCOMPARE(doc.find(boxId)->rect,QRect(6,5,40,30));
 }
 // A crop drawn but not yet applied is applied before Upload exports the image.
 void uploadFinishesThePendingCrop(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QString code,message;window.viewCommand({{"action","tool"},{"tool","crop"}},code,message);
  window.viewCommand({{"action","geometry"},{"rect",QJsonArray{25,35,30,20}}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  QVERIFY(window.canvas().cropPending());QCOMPARE(doc.crop(),doc.imageRect());
  QSignalSpy uploads(&window,&EditorWindow::uploadRequested);window.findChild<QPushButton*>("editorUpload")->click();
  QCOMPARE(uploads.size(),1);QCOMPARE(doc.crop(),QRect(25,35,30,20));
 }
 // Save Copy, from the window or an agent, writes the crop that was drawn but not applied.
 void saveCopyFinishesThePendingCropLikeUpload(){
  qputenv("PUTGD_FILE_DIALOG","fallback");auto restore=qScopeGuard([]{qunsetenv("PUTGD_FILE_DIALOG");});
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  QString code,message;window.viewCommand({{"action","tool"},{"tool","crop"}},code,message);
  window.viewCommand({{"action","geometry"},{"rect",QJsonArray{20,30,200,100}}},code,message);QVERIFY2(code.isEmpty(),qPrintable(message));
  QVERIFY(window.canvas().cropPending());QVERIFY(window.saveCopy());
  QTemporaryDir dir;const auto path=dir.filePath("copy.png");
  QFileDialog* chooser=nullptr;PUTGD_TRY_VERIFY((chooser=window.fileDialog().fallbackDialog())&&chooser->isVisible());
  chooser->selectFile(path);QMetaObject::invokeMethod(chooser,"accept");
  PUTGD_TRY_VERIFY(QFileInfo::exists(path));PUTGD_TRY_VERIFY(!window.savingCopy());QCOMPARE(QImageReader(path).size(),QSize(200,100));
  window.viewCommand({{"action","tool"},{"tool","crop"}},code,message);window.viewCommand({{"action","geometry"},{"rect",QJsonArray{20,30,50,40}}},code,message);
  QString reason;const auto png=writeCopy(window,dir.filePath("second.png"),reason);QVERIFY2(!png.isEmpty(),qPrintable(reason));
  QCOMPARE(QImage::fromData(png,"PNG").size(),QSize(50,40));
 }
 // #2977: a failure is said when it shows, and said again when the same thing fails again.
 void aRepeatedFailureIsSaidAgain(){
  if(!Announcements::supported)QSKIP("Qt before 6.8 can't make announcements");
  Announcements heard;EditDocument doc(canvasImage());EditorWindow window(doc);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  window.setFailure("Synthetic failure");PUTGD_TRY_COMPARE(heard.said().count("Synthetic failure"),1);
  window.setFailure("Synthetic failure");PUTGD_TRY_COMPARE(heard.said().count("Synthetic failure"),2);
 }
 // #1898: the sensitive text prompt offers Redact and upload (the default, one step), Open in editor, Upload anyway
 // and Cancel, each choosing its own decision once; a variant drops only what it can't do.
 void sensitivePromptOffersFourChoices(){
  SensitivePrompt::Model model;model.findings.found={{"card",1}};model.preview=canvasImage();model.destination="Upload to Project archive · Shared link";
  {
   SensitivePrompt prompt(model);prompt.show();QVERIFY(putgd::test::waitForWindowExposed(&prompt));
   QCOMPARE(prompt.choices(),(QStringList{"redact_upload","edit","upload","cancel"}));
   const QStringList names{"sensitiveRedact","sensitiveEdit","sensitiveUpload","sensitiveCancel"};
   for(const auto& name:names){auto* button=prompt.findChild<QPushButton*>(name);QVERIFY2(button&&button->isVisible(),qPrintable(name));
    // Every label is whole: the fixed panel is at least as wide as each button asks.
    QVERIFY2(button->width()>=button->sizeHint().width(),qPrintable(name));
    for(const auto& other:names)if(other!=name)QVERIFY(!button->geometry().intersects(prompt.findChild<QPushButton*>(other)->geometry()));}
   QCOMPARE(prompt.state()["buttonRows"].toInt(),1);
   QSignalSpy chosen(&prompt,&SensitivePrompt::chosen);
   // Return takes the default, Redact and upload; a second choice is refused.
   prompt.activateWindow();QTest::keyClick(&prompt,Qt::Key_Return);
   QCOMPARE(chosen.size(),1);QCOMPARE(chosen.first().first().toString(),QString("redact_upload"));QVERIFY(!prompt.choose("upload"));
  }
  {
   SensitivePrompt prompt(model);QSignalSpy chosen(&prompt,&SensitivePrompt::chosen);
   prompt.findChild<QPushButton*>("sensitiveEdit")->click();QCOMPARE(chosen.first().first().toString(),QString("edit"));
  }
  {
   // A file of a larger selection: no editor, but Redact and upload still covers this file.
   auto files=model;files.editAllowed=false;files.file="File 2 of 3: receipt.png";SensitivePrompt prompt(files);
   QCOMPARE(prompt.choices(),(QStringList{"redact_upload","upload","cancel"}));QVERIFY(!prompt.findChild<QPushButton*>("sensitiveEdit"));
  }
  {
   // A long name with no spaces doesn't widen the panel past the screen.
   auto files=model;files.editAllowed=false;files.file="File 2 of 3: "+QString(240,'x')+".png";files.destination="Upload to "+QString(180,'y');
   SensitivePrompt prompt(files);prompt.show();QVERIFY(putgd::test::waitForWindowExposed(&prompt));
   QVERIFY2(prompt.width()<=prompt.screen()->availableGeometry().width(),qPrintable(QString::number(prompt.width())));
   for(auto* button:prompt.findChildren<QPushButton*>())QVERIFY(button->geometry().right()<prompt.width());
  }
  {
   // A check that couldn't finish and found nothing has nothing to cover in one step.
   auto partial=model;partial.findings.found={};partial.findings.complete=false;partial.findings.reason="truncated";SensitivePrompt prompt(partial);
   QCOMPARE(prompt.choices(),(QStringList{"edit","upload","cancel"}));QVERIFY(!prompt.choose("redact_upload"));
  }
 }
 // A check PaddleOCR couldn't run says what is wrong with the model and what to do; "not available" stays for a
 // helper, sandbox or ONNX Runtime that can't run at all.
 void sensitivePromptNamesThePaddleModelProblem(){
  const auto paddle=[](const QString& reason){QJsonObject details{{"engine","paddle"}};if(!reason.isEmpty())details["reason"]=reason;return Error{"engine_unavailable","PaddleOCR",details};};
  QCOMPARE(sensitiveReasonFor(paddle("model_missing")),QString("model_missing"));
  QCOMPARE(sensitiveReasonFor(paddle("model_outdated")),QString("model_outdated"));
  QCOMPARE(sensitiveReasonFor(paddle("model_corrupt")),QString("model_corrupt"));
  QCOMPARE(sensitiveReasonFor(paddle("model_unsafe")),QString("model_unsafe"));
  QCOMPARE(sensitiveReasonFor(paddle("ort_missing")),QString("unavailable"));
  QCOMPARE(sensitiveReasonFor(paddle({})),QString("unavailable"));
  // A model reason only counts from PaddleOCR.
  QCOMPARE(sensitiveReasonFor(Error{"engine_unavailable","Tesseract",{{"reason","model_missing"}}}),QString("unavailable"));
  QCOMPARE(sensitiveReasonFor(Error{"text_helper_missing","",{}}),QString("unavailable"));
  QCOMPARE(sensitiveReasonFor(Error{"helper_sandbox_unavailable","",{}}),QString("unavailable"));
  QCOMPARE(sensitiveReasonFor(Error{"language_unavailable","",{{"engine","paddle"}}}),QString("language_missing"));
  QCOMPARE(sensitiveReasonFor(Error{"text_job_timeout","",{}}),QString("recognition_failed"));
  const QList<QPair<QString,QString>> lines{
   {"model_missing","The PaddleOCR model isn't downloaded yet. Download it in Settings → Text & redaction, or switch to Tesseract."},
   {"model_outdated","An older PaddleOCR model pack is installed. Download the updated model in Settings → Text & redaction, or switch to Tesseract."},
   {"model_corrupt","The PaddleOCR model files are incomplete or damaged. Download them again in Settings → Text & redaction, or switch to Tesseract."},
   {"model_unsafe",QStringLiteral("The PaddleOCR model folder failed safety checks. Check %1, or switch to Tesseract.").arg(paddleModel::displayDirectory())},
   {"unavailable","Text recognition is not available."}};
  for(const auto& [reason,line]:lines){
   QCOMPARE(sensitiveReasonText(reason),line);
   SensitivePrompt::Model model;model.findings.complete=false;model.findings.reason=reason;model.destination="Upload to Project archive · Shared link";
   SensitivePrompt prompt(model);auto* summary=prompt.findChild<QLabel*>("sensitiveSummary");QVERIFY(summary);
   QVERIFY2(summary->text().contains(line),qPrintable(summary->text()));
   QVERIFY2(reason=="unavailable"||!summary->text().contains("not available"),qPrintable(summary->text()));
   QCOMPARE(model.findings.json()["reason"].toString(),reason);
  }
 }
 // #2134: Not sensitive asks for a false-alarm report and leaves every choice where it was; its line says how it went,
 // and the panel grows to show it. Only offered when asked for.
 void sensitivePromptNotSensitiveKeepsTheChoices(){
  SensitivePrompt::Model model;model.findings.found={{"phone",1}};model.preview=canvasImage();model.destination="Upload to Project archive · Shared link";
  {SensitivePrompt plain(model);QVERIFY(!plain.findChild<QPushButton*>("sensitiveFalseAlarm"));QCOMPARE(plain.state()["falseAlarm"].toObject()["offered"].toBool(),false);}
  model.falseAlarmAllowed=true;
  SensitivePrompt prompt(model);prompt.show();QVERIFY(putgd::test::waitForWindowExposed(&prompt));
  auto* button=prompt.findChild<QPushButton*>("sensitiveFalseAlarm");QVERIFY(button&&button->isVisible()&&button->isEnabled());
  QCOMPARE(button->text(),QString("Not sensitive"));QVERIFY(button->width()>=button->sizeHint().width());
  QSignalSpy asked(&prompt,&SensitivePrompt::falseAlarmRequested);QSignalSpy chosen(&prompt,&SensitivePrompt::chosen);
  button->click();QCOMPARE(asked.size(),1);QCOMPARE(chosen.size(),0);
  const int before=prompt.height();
  prompt.showFalseAlarm("saving","Saving a report for diagnostics…");QVERIFY(!button->isEnabled());button->click();QCOMPARE(asked.size(),1);
  prompt.showFalseAlarm("failed","Couldn't save the report. Check free disk space and try again.");QVERIFY(button->isEnabled());
  prompt.showFalseAlarm("saved","Report saved for diagnostics.");
  auto* line=prompt.findChild<QLabel*>("sensitiveFalseAlarmLine");QVERIFY(line&&line->isVisible());QCOMPARE(line->text(),QString("Report saved for diagnostics."));
  QVERIFY(!button->isVisible());QVERIFY(prompt.height()>before);
  QCOMPARE(prompt.state()["falseAlarm"].toObject()["state"].toString(),QString("saved"));
  // Every choice is still there and still works.
  QCOMPARE(prompt.choices(),(QStringList{"redact_upload","edit","upload","cancel"}));
  for(const auto* name:{"sensitiveRedact","sensitiveEdit","sensitiveUpload","sensitiveCancel"})QVERIFY2(prompt.findChild<QPushButton*>(name)->isEnabled(),name);
  prompt.findChild<QPushButton*>("sensitiveUpload")->click();QCOMPARE(chosen.size(),1);QCOMPARE(chosen.first().first().toString(),QString("upload"));
 }
 // #2134 F2, F5: the editor's Not sensitive asks for a report from its own button, and never clips: beside Quick redact
 // where the pane has room, under it where it hasn't.
 void editorNotSensitiveButtonAsksAndFits(){
  editor::EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1180,820);window.selectTool(editor::Tool::Redact);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  auto* button=window.findChild<QPushButton*>("editorFalseAlarm");QVERIFY(button);QVERIFY(!button->isVisible());
  window.offerFalseAlarm(true);PUTGD_TRY_VERIFY(button->isVisible());
  QSignalSpy asked(&window,&EditorWindow::falseAlarmRequested);button->click();QCOMPARE(asked.size(),1);
  auto* quick=window.findChild<QToolButton*>("quickRedact");
  PUTGD_TRY_VERIFY(button->width()>=button->sizeHint().width()&&quick->width()>=quick->sizeHint().width());
  // A wide side pane: side by side on one row. The default narrow pane: stacked, Not sensitive under Quick redact,
  // neither clipped.
  const auto at=[&](QWidget* w){return QRect(w->mapTo(&window,QPoint(0,0)),w->size());};
  auto* splitter=window.findChild<QSplitter*>();QVERIFY(splitter);const auto sizes=splitter->sizes();
  splitter->setSizes({600,560});
  PUTGD_TRY_VERIFY(at(button).left()>=at(quick).right()&&std::abs(at(button).center().y()-at(quick).center().y())<at(quick).height());
  splitter->setSizes(sizes);
  PUTGD_TRY_VERIFY(at(button).top()>=at(quick).bottom()&&button->width()>=button->sizeHint().width()&&quick->width()>=quick->sizeHint().width());
  window.showFalseAlarm("saved","Report saved for diagnostics.","putgd-false-alarm-20261128T000000000Z-0123abcd");
  QCOMPARE(window.falseAlarmState()["name"].toString(),QString("putgd-false-alarm-20261128T000000000Z-0123abcd"));PUTGD_TRY_VERIFY(!button->isVisible());
  window.allowClose();window.close();
 }
 // #1941: QR codes Keys and tokens found are named by their kind, apart from the other keys, never by content.
 void sensitivePromptNamesSecretCodesByKind(){
  SensitivePrompt::Model model;model.findings.found={{"card",1},{"key",3}};model.codes={{"otp",1},{"wifi",1}};
  SensitivePrompt prompt(model);
  QCOMPARE(prompt.findChild<QLabel*>("sensitiveSummary")->text(),QString("This capture shows a card number, a key or token, a 2FA QR code and a Wi-Fi QR code. It hasn't been uploaded."));
  // What the resident is told stays kinds and counts of the categories.
  QCOMPARE(prompt.state()["found"].toObject(),(QJsonObject{{"card",1},{"key",3}}));
  auto covered=model;covered.findings.found={};covered.covered={{"key",1}};covered.codes={{"key",1}};covered.findings.complete=true;
  SensitivePrompt automatic(covered);
  QVERIFY2(automatic.findChild<QLabel*>("sensitiveSummary")->text().contains("put.gd already covered a QR code with a key."),qPrintable(automatic.findChild<QLabel*>("sensitiveSummary")->text()));
  // #3777: a payment QR code matched under card is named as a payment QR code rather than a card number.
  SensitivePrompt::Model payModel;payModel.findings.found={{"card",1}};payModel.codes={{"payment",1}};
  SensitivePrompt payPrompt(payModel);
  QCOMPARE(payPrompt.findChild<QLabel*>("sensitiveSummary")->text(),QString("This capture shows a payment QR code. It hasn't been uploaded."));
  SensitivePrompt::Model bothCards;bothCards.findings.found={{"card",2}};bothCards.codes={{"payment",1}};
  SensitivePrompt bothPrompt(bothCards);
  QCOMPARE(bothPrompt.findChild<QLabel*>("sensitiveSummary")->text(),QString("This capture shows a card number and a payment QR code. It hasn't been uploaded."));
 }
 // The upload bar names the destination and its sharing from the route's data, never from the summary's words: a
 // reworded summary still shows the destination's name and the right sharing, and a route that doesn't upload
 // shows its summary.
 void uploadBarReadsTheRouteNotTheSummary(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  auto* where=window.findChild<QLabel*>("editorDestination");auto* mode=window.findChild<QLabel*>("editorSharingMode");QVERIFY(where&&mode);
  const QList<std::tuple<QString,bool,QString>> routes{{"private",false,"Private upload"},{"private",true,"Private upload"},{"share",true,"Shared link"},{"share",false,"Upload only"},{"default",true,"Shared link"}};
  for(const auto& [sharing,links,expected]:routes){
   window.setDestination("Reworded summary",QStringLiteral("Project archive"),sharing,links);
   QCOMPARE(where->text(),QString("Project archive"));QCOMPARE(mode->text(),expected);}
  window.setDestination("Save to the local archive","local","local",false);
  QCOMPARE(where->text(),QString("Save to the local archive"));QVERIFY(mode->text().isEmpty());
 }
 // An edited PNG over its destination's limit: Upload hands nothing off, the notice says the exact size and
 // the limit, and offers the saved destination that takes it, beside a switcher listing only those; choosing
 // one reports it to the resident and the next Upload goes there.
 void overLimitImageOffersADestinationThatTakesIt(){
  constexpr qint64 mib=1024*1024;
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  window.setDestination("Upload to Catbox · Shared link","Catbox","share",true);
  const auto rules=[](qint64 maximum){return QJsonObject{{"maximumObjectBytes",double(maximum)}};};
  window.setUploadChoices({{"profileId","cat"},{"label","Catbox"},{"fileRules",rules(20*mib)},{"alternatives",QJsonArray{
   QJsonObject{{"profileId","lit"},{"label","Litterbox"},{"fileRules",rules(1024*mib)},{"summary","Upload to Litterbox · Shared link"},{"sharingMode","share"},{"links",true}},
   QJsonObject{{"profileId","tiny"},{"label","Tiny"},{"fileRules",rules(mib)},{"summary","Upload to Tiny"},{"sharingMode","share"}}}}});
  // Nothing to say until Upload has the PNG.
  QVERIFY(window.uploadState()["warning"].isNull());QVERIFY(!window.uploadState()["switcherShown"].toBool());
  QVERIFY(!window.uploadProblem(5*mib));
  const auto problem=window.uploadProblem(30*mib);QCOMPARE(problem.code,QString("destination_object_too_large"));
  QSignalSpy chosen(&window,&EditorWindow::destinationChosen),uploads(&window,&EditorWindow::uploadRequested);
  window.showUploadRefused(problem,30*mib);
  auto state=window.uploadState();
  QCOMPARE(state["warning"].toString(),QString("This image is 30 MB. Catbox accepts files up to 20 MB."));
  QCOMPARE(state["bytes"].toDouble(),double(30*mib));QCOMPARE(state["action"].toString(),QString("Upload to Litterbox instead"));
  QVERIFY(state["switcherShown"].toBool());
  auto* choice=window.findChild<QComboBox*>("editorDestinationChoice");QVERIFY(choice&&choice->isVisible());
  QCOMPARE(choice->count(),2);QCOMPARE(choice->itemData(1).toString(),QString("lit"));  // Tiny can't take 30 MB
  QString refusal;QVERIFY(!window.chooseDestination("tiny",&refusal));QVERIFY2(refusal.contains("Tiny accepts files up to 1 MB"),qPrintable(refusal));
  // Upload to Litterbox instead: chosen, reported, and Upload goes now.
  window.findChild<QPushButton*>("editorUploadInstead")->click();
  QCOMPARE(chosen.size(),1);QCOMPARE(chosen[0][0].toString(),QString("lit"));QCOMPARE(uploads.size(),1);
  state=window.uploadState();QCOMPARE(state["profileId"].toString(),QString("lit"));QVERIFY(state["warning"].isNull());
  QCOMPARE(window.findChild<QWidget*>("editorDestination")->accessibleName(),QString("Litterbox"));
  QVERIFY(!window.uploadProblem(30*mib));
  // Back to the capture's own destination.
  QVERIFY(window.chooseDestination({},&refusal));QCOMPARE(chosen.size(),2);QCOMPARE(chosen[1][0].toString(),QString());
  QCOMPARE(window.findChild<QWidget*>("editorDestination")->accessibleName(),QString("Catbox"));
 }
 // Padding is a choice of its own: another size keeps the name of the look, a preset's or the saved one's (#2887).
 void styleLookStaysWithAnotherPadding(){
  EditDocument doc(canvasImage());EditorWindow window(doc);
  auto own=CaptureStyle::preset("paper");own.color="#335577";window.setSavedStyle(own);window.selectTool(Tool::Style);
  auto* look=window.findChild<QComboBox*>("editorStyleLook");QVERIFY(look);
  for(const auto* id:{"paper","graphite","clear","saved"})for(const auto* padding:{"Large","Small"}){
   emit look->activated(look->findData(id));
   window.findChild<QToolButton*>(QStringLiteral("editorStylePadding")+QLatin1String(padding))->click();
   QCOMPARE(doc.captureStyle().padding,QString(padding).toLower());
   QCOMPARE(look->currentData().toString(),QString(id));
  }
 }
 // On Linux a drop-down's accessible name is its chosen text, so its title has to come from its label (#2962).
 void fieldsTellScreenReadersTheirTitle(){
  EditDocument doc(canvasImage());EditorWindow window(doc);
  for(const auto& [name,title]:{std::pair{"lineWidth","Line width"},{"textFont","Font"},{"editorStyleLook","Look"}}){
   auto* field=QAccessible::queryAccessibleInterface(window.findChild<QWidget*>(name));QVERIFY(field);
   const auto labels=field->relations(QAccessible::Label);QCOMPARE(labels.size(),1);
   QCOMPARE(labels[0].first->text(QAccessible::Name),QString(title));
  }
 }
 // #3747: Blur, Pixelate and Highlight on a transparent PNG must replace the
 // unblurred base pixels in the editor canvas instead of compositing over them.
 void transparentBlurAndPixelateReplaceOriginalInCanvas(){
  QImage source(240,160,QImage::Format_ARGB32);source.fill(Qt::transparent);
  // Sharp 6 px opaque white stripe on transparency (left) and uniform translucent patch (right).
  for(int y=44;y<116;++y)for(int x=57;x<63;++x)source.setPixel(x,y,qRgba(255,255,255,255));
  for(int y=44;y<116;++y)for(int x=136;x<204;++x)source.setPixel(x,y,qRgba(0,180,220,120));
  for(const bool pixelate:{false,true}){
   for(const QString& preset:{QString(),QStringLiteral("paper"),QStringLiteral("amber"),QStringLiteral("clear")}){
    EditDocument doc(source);
    if(!preset.isEmpty())QVERIFY(doc.setCaptureStyle(CaptureStyle::preset(preset)));
    Shape leftBlur;leftBlur.kind=Shape::Kind::Blur;leftBlur.pixelate=pixelate;leftBlur.strength=16;leftBlur.rect=QRect(24,36,72,88);doc.add(leftBlur);
    Shape rightBlur=leftBlur;rightBlur.rect=QRect(144,52,52,56);doc.add(rightBlur);
    EditorWindow window(doc);window.resize(900,640);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
    window.canvas().actualSize();
    QImage shown(window.canvas().size(),QImage::Format_ARGB32);shown.fill(Qt::black);
    window.canvas().render(&shown);
    // Expected: exported image composited once over the canvas well.
    const QImage exported=doc.render();
    QImage expected(exported.size(),QImage::Format_ARGB32);expected.fill(Theme::current().well);
    {QPainter p(&expected);p.drawImage(0,0,exported);}
    const auto geometry=doc.styleGeometry();
    const int pad=!preset.isEmpty()&&geometry.valid()?geometry.padding:0;
    const QPoint origin(qRound((window.canvas().width()-source.width())/2.0),qRound((window.canvas().height()-source.height())/2.0));
    // Over the sharp white stripe: blur/pixelate must not leave the unblurred stripe bleeding through.
    const QRgb stripeShown=shown.pixel(origin+QPoint(60,80));
    const QRgb stripeExpected=expected.pixel(pad+60,pad+80);
    const int stripeDiff=std::max({std::abs(qRed(stripeShown)-qRed(stripeExpected)),std::abs(qGreen(stripeShown)-qGreen(stripeExpected)),std::abs(qBlue(stripeShown)-qBlue(stripeExpected))});
    QVERIFY2(stripeDiff<=3,qPrintable(QString("pixelate=%1 preset=%2 stripe mismatch: shown=(%3,%4,%5) expected=(%6,%7,%8)")
     .arg(pixelate).arg(preset).arg(qRed(stripeShown)).arg(qGreen(stripeShown)).arg(qBlue(stripeShown))
     .arg(qRed(stripeExpected)).arg(qGreen(stripeExpected)).arg(qBlue(stripeExpected))));
    // Inside the uniform translucent patch: must not double-composite over the original alpha.
    const QRgb patchShown=shown.pixel(origin+QPoint(170,80));
    const QRgb patchExpected=expected.pixel(pad+170,pad+80);
    const int patchDiff=std::max({std::abs(qRed(patchShown)-qRed(patchExpected)),std::abs(qGreen(patchShown)-qGreen(patchExpected)),std::abs(qBlue(patchShown)-qBlue(patchExpected))});
    QVERIFY2(patchDiff<=3,qPrintable(QString("pixelate=%1 preset=%2 translucent patch mismatch: shown=(%3,%4,%5) expected=(%6,%7,%8)")
     .arg(pixelate).arg(preset).arg(qRed(patchShown)).arg(qGreen(patchShown)).arg(qBlue(patchShown))
     .arg(qRed(patchExpected)).arg(qGreen(patchExpected)).arg(qBlue(patchExpected))));
    window.allowClose();window.close();
   }
  }
  // Highlight overlapping Blur over a translucent patch must match export without double-compositing.
  EditDocument doc(source);
  Shape underBlur;underBlur.kind=Shape::Kind::Blur;underBlur.strength=16;underBlur.rect=QRect(136,44,68,72);doc.add(underBlur);
  Shape hl;hl.kind=Shape::Kind::Highlight;hl.color=QColor(250,204,21);hl.rect=QRect(144,52,52,56);doc.add(hl);
  EditorWindow window(doc);window.resize(900,640);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  window.canvas().actualSize();
  QImage shown(window.canvas().size(),QImage::Format_ARGB32);shown.fill(Qt::black);
  window.canvas().render(&shown);
  const QImage exported=doc.render();
  QImage expected(exported.size(),QImage::Format_ARGB32);expected.fill(Theme::current().well);
  {QPainter p(&expected);p.drawImage(0,0,exported);}
  const QPoint origin(qRound((window.canvas().width()-source.width())/2.0),qRound((window.canvas().height()-source.height())/2.0));
  const QRgb hlShown=shown.pixel(origin+QPoint(170,80)),hlExpected=expected.pixel(170,80);
  const int hlDiff=std::max({std::abs(qRed(hlShown)-qRed(hlExpected)),std::abs(qGreen(hlShown)-qGreen(hlExpected)),std::abs(qBlue(hlShown)-qBlue(hlExpected))});
  QVERIFY2(hlDiff<=3,qPrintable(QString("highlight+blur mismatch: shown=(%1,%2,%3) expected=(%4,%5,%6)")
   .arg(qRed(hlShown)).arg(qGreen(hlShown)).arg(qBlue(hlShown)).arg(qRed(hlExpected)).arg(qGreen(hlExpected)).arg(qBlue(hlExpected))));
  window.allowClose();window.close();
  // Opaque ARGB32 image at fractional zoom and 1.5x DPR: opaque tiles skip clearing and leave no dark seam.
  QImage opaqueWhite(240,160,QImage::Format_ARGB32);opaqueWhite.fill(Qt::white);
  EditDocument opaqueDoc(opaqueWhite);
  Shape opaqueBlur;opaqueBlur.kind=Shape::Kind::Blur;opaqueBlur.strength=16;opaqueBlur.rect=QRect(33,27,91,73);opaqueDoc.add(opaqueBlur);
  EditorWindow opaqueWindow(opaqueDoc);opaqueWindow.resize(900,640);opaqueWindow.show();QVERIFY(putgd::test::waitForWindowExposed(&opaqueWindow));
  for(const double dpr:{1.0,1.5}){
   for(const double zoom:{0.5,0.67,0.75,1.33}){
    opaqueWindow.canvas().setZoom(zoom);
    QImage frame(QSize(qRound(opaqueWindow.canvas().width()*dpr),qRound(opaqueWindow.canvas().height()*dpr)),QImage::Format_ARGB32);
    frame.setDevicePixelRatio(dpr);frame.fill(Qt::black);
    opaqueWindow.canvas().render(&frame);
    const int left=qRound(((opaqueWindow.canvas().width()-opaqueWhite.width()*zoom)/2.0)*dpr)+3;
    const int top=qRound(((opaqueWindow.canvas().height()-opaqueWhite.height()*zoom)/2.0)*dpr)+3;
    const int right=left+int(opaqueWhite.width()*zoom*dpr)-6;
    const int bottom=top+int(opaqueWhite.height()*zoom*dpr)-6;
    for(int y=top;y<bottom;++y)for(int x=left;x<right;++x){
     const QRgb p=frame.pixel(x,y);
     QVERIFY2(qRed(p)>=250&&qGreen(p)>=250&&qBlue(p)>=250,qPrintable(QString("dpr=%1 zoom=%2 dark seam at (%3,%4): (%5,%6,%7)")
      .arg(dpr).arg(zoom).arg(x).arg(y).arg(qRed(p)).arg(qGreen(p)).arg(qBlue(p))));
    }
   }
  }
  opaqueWindow.allowClose();opaqueWindow.close();
 }
 // #3750: on a local-only route the primary button says "Keep in archive" (matching Too large to edit),
 // with its icon, tooltip and accessible name in agreement, and updates when the destination changes live.
 void primaryButtonFollowsLocalOnlyAndDestinationChanges(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  auto* primary=window.findChild<QPushButton*>("editorUpload");QVERIFY(primary);
  auto accessibleName=[&]{auto* iface=QAccessible::queryAccessibleInterface(primary);return iface?iface->text(QAccessible::Name):QString();};
  // Upload route: Upload label, icon, accessible name and upload tooltip.
  window.setDestination("Upload to Project archive · Shared link","Project archive","share",true);
  QCOMPARE(primary->text(),QString("Upload"));
  QCOMPARE(primary->accessibleName(),QString("Upload"));
  QCOMPARE(accessibleName(),QString("Upload"));
  QCOMPARE(primary->toolTip(),QString("Upload edited image to Project archive with a shared link (Ctrl+Enter)"));
  QCOMPARE(primary->accessibleDescription(),primary->toolTip());
  QCOMPARE(window.viewState()["uploadLabel"].toString(),QString("Upload"));
  const QImage uploadIcon=primary->icon().pixmap(20,20).toImage();
  // Switch to Local only while the editor is open.
  window.setDestination("Save to the local archive","local","local",false);
  QCOMPARE(primary->text(),QString("Keep in archive"));
  QCOMPARE(primary->accessibleName(),QString("Keep in archive"));
  QCOMPARE(accessibleName(),QString("Keep in archive"));
  QCOMPARE(primary->toolTip(),QString("Save to the local archive (Ctrl+Enter)"));
  QCOMPARE(primary->accessibleDescription(),primary->toolTip());
  QCOMPARE(window.viewState()["uploadLabel"].toString(),QString("Keep in archive"));
  QVERIFY(!primary->toolTip().contains("Upload",Qt::CaseInsensitive));
  QVERIFY(primary->icon().pixmap(20,20).toImage()!=uploadIcon);
  PUTGD_TRY_VERIFY(primary->width()>=primary->sizeHint().width());
  // Local only with an empty summary still gives a local-only tooltip.
  window.setDestination("","local","local",false);
  QCOMPARE(primary->text(),QString("Keep in archive"));
  QCOMPARE(primary->accessibleName(),QString("Keep in archive"));
  QCOMPARE(primary->toolTip(),QString("Keep edited image in the local archive (Ctrl+Enter)"));
  QCOMPARE(primary->accessibleDescription(),primary->toolTip());
  // Switch back to an upload destination (private upload).
  window.setDestination("Upload to Backup · Private upload","Backup","private",false);
  QCOMPARE(primary->text(),QString("Upload"));
  QCOMPARE(primary->accessibleName(),QString("Upload"));
  QCOMPARE(accessibleName(),QString("Upload"));
  QCOMPARE(primary->toolTip(),QString("Upload edited image to Backup as a private upload (Ctrl+Enter)"));
  QCOMPARE(primary->accessibleDescription(),primary->toolTip());
  QCOMPARE(window.viewState()["uploadLabel"].toString(),QString("Upload"));
  QCOMPARE(primary->icon().pixmap(20,20).toImage(),uploadIcon);
  // Changing destination via the switcher also updates button text, tooltip and accessible name.
  window.setDestination("Save to the local archive","local","local",false);
  window.setUploadChoices({{"profileId","local"},{"label","local"},{"fileRules",QJsonObject{}},{"alternatives",QJsonArray{
   QJsonObject{{"profileId","cat"},{"label","Catbox"},{"fileRules",QJsonObject{}},{"summary","Upload to Catbox · Shared link"},{"sharingMode","share"},{"links",true}}}}});
  QString refusal;
  QVERIFY(window.chooseDestination("cat",&refusal));
  QCOMPARE(primary->text(),QString("Upload"));
  QCOMPARE(primary->accessibleName(),QString("Upload"));
  QCOMPARE(accessibleName(),QString("Upload"));
  QCOMPARE(primary->toolTip(),QString("Upload edited image to Catbox with a shared link (Ctrl+Enter)"));
  QCOMPARE(primary->accessibleDescription(),primary->toolTip());
  QVERIFY(window.chooseDestination({},&refusal));
  QCOMPARE(primary->text(),QString("Keep in archive"));
  QCOMPARE(primary->accessibleName(),QString("Keep in archive"));
  QCOMPARE(accessibleName(),QString("Keep in archive"));
  QCOMPARE(primary->toolTip(),QString("Save to the local archive (Ctrl+Enter)"));
  QCOMPARE(primary->accessibleDescription(),primary->toolTip());
  // Legacy empty sharingMode keeps Upload.
  window.setDestination("Upload to synthetic destination","","",false);
  QCOMPARE(primary->text(),QString("Upload"));
  QCOMPARE(primary->accessibleName(),QString("Upload"));
  QCOMPARE(primary->toolTip(),QString("Upload to synthetic destination (Ctrl+Enter)"));
  window.allowClose();window.close();
 }
 // #3753: the empty inline text field shows its full placeholder hint at every offered
 // font size, stays inside the canvas near the right edge, and restores the exact typed
 // font and geometry once the user types.
 void inlineTextFieldShowsFullHintAtEveryFontSize(){
  auto textAreaWidth=[](QLineEdit* edit){
   QStyleOptionFrame option;option.initFrom(edit);option.rect=edit->rect();
   option.lineWidth=edit->hasFrame()?edit->style()->pixelMetric(QStyle::PM_DefaultFrameWidth,&option,edit):0;
   option.midLineWidth=0;option.state|=QStyle::State_Sunken;
   option.features=QStyleOptionFrame::None;
   return edit->style()->subElementRect(QStyle::SE_LineEditContents,&option,edit).marginsRemoved(edit->textMargins()).adjusted(2,1,-2,-1).width();
  };
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  window.selectTool(Tool::Text);
  auto* sizeBox=window.findChild<QSpinBox*>("textSize");QVERIFY(sizeBox);
  for(const int px:{8,12,28,34,48,72,96,120,200}){
   sizeBox->setValue(px);
   QTest::mouseClick(&window.canvas(),Qt::LeftButton,{},window.canvas().rect().center());
   auto* text=window.canvas().findChild<QLineEdit*>("annotationText");QVERIFY2(text&&text->isVisible(),qPrintable(QString::number(px)));
   const QString hint=text->placeholderText();QVERIFY(!hint.isEmpty());
   const int area=textAreaWidth(text);
   const QString rendered=QFontMetrics(text->font()).elidedText(hint,Qt::ElideRight,area);
   QVERIFY2(rendered==hint,qPrintable(QString("px=%1 fontPx=%2 w=%3 area=%4 rendered=%5").arg(px).arg(text->font().pixelSize()).arg(text->width()).arg(area).arg(rendered)));
   QVERIFY2(window.canvas().rect().contains(text->geometry()),qPrintable(QString::number(px)));
   if(px==28||px==200){
    QTest::keyClicks(text,"Hi");
    const int expectedFontPx=std::clamp(int(std::lround(px*window.canvas().zoom())),12,96);
    QCOMPARE(text->font().pixelSize(),expectedFontPx);
    const QRect bounds=window.canvas().rect().adjusted(4,4,-4,-4);
    const QFontMetrics metrics(text->font());
    QCOMPARE(text->width(),std::min(bounds.width(),std::max(220,metrics.horizontalAdvance(QString("Hi"))+48)));
    QCOMPARE(text->height(),std::min(bounds.height(),metrics.height()+12));
    QTest::keyClick(text,Qt::Key_Return);
    QVERIFY(!doc.shapes().isEmpty());
    QCOMPARE(doc.shapes().last().text,QString("Hi"));
    QCOMPARE(doc.shapes().last().fontPixels,px);
    QVERIFY(doc.undo());
   }else{
    QTest::keyClick(text,Qt::Key_Escape);
   }
   QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
  }
  window.allowClose();window.close();
  // Near the right edge of a small picture, the empty field still stays inside the view and shows the full hint.
  QImage small(240,160,QImage::Format_RGB32);small.fill(QColor("#20242c"));
  EditDocument smallDoc(small);EditorWindow smallWin(smallDoc);smallWin.resize(767,444);smallWin.show();QVERIFY(putgd::test::waitForWindowExposed(&smallWin));
  smallWin.selectTool(Tool::Text);
  auto* smallSize=smallWin.findChild<QSpinBox*>("textSize");QVERIFY(smallSize);
  smallSize->setValue(34);
  const QPoint nearRight(smallWin.canvas().rect().center().x()+110,smallWin.canvas().rect().center().y());
  QTest::mouseClick(&smallWin.canvas(),Qt::LeftButton,{},nearRight);
  auto* smallText=smallWin.canvas().findChild<QLineEdit*>("annotationText");QVERIFY(smallText&&smallText->isVisible());
  QVERIFY(smallWin.canvas().rect().contains(smallText->geometry()));
  QCOMPARE(QFontMetrics(smallText->font()).elidedText(smallText->placeholderText(),Qt::ElideRight,textAreaWidth(smallText)),smallText->placeholderText());
  smallWin.allowClose();smallWin.close();
 }
 // #3752: switching to Style with a mark selected deselects it and shows only Style's controls
 // (by click, key, and CLI), and selecting a mark while in Style never mixes Style into its panel.
 void styleToolDoesNotMixWithSelectedMark(){
  EditDocument doc(canvasImage());
  Shape label;label.kind=Shape::Kind::Text;label.text=QStringLiteral("Caption");label.color=QColor("#ef4444");label.fontPixels=28;label.rect=QRect(40,40,120,36);
  const quint64 id=doc.add(label);
  EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  auto* title=window.findChild<QLabel*>("editorToolTitle");
  auto* styleRow=window.findChild<QWidget*>("editorStyle");
  auto* geometryRow=window.findChild<QWidget*>("editorGeometry");
  auto* textFont=window.findChild<QWidget*>("textFont");
  auto* colorSwatch=window.findChild<QWidget*>("colorSwatchRed");
  auto* removeMark=window.findChild<QWidget*>("removeMark");
  QVERIFY(title&&styleRow&&geometryRow&&textFont&&colorSwatch&&removeMark);
  QToolButton* styleButton=nullptr;QToolButton* selectButton=nullptr;
  for(auto* button:window.findChildren<QToolButton*>()){
   if(button->text()==QStringLiteral("Style"))styleButton=button;
   if(button->text()==QStringLiteral("Select"))selectButton=button;
  }
  QVERIFY(styleButton&&selectButton);
  auto verifyStyleOnly=[&]{
   QCOMPARE(window.canvas().tool(),Tool::Style);
   QCOMPARE(window.canvas().selected(),quint64(0));
   QCOMPARE(title->text(),QString("Style"));
   QVERIFY(styleRow->isVisibleTo(&window));
   QVERIFY(!textFont->isVisibleTo(&window));
   QVERIFY(!colorSwatch->isVisibleTo(&window));
   QVERIFY(!geometryRow->isVisibleTo(&window));
   QVERIFY(!removeMark->isVisibleTo(&window));
  };
  auto verifyTextOnly=[&]{
   QCOMPARE(window.canvas().selected(),id);
   QCOMPARE(title->text(),QString("Text"));
   QVERIFY(!styleRow->isVisibleTo(&window));
   QVERIFY(textFont->isVisibleTo(&window));
   QVERIFY(colorSwatch->isVisibleTo(&window));
   QVERIFY(geometryRow->isVisibleTo(&window));
   QVERIFY(removeMark->isVisibleTo(&window));
  };
  // By click.
  window.selectTool(Tool::Select);window.canvas().select(id);verifyTextOnly();
  styleButton->click();verifyStyleOnly();
  // By key (S).
  selectButton->click();window.canvas().select(id);verifyTextOnly();
  window.activateWindow();window.canvas().setFocus();QCoreApplication::processEvents();
  QTest::keyClick(&window.canvas(),Qt::Key_S);verifyStyleOnly();
  // Through the CLI (editor.view).
  selectButton->click();window.canvas().select(id);verifyTextOnly();
  QString code,message;
  const auto state=window.viewCommand({{"action","tool"},{"tool","style"}},code,message);
  QVERIFY2(code.isEmpty(),qPrintable(code+": "+message));
  QCOMPARE(state["tool"].toString(),QString("style"));
  QVERIFY(state["selectedShapeId"].isNull());
  verifyStyleOnly();
  // Selecting a mark while already in Style shows the mark's panel cleanly without Style controls.
  window.canvas().select(id);verifyTextOnly();
  // Going back to Select keeps the mark selected and shows its panel cleanly.
  selectButton->click();QCOMPARE(window.canvas().tool(),Tool::Select);verifyTextOnly();
  // Choosing Style again when already in Style with a mark selected returns to Style's panel.
  styleButton->click();verifyStyleOnly();
  window.canvas().select(id);verifyTextOnly();
  styleButton->click();verifyStyleOnly();
  // Going back to Select after Style deselected, then picking the mark, shows the mark's panel again.
  selectButton->click();QCOMPARE(window.canvas().tool(),Tool::Select);QCOMPARE(window.canvas().selected(),quint64(0));
  window.canvas().select(id);verifyTextOnly();
  window.allowClose();window.close();
 }
 // #3823: when Local only has archiving turned off (sharingMode "none"), hide the primary submit button
 // rather than offering "Keep in archive", and follow live output changes while the editor is open.
 void primaryButtonHiddenWhenNoOutputEnabledAndFollowsChanges(){
  EditDocument doc(canvasImage());EditorWindow window(doc);window.resize(1000,700);window.show();QVERIFY(putgd::test::waitForWindowExposed(&window));
  auto* primary=window.findChild<QPushButton*>("editorUpload");
  auto* uploadGroup=window.findChild<QWidget*>("editorUploadGroup");
  auto* destination=window.findChild<QLabel*>("editorDestination");
  auto* saveCopy=window.findChild<QPushButton*>("editorSaveCopy");
  auto* copyImage=window.findChild<QPushButton*>("editorCopyImage");
  auto* cancel=window.findChild<QPushButton*>("editorCancel");
  QVERIFY(primary&&uploadGroup&&destination&&saveCopy&&copyImage&&cancel);
  const QString noOutput=QStringLiteral("No output enabled · Save a copy is available");
  window.setDestination(noOutput,"local","none",false);
  QCOMPARE(destination->text(),noOutput);
  QVERIFY(!primary->isVisibleTo(&window));
  QVERIFY(!uploadGroup->isVisibleTo(&window));
  QVERIFY(saveCopy->isVisibleTo(&window)&&saveCopy->isEnabled());
  QVERIFY(copyImage->isVisibleTo(&window)&&copyImage->isEnabled());
  QVERIFY(cancel->isVisibleTo(&window)&&cancel->isEnabled());
  QVERIFY(window.viewState()["uploadLabel"].isNull());
  QSignalSpy uploads(&window,&EditorWindow::uploadRequested);
  window.activateWindow();window.canvas().setFocus();QCoreApplication::processEvents();
  QTest::keyClick(&window.canvas(),Qt::Key_Return,Qt::ControlModifier);
  QCOMPARE(uploads.size(),0);
  // Changing output to local archive shows Keep in archive.
  window.setDestination("Save to the local archive","local","local",false);
  QVERIFY(primary->isVisibleTo(&window));
  QVERIFY(uploadGroup->isVisibleTo(&window));
  QCOMPARE(primary->text(),QString("Keep in archive"));
  QCOMPARE(window.viewState()["uploadLabel"].toString(),QString("Keep in archive"));
  // Changing to an upload destination shows Upload.
  window.setDestination("Upload to Project archive · Shared link","Project archive","share",true);
  QVERIFY(primary->isVisibleTo(&window));
  QCOMPARE(primary->text(),QString("Upload"));
  QCOMPARE(window.viewState()["uploadLabel"].toString(),QString("Upload"));
  // Returning to no output hides the primary button again.
  window.setDestination(noOutput,"local","none",false);
  QVERIFY(!primary->isVisibleTo(&window));
  QVERIFY(!uploadGroup->isVisibleTo(&window));
  QVERIFY(window.viewState()["uploadLabel"].isNull());
  // Switching via upload choices from no-output to an upload destination and back.
  window.setUploadChoices({{"profileId","local"},{"label","local"},{"fileRules",QJsonObject{}},{"alternatives",QJsonArray{
   QJsonObject{{"profileId","cat"},{"label","Catbox"},{"fileRules",QJsonObject{}},{"summary","Upload to Catbox · Shared link"},{"sharingMode","share"},{"links",true}}}}});
  QString refusal;
  QVERIFY(window.chooseDestination("cat",&refusal));
  QVERIFY(primary->isVisibleTo(&window));
  QCOMPARE(primary->text(),QString("Upload"));
  QVERIFY(window.chooseDestination({},&refusal));
  QVERIFY(!primary->isVisibleTo(&window));
  QVERIFY(window.viewState()["uploadLabel"].isNull());
  window.allowClose();window.close();
  // TooLargePrompt hides Keep in archive and refuses submit when no output is enabled.
  TooLargePrompt::Model tooLargeModel;tooLargeModel.width=1600;tooLargeModel.height=22400;tooLargeModel.limitPixels=24000000;
  tooLargeModel.destination=noOutput;tooLargeModel.uploads=false;tooLargeModel.canSubmit=false;
  TooLargePrompt prompt(tooLargeModel);prompt.show();QVERIFY(putgd::test::waitForWindowExposed(&prompt));
  auto* promptUpload=prompt.findChild<QPushButton*>("tooLargeUpload");
  auto* promptSave=prompt.findChild<QPushButton*>("tooLargeSaveCopy");
  auto* promptDiscard=prompt.findChild<QPushButton*>("tooLargeDiscard");
  QVERIFY(promptUpload&&promptSave&&promptDiscard);
  QVERIFY(!promptUpload->isVisibleTo(&prompt));
  QVERIFY(promptSave->isVisibleTo(&prompt));
  QVERIFY(promptDiscard->isVisibleTo(&prompt));
  QVERIFY(!prompt.choose("upload"));
  const auto promptState=prompt.state();
  QVERIFY(promptState["uploadLabel"].isNull());
  QCOMPARE(promptState["choices"].toArray(),QJsonArray({"saveCopy","cancel"}));
  prompt.close();
 }
};
QTEST_MAIN(EditorWindowTest)
#include "test_editor_window.moc"
