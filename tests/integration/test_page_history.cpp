#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
using namespace putgd;using namespace putgd::test;
// Share as one page (#2179): what History says about items that are on pages.
class PageHistory:public QObject {
 Q_OBJECT
private slots:
 // An item's delete confirmation (and the revoke confirmation, which reads history.detail) names the live pages
 // that hold a copy of it. Without that line a user deletes the item believing it's gone while a page still
 // shows it. Once the page itself is deleted, it is no longer named.
 void itemDeletionNamesTheLivePagesThatHoldIt() {
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto value){return registry.validate(id,value);});QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;OperationService ops(d.filePath("data"),settings,registry,source);HistoryService history(ops);PUTGD_TRY_VERIFY(ops.ready());
  const Destination destination{"opaque","test","recorded-revision",QJsonObject{{"workspace","fixture-workspace"}},QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}};
  const auto uploaded=[&](const QString& name){
   StorageReceipt receipt;receipt.destination=destination;receipt.objectReference={{"format",1},{"fileId",name+"-object"}};receipt.publicationId=name+"-publication";receipt.concurrencyToken=name+"-token";receipt.directUrl="https://example.invalid/"+name;
   QMutexLocker lock(&provider->mutex);provider->objects[name+"-object"]=receipt;return receipt;};
  HistoryStore store(ops.databasePath());
  // The item, uploaded on its own.
  Operation itemOp;itemOp.id="item-operation";itemOp.action="clipboard";itemOp.created="2026-11-30T00:00:00.000Z";itemOp.settings=settings.snapshot();itemOp.destination=destination;
  OperationItem item;item.artifact.id="item-history-id";item.artifact.name="step.png";item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=5;item.artifact.sha256=QString(64,'a');
  item.uploadStatus="uploaded";item.remoteStatus="not_requested";item.receipt=uploaded("item");itemOp.items.append(item);
  QVERIFY(!store.saveOperation(itemOp));
  // A page that holds it, uploaded to the same destination.
  Operation pageOp;pageOp.id="page-operation";pageOp.action=OperationService::pageAction;pageOp.created="2026-11-30T00:01:00.000Z";pageOp.settings=settings.snapshot();pageOp.destination=destination;
  OperationItem page;page.artifact.id="page-history-id";page.artifact.name="Reset a destination";page.artifact.mime=OperationService::pageMime;page.artifact.category="other";page.artifact.bytes=200;
  page.uploadStatus="uploaded";page.remoteStatus="not_requested";page.receipt=uploaded("page");
  page.page={{"manifest",QJsonObject{{"v",1},{"title","Reset a destination"},{"items",QJsonArray{QJsonObject{{"name","step.png"},{"type","image/png"},{"size",5},{"caption",""}}}}}},
             {"items",QJsonArray{QJsonObject{{"historyId",item.artifact.id},{"operationId",itemOp.id},{"sha256",item.artifact.sha256},{"bytes",5},{"name","step.png"},{"type","image/png"},{"caption",""}}}},
             {"encrypted",false},{"contentBytes",200},{"built",true}};
  pageOp.items.append(page);QVERIFY(!store.saveOperation(pageOp));
  const auto pagesOf=[](const QJsonObject& target){return target.value("onPages").toArray();};
  QJsonObject preview;history.prepareDelete({item.artifact.id},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));preview=r;});PUTGD_TRY_VERIFY(!preview.isEmpty());
  auto onPages=pagesOf(preview.value("targets").toArray().first().toObject());QCOMPARE(onPages.size(),1);
  const auto live=onPages.first().toObject();
  QCOMPARE(live.value("historyId").toString(),page.artifact.id);QCOMPARE(live.value("title").toString(),QString("Reset a destination"));
  QCOMPARE(live.value("itemCount").toInt(),1);QVERIFY(live.value("deletable").toBool());QCOMPARE(live.value("state").toString(),QString("uploaded"));
  QCOMPARE(live.value("profileId").toString(),QString("test"));QCOMPARE(live.value("destinationLabel").toString(),QString("Synthetic opaque provider"));
  QJsonObject detail;history.detail(item.artifact.id,[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));detail=r;});PUTGD_TRY_VERIFY(!detail.isEmpty());
  QCOMPARE(detail.value("onPages").toArray(),onPages);
  // The page was deleted from its destination: no longer live, so no longer named.
  QVERIFY(!store.updateRemote(page.artifact.id,"removed"));preview={};
  history.prepareDelete({item.artifact.id},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));preview=r;});PUTGD_TRY_VERIFY(!preview.isEmpty());
  QVERIFY(pagesOf(preview.value("targets").toArray().first().toObject()).isEmpty());
  // #2179 CodeRabbit: a Retry of the page still uploading after a first copy that may be online (secondCopy) keeps the
  // page named, as not deletable: the first copy can still show the item.
  pageOp.id="page-operation-2";pageOp.items.first().artifact.id="page-history-id-2";pageOp.items.first().uploadStatus="uploading";pageOp.items.first().remoteStatus="not_requested";
  pageOp.items.first().page["secondCopy"]=true;QVERIFY(!store.saveOperation(pageOp));preview={};
  history.prepareDelete({item.artifact.id},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));preview=r;});PUTGD_TRY_VERIFY(!preview.isEmpty());
  onPages=pagesOf(preview.value("targets").toArray().first().toObject());QCOMPARE(onPages.size(),1);
  QCOMPARE(onPages.first().toObject().value("historyId").toString(),QString("page-history-id-2"));QVERIFY(!onPages.first().toObject().value("deletable").toBool());
  QCOMPARE(onPages.first().toObject().value("note").toString(),QString("secondCopy"));
  // A page selected for deletion says the same about itself: its confirmation names the copy deleting it leaves.
  pageOp.id="page-operation-3";pageOp.items.first().artifact.id="page-history-id-3";pageOp.items.first().uploadStatus="uploaded";pageOp.items.first().receipt=uploaded("page-3");
  QVERIFY(!store.saveOperation(pageOp));preview={};
  history.prepareDelete({"page-history-id-3"},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));preview=r;});PUTGD_TRY_VERIFY(!preview.isEmpty());
  QVERIFY(preview.value("targets").toArray().first().toObject().value("secondCopy").toBool());
 }
 // #2179 CodeRabbit: the keyset cursor HistoryService::livePages pages with (200 records a batch): a record another
 // request removes between two batches never shifts a later record (a page holding the item) out of the scan, as
 // OFFSET did. Tested on the store with batches of 2, since livePages has no point to remove a record mid-scan.
 void aScanBatchNeverSkipsARecordAfterARemoval() {
  QTemporaryDir d;HistoryStore store(d.filePath("history.sqlite"));
  for(int i=0;i<3;++i){Operation op;op.id=QString("op-%1").arg(i);op.action="clipboard";op.created=QString("2026-11-30T00:0%1:00.000Z").arg(3-i);
   OperationItem item;item.artifact.id=QString("item-%1").arg(i);item.artifact.name="step.png";item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=5;item.artifact.sha256=QString(64,'a');
   item.uploadStatus="failed";op.items.append(item);QVERIFY(!store.saveOperation(op));}
  HistoryQuery query;query.limit=2;const auto first=store.list(query);QVERIFY(!first.error);QCOMPARE(first.records.size(),2);
  // The first record goes away between the batches.
  QVERIFY(!store.forget({"item-0"},{}));
  const auto last=first.records.last().toObject();query.afterCreated=last.value("created").toString();query.afterId=last.value("id").toString();
  const auto next=store.list(query);QVERIFY(!next.error);QCOMPARE(next.records.size(),1);QCOMPARE(next.records.first().toObject().value("id").toString(),QString("item-2"));
 }
};
QTEST_GUILESS_MAIN(PageHistory)
#include "test_page_history.moc"
