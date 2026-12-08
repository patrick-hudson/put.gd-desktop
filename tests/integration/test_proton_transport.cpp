#include <thread>
#include <mutex>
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
  std::jthread([&]{const auto session=provider.openSession(d);answer=request?request():ask(provider,d).objectReference;}).join();
  invoked.reset();return answer;
 }
 // One account's destination whose warm-ups the test can find by the helper's pid file.
 static Destination watched(const QTemporaryDir& dir,ProtonProvider& provider) {
  // The runtime's hash is known before anything is started ahead: that never hashes.
  [&]{QCOMPARE(ask(provider,destination("session")).error.code,QString("authentication_required"));}();
  auto d=destination("session");d.settings["pidFile"]=dir.filePath("pid");return d;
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
  ProtonProvider provider;provider.setKeepTimesForTesting(150,2000);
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
  const auto answer=action(provider,silent,[&]{
   // On the operation's own thread, which runs no event loop.
   QElapsedTimer looking;looking.start();
   while(!(reWarmed=startedPid(dir.filePath("pid"))==pid.toInteger())&&looking.elapsed()<5000)std::this_thread::sleep_for(std::chrono::milliseconds(10));
   waited.start();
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
 void requestWithoutASessionUsesAKeptHelper(){
  QTemporaryDir dir;QVERIFY(dir.isValid());ProtonProvider provider;provider.setKeepTimesForTesting(60000,2000);const auto d=watched(dir,provider);
  const QJsonValue pid=action(provider,d)["pid"];QCOMPARE(kept(provider),1);
  // History's stat, share or inspect takes it as it is, and it ends with that request.
  const auto answer=ask(provider,d);QCOMPARE(answer.status,QString("absent"));
  QCOMPARE(answer.objectReference["pid"],pid);QCOMPARE(answer.objectReference["served"].toInt(),3);
  QVERIFY(!running(pid));QCOMPARE(kept(provider),0);
 }
 void accountBusyNeverDispatches(){
  ProtonProvider provider;auto d=destination();const auto root=QString("/tmp/putgd-proton-accounts-%1").arg(getuid());QVERIFY(::mkdir(QFile::encodeName(root).constData(),0700)==0||errno==EEXIST);const QFileInfo info(root);QVERIFY(info.isDir()&&!info.isSymLink());QCOMPARE(info.ownerId(),uint(getuid()));QVERIFY(!(info.permissions()&(QFile::ReadGroup|QFile::WriteGroup|QFile::ExeGroup|QFile::ReadOther|QFile::WriteOther|QFile::ExeOther)));
  const auto key=QString::fromLatin1(QCryptographicHash::hash(d.credentialReference["reference"].toString().toUtf8(),QCryptographicHash::Sha256).toHex());QLockFile lock(QDir(root).filePath(key+".lock"));lock.setStaleLockTime(0);QVERIFY(lock.tryLock());
  const auto r=upload(provider,d);QCOMPARE(r.status,QString("failed"));QCOMPARE(r.error.code,QString("proton_account_busy"));QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
};
QTEST_GUILESS_MAIN(ProtonTransportTest)
#include "test_proton_transport.moc"
