// The editor's Copy text (#1428): what recognition returns can never carry a
// word or code that a Redact mark covers, and a result for an old recognition
// revision is never accepted. EditorTextRecognition runs a fake in place of
// the putgd-ocr helper, on its real worker thread.
#include "fixtures/Waits.h"
#include "editor/EditorCommands.h"
#include "ui/AccountName.h"
#include "ui/EditorWindow.h"
#include "ui/QuickRedactRunner.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QTest>
#include <QThread>
#include <atomic>
#include <QSemaphore>
#include <QScopeGuard>
#include <QScrollArea>
using namespace putgd;
namespace {
using editor::Shape;
// A rendered terminal page, as a helper would read it: an email address (every
// build matches it), the account's own login in a prompt and a home path, and a
// hostname from a saved list.
QList<TextWord> terminal(const QString& login) {
 return {{"jane@example.test",QRect(10,10,150,20),95},{login+"@d69:~$",QRect(10,40,140,20),95},{"/home/"+login+"/project",QRect(10,70,200,20),95},{"build-host-7",QRect(10,100,110,20),95},{"JIRA-4821",QRect(10,130,90,20),95}};
}
// What a helper would read in a 400 x 200 capture: a public word, a secret
// word and a QR code. The fake returns them whatever the pixels say, as a code
// that still decodes through its error correction would.
TextResult found() {
 TextResult result;result.text="public secret";result.lineTops={10};
 result.words={{"public",QRect(10,10,60,20),95},{"secret",QRect(200,10,60,20),95}};result.candidates=result.words;
 TextCode code;code.format="QRCode";code.text="https://example.com/secret";code.length=code.text.size();code.quad={QPoint(300,100),QPoint(340,100),QPoint(340,140),QPoint(300,140)};
 result.codes={code};return result;
}
QImage capture() {QImage image(400,200,QImage::Format_ARGB32);image.fill(Qt::white);return image;}
Shape redaction(const QRect& rect) {Shape shape;shape.kind=Shape::Kind::Redact;shape.rect=rect;return shape;}
bool done(const EditorTextRecognition& text) {return text.state()=="completed";}
// Nothing the result may show, copy or return mentions the covered word or code.
void verifyCovered(EditorTextRecognition& text) {
 text.layer().selectAll();
 const auto inspected=QString::fromUtf8(QJsonDocument(text.inspect()).toJson());
 for(const auto& visible:{text.layer().selectedText(),text.allText(),inspected})QVERIFY2(!visible.contains("secret"),qPrintable(visible));
 for(const auto& word:text.candidates())QVERIFY(word.text!="secret");
 QVERIFY(text.layer().codes().isEmpty());
 QVERIFY(text.layer().selectedText().contains("public"));
}
}
class EditorTextTest final:public QObject {
 Q_OBJECT
private slots:
 // User patterns run in the built putgd-ui --match-patterns (#1618 round 3).
 void initTestCase() {ui::setQuickRedactMatcherProgram(QStringLiteral(PUTGD_UI_BINARY));}
 void quickRedactCannotChangeSubmittedDocument() {
  QSemaphore gate;std::atomic_bool started=false;
  editor::EditDocument doc(capture());EditorWindow window(doc);
  window.text().setRunner([&](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){
   started=true;gate.acquire();auto result=found();result.candidates={{"jane@example.test",QRect(10,10,100,20),95}};return result;
  });
  const auto release=qScopeGuard([&]{gate.release();});
  Error error;bool answered=false;
  window.quickRedact({"email"},[&](Error e,QJsonObject){error=e;answered=true;});
  PUTGD_TRY_VERIFY(started.load());window.setBusy("Preparing upload…");
  gate.release();PUTGD_TRY_VERIFY(answered);
  QCOMPARE(error.code,QString("editor_finalizing"));QVERIFY(doc.shapes().isEmpty());
 }
 // Runs Quick redact on the terminal page in `window` and returns its answer.
 // #1618: name and list get the account, the saved list and the agent's terms and patterns.
 static QJsonObject run(EditorWindow& window,const QStringList& categories,QStringList terms={},QStringList patterns={}) {
  Error error;QJsonObject result;bool answered=false;
  window.quickRedact(categories,[&](Error e,QJsonObject r){error=e;result=r;answered=true;},terms,patterns);
  // A failed wait or a refusal fails the test and answers with nothing.
  if(!QTest::qVerify(putgd::test::waitFor([&]{return answered;}),"answered","Quick redact did not answer",__FILE__,__LINE__))return {};
  if(!QTest::qVerify(!error,"!error",qPrintable(error.code+": "+error.message),__FILE__,__LINE__))return {};
  return result;
 }
 static void useTerminal(EditorWindow& window) {
  const auto login=ui::currentAccount().login;
  window.text().setRunner([login](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){auto result=found();result.candidates=terminal(login.isEmpty()?QStringLiteral("someone"):login);return result;});
 }
 // Each mark Quick redact adds names the category that suggested it, never the
 // text; moving or resizing, and an agent's update, keep it; a mark drawn by
 // hand has none; and an agent's add cannot set it.
 void suggestedMarkCarriesItsCategory() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  const auto hand=doc.add(redaction(QRect(300,150,30,30)));
  const auto result=run(window,{"email"});
  QCOMPARE(result["created"].toArray().size(),1);QCOMPARE(result["counts"].toObject()["email"].toInt(),1);
  const auto id=quint64(result["created"].toArray().first().toDouble());
  QCOMPARE(doc.find(id)->suggested,QString("email"));QVERIFY(doc.find(hand)->suggested.isEmpty());
  // Nothing of the matched text is kept on the shape.
  const auto kept=QString::fromUtf8(QJsonDocument(editor::Commands::state(doc)).toJson());QVERIFY(!kept.contains("jane"));QVERIFY(!kept.contains("example.test"));
  // editor.inspect: the category on the suggested mark, no field on the hand-drawn one.
  for(const auto& value:editor::Commands::state(doc)["shapes"].toArray()){const auto shape=value.toObject();
   if(quint64(shape["id"].toDouble())==id)QCOMPARE(shape["suggested"].toString(),QString("email"));else QVERIFY(!shape.contains("suggested"));}
  // Moved and resized by hand: the tag stays, so does the box it was suggested at.
  auto moved=*doc.find(id);const auto at=moved.suggestedAt;moved.rect=QRect(40,120,90,30);QVERIFY(doc.replace(moved));
  QCOMPARE(doc.find(id)->suggested,QString("email"));QCOMPARE(doc.find(id)->suggestedAt,at);
  // An agent's update keeps it; an add cannot set it, and neither can an update.
  QJsonArray created;QString code,message;
  QVERIFY(editor::Commands::apply(doc,QJsonArray{QJsonObject{{"op","update"},{"shapeId",double(id)},{"shape",QJsonObject{{"rect",QJsonArray{50,130,80,25}}}}}},created,code,message));
  QCOMPARE(doc.find(id)->suggested,QString("email"));QCOMPARE(doc.find(id)->rect,QRect(50,130,80,25));
  QVERIFY(!editor::Commands::apply(doc,QJsonArray{QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","redact"},{"rect",QJsonArray{0,0,10,10}},{"suggested","email"}}}}},created,code,message));
  QCOMPARE(code,QString("edit_command_invalid"));
  QVERIFY(!editor::Commands::apply(doc,QJsonArray{QJsonObject{{"op","update"},{"shapeId",double(hand)},{"shape",QJsonObject{{"suggested","name"}}}}},created,code,message));
  QVERIFY(doc.find(hand)->suggested.isEmpty());
  // An agent's add draws a plain mark.
  QVERIFY(editor::Commands::apply(doc,QJsonArray{QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","redact"},{"rect",QJsonArray{0,0,10,10}}}}}},created,code,message));
  QVERIFY(doc.find(quint64(created.first().toDouble()))->suggested.isEmpty());
 }
 // Deleting a suggested mark and running Quick redact again does not add it
 // back; undoing the delete brings the mark back; undoing the whole run and
 // running again adds it as new.
 void deletedSuggestionIsNotAddedBack() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  const auto first=run(window,{"email"});QCOMPARE(doc.shapes().size(),1);
  const auto id=quint64(first["created"].toArray().first().toDouble());const auto at=doc.find(id)->suggestedAt;
  // Even after it was moved: the memory is by where it was suggested.
  auto moved=*doc.find(id);moved.rect=moved.rect.translated(0,60);QVERIFY(doc.replace(moved));
  QVERIFY(doc.remove(id));QVERIFY(doc.shapes().isEmpty());QVERIFY(doc.dismissed(at,"email"));
  const auto again=run(window,{"email"});
  QCOMPARE(again["created"].toArray().size(),0);QCOMPARE(again["counts"].toObject()["email"].toInt(),0);QVERIFY(doc.shapes().isEmpty());
  // Undoing the delete: the mark is back and is no longer remembered as deleted.
  QVERIFY(doc.undo());QCOMPARE(doc.shapes().size(),1);QCOMPARE(doc.shapes().first().suggested,QString("email"));QVERIFY(!doc.dismissed(at,"email"));
  // Undoing the whole run is not a delete: the next run adds it again.
  QVERIFY(doc.undo());QVERIFY(doc.undo());QVERIFY(doc.shapes().isEmpty());QVERIFY(!doc.dismissed(at,"email"));
  const auto third=run(window,{"email"});QCOMPARE(third["created"].toArray().size(),1);
 }
 // #1941: a decoded QR code holding a 2FA enrolment or a Wi-Fi password is covered with Keys and tokens: one
 // suggested mark over the whole symbol and a fifth of its side around it. The answer names the code's kind,
 // never its content, and nothing the document keeps holds it; a code that holds no secret stays visible,
 // and so does every code when Keys and tokens is not chosen.
 void secretCodesAreCoveredWithKeys() {
  const auto seed=QString("JBSWY3DP")+"EHPK3PXP";
  editor::EditDocument doc(capture());EditorWindow window(doc);
  window.text().setRunner([seed](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){
   auto result=found();
   TextCode otp;otp.format="QRCode";otp.text="otpauth://totp/Example:alice?secret="+seed;otp.length=otp.text.size();otp.quad={QPoint(300,100),QPoint(350,100),QPoint(350,150),QPoint(300,150)};
   TextCode menu;menu.format="QRCode";menu.text="https://example.com/menu";menu.length=menu.text.size();menu.quad={QPoint(20,120),QPoint(60,120),QPoint(60,160),QPoint(20,160)};
   result.codes={otp,menu};result.candidates={};return result;
  });
  const auto none=run(window,{"email"});QCOMPARE(none["created"].toArray().size(),0);QVERIFY(!none.contains("codes"));
  // editor.inspect lists the secret code by kind alone; the menu code keeps its text.
  {const auto inspected=window.text().inspect();const auto json=QJsonDocument(inspected).toJson();
   QVERIFY2(!json.contains(seed.toLatin1())&&!json.contains("otpauth"),json.constData());QVERIFY(json.contains("https://example.com/menu"));
   bool withheld=false;for(const auto& code:inspected["codes"].toArray())withheld=withheld||(code.toObject()["withheld"].toString()=="otp"&&!code.toObject().contains("text"));
   QVERIFY(withheld);
   // An agent's copy carries the code by its kind; a person's Copy all text keeps it. An agent's copyCode of it is refused.
   QVERIFY(!window.text().allText(true).contains(seed));QVERIFY(window.text().allText(true).contains("[2FA QR code withheld]"));
   QVERIFY(window.text().allText(false).contains(seed));
   int secretIndex=-1;for(int i=0;i<window.text().layer().codes().size();++i)if(!window.text().layer().codes().at(i).secret.isEmpty())secretIndex=i;
   QVERIFY(secretIndex>=0);Error refused;bool answered=false;
   window.copyCode(secretIndex,[&](Error e,QJsonObject){refused=e;answered=true;},true);
   QVERIFY(answered);QCOMPARE(refused.code,QString("code_withheld"));}
  const auto result=run(window,{"key"});
  QCOMPARE(result["created"].toArray().size(),1);QCOMPARE(result["counts"].toObject()["key"].toInt(),1);QCOMPARE(result["codes"].toObject(),(QJsonObject{{"otp",1}}));
  const auto* mark=doc.find(quint64(result["created"].toArray().first().toDouble()));QVERIFY(mark);
  QCOMPARE(mark->kind,Shape::Kind::Redact);QCOMPARE(mark->suggested,QString("key"));
  // The symbol (300..349 x 100..149) with 10 px around it, clamped to the image.
  QVERIFY(mark->rect.contains(QRect(290,90,70,70)));
  for(const auto& text:{QString::fromUtf8(QJsonDocument(result).toJson()),QString::fromUtf8(QJsonDocument(editor::Commands::state(doc)).toJson()),window.findChild<QLabel*>("quickRedactResult")->text()})
   QVERIFY2(!text.contains(seed)&&!text.contains("otpauth"),qPrintable(text));
  // Deleted, it is not suggested again.
  QVERIFY(doc.remove(mark->id));
  const auto again=run(window,{"key"});QCOMPARE(again["created"].toArray().size(),0);
 }
 // #3777: contact (vCard, MECARD, mailto:, tel:) and payment (SEPA GiroCode) QR codes are covered
 // when the matching category is selected, while ordinary URL and open Wi-Fi QR codes stay readable.
 // Pre-upload redact-before-warn (`first`) covers a matched QR once without also warning under another kind.
 void contactAndPaymentCodesAreCoveredBySelectedCategory() {
  const QString vcard=QStringLiteral("BEGIN:VCARD\nVERSION:3.0\nFN:Maren Lindqvist\nTEL:+14155550192\nEMAIL:maren.lindqvist@northwind.example\nEND:VCARD");
  const QString giro=QStringLiteral("BCD\n002\n1\nSCT\nCOBADEFFXXX\nLukas Weber\nDE89370400440532013000\nEUR42.50");
  const QString menu=QStringLiteral("https://example.com/menu");
  const QString openWifi=QStringLiteral("WIFI:T:nopass;S:Cafe;P:;;");
  auto setup=[&](EditorWindow& window){
   window.text().setRunner([=](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){
    auto result=found();
    auto makeCode=[](const QString& text,int x,int y){
     TextCode c;c.format="QRCode";c.text=text;c.length=text.size();
     c.quad={QPoint(x,y),QPoint(x+50,y),QPoint(x+50,y+50),QPoint(x,y+50)};return c;
    };
    result.codes={makeCode(vcard,20,20),makeCode(giro,120,20),makeCode(menu,220,20),makeCode(openWifi,320,20)};
    result.candidates={};return result;
   });
  };
  // Email covers only the vCard QR; GiroCode, menu and open Wi-Fi stay untouched.
  {editor::EditDocument doc(capture());EditorWindow window(doc);setup(window);
   const auto res=run(window,{"email"});
   QCOMPARE(res["created"].toArray().size(),1);
   QCOMPARE(res["counts"].toObject()["email"].toInt(),1);
   QCOMPARE(res["codes"].toObject(),(QJsonObject{{"email",1}}));
   const auto* mark=doc.find(quint64(res["created"].toArray().first().toDouble()));QVERIFY(mark);
   QCOMPARE(mark->suggested,QString("email"));
   QVERIFY(mark->rect.contains(QRect(10,10,70,70)));
   // Payload text never leaks into result or document state.
   for(const auto& blob:{QString::fromUtf8(QJsonDocument(res).toJson()),QString::fromUtf8(QJsonDocument(editor::Commands::state(doc)).toJson())})
    QVERIFY2(!blob.contains("maren.lindqvist")&&!blob.contains("4155550192"),qPrintable(blob));
   // Deleting the suggestion remembers dismissal for email, while phone still suggests it.
   QVERIFY(doc.remove(mark->id));
   QCOMPARE(run(window,{"email"})["created"].toArray().size(),0);
   const auto byPhone=run(window,{"phone"});
   QCOMPARE(byPhone["created"].toArray().size(),1);
   QCOMPARE(byPhone["counts"].toObject()["phone"].toInt(),1);}
  // Card covers only the GiroCode payment QR; vCard, menu and open Wi-Fi stay untouched.
  {editor::EditDocument doc(capture());EditorWindow window(doc);setup(window);
   const auto res=run(window,{"card"});
   QCOMPARE(res["created"].toArray().size(),1);
   QCOMPARE(res["counts"].toObject()["card"].toInt(),1);
   QCOMPARE(res["codes"].toObject(),(QJsonObject{{"payment",1}}));
   const auto* mark=doc.find(quint64(res["created"].toArray().first().toDouble()));QVERIFY(mark);
   QCOMPARE(mark->suggested,QString("card"));
   QVERIFY(mark->rect.contains(QRect(110,10,70,70)));}
  // All categories cover vCard once (email) and GiroCode once (card/payment), leaving menu and open Wi-Fi readable.
  {editor::EditDocument doc(capture());EditorWindow window(doc);setup(window);
   const auto res=run(window,{"email","phone","ip","card","key"});
   QCOMPARE(res["created"].toArray().size(),2);
   QCOMPARE(res["counts"].toObject()["email"].toInt(),1);
   QCOMPARE(res["counts"].toObject()["card"].toInt(),1);
   QCOMPARE(res["counts"].toObject()["phone"].toInt(),0);
   QCOMPARE(res["codes"].toObject(),(QJsonObject{{"email",1},{"payment",1}}));}
  // Redact-before-warn (`first = {"email"}`, `rest = {"phone", "card"}`): vCard is covered once by email
  // and does not also count as a phone warning; GiroCode is warned under card.
  {editor::EditDocument doc(capture());EditorWindow window(doc);setup(window);
   QJsonObject res;Error err;bool done=false;
   window.quickRedact({"email","phone","card"},[&](Error e,QJsonObject r){err=e;res=r;done=true;},{},{},{"email"});
   QVERIFY(QTest::qWaitFor([&]{return done;},5000));QVERIFY(!err);
   QCOMPARE(res["created"].toArray().size(),2);
   QCOMPARE(res["counts"].toObject()["email"].toInt(),1);
   QCOMPARE(res["counts"].toObject()["phone"].toInt(),0);
   QCOMPARE(res["counts"].toObject()["card"].toInt(),1);
   QCOMPARE(res["codes"].toObject(),(QJsonObject{{"email",1},{"payment",1}}));}
 }
 // Lab finding F1: a later run reads the page with the other marks blacked out, so the
 // recognized boxes move a few pixels and shrink a little. A deleted suggestion is still
 // skipped then, and it is the same only for the same category.
 void deletedSuggestionIsSkippedWhenTheNextRunsBoxMoves_data() {
  QTest::addColumn<QRect>("second");
  QTest::newRow("shifted 1 px")<<QRect(11,11,150,20);
  QTest::newRow("shifted 2 px and 1 px, a little shorter")<<QRect(12,11,148,17);
  QTest::newRow("shifted 5 px, shorter and narrower")<<QRect(15,15,144,16);
  QTest::newRow("shifted up and left")<<QRect(6,7,150,20);
 }
 void deletedSuggestionIsSkippedWhenTheNextRunsBoxMoves() {
  QFETCH(QRect,second);
  editor::EditDocument doc(capture());EditorWindow window(doc);
  std::atomic_int reads{0};
  window.text().setRunner([&](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){
   auto result=found();result.candidates={{"jane@example.test",reads.fetch_add(1)==0?QRect(10,10,150,20):second,95}};return result;
  });
  const auto first=run(window,{"email"});QCOMPARE(doc.shapes().size(),1);
  const auto id=quint64(first["created"].toArray().first().toDouble());const auto firstBox=doc.find(id)->rect,at=doc.find(id)->suggestedAt;
  QVERIFY(doc.remove(id));
  const auto again=run(window,{"email"});
  QVERIFY2(reads.load()>=2,"the second run read the page again");
  QCOMPARE(again["created"].toArray().size(),0);QCOMPARE(again["counts"].toObject()["email"].toInt(),0);QVERIFY(doc.shapes().isEmpty());
  // Undo of the delete brings the deleted mark itself back, not a new one.
  QVERIFY(doc.undo());QCOMPARE(doc.shapes().size(),1);QCOMPARE(doc.shapes().first().id,id);QCOMPARE(doc.shapes().first().rect,firstBox);
  QVERIFY(doc.redo());QVERIFY(doc.shapes().isEmpty());QVERIFY(doc.dismissed(at,"email"));
 }
 // What counts as the same suggestion: the same category, and boxes that overlap by at least half their union.
 void dismissalMatchesByCategoryAndOverlap() {
  editor::EditDocument doc(capture());
  Shape mark=redaction(QRect(100,100,200,40));mark.suggested="email";mark.suggestedAt=mark.rect;
  const auto id=doc.add(mark);QVERIFY(doc.remove(id));
  QVERIFY(doc.dismissed(QRect(100,100,200,40),"email"));
  QVERIFY(doc.dismissed(QRect(103,101,196,34),"email"));
  QVERIFY(!doc.dismissed(QRect(103,101,196,34),"name")); // another category is another suggestion
  QVERIFY(!doc.dismissed(QRect(100,100,90,40),"email")); // a different, shorter match inside the line
  QVERIFY(!doc.dismissed(QRect(100,150,200,40),"email")); // the next line
  QVERIFY(!doc.dismissed(QRect(400,100,200,40),"email"));
 }
 // "Remove suggestions" takes back every suggestion still there as one undo
 // step, leaves marks drawn by hand alone, and does not count as deleting.
 void removeSuggestionsKeepsHandMarks() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  const auto hand=doc.add(redaction(QRect(300,150,30,30)));
  const auto first=run(window,{"email","name","list"},{"build-host-7"});
  const auto added=first["created"].toArray().size();QVERIFY(added>=1);QCOMPARE(doc.shapes().size(),1+added);
  QCOMPARE(window.removeSuggestions(),added);
  QCOMPARE(doc.shapes().size(),1);QCOMPARE(doc.shapes().first().id,hand);
  QCOMPARE(window.removeSuggestions(),0);
  // One undo step brings every suggestion back.
  QVERIFY(doc.undo());QCOMPARE(doc.shapes().size(),1+added);
  QVERIFY(doc.redo());QCOMPARE(doc.shapes().size(),1);
  // Not remembered as deleted: running again suggests them again.
  QCOMPARE(run(window,{"email"})["created"].toArray().size(),1);
 }
 // The two new categories reach the matcher with the account, the saved list
 // and an agent's terms and patterns, and answer with a count for each.
 void nameAndListAnswerWithCounts() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  window.setRedactList({"build-host-7"},{});
  // The runner reads the account on its worker (round 1, M9): the login is
  // found in the prompt and in the home path. A login under 3 characters
  // builds no form of its own (decision 3), so it finds nothing.
  const auto login=ui::currentAccount().login;
  const auto result=run(window,{"name","list"});
  const auto counts=result["counts"].toObject();
  QCOMPARE(counts["name"].toInt(),login.size()>=3?2:0);
  QCOMPARE(counts["list"].toInt(),1); // build-host-7, from the saved list
  for(const auto& shape:doc.shapes())QVERIFY(shape.suggested=="name"||shape.suggested=="list");
  // Words under a mark Quick redact already added are not read again, so a second run finds nothing new.
  QCOMPARE(run(window,{"name","list"})["created"].toArray().size(),0);
  // An agent's terms and patterns add to the saved list for that run only (a fresh edit, with the saved list in).
  editor::EditDocument other(capture());EditorWindow second(other);useTerminal(second);second.setRedactList({"build-host-7"},{});
  const auto agent=run(second,{"list"},{"extra-term","jane"},{"\\bJIRA-\\d+\\b"});
  QCOMPARE(agent["counts"].toObject()["list"].toInt(),3); // build-host-7, jane (in jane@example.test), JIRA-4821
  QVERIFY(!agent.contains("skippedPatterns"));
  QCOMPARE(second.removeSuggestions(),3);
  // Nothing agent-given stays: the next run sees only the saved list.
  QCOMPARE(run(second,{"list"})["counts"].toObject()["list"].toInt(),1);
  // list without anything saved or given finds nothing and is not an error.
  editor::EditDocument bare(capture());EditorWindow third(bare);useTerminal(third);
  QCOMPARE(run(third,{"list"})["created"].toArray().size(),0);
 }
 // redactText's own checks (#1618): 1 to 7 categories, optional terms and
 // patterns that follow Settings' rules and need list, errors by position.
 void redactTextChecksCategoriesTermsAndPatterns() {
  const auto check=[](const QJsonObject& entry,QStringList* categories=nullptr,QStringList* terms=nullptr,QStringList* patterns=nullptr){
   QStringList c,t,p;QString code,message;
   const bool ok=EditorWindow::parseRedactText(entry,c,t,p,code,message);
   if(categories)*categories=c;if(terms)*terms=t;if(patterns)*patterns=p;
   return ok?QString("ok"):code+": "+message;
  };
  const QJsonObject op{{"op","redactText"}};
  const auto with=[&](const QJsonObject& extra){auto entry=op;for(auto it=extra.begin();it!=extra.end();++it)entry[it.key()]=it.value();return entry;};
  QStringList categories,terms,patterns;
  QCOMPARE(check(with({{"categories",QJsonArray{"email","phone","ip","card","key","name","list"}}}),&categories),QString("ok"));QCOMPARE(categories.size(),7);
  QCOMPARE(check(with({{"categories",QJsonArray{"name"}}})),QString("ok"));
  QCOMPARE(check(with({{"categories",QJsonArray{"list"}},{"terms",QJsonArray{"Project Aurora","acme"}},{"patterns",QJsonArray{"\\bJIRA-\\d+\\b"}}}),&categories,&terms,&patterns),QString("ok"));
  QCOMPARE(terms,(QStringList{"Project Aurora","acme"}));QCOMPARE(patterns,(QStringList{"\\bJIRA-\\d+\\b"}));
  // Refused: the old limit's text is gone, and each says what to send.
  const auto refused=[&](const QJsonObject& entry,const QString& needle){const auto text=check(entry);QTest::qVerify(text.startsWith("edit_command_invalid: ")&&text.contains(needle),"refused",qPrintable(text),__FILE__,__LINE__);return text;};
  refused(with({{"categories",QJsonArray{}}}),"1 to 7");
  refused(with({{"categories",QJsonArray{"email","phone","ip","card","key","name","list","email"}}}),"1 to 7");
  refused(with({{"categories",QJsonArray{"username"}}}),"name and list");
  refused(with({{"categories",QJsonArray{"email","email"}}}),"1 to 7");
  refused(with({{"categories",QJsonArray{"list"}},{"extra",1}}),"terms and patterns");
  refused(with({{"categories",QJsonArray{"email"}},{"terms",QJsonArray{"x"}}}),"need the list category");
  refused(with({{"categories",QJsonArray{"email"}},{"patterns",QJsonArray{"x"}}}),"need the list category");
  refused(with({{"categories",QJsonArray{"list"}},{"terms",QJsonArray{}}}),"terms are 1 to 200");
  refused(with({{"categories",QJsonArray{"list"}},{"terms","word"}}),"terms are 1 to 200");
  refused(with({{"categories",QJsonArray{"list"}},{"patterns",QJsonArray{}}}),"patterns are 1 to 50");
  QJsonArray many;for(int i=0;i<201;++i)many.append("w"+QString::number(i));
  refused(with({{"categories",QJsonArray{"list"}},{"terms",many}}),"terms are 1 to 200");
  QJsonArray patternsMany;for(int i=0;i<51;++i)patternsMany.append("p"+QString::number(i));
  refused(with({{"categories",QJsonArray{"list"}},{"patterns",patternsMany}}),"patterns are 1 to 50");
  refused(with({{"categories",QJsonArray{"list"}},{"terms",QJsonArray{3}}}),"entry 0");
  // CodeRabbit 4613753597: a pattern is not trimmed when it runs, so its 500 code points are counted as written.
  QCOMPARE(check(with({{"categories",QJsonArray{"list"}},{"patterns",QJsonArray{QString(500,'x')}}})),QString("ok"));
  refused(with({{"categories",QJsonArray{"list"}},{"patterns",QJsonArray{QString(500,' ')+"x"}}}),"entry 0");
  // A term with a line break is refused by position, and its text is in no message.
  const auto term=refused(with({{"categories",QJsonArray{"list"}},{"terms",QJsonArray{"fine","Synthetic-Term-Not-Real\nsecond"}}}),"entry 1");
  QVERIFY(!term.contains("Synthetic-Term"));
  // A pattern that does not compile, or matches empty text, fails the whole command
  // naming its index and never its text.
  for(const auto& bad:{QString("(Synthetic-Pattern-Not-Real"),QString("["),QString("a*")}){
   const auto text=refused(with({{"categories",QJsonArray{"list"}},{"patterns",QJsonArray{"\\bok\\b",bad}}}),"entry 1");
   QVERIFY2(!text.contains("Synthetic-Pattern"),qPrintable(text));
  }
 }
 // Round 1 (U2): the list alone with nothing saved and nothing given answers at once with
 // created [] and a list count of 0, and starts no recognition, so it cannot fail without OCR.
 void emptyListAloneNeedsNoRecognition() {
  editor::EditDocument doc(capture());EditorWindow window(doc);
  std::atomic_bool started=false;
  window.text().setRunner([&](const QImage&,const textjob::Options&,Error& error,TextJob::Cancel){started=true;error={"engine_unavailable","No OCR here",{}};return TextResult{};});
  Error error{"pending","",{}};QJsonObject result;
  window.quickRedact({"list"},[&](Error e,QJsonObject r){error=e;result=r;});
  QVERIFY(!error);QCOMPARE(result["created"].toArray().size(),0);QCOMPARE(result["counts"].toObject(),(QJsonObject{{"list",0}}));
  PUTGD_VERIFY_STEADY(!started.load(),150);QVERIFY(doc.shapes().isEmpty());
  // With something to find, or another category, recognition is needed and its failure is reported.
  error={"pending","",{}};window.quickRedact({"list"},[&](Error e,QJsonObject){error=e;},{"build-host-7"});
  PUTGD_TRY_VERIFY(error.code!="pending");QCOMPARE(error.code,QString("engine_unavailable"));
 }
 // Round 1 (U5): a Redact mark added and then undone while matching runs is a new revision of
 // the image, even though the pixels read are the same again, so the result is not applied.
 void changeThenUndoWhileMatchingMakesTheResultStale() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  Error error{"pending","",{}};QJsonObject result;
  window.quickRedact({"email"},[&](Error e,QJsonObject r){error=e;result=r;});
  // Right after the recognition callback that starts the matching, in the same turn: the change and its undo.
  window.text().whenRecognized([&](Error){doc.add(redaction(QRect(300,150,30,30)));window.documentEdited();QVERIFY(doc.undo());window.documentEdited();});
  PUTGD_TRY_VERIFY(error.code!="pending");
  QCOMPARE(error.code,QString("edit_stale"));QVERIFY(doc.shapes().isEmpty());
 }
 // Round 1 (U1): a result that arrives while a mark is being dragged waits for the drag to end;
 // it is then its own undo step, so one Undo removes the suggestions and a second the drag.
 void resultDuringADragIsItsOwnUndoStep() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  Shape arrow;arrow.kind=Shape::Kind::Arrow;arrow.from=QPoint(300,100);arrow.to=QPoint(350,150);const auto id=doc.add(arrow);
  Error error{"pending","",{}};QJsonObject result;
  window.quickRedact({"email"},[&](Error e,QJsonObject r){error=e;result=r;});
  // The drag starts right after the matching does, so the result arrives in the middle of it (a drag cannot start Quick redact: round 3, U13).
  window.text().whenRecognized([&](Error){doc.beginGesture();auto moved=*doc.find(id);moved.from=QPoint(310,110);moved.to=QPoint(360,160);doc.preview(moved);});
  PUTGD_COMPARE_STEADY(error.code,QString("pending"),400);
  QCOMPARE(doc.shapes().size(),1); // nothing joined the drag
  doc.commitGesture();
  PUTGD_TRY_VERIFY(error.code!="pending");QVERIFY(!error);QCOMPARE(doc.shapes().size(),2);
  QVERIFY(doc.undo());QCOMPARE(doc.shapes().size(),1);QCOMPARE(doc.find(id)->from,QPoint(310,110)); // the suggestions only
  QVERIFY(doc.undo());QCOMPARE(doc.find(id)->from,QPoint(300,100)); // then the drag
 }
 // Round 1 (U9): an agent removes the suggestions through editor.view, as one undo step, and
 // is told when there are none.
 void agentRemovesSuggestionsThroughTheView() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  const auto hand=doc.add(redaction(QRect(300,150,30,30)));
  QString code,message;
  window.viewCommand({{"action","removeSuggestions"}},code,message);
  QCOMPARE(code,QString("edit_shape_missing"));
  QCOMPARE(run(window,{"email"})["created"].toArray().size(),1);
  code.clear();window.viewCommand({{"action","removeSuggestions"}},code,message);
  QVERIFY2(code.isEmpty(),qPrintable(code+": "+message));QCOMPARE(doc.shapes().size(),1);QCOMPARE(doc.shapes().first().id,hand);
  QVERIFY(doc.undo());QCOMPARE(doc.shapes().size(),2);
  window.viewCommand({{"action","removeSuggestions"},{"shapeId",1}},code,message);QCOMPARE(code,QString("invalid_request"));
 }
 // Round 2 (U9): removeSuggestions while a mark is being dragged is refused, so it cannot join the drag's
 // undo step or be undone by cancelling the drag after the agent was told it worked.
 void removeSuggestionsDuringADragIsRefused() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  QCOMPARE(run(window,{"email"})["created"].toArray().size(),1);
  const auto before=doc.shapes();
  doc.beginGesture();
  QString code,message;window.viewCommand({{"action","removeSuggestions"}},code,message);
  QCOMPARE(code,QString("editor_busy"));QCOMPARE(doc.shapes(),before);
  doc.cancelGesture();
  code.clear();window.viewCommand({{"action","removeSuggestions"}},code,message);
  QVERIFY2(code.isEmpty(),qPrintable(code+": "+message));QVERIFY(doc.shapes().isEmpty());
 }
 // Round 2 (U11): a deleted suggestion is remembered by the recognized words' own boxes, not the padded mark.
 // The padded marks of two neighbouring one-character words overlap by more than half; the words do not.
 void deletingOneWordsSuggestionDoesNotHideItsNeighbours() {
  editor::EditDocument doc(capture());EditorWindow window(doc);
  window.text().setRunner([](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){auto result=found();result.candidates={{"x",QRect(100,60,10,20),95},{"y",QRect(111,60,10,20),95}};return result;});
  const auto first=run(window,{"list"},{"x"});
  QCOMPARE(first["created"].toArray().size(),1);
  const auto id=quint64(first["created"].toArray().first().toDouble());
  QCOMPARE(doc.find(id)->suggestedAt,QRect(100,60,10,20)); // the word's own box
  QVERIFY(doc.remove(id));
  const auto neighbour=run(window,{"list"},{"y"});
  QCOMPARE(neighbour["created"].toArray().size(),1);
  // And the deleted one is still skipped.
  QCOMPARE(run(window,{"list"},{"x"})["created"].toArray().size(),0);
 }
 // Round 3 (U11): on a wrapped match each line's mark carries its own word box. The padded marks of
 // these two lines overlap each other's word boxes, so pairing by overlap gave both the same box.
 void wrappedMatchMarksEachKeepTheirOwnWordBox() {
  editor::EditDocument doc(capture());EditorWindow window(doc);
  window.text().setRunner([](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){auto result=found();result.candidates={{"jane.doe@",QRect(100,60,5,20),95},{"example.com",QRect(96,71,15,20),95}};result.lineTops={60,71};return result;});
  const auto first=run(window,{"email"});
  const auto created=first["created"].toArray();
  QCOMPARE(created.size(),2);QCOMPARE(first["counts"].toObject()["email"].toInt(),1);
  const auto upper=*doc.find(quint64(created.at(0).toDouble())),lower=*doc.find(quint64(created.at(1).toDouble()));
  QCOMPARE(upper.suggestedAt,QRect(100,60,5,20));QCOMPARE(lower.suggestedAt,QRect(96,71,15,20));
  // Deleting the first line's mark dismisses that line's box and not the other's.
  QVERIFY(doc.remove(upper.id));
  QVERIFY(doc.dismissed(QRect(100,60,5,20),"email"));QVERIFY(!doc.dismissed(QRect(96,71,15,20),"email"));
 }
 // CodeRabbit 4610684289: a drag that outlasts the wait ends it, and no marks are added late.
 void resultWaitingForADragGivesUpAtItsDeadline() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);window.setQuickRedactGestureWaitMs(200);
  Shape arrow;arrow.kind=Shape::Kind::Arrow;arrow.from=QPoint(300,100);arrow.to=QPoint(350,150);const auto id=doc.add(arrow);
  Error error{"pending","",{}};
  window.quickRedact({"email"},[&](Error e,QJsonObject){error=e;});
  window.text().whenRecognized([&](Error){doc.beginGesture();auto moved=*doc.find(id);moved.from=QPoint(310,110);doc.preview(moved);});
  PUTGD_TRY_VERIFY(error.code!="pending");
  QCOMPARE(error.code,QString("editor_busy"));
  doc.commitGesture();
  PUTGD_COMPARE_STEADY(doc.shapes().size(),1,300); // nothing was added after the drag ended
  // Quick redact is free to run again.
  QCOMPARE(run(window,{"email"})["created"].toArray().size(),1);
 }
 // #2880: reading or matching that stopped at its limit is said, with marks or without, and to an agent too.
 void quickRedactSaysThatItStoppedEarly_data() {
  QTest::addColumn<QString>("cut");QTest::addColumn<QString>("kind");QTest::addColumn<QString>("first");
  const auto added=QStringLiteral("Added 1 suggested redaction"),none=QStringLiteral("No matches found in the part that was checked.");
  QTest::newRow("reading stopped, something found")<<"truncated"<<"email"<<added;
  QTest::newRow("reading stopped, nothing found")<<"truncated"<<"card"<<none;
  QTest::newRow("matching stopped, nothing found")<<"unfinished"<<"name"<<none;
  QTest::newRow("whole picture, something found")<<QString()<<"email"<<added;
  QTest::newRow("whole picture, nothing found")<<QString()<<"card"<<"No matches found. Check the image manually.";
 }
 void quickRedactSaysThatItStoppedEarly() {
  QFETCH(QString,cut);QFETCH(QString,kind);QFETCH(QString,first);
  editor::EditDocument doc(capture());EditorWindow window(doc);
  window.text().setRunner([cut](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){
   auto result=found();result.candidates=terminal(QStringLiteral("someone"));result.truncated=cut=="truncated";
   return result;});
  // Matching waits for an account lookup that is held until the test ends, so its answer is due first.
  const auto release=std::make_shared<std::atomic_bool>(false);
  const auto restore=qScopeGuard([release]{
   *release=true;
   const bool stopped=ui::stopQuickRedactWorkers(QDeadlineTimer(test::scaled(5000))),idle=test::waitFor([]{return !ui::quickRedactAccountLookupRunning();});
   ui::setQuickRedactAccountLookup({});
   if(!stopped||!idle)QTest::qFail("the held lookup or a worker did not end",__FILE__,__LINE__);
  });
  if(cut=="unfinished"){
   ui::setQuickRedactAccountLookup([release](const std::function<bool()>&){while(!release->load())QThread::msleep(5);return ui::Account{QStringLiteral("someone"),{}};});
   window.setQuickRedactBudgetMs(-ui::quickRedactGraceMs);
  }
  const auto result=run(window,{kind});
  auto* label=window.findChild<QLabel*>("quickRedactResult");const auto text=label->text();
  const auto warning=QStringLiteral("Quick redact stopped before checking every line. Check the whole picture by hand.");
  QCOMPARE(text,cut.isEmpty()?first:first+"\n"+warning);
  QCOMPARE(result["truncated"].toBool(),cut=="truncated");QCOMPARE(result["unfinished"].toBool(),cut=="unfinished");
  // The lines wrap inside the options panel, also in the smallest window.
  window.selectTool(editor::Tool::Redact);window.resize(window.minimumSizeHint());window.show();
  QVERIFY(putgd::test::waitForWindowExposed(&window));
  QVERIFY(label->wordWrap());
  const auto* view=window.findChild<QScrollArea*>("editorPropertiesScroll")->viewport();
  const auto left=[&]{return label->mapTo(view,QPoint(0,0)).x();};
  PUTGD_TRY_VERIFY2(label->isVisible()&&label->width()>0&&label->height()>=label->heightForWidth(label->width())&&left()>=0&&left()+label->width()<=view->width(),
   qPrintable(QStringLiteral("%1+%2 in %3, %4 high").arg(left()).arg(label->width()).arg(view->width()).arg(label->height())));
 }
 // CodeRabbit 4613753607: a pattern the matcher could not run is not reported as having taken too long.
 void aPatternThatDidNotFinishIsReportedNeutrally() {
  editor::EditDocument doc(capture());EditorWindow window(doc);useTerminal(window);
  const auto result=run(window,{"list"},{},{"(unclosed"});
  QCOMPARE(result["skippedPatterns"].toArray(),QJsonArray{0});
  const auto text=window.findChild<QLabel*>("quickRedactResult")->text();
  QVERIFY2(text.contains("Pattern 1 didn't finish and was skipped."),qPrintable(text));
  QVERIFY(!text.contains("took too long"));
 }
 // #3025: Copy all text gives what Copy text from region gives for the same picture: its order, its blank lines and
 // its joins. Selecting follows the same order.
 void copyAllTextIsTheCopiedText() {
  editor::EditDocument doc(capture());EditorTextRecognition text(doc);TextResult result;
  result.text="left one\nleft two\U0001F44B\n\nright one\nright two";result.lineTops={10,40,10,10,40};result.lineSides={{10,99},{10,120},{200,289},{200,289},{200,289}};
  result.words={{"left",QRect(10,10,40,20),95},{"one",QRect(60,10,40,20),95},{"left",QRect(10,40,40,20),95},{"two",QRect(60,40,40,20),95},{"\U0001F44B",QRect(101,40,20,20),95},
   {"right",QRect(200,10,40,20),95},{"one",QRect(250,10,40,20),95},{"right",QRect(200,40,40,20),95},{"two",QRect(250,40,40,20),95}};
  TextCode code;code.format="QRCode";code.text="https://example.com/menu";code.length=code.text.size();code.quad={QPoint(10,100),QPoint(50,100),QPoint(50,130),QPoint(10,130)};result.codes={code};
  text.setRunner([&result](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){return result;});
  text.start();PUTGD_TRY_VERIFY(done(text));
  QCOMPARE(text.allText(),textjob::copyText(result));
  text.layer().select(1,3);QCOMPARE(text.layer().selectedText(),QString("one\nleft two"));
  // The code stands under the left column (#3026).
  QCOMPARE(text.allText(),QString("left one\nleft two\U0001F44B\nhttps://example.com/menu\n\nright one\nright two"));
  // A mark over one word: it is gone, and the rest keeps the order.
  doc.add(redaction(QRect(55,5,50,28)));text.documentChanged();text.start();PUTGD_TRY_VERIFY(done(text));
  QCOMPARE(text.allText(),QString("left\nleft two \U0001F44B\nhttps://example.com/menu\nright one\nright two"));
  // A mark over the lower line of the left column: the right column still starts a line of its own, beside the left one.
  doc.add(redaction(QRect(5,35,130,30)));text.documentChanged();text.start();PUTGD_TRY_VERIFY(done(text));
  QCOMPARE(text.allText(),QString("left\nright one\nright two\nhttps://example.com/menu"));
  text.layer().selectLine(1);QCOMPARE(text.layer().selectedText(),QString("right one"));
 }
 // The lines a code is placed by move with the crop, like the code itself.
 void copyAllTextPlacesACodeInACroppedPicture() {
  editor::EditDocument doc(capture());QVERIFY(doc.setCrop(QRect(0,50,400,150)));EditorTextRecognition text(doc);TextResult result;
  result.text="above\nbelow";result.lineTops={10,100};result.words={{"above",QRect(10,10,60,20),95},{"below",QRect(10,100,60,20),95}};
  TextCode code;code.format="QRCode";code.text="https://example.com/menu";code.length=code.text.size();code.quad={QPoint(10,50),QPoint(50,50),QPoint(50,90),QPoint(10,90)};result.codes={code};
  text.setRunner([&result](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){return result;});
  text.start();PUTGD_TRY_VERIFY(done(text));
  QCOMPARE(text.allText(),QString("above\nhttps://example.com/menu\nbelow"));
 }
 void wordUnderRedactMarkIsNeverReturned_data() {
  QTest::addColumn<QString>("change");
  QTest::newRow("mark added after recognition")<<"added";
  QTest::newRow("mark moved over the word")<<"moved";
  QTest::newRow("mark restored by redo")<<"redo";
 }
 // The covered word and the code under a mark are dropped from the result,
 // and a result from before the mark is never shown again.
 void wordUnderRedactMarkIsNeverReturned() {
  QFETCH(QString,change);
  editor::EditDocument doc(capture());EditorTextRecognition text(doc);QImage input;
  text.setRunner([&input](const QImage& grey,const textjob::Options&,Error&,TextJob::Cancel){input=grey;return found();});
  quint64 mark=0;
  if(change=="moved")mark=doc.add(redaction(QRect(100,150,20,20)));
  if(change=="redo"){mark=doc.add(redaction(QRect(195,5,140,140)));QVERIFY(doc.undo());}
  text.documentChanged();text.start();PUTGD_TRY_VERIFY(done(text));
  QVERIFY(text.layer().words().size()==2);
  const auto before=text.identity();
  if(change=="added")mark=doc.add(redaction(QRect(195,5,140,140)));
  if(change=="moved"){auto moved=*doc.find(mark);moved.rect=QRect(195,5,140,140);QVERIFY(doc.replace(moved));}
  if(change=="redo")QVERIFY(doc.redo());
  text.documentChanged();
  // The old result is gone at once: nothing to select, copy or inspect.
  QCOMPARE(text.identity(),quint64(0));QVERIFY(text.layer().words().isEmpty());QVERIFY(text.layer().codes().isEmpty());
  text.start();PUTGD_TRY_VERIFY(done(text));
  QVERIFY(text.identity()!=before);
  verifyCovered(text);
  // And the helper never saw the covered pixels: they are black in its input.
  QCOMPARE(qGray(input.pixel(230,20)),0);QCOMPARE(qGray(input.pixel(20,20)),255);
 }
 // A job that ends after a Redact mark changed is discarded with everything it
 // found, and a caller waiting on it hears edit_stale.
 void lateResultForOldRevisionIsRejected() {
  editor::EditDocument doc(capture());EditorTextRecognition text(doc);
  std::atomic_bool release{false},started{false},returned{false};
  text.setRunner([&](const QImage&,const textjob::Options&,Error&,TextJob::Cancel){
   started=true;while(!release.load())QThread::msleep(2);
   returned=true;return found(); // ignores the cancel, as a helper that already finished would
  });
  Error waited{"pending","",{}};text.whenRecognized([&waited](Error error){waited=error;});
  PUTGD_TRY_VERIFY(started.load());
  doc.add(redaction(QRect(300,180,10,10)));text.documentChanged();
  QCOMPARE(waited.code,QString("edit_stale"));
  release=true;PUTGD_TRY_VERIFY(returned.load());
  // The late result arrives and is rejected: nothing is shown or kept.
  PUTGD_COMPARE_STEADY(text.layer().words().size(),qsizetype(0),200);
  QCOMPARE(text.identity(),quint64(0));QVERIFY(text.state()!="completed");QVERIFY(text.candidates().isEmpty());
 }
 // #2364: EditorTextRecognition forwards the selected engine and model directory to
 // every helper invocation (Copy text and Quick redact) and records the engine name.
 void editorRecognitionForwardsPaddleEngineAndModelDirectory() {
  textjob::Options seen;
  editor::EditDocument doc(capture());EditorTextRecognition text(doc);
  text.setEngine(QStringLiteral("paddle"),QStringLiteral("/tmp/synthetic-paddle-model"));
  text.setRunner([&](const QImage&,const textjob::Options& opts,Error&,TextJob::Cancel){
   seen=opts;auto r=found();r.languagesSkipped={QStringLiteral("deu")};return r;
  });
  text.start();PUTGD_TRY_VERIFY(done(text));
  QCOMPARE(seen.engine,QStringLiteral("paddle"));
  QCOMPARE(seen.modelDirectory,QStringLiteral("/tmp/synthetic-paddle-model"));
  QCOMPARE(text.details()["engine"].toObject()["name"].toString(),QStringLiteral("paddle"));
  QCOMPARE(text.languagesSkipped(),QStringList({QStringLiteral("deu")}));

  // Sol S5: Automatic language mode on a non-English desktop locale passes
  // {localeLang, "eng"} so PaddleEngine reports the uncovered locale in
  // languagesSkipped and sensitive checks never report false-clean.
  textjob::Options autoSeen;
  editor::EditDocument doc2(capture());EditorTextRecognition autoText(doc2);
  autoText.setEngine(QStringLiteral("paddle"),QStringLiteral("/tmp/synthetic-paddle-model"));
  autoText.setLocaleForTesting(QStringLiteral("de_DE"));
  autoText.setRunner([&](const QImage&,const textjob::Options& opts,Error&,TextJob::Cancel){
   autoSeen=opts;auto r=found();r.languagesUsed={QStringLiteral("eng")};r.languagesSkipped={QStringLiteral("deu")};return r;
  });
  autoText.start();PUTGD_TRY_VERIFY(done(autoText));
  QCOMPARE(autoSeen.languages,QStringList({QStringLiteral("deu"),QStringLiteral("eng")}));
  QCOMPARE(autoText.languagesSkipped(),QStringList({QStringLiteral("deu")}));

  // Unmapped non-English locale (zu_ZA) must NOT silently collapse to English-only.
  textjob::Options unmappedSeen;
  editor::EditDocument doc3(capture());EditorTextRecognition unmappedText(doc3);
  unmappedText.setEngine(QStringLiteral("paddle"),QStringLiteral("/tmp/synthetic-paddle-model"));
  unmappedText.setLocaleForTesting(QStringLiteral("zu_ZA.UTF-8"));
  unmappedText.setRunner([&](const QImage&,const textjob::Options& opts,Error&,TextJob::Cancel){
   unmappedSeen=opts;auto r=found();r.languagesUsed={QStringLiteral("eng")};r.languagesSkipped={QStringLiteral("und")};return r;
  });
  unmappedText.start();PUTGD_TRY_VERIFY(done(unmappedText));
  QCOMPARE(unmappedSeen.languages,QStringList({QStringLiteral("und"),QStringLiteral("eng")}));
  QCOMPARE(unmappedText.languagesSkipped(),QStringList({QStringLiteral("und")}));
 }
};
QTEST_MAIN(EditorTextTest)
#include "test_editor_text.moc"
