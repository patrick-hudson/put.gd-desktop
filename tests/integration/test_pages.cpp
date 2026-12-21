#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include "app/PageService.h"
#include "core/HistoryStore.h"
#include "encrypt/EncryptPage.h"
#include "encrypt/PageBundle.h"
#include "secrets/CredentialStore.h"
#include "storage/dav/DavProvider.h"
#include "storage/dav/DavCommon.h"
#include "storage/proton/ProtonProvider.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QImage>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QtEndian>
#include <QTemporaryDir>
#include <algorithm>
#include <thread>
using namespace putgd;using namespace putgd::test;
// Share as one page (#2179) through the resident's real pipeline and the real putgd-cli page job. Each test guards
// a failure that would be silent and costly: a page sent with an item the user didn't see, a redaction undone, a
// page that can't open shared anyway, sources cleaned away under a draft, a plain page recorded as encrypted.
namespace {
// A destination that keeps what it was sent, by name.
class KeepingProvider final:public StorageProvider {
public:
 QString linkBase=QStringLiteral("https://files.example.invalid/f/");
 OpaqueProvider storage;mutable QMutex mutex;QHash<QString,QByteArray> files;QString pageUnavailable;int failNext=0;
 // While set, an upload waits (on its worker) before it starts, at most 20 s; `uploading` counts the ones waiting.
 std::atomic_bool hold{false};std::atomic_int uploading{0};
 ProviderCapabilities capabilities(const Destination& d) const override {auto c=storage.capabilities(d);c.encryptUnavailable.clear();c.encryptSplit=false;c.pageUnavailable=pageUnavailable;return c;}
 QString serializationKey(const Destination& d,const QJsonObject& o,const QString& n) const override {return storage.serializationKey(d,o,n);}
 Error validateSettings(const QJsonObject& s) const override {return storage.validateSettings(s);}
 void checkName(const Destination& d,const QString& n,std::function<void(NameCheck)> cb,std::shared_ptr<std::atomic_bool> c={}) override {storage.checkName(d,n,cb,c);}
 void upload(const UploadRequest& r,std::function<void(UploadResult)> cb) override {
  if(hold.load()){++uploading;for(int i=0;i<2000&&hold.load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));--uploading;}
  {QMutexLocker lock(&mutex);if(failNext>0){--failNext;cb({"failed",{},{"fixture_failed","Synthetic failure",{}}});return;}}
  QFile file(r.artifact.path);QByteArray bytes;if(file.open(QIODevice::ReadOnly))bytes=file.readAll();
  storage.upload(r,[this,r,bytes,cb](UploadResult result){if(result.status=="uploaded"){QMutexLocker lock(&mutex);files.insert(r.candidate,bytes);result.receipt.directUrl=linkBase+r.candidate;}cb(result);});
 }
 void stat(const StorageReceipt& r,std::function<void(StatResult)> cb) override {storage.stat(r,cb);}
 void reconcile(const UploadRequest& r,std::function<void(StatResult)> cb) override {storage.reconcile(r,cb);}
 void remove(const DeleteRequest& r,DurableCheckpoint d,std::function<void(DeleteResult)> cb) override {storage.remove(r,d,cb);}
 QByteArray file(const QString& name) const {QMutexLocker lock(&mutex);return files.value(name);}
 int count() const {QMutexLocker lock(&mutex);return int(files.size());}
};
// A small real PNG; each fill gives other bytes of the same size.
QByteArray png(char fill) {QImage image(16,16,QImage::Format_RGB32);image.fill(QColor(uchar(fill),uchar(fill)/2,uchar(fill)/3));QByteArray out;QBuffer buffer(&out);buffer.open(QIODevice::WriteOnly);image.save(&buffer,"PNG");return out;}
QByteArray read(const QString& path) {QFile file(path);return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();}
void write(const QString& path,const QByteArray& bytes) {QFile file(path);if(file.open(QIODevice::WriteOnly|QIODevice::Truncate))file.write(bytes);}
// The same size, other bytes: what a size check alone can't see.
// Retained artifacts are read-only; the change is made as another program would, and must have happened.
bool change(const QString& path) {
 const auto before=read(path);if(before.isEmpty())return false;auto bytes=before;bytes[bytes.size()/2]=char(bytes[bytes.size()/2]^0x5a);
 const auto permissions=QFile::permissions(path);QFile::setPermissions(path,permissions|QFile::WriteOwner);write(path,bytes);QFile::setPermissions(path,permissions);
 const auto after=read(path);return after.size()==before.size()&&after!=before;
}
struct Fixture {
 QTemporaryDir dir;ProviderRegistry registry;std::shared_ptr<KeepingProvider> provider=std::make_shared<KeepingProvider>();
 std::unique_ptr<SettingsService> settings;Source source;std::unique_ptr<OperationService> operations;std::unique_ptr<PageService> pages;
 explicit Fixture(bool keepLocal=false) {
  registry.add("opaque",provider);
  settings=std::make_unique<SettingsService>(dir.filePath("config.json"),[this](auto id,auto value){return registry.validate(id,value);});
  auto doc=configuration(dir.path());auto archive=doc["archive"].toObject();archive["keepUploads"]=keepLocal;doc["archive"]=archive;
  if(!settings->save(doc,{}))qFatal("settings");
  operations=std::make_unique<OperationService>(dir.filePath("data"),*settings,registry,source);
  operations->setEncryptHelperForTesting(QStringLiteral(PUTGD_CLI_PATH));
  operations->setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","passed"}};},[](const QString&,const QJsonObject&){return QString();});
  pages=std::make_unique<PageService>(*operations);
 }
 Operation wait(const QString& id) {
  HistoryStore journal(operations->databasePath());
  (void)waitFor([&]{return !journal.operation(id).active()&&operations->diagnostics()["activeOperations"].toInt()==0;},120000);
  return journal.operation(id);
 }
 // One uploaded file; answers its History ID.
 QString upload(const QString& name,const QByteArray& bytes) {
  const auto path=fixture(dir.path(),name,bytes);QString id;
  operations->uploadFiles({path},"test",{},[&](Error e,QJsonObject r){id=e?"error:"+e.code:r["operationId"].toString();},"report",{});
  if(!waitFor([&]{return !id.isEmpty();},10000)||id.startsWith("error:"))return {};
  const auto op=wait(id);return op.items.isEmpty()?QString():op.items.first().artifact.id;
 }
 std::pair<Error,QString> share(const QJsonObject& params) {
  Error error;QString id;bool done=false;
  pages->share(params,[&](Error e,QJsonObject r){error=e;id=r.value("operationId").toString();done=true;});
  (void)waitFor([&]{return done;},20000);return {error,id};
 }
 QJsonObject call(const std::function<void(JsonReply)>& method) {QJsonObject out;bool done=false;method([&](Error e,QJsonObject r){out=e?QJsonObject{{"error",e.code}}:r;done=true;});(void)waitFor([&]{return done;},20000);return out;}
 QJsonObject detail(const QString& id) {HistoryStore journal(operations->databasePath());return journal.detail(id);}
 QString artifactPath(const QString& historyId) {
  HistoryStore journal(operations->databasePath());const auto op=journal.operation(journal.detail(historyId).value("operationId").toString());
  for(const auto& item:op.items)if(item.artifact.id==historyId)return item.artifact.path;return {};
 }
};
}
class PagesTest:public QObject {
 Q_OBJECT
private slots:
 void initTestCase() {QVERIFY(QFileInfo(QStringLiteral(PUTGD_CLI_PATH)).isExecutable());}
 // #2288: a plain upload whose name was already taken at the destination went out with put.gd's UUID suffix; the
 // page (and the composer) name the item as History does. A name File names wouldn't give stays as uploaded.
 void pageNameDropsTheSuffixOfATakenName() {
  Settings settings;settings.namingMode="original";
  const QJsonObject record{{"id","x"},{"name","image-100.jpg"},{"mime","image/jpeg"},{"category","images"},{"bytes",420000},{"namingPrepared",true},{"uploadStatus","uploaded"},{"candidate","image-100-d7725f94-45a9-443d-9f57-5a653d5f90d7.jpg"}};
  QCOMPARE(PageService::pageName(record,settings),QString("image-100.jpg"));
  auto renamed=record;renamed["candidate"]="Q7mz2PaX0bLk.jpg";QCOMPARE(PageService::pageName(renamed,settings),QString("Q7mz2PaX0bLk.jpg"));
  // Random names: the item's own name is never what its upload would be called, so the uploaded name stays.
  settings.namingMode="generated";
  for(const bool prepared:{false,true}){auto random=record;random["namingPrepared"]=prepared;
   // A prepared item under Random names carries its random name; a taken one still keeps the stored name (Sol S2).
   if(prepared){random["name"]="3f2a9c1e-7b44-4c0e-9d1a-5e6f7a8b9c0d.jpg";random["candidate"]="3f2a9c1e-7b44-4c0e-9d1a-5e6f7a8b9c0d-d7725f94-45a9-443d-9f57-5a653d5f90d7.jpg";}
   QCOMPARE(PageService::pageName(random,settings),random.value("candidate").toString());}
 }
 // #2288: the same name uploaded twice: the second went out as one-<UUID>.png. The draft row and the page show it as
 // one.png, as History does; the object it was stored as stays where its link points.
 void aTakenNamesSuffixNeverReachesThePage() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("one.png",png('c'));QVERIFY(!first.isEmpty()&&!second.isEmpty());
  const auto stored=f.detail(second).value("candidate").toString();
  QVERIFY2(QRegularExpression("^one-[0-9a-f-]{36}\\.png$").match(stored).hasMatch(),qPrintable(stored));
  const auto row=f.call([&](JsonReply r){f.pages->addToDraft(QStringList{second},r);});
  QCOMPARE(row.value("draft").toObject().value("rows").toArray().first().toObject().value("name").toString(),QString("one.png"));
  QCOMPARE(row.value("rows").toArray().first().toObject().value("uploadedName").toString(),QString("one.png"));
  const auto [error,id]=f.share({{"items",QJsonArray{QJsonObject{{"historyId",second}}}},{"encrypt",QJsonObject{{"enabled",false}}}});QVERIFY2(!error,qPrintable(error.message));
  const auto op=f.wait(id);QCOMPARE(op.stateName(),QString("completed"));const auto page=op.items.first();
  encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(f.provider->file(page.candidate),parsed));
  const auto plain=QByteArray::fromBase64(parsed.base64);QVERIFY(plain.size()>4);const auto meta=qFromBigEndian<quint32>(plain.constData());
  QBuffer bundle;bundle.setData(plain.mid(4+meta));QVERIFY(bundle.open(QIODevice::ReadOnly));encrypt::PageManifest shown;QVERIFY(!encrypt::readPageBundleHead(bundle,bundle.size(),shown));
  // The page shows and downloads it as one.png; the item's own upload is untouched under its stored name and link.
  QCOMPARE(shown.items.first().name,QString("one.png"));
  QCOMPARE(f.provider->file(stored),png('c'));QCOMPARE(f.detail(second).value("candidate").toString(),stored);
 }
 // A plain page is one ordinary upload under a random .html name, never recorded as encrypted, and Keep a local
 // copy never archives it (its items have their own local copies).
 void plainPageUploadsOnceUnderARandomNameAndIsNeverArchived() {
  Fixture f(true);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));QVERIFY(!first.isEmpty()&&!second.isEmpty());
  QStringList archived;for(QDirIterator it(f.dir.filePath("archive"),QDir::Files,QDirIterator::Subdirectories);it.hasNext();)archived.append(it.next());
  const auto before=f.provider->count();
  const auto [error,id]=f.share({{"items",QJsonArray{QJsonObject{{"historyId",first},{"caption","Open Settings."}},QJsonObject{{"historyId",second}}}},{"title","Reset a destination"},{"encrypt",QJsonObject{{"enabled",false}}}});
  QVERIFY2(!error,qPrintable(error.message));
  const auto op=f.wait(id);QCOMPARE(op.stateName(),QString("completed"));QCOMPARE(op.action,QString("page"));QCOMPARE(op.items.size(),1);
  const auto item=op.items.first();
  QCOMPARE(f.provider->count(),before+1);
  QVERIFY2(QRegularExpression("^[A-Za-z0-9]{12}\\.html$").match(item.candidate).hasMatch(),qPrintable(item.candidate));
  QCOMPARE(f.provider->file(item.candidate),read(item.uploadArtifact().path));
  // What went up shows the title, both items in the order chosen, and the caption: read back from the uploaded page
  // (viewer, plain data: u32 meta length, meta, bundle), as a recipient's browser reads it.
  {encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(f.provider->file(item.candidate),parsed));QCOMPARE(int(parsed.form),int(encrypt::PageForm::Plain));
   const auto plain=QByteArray::fromBase64(parsed.base64);QVERIFY(plain.size()>4);const auto meta=qFromBigEndian<quint32>(plain.constData());
   QBuffer bundle;bundle.setData(plain.mid(4+meta));QVERIFY(bundle.open(QIODevice::ReadOnly));encrypt::PageManifest shown;QVERIFY(!encrypt::readPageBundleHead(bundle,bundle.size(),shown));
   QCOMPARE(shown.title,QString("Reset a destination"));QCOMPARE(shown.items.size(),2);
   QCOMPARE(shown.items[0].name,PageService::pageName(f.detail(first),f.settings->snapshot()));QCOMPARE(shown.items[0].caption,QString("Open Settings."));
   QCOMPARE(shown.items[1].name,PageService::pageName(f.detail(second),f.settings->snapshot()));QCOMPARE(shown.items[1].caption,QString());
   QVERIFY(shown.items[0].name!=shown.items[1].name);}
  const auto record=f.detail(item.artifact.id);
  QCOMPARE(record.value("mime").toString(),QString("application/vnd.putgd.page"));QCOMPARE(record.value("name").toString(),QString("Reset a destination"));
  QVERIFY(!record.value("encrypted").toBool());QVERIFY(!record.contains("encrypt"));QVERIFY(!record.value("page").toObject().value("encrypted").toBool());
  QVERIFY(!record.value("page").toObject().contains("file"));
  QVERIFY(item.local.status!="saved");
  QStringList after;for(QDirIterator it(f.dir.filePath("archive"),QDir::Files,QDirIterator::Subdirectories);it.hasNext();)after.append(it.next());
  QCOMPARE(after,archived);
 }
 // An item that changed after Share (same size, other bytes) uploads nothing, and the failure names it.
 void itemChangedAfterShareUploadsNothing() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("clip.png",png('b'));
  QVERIFY(change(f.artifactPath(second)));
  const auto before=f.provider->count();
  const auto [error,id]=f.share({{"items",QJsonArray{QJsonObject{{"historyId",first}},QJsonObject{{"historyId",second}}}}});QVERIFY2(!error,qPrintable(error.message));
  const auto op=f.wait(id);
  QCOMPARE(op.stateName(),QString("failed"));QCOMPARE(op.error.code,QString("page_item_changed"));
  QVERIFY2(op.error.message.contains("Item 2 (clip.png)"),qPrintable(op.error.message));
  const auto recovery=op.error.details.value("recovery").toObject();
  QCOMPARE(recovery.value("reason").toString(),QString("Item 2 (clip.png) changed after you selected Share, so the upload didn't start."));
  QCOMPARE(recovery.value("nextStep").toString(),QString("Select Edit album to fix it."));
  QCOMPARE(op.error.message,recovery.value("reason").toString()+" "+recovery.value("nextStep").toString());
  QCOMPARE(f.provider->count(),before);
 }
 // Retry sends the page that was built, byte for byte, and never builds it again: a source changed since
 // can't change a page that failed to upload.
 void retrySendsTheSamePageBytes() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));const auto before=f.provider->count();
  f.provider->failNext=1;
  const auto [error,id]=f.share({{"items",QJsonArray{QJsonObject{{"historyId",first},{"caption","Step one."}}}}});QVERIFY2(!error,qPrintable(error.message));
  auto op=f.wait(id);QCOMPARE(op.items.first().uploadStatus,QString("failed"));
  const auto built=op.items.first().uploadArtifact();const auto bytes=read(built.path);QVERIFY(!bytes.isEmpty());
  QVERIFY(change(f.artifactPath(first)));
  Error retried;bool done=false;f.operations->retry(id,[&](Error e,QJsonObject){retried=e;done=true;});PUTGD_TRY_VERIFY(done);QVERIFY2(!retried,qPrintable(retried.message));
  op=f.wait(id);QCOMPARE(op.items.first().uploadStatus,QString("uploaded"));
  QCOMPARE(op.items.first().uploadArtifact().id,built.id);QCOMPARE(f.provider->file(op.items.first().candidate),bytes);QCOMPARE(f.provider->count(),before+1);
 }
 // #2406: the page an album sends meets the destination's file rules: one built over its limit isn't sent, and a
 // Retry of a built page the destination no longer takes is refused before any request, with the reason.
 void albumPageMeetsTheDestinationsRules() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));const auto before=f.provider->count();const auto attempts=f.provider->storage.uploads.load();
  f.provider->storage.maximumObjectBytes=1024;
  auto [error,id]=f.share({{"items",QJsonArray{QJsonObject{{"historyId",first},{"caption","Step one."}}}}});QVERIFY2(!error,qPrintable(error.message));
  auto op=f.wait(id);
  QCOMPARE(op.items.first().uploadStatus,QString("failed"));QCOMPARE(op.items.first().error.code,QString("destination_object_too_large"));
  QCOMPARE(f.provider->count(),before);QCOMPARE(f.provider->storage.uploads.load(),attempts);
  // Still over it: Retry is refused before anything is asked of the destination.
  Error retried;bool done=false;f.operations->retry(id,[&](Error e,QJsonObject){retried=e;done=true;});PUTGD_TRY_VERIFY(done);
  QCOMPARE(retried.code,QString("destination_object_too_large"));QVERIFY2(retried.message.startsWith("Retry didn't start. "),qPrintable(retried.message));
  QVERIFY(!retried.details.contains("alternatives"));QCOMPARE(f.provider->storage.uploads.load(),attempts);
  // Once it takes the page, Retry sends the page that was built.
  f.provider->storage.maximumObjectBytes=0;
  done=false;f.operations->retry(id,[&](Error e,QJsonObject){retried=e;done=true;});PUTGD_TRY_VERIFY(done);QVERIFY2(!retried,qPrintable(retried.message));
  op=f.wait(id);QCOMPARE(op.items.first().uploadStatus,QString("uploaded"));QCOMPARE(f.provider->count(),before+1);
 }
 // #2436: an album whose destination answers with a plain http link elsewhere is uploaded but its link isn't given out.
 void albumOnPlainHttpIsNotGivenOut() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));f.provider->linkBase=QStringLiteral("http://files.example.invalid/f/");
  const auto [error,id]=f.share({{"items",QJsonArray{QJsonObject{{"historyId",first},{"caption","Step one."}}}}});QVERIFY2(!error,qPrintable(error.message));
  const auto op=f.wait(id);const auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("uploaded"));QVERIFY(!item.linkAvailable());QVERIFY(item.link().isEmpty());
  QCOMPARE(item.error.code,QString("page_link_insecure"));QVERIFY2(item.error.message.contains("didn't give out this album"),qPrintable(item.error.message));
 }
 // Cleanup can't take a draft's sources, and a pin is not a hold: Retry and Forget key on the source still work.
 void cleanupKeepsTheDraftsSources() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));const auto path=f.artifactPath(first);QVERIFY(QFileInfo::exists(path));
  const auto sourceOperation=f.detail(first).value("operationId").toString();
  auto added=f.call([&](JsonReply r){f.pages->addToDraft({first},r);});QCOMPARE(added.value("added").toInt(),1);
  // Pinned by the time the add is answered: a cleanup that starts right after can't take it.
  QVERIFY(f.operations->pinnedSources().contains(sourceOperation));
  QVERIFY(!f.call([&](JsonReply r){f.operations->cleanup(r);}).contains("error"));
  QVERIFY(QFileInfo::exists(path));
  QVERIFY(f.operations->holdOperation(sourceOperation));f.operations->releaseOperation(sourceOperation);
  QCOMPARE(f.call([&](JsonReply r){f.operations->retry(sourceOperation,r);}).value("error").toString(),QString());
  (void)f.wait(sourceOperation);
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("discard",{},r);}).contains("error"));
  PUTGD_TRY_VERIFY(!f.operations->pinnedSources().contains(sourceOperation));
  QVERIFY(!f.call([&](JsonReply r){f.operations->cleanup(r);}).contains("error"));
  QVERIFY(!QFileInfo::exists(path));
 }
 // A source pinned while a cleanup pass is already running (a draft add, a page's share) is still skipped: the pass
 // reads the pins as it reaches each folder, not only as it starts.
 void aPinTakenDuringCleanupKeepsTheSource() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));const auto path=f.artifactPath(first);QVERIFY(QFileInfo::exists(path));
  const auto sourceOperation=f.detail(first).value("operationId").toString();
  std::atomic_bool visited{false};
  f.operations->setCleanupVisitForTesting([&](const QString& name){if(name==sourceOperation){f.operations->pinSources({sourceOperation});visited=true;}});
  QVERIFY(!f.call([&](JsonReply r){f.operations->cleanup(r);}).contains("error"));
  QVERIFY(visited.load());QVERIFY(QFileInfo::exists(path));
  f.operations->setCleanupVisitForTesting({});f.operations->unpinSources({sourceOperation});
 }
 // #2179 Sol P6: a draft change that lands while a cleanup pass is already running, between the pass reaching the
 // source's folder and its removal, keeps the source: the draft holds cleanup off from before it is written until its
 // pins are taken, so the pass never removes what the draft is about to pin.
 void aDraftSavedDuringCleanupKeepsItsSource() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));const auto path=f.artifactPath(first);QVERIFY(QFileInfo::exists(path));
  const auto sourceOperation=f.detail(first).value("operationId").toString();
  const auto revision=f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("revision").toDouble();
  std::atomic_bool changed{false};bool answered=false;Error saved;
  // The draft's pin lookup waits until this cleanup pass is over, so the pass meets a draft whose pins aren't taken.
  // The worker owns its share of the flag: a failed check that leaves the test early never leaves it reading freed memory.
  const auto released=std::make_shared<std::atomic_bool>(false);
  f.pages->setRepinGateForTesting([released](Error&){for(int i=0;i<2000&&!released->load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));});
  auto release=qScopeGuard([&]{released->store(true);f.pages->setRepinGateForTesting({});});
  f.operations->setCleanupVisitForTesting([&](const QString& name){
   if(name!=sourceOperation||changed.exchange(true))return;
   // On the resident's own thread, as a person's edit or History's add would arrive, while this pass waits.
   QMetaObject::invokeMethod(f.pages.get(),[&]{f.pages->draft("set",{{"draft",QJsonObject{{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",revision}},[&](Error e,QJsonObject){saved=e;answered=true;});},Qt::BlockingQueuedConnection);
  });
  QVERIFY(!f.call([&](JsonReply r){f.operations->cleanup(r);}).contains("error"));
  QVERIFY(changed.load());QVERIFY(!answered);QVERIFY(QFileInfo::exists(path));
  released->store(true);
  // The draft's answer comes once its sources are pinned.
  PUTGD_TRY_VERIFY(answered);QVERIFY2(!saved,qPrintable(saved.message));
  QVERIFY(f.operations->pinnedSources().contains(sourceOperation));
  f.operations->setCleanupVisitForTesting({});
 }
 // #2179 cubic, Sol S1: a draft change whose pin lookup fails (History couldn't be read) never releases the pins the
 // saved draft still needs, and protects a source it adds that was never pinned: cleanup removes nothing until a
 // lookup succeeds. The lookup is retried on its own, so cleanup comes back without another change to the draft.
 // Otherwise cleanup deletes the only copy of an item the draft holds.
 void aFailedPinLookupKeepsTheDraftsSources() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),added=f.upload("two.png",png('b')),other=f.upload("three.png",png('c'));
  const auto path=f.artifactPath(first),addedPath=f.artifactPath(added),otherPath=f.artifactPath(other);
  for(const auto& p:{path,addedPath,otherPath})QVERIFY(QFileInfo::exists(p));
  const auto sourceOperation=f.detail(first).value("operationId").toString(),addedOperation=f.detail(added).value("operationId").toString();
  const auto set=[&](const QJsonObject& draft){const auto revision=f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("revision").toDouble();
   return f.call([&](JsonReply r){f.pages->draft("set",{{"draft",draft},{"revision",revision}},r);});};
  QVERIFY(!set({{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}).contains("error"));QVERIFY(f.operations->pinnedSources().contains(sourceOperation));
  f.pages->setRepinGateForTesting([](Error& e){e={"history_io","Synthetic read failure",{}};});
  auto ungate=qScopeGuard([&]{f.pages->setRepinGateForTesting({});});
  // The change adds an item whose source was never pinned; its lookup fails.
  QVERIFY(!set({{"title","Still here"},{"rows",QJsonArray{QJsonObject{{"historyId",first}},QJsonObject{{"historyId",added}}}}}).contains("error"));
  QVERIFY(f.operations->pinnedSources().contains(sourceOperation));QVERIFY(!f.operations->pinnedSources().contains(addedOperation));
  QVERIFY(!f.call([&](JsonReply r){f.operations->cleanup(r);}).contains("error"));
  QVERIFY(QFileInfo::exists(path));QVERIFY(QFileInfo::exists(addedPath));
  // History reads again: with no other change to the draft, the retried lookup pins both sources and cleanup runs,
  // taking only the item the draft doesn't hold.
  f.pages->setRepinGateForTesting({});
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(f.operations->pinnedSources().contains(addedOperation),15000);
  QVERIFY(f.operations->pinnedSources().contains(sourceOperation));
  QVERIFY(!f.call([&](JsonReply r){f.operations->cleanup(r);}).contains("error"));
  QVERIFY(QFileInfo::exists(path));QVERIFY(QFileInfo::exists(addedPath));QVERIFY(!QFileInfo::exists(otherPath));
 }
 // #2179 round 6: Share and Discard of the draft name the revision the person saw (expectRevision). When another
 // writer moved the draft on, both are refused and nothing is shared or emptied; a caller that names none keeps the old
 // behaviour. Otherwise a page holds, or a discard throws away, content nobody looked at.
 void shareAndDiscardOfAMovedDraftAreRefused() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  const auto seen=get().value("revision").toDouble();
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Seen"},{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",seen}},r);}).contains("error"));
  const auto saw=get().value("revision").toDouble();
  // Another writer moves it on.
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Theirs"},{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",saw}},r);}).contains("error"));
  const auto before=f.provider->count();
  const auto [error,id]=f.share({{"fromDraft",true},{"expectRevision",saw}});
  QCOMPARE(error.code,QString("page_draft_conflict"));QVERIFY(id.isEmpty());QCOMPARE(f.provider->count(),before);
  QCOMPARE(f.call([&](JsonReply r){f.pages->draft("discard",{{"expectRevision",saw}},r);}).value("error").toString(),QString("page_draft_conflict"));
  QCOMPARE(get().value("draft").toObject().value("title").toString(),QString("Theirs"));
  // At the revision it now is, Discard empties it; and one that names no revision still empties whatever is there.
  const auto now=get().value("revision").toDouble();
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("discard",{{"expectRevision",now}},r);}).contains("error"));
  QVERIFY(get().value("draft").toObject().value("rows").toArray().isEmpty());
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Again"}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("discard",{},r);}).contains("error"));
  QCOMPARE(get().value("draft").toObject().value("title").toString(),QString());
 }
 // #2179 round 6: every row of the draft has a rowId of the resident's own, kept through a set, a reorder and a restart
 // (an old draft on disk gets them once, and keeps them); two rows of one History item have two. Otherwise the window
 // puts a caption on, or moves, the wrong row.
 void rowIdsAreTheResidentsAndStay() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  const auto ids=[](const QJsonObject& answer){QStringList out;for(const auto& r:answer.value("draft").toObject().value("rows").toArray())out<<r.toObject().value("rowId").toString();return out;};
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",QJsonArray{QJsonObject{{"historyId",first}},QJsonObject{{"historyId",second}},QJsonObject{{"historyId",first}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  auto answer=get();const auto made=ids(answer);
  QCOMPARE(made.size(),3);for(const auto& id:made)QVERIFY(!id.isEmpty());QCOMPARE(QSet<QString>(made.cbegin(),made.cend()).size(),3);
  // Reordered by the window, which sends the rows back with their rowIds: each keeps its own.
  auto rows=answer.value("draft").toObject().value("rows").toArray();const auto last=rows.takeAt(2);rows.insert(0,last);
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",rows}}},{"revision",answer.value("revision").toDouble()}},r);}).contains("error"));
  QCOMPARE(ids(get()),QStringList({made[2],made[0],made[1]}));
  // A row sent with a rowId another row of the draft already has gets a new one.
  rows=get().value("draft").toObject().value("rows").toArray();auto copy=rows[0].toObject();rows.append(copy);
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",rows}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  const auto four=ids(get());QCOMPARE(four.mid(0,3),QStringList({made[2],made[0],made[1]}));QVERIFY(!made.contains(four[3])&&!four[3].isEmpty());
  // After a restart, the same rowIds.
  f.pages.reset();f.pages=std::make_unique<PageService>(*f.operations);
  QCOMPARE(ids(get()),four);
  // A draft saved before rows had rowIds gets them when read, and keeps them across the next restart.
  f.pages.reset();
  {const auto path=QFileInfo(f.operations->databasePath()).absolutePath()+"/page-draft.json";QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));auto saved=QJsonDocument::fromJson(file.readAll()).object();file.close();
   auto draft=saved.value("draft").toObject();auto plain=draft.value("rows").toArray();for(qsizetype i=0;i<plain.size();++i){auto r=plain[i].toObject();r.remove("rowId");plain[i]=r;}draft["rows"]=plain;saved["draft"]=draft;
   QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(saved).toJson());}
  f.pages=std::make_unique<PageService>(*f.operations);const auto stamped=ids(get());
  QCOMPARE(stamped.size(),4);for(const auto& id:stamped)QVERIFY(!id.isEmpty());
  f.pages.reset();f.pages=std::make_unique<PageService>(*f.operations);QCOMPARE(ids(get()),stamped);
 }
 // #2179 Sol S25: the resident owns row identity. A rowId sent for a row whose source changed (another item, or the same
 // item's other bytes), one the draft no longer holds, or one a removed row had never stays: the row gets a new one,
 // never given out before, across a restart too. Otherwise an agent moves a row's caption (or its removal) to another item.
 void rowIdsAreNeverMovedOrReused() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  const auto ids=[](const QJsonObject& answer){QStringList out;for(const auto& r:answer.value("draft").toObject().value("rows").toArray())out<<r.toObject().value("rowId").toString();return out;};
  const auto set=[&](const QJsonArray& rows){return f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",rows}}},{"revision",get().value("revision").toDouble()}},r);});};
  QSet<QString> seen;
  QVERIFY(!set({QJsonObject{{"historyId",first}},QJsonObject{{"historyId",second}}}).contains("error"));const auto ab=ids(get());for(const auto& id:ab)seen.insert(id);
  // An agent swaps the two rows' sources under their rowIds: both get new ones.
  QVERIFY(!set({QJsonObject{{"rowId",ab[0]},{"historyId",second}},QJsonObject{{"rowId",ab[1]},{"historyId",first}}}).contains("error"));
  const auto cd=ids(get());QCOMPARE(cd.size(),2);for(const auto& id:cd){QVERIFY2(!seen.contains(id),qPrintable(id));seen.insert(id);}
  // The same History item with other bytes (its covered copy, say) under a row's rowId: a new one.
  const auto sha=[](char c){return QString(64,c);};
  QVERIFY(!set({QJsonObject{{"rowId",cd[0]},{"historyId",second},{"sha256",sha('1')}},QJsonObject{{"rowId",cd[1]},{"historyId",first}}}).contains("error"));
  const auto bytes=ids(get());QVERIFY2(!seen.contains(bytes[0]),qPrintable(bytes[0]));QCOMPARE(bytes[1],cd[1]);seen.insert(bytes[0]);
  QVERIFY(!set({QJsonObject{{"rowId",bytes[0]},{"historyId",second},{"sha256",sha('2')}},QJsonObject{{"rowId",cd[1]},{"historyId",first}}}).contains("error"));
  const auto again=ids(get());QVERIFY2(!seen.contains(again[0]),qPrintable(again[0]));seen.insert(again[0]);
  const QStringList cd2{again[0],cd[1]};
  // A row removed, then a row sent under its rowId: a new one.
  QVERIFY(!set({QJsonObject{{"rowId",cd2[0]},{"historyId",second},{"sha256",sha('2')}}}).contains("error"));QCOMPARE(ids(get()),QStringList{cd2[0]});
  QVERIFY(!set({QJsonObject{{"rowId",cd2[0]},{"historyId",second},{"sha256",sha('2')}},QJsonObject{{"rowId",cd2[1]},{"historyId",first}}}).contains("error"));
  const auto back=ids(get());QCOMPARE(back[0],cd2[0]);QVERIFY(!seen.contains(back[1]));seen.insert(back[1]);
  // After a restart, a new row's rowId is still one never given out.
  f.pages.reset();f.pages=std::make_unique<PageService>(*f.operations);
  auto rows=get().value("draft").toObject().value("rows").toArray();rows.append(QJsonObject{{"historyId",first}});
  QVERIFY(!set(rows).contains("error"));const auto after=ids(get());QCOMPARE(after.mid(0,2),back);QVERIFY2(!seen.contains(after[2]),qPrintable(after[2]));
 }
// #2179 Sol S35 (round 9): Edit page gives every row a new rowId. page.inspect names none, and a set carrying the page's
 // old rowIds (as an older window or an agent would send them) gets new ones: the draft keeps only rowIds it holds now.
 void editPageGivesEveryRowANewRowId() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  const auto rowIds=[&]{QStringList out;for(const auto& r:get().value("draft").toObject().value("rows").toArray())out<<r.toObject().value("rowId").toString();return out;};
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",QJsonArray{QJsonObject{{"historyId",first}},QJsonObject{{"historyId",second}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  const auto shared=rowIds();
  const auto [error,id]=f.share({{"fromDraft",true}});QVERIFY2(!error,qPrintable(error.message));
  const auto page=f.wait(id).items.first().artifact.id;
  QJsonArray rows;int at=0;
  for(const auto& v:f.call([&](JsonReply r){f.pages->inspect(page,r);}).value("items").toArray()){const auto item=v.toObject();QVERIFY(!item.contains("rowId"));
   rows.append(QJsonObject{{"rowId",shared.value(at++)},{"historyId",item.value("historyId")},{"caption",item.value("caption")},{"name",item.value("name")},{"type",item.value("type")},{"bytes",item.value("size")},{"sha256",item.value("sha256")},{"pageSource",page}});}
  QCOMPARE(rows.size(),2);
  for(const auto* kind:{"edit","editAsNew"}){
   QVERIFY(!f.call([&](JsonReply r){f.pages->draft("discard",{},r);}).contains("error"));
   QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",rows},{"fromPage",page},{"editKind",kind}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
   const auto now=rowIds();QCOMPARE(now.size(),2);QVERIFY(now[0]!=now[1]);for(const auto& id:now)QVERIFY2(!id.isEmpty()&&!shared.contains(id),qPrintable(id));
  }
 }
 // #2179 Sol S32, S35: a rowId that left the draft never comes back. After Edit page, a remove, History adding the item
 // again and a restart, a set carrying a rowId the draft doesn't hold now (with a caption still waiting for it, as a
 // stale window's save would) gets a new rowId, and that caption never lands on the row of the same item the draft holds.
 void aRemovedRowIdNeverComesBack() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  const auto rowsNow=[&]{return get().value("draft").toObject().value("rows").toArray();};
  const auto ids=[&]{QStringList out;for(const auto& r:rowsNow())out<<r.toObject().value("rowId").toString();return out;};
  const auto set=[&](const QJsonArray& list){return f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",list}}},{"revision",get().value("revision").toDouble()}},r);});};
  QSet<QString> seen;
  QVERIFY(!set({QJsonObject{{"historyId",first}},QJsonObject{{"historyId",second}}}).contains("error"));for(const auto& id:ids())seen.insert(id);
  const auto [error,id]=f.share({{"fromDraft",true}});QVERIFY2(!error,qPrintable(error.message));
  const auto page=f.wait(id).items.first().artifact.id;
  // Edit page: the page's rows, new rowIds.
  QJsonArray rows;for(const auto& v:f.call([&](JsonReply r){f.pages->inspect(page,r);}).value("items").toArray()){const auto item=v.toObject();
   rows.append(QJsonObject{{"historyId",item.value("historyId")},{"caption",item.value("caption")},{"name",item.value("name")},{"type",item.value("type")},{"bytes",item.value("size")},{"sha256",item.value("sha256")},{"pageSource",page}});}
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",rows},{"fromPage",page},{"editKind","edit"}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  const auto edited=ids();QCOMPARE(edited.size(),2);for(const auto& id:edited){QVERIFY(!seen.contains(id));seen.insert(id);}
  const auto e0=rowsNow()[0].toObject();auto e1=rowsNow()[1].toObject();
  // The second row removed; History adds its item again: a new row with a new rowId.
  QVERIFY(!set({e0}).contains("error"));QCOMPARE(ids(),QStringList{edited[0]});
  QVERIFY(!f.call([&](JsonReply r){f.pages->addToDraft({second},r);}).contains("error"));
  const auto added=rowsNow()[1].toObject();QVERIFY(!seen.contains(added.value("rowId").toString()));seen.insert(added.value("rowId").toString());
  QCOMPARE(PageService::rowSource(added),PageService::rowSource(QJsonObject{{"historyId",second},{"sha256",added.value("sha256")}}));
  // A save still carrying the removed row's rowId and a caption waiting for it.
  e1["caption"]="pending";
  QVERIFY(!set({e0,added,e1}).contains("error"));
  auto now=rowsNow();QCOMPARE(now.size(),3);
  QCOMPARE(now[0].toObject().value("rowId").toString(),edited[0]);
  QCOMPARE(now[1].toObject().value("rowId").toString(),added.value("rowId").toString());QCOMPARE(now[1].toObject().value("caption").toString(),QString());
  const auto fresh=now[2].toObject().value("rowId").toString();QVERIFY2(!seen.contains(fresh),qPrintable(fresh));seen.insert(fresh);
  QCOMPARE(now[2].toObject().value("caption").toString(),QString("pending"));
  // Across a restart too: neither rowId that left the draft comes back.
  QVERIFY(!set({e0,added}).contains("error"));
  f.pages.reset();f.pages=std::make_unique<PageService>(*f.operations);
  auto again=now[2].toObject();QVERIFY(!set({e0,added,e1,again}).contains("error"));
  now=rowsNow();QCOMPARE(now.size(),4);
  for(const auto i:{2,3}){const auto rowId=now[i].toObject().value("rowId").toString();QVERIFY2(!seen.contains(rowId),qPrintable(rowId));seen.insert(rowId);}
  QCOMPARE(now[1].toObject().value("caption").toString(),QString());
 }
 // #2179 round 9: nothing in the draft's file grows with the number of changes (round 8 kept every rowId that ever left
 // the draft). Sets that each give the row a new rowId: only digits grow (the revision's, the counter's and the rowId's),
 // where a record of every rowId gone would add about 6 bytes a set. Pull requests run 20 sets, enough for such a record
 // to pass the limit; the nightly entries run PUTGD_DRAFT_SETS=1000 and 10000.
 void theDraftFileStaysSmall() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));
  const auto path=QFileInfo(f.operations->databasePath()).absolutePath()+"/page-draft.json";
  auto revision=qint64(f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("revision").toDouble());
  const QJsonObject draft{{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}};
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",draft},{"revision",double(revision++)}},r);}).contains("error"));
  const auto before=QFileInfo(path).size();QVERIFY(before>0);
  // In batches, each set based on the revision the one before it commits (a set's answer may then be a conflict).
  const int sets=qEnvironmentVariableIsSet("PUTGD_DRAFT_SETS")?qEnvironmentVariableIntValue("PUTGD_DRAFT_SETS"):20;QVERIFY(sets>=1);
  int answered=0;QStringList failures;
  for(int sent=0;sent<sets;sent+=100){
   const int count=std::min(100,sets-sent),target=answered+count;
   for(int i=0;i<count;++i)f.pages->draft("set",{{"draft",draft},{"revision",double(revision++)}},[&](Error e,QJsonObject){++answered;if(e&&e.code!="page_draft_conflict")failures<<e.code;});
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(answered==target,60000);
  }
  QVERIFY2(failures.isEmpty(),qPrintable(failures.join(',')));
  const auto answer=f.call([&](JsonReply r){f.pages->draft("get",{},r);});QCOMPARE(qint64(answer.value("revision").toDouble()),revision);
  QVERIFY2(QFileInfo(path).size()<=before+16,qPrintable(QStringLiteral("%1 bytes after %2 sets, %3 before").arg(QFileInfo(path).size()).arg(sets).arg(before)));
 }
 // #2179 Sol S33, S36 (round 9): a share is admitted only if the draft is still the one it checked (compare-and-swap at
 // admission), and nothing holds the draft meanwhile. While the share's item lookup is held, a set, an add and a discard
 // are each answered at once; when the lookup finishes, nothing is shared and the caller hears page_draft_conflict. A
 // second Share of the revision being shared is refused (P15).
 // #2179 CodeRabbit: Share names the destination as the window showed it (its fingerprint). One changed before admission
 // (another workspace or bucket) is refused like a changed draft, never sent there; unchanged, the share goes ahead.
 void aShareToAChangedDestinationIsRefused() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  const auto fingerprintOf=[&]{for(const auto& v:get().value("destinations").toArray())if(v.toObject().value("profileId")=="test")return v.toObject().value("fingerprint").toString();return QString();};
  const auto shown=fingerprintOf();QVERIFY(!shown.isEmpty());
  const auto entered=std::make_shared<std::atomic_bool>(false);const auto released=std::make_shared<std::atomic_bool>(false);
  f.pages->setAdmissionGateForTesting([entered,released]{entered->store(true);for(int i=0;i<2000&&!released->load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));});
  auto ungate=qScopeGuard([&]{released->store(true);f.pages->setAdmissionGateForTesting({});});
  const auto before=f.provider->count();
  Error shareError;QString operation;bool done=false;
  f.pages->share({{"fromDraft",true},{"expectRevision",get().value("revision").toDouble()},{"profileId","test"},{"destinationFingerprint",shown}},[&](Error e,QJsonObject r){shareError=e;operation=r.value("operationId").toString();done=true;});
  PUTGD_TRY_VERIFY(entered->load());
  // The destination is edited while the items are checked.
  {auto doc=f.settings->document();auto profiles=doc.value("profiles").toArray();auto profile=profiles[0].toObject();profile["settings"]=QJsonObject{{"workspace","another-workspace"}};profiles[0]=profile;doc["profiles"]=profiles;
   QVERIFY(f.settings->save(doc,f.settings->revision()));}
  QVERIFY(fingerprintOf()!=shown);
  released->store(true);
  PUTGD_TRY_VERIFY(done);QCOMPARE(shareError.code,QString("page_draft_conflict"));QVERIFY(operation.isEmpty());
  PUTGD_COMPARE_STEADY(f.provider->count(),before,300);QCOMPARE(f.operations->diagnostics()["activeOperations"].toInt(),0);
  f.pages->setAdmissionGateForTesting({});
  const auto [error,id]=f.share({{"fromDraft",true},{"expectRevision",get().value("revision").toDouble()},{"profileId","test"},{"destinationFingerprint",fingerprintOf()}});
  QVERIFY2(!error,qPrintable(error.message));QCOMPARE(f.wait(id).stateName(),QString("completed"));
  // An edit that also leaves the destination's check stale (the new workspace isn't tested yet) is still a changed
  // destination, never page_check_required (Sol CR-08).
  f.operations->setEncryptHooks([](const QString&,const QJsonObject& profile){return QJsonObject{{"state",profile.value("settings").toObject().value("workspace")=="another-workspace"?"passed":"changed"}};},[](const QString&,const QJsonObject&){return QString();});
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  const auto seen=fingerprintOf();const auto held=std::make_shared<std::atomic_bool>(false);const auto freed=std::make_shared<std::atomic_bool>(false);
  f.pages->setAdmissionGateForTesting([held,freed]{held->store(true);for(int i=0;i<2000&&!freed->load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));});
  auto unheld=qScopeGuard([&]{freed->store(true);f.pages->setAdmissionGateForTesting({});});
  const auto count=f.provider->count();done=false;shareError={};
  f.pages->share({{"fromDraft",true},{"expectRevision",get().value("revision").toDouble()},{"profileId","test"},{"destinationFingerprint",seen}},[&](Error e,QJsonObject){shareError=e;done=true;});
  PUTGD_TRY_VERIFY(held->load());
  {auto doc=f.settings->document();auto profiles=doc.value("profiles").toArray();auto profile=profiles[0].toObject();profile["settings"]=QJsonObject{{"workspace","untested-workspace"}};profiles[0]=profile;doc["profiles"]=profiles;
   QVERIFY(f.settings->save(doc,f.settings->revision()));}
  freed->store(true);
  PUTGD_TRY_VERIFY(done);QCOMPARE(shareError.code,QString("page_draft_conflict"));
  PUTGD_COMPARE_STEADY(f.provider->count(),count,300);
 }
 void aDraftChangedDuringAdmissionIsNeverShared() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Checked"},{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  const auto revision=get().value("revision").toDouble();
  const auto entered=std::make_shared<std::atomic_bool>(false),released=std::make_shared<std::atomic_bool>(false);
  f.pages->setAdmissionGateForTesting([entered,released]{entered->store(true);for(int i=0;i<2000&&!released->load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));});
  auto ungate=qScopeGuard([&]{released->store(true);f.pages->setAdmissionGateForTesting({});});
  const auto before=f.provider->count();
  Error shareError;QString operation;bool done=false;
  f.pages->share({{"fromDraft",true},{"expectRevision",revision}},[&](Error e,QJsonObject r){shareError=e;operation=r.value("operationId").toString();done=true;});
  PUTGD_TRY_VERIFY(entered->load());
  QCOMPARE(f.share({{"fromDraft",true},{"expectRevision",revision}}).first.code,QString("operation_busy"));
  // Each change answers while the lookup is still held.
  auto changed=f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Changed"},{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",revision}},r);});
  QVERIFY(changed.contains("revision"));QVERIFY(!done);
  QVERIFY(f.call([&](JsonReply r){f.pages->addToDraft({second},r);}).value("added").toInt()==1);QVERIFY(!done);
  QVERIFY(f.call([&](JsonReply r){f.pages->draft("discard",{{"expectRevision",get().value("revision").toDouble()}},r);}).contains("revision"));QVERIFY(!done);
  released->store(true);
  PUTGD_TRY_VERIFY(done);QCOMPARE(shareError.code,QString("page_draft_conflict"));QVERIFY(operation.isEmpty());
  PUTGD_COMPARE_STEADY(f.provider->count(),before,300);
  QCOMPARE(f.operations->diagnostics()["activeOperations"].toInt(),0);
  QVERIFY(get().value("draft").toObject().value("rows").toArray().isEmpty());
 }
 // #2179 Sol S36 (round 9): a share whose item lookup stalls (a source on a dead mount) blocks nothing: the draft takes
 // changes, and a Share of the changed draft goes ahead and is shared. The stalled one, when it returns, shares nothing.
 void aStalledShareNeverHoldsTheDraft() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Stalled"},{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  // Only the first lookup stalls.
  const auto entries=std::make_shared<std::atomic_int>(0);const auto released=std::make_shared<std::atomic_bool>(false);
  f.pages->setAdmissionGateForTesting([entries,released]{if(entries->fetch_add(1)>0)return;for(int i=0;i<2000&&!released->load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));});
  auto ungate=qScopeGuard([&]{released->store(true);f.pages->setAdmissionGateForTesting({});});
  Error stalledError;bool stalledDone=false;
  f.pages->share({{"fromDraft",true},{"expectRevision",get().value("revision").toDouble()}},[&](Error e,QJsonObject){stalledError=e;stalledDone=true;});
  PUTGD_TRY_VERIFY(entries->load()==1);
  QVERIFY(f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Went"},{"rows",QJsonArray{QJsonObject{{"historyId",first}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("revision"));
  QVERIFY(f.call([&](JsonReply r){f.pages->addToDraft({second},r);}).value("added").toInt()==1);
  const auto [error,id]=f.share({{"fromDraft",true},{"expectRevision",get().value("revision").toDouble()}});QVERIFY2(!error,qPrintable(error.message));
  QVERIFY(!stalledDone);
  const auto op=f.wait(id);QCOMPARE(op.stateName(),QString("completed"));
  QCOMPARE(op.items.first().page.value("manifest").toObject().value("title").toString(),QString("Went"));
  const auto count=f.provider->count();
  released->store(true);PUTGD_TRY_VERIFY(stalledDone);QCOMPARE(stalledError.code,QString("page_draft_conflict"));
  PUTGD_COMPARE_STEADY(f.provider->count(),count,300);
 }
 // #2179 round 9: once admitted, a share is an immutable snapshot of the draft it checked: the rows (rowId, source,
 // caption, order), the title, the destination and Encrypt. Changes to the draft while the page builds and uploads
 // change the draft only; the page that goes up, and the draft it keeps for Edit page, are the snapshot.
 void aSharedPageIsTheAdmittedSnapshot() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b')),third=f.upload("three.png",png('c'));
  const auto get=[&]{return f.call([&](JsonReply r){f.pages->draft("get",{},r);});};
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Snapshot"},{"encrypt",false},{"rows",QJsonArray{QJsonObject{{"historyId",first},{"caption","one"}},QJsonObject{{"historyId",second},{"caption","two"}}}}}},{"revision",get().value("revision").toDouble()}},r);}).contains("error"));
  const auto admitted=get();const auto snapshot=admitted.value("draft").toObject();
  f.provider->hold=true;auto unhold=qScopeGuard([&]{f.provider->hold=false;});
  const auto before=f.provider->count();
  const auto [error,id]=f.share({{"fromDraft",true},{"expectRevision",admitted.value("revision").toDouble()}});QVERIFY2(!error,qPrintable(error.message));
  // While it builds: another order, other captions and title, Encrypt on, another destination.
  auto rows=snapshot.value("rows").toArray();const auto moved=rows.takeAt(0);rows.append(moved);
  for(qsizetype i=0;i<rows.size();++i){auto r=rows[i].toObject();r["caption"]="later";rows[i]=r;}
  QVERIFY(f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"title","Later"},{"encrypt",true},{"profileId","elsewhere"},{"rows",rows}}},{"revision",get().value("revision").toDouble()}},r);}).contains("revision"));
  // While it uploads: an item added, then the draft discarded.
  PUTGD_TRY_VERIFY(f.provider->uploading.load()==1);
  QVERIFY(f.call([&](JsonReply r){f.pages->addToDraft({third},r);}).value("added").toInt()==1);
  QVERIFY(f.call([&](JsonReply r){f.pages->draft("discard",{},r);}).contains("revision"));
  f.provider->hold=false;
  const auto op=f.wait(id);QCOMPARE(op.stateName(),QString("completed"));QCOMPARE(f.provider->count(),before+1);
  const auto item=op.items.first();
  // What went up: the snapshot's title, items, order and captions, plain (Encrypt was off).
  {encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(f.provider->file(item.candidate),parsed));QCOMPARE(int(parsed.form),int(encrypt::PageForm::Plain));
   const auto plain=QByteArray::fromBase64(parsed.base64);QVERIFY(plain.size()>4);const auto meta=qFromBigEndian<quint32>(plain.constData());
   QBuffer bundle;bundle.setData(plain.mid(4+meta));QVERIFY(bundle.open(QIODevice::ReadOnly));encrypt::PageManifest shown;QVERIFY(!encrypt::readPageBundleHead(bundle,bundle.size(),shown));
   QCOMPARE(shown.title,QString("Snapshot"));QCOMPARE(shown.items.size(),2);
   QCOMPARE(shown.items[0].name,PageService::pageName(f.detail(first),f.settings->snapshot()));QCOMPARE(shown.items[0].caption,QString("one"));
   QCOMPARE(shown.items[1].name,PageService::pageName(f.detail(second),f.settings->snapshot()));QCOMPARE(shown.items[1].caption,QString("two"));}
  // The draft kept with the page is the snapshot, rowIds and all, and it went to the snapshot's destination.
  QCOMPARE(item.page.value("draft").toObject(),snapshot);
  QCOMPARE(op.destination.profileId,f.operations->defaultProfileId());
  // The draft is what the changes made of it (discarded), not cleared by the share.
  QVERIFY(get().value("draft").toObject().value("rows").toArray().isEmpty());
 }
  // A draft change is answered with what it committed, never with the other writer's draft under this caller's name
 // (which a window would then share), and never as a conflict once it was saved (#2279).
 void aDraftAnswerIsTheDraftItCommitted() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));
  const auto revision=f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("revision").toDouble();
  const QJsonObject mine{{"title","Mine"},{"rows",QJsonArray{QJsonObject{{"historyId",first},{"caption","reviewed"}}}}};
  const QJsonObject theirs{{"title","Theirs"},{"rows",QJsonArray{QJsonObject{{"historyId",first},{"caption","not reviewed"}}}}};
  Error mineError,theirsError;QJsonObject mineAnswer;bool mineDone=false,theirsDone=false;
  // Both before either is answered: the second is based on the revision the first committed.
  f.pages->draft("set",{{"draft",mine},{"revision",revision}},[&](Error e,QJsonObject r){mineError=e;mineAnswer=r;mineDone=true;});
  f.pages->draft("set",{{"draft",theirs},{"revision",revision+1}},[&](Error e,QJsonObject){theirsError=e;theirsDone=true;});
  PUTGD_TRY_VERIFY(mineDone&&theirsDone);
  QVERIFY2(!theirsError,qPrintable(theirsError.message));QVERIFY2(!mineError,qPrintable(mineError.message));
  QCOMPARE(mineAnswer.value("revision").toDouble(),revision+1);
  QCOMPARE(mineAnswer.value("draft").toObject().value("title").toString(),QString("Mine"));
 }
 // #2279: an add is committed once its draft is saved. When another writer moves the draft between that save and the
 // add's pins, the add still answers success with its own revision and the draft it made. A caller that retries on a
 // conflict, as callers were told to, never puts an item on the draft twice: there is no conflict to retry.
 void aCommittedAddAnswersItsOwnDraft() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),second=f.upload("two.png",png('b'));
  const auto firstOperation=f.detail(first).value("operationId").toString(),secondOperation=f.detail(second).value("operationId").toString();
  const auto start=f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("revision").toDouble();
  // Only the first pin lookup (the first add's, after its draft is saved) waits; the other writer's goes through.
  const auto entries=std::make_shared<std::atomic_int>(0);const auto released=std::make_shared<std::atomic_bool>(false);
  f.pages->setRepinGateForTesting([entries,released](Error&){if(entries->fetch_add(1)>0)return;for(int i=0;i<2000&&!released->load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));});
  auto ungate=qScopeGuard([&]{released->store(true);f.pages->setRepinGateForTesting({});});
  // The caller retries the add on page_draft_conflict, as the old answer asked.
  int attempts=0;bool done=false;Error mineError;QJsonObject mineAnswer;
  std::function<void()> add=[&]{++attempts;f.pages->addToDraft({first},[&](Error e,QJsonObject r){if(e.code=="page_draft_conflict"&&attempts<2){add();return;}mineError=e;mineAnswer=r;done=true;});};
  add();
  PUTGD_TRY_VERIFY(entries->load()==1);QVERIFY(!done);
  // Saved before it is answered: the other writer's add goes on top of it.
  auto theirs=f.call([&](JsonReply r){f.pages->addToDraft({second},r);});
  QCOMPARE(theirs.value("added").toInt(),1);QCOMPARE(theirs.value("revision").toDouble(),start+2);
  released->store(true);PUTGD_TRY_VERIFY(done);
  QVERIFY2(!mineError,qPrintable(mineError.message));QCOMPARE(attempts,1);
  QCOMPARE(mineAnswer.value("added").toInt(),1);QCOMPARE(mineAnswer.value("revision").toDouble(),start+1);
  const auto mineRows=mineAnswer.value("draft").toObject().value("rows").toArray();
  QCOMPARE(mineRows.size(),1);QCOMPARE(mineRows.first().toObject().value("historyId").toString(),first);
  QCOMPARE(mineAnswer.value("rows").toArray().size(),1);
  // The draft holds each item exactly once, and both sources stay pinned.
  const auto now=f.call([&](JsonReply r){f.pages->draft("get",{},r);});QCOMPARE(now.value("revision").toDouble(),start+2);
  QStringList held;for(const auto& row:now.value("draft").toObject().value("rows").toArray())held<<row.toObject().value("historyId").toString();
  QCOMPARE(held,(QStringList{first,second}));
  QVERIFY(f.operations->pinnedSources().contains(firstOperation));QVERIFY(f.operations->pinnedSources().contains(secondOperation));
 }
 // #2280 Sol: cleanup is held only until a change's pins are taken, never while its answer is built. That answer reads
 // files and can stall (a dead mount); cleanup of every other operation goes on meanwhile, and the added item's source,
 // pinned before the hold ended, survives it. Otherwise one stalled answer stops cleanup of everything, indefinitely.
 void aStalledAnswerNeverHoldsCleanup() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a')),other=f.upload("two.png",png('b'));
  const auto path=f.artifactPath(first),otherPath=f.artifactPath(other);QVERIFY(QFileInfo::exists(path));QVERIFY(QFileInfo::exists(otherPath));
  const auto firstOperation=f.detail(first).value("operationId").toString();
  const auto entries=std::make_shared<std::atomic_int>(0);const auto released=std::make_shared<std::atomic_bool>(false);
  f.pages->setAnswerGateForTesting([entries,released]{if(entries->fetch_add(1)>0)return;for(int i=0;i<2000&&!released->load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));});
  auto ungate=qScopeGuard([&]{released->store(true);f.pages->setAnswerGateForTesting({});});
  bool done=false;Error error;QJsonObject answer;
  f.pages->addToDraft({first},[&](Error e,QJsonObject r){error=e;answer=r;done=true;});
  PUTGD_TRY_VERIFY(entries->load()==1);QVERIFY(!done);
  QVERIFY(f.operations->pinnedSources().contains(firstOperation));
  QVERIFY(!f.call([&](JsonReply r){f.operations->cleanup(r);}).contains("error"));
  QVERIFY(!QFileInfo::exists(otherPath));QVERIFY(QFileInfo::exists(path));
  released->store(true);PUTGD_TRY_VERIFY(done);
  QVERIFY2(!error,qPrintable(error.message));QCOMPARE(answer.value("added").toInt(),1);
  QVERIFY(answer.value("rows").toArray().first().toObject().value("available").toBool());
 }
 // Edit as new page of a page that held an item redacted takes that item from the page's own bundle or covered copy,
 // never from the unredacted original, even when only the original is left (then the row has no copy).
 void editAsNewPageNeverBringsBackTheOriginal() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto original=f.upload("secret.png",png('s'));QVERIFY(QFileInfo::exists(f.artifactPath(original)));
  const auto sourceOperation=f.detail(original).value("operationId").toString();
  // A built page that holds the item covered: its retained bundle and its covered copy sit in its own folder.
  Operation page;page.id=QUuid::createUuid().toString(QUuid::WithoutBraces);page.action="page";page.settings=f.settings->snapshot();page.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  const auto folder=f.dir.filePath("data/artifacts/"+page.id);QVERIFY(QDir().mkpath(folder));
  const auto covered=png('#');const auto coveredPath=folder+"/"+QUuid::createUuid().toString(QUuid::WithoutBraces);write(coveredPath,covered);
  const auto coveredSha=QString::fromLatin1(QCryptographicHash::hash(covered,QCryptographicHash::Sha256).toHex());
  const QJsonObject manifest{{"v",1},{"title",""},{"items",QJsonArray{QJsonObject{{"name","secret.png"},{"type","image/png"},{"size",double(covered.size())},{"caption",""}}}}};
  const auto manifestBytes=OperationService::pageManifestBytes(manifest);
  QByteArray bundle(4,'\0');for(int i=0;i<4;++i)bundle[i]=char((manifestBytes.size()>>(24-8*i))&0xff);bundle+=manifestBytes+covered;
  const auto bundlePath=folder+"/"+QUuid::createUuid().toString(QUuid::WithoutBraces);write(bundlePath,bundle);
  OperationItem item;item.artifact.id=QUuid::createUuid().toString(QUuid::WithoutBraces);item.artifact.name="Page · 1 item";item.artifact.mime="application/vnd.putgd.page";item.artifact.category="other";item.uploadStatus="failed";
  item.artifact.path=bundlePath;item.artifact.bytes=bundle.size();
  item.page={{"manifest",manifest},{"file",QJsonObject{{"id","built"},{"path",folder+"/built"},{"bytes",1.0}}},{"built",true},
   {"items",QJsonArray{QJsonObject{{"historyId",original},{"operationId",sourceOperation},{"sha256",coveredSha},{"bytes",double(covered.size())},{"name","secret.png"},{"type","image/png"},{"covered",true},{"path",coveredPath}}}},{"encrypted",false},{"contentBytes",double(bundle.size())}};
  page.items={item};page.restore(OperationState::Failed);
  {HistoryStore journal(f.operations->databasePath());QVERIFY(!journal.saveOperation(page));}
  const QJsonObject draft{{"title",""},{"rows",QJsonArray{QJsonObject{{"historyId",original},{"caption",""},{"name","secret.png"},{"type","image/png"},{"bytes",double(covered.size())},{"sha256",coveredSha},{"pageSource",item.artifact.id}}}},{"fromPage",item.artifact.id},{"editKind","editAsNew"}};
  const auto setDraft=[&]{const auto revision=f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("revision").toDouble();
   return f.call([&](JsonReply r){f.pages->draft("set",{{"draft",draft},{"revision",revision}},r);}).value("rows").toArray().first().toObject();};
  // The covered copy is gone, but the page's own bundle still holds the redacted bytes: the row has them, and the
  // new page takes exactly those bytes into its own folder, never the original's.
  QVERIFY(QFile::remove(coveredPath));
  // The original has a preview; a row the page holds redacted never shows it (a redaction undone on screen).
  QVERIFY(QFileInfo::exists(f.detail(original).value("previewPath").toString()));
  {const auto kept=setDraft();QVERIFY(kept.value("available").toBool());QVERIFY(!kept.contains("previewPath"));}
  {
   const auto [error,id]=f.share({{"fromDraft",true}});QVERIFY2(!error,qPrintable(error.message));
   const auto shared=f.wait(id);const auto entry=shared.items.first().page.value("items").toArray().first().toObject();
   QVERIFY(entry.value("covered").toBool());QCOMPARE(entry.value("sha256").toString(),coveredSha);
   QVERIFY(entry.value("path").toString().startsWith(f.dir.filePath("data/artifacts/"+id)));
   QCOMPARE(read(entry.value("path").toString()),covered);
  }
  // With the bundle gone too, the row has no copy, though the unredacted original is still there, and Share refuses it.
  QVERIFY(QFile::remove(bundlePath));
  const auto row=setDraft();
  QVERIFY(!row.value("available").toBool());QCOMPARE(row.value("reason").toString(),QString("covered_gone"));QVERIFY(!row.contains("previewPath"));
  const auto before=f.provider->count();
  const auto [error,id]=f.share({{"fromDraft",true}});
  QCOMPARE(error.code,QString("page_item_unavailable"));QVERIFY(id.isEmpty());QCOMPARE(f.provider->count(),before);
 }
 // A destination type whose links can't open a page refuses before anything is built or sent.
 // Council 2026-12-02, albums from images on this computer. Each image is copied and hashed into put.gd's own private
 // folder; the draft names the copy and its SHA-256, never the file. A copy goes exactly when the saved draft stops
 // naming it (Remove, a set that drops its row, Discard), and a copy a crash left behind goes at startup. Otherwise an
 // album could share bytes the user removed, keep their images forever, or lose an image still on the draft.
 void albumImagesAreCopiedAndTheirCopiesGoWithTheDraft() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto sha=[](const QByteArray& bytes){return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());};
  const auto a=fixture(f.dir.path(),"a.png",png('a')),b=fixture(f.dir.path(),"b.png",png('b')),notes=fixture(f.dir.path(),"notes.txt","plain text, not an image");
  const auto empty=f.dir.filePath("empty.png");write(empty,{});QVERIFY(QFileInfo(empty).isFile());QVERIFY(QDir(f.dir.path()).mkdir("folder"));
  const QDir copies(f.pages->copiesFolder());const auto files=[&]{return copies.entryList(QDir::Files|QDir::Hidden|QDir::System);};
  // The same path twice in one add goes in once; what isn't an image is left out by name.
  auto added=f.call([&](JsonReply r){f.pages->addImages({a,a,b,notes,empty,f.dir.filePath("folder"),f.dir.filePath("missing.png")},r);});
  QVERIFY2(!added.contains("error"),qPrintable(added.value("error").toString()));QCOMPARE(added.value("added").toInt(),2);
  QHash<QString,QString> reasons;for(const auto& v:added.value("leftOut").toArray())reasons.insert(v.toObject().value("name").toString(),v.toObject().value("reason").toString());
  QCOMPARE(reasons,(QHash<QString,QString>{{"notes.txt","not_image"},{"empty.png","empty"},{"folder","folder"},{"missing.png","unreadable"}}));
  auto draft=added.value("draft").toObject();auto rows=draft.value("rows").toArray();QCOMPARE(rows.size(),2);
  QVERIFY(!QJsonDocument(draft).toJson().contains(f.dir.path().toUtf8()));
  for(int i=0;i<2;++i){const auto row=rows[i].toObject();const auto bytes=i?png('b'):png('a');
   QVERIFY(!row.contains("historyId")&&!row.contains("path"));QCOMPARE(row.value("sha256").toString(),sha(bytes));QCOMPARE(read(copies.filePath(row.value("copyId").toString())),bytes);
   QCOMPARE(QFile::permissions(copies.filePath(row.value("copyId").toString()))&(QFile::ReadGroup|QFile::ReadOther|QFile::WriteGroup|QFile::WriteOther),QFile::Permissions());}
  QCOMPARE(files().size(),2);QCOMPARE(QFile::permissions(copies.path())&(QFile::ReadGroup|QFile::ReadOther|QFile::ExeGroup|QFile::ExeOther),QFile::Permissions());
  // Nothing is uploaded and nothing reaches History before Share.
  QCOMPARE(f.provider->count(),0);
  // A later add of the same file is a row of its own, with its own copy.
  added=f.call([&](JsonReply r){f.pages->addImages({a},r);});rows=added.value("draft").toObject().value("rows").toArray();QCOMPARE(rows.size(),3);QCOMPARE(files().size(),3);
  // A set that drops a row deletes exactly that row's copy.
  draft=added.value("draft").toObject();const auto dropped=rows[1].toObject().value("copyId").toString();rows.removeAt(1);draft["rows"]=rows;
  const auto set=f.call([&](JsonReply r){f.pages->draft("set",{{"draft",draft},{"revision",added.value("revision")}},r);});QVERIFY2(!set.contains("error"),qPrintable(set.value("error").toString()));
  QCOMPARE(files().size(),2);QVERIFY(!files().contains(dropped));
  // A copy a crash left behind (made, never in a saved draft) goes when put.gd starts; the saved draft's stay.
  write(copies.filePath(QString(32,'f')),png('z'));QCOMPARE(files().size(),3);
  f.pages.reset();f.pages=std::make_unique<PageService>(*f.operations);
  QCOMPARE(files().size(),2);QVERIFY(!files().contains(QString(32,'f')));
  QVERIFY(f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("rows").toArray().first().toObject().value("available").toBool());
  // Sol C2: a draft file that can't be read whole (cut short, not an object, too big) sweeps nothing at startup; once
  // it reads again, its copies are still there.
  {const auto path=QFileInfo(f.operations->databasePath()).absolutePath()+"/page-draft.json";const auto saved=read(path);QVERIFY(!saved.isEmpty());
   write(copies.filePath(QString(32,'e')),png('y'));
   for(const auto& damaged:{saved.left(saved.size()/2),QByteArray("[]"),QByteArray("{\"revision\":3,\"draft\":[]}"),saved+QByteArray(4*1024*1024,' ')}){
    write(path,damaged);f.pages.reset();f.pages=std::make_unique<PageService>(*f.operations);QCOMPARE(files().size(),3);}
   write(path,saved);f.pages.reset();f.pages=std::make_unique<PageService>(*f.operations);QCOMPARE(files().size(),2);
   QVERIFY(f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("rows").toArray().first().toObject().value("available").toBool());}
  // Discard deletes the rest.
  QVERIFY(!f.call([&](JsonReply r){f.pages->draft("discard",{},r);}).contains("error"));QVERIFY(files().isEmpty());
 }
 // Council 2026-12-02: page.draft set is open to agents. A row may name only a copy put.gd made, at the SHA-256 it
 // recorded: never a path, a parent folder, another file or a copy it doesn't have. Otherwise an agent could publish
 // any file the user can read.
 void aDraftSetCanNeverNameAFile() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto a=fixture(f.dir.path(),"a.png",png('a'));const auto secret=fixture(f.dir.path(),"secret.png",png('s'));
  const auto added=f.call([&](JsonReply r){f.pages->addImages({a},r);});const auto row=added.value("draft").toObject().value("rows").toArray().first().toObject();
  const auto revision=added.value("revision");
  const auto setWith=[&](const QJsonObject& changed){return f.call([&](JsonReply r){f.pages->draft("set",{{"draft",QJsonObject{{"rows",QJsonArray{changed}}}},{"revision",revision}},r);});};
  const auto id=row.value("copyId").toString();
  for(const auto& named:{secret,QStringLiteral("../../a.png"),QStringLiteral(".."),QStringLiteral("album-copies/")+id,QStringLiteral("/")+id,id+QStringLiteral("/.."),QString(32,'0'),id.toUpper()}){
   auto changed=row;changed["copyId"]=named;QCOMPARE(setWith(changed).value("error").toString(),QString("invalid_request"));}
  {auto changed=row;changed["sha256"]=QString(64,'0');QCOMPARE(setWith(changed).value("error").toString(),QString("invalid_request"));}
  {auto changed=row;changed["path"]=secret;QCOMPARE(setWith(changed).value("error").toString(),QString("invalid_request"));}
  {auto changed=row;changed["historyId"]="x";QCOMPARE(setWith(changed).value("error").toString(),QString("invalid_request"));}
  // None of them changed the draft; the row as put.gd answered it is taken, with its own size and type.
  QCOMPARE(f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("revision"),revision);
  {auto changed=row;changed["bytes"]=1;changed["type"]="text/html";const auto set=setWith(changed);QVERIFY2(!set.contains("error"),qPrintable(set.value("error").toString()));
   const auto saved=set.value("draft").toObject().value("rows").toArray().first().toObject();QCOMPARE(saved.value("bytes").toInteger(),qint64(png('a').size()));QCOMPARE(saved.value("type").toString(),QString("image/png"));}
 }
 // Council 2026-12-02: an add counts bytes as it copies them, against the destination's real album limit, with the
 // album's History rows, copies and manifest counted as Share counts them. A file over the limit is too_large; one
 // that would push the album over it is over_size_limit; and what the add took, Share takes.
 void albumImageBytesAreCountedAsShareCountsThem() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());f.operations->setPageLimitForTesting(6000);
  // A PNG's own signature, then bytes to the size wanted: content decides it's an image, the size what fits.
  const auto image=[&](const QString& name,int size){auto bytes=png(char(name.size()));bytes.append(QByteArray(size-int(bytes.size()),'\x7f'));return fixture(f.dir.path(),name,bytes);};
  const auto big=image("big.png",6001),one=image("one.png",2500),two=image("two.png",2500),three=image("three.png",2500);
  const auto added=f.call([&](JsonReply r){f.pages->addImages({big,one,two,three},r);});QCOMPARE(added.value("added").toInt(),2);
  QHash<QString,QString> reasons;for(const auto& v:added.value("leftOut").toArray()){const auto o=v.toObject();reasons.insert(o.value("name").toString(),o.value("reason").toString());QCOMPARE(o.value("limitBytes").toInteger(),6000);}
  QCOMPARE(reasons,(QHash<QString,QString>{{"big.png","too_large"},{"three.png","over_size_limit"}}));
  QCOMPARE(QDir(f.pages->copiesFolder()).entryList(QDir::Files).size(),2);
  const auto [error,id]=f.share({{"fromDraft",true},{"encrypt",QJsonObject{{"enabled",false}}}});QVERIFY2(!error,qPrintable(error.message));
  const auto op=f.wait(id);QCOMPARE(op.stateName(),QString("completed"));QVERIFY(qint64(op.items.first().page.value("contentBytes").toDouble())<=6000);
 }
 // Council 2026-12-02: a shared album's images move into the album before the draft empties at admission: the draft's
 // copies go, and the page operation still has every image's bytes, uploaded in the album exactly as added.
 void aSharedAlbumKeepsItsOwnCopyOfEachImage() {
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto a=fixture(f.dir.path(),"a.png",png('a')),b=fixture(f.dir.path(),"b.png",png('b'));
  QCOMPARE(f.call([&](JsonReply r){f.pages->addImages({a,b},r);}).value("added").toInt(),2);
  const auto [error,id]=f.share({{"fromDraft",true},{"encrypt",QJsonObject{{"enabled",false}}}});QVERIFY2(!error,qPrintable(error.message));
  PUTGD_TRY_VERIFY(QDir(f.pages->copiesFolder()).entryList(QDir::Files).isEmpty());
  QVERIFY(f.call([&](JsonReply r){f.pages->draft("get",{},r);}).value("draft").toObject().value("rows").toArray().isEmpty());
  // The files on disk may change or go now: the album never reads them again.
  QVERIFY(QFile::remove(a)&&QFile::remove(b));
  const auto op=f.wait(id);QCOMPARE(op.stateName(),QString("completed"));
  const auto entries=op.items.first().page.value("items").toArray();QCOMPARE(entries.size(),2);
  for(const auto& v:entries){const auto entry=v.toObject();QVERIFY(entry.value("kept").toBool());QVERIFY(entry.value("path").toString().startsWith(f.dir.filePath("data/artifacts/"+op.id)));QVERIFY(entry.value("historyId").toString().isEmpty());}
  encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(f.provider->file(op.items.first().candidate),parsed));
  const auto plain=QByteArray::fromBase64(parsed.base64);const auto meta=qFromBigEndian<quint32>(plain.constData());
  QBuffer bundle;bundle.setData(plain.mid(4+meta));QVERIFY(bundle.open(QIODevice::ReadOnly));encrypt::PageManifest shown;QVERIFY(!encrypt::readPageBundleHead(bundle,bundle.size(),shown));
  QCOMPARE(shown.items.size(),2);QCOMPARE(bundle.read(shown.items[0].size),png('a'));QCOMPARE(bundle.read(shown.items[1].size),png('b'));
  QCOMPARE(shown.items[0].name,QString("a.png"));QCOMPARE(op.items.first().artifact.name,QString("Album · 2 items"));
 }
 void pagesRefuseWhereTheyCantOpen() {
  // The real providers say so.
  Destination nextcloud{"nextcloud","n",{},{},{}},proton{"proton-drive","p",{},{},{}};CredentialStore credentials;
  QVERIFY(!DavProvider(credentials,dav::nextcloudId).capabilities(nextcloud).pageUnavailable.isEmpty());
  QVERIFY(!ProtonProvider().capabilities(proton).pageUnavailable.isEmpty());
  Fixture f;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.upload("one.png",png('a'));const auto before=f.provider->count();
  for(const auto& reason:{DavProvider(credentials,dav::nextcloudId).capabilities(nextcloud).pageUnavailable,ProtonProvider().capabilities(proton).pageUnavailable}){
   f.provider->pageUnavailable=reason;
   const auto [error,id]=f.share({{"items",QJsonArray{QJsonObject{{"historyId",first}}}}});
   QCOMPARE(error.code,QString("page_unavailable"));QCOMPARE(error.message,reason);QVERIFY(id.isEmpty());
  }
  QCOMPARE(f.provider->count(),before);
 }
};
QTEST_GUILESS_MAIN(PagesTest)
#include "test_pages.moc"
