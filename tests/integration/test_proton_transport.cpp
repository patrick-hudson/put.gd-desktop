#include <QElapsedTimer>
#include "fixtures/Waits.h"
#include "storage/proton/ProtonProvider.h"
#include <QCryptographicHash>
#include <QDBusConnection>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QTest>
#include <QUuid>
#include <unistd.h>
#include <sys/stat.h>
#include <cerrno>
#include <QFileInfo>
using namespace putgd;
// The default collection of a Secret Service on the test's private bus.
class LockedCollection:public QObject {
 Q_OBJECT
 Q_CLASSINFO("D-Bus Interface","org.freedesktop.Secret.Collection")
 Q_PROPERTY(bool Locked READ locked)
public:
 bool isLocked=true;
 bool locked()const{return isLocked;}
};
class ProtonTransportTest:public QObject {
 Q_OBJECT
 static Destination destination(const QString& fixture="auth") {
  auto settings=ProtonProvider::defaults();settings["fixture"]=fixture;settings["requestTimeoutMs"]=1000;
  return {"proton-drive","synthetic","revision",settings,{{"mode","keychain"},{"reference","putgd/proton/transport-"+QUuid::createUuid().toString(QUuid::WithoutBraces)}}};
 }
 static UploadResult upload(ProtonProvider& provider,const Destination& d,std::shared_ptr<std::atomic_bool> cancel={},std::function<void(const UploadProgress&)> progress={},std::optional<int> timeoutOverride={}) {
  UploadRequest req;req.destination=d;req.condition="absent";req.candidate="synthetic.txt";req.publicationId="synthetic";
  req.cancellation=std::move(cancel);req.progress=std::move(progress);req.requestTimeoutMs=timeoutOverride;
  UploadResult result;provider.upload(req,[&](UploadResult r){result=r;});return result;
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
  QFETCH(QString,fixture);QFETCH(QString,status);QFETCH(QString,error);ProtonProvider provider;provider.setUploadTimeoutsForTesting(1000,1000);const auto d=destination(fixture);
  const auto r=upload(provider,d);QCOMPARE(r.status,status);QCOMPARE(r.error.code,error);
  ShareRequest req;req.id="synthetic-share";req.action="create";req.receipt.destination=d;ShareResult sharing;
  provider.share(req,[](const QJsonObject&,auto ack){ack({});},[&](ShareResult r){sharing=r;});QCOMPARE(sharing.status,status);QCOMPARE(sharing.error.code,error);QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
 // #3982: an upload that keeps sending new bytes outlasts its stall limit, while one that stalls
 // or only rolls back/repeats ends with proton_request_timeout and a truthful message.
 void slowMovingUploadOutlastsStallLimit(){
  ProtonProvider provider;provider.setUploadTimeoutsForTesting(1000,1000);
  QList<UploadProgress> seen;
  const auto r=upload(provider,destination("slow-upload"),{},[&](const UploadProgress& p){seen.append(p);});
  QCOMPARE(r.status,QString("uploaded"));QVERIFY(!r.error);
  QVERIFY(seen.size()>=5);QCOMPARE(seen.last().phase,QString("finalizing"));
  QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
 void stalledOrRollbackUploadTimesOutWithTruthfulMessage_data(){
  QTest::addColumn<QString>("fixture");
  QTest::newRow("stall-after-progress")<<QString("stall-after-progress");
  QTest::newRow("rollback-and-repeat")<<QString("rollback-stall");
 }
 void stalledOrRollbackUploadTimesOutWithTruthfulMessage(){
  QFETCH(QString,fixture);ProtonProvider provider;provider.setUploadTimeoutsForTesting(1000,1000);
  QElapsedTimer waited;waited.start();
  const auto r=upload(provider,destination(fixture));
  const auto took=waited.elapsed();
  QCOMPARE(r.status,QString("unknown"));QCOMPARE(r.error.code,QString("proton_request_timeout"));
  QCOMPARE(r.error.details["reason"].toString(),QString("deadline"));
  QCOMPARE(r.error.details["timeoutMs"].toInt(),1000);
  QVERIFY2(r.error.message.contains("made no progress for 1 seconds"),qPrintable(r.error.message));
  QVERIFY2(r.error.message.contains("may already be in Proton Drive"),qPrintable(r.error.message));
  QVERIFY2(took>=1150,qPrintable(QString::number(took)));
  QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
 // #3982: after the last byte (finalizing), the upload waits up to the finalize limit even when
 // longer than the stall limit, and cannot be extended again by duplicate finalizing or byte lines.
 void uploadFinalizingGetsItsOwnWaitAndTimesOutCleanly(){
  ProtonProvider provider;provider.setUploadTimeoutsForTesting(1000,2600);
  auto d=destination("long-finalize");
  const auto ok=upload(provider,d);
  QCOMPARE(ok.status,QString("uploaded"));QVERIFY(!ok.error);
  provider.setUploadTimeoutsForTesting(1000,1400);
  auto slow=destination("finalize-timeout");
  const auto timedOut=upload(provider,slow);
  QCOMPARE(timedOut.status,QString("unknown"));QCOMPARE(timedOut.error.code,QString("proton_request_timeout"));
  QCOMPARE(timedOut.error.details["phase"].toString(),QString("finalizing"));
  QCOMPARE(timedOut.error.details["timeoutMs"].toInt(),1400);
  QVERIFY2(timedOut.error.message.contains("didn't finish saving the file within 1.4 seconds"),qPrintable(timedOut.error.message));
  QVERIFY2(timedOut.error.message.contains("may already be in Proton Drive"),qPrintable(timedOut.error.message));
 }
 // #3982: production default enforces the 300 s upload stall floor even with a smaller Request
 // deadline, while non-upload requests keep the configured Request deadline.
 void uploadEnforcesStallFloorWhileOtherRequestsKeepConfiguredDeadline(){
  ProtonProvider provider;
  QCOMPARE(ProtonProvider::UploadStallFloorMs,300000);
  QCOMPARE(ProtonProvider::UploadFinalizeFloorMs,300000);
  const auto uploaded=upload(provider,destination("slow-reply"));
  QCOMPARE(uploaded.status,QString("uploaded"));QVERIFY(!uploaded.error);
  ShareRequest req;req.id="synthetic-share";req.action="create";req.receipt.destination=destination("timeout");
  ShareResult sharing;provider.share(req,[](const QJsonObject&,auto ack){ack({});},[&](ShareResult r){sharing=r;});
  QCOMPARE(sharing.status,QString("unknown"));QCOMPARE(sharing.error.code,QString("proton_request_timeout"));
  QCOMPARE(sharing.error.details["timeoutMs"].toInt(),1000);
 }
 // #3982: cancelling a moving upload still stops promptly and reports unknown ("file may already be there").
 void cancelStopsMovingUploadPromptly(){
  ProtonProvider provider;provider.setUploadTimeoutsForTesting(1000,1000);
  auto cancel=std::make_shared<std::atomic_bool>(false);
  QElapsedTimer waited;waited.start();
  const auto r=upload(provider,destination("cancel-slow"),cancel,[&](const UploadProgress& p){
   if(p.bytesTransferred&&*p.bytesTransferred>=200)cancel->store(true);
  });
  QCOMPARE(r.status,QString("unknown"));QCOMPARE(r.error.code,QString("proton_result_unknown"));
  QVERIFY2(r.error.message.contains("Upload was cancelled after it was sent"),qPrintable(r.error.message));
  QVERIFY2(waited.elapsed()<2000,qPrintable(QString::number(waited.elapsed())));
  QCOMPARE(provider.diagnostics()["activeHelpers"].toInt(),0);
 }
 // #3982: retrying with a raised attempt budget (as OperationService::retry passes) lets a slower gap pass.
 void retryWithRaisedRequestTimeoutOverridesStallLimit(){
  ProtonProvider provider;provider.setUploadTimeoutsForTesting(1000,1000);
  const auto d=destination("slow-reply");
  const auto first=upload(provider,d);
  QCOMPARE(first.status,QString("unknown"));QCOMPARE(first.error.code,QString("proton_request_timeout"));
  const auto retried=upload(provider,d,{},{},3000);
  QCOMPARE(retried.status,QString("uploaded"));QVERIFY(!retried.error);
 }
 // A helper that finds no session while the keychain's default collection is locked was hidden
 // the session, not signed out: the user is told to unlock, not to reconnect.
 void lockedKeychainIsNotSignedOut(){
  auto bus=QDBusConnection::sessionBus();QVERIFY(bus.isConnected());
  LockedCollection collection;
  QVERIFY(bus.registerObject("/org/freedesktop/secrets/aliases/default",&collection,QDBusConnection::ExportAllProperties));
  QVERIFY(bus.registerService("org.freedesktop.secrets"));
  ProtonProvider provider;
  auto r=upload(provider,destination("auth"));
  QCOMPARE(r.status,QString("failed"));QCOMPARE(r.error.code,QString("keychain_unavailable"));QVERIFY(r.error.details["locked"].toBool());
  // The upload preflight's name check carries the failure inside an ok reply; its status stays.
  NameCheck check;
  provider.checkName(destination("nested-auth"),"name.png",[&](NameCheck value){check=value;});
  QCOMPARE(check.status,QString("inconclusive"));QCOMPARE(check.error.code,QString("keychain_unavailable"));QVERIFY(check.error.details["locked"].toBool());
  // An open keychain: the account really is signed out.
  collection.isLocked=false;
  QCOMPARE(upload(provider,destination("auth")).error.code,QString("authentication_required"));
  provider.checkName(destination("nested-auth"),"name.png",[&](NameCheck value){check=value;});
  QCOMPARE(check.error.code,QString("authentication_required"));
  // #3151: a login that isn't in an open keychain is nothing to delete; a locked keychain may hide it.
  Error forgetting;QCOMPARE(provider.setup("forgetCredentials",destination("auth"),{},forgetting),(QJsonObject{{"deleted",false}}));QVERIFY(!forgetting);
  collection.isLocked=true;
  // The helper would crash here: it isn't asked, so the link password stays with the login.
  provider.setup("forgetCredentials",destination("crash"),{{"passwordReference","synthetic-link-password"}},forgetting);
  QCOMPARE(forgetting.code,QString("credential_access_denied"));QVERIFY(forgetting.details["locked"].toBool());collection.isLocked=false;
  QVERIFY(bus.unregisterService("org.freedesktop.secrets"));bus.unregisterObject("/org/freedesktop/secrets/aliases/default");
  r=upload(provider,destination("auth"));
  QCOMPARE(r.error.code,QString("authentication_required"));
 }
 void invalidOrUnboundedProgressIsUnknown_data(){
  QTest::addColumn<QString>("fixture");QTest::addColumn<int>("timeoutMs");
  // An untrusted helper's malformed progress and an unbounded flood both fail closed.
  QTest::newRow("bad-progress-negative")<<"bad-progress-negative"<<1000;
  // Parsing 40000 lines can outlast a 1 s deadline on a loaded runner, so this row's deadline cannot be reached (#236).
  QTest::newRow("flood")<<"flood"<<120000;
 }
 void invalidOrUnboundedProgressIsUnknown(){
  QFETCH(QString,fixture);QFETCH(int,timeoutMs);ProtonProvider provider;auto d=destination(fixture);d.settings["requestTimeoutMs"]=timeoutMs;
  const auto r=upload(provider,d);QCOMPARE(r.status,QString("unknown"));QCOMPARE(r.error.code,QString("proton_protocol"));QVERIFY(!r.error.message.isEmpty());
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
