// #2179 Share as one page: the composer against a scripted resident, with randomized interleavings of the person's
// edits, other writers' changes, reads, saves, adds, Edit page, Share and Discard, and the resident's answers delayed,
// reordered and repeated. Two failures here are silent and costly, and every earlier round found another path to them:
//  1. Typed text lost: a title or caption the person typed is in neither the window, nor any draft the resident saved,
//     nor a shared page (unless its row was removed).
//  2. A page shared somewhere the person didn't see: every page.share names the destination the window showed when Share
//     was selected, and the draft it takes holds the items, in the order, the window showed then.
// CI runs a fixed list of seeds. PUTGD_INTERLEAVINGS=<count> (and optionally PUTGD_INTERLEAVING_SEED=<first>,
// PUTGD_INTERLEAVING_STEPS=<steps>) runs a long one; a failure prints its seed and steps.
#include <QApplication>
#include <QFocusEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTest>
#include <algorithm>
#include <random>
#include "ui/PageComposer.h"
#include "ui/UiSession.h"
using namespace putgd;
namespace {
QJsonObject destination(const QString& id){
 return {{"profileId",id},{"label",id+" bucket"},{"provider","s3"},{"check",QJsonObject{{"state","passed"}}},{"encrypt",QJsonObject{{"available",true},{"mode","off"},{"passphraseLoaded",true}}},{"deletionUrl",true}};
}
QJsonObject emptyDraft(){return {{"title",""},{"profileId",""},{"encrypt",QJsonValue::Null},{"rows",QJsonArray{}},{"fromPage",""},{"editKind",""}};}
QJsonObject row(const QString& id,const QString& caption={},const QString& pageSource={}){
 QJsonObject r{{"historyId",id},{"caption",caption},{"name",id+".png"},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,'0')}};if(!pageSource.isEmpty())r["pageSource"]=pageSource;return r;
}
QStringList ids(const QJsonArray& rows){QStringList out;for(const auto& v:rows)out<<v.toObject().value("historyId").toString();return out;}
// The resident: one draft and its revision, decided when each request arrives (as the resident handles them in turn);
// the answers wait in `pending` until the run delivers them, in any order, some twice.
class Resident final:public SessionClient {
public:
 Resident():SessionClient(QString()){}
 QJsonObject draft=emptyDraft();qint64 revision=1;QJsonArray destinations{destination("team"),destination("other"),destination("third")};QString defaultProfile="team";
 struct Pending {QString what;std::function<void()> deliver;};
 QList<Pending> pending;
 // Every title and caption the resident ever saved, and every shared page's draft.
 QSet<QString> stored;QList<QJsonObject> sharedPages;
 // Set by the run: the check made when a page.share would be taken; returns why it is wrong, or empty.
 std::function<QString(const QJsonObject& params)> shareCheck;QStringList violations;
 int requests=0;
 RequestId request(const QString& method,const QJsonObject& params,QObject* receiver,Reply reply)override{
  ++requests;QPointer<QObject> guard(receiver);Error error;const auto out=handle(method,params,error);
  pending.append({method+(params.contains("action")?":"+params.value("action").toString():QString()),[guard,reply,error,out]{if(guard)reply(error,out);}});
  return RequestId(requests);
 }
 void abandon(RequestId)override{}
 QJsonObject answer()const{
  QJsonArray resolved;for(const auto& v:draft.value("rows").toArray())resolved.append(QJsonObject{{"available",true},{"uploadedName",v.toObject().value("name").toString()}});
  return {{"revision",double(revision)},{"draft",draft},{"rows",resolved},{"destinations",destinations},{"defaultProfileId",defaultProfile}};
 }
 void remember(){stored.insert(draft.value("title").toString());for(const auto& v:draft.value("rows").toArray())stored.insert(v.toObject().value("caption").toString());}
 // Other writers (an agent, History), straight on the resident's draft.
 void foreignCaption(int at,const QString& text){auto rows=draft.value("rows").toArray();if(at>=rows.size())return;auto r=rows[at].toObject();r["caption"]=text;rows[at]=r;draft["rows"]=rows;++revision;}
 void foreignRemove(int at){auto rows=draft.value("rows").toArray();if(at>=rows.size())return;rows.removeAt(at);draft["rows"]=rows;++revision;}
 void foreignAdd(const QString& id){auto rows=draft.value("rows").toArray();if(ids(rows).contains(id))return;rows.append(row(id));draft["rows"]=rows;++revision;}
private:
 QJsonObject conflict(Error& error){error={"page_draft_conflict","The draft changed.",{{"current",answer()}}};return {};}
 QJsonObject handle(const QString& method,const QJsonObject& p,Error& error){
  if(method=="page.draft"){
   const auto action=p.value("action").toString();
   if(action=="get")return answer();
   if(action=="set"){if(p.value("revision").toInteger(-2)!=revision)return conflict(error);draft=p.value("draft").toObject();++revision;remember();return answer();}
   if(action=="discard"){if(p.contains("revision")&&p.value("revision").toInteger(-2)!=revision)return conflict(error);draft=emptyDraft();++revision;return {{"revision",double(revision)}};}
  }
  if(method=="page.addToDraft"){
   auto rows=draft.value("rows").toArray();int added=0;for(const auto& id:p.value("historyIds").toArray())if(!ids(rows).contains(id.toString())){rows.append(row(id.toString()));++added;}
   draft["rows"]=rows;++revision;auto out=answer();out["added"]=added;out["leftOut"]=QJsonArray{};return out;
  }
  if(method=="page.share"){
   if(p.value("revision").toInteger(-2)!=revision)return conflict(error);
   if(shareCheck)if(const auto why=shareCheck(p);!why.isEmpty())violations<<why;
   auto page=draft;page["sharedTo"]=p.value("profileId");sharedPages<<page;draft=emptyDraft();++revision;return {{"operationId",QStringLiteral("page-%1").arg(sharedPages.size())}};
  }
  if(method=="history.detail")return {{"uploadStatus","uploaded"},{"profileId","third"}};
  if(method=="page.inspect")return {{"title","Old page"},{"items",QJsonArray{QJsonObject{{"historyId","p1"},{"name","p1.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'0')},{"caption","Kept"}}}}};
  error={"unknown_method","Not part of this test.",{}};return {};
 }
};
struct Run {
 Resident resident;UiSession session{resident};PageComposer composer{session};
 std::mt19937 random;QStringList log;int typed=0;
 // What the person typed last into each field (the title, or a caption by its item), still owed somewhere.
 QHash<QString,QString> owed;
 // Every "couldn't be kept" line the window showed: a caption typed on a row another writer removed may be lost only
 // when the window names it.
 QStringList named;
 void notice(){for(const auto& line:composer.state().value("blocking").toArray()){const auto text=line.toObject().value("text").toString();if(text.contains("couldn't be kept")&&!named.contains(text))named<<text;}}
 // What the window showed when Share was last selected, while that Share is outstanding.
 struct Click {QString profile;QStringList items;};std::optional<Click> click;
 explicit Run(unsigned seed):random(seed){
  resident.draft["rows"]=QJsonArray{row("a"),row("b"),row("c")};
  resident.shareCheck=[this](const QJsonObject& p){
   if(!click)return QStringLiteral("page.share with no Share selected");
   const auto c=*click;click.reset();
   if(p.value("profileId").toString()!=c.profile)return QStringLiteral("shared to %1, the window showed %2").arg(p.value("profileId").toString(),c.profile);
   if(ids(resident.draft.value("rows").toArray())!=c.items)return QStringLiteral("shared items %1, the window showed %2").arg(ids(resident.draft.value("rows").toArray()).join(','),c.items.join(','));
   return QString();
  };
 }
 int pick(int n){return n<=0?0:std::uniform_int_distribution<int>(0,n-1)(random);}
 QLineEdit* title(){return composer.findChild<QLineEdit*>("pageTitle");}
 QList<QPlainTextEdit*> captions(){auto list=composer.findChildren<QPlainTextEdit*>("pageRowCaption");std::sort(list.begin(),list.end(),[](auto* a,auto* b){return a->mapTo(a->window(),QPoint()).y()<b->mapTo(b->window(),QPoint()).y();});return list;}
 QStringList shownIds(){QStringList out;for(const auto& r:composer.state().value("rows").toArray())out<<r.toObject().value("historyId").toString();return out;}
 void focusOut(){QFocusEvent out(QEvent::FocusOut);if(auto* t=title())QCoreApplication::sendEvent(t,&out);}
 void deliver(int at,bool twice=false){if(at<0||at>=resident.pending.size())return;auto p=resident.pending.takeAt(at);log<<"deliver "+p.what+(twice?" twice":"");p.deliver();notice();if(twice){p.deliver();notice();}}
 // Every command and Edit page request is answered once (an agent waiting on one that never answers is stuck).
 int asked=0,answered=0;
 void command(const QJsonObject& params){log<<"command "+QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact));++asked;composer.command(params,[this,once=std::make_shared<bool>(false)](Error,QJsonObject){if(!std::exchange(*once,true))++answered;});}
 QString token(const QString& kind){return QStringLiteral("%1%2").arg(kind).arg(++typed);}
 void typeInto(QWidget* field,const QString& text){field->setFocus();if(auto* line=qobject_cast<QLineEdit*>(field))line->selectAll();else if(auto* box=qobject_cast<QPlainTextEdit*>(field))box->selectAll();QTest::keyClicks(field,text);}
 void step(){
  // A window closed by a page it shared is opened again, as the person would.
  if(!composer.isVisible()){log<<"open";composer.show();}
  switch(pick(20)){
   case 0:case 1:case 2:case 3:deliver(pick(int(resident.pending.size())));break;
   case 4:deliver(pick(int(resident.pending.size())),pick(4)==0);break;
   case 5:{auto* t=title();if(!t||t->isReadOnly())break;const auto text=token("T");typeInto(t,text);log<<"type title "+text;if(t->text()==text)owed["title"]=text;break;}
   case 6:case 7:{const auto list=captions();const auto shown=shownIds();if(list.isEmpty()||list.size()!=shown.size())break;const int at=pick(int(list.size()));if(list[at]->isReadOnly())break;
    const auto text=token("C");typeInto(list[at],text);log<<"type caption "+shown[at]+" "+text;if(list[at]->toPlainText()==text)owed[shown[at]]=text;break;}
   case 8:{const int n=int(shownIds().size());if(n>1)command({{"action","move"},{"from",pick(n)},{"to",pick(n)}});break;}
   case 9:{const auto shown=shownIds();if(shown.isEmpty()||title()->isReadOnly())break;const int at=pick(int(shown.size()));owed.remove(shown[at]);command({{"action","remove"},{"index",at},{"confirm",true}});break;}
   case 10:{static const QStringList ids{"team","other","third"};command({{"action","destination"},{"profileId",ids[pick(3)]}});break;}
   case 11:command({{"action","encrypt"},{"on",pick(2)==0}});break;
   case 12:{const auto state=composer.state();if(!state.value("shareEnabled").toBool())break;
    click=Click{state.value("destination").toObject().value("profileId").toString(),shownIds()};log<<"share to "+click->profile+" "+click->items.join(',');
    ++asked;composer.command({{"action","share"}},[this,once=std::make_shared<bool>(false)](Error error,QJsonObject){if(!std::exchange(*once,true))++answered;if(error)click.reset();});break;}
   case 13:if(!title()->isReadOnly()){log<<"discard";owed.clear();command({{"action","discard"},{"confirm",true}});}break;
   case 14:{const auto rows=resident.draft.value("rows").toArray();if(rows.isEmpty())break;const int at=pick(int(rows.size()));
    if(pick(2)==0){const auto text=token("F");log<<"foreign caption "+ids(rows)[at]+" "+text;resident.foreignCaption(at,text);}
    else{log<<"foreign remove "+ids(rows)[at];resident.foreignRemove(at);}break;}
   case 15:{static const QStringList more{"d","e","f","g"};const auto id=more[pick(4)];if(pick(2)==0){log<<"foreign add "+id;resident.foreignAdd(id);}else command({{"action","add"},{"historyIds",QJsonArray{id}}});break;}
   case 16:{static const QStringList ids{"team","other","third"};resident.defaultProfile=ids[pick(3)];log<<"default "+resident.defaultProfile;break;}
   case 17:log<<"read";if(pick(2)==0)composer.load();else command({{"action","inspect"}});break;
   case 18:log<<"edit page";++asked;composer.editPage("page-1",[this,once=std::make_shared<bool>(false)](Error){if(!std::exchange(*once,true))++answered;},pick(2)==0);break;
   case 19:if(pick(2)==0){log<<"focus out";focusOut();}else{log<<"draft changed";session.applySnapshot(QJsonObject{{"pageDraft",QJsonObject{{"revision",double(resident.revision)},{"rows",resident.draft.value("rows").toArray().size()},{"typed",true}}}});}break;
  }
  QCoreApplication::processEvents();notice();
 }
 // Every typed text still owed is in the window, in a draft the resident saved, or on a shared page.
 QString lost(){
  QSet<QString> shown{composer.state().value("title").toString()};for(const auto& r:composer.state().value("rows").toArray())shown.insert(r.toObject().value("caption").toString());
  QSet<QString> shared;for(const auto& page:resident.sharedPages){shared.insert(page.value("title").toString());for(const auto& r:page.value("rows").toArray())shared.insert(r.toObject().value("caption").toString());}
  for(auto it=owed.cbegin();it!=owed.cend();++it){
   if(shown.contains(*it)||resident.stored.contains(*it)||shared.contains(*it))continue;
   const bool said=it.key()!="title"&&std::any_of(named.cbegin(),named.cend(),[&](const QString& text){return text.contains(it.key()+".png");});
   if(!said)return QStringLiteral("typed %1 (%2) was lost").arg(*it,it.key());
  }
  return {};
 }
 // Everything answered, every edit saved: the run settles, or it is stuck.
 bool settle(){
  for(int round=0;round<400;++round){
   focusOut();QCoreApplication::processEvents();notice();
   if(resident.pending.isEmpty()){const int before=resident.requests;QCoreApplication::processEvents();focusOut();QCoreApplication::processEvents();if(resident.pending.isEmpty()&&resident.requests==before)return true;continue;}
   deliver(0);
  }
  return false;
 }
};
QString runSeed(unsigned seed,int steps,QStringList* log){
 Run run(seed);run.composer.show();
 const auto done=[&](const QString& why){if(log)*log=run.log;return why;};
 if(!run.settle())return done("never settled at start");
 for(int i=0;i<steps;++i){
  run.step();
  if(!run.resident.violations.isEmpty())return done(run.resident.violations.first());
  if(const auto why=run.lost();!why.isEmpty())return done(why);
 }
 if(!run.settle())return done("never settled");
 if(!run.resident.violations.isEmpty())return done(run.resident.violations.first());
 if(const auto why=run.lost();!why.isEmpty())return done(why);
 if(run.composer.isVisible()&&!run.composer.state().value("loaded").toBool())return done("the window never loaded");
 if(run.answered!=run.asked)return done(QStringLiteral("%1 of %2 requests never answered").arg(run.asked-run.answered).arg(run.asked));
 // Settled and open, after one more read (other writers changed the resident without telling the window): the window
 // shows what the resident holds, so nothing typed is waiting on a save that never comes.
 if(run.composer.isVisible()){
  run.log<<"final read";run.composer.load();if(!run.settle())return done("never settled after the final read");
  if(const auto why=run.lost();!why.isEmpty())return done(why);
  const auto state=run.composer.state();
  if(state.value("title").toString()!=run.resident.draft.value("title").toString())return done(QStringLiteral("settled with title %1, resident holds %2").arg(state.value("title").toString(),run.resident.draft.value("title").toString()));
  QStringList mine,theirs;for(const auto& r:state.value("rows").toArray())mine<<r.toObject().value("historyId").toString()+"="+r.toObject().value("caption").toString();
  for(const auto& r:run.resident.draft.value("rows").toArray())theirs<<r.toObject().value("historyId").toString()+"="+r.toObject().value("caption").toString();
  if(mine!=theirs)return done(QStringLiteral("settled showing %1, resident holds %2").arg(mine.join(','),theirs.join(',')));
 }
 return {};
}
}
class PageComposerInterleavings:public QObject {
 Q_OBJECT
private slots:
 void typedTextIsNeverLostAndPagesGoWhereShown(){
  const int count=qEnvironmentVariableIsSet("PUTGD_INTERLEAVINGS")?qEnvironmentVariableIntValue("PUTGD_INTERLEAVINGS"):60;
  const unsigned first=qEnvironmentVariableIsSet("PUTGD_INTERLEAVING_SEED")?unsigned(qEnvironmentVariableIntValue("PUTGD_INTERLEAVING_SEED")):1;
  const int steps=qEnvironmentVariableIsSet("PUTGD_INTERLEAVING_STEPS")?qEnvironmentVariableIntValue("PUTGD_INTERLEAVING_STEPS"):40;
  int failures=0;QString firstFailure;
  for(unsigned seed=first;seed<first+unsigned(count);++seed){
   QStringList log;const auto why=runSeed(seed,steps,&log);
   if(why.isEmpty())continue;
   if(++failures==1){firstFailure=QStringLiteral("seed %1: %2").arg(seed).arg(why);qWarning("seed %u steps:\n  %s",seed,qPrintable(log.join("\n  ")));}
   qWarning("interleaving seed %u failed: %s",seed,qPrintable(why));
   if(!qEnvironmentVariableIsSet("PUTGD_INTERLEAVINGS"))break;
  }
  qInfo("interleavings: %d seeds x %d steps, %d failed",count,steps,failures);
  QVERIFY2(failures==0,qPrintable(firstFailure));
 }
};
QTEST_MAIN(PageComposerInterleavings)
#include "test_page_composer_interleavings.moc"
