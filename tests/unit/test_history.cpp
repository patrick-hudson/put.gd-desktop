#include "core/HistoryStore.h"
#include "core/Log.h"
#include <csignal>
#include <sys/resource.h>
#include "fixtures/U2Fixtures.h"
#include <QTemporaryDir>
#include <QDir>
#include <QSqlQuery>
#include <QJsonDocument>
#include <QTest>
#include <QSet>
#include <QElapsedTimer>
#include <QFile>
#include <QScopeGuard>
#include <QSqlDatabase>
#include <QUuid>
#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>
using namespace putgd;
namespace {
// Makes the last leaf page of one table unreadable, as a disk read error partway through a scan would:
// SQLite reads the earlier leaves, then fails the step that reaches this one.
bool corruptLastLeaf(const QString& path,const QString& table) {
 int root=0;{const auto name=QUuid::createUuid().toString();{auto db=QSqlDatabase::addDatabase("QSQLITE",name);db.setDatabaseName(path);if(!db.open())return false;QSqlQuery q(db);if(!q.exec("SELECT rootpage FROM sqlite_master WHERE type='table' AND name='"+table+"'")||!q.next())return false;root=q.value(0).toInt();}QSqlDatabase::removeDatabase(name);}
 QFile file(path);if(root<2||!file.open(QIODevice::ReadWrite))return false;
 file.seek(16);const auto sizeBytes=file.read(2);if(sizeBytes.size()!=2)return false;qint64 pageSize=(uchar(sizeBytes[0])<<8)|uchar(sizeBytes[1]);if(pageSize==1)pageSize=65536;
 int page=root,depth=0;
 for(;;){
  if(!file.seek((page-1)*pageSize))return false;const auto header=file.read(12);if(header.size()!=12)return false;
  if(uchar(header[0])==0x0d)break;                    // a table leaf
  if(uchar(header[0])!=0x05)return false;              // not an interior table page
  page=int((uchar(header[8])<<24)|(uchar(header[9])<<16)|(uchar(header[10])<<8)|uchar(header[11]));++depth;
 }
 if(depth==0)return false;                             // one page only: the scan would not read any row first
 file.seek((page-1)*pageSize);return file.write(QByteArray(1,'\0'))==1&&file.flush();
}
}
class HistoryTest:public QObject {
 Q_OBJECT
private slots:
 void expiredLinkRefreshPreservesIdentityAndSurvivesReopen() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");HistoryStore store(path);
  Operation op;op.id="expiring";op.created="2026-11-09T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=Settings::fromValidated(Settings::defaults());
  OperationItem item;item.artifact.id="expired-item";item.artifact.name="synthetic.txt";item.uploadStatus="uploaded";
  auto& receipt=item.receipt;receipt.destination={"opaque","original","original-revision",{{"opaque","saved"}},{{"mode","keychain"},{"reference","original-reference"}}};
  receipt.objectReference={{"schemaVersion",1},{"opaque","object-id"},{"linkExpiresAt","2000-01-01T00:00:00.000Z"}};
  receipt.publicationId="publication";receipt.concurrencyToken="token";receipt.directUrl="https://example.invalid/old?token=synthetic";op.items={item};
  QVERIFY(!store.saveOperation(op));QVERIFY(!store.detail(item.artifact.id)["linkAvailable"].toBool());QVERIFY(store.detail(item.artifact.id)["linkRefreshable"].toBool());
  auto renewed=receipt;renewed.directUrl="https://example.invalid/fresh?token=synthetic";renewed.objectReference["linkExpiresAt"]="2099-01-01T00:00:00.000Z";
  auto wrong=renewed;wrong.destination.profileId="current";QCOMPARE(store.refreshLink(item.artifact.id,receipt,wrong).code,QString("link_identity_changed"));
  QVERIFY(!store.refreshLink(item.artifact.id,receipt,renewed));
  HistoryStore reopened(path);QCOMPARE(reopened.detail(item.artifact.id)["receipt"].toObject(),renewed.toJson());QVERIFY(reopened.detail(item.artifact.id)["linkAvailable"].toBool());QCOMPARE(reopened.operation(op.id).items[0].receipt.toJson(),renewed.toJson());
  QCOMPARE(store.refreshLink(item.artifact.id,receipt,renewed).code,QString("link_changed"));
  QVERIFY(!store.updateRemote(item.artifact.id,"removed"));QVERIFY(!store.detail(item.artifact.id)["linkRefreshable"].toBool());
  item.artifact.id="public-item";item.receipt.objectReference.remove("linkExpiresAt");op.items={item};QVERIFY(!store.saveOperation(op));const auto publicLink=store.detail(item.artifact.id);QVERIFY(publicLink.contains("linkRefreshable"));QCOMPARE(publicLink["linkRefreshable"].toBool(),false);
 }

 void remoteMetadataReplacementDropsStaleNestedFields() {
  QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));Operation op;op.id="metadata-operation";OperationItem item;item.artifact.id="metadata-item";item.uploadStatus="uploaded";op.items={item};QVERIFY(!store.saveOperation(op));
  auto deletion=[&](QString id,QString status,QJsonObject error,QJsonObject progress) {return QJsonObject{{"id",id},{"state","completed"},{"items",QJsonArray{QJsonObject{{"historyId",item.artifact.id},{"status",status},{"error",error},{"progress",progress}}}}};};
  QVERIFY(!store.saveDeletion(deletion("failed-delete","failed",Error{"synthetic","Failed",{{"stale","old"}}}.toJson(),{{"oldMarker","old"}}),true));
  QVERIFY(!store.saveDeletion(deletion("successful-delete","removed",Error{}.toJson(),{{"phase","done"}}),true));
  const auto detail=store.detail(item.artifact.id);QCOMPARE(detail["remoteError"].toObject(),Error{}.toJson());QCOMPARE(detail["deleteProgress"].toObject(),QJsonObject({{"phase","done"}}));
  QVERIFY(!store.saveDeletion({{"id","pending-delete"},{"state","accepted"},{"items",QJsonArray{QJsonObject{{"historyId",item.artifact.id},{"status","pending"}}}}},true));QVERIFY(!store.detail(item.artifact.id).contains("remoteError"));QVERIFY(!store.detail(item.artifact.id).contains("deleteProgress"));
 }
 void largeClearedLegacyMigrationExpandsDeletionDocumentsOnce() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");Operation op;op.id="bulk-legacy";
  for(int i=0;i<1000;++i){OperationItem item;item.artifact.id=QString("legacy-item-%1").arg(i);item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/deleted";op.items.append(item);}
  {HistoryStore store(path);QVERIFY(!store.saveOperation(op));QVERIFY(!store.clear());}
  const auto connection=QString("large-schema-four");{auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QVERIFY(db.transaction());QSqlQuery q(db);QVERIFY(q.exec("DROP TABLE item_state"));QVERIFY(q.exec("PRAGMA user_version=4"));
   for(int doc=0;doc<200;++doc){QJsonArray targets;for(int target=0;target<100;++target){const auto id=doc<10?QString("legacy-item-%1").arg(doc*100+target):QString("other-%1-%2").arg(doc).arg(target);targets.append(QJsonObject{{"historyId",id},{"status","removed"},{"progress",QJsonObject{{"padding",QString(512,'x')}}}});}q.prepare("INSERT INTO deletions VALUES(?,?)");q.addBindValue(QString("legacy-delete-%1").arg(doc));q.addBindValue(QJsonDocument(QJsonObject{{"items",targets}}).toJson(QJsonDocument::Compact));QVERIFY(q.exec());}QVERIFY(db.commit());db.close();}QSqlDatabase::removeDatabase(connection);
  QElapsedTimer timer;timer.start();HistoryStore upgraded(path);QVERIFY(!upgraded.error());const auto elapsed=timer.elapsed();qInfo()<<"Legacy migration: 1000 cleared items, 200 documents, 20000 targets; elapsed ms"<<elapsed;QVERIFY2(elapsed<10000,qPrintable(QString("Legacy migration took %1 ms").arg(elapsed)));
  const auto restored=upgraded.operation(op.id);QCOMPARE(restored.items.size(),1000);for(const auto& item:restored.items){QCOMPARE(item.remoteStatus,QString("removed"));QVERIFY(!item.linkAvailable());}QCOMPARE(upgraded.list({}).total,0);
 }
 void changedItemCheckpointPreservesRemoteStateAndRollsBackAsAUnit() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");HistoryStore store(path);Operation op;op.id="checkpoint-operation";op.created="2020-01-01T00:00:00.000Z";
  for(int i=0;i<2;++i){OperationItem item;item.artifact.id=QString("checkpoint-item-%1").arg(i);item.artifact.name=QString("item-%1.txt").arg(i);item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/synthetic";op.items.append(item);}QVERIFY(!store.saveOperation(op));QVERIFY(!store.updateRemote(op.items[0].artifact.id,"removed"));
  op.restore(OperationState::Running);op.items[0].local.status="saved";op.items[1].uploadStatus="failed";QVERIFY(!store.checkpointOperation(op,{op.items[0].artifact.id}));QCOMPARE(store.detail(op.items[0].artifact.id)["remoteStatus"].toString(),QString("removed"));QCOMPARE(store.detail(op.items[1].artifact.id)["uploadStatus"].toString(),QString("uploaded"));QCOMPARE(store.operation(op.id).items[1].uploadStatus,QString("failed"));
  const auto connection=QUuid::createUuid().toString();{
   auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);QVERIFY(q.exec("CREATE TRIGGER refuse_checkpoint BEFORE UPDATE ON history BEGIN SELECT RAISE(ABORT,'synthetic checkpoint failure'); END"));
   op.restore(OperationState::Completed);op.items[1].uploadStatus="local_only";QCOMPARE(store.checkpointOperation(op,{op.items[1].artifact.id}).code,QString("history_io"));QCOMPARE(store.operation(op.id).stateName(),QString("running"));QCOMPARE(store.detail(op.items[1].artifact.id)["uploadStatus"].toString(),QString("uploaded"));db.close();
  }QSqlDatabase::removeDatabase(connection);
 }
 void remoteOutcomesHydrateRecentAndSurviveHistoryCleanup() {
  for(bool expire:{false,true}) {
   QTemporaryDir d;const auto path=d.filePath("history.sqlite");Operation op;op.id="op";op.restore(OperationState::Completed);op.created="2000-01-01T00:00:00.000Z";op.settings=Settings::fromValidated(Settings::defaults());
   OperationItem item;item.artifact.id="item";item.artifact.name="synthetic.txt";item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/removed";op.items={item};
   {HistoryStore store(path);QVERIFY(!store.saveOperation(op));
    QJsonObject deletion{{"id","delete"},{"state","completed"},{"items",QJsonArray{QJsonObject{{"historyId","item"},{"status","removed"},{"progress",QJsonObject{{"phase","done"}}}}}}};
    QVERIFY(!store.saveDeletion(deletion));QCOMPARE(store.operation("op").items[0].remoteStatus,QString("removed"));
    QCOMPARE(store.recent(1)[0].toObject()["items"].toArray()[0].toObject()["remoteStatus"].toString(),QString("removed"));
    QVERIFY(!(expire?store.expireBefore("2026-10-11T00:00:00.000Z"):store.clear()));QCOMPARE(store.list({}).total,0);
    QVERIFY(!store.saveOperation(op));QCOMPARE(store.list({}).total,0);
   }
   HistoryStore reopened(path);QVERIFY(!reopened.error());const auto restored=reopened.operation("op");QCOMPARE(restored.items[0].remoteStatus,QString("removed"));QVERIFY(!restored.items[0].linkAvailable());
  }
 }
 // #1759: Remove from History only and a deletion's retry never overlap. A "target" alone sent
 // nothing; a "phase" may have. A retry leaves out a record already removed and retains the rest.
 void removeFromHistoryOnlyAndRetryNeverOverlap() {
  QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));Operation op;op.id="op";op.restore(OperationState::Completed);op.settings=Settings::fromValidated(Settings::defaults());
  for(const auto* id:{"sent-nothing","may-have-sent","unsupported"}){OperationItem item;item.artifact.id=id;item.artifact.name=QString(id)+".png";item.uploadStatus="uploaded";op.items.append(item);}
  QVERIFY(!store.saveOperation(op));
  const auto target=[](const QString& id,const QString& status,const QJsonObject& progress){return QJsonObject{{"historyId",id},{"status",status},{"progress",progress}};};
  QJsonObject doc{{"id","delete"},{"state","completed"},{"items",QJsonArray{target("sent-nothing","failed",{{"schemaVersion",1},{"target",QJsonObject{}}}),target("may-have-sent","unknown",{{"schemaVersion",1},{"phase","delete_intent"}}),target("unsupported","unsupported_safe_removal",{})}}};
  QVERIFY(!store.saveDeletion(doc));
  QCOMPARE(store.forgetBlocker("sent-nothing",{}),QString());QCOMPARE(store.forgetBlocker("may-have-sent",{}),QString("deletion"));
  int removed=-1;QVERIFY(!store.forget({"sent-nothing","may-have-sent"},{},&removed));QCOMPARE(removed,1);
  doc["state"]="running";QVERIFY(!store.startDeletion(doc));
  QCOMPARE(doc["forgotten"].toArray(),QJsonArray{"sent-nothing"});QCOMPARE(doc["items"].toArray().size(),2);
  QCOMPARE(store.forgetBlocker("unsupported",{}),QString("deletion"));
  QVERIFY(!store.forget({"unsupported"},{"delete"},&removed));QCOMPARE(removed,0);
  // #2079: an encrypted page gone, its data file's delete checkpointed and unsettled: the record stays for Retry deletion.
  {OperationItem item;item.artifact.id="encrypted";item.artifact.name="encrypted.png";item.uploadStatus="uploaded";op.items.append(item);QVERIFY(!store.saveOperation(op));
   auto pending=target("encrypted","unknown",{{"schemaVersion",1}});pending["encryptDataProgress"]=QJsonObject{{"schemaVersion",1},{"phase","delete_intent"}};
   QVERIFY(!store.saveDeletion({{"id","encrypted-delete"},{"state","completed"},{"items",QJsonArray{pending}}}));
   QCOMPARE(store.forgetBlocker("encrypted",{}),QString("deletion"));QVERIFY(!store.forget({"encrypted"},{},&removed));QCOMPARE(removed,0);}
 }
 // #1763: a deletion that ends unsupported_safe_removal or version_retained keeps the "phase" checkpoint an
 // interrupted attempt saved: expiry and Clear History keep the record, and a retry keeps the checkpoint.
 // Removing it from History is the way out: the record goes and the next retry drops the target.
 // #1773: of two deletions of a file the newer one (recorded later) holds it. A retried older one keeps an outcome it
 // had recorded and leaves the record's state alone, even when the record still names it (a journal written before
 // this rule); the newer one's retry takes the record back; and while its checkpoint is unsettled, no third deletion
 // takes it over.
 void newerDeletionHoldsItsRecord() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");HistoryStore store(path);Operation op;op.id="op";op.restore(OperationState::Completed);op.settings=Settings::fromValidated(Settings::defaults());
  for(const auto* id:{"a","b"}){OperationItem item;item.artifact.id=id;item.artifact.name=QString(id)+".png";item.uploadStatus="uploaded";op.items.append(item);}
  QVERIFY(!store.saveOperation(op));
  const auto target=[](const QString& id,const QString& status,const QJsonObject& progress){return QJsonObject{{"historyId",id},{"status",status},{"progress",progress}};};
  const QJsonObject none{{"schemaVersion",1}},checkpoint{{"schemaVersion",1},{"phase","delete_intent"}};
  QVERIFY(!store.saveDeletion({{"id","old"},{"state","accepted"},{"items",QJsonArray{target("a","pending",none),target("b","pending",none)}}},true));
  QJsonObject old{{"id","old"},{"state","completed"},{"items",QJsonArray{target("a","removed",none),target("b","failed",none)}}};QVERIFY(!store.saveDeletion(old));
  QVERIFY(!store.saveDeletion({{"id","newer"},{"state","accepted"},{"items",QJsonArray{target("a","pending",none)}}},true));
  QJsonObject newer{{"id","newer"},{"state","completed"},{"items",QJsonArray{target("a","unknown",checkpoint)}}};QVERIFY(!store.saveDeletion(newer));
  old["state"]="running";QVERIFY(!store.startDeletion(old));
  QCOMPARE(store.deletion("old")["items"].toArray()[0].toObject()["status"].toString(),QString("removed"));
  QCOMPARE(store.detail("a")["deleteOperationId"].toString(),QString("newer"));QCOMPARE(store.detail("a")["deleteProgress"].toObject(),checkpoint);
  // A journal written before this rule: the older deletion's write named itself on the record.
  {const auto connection=QUuid::createUuid().toString();{auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);
   QVERIFY(q.exec("UPDATE item_state SET data=json_set(data,'$.deleteOperationId','old','$.remoteStatus','removed') WHERE id='a'"));db.close();}QSqlDatabase::removeDatabase(connection);}
  // Retrying the older one first still leaves the record to the newer one, and keeps its own recorded outcome.
  old["state"]="running";QVERIFY(!store.startDeletion(old));
  {const auto kept=store.deletion("old")["items"].toArray()[0].toObject();QCOMPARE(kept["status"].toString(),QString("removed"));QCOMPARE(kept["takenOverBy"].toString(),QString("newer"));}
  newer["state"]="running";QVERIFY(!store.startDeletion(newer));
  QCOMPARE(newer["items"].toArray()[0].toObject()["status"].toString(),QString("unknown"));QCOMPARE(store.detail("a")["deleteOperationId"].toString(),QString("newer"));
  newer["state"]="completed";QVERIFY(!store.saveDeletion(newer));QCOMPARE(store.forgetBlocker("a",{}),QString("deletion"));
  QCOMPARE(store.saveDeletion({{"id","third"},{"state","accepted"},{"items",QJsonArray{target("a","pending",none)}}},true).code,QString("delete_target_changed"));
 }
 void checkpointedTargetStaysUntilFinalOutcome() {
  for(const auto* outcome:{"unsupported_safe_removal","version_retained"}){
   QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));Operation op;op.id="op";op.restore(OperationState::Completed);op.created="2000-01-01T00:00:00.000Z";op.settings=Settings::fromValidated(Settings::defaults());
   OperationItem item;item.artifact.id="item";item.artifact.name="item.png";item.uploadStatus="uploaded";op.items.append(item);QVERIFY(!store.saveOperation(op));
   const QJsonObject checkpoint{{"schemaVersion",1},{"phase","delete_intent"}};
   QJsonObject doc{{"id","delete"},{"state","running"},{"items",QJsonArray{QJsonObject{{"historyId","item"},{"status","deleting"},{"progress",checkpoint}}}}};
   QVERIFY(!store.saveDeletion(doc));
   doc["state"]="completed";doc["items"]=QJsonArray{QJsonObject{{"historyId","item"},{"status",outcome},{"progress",checkpoint}}};QVERIFY(!store.saveDeletion(doc));
   QVERIFY(!store.expireBefore("2100-01-01T00:00:00.000Z"));QVERIFY(!store.clear());QVERIFY(!store.detail("item").isEmpty());
   doc["state"]="running";QVERIFY(!store.startDeletion(doc));
   QVERIFY(doc["forgotten"].toArray().isEmpty());QCOMPARE(doc["items"].toArray().first().toObject()["progress"].toObject(),checkpoint);
   doc["state"]="completed";QVERIFY(!store.saveDeletion(doc));
   QCOMPARE(store.forgetBlocker("item",{"delete"}),QString("deletion"));
   int removed=-1;QVERIFY(!store.forget({"item"},{},&removed));QCOMPARE(removed,1);
   doc["state"]="running";QVERIFY(!store.startDeletion(doc));QCOMPARE(doc["forgotten"].toArray(),QJsonArray{"item"});QVERIFY(doc["items"].toArray().isEmpty());
  }
 }
 void knownRemovalSurvivesClearAndExpiry() {
  for(bool expire:{false,true}) {
   QTemporaryDir d;const auto path=d.filePath("history.sqlite");Operation op;op.id="op";op.restore(OperationState::Completed);op.created="2000-01-01T00:00:00.000Z";op.settings=Settings::fromValidated(Settings::defaults());OperationItem item;item.artifact.id="item";item.artifact.name="synthetic.txt";item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/removed";op.items={item};
   {HistoryStore store(path);QVERIFY(!store.saveOperation(op));QVERIFY(!store.updateRemote("item","removed"));QVERIFY(!(expire?store.expireBefore("2026-10-11T00:00:00.000Z"):store.clear()));QVERIFY(!store.saveOperation(op));QCOMPARE(store.list({}).total,0);}
   HistoryStore reopened(path);const auto restored=reopened.operation("op");QCOMPARE(restored.items[0].remoteStatus,QString("removed"));QVERIFY(!restored.items[0].linkAvailable());
  }
 }
 void versionFourMigrationPreservesDeletionState() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");Operation op;op.id="op";op.restore(OperationState::Completed);op.settings=Settings::fromValidated(Settings::defaults());OperationItem item;item.artifact.id="item";item.artifact.name="synthetic";item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/original";op.items={item};
  {HistoryStore store(path);QVERIFY(!store.saveOperation(op));QVERIFY(!store.updateRemote("item","removed"));}
  const auto connection=QString("schema-four");{auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);QVERIFY(q.exec("DROP TABLE item_state"));QVERIFY(q.exec("PRAGMA user_version=4"));db.close();}QSqlDatabase::removeDatabase(connection);
  HistoryStore upgraded(path);QVERIFY(!upgraded.error());QVERIFY(!upgraded.clear());QCOMPARE(upgraded.operation("op").items[0].remoteStatus,QString("removed"));QVERIFY(!upgraded.operation("op").items[0].linkAvailable());
 }
 void versionFourClearedDeletionCannotRestoreItsLink() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");Operation op;op.id="legacy-cleared";op.restore(OperationState::Completed);OperationItem item;item.artifact.id="legacy-cleared-item";item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/deleted";op.items={item};
  {HistoryStore store(path);QVERIFY(!store.saveOperation(op));QVERIFY(!store.saveDeletion({{"id","legacy-deletion"},{"state","completed"},{"items",QJsonArray{QJsonObject{{"historyId",item.artifact.id},{"status","removed"}}}}}));QVERIFY(!store.clear());}
  const auto connection=QString("cleared-schema-four");{auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);QVERIFY(q.exec("DROP TABLE item_state"));QVERIFY(q.exec("PRAGMA user_version=4"));db.close();}QSqlDatabase::removeDatabase(connection);
  HistoryStore upgraded(path);QVERIFY(!upgraded.error());QCOMPARE(upgraded.operation(op.id).items[0].remoteStatus,QString("removed"));QVERIFY(!upgraded.operation(op.id).items[0].linkAvailable());QVERIFY(!upgraded.saveOperation(op));QCOMPARE(upgraded.list({}).total,0);QVERIFY(!upgraded.operation(op.id).items[0].linkAvailable());
 }
 void acceptedDeletionRecoversWithoutLosingPendingIdentity() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");const QJsonObject item{{"historyId","item"},{"status","pending"},{"receipt",QJsonObject{{"opaque","original"}}},{"progress",QJsonObject{{"phase","accepted"}}}};
  {HistoryStore store(path);QVERIFY(!store.saveDeletion({{"id","accepted-delete"},{"state","accepted"},{"items",QJsonArray{item}}}));}
  HistoryStore reopened(path);Error error;reopened.recover(&error);QVERIFY(!error);const auto deletion=reopened.deletion("accepted-delete");QCOMPARE(deletion["state"].toString(),QString("interrupted"));QCOMPARE(deletion["items"].toArray()[0].toObject(),item);
 }
 void schemaThreeBackfillUsesProviderIdentityAcrossProfilesAndPages() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");ProviderRegistry registry;registry.add("opaque",std::make_shared<putgd::test::OpaqueProvider>());
  Operation original;original.id="legacy";original.created="2026-10-07T00:00:00.000Z";original.settings=Settings::fromValidated(Settings::defaults());original.destination={"opaque","original-profile","original-revision",{{"workspace","original-space"}}, {}};
  for(int n=0;n<201;++n) {OperationItem ignored;ignored.artifact.id=QString("a%1").arg(n,3,10,QChar('0'));ignored.artifact.name="synthetic";ignored.uploadStatus="uploaded";original.items.append(ignored);}
  OperationItem item;item.artifact.id="z-original";item.artifact.name="synthetic";item.uploadStatus="uploaded";item.receipt.destination=original.destination;item.receipt.publicationId="first";item.receipt.objectReference={{"fileId","opaque-object"},{"revisionId","immutable-first"}};item.receipt.directUrl="https://example.invalid/original";original.items.append(item);
  {HistoryStore store(path);QVERIFY(!store.saveOperation(original));}
  const auto connection=QString("legacy-three");{auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);QVERIFY(q.exec("DROP TABLE item_state"));QVERIFY(q.exec("DROP INDEX history_publication"));QVERIFY(q.exec("ALTER TABLE history DROP COLUMN publication_identity"));QVERIFY(q.exec("PRAGMA user_version=3"));db.close();}QSqlDatabase::removeDatabase(connection);
  HistoryStore upgraded(path);QVERIFY(!upgraded.error());QVERIFY(!upgraded.indexPublications(registry));
  Operation replacement=original;replacement.id="replacement";replacement.destination.profileId="alias-profile";replacement.destination.profileRevision="changed-config";replacement.items={item};auto& next=replacement.items[0];next.artifact.id="z-replacement";next.condition="match";next.receipt.destination=replacement.destination;next.receipt.publicationId="second";next.receipt.objectReference["revisionId"]="immutable-second";QVERIFY(!upgraded.saveOperation(replacement,&registry));
  QCOMPARE(upgraded.detail(item.artifact.id)["remoteStatus"].toString(),QString("superseded"));QCOMPARE(upgraded.detail(item.artifact.id)["receipt"].toObject(),item.receipt.toJson());QCOMPARE(upgraded.detail("a000")["remoteStatus"].toString(),QString("not_requested"));
  Operation other=replacement;other.id="other-workspace";other.items[0].artifact.id="other-item";other.items[0].receipt.destination.settings["workspace"]="another-space";other.items[0].receipt.publicationId="third";QVERIFY(!upgraded.saveOperation(other,&registry));QCOMPARE(upgraded.detail(next.artifact.id)["remoteStatus"].toString(),QString("not_requested"));
 }
 void clearedHistoryStaysClearedAndRemoteErrorsSurviveUpdates() {
  QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));Operation op;op.id="operation";op.created="2026-10-07T00:00:00.000Z";op.settings=Settings::fromValidated(Settings::defaults());op.destination.profileId="test";OperationItem item;item.artifact.id="item";item.artifact.name="fixture.txt";item.artifact.mime="text/plain";item.artifact.category="text";item.uploadStatus="uploaded";op.items={item};QVERIFY(!store.saveOperation(op));
  QVERIFY(!store.updateRemote("item","failed",{"permission_denied","Recorded deletion was denied",{}}));op.copyStatus="copied";QVERIFY(!store.saveOperation(op));QCOMPARE(store.detail("item")["remoteError"].toObject()["code"].toString(),QString("permission_denied"));QVERIFY(!store.clear());QCOMPARE(store.list({}).total,0);op.copyStatus="suppressed";QVERIFY(!store.saveOperation(op));QCOMPARE(store.list({}).total,0);
 }
 void expiryIsExplicitAndRecentActivityIsBounded() {
  QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));Operation op;op.id="operation";op.created="2000-01-01T00:00:00.000Z";op.settings=Settings::fromValidated(Settings::defaults());op.destination.profileId="test";OperationItem item;item.artifact.id="item";item.artifact.name="fixture.txt";item.artifact.mime="text/plain";item.artifact.category="text";item.uploadStatus="uploaded";op.items={item};QVERIFY(!store.saveOperation(op));QCOMPARE(store.list({}).total,1);QCOMPARE(store.recent(1).size(),1);QVERIFY(!store.expireBefore("2026-10-07T00:00:00.000Z"));QCOMPARE(store.list({}).total,0);QCOMPARE(store.recent(1).size(),1);QVERIFY(!store.saveOperation(op));QCOMPARE(store.list({}).total,0);
 }
 // A text recognition (#1428) found mid-job after a crash is marked interrupted
 // and stays so: nothing reads the screen or runs the helper again on its own.
 void interruptedTextRecognitionIsNeverRerun() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");
  {HistoryStore store(path);Operation op;op.id="text-op";op.action="text";op.restore(OperationState::Recognizing);op.phase="recognizing";op.settings=Settings::fromValidated(Settings::defaults());QVERIFY(!store.saveOperation(op));}
  HistoryStore reopened(path);Error error;QCOMPARE(reopened.recover(&error).size(),1);QVERIFY(!error);
  const auto saved=reopened.operation("text-op");QCOMPARE(saved.stateName(),QString("interrupted"));QCOMPARE(saved.error.code,QString("text_interrupted"));QCOMPARE(saved.copyStatus,QString("no_result"));
  QVERIFY(!saved.active());
  reopened.recover(&error);QVERIFY(!error);QCOMPARE(reopened.operation("text-op").toJson(),saved.toJson());
 }
 // The journal and wire strings and the one table of state steps (#1433). A step
 // missing from the table leaves an operation stuck; an extra one lets a finished
 // row be rewritten; a changed string misreads every row another build saved.
 void operationStatesAndStepsMatchTheJournal() {
  using S=OperationState;
  const QList<std::pair<S,QString>> states{{S::Accepted,"accepted"},{S::Acquiring,"acquiring"},{S::Editing,"editing"},{S::Recording,"recording"},{S::Recognizing,"recognizing"},{S::Stored,"stored"},
   {S::Running,"running"},{S::Completed,"completed"},{S::Partial,"partial"},{S::Failed,"failed"},{S::Cancelled,"cancelled"},{S::Interrupted,"interrupted"},{S::Unknown,"unknown"}};
  const QSet<QString> steps{"accepted>acquiring","accepted>recording","accepted>cancelled","accepted>failed","accepted>interrupted",
   "acquiring>editing","acquiring>recognizing","acquiring>stored","acquiring>cancelled","acquiring>failed","acquiring>interrupted",
   "editing>acquiring","editing>cancelled","editing>failed","editing>interrupted","recording>acquiring","recording>cancelled","recording>failed","recording>interrupted",
   "recognizing>completed","recognizing>cancelled","recognizing>failed","recognizing>interrupted","stored>running","stored>completed","stored>cancelled","stored>failed","stored>interrupted",
   "running>completed","running>partial","running>cancelled","running>failed","running>interrupted","running>stored","completed>failed","partial>failed","cancelled>failed",
   "completed>stored","partial>stored","failed>stored","cancelled>stored","interrupted>stored","unknown>stored"};
  for(const auto& [state,name]:states) {
   if(state!=S::Unknown){QCOMPARE(operationStateName(state),name);QCOMPARE(operationState(name),state);}
   for(const auto& [to,toName]:states) {
    const bool allowed=steps.contains(name+">"+toName);
    QVERIFY2(operationStep(state,to)==allowed,qPrintable(name+">"+toName));
    Operation op;op.restore(state);const bool moved=op.advance(to);
    QVERIFY2(moved==(allowed||state==to)&&op.state()==(moved?to:state),qPrintable(name+">"+toName));
   }
  }
  // Older builds never wrote "queued" as a state; a string no build writes stays as it is.
  QCOMPARE(operationState("queued"),S::Unknown);
  const auto newer=Operation::fromJson({{"state","newer-state"}});QCOMPARE(newer.state(),S::Unknown);QCOMPARE(newer.toJson()["state"].toString(),QString("newer-state"));QVERIFY(!newer.active());
 }
 void interruptedStatesNeverPublish() {QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));Operation op;op.id="op";op.restore(OperationState::Running);op.phase="uploading";op.settings=Settings::fromValidated(Settings::defaults());OperationItem item;item.artifact.id="item";item.uploadStatus="uploading";item.phase="uploading";item.uploadProgress=UploadProgress{"uploading",1024,{}};item.candidate="fixed";item.publicationId="marker";op.items={item};QVERIFY(!store.saveOperation(op));auto recovered=store.recover();QCOMPARE(recovered.size(),1);auto saved=store.operation("op");QCOMPARE(saved.stateName(),QString("interrupted"));QCOMPARE(saved.phase,QString("interrupted"));QCOMPARE(saved.copyStatus,QString("no_result"));QCOMPARE(saved.items[0].phase,QString("unknown"));QCOMPARE(saved.items[0].uploadProgress->bytesTransferred.value(),1024);QCOMPARE(saved.items[0].uploadStatus,QString("unknown"));QCOMPARE(saved.items[0].candidate,QString("fixed"));QCOMPARE(saved.items[0].publicationId,QString("marker"));}
 void recoveredInterruptedCopiesSettleWithoutChangingConfirmedReceipts_data() {
  QTest::addColumn<QString>("state");QTest::addColumn<QString>("copy");
  for(const auto& state:QStringList{"accepted","acquiring","stored","running","interrupted"})QTest::newRow(qPrintable(state))<<state<<QString("pending");
  QTest::newRow("already-copied")<<QString("interrupted")<<QString("copied");
  QTest::newRow("already-suppressed")<<QString("interrupted")<<QString("suppressed");
 }
 void recoveredInterruptedCopiesSettleWithoutChangingConfirmedReceipts() {
  QFETCH(QString,state);QFETCH(QString,copy);QTemporaryDir d;const auto path=d.filePath("history.sqlite");
  Operation op;op.id="proton-recovery";op.restore(operationState(state));op.copyStatus=copy;op.settings=Settings::fromValidated(Settings::defaults());
  OperationItem item;item.artifact.id="confirmed-item";item.uploadStatus="uploaded";item.shareStatus="shared";item.publicationId="saved-publication";
  item.receipt.destination={"proton-drive","saved-profile","saved-revision",{},{{"mode","keychain"},{"reference","synthetic-reference"}}};
  item.receipt.objectReference={{"nodeUid","synthetic-node"},{"revisionUid","synthetic-revision"}};item.receipt.concurrencyToken="synthetic-revision";item.receipt.publicationId=item.publicationId;item.receipt.directUrl="https://synthetic.invalid/share#capability";op.items={item};
  {HistoryStore store(path);QVERIFY(!store.saveOperation(op));}
  HistoryStore reopened(path);Error error;reopened.recover(&error);QVERIFY(!error);const auto recovered=reopened.operation(op.id);
  QCOMPARE(recovered.stateName(),QString("interrupted"));QCOMPARE(recovered.copyStatus,copy=="pending"?QString("no_result"):copy);
  QCOMPARE(recovered.items.first().receipt.toJson(),item.receipt.toJson());QCOMPARE(recovered.items.first().publicationId,item.publicationId);
  reopened.recover(&error);QVERIFY(!error);QCOMPARE(reopened.operation(op.id).toJson(),recovered.toJson());
 }
 void populatedLegacyMigrationPreservesReceipts() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite"),connection=QString("legacy-success");QJsonObject row{{"id","item"},{"operationId","operation"},{"itemId","item"},{"created","2026-10-07T00:00:00.000Z"},{"name","fixture.txt"},{"mime","text/plain"},{"category","text"},{"profileId","original"},{"uploadStatus","uploaded"},{"local",QJsonObject{{"status","saved"},{"path",d.filePath("user-copy.txt")}}},{"remoteStatus","failed"},{"receipt",QJsonObject{{"objectReference",QJsonObject{{"opaque","unparsed/%?#"}}},{"directUrl","https://example.invalid/unrelated"}}}};
  {auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);QVERIFY(q.exec("CREATE TABLE history(id TEXT PRIMARY KEY,data BLOB)"));q.prepare("INSERT INTO history VALUES(?,?)");q.addBindValue("item");q.addBindValue(QJsonDocument(row).toJson());QVERIFY(q.exec());QVERIFY(q.exec("PRAGMA user_version=1"));db.close();}QSqlDatabase::removeDatabase(connection);HistoryStore upgraded(path);QVERIFY(!upgraded.error());auto expected=row;expected["linkAvailable"]=true;expected["linkFinishable"]=false;expected["linkRefreshable"]=false;expected["link"]=row["receipt"].toObject()["directUrl"];QCOMPARE(upgraded.detail("item"),expected);QCOMPARE(upgraded.list({}).total,1);
 }
 void migrationIsTransactional() {QTemporaryDir d;const auto path=d.filePath("history.sqlite");const auto connection=QString("legacy");{auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);QVERIFY(q.exec("CREATE TABLE history(id TEXT PRIMARY KEY,data BLOB)"));QVERIFY(q.exec("INSERT INTO history VALUES('preserve','{}')"));QVERIFY(q.exec("PRAGMA user_version=1"));db.close();}QSqlDatabase::removeDatabase(connection);{HistoryStore store(path);QCOMPARE(store.error().code,QString("history_migration"));}{auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QSqlQuery q(db);QVERIFY(q.exec("PRAGMA user_version"));QVERIFY(q.next());QCOMPARE(q.value(0).toInt(),1);QVERIFY(q.exec("SELECT id FROM history"));QVERIFY(q.next());QCOMPARE(q.value(0).toString(),QString("preserve"));db.close();}QSqlDatabase::removeDatabase(connection);}
 // A read error partway through recovery's scan ends it like the last row (Qt's SQLite driver). Recovery must fail
 // then, and apply nothing, so the resident retries it instead of running with unrecovered records (#1576).
 void aReadErrorPartwayThroughRecoveryFailsIt() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");
  {HistoryStore store(path);QVERIFY(!store.error());for(int n=0;n<200;++n){Operation op;op.id=QString("op-%1").arg(n,3,10,QChar('0'));op.restore(n<199?OperationState::Completed:OperationState::Running);op.phase=op.stateName();op.settings=Settings::fromValidated(Settings::defaults());QVERIFY(!store.saveOperation(op));}}
  // Only the last operation is still running, on the page that cannot be read: before it, the scan finds nothing to recover.
  QVERIFY(!QFile::exists(path+"-wal"));QVERIFY(corruptLastLeaf(path,"operations"));
  HistoryStore reopened(path);QVERIFY(!reopened.error());Error error;const auto recovered=reopened.recover(&error);
  QCOMPARE(error.code,QString("history_io"));QVERIFY(recovered.isEmpty());
 }
 // #3135: a failure that isn't a full disk doesn't ask for disk space, and the log says what SQLite reported.
 void aDatabaseErrorIsNotBlamedOnTheDisk() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite"),connection=QString("other");HistoryStore store(path);QVERIFY(!store.error());
  {auto db=QSqlDatabase::addDatabase("QSQLITE",connection);db.setDatabaseName(path);QVERIFY(db.open());QVERIFY(QSqlQuery(db).exec("DROP TABLE operations"));db.close();}QSqlDatabase::removeDatabase(connection);
  logging::open(d.filePath("logs"));Error error;store.operation("any",&error);logging::close();
  QCOMPARE(error.code,QString("history_io"));QCOMPARE(error.message,QString("Couldn't read or save History. Try again."));
  QByteArray log;const QDir logs(d.filePath("logs"));for(const auto& name:logs.entryList(QDir::Files)){QFile file(logs.filePath(name));QVERIFY(file.open(QIODevice::ReadOnly));log+=file.readAll();}
  QVERIFY2(log.contains("no such table: operations"),log.constData());
 }
 // The reason survives the rollback after a commit that failed, which fails too.
 void aFailedCommitKeepsItsReason() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");HistoryStore store(path);Operation op;op.id="op";op.created="2000-01-01T00:00:00.000Z";op.settings=Settings::fromValidated(Settings::defaults());QVERIFY(!store.saveOperation(op));
  OperationItem item;item.artifact.id="item";item.artifact.path=QString(200000,'x');op.items={item};
  logging::open(d.filePath("logs"));
  rlimit before{};QCOMPARE(getrlimit(RLIMIT_FSIZE,&before),0);auto full=before;full.rlim_cur=rlim_t(QFileInfo(path).size());auto* handler=std::signal(SIGXFSZ,SIG_IGN);
  QCOMPARE(setrlimit(RLIMIT_FSIZE,&full),0);const auto error=store.saveOperation(op);setrlimit(RLIMIT_FSIZE,&before);std::signal(SIGXFSZ,handler);logging::close();
  QCOMPARE(error.code,QString("history_io"));
  QByteArray log;const QDir logs(d.filePath("logs"));for(const auto& name:logs.entryList(QDir::Files)){QFile file(logs.filePath(name));QVERIFY(file.open(QIODevice::ReadOnly));log+=file.readAll();}
  QVERIFY2(log.contains("disk I/O error")&&!log.contains("\"sqliteCode\":\"\""),log.constData());
 }
 // Read-then-write transactions must take BEGIN IMMEDIATE
 // so they wait on SQLite's busy timeout instead of failing immediately with SQLITE_BUSY when another
 // connection holds the write lock (#2368).
 void readThenWriteTransactionsWaitForConcurrentWriter() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");
  HistoryStore store(path);QVERIFY(!store.error());
  Operation op;op.id="op-lock";op.created="2026-12-07T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=Settings::fromValidated(Settings::defaults());
  OperationItem item;item.artifact.id="item-lock";item.artifact.name="lock.txt";item.artifact.mime="text/plain";item.artifact.category="text";item.uploadStatus="uploaded";
  item.receipt.destination={"opaque","p1","r1",{{"opaque","saved"}},{{"mode","session"},{"reference",QJsonValue::Null}}};
  item.receipt.objectReference={{"schemaVersion",1},{"opaque","obj-1"},{"linkExpiresAt","2000-01-01T00:00:00.000Z"}};
  item.receipt.publicationId="pub-lock";item.receipt.concurrencyToken="tok-1";item.receipt.directUrl="https://example.invalid/old";
  op.items={item};
  QVERIFY(!store.saveOperation(op));
  QVERIFY(!store.saveError({{"id","err-lock"},{"time","2026-12-07T00:00:00.000Z"},{"kind","upload"},{"subject","sub-lock"},{"resolved",false}},100,{}));

  auto runUnderWriteLock=[&](auto&& action)->Error {
   std::promise<bool> locked;
   auto lockedFuture=locked.get_future();
   std::thread holder([&] {
    const auto conn=QUuid::createUuid().toString();
    {
     auto db=QSqlDatabase::addDatabase("QSQLITE",conn);
     db.setDatabaseName(path);
     const bool ok=db.open()&&QSqlQuery(db).exec("BEGIN IMMEDIATE");
     locked.set_value(ok);
     if(ok) {
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      QSqlQuery(db).exec("ROLLBACK");
     }
     db.close();
    }
    QSqlDatabase::removeDatabase(conn);
   });
   const bool held=lockedFuture.get();
   Error err;
   if(held) err=action();
   holder.join();
   if(!held) return Error{"test_setup","holder failed to acquire BEGIN IMMEDIATE",{}};
   return err;
  };

  QJsonObject shareDoc{{"id","share-lock-1"},{"historyId","item-lock"},{"action","create"},{"state","completed"},{"status","shared"},{"receipt",item.receipt.toJson()},{"progress",QJsonObject{}}};
  const Error shareErr=runUnderWriteLock([&]{return store.saveSharing(shareDoc,true);});
  QVERIFY2(!shareErr,qPrintable(shareErr.code+": "+shareErr.message));
  QCOMPARE(store.detail("item-lock")["shareOperationId"].toString(),QString("share-lock-1"));

  StorageReceipt refreshed=item.receipt;
  refreshed.directUrl="https://example.invalid/new";
  refreshed.objectReference["linkExpiresAt"]="2099-01-01T00:00:00.000Z";
  const Error refreshErr=runUnderWriteLock([&]{return store.refreshLink("item-lock",item.receipt,refreshed);});
  QVERIFY2(!refreshErr,qPrintable(refreshErr.code+": "+refreshErr.message));
  QCOMPARE(store.detail("item-lock")["link"].toString(),refreshed.directUrl);

  QStringList resolvedIds;
  const Error resolveErr=runUnderWriteLock([&]{return store.resolveErrors("sub-lock","2026-12-07T01:00:00.000Z","fixed",&resolvedIds);});
  QVERIFY2(!resolveErr,qPrintable(resolveErr.code+": "+resolveErr.message));
  QCOMPARE(resolvedIds,QStringList{"err-lock"});

  // Clear can overlap the final deletion journal write after the item outcome is visible (#839).
  const Error clearErr=runUnderWriteLock([&]{return store.clear();});
  QVERIFY2(!clearErr,qPrintable(clearErr.code+": "+clearErr.message));
  QVERIFY(store.detail("item-lock").isEmpty());
 }

 // #3259: concurrent in-process writers serialize per DB path without SQLITE_BUSY races,
 // transient external locks within the write retry window recover cleanly, and non-busy errors fail immediately.
 void serializedWritesAndBusyRetrySucceedUnderContention() {
  QTemporaryDir d;const auto path=d.filePath("history.sqlite");
  {HistoryStore init(path);QVERIFY(!init.error());}
  auto restore=qScopeGuard([]{HistoryStore::setBusyHandlingForTesting(-1,-1);});

  // 1) 6 concurrent writer threads saving distinct operations serialize cleanly under the
  // app's real busy/retry waits (15 s / 25 s) with zero history_io errors (#3800).
  constexpr int threads=6,perThread=8;
  std::atomic<int> failures{0};
  std::vector<std::thread> workers;
  for(int t=0;t<threads;++t) {
   workers.emplace_back([&,t]{
    HistoryStore store(path);
    if(store.error()){++failures;return;}
    for(int i=0;i<perThread;++i){
     Operation op;op.id=QStringLiteral("op-%1-%2").arg(t).arg(i);op.action="clipboard";op.created=QStringLiteral("2026-12-23T00:00:%1.%2Z").arg(t,2,10,QChar('0')).arg(i,3,10,QChar('0'));
     op.restore(OperationState::Completed);op.settings=Settings::fromValidated(Settings::defaults());
     OperationItem item;item.artifact.id=QStringLiteral("item-%1-%2").arg(t).arg(i);item.artifact.name=item.artifact.id+".txt";item.artifact.mime="text/plain";item.artifact.category="text";item.uploadStatus="local_only";
     op.items={item};
     if(store.saveOperation(op))++failures;
    }
   });
  }
  for(auto& w:workers)w.join();
  QCOMPARE(failures.load(),0);
  {HistoryStore check(path);QCOMPARE(check.list(HistoryQuery{}).total,qint64(threads*perThread));}

  // 2) An external SQLite lock held longer than one busy_timeout (120 ms) but within the write retry window (900 ms)
  // succeeds on retry instead of failing the upload save with history_io.
  HistoryStore::setBusyHandlingForTesting(120,900);
  std::promise<bool> locked;
  auto lockedFuture=locked.get_future();
  std::thread holder([&]{
   const auto conn=QUuid::createUuid().toString();
   {
    auto db=QSqlDatabase::addDatabase("QSQLITE",conn);
    db.setDatabaseName(path);
    const bool ok=db.open()&&QSqlQuery(db).exec("BEGIN IMMEDIATE");
    locked.set_value(ok);
    if(ok){std::this_thread::sleep_for(std::chrono::milliseconds(320));QSqlQuery(db).exec("ROLLBACK");}
    db.close();
   }
   QSqlDatabase::removeDatabase(conn);
  });
  QVERIFY(lockedFuture.get());
  Operation retriedOp;retriedOp.id="op-retried";retriedOp.action="clipboard";retriedOp.created="2026-12-23T01:00:00.000Z";
  retriedOp.restore(OperationState::Completed);retriedOp.settings=Settings::fromValidated(Settings::defaults());
  {HistoryStore writer(path);const auto err=writer.saveOperation(retriedOp);QVERIFY2(!err,qPrintable(err.code+": "+err.message));}
  holder.join();
  {HistoryStore check(path);QCOMPARE(check.operation("op-retried").stateName(),QString("completed"));}

  // 3) Opening an already-initialized schema-7 DB while an external connection holds BEGIN IMMEDIATE performs no DDL
  // and reads finish promptly without blocking on the writer's RESERVED lock (#3259).
  std::promise<bool> immLocked;
  auto immFuture=immLocked.get_future();
  std::promise<void> releaseImm;
  std::thread immHolder([&]{
   const auto conn=QUuid::createUuid().toString();
   {
    auto db=QSqlDatabase::addDatabase("QSQLITE",conn);
    db.setDatabaseName(path);
    const bool ok=db.open()&&QSqlQuery(db).exec("BEGIN IMMEDIATE");
    immLocked.set_value(ok);
    if(ok)releaseImm.get_future().wait();
    QSqlQuery(db).exec("ROLLBACK");
    db.close();
   }
   QSqlDatabase::removeDatabase(conn);
  });
  QVERIFY(immFuture.get());
  QElapsedTimer readClock;readClock.start();
  {HistoryStore ro(path);QVERIFY2(!ro.error(),qPrintable(ro.error().message));QCOMPARE(ro.list(HistoryQuery{}).total,qint64(threads*perThread));}
  QVERIFY2(readClock.elapsed()<200,qPrintable(QStringLiteral("Read open under BEGIN IMMEDIATE took %1 ms").arg(readClock.elapsed())));
  releaseImm.set_value();
  immHolder.join();

  // 4) Non-busy errors (e.g. SQLITE_READONLY) fail immediately without burning the write retry window.
  HistoryStore::setBusyHandlingForTesting(500,5000);
  QTemporaryDir roDir;const auto roPath=roDir.filePath("readonly.sqlite");
  {HistoryStore initRo(roPath);QVERIFY(!initRo.error());}
  QVERIFY(QFile::setPermissions(roPath,QFile::ReadOwner));
  auto restorePerm=qScopeGuard([&]{QFile::setPermissions(roPath,QFile::ReadOwner|QFile::WriteOwner);});
  QElapsedTimer roClock;roClock.start();
  {HistoryStore roWriter(roPath);
   Operation failOp;failOp.id="op-ro";failOp.action="clipboard";failOp.created="2026-12-23T02:00:00.000Z";
   failOp.restore(OperationState::Completed);failOp.settings=Settings::fromValidated(Settings::defaults());
   const auto err=roWriter.saveOperation(failOp);
   QCOMPARE(err.code,QString("history_io"));
  }
  QVERIFY2(roClock.elapsed()<1000,qPrintable(QStringLiteral("Read-only write took %1 ms instead of failing immediately").arg(roClock.elapsed())));
 }
 // #3749: Clear history removes finished itemless operations (such as failed
 // captures or edits) along with finished history rows, while preserving
 // running captures/uploads and operations with stored items' remote state.
 void clearRemovesFinishedItemlessOperationsAndKeepsActiveWork() {
  QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));
  const auto baseSettings=Settings::fromValidated(Settings::defaults());
  auto makeOp=[&](const QString& id,const QString& action,OperationState state,const QString& created){
   Operation op;op.id=id;op.action=action;op.created=created;op.restore(state);op.settings=baseSettings;return op;
  };
  // Finished itemless rows that HistoryModel shows as activity-only rows.
  auto failedEdit=makeOp("failed-edit","edit",OperationState::Failed,"2026-12-24T01:00:00.000Z");
  failedEdit.error={"image_too_large","Too large",{}};
  auto cancelledCapture=makeOp("cancelled-capture","region",OperationState::Cancelled,"2026-12-24T01:01:00.000Z");
  auto interruptedCapture=makeOp("interrupted-capture","region",OperationState::Interrupted,"2026-12-24T01:01:30.000Z");
  // Interrupted itemless op that STILL has a spool file on disk under artifacts/<id>/
  // (e.g. artifact_recovery_failed): Clear history deletes records only, never spool files,
  // so both the file and the row survive until Clear temporary files / expiry.
  const auto interruptedWithSpoolId=QUuid::createUuid().toString(QUuid::WithoutBraces);
  auto interruptedWithSpool=makeOp(interruptedWithSpoolId,"region",OperationState::Interrupted,"2026-12-24T01:02:00.000Z");
  interruptedWithSpool.error={"artifact_recovery_failed","Manifest unreadable",{}};
  const auto spoolDir=d.filePath("artifacts/"+interruptedWithSpoolId);
  QVERIFY(QDir().mkpath(spoolDir));
  const auto spoolFile=spoolDir+"/"+QUuid::createUuid().toString(QUuid::WithoutBraces);
  {QFile f(spoolFile);QVERIFY(f.open(QIODevice::WriteOnly));f.write("synthetic-capture");}
  {QFile f(spoolDir+"/_manifest.json");QVERIFY(f.open(QIODevice::WriteOnly));f.write("{broken");}
  // Itemless operation in a finished state that is still listed in activeOperations (N1).
  auto activeItemlessFinish=makeOp("active-itemless-finish","edit",OperationState::Failed,"2026-12-24T01:02:30.000Z");
  // Finished row with a stored item (must leave history, keep operations row for remote state).
  auto doneUpload=makeOp("done-upload","region",OperationState::Completed,"2026-12-24T01:03:00.000Z");
  OperationItem doneItem;doneItem.artifact.id="done-item";doneItem.artifact.name="done.png";doneItem.uploadStatus="uploaded";doneUpload.items={doneItem};
  // Active capture (itemless) and active edit (itemless): must stay in operations.
  auto activeCapture=makeOp("active-capture","region",OperationState::Acquiring,"2026-12-24T01:04:00.000Z");
  auto activeEdit=makeOp("active-edit","edit",OperationState::Editing,"2026-12-24T01:05:00.000Z");
  // Active upload (has stored item, state=Running): must stay in both history and operations.
  auto activeUpload=makeOp("active-upload","region",OperationState::Running,"2026-12-24T01:06:00.000Z");
  OperationItem liveItem;liveItem.artifact.id="live-item";liveItem.artifact.name="live.png";liveItem.uploadStatus="pending";activeUpload.items={liveItem};
  // Active retry (item failed in DB, but caller marks operation ID active): must stay in history.
  auto retryingUpload=makeOp("retrying-upload","region",OperationState::Failed,"2026-12-24T01:07:00.000Z");
  OperationItem retryItem;retryItem.artifact.id="retry-item";retryItem.artifact.name="retry.png";retryItem.uploadStatus="failed";retryingUpload.items={retryItem};
  for(const auto& op:{failedEdit,cancelledCapture,interruptedCapture,interruptedWithSpool,activeItemlessFinish,doneUpload,activeCapture,activeEdit,activeUpload,retryingUpload})
   QVERIFY(!store.saveOperation(op));
  // Error-log entries pointing to (a) a cleared itemless edit and (b) a surviving item-bearing operation (S1).
  QVERIFY(!store.saveError({
   {"id","err-failed-edit"},{"time","2026-12-24T01:00:01.000Z"},{"kind","upload"},{"code","image_too_large"},
   {"subject","edit:failed-edit"},{"resolved",false},{"operationId","failed-edit"},
   {"nextSteps",QJsonArray{"open_destination","retry","save_diagnostics"}}
  },100,{}));
  QVERIFY(!store.saveError({
   {"id","err-done-upload"},{"time","2026-12-24T01:03:01.000Z"},{"kind","upload"},{"code","network_error"},
   {"subject","upload:done-upload"},{"resolved",false},{"operationId","done-upload"},
   {"nextSteps",QJsonArray{"retry","save_diagnostics"}}
  },100,{}));
  QCOMPARE(store.errorEntry("err-failed-edit")["nextSteps"].toArray(),QJsonArray({"open_destination","retry","save_diagnostics"}));
  QCOMPARE(store.list({}).total,3);
  QCOMPARE(store.recent(20).size(),10);

  QVERIFY(!store.clear({QStringLiteral("retrying-upload"),QStringLiteral("active-itemless-finish")}));
  // Finished itemless rows without spool files must be gone from recent(); active rows,
  // item-bearing operations, and any operation with files still on disk stay.
  QSet<QString> recentIds;
  for(const auto& v:store.recent(20))recentIds.insert(v.toObject()["id"].toString());
  QVERIFY2(!recentIds.contains("failed-edit"),"failed itemless edit survived clear()");
  QVERIFY2(!recentIds.contains("cancelled-capture"),"cancelled itemless capture survived clear()");
  QVERIFY2(!recentIds.contains("interrupted-capture"),"interrupted itemless capture survived clear()");
  QVERIFY2(recentIds.contains(interruptedWithSpoolId),"interrupted operation with spool file on disk was deleted by clear()");
  QVERIFY2(recentIds.contains("active-itemless-finish"),"active itemless operation was deleted by clear()");
  QVERIFY(recentIds.contains("active-capture"));
  QVERIFY(recentIds.contains("active-edit"));
  QVERIFY(recentIds.contains("active-upload"));
  QVERIFY(recentIds.contains("retrying-upload"));
  QVERIFY(recentIds.contains("done-upload"));
  // Spool file and folder on disk must never be deleted by Clear history.
  QVERIFY2(QFile::exists(spoolFile),"spool file was deleted by clear()");
  QVERIFY2(QDir(spoolDir).exists(),"artifact folder was deleted by clear()");
  // Error-log entry for the cleared itemless operation stays, but drops operation-dependent steps (S1).
  const auto clearedEntry=store.errorEntry("err-failed-edit");
  QCOMPARE(clearedEntry["nextSteps"].toArray(),QJsonArray({"open_destination"}));
  const auto listedErrors=store.listErrors({}).value("entries").toArray();
  QCOMPARE(listedErrors.size(),2);
  for(const auto& value:listedErrors){
   const auto entry=value.toObject();
   if(entry["id"]=="err-failed-edit")QCOMPARE(entry["nextSteps"].toArray(),QJsonArray({"open_destination"}));
   else if(entry["id"]=="err-done-upload")QCOMPARE(entry["nextSteps"].toArray(),QJsonArray({"retry","save_diagnostics"}));
  }
  // Finished item left history, while the running upload and active retry stayed in history.
  QVERIFY(store.detail("done-item").isEmpty());
  QVERIFY2(!store.detail("live-item").isEmpty(),"running upload was removed from history by clear()");
  QVERIFY2(!store.detail("retry-item").isEmpty(),"active retry was removed from history by clear()");
  activeUpload.restore(OperationState::Completed);activeUpload.items[0].uploadStatus="uploaded";
  QVERIFY(!store.saveOperation(activeUpload));
  QVERIFY(!store.detail("live-item").isEmpty());
 }
 // #3845: Error log entries for a removed destination only offer remove_from_history
 // while the History record can actually be forgotten; unsettled deletions and share-link
 // changes hide the step until the blocker clears.
 void errorLogHidesRemoveFromHistoryWhileRecordIsRetained() {
  QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));
  Operation op;op.id="op";op.restore(OperationState::Completed);op.settings=Settings::fromValidated(Settings::defaults());
  for(const auto* id:{"forgettable","retained-deletion","retained-sharing"}){
   OperationItem item;item.artifact.id=id;item.artifact.name=QString(id)+".png";item.uploadStatus="uploaded";
   item.receipt.destination={"opaque","p1","r1",{{"workspace","w"}},{{"mode","session"},{"reference",QJsonValue::Null}}};
   item.receipt.objectReference={{"schemaVersion",1},{"key",QString(id)+".png"}};
   item.receipt.publicationId=QString("pub-")+id;item.receipt.directUrl="https://example.invalid/"+QString(id)+".png";
   op.items.append(item);
  }
  QVERIFY(!store.saveOperation(op));
  QJsonObject shareDoc{{"id","share-1"},{"historyId","retained-sharing"},{"action","create"},{"state","completed"},{"status","unknown"},{"receipt",op.items[2].receipt.toJson()},{"progress",QJsonObject{}}};
  QVERIFY(!store.saveSharing(shareDoc));
  const auto target=[](const QString& id,const QString& status,const QJsonObject& progress){
   return QJsonObject{{"historyId",id},{"status",status},{"progress",progress}};
  };
  QVERIFY(!store.saveDeletion({{"id","del"},{"state","completed"},{"items",QJsonArray{
   target("forgettable","failed",{{"schemaVersion",1},{"target",QJsonObject{}}}),
   target("retained-deletion","failed",{{"schemaVersion",1},{"phase","delete_intent"}})
  }}}));
  for(const auto* id:{"forgettable","retained-deletion","retained-sharing"}){
   QVERIFY(!store.saveError({
    {"id",QString("err-")+id},{"time","2026-12-24T08:00:00.000Z"},{"kind","deletion"},
    {"code","destination_removed"},{"subject",QString("deletion:")+id},{"resolved",false},
    {"historyId",id},{"nextSteps",QJsonArray{"remove_from_history","show_in_history"}}
   },100,{}));
  }
  QCOMPARE(store.errorEntry("err-forgettable")["nextSteps"].toArray(),QJsonArray({"remove_from_history","show_in_history"}));
  QCOMPARE(store.errorEntry("err-retained-deletion")["nextSteps"].toArray(),QJsonArray({"show_in_history"}));
  QCOMPARE(store.errorEntry("err-retained-sharing")["nextSteps"].toArray(),QJsonArray({"show_in_history"}));
  const auto listed=store.listErrors({}).value("entries").toArray();
  QCOMPARE(listed.size(),3);
  for(const auto& value:listed){
   const auto entry=value.toObject();
   const auto id=entry["id"].toString();
   if(id=="err-forgettable")QCOMPARE(entry["nextSteps"].toArray(),QJsonArray({"remove_from_history","show_in_history"}));
   else QCOMPARE(entry["nextSteps"].toArray(),QJsonArray({"show_in_history"}));
  }
  // Once the share-link change settles, remove_from_history becomes offered again.
  shareDoc["status"]="shared";
  QVERIFY(!store.saveSharing(shareDoc));
  QCOMPARE(store.errorEntry("err-retained-sharing")["nextSteps"].toArray(),QJsonArray({"remove_from_history","show_in_history"}));
 }
};
QTEST_GUILESS_MAIN(HistoryTest)
#include "test_history.moc"
