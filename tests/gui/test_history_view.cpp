// History actions that remove or cancel something: each reaches exactly the
// confirmed targets. Layout, copy and view states are left to acceptance and
// the rendered catalog, except a layout that puts a control out of reach.
#include <QSplitter>
#include <QAccessible>
#include <QDateTime>
#include <QJsonDocument>
#include <QFile>
#include <QMimeData>
#include <memory>
#include <QApplication>
#include <QDialog>
#include <QCheckBox>
#include <QLabel>
#include <QListView>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalSpy>
#include <QTimer>
#include <QToolButton>
#include "ui/HistoryDrag.h"
#include "ui/HistoryModel.h"
#include "ui/HistoryWindow.h"
#include "ui/Ui.h"
#include "putgd/strings/history.h"
#include <QTemporaryFile>
#include "fixtures/UiSessionFixture.h"
#include "fixtures/Waits.h"
using namespace putgd;using namespace putgd::test;
// A destination with a separate link step whose create reply can be lost (#1496).
class LinkStepFixture final:public StorageProvider {
public:
 OpaqueProvider storage;std::atomic_int shares{0},inspections{0};std::atomic_bool loseReply{true};
 ProviderCapabilities capabilities(const Destination& d)const override{auto c=storage.capabilities(d);c.sharing=true;c.privateUploads=true;return c;}
 QString defaultPublicationMode(const Destination&)const override{return "share";}
 QString serializationKey(const Destination& d,const QJsonObject& o,const QString& n)const override{return storage.serializationKey(d,o,n);}
 Error validateSettings(const QJsonObject& s)const override{return storage.validateSettings(s);}
 void checkName(const Destination& d,const QString& n,std::function<void(NameCheck)> cb,std::shared_ptr<std::atomic_bool> c={})override{storage.checkName(d,n,cb,c);}
 void upload(const UploadRequest& r,std::function<void(UploadResult)> cb)override{storage.upload(r,[cb](UploadResult result){result.receipt.directUrl.clear();cb(result);});}
 void stat(const StorageReceipt& r,std::function<void(StatResult)> cb)override{storage.stat(r,cb);}
 void reconcile(const UploadRequest& r,std::function<void(StatResult)> cb)override{storage.reconcile(r,cb);}
 void remove(const DeleteRequest& r,DurableCheckpoint d,std::function<void(DeleteResult)> cb)override{storage.remove(r,d,cb);}
 void share(const ShareRequest& r,DurableCheckpoint durable,std::function<void(ShareResult)> cb)override{
  auto receipt=r.receipt;if(r.action=="inspect"){++inspections;receipt.directUrl.clear();cb({"private",receipt,{},{}});return;}
  durable({{"schemaVersion",1},{"phase","intent"}},[this,r,receipt,cb](Error e)mutable{if(e){cb({"failed",r.receipt,{},e});return;}++shares;if(r.action=="create")receipt.directUrl="https://example.invalid/finished#secret";cb({loseReply.load()?"unknown":"shared",receipt,{},{}});});
 }
};
class HistoryGui:public QObject {
 Q_OBJECT
 // The remote-deletion confirmation, as an agent or test finds it.
 static QDialog* deletionDialog(){for(auto* widget:QApplication::topLevelWidgets())if(auto* dialog=qobject_cast<QDialog*>(widget);dialog&&dialog->isVisible()&&dialog->objectName()=="confirmAction"&&dialog->windowTitle()=="Delete from destination — put.gd")return dialog;return nullptr;}
 static void selectRow(QListView* view,int row){view->selectionModel()->select(view->model()->index(row,0),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);view->setCurrentIndex(view->model()->index(row,0));}
private slots:

 // A journal whose recovery failed says why, not "waiting to initialize" forever (#1576).
 void failedJournalRecoveryShowsItsError(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;
  QVERIFY(QDir().mkpath(d.filePath("data/history.sqlite")));  // the database cannot be opened
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.notReadyError().code=="history_io");
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();
  bool refreshed=false;fixture.session.refreshSnapshot([&](Error){refreshed=true;});PUTGD_TRY_VERIFY(refreshed);QVERIFY(!fixture.session.ready());QCOMPARE(fixture.session.journalError().code,QString("history_io"));
  window.refresh();QLabel* status=nullptr;for(auto* label:window.findChildren<QLabel*>())if(label->accessibleName()=="History status")status=label;
  QVERIFY(status);PUTGD_TRY_VERIFY(status->text().contains("history_io"));QVERIFY(!status->text().contains("Waiting for the resident journal"));
 }
 // Cancel all cancels only the uploads that were running when it was confirmed.
 void cancelAllCapturesExactIdsAndRequiresConfirmation(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();fixture.server.setUiCommand([&](const QString& name,const QJsonObject& p,JsonReply reply){QCOMPARE(name,QString("history"));window.command(p,std::move(reply));});
  auto add=[&](const QString& id){HistoryStore ledger(operations.databasePath());Operation op;op.id=id;op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.restore(OperationState::Running);op.phase="uploading";op.settings=settings.snapshot();QVERIFY(!ledger.saveOperation(op));window.refresh();};add("first-active");add("second-active");PUTGD_TRY_COMPARE(window.historyState()["activeOperationCount"].toInt(),2);
  QStringList cancellations;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& p){if(method=="operation.cancel")cancellations.append(p["id"].toString());};auto drive=[&](const QString& action){bool done=false;Error error;fixture.client.request("ui.history",{{"action",action}},&window,[&](Error e,QJsonObject){error=e;done=true;});PUTGD_TRY_VERIFY(done);QVERIFY2(!error,qPrintable(error.message));};
  drive("cancelAll");QVERIFY(cancellations.isEmpty());drive("keepUploading");QVERIFY(cancellations.isEmpty());drive("cancelAll");add("new-active");PUTGD_TRY_COMPARE(window.historyState()["activeOperationCount"].toInt(),3);drive("confirmCancelAll");PUTGD_TRY_COMPARE(cancellations.size(),2);cancellations.sort();QCOMPARE(cancellations,QStringList({"first-active","second-active"}));
 }
 // Deleting a selection names exactly the selected files and deletes only those.
 void multiSelectionOffersBatchActionsWithExactIds(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  for(int i=0;i<3;++i){operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(provider->uploads.load(),i+1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1100,700);window.show();
  auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),3);
  const QStringList chosenNames{model->record(0)["name"].toString(),model->record(1)["name"].toString()};const QStringList chosen{model->record(0)["id"].toString(),model->record(1)["id"].toString()};const auto kept=model->record(2)["id"].toString();
  list->selectionModel()->select(QItemSelection(model->index(0),model->index(1)),QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);list->selectionModel()->setCurrentIndex(model->index(1),QItemSelectionModel::NoUpdate);PUTGD_TRY_VERIFY(window.findChild<QPushButton*>("historyDeleteSelected")->isVisible());
  QString shown,details;QTimer accept;accept.setInterval(10);connect(&accept,&QTimer::timeout,this,[&]{if(auto* dialog=deletionDialog()){for(auto* label:dialog->findChildren<QLabel*>())shown+=label->text()+"\n";details=dialog->findChild<QPlainTextEdit*>("deleteConfirmationDetails")->toPlainText();dialog->findChild<QPushButton*>("confirmActionButton")->click();}});accept.start();
  window.findChild<QPushButton*>("historyDeleteSelected")->click();PUTGD_TRY_COMPARE(provider->deletes.load(),2);accept.stop();
  for(const auto& name:chosenNames){QVERIFY2(shown.contains(name),qPrintable(shown));}
  for(const auto& id:chosen){QVERIFY(details.contains(id));}
  QVERIFY(!details.contains(kept));
  auto remote=[&](const QString& id){for(int row=0;row<model->rowCount();++row)if(model->record(row)["id"]==id)return model->record(row)["remoteStatus"].toString();return QString{};};
  PUTGD_TRY_VERIFY(remote(chosen[0])=="removed"&&remote(chosen[1])=="removed");QVERIFY(remote(kept)!="removed");PUTGD_COMPARE_STEADY(provider->deletes.load(),2,50);
 }
 // Delete prepares exactly the selected files, cancelling sends no delete, and
 // a selected row that leaves the list on a reload is never acted on.
 void closedDetailsPutTheSelectionBarInTheHeader(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  for(int i=0;i<3;++i){operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(provider->uploads.load(),i+1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1500,900);window.show();auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),3);
  fixture.server.setUiCommand([&](const QString&,const QJsonObject& params,JsonReply reply){window.command(params,std::move(reply));});
  auto drive=[&](const QJsonObject& params){Error error;QJsonObject result;bool done=false;fixture.client.request("ui.history",params,&window,[&](Error e,QJsonObject r){error=e;result=r;done=true;});if(!putgd::test::waitFor([&]{return done;},5000))error={"timeout","ui.history did not answer",{}};return std::pair{error,result};};
  QVERIFY(!drive({{"action","toggleDetails"}}).first);
  const QStringList chosen{model->record(0)["id"].toString(),model->record(1)["id"].toString()};
  QVERIFY(!drive({{"action","select"},{"ids",QJsonArray::fromStringList(chosen)}}).first);PUTGD_TRY_VERIFY(window.findChild<QPushButton*>("historyDeleteSelected")->isVisible());
  QStringList prepared;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& params){if(method=="delete.prepare")for(const auto& id:params["ids"].toArray())prepared<<id.toString();};
  bool seenOpen=false;QTimer cancel;cancel.setInterval(10);connect(&cancel,&QTimer::timeout,this,[&]{if(deletionDialog()){seenOpen=true;window.command({{"action","cancelConfirmation"}},[](Error e,QJsonObject){QVERIFY(!e);});}});cancel.start();
  window.findChild<QPushButton*>("historyDeleteSelected")->click();PUTGD_TRY_VERIFY(seenOpen);PUTGD_TRY_VERIFY(!deletionDialog());cancel.stop();prepared.sort();auto expected=chosen;expected.sort();QCOMPARE(prepared,expected);QCOMPARE(provider->deletes.load(),0);
  // A reload that drops one selected row leaves the other selected and Delete refuses.
  {HistoryStore ledger(operations.databasePath());QVERIFY(!ledger.expireBefore(QDateTime::fromString(model->record(1)["created"].toString(),Qt::ISODateWithMs).addMSecs(1).toUTC().toString(Qt::ISODateWithMs)));}window.refresh();
  PUTGD_TRY_COMPARE(model->rowCount(),1);PUTGD_TRY_COMPARE(window.historyState()["selectedRows"].toInt(),1);QCOMPARE(window.historyState()["selectedIds"].toArray(),(QJsonArray{chosen[0]}));
  prepared.clear();QCOMPARE(drive({{"action","deleteSelected"}}).first.code,QString("history_selection_invalid"));PUTGD_VERIFY_STEADY(prepared.isEmpty()&&provider->deletes.load()==0,50);
 }
 // Retrying a failed deletion acts only on the selected row's deletion.
 void deletionRecoveryFollowsOnlyTheSelectedTarget(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  for(int i=0;i<2;++i){operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(provider->uploads.load(),i+1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1400,800);window.show();auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),2);const auto file=model->record(0)["records"].toArray().first().toObject();
  {HistoryStore ledger(operations.databasePath());QVERIFY(!ledger.saveDeletion({{"id","synthetic-deletion"},{"state","completed"},{"items",QJsonArray{QJsonObject{{"historyId",file["id"]},{"receipt",file["receipt"]},{"status","failed"},{"error",QJsonObject{{"code","synthetic_failure"},{"message","Synthetic removal failure"}}}}}}}));}window.refresh();PUTGD_TRY_COMPARE(model->record(0)["deleteOperationId"].toString(),QString("synthetic-deletion"));selectRow(list,0);
  auto* retry=window.findChild<QPushButton*>("retryHistoryDeletion");PUTGD_TRY_VERIFY(retry->isVisible());QCOMPARE(window.historyState()["deletion"].toObject()["historyId"],file["id"]);
  selectRow(list,1);PUTGD_TRY_VERIFY(!retry->isVisible());QVERIFY(window.historyState()["deletion"].toObject().isEmpty());selectRow(list,0);PUTGD_TRY_VERIFY(retry->isVisible());retry->click();PUTGD_TRY_COMPARE(provider->deletes.load(),1);PUTGD_TRY_VERIFY(!retry->isVisible());QCOMPARE(provider->uploads.load(),2);
 }
 // A Proton Drive target carrying S3 effects cannot be confirmed.
 void deletionConfirmationRejectsStaleProtonEffects(){
  QWidget parent;parent.resize(1060,680);parent.show();QJsonArray targets;QHash<QString,QString> names;
  names["0"]="Synthetic.png";targets.append(QJsonObject{{"historyId","0"},{"effect","Deletes exactly this object version. Older versions and other objects in the bucket remain."},{"receipt",QJsonObject{{"destination",QJsonObject{{"providerId","proton-drive"},{"settings",QJsonObject{{"folderName","put.gd"}}}}},{"objectReference",QJsonObject{{"key","stale-s3-key"},{"versionId","stale-s3-version"},{"nodeUid","synthetic-node"}}}}}});
  std::unique_ptr<QDialog> dialog(HistoryWindow::deletionConfirmation(&parent,{{"targets",targets}},names,{}));dialog->show();QCoreApplication::processEvents();QVERIFY(!dialog->findChild<QPushButton*>("confirmActionButton"));
  QSignalSpy accepted(dialog.get(),&QDialog::accepted);dialog->findChild<QPushButton*>("confirmCancel")->click();QVERIFY(!dialog->isVisible());QCOMPARE(accepted.count(),0);
 }
 // #2179: deleting an item that is also on a live page says the page keeps its copy. Without the line the
 // user takes the item for gone from the web while the page still shows it.
 void deletionOfAnItemOnALivePageNamesThePage(){
  QWidget parent;parent.resize(1060,680);parent.show();
  const QJsonObject receipt{{"destination",QJsonObject{{"providerId","s3"},{"profileId","archive"},{"settings",QJsonObject{{"bucket","captures"}}}}},{"objectReference",QJsonObject{{"key","step.png"}}}};
  const QJsonArray onPages{QJsonObject{{"historyId","page-1"},{"title","Reset a destination"},{"itemCount",3},{"deletable",true},{"state","uploaded"}}};
  std::unique_ptr<QDialog> dialog(HistoryWindow::deletionConfirmation(&parent,{{"targets",QJsonArray{QJsonObject{{"historyId","item-1"},{"receipt",receipt},{"onPages",onPages}}}}},{{"item-1","step.png"}},{}));
  auto* line=dialog->findChild<QLabel*>("deleteConfirmationPagesLine");QVERIFY(line);QVERIFY2(line->text().contains("Reset a destination"),qPrintable(line->text()));QVERIFY2(line->text().contains("which keeps its own copy"),qPrintable(line->text()));
  // A batch with the page itself names the one item also on another page, and says what stays visible if the page's deletion fails.
  const QJsonObject untitled{{"historyId","page-2"},{"title",""},{"itemCount",3},{"deletable",true},{"state","uploaded"}};
  const QJsonArray batch{QJsonObject{{"historyId","page-1"},{"receipt",receipt}},QJsonObject{{"historyId","item-1"},{"receipt",receipt},{"onPages",onPages}},QJsonObject{{"historyId","item-2"},{"receipt",receipt},{"onPages",QJsonArray{onPages.first(),untitled}}}};
  std::unique_ptr<QDialog> both(HistoryWindow::deletionConfirmation(&parent,{{"targets",batch}},{{"page-1","Reset a destination"},{"item-1","step.png"},{"item-2","forget-menu.png"}},{},0,{"page-1"}));
  QStringList lines;for(auto* label:both->findChildren<QLabel*>("deleteConfirmationPagesLine"))lines.append(label->text());
  QVERIFY2(lines.contains("forget-menu.png is also in an untitled album (3 items), which keeps its own copy. Delete that album to take it down."),qPrintable(lines.join('|')));
  QVERIFY2(lines.contains("If “Reset a destination” can't be deleted, the selected items stay visible on it."),qPrintable(lines.join('|')));
  // #2179 CodeRabbit: a selected page with a second copy (or a partial one) keeps it even when its deletion succeeds,
  // and the confirmation says so: selected on its own, or with an item on it.
  const auto leftover=[&](const QJsonArray& targets,const QHash<QString,QString>& titles){std::unique_ptr<QDialog> d(HistoryWindow::deletionConfirmation(&parent,{{"targets",targets}},titles,{},0,{"page-1"}));
   QStringList out;for(auto* label:d->findChildren<QLabel*>("deleteConfirmationPagesLine"))out.append(label->text());return out;};
  const auto alone=leftover({QJsonObject{{"historyId","page-1"},{"receipt",receipt},{"page",true},{"secondCopy",true}}},{{"page-1","Reset a destination"}});
  QVERIFY2(alone.contains("“Reset a destination” may have a second copy put.gd can't delete, which deleting it doesn't take down."),qPrintable(alone.join('|')));
  const auto withItem=leftover({QJsonObject{{"historyId","page-1"},{"receipt",receipt},{"page",true},{"partialCopy",true}},QJsonObject{{"historyId","item-1"},{"receipt",receipt},{"onPages",onPages}}},{{"page-1","Reset a destination"},{"item-1","step.png"}});
  QVERIFY2(withItem.contains("If “Reset a destination” can't be deleted, the selected item stays visible on it."),qPrintable(withItem.join('|')));
  QVERIFY2(withItem.contains("“Reset a destination” may have a partial copy put.gd can't delete, which deleting it doesn't take down."),qPrintable(withItem.join('|')));
  // On several pages, the item asks to delete only the pages put.gd can delete, and names what to do about the rest.
  auto unsure=untitled;unsure["state"]="unknown";unsure["deletable"]=false;unsure["destinationLabel"]="Archive";auto kept=onPages.first().toObject();kept["historyId"]="page-3";kept["title"]="Onboarding";kept["deletable"]=false;kept["destinationLabel"]="Proton Drive";
  std::unique_ptr<QDialog> several(HistoryWindow::deletionConfirmation(&parent,{{"targets",QJsonArray{QJsonObject{{"historyId","item-1"},{"receipt",receipt},{"onPages",QJsonArray{onPages.first(),unsure,kept}}}}}},{{"item-1","step.png"}},{}));
  QCOMPARE(several->findChild<QLabel*>("deleteConfirmationPagesLine")->text(),QString("It's also in albums (“Reset a destination”, an untitled album (3 items) and “Onboarding”), which keep their own copies. Delete “Reset a destination” to remove it from that album. put.gd can't delete “Onboarding” from Proton Drive. The upload status of the untitled album (3 items) is unknown. Check Archive."));
 }
 // A link whose object was removed is never offered for copying.
 // An uploaded file whose link was not confirmed is finished by one click: the link-only
 // retry for exactly its operation, which makes the link once and uploads nothing (#1496).
 void unconfirmedLinkIsFinishedInOneClick(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<LinkStepFixture>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(provider->shares.load(),1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  // As after a crash in the link step: the operation is interrupted, not partial (m74 acceptance, #1512).
  {HistoryStore ledger(operations.databasePath());auto op=ledger.operation(ledger.recent(1).first().toObject()["id"].toString());QCOMPARE(op.stateName(),QString("partial"));op.restore(OperationState::Interrupted);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1100,700);window.show();fixture.server.setUiCommand([&](const QString& name,const QJsonObject& p,JsonReply reply){QCOMPARE(name,QString("history"));window.command(p,std::move(reply));});
  auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),1);
  const auto row=model->record(0);const auto itemId=row["id"].toString(),operationId=row["operationId"].toString();
  QCOMPARE(model->index(0).data(HistoryModel::PrimaryActionRole).toString(),QString("Finish share link"));QCOMPARE(HistoryModel::statusText(row),QString("Share link not finished"));
  PUTGD_TRY_COMPARE(window.historyState()["finishableIds"].toArray(),QJsonArray{itemId});
  // The pane keeps the state when the file has no local copy (m74 acceptance, #1512).
  selectRow(list,0);auto paneSays=[&](const QString& text){for(auto* label:window.findChildren<QLabel*>())if(label->isVisible()&&label->text().contains(text))return true;return false;};PUTGD_TRY_VERIFY(paneSays("Share link not finished. No local copy"));
  QJsonObject retry;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& p){if(method=="operation.retry")retry=p;};provider->loseReply=false;
  auto drive=[&](const QJsonObject& p){bool done=false;Error error;fixture.client.request("ui.history",p,&window,[&](Error e,QJsonObject){error=e;done=true;});PUTGD_TRY_VERIFY(done);QVERIFY2(!error,qPrintable(error.message));};
  drive({{"action","select"},{"ids",QJsonArray{itemId}}});drive({{"action","finishShareLink"}});
  PUTGD_TRY_COMPARE(retry["scope"].toString(),QString("sharing"));QCOMPARE(retry["id"].toString(),operationId);
  PUTGD_TRY_COMPARE(provider->shares.load(),2);PUTGD_TRY_VERIFY(model->linkAvailable(0));PUTGD_TRY_VERIFY(window.historyState()["finishableIds"].toArray().isEmpty());
  QCOMPARE(provider->storage.uploads.load(),1);QCOMPARE(provider->inspections.load(),1);
 }
 // Finish share link is offered only when the retry would do nothing but links; the
 // operation's own items count, so a file hidden by a filter or page still blocks it.
 void finishShareLinkNeedsEveryUploadDone(){
  const QJsonObject file{{"id","file-a"},{"operationId","op"},{"uploadStatus","uploaded"},{"shareStatus","unknown"},{"shareIntent","create"},{"linkFinishable",true},{"receipt",QJsonObject{}}};
  auto row=[](QJsonObject first,const QJsonArray& files,const QJsonObject& operation={}){first["records"]=files;if(!operation.isEmpty())first["operation"]=operation;return first;};
  QCOMPARE(HistoryModel::finishShareLabel(row(file,{file})),QString("Finish share link"));
  auto second=file;second["id"]="file-b";QCOMPARE(HistoryModel::finishShareLabel(row(file,{file,second})),QString("Finish share links"));
  const QJsonObject hidden{{"uploadStatus","failed"},{"shareStatus","not_requested"}};QVERIFY(!HistoryModel::finishShareLink(row(file,{file},{{"state","completed"},{"items",QJsonArray{file,hidden}}})));
  QVERIFY(!HistoryModel::finishShareLink(row(file,{file},{{"state","running"},{"items",QJsonArray{file}}})));
  auto changed=file;changed["shareStatus"]="changed";changed["linkFinishable"]=false;QVERIFY(!HistoryModel::finishShareLink(row(changed,{changed})));
  QCOMPARE(HistoryModel::statusText(row(changed,{changed})),QString("Share link changed"));
  auto noIntent=file;noIntent["shareIntent"]="";noIntent["linkFinishable"]=false;QCOMPARE(HistoryModel::statusText(row(noIntent,{noIntent})),QString("Share link status unknown"));
 }
 // #2436: an uploaded page whose link wasn't given out says so, also when a sibling's link was copied.
 void withheldPageLinkIsSaidEvenWhenASiblingCopied(){
  const QJsonObject file{{"id","file-a"},{"operationId","op"},{"uploadStatus","uploaded"},{"shareStatus","shared"},{"error",QJsonObject{{"code","page_link_insecure"},{"message","The destination answered with a plain http link."}}},{"receipt",QJsonObject{}}};
  auto row=file;row["records"]=QJsonArray{file};row["operation"]=QJsonObject{{"state","completed"},{"copyStatus","copied"},{"items",QJsonArray{file}}};
  QCOMPARE(HistoryModel::statusText(row),QString("Uploaded · Link not given out (plain http)"));
 }
 // #2449: the details pane's Link row says a withheld link wasn't given out, not that none was requested.
 // The inspector's Upload, Local copy, Link and Remote file rows leave out what the outcome line already says. That
 // is read from the facts' keys: across every state below the rows are the ones the old word search showed, and
 // rewording every fact changes none of them.
 void inspectorRowsFollowFactKeysNotWords(){
  namespace words=strings::history;using Row=HistoryModel::InspectorRow;
  QTemporaryFile file;QVERIFY(file.open());
  const QHash<QString,QString> uploads{{"uploaded",words::window::upload_uploaded()},{"local_only",words::window::local_capture()},{"pending",words::window::waiting_to_upload()},{"uploading",words::window::uploading_2()},{"failed",words::window::upload_failed()},{"unknown",words::window::upload_status_unknown()},{"not_requested",words::window::no_upload_requested()}};
  const QHash<QString,QString> copies{{"saved",words::window::saved()},{"disabled",words::window::no_local_copy_requested()},{"failed",words::window::local_save_failed()},{"pending",words::window::waiting_local_save()}};
  const QHash<QString,QString> sharing{{"shared",words::window::link_created()},{"not_requested",words::window::no_share_link_requested()},{"private",words::window::private_upload()},{"pending",words::window::creating_share_link()},{"revoked",words::window::link_revoked()},{"failed",words::window::sharing_failed()},{"unknown",words::window::share_link_status_unknown()},{"changed",words::window::share_link_changed()}};
  const auto linkWord=[&](const QJsonObject& data){return data["uploadStatus"]=="failed"&&data["receipt"].toObject()["objectReference"].toObject().isEmpty()?words::window::not_created_upload_failed():data["linkRefreshable"].toBool()?words::window::expired_refreshes_on_copy():data["linkAvailable"].toBool()?words::window::link_created():data["uploadStatus"]=="uploaded"&&data["error"].toObject()["code"]=="page_link_insecure"?words::window::not_given_out_plain_http():data["linkFinishable"].toBool()?words::window::share_link_not_finished():sharing.value(data["shareStatus"].toString(),words::window::not_recorded());};
  // The rows a single item shows, with said deciding what the outcome line says.
  const auto rows=[&](const QJsonObject& data,const std::function<bool(Row)>& said){
   const auto local=data["local"].toObject();QList<bool> shown;
   shown<<(data["uploadStatus"]!="local_only"&&!data["linkAvailable"].toBool()&&!said(Row::Upload)&&HistoryModel::remoteStateText(data).isEmpty());
   shown<<(!HistoryModel::localCopyUnavailable(data)&&!said(Row::LocalCopy));
   shown<<(data["uploadStatus"]!="local_only"&&!data["linkAvailable"].toBool()&&!said(Row::Link));
   shown<<(!QStringList{"present","not_requested"}.contains(data["remoteStatus"].toString())&&!said(Row::Remote));
   return shown;};
  // How the window decided before: by finding each row's words in the outcome line's text.
  const auto byWords=[&](const QJsonObject& data,const QString& text){return [&data,text,&uploads,&copies,&linkWord](Row row){
   const auto remote=HistoryModel::remoteStateText(data);const bool remoteSaid=!remote.isEmpty()&&text.contains(remote);
   switch(row){
    case Row::Upload:return text.contains(uploads.value(data["uploadStatus"].toString(),words::window::not_recorded()),Qt::CaseInsensitive);
    case Row::LocalCopy:{const auto local=data["local"].toObject();return (local["status"]=="saved"&&text.contains(words::status::saved_locally()))||text.contains(copies.value(local["status"].toString(),words::window::not_recorded()),Qt::CaseInsensitive);}
    case Row::Link:return text.contains(words::model::upload_failed())||remoteSaid||text.contains(linkWord(data),Qt::CaseInsensitive);
    case Row::Remote:return remoteSaid;}
   return false;};};
  const auto byKeys=[](const QJsonObject& data,const QList<HistoryModel::Fact>& facts){const auto said=HistoryModel::saidKeys(facts,data);return [&data,said](Row row){return HistoryModel::inspectorRowSaid(row,data,said,HistoryModel::inspectorLink(data));};};
  int checked=0,withRows=0;
  for(const QString upload:{"uploaded","pending","uploading","failed","unknown","not_requested","local_only","cancelled"})
   for(const QString local:{"saved","missing","failed","pending","disabled"})
    for(const QString share:{"shared","not_requested","private","pending","revoked","failed","unknown","changed","finishable"})
     for(const QString remote:{"present","not_requested","removed","failed","unknown","changed","pending","version_retained"})
      for(const QString phase:{"completed","queued","uploading","sensitive_text_found","failed","insecure"})
       for(const QString copy:{"copied","suppressed"})
        for(const bool linkAvailable:{false,true}){
         QJsonObject data{{"id","item"},{"name","shot.png"},{"mime","image/png"},{"category","images"},{"uploadStatus",upload},{"shareStatus",share=="finishable"?QString("not_requested"):share},{"linkFinishable",share=="finishable"},{"remoteStatus",remote},{"linkAvailable",linkAvailable},
          {"local",QJsonObject{{"status",local=="missing"?QString("saved"):local},{"path",local=="missing"?QString("/nonexistent/shot.png"):file.fileName()}}}};
         if(phase=="insecure")data["error"]=QJsonObject{{"code","page_link_insecure"}};
         const bool running=phase=="queued"||phase=="uploading"||phase=="sensitive_text_found";
         data["operation"]=QJsonObject{{"action","region"},{"state",running?QString("running"):phase=="failed"?QString("failed"):QString("completed")},{"phase",running?phase:QString()},{"copyStatus",copy}};
         const auto facts=HistoryModel::statusFacts(data);
         const auto expected=rows(data,byWords(data,HistoryModel::joined(facts)));
         QCOMPARE(rows(data,byKeys(data,facts)),expected);
         auto reworded=facts;for(auto& fact:reworded)fact.text=QStringLiteral("Reworded ")+fact.text.toUpper();
         QCOMPARE(rows(data,byKeys(data,reworded)),expected);
         ++checked;withRows+=expected.contains(true);
        }
  QVERIFY(checked>60000);QVERIFY(withRows>0);
  // Spot checks: an uploaded file whose line says Uploaded has no Upload row; a private upload keeps its Link row.
  QJsonObject uploaded{{"uploadStatus","uploaded"},{"shareStatus","private"},{"remoteStatus","present"},{"local",QJsonObject{{"status","disabled"}}},{"operation",QJsonObject{{"action","region"},{"state","completed"}}}};
  const auto said=HistoryModel::saidKeys(HistoryModel::statusFacts(uploaded),uploaded);
  QVERIFY(HistoryModel::inspectorRowSaid(Row::Upload,uploaded,said));
  QVERIFY(!HistoryModel::inspectorRowSaid(Row::Link,uploaded,said,HistoryModel::inspectorLink(uploaded)));
  QVERIFY(!HistoryModel::inspectorRowSaid(Row::Upload,uploaded,{}));
 }
 void withheldLinkRowSaysNotGivenOut(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="withheld-operation";op.created="2026-12-08T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();
   OperationItem item;item.artifact.id="withheld-item";item.artifact.name="secret.txt";item.artifact.mime="text/plain";item.artifact.category="files";item.uploadStatus="uploaded";item.shareStatus="not_requested";
   item.receipt.directUrl="http://files.example.invalid/f/k3Xq9vTa2mPw.html";item.error={"page_link_insecure","The destination answered with a plain http link.",{}};
   item.encrypt={{"status","encrypted"},{"form","inline"},{"key",""},{"keyForgotten",true}};op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();
  auto* list=window.findChild<QListView*>("historyList");PUTGD_TRY_COMPARE(list->model()->rowCount(),1);selectRow(list,0);
  auto* summary=window.findChild<QWidget*>("historySummary");(void)waitFor([&]{return summary->accessibleDescription().contains("Link: Not given out (plain http)");},5000);
  QVERIFY2(summary->accessibleDescription().contains("Link: Not given out (plain http)"),qPrintable(summary->accessibleDescription()));
  QVERIFY(!summary->accessibleDescription().contains("No share link requested"));
 }
 // The tray counts an unknown-outcome upload as failed and opens Failed uploads:
 // that page lists it and its sidebar count includes it (#1539).
 void failedUploadsListAndCountUnknownOutcomes() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());for(const auto& status:QStringList{"uploaded","failed","unknown"}){Operation op;op.id="operation-"+status;op.created="2026-11-14T00:00:00.000Z";op.restore(status=="unknown"?OperationState::Interrupted:OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id="item-"+status;item.artifact.name=status+".png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus=status;op.items.append(item);QVERIFY(!ledger.saveOperation(op));}}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();window.showFailedUploads();
  auto* list=window.findChild<QListView*>("historyList");PUTGD_TRY_COMPARE(list->model()->rowCount(),2);
  for(int row=0;row<2;++row){const auto record=qobject_cast<HistoryModel*>(list->model())->record(row);QVERIFY(HistoryModel::failed(record));QVERIFY(HistoryModel::retryUpload(record));QVERIFY(HistoryModel::statusText(record).startsWith("Upload failed"));}
  auto* categories=window.findChild<QListWidget*>("historyCategories");PUTGD_TRY_COMPARE(categories->item(5)->data(Ui::NavigationDelegate::TrailingRole).toString(),QString("2"));
 }
 // A refused request that stored no file is a row of All items, so All items counts it (#2430, k72 recheck).
 void allItemsCountsRowsWithoutAFile() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());
   Operation stored;stored.id="operation-stored";stored.action="files";stored.created=QDateTime::currentDateTimeUtc().addSecs(-60).toString(Qt::ISODateWithMs);stored.restore(OperationState::Completed);stored.settings=settings.snapshot();
   OperationItem item;item.artifact.id="file-stored";item.artifact.name="kept.png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";stored.items.append(item);QVERIFY(!ledger.saveOperation(stored));
   Operation refused;refused.id="operation-refused";refused.action="files";refused.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);refused.settings=settings.snapshot();
   refused.error=ruleRefusal({"files_rejected","gone.txt was moved or deleted. Select it again from where it is now.",{{"selected",QJsonObject{{"count",1}}}}});
   refused.restore(OperationState::Failed);QVERIFY(!ledger.saveOperation(refused));
   Operation cancelled;cancelled.id="operation-cancelled";cancelled.action="region";cancelled.created=QDateTime::currentDateTimeUtc().addDays(-1).toString(Qt::ISODateWithMs);cancelled.settings=settings.snapshot();
   cancelled.cancelled=true;cancelled.restore(OperationState::Cancelled);QVERIFY(!ledger.saveOperation(cancelled));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();
  auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),2);
  QCOMPARE(model->allNoFileRows(),1);
  auto* categories=window.findChild<QListWidget*>("historyCategories");PUTGD_TRY_COMPARE(categories->item(0)->data(Ui::NavigationDelegate::TrailingRole).toString(),QString("2"));
  PUTGD_TRY_COMPARE(window.findChild<QWidget*>("historyCount")->accessibleName(),QString("2 items"));
  // Every number on the screen agrees: the day's count and the pager's range and total count it too.
  PUTGD_TRY_COMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),QString("2 items"));
  PUTGD_TRY_COMPARE(window.findChild<QLabel*>("historyPagePosition")->accessibleName(),QString("Items 1–2 of 2"));
  // Include cancelled shows a cancelled capture that stored nothing: every count takes it in, and gives it back (S13, S14).
  auto* include=window.findChild<QCheckBox*>("historyShowCancelled");QVERIFY(include);
  include->setChecked(true);PUTGD_TRY_COMPARE(model->rowCount(),3);
  PUTGD_TRY_COMPARE(categories->item(0)->data(Ui::NavigationDelegate::TrailingRole).toString(),QString("3"));
  PUTGD_TRY_COMPARE(window.findChild<QWidget*>("historyCount")->accessibleName(),QString("3 items"));
  PUTGD_TRY_COMPARE(window.findChild<QLabel*>("historyPagePosition")->accessibleName(),QString("Items 1–3 of 3"));
  // On a day no file shows, it still has its day's count (S15).
  const auto dayOf=[&](const QString& id){for(int row=0;row<model->rowCount();++row)if(model->record(row)["id"].toString()==id)return model->index(row).data(HistoryModel::DayCountRole).toString();return QString("missing");};
  PUTGD_TRY_COMPARE(dayOf("operation:operation-cancelled"),QString("1 item"));
  include->setChecked(false);PUTGD_TRY_COMPARE(model->rowCount(),2);
  PUTGD_TRY_COMPARE(categories->item(0)->data(Ui::NavigationDelegate::TrailingRole).toString(),QString("2"));
  PUTGD_TRY_COMPARE(window.findChild<QWidget*>("historyCount")->accessibleName(),QString("2 items"));
 }
 // #2287: four images from one file-manager upload are four History rows, each with its own file. Retry upload
 // re-runs the whole upload, so a file's row says how many uploads it starts and names the others.
 void eachFileOfAnUploadHasItsOwnRow() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  const QStringList statuses{"uploaded","failed","failed","unknown"};
  {HistoryStore ledger(operations.databasePath());
   Operation batch;batch.id="operation-batch";batch.action="files";batch.created="2026-12-02T22:59:24.000Z";batch.restore(OperationState::Partial);batch.settings=settings.snapshot();
   for(int i=0;i<statuses.size();++i){OperationItem item;item.artifact.id=QString("file-%1").arg(i);item.artifact.name=QString("photo-%1.png").arg(i);item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=1000+i;item.uploadStatus=statuses[i];batch.items.append(item);}
   QVERIFY(!ledger.saveOperation(batch));
   Operation single;single.id="operation-single";single.action="files";single.created="2026-12-02T22:00:00.000Z";single.restore(OperationState::Failed);single.settings=settings.snapshot();
   OperationItem item;item.artifact.id="file-single";item.artifact.name="single.png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="failed";single.items.append(item);QVERIFY(!ledger.saveOperation(single));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();
  auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),5);
  QStringList names;QHash<QString,QJsonObject> rows;
  for(int row=0;row<model->rowCount();++row){const auto r=model->record(row);QCOMPARE(r["records"].toArray().size(),1);QCOMPARE(r["records"].toArray().first().toObject()["id"],r["id"]);names.append(r["name"].toString());rows.insert(r["id"].toString(),r);}
  names.sort();QCOMPARE(names,(QStringList{"photo-0.png","photo-1.png","photo-2.png","photo-3.png","single.png"}));
  // The uploaded file offers its link, never a Retry; a failed one offers the Retry of all three that didn't upload.
  QVERIFY(!HistoryModel::retryUpload(rows["file-0"]));QVERIFY(HistoryModel::retryScope(rows["file-0"]).isEmpty());
  for(const auto& id:{QString("file-1"),QString("file-2"),QString("file-3")}){
   QCOMPARE(HistoryModel::retryUploadLabel(rows[id]),QString("Retry 3 uploads"));
   QCOMPARE(HistoryModel::retryScope(rows[id]),QString("Retry sends all 3 files from this upload that didn't upload: photo-1.png, photo-2.png, photo-3.png."));}
  for(int row=0;row<model->rowCount();++row)if(model->record(row)["id"]=="file-1")QCOMPARE(model->index(row).data(HistoryModel::PrimaryActionRole).toString(),QString("Retry 3 uploads"));
  // A row's action is a kind (PrimaryKindRole), and its words are only that kind's label: code decides by the kind, so
  // rewording a button can't change what it does. A failed file's click starts the retry, whatever its button says.
  for(int row=0;row<model->rowCount();++row){const auto index=model->index(row);const auto kind=HistoryModel::RowAction(index.data(HistoryModel::PrimaryKindRole).toInt());
   QCOMPARE(index.data(HistoryModel::PrimaryActionRole).toString(),HistoryModel::actionLabel(kind,model->record(row)));
   if(model->record(row)["id"]=="file-0")QVERIFY(kind!=HistoryModel::RowAction::RetryUpload);else QCOMPARE(kind,HistoryModel::RowAction::RetryUpload);}
  QStringList dispatched;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){dispatched.append(method);};
  for(int row=0;row<model->rowCount();++row)if(model->record(row)["id"]=="file-1"){
   auto* item=QAccessible::queryAccessibleInterface(list)->child(row);QVERIFY(item&&item->actionInterface());
   item->actionInterface()->doAction(model->index(row).data(HistoryModel::PrimaryActionRole).toString());PUTGD_TRY_VERIFY(dispatched.contains("operation.retry"));}
  // A file uploaded on its own keeps the plain label and needs no note.
  QCOMPARE(HistoryModel::retryUploadLabel(rows["file-single"]),QString("Retry upload"));QVERIFY(HistoryModel::retryScope(rows["file-single"]).isEmpty());
 }
 // #2287: a file of a batch shows what happened to it, not to its batch: one waiting while another uploads, one done
 // while the rest run, and an uploaded one of a partly failed batch is uploaded, not failed.
 void aBatchFileShowsItsOwnState(){
  auto file=[](const QString& id,const QString& status,const QString& phase){QJsonObject progress;if(status=="uploading")progress={{"phase","uploading"},{"bytesTransferred",50},{"bytesTotal",100}};
   return QJsonObject{{"artifact",QJsonObject{{"id",id},{"name",id+".png"}}},{"uploadStatus",status},{"phase",phase},{"uploadProgress",progress}};};
  const QJsonArray items{file("a","uploading","uploading"),file("b","pending","queued"),file("c","uploaded","uploaded"),file("d","cancelled","cancelled")};
  auto row=[&](const QString& id,const QString& state,const QString& phase,const QJsonArray& all){QJsonObject item;for(const auto& v:all)if(v.toObject()["artifact"].toObject()["id"]==id)item=v.toObject();
   return QJsonObject{{"id",id},{"operationId","op"},{"name",id+".png"},{"uploadStatus",item["uploadStatus"]},{"operation",QJsonObject{{"id","op"},{"action","files"},{"state",state},{"phase",phase},{"items",all}}},{"item",item}};};
  QCOMPARE(HistoryModel::statusText(row("a","running","uploading",items)),QString("Uploading · 50%"));
  QCOMPARE(HistoryModel::statusText(row("b","running","uploading",items)),QString("Waiting to upload…"));
  QCOMPARE(HistoryModel::statusText(row("c","running","uploading",items)),QString("Uploaded"));
  QCOMPARE(HistoryModel::statusText(row("d","running","uploading",items)),QString("Cancelled"));
  QVERIFY(!HistoryModel::failed(row("c","running","uploading",items)));
  // The batch ended partly failed: the uploaded file is uploaded and offers no Retry; the failed one is failed.
  const QJsonArray ended{file("a","failed","failed"),file("c","uploaded","uploaded")};
  QVERIFY(!HistoryModel::failed(row("c","partial","failed",ended)));QVERIFY(!HistoryModel::retryUpload(row("c","partial","failed",ended)));
  QCOMPARE(HistoryModel::statusText(row("c","partial","failed",ended)),QString("Uploaded"));
  QVERIFY(HistoryModel::failed(row("a","partial","failed",ended)));QVERIFY(HistoryModel::retryUpload(row("a","partial","failed",ended)));
  // A transfer still preparing or finalizing is running work, with Cancel; settled phases equal the status.
  const QJsonArray preparing{file("a","uploading","preparing"),file("c","uploaded","uploaded")};
  QCOMPARE(HistoryModel::statusText(row("a","running","uploading",preparing)),QString("Uploading · 50%"));
  // A file cancelled on its own goes again with its partly failed batch's Retry; an uploaded file whose link failed
  // is partial, so it can Save diagnostics, but it is not sent again.
  const QJsonArray mixed{file("a","failed","failed"),file("d","cancelled","cancelled"),file("c","uploaded","uploaded")};
  QVERIFY(HistoryModel::retryUpload(row("d","partial","failed",mixed)));QCOMPARE(HistoryModel::retryUploadLabel(row("d","partial","failed",mixed)),QString("Retry 2 uploads"));
  auto linkFailed=file("c","uploaded","uploaded");linkFailed["shareStatus"]="failed";const QJsonArray shared{file("a","uploaded","uploaded"),linkFailed};
  QVERIFY(HistoryModel::failed(row("c","partial","partial",shared)));QVERIFY(!HistoryModel::failed(row("a","partial","partial",shared)));
  // OperationService leaves settled phases stale (an uploaded file at "shared", a failed one at "preflight") and sets the
  // batch's own phase to the furthest file phase ("preparing", "finalizing"): only real work keeps a file running.
  auto shared2=file("c","uploaded","shared");auto stuck=file("e","skipped","preflight");
  const QJsonArray running{file("a","uploading","preparing"),shared2,stuck};
  QCOMPARE(HistoryModel::statusText(row("c","running","preparing",running)),QString("Uploaded"));
  QVERIFY(!HistoryModel::statusText(row("e","running","preparing",running)).contains("Checking"));
  QCOMPARE(HistoryModel::statusText(row("a","running","preparing",running)),QString("Uploading · 50%"));
  auto sharing=file("c","uploaded","sharing");QCOMPARE(HistoryModel::statusText(row("c","running","sharing",QJsonArray{sharing,file("a","uploading","uploading")})),QString("Creating share link…"));
  // A Retry keeps a failed or unknown file's status while it goes through preflight and waits for a slot: still running.
  QCOMPARE(HistoryModel::statusText(row("e","running","preflight",QJsonArray{file("e","failed","preflight"),file("f","unknown","queued")})),QString("Checking destination…"));
  QCOMPARE(HistoryModel::statusText(row("f","running","preflight",QJsonArray{file("e","failed","preflight"),file("f","unknown","queued")})),QString("Waiting to upload…"));
  // A Retry waiting for its slot changes only the operation's phase: its failed file waits with it, and can be cancelled.
  const auto queued=row("e","running","queued",QJsonArray{file("e","failed","failed"),file("c","uploaded","uploaded")});
  QCOMPARE(HistoryModel::statusText(queued),QString("Waiting to upload…"));QVERIFY(HistoryModel::cancellable(queued));
  QVERIFY(!HistoryModel::cancellable(row("c","running","queued",QJsonArray{file("e","failed","failed"),file("c","uploaded","uploaded")})));
  // Mid-run, a sibling waiting for an upload slot makes the operation "queued" too: a file that already failed stays settled.
  const auto slotWait=row("e","running","queued",QJsonArray{file("e","failed","failed"),file("g","pending","queued")});
  QVERIFY(!HistoryModel::cancellable(slotWait));QVERIFY(HistoryModel::statusText(slotWait).startsWith("Upload failed"));
  // #2296: a skipped sibling left at a stale "preflight" is settled: the failed file still waits with its queued Retry.
  const auto staleSibling=row("e","running","queued",QJsonArray{file("e","failed","failed"),file("k","skipped","preflight")});
  QVERIFY(HistoryModel::cancellable(staleSibling));QCOMPARE(HistoryModel::statusText(staleSibling),QString("Waiting to upload…"));
  // A skipped sibling left at "reconciling" after a name collision is settled too.
  QVERIFY(HistoryModel::cancellable(row("e","running","queued",QJsonArray{file("e","failed","failed"),file("k","skipped","reconciling")})));
  // An unknown or cancelled sibling waiting for an upload slot is live work: the file that already failed stays settled.
  for(const auto& waiting:{QString("unknown"),QString("cancelled")})
   QVERIFY(!HistoryModel::cancellable(row("e","running","queued",QJsonArray{file("e","failed","failed"),file("w",waiting,"queued")})));
  // Cancel on a file of a batch stops only that file, and every place it shows says so; a single upload keeps its labels.
  QCOMPARE(HistoryModel::cancelLabel(queued,true),QString("Cancel this file"));QCOMPARE(HistoryModel::cancelLabel(queued,false),QString("Cancel this file"));
  const QJsonObject single{{"id","s"},{"operationId","one"},{"operation",QJsonObject{{"id","one"},{"state","running"},{"phase","uploading"}}}};
  QCOMPARE(HistoryModel::cancelLabel(single,true),QString("Cancel operation"));QCOMPARE(HistoryModel::cancelLabel(single,false),QString("Cancel this upload"));
  QCOMPARE(HistoryModel::cancelFeedback(true),QString("Cancelling this file; the other files go on"));QCOMPARE(HistoryModel::cancelFeedback(false),QString("Cancellation requested"));
  // An unknown link is partial too, as OperationService judges it.
  auto unknownLink=file("c","uploaded","uploaded");unknownLink["shareStatus"]="unknown";
  QVERIFY(HistoryModel::failed(row("c","partial","partial",QJsonArray{file("a","uploaded","uploaded"),unknownLink})));
  // Once the operation left the recent list, the batch summary's state keeps a file cancelled on its own retryable.
  QJsonObject aged{{"id","d"},{"operationId","op"},{"uploadStatus","cancelled"},{"batch",QJsonObject{{"files",3},{"state","partial"},{"retry",2},{"retryFiles",QJsonArray{}},{"links",0},{"localResults",0}}}};aged["records"]=QJsonArray{aged};
  QVERIFY(HistoryModel::retryUpload(aged));QCOMPARE(HistoryModel::retryUploadLabel(aged),QString("Retry 2 uploads"));
  // Without the operation, the resident's bounded batch summary counts what a Retry would send.
  QJsonArray first;for(int i=0;i<10;++i)first.append(QJsonObject{{"id",QString("f%1").arg(i)},{"name",QString("f%1.png").arg(i)}});
  QJsonObject lone{{"id","f0"},{"operationId","op"},{"uploadStatus","failed"},{"batch",QJsonObject{{"files",10000},{"retry",9000},{"retryFiles",first},{"links",0},{"localResults",0}}}};lone["records"]=QJsonArray{lone};
  QCOMPARE(HistoryModel::retryUploadLabel(lone),QString("Retry 9000 uploads"));QVERIFY(HistoryModel::retryScope(lone).endsWith("f9.png, 8990 more."));
 }
 // A file name with no break opportunity wraps inside the details pane rather than
 // widening it past the window, where its close button and Copy link were cut off.
 void unbrokenFileNameStaysInsideTheDetailsPane() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  // A hyphen never breaks before a digit, so the whole name is one run.
  const QString name="Tier1-0fdcf967b2bf47e781b6d9903002e2230fdcf967b2bf47e781b6d9903002e223";
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="long-name";op.created="2026-11-19T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id="long-name-item";item.artifact.name=name+".png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1280,746);window.show();
  auto* list=window.findChild<QListView*>("historyList");PUTGD_TRY_COMPARE(list->model()->rowCount(),1);selectRow(list,0);
  auto* title=window.findChild<QLabel*>("historyTitle");PUTGD_TRY_VERIFY(title->isVisible()&&title->text()==name);
  auto* pane=window.findChild<QScrollArea*>("historyInspectorScroll");auto* close=window.findChild<QToolButton*>("historyDetailsClose");
  PUTGD_TRY_VERIFY(close->isVisible());
  // The name alone is wider than the pane, so it has to wrap inside it.
  QVERIFY(QFontMetrics(title->font()).horizontalAdvance(name)>pane->viewport()->width());
  // Nothing in the pane is laid out past its edge: its content fits and the close button shows.
  PUTGD_VERIFY_STEADY(pane->widget()->width()<=pane->viewport()->width()&&pane->viewport()->rect().contains(QRect(close->mapTo(pane->viewport(),QPoint()),close->size())),200);
  // The title wrapped onto more than one line and got the height to show all of them.
  QVERIFY(title->heightForWidth(title->width())>QFontMetrics(title->font()).height());
  QVERIFY(title->height()>=title->heightForWidth(title->width()));
 }
 // Responsive layout: the details pane takes a share of a wide window. Made narrower again, the pane
 // goes back to its width at the window's right edge and the list gets the rest (m74, 2026-12-02: the
 // splitter kept the wide slot, leaving an empty strip beside the pane and eliding the list).
 void detailsPaneFollowsTheWindowBothWays() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="shot";op.created="2026-11-19T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id="shot-item";item.artifact.name="Screenshot.png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);// Narrow enough for the pane's own width, wide enough that details stay beside the list at this text size.
  const QSize narrowSize(Ui::scaled(1060),Ui::scaled(680));HistoryWindow window(fixture.session);window.resize(narrowSize);window.show();
  auto* list=window.findChild<QListView*>("historyList");PUTGD_TRY_COMPARE(list->model()->rowCount(),1);selectRow(list,0);
  auto* pane=window.findChild<QScrollArea*>("historyInspectorScroll");auto* split=window.findChild<QSplitter*>("historySplitter");QVERIFY(pane&&split);PUTGD_TRY_VERIFY(pane->isVisible());
  const int narrow=pane->width();
  const auto atEdge=[&]{return pane->isVisible()&&pane->x()+pane->width()==split->width();};
  PUTGD_TRY_VERIFY(atEdge());
  window.resize(Ui::scaled(2400),Ui::scaled(1000));PUTGD_TRY_VERIFY(pane->width()>narrow&&atEdge());
  window.resize(narrowSize);PUTGD_TRY_COMPARE(pane->width(),narrow);PUTGD_VERIFY_STEADY(atEdge(),150);
  // #2258: the details fit the pane's viewport. Offscreen the pane's scroll bar doesn't show here; the
  // catalog's width sweep fails on the case where it does (history-list-1060).
  PUTGD_VERIFY_STEADY(pane->widget()->width()<=pane->viewport()->width(),150);
 }
 // #2182: a History row drags out as its saved local file, or as its live link when it
 // has no local copy; a row with neither starts no drag. A wrong kind or format order
 // fails silently in the drop target (a link where a file was wanted, nothing attached).
 void dragOutCarriesTheLocalFileOrTheLink() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  const auto localFile=d.filePath("shot one.png");{QImage image(8,8,QImage::Format_RGB32);image.fill(Qt::red);QVERIFY(image.save(localFile));}
  auto add=[&](const QString& id,const QString& created,const QString& localPath,const QString& link){HistoryStore ledger(operations.databasePath());Operation op;op.id="op-"+id;op.created=created;op.restore(OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id=id;item.artifact.name=id+".png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";if(!localPath.isEmpty()){item.local.status="saved";item.local.path=localPath;}item.receipt.directUrl=link;op.items.append(item);QVERIFY(!ledger.saveOperation(op));};
  add("local","2026-11-29T03:00:00.000Z",localFile,"https://example.invalid/local.png");add("remote","2026-11-29T02:00:00.000Z",{},"https://example.invalid/remote.png");add("gone","2026-11-29T01:00:00.000Z",d.filePath("deleted.png"),{});
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1100,700);window.show();
  auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),3);
  QVERIFY(list->dragEnabled());QCOMPARE(list->defaultDropAction(),Qt::CopyAction);
  QVERIFY(model->flags(model->index(0)).testFlag(Qt::ItemIsDragEnabled));QVERIFY(model->flags(model->index(1)).testFlag(Qt::ItemIsDragEnabled));
  auto drag=[&](const QStringList& ids,const QString& current,QJsonObject& result){window.command({{"action","select"},{"ids",QJsonArray::fromStringList(ids)}},[](Error,QJsonObject){});
   result={};bool done=false;fixture.client.request("ui.history",{{"action","dragPayload"},{"pressed",current}},&window,[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));result=r["drag"].toObject();done=true;});PUTGD_TRY_VERIFY(done);};
  fixture.server.setUiCommand([&](const QString&,const QJsonObject& p,JsonReply reply){window.command(p,std::move(reply));});
  // A saved local copy goes as the file, the URI list first, then the portal key; never Move.
  QJsonObject files,links,mixed,none;drag({"local"},"local",files);QVERIFY(!QTest::currentTestFailed());const auto fileUri=QUrl::fromLocalFile(localFile).toEncoded();
  QCOMPARE(files["kind"].toString(),QString("files"));QCOMPARE(files["actions"].toArray(),QJsonArray{"copy"});
  const auto formats=files["formats"].toArray();QCOMPARE(formats.first().toObject()["mime"].toString(),QString("text/uri-list"));QCOMPARE(formats.first().toObject()["text"].toString(),QString::fromUtf8(fileUri+"\r\n"));QCOMPARE(formats.size(),files["portal"].toBool()?2:1);  // the portal key only where the document portal runs
  QVERIFY(!QJsonDocument(files).toJson().contains("example.invalid"));
  {const auto payload=historydrag::build({model->record(0)});std::unique_ptr<QMimeData> data(historydrag::mimeData(payload,true));
   // No image bytes: Nautilus would save them re-encoded as "Dropped Image.png" instead of the file.
   QCOMPARE(data->formats(),QStringList({"text/uri-list","application/vnd.portal.filetransfer"}));QCOMPARE(data->urls(),QList<QUrl>{QUrl::fromLocalFile(localFile)});QVERIFY(!data->hasImage());}
  // No local copy: the live link, as a URI and as text.
  drag({"remote"},"remote",links);QCOMPARE(links["kind"].toString(),QString("links"));
  QCOMPARE(links["formats"].toArray(),QJsonArray({QJsonObject{{"mime","text/uri-list"},{"text","https://example.invalid/remote.png\r\n"}},QJsonObject{{"mime","text/plain"},{"text","https://example.invalid/remote.png"}}}));
  // The pressed row decides the kind; a selected row joins only with the same kind (a
  // links drag leaves out a file that has a local copy).
  drag({"local","remote"},"local",mixed);QCOMPARE(mixed["urls"].toArray(),QJsonArray{QString::fromUtf8(fileUri)});QCOMPARE(mixed["leftOut"].toInt(),1);QCOMPARE(mixed["leftOutReasons"].toObject()["linkOnly"].toInt(),1);
  drag({"local","remote"},"remote",mixed);QCOMPARE(mixed["urls"].toArray(),QJsonArray{"https://example.invalid/remote.png"});QCOMPARE(mixed["leftOut"].toInt(),1);QCOMPARE(mixed["leftOutReasons"].toObject()["localCopy"].toInt(),1);
  // A deleted local copy and no link: nothing to drag, and the row is not draggable.
  QVERIFY(!model->flags(model->index(2)).testFlag(Qt::ItemIsDragEnabled));
  drag({"gone"},"gone",none);QCOMPARE(none["kind"].toString(),QString("none"));QCOMPARE(none["reason"].toString(),QString("nothing_to_drag"));QCOMPARE(none["leftOutReasons"].toObject()["localCopy"].toInt()+none["leftOutReasons"].toObject()["linkOnly"].toInt()+none["leftOutReasons"].toObject()["nothing"].toInt(),none["leftOut"].toInt());QCOMPARE(none["leftOutReasons"].toObject()["nothing"].toInt(),1);
 }
 // #2179: a page row drags its link only, an encrypted page's key included, never a file, even when its
 // record names a file on disk: a dropped page file would hand over the bundle instead of the shared page.
 // The page goes through the store as an encrypted page operation, so the keyed link is the one History builds.
 void dragOutOfAPageCarriesOnlyItsLink() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  const auto bundle=d.filePath("bundle");{QFile f(bundle);QVERIFY(f.open(QIODevice::WriteOnly));f.write("x");}
  const auto key=QString("v1.")+"synthetic"+"-page-key";const QString url("https://example.invalid/Q7mz2PaX0bLk.html");
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="op-page";op.action="page";op.created="2026-11-29T03:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();
   OperationItem item;item.artifact.id="page-1";item.artifact.name="Reset a destination";item.artifact.mime="application/vnd.putgd.page";item.artifact.category="other";item.artifact.bytes=1;
   item.uploadStatus="uploaded";item.local.status="saved";item.local.path=bundle;item.receipt.directUrl=url;
   item.page=QJsonObject{{"manifest",QJsonObject{{"v",1},{"title","Reset a destination"},{"items",QJsonArray{QJsonObject{{"name","a.png"},{"type","image/png"},{"size",1},{"caption",""}}}}}},{"encrypted",true},{"contentBytes",1}};
   item.encrypt=QJsonObject{{"status","encrypted"},{"key",key}};op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryModel model(fixture.session);model.setQuery({});PUTGD_TRY_COMPARE(model.rowCount(),1);
  const auto record=model.record(0);const auto link=url+"#"+key;QCOMPARE(record["records"].toArray().first().toObject()["link"].toString(),link);
  const auto payload=historydrag::build({record});QCOMPARE(payload.kind,historydrag::Payload::Kind::Links);QCOMPARE(payload.urls,QList<QUrl>{QUrl(link)});
  std::unique_ptr<QMimeData> data(historydrag::mimeData(payload,true));
  QCOMPARE(data->formats(),QStringList({"text/uri-list","text/plain"}));QCOMPARE(data->text(),link);QCOMPARE(data->urls(),QList<QUrl>{QUrl(link)});
  QVERIFY(!data->data("text/uri-list").contains("file:"));
  // Beside a file row with a local copy, the page never becomes a file: a files drag leaves it out.
  const QJsonObject file{{"id","shot"},{"name","shot.png"},{"mime","image/png"},{"category","images"},{"local",QJsonObject{{"status","saved"},{"path",bundle}}}};
  const auto mixed=historydrag::build({file,record});QCOMPARE(mixed.kind,historydrag::Payload::Kind::Files);QCOMPARE(mixed.urls,QList<QUrl>{QUrl::fromLocalFile(bundle)});QCOMPARE(mixed.leftOutLinkOnly,1);
 }
 // #2179: a page whose upload was cancelled offers Edit page, never Edit as new page, which is for a page that was
 // shared. Without it the cancelled page offers no way back, and its items must be found and added again by hand.
 void cancelledPageOffersEditPage() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="op-page";op.action="page";op.created="2026-11-29T03:00:00.000Z";op.restore(OperationState::Cancelled);op.cancelled=true;op.settings=settings.snapshot();
   OperationItem item;item.artifact.id="page-1";item.artifact.name="Reset a destination";item.artifact.mime=HistoryModel::pageMime;item.artifact.category="other";item.artifact.bytes=1;item.local.status="disabled";item.uploadStatus="cancelled";item.phase="cancelled";
   item.page=QJsonObject{{"manifest",QJsonObject{{"v",1},{"title","Reset a destination"},{"items",QJsonArray{QJsonObject{{"name","a.png"},{"type","image/png"},{"size",1},{"caption",""}}}}}},{"contentBytes",1},{"built",true}};
   op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryModel model(fixture.session);model.setShowCancelled(true);model.setQuery({});PUTGD_TRY_COMPARE(model.rowCount(),1);
  const auto row=model.record(0);QVERIFY(HistoryModel::isPage(row));
  QCOMPARE(model.index(0).data(HistoryModel::PrimaryActionRole).toString(),QString("Edit album"));QCOMPARE(HistoryModel::pageRecovery(row),QString("Edit album"));QVERIFY(!HistoryModel::pageEditableAsNew(row));
 }
 // Council 2026-12-02: an untitled album is named by its item count. Albums shared before the rename say "Page · N
 // items": both prefixes are untitled, so an old row never reads as a title the user typed, and shows as an album.
 void untitledAlbumsKeepTheirNameUnderBothPrefixes() {
  const auto record=[](const QString& name,const QString& title){return QJsonObject{{"name",name},{"mime","application/vnd.putgd.page"},{"page",QJsonObject{{"manifest",QJsonObject{{"title",title},{"items",QJsonArray{}}}}}}};};
  QVERIFY(HistoryModel::untitledPage(record("Page · 3 items","")));QVERIFY(HistoryModel::untitledPage(record("Album · 3 items","")));
  QCOMPARE(HistoryModel::shownName(record("Page · 3 items","")),QString("Album · 3 items"));
  // A title the user typed stays as typed, whatever it says.
  QVERIFY(!HistoryModel::untitledPage(record("Page · 3 items","Page · 3 items")));QCOMPARE(HistoryModel::shownName(record("Page · 3 items","Page · 3 items")),QString("Page · 3 items"));
 }
 void offlineSearchUsesOriginalReceiptsAndRemovedLinksAreDisabled() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="synthetic-operation";op.created="2020-01-01T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id="old-item";item.artifact.name="old-image.png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";item.remoteStatus="removed";item.receipt.directUrl="https://example.invalid/original.png";op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryModel model(fixture.session);UiHistoryQuery query;query.search="old-image";model.setQuery(query);PUTGD_TRY_COMPARE(model.rowCount(),1);QVERIFY(!model.linkAvailable(0));
  HistoryWindow window(fixture.session);window.show();auto* list=window.findChild<QListView*>("historyList");PUTGD_TRY_COMPARE(list->model()->rowCount(),1);selectRow(list,0);PUTGD_TRY_VERIFY(!window.findChild<QPushButton*>("copyHistoryLink")->isEnabled());QCOMPARE(source.copies,0);
 }
};QTEST_MAIN(HistoryGui)
#include "test_history_view.moc"
