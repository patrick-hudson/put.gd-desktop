// #2179 Share as one page: the composer against a scripted resident, with randomized interleavings of the person's and an
// agent's edits (typing back to an earlier value included), other writers' changes (one even after a save committed),
// reads, saves, adds, Edit page, returned drafts, Share (admitted or refused) and Discard, with the resident's answers
// delayed, reordered and repeated at random later moments. Rows include repeats of one History item and covered copies.
// Three failures here are silent and costly, and every earlier round found another path to them:
//  1. Typed text lost: the latest value the person or an agent gave a field (the title, or one row's caption by its
//     rowId) is what the resident ends with, unless another writer changed that field after it was saved, or its row was
//     removed (then, if it was never saved, the window named it).
//  2. A page shared somewhere or with content the person didn't see: every page the resident shares is the snapshot it
//     admitted, and that snapshot is what the window showed when Share was selected: the destination, Encrypt, the
//     title, the rows in that order and each row's caption, with no other writer's change since. In the sweep, some
//     shares are admitted only after their item lookup, as the resident's compare-and-swap does (#2179 round 9): a
//     draft changed meanwhile (by another writer) shares nothing.
//  3. A draft discarded that the person didn't see: no other writer changed it since Discard was confirmed.
// The run settles at the end: every request answered, and the window shows exactly what the resident holds.
// PR CI runs every seed that ever failed. PUTGD_INTERLEAVINGS=<count> (with PUTGD_INTERLEAVING_SEED=<first> and
// PUTGD_INTERLEAVING_STEPS=<steps>) runs a sweep, which is where the random depth is; a failure prints its steps.
#include <QApplication>
#include <QElapsedTimer>
#include <QFocusEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTimer>
#include <QPushButton>
#include <QMessageBox>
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
// Across the run's seeds, for its summary: pages shared, and shares admitted late that were shared or refused (the
// compare-and-swap found the draft changed).
struct Tally {int shared=0,lateShared=0,lateRefused=0;} tally;
QJsonObject emptyDraft(){return {{"title",""},{"profileId",""},{"encrypt",QJsonValue::Null},{"rows",QJsonArray{}},{"fromPage",""},{"editKind",""}};}
// The row's handle in this test: the resident's rowId (#2179 Sol S31). File names repeat, as they do in History.
QString key(const QJsonObject& row){return row.value("rowId").toString();}
// A row's resolved name carries its rowId ("a.png#r5"), so a fact shown on the wrong row is seen (Sol S27).
QString plainName(const QString& shown){return shown.section('#',0,0);}
QStringList keys(const QJsonArray& rows){QStringList out;for(const auto& v:rows)out<<key(v.toObject());return out;}
// The resident: one draft and its revision, decided when each request arrives (as the resident handles them in turn);
// the answers wait in `pending` until the run delivers them, in any order, some again later.
class Resident final:public SessionClient {
public:
 Resident():SessionClient(QString()){}
 QJsonObject draft=emptyDraft();qint64 revision=1;QJsonArray destinations{destination("team"),destination("other"),destination("third")};QString defaultProfile="team";
 int made=0;
 QJsonObject row(const QString& id,char sha='0'){++made;return {{"rowId",QStringLiteral("r%1").arg(made)},{"historyId",id},{"caption",""},{"name",id+".png"},{"type","image/png"},{"bytes",1000},{"sha256",QString(64,sha)}};}
 struct Pending {QString what;std::function<void()> deliver;};
 QList<Pending> pending;QList<QJsonObject> sharedPages;
 // The revision the last other writer's change made (a change the window didn't make).
 qint64 lastForeign=0;
 // Hooks the run sets: each draft the window saved; each other writer's change of a field; checks of a share or discard
 // about to be taken (why it is wrong, or empty); a discard taken.
 std::function<void(const QJsonObject&)> saved;std::function<void(const QString& field,bool removed)> foreignChanged;
 std::function<QString(const QJsonObject&)> shareCheck,discardCheck;std::function<void()> discarded;
 QStringList violations;int requests=0;
 // Random choices the resident makes (a conflict after a commit, a refused share), from the run's generator.
 std::function<int(int)> pick;
 // Sweep runs: whether this share, its revision checked on arrival, is admitted only when its answer is delivered, after
 // whatever happened to the draft in between (#2179 round 9). Its own generator, so the listed seeds replay as before.
 std::function<bool()> lateAdmission;
 RequestId request(const QString& method,const QJsonObject& params,QObject* receiver,Reply reply)override{
  ++requests;QPointer<QObject> guard(receiver);
  if(method=="page.share"&&lateAdmission&&expected(params)==revision&&lateAdmission()){
   // The compare-and-swap at admission: still this revision with these rows, or nothing is shared. Decided once; an
   // answer delivered again is the same answer.
   auto decided=std::make_shared<std::optional<std::pair<Error,QJsonObject>>>();
   pending.append({"page.share (admitted later)",[this,guard,reply,params,decided,at=revision,rows=keys(draft.value("rows").toArray())]{
    if(!*decided){Error e;const bool moved=revision!=at||keys(draft.value("rows").toArray())!=rows;const auto out=moved?conflict(e):admit(params,e);
     if(moved)++tally.lateRefused;else if(!e)++tally.lateShared;*decided=std::make_pair(e,out);}
    if(guard)reply((*decided)->first,(*decided)->second);}});
   return RequestId(requests);
  }
  Error error;const auto out=handle(method,params,error);
  pending.append({method+(params.contains("action")?":"+params.value("action").toString():QString()),[guard,reply,error,out]{if(guard)reply(error,out);}});
  return RequestId(requests);
 }
 void abandon(RequestId)override{}
 QJsonObject answer()const{
  QJsonArray resolved;for(const auto& v:draft.value("rows").toArray())resolved.append(QJsonObject{{"available",true},{"uploadedName",v.toObject().value("name").toString()+"#"+v.toObject().value("rowId").toString()}});
  return {{"revision",double(revision)},{"draft",draft},{"rows",resolved},{"destinations",destinations},{"defaultProfileId",defaultProfile}};
 }
 static QString source(const QJsonObject& r){return r.value("historyId").toString()+"|"+r.value("sha256").toString();}
 // As the resident (Sol S25): a row keeps its rowId only when the draft now holds that rowId on the same source; any
 // other (a rowId the draft doesn't hold, a removed row's, one moved to another source, a repeat) gets a new one.
 QJsonObject stamped(QJsonObject next)const{
  QHash<QString,QString> held;for(const auto& v:draft.value("rows").toArray())held.insert(v.toObject().value("rowId").toString(),source(v.toObject()));
  auto rows=next.value("rows").toArray();QSet<QString> used;
  for(qsizetype i=0;i<rows.size();++i){auto r=rows[i].toObject();const auto id=r.value("rowId").toString();
   if(!id.isEmpty()&&!used.contains(id)&&held.contains(id)&&held.value(id)==source(r)){used.insert(id);continue;}
   r["rowId"]=QStringLiteral("r%1").arg(++const_cast<Resident*>(this)->made);used.insert(r["rowId"].toString());rows[i]=r;}
  next["rows"]=rows;return next;}
 // An agent's set that reuses or swaps rowIds: two rows trade them, or a row is sent under a removed row's rowId.
 QStringList removedIds;
 bool agentSet(){auto rows=draft.value("rows").toArray();if(rows.isEmpty())return false;
  const auto before=draft;
  if(rows.size()>1&&pick(2)==0){const int a=pick(int(rows.size())),b=(a+1)%int(rows.size());auto ra=rows[a].toObject(),rb=rows[b].toObject();const auto id=ra.value("rowId");ra["rowId"]=rb.value("rowId");rb["rowId"]=id;rows[a]=ra;rows[b]=rb;}
  else if(!removedIds.isEmpty()){auto r=rows[0].toObject();r["rowId"]=removedIds[pick(int(removedIds.size()))];rows[0]=r;}
  else return false;
  auto next=draft;next["rows"]=rows;draft=stamped(next);lastForeign=++revision;
  // Rows whose rowId went away are gone, as far as the window's edits of them go; a rowId that stayed on another row of
  // the same source now has that row's caption (another writer's change of it).
  QHash<QString,QString> now;for(const auto& v:draft.value("rows").toArray())now.insert(key(v.toObject()),v.toObject().value("caption").toString());
  for(const auto& v:before.value("rows").toArray()){const auto id=key(v.toObject());
   if(!now.contains(id)){removedIds<<id;if(foreignChanged)foreignChanged(id,true);}
   else if(now.value(id)!=v.toObject().value("caption").toString()&&foreignChanged)foreignChanged(id,false);}
  return true;}
 // Other writers (an agent, History), straight on the resident's draft.
 void foreignCaption(int at,const QString& text){auto rows=draft.value("rows").toArray();if(at>=rows.size())return;auto r=rows[at].toObject();r["caption"]=text;rows[at]=r;draft["rows"]=rows;lastForeign=++revision;if(foreignChanged)foreignChanged(key(r),false);}
 void foreignRemove(int at){auto rows=draft.value("rows").toArray();if(at>=rows.size())return;const auto gone=rows.takeAt(at).toObject();removedIds<<key(gone);draft["rows"]=rows;lastForeign=++revision;if(foreignChanged)foreignChanged(key(gone),true);}
 void foreignTitle(const QString& text){draft["title"]=text;lastForeign=++revision;if(foreignChanged)foreignChanged("title",false);}
 // Repeats of one History item are allowed, and a covered copy has other bytes.
 void foreignAdd(const QString& id,char sha){auto rows=draft.value("rows").toArray();rows.append(row(id,sha));draft["rows"]=rows;lastForeign=++revision;}
 // A page that didn't share gives its draft back (Cancel at the sensitive text check), with an item newly covered.
 // As the resident: only into an empty draft (no rows, no title).
 bool returnDraft(){if(sharedPages.isEmpty()||!draft.value("rows").toArray().isEmpty()||!draft.value("title").toString().trimmed().isEmpty())return false;auto back=sharedPages.last();back.remove("sharedTo");back.remove("sharedEncrypt");auto rows=back.value("rows").toArray();if(rows.isEmpty())return false;
  auto r=rows[0].toObject();r["sha256"]=QString(64,'c');rows[0]=r;back["rows"]=rows;draft=stamped(back);lastForeign=++revision;if(foreignChanged)foreignChanged("title",false);return true;}
private:
 // A share admitted: the page is the draft as it is now, an immutable snapshot (#2179 round 9).
 QJsonObject admit(const QJsonObject& p,Error& error){
  // Refused at admission now and then, as a missing copy, a destination check, the size or cleanup would.
  static const QStringList refusals{"page_item_unavailable","page_check_required","page_too_large","cleanup_busy"};
  if(pick&&pick(5)==0){error={refusals[pick(int(refusals.size()))],"Refused at admission.",{}};return {};}
  auto page=draft;page["sharedTo"]=p.value("profileId");page["sharedEncrypt"]=p.value("encrypt").toObject().value("enabled");
  if(shareCheck)if(const auto why=shareCheck(page);!why.isEmpty())violations<<why;
  sharedPages<<page;++tally.shared;draft=emptyDraft();++revision;
  return {{"operationId",QStringLiteral("page-%1").arg(sharedPages.size())},{"draftRevision",double(revision)}};
 }
 QJsonObject conflict(Error& error){error={"page_draft_conflict","The draft changed.",{{"current",answer()}}};return {};}
 // Another writer's change landing right after this one committed (as while the resident pins sources). The change
 // still answers with what it committed, its own older revision (#2279), never a conflict.
 void raced(){if(!pick||pick(8)!=0)return;const auto rows=draft.value("rows").toArray();
  if(rows.isEmpty())foreignTitle(QStringLiteral("R%1").arg(revision));else foreignCaption(pick(int(rows.size())),QStringLiteral("R%1").arg(revision));}
public:
 static qint64 expected(const QJsonObject& p){return (p.contains("expectRevision")?p.value("expectRevision"):p.value("revision")).toInteger(-2);}
private:
 QJsonObject handle(const QString& method,const QJsonObject& p,Error& error){
  if(method=="page.draft"){
   const auto action=p.value("action").toString();
   if(action=="get")return answer();
   if(action=="set"){if(p.value("revision").toInteger(-2)!=revision)return conflict(error);
    const auto before=draft;draft=stamped(p.value("draft").toObject());++revision;
    QSet<QString> now;for(const auto& v:draft.value("rows").toArray())now.insert(key(v.toObject()));for(const auto& v:before.value("rows").toArray())if(!now.contains(key(v.toObject())))removedIds<<key(v.toObject());
    if(saved)saved(draft);const auto mine=answer();raced();return mine;}
   if(action=="discard"){
    // The window always names the revision the person confirmed (Sol S30).
    if(!p.contains("revision")&&!p.contains("expectRevision"))violations<<QStringLiteral("discard sent without a revision");
    if((p.contains("revision")||p.contains("expectRevision"))&&expected(p)!=revision)return conflict(error);
    if(discardCheck)if(const auto why=discardCheck(p);!why.isEmpty())violations<<why;
    draft=emptyDraft();++revision;if(discarded)discarded();const auto mine=revision;raced();return {{"revision",double(mine)}};}
  }
  if(method=="page.addToDraft"){
   auto rows=draft.value("rows").toArray();int added=0;for(const auto& id:p.value("historyIds").toArray()){rows.append(row(id.toString()));++added;}
   draft["rows"]=rows;++revision;auto out=answer();out["added"]=added;out["leftOut"]=QJsonArray{};raced();return out;
  }
  if(method=="page.share"){
   if(!p.contains("revision")&&!p.contains("expectRevision"))violations<<QStringLiteral("share sent without a revision");
   if((p.contains("revision")||p.contains("expectRevision"))&&expected(p)!=revision)return conflict(error);
   return admit(p,error);
  }
  if(method=="history.detail")return {{"uploadStatus","uploaded"},{"profileId","third"}};
  if(method=="page.inspect")return {{"title","Old page"},{"items",QJsonArray{QJsonObject{{"historyId","p1"},{"name","p1.png"},{"type","image/png"},{"size",1000},{"sha256",QString(64,'0')},{"caption","Kept"}}}}};
  error={"unknown_method","Not part of this test.",{}};return {};
 }
};
struct Run {
 Resident resident;UiSession session{resident};PageComposer composer{session};
 std::mt19937 random;QStringList log;int typed=0;
 // The latest value given to each field still owed (the title, or a caption by row), and whether the window saved it
 // since. Values once given to each field, for typing back to one.
 struct Owed {QString value;bool saved=false;QString name;};QHash<QString,Owed> owed;QHash<QString,QStringList> history;
 // Captions on rows another writer removed before they were saved: the window must name them (by the row's name).
 QHash<QString,Owed> mustBeNamed;
 bool named_(const QString& name)const{return std::any_of(named.cbegin(),named.cend(),[&](const QString& t){return t.contains("couldn't be kept")&&t.contains(name);});}
 // Every "couldn't be kept" line the window showed.
 QStringList named;
 void notice(){for(const auto& line:composer.state().value("blocking").toArray()){const auto text=line.toObject().value("text").toString();if(text.contains("couldn't be kept")&&!named.contains(text))named<<text;}}
 // What the window showed when Share or Discard was last selected, while it is outstanding.
 // For Share also the title, each row's caption (by rowId, in order) and Encrypt it showed.
 struct Click {qint64 revision=0;QString profile;QStringList rows;QString title;QStringList captions;bool encrypt=false;};std::optional<Click> shareClick,discardClick;
 std::mt19937 late;
 Run(unsigned seed,bool lateAdmissions):random(seed),late(seed*2654435761u+97u){
  resident.pick=[this](int n){return pick(n);};
  if(lateAdmissions)resident.lateAdmission=[this]{return std::uniform_int_distribution<int>(0,1)(late)==0;};
  // An original, a covered copy of the same item, and another item.
  resident.draft["rows"]=QJsonArray{resident.row("a"),resident.row("a",'2'),resident.row("b")};
  resident.saved=[this](const QJsonObject& draft){
   for(auto it=owed.begin();it!=owed.end();++it){if(it.key()=="title"){if(draft.value("title").toString()==it->value)it->saved=true;continue;}
    for(const auto& v:draft.value("rows").toArray())if(key(v.toObject())==it.key()&&v.toObject().value("caption").toString()==it->value)it->saved=true;}
  };
  resident.foreignChanged=[this](const QString& field,bool removed){
   const auto it=owed.find(field);if(it==owed.end())return;
   // Another writer's change after the value was saved wins; before, the window's unsaved value must win (or be named).
   if(it->saved){owed.erase(it);return;}
   if(removed){mustBeNamed.insert(field,*it);owed.erase(it);}
  };
  resident.shareCheck=[this](const QJsonObject& page){
   if(!shareClick)return QStringLiteral("page.share with no Share selected");
   const auto c=*shareClick;shareClick.reset();
   if(resident.lastForeign>c.revision)return QStringLiteral("shared revision %1, another writer changed it after the window showed %2").arg(resident.revision).arg(c.revision);
   if(page.value("sharedTo").toString()!=c.profile)return QStringLiteral("shared to %1, the window showed %2").arg(page.value("sharedTo").toString(),c.profile);
   if(page.value("sharedEncrypt").toBool()!=c.encrypt)return QStringLiteral("shared with Encrypt %1, the window showed %2").arg(page.value("sharedEncrypt").toBool()).arg(c.encrypt);
   if(keys(page.value("rows").toArray())!=c.rows)return QStringLiteral("shared rows %1, the window showed %2").arg(keys(page.value("rows").toArray()).join(','),c.rows.join(','));
   if(page.value("title").toString()!=c.title)return QStringLiteral("shared title %1, the window showed %2").arg(page.value("title").toString(),c.title);
   QStringList captions;for(const auto& v:page.value("rows").toArray())captions<<v.toObject().value("caption").toString();
   if(captions!=c.captions)return QStringLiteral("shared captions %1, the window showed %2").arg(captions.join('|'),c.captions.join('|'));
   // Everything still owed is on the page.
   for(auto it=owed.cbegin();it!=owed.cend();++it){bool there=false;
    if(it.key()=="title")there=resident.draft.value("title").toString()==it->value;
    else for(const auto& v:resident.draft.value("rows").toArray())if(key(v.toObject())==it.key())there=v.toObject().value("caption").toString()==it->value;
    // A row another writer removed: its caption, if never saved, was named.
    const bool gone=it.key()!="title"&&!keys(resident.draft.value("rows").toArray()).contains(it.key());
    if(gone&&(it->saved||named_(it->name)))continue;
    if(!there)return QStringLiteral("shared without %1 (%2)").arg(it->value,it.key());}
   owed.clear();return QString();
  };
  resident.discardCheck=[this](const QJsonObject&){
   if(!discardClick)return QStringLiteral("discard with no Discard confirmed");
   const auto c=*discardClick;discardClick.reset();
   if(resident.lastForeign>c.revision)return QStringLiteral("discarded revision %1, another writer changed it after the window showed %2").arg(resident.revision).arg(c.revision);
   return QString();
  };
  resident.discarded=[this]{owed.clear();mustBeNamed.clear();};
 }
 int pick(int n){return n<=0?0:std::uniform_int_distribution<int>(0,n-1)(random);}
 QLineEdit* title(){return composer.findChild<QLineEdit*>("pageTitle");}
 QList<QPlainTextEdit*> captions(){auto list=composer.findChildren<QPlainTextEdit*>("pageRowCaption");std::sort(list.begin(),list.end(),[](auto* a,auto* b){return a->mapTo(a->window(),QPoint()).y()<b->mapTo(b->window(),QPoint()).y();});return list;}
 QJsonArray shownRows(){return composer.state().value("rows").toArray();}
 void focusOut(){QFocusEvent out(QEvent::FocusOut);if(auto* t=title())QCoreApplication::sendEvent(t,&out);}
 void deliver(int at){
  if(at<0||at>=resident.pending.size())return;auto p=resident.pending.takeAt(at);log<<"deliver "+p.what;p.deliver();notice();
  // Now and then the same answer comes again later.
  if(pick(6)==0){log<<"  (again later)";resident.pending.insert(pick(int(resident.pending.size())+1),{p.what+" again",p.deliver});}
 }
 // Every command and Edit page request is answered once (an agent waiting on one that never answers is stuck).
 int asked=0,answered=0;
 // The requests still waiting for their answer, by what they were.
 QStringList waiting;
 void command(const QJsonObject& params,std::function<void(Error)> then={}){const auto what=QString::fromUtf8(QJsonDocument(params).toJson(QJsonDocument::Compact));log<<"command "+what;++asked;waiting<<what;
  composer.command(params,[this,then,what,once=std::make_shared<bool>(false)](Error e,QJsonObject){if(!std::exchange(*once,true)){++answered;waiting.removeOne(what);if(then)then(e);}});}
 // A value for a field: a new one, or (typing back) one it had before.
 QString value(const QString& field){auto& before=history[field];if(!before.isEmpty()&&pick(3)==0)return before[pick(int(before.size()))];const auto text=QStringLiteral("%1%2").arg(field=="title"?"T":"C").arg(++typed);before<<text;return text;}
 void give(const QString& field,const QString& text,const QString& name={}){owed[field]=Owed{text,false,name};}
 void typeInto(QWidget* field,const QString& text){field->setFocus();if(auto* line=qobject_cast<QLineEdit*>(field))line->selectAll();else if(auto* box=qobject_cast<QPlainTextEdit*>(field))box->selectAll();if(text.isEmpty())QTest::keyClick(field,Qt::Key_Delete);else QTest::keyClicks(field,text);}
 void step(){
  // A window closed by a page it shared is opened again, as the person would.
  if(!composer.isVisible()){log<<"open";composer.show();}
  switch(pick(26)){
   case 0:case 1:case 2:case 3:case 4:deliver(pick(int(resident.pending.size())));break;
   case 5:{auto* t=title();if(!t||t->isReadOnly())break;const auto text=value("title");typeInto(t,text);log<<"type title "+text;if(t->text()==text)give("title",text);break;}
   case 6:case 7:{const auto list=captions();const auto rows=shownRows();if(list.isEmpty()||list.size()!=rows.size())break;const int at=pick(int(list.size()));if(list[at]->isReadOnly())break;
    const auto field=key(rows[at].toObject());const auto text=value(field);typeInto(list[at],text);log<<"type caption "+field+" "+text;if(list[at]->toPlainText()==text)give(field,text,plainName(rows[at].toObject().value("name").toString()));break;}
   case 8:{const auto rows=shownRows();if(rows.isEmpty())break;
    // Owed before the command runs (its save may commit at once); taken back when the window refused it.
    // A command refused at once (the window is locked), or one giving the value the field already shows, is no edit.
    const auto attempt=[&](const QString& field,const QString& text,const QString& name,const QJsonObject& params,const std::function<bool()>& shown){
     if(shown()){command(params);return;}
     const bool had=owed.contains(field);const auto before=owed.value(field);give(field,text,name);
     auto refused=std::make_shared<bool>(false);command(params,[refused](Error e){if(e.code=="control_unavailable")*refused=true;});
     if(*refused||!shown()){if(had)owed[field]=before;else owed.remove(field);}};
    if(pick(2)==0){const auto text=value("title");attempt("title",text,{},{{"action","title"},{"text",text}},[&]{return composer.state().value("title").toString()==text;});}
    else{const int at=pick(int(rows.size()));const auto field=key(rows[at].toObject());const auto text=value(field);
     attempt(field,text,plainName(rows[at].toObject().value("name").toString()),{{"action","caption"},{"index",at},{"text",text}},[&]{const auto now=shownRows();return at<now.size()&&now[at].toObject().value("caption").toString()==text&&key(now[at].toObject())==field;});}break;}
   case 9:{const int n=int(shownRows().size());if(n>1)command({{"action","move"},{"from",pick(n)},{"to",pick(n)}});break;}
   case 10:{const auto rows=shownRows();if(rows.isEmpty()||title()->isReadOnly())break;const int at=pick(int(rows.size()));owed.remove(key(rows[at].toObject()));mustBeNamed.remove(key(rows[at].toObject()));command({{"action","remove"},{"index",at},{"confirm",true}});break;}
   case 11:{static const QStringList ids{"team","other","third"};if(pick(2)==0)command({{"action","destination"},{"profileId",ids[pick(3)]}});else command({{"action","encrypt"},{"on",pick(2)==0}});break;}
   case 12:{const auto state=composer.state();if(!state.value("shareEnabled").toBool())break;
    QStringList captions;for(const auto& v:state.value("rows").toArray())captions<<v.toObject().value("caption").toString();
    shareClick=Click{state.value("revision").toInteger(),state.value("destination").toObject().value("profileId").toString(),keys(state.value("rows").toArray()),state.value("title").toString(),captions,state.value("encrypt").toObject().value("checked").toBool()};log<<"share to "+shareClick->profile+" "+shareClick->rows.join(',');
    command({{"action","share"}},[this](Error e){if(e)shareClick.reset();});break;}
   case 13:if(!title()->isReadOnly()){discardClick=Click{composer.state().value("revision").toInteger(),{},{}};log<<"discard";command({{"action","discard"},{"confirm",true}},[this](Error e){if(e)discardClick.reset();});}break;
   case 14:{const auto rows=resident.draft.value("rows").toArray();if(rows.isEmpty())break;const int at=pick(int(rows.size()));
    if(pick(2)==0){const auto text=QStringLiteral("F%1").arg(++typed);log<<"foreign caption "+key(rows[at].toObject())+" "+text;resident.foreignCaption(at,text);}
    else{log<<"foreign remove "+key(rows[at].toObject());resident.foreignRemove(at);}break;}
   case 15:{static const QStringList more{"a","b","d","e"};const auto id=more[pick(4)];if(pick(2)==0){const char sha=pick(2)?'0':'3';log<<"foreign add "+id;resident.foreignAdd(id,sha);}else command({{"action","add"},{"historyIds",QJsonArray{id}}});break;}
   case 16:{static const QStringList ids{"team","other","third"};resident.defaultProfile=ids[pick(3)];log<<"default "+resident.defaultProfile;break;}
   case 17:log<<"read";if(pick(2)==0)composer.load();else command({{"action","inspect"}});break;
   case 18:log<<"edit page";++asked;waiting<<"edit page";composer.editPage("page-1",[this,once=std::make_shared<bool>(false)](Error){if(!std::exchange(*once,true)){++answered;waiting.removeOne("edit page");}},pick(2)==0);break;
   case 19:if(pick(2)==0){log<<"focus out";focusOut();}else{log<<"draft changed";session.applySnapshot(QJsonObject{{"pageDraft",QJsonObject{{"revision",double(resident.revision)},{"rows",resident.draft.value("rows").toArray().size()},{"typed",true}}}});}break;
   case 20:{const auto text=QStringLiteral("FT%1").arg(++typed);log<<"foreign title "+text;resident.foreignTitle(text);break;}
   case 21:if(resident.returnDraft()){log<<"returned draft";composer.showReturned();}break;
   case 22:if(resident.agentSet())log<<"agent set swapping rowIds";break;
   case 23:discardWithQuestion();break;
   default:deliver(pick(int(resident.pending.size())));break;
  }
  QCoreApplication::processEvents();notice();
 }
 // Mid-run: every row's facts are its own (Sol S27), and an unsaved value is still in the window, in its field.
 QString lost(){
  const auto state=composer.state();
  for(const auto& v:state.value("rows").toArray()){const auto r=v.toObject();const auto name=r.value("name").toString();
   if(name.contains('#')&&name.section('#',1)!=r.value("rowId").toString())return QStringLiteral("row %1 shows the facts of row %2").arg(r.value("rowId").toString(),name.section('#',1));}
  for(auto it=owed.cbegin();it!=owed.cend();++it){
   if(it->saved)continue;
   if(it.key()=="title"){if(state.value("title").toString()!=it->value)return QStringLiteral("typed title %1 is gone from the window, never saved").arg(it->value);continue;}
   bool shown=false,there=false;for(const auto& v:state.value("rows").toArray())if(key(v.toObject())==it.key()){there=true;shown=v.toObject().value("caption").toString()==it->value;}
   if(there&&!shown)return QStringLiteral("typed caption %1 (%2) is gone from the window, never saved").arg(it->value,it.key());
  }
  return {};
 }
 // At the end: the resident holds every value still owed, and every unsaved caption on a removed row was named.
 QString kept(){
  for(auto it=owed.cbegin();it!=owed.cend();++it){
   // Whether what the resident holds is a value this field had earlier and was changed from (Sol S17's shape).
   const auto earlier=[&](const QString& holds){return history.value(it.key()).contains(holds)?QStringLiteral(" (an earlier value of the field)"):QString();};
   if(it.key()=="title"){if(resident.draft.value("title").toString()!=it->value)return QStringLiteral("title %1 lost: resident holds %2%3").arg(it->value,resident.draft.value("title").toString(),earlier(resident.draft.value("title").toString()));continue;}
   bool there=false;QString holds;for(const auto& v:resident.draft.value("rows").toArray())if(key(v.toObject())==it.key()){there=true;holds=v.toObject().value("caption").toString();}
   if(there&&holds!=it->value)return QStringLiteral("caption %1 (%2) lost: resident holds %3%4").arg(it->value,it.key(),holds,earlier(holds));
   if(!there&&!it->saved&&!named_(it->name))return QStringLiteral("caption %1 (%2, %3) lost with its row, unnamed").arg(it->value,it.key(),it->name);
  }
  for(auto it=mustBeNamed.cbegin();it!=mustBeNamed.cend();++it)if(!named_(it->name))return QStringLiteral("caption %1 (%2, %3) lost with its row, unnamed").arg(it->value,it.key(),it->name);
  return {};
 }
 // Everything answered, every edit saved: the run settles, or it is stuck.
 // Discard from the window's button: with typed text it asks, and while the question is open answers and other writers'
 // changes still arrive (its nested event loop), before the person confirms or cancels (Sol S26).
 void discardWithQuestion(){
  auto* button=composer.findChild<QPushButton*>("pageDiscard");if(!button||!button->isEnabled()||!button->isVisible())return;
  const auto shown=composer.state().value("revision").toInteger();const bool confirm=pick(4)!=0;
  log<<QStringLiteral("discard button (%1)").arg(confirm?"confirm":"cancel");
  auto* timer=new QTimer(&composer);timer->setInterval(0);auto tries=std::make_shared<int>(0);
  QObject::connect(timer,&QTimer::timeout,&composer,[this,timer,tries,confirm]{
   auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
   if(!box){if(++*tries>50){timer->stop();timer->deleteLater();}return;}
   timer->stop();timer->deleteLater();
   for(int i=pick(4);i>0;--i){if(pick(2)==0)deliver(pick(int(resident.pending.size())));else{static const QStringList more{"a","b","d"};log<<"  foreign add while asked";resident.foreignAdd(more[pick(3)],'0');}}
   for(auto* b:box->buttons())if(b->text()==(confirm?QStringLiteral("Discard"):QStringLiteral("Cancel"))){b->click();break;}
  });
  timer->start();discardClick=Click{shown,{},{}};++asked;
  // The window's own discard answers nothing to the test: count it answered when the click returns.
  button->click();++answered;
 }
 bool settle(){
  for(int round=0;round<600;++round){
   focusOut();QCoreApplication::processEvents();notice();
   if(resident.pending.isEmpty()){const int before=resident.requests;QCoreApplication::processEvents();focusOut();QCoreApplication::processEvents();if(resident.pending.isEmpty()&&resident.requests==before)return true;continue;}
   deliver(0);
  }
  return false;
 }
};
QString runSeed(unsigned seed,int steps,QStringList* log,bool lateAdmissions){
 Run run(seed,lateAdmissions);run.composer.show();
 const auto done=[&](const QString& why){if(log)*log=run.log;return why;};
 // Half the runs start before the window's first read has answered (Sol S30).
 if(run.pick(2)==0&&!run.settle())return done("never settled at start");
 for(int i=0;i<steps;++i){
  run.step();
  if(!run.resident.violations.isEmpty())return done(run.resident.violations.first());
  if(const auto why=run.lost();!why.isEmpty())return done(why);
 }
 // The resident stops changing on its own; everything is answered.
 run.resident.pick={};
 if(!run.settle())return done("never settled");
 if(!run.resident.violations.isEmpty())return done(run.resident.violations.first());
 if(run.composer.isVisible()&&!run.composer.state().value("loaded").toBool())return done("the window never loaded");
 if(run.answered!=run.asked)return done(QStringLiteral("%1 of %2 requests never answered: %3").arg(run.asked-run.answered).arg(run.asked).arg(run.waiting.join(" | ")));
 // After one more read (other writers changed the resident without telling the window): the resident holds every owed
 // value, and an open window shows exactly what the resident holds.
 if(!run.composer.isVisible())run.composer.show();
 run.log<<"final read";run.composer.load();if(!run.settle())return done("never settled after the final read");
 if(!run.resident.violations.isEmpty())return done(run.resident.violations.first());
 if(const auto why=run.kept();!why.isEmpty())return done(why);
 const auto state=run.composer.state();
 if(state.value("title").toString()!=run.resident.draft.value("title").toString())return done(QStringLiteral("settled with title %1, resident holds %2").arg(state.value("title").toString(),run.resident.draft.value("title").toString()));
 QStringList mine,theirs;for(const auto& r:state.value("rows").toArray())mine<<key(r.toObject())+"="+r.toObject().value("caption").toString();
 for(const auto& r:run.resident.draft.value("rows").toArray())theirs<<key(r.toObject())+"="+r.toObject().value("caption").toString();
 if(mine!=theirs)return done(QStringLiteral("settled showing %1, resident holds %2").arg(mine.join(','),theirs.join(',')));
 return {};
}
// Pull requests run the seeds that each first caught a distinct bug: 12 (a title typed while Discard was outstanding
// lost), 64 (a page shared to a destination the window no longer showed), 78 (a discard conflict leaving edits unsaved),
// 1753 (an edit back to an earlier value lost, Sol S17), 451 (two rows of one item confused, S18), 121 (a newer draft
// discarded unseen, S20), 216 (a row showing another row's facts, S27) and 8255 (an agent's command never answered).
const QList<unsigned> regressions{12,64,78,1753,451,121,216,8255};
// Every other seed that ever failed runs in the sweep, with its range: 18, 33, 61, 172, 277, 610, 8802 and 232220 while
// round 6 was built, 764, 5574 (S18, S17), 70, 146 (S26), 79 (S30), 157 and 234.
const QList<unsigned> sweepRegressions{18,33,61,172,277,610,8802,232220,764,5574,70,146,79,157,234};
}
class PageComposerInterleavings:public QObject {
 Q_OBJECT
private slots:
 void typedTextIsNeverLostAndPagesGoWhereShown(){
  // The listed seeds replay as they first failed; the sweep's own seeds also admit some shares late.
  QList<unsigned> seeds;int steps=40,listed=0;
  if(qEnvironmentVariableIsSet("PUTGD_INTERLEAVINGS")){
   const unsigned first=qEnvironmentVariableIsSet("PUTGD_INTERLEAVING_SEED")?unsigned(qEnvironmentVariableIntValue("PUTGD_INTERLEAVING_SEED")):1;
   seeds=regressions+sweepRegressions;listed=int(seeds.size());for(unsigned s=first;s<first+unsigned(qEnvironmentVariableIntValue("PUTGD_INTERLEAVINGS"));++s)seeds<<s;
   if(qEnvironmentVariableIsSet("PUTGD_INTERLEAVING_STEPS"))steps=qEnvironmentVariableIntValue("PUTGD_INTERLEAVING_STEPS");
  }else{
   // Pull requests: the regression list only. Random seeds run in the sweep (gui_page_composer_interleavings_sweep).
   seeds=regressions;listed=int(seeds.size());
  }
  int failures=0;QString firstFailure;QElapsedTimer clock;clock.start();
  for(qsizetype at=0;at<seeds.size();++at){const unsigned seed=seeds[at];
   QStringList log;const auto why=runSeed(seed,steps,&log,at>=listed);
   if(why.isEmpty())continue;
   if(++failures==1){firstFailure=QStringLiteral("seed %1: %2").arg(seed).arg(why);qWarning("seed %u steps:\n  %s",seed,qPrintable(log.join("\n  ")));}
   qWarning("interleaving seed %u failed: %s",seed,qPrintable(why));
  }
  qInfo("interleavings: %lld seeds x %d steps, %d failed, %lld ms; %d pages shared, %d of them admitted late, %d late shares refused (the draft changed)",
        qint64(seeds.size()),steps,failures,clock.elapsed(),tally.shared,tally.lateShared,tally.lateRefused);
  QVERIFY2(failures==0,qPrintable(firstFailure));
 }
};
QTEST_MAIN(PageComposerInterleavings)
#include "test_page_composer_interleavings.moc"
