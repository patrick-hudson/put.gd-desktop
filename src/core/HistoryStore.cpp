#include "HistoryStore.h"
#include "PreviewSize.h"
#include "Log.h"
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMap>
#include <QSqlQuery>
#include <QSqlError>
#include <QThread>
#include <QUuid>
#include <QCryptographicHash>
#include <atomic>
#include <chrono>
#include "putgd/strings/core.h"
namespace putgd {
namespace {
constexpr int defaultBusyTimeoutMs=15000;
constexpr int defaultWriteRetryWindowMs=25000;
constexpr int maxWriteAttemptTimeoutMs=5000;
std::atomic<int> configuredBusyTimeoutMs{defaultBusyTimeoutMs};
std::atomic<int> configuredWriteRetryWindowMs{defaultWriteRetryWindowMs};
// Serializes in-process writes per canonical database path so concurrent uploads
// queue cleanly instead of racing SQLite's busy_timeout against one another (#3259).
std::shared_ptr<std::timed_mutex> writeMutexFor(const QString& path) {
 static std::mutex registryMutex;
 static QHash<QString,std::weak_ptr<std::timed_mutex>> registry;
 const auto key=QDir::cleanPath(QFileInfo(path).absoluteFilePath());
 std::lock_guard guard(registryMutex);
 for(auto it=registry.begin();it!=registry.end();)if(it.value().expired())it=registry.erase(it);else ++it;
 if(auto existing=registry.value(key).lock())return existing;
 auto created=std::make_shared<std::timed_mutex>();
 registry.insert(key,created);
 return created;
}
// Why the latest database call on this thread failed; one that worked clears it. A rollback is left out:
// when a failed commit already ended the transaction, it fails too and would replace the reason.
thread_local QSqlError reason;
template<class Source> bool noted(bool ok,const Source& source) {reason=ok?QSqlError{}:source.lastError();return ok;}
bool isBusyReason() {
 const int code=reason.nativeErrorCode().toInt()&0xff;
 return code==5||code==6; // SQLITE_BUSY / SQLITE_LOCKED
}
class Query final:public QSqlQuery {
public:
 explicit Query(const QSqlDatabase& db):QSqlQuery(db) {}
 bool prepare(const QString& sql) {return prepared_=noted(QSqlQuery::prepare(sql),*this);}
 // Running a statement SQLite refused to prepare would replace its reason.
 bool exec() {return prepared_&&noted(QSqlQuery::exec(),*this);}
 bool exec(const QString& sql) {return prepared_=noted(QSqlQuery::exec(sql),*this);}
 bool next() {return noted(QSqlQuery::next(),*this);}
private:
 bool prepared_=true;
};
Error sqlError() {
 logging::warning(logHistory(),"The History database reported an error",{{"sqliteCode",reason.nativeErrorCode()},{"sqliteError",reason.databaseText()}});
 constexpr int sqliteFull=13; // SQLITE_FULL
 return {"history_io",(reason.nativeErrorCode().toInt()&0xff)==sqliteFull?putgd::strings::core::history_store::couldnt_read_save_history_free():putgd::strings::core::history_store::couldnt_read_save_history(),{}};
}
QByteArray encode(const QJsonObject& o) {return QJsonDocument(o).toJson(QJsonDocument::Compact);}
QJsonObject decode(const QVariant& v) {return QJsonDocument::fromJson(v.toByteArray()).object();}
QString publicationIdentity(const StorageReceipt& receipt,const ProviderRegistry& providers) {
 if(receipt.validate())return {};
 const auto provider=providers.find(receipt.destination.providerId);if(!provider)return {};
 const auto key=provider->serializationKey(receipt.destination,receipt.objectReference,{});if(key.isEmpty())return {};
 // A Cloudflare R2 destination reaches the same objects as an S3 destination on its endpoint (#1699):
 // they share one identity, so an upload after Move to Cloudflare R2 replaces the older S3 row.
 const auto provider_id=receipt.destination.providerId==QLatin1String("cloudflare-r2")?QStringLiteral("s3"):receipt.destination.providerId;
 return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(QJsonArray{provider_id,key}).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());
}
QJsonObject publicRecord(QJsonObject data) {
 if(data.value("kind")=="shortenedLink"){
  const bool available=data.value("remoteStatus")=="present";
  data["linkAvailable"]=available;
  data["link"]=available?data.value("shortening").toObject().value("url").toString():QString{};
  return data;
 }
 if(data.contains("shareReceipt"))data["receipt"]=data.take("shareReceipt");
 // A link past its confirmed expiry no longer opens, so it is not offered for copying (#253).
 auto expiry=data.value("shareExpiresAt").toString();
 if(expiry.isEmpty())expiry=data["receipt"].toObject()["objectReference"].toObject()["linkExpiresAt"].toString();
 if(!expiry.isEmpty())data["linkExpiresAt"]=expiry;
 const auto expires=QDateTime::fromString(expiry,Qt::ISODateWithMs);
 const auto file=OperationItem::fromJson(data);const bool available=file.linkAvailable();
 data["linkFinishable"]=file.linkFinishable();
 data["linkRefreshable"]=!expiry.isEmpty()&&available&&!QStringList{"pending","deleting","unknown","superseded"}.contains(data["remoteStatus"].toString())&&expires.isValid()&&expires<=QDateTime::currentDateTimeUtc()&&
   !data["receipt"].toObject()["objectReference"].toObject()["linkExpiresAt"].toString().isEmpty()&&
   // A host's own expiry (Litterbox deletes the file) has no new link to fetch.
   data["receipt"].toObject()["objectReference"].toObject()["linkRenewable"].toBool(true);
 data["linkAvailable"]=available&&!(expires.isValid()&&expires<=QDateTime::currentDateTimeUtc());
 // #2079: the link to copy, open and show as a QR code: with an encrypted link's key after #.
 data["link"]=data["linkAvailable"].toBool()?OperationItem::recordLink(data):QString();
 // Keep provider upload journals (such as GCS resumable session URIs) private to internal recovery.
 data.remove("uploadJournal");
 if(data.contains("encrypt")) {
  auto encrypt=data["encrypt"].toObject();auto page=encrypt["page"].toObject();page.remove("path");encrypt["page"]=page;
  if(encrypt.contains("data")){auto part=encrypt["data"].toObject();auto file=part["artifact"].toObject();file.remove("path");part["artifact"]=file;part.remove("uploadJournal");encrypt["data"]=part;}
  data["encrypt"]=encrypt;data["encrypted"]=encrypt["status"]=="encrypted";
 }
 return data;
}
// The journal's own layout: <root>/artifacts/<operation>/<item> and
// <root>/artifacts/../previews/<item>.png. Any other path is left as stored.
QString relocated(const QString& path,const QString& expected,const QString& tail) {
 return !path.endsWith(tail)||QDir::cleanPath(path)==QDir::cleanPath(expected)?path:expected;
}
QString artifactPath(const QString& root,const QString& operation,const QString& item) {return root+"/artifacts/"+operation+"/"+item;}
QString previewPath(const QString& root,const QString& item) {return root+"/artifacts/../previews/"+item+".png";}
QJsonObject remoteFields(const QJsonObject& data) {
 QJsonObject remote;
 for(const auto& key:QStringList{"remoteStatus","remoteError","deleteOperationId","deleteProgress","supersededBy","shareStatus","shareIntent","shareIntentOptions","shareReceipt","shareOperationId","shareProgress","shareExpiresAt"})
  if(data.contains(key))remote[key]=data[key];
 return remote;
}
void hydrateRemote(Operation& op,const QHash<QString,QJsonObject>& statuses) {
 for(auto& item:op.items)if(statuses.contains(item.artifact.id)){
  const auto state=statuses.value(item.artifact.id);item.remoteStatus=state["remoteStatus"].toString();
  if(state.contains("shareReceipt"))item.receipt=StorageReceipt::fromJson(state["shareReceipt"].toObject());
  if(state.contains("shareStatus"))item.shareStatus=state["shareStatus"].toString();
  if(state.contains("shareIntent"))item.shareIntent=state["shareIntent"].toString();
  if(state.contains("shareIntentOptions"))item.shareIntentOptions=state["shareIntentOptions"].toObject();
 }
}
// A query only ever stepped forward. QSqlCachedResult otherwise keeps every
// fetched row until the query finishes: recovery over a 10,000-operation
// journal held 34 MiB of row blobs at once (#1161). Forward-only keeps one.
Query forwardQuery(const QSqlDatabase& db) {Query q(db);q.setForwardOnly(true);return q;}
Error readRemoteStates(QSqlDatabase db,const QStringList& ids,QHash<QString,QJsonObject>& statuses) {
 // Bound SQL parameters to the exact selected operations; concurrent new
 // operations cannot shift the hydration set between the two reads.
 for(qsizetype offset=0;offset<ids.size();offset+=200) {
  const auto batch=ids.mid(offset,200);QStringList marks;for(qsizetype i=0;i<batch.size();++i)marks.append("?");
  auto q=forwardQuery(db);q.prepare("SELECT id,remote_status,json_extract(data,'$.shareStatus'),json_extract(data,'$.shareReceipt'),json_extract(data,'$.shareIntent'),json_extract(data,'$.shareIntentOptions') FROM item_state WHERE operation_id IN ("+marks.join(',')+")");for(const auto& id:batch)q.addBindValue(id);
  if(!q.exec())return sqlError();
  while(q.next()){QJsonObject state{{"remoteStatus",q.value(1).toString()}};if(!q.value(2).isNull())state["shareStatus"]=q.value(2).toString();if(!q.value(3).isNull())state["shareReceipt"]=decode(q.value(3));if(!q.value(4).isNull())state["shareIntent"]=q.value(4).toString();if(!q.value(5).isNull())state["shareIntentOptions"]=decode(q.value(5));statuses.insert(q.value(0).toString(),state);}
 }
 return {};
}
// Called inside the caller's transaction. The durable item state outlives the
// clearable history projection, including deletion and replacement outcomes.
bool persistRemote(QSqlDatabase db,const QString& id,const QJsonObject& remote) {
 Query q(db);q.prepare("UPDATE item_state SET remote_status=?,data=? WHERE id=?");q.addBindValue(remote["remoteStatus"].toString());q.addBindValue(encode(remote));q.addBindValue(id);if(!q.exec())return false;
 // Merge only top-level ledger fields. JSON merge-patch would remove nested
 // null settings, changing an immutable destination or credential reference.
 q.prepare("SELECT data FROM history WHERE id=?");q.addBindValue(id);if(!q.exec())return false;if(!q.next())return true;
 auto data=decode(q.value(0));for(const auto& key:QStringList{"remoteStatus","remoteError","deleteOperationId","deleteProgress","supersededBy","shareStatus","shareIntent","shareIntentOptions","shareReceipt","shareOperationId","shareProgress","shareExpiresAt"})data.remove(key);
 for(auto it=remote.begin();it!=remote.end();++it)data[it.key()]=it.value();
 q.prepare("UPDATE history SET remote_status=?,data=? WHERE id=?");q.addBindValue(remote["remoteStatus"].toString());q.addBindValue(encode(data));q.addBindValue(id);return q.exec();
}
QString createHistory(const QString& table) {return "CREATE TABLE "+table+"(id TEXT PRIMARY KEY, operation_id TEXT NOT NULL,item_id TEXT NOT NULL,created TEXT NOT NULL,name TEXT NOT NULL,mime TEXT NOT NULL,category TEXT NOT NULL,profile_id TEXT NOT NULL,upload_status TEXT NOT NULL,local_status TEXT NOT NULL,remote_status TEXT NOT NULL,data BLOB NOT NULL,UNIQUE(operation_id,item_id))";}
}
QJsonObject HistoryPage::toJson() const {return {{"records",records},{"total",double(total)}};}
bool HistoryStore::Database::open() {return noted(QSqlDatabase::open(),*this);}
// As queries: QSqlDatabase's own calls run the same statements but leave out SQLite's error code.
bool HistoryStore::Database::transaction() {return Query(*this).exec("BEGIN");}
bool HistoryStore::Database::commit() {return Query(*this).exec("COMMIT");}
void HistoryStore::setBusyHandlingForTesting(int busyTimeoutMs,int writeRetryWindowMs) {
 configuredBusyTimeoutMs.store(busyTimeoutMs<0?defaultBusyTimeoutMs:busyTimeoutMs);
 configuredWriteRetryWindowMs.store(writeRetryWindowMs<0?defaultWriteRetryWindowMs:writeRetryWindowMs);
}
template<class Fn> Error HistoryStore::runWrite(Fn&& fn) {
 if(error_)return error_;
 const int readTimeoutMs=configuredBusyTimeoutMs.load();
 const int windowMs=configuredWriteRetryWindowMs.load();
 QElapsedTimer elapsed;elapsed.start();
 // Bound time waiting on the per-path write lock by the same write window so queued writers
 // never pile up into N*windowMs waits during an external lock or shutdown (#3259).
 std::unique_lock<std::timed_mutex> lock(*writeMutex_,std::defer_lock);
 const int lockWaitMs=windowMs>0?windowMs:readTimeoutMs;
 if(!lock.try_lock_for(std::chrono::milliseconds(std::max(1,lockWaitMs)))) {
  logging::warning(logHistory(),"The History database write lock timed out",{{"waitMs",int(elapsed.elapsed())}});
  return {"history_io",putgd::strings::core::history_store::couldnt_read_save_history(),{}};
 }
 const int sliceMs=std::max(1,std::min(readTimeoutMs,std::min(maxWriteAttemptTimeoutMs,std::max(1,windowMs))));
 auto setTimeout=[this](int ms){QSqlQuery q(db_);q.exec(QStringLiteral("PRAGMA busy_timeout=%1").arg(ms));};
 int backoffMs=25;
 Error error;
 for(;;) {
  const qint64 remainingBefore=windowMs-elapsed.elapsed();
  const int attemptTimeout=windowMs<=0?readTimeoutMs:static_cast<int>(std::max<qint64>(1,std::min<qint64>(sliceMs,remainingBefore)));
  setTimeout(attemptTimeout);
  reason={};
  error=fn();
  if(!error||error.code!=QLatin1String("history_io")||!isBusyReason())break;
  const qint64 remaining=windowMs-elapsed.elapsed();
  if(remaining<=0)break;
  QThread::msleep(static_cast<unsigned long>(std::min<qint64>(backoffMs,remaining)));
  backoffMs=std::min(backoffMs*2,250);
 }
 setTimeout(readTimeoutMs);
 return error;
}
HistoryStore::HistoryStore(QString path):root_(QFileInfo(path).absolutePath()),writeMutex_(writeMutexFor(path)) {
 QDir().mkpath(QFileInfo(path).absolutePath()); QFile::setPermissions(QFileInfo(path).absolutePath(),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
 connection_=QUuid::createUuid().toString();db_=QSqlDatabase::addDatabase("QSQLITE",connection_);db_.setDatabaseName(path);
 db_.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=%1").arg(configuredBusyTimeoutMs.load()));
 if(!db_.open()) {error_=sqlError();return;} QFile::setPermissions(path,QFile::ReadOwner|QFile::WriteOwner);error_=initialize();
}
Error HistoryStore::forgetUnsafeKeys() {
 if(error_)return error_;
 // Every keyed encrypted item's addresses (its page's, its data file's and a renewed one), checked with the same rule
 // as every write; only operations that hold such a key are loaded and saved again.
 Query q(db_);q.setForwardOnly(true);
 if(!q.exec("SELECT operations.id,json_extract(item.value,'$.artifact.id'),json_extract(item.value,'$.receipt.directUrl'),json_extract(item.value,'$.encrypt.data.receipt.directUrl'),json_extract(item_state.data,'$.shareReceipt.directUrl') "
            "FROM operations,json_each(operations.data,'$.items') AS item LEFT JOIN item_state ON item_state.id=json_extract(item.value,'$.artifact.id') "
            "WHERE json_extract(item.value,'$.encrypt.status')='encrypted' AND coalesce(json_extract(item.value,'$.encrypt.key'),'')<>''"))return sqlError();
 const auto unsafe=[](const QVariant& url){return !url.toString().isEmpty()&&!OperationItem::safePageLink(url.toString());};
 // Items, not just operations: operation() reads a renewed link over the original, so a safe renewal would hide an
 // unsafe original from the write's own check.
 QMap<QString,QSet<QString>> unsafeItems;
 while(q.next())if(unsafe(q.value(2))||unsafe(q.value(3))||unsafe(q.value(4)))unsafeItems[q.value(0).toString()].insert(q.value(1).toString());
 if(q.lastError().isValid())return sqlError();
 q.finish();
 for(auto it=unsafeItems.cbegin();it!=unsafeItems.cend();++it){
  Error e;auto op=operation(it.key(),&e);if(e)return e;
  for(auto& item:op.items)if(it.value().contains(item.artifact.id)){
   item.forgetKey();
   // History says why the link is no longer given out.
   if(item.uploadStatus==QLatin1String("uploaded"))item.error={"page_link_insecure",putgd::strings::core::history_store::the_destinations_saved_link_uses(),{}};
  }
  if(auto saved=saveOperation(op);saved)return saved;
 }
 return {};
}
HistoryStore::~HistoryStore() {db_.close();db_=QSqlDatabase{};QSqlDatabase::removeDatabase(connection_);}
Error HistoryStore::initialize() {
 // #2436: a forgotten encrypted-link key (Forget key, or a link that wasn't safe to give out) leaves no copy in the
 // file's freed pages: SQLite zeroes deleted and overwritten content.
 Query q(db_);if(!q.exec("PRAGMA secure_delete=ON")||!q.exec("PRAGMA foreign_keys=ON")||!q.exec("PRAGMA user_version")||!q.next()) return sqlError();
 const int version=q.value(0).toInt();q.finish();
 if(version>7) return {"history_version",putgd::strings::core::history_store::history_database_was_created_by(),{}};
 // The error log table (#1753) is created beside schema 7 without raising the version, so an
 // older put.gd still opens this journal; it never reads the table.
 // Deletion targets are looked up by record (#1773); check sqlite_master before DDL so normal
 // opens (including reads) never take a write/schema lock (#3259).
 if(version==7) {
  if(!q.exec("SELECT 1 FROM sqlite_master WHERE type='index' AND name='deletion_targets_history'"))return sqlError();
  const bool hasIndex=q.next();q.finish();
  if(!hasIndex){
   if(auto e=runWrite([&]{Query w(db_);return w.exec("CREATE INDEX IF NOT EXISTS deletion_targets_history ON deletion_targets(history_id)")?Error{}:sqlError();}))return e;
  }
  return ensureErrorLog();
 }
 if(auto e=runWrite([&]() -> Error {
  Query w(db_);
  if(!w.exec("PRAGMA user_version")||!w.next())return sqlError();
  const int current=w.value(0).toInt();w.finish();
  if(current==7)return {};
  if(!beginWrite()) return sqlError();
  auto exec=[&](const QString& s) {return w.exec(s);}; bool ok=true;
  if(current<4) {
  if(current==0) ok=exec(createHistory("history"));
  else if(current==1) {
   ok=exec(createHistory("history_next"));
   // Version 1 is a populated id/data ledger. SQLite streams this migration;
   // any malformed row, duplicate or constraint error rolls back DDL and records.
   if(ok) ok=exec("INSERT INTO history_next SELECT id,json_extract(data,'$.operationId'),json_extract(data,'$.itemId'),json_extract(data,'$.created'),json_extract(data,'$.name'),json_extract(data,'$.mime'),json_extract(data,'$.category'),json_extract(data,'$.profileId'),json_extract(data,'$.uploadStatus'),json_extract(data,'$.local.status'),json_extract(data,'$.remoteStatus'),data FROM history");
   if(ok) ok=exec("DROP TABLE history")&&exec("ALTER TABLE history_next RENAME TO history");
  }
  if(ok) ok=exec("CREATE TABLE IF NOT EXISTS operations(id TEXT PRIMARY KEY,data BLOB NOT NULL)")&&exec("CREATE TABLE IF NOT EXISTS deletions(id TEXT PRIMARY KEY,data BLOB NOT NULL)")&&exec("CREATE TABLE IF NOT EXISTS deletion_targets(deletion_id TEXT NOT NULL,history_id TEXT NOT NULL,active INTEGER NOT NULL,PRIMARY KEY(deletion_id,history_id))")&&exec("CREATE INDEX IF NOT EXISTS operations_created ON operations(json_extract(data,'$.created') DESC)")&&exec("CREATE INDEX IF NOT EXISTS deletion_targets_history ON deletion_targets(history_id)")&&exec("CREATE INDEX IF NOT EXISTS history_category ON history(category,created DESC)")&&exec("CREATE INDEX IF NOT EXISTS history_upload ON history(upload_status,created DESC)")&&exec("CREATE INDEX IF NOT EXISTS history_local ON history(local_status,created DESC)")&&exec("CREATE INDEX IF NOT EXISTS history_created ON history(created DESC,id)")&&exec("CREATE INDEX IF NOT EXISTS history_filters ON history(profile_id,upload_status,category,created DESC)")&&exec("CREATE INDEX IF NOT EXISTS history_name ON history(name)")&&exec("CREATE INDEX IF NOT EXISTS history_mime ON history(mime,created)")&&exec("CREATE INDEX IF NOT EXISTS history_remote ON history(remote_status,local_status)")&&exec("CREATE TABLE IF NOT EXISTS cleared_history(id TEXT PRIMARY KEY)");
  if(ok)ok=exec("ALTER TABLE history ADD COLUMN publication_identity TEXT NOT NULL DEFAULT ''")&&exec("CREATE INDEX history_publication ON history(publication_identity,upload_status)")&&exec("PRAGMA user_version=4");
  }
  if(current<5 && ok)ok=exec("CREATE TABLE item_state(id TEXT PRIMARY KEY,operation_id TEXT NOT NULL,remote_status TEXT NOT NULL,data BLOB NOT NULL,publication_identity TEXT NOT NULL DEFAULT '',upload_status TEXT NOT NULL)")
   &&exec("CREATE INDEX item_state_operation ON item_state(operation_id)")
   &&exec("CREATE INDEX item_state_publication ON item_state(publication_identity,upload_status)")
   &&exec("INSERT INTO item_state SELECT id,operation_id,remote_status,json_object('remoteStatus',remote_status,'remoteError',json_extract(data,'$.remoteError'),'deleteOperationId',json_extract(data,'$.deleteOperationId'),'deleteProgress',json_extract(data,'$.deleteProgress'),'supersededBy',json_extract(data,'$.supersededBy')),publication_identity,upload_status FROM history")
   // Expand legacy deletion documents once, then use an indexed lookup for
   // each cleared item. Do not repeatedly parse every journal during startup.
   &&exec("CREATE TEMP TABLE legacy_remote_outcome AS SELECT json_extract(target.value,'$.historyId') AS id,json_extract(target.value,'$.status') AS status,deletions.rowid AS seq FROM deletions,json_each(deletions.data,'$.items') AS target WHERE json_extract(target.value,'$.status') IN ('removed','already_missing','changed','hidden_version_retained')")
   &&exec("CREATE INDEX legacy_remote_outcome_by_id ON legacy_remote_outcome(id,seq DESC)")
   // Older clear/expiry removed the projection but retained operation and
   // deletion journals. Recover known non-copyable outcomes without remote I/O.
   &&exec("INSERT INTO item_state SELECT id,operation_id,status,json_object('remoteStatus',status),'',upload_status FROM (SELECT json_extract(item.value,'$.artifact.id') AS id,operations.id AS operation_id,json_extract(item.value,'$.uploadStatus') AS upload_status,COALESCE((SELECT status FROM legacy_remote_outcome WHERE id=json_extract(item.value,'$.artifact.id') ORDER BY seq DESC LIMIT 1),json_extract(item.value,'$.remoteStatus'),'not_requested') AS status FROM operations,json_each(operations.data,'$.items') AS item JOIN cleared_history ON cleared_history.id=json_extract(item.value,'$.artifact.id') WHERE NOT EXISTS(SELECT 1 FROM item_state WHERE item_state.id=cleared_history.id))")
   &&exec("DROP TABLE legacy_remote_outcome")
   &&exec("PRAGMA user_version=5");
  if(ok)ok=exec("CREATE TABLE IF NOT EXISTS sharing_operations(id TEXT PRIMARY KEY,history_id TEXT NOT NULL,data BLOB NOT NULL)")
   &&exec("CREATE INDEX IF NOT EXISTS sharing_history ON sharing_operations(history_id)")&&exec("CREATE INDEX IF NOT EXISTS sharing_state ON sharing_operations(json_extract(data,'$.state'))")&&exec("PRAGMA user_version=7");
  if(!ok||!db_.commit()) {db_.rollback();return {"history_migration",putgd::strings::core::history_store::couldnt_update_the_history_database(),{}};}
  return {};
 }))return e;
 return ensureErrorLog();
}
void HistoryStore::relocate(Operation& op) const {
 for(auto& item:op.items) {
  auto& artifact=item.artifact;
  artifact.path=relocated(artifact.path,artifactPath(root_,op.id,artifact.id),"/artifacts/"+op.id+"/"+artifact.id);
  artifact.previewPath=relocated(artifact.previewPath,previewPath(root_,artifact.id),"/previews/"+artifact.id+".png");
  // #2079: an encrypted item's page and data file sit beside its artifact.
  if(!item.encrypt.isEmpty()) {
   const auto move=[&](QJsonObject file){const auto id=file.value("id").toString();if(!id.isEmpty())file["path"]=relocated(file.value("path").toString(),artifactPath(root_,op.id,id),"/artifacts/"+op.id+"/"+id);return file;};
   if(item.encrypt.contains("page"))item.encrypt["page"]=move(item.encrypt.value("page").toObject());
   if(item.encrypt.contains("data")){auto data=item.encrypt.value("data").toObject();data["artifact"]=move(data.value("artifact").toObject());item.encrypt["data"]=data;}
  }
  // #2179: a page's built file and its covered copies sit in its operation's folder too, and so does its bundle, the
  // item's artifact, under the page job's own file name rather than the History ID.
  if(item.isPage()){
   item.page=relocatePage(item.page,op.id);
   if(const auto file=QFileInfo(artifact.path).fileName();!file.isEmpty()&&file!=artifact.id)artifact.path=relocated(artifact.path,artifactPath(root_,op.id,file),"/artifacts/"+op.id+"/"+file);
  }
 }
}
QJsonObject HistoryStore::relocatePage(QJsonObject page,const QString& operationId) const {
 const auto move=[&](QJsonObject file,const QString& idKey){const auto path=file.value("path").toString();const auto id=idKey.isEmpty()?QFileInfo(path).fileName():file.value(idKey).toString();
  if(!path.isEmpty()&&!id.isEmpty())file["path"]=relocated(path,artifactPath(root_,operationId,id),"/artifacts/"+operationId+"/"+id);return file;};
 if(page.contains("file"))page["file"]=move(page.value("file").toObject(),QStringLiteral("id"));
 auto items=page.value("items").toArray();for(qsizetype i=0;i<items.size();++i)if(items[i].toObject().contains("path"))items[i]=move(items[i].toObject(),{});page["items"]=items;
 return page;
}
QJsonObject HistoryStore::relocate(QJsonObject record) const {
 // Read through value(): operator[] would add the key to records that lack it.
 const auto item=record.value("id").toString(),preview=record.value("previewPath").toString();
 if(!preview.isEmpty())record["previewPath"]=relocated(preview,previewPath(root_,item),"/previews/"+item+".png");
 // #2179: a page record's private files are read here, where the journal's folder is known, then left out.
 if(record.contains("page"))record["page"]=OperationItem::publicPage(relocatePage(record.value("page").toObject(),record.value("operationId").toString()));
 return record;
}
Error HistoryStore::saveOperation(const Operation& op,const ProviderRegistry* providers) {
 return persistOperation(op,providers,nullptr);
}
Error HistoryStore::checkpointOperation(const Operation& op,const QSet<QString>& changedItems,const ProviderRegistry* providers) {
 return persistOperation(op,providers,&changedItems);
}
Error HistoryStore::persistOperation(const Operation& incoming,const ProviderRegistry* providers,const QSet<QString>* changedItems) {
 if(error_) return error_;
 // #2436: no record pairs an encrypted link's key with an address that isn't safe to give out (its page's or its data
 // file's): such a key is forgotten before anything is written, whichever writer this is.
 // A checkpoint rewrites its changed items' History records only, so an item whose key is forgotten here joins them.
 Operation given=incoming;QSet<QString> changed=changedItems?*changedItems:QSet<QString>{};
 for(auto& item:given.items)if(item.encrypted()&&!item.encrypt.value("key").toString().isEmpty()&&item.unsafePageAddress()){item.forgetKey();changed.insert(item.artifact.id);}
 if(changedItems)changedItems=&changed;
 bool encryptedKeys=false;for(const auto& item:given.items)encryptedKeys|=item.encrypted()&&!item.encrypt.value("key").toString().isEmpty();
 bool addedMedia=false;
 const auto err=runWrite([&]() -> Error {
  addedMedia=false;
  if(!beginWrite()) return sqlError();
  Query q(db_);
  // #2079: a key Forget key removed stays removed, whatever copy of the operation a writer
  // started from (a Retry, a copy or a local-save retry that read it earlier). The mark is read
  // from the operation's own journal, which outlives its History record, in one query.
  Operation op=given;
  if(encryptedKeys) {
   q.prepare("SELECT json_extract(item.value,'$.artifact.id') FROM operations,json_each(operations.data,'$.items') AS item WHERE operations.id=? AND json_extract(item.value,'$.encrypt.keyForgotten')=1");
   q.addBindValue(op.id);
   if(!q.exec()){db_.rollback();return sqlError();}
   QSet<QString> forgotten;while(q.next())forgotten.insert(q.value(0).toString());q.finish();
   for(auto& item:op.items)if(forgotten.contains(item.artifact.id)){item.encrypt["key"]=QString();item.encrypt["keyForgotten"]=true;}
  }
  q.prepare("INSERT INTO operations VALUES(?,?) ON CONFLICT(id) DO UPDATE SET data=excluded.data");q.addBindValue(op.id);q.addBindValue(encode(op.toJson()));bool ok=q.exec();
  for(const auto& item:op.items) {
   if(!ok) break;
   if(changedItems&&!changedItems->contains(item.artifact.id))continue;
   QString identity;bool newlyUploaded=true;QJsonObject remote;
   q.prepare("SELECT data,publication_identity,upload_status FROM item_state WHERE id=?");q.addBindValue(item.artifact.id);if(!q.exec()){ok=false;break;}
   const bool newItem=!q.next();
   if(!newItem){identity=q.value(1).toString();newlyUploaded=q.value(2).toString()!="uploaded";remote=decode(q.value(0));}
   if(providers&&item.uploadStatus=="uploaded")identity=publicationIdentity(item.receipt,*providers);
   if(!remote.contains("remoteStatus"))remote["remoteStatus"]=item.remoteStatus;
   q.prepare("INSERT INTO item_state VALUES(?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET remote_status=excluded.remote_status,data=excluded.data,publication_identity=excluded.publication_identity,upload_status=excluded.upload_status");
   for(const auto& value:QVariantList{item.artifact.id,op.id,remote["remoteStatus"].toString(),encode(remote),identity.isNull()?QStringLiteral(""):identity,item.uploadStatus})q.addBindValue(value);
   if(!q.exec()){ok=false;break;}
   q.prepare("SELECT 1 FROM cleared_history WHERE id=?");q.addBindValue(item.artifact.id);if(!q.exec()){ok=false;break;}const bool cleared=q.next();
   if(!cleared) {
   if(newItem&&(item.artifact.category=="images"||item.artifact.category=="videos"))addedMedia=true;
   auto data=item.toJson();for(auto it=remote.begin();it!=remote.end();++it)data[it.key()]=it.value();
   if(remote.contains("shareReceipt"))data["receipt"]=remote["shareReceipt"];
   auto artifact=data.take("artifact").toObject();artifact.remove("path");
   for(auto it=artifact.begin();it!=artifact.end();++it) data[it.key()]=it.value();
   data["operationId"]=op.id;data["itemId"]=item.artifact.id;data["id"]=item.artifact.id;data["created"]=op.created;data["profileId"]=op.destination.profileId;
   // #1893: a styled capture names the original kept beside it, which Edit again opens.
   if(op.style["applied"].toBool()){QJsonObject style{{"applied",true}};const auto kept=op.style["original"].toObject()["paths"].toArray();if(!kept.isEmpty())style["original"]=kept.first();data["style"]=style;}
   q.prepare("INSERT INTO history(id,operation_id,item_id,created,name,mime,category,profile_id,upload_status,local_status,remote_status,data,publication_identity) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET upload_status=excluded.upload_status,local_status=excluded.local_status,remote_status=excluded.remote_status,data=excluded.data,publication_identity=excluded.publication_identity");
   for(const auto& value:QVariantList{item.artifact.id,op.id,item.artifact.id,op.created,item.artifact.name,item.artifact.mime,item.artifact.category,op.destination.profileId,item.uploadStatus,item.local.status,remote["remoteStatus"].toString(),encode(data),identity}) q.addBindValue(value.metaType().id()==QMetaType::QString&&value.toString().isNull()?QVariant(QStringLiteral("")):value);
   ok=q.exec();
   }
   if(ok&&newlyUploaded&&item.uploadStatus=="uploaded"&&item.condition=="match"&&!identity.isEmpty()) {
    Query older(db_);older.prepare("SELECT id,data FROM item_state WHERE publication_identity=? AND id<>? AND upload_status='uploaded' AND remote_status NOT IN ('removed','already_missing','changed','hidden_version_retained','superseded')");older.addBindValue(identity);older.addBindValue(item.artifact.id);ok=older.exec();
    while(ok&&older.next()) {auto previous=decode(older.value(1));previous["remoteStatus"]="superseded";previous["supersededBy"]=item.artifact.id;ok=persistRemote(db_,older.value(0).toString(),previous);}
   }
  }
  if(!ok||!db_.commit()) {db_.rollback();return sqlError();}
  return {};
 });
 if(err)return err;
 if(addedMedia)++preview::storageRevision;
 // A transition out of an active operation can affect even unchanged items.
 if(std::any_of(given.items.cbegin(),given.items.cend(),[](const auto& item){
  return item.artifact.category=="images"||item.artifact.category=="videos";
 }))++preview::sourceRevision;
 return {};
}
Error HistoryStore::indexPublications(const ProviderRegistry& providers) {
 if(error_)return error_;
 // Stream bounded pages; unknown/unavailable providers remain unindexed until restored.
 QString after=QStringLiteral("");
 for(;;) {
  Query rows(db_);rows.prepare("SELECT id,data FROM history WHERE id>? AND publication_identity='' AND upload_status='uploaded' ORDER BY id LIMIT 200");rows.addBindValue(after);if(!rows.exec())return sqlError();
  QList<QPair<QString,QString>> identities;int count=0;
  while(rows.next()) {++count;after=rows.value(0).toString();const auto receipt=StorageReceipt::fromJson(decode(rows.value(1))["receipt"].toObject());const auto identity=publicationIdentity(receipt,providers);if(!identity.isEmpty())identities.append({after,identity});}
  rows.finish();
  if(count==0)return {};
  if(auto e=runWrite([&]() -> Error {
   if(!beginWrite())return sqlError();
   bool ok=true;
   for(const auto& entry:identities) {Query update(db_);update.prepare("UPDATE history SET publication_identity=? WHERE id=? AND publication_identity=''");update.addBindValue(entry.second);update.addBindValue(entry.first);if(!update.exec()){ok=false;break;}update.prepare("UPDATE item_state SET publication_identity=? WHERE id=? AND publication_identity=''");update.addBindValue(entry.second);update.addBindValue(entry.first);if(!update.exec()){ok=false;break;}}
   if(!ok||!db_.commit()){db_.rollback();return sqlError();}
   return {};
  }))return e;
  // The next keyset query ends naturally when all remaining IDs have been inspected.
  Query remaining(db_);remaining.prepare("SELECT 1 FROM history WHERE id>? AND publication_identity='' AND upload_status='uploaded' LIMIT 1");remaining.addBindValue(after);if(!remaining.exec())return sqlError();if(!remaining.next())return {};
 }
}
Error HistoryStore::refreshLink(const QString& id,const StorageReceipt& before,const StorageReceipt& after) {
 const auto err=runWrite([&]() -> Error {
  // Reads before writing: take the write lock first so SQLite waits on busy_timeout instead of failing SQLITE_BUSY on upgrade.
  if(!beginWrite())return sqlError();
  Error e;const auto current=detail(id,&e);
  if(e||!current["linkRefreshable"].toBool()||current["receipt"].toObject()!=before.toJson()) {db_.rollback();return e?e:Error{"link_changed",putgd::strings::core::history_store::the_saved_link_changed_select(),{}};}
  // #2436: a renewed link for a put.gd page (encrypted link or album) must be safe to give out too; the saved one stays.
  if((current["encrypt"].toObject()["status"]==QLatin1String("encrypted")||!current["page"].toObject().isEmpty())&&!OperationItem::safePageLink(after.directUrl)){db_.rollback();return {"page_link_insecure",putgd::strings::core::history_store::the_destination_answered_with_a(),{}};}
  auto a=before.objectReference,b=after.objectReference;a.remove("linkExpiresAt");b.remove("linkExpiresAt");
  const auto expiry=QDateTime::fromString(after.objectReference["linkExpiresAt"].toString(),Qt::ISODateWithMs);
  if(after.validate()||after.directUrl.isEmpty()||!expiry.isValid()||expiry<=QDateTime::currentDateTimeUtc()||a!=b||before.destination.toJson()!=after.destination.toJson()||before.publicationId!=after.publicationId||before.concurrencyToken!=after.concurrencyToken){db_.rollback();return {"link_identity_changed",putgd::strings::core::history_store::the_refreshed_link_didnt_match(),{}};}
  Query q(db_);q.prepare("SELECT data FROM item_state WHERE id=?");q.addBindValue(id);
  if(!q.exec()||!q.next()){db_.rollback();return sqlError();}
  auto remote=decode(q.value(0));q.finish();remote["shareReceipt"]=after.toJson();
  if(!persistRemote(db_,id,remote)||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(!err)++preview::sourceRevision;
 return err;
}
Error HistoryStore::recordCopiedLink(const QString& historyId,QString& operationId) {
 operationId.clear();
 return runWrite([&]() -> Error {
  if(!beginWrite())return sqlError();
  Query lookup(db_);lookup.prepare("SELECT operation_id FROM history WHERE id=?");lookup.addBindValue(historyId);
  if(!lookup.exec()){db_.rollback();return sqlError();}
  if(!lookup.next()){db_.commit();return {};}
  const auto id=lookup.value(0).toString();lookup.finish();
  // Patch just this field in the latest snapshot. Re-saving a read operation
  // could overwrite concurrent sharing, deletion, retry or local-save changes.
  Query update(db_);update.prepare("UPDATE operations SET data=json_set(data,'$.copyStatus','copied') WHERE id=? AND json_array_length(data,'$.items')=1 AND json_extract(data,'$.items[0].artifact.id')=? AND json_extract(data,'$.copyStatus') IN ('suppressed','failed')");
  update.addBindValue(id);update.addBindValue(historyId);
  if(!update.exec()){db_.rollback();return sqlError();}
  const int rows=update.numRowsAffected();
  if(!db_.commit()){db_.rollback();return sqlError();}
  if(rows)operationId=id;
  return {};
 });
}
Error HistoryStore::removeTextOperation(const QString& id) {
 return runWrite([&]() -> Error {
  // Only a text operation's row, which has no items, ledger rows or history entries.
  Query q(db_);q.prepare("DELETE FROM operations WHERE id=? AND json_extract(data,'$.action')='text' AND json_array_length(data,'$.items')=0");q.addBindValue(id);
  return q.exec()?Error{}:sqlError();
 });
}
Operation HistoryStore::operation(const QString& id,Error* error) const {
 if(error_) {if(error)*error=error_;return {};}
 Query q(db_);q.prepare("SELECT data FROM operations WHERE id=?");q.addBindValue(id);if(!q.exec()) {if(error)*error=sqlError();return {};}
 if(!q.next()) {if(error)*error={"operation_not_found",putgd::strings::core::history_store::operation_not_found(),{}};return {};}
 auto op=Operation::fromJson(decode(q.value(0)));relocate(op);
 QHash<QString,QJsonObject> statuses;if(auto e=readRemoteStates(db_,{id},statuses)){if(error)*error=e;return {};}
 hydrateRemote(op,statuses);

 return op;
}
QList<Operation> HistoryStore::recover(Error* error) {
 QList<Operation> result;if(error_) {if(error)*error=error_;return result;}
 auto q=forwardQuery(db_);if(!q.exec("SELECT data FROM operations")) {if(error)*error=sqlError();return result;}
 while(q.next()) {auto op=Operation::fromJson(decode(q.value(0)));relocate(op);bool changed=false;
  const auto state=op.state();
  if(state==OperationState::Accepted||state==OperationState::Acquiring) {op.error={"source_interrupted",putgd::strings::core::history_store::interrupted_preparing_input_start_the(),{}};}
  // An unsubmitted edit is never resumed or uploaded; its private source is discarded.
  else if(state==OperationState::Editing) {op.error={"edit_interrupted",putgd::strings::core::history_store::editing_was_interrupted_the_upload(),{}};}
  // A recording that never reached explicit Upload is discarded with its private clip.
  else if(state==OperationState::Recording) {op.error={"recording_interrupted",putgd::strings::core::history_store::recording_was_interrupted_the_upload(),{}};}
  // Text recognition (#1428) is never rerun, and nothing it read was ever stored.
  else if(state==OperationState::Recognizing) {op.error={"text_interrupted",putgd::strings::core::history_store::text_recognition_was_interrupted_nothing(),{}};}
  if(op.active()) {op.advance(OperationState::Interrupted);changed=true;}
  for(auto& i:op.items) {
   if(i.uploadStatus=="uploading") {i.uploadStatus="unknown";changed=true;}
   // #2079: a split encrypted link's data file in flight is reconciled like the page, never resent blindly.
   if(auto data=i.encrypt.value("data").toObject();data.value("uploadStatus")=="uploading"){data["uploadStatus"]="unknown";i.encrypt["data"]=data;if(i.uploadStatus!="uploaded")i.uploadStatus="unknown";changed=true;}
  }
  if(op.state()==OperationState::Interrupted&&op.copyStatus=="pending") {op.copyStatus="no_result";changed=true;}
  if(changed){op.phase=op.stateName();for(auto& item:op.items)item.phase=item.uploadStatus;}
  if(changed||(op.state()==OperationState::Interrupted&&op.items.isEmpty())) result.append(op);
 }
 // A read error partway through a scan ends it like the last row (Qt's SQLite driver), so every scan is checked
 // before its rows are applied: a recovery that read part of the journal must fail and be retried, never pass (#1576).
 if(q.lastError().isValid()) {if(error)*error=sqlError();return {};}
 q.finish();for(const auto& op:std::as_const(result)) if(auto e=saveOperation(op)) {if(error)*error=e;return {};}
 // Sharing intent survives a crash; revoke/create are never automatically replayed.
 auto shares=forwardQuery(db_);if(!shares.exec("SELECT data FROM sharing_operations WHERE json_extract(data,'$.state') IN ('accepted','running')")){if(error)*error=sqlError();return {};}
 QList<QJsonObject> interruptedShares;
 while(shares.next()){auto doc=decode(shares.value(0));if(doc["state"]=="accepted"||doc["state"]=="running"){doc["state"]="interrupted";doc["status"]="unknown";auto receipt=doc["receipt"].toObject();receipt["directUrl"]="";doc["receipt"]=receipt;interruptedShares.append(doc);}}
 if(shares.lastError().isValid()) {if(error)*error=sqlError();return {};}
 shares.finish();for(const auto& doc:interruptedShares)if(auto e=saveSharing(doc)){if(error)*error=e;return {};}
 // A driver may have sent a DELETE before the session died. Keep its exact progress.
 auto d=forwardQuery(db_);if(!d.exec("SELECT data FROM deletions")) {if(error)*error=sqlError();return {};}
 QList<QJsonObject> pending;while(d.next()) {auto doc=decode(d.value(0));if(doc["state"]=="accepted"||doc["state"]=="running") {doc["state"]="interrupted";auto items=doc["items"].toArray();for(int i=0;i<items.size();++i) {auto item=items[i].toObject();if(item["status"]=="deleting") item["status"]="unknown";items[i]=item;}doc["items"]=items;pending.append(doc);}}
 if(d.lastError().isValid()) {if(error)*error=sqlError();return {};}
 d.finish();for(const auto& doc:pending) if(auto e=saveDeletion(doc)) {if(error)*error=e;return {};}
 return result;
}
namespace {
// The WHERE clause every history query shares: list, its total and counts.
void historyWhere(const HistoryQuery& query,QString& where,QVariantList& values){
 where=" WHERE 1=1";
 auto filter=[&](QString column,const QString& value) {if(!value.isEmpty()) {where+=" AND "+column+"=?";values.append(value);}};
 // "text+other" is an aggregate, never a stored category: clipboard text and
 // other files together, History's "Other files" (2026-10-26). Every other
 // value still matches one stored category exactly.
 if(query.category=="text+other")where+=" AND category IN ('text','other')";else filter("category",query.category);filter("mime",query.mime);filter("profile_id",query.profileId);
 // "failed+unknown" is History's Failed uploads aggregate, never a stored state: the
 // tray calls an unknown outcome failed, so the page it opens lists both. A plain
 // "failed" or "unknown" still matches exactly, for technical queries.
 if(query.uploadStatus=="failed+unknown")where+=" AND upload_status IN ('failed','unknown')";else filter("upload_status",query.uploadStatus);filter("local_status",query.localStatus);
 // Friendly History groups retain exact recorded states for technical queries.
 if(query.remoteStatus=="available")where+=" AND (upload_status='uploaded' OR category='links') AND remote_status IN ('present','not_requested')";
 else if(query.remoteStatus=="deleted")where+=" AND remote_status IN ('removed','already_missing')";
 else if(query.remoteStatus=="needs_attention")where+=" AND remote_status NOT IN ('present','not_requested','removed','already_missing')";
 else filter("remote_status",query.remoteStatus);
 if(!query.from.isEmpty()) {where+=" AND created>=?";values.append(query.from);}if(!query.to.isEmpty()) {where+=" AND created<=?";values.append(query.to);}
 if(!query.afterId.isEmpty()) {where+=" AND (created<? OR (created=? AND id>?))";values<<query.afterCreated<<query.afterCreated<<query.afterId;}
 // History shows an untitled album shared before albums were called that ("Page · 3 items") as "Album · 3 items"
 // (HistoryModel::shownName), so the search matches that shown name too.
 if(!query.search.isEmpty()) {where+=" AND (name LIKE ? ESCAPE '\\' OR (mime='application/vnd.putgd.page' AND name LIKE 'Page · %' AND COALESCE(trim(json_extract(data,'$.page.manifest.title')),'')='' AND 'Album · '||substr(name,8) LIKE ? ESCAPE '\\') OR (category='links' AND (json_extract(data,'$.originalUrl') LIKE ? ESCAPE '\\' OR json_extract(data,'$.shortening.label') LIKE ? ESCAPE '\\')))";auto escaped=query.search;escaped.replace("\\","\\\\");escaped.replace("%","\\%");escaped.replace("_","\\_");for(int i=0;i<4;++i)values.append("%"+escaped+"%");}
}
}
// A clipboard link has no upload, file or operation journal. Keep the original
// only in the private History row, never in diagnostics' operation snapshots.
Error HistoryStore::saveShortenedLink(const QJsonObject& record) {
 return runWrite([&]() -> Error {
  Query q(db_);
  q.prepare("INSERT INTO history(id,operation_id,item_id,created,name,mime,category,profile_id,upload_status,local_status,remote_status,data,publication_identity) "
            "VALUES(?,'',?,?,?,'text/uri-list','links','','none','none','present',?,'')");
  q.addBindValue(record["id"].toString());q.addBindValue(record["id"].toString());
  q.addBindValue(record["created"].toString());q.addBindValue(record["name"].toString());
  q.addBindValue(encode(record));
  return q.exec()?Error{}:sqlError();
 });
}
Error HistoryStore::changeShortLinkStatus(const QString& id,const QString& before,const QString& after) {
 return runWrite([&]() -> Error {
  Query q(db_);
  q.prepare("UPDATE history SET remote_status=?, data=json_set(data,'$.remoteStatus',?) "
            "WHERE id=? AND category='links' AND remote_status=?");
  q.addBindValue(after);q.addBindValue(after);q.addBindValue(id);q.addBindValue(before);
  if(!q.exec())return sqlError();
  if(q.numRowsAffected()!=1)return {"history_changed",strings::core::shorteners::link_changed(),{}};
  return {};
 });
}
bool HistoryStore::alreadyShortened(const QString& url,const QJsonObject& definition,Error& error) const {
 if(error_){error=error_;return false;}
 Query q(db_);
 q.prepare("SELECT 1 FROM history WHERE json_extract(data,'$.shortening.url')=? "
           "AND json_extract(data,'$.shortening.service')=? AND (json_extract(data,'$.shortening.baseUrl')=? "
           "OR (json_extract(data,'$.shortening.baseUrl') IS NULL AND json_extract(data,'$.shortening.id')=?)) LIMIT 1");
 // Older upload receipts stored the service and definition ID alone.
 q.addBindValue(url);q.addBindValue(definition["service"].toString());
 q.addBindValue(definition["baseUrl"].toString());q.addBindValue(definition["id"].toString());
 if(!q.exec()){error=sqlError();return false;}
 return q.next();
}
HistoryPage HistoryStore::list(const HistoryQuery& query) const {
 HistoryPage r;if(error_) {r.error=error_;return r;}
 if(query.limit<1||query.limit>200||query.offset<0||query.search.size()>256) {r.error={"invalid_query",putgd::strings::core::history_store::history_page_must_be_between(),{}};return r;}
 QString where;QVariantList values;historyWhere(query,where,values);
 auto q=forwardQuery(db_);q.prepare("SELECT count(*) FROM history"+where);for(const auto& v:std::as_const(values)) q.addBindValue(v);
 if(!q.exec()||!q.next()) {r.error=sqlError();return r;}r.total=q.value(0).toLongLong();
 q.prepare("SELECT data FROM history"+where+" ORDER BY created DESC,id LIMIT ? OFFSET ?");for(const auto& v:std::as_const(values)) q.addBindValue(v);q.addBindValue(query.limit);q.addBindValue(query.offset);
 if(!q.exec()) {r.error=sqlError();return r;}while(q.next()) r.records.append(relocate(publicRecord(decode(q.value(0)))));return r;
}
QJsonObject HistoryStore::counts(const HistoryQuery& query,const QList<std::pair<QString,QString>>& days,Error* error) const {
 if(error_) {if(error)*error=error_;return {};}
 if(query.search.size()>256||days.size()>64) {if(error)*error={"invalid_query",putgd::strings::core::history_store::history_counts_take_at_most(),{}};return {};}
 // Category totals ignore the search and filters: History's sidebar and the
 // denominator of "12 of 168 items".
 auto q=forwardQuery(db_);
 if(!q.exec("SELECT count(*),coalesce(sum(category='images'),0),coalesce(sum(category='videos'),0),coalesce(sum(category IN ('text','other')),0),coalesce(sum(upload_status IN ('failed','unknown')),0),coalesce(sum(category='links'),0) FROM history")||!q.next()) {if(error)*error=sqlError();return {};}
 const QJsonObject categories{{"all",double(q.value(0).toLongLong())},{"images",double(q.value(1).toLongLong())},{"videos",double(q.value(2).toLongLong())},{"text+other",double(q.value(3).toLongLong())},{"failed",double(q.value(4).toLongLong())},{"links",double(q.value(5).toLongLong())}};
 q.finish();
 // Each day is a [from, to] range of ISO times the caller derives from its own
 // calendar; the count is the query's stored files created in it.
 QString where;QVariantList values;historyWhere(query,where,values);
 if(!q.prepare("SELECT count(*) FROM history"+where)) {if(error)*error=sqlError();return {};}
 for(const auto& v:std::as_const(values)) q.addBindValue(v);if(!q.exec()||!q.next()) {if(error)*error=sqlError();return {};}const auto total=q.value(0).toLongLong();q.finish();
 QJsonArray dayCounts;
 for(const auto& [from,to]:days) {
  if(!q.prepare("SELECT count(*) FROM history"+where+" AND created>=? AND created<=?")) {if(error)*error=sqlError();return {};}
  for(const auto& v:std::as_const(values)) q.addBindValue(v);q.addBindValue(from);q.addBindValue(to);
  if(!q.exec()||!q.next()) {if(error)*error=sqlError();return {};}dayCounts.append(double(q.value(0).toLongLong()));q.finish();
 }
 return {{"categories",categories},{"total",double(total)},{"days",dayCounts}};
}
// Change only the cache pointer. An upload retry, deletion or sharing update
// can have committed since the decoder opened the original.
Error HistoryStore::attachPreview(const QString& id,const QString& path){
 bool notFound=false;
 const auto err=runWrite([&]() -> Error {
  notFound=false;
  if(!beginWrite())return sqlError();
  Query q(db_);
  q.prepare("SELECT h.operation_id,i.key FROM history h JOIN operations o ON h.operation_id=o.id,"
            "json_each(o.data,'$.items') i WHERE h.id=? AND json_extract(i.value,'$.artifact.id')=h.id");
  q.addBindValue(id);
  if(!q.exec()){db_.rollback();return sqlError();}
  if(!q.next()){
   db_.rollback();notFound=true;
   return {"history_not_found",putgd::strings::core::history_store::history_record_not_found(),{}};
  }
  const auto operation=q.value(0).toString(),key=QStringLiteral("$.items[%1].artifact.previewPath").arg(q.value(1).toInt());
  q.finish();
  q.prepare("UPDATE operations SET data=json_set(data,?,?) WHERE id=?");
  q.addBindValue(key);q.addBindValue(path);q.addBindValue(operation);
  if(!q.exec()){db_.rollback();return sqlError();}
  q.prepare("UPDATE history SET data=json_set(data,'$.previewPath',?) WHERE id=?");
  q.addBindValue(path);q.addBindValue(id);
  if(!q.exec()||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(notFound)ArtifactStore::removePreviews(root_,{id});
 return err;
}
QStringList HistoryStore::previewIds(const QString& after,Error& error,bool imagesOnly) const {
 if(error_){error=error_;return {};}
 Query q(db_);
 // Keep category a filter on the ordered id range. A bare category
 // equality lets SQLite use history_category and sort all remaining
 // matches again for every 128-row page.
 q.prepare(imagesOnly?"SELECT id FROM history WHERE id>? AND (category='images') IS TRUE ORDER BY id LIMIT 128":
                      "SELECT id FROM history WHERE id>? AND (category IN ('images','videos')) IS TRUE ORDER BY id LIMIT 128");
 q.addBindValue(after.isNull()?QStringLiteral(""):after);
 if(!q.exec()){error=sqlError();return {};}
 QStringList ids;while(q.next())ids<<q.value(0).toString();if(q.lastError().isValid())error=sqlError();return ids;
}
QJsonObject HistoryStore::detail(const QString& id,Error* error) const {if(error_) {if(error)*error=error_;return {};}
 Query q(db_);q.prepare("SELECT data FROM history WHERE id=?");q.addBindValue(id);if(!q.exec()) {if(error)*error=sqlError();return {};}if(!q.next()) {if(error)*error={"history_not_found",putgd::strings::core::history_store::history_record_not_found(),{}};return {};}return relocate(publicRecord(decode(q.value(0))));}
QJsonArray HistoryStore::recent(int limit,Error* error) const {
 QJsonArray result;if(error_) {if(error)*error=error_;return result;}
 if(limit<1||limit>10000) {if(error)*error={"invalid_query",putgd::strings::core::history_store::invalid_recent_activity_limit(),{}};return result;}
 auto q=forwardQuery(db_);q.prepare("SELECT data FROM operations ORDER BY json_extract(data,'$.created') DESC,id LIMIT ?");q.addBindValue(limit);if(!q.exec()){if(error)*error=sqlError();return result;}
 QList<Operation> operations;QStringList ids;while(q.next()){auto op=Operation::fromJson(decode(q.value(0)));relocate(op);ids.append(op.id);operations.append(std::move(op));}q.finish();
 QHash<QString,QJsonObject> statuses;if(auto e=readRemoteStates(db_,ids,statuses)){if(error)*error=e;return {};}
 for(auto& op:operations){hydrateRemote(op,statuses);result.append(op.publicJson());}return result;
}
QList<Operation> HistoryStore::operationsSince(const QString& from,const QStringList& states,int limit,Error* error) const {
 QList<Operation> result;if(error_) {if(error)*error=error_;return result;}
 auto q=forwardQuery(db_);q.prepare("SELECT data FROM operations WHERE json_extract(data,'$.created')>=? ORDER BY json_extract(data,'$.created') DESC,id");q.addBindValue(from);
 if(!q.exec()){if(error)*error=sqlError();return result;}
 while(result.size()<limit&&q.next()){auto op=Operation::fromJson(decode(q.value(0)));if(!states.contains(op.stateName()))continue;relocate(op);result.append(std::move(op));}
 return result;
}
std::optional<Operation> HistoryStore::lastUpload(const QString& profileId,Error* error) const {
 if(error_) {if(error)*error=error_;return {};}
 Query q(db_);
 q.prepare("SELECT data FROM operations WHERE json_extract(data,'$.destination.profileId')=? AND json_extract(data,'$.state') IN ('completed','partial','failed') ORDER BY json_extract(data,'$.created') DESC,id LIMIT 1");
 q.addBindValue(profileId);
 if(!q.exec()){if(error)*error=sqlError();return {};}
 if(!q.next())return {};
 auto op=Operation::fromJson(decode(q.value(0)));relocate(op);return op;
}
QStringList HistoryStore::journaledOperations(Error* error) const {
 QStringList result;if(error_) {if(error)*error=error_;return result;}
 auto q=forwardQuery(db_);
 if(!q.exec("SELECT id FROM operations WHERE EXISTS(SELECT 1 FROM json_each(operations.data,'$.items') AS item WHERE json_extract(item.value,'$.uploadJournal.uploadId') IS NOT NULL OR json_extract(item.value,'$.encrypt.data.uploadJournal.uploadId') IS NOT NULL)")) {if(error)*error=sqlError();return result;}
 while(q.next())result.append(q.value(0).toString());
 return result;
}
Error HistoryStore::expireBefore(const QString& timestamp) {
 QStringList removed;
 const auto err=runWrite([&]() -> Error {
  removed.clear();
  if(!beginWrite())return sqlError();
  Query q(db_);
  const auto where=QStringLiteral(" WHERE upload_status='uploaded' AND created<? AND id NOT IN (SELECT history_id FROM deletion_targets WHERE active=1) AND id NOT IN (SELECT id FROM item_state WHERE json_extract(data,'$.shareStatus') IN ('pending','unknown'))");
  q.prepare("SELECT id FROM history"+where);q.addBindValue(timestamp);
  if(!q.exec()){db_.rollback();return sqlError();}
  while(q.next())removed.append(q.value(0).toString());
  q.finish();
  q.prepare("INSERT OR IGNORE INTO cleared_history SELECT id FROM history"+where);q.addBindValue(timestamp);bool ok=q.exec();if(ok) {q.prepare("DELETE FROM history"+where);q.addBindValue(timestamp);ok=q.exec();}
  if(!ok||!db_.commit()) {db_.rollback();return sqlError();}
  return {};
 });
 if(!err)ArtifactStore::removePreviews(root_,removed);
 return err;
}

Error HistoryStore::clear(const QSet<QString>& activeOperations) {
 QStringList removed;
 const auto err=runWrite([&]() -> Error {
  removed.clear();
  // Wait for a concurrent deletion journal write before reading which records to clear (#839).
  if(!beginWrite())return sqlError();
  Query q(db_);
  QStringList activeIds;activeIds.reserve(activeOperations.size());
  for(const auto& id:activeOperations)if(!id.isEmpty())activeIds.append(id);
  QString activePlaceholders;
  if(!activeIds.isEmpty()){
   QStringList marks;marks.reserve(activeIds.size());
   for(qsizetype i=0;i<activeIds.size();++i)marks.append(QStringLiteral("?"));
   activePlaceholders=marks.join(QLatin1Char(','));
  }
  auto bindActive=[&](Query& query){for(const auto& id:std::as_const(activeIds))query.addBindValue(id);};
  // Keep records held by an active remote deletion, an unsettled share-link
  // update, or a running upload/capture operation (#3749). 'accepted' is left
  // out of the history-row subquery because Operation default-constructs to
  // 'accepted' in legacy fixtures, while live accepted work has no stored
  // items yet and is also listed in activeOperations.
  QString retained=QStringLiteral(
   " WHERE id NOT IN (SELECT history_id FROM deletion_targets WHERE active=1)"
   " AND id NOT IN (SELECT id FROM item_state WHERE json_extract(data,'$.shareStatus') IN ('pending','unknown'))"
   " AND NOT EXISTS (SELECT 1 FROM operations WHERE operations.id=history.operation_id"
   "  AND json_extract(operations.data,'$.state') IN ('acquiring','editing','recording','recognizing','stored','running'))");
  if(!activeIds.isEmpty())retained+=QStringLiteral(" AND operation_id NOT IN (")+activePlaceholders+QStringLiteral(")");
  q.prepare("SELECT id FROM history"+retained);
  bindActive(q);
  if(!q.exec()){db_.rollback();return sqlError();}
  while(q.next())removed.append(q.value(0).toString());
  q.finish();
  bool ok=true;
  q.prepare("INSERT OR IGNORE INTO cleared_history SELECT id FROM history"+retained);bindActive(q);ok=q.exec();
  if(ok){q.prepare("DELETE FROM history"+retained);bindActive(q);ok=q.exec();}
  // Remove finished itemless operations (such as failed or cancelled captures
  // and edits) that HistoryModel shows as activity-only rows, while keeping
  // active work, item-bearing operations whose remote/deletion state must
  // outlive a clear, and any operation that still has files on disk under
  // artifacts/<id>/ (for example an interrupted capture whose manifest failed
  // recovery). Clear history deletes records only, never spool files (#3749).
  if(ok){
   QString removableOps=QStringLiteral(
    " WHERE COALESCE(json_array_length(data,'$.items'),0)=0"
    " AND json_extract(data,'$.state') NOT IN ('accepted','acquiring','editing','recording','recognizing','stored','running')");
   if(!activeIds.isEmpty())removableOps+=QStringLiteral(" AND id NOT IN (")+activePlaceholders+QStringLiteral(")");
   q.prepare("SELECT id FROM operations"+removableOps);bindActive(q);
   if(!(ok=q.exec())){db_.rollback();return sqlError();}
   QStringList toDelete;
   const QString artifactsRoot=root_+QStringLiteral("/artifacts/");
   while(q.next()){
    const auto opId=q.value(0).toString();
    const QFileInfo spool(artifactsRoot+opId);
    if(spool.exists()||spool.isSymLink())continue;
    toDelete.append(opId);
   }
   q.finish();
   for(const auto& opId:std::as_const(toDelete)){
    q.prepare("DELETE FROM operations WHERE id=?");
    q.addBindValue(opId);
    if(!(ok=q.exec()))break;
   }
  }
  if(!ok||!db_.commit()) {db_.rollback();return sqlError();}
  return {};
 });
 if(!err)ArtifactStore::removePreviews(root_,removed);
 return err;
}
// Which deletions hold a record in History (#1759), and whether each of them may let it go: not running
// here, ended in its journal, and the record's item failed, unknown or pending without a request checkpoint
// ("phase": no driver sends a destructive request before one; a "target" alone is recorded before anything
// is sent), or ended unsupported_safe_removal or version_retained. A retry can't finish those two unless the
// destination changes, so asking to remove one from History drops its checkpoint on purpose (#1763); expiry
// and Clear History still keep it. Answers false otherwise; the deletions that may be released go in `release`.
bool HistoryStore::releasable(const QString& historyId,const QSet<QString>& running,QStringList* release) const {
 Query q(db_);q.prepare("SELECT deletion_id FROM deletion_targets WHERE history_id=? AND active=1");q.addBindValue(historyId);
 if(!q.exec())return false;
 QStringList held;while(q.next())held<<q.value(0).toString();q.finish();
 for(const auto& id:held){
  if(running.contains(id))return false;
  Error error;const auto doc=deletion(id,&error);if(error||doc["state"]=="running"||doc["state"]=="accepted")return false;
  bool settled=false;
  for(const auto& value:doc["items"].toArray()){const auto item=value.toObject();if(item["historyId"]!=historyId)continue;
   const auto status=item["status"].toString();
   // #2079: an encrypted page's data file has its own request checkpoint, which holds the record the same way.
   settled=(QStringList{"failed","unknown","pending"}.contains(status)&&!item["progress"].toObject().contains("phase")&&!item["encryptDataProgress"].toObject().contains("phase"))||status=="unsupported_safe_removal"||status=="version_retained";}
  if(!settled)return false;
 }
 if(release)*release=held;
 return true;
}
QString HistoryStore::forgetBlocker(const QString& historyId,const QSet<QString>& running) const {
 if(error_)return QStringLiteral("deletion");
 Query q(db_);q.prepare("SELECT 1 FROM item_state WHERE id=? AND json_extract(data,'$.shareStatus') IN ('pending','unknown')");q.addBindValue(historyId);
 if(!q.exec())return QStringLiteral("deletion");
 if(q.next())return QStringLiteral("sharing");
 return releasable(historyId,running)?QString{}:QStringLiteral("deletion");
}
// Remove from History only (#1759): as clear(), for these records alone, after releasing the
// settled deletions that sent nothing. One transaction, so a retry can't start in between: its
// running save needs the record still in History.
Error HistoryStore::forget(const QStringList& ids,const QSet<QString>& running,int* removed,QStringList* removedIds) {
 int count=0;QStringList taken;
 const auto err=runWrite([&]() -> Error {
  count=0;taken.clear();
  if(!beginWrite())return sqlError();
  Query q(db_);bool ok=true;
  const auto retained=QStringLiteral(" AND id NOT IN (SELECT history_id FROM deletion_targets WHERE active=1) AND id NOT IN (SELECT id FROM item_state WHERE json_extract(data,'$.shareStatus') IN ('pending','unknown'))");
  for(const auto& id:ids){
   // A share link change still pending keeps the record, and with it any deletion's hold (#1763).
   q.prepare("SELECT 1 FROM item_state WHERE id=? AND json_extract(data,'$.shareStatus') IN ('pending','unknown')");q.addBindValue(id);if(!(ok=q.exec()))break;
   if(q.next())continue;
   QStringList release;
   if(releasable(id,running,&release))for(const auto& deletionId:release){q.prepare("UPDATE deletion_targets SET active=0 WHERE deletion_id=? AND history_id=?");q.addBindValue(deletionId);q.addBindValue(id);if(!(ok=q.exec()))break;}
   if(!ok)break;
   q.prepare("INSERT OR IGNORE INTO cleared_history SELECT id FROM history WHERE id=?"+retained);q.addBindValue(id);if(!(ok=q.exec()))break;
   q.prepare("DELETE FROM history WHERE id=?"+retained);q.addBindValue(id);if(!(ok=q.exec()))break;if(q.numRowsAffected()>0){count+=q.numRowsAffected();taken<<id;}
  }
  if(!ok||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(err)return err;
 if(removed)*removed=count;
 ArtifactStore::removePreviews(root_,taken);
 if(removedIds)*removedIds=taken;
 return {};
}
QJsonObject HistoryStore::deletion(const QString& id,Error* error) const {if(error_) {if(error)*error=error_;return {};}
 Query q(db_);q.prepare("SELECT data FROM deletions WHERE id=?");q.addBindValue(id);if(!q.exec()) {if(error)*error=sqlError();return {};}if(!q.next()) {if(error)*error={"delete_not_found",putgd::strings::core::history_store::deletion_not_found(),{}};return {};}return decode(q.value(0));}
// Takes the write lock before reading (#1759): a read transaction that later writes can fail
// SQLITE_BUSY without waiting when another writer went first; this one waits its turn.
bool HistoryStore::beginWrite() {Query q(db_);return q.exec("BEGIN IMMEDIATE");}
Error HistoryStore::saveDeletion(QJsonObject& doc,bool requireRecords) {
 QJsonObject committed;
 const auto err=runWrite([&]() -> Error {
  // The write lock first: writeDeletion reads which deletion holds each record before it writes (#1773).
  if(!beginWrite()) return sqlError();
  Query q(db_);
  // A new deletion records its intent only while every record is still in History, in the same
  // transaction, so Remove from History only can't race it (#1759).
  if(requireRecords)for(const auto& v:doc["items"].toArray()){q.prepare("SELECT 1 FROM history WHERE id=?");q.addBindValue(v.toObject()["historyId"].toString());if(!q.exec()||!q.next()){db_.rollback();return {"history_not_found",putgd::strings::core::history_store::history_record_not_found(),{{"historyId",v.toObject()["historyId"]}}};}}
  q.finish();
  auto attempt=doc;Error refused;
  if(!writeDeletion(attempt,requireRecords,&refused)) {db_.rollback();return sqlError();}
  if(refused) {db_.rollback();return refused;}
  if(!db_.commit()) {db_.rollback();return sqlError();}
  committed=std::move(attempt);return {};
 });
 if(!err){doc=std::move(committed);++preview::sourceRevision;}
 return err;
}
// A deletion's run starts (#1759): the unfinished targets whose records were removed from History
// only are dropped from this run and listed in "forgotten"; every other unfinished target is
// retained while it runs. One transaction, so Remove from History only can't race it.
Error HistoryStore::startDeletion(QJsonObject& doc) {
 QJsonObject committed;
 const auto err=runWrite([&]() -> Error {
  if(!beginWrite()) return sqlError();
  Query q(db_);QJsonArray kept;auto forgotten=doc["forgotten"].toArray();
  for(const auto& v:doc["items"].toArray()){
   const auto item=v.toObject();const auto status=item["status"].toString();
   if(!QStringList{"removed","already_missing","changed"}.contains(status)){
    q.prepare("SELECT 1 FROM history WHERE id=?");q.addBindValue(item["historyId"].toString());
    if(!q.exec()){db_.rollback();return sqlError();}
    if(!q.next()){forgotten.append(item["historyId"]);continue;}
   }
   kept.append(item);
  }
  q.finish();
  auto proposed=doc;proposed["items"]=kept;if(!forgotten.isEmpty())proposed["forgotten"]=forgotten;
  if(!writeDeletion(proposed,false,nullptr)||!db_.commit()) {db_.rollback();return sqlError();}
  committed=std::move(proposed);return {};
 });
 if(!err){++preview::sourceRevision;doc=std::move(committed);}
 return err;
}
// Which deletion holds a record (#1773): the one recorded last (deletions.rowid) among the deletions that name it,
// whatever item_state's deleteOperationId says (a journal written before this rule can name an older one there). A
// new deletion takes a record over when it is recorded (claim), and an older one retried after that leaves it
// alone, so the newer deletion's state and saved progress always win. A claim is refused while the holder
// may still need its own retry, as HistoryService::prepare says (an outcome a retry settles, or a saved "phase"
// checkpoint), and while any deletion keeping the record in History can't let it go (releasable).
bool HistoryStore::writeDeletion(QJsonObject& doc,bool claim,Error* refused) {
 Query q(db_);const auto id=doc["id"].toString();
 const QStringList finals{"removed","already_missing","changed"};
 // The order deletions were first recorded; a deletion not recorded yet is the newest.
 const auto sequence=[&](const QString& deletion,bool* ok)->qint64 {q.prepare("SELECT rowid FROM deletions WHERE id=?");q.addBindValue(deletion);*ok=q.exec();const auto seq=*ok&&q.next()?q.value(0).toLongLong():-1;q.finish();return seq;};
 bool ok=true;const auto self=sequence(id,&ok);if(!ok)return false;
 QJsonObject stored;if(self>=0){q.prepare("SELECT data FROM deletions WHERE id=?");q.addBindValue(id);if(!q.exec())return false;if(q.next())stored=decode(q.value(0));q.finish();}
 QHash<QString,QJsonObject> before;for(const auto& v:stored["items"].toArray())before.insert(v.toObject()["historyId"].toString(),v.toObject());
 auto items=doc["items"].toArray();QList<bool> held,taken;QList<QJsonObject> states;QHash<QString,QStringList> release;QHash<QString,QJsonObject> journals;
 for(qsizetype i=0;i<items.size();++i) {
  auto item=items[i].toObject();const auto historyId=item["historyId"].toString();
  q.prepare("SELECT data FROM item_state WHERE id=?");q.addBindValue(historyId);if(!q.exec())return false;
  const bool found=q.next();const auto data=found?decode(q.value(0)):QJsonObject{};q.finish();
  q.prepare("SELECT t.deletion_id FROM deletion_targets t JOIN deletions d ON d.id=t.deletion_id WHERE t.history_id=? ORDER BY d.rowid DESC LIMIT 1");q.addBindValue(historyId);if(!q.exec())return false;
  const auto newest=q.next()?q.value(0).toString():QString();q.finish();
  const auto holder=newest;
  if(claim) {
   // The holder's own journal says whether it may still need its own retry: the record's state can name an older
   // deletion (a journal written before this rule).
   QString remote;QJsonObject progress;
   if(!holder.isEmpty()&&holder!=id){
    if(!journals.contains(holder)){Error unread;journals.insert(holder,deletion(holder,&unread));if(unread)return false;}
    for(const auto& v:journals.value(holder).value("items").toArray())if(v.toObject()["historyId"]==historyId){remote=v.toObject()["status"].toString();progress=v.toObject()["progress"].toObject();}
   }
   QStringList keeping;
   const bool holderBusy=QStringList{"pending","deleting","unknown","changed","hidden_version_retained"}.contains(remote)||(progress.contains("phase")&&!finals.contains(remote));
   if(holderBusy||!releasable(historyId,{},&keeping)) {
    if(refused)*refused={"delete_target_changed",putgd::strings::core::history_store::an_earlier_deletion_of_file(),{{"historyId",historyId},{"deleteOperationId",holder}}};
    return true;
   }
   keeping.removeAll(id);release.insert(historyId,keeping);
  } else if(!holder.isEmpty()&&holder!=id&&self>=0) {
   {
    // Taken over by a newer deletion: this one sends nothing more for it and no longer keeps it. An outcome it
    // had already recorded stays in its journal; one it read only after the takeover is not reported.
    const auto earlier=before.value(historyId);
    if(finals.contains(earlier["status"].toString())){item=earlier;item["takenOverBy"]=holder;}
    else {
     item["status"]="taken_over";item["takenOverBy"]=holder;
     item["error"]=Error{"delete_taken_over",putgd::strings::core::history_store::a_newer_deletion_of_file(),{{"deleteOperationId",holder}}}.toJson();
    }
    items[i]=item;held<<false;taken<<true;states<<QJsonObject{};continue;
   }
  }
  held<<found;taken<<false;states<<data;
 }
 doc["items"]=items;
 q.prepare("INSERT INTO deletions VALUES(?,?) ON CONFLICT(id) DO UPDATE SET data=excluded.data");q.addBindValue(id);q.addBindValue(encode(doc));ok=q.exec();
 // While a deletion is accepted or running, each target it may still send a request for is retained.
 const bool live=doc["state"]=="accepted"||doc["state"]=="running";
 for(qsizetype i=0;ok&&i<items.size();++i) {const auto item=items[i].toObject();const auto status=item["status"].toString();const bool final=finals.contains(status);const auto historyId=item["historyId"].toString();
  // A finished one keeps a target that may still need a request, and one whose saved "phase" checkpoint
  // has no final outcome yet (#1763): until then its record can't leave History and a retry keeps it.
  const bool active=!taken[i]&&(live?!final:status=="pending"||status=="deleting"||status=="unknown"||status=="failed"||status=="hidden_version_retained"||(!final&&item["progress"].toObject().contains("phase")));
  q.prepare("INSERT INTO deletion_targets VALUES(?,?,?) ON CONFLICT(deletion_id,history_id) DO UPDATE SET active=excluded.active");q.addBindValue(id);q.addBindValue(historyId);q.addBindValue(active?1:0);ok=q.exec();
  // The deletions it took the record over from may all let it go (the claim was not refused): they do.
  for(const auto& deletion:release.value(historyId)){if(!ok)break;q.prepare("UPDATE deletion_targets SET active=0 WHERE deletion_id=? AND history_id=?");q.addBindValue(deletion);q.addBindValue(historyId);ok=q.exec();}
  if(ok&&held[i]) {auto data=states[i];data["remoteStatus"]=status;data["remoteError"]=item["error"];data["deleteOperationId"]=id;data["deleteProgress"]=item["progress"];ok=persistRemote(db_,historyId,data);}
 }
 return ok;
}
QJsonObject HistoryStore::sharing(const QString& id,Error* error) const {
 if(error_){if(error)*error=error_;return {};}
 Query q(db_);q.prepare("SELECT data FROM sharing_operations WHERE id=?");q.addBindValue(id);
 if(!q.exec()){if(error)*error=sqlError();return {};}
 if(!q.next()){if(error)*error={"share_not_found",putgd::strings::core::history_store::share_link_request_not_found(),{}};return {};}
 return decode(q.value(0));
}
Error HistoryStore::saveSharing(const QJsonObject& doc,bool requireRecord) {
 if(error_)return error_;
 const auto id=doc["id"].toString(),historyId=doc["historyId"].toString();
 const auto receipt=StorageReceipt::fromJson(doc["receipt"].toObject());
 if(id.isEmpty()||historyId.isEmpty()||receipt.validate())return {"share_journal_invalid",putgd::strings::core::history_store::incomplete_share_link_record(),{}};
 const auto err=runWrite([&]() -> Error {
  // Reads history/item_state before writing: take the write lock first so SQLite waits on busy_timeout instead of failing SQLITE_BUSY on upgrade (#2368).
  if(!beginWrite())return sqlError();
  Query q(db_);
  // As for a deletion: a new link change only for a record still in History (#1759).
  if(requireRecord){q.prepare("SELECT 1 FROM history WHERE id=?");q.addBindValue(historyId);if(!q.exec()||!q.next()){db_.rollback();return {"history_not_found",putgd::strings::core::history_store::history_record_not_found(),{}};}}
  q.prepare("SELECT data FROM item_state WHERE id=?");q.addBindValue(historyId);
  if(!q.exec()||!q.next()){db_.rollback();return {"history_not_found",putgd::strings::core::history_store::uploaded_file_record_not_found(),{}};}
  auto remote=decode(q.value(0));
  // Remember a create until it is confirmed shared or explicitly abandoned.
  // A read-only inspection that proves private resolves uncertainty, not intent.
  auto intent=remote["shareIntent"].toString();
  if(doc["action"]=="create"){intent="create";remote["shareIntentOptions"]=doc["options"].toObject();}
  if(doc["action"]=="revoke"||doc["status"]=="shared"||doc["status"]=="revoked"||doc["status"]=="changed")intent.clear();
  if(intent.isEmpty())remote["shareIntentOptions"]=QJsonObject{};
  // A confirmed result replaces the recorded link expiry; an uncertain one keeps the last confirmed value.
  if(QStringList{"shared","private","revoked","changed"}.contains(doc["status"].toString())){if(doc["expiresAt"].isString())remote["shareExpiresAt"]=doc["expiresAt"];else remote.remove("shareExpiresAt");}
  remote["shareIntent"]=intent;remote["shareStatus"]=doc["status"];remote["shareReceipt"]=doc["receipt"];remote["shareOperationId"]=id;remote["shareProgress"]=doc["progress"];
  q.prepare("INSERT INTO sharing_operations VALUES(?,?,?) ON CONFLICT(id) DO UPDATE SET data=excluded.data");q.addBindValue(id);q.addBindValue(historyId);q.addBindValue(encode(doc));
  if(!q.exec()||!persistRemote(db_,historyId,remote)||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(!err)++preview::sourceRevision;
 return err;
}
Error HistoryStore::updateRemote(const QString& id,const QString& status,const Error& e) {
 const auto err=runWrite([&]() -> Error {
  if(!beginWrite())return sqlError();
  Error error;auto data=detail(id,&error);if(error){db_.rollback();return error;}
  auto remote=remoteFields(data);remote["remoteStatus"]=status;remote["remoteError"]=e.toJson();
  if(!persistRemote(db_,id,remote)||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(!err)++preview::sourceRevision;
 return err;
}
Error HistoryStore::forgetEncryptKey(const QString& id) {
 return runWrite([&]() -> Error {
  // It reads before it writes: the write lock first.
  if(!beginWrite())return sqlError();
  const auto fail=[this](Error e){db_.rollback();return e;};
  Query q(db_);q.prepare("SELECT data,operation_id FROM history WHERE id=?");q.addBindValue(id);
  if(!q.exec())return fail(sqlError());
  if(!q.next())return fail({"history_not_found",putgd::strings::core::history_store::item_is_no_longer_in(),{}});
  auto data=decode(q.value(0));const auto operationId=q.value(1).toString();q.finish();
  const auto forget=[](QJsonObject encrypt){encrypt["key"]=QString();encrypt["keyForgotten"]=true;return encrypt;};
  if(data["encrypt"].toObject()["status"]!="encrypted")return fail({"history_not_encrypted",putgd::strings::core::history_store::item_isnt_an_encrypted_link(),{}});
  data["encrypt"]=forget(data["encrypt"].toObject());
  q.prepare("UPDATE history SET data=? WHERE id=?");q.addBindValue(encode(data));q.addBindValue(id);if(!q.exec())return fail(sqlError());
  q.prepare("SELECT data FROM operations WHERE id=?");q.addBindValue(operationId);if(!q.exec())return fail(sqlError());
  if(q.next()) {
   auto op=decode(q.value(0));q.finish();auto items=op["items"].toArray();
   for(qsizetype i=0;i<items.size();++i){auto item=items[i].toObject();if(item["artifact"].toObject()["id"]==id&&item.contains("encrypt")){item["encrypt"]=forget(item["encrypt"].toObject());items[i]=item;}}
   op["items"]=items;
   q.prepare("UPDATE operations SET data=? WHERE id=?");q.addBindValue(encode(op));q.addBindValue(operationId);if(!q.exec())return fail(sqlError());
  }
  if(!db_.commit())return fail(sqlError());
  return {};
 });
}

// The error log (#1753). Entries are written by one resident queue at a time
// (ErrorLog), so an entry and the success that resolves it keep their order.
Error HistoryStore::ensureErrorLog() {
 Query q(db_);
 if(!q.exec("SELECT 1 FROM sqlite_master WHERE type='table' AND name='error_log'"))return sqlError();
 if(q.next())return {};
 q.finish();
 return runWrite([&]() -> Error {
  Query w(db_);
  if(!beginWrite())return sqlError();
  const bool ok=w.exec("CREATE TABLE IF NOT EXISTS error_log(id TEXT PRIMARY KEY,time TEXT NOT NULL,kind TEXT NOT NULL,subject TEXT NOT NULL,resolved INTEGER NOT NULL,history_id TEXT NOT NULL,operation_id TEXT NOT NULL,data BLOB NOT NULL)")
   &&w.exec("CREATE INDEX IF NOT EXISTS error_log_time ON error_log(time DESC,id)")
   &&w.exec("CREATE INDEX IF NOT EXISTS error_log_subject ON error_log(subject,resolved)");
  if(!ok||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
}
namespace {
// What the entry's item is called now, or was called in its operation when History was cleared.
QString storedItemName(const QSqlDatabase& db,const QString& historyId,const QString& operationId) {
 Query q(db);q.prepare("SELECT name FROM history WHERE id=?");q.addBindValue(historyId);
 if(q.exec()&&q.next())return q.value(0).toString();
 if(operationId.isEmpty())return {};
 q.prepare("SELECT json_extract(item.value,'$.artifact.name') FROM operations,json_each(operations.data,'$.items') AS item WHERE operations.id=? AND json_extract(item.value,'$.artifact.id')=?");
 q.addBindValue(operationId);q.addBindValue(historyId);
 if(q.exec()&&q.next())return q.value(0).toString();
 return {};
}
}
QJsonObject HistoryStore::errorItem(const QString& historyId,const QString& operationId) const {
 if(error_||historyId.isEmpty())return {};
 QJsonObject item;const auto name=storedItemName(db_,historyId,operationId);if(!name.isEmpty())item["name"]=name;
 Query q(db_);q.prepare("SELECT json_extract(data,'$.receipt.destination.profileId'),json_extract(data,'$.receipt.destination.providerId') FROM history WHERE id=?");q.addBindValue(historyId);
 if(q.exec()&&q.next()){if(!q.value(0).toString().isEmpty())item["profileId"]=q.value(0).toString();if(!q.value(1).toString().isEmpty())item["providerId"]=q.value(1).toString();}
 return item;
}
Error HistoryStore::saveError(QJsonObject entry,int keep,const QString& notBefore,QJsonObject* saved) {
 if(error_)return error_;
 const auto id=entry.value("id").toString(),historyId=entry.value("historyId").toString(),operationId=entry.value("operationId").toString();
 if(id.isEmpty()||entry.value("time").toString().isEmpty()||entry.value("kind").toString().isEmpty())return {"error_log_invalid",putgd::strings::core::history_store::incomplete_error_log_entry(),{}};
 const auto err=runWrite([&]() -> Error {
  if(!beginWrite())return sqlError();
  Query q(db_);
  q.prepare("INSERT INTO error_log VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET time=excluded.time,kind=excluded.kind,subject=excluded.subject,resolved=excluded.resolved,history_id=excluded.history_id,operation_id=excluded.operation_id,data=excluded.data");
  // A null QString binds as SQL NULL: every text column gets an empty string instead.
  const auto text=[](const QString& value){return value.isEmpty()?QStringLiteral(""):value;};
  q.addBindValue(id);q.addBindValue(entry.value("time").toString());q.addBindValue(entry.value("kind").toString());q.addBindValue(text(entry.value("subject").toString()));q.addBindValue(entry.value("resolved").toBool()?1:0);
  q.addBindValue(text(historyId));q.addBindValue(text(operationId));q.addBindValue(encode(entry));
  bool ok=q.exec();
  if(ok&&!notBefore.isEmpty()){q.prepare("DELETE FROM error_log WHERE time<?");q.addBindValue(notBefore);ok=q.exec();}
  if(ok&&keep>0){q.prepare("DELETE FROM error_log WHERE id NOT IN (SELECT id FROM error_log ORDER BY time DESC,id DESC LIMIT ?)");q.addBindValue(keep);ok=q.exec();}
  if(!ok||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(!err&&saved)*saved=entry;
 return err;
}
Error HistoryStore::resolveErrors(const QString& subject,const QString& at,const QString& resolution,QStringList* ids) {
 QStringList resolved;
 const auto err=runWrite([&]() -> Error {
  resolved.clear();
  // Reads open entries before updating them: take the write lock first so concurrent writers serialize on busy_timeout.
  if(!beginWrite())return sqlError();
  Query q(db_);q.prepare("SELECT id,data FROM error_log WHERE subject=? AND resolved=0 AND time<=?");q.addBindValue(subject);q.addBindValue(at);
  if(!q.exec()){db_.rollback();return sqlError();}
  QList<std::pair<QString,QJsonObject>> open;while(q.next())open.append({q.value(0).toString(),decode(q.value(1))});q.finish();
  bool ok=true;
  for(auto& [id,data]:open){
   data["resolved"]=true;data["resolvedAt"]=at;data["resolution"]=resolution;
   Query update(db_);update.prepare("UPDATE error_log SET resolved=1,data=? WHERE id=?");update.addBindValue(encode(data));update.addBindValue(id);
   if(!(ok=update.exec()))break;
   resolved.append(id);
  }
  if(!ok||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(!err&&ids)*ids=std::move(resolved);
 return err;
}
namespace {
QString errorFilter(const ErrorLogQuery& query,QVariantList& values) {
 QStringList where;
 if(!query.kind.isEmpty()){where<<"e.kind=?";values<<query.kind;}
 if(query.resolved>=0){where<<"e.resolved=?";values<<query.resolved;}
 if(!query.historyId.isEmpty()){where<<"e.history_id=?";values<<query.historyId;}
 if(!query.operationId.isEmpty()){where<<"e.operation_id=?";values<<query.operationId;}
 if(!query.search.isEmpty()){
  auto term=query.search;term.replace('\\',"\\\\").replace('%',"\\%").replace('_',"\\_");term="%"+term+"%";
  QStringList fields;for(const auto* field:{"$.title","$.message","$.itemName","$.destination","$.code"}){fields<<QStringLiteral("json_extract(e.data,'%1') LIKE ? ESCAPE '\\'").arg(QLatin1String(field));values<<term;}
  where<<"("+fields.join(" OR ")+")";
 }
 return where.isEmpty()?QString{}:" WHERE "+where.join(" AND ");
}
// When an error-log entry names an operation that has since been removed from
// the operations table (for example by Clear history, #3749), stop offering
// steps that require reading that operation from the journal.
void dropClearedOperationSteps(QJsonObject& entry,bool operationPresent) {
 if(operationPresent||entry.value("operationId").toString().isEmpty())return;
 const auto kind=entry.value("kind").toString();
 const bool retryUsesOperation=kind!="deletion"&&kind!="destination_test";
 QJsonArray kept;
 for(const auto& value:entry.value("nextSteps").toArray()){
  const auto step=value.toString();
  if(step=="save_diagnostics"||(retryUsesOperation&&step=="retry"))continue;
  kept.append(value);
 }
 entry["nextSteps"]=kept;
}
// When a History record is still held by an unsettled deletion or share-link
// change, stop offering remove_from_history in the Error log (#3845).
void dropRetainedRemoveStep(QJsonObject& entry,const QString& blocker) {
 if(blocker.isEmpty())return;
 const auto steps=entry.value("nextSteps").toArray();
 if(!steps.contains(QJsonValue(QStringLiteral("remove_from_history"))))return;
 QJsonArray kept;
 for(const auto& value:steps)if(value.toString()!=QLatin1String("remove_from_history"))kept.append(value);
 entry["nextSteps"]=kept;
}
}
QJsonObject HistoryStore::listErrors(const ErrorLogQuery& query,Error* error) const {
 if(error_){if(error)*error=error_;return {};}
 QVariantList values;const auto filter=errorFilter(query,values);
 Query q(db_);q.prepare("SELECT COUNT(*),COALESCE(SUM(CASE WHEN e.resolved=0 THEN 1 ELSE 0 END),0) FROM error_log e"+filter);for(const auto& v:values)q.addBindValue(v);
 if(!q.exec()||!q.next()){if(error)*error=sqlError();return {};}
 const auto total=q.value(0).toLongLong(),unresolved=q.value(1).toLongLong();q.finish();
 auto page=forwardQuery(db_);page.prepare("SELECT e.data,h.name,json_extract(h.data,'$.previewPath'),h.id IS NOT NULL,o.id IS NOT NULL FROM error_log e LEFT JOIN history h ON e.history_id<>'' AND h.id=e.history_id LEFT JOIN operations o ON e.operation_id<>'' AND o.id=e.operation_id"+filter+" ORDER BY e.time DESC,e.id DESC LIMIT ? OFFSET ?");
 for(const auto& v:values)page.addBindValue(v);page.addBindValue(query.limit);page.addBindValue(query.offset);
 if(!page.exec()){if(error)*error=sqlError();return {};}
 QJsonArray entries;
 while(page.next()){
  auto entry=decode(page.value(0));
  if(const auto historyId=entry.value("historyId").toString();!historyId.isEmpty()){
   const bool itemPresent=page.value(3).toBool();
   entry["itemPresent"]=itemPresent;
   if(!page.value(1).isNull()&&!page.value(1).toString().isEmpty())entry["itemName"]=logging::redact(page.value(1).toString()).left(512);
   if(!page.value(2).isNull()&&!page.value(2).toString().isEmpty())entry["previewPath"]=relocate(QJsonObject{{"id",historyId},{"previewPath",page.value(2).toString()}})["previewPath"];
   if(itemPresent&&entry.value("nextSteps").toArray().contains(QJsonValue(QStringLiteral("remove_from_history"))))
    dropRetainedRemoveStep(entry,forgetBlocker(historyId,{}));
  }
  dropClearedOperationSteps(entry,page.value(4).toBool());
  entries.append(entry);
 }
 return {{"entries",entries},{"total",double(total)},{"unresolved",double(unresolved)}};
}
QJsonObject HistoryStore::errorEntry(const QString& id,Error* error) const {
 if(error_){if(error)*error=error_;return {};}
 Query q(db_);q.prepare("SELECT e.data,h.name,json_extract(h.data,'$.previewPath'),h.id IS NOT NULL,o.id IS NOT NULL FROM error_log e LEFT JOIN history h ON e.history_id<>'' AND h.id=e.history_id LEFT JOIN operations o ON e.operation_id<>'' AND o.id=e.operation_id WHERE e.id=?");q.addBindValue(id);
 if(!q.exec()){if(error)*error=sqlError();return {};}
 if(!q.next()){if(error)*error={"error_not_found",putgd::strings::core::history_store::that_error_log_entry_no(),{{"id",id}}};return {};}
 auto entry=decode(q.value(0));
 if(const auto historyId=entry.value("historyId").toString();!historyId.isEmpty()){
  const bool itemPresent=q.value(3).toBool();
  entry["itemPresent"]=itemPresent;
  if(!q.value(1).isNull()&&!q.value(1).toString().isEmpty())entry["itemName"]=logging::redact(q.value(1).toString()).left(512);
  if(!q.value(2).isNull()&&!q.value(2).toString().isEmpty())entry["previewPath"]=relocate(QJsonObject{{"id",historyId},{"previewPath",q.value(2).toString()}})["previewPath"];
  if(itemPresent&&entry.value("nextSteps").toArray().contains(QJsonValue(QStringLiteral("remove_from_history"))))
   dropRetainedRemoveStep(entry,forgetBlocker(historyId,{}));
 }
 dropClearedOperationSteps(entry,q.value(4).toBool());
 return entry;
}
Error HistoryStore::clearErrors(const QStringList& ids,bool resolvedOnly,int* removed) {
 int count=0;
 const auto err=runWrite([&]() -> Error {
  count=0;
  if(!beginWrite())return sqlError();
  Query q(db_);bool ok=true;
  if(ids.isEmpty()){ok=q.exec(resolvedOnly?"DELETE FROM error_log WHERE resolved=1":"DELETE FROM error_log");if(ok)count=q.numRowsAffected();}
  else for(const auto& id:ids){q.prepare(resolvedOnly?"DELETE FROM error_log WHERE id=? AND resolved=1":"DELETE FROM error_log WHERE id=?");q.addBindValue(id);if(!(ok=q.exec()))break;count+=qMax(0,q.numRowsAffected());}
  if(!ok||!db_.commit()){db_.rollback();return sqlError();}
  return {};
 });
 if(!err&&removed)*removed=count;
 return err;
}
QJsonObject HistoryStore::errorSummary(Error* error) const {
 if(error_){if(error)*error=error_;return {};}
 Query q(db_);
 if(!q.exec("SELECT COUNT(*),COALESCE(SUM(CASE WHEN resolved=0 THEN 1 ELSE 0 END),0) FROM error_log")||!q.next()){if(error)*error=sqlError();return {};}
 QJsonObject summary{{"total",double(q.value(0).toLongLong())},{"unresolved",double(q.value(1).toLongLong())}};q.finish();
 if(!q.exec("SELECT DISTINCT subject FROM error_log WHERE resolved=0 AND subject<>''")){if(error)*error=sqlError();return {};}
 QJsonArray subjects;while(q.next())subjects.append(q.value(0).toString());summary["subjects"]=subjects;
 return summary;
}
}
