// #2179 Share as one page, agent control through the real resident. Every ui.page action and History's page
// actions go through LocalServer's own validation and, for the composer, the resident's page.draft rules, exactly
// as putgd-cli and the MCP helper send them. A refusal there is silent to the window's own tests and costly: an
// agent can't drive the feature at all, and (#2179 acceptance) a window whose saves the resident refuses can never
// share a page.
#include <QApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QListView>
#include "app/PageService.h"
#include "ui/HistoryWindow.h"
#include "ui/PageComposer.h"
#include "fixtures/UiSessionFixture.h"
#include "fixtures/Waits.h"
using namespace putgd;using namespace putgd::test;
class PageAgent:public QObject {
 Q_OBJECT
private slots:
 void everyPageActionPassesTheResident(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  // Three captures whose local copies are there, so they can go on a page.
  QStringList ids;
  {HistoryStore ledger(operations.databasePath());
   for(int i=0;i<3;++i){const auto path=d.filePath(QString("shot-%1.png").arg(i));const QByteArray bytes(8+i,'x');{QFile f(path);QVERIFY(f.open(QIODevice::WriteOnly));f.write(bytes);}
    Operation op;op.id=QString("op-%1").arg(i);op.action="region";op.created=QString("2026-11-29T0%1:00:00.000Z").arg(i);op.restore(OperationState::Completed);op.settings=settings.snapshot();
    OperationItem item;item.artifact.id=QString("item-%1").arg(i);item.artifact.name=QString("shot-%1.png").arg(i);item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=8+i;item.artifact.sha256=QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
    item.uploadStatus="local_only";item.local.status="saved";item.local.path=path;op.items.append(item);QVERIFY(!ledger.saveOperation(op));ids<<item.artifact.id;}}
  HistoryService history(operations);PageService pages(operations);UiSessionFixture fixture(settings,operations,history);fixture.server.setPageService(&pages);
  PageComposer composer(fixture.session);HistoryWindow window(fixture.session);window.resize(1100,700);window.show();
  auto* list=window.findChild<QListView*>("historyList");QVERIFY(list);PUTGD_TRY_COMPARE(list->model()->rowCount(),3);
  fixture.server.setUiActivation([&](const QString& view,std::function<void(Error)> done){if(view.startsWith("page"))composer.show();done({});});
  fixture.server.setUiCommand([&](const QString& name,const QJsonObject& p,JsonReply reply){if(name=="page")composer.command(p,std::move(reply));else if(name=="history")window.command(p,std::move(reply));else reply({"ui_command_unknown","Not in this test.",{}},{});});
  const auto call=[&](const QString& method,const QJsonObject& params){Error error;QJsonObject result;bool done=false;
   fixture.client.request(method,params,&composer,[&](Error e,QJsonObject r){error=e;result=r;done=true;});if(!putgd::test::waitFor([&]{return done;},10000))return std::pair<Error,QJsonObject>{Error{"timed_out","",{}},{}};return std::pair{error,result};};
  // The resident's own copy of the draft, read through page.draft.
  const auto saved=[&]{return call("page.draft",{{"action","get"}}).second.value("draft").toObject();};
  const auto noSaveError=[&](const QJsonObject& state){for(const auto& v:state.value("blocking").toArray())if(v.toObject().value("text").toString().startsWith("Couldn't save the draft"))return false;return true;};
  const auto ui=[&](const QJsonObject& params){const auto [e,r]=call("ui.page",params);
   if(e.code=="invalid_request")qWarning("ui.page %s refused: %s",qPrintable(params.value("action").toString()),qPrintable(e.message));return std::pair{e,r};};
  // Every ui.page action passes LocalServer, and the composer's saves pass page.draft.
  QCOMPARE(ui({{"action","open"}}).first.code,QString());QCOMPARE(ui({{"action","inspect"}}).first.code,QString());
  auto [e,r]=ui({{"action","add"},{"historyIds",QJsonArray::fromStringList(ids)}});QCOMPARE(e.code,QString());QVERIFY2(r.value("added").toInt()==3,QJsonDocument(r.value("leftOut").toArray()).toJson().constData());
  PUTGD_TRY_COMPARE(saved().value("rows").toArray().size(),3);
  std::tie(e,r)=ui({{"action","move"},{"from",2},{"to",0}});QCOMPARE(e.code,QString());QVERIFY(noSaveError(r));
  PUTGD_TRY_COMPARE(saved().value("rows").toArray().first().toObject().value("historyId").toString(),QString("item-2"));
  std::tie(e,r)=ui({{"action","caption"},{"index",0},{"text","First step"}});QCOMPARE(e.code,QString());QVERIFY(noSaveError(r));
  std::tie(e,r)=ui({{"action","title"},{"text","Reset a destination"}});QCOMPARE(e.code,QString());QVERIFY(noSaveError(r));
  PUTGD_TRY_COMPARE(saved().value("title").toString(),QString("Reset a destination"));QCOMPARE(saved().value("rows").toArray().first().toObject().value("caption").toString(),QString("First step"));
  std::tie(e,r)=ui({{"action","remove"},{"index",0}});QCOMPARE(e.code,QString());QVERIFY(r.contains("confirm"));
  std::tie(e,r)=ui({{"action","remove"},{"index",0},{"confirm",true}});QCOMPARE(e.code,QString());PUTGD_TRY_COMPARE(saved().value("rows").toArray().size(),2);
  // Actions this fixture can't complete (no destination shows pages here, no row lacks a copy) still pass
  // the resident: the window, not LocalServer, answers them.
  for(const auto& params:QList<QJsonObject>{{{"action","encrypt"},{"on",true}},{{"action","destination"},{"profileId","none"}},{{"action","removeUnavailable"}},
     {{"action","replaceEarlier"},{"confirm",true}},{{"action","share"}},{{"action","editPage"},{"id","missing-page"},{"asNew",true}},{{"action","discard"}},{{"action","discard"},{"confirm",true}},{{"action","close"}}})
   QVERIFY2(ui(params).first.code!="invalid_request",qPrintable(params.value("action").toString()));
  PUTGD_TRY_COMPARE(saved().value("rows").toArray().size(),0);
  // History's page actions pass LocalServer too.
  QCOMPARE(call("ui.history",{{"action","select"},{"ids",QJsonArray::fromStringList(ids)}}).first.code,QString());
  for(const auto& params:QList<QJsonObject>{{{"action","sharePage"}},{{"action","openPageDraft"}},{{"action","showAllPageItems"}},{{"action","editPage"},{"id","missing-page"}}})
   QVERIFY2(call("ui.history",params).first.code!="invalid_request",qPrintable(params.value("action").toString()));
  PUTGD_TRY_COMPARE(saved().value("rows").toArray().size(),3);
  // An item forgotten while the window is closed: reopened, its first answer already says so and Share is off.
  QCOMPARE(ui({{"action","close"}}).first.code,QString());QCOMPARE(call("history.forget",{{"ids",QJsonArray{ids.first()}}}).first.code,QString());
  std::tie(e,r)=ui({{"action","open"}});QCOMPARE(e.code,QString());QVERIFY(!r.value("shareEnabled").toBool());
  bool gone=false;for(const auto& row:r.value("rows").toArray())gone|=row.toObject().value("historyId").toString()==ids.first()&&!row.toObject().value("available").toBool();QVERIFY(gone);
 }
};
QTEST_MAIN(PageAgent)
#include "test_page_agent.moc"
