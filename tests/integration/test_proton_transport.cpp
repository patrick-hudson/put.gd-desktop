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
 // History's stat, share or inspect (no session) and a retry (a session, no action invoked) take a
 // kept helper that no warm-up was written to since it was kept: it answers one first.
 // An action re-warms the kept helper and is cancelled before it asks anything (its selection was
 // dismissed). The next action writes a warm-up of its own, whether or not the first was answered, and
 // reads both answers before its request.
 // A kept helper whose warm-up is late may be refreshing the account's session: it is closed and
 // given the grace time to end by itself, and the upload's own helper starts only once it has gone.
 // This provider's own helper still ending holds the account: a request waits for it, hurrying it,
 // instead of reporting the account busy. Its time ran out while a warm-up was unanswered, or it was
 // started ahead of an action nobody used.
 // The bound is counted from when the warm-up was written: one written long before and still unanswered
 // is not waited for again.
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
 // A helper's first answer includes its start and sign-in: a slow one does not mark it.
 // Two operations invoked together, the first's link slow: its helper is not passed to the second, which
 // waits for it to end and then starts its own, without finding the account busy. The new one is kept.
 // Operation A's link is slow, so its helper is retired at its end instead of passed to operation B,
 // registered and waiting, and ends a moment after its input closes; B's worker waits for it. Operation
 // C is invoked (anticipate, which starts a helper ahead and publishes it as waiting) on B's worker thread
 // once that wait has ended ("awaited"), or just before B would start a helper ("starting"). B takes C's
 // helper instead of finding the account busy, and C's operation is served by it after B. In the last
 // row C's invocation ends at once unused, so its helper is retiring, and never ending by itself, while
 // B waits for the lock: B finds the account busy and nothing waiting, waits for that retirement (which
 // it hurries) and starts its own. Never more than one helper of the account is running.
 // A request waiting for this provider's retiring helper (one that ends only a minute after its input
 // closes) is cancelled, or the provider is shut down: it returns at once as cancelled, starts nothing,
 // and stops hurrying that helper; the provider then ends promptly.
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
