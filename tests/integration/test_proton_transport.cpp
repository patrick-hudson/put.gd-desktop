#include <thread>
#include <mutex>
#include <atomic>
#include <stop_token>
#include <QSet>
#include <QElapsedTimer>
#include <QJsonDocument>
#include "fixtures/Waits.h"
#include "storage/proton/ProtonProvider.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <cerrno>
#include <QFileInfo>
#include <optional>
using namespace putgd;
class ProtonTransportTest:public QObject {
 Q_OBJECT
 static Destination destination(const QString& fixture="auth") {
  auto settings=ProtonProvider::defaults();settings["fixture"]=fixture;settings["requestTimeoutMs"]=1000;
  return {"proton-drive","synthetic","revision",settings,{{"mode","keychain"},{"reference","putgd/proton/transport-"+QUuid::createUuid().toString(QUuid::WithoutBraces)}}};
 }
 static UploadResult upload(ProtonProvider& provider,const Destination& d,std::function<void(const UploadProgress&)> progress={}) {
  UploadRequest req;req.destination=d;req.condition="absent";req.candidate="synthetic.txt";req.publicationId="synthetic";
  req.progress=std::move(progress);UploadResult result;provider.upload(req,[&](UploadResult r){result=r;});return result;
 }
 // What the synthetic peers wrote to a destination's log (see tests/fixtures/proton_transport.py).
 struct Event {qint64 pid=0;QString what;double at=0;};
 static QList<Event> events(const QString& path) {
  QList<Event> out;QFile file(path);if(!file.open(QIODevice::ReadOnly))return out;
  for(const auto& line:file.readAll().split('\n')){const auto words=line.split(' ');if(words.size()==3)out.append({words[0].toLongLong(),QString::fromLatin1(words[1]),words[2].toDouble()});}
  return out;
 }
 // One helper's events in order, by name.
 static QStringList story(const Destination& d,const QJsonValue& pid) {
  QStringList out;for(const auto& event:events(d.settings["log"].toString()))if(event.pid==pid.toInteger())out.append(event.what);return out;
 }
 static std::optional<double> when(const Destination& d,const QJsonValue& pid,const QString& what) {
  for(const auto& event:events(d.settings["log"].toString()))if(event.pid==pid.toInteger()&&event.what==what)return event.at;
  return {};
 }
 static Destination with(Destination d,const QJsonObject& settings) {for(auto it=settings.begin();it!=settings.end();++it)d.settings[it.key()]=it.value();return d;}
 // A request made the way a retry makes it: in a session of its own, with no action invoked.
 static QJsonObject inSession(ProtonProvider& provider,const Destination& d,std::function<QJsonObject()> request={}) {
  QJsonObject answer;
  std::jthread([&]{const auto session=provider.openSession(d);answer=request?request():ask(provider,d,d.settings["fixture"].toString()).objectReference;}).join();
  return answer;
 }
 // Polls the helpers that wrote to a log, while it lives: `most` is the largest number seen running at once.
 struct AliveWatch {
  std::atomic_int most{0};std::jthread poller;
  explicit AliveWatch(const QString& log):poller([this,log](std::stop_token stop){
   while(!stop.stop_requested()){
    QSet<qint64> pids;for(const auto& event:events(log))if(event.pid>0)pids.insert(event.pid);
    int alive=0;for(const auto pid:pids)if(!ended(QJsonValue(pid)))++alive;
    if(alive>most.load())most.store(alive);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
   }
  }){}
 };
 // The helpers in a log other than the ones named, in the order they first wrote.
 static QList<qint64> others(const Destination& d,const QList<qint64>& known) {
  QList<qint64> out;for(const auto& event:events(d.settings["log"].toString()))if(!known.contains(event.pid)&&!out.contains(event.pid))out.append(event.pid);
  return out;
 }
private slots:
 void transportFailureDisposition_data(){
  QTest::addColumn<QString>("fixture");QTest::addColumn<QString>("status");QTest::addColumn<QString>("error");
  QTest::newRow("confirmed-auth-failure")<<QString("auth")<<QString("failed")<<QString("authentication_required");
  QTest::newRow("interrupted-request")<<QString("timeout")<<QString("unknown")<<QString("proton_request_timeout");
  QTest::newRow("malformed-response")<<QString("malformed")<<QString("unknown")<<QString("proton_protocol");
  QTest::newRow("unconfirmed-exit")<<QString("crash")<<QString("unknown")<<QString("proton_result_unknown");
 }
 void transportFailureDisposition(){
  QFETCH(QString,fixture);QFETCH(QString,status);QFETCH(QString,error);ProtonProvider provider;const auto d=destination(fixture);
  const auto r=upload(provider,d);QCOMPARE(r.status,status);QCOMPARE(r.error.code,error);
  ShareRequest req;req.id="synthetic-share";req.action="create";req.receipt.destination=d;ShareResult sharing;
  provider.share(req,[](const QJsonObject&,auto ack){ack({});},[&](ShareResult r){sharing=r;});QCOMPARE(sharing.status,status);QCOMPARE(sharing.error.code,error);QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
 void invalidOrUnboundedProgressIsUnknown_data(){
  QTest::addColumn<QString>("fixture");QTest::addColumn<int>("timeoutMs");QTest::addColumn<QString>("message");
  // An untrusted helper's malformed progress and an unbounded flood both fail closed.
  QTest::newRow("bad-progress-negative")<<"bad-progress-negative"<<1000<<"The Proton helper sent invalid upload progress. Check Proton Drive before retrying.";
  // Parsing 40000 lines can outlast a 1 s deadline on a loaded runner, so this row's deadline cannot be reached (#236).
  QTest::newRow("flood")<<"flood"<<120000<<"The Proton helper sent too much output, so put.gd stopped it. Check Proton Drive before retrying.";
 }
 void invalidOrUnboundedProgressIsUnknown(){
  QFETCH(QString,fixture);QFETCH(int,timeoutMs);QFETCH(QString,message);ProtonProvider provider;auto d=destination(fixture);d.settings["requestTimeoutMs"]=timeoutMs;
  const auto r=upload(provider,d);QCOMPARE(r.status,QString("unknown"));QCOMPARE(r.error.code,QString("proton_protocol"));QCOMPARE(r.error.message,message);
 }
 static NameCheck ask(ProtonProvider& provider,Destination d,const QString& fixture="session") {
  d.settings["fixture"]=fixture;NameCheck result;provider.checkName(d,"synthetic.txt",[&](NameCheck value){result=value;});return result;
 }
 static bool running(const QJsonValue& pid) {return ::kill(pid_t(pid.toInteger()),0)==0;}
 void sessionKeepsOneHelperUntilItIsReleased(){
  ProtonProvider provider;provider.setKeepTimesForTesting(putgd::test::scaled(1500),2000);const auto d=destination("session");
  QJsonValue pid;
  {
   const auto session=provider.openSession(d);QVERIFY(session);QVERIFY(!provider.openSession(d));
   const auto first=ask(provider,d),second=ask(provider,d);pid=first.objectReference["pid"];
   QCOMPARE(first.status,QString("absent"));QCOMPARE(first.objectReference["served"].toInt(),1);
   QCOMPARE(second.objectReference["pid"],pid);QCOMPARE(second.objectReference["served"].toInt(),2);
   QVERIFY(running(pid));QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
   // The account stays locked for as long as the helper is kept: two helpers must never
   // refresh one rotating session. A request from another thread is refused undispatched.
   NameCheck other;std::jthread([&]{other=ask(provider,d);}).join();
   QCOMPARE(other.status,QString("inconclusive"));QCOMPARE(other.error.code,QString("proton_account_busy"));
  }
  // Releasing the session keeps its helper for the next action, still holding the account, until
  // its time is up; then the account is free: the next request has a helper of its own, which the
  // synthetic peer answers as a disconnected account.
  QCOMPARE(kept(provider),1);
  PUTGD_TRY_VERIFY(!running(pid));QCOMPARE(kept(provider),0);
  QCOMPARE(ask(provider,d).error.code,QString("authentication_required"));
 }
 static int kept(const ProtonProvider& provider) {return provider.diagnostics()["keptHelpers"].toInt();}
 static qint64 startedPid(const QString& path) {QFile file(path);return file.open(QIODevice::ReadOnly)?file.readAll().toLongLong():0;}
 // Gone, or a zombie its parent has not reaped yet: either way it reads and answers nothing more.
 static bool ended(const QJsonValue& pid) {
  QFile stat(QString("/proc/%1/stat").arg(pid.toInteger()));if(!stat.open(QIODevice::ReadOnly))return true;
  const auto line=stat.readAll();const auto close=line.lastIndexOf(')');return close<0||line.mid(close+2,1)=="Z";
 }
 // An action as the application runs it: invoked (anticipate) on this thread, its requests in one
 // session on a worker thread of its own, its registration released when it ends.
 static QJsonObject action(ProtonProvider& provider,const Destination& d,std::function<QJsonObject()> request={}) {
  auto invoked=provider.anticipate(d);QJsonObject answer;
  std::jthread([&]{const auto session=provider.openSession(d);answer=request?request():ask(provider,d,d.settings["fixture"].toString()).objectReference;}).join();
  invoked.reset();return answer;
 }
 // One account's destination whose warm-ups the test can find by the helper's pid file.
 static Destination watched(const QTemporaryDir& dir,ProtonProvider& provider) {
  // The runtime's hash is known before anything is started ahead: that never hashes.
  [&]{QCOMPARE(ask(provider,destination("session")).error.code,QString("authentication_required"));}();
  auto d=destination("session");d.settings["pidFile"]=dir.filePath("pid");d.settings["log"]=dir.filePath("log");return d;
 }
 void keptHelperServesTheNextActionAfterACleanReWarm(){
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000);const auto d=watched(dir,provider);
  const auto first=action(provider,d);const QJsonValue pid=first["pid"];
  QCOMPARE(first["served"].toInt(),2);
  // Its operation has ended: the helper waits, signed in, for the next action.
  QCOMPARE(kept(provider),1);QVERIFY(running(pid));
  QFile::remove(dir.filePath("pid"));
  auto invoked=provider.anticipate(d);QVERIFY(invoked);
  // The next action re-warms that same process, and is its own from then on: nothing is kept.
  PUTGD_TRY_COMPARE(startedPid(dir.filePath("pid")),pid.toInteger());QCOMPARE(kept(provider),0);
  // A second action invoked meanwhile writes nothing more to it.
  {const auto also=provider.anticipate(d);QVERIFY(also);}
  QJsonObject second;std::jthread([&]{const auto session=provider.openSession(d);second=ask(provider,d).objectReference;}).join();
  QCOMPARE(second["pid"],pid);QCOMPARE(second["served"].toInt(),4);
  invoked.reset();QCOMPARE(kept(provider),1);QVERIFY(running(pid));
 }
 void nextActionTakesTheHelperWhetherInvokedBeforeOrAfterTheLastEnded(){
  // The next action is invoked while the last one runs (its session passes the helper on) or after it
  // ended (the helper was kept), and the last one's session and registration end on their own
  // threads around that. One helper serves both, every time, and is kept after both.
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  for(int round=0;round<12;++round){
   auto last=provider.anticipate(d);QVERIFY(last);
   QJsonValue servedLast,servedNext;std::shared_ptr<void> next;
   {
    std::jthread ending([&]{
     {const auto session=provider.openSession(d);servedLast=ask(provider,d).objectReference["pid"];}
     std::this_thread::sleep_for(std::chrono::milliseconds(round%3*5));last.reset();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds((round/3)%4*5));next=provider.anticipate(d);QVERIFY(next);
   }
   std::jthread([&]{const auto session=provider.openSession(d);servedNext=ask(provider,d).objectReference["pid"];}).join();
   next.reset();
   QCOMPARE(servedLast,pid);QCOMPARE(servedNext,pid);QCOMPARE(kept(provider),1);QVERIFY(running(pid));
  }
 }
 void twoOperationsInvokedTogetherShareOneHelperWhicheverRunsFirst(){
  // As the application does it: both operations are invoked, then each takes the account in
  // turn on a thread of its own, in whatever order the threads get there, and ends a moment
  // after its session does. One helper serves both, every time, and is kept until its time is up.
  ProtonProvider provider;provider.setKeepTimesForTesting(putgd::test::scaled(600),2000);
  QCOMPARE(ask(provider,destination("session")).error.code,QString("authentication_required"));
  for(int round=0;round<10;++round){
   QTemporaryDir dir;QVERIFY(dir.isValid());
   auto d=destination("session");d.settings["pidFile"]=dir.filePath("pid");
   auto first=provider.anticipate(d),second=provider.anticipate(d);QVERIFY(first);QVERIFY(second);
   std::mutex account;QJsonValue servedFirst,servedSecond;
   const auto operation=[&](QJsonValue& pid,std::shared_ptr<void>& invoked,int lingerMs){
    {
     std::lock_guard held(account);
     const auto session=provider.openSession(d);pid=ask(provider,d).objectReference["pid"];ask(provider,d);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(lingerMs));invoked.reset();
   };
   {
    std::jthread one([&]{operation(servedFirst,first,round%3);});
    std::jthread other([&]{operation(servedSecond,second,(round+1)%3);});
   }
   QVERIFY(servedFirst.toInteger()>0);QCOMPARE(servedSecond,servedFirst);
   // Kept once both have ended, and retired when its time is up.
   QCOMPARE(kept(provider),1);QVERIFY(running(servedFirst));
   PUTGD_TRY_VERIFY(!running(servedFirst));
  }
  QCOMPARE(kept(provider),0);
 }
 void keptHelperSilentAtReWarmIsReplacedWithinItsBound(){
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,400);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  // It takes the next warm-up and never answers it.
  auto silent=d;silent.settings["fixture"]="warm-silent";QFile::remove(dir.filePath("pid"));
  UploadResult result;QElapsedTimer waited;bool reWarmed=false;
  // The bound runs from when the warm-up was written, at the invocation.
  waited.start();
  const auto answer=action(provider,silent,[&]{
   // On the operation's own thread, which runs no event loop.
   QElapsedTimer looking;looking.start();
   while(!(reWarmed=startedPid(dir.filePath("pid"))==pid.toInteger())&&looking.elapsed()<5000)std::this_thread::sleep_for(std::chrono::milliseconds(10));
   result=upload(provider,silent);return result.receipt.objectReference;
  });
  QVERIFY(reWarmed);
  // The upload went through a helper of its own, started once the warm-up's bound passed.
  QCOMPARE(result.status,QString("uploaded"));QVERIFY(!result.error);
  QVERIFY(answer["pid"]!=pid);QCOMPARE(answer["served"].toInt(),1);
  QVERIFY2(waited.elapsed()>=400&&waited.elapsed()<putgd::test::scaled(4000),qPrintable(QString::number(waited.elapsed())));
  QVERIFY(ended(pid));QCOMPARE(kept(provider),1);
 }
 void deadKeptHelperIsReplaced_data(){
  QTest::addColumn<bool>("invoked");
  QTest::newRow("by the next action")<<true;QTest::newRow("by a request without a session")<<false;
 }
 void deadKeptHelperIsReplaced(){
  QFETCH(bool,invoked);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  QCOMPARE(::kill(pid_t(pid.toInteger()),SIGKILL),0);PUTGD_TRY_VERIFY(ended(pid));
  if(invoked){
   // Its warm-up can't be written: the action starts a helper of its own ahead, which serves it.
   QFile::remove(dir.filePath("pid"));
   const auto answer=action(provider,d);
   QCOMPARE(answer["pid"].toInteger(),startedPid(dir.filePath("pid")));QVERIFY(answer["pid"]!=pid);QCOMPARE(answer["served"].toInt(),2);
   QCOMPARE(kept(provider),1);
  }else{
   // History's requests use a kept helper as it is; a dead one is replaced by the request's own,
   // which the synthetic peer answers as a disconnected account.
   QCOMPARE(ask(provider,d).error.code,QString("authentication_required"));QCOMPARE(kept(provider),0);
  }
 }
 void keptHelperIsRetiredWhenItsTimeIsUp(){
  QTemporaryDir dir;QVERIFY(dir.isValid());const int keepMs=putgd::test::scaled(1500);ProtonProvider provider;provider.setKeepTimesForTesting(keepMs,2000);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  // An action registered for the account holds its expiry: past that time the helper still waits for it.
  auto invoked=provider.anticipate(d);
  PUTGD_VERIFY_STEADY(running(pid)&&kept(provider)==0,keepMs+500);
  QJsonObject answer;std::jthread([&]{const auto session=provider.openSession(d);answer=ask(provider,d).objectReference;}).join();
  QCOMPARE(answer["pid"],pid);
  // Kept again once that action ends, and retired when its time is up; the account is free then.
  invoked.reset();QCOMPARE(kept(provider),1);
  PUTGD_TRY_VERIFY(!running(pid));QCOMPARE(kept(provider),0);
  QCOMPARE(ask(provider,d,"auth").error.code,QString("authentication_required"));
 }
 void providerWithAKeptHelperEndsPromptly(){
  QTemporaryDir dir;QVERIFY(dir.isValid());QJsonValue pid;QElapsedTimer closing;
  {
   ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000);const auto d=watched(dir,provider);
   pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);QVERIFY(running(pid));
   closing.start();
  }
  QVERIFY2(closing.elapsed()<putgd::test::scaled(2000),qPrintable(QString::number(closing.elapsed())));QVERIFY(!running(pid));
 }
 void setupRequestEndsAKeptHelperFirst(){
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  // Account setup takes the account for itself once the kept helper has gone.
  Error e;provider.setup("inspectAccount",d,{},e);QCOMPARE(e.code,QString("authentication_required"));
  QVERIFY(!running(pid));QCOMPARE(kept(provider),0);
 }
 // History's stat, share or inspect (no session) and a retry (a session, no action invoked) take a
 // kept helper that no warm-up was written to since it was kept: it answers one first.
 void requestWithoutAnActionWarmsAKeptHelperFirst_data(){
  QTest::addColumn<bool>("session");QTest::addColumn<bool>("answers");
  QTest::newRow("without a session, answered")<<false<<true;QTest::newRow("without a session, silent")<<false<<false;
  QTest::newRow("retry in a session, answered")<<true<<true;QTest::newRow("retry in a session, silent")<<true<<false;
 }
 void requestWithoutAnActionWarmsAKeptHelperFirst(){
  QFETCH(bool,session);QFETCH(bool,answers);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,putgd::test::scaled(400));const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  QCOMPARE(story(d,pid),(QStringList{"warm","warmed","request"}));
  // A peer silent to warm-ups; a request without a session gets a helper of its own that this peer serves.
  const auto asked=answers?d:with(d,{{"fixture","warm-silent"},{"stdioServes",true}});
  const auto answer=session?inSession(provider,asked):ask(provider,asked,asked.settings["fixture"].toString()).objectReference;
  if(answers){
   QCOMPARE(answer["pid"],pid);QCOMPARE(answer["served"].toInt(),4);
   // Without a session it also ends with the request ("exit").
   auto told=story(d,pid);told.removeAll("exit");
   QCOMPARE(told,(QStringList{"warm","warmed","request","warm","warmed","request"}));
  }else{
   // Its warm-up went unanswered: it is not used, and the request's own helper serves it.
   QVERIFY(answer["pid"].toInteger()>0);QVERIFY(answer["pid"]!=pid);QCOMPARE(answer["served"].toInt(),1);
   QCOMPARE(story(d,pid),(QStringList{"warm","warmed","request","warm","exit"}));
  }
  // Without a session it ends with the request; a session's is kept again.
  if(session){QCOMPARE(kept(provider),1);}else{PUTGD_TRY_VERIFY(ended(pid));QCOMPARE(kept(provider),0);}
 }
 // An action re-warms the kept helper and is cancelled before it asks anything (its selection was
 // dismissed). The next action writes a warm-up of its own, whether or not the first was answered, and
 // reads both answers before its request.
 void cancelledReWarmIsFollowedByANewWarmUp_data(){
  QTest::addColumn<bool>("answeredFirst");
  QTest::newRow("answered before the cancel")<<true;QTest::newRow("cancelled before the answer")<<false;
 }
 void cancelledReWarmIsFollowedByANewWarmUp(){
  QFETCH(bool,answeredFirst);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,putgd::test::scaled(3000));const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  // The request's own deadline also bounds the wait for warm-up answers: long enough for both here.
  const auto slow=with(d,{{"fixture","warm-late"},{"warmDelayMs",putgd::test::scaled(500)},{"requestTimeoutMs",putgd::test::scaled(10000)}});
  {
   const auto invoked=provider.anticipate(answeredFirst?d:slow);QVERIFY(invoked);
   if(answeredFirst)PUTGD_TRY_COMPARE(story(d,pid).count("warmed"),2);
  }
  QCOMPARE(kept(provider),1);
  if(!answeredFirst)QCOMPARE(story(d,pid).count("warmed"),1);
  const auto answer=action(provider,answeredFirst?d:slow);
  QCOMPARE(answer["pid"],pid);QCOMPARE(answer["served"].toInt(),5);
  QCOMPARE(story(d,pid),(QStringList{"warm","warmed","request","warm","warmed","warm","warmed","request"}));
  QCOMPARE(kept(provider),1);QVERIFY(running(pid));
 }
 void keptHelperThatSpeaksWhileKeptIsNotWrittenTo(){
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000);const auto d=watched(dir,provider);
  // It says something unasked a moment after its answer, once it is kept.
  const QJsonValue pid=action(provider,with(d,{{"fixture","chatty"},{"chatterMs",putgd::test::scaled(300)}}))["pid"];
  QCOMPARE(kept(provider),1);PUTGD_TRY_COMPARE(story(d,pid).count("noise"),1);
  // The next action writes it nothing; it is ended, and a helper started ahead serves the action.
  const auto answer=action(provider,d);
  QVERIFY(answer["pid"].toInteger()>0);QVERIFY(answer["pid"]!=pid);QCOMPARE(answer["served"].toInt(),2);
  QCOMPARE(story(d,pid),(QStringList{"warm","warmed","request","noise"}));
  PUTGD_TRY_VERIFY(ended(pid));QCOMPARE(kept(provider),1);
 }
 // A kept helper whose warm-up is late may be refreshing the account's session: it is closed and
 // given the grace time to end by itself, and the upload's own helper starts only once it has gone.
 void lateReWarmEndsBeforeItsReplacementStarts_data(){
  QTest::addColumn<bool>("finishes");
  QTest::newRow("answers within the grace and ends")<<true;QTest::newRow("never ends, killed after the grace")<<false;
 }
 void lateReWarmEndsBeforeItsReplacementStarts(){
  QFETCH(bool,finishes);
  const int boundMs=300,graceMs=putgd::test::scaled(2000);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,boundMs,graceMs);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  const auto late=finishes?with(d,{{"fixture","warm-late"},{"warmDelayMs",boundMs+graceMs/2}}):with(d,{{"fixture","warm-stuck"}});
  UploadResult result;QElapsedTimer waited;waited.start();
  const auto answer=action(provider,late,[&]{result=upload(provider,late);return result.receipt.objectReference;});
  const auto took=waited.elapsed();
  QCOMPARE(result.status,QString("uploaded"));QVERIFY(!result.error);
  QVERIFY(answer["pid"].toInteger()>0);QVERIFY(answer["pid"]!=pid);QCOMPARE(answer["served"].toInt(),1);
  QVERIFY(ended(pid));
  if(finishes){
   // It answered late, read the end of its input and exited by itself; nothing killed it.
   QCOMPARE(story(d,pid),(QStringList{"warm","warmed","request","warm","warmed","exit"}));
   QVERIFY(*when(d,answer["pid"],"request")>*when(d,pid,"exit"));
  }else{
   // It never ended by itself: killed once the grace time had passed after its input closed.
   QCOMPARE(story(d,pid),(QStringList{"warm","warmed","request","warm"}));
   QVERIFY2(took>=boundMs+graceMs-100,qPrintable(QString::number(took)));
  }
  QVERIFY2(took<boundMs+graceMs+putgd::test::scaled(3000),qPrintable(QString::number(took)));
 }
 // This provider's own helper still ending holds the account: a request waits for it, hurrying it,
 // instead of reporting the account busy. Its time ran out while a warm-up was unanswered, or it was
 // started ahead of an action nobody used.
 void ownEndingHelperDoesNotMakeTheAccountBusy_data(){
  QTest::addColumn<bool>("expired");
  QTest::newRow("kept helper expired during a warm-up")<<true;QTest::newRow("started-ahead helper nobody used")<<false;
 }
 void ownEndingHelperDoesNotMakeTheAccountBusy(){
  QFETCH(bool,expired);
  const int keepMs=putgd::test::scaled(600),graceMs=putgd::test::scaled(800);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(keepMs,60000,graceMs);const auto d=watched(dir,provider);
  // Busy with a warm-up that never ends, so its retirement would wait up to 30 s unhurried.
  const auto stuck=with(d,{{"fixture","warm-stuck"}});
  QJsonValue pid;
  if(expired){
   pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
   {const auto invoked=provider.anticipate(stuck);QVERIFY(invoked);PUTGD_TRY_COMPARE(story(d,pid).count("warm"),2);}
   QCOMPARE(kept(provider),1);
   PUTGD_TRY_COMPARE(kept(provider),0);
  }else{
   {const auto invoked=provider.anticipate(stuck);QVERIFY(invoked);PUTGD_TRY_VERIFY(startedPid(dir.filePath("pid"))>0);}
   pid=startedPid(dir.filePath("pid"));
  }
  QVERIFY(running(pid));
  const auto answer=inSession(provider,d,[&]{const auto check=ask(provider,d);auto out=check.objectReference;out["error"]=check.error.code;return out;});
  QCOMPARE(answer["error"].toString(),QString());QVERIFY(answer["pid"].toInteger()>0);QVERIFY(answer["pid"]!=pid);QCOMPARE(answer["served"].toInt(),1);
  QVERIFY(ended(pid));QVERIFY(!story(d,pid).contains("exit"));
 }
 void twoAccountsAreKeptAndTakenIndependently(){
  const int keepMs=putgd::test::scaled(1500);
  QTemporaryDir one,two;QVERIFY(one.isValid()&&two.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(keepMs,2000);
  const auto a=watched(one,provider),b=watched(two,provider);
  const QJsonValue pidA=action(provider,a)["pid"],pidB=action(provider,b)["pid"];
  QVERIFY(pidA!=pidB);QCOMPARE(kept(provider),2);
  // Taking one leaves the other kept; the one taken is kept again, its time counted afresh.
  std::this_thread::sleep_for(std::chrono::milliseconds(keepMs/2));
  QCOMPARE(action(provider,a)["pid"],pidA);QCOMPARE(kept(provider),2);
  PUTGD_TRY_VERIFY(!running(pidB));QVERIFY(running(pidA));QCOMPARE(kept(provider),1);
  PUTGD_TRY_VERIFY(!running(pidA));QCOMPARE(kept(provider),0);
 }
 // The bound is counted from when the warm-up was written: one written long before and still unanswered
 // is not waited for again.
 void reWarmBoundRunsFromItsWrite(){
  const int boundMs=putgd::test::scaled(1500);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,boundMs);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  // A request deadline longer than the bound, so only the bound decides how long the warm-up is waited for.
  const auto silent=with(d,{{"fixture","warm-silent"},{"requestTimeoutMs",putgd::test::scaled(10000)}});UploadResult result;qint64 took=0;
  const auto answer=action(provider,silent,[&]{
   std::this_thread::sleep_for(std::chrono::milliseconds(boundMs+200));
   QElapsedTimer waited;waited.start();result=upload(provider,silent);took=waited.elapsed();return result.receipt.objectReference;
  });
  QCOMPARE(result.status,QString("uploaded"));QVERIFY(answer["pid"]!=pid);
  QVERIFY2(took<boundMs,qPrintable(QString::number(took)));
 }
 static ShareResult shareLink(ProtonProvider& provider,const Destination& d) {
  ShareRequest req;req.id="synthetic-share";req.action="create";req.receipt.destination=d;ShareResult sharing;
  provider.share(req,[](const QJsonObject&,auto ack){ack({});},[&](ShareResult r){sharing=r;});return sharing;
 }
 // A publish as an action makes it, in its session: name check, upload and link. The answer is the
 // name check's helper, the upload's, and the first error any of the three gave.
 static QJsonObject publish(ProtonProvider& provider,const Destination& d) {
  const auto check=ask(provider,d,d.settings["fixture"].toString());const auto stored=upload(provider,d);const auto link=shareLink(provider,d);
  auto out=check.objectReference;out["uploadPid"]=stored.receipt.objectReference["pid"];
  out["error"]=check.error?check.error.code:stored.error?stored.error.code:link.error.code;
  return out;
 }
 // The synthetic peer answers one method late (delayMethod, delayMs); the deadline outlasts it.
 static Destination slowly(const Destination& d,const QString& method,int delayMs) {
  return with(d,{{"delayMethod",method},{"delayMs",delayMs},{"requestTimeoutMs",putgd::test::scaled(10000)}});
 }
 // A stat or reconcile of the published file through the session's helper (its error code); nothing for other methods.
 static QString follow(ProtonProvider& provider,const Destination& d,const QString& method) {
  StatResult result;
  if(method=="stat"){StorageReceipt receipt;receipt.destination=d;provider.stat(receipt,[&](StatResult r){result=r;});}
  else if(method=="reconcile"){UploadRequest req;req.destination=d;req.candidate="synthetic.txt";req.publicationId="synthetic";provider.reconcile(req,[&](StatResult r){result=r;});}
  return result.error.code;
 }
 // A name check, link request, stat or reconcile that took longer than KeptSlowMs from its write to its answer marks the
 // helper: it is neither kept nor passed on, it ends by itself, and the next action starts its own
 // without finding the account busy. An upload's time is the file's and the uplink's: it marks nothing.
 void slowAnswerEndsTheHelperWithItsSession_data(){
  QTest::addColumn<QString>("method");QTest::addColumn<bool>("over");QTest::addColumn<bool>("keptAfter");
  QTest::newRow("slow share")<<"share"<<true<<false;
  QTest::newRow("slow checkName")<<"checkName"<<true<<false;
  QTest::newRow("slow stat")<<"stat"<<true<<false;
  QTest::newRow("slow reconcile")<<"reconcile"<<true<<false;
  QTest::newRow("slow upload")<<"upload"<<true<<true;
  QTest::newRow("share just under the threshold")<<"share"<<false<<true;
 }
 void slowAnswerEndsTheHelperWithItsSession(){
  QFETCH(QString,method);QFETCH(bool,over);QFETCH(bool,keptAfter);
  const int slowMs=putgd::test::scaled(600);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000,ProtonProvider::KeptGraceMs,slowMs);
  const auto d=with(watched(dir,provider),{{"requestTimeoutMs",putgd::test::scaled(10000)}});
  const auto delayed=slowly(d,method,over?slowMs+200:slowMs/2);
  // A stat or reconcile follows the publish in the same session, as History's checks would.
  const auto first=action(provider,delayed,[&]{auto out=publish(provider,delayed);const auto followed=follow(provider,delayed,method);if(out["error"].toString().isEmpty())out["error"]=followed;return out;});
  const QJsonValue pid=first["pid"];
  QCOMPARE(first["error"].toString(),QString());QVERIFY(pid.toInteger()>0);QCOMPARE(first["uploadPid"],pid);
  if(keptAfter){
   QCOMPARE(kept(provider),1);QVERIFY(running(pid));
   QCOMPARE(action(provider,d)["pid"],pid);
  }else{
   QCOMPARE(kept(provider),0);
   // At once, while it may still be ending: the action waits for it instead of finding the account busy.
   const auto next=action(provider,d,[&]{const auto check=ask(provider,d);auto out=check.objectReference;out["error"]=check.error.code;return out;});
   QCOMPARE(next["error"].toString(),QString());QVERIFY(next["pid"].toInteger()>0);QVERIFY(next["pid"]!=pid);
   // Its input closed and it ended by itself; nothing killed it.
   PUTGD_TRY_VERIFY(ended(pid));QVERIFY(story(d,pid).contains("exit"));
  }
  QCOMPARE(kept(provider),1);
 }
 // A helper's first answer includes its start and sign-in: a slow one does not mark it.
 void slowFirstAnswerOfANewHelperDoesNotMarkIt(){
  const int slowMs=putgd::test::scaled(600);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000,ProtonProvider::KeptGraceMs,slowMs);
  const auto d=watched(dir,provider);
  // A retry: a session with no action invoked, so no helper was started ahead and warmed.
  const auto first=inSession(provider,slowly(d,"checkName",slowMs+200));
  QCOMPARE(first["served"].toInt(),1);QCOMPARE(kept(provider),1);
  QCOMPARE(action(provider,d)["pid"],first["pid"]);
 }
 // Two operations invoked together, the first's link slow: its helper is not passed to the second, which
 // waits for it to end and then starts its own, without finding the account busy. The new one is kept.
 void slowHelperIsNotPassedToAWaitingOperation(){
  const int slowMs=putgd::test::scaled(600);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000,ProtonProvider::KeptGraceMs,slowMs);
  const auto d=with(watched(dir,provider),{{"requestTimeoutMs",putgd::test::scaled(10000)}});
  const auto delayed=slowly(d,"share",slowMs+200);
  auto first=provider.anticipate(delayed),second=provider.anticipate(d);QVERIFY(first);QVERIFY(second);
  QJsonObject one,other;
  std::jthread([&]{const auto session=provider.openSession(delayed);one=publish(provider,delayed);}).join();
  // The second is still registered when the first's session ends.
  std::jthread([&]{const auto session=provider.openSession(d);other=publish(provider,d);}).join();
  first.reset();second.reset();
  QCOMPARE(one["error"].toString(),QString());QCOMPARE(other["error"].toString(),QString());
  QVERIFY(one["pid"].toInteger()>0);QVERIFY(other["pid"].toInteger()>0);QVERIFY(other["pid"]!=one["pid"]);
  QCOMPARE(other["served"].toInt(),1);QCOMPARE(other["uploadPid"],other["pid"]);
  PUTGD_TRY_VERIFY(ended(one["pid"]));QVERIFY(story(d,one["pid"]).contains("exit"));
  QCOMPARE(kept(provider),1);QVERIFY(running(other["pid"]));
 }
 // Operation A's link is slow, so its helper is retired at its end instead of passed to operation B,
 // registered and waiting, and ends a moment after its input closes; B's worker waits for it. Operation
 // C is invoked (anticipate, which starts a helper ahead and publishes it as waiting) on B's worker thread
 // once that wait has ended ("awaited"), or just before B would start a helper ("starting"). B takes C's
 // helper instead of finding the account busy, and C's operation is served by it after B. In the last
 // row C's invocation ends at once unused, so its helper is retiring, and never ending by itself, while
 // B waits for the lock: B finds the account busy and nothing waiting, waits for that retirement (which
 // it hurries) and starts its own. Never more than one helper of the account is running.
 void requestTakesAHelperStartedAheadWhileItWaited_data(){
  QTest::addColumn<QString>("stage");QTest::addColumn<bool>("endsUnused");QTest::addColumn<QStringList>("stages");
  QTest::newRow("invoked when the wait ends")<<"awaited"<<false<<QStringList{"awaited"};
  QTest::newRow("invoked just before the start")<<"starting"<<false<<QStringList{"awaited","starting"};
  QTest::newRow("invoked and ended unused before the start")<<"starting"<<true<<QStringList{"awaited","starting","awaited","starting"};
 }
 void requestTakesAHelperStartedAheadWhileItWaited(){
  QFETCH(QString,stage);QFETCH(bool,endsUnused);QFETCH(QStringList,stages);
  const int slowMs=putgd::test::scaled(600),graceMs=putgd::test::scaled(1500);
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000,graceMs,slowMs);
  // Every helper ends 400 ms after its input closes, within the grace; C's in the last row only after a minute.
  const auto d=with(watched(dir,provider),{{"requestTimeoutMs",putgd::test::scaled(10000)},{"exitDelayMs",putgd::test::scaled(400)}});
  const auto delayed=slowly(d,"share",slowMs+200),invokedLater=endsUnused?with(d,{{"exitDelayMs",60000}}):d;
  AliveWatch alive(d.settings["log"].toString());
  auto a=provider.anticipate(delayed),b=provider.anticipate(d);QVERIFY(a);QVERIFY(b);
  QJsonObject one,other,third;
  std::jthread([&]{const auto session=provider.openSession(delayed);one=publish(provider,delayed);}).join();
  QCOMPARE(one["error"].toString(),QString());QCOMPARE(kept(provider),0);
  std::shared_ptr<void> c;QStringList seen;bool aEndedFirst=false,invoked=false;
  provider.setAcquireHookForTesting([&](const char* where){
   seen.append(QString::fromLatin1(where));
   if(invoked||QLatin1String(where)!=stage)return;
   aEndedFirst=ended(one["pid"]);
   c=provider.anticipate(invokedLater);invoked=bool(c);
   if(endsUnused)c.reset();
  });
  std::jthread([&]{const auto session=provider.openSession(d);other=publish(provider,d);}).join();
  provider.setAcquireHookForTesting({});
  QVERIFY(invoked);QCOMPARE(other["error"].toString(),QString());
  QCOMPARE(seen,stages);QVERIFY(aEndedFirst);QVERIFY(other["pid"].toInteger()>0);QVERIFY(other["pid"]!=one["pid"]);
  QCOMPARE(other["uploadPid"],other["pid"]);
  // A's helper ended by itself, before any later helper wrote anything.
  QVERIFY(story(d,one["pid"]).contains("exit"));
  const auto later=others(d,{one["pid"].toInteger()});
  QVERIFY(!later.isEmpty());
  for(const auto pid:later)for(const auto& event:events(d.settings["log"].toString()))if(event.pid==pid)QVERIFY(event.at>*when(d,one["pid"],"exit"));
  if(!endsUnused){
   // B used the helper C's invocation started: its warm-up was the first line it read.
   QCOMPARE(later,QList<qint64>{other["pid"].toInteger()});
   QCOMPARE(other["served"].toInt(),2);QCOMPARE(story(d,other["pid"]).value(0),QString("warm"));
   // C's operation, invoked above, is served by that same helper, which B's session passed on.
   std::jthread([&]{const auto session=provider.openSession(d);third=publish(provider,d);}).join();
   QCOMPARE(third["error"].toString(),QString());QCOMPARE(third["pid"],other["pid"]);QCOMPARE(third["served"].toInt(),5);
   c.reset();
  }else{
   // C's helper was killed once B had waited past the grace; B started its own after it had gone.
   QCOMPARE(later.size(),2);const QJsonValue cPid=later.first();QCOMPARE(later.last(),other["pid"].toInteger());
   QCOMPARE(story(d,cPid),(QStringList{"warm","warmed","closed"}));QVERIFY(ended(cPid));
   QCOMPARE(other["served"].toInt(),1);
  }
  b.reset();a.reset();
  QCOMPARE(kept(provider),1);QVERIFY(running(other["pid"]));
  QCOMPARE(alive.most.load(),1);
 }
 // A request waiting for this provider's retiring helper (one that ends only a minute after its input
 // closes) is cancelled, or the provider is shut down: it returns at once as cancelled, starts nothing,
 // and stops hurrying that helper; the provider then ends promptly.
 void requestWaitingOnARetirementEndsPromptly_data(){
  QTest::addColumn<bool>("shutdown");
  QTest::newRow("cancelled")<<false;QTest::newRow("provider shut down")<<true;
 }
 void requestWaitingOnARetirementEndsPromptly(){
  QFETCH(bool,shutdown);
  const int graceMs=putgd::test::scaled(3000);
  QTemporaryDir dir;QVERIFY(dir.isValid());auto provider=std::make_unique<ProtonProvider>();provider->setKeepTimesForTesting(60000,2000,graceMs);
  const auto d=with(watched(dir,*provider),{{"exitDelayMs",60000}});
  {const auto invoked=provider->anticipate(d);QVERIFY(invoked);PUTGD_TRY_VERIFY(startedPid(dir.filePath("pid"))>0);}
  const QJsonValue pid=startedPid(dir.filePath("pid"));
  // Nobody used it: it is retiring, its input closed.
  PUTGD_TRY_VERIFY(story(d,pid).contains("closed"));
  auto cancel=std::make_shared<std::atomic_bool>(false);std::atomic_bool done{false};NameCheck result;
  std::jthread worker([&]{provider->checkName(d,"synthetic.txt",[&](NameCheck value){result=value;},cancel);done=true;});
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  QVERIFY(!done.load());QVERIFY(running(pid));
  QElapsedTimer ending;ending.start();
  if(shutdown)provider->shutdown();else cancel->store(true);
  worker.join();
  QVERIFY2(ending.elapsed()<putgd::test::scaled(500),qPrintable(QString::number(ending.elapsed())));
  QCOMPARE(result.status,QString("inconclusive"));QCOMPARE(result.error.code,QString("operation_cancelled"));
  QCOMPARE(provider->diagnostics()["activeHelpers"].toInt(),0);QCOMPARE(kept(*provider),0);
  // It started no helper of its own.
  QCOMPARE(others(d,{pid.toInteger()}),QList<qint64>{});
  // Nothing waits for the account any more, so nothing hurries the retiring helper past its grace.
  if(!shutdown)PUTGD_VERIFY_STEADY(running(pid),graceMs+500);
  QElapsedTimer closing;closing.start();provider.reset();
  QVERIFY2(closing.elapsed()<putgd::test::scaled(2000),qPrintable(QString::number(closing.elapsed())));QVERIFY(ended(pid));
 }
 // Another process holding the account: the request reports it busy without starting anything, after two
 // waits for the lock (the second in case the holder was one of this provider's helpers, retired since).
 void accountBusyNeverDispatches(){
  ProtonProvider provider;auto d=destination();const auto root=QString("/tmp/putgd-proton-accounts-%1").arg(getuid());QVERIFY(::mkdir(QFile::encodeName(root).constData(),0700)==0||errno==EEXIST);const QFileInfo info(root);QVERIFY(info.isDir()&&!info.isSymLink());QCOMPARE(info.ownerId(),uint(getuid()));QVERIFY(!(info.permissions()&(QFile::ReadGroup|QFile::WriteGroup|QFile::ExeGroup|QFile::ReadOther|QFile::WriteOther|QFile::ExeOther)));
  const auto key=QString::fromLatin1(QCryptographicHash::hash(d.credentialReference["reference"].toString().toUtf8(),QCryptographicHash::Sha256).toHex());QLockFile lock(QDir(root).filePath(key+".lock"));lock.setStaleLockTime(0);QVERIFY(lock.tryLock());
  QElapsedTimer waited;waited.start();
  const auto r=upload(provider,d);const auto took=waited.elapsed();
  QCOMPARE(r.status,QString("failed"));QCOMPARE(r.error.code,QString("proton_account_busy"));QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
  QVERIFY2(took>=2*2000-50&&took<2*2000+putgd::test::scaled(3000),qPrintable(QString::number(took)));
 }
};
QTEST_GUILESS_MAIN(ProtonTransportTest)
#include "test_proton_transport.moc"
