// #2179 Share as one page: the composer. Only failures that would be silent and costly: a step guide shared in the
// wrong order, a page meant to be encrypted shared plain, typed captions lost, Share offered when it can't work, and
// agents unable to drive what a person can. The resident's own page rules (bytes, pins, building) are tested with it.
#include <QApplication>
#include <QFocusEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QDropEvent>
#include <QUrl>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include "ui/PageComposer.h"
#include "ui/Ui.h"
#include "fixtures/Waits.h"
using namespace putgd;
namespace {
// The resident's page.draft side as contract §5 gives it, kept in memory: it stores the draft, answers with the rows
// resolved from a table of items and the destinations the test sets, and records every call. The resident's own
// rules are tested in its suites; this tests what the window does with the answers.
class DraftResident final:public SessionClient {
public:
 DraftResident():SessionClient(QString()){}
 QJsonObject draft{{"title",""},{"profileId",""},{"encrypt",QJsonValue::Null},{"rows",QJsonArray{}},{"fromPage",""},{"editKind",""}};
 QJsonArray destinations;QString defaultProfile;int revision=1;
 QHash<QString,QJsonObject> items; // historyId → resolved row (available, uploadedName, encryptedSource…) plus name/type/bytes
 QList<std::pair<QString,QJsonObject>> calls;
 QJsonObject pageInspect,historyDetail;
 QList<QJsonObject> shared; // the drafts page.share took
 // With holdSets, each page.draft set is decided at once but its answer waits in `held` until the test sends it.
 bool holdSets=false;QList<std::function<void()>> held;
 // With holdGets, each page.draft get reads the draft at once (as the resident answers in order) but its answer
 // waits in `held` too.
 bool holdGets=false;
 // The next reads fail (the resident's journal couldn't be read).
 int failGets=0;
 // Answers held by "method" or "method:action": decided at once, or when released for those also in decideLater.
 QSet<QString> hold,decideLater;
 // Another writer (an agent, History) changes the draft behind the window's back.
 void changeElsewhere(const QString& caption){auto rows=draft.value("rows").toArray();auto row=rows[0].toObject();row["caption"]=caption;rows[0]=row;draft["rows"]=rows;++revision;}
 // As the resident (#2179 round 6): every row has a rowId of its own, kept through every change.
 int rowIds=0;
 void stamp(){auto rows=draft.value("rows").toArray();QSet<QString> used;for(qsizetype i=0;i<rows.size();++i){auto r=rows[i].toObject();const auto id=r.value("rowId").toString();if(!id.isEmpty()&&!used.contains(id)){used.insert(id);continue;}r["rowId"]=QStringLiteral("r%1").arg(++rowIds);used.insert(r["rowId"].toString());rows[i]=r;}draft["rows"]=rows;}
 static bool at(const QJsonObject& p,int revision){const auto v=p.contains("expectRevision")?p.value("expectRevision"):p.value("revision");return v.isDouble()&&v.toInteger()==revision;}
 QJsonObject answer(){
  stamp();QJsonArray resolved;for(const auto& v:draft.value("rows").toArray()){auto r=items.value(v.toObject().value("historyId").toString());r.remove("name");r.remove("type");r.remove("bytes");if(!r.contains("available"))r["available"]=true;resolved.append(r);}
  return {{"revision",double(revision)},{"draft",draft},{"rows",resolved},{"destinations",destinations},{"defaultProfileId",defaultProfile}};
 }
 QStringList methods()const{QStringList out;for(const auto& c:calls)out<<c.first+(c.second.contains("action")?":"+c.second.value("action").toString():QString());return out;}
 RequestId request(const QString& method,const QJsonObject& params,QObject* receiver,Reply reply)override{
  calls.append({method,params});QPointer<QObject> guard(receiver);
  const auto key=method+(params.contains("action")?":"+params.value("action").toString():QString());
  if(hold.contains(key)||hold.contains(method)){
   if(decideLater.contains(key)||decideLater.contains(method)){held.append([this,guard,reply,method,params]{if(!guard)return;Error error;const auto out=handle(method,params,error);reply(error,out);});return ++next_;}
   Error error;const auto out=handle(method,params,error);held.append([guard,reply,error,out]{if(guard)reply(error,out);});return ++next_;}
  if(holdGets&&method=="page.draft"&&params.value("action")=="get"){const auto out=answer();held.append([guard,reply,out]{if(guard)reply({},out);});return ++next_;}
  if(holdSets&&method=="page.draft"&&params.value("action")=="set"){Error error;const auto out=handle(method,params,error);held.append([guard,reply,error,out]{if(guard)reply(error,out);});return ++next_;}
  QTimer::singleShot(0,this,[this,method,params,guard,reply]{if(!guard)return;Error error;const auto out=handle(method,params,error);reply(error,out);});
  return ++next_;
 }
 void abandon(RequestId)override{}
private:
 QJsonObject handle(const QString& method,const QJsonObject& p,Error& error){
  if(method=="page.draft"){
   const auto action=p.value("action").toString();
   if(action=="get"){if(failGets>0){--failGets;error={"history_io","Couldn't read the page draft.",{}};return {};}return answer();}
   if(action=="discard"){if((p.contains("revision")||p.contains("expectRevision"))&&!at(p,revision)){error={"page_draft_conflict","The draft changed.",{{"current",answer()}}};return {};}draft=QJsonObject{{"title",""},{"profileId",""},{"encrypt",QJsonValue::Null},{"rows",QJsonArray{}},{"fromPage",""},{"editKind",""}};++revision;return {{"revision",double(revision)}};}
   if(action=="set"){if(!at(p,revision)){error={"page_draft_conflict","The draft changed.",{{"current",answer()}}};return {};}draft=p.value("draft").toObject();++revision;return answer();}
  }
  if(method=="page.addToDraft"){
   auto rows=draft.value("rows").toArray();int added=0;
   for(const auto& id:p.value("historyIds").toArray()){const auto item=items.value(id.toString());rows.append(QJsonObject{{"historyId",id.toString()},{"caption",""},{"name",item.value("name").toString()},{"type",item.value("type").toString()},{"bytes",item.value("bytes").toInteger()},{"sha256",QString(64,'0')}});++added;}
   draft["rows"]=rows;++revision;auto out=answer();out["added"]=added;out["leftOut"]=QJsonArray{};return out;
  }
  // As the resident: a share names the revision the window showed, and a changed draft is refused.
  if(method=="page.share"){if(!at(p,revision)){error={"page_draft_conflict","The draft changed.",{{"current",answer()}}};return {};}shared.append(draft);
   // As the resident: the shared draft is emptied, and the answer says at which revision.
   draft=QJsonObject{{"title",""},{"profileId",""},{"encrypt",QJsonValue::Null},{"rows",QJsonArray{}},{"fromPage",""},{"editKind",""}};++revision;return {{"operationId","page-operation"},{"draftRevision",double(revision)}};}
  if(method=="page.inspect")return pageInspect;
  if(method=="history.detail")return historyDetail;
  error={"unknown_method","Not part of this test.",{}};return {};
 }
 RequestId next_=0;
};
QJsonObject destination(const QString& id,const QString& check,const QString& mode="off",bool canEncrypt=true){
 return {{"profileId",id},{"label","Team bucket"},{"provider","s3"},{"check",QJsonObject{{"state",check}}},{"encrypt",QJsonObject{{"available",check=="passed"&&canEncrypt},{"mode",mode},{"passphraseLoaded",true},{"reason",canEncrypt?QString():QString("This destination can no longer encrypt.")}}},{"deletionUrl",true}};
}
QJsonObject item(const QString& name,qint64 bytes=1000,bool available=true){return {{"name",name},{"type","image/png"},{"bytes",bytes},{"uploadedName",name},{"available",available}};}
struct Harness {
 DraftResident resident;UiSession session{resident};PageComposer composer{session};
 explicit Harness(const QStringList& names={"a.png","b.png","c.png"},const QString& check="passed"){
  resident.destinations={destination("team",check)};resident.defaultProfile="team";
  QJsonArray rows;for(const auto& n:names){resident.items.insert(n,item(n));rows.append(QJsonObject{{"historyId",n},{"caption",""},{"name",n},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,'0')}});}
  resident.draft["rows"]=rows;
 }
 bool open(){composer.show();composer.activateWindow();return putgd::test::waitForWindowActive(&composer)&&putgd::test::waitFor([&]{return composer.state().value("loaded").toBool();});}
 QStringList order()const{QStringList out;for(const auto& r:resident.draft.value("rows").toArray())out<<r.toObject().value("historyId").toString();return out;}
 QStringList shownOrder()const{QStringList out;for(const auto& r:composer.state().value("rows").toArray())out<<r.toObject().value("historyId").toString();return out;}
 QList<QPlainTextEdit*> captions()const{auto list=composer.findChildren<QPlainTextEdit*>("pageRowCaption");std::sort(list.begin(),list.end(),[](auto* a,auto* b){return a->mapTo(a->window(),QPoint()).y()<b->mapTo(b->window(),QPoint()).y();});return list;}
 QJsonObject command(const QJsonObject& params){QJsonObject out;bool done=false;Error error;composer.command(params,[&](Error e,QJsonObject r){error=e;out=r;done=true;});if(!putgd::test::waitFor([&]{return done;}))return {{"timedOut",true}};if(error)out["error"]=error.code;return out;}
};
// Answers the next modal question with the named button (or Cancel when empty), once it appears.
void answerQuestion(const QString& button,bool* seen=nullptr){
 auto* timer=new QTimer;timer->setInterval(20);auto tries=std::make_shared<int>(0);
 QObject::connect(timer,&QTimer::timeout,[timer,tries,button,seen]{
  if(auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){if(seen)*seen=true;timer->stop();timer->deleteLater();for(auto* b:box->buttons())if(b->text()==(button.isEmpty()?QString("Cancel"):button)){b->click();break;}return;}
  if(++*tries>250){timer->stop();timer->deleteLater();}
 });
 timer->start();
}
}
class PageComposerGui:public QObject {
 Q_OBJECT
private slots:
 // Alt+Up/Alt+Down from inside a caption reorders the page, focus stays in that caption, and the resident gets the
 // new order: a step guide shared in the wrong order is wrong in a way the sender wouldn't notice.
 void keyboardReorderFromCaptionKeepsFocusAndOrder(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto* caption=h.captions()[1];caption->setFocus();QTest::keyClicks(caption,"Second step");
  QTest::keyClick(caption,Qt::Key_Up,Qt::AltModifier);
  QCOMPARE(h.shownOrder(),QStringList({"b.png","a.png","c.png"}));
  QCOMPARE(h.composer.focusWidget(),caption);QCOMPARE(caption->accessibleName(),QString("Caption for item 1, b.png"));
  QTest::keyClick(caption,Qt::Key_Down,Qt::AltModifier);QTest::keyClick(caption,Qt::Key_Down,Qt::AltModifier);
  QCOMPARE(h.shownOrder(),QStringList({"a.png","c.png","b.png"}));QCOMPARE(h.composer.focusWidget(),caption);
  // At the end, Move down does nothing and is disabled.
  QTest::keyClick(caption,Qt::Key_Down,Qt::AltModifier);QCOMPARE(h.shownOrder(),QStringList({"a.png","c.png","b.png"}));
  QVERIFY(!h.composer.state().value("rows").toArray().last().toObject().value("moveDownEnabled").toBool());
  PUTGD_TRY_COMPARE(h.order(),QStringList({"a.png","c.png","b.png"}));
  PUTGD_TRY_COMPARE(h.resident.draft.value("rows").toArray().last().toObject().value("caption").toString(),QString("Second step"));
 }
 // Hovering a row's tools changes only their colour: rows that moved under the pointer would put Remove where Move
 // down was.
 // An image file dropped on a caption or the title is added to the album, never pasted as its local path, which would
 // then be shared with the album (Sol R6-1).
 void filesDroppedOnTextFieldsAreAddedNotTyped(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  QSignalSpy dropped(&h.composer,&PageComposer::imagesDropped);
  auto* caption=h.captions()[0];auto* title=h.composer.findChild<QLineEdit*>("pageTitle");QVERIFY(title);
  const QString path=QStringLiteral("/home/someone/Pictures/private-name.png");
  for(QWidget* target:{static_cast<QWidget*>(caption->viewport()),static_cast<QWidget*>(title)}){
   QMimeData mime;mime.setUrls({QUrl::fromLocalFile(path)});const QPoint at(5,5);
   QDragEnterEvent enter(at,Qt::CopyAction|Qt::MoveAction,&mime,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(target,&enter);
   QVERIFY(enter.isAccepted());QCOMPARE(enter.dropAction(),Qt::CopyAction);
   QDropEvent drop(at,Qt::CopyAction|Qt::MoveAction,&mime,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(target,&drop);
   QVERIFY(drop.isAccepted());
  }
  QCOMPARE(dropped.size(),2);QCOMPARE(dropped.at(0).at(0).toStringList(),QStringList{path});
  QVERIFY(!caption->toPlainText().contains("private-name"));QVERIFY(!title->text().contains("private-name"));
 }
 void rowsDoNotMoveOnHover(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);putgd::test::settle(50);
  const auto rows=h.composer.findChildren<QWidget*>("pageRow");QList<QRect> before;for(auto* r:rows)before<<r->geometry();
  QList<QRect> tools;for(auto* t:h.composer.findChildren<QToolButton*>())tools<<t->geometry();
  for(auto* t:h.composer.findChildren<QToolButton*>()){QTest::mouseMove(t);QEvent enter(QEvent::Enter);QApplication::sendEvent(t,&enter);}
  const auto geometry=[&]{QList<QRect> out;for(auto* r:rows)out<<r->geometry();for(auto* t:h.composer.findChildren<QToolButton*>())out<<t->geometry();return out;};
  PUTGD_COMPARE_STEADY(geometry(),before+tools,100);
 }
 // Share says why it can't work, as its tooltip and accessible description, and turns on by itself once the
 // destination's check passes, without reopening the window.
 void shareDisabledReasonsAndLiveEnabling(){
  Harness h({"a.png"},"untested");QVERIFY(h.open());
  auto* share=h.composer.findChild<QPushButton*>("pageShare");QVERIFY(share);
  const auto reason=QString("Run Test upload and link for Team bucket (S3). It must pass before you can share an album.");
  PUTGD_TRY_VERIFY(!share->isEnabled());QCOMPARE(share->toolTip(),reason);QCOMPARE(share->accessibleDescription(),reason);
  QCOMPARE(h.composer.state().value("shareReason").toString(),reason);
  // A passed Test reaches the window as a destination status change; it reads the draft again.
  h.resident.destinations={destination("team","passed")};
  h.session.applySnapshot({{"destinationStatus",QJsonObject{{"team",QJsonObject{{"state","passed"}}}}}});
  PUTGD_TRY_VERIFY(share->isEnabled());QCOMPARE(share->toolTip(),QString("Share album (Ctrl+Enter)"));
  // A row with no copy and a page over 64 MB each disable it again, with their own reasons.
  h.resident.items["a.png"]=item("a.png",1000,false);h.resident.draft["title"]="t";++h.resident.revision;h.composer.load();
  PUTGD_TRY_COMPARE(h.composer.state().value("shareReason").toString(),QString("1 item has no copy left."));
  h.resident.items["a.png"]=item("a.png",70LL*1024*1024);auto rows=h.resident.draft.value("rows").toArray();auto row=rows[0].toObject();row["bytes"]=70LL*1024*1024;rows[0]=row;h.resident.draft["rows"]=rows;++h.resident.revision;h.composer.load();
  // One item over the limit by itself is named and never suggested for removal: that would empty the page (council
  // round 5).
  PUTGD_TRY_COMPARE(h.composer.state().value("shareReason").toString(),QStringLiteral("a.png (70\u00a0MB) is over the 64 MB album limit, so it can't go in an album. Share it on its own."));
  QVERIFY(!h.composer.state().value("blocking").toArray().first().toObject().contains("actionLabel"));
  QVERIFY(!share->isEnabled());
 }
 // Encrypt: on for items uploaded encrypted or to Proton Drive, the user's choice sticks and is sent with Share, and
 // a choice the destination can't honour disables Share rather than sharing the page plain.
 void encryptDefaultsStickAndAreNeverWeakened(){
  Harness h({"secret.png","plain.png"});auto secret=h.resident.items["secret.png"];secret["encryptedSource"]=true;h.resident.items["secret.png"]=secret;
  QVERIFY(h.open());auto* encrypt=h.composer.findChild<QPushButton*>("pageEncrypt");QVERIFY(encrypt);
  PUTGD_TRY_VERIFY(encrypt->isChecked());QVERIFY(!h.composer.state().value("encrypt").toObject().value("userChoice").toBool());
  // Turned off by the user: kept in the draft, so adding items or reopening doesn't turn it back on.
  encrypt->click();PUTGD_TRY_COMPARE(h.resident.draft.value("encrypt"),QJsonValue(false));
  {bool said=false;for(const auto& note:h.composer.state().value("notes").toArray())said|=note.toObject().value("text").toString().contains("This album isn't encrypted.");QVERIFY(said);}
  h.composer.load();PUTGD_VERIFY_STEADY(!encrypt->isChecked(),100);
  // On again, then the destination can no longer encrypt: Share is disabled with the reason, Encrypt stays on, and
  // Share sends nothing.
  encrypt->click();PUTGD_TRY_COMPARE(h.resident.draft.value("encrypt"),QJsonValue(true));
  h.resident.destinations={destination("team","passed","off",false)};h.composer.load();
  PUTGD_TRY_COMPARE(h.composer.state().value("shareReason").toString(),QString("This destination can no longer encrypt."));
  QVERIFY(encrypt->isChecked());QVERIFY(!h.composer.findChild<QPushButton*>("pageShare")->isEnabled());
  QCOMPARE(h.command({{"action","share"}}).value("error").toString(),QString("control_unavailable"));QVERIFY(!h.resident.methods().contains("page.share"));
  // Able again: Share carries Encrypt as shown.
  h.resident.destinations={destination("team","passed")};h.composer.load();PUTGD_TRY_VERIFY(h.composer.findChild<QPushButton*>("pageShare")->isEnabled());
  QCOMPARE(h.command({{"action","share"}}).value("operationId").toString(),QString("page-operation"));
  const auto shared=std::find_if(h.resident.calls.cbegin(),h.resident.calls.cend(),[](const auto& c){return c.first=="page.share";});QVERIFY(shared!=h.resident.calls.cend());
  QCOMPARE(shared->second.value("encrypt").toObject().value("enabled").toBool(),true);QCOMPARE(shared->second.value("fromDraft").toBool(),true);QCOMPARE(shared->second.value("profileId").toString(),QString("team"));
 }
 // Discard draft asks only when there's typed work (a title or a caption) and keeps it on Cancel.
 void discardAsksOnlyWithTypedText(){
  {Harness h;QVERIFY(h.open());auto* discard=h.composer.findChild<QPushButton*>("pageDiscard");PUTGD_TRY_VERIFY(discard->isEnabled());QCOMPARE(discard->text(),QString("Discard album"));
   discard->click();PUTGD_TRY_VERIFY(h.resident.methods().contains("page.draft:discard"));}
  {Harness h;h.resident.draft["title"]="Reset a destination";QVERIFY(h.open());auto* discard=h.composer.findChild<QPushButton*>("pageDiscard");PUTGD_TRY_COMPARE(discard->text(),QString("Discard album…"));
   bool asked=false;answerQuestion({},&asked);discard->click();QVERIFY(asked);PUTGD_VERIFY_STEADY(!h.resident.methods().contains("page.draft:discard"),100);QCOMPARE(h.resident.draft.value("title").toString(),QString("Reset a destination"));
   answerQuestion("Discard");discard->click();PUTGD_TRY_VERIFY(h.resident.methods().contains("page.draft:discard"));}
 }
 // Move down into the last place disables Move down. Focus goes to the row's Move up, never to Remove, where the
 // next key press would silently delete the row (council round 4).
 void moveToTheEndNeverFocusesRemove(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  const auto down=h.composer.findChildren<QToolButton*>("pageRowMoveDown");QToolButton* second=nullptr;
  for(auto* b:down)if(b->accessibleName().contains("item 2,"))second=b;QVERIFY(second);
  second->setFocus(Qt::TabFocusReason);QTest::keyClick(second,Qt::Key_Space);
  QCOMPARE(h.shownOrder(),QStringList({"a.png","c.png","b.png"}));
  auto* focused=h.composer.focusWidget();QVERIFY(focused);QCOMPARE(focused->objectName(),QString("pageRowMoveUp"));
  QTest::keyClick(focused,Qt::Key_Space);QCOMPARE(h.shownOrder(),QStringList({"a.png","b.png","c.png"}));
  PUTGD_TRY_COMPARE(h.order(),QStringList({"a.png","b.png","c.png"}));
 }
 // Share sends only the draft the window shows. When another writer changed the draft first (a conflict on the
 // window's own save, or a change it hadn't read yet), nothing is shared: the window shows the resident's draft
 // and says to check it. Sharing it anyway would publish content the person never looked at (council round 1).
 void shareNeverSendsADraftTheWindowDidntShow(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  // A typed caption waits for its save while someone else changes the draft. The typed caption survives the
  // conflict and reaches the resident (council round 3: typed work lost without a word), but nothing is shared.
  auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");h.resident.changeElsewhere("Theirs");
  auto out=h.command({{"action","share"}});QCOMPARE(out.value("error").toString(),QString("page_draft_conflict"));
  QVERIFY(h.resident.shared.isEmpty());QVERIFY(h.composer.isVisible());
  PUTGD_TRY_COMPARE(h.resident.draft.value("rows").toArray().first().toObject().value("caption").toString(),QString("Mine"));
  QCOMPARE(h.captions()[0]->toPlainText(),QString("Mine"));
  QCOMPARE(h.composer.state().value("blocking").toArray().last().toObject().value("text").toString(),QString("The album changed. Your edits are kept. Check it, then select Share again."));
  // A change the window hasn't read yet, with nothing typed: the share is refused too.
  h.resident.changeElsewhere("Newer");out=h.command({{"action","share"}});QCOMPARE(out.value("error").toString(),QString("page_draft_conflict"));QVERIFY(h.resident.shared.isEmpty());
  PUTGD_TRY_COMPARE(h.captions()[0]->toPlainText(),QString("Newer"));
  // Once the window shows the resident's draft, Share sends exactly that.
  out=h.command({{"action","share"}});QCOMPARE(out.value("operationId").toString(),QString("page-operation"));
  QCOMPARE(h.resident.shared.size(),1);QCOMPARE(h.resident.shared.first().value("rows").toArray().first().toObject().value("caption").toString(),QString("Newer"));
 }
 // #2179 Sol D1: a Share waits for a save; History's add moves the draft on (rows the person hasn't looked at) and the
 // window shows it; then the save's answer arrives, naming the older revision. The Share is refused as a conflict and
 // no page.share goes out for the newer revision.
 void aShareWaitingOnASaveNeverSharesADraftAddedMeanwhile(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  h.resident.items.insert("d.png",item("d.png"));
  h.resident.holdSets=true;
  auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");
  Error shareError;bool shareDone=false;
  h.composer.command({{"action","share"}},[&](Error e,QJsonObject){shareError=e;shareDone=true;});
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);QVERIFY(!shareDone);
  // History adds an item: the resident's draft moves on, and the window adopts it while the Share still waits.
  auto rows=h.resident.draft.value("rows").toArray();rows.append(QJsonObject{{"historyId","d.png"},{"caption",""},{"name","d.png"},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,'0')}});
  h.resident.draft["rows"]=rows;++h.resident.revision;auto added=h.resident.answer();added["added"]=1;added["leftOut"]=QJsonArray{};
  h.composer.showAdded(added);
  // Now the older save's answer.
  const auto stale=h.resident.held.takeFirst();h.resident.holdSets=false;stale();
  PUTGD_TRY_VERIFY(shareDone);
  QCOMPARE(shareError.code,QString("page_draft_conflict"));
  QVERIFY(!h.resident.methods().contains("page.share"));QVERIFY(h.resident.shared.isEmpty());
  // The person's caption is not lost, and the older answer never rolls the window back from the draft History made.
  PUTGD_TRY_COMPARE(h.captions()[0]->toPlainText(),QString("Mine"));
  QVERIFY(h.shownOrder().contains("d.png"));PUTGD_TRY_COMPARE(h.composer.state().value("revision").toInteger(),qint64(h.resident.revision));
 }
 // #2179 Sol S2: a draft read starts, then a save of the person's caption succeeds, then the read's answer arrives,
 // naming the revision before the save. The window keeps the saved caption and revision: an older read never rolls
 // it back (a Share would then send a draft without the caption the person typed and saw saved).
 void anOlderDraftReadNeverRollsBackASave(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  const auto before=h.resident.revision;
  h.resident.holdGets=true;h.composer.load();PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);h.resident.holdGets=false;
  auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");
  PUTGD_TRY_COMPARE(h.resident.draft.value("rows").toArray().first().toObject().value("caption").toString(),QString("Mine"));
  PUTGD_TRY_COMPARE(h.composer.state().value("revision").toInteger(),qint64(before+1));
  h.resident.held.takeFirst()();
  QCoreApplication::processEvents();
  QCOMPARE(h.composer.state().value("revision").toInteger(),qint64(before+1));
  QCOMPARE(h.composer.state().value("rows").toArray().first().toObject().value("caption").toString(),QString("Mine"));
  QCOMPARE(h.captions()[0]->toPlainText(),QString("Mine"));
  // #2179 Sol S21: the older read's answer still ends the wait: Share is offered again.
  PUTGD_TRY_VERIFY(h.composer.state().value("shareEnabled").toBool());
 }
 // #2179 Sol S6: two Edit page requests overlap before the window has read the draft. Both finish and the window
 // loads; neither request's read restarts the other's for ever (a composer that never loads is silent).
 void overlappingEditPageRequestsStillLoad(){
  Harness h({});
  h.resident.pageInspect={{"title","Old page"},{"items",QJsonArray{QJsonObject{{"historyId","a.png"},{"name","a.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'1')},{"caption","Kept"}}}}};
  h.resident.historyDetail={{"uploadStatus","uploaded"},{"profileId","team"}};
  int finished=0;
  h.composer.editPage("page-1",[&](Error){++finished;},true);h.composer.editPage("page-1",[&](Error){++finished;},true);
  PUTGD_TRY_COMPARE(finished,2);
  QVERIFY(h.composer.state().value("loaded").toBool());
  PUTGD_TRY_COMPARE(h.resident.draft.value("fromPage").toString(),QString("page-1"));
  QCOMPARE(h.composer.state().value("rows").toArray().size(),1);
  // One read each, none restarted.
  QCOMPARE(int(h.resident.methods().count("page.draft:get")),2);
 }
 // #2179 Sol S9: an Edit page request's read, queued behind another that already loaded the draft, answers while
 // the person is typing a caption. The caption survives in the window and reaches the resident; the read never
 // replaces it (and the save that follows never sends the reverted text).
 void aQueuedEditPageReadNeverOverwritesTyping(){
  Harness h;
  h.resident.historyDetail={{"uploadStatus","uploaded"},{"profileId","team"}};
  int finished=0;
  h.composer.editPage("page-1",[&](Error){++finished;},true);
  h.resident.holdGets=true;h.composer.editPage("page-1",[&](Error){++finished;},true);
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);PUTGD_TRY_COMPARE(finished,1);
  QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");
  h.resident.holdGets=false;h.resident.held.takeFirst()();
  QCOMPARE(h.captions()[0]->toPlainText(),QString("Mine"));
  PUTGD_TRY_COMPARE(h.resident.draft.value("rows").toArray().first().toObject().value("caption").toString(),QString("Mine"));
  PUTGD_TRY_COMPARE(finished,2);
  QCOMPARE(h.captions()[0]->toPlainText(),QString("Mine"));
 }
 // #2179 cubic: a title typed while the window's first read is on its way can't be saved yet. When the read answers,
 // the window loads and the title is kept and saved, never dropped and never leaving the window unloaded.
 void aTitleTypedBeforeTheFirstReadIsKept(){
  Harness h;h.resident.holdGets=true;h.composer.show();PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  auto* title=h.composer.findChild<QLineEdit*>("pageTitle");QVERIFY(title);title->setFocus();QTest::keyClicks(title,"Early");
  h.resident.holdGets=false;h.resident.held.takeFirst()();
  PUTGD_TRY_VERIFY(h.composer.state().value("loaded").toBool());
  PUTGD_TRY_COMPARE(h.resident.draft.value("title").toString(),QString("Early"));
  QCOMPARE(title->text(),QString("Early"));QCOMPARE(h.composer.state().value("rows").toArray().size(),3);
 }
 // #2179 Sol S11: Edit page reads the page while the person types a title into the empty draft. The title is their
 // edit: it rides on the page's draft and is saved, never replaced by the page's own title.
 void aTitleTypedWhileEditPageReadsThePageIsKept(){
  Harness h({});
  h.resident.pageInspect={{"title","Old page"},{"items",QJsonArray{QJsonObject{{"historyId","a.png"},{"name","a.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'1')},{"caption","Kept"}}}}};
  h.resident.historyDetail={{"uploadStatus","uploaded"},{"profileId","team"}};
  QVERIFY(h.open());
  h.resident.hold={"page.inspect"};int finished=0;
  h.composer.editPage("page-1",[&](Error){++finished;},true);PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  auto* title=h.composer.findChild<QLineEdit*>("pageTitle");QVERIFY(title);title->setFocus();QTest::keyClicks(title,"Mine");
  h.resident.hold.clear();h.resident.held.takeFirst()();
  PUTGD_TRY_COMPARE(finished,1);
  PUTGD_TRY_COMPARE(h.resident.draft.value("title").toString(),QString("Mine"));
  QCOMPARE(title->text(),QString("Mine"));QCOMPARE(h.resident.draft.value("fromPage").toString(),QString("page-1"));
 }
 // #2179 Sol S13: while Share admission is outstanding nothing in the draft can be edited, by the person or an agent;
 // when the resident refuses it as a conflict, editing comes back and the caption typed before Share survives.
 void editingIsLockedWhileAShareIsAdmitted(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto* caption=h.captions()[1];caption->setFocus();QTest::keyClicks(caption,"Mine");
  h.resident.hold={"page.share"};h.resident.decideLater={"page.share"};
  Error shareError;bool shareDone=false;
  h.composer.command({{"action","share"}},[&](Error e,QJsonObject){shareError=e;shareDone=true;});
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  for(auto* c:h.captions())QVERIFY(c->isReadOnly());
  QVERIFY(h.composer.findChild<QLineEdit*>("pageTitle")->isReadOnly());
  QTest::keyClicks(h.captions()[2],"Late");QCOMPARE(h.captions()[2]->toPlainText(),QString());
  QCOMPARE(h.command({{"action","caption"},{"index",2},{"text","Late"}}).value("error").toString(),QString("control_unavailable"));
  // Another writer changes the draft before the share is decided: a conflict.
  h.resident.changeElsewhere("Theirs");h.resident.hold.clear();h.resident.decideLater.clear();h.resident.held.takeFirst()();
  PUTGD_TRY_VERIFY(shareDone);QCOMPARE(shareError.code,QString("page_draft_conflict"));QVERIFY(h.resident.shared.isEmpty());
  QCOMPARE(h.captions()[1]->toPlainText(),QString("Mine"));QVERIFY(!h.captions()[1]->isReadOnly());
  QCOMPARE(h.resident.draft.value("rows").toArray().at(1).toObject().value("caption").toString(),QString("Mine"));
 }
 // #2179 Sol S16: the capture default changes while Share waits on a save. The page goes to the destination the
 // person saw, or not at all; never to the new default.
 void aShareNeverGoesToADefaultThatChangedWhileItWaited(){
  Harness h;auto other=destination("other","passed");other["label"]="Other bucket";h.resident.destinations.append(other);
  QVERIFY(h.open());QCOMPARE(h.composer.state().value("destination").toObject().value("profileId").toString(),QString("team"));
  h.resident.defaultProfile="other";
  auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");
  // The save Share waits on brings the new default: the window now shows another destination, so the Share stops.
  const auto out=h.command({{"action","share"}});QVERIFY(!out.contains("timedOut"));
  QCOMPARE(out.value("error").toString(),QString("page_draft_conflict"));
  for(const auto& call:h.resident.calls)QVERIFY(call.first!="page.share");
 }
 // #2179 Sol S12, S14: the person reorders and picks another destination while History's add is on its way; the add's
 // answer, older than the draft those edits saved, arrives last. Neither edit is lost and nothing rolls back.
 void editsMadeDuringAnAddSurviveIt(){
  Harness h;auto other=destination("other","passed");other["label"]="Other bucket";h.resident.destinations.append(other);h.resident.items.insert("d.png",item("d.png"));
  QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  h.resident.hold={"page.addToDraft"};
  h.composer.command({{"action","add"},{"historyIds",QJsonArray{"d.png"}}},[](Error,QJsonObject){});
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  bool moved=false,picked=false;
  h.composer.command({{"action","move"},{"from",2},{"to",0}},[&](Error,QJsonObject){moved=true;});PUTGD_TRY_VERIFY(moved);
  h.composer.command({{"action","destination"},{"profileId","other"}},[&](Error,QJsonObject){picked=true;});PUTGD_TRY_VERIFY(picked);
  h.resident.hold.clear();h.resident.held.takeFirst()();
  PUTGD_TRY_COMPARE(h.order(),QStringList({"c.png","a.png","b.png","d.png"}));
  PUTGD_TRY_COMPARE(h.shownOrder(),QStringList({"c.png","a.png","b.png","d.png"}));
  QCOMPARE(h.composer.state().value("destination").toObject().value("profileId").toString(),QString("other"));
  QCOMPARE(h.resident.draft.value("profileId").toString(),QString("other"));
 }
 // #2179 Sol S15: a read for a destination change answers while the window's own save is on its way; once the save
 // answers, the window shows the destination as it now is.
 void aDestinationReadDuringASaveIsShown(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  h.resident.holdSets=true;
  auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  const int reads=int(h.resident.methods().count("page.draft:get"));
  h.resident.destinations={destination("team","failed")};
  h.session.applySnapshot(QJsonObject{{"pageDraft",QJsonObject{{"revision",double(h.resident.revision)},{"rows",3},{"typed",true}}}});
  PUTGD_TRY_VERIFY(int(h.resident.methods().count("page.draft:get"))>reads);
  QCoreApplication::processEvents();
  h.resident.holdSets=false;h.resident.held.takeFirst()();
  PUTGD_TRY_COMPARE(h.composer.state().value("destination").toObject().value("check").toObject().value("state").toString(),QString("failed"));
 }
 // #2179 Sol S17: the person types a new title, its save goes out, and they change it back before the save answers.
 // Changing back is an edit too: the save's answer never puts the abandoned title back, and the reverted one is saved.
 void anEditBackToAnEarlierValueIsKept(){
  Harness h;h.resident.draft["title"]="A";QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto* title=h.composer.findChild<QLineEdit*>("pageTitle");QVERIFY(title);QCOMPARE(title->text(),QString("A"));
  h.resident.holdSets=true;title->setFocus();title->end(false);QTest::keyClicks(title,"B");
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);QCOMPARE(h.resident.draft.value("title").toString(),QString("AB"));
  QTest::keyClick(title,Qt::Key_Backspace);QCOMPARE(title->text(),QString("A"));
  h.resident.holdSets=false;h.resident.held.takeFirst()();
  QCOMPARE(title->text(),QString("A"));
  PUTGD_TRY_COMPARE(h.resident.draft.value("title").toString(),QString("A"));QCOMPARE(title->text(),QString("A"));
 }
 // #2179 Sol S18: two rows of the same History item (an original and a covered copy) are two rows. Moving one past the
 // other is a change, and it is saved.
 void twoRowsOfOneItemReorder(){
  Harness h({"a.png"});
  auto rows=h.resident.draft.value("rows").toArray();auto covered=rows[0].toObject();covered["sha256"]=QString(64,'2');rows.append(covered);h.resident.draft["rows"]=rows;
  QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),2);
  const auto ids=[&]{QStringList out;for(const auto& r:h.resident.draft.value("rows").toArray())out<<r.toObject().value("sha256").toString().left(1);return out;};
  QCOMPARE(ids(),QStringList({"0","2"}));
  bool moved=false;h.composer.command({{"action","move"},{"from",1},{"to",0}},[&](Error,QJsonObject){moved=true;});PUTGD_TRY_VERIFY(moved);
  PUTGD_TRY_COMPARE(ids(),QStringList({"2","0"}));
 }
 // #2179 Sol S19: while Share waits on its save, another writer replaces an item with other bytes under the same
 // History ID, and the window reads that draft before the save answers. The page isn't shared: the person never saw it.
 void aShareNeverTakesADraftChangedWhileItWaited(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  h.resident.holdSets=true;auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");
  Error shareError;bool shareDone=false;
  h.composer.command({{"action","share"}},[&](Error e,QJsonObject){shareError=e;shareDone=true;});
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  auto rows=h.resident.draft.value("rows").toArray();auto row=rows[1].toObject();row["sha256"]=QString(64,'9');row.remove("rowId");rows[1]=row;h.resident.draft["rows"]=rows;++h.resident.revision;
  h.resident.holdSets=false;const int reads=int(h.resident.methods().count("page.draft:get"));h.composer.load();
  PUTGD_TRY_VERIFY(int(h.resident.methods().count("page.draft:get"))>reads);QCoreApplication::processEvents();
  h.resident.held.takeFirst()();
  PUTGD_TRY_VERIFY(shareDone);QCOMPARE(shareError.code,QString("page_draft_conflict"));
  QVERIFY(!h.resident.methods().contains("page.share"));QVERIFY(h.resident.shared.isEmpty());
 }
 // #2179 Sol S20: Discard waits on a save; another writer adds an item and the window reads it; then the save answers.
 // The newer draft is never discarded unseen: the person is asked again.
 void aDiscardNeverEmptiesADraftChangedWhileItWaited(){
  Harness h;h.resident.items.insert("d.png",item("d.png"));QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  h.resident.holdSets=true;auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Mine");
  QFocusEvent out(QEvent::FocusOut);QCoreApplication::sendEvent(caption,&out);PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  Error discardError;bool discardDone=false;
  h.composer.command({{"action","discard"},{"confirm",true}},[&](Error e,QJsonObject){discardError=e;discardDone=true;});
  auto rows=h.resident.draft.value("rows").toArray();rows.append(QJsonObject{{"historyId","d.png"},{"caption",""},{"name","d.png"},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,'0')}});h.resident.draft["rows"]=rows;++h.resident.revision;
  h.resident.holdSets=false;const int reads=int(h.resident.methods().count("page.draft:get"));h.composer.load();
  PUTGD_TRY_VERIFY(int(h.resident.methods().count("page.draft:get"))>reads);QCoreApplication::processEvents();
  h.resident.held.takeFirst()();
  PUTGD_TRY_VERIFY(discardDone);QCOMPARE(discardError.code,QString("page_draft_conflict"));
  QVERIFY(!h.resident.methods().contains("page.draft:discard"));QCOMPARE(h.resident.draft.value("rows").toArray().size(),4);
 }
 // #2179 Sol S22: a repeated answer of an older read never puts back destination facts a newer read brought.
 void aRepeatedOlderReadNeverRestoresOlderFacts(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  h.resident.holdGets=true;h.composer.load();PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);h.resident.holdGets=false;
  const auto older=h.resident.held.takeFirst();older();
  h.resident.destinations={destination("team","failed")};h.composer.load();
  PUTGD_TRY_COMPARE(h.composer.state().value("destination").toObject().value("check").toObject().value("state").toString(),QString("failed"));
  older();QCoreApplication::processEvents();
  QCOMPARE(h.composer.state().value("destination").toObject().value("check").toObject().value("state").toString(),QString("failed"));
 }
 // #2179 Sol S23: a Discard answered after a read already showed the emptied draft still clears what the window shows
 // (the title typed before Discard included).
 void aDiscardClearsTheWindowEvenAfterARead(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto* title=h.composer.findChild<QLineEdit*>("pageTitle");title->setFocus();QTest::keyClicks(title,"Gone");
  h.resident.hold={"page.draft:discard"};bool discarded=false;
  h.composer.command({{"action","discard"},{"confirm",true}},[&](Error,QJsonObject){discarded=true;});
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  h.composer.load();PUTGD_TRY_COMPARE(h.composer.state().value("revision").toInteger(),qint64(h.resident.revision));
  h.resident.hold.clear();h.resident.held.takeFirst()();
  PUTGD_TRY_VERIFY(discarded);
  QCOMPARE(title->text(),QString());QCOMPARE(h.composer.state().value("title").toString(),QString());QCOMPARE(h.composer.state().value("rows").toArray().size(),0);
 }
 // #2280 Sol: an add answered after another writer moved the draft on (#2279: a saved add answers with its own,
 // older revision) never rolls the window back, and still says what it left out and what didn't fit. History hands
 // these notices to the window; otherwise the person never hears that their selection went in only in part.
 void aSupersededAddStillSaysWhatItLeftOut(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto older=h.resident.answer();older["added"]=1;
  older["leftOut"]=QJsonArray{QJsonObject{{"historyId","x"},{"name","gone.png"},{"reason","no_file"}}};
  older["overLimit"]=QJsonArray{QJsonObject{{"historyId","y"},{"name","late.png"}}};
  h.resident.changeElsewhere("Theirs");h.composer.load();
  PUTGD_TRY_COMPARE(h.composer.state().value("revision").toInteger(),qint64(h.resident.revision));
  h.composer.showAdded(older);
  QStringList notes;for(const auto& line:h.composer.state().value("notes").toArray())notes<<line.toObject().value("text").toString();
  QVERIFY2(notes.join('\n').contains("gone.png"),qPrintable(notes.join(" | ")));
  QVERIFY2(notes.join('\n').contains("late.png"),qPrintable(notes.join(" | ")));
  QCOMPARE(h.composer.state().value("revision").toInteger(),qint64(h.resident.revision));
  PUTGD_TRY_COMPARE(h.captions()[0]->toPlainText(),QString("Theirs"));
 }
 // #2285: two adds overlap and the newer answers first, leaving an item out. The older add's answer, with its own
 // left-out item, comes last. Both notices show, and the newer add's rows stay marked: otherwise the person loses word
 // of what the newer add left out and which rows it added.
 void anOlderAddKeepsTheNewerAddsNotices(){
  Harness h;h.resident.items.insert("d.png",item("d.png"));h.resident.items.insert("e.png",item("e.png"));
  QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  const auto row=[](const QString& id){return QJsonObject{{"historyId",id},{"caption",""},{"name",id},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,'0')}};};
  const auto addRow=[&](const QString& id,const QString& left){auto rows=h.resident.draft.value("rows").toArray();rows.append(row(id));h.resident.draft["rows"]=rows;++h.resident.revision;
   auto out=h.resident.answer();out["added"]=1;out["leftOut"]=QJsonArray{QJsonObject{{"historyId",left},{"name",left},{"reason","no_file"}}};return out;};
  const auto older=addRow("d.png","older-left.png"),newer=addRow("e.png","newer-left.png");
  h.composer.showAdded(newer);
  QVERIFY(h.composer.state().value("rows").toArray().at(4).toObject().value("marked").toBool());
  h.composer.showAdded(older);
  const auto state=h.composer.state();
  QStringList notes;for(const auto& line:state.value("notes").toArray())notes<<line.toObject().value("text").toString();
  QVERIFY2(notes.join('\n').contains("newer-left.png"),qPrintable(notes.join(" | ")));
  QVERIFY2(notes.join('\n').contains("older-left.png"),qPrintable(notes.join(" | ")));
  QVERIFY(state.value("rows").toArray().at(4).toObject().value("marked").toBool());
  QCOMPARE(state.value("revision").toInteger(),qint64(h.resident.revision));
 }
 // #2280 Sol: Edit page's save succeeds, then another writer removes the row the person was captioning (the window
 // names the caption it couldn't keep), and only then does the older Edit page answer arrive. The warning stays:
 // otherwise typed text is lost without a word.
 void aStaleEditPageAnswerKeepsALostCaptionWarning(){
  Harness h({});
  h.resident.pageInspect={{"title","Old page"},{"items",QJsonArray{
   QJsonObject{{"historyId","a.png"},{"name","a.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'1')},{"caption",""}},
   QJsonObject{{"historyId","b.png"},{"name","b.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'2')},{"caption",""}}}}};
  h.resident.historyDetail={{"uploadStatus","uploaded"},{"profileId","team"}};
  h.resident.items.insert("a.png",item("a.png"));h.resident.items.insert("b.png",item("b.png"));
  QVERIFY(h.open());
  // Edit page's set is decided at once; its answer waits.
  h.resident.holdSets=true;int finished=0;
  h.composer.editPage("page-1",[&](Error){++finished;},true);PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  h.resident.holdSets=false;
  // The person's caption isn't saved yet when another writer removes its row.
  h.resident.hold={"page.draft:set"};h.resident.decideLater={"page.draft:set"};
  h.composer.load();PUTGD_TRY_COMPARE(h.captions().size(),2);
  auto* caption=h.captions()[0];caption->setFocus();QTest::keyClicks(caption,"Step one");
  auto rows=h.resident.draft.value("rows").toArray();rows.removeAt(0);h.resident.draft["rows"]=rows;++h.resident.revision;
  h.composer.load();
  const auto warned=[&]{for(const auto& line:h.composer.state().value("blocking").toArray())if(line.toObject().value("text").toString().contains("couldn't be kept"))return true;return false;};
  PUTGD_TRY_VERIFY(warned());
  h.resident.held.takeFirst()();PUTGD_TRY_COMPARE(finished,1);
  // A read of the same draft redraws the window's lines: the warning is still there.
  const auto gets=h.resident.methods().count("page.draft:get");h.composer.load();PUTGD_TRY_VERIFY(h.resident.methods().count("page.draft:get")>gets);
  PUTGD_COMPARE_STEADY(warned(),true,300);QCOMPARE(h.composer.state().value("revision").toInteger(),qint64(h.resident.revision));
 }
 // #2179 Sol S26: History adds an item while the Discard question is open; the person confirms. The discard names the
 // revision shown when the question opened, so the resident refuses it and nothing is discarded unseen.
 void aDiscardConfirmedAfterAnAddDiscardsNothing(){
  Harness h;h.resident.draft["title"]="Kept";h.resident.items.insert("d.png",item("d.png"));QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto* timer=new QTimer(&h.composer);timer->setInterval(20);bool added=false;
  QObject::connect(timer,&QTimer::timeout,&h.composer,[&]{
   auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());if(!box)return;timer->stop();
   auto rows=h.resident.draft.value("rows").toArray();rows.append(QJsonObject{{"historyId","d.png"},{"caption",""},{"name","d.png"},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,'0')}});
   h.resident.draft["rows"]=rows;++h.resident.revision;auto answer=h.resident.answer();answer["added"]=1;answer["leftOut"]=QJsonArray{};h.composer.showAdded(answer);added=true;
   for(auto* b:box->buttons())if(b->text()=="Discard"){b->click();break;}});
  timer->start();h.composer.findChild<QPushButton*>("pageDiscard")->click();
  QVERIFY(added);QCoreApplication::processEvents();PUTGD_TRY_VERIFY(!h.composer.state().value("blocking").toArray().isEmpty());
  QCOMPARE(h.resident.draft.value("rows").toArray().size(),4);QCOMPARE(h.resident.draft.value("title").toString(),QString("Kept"));
 }
 // #2179 Sol S27: a held save of a move answers after a read of the order another writer restored. Every row's facts
 // (its name here) stay with its own row, whatever order the window ends in.
 void rowFactsStayWithTheirRows(){
  Harness h;QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  h.resident.holdSets=true;bool moved=false;
  h.composer.command({{"action","move"},{"from",2},{"to",0}},[&](Error,QJsonObject){moved=true;});
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  auto rows=h.resident.draft.value("rows").toArray();const auto last=rows.takeAt(0);rows.append(last);h.resident.draft["rows"]=rows;++h.resident.revision;
  h.resident.holdSets=false;const int reads=int(h.resident.methods().count("page.draft:get"));h.composer.load();
  PUTGD_TRY_VERIFY(int(h.resident.methods().count("page.draft:get"))>reads);QCoreApplication::processEvents();
  h.resident.held.takeFirst()();PUTGD_TRY_VERIFY(moved);QCoreApplication::processEvents();
  for(const auto& v:h.composer.state().value("rows").toArray()){const auto row=v.toObject();QCOMPARE(row.value("name").toString(),row.value("historyId").toString());}
 }
 // #2179 Sol S35 (round 9): Edit page sends the page's rows without rowIds, even when page.inspect names some (an older
 // resident did): the resident gives them new ones, and the window keys the rows by the draft that set answers.
 void editPageSendsNoRowIds(){
  Harness h({});
  h.resident.pageInspect={{"title","Old page"},{"items",QJsonArray{QJsonObject{{"rowId","p-r7"},{"historyId","a.png"},{"name","a.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'1')},{"caption","Kept"}}}}};
  h.resident.historyDetail={{"uploadStatus","failed"},{"profileId","team"}};
  QVERIFY(h.open());
  QCOMPARE(h.command({{"action","editPage"},{"id","page-1"},{"asNew",false}}).value("editKind").toString(),QString("edit"));
  QJsonObject sent;for(const auto& c:h.resident.calls)if(c.first=="page.draft"&&c.second.value("action")=="set")sent=c.second;
  QCOMPARE(sent.value("draft").toObject().value("rows").toArray().size(),1);QVERIFY(!sent.value("draft").toObject().value("rows").toArray().first().toObject().contains("rowId"));
  const auto rowId=h.resident.draft.value("rows").toArray().first().toObject().value("rowId").toString();QVERIFY(!rowId.isEmpty()&&rowId!="p-r7");
  QCOMPARE(h.composer.state().value("rows").toArray().first().toObject().value("rowId").toString(),rowId);
 }
 // #2179 Sol S37 (round 9): before the window has read the draft, an agent's edit is refused with a reason (it could only
 // reach the window, and be answered as done without being saved); once the draft is read, the same command is saved.
 // #2179 CodeRabbit: Replace the earlier N removes the rows that were there before the add, by rowId. After another
 // writer removes one of them, it removes only the one left, never a row the add brought.
 void replaceEarlierRemovesOnlyTheEarlierRows(){
  Harness h({"a.png","b.png"});h.resident.items.insert("c.png",item("c.png"));QVERIFY(h.open());
  QVERIFY(!h.command({{"action","add"},{"historyIds",QJsonArray{"c.png"}}}).contains("error"));
  QCOMPARE(h.composer.state().value("earlier").toInt(),2);
  auto rows=h.resident.draft.value("rows").toArray();rows.removeAt(0);h.resident.draft["rows"]=rows;++h.resident.revision;
  QVERIFY(!h.command({{"action","inspect"}}).contains("error"));
  QCOMPARE(h.shownOrder(),QStringList({"b.png","c.png"}));QCOMPARE(h.composer.state().value("earlier").toInt(),1);
  QVERIFY(!h.command({{"action","replaceEarlier"},{"confirm",true}}).contains("error"));
  PUTGD_TRY_COMPARE(h.order(),QStringList{"c.png"});
 }
 // #2179 Sol CR-06: Replace the earlier N takes the rows from the add's own answer, not from the order shown. The
 // window read [a, b, c] (a draft-changed notice) before the add's answer arrived, and the person moved c up (its save
 // not yet answered): Replace still removes only a and b.
 void replaceEarlierFollowsTheAddNotTheShownOrder(){
  Harness h({"a.png","b.png"});h.resident.items.insert("c.png",item("c.png"));QVERIFY(h.open());
  h.resident.hold={"page.addToDraft"};bool added=false;
  h.composer.command({{"action","add"},{"historyIds",QJsonArray{"c.png"}}},[&](Error,QJsonObject){added=true;});
  PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  h.composer.load();PUTGD_TRY_COMPARE(h.shownOrder(),QStringList({"a.png","b.png","c.png"}));
  const auto upOf=[&](const QString& name){for(auto* b:h.composer.findChildren<QToolButton*>("pageRowMoveUp"))if(b->accessibleName().contains(name))return b;return static_cast<QToolButton*>(nullptr);};
  // The move's save is still unanswered when the add's answer arrives.
  h.resident.holdSets=true;QVERIFY(upOf("c.png"));upOf("c.png")->click();QCOMPARE(h.shownOrder(),QStringList({"a.png","c.png","b.png"}));PUTGD_TRY_COMPARE(int(h.resident.held.size()),2);
  h.resident.hold.clear();h.resident.held.takeFirst()();PUTGD_TRY_VERIFY(added);
  QCOMPARE(h.composer.state().value("earlier").toInt(),2);
  h.resident.holdSets=false;while(!h.resident.held.isEmpty())h.resident.held.takeFirst()();
  QVERIFY(!h.command({{"action","replaceEarlier"},{"confirm",true}}).contains("error"));
  PUTGD_TRY_COMPARE(h.order(),QStringList{"c.png"});
 }
 // #2179 Sol CR-04: a row whose covered copy couldn't be saved stays in the window, unavailable, saying why and what
 // to do on the row itself.
 void aCoverThatCouldntBeSavedSaysSo(){
  Harness h({"a.png","b.png"});auto lost=item("b.png",1000,false);lost["reason"]="covered_lost";h.resident.items.insert("b.png",lost);QVERIFY(h.open());
  const auto rows=h.composer.state().value("rows").toArray();QCOMPARE(rows.size(),2);
  QStringList texts;QLabel* said=nullptr;for(auto* label:h.composer.findChildren<QLabel*>("pageRowNoCopy")){texts<<label->text();if(label->text().contains("covered copy of b.png couldn't be saved"))said=label;}
  QVERIFY2(said,qPrintable(texts.join('|')));QVERIFY(!said->isHidden());QVERIFY2(said->text().contains("Remove it, or add the item again"),qPrintable(said->text()));
 }
 // #2179 CodeRabbit: the Remove question runs its own event loop. A newer draft that arrives while it is open (another
 // writer put a row first) is kept: the confirmed row is found again by rowId, and nothing else is removed or lost.
 void aRowAddedWhileRemoveAsksIsKept(){
  Harness h;h.resident.items.insert("d.png",item("d.png"));
  {auto rows=h.resident.draft.value("rows").toArray();auto b=rows[1].toObject();b["caption"]="Mine";rows[1]=b;h.resident.draft["rows"]=rows;}
  QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),3);
  auto buttons=h.composer.findChildren<QToolButton*>("pageRowRemove");std::sort(buttons.begin(),buttons.end(),[](auto* a,auto* b){return a->mapTo(a->window(),QPoint()).y()<b->mapTo(b->window(),QPoint()).y();});
  QCOMPARE(buttons.size(),3);
  int step=0;auto* timer=new QTimer(&h.composer);timer->setInterval(20);
  QObject::connect(timer,&QTimer::timeout,&h.composer,[&]{
   auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());if(!box)return;
   if(step==0){step=1;auto rows=h.resident.draft.value("rows").toArray();rows.insert(0,QJsonObject{{"historyId","d.png"},{"caption",""},{"name","d.png"},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,'0')}});
    h.resident.draft["rows"]=rows;++h.resident.revision;h.composer.load();return;}
   if(step==1&&h.shownOrder().value(0)=="d.png"){step=2;timer->stop();for(auto* b:box->buttons())if(b->text()=="Remove"){b->click();break;}}
  });
  timer->start();buttons[1]->click();
  QCOMPARE(step,2);
  PUTGD_TRY_COMPARE(h.order(),QStringList({"d.png","a.png","c.png"}));
  QCOMPARE(h.shownOrder(),QStringList({"d.png","a.png","c.png"}));
 }
 // #2179 CodeRabbit: Share names the destination as the window showed it (its fingerprint), so the resident can refuse
 // a destination changed before admission.
 void shareNamesTheDestinationItShowed(){
  Harness h({"a.png"});auto team=destination("team","passed");team["fingerprint"]="shown-fingerprint";h.resident.destinations={team};QVERIFY(h.open());
  QVERIFY(!h.command({{"action","share"}}).contains("error"));
  QJsonObject sent;for(const auto& c:h.resident.calls)if(c.first=="page.share")sent=c.second;
  QCOMPARE(sent.value("destinationFingerprint").toString(),QString("shown-fingerprint"));
 }
 void anAgentEditBeforeTheFirstReadIsRefused(){
  Harness h;h.resident.holdGets=true;h.composer.show();PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  const auto early=h.command({{"action","title"},{"text","Agent"}});
  QCOMPARE(early.value("error").toString(),QString("control_unavailable"));QCOMPARE(h.composer.state().value("title").toString(),QString());
  h.resident.holdGets=false;h.resident.held.takeFirst()();
  PUTGD_TRY_VERIFY(h.composer.state().value("loaded").toBool());
  QVERIFY(!h.command({{"action","title"},{"text","Agent"}}).contains("error"));
  PUTGD_TRY_COMPARE(h.resident.draft.value("title").toString(),QString("Agent"));
 }
 // #2179 Sol S30: before the window has read the draft, an agent's Discard is refused with a reason and nothing is sent:
 // a discard always names the revision the person saw.
 void aDiscardBeforeTheDraftLoadsIsRefused(){
  Harness h;h.resident.holdGets=true;h.composer.show();PUTGD_TRY_COMPARE(int(h.resident.held.size()),1);
  const auto out=h.command({{"action","discard"},{"confirm",true}});
  QCOMPARE(out.value("error").toString(),QString("control_unavailable"));
  QVERIFY(!h.resident.methods().contains("page.draft:discard"));QCOMPARE(h.resident.draft.value("rows").toArray().size(),3);
  h.resident.holdGets=false;h.resident.held.takeFirst()();
 }
 // #2179 Sol S34: the window's first read fails once. It reads again by itself (saying so meanwhile) and loads without
 // being reopened; a title typed before that is kept and saved on the draft the read brings.
 void aFailedFirstReadIsTriedAgain(){
  Harness h;h.resident.failGets=1;h.composer.show();
  PUTGD_TRY_VERIFY(h.resident.methods().contains("page.draft:get"));QCoreApplication::processEvents();
  bool said=false;for(const auto& v:h.composer.state().value("notes").toArray())said|=v.toObject().value("text").toString().startsWith("Couldn't read the album");
  QVERIFY(said);QVERIFY(!h.composer.state().value("loaded").toBool());
  auto* title=h.composer.findChild<QLineEdit*>("pageTitle");title->setFocus();QTest::keyClicks(title,"Early");
  PUTGD_TRY_VERIFY(h.composer.state().value("loaded").toBool());
  PUTGD_TRY_COMPARE(h.resident.draft.value("title").toString(),QString("Early"));QCOMPARE(title->text(),QString("Early"));
  QCOMPARE(h.composer.state().value("rows").toArray().size(),3);
 }
 // A destination the person chose for the draft that can no longer show pages (or is gone) stays chosen and
 // blocks Share; the page never goes to another bucket on its own (council round 2: a wrong-bucket share is silent).
 void aChosenDestinationNeverSilentlySwitches(){
  Harness h({"a.png"});h.resident.draft["profileId"]="team";
  auto other=destination("other","passed");other["label"]="Other bucket";
  auto broken=destination("team","passed");broken["pageUnavailable"]="This destination type can't show put.gd pages.";
  h.resident.destinations={broken,other};h.resident.defaultProfile="other";QVERIFY(h.open());
  const auto state=h.composer.state();QCOMPARE(state.value("destination").toObject().value("profileId").toString(),QString("team"));
  QVERIFY(!state.value("shareEnabled").toBool());QVERIFY(state.value("shareReason").toString().contains("can't show an album any more"));
  QCOMPARE(h.command({{"action","share"}}).value("error").toString(),QString("control_unavailable"));QVERIFY(h.resident.shared.isEmpty());
  // Gone from Settings altogether: still not switched.
  h.resident.destinations={other};h.composer.load();
  PUTGD_TRY_VERIFY(h.composer.state().value("shareReason").toString().startsWith("The destination this album was going to is gone."));
  QCOMPARE(h.composer.state().value("destination").toObject().value("profileId").toString(),QString("team"));QVERIFY(h.resident.shared.isEmpty());
 }
 // ui.page: every action the window offers, as an agent drives it; questions are answered, then acted on with confirm.
 void uiPageDrivesEveryAction(){
  Harness h({"a.png","b.png"});h.resident.items.insert("c.png",item("c.png"));h.resident.items.insert("gone.png",item("gone.png",1000,false));
  h.resident.destinations.append(QJsonObject{{"profileId","other"},{"label","Other bucket"},{"provider","s3"},{"check",QJsonObject{{"state","passed"}}},{"encrypt",QJsonObject{{"available",true},{"mode","off"}}}});
  QVERIFY(h.open());
  QCOMPARE(h.command({{"action","inspect"}}).value("rows").toArray().size(),2);
  QCOMPARE(h.command({{"action","bogus"}}).value("error").toString(),QString("invalid_request"));
  QCOMPARE(h.command({{"action","move"},{"from",0},{"to",1},{"extra",1}}).value("error").toString(),QString("invalid_request"));
  auto out=h.command({{"action","add"},{"historyIds",QJsonArray{"c.png","gone.png"}}});QCOMPARE(out.value("added").toInt(),2);QCOMPARE(out.value("earlier").toInt(),2);
  QCOMPARE(h.command({{"action","move"},{"from",2},{"to",0}}).value("rows").toArray().first().toObject().value("historyId").toString(),QString("c.png"));PUTGD_TRY_COMPARE(h.order().first(),QString("c.png"));
  h.command({{"action","caption"},{"index",0},{"text","First"}});PUTGD_TRY_COMPARE(h.resident.draft.value("rows").toArray().first().toObject().value("caption").toString(),QString("First"));
  h.command({{"action","title"},{"text","Guide"}});PUTGD_TRY_COMPARE(h.resident.draft.value("title").toString(),QString("Guide"));
  h.command({{"action","destination"},{"profileId","other"}});PUTGD_TRY_COMPARE(h.resident.draft.value("profileId").toString(),QString("other"));
  QCOMPARE(h.command({{"action","destination"},{"profileId","missing"}}).value("error").toString(),QString("page_unavailable"));
  h.command({{"action","encrypt"},{"on",true}});PUTGD_TRY_COMPARE(h.resident.draft.value("encrypt"),QJsonValue(true));
  // A row without a copy can only be removed; removing a captioned row asks first.
  QCOMPARE(h.command({{"action","caption"},{"index",3},{"text","x"}}).value("error").toString(),QString("control_unavailable"));
  QCOMPARE(h.command({{"action","removeUnavailable"}}).value("rows").toArray().size(),3);
  out=h.command({{"action","remove"},{"index",0}});QVERIFY(out.contains("confirm"));QCOMPARE(out.value("state").toObject().value("rows").toArray().size(),3);
  QCOMPARE(h.command({{"action","remove"},{"index",0},{"confirm",true}}).value("rows").toArray().size(),2);PUTGD_TRY_COMPARE(h.order(),QStringList({"a.png","b.png"}));
  // Discard asks while the title has text, then discards.
  QVERIFY(h.command({{"action","discard"}}).contains("confirm"));QVERIFY(!h.resident.methods().contains("page.draft:discard"));
  h.command({{"action","discard"},{"confirm",true}});PUTGD_TRY_VERIFY(h.resident.methods().contains("page.draft:discard"));PUTGD_TRY_COMPARE(h.composer.state().value("rows").toArray().size(),0);
  // replaceEarlier after an add removes the rows that were there before.
  h.command({{"action","add"},{"historyIds",QJsonArray{"a.png"}}});out=h.command({{"action","add"},{"historyIds",QJsonArray{"b.png","c.png"}}});QCOMPARE(out.value("earlier").toInt(),1);
  QCOMPARE(h.command({{"action","replaceEarlier"}}).value("rows").toArray().size(),2);PUTGD_TRY_COMPARE(h.order(),QStringList({"b.png","c.png"}));
  // Edit as new page of a shared page: its manifest becomes the draft, encrypted as it was, from its own bundle.
  h.command({{"action","discard"},{"confirm",true}});PUTGD_TRY_COMPARE(h.composer.state().value("rows").toArray().size(),0);
  h.resident.pageInspect={{"title","Old page"},{"encrypted",true},{"items",QJsonArray{QJsonObject{{"historyId","a.png"},{"name","a.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'1')},{"caption","Kept"}}}}};
  h.resident.historyDetail={{"uploadStatus","uploaded"},{"profileId","team"}};
  out=h.command({{"action","editPage"},{"id","page-1"},{"asNew",false}});QCOMPARE(out.value("editKind").toString(),QString("edit"));
  h.command({{"action","discard"},{"confirm",true}});PUTGD_TRY_COMPARE(h.composer.state().value("rows").toArray().size(),0);
  out=h.command({{"action","editPage"},{"id","page-1"}});QCOMPARE(out.value("editKind").toString(),QString("editAsNew"));QCOMPARE(out.value("encrypt").toObject().value("checked").toBool(),true);
  QCOMPARE(h.resident.draft.value("rows").toArray().first().toObject().value("pageSource").toString(),QString("page-1"));
  QVERIFY(out.value("notes").toArray().last().toObject().value("text").toString().startsWith("Sharing makes a new link."));
  // Share, then the window closes.
  out=h.command({{"action","share"}});QCOMPARE(out.value("operationId").toString(),QString("page-operation"));PUTGD_TRY_VERIFY(!h.composer.isVisible());
  QVERIFY(h.open());QCOMPARE(h.command({{"action","close"}}).value("open").toBool(),false);
 }
 // #2288: on a 1080p screen the window opens as tall as its rows need (six show whole, one isn't a big empty window),
 // twenty take 85% of the height and scroll, rows added while it's open make it taller, and a size the person gave it
 // stays the next time it opens.
 void opensAtItsRowsSizeAndKeepsAChosenSize(){
  const QSize room(1920,1040);const int tallest=int(room.height()*PageComposer::heightShare);
  const auto names=[](int n){QStringList out;for(int i=0;i<n;++i)out<<QStringLiteral("capture-%1.png").arg(i+1);return out;};
  const auto scrolls=[](PageComposer& c){return c.findChild<QScrollArea*>("pageItemsScroll")->verticalScrollBar()->maximum()>0;};
  int one=0;
  {Harness h(names(1));h.composer.setScreenRoom(room);QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),1);
   PUTGD_VERIFY_STEADY(!scrolls(h.composer),100);one=h.composer.height();
   // History adds five more while it's open: it grows to show them, still without scrolling.
   for(const auto& n:names(6).mid(1))h.resident.items.insert(n,item(n));
   QVERIFY(h.command({{"action","add"},{"historyIds",QJsonArray::fromStringList(names(6).mid(1))}}).value("error").isUndefined());
   PUTGD_TRY_VERIFY(h.composer.height()>one);PUTGD_TRY_VERIFY(!scrolls(h.composer));
   // Maximized and restored, its size is still its own: more rows still make it taller (Sol S6).
   const int six=h.composer.height();h.composer.showMaximized();PUTGD_TRY_VERIFY(h.composer.isMaximized());PUTGD_VERIFY_STEADY(h.composer.isMaximized(),150);
   h.composer.showNormal();PUTGD_TRY_VERIFY(!h.composer.isMaximized());PUTGD_TRY_COMPARE(h.composer.height(),six);
   for(const auto& n:names(8).mid(6))h.resident.items.insert(n,item(n));
   QVERIFY(h.command({{"action","add"},{"historyIds",QJsonArray::fromStringList(names(8).mid(6))}}).value("error").isUndefined());
   PUTGD_TRY_VERIFY(h.composer.height()>six);QVERIFY(!h.composer.state().value("window").toObject().value("sizeChosen").toBool());}
  {Harness h(names(6));h.composer.setScreenRoom(room);QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),6);
   PUTGD_VERIFY_STEADY(!scrolls(h.composer),100);QVERIFY(h.composer.height()>one);QVERIFY(h.composer.height()<=tallest);
   // The person sizes it; closed and opened again it keeps that size.
   h.composer.resize(h.composer.width()+120,h.composer.height()-60);const auto chosen=h.composer.size();
   h.composer.close();QVERIFY(h.open());PUTGD_COMPARE_STEADY(h.composer.size(),chosen,100);}
  {Harness h(names(20));h.composer.setScreenRoom(room);QVERIFY(h.open());PUTGD_TRY_COMPARE(h.captions().size(),20);
   PUTGD_TRY_COMPARE(h.composer.height(),tallest);QVERIFY(scrolls(h.composer));}
 }
};
QTEST_MAIN(PageComposerGui)
#include "test_page_composer.moc"
