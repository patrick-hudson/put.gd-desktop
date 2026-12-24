// History actions that remove or cancel something: each reaches exactly the
// confirmed targets. Layout, copy and view states are left to acceptance and
// the rendered catalog, except a layout that puts a control out of reach.
#include <QSplitter>
#include <QVBoxLayout>
#include <QAccessible>
#include <QDateTime>
#include <QJsonDocument>
#include <QFile>
#include <QMimeData>
#include <memory>
#include <QApplication>
#include <QDialog>
#include <QFileDialog>
#include "ui/FileDialog.h"
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTimer>
#include <QToolButton>
#include <QStandardItemModel>
#include "Announcements.h"
#include "ui/HistoryDrag.h"
#include "ui/HistoryFilmstrip.h"
#include "ui/ViewState.h"
#include "ui/HistoryModel.h"
#include "core/Recovery.h"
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
 // A file that moves after selection is refused by page.addToDraft. Keep its
 // machine-readable reason in the reply, but explain it in the History notice.
 void albumNoticeExplainsMissingLocalCopy(){
  QTemporaryDir d;
  SettingsService settings(d.filePath("config.json"));
  QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;Source source;
  OperationService operations(d.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  const auto path=d.filePath("sample.png");
  QImage image(64,64,QImage::Format_RGB32);image.fill(Qt::blue);
  QVERIFY(image.save(path));
  {
   HistoryStore ledger(operations.databasePath());
   Operation op;op.id="sample";op.action="region";op.settings=settings.snapshot();
   op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
   op.restore(OperationState::Completed);
   OperationItem item;auto& file=item.artifact;
   file.id="sample-file";file.name="sample.png";file.mime="image/png";file.category="images";
   item.uploadStatus="local_only";item.local.status="saved";item.local.path=path;
   QFile original(path);QVERIFY(original.open(QIODevice::ReadOnly));file.bytes=original.size();
   file.sha256=QString::fromLatin1(QCryptographicHash::hash(original.readAll(),QCryptographicHash::Sha256).toHex());
   op.items.append(item);QVERIFY(!ledger.saveOperation(op));
  }
  HistoryService history(operations);PageService pages(operations);
  UiSessionFixture fixture(settings,operations,history);fixture.server.setPageService(&pages);
  HistoryWindow view(fixture.session);view.resize(1280,800);view.show();
  auto* list=view.findChild<QListView*>("historyList");
  auto* notice=view.findChild<QLabel*>("historyErrorNoticeText");
  QVERIFY(list&&notice);
  PUTGD_TRY_COMPARE(list->model()->rowCount(),1);
  selectRow(list,0);
  PUTGD_TRY_VERIFY(view.historyState()["pageShare"].toObject()["action"].toObject()["enabled"].toBool());
  Announcements heard;
  QVERIFY(QFile::rename(path,d.filePath("moved.png")));
  QJsonObject result;
  view.command({{"action","sharePage"}},[&](Error error,QJsonObject state){
   QVERIFY(!error);result=state["pageAdd"].toObject();
  });
  PUTGD_TRY_VERIFY(!result.isEmpty());
  QCOMPARE(result["leftOut"].toArray().size(),1);
  QCOMPARE(result["leftOut"].toArray().first().toObject()["reason"].toString(),QString("local_moved"));
  // The notice shows in History's floating feedback layer, which places and
  // shows itself on the next event-loop turn (Ui::floatingFeedback), so the
  // reply can arrive before the banner is on screen.
  QVERIFY(!view.historyState()["errorNotice"].toObject().isEmpty());
  PUTGD_TRY_VERIFY(notice->isVisible());
  QCOMPARE(notice->text(),QString("Nothing to add. sample.png (local copy moved or changed)."));
  if(Announcements::supported)PUTGD_TRY_COMPARE(Announcements::said().count(notice->text()),1);
 }
 void errorFactsKeepOpaqueMessagesAndSeparateAlbumAdvice(){
  const auto reason=QStringLiteral("Item (a. Select Edit page b, so c.png) changed! Try again.");
  const auto step=QStringLiteral("Recommencez ici !");
  auto error=recoveryError("page_item_changed",reason,step);
  QJsonObject row{{"operationId","op"},{"page",QJsonObject{}},{"uploadStatus","failed"},
                  {"records",QJsonArray{QJsonObject{}}},{"error",error.toJson()}};
  const auto displayed=[&]{return HistoryModel::statusFacts(row,{},HistoryModel::Presentation::Row);};
  QCOMPARE(displayed().value(1).text,reason);
  QCOMPARE(HistoryModel::statusFacts(row).value(1).text,reason+" "+step);
  error.details={};row["error"]=error.toJson();
  QCOMPARE(displayed().value(1).text,error.message);
  row.remove("page");
  QCOMPARE(displayed().value(1).text,error.message);
  error.message=HistoryModel::failureLabel(row);row["error"]=error.toJson();
  QCOMPARE(displayed().size(),1);
 }
 void feedbackDoesNotMoveTheWorkArea(){
  QWidget area;
  area.resize(720,460);
  auto* box=new QVBoxLayout(&area);
  auto* work=new QPushButton(&area);
  box->addWidget(work);
  auto* message=Ui::floatingFeedback(&area);
  area.show();
  PUTGD_TRY_VERIFY(work->isVisible());
  const auto position=work->geometry();
  Ui::feedback(message,strings::history::window::stored_link_copied());
  auto* dismiss=area.findChild<QToolButton*>("dismissFeedback");
  PUTGD_TRY_VERIFY(dismiss&&dismiss->isVisible());
  QCOMPARE(work->geometry(),position);
  dismiss->click();
  QVERIFY(!message->isVisible());
  Ui::feedback(message,strings::history::window::stored_link_copied());
  PUTGD_TRY_VERIFY(message->isVisible());
  Ui::feedback(message,{});
  QVERIFY(!message->isVisible());
  QCOMPARE(work->geometry(),position);
 }
 void filmstripKeepsSelectionAndVerifiesRetainedBytes(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));
  QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;Source source;
  OperationService operations(d.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  {
   HistoryStore ledger(operations.databasePath());
   for(int i=0;i<2;++i){
    Operation op;op.id=QString("frame%1").arg(i);op.action="region";
    op.created=QDateTime::currentDateTimeUtc().addSecs(-i).toString(Qt::ISODateWithMs);
    op.restore(OperationState::Completed);op.settings=settings.snapshot();
    OperationItem item;auto& file=item.artifact;
    file.id=QString("item%1").arg(i);file.name=file.id+".png";file.mime="image/png";file.category="images";
    item.uploadStatus="local_only";item.local.status="saved";item.local.path=d.filePath(file.name);
    QImage image(640,360,QImage::Format_RGB32);image.fill(Qt::blue);QVERIFY(image.save(item.local.path));
    QFile original(item.local.path);QVERIFY(original.open(QIODevice::ReadOnly));file.bytes=original.size();
    file.sha256=QString::fromLatin1(QCryptographicHash::hash(original.readAll(),QCryptographicHash::Sha256).toHex());
    original.close();file.previewPath=d.filePath(file.id+"-thumb.png");
    QVERIFY(image.scaled(120,68).save(file.previewPath));
    if(i){image.fill(Qt::red);QVERIFY(image.save(item.local.path));}
    op.items.append(item);QVERIFY(!ledger.saveOperation(op));
   }
  }
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
  HistoryWindow view(fixture.session);view.resize(1280,800);view.show();
  auto* strip=view.findChild<QListView*>("historyFilmstrip");
  auto* list=view.findChild<QListView*>("historyList");
  QVERIFY(strip);QCOMPARE(strip->selectionModel(),list->selectionModel());
  PUTGD_TRY_COMPARE(strip->model()->rowCount(),2);
  QCOMPARE(view.historyState()["view"].toString(),QString("list"));
  auto* controls=view.findChild<QWidget*>("historyHeader");QVERIFY(controls);
  const int top=controls->mapTo(&view,QPoint()).y();
  const auto change=[&](QString name){
   view.command({{"action","setView"},{"view",name}},[](Error error,QJsonObject){QVERIFY(!error);});
   QCOMPARE(view.historyState()["view"].toString(),name);
   const auto state=view.saveViewState();
   QVERIFY(!validateUiState({{"schemaVersion",1},{"history",state}}));
   PUTGD_TRY_COMPARE(controls->mapTo(&view,QPoint()).y(),top);
   HistoryWindow restored(fixture.session);
   QVERIFY(restored.restoreViewState(state));
   QCOMPARE(restored.historyState()["view"].toString(),name);
  };
  change("filmstrip");PUTGD_TRY_VERIFY(strip->isVisible());
  PUTGD_TRY_COMPARE(view.historyState()["previewSource"].toString(),QString("local"));
  strip->setFocus();QTest::keyClick(strip,Qt::Key_Right);
  PUTGD_TRY_COMPARE(view.historyState()["previewSource"].toString(),QString("thumbnail"));
  QCOMPARE(strip->currentIndex().row(),1);
  QTest::keyClick(strip,Qt::Key_Space);PUTGD_TRY_VERIFY(view.historyState()["previewExpanded"].toBool());
  QVERIFY(!QApplication::activeModalWidget());
  QVERIFY(!strip->isVisible());
  auto* enlarged=view.findChild<QPushButton*>("historyEnlargedStage");
  QVERIFY(enlarged&&enlarged->isVisible());
  QTest::keyClick(enlarged,Qt::Key_Left);
  PUTGD_TRY_COMPARE(view.historyState()["previewSource"].toString(),QString("local"));
  QCOMPARE(strip->currentIndex().row(),0);
  QVERIFY(enlarged->isVisible());
  QTest::keyClick(enlarged,Qt::Key_Right);
  PUTGD_TRY_COMPARE(view.historyState()["previewSource"].toString(),QString("thumbnail"));
  QVERIFY(enlarged->isVisible());
  QTest::keyClick(enlarged,Qt::Key_Escape);
  PUTGD_TRY_VERIFY(strip->isVisible()&&strip->hasFocus());
  QCOMPARE(strip->currentIndex().row(),1);
  auto* stage=view.findChild<QPushButton*>("historyStage");QVERIFY(stage);
  QTest::keyClick(stage,Qt::Key_Return);
  PUTGD_TRY_VERIFY(view.historyState()["previewExpanded"].toBool());
  view.command({{"action","closePreview"}},[](Error e,QJsonObject){QVERIFY(!e);});
  QVERIFY(!view.historyState()["previewExpanded"].toBool());
  change("gallery");QCOMPARE(list->currentIndex().row(),1);
  change("list");QVERIFY(!strip->isVisible());QCOMPARE(list->currentIndex().row(),1);
  PUTGD_TRY_VERIFY(view.historyState()["canExpandPreview"].toBool());
  view.command({{"action","expandPreview"}},[](Error e,QJsonObject){QVERIFY(!e);});
  auto* viewer=view.findChild<QDialog*>("historyExpandedPreview");
  QVERIFY(viewer&&viewer->isVisible());
  QCOMPARE(viewer->windowFlags().testFlag(Qt::FramelessWindowHint),Ui::WindowHeader::customFrame());
  QCOMPARE(viewer->findChildren<QWidget*>("documentName").size(),1);
  QTest::keyClick(viewer,Qt::Key_Escape);
  change("filmstrip");QCOMPARE(strip->currentIndex().row(),1);
  QTest::keyClick(stage,Qt::Key_Return);
  PUTGD_TRY_VERIFY(enlarged->isVisible());
  fixture.client.failOnce["history.list"]={"history_io","Synthetic read failure",{}};
  view.command({{"action","setFilter"},{"key","mime"},{"value","image/png"}},[](Error e,QJsonObject){QVERIFY(!e);});
  QVERIFY(view.findChild<QLabel*>("historyFiltering")->isVisible());
  QVERIFY(!enlarged->isVisible()&&!strip->isVisible()&&!stage->isVisible());
  PUTGD_TRY_VERIFY(view.findChild<QPushButton*>("historyRetryLoading")->isVisible());
  QVERIFY(!strip->isVisible()&&!stage->isVisible());
  view.command({{"action","retryLoading"}},[](Error e,QJsonObject){QVERIFY(!e);});
  PUTGD_TRY_VERIFY(strip->isVisible()&&stage->isVisible());
 }

 // #3754: Filmstrip uses the same fallback icon as Grid/List for every kind without a thumbnail.
 void filmstripFallbackIconMatchesGridForEveryKind(){
  auto makeAlbum=[](const QString& firstType){
   QJsonArray items;
   if(!firstType.isEmpty())items.append(QJsonObject{{"name","first"},{"type",firstType},{"size",10}});
   return QJsonObject{{"mime",HistoryModel::pageMime},{"category","other"},{"name","Album"},{"page",QJsonObject{{"manifest",QJsonObject{{"items",items}}}}}};
  };
  struct Case { QString label; QJsonObject record; bool failed; QString expectedIcon; };
  const QList<Case> cases{
   {"image",  QJsonObject{{"category","images"},{"name","shot.png"}}, false, "images"},
   {"video",  QJsonObject{{"category","videos"},{"name","clip.mp4"}}, false, "record"},
   {"text",   QJsonObject{{"category","text"},{"name","note.txt"}},   false, "clipboard"},
   {"file",   QJsonObject{{"category","other"},{"name","doc.pdf"}},   false, "document"},
   {"link",   QJsonObject{{"category","links"},{"name","Short link"}},false, "open-external"},
   {"album-image", makeAlbum("image/png"),  false, "images"},
   {"album-video", makeAlbum("video/mp4"),  false, "record"},
   {"album-text",  makeAlbum("text/plain"), false, "clipboard"},
   {"album-other", makeAlbum("application/pdf"), false, "document"},
   {"album-empty", makeAlbum({}),           false, "document"},
   {"failed-edit", QJsonObject{{"operation",QJsonObject{{"action","edit"},{"state","failed"}}},{"name","Region & edit capture"},{"records",QJsonArray{}}}, true, "document"},
  };

  HistoryFrame delegate;
  const QSize size=HistoryFrame::cell();
  const QRect box(4,3,size.width()-8,Ui::scaled(73));
  const QRect picture=box.adjusted(4,4,-4,-4);
  const int side=Ui::scaled(28);
  const QRect iconRect(picture.center()-QPoint(side/2,side/2),QSize(side,side));
  auto renderIconOnWell=[&](const QString& iconName){
   QImage img(size,QImage::Format_ARGB32_Premultiplied);
   img.fill(Theme::current().well);
   QPainter p(&img);
   Ui::icon(iconName).paint(&p,iconRect);
   return img.copy(iconRect);
  };
  const QImage textGlyph=renderIconOnWell("text");

  for(const auto& c:cases){
   QCOMPARE(historyFallbackIcon(c.record),c.expectedIcon);
   QStandardItemModel model(1,1);
   model.setData(model.index(0,0),c.record,HistoryModel::RecordRole);
   model.setData(model.index(0,0),c.failed,HistoryModel::FailedRole);
   QImage rendered(size,QImage::Format_ARGB32_Premultiplied);
   rendered.fill(Qt::transparent);
   QPainter painter(&rendered);
   QStyleOptionViewItem opt;
   opt.rect=QRect(QPoint(0,0),size);
   delegate.paint(&painter,opt,model.index(0,0));
   painter.end();
   const QImage actualCenter=rendered.copy(iconRect);
   const QImage expectedCenter=renderIconOnWell(c.expectedIcon);
   QVERIFY2(actualCenter==expectedCenter,qPrintable(c.label+": filmstrip center icon does not match "+c.expectedIcon));
   QVERIFY2(actualCenter!=textGlyph,qPrintable(c.label+": filmstrip unexpectedly painted the text T icon"));
  }
 }

 // #3237: the wide list's choice to keep details closed is handed out to be kept, and a new window can start with it.
 // The gallery's pane, opened and closed on request, is no such choice.
 void aClosedDetailsPaneStaysClosedInTheNextWindow(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;Source source;source.payload=textPayload();
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="one";op.action="region";op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
   op.restore(OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id="item";item.artifact.name="item.txt";item.artifact.mime="text/plain";item.artifact.category="text";
   item.uploadStatus="local_only";op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
  HistoryWindow first(fixture.session),next(fixture.session);
  const auto open=[](HistoryWindow& window){
   window.resize(1280,800);window.show();auto* list=window.findChild<QListView*>("historyList");
   PUTGD_TRY_COMPARE(list->model()->rowCount(),1);selectRow(list,0);PUTGD_TRY_COMPARE(window.historyState()["selectedRows"].toInt(),1);
  };
  const auto drive=[](HistoryWindow& window,QJsonObject params){window.command(params,[](Error e,QJsonObject){QVERIFY(!e);});};
  const auto shown=[](HistoryWindow& window){return window.historyState()["inspectorVisible"].toBool();};
  QSignalSpy chosen(&first,&HistoryWindow::detailsChosen);
  open(first);QVERIFY(shown(first));
  drive(first,{{"action","closeDetails"}});QVERIFY(!shown(first));QCOMPARE(chosen.size(),1);QCOMPARE(chosen.at(0).at(0).toBool(),false);
  next.startWithDetails(false);open(next);QVERIFY(!shown(next));
  auto* toggle=next.findChild<QToolButton*>("historyDetailsToggle");QVERIFY(!toggle->isChecked());QCOMPARE(toggle->accessibleName(),strings::history::window::show_details());
  toggle->click();QVERIFY(shown(next));
  drive(first,{{"action","openDetails"}});QCOMPARE(chosen.size(),2);QCOMPARE(chosen.at(1).at(0).toBool(),true);
  drive(first,{{"action","setView"},{"view","gallery"}});drive(first,{{"action","openDetails"}});QVERIFY(shown(first));drive(first,{{"action","closeDetails"}});QVERIFY(!shown(first));
  QCOMPARE(chosen.size(),2);
 }
 // A journal whose recovery failed says why, not "waiting to initialize" forever (#1576).
 void failedJournalRecoveryShowsItsError(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;
  QVERIFY(QDir().mkpath(d.filePath("data/history.sqlite")));  // the database cannot be opened
  OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.notReadyError().code=="history_io");
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();
  bool refreshed=false;fixture.session.refreshSnapshot([&](Error){refreshed=true;});PUTGD_TRY_VERIFY(refreshed);QVERIFY(!fixture.session.ready());QCOMPARE(fixture.session.journalError().code,QString("history_io"));
  window.refresh();auto* status=window.findChild<QLabel*>("historyStatus");
  QVERIFY(status);PUTGD_TRY_VERIFY(status->text().contains("history_io"));QVERIFY(!status->text().contains("Waiting for the resident journal"));
  QVERIFY(!window.historyState()["busy"].toBool());
  auto* filtering=window.findChild<QLabel*>("historyFiltering");QVERIFY(filtering&&!filtering->isVisible());
 }
 // Cancel all cancels only the uploads that were running when it was confirmed.
 void cancelAllCapturesExactIdsAndRequiresConfirmation(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();fixture.server.setUiCommand([&](const QString& name,const QJsonObject& p,JsonReply reply){QCOMPARE(name,QString("history"));window.command(p,std::move(reply));});
  auto add=[&](const QString& id){HistoryStore ledger(operations.databasePath());Operation op;op.id=id;op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.restore(OperationState::Running);op.phase="uploading";op.settings=settings.snapshot();QVERIFY(!ledger.saveOperation(op));window.refresh();};add("first-active");add("second-active");PUTGD_TRY_COMPARE(window.historyState()["activeOperationCount"].toInt(),2);
  QStringList cancellations;fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject& p){if(method=="operation.cancel")cancellations.append(p["id"].toString());};auto drive=[&](const QString& action){bool done=false;Error error;fixture.client.request("ui.history",{{"action",action}},&window,[&](Error e,QJsonObject){error=e;done=true;});PUTGD_TRY_VERIFY(done);QVERIFY2(!error,qPrintable(error.message));};
  drive("cancelAll");QVERIFY(cancellations.isEmpty());drive("keepUploading");QVERIFY(cancellations.isEmpty());drive("cancelAll");add("new-active");PUTGD_TRY_COMPARE(window.historyState()["activeOperationCount"].toInt(),3);drive("confirmCancelAll");PUTGD_TRY_COMPARE(cancellations.size(),2);cancellations.sort();QCOMPARE(cancellations,QStringList({"first-active","second-active"}));
 }
 // #3174: a notice that credentials are locked goes when they are unlocked; a notice about anything else stays.
 void theLockedNoticeGoesOnceTheCredentialsAreUnlocked(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  Operation op;op.id="capture";op.created="2020-01-01T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();
  OperationItem item;item.artifact.id="image";item.artifact.name="image.png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";item.remoteStatus="present";
  item.receipt.destination={"opaque","synthetic","revision",{{"workspace","one"}},{{"mode","keychain"},{"reference","synthetic-reference"}}};item.receipt.publicationId="synthetic-publication";
  item.receipt.objectReference={{"fileId","synthetic-file"},{"linkExpiresAt","2000-01-02T00:00:00.000Z"}};item.receipt.directUrl="https://example.invalid/image.png";
  op.destination=item.receipt.destination;op.items={item};{HistoryStore ledger(operations.databasePath());QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow view(fixture.session);view.resize(1280,800);view.show();
  auto* list=view.findChild<QListView*>("historyList");auto* copy=view.findChild<QPushButton*>("copyHistoryLink");auto* unlock=view.findChild<QPushButton*>("historyUnlockLinkCredentials");QVERIFY(list&&copy&&unlock);
  PUTGD_TRY_COMPARE(list->model()->rowCount(),1);selectRow(list,0);PUTGD_TRY_VERIFY(copy->isVisible()&&copy->isEnabled());
  const auto notice=[&]{return view.historyState()["errorNotice"].toObject()["text"].toString();};
  const auto refuse=[&](const char* method,const QString& text){fixture.client.failOnce[method]={"credential_setup_required",text,{}};};
  refuse("history.copyLink","Synthetic: locked");copy->click();PUTGD_TRY_COMPARE(notice(),QString("Synthetic: locked"));PUTGD_TRY_VERIFY(unlock->isVisible());
  unlock->click();PUTGD_TRY_COMPARE(provider->unlocks.load(),1);PUTGD_TRY_VERIFY(!unlock->isVisible());QCOMPARE(notice(),QString());
  // An unlock that fails says so, and that notice goes as well once the next one succeeds.
  PUTGD_TRY_VERIFY(copy->isVisible()&&copy->isEnabled());refuse("history.copyLink","Synthetic: locked");copy->click();PUTGD_TRY_COMPARE(notice(),QString("Synthetic: locked"));PUTGD_TRY_VERIFY(unlock->isVisible());
  refuse("history.unlockLinkCredentials","Synthetic: still locked");unlock->click();PUTGD_TRY_COMPARE(notice(),QString("Synthetic: still locked"));PUTGD_TRY_VERIFY(unlock->isEnabled());
  unlock->click();PUTGD_TRY_COMPARE(provider->unlocks.load(),2);PUTGD_TRY_VERIFY(!unlock->isVisible());QCOMPARE(notice(),QString());
  PUTGD_TRY_VERIFY(copy->isVisible()&&copy->isEnabled());
  refuse("history.copyLink","Synthetic: locked");copy->click();PUTGD_TRY_COMPARE(notice(),QString("Synthetic: locked"));PUTGD_TRY_VERIFY(unlock->isVisible());
  fixture.client.failOnce["history.list"]={"history_io","Synthetic read failure",{}};view.refresh();PUTGD_TRY_COMPARE(notice(),QString("Synthetic read failure"));
  PUTGD_TRY_VERIFY(unlock->isVisible()&&unlock->isEnabled());unlock->click();PUTGD_TRY_COMPARE(provider->unlocks.load(),3);PUTGD_TRY_VERIFY(!unlock->isVisible());QCOMPARE(notice(),QString("Synthetic read failure"));
 }
 // #3174: the same for a deletion the credentials stopped; unlocking one destination leaves a notice about another.
 void aDeletionsLockedNoticeGoesOnlyWithItsOwnCredentials(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  provider->removeOverride=[](const DeleteRequest&,DurableCheckpoint,std::function<void(DeleteResult)> cb){cb({"failed",{},{"credential_setup_required","Synthetic: locked",{}}});};
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});
  auto document=configuration(d.path());auto profiles=document["profiles"].toArray();const auto sample=profiles.first().toObject();
  for(const QString id:{"a","b","c"}){auto profile=sample;profile["id"]="synthetic-"+id;profile["label"]="Synthetic "+id;profile["settings"]=QJsonObject{{"workspace",id}};profile["credentials"]=QJsonObject{{"mode","keychain"},{"reference","synthetic-"+id}};profiles.append(profile);}
  document["profiles"]=profiles;QVERIFY(settings.save(document,{}));
  Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  const QJsonObject locked{{"code","credential_setup_required"},{"message","Synthetic: locked"}};QHash<QString,QJsonObject> failed;
  {HistoryStore ledger(operations.databasePath());
   for(const QString id:{"a","b","c"}){
    Operation op;op.id="capture-"+id;op.created="2020-01-01T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();
    OperationItem item;item.artifact.id=id;item.artifact.name=id+".png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";item.remoteStatus="present";
    item.receipt.destination={"opaque","synthetic-"+id,"revision",{{"workspace",id}},{{"mode","keychain"},{"reference","synthetic-"+id}}};item.receipt.publicationId="publication-"+id;item.receipt.objectReference={{"fileId","file-"+id}};item.receipt.directUrl="https://example.invalid/"+id+".png";
    op.destination=item.receipt.destination;op.items={item};QVERIFY(!ledger.saveOperation(op));provider->objects["file-"+id]=item.receipt;failed[id]={{"historyId",id},{"receipt",item.receipt.toJson()},{"status","failed"},{"error",locked}};
   }
   QVERIFY(!ledger.saveDeletion({{"id","two"},{"state","completed"},{"items",QJsonArray{failed["a"],failed["b"]}}}));
   QVERIFY(!ledger.saveDeletion({{"id","one"},{"state","completed"},{"items",QJsonArray{failed["c"]}}}));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow view(fixture.session);view.resize(1400,800);view.show();
  auto* list=view.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());auto* retry=view.findChild<QPushButton*>("retryHistoryDeletion");auto* unlock=view.findChild<QPushButton*>("unlockHistoryDeletionCredentials");QVERIFY(model&&retry&&unlock);
  PUTGD_TRY_COMPARE(model->rowCount(),3);
  const auto notice=[&]{return view.historyState()["errorNotice"].toObject()["text"].toString();};
  const auto pick=[&](const QString& id){for(int row=0;row<model->rowCount();++row)if(model->record(row)["id"]==id)selectRow(list,row);return waitFor([&]{return view.historyState()["deletion"].toObject()["historyId"]==id&&unlock->isVisible()&&unlock->isEnabled()&&retry->isEnabled();});};
  // The reply enables the button again; details still loading from the retry may show it once more.
  const auto unlocks=[&](int count){unlock->click();return waitFor([&]{return provider->unlocks.load()==count&&unlock->isEnabled();});};
  QVERIFY(pick("c"));retry->click();PUTGD_TRY_VERIFY(notice().contains("Synthetic: locked"));
  // Copying a link that hasn't expired needs no credentials, so it doesn't prove that they are unlocked.
  auto* copy=view.findChild<QPushButton*>("copyHistoryLink");auto* status=view.findChild<QLabel*>("historyStatus");QVERIFY(copy&&status);
  QVERIFY(pick("c"));PUTGD_TRY_VERIFY(copy->isVisible()&&copy->isEnabled());copy->click();PUTGD_TRY_VERIFY(status->text().contains("copied"));QVERIFY(notice().contains("Synthetic: locked"));
  QVERIFY(pick("a"));QVERIFY(unlocks(1));QVERIFY(notice().contains("Synthetic: locked"));
  QVERIFY(pick("c"));QVERIFY(unlocks(2));QCOMPARE(notice(),QString());
  // Two destinations are locked: unlocking one doesn't settle the notice.
  QVERIFY(pick("b"));retry->click();PUTGD_TRY_VERIFY(notice().contains("Synthetic: locked"));
  QVERIFY(pick("b"));QVERIFY(unlocks(3));QVERIFY(notice().contains("Synthetic: locked"));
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
 // Retrying a failed deletion acts only on the selected row's deletion.
 void deletionRecoveryFollowsOnlyTheSelectedTarget(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  for(int i=0;i<2;++i){operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(provider->uploads.load(),i+1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1400,800);window.show();auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),2);const auto file=model->record(0)["records"].toArray().first().toObject();
  {HistoryStore ledger(operations.databasePath());QVERIFY(!ledger.saveDeletion({{"id","synthetic-deletion"},{"state","completed"},{"items",QJsonArray{QJsonObject{{"historyId",file["id"]},{"receipt",file["receipt"]},{"status","failed"},{"error",QJsonObject{{"code","synthetic_failure"},{"message","Synthetic removal failure"}}}}}}}));}window.refresh();PUTGD_TRY_COMPARE(model->record(0)["deleteOperationId"].toString(),QString("synthetic-deletion"));selectRow(list,0);
  auto* retry=window.findChild<QPushButton*>("retryHistoryDeletion");PUTGD_TRY_VERIFY(retry->isVisible());QCOMPARE(window.historyState()["deletion"].toObject()["historyId"],file["id"]);
  selectRow(list,1);PUTGD_TRY_VERIFY(!retry->isVisible());QVERIFY(window.historyState()["deletion"].toObject().isEmpty());selectRow(list,0);PUTGD_TRY_VERIFY(retry->isVisible());retry->click();PUTGD_TRY_COMPARE(provider->deletes.load(),1);PUTGD_TRY_VERIFY(!retry->isVisible());QCOMPARE(provider->uploads.load(),2);
 }
 // A reload keeps what an unfinished deletion offers until the deletion answers. An answer that no longer has it
 // takes all of it away, and an older answer that arrives late changes nothing.
 void deletionFollowsOnlyItsNewestAnswer(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(provider->uploads.load(),1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  int answers=0;HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1400,800);window.show();
  auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),1);
  const auto file=model->record(0)["records"].toArray().first().toObject();
  const auto save=[&](const QString& state,const QString& status){HistoryStore ledger(operations.databasePath());
   QVERIFY(!ledger.saveDeletion({{"id","synthetic-deletion"},{"state",state},{"items",QJsonArray{QJsonObject{{"historyId",file["id"]},{"receipt",file["receipt"]},{"status",status},{"error",QJsonObject{{"code","synthetic_failure"},{"message","Synthetic removal failure"}}}}}}}));};
  save("completed","failed");window.refresh();PUTGD_TRY_COMPARE(model->record(0)["deleteOperationId"].toString(),QString("synthetic-deletion"));selectRow(list,0);
  auto* retry=window.findChild<QPushButton*>("retryHistoryDeletion");auto* cancel=window.findChild<QPushButton*>("cancelHistoryDeletion");auto* details=window.findChild<QPlainTextEdit*>("historyDetails");QVERIFY(retry&&cancel&&details);
  PUTGD_TRY_VERIFY(retry->isVisible());putgd::test::settle(200);
  const auto block=QStringLiteral("\"deletion\"");QVERIFY(details->toPlainText().contains(block));
  auto& client=fixture.client;client.answered=[&answers](const QString& method){if(method=="delete.inspect")++answers;};
  client.hold=[](const QString& method,const QJsonObject&){return method=="delete.inspect";};
  // Each reload asks once more; the requests wait here until they are let go.
  const auto ask=[&]{const auto before=client.held.size();emit fixture.session.operationsChanged();PUTGD_TRY_VERIFY(client.held.size()>before);putgd::test::settle(100);};
  const auto answer=[&](int index){const int before=answers;QVERIFY(client.release(index));PUTGD_TRY_VERIFY(answers>before);};
  const Error lost{"history_io","Synthetic read failure",{}};
  ask();const auto older=client.held.size();ask();QVERIFY(client.held.size()>older);
  while(client.held.size()>older+1)answer(int(older));
  answer(int(client.held.size())-1);QVERIFY(retry->isVisible());
  // Late: one that failed, or one that still saw the deletion at work.
  client.failOnce["delete.inspect"]=lost;answer(0);
  QVERIFY(retry->isVisible());QVERIFY(details->toPlainText().contains(block));
  while(!client.held.isEmpty())answer(0);
  ask();ask();answer(int(client.held.size())-1);QVERIFY(retry->isVisible());
  save("running","deleting");while(!client.held.isEmpty())answer(0);
  QVERIFY(retry->isVisible());QVERIFY(!cancel->isVisible());
  // The newest one failed: the buttons and the facts under Advanced file details go together, and it is announced.
  save("completed","failed");ask();while(client.held.size()>1)answer(0);
  QVERIFY(retry->isVisible());QSignalSpy changed(&window,&HistoryWindow::viewStateChanged);
  client.failOnce["delete.inspect"]=lost;answer(0);
  QVERIFY(!retry->isVisible());QVERIFY(!details->toPlainText().contains(block));QVERIFY(!changed.isEmpty());
  QVERIFY(window.historyState()["deletion"].toObject().isEmpty());
 }
 // While a deletion runs, History asks about it twice a second. Text marked in Advanced file details and their scroll
 // position stay as long as nothing changed, and a late answer doesn't bring an older state back.
 void aRunningDeletionLeavesTheDetailsAlone(){
  QTemporaryDir d;ProviderRegistry registry;auto provider=std::make_shared<OpaqueProvider>();registry.add("opaque",provider);
  SettingsService settings(d.filePath("config.json"),[&](auto id,auto doc){return registry.validate(id,doc);});QVERIFY(settings.save(configuration(d.path()),{}));
  Source source;source.payload=textPayload();OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});PUTGD_TRY_COMPARE(provider->uploads.load(),1);PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(),0);
  int answers=0;HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.resize(1400,800);window.show();
  auto* list=window.findChild<QListView*>("historyList");auto* model=qobject_cast<HistoryModel*>(list->model());PUTGD_TRY_COMPARE(model->rowCount(),1);
  const auto file=model->record(0)["records"].toArray().first().toObject();
  const auto save=[&](const QString& state,const QString& status){HistoryStore ledger(operations.databasePath());
   QVERIFY(!ledger.saveDeletion({{"id","synthetic-deletion"},{"state",state},{"items",QJsonArray{QJsonObject{{"historyId",file["id"]},{"receipt",file["receipt"]},{"status",status}}}}}));};
  save("running","deleting");window.refresh();PUTGD_TRY_COMPARE(model->record(0)["deleteOperationId"].toString(),QString("synthetic-deletion"));selectRow(list,0);
  auto* cancel=window.findChild<QPushButton*>("cancelHistoryDeletion");auto* details=window.findChild<QPlainTextEdit*>("historyDetails");auto* receipt=window.findChild<QToolButton*>("historyReceiptExpanded");QVERIFY(cancel&&details&&receipt);
  receipt->setChecked(true);PUTGD_TRY_VERIFY(cancel->isVisible()&&details->isVisible());
  auto& client=fixture.client;client.answered=[&answers](const QString& method){if(method=="delete.inspect")++answers;};
  PUTGD_TRY_VERIFY(answers>=2);
  auto cursor=details->textCursor();cursor.setPosition(3);cursor.setPosition(20,QTextCursor::KeepAnchor);details->setTextCursor(cursor);const auto marked=cursor.selectedText();
  auto* bar=details->verticalScrollBar();QVERIFY(bar->maximum()>0);bar->setValue(bar->maximum());const int scrolled=bar->value();
  const int before=answers;PUTGD_TRY_VERIFY(answers>=before+2);
  QCOMPARE(details->textCursor().selectedText(),marked);QCOMPARE(bar->value(),scrolled);
  // A poll that waits here while a reload asks and is answered first.
  client.hold=[](const QString& method,const QJsonObject&){return method=="delete.inspect";};
  const auto answer=[&](int index){const int before=answers;QVERIFY(client.release(index));PUTGD_TRY_VERIFY(answers>before);};
  const auto overtaken=[&]{PUTGD_TRY_COMPARE(int(client.held.size()),1);emit fixture.session.operationsChanged();PUTGD_TRY_VERIFY(client.held.size()>1);putgd::test::settle(100);};
  const auto running=QStringLiteral("\"state\": \"running\""),block=QStringLiteral("\"deletion\"");
  overtaken();save("completed","failed");answer(int(client.held.size())-1);QVERIFY(!details->toPlainText().contains(running));
  save("running","deleting");answer(0);QVERIFY(details->toPlainText().contains(block));QVERIFY(!details->toPlainText().contains(running));
  while(!client.held.isEmpty())answer(0);
  // The same when the newer answer took the deletion away.
  overtaken();client.failOnce["delete.inspect"]=Error{"history_io","Synthetic read failure",{}};answer(int(client.held.size())-1);
  QVERIFY(!details->toPlainText().contains(block));answer(0);QVERIFY(!details->toPlainText().contains(block));
 }
 // A Proton Drive target carrying S3 effects cannot be confirmed.
 void deletionConfirmationRejectsStaleProtonEffects(){
  QWidget parent;parent.resize(1060,680);parent.show();QJsonArray targets;QHash<QString,QString> names;
  names["0"]="Synthetic.png";targets.append(QJsonObject{{"historyId","0"},{"effect","Deletes exactly this object version. Older versions and other objects in the bucket remain."},{"receipt",QJsonObject{{"destination",QJsonObject{{"providerId","proton-drive"},{"settings",QJsonObject{{"folderName","put.gd"}}}}},{"objectReference",QJsonObject{{"key","stale-s3-key"},{"versionId","stale-s3-version"},{"nodeUid","synthetic-node"}}}}}});
  std::unique_ptr<QDialog> dialog(HistoryWindow::deletionConfirmation(&parent,{{"targets",targets}},names,{}));dialog->show();QCoreApplication::processEvents();QVERIFY(!dialog->findChild<QPushButton*>("confirmActionButton"));
  QSignalSpy accepted(dialog.get(),&QDialog::accepted);dialog->findChild<QPushButton*>("confirmCancel")->click();QVERIFY(!dialog->isVisible());QCOMPARE(accepted.count(),0);
 }
 // #3529: labwc keeps the keyboard on the modal question unless its details window is modal too. Elsewhere the
 // question stays usable while the details are open.
 void deletionDetailsTakeTheKeyboardOnBudgie_data(){
  QTest::addColumn<QByteArray>("desktop");QTest::addColumn<bool>("modal");
  QTest::newRow("Budgie")<<QByteArray("Budgie")<<true;
  QTest::newRow("Budgie with GNOME")<<QByteArray("Budgie:GNOME")<<true;
  QTest::newRow("GNOME")<<QByteArray("GNOME")<<false;
  QTest::newRow("KDE")<<QByteArray("KDE")<<false;
 }
 void deletionDetailsTakeTheKeyboardOnBudgie(){
  QFETCH(QByteArray,desktop);QFETCH(bool,modal);
  const bool had=qEnvironmentVariableIsSet("XDG_CURRENT_DESKTOP");const auto before=qgetenv("XDG_CURRENT_DESKTOP");
  const auto restore=qScopeGuard([&]{if(had)qputenv("XDG_CURRENT_DESKTOP",before);else qunsetenv("XDG_CURRENT_DESKTOP");});
  qputenv("XDG_CURRENT_DESKTOP",desktop);
  QWidget parent;parent.resize(1060,680);parent.show();
  const QJsonArray targets{QJsonObject{{"historyId","0"},{"receipt",QJsonObject{{"destination",QJsonObject{{"providerId","s3"},{"settings",QJsonObject{{"bucket","captures"}}}}},{"objectReference",QJsonObject{{"key","shot.png"}}}}}}};
  std::unique_ptr<QDialog> dialog(HistoryWindow::deletionConfirmation(&parent,{{"targets",targets}},{{"0","Synthetic.png"}},{}));dialog->show();
  auto* toggle=dialog->findChild<QToolButton*>("deleteConfirmationDetailsExpanded");QVERIFY(toggle);toggle->click();
  auto* details=dialog->findChild<QPlainTextEdit*>("deleteConfirmationDetails");QVERIFY(details);auto* window=qobject_cast<QDialog*>(details->window());QVERIFY(window&&window!=dialog.get());
  PUTGD_TRY_VERIFY(window->isVisible());QCOMPARE(window->windowModality(),modal?Qt::WindowModal:Qt::NonModal);
  // Closing the details gives the question back, still open and with the keyboard where it was.
  window->reject();PUTGD_TRY_COMPARE(QApplication::activeWindow(),dialog.get());PUTGD_TRY_VERIFY(toggle->hasFocus());
  QVERIFY(dialog->isVisible());QVERIFY(!toggle->isChecked());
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
 // The tray counts an unknown-outcome upload as failed and opens Failed uploads:
 // that page lists it and its heading count includes it (#1539).
 void failedUploadsListAndCountUnknownOutcomes() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());for(const auto& status:QStringList{"uploaded","failed","unknown"}){Operation op;op.id="operation-"+status;op.created="2026-11-14T00:00:00.000Z";op.restore(status=="unknown"?OperationState::Interrupted:OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id="item-"+status;item.artifact.name=status+".png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus=status;op.items.append(item);QVERIFY(!ledger.saveOperation(op));}}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryWindow window(fixture.session);window.show();
  auto* categories=window.findChild<QToolButton*>("historyCategoryMenu");QVERIFY(categories&&categories->menu());
  auto* failed=categories->menu()->actions().last();QCOMPARE(failed->data().toString(),QString("failed"));
  failed->trigger();QVERIFY(failed->isChecked());
  auto* list=window.findChild<QListView*>("historyList");PUTGD_TRY_COMPARE(list->model()->rowCount(),2);
  for(int row=0;row<2;++row){const auto record=qobject_cast<HistoryModel*>(list->model())->record(row);QVERIFY(HistoryModel::failed(record));QVERIFY(HistoryModel::retryUpload(record));QVERIFY(HistoryModel::statusText(record).startsWith("Upload failed"));}
  PUTGD_TRY_COMPARE(window.findChild<QLabel*>("historyCount")->text(),strings::history::window::items(2));
  categories->menu()->actions().first()->trigger();
  PUTGD_TRY_COMPARE(list->model()->rowCount(),3);QVERIFY(!failed->isChecked());
 }
 // A refused request that stored no file is a row of All items, so All items counts it (#2430, k72 recheck).
 // #2287: four images from one file-manager upload are four History rows, each with its own file. Retry upload
 // re-runs the whole upload, so a file's row says how many uploads it starts and names the others.
 // #2287: a file of a batch shows what happened to it, not to its batch: one waiting while another uploads, one done
 // while the rest run, and an uploaded one of a partly failed batch is uploaded, not failed.
 // A file name with no break opportunity wraps inside the details pane rather than
 // widening it past the window, where its close button and Copy link were cut off.
 // Responsive layout: the details pane takes a share of a wide window. Made narrower again, the pane
 // goes back to its width at the window's right edge and the list gets the rest (m74, 2026-12-02: the
 // splitter kept the wide slot, leaving an empty strip beside the pane and eliding the list).
 // #2182: a History row drags out as its saved local file, or as its live link when it
 // has no local copy; a row with neither starts no drag. A wrong kind or format order
 // fails silently in the drop target (a link where a file was wanted, nothing attached).
 // #2179: a page row drags its link only, an encrypted page's key included, never a file, even when its
 // record names a file on disk: a dropped page file would hand over the bundle instead of the shared page.
 // The page goes through the store as an encrypted page operation, so the keyed link is the one History builds.
 // #2179: a page whose upload was cancelled offers Edit page, never Edit as new page, which is for a page that was
 // shared. Without it the cancelled page offers no way back, and its items must be found and added again by hand.
 // Council 2026-12-02: an untitled album is named by its item count. Albums shared before the rename say "Page · N
 // items": both prefixes are untitled, so an old row never reads as a title the user typed, and shows as an album.
 // History loads the open details again whenever the resident reports a change. The link field lost the keyboard and
 // the marked text then, so Ctrl+C copied nothing (Budgie, 2026-12-23). Nothing may take the keyboard even for a
 // moment: that scrolls the details back to the field and makes a screen reader read both controls again.
 void reloadKeepsKeyboardAndMarkedLink(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));
  QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;Source source;
  OperationService operations(d.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  Operation op;op.id="capture";op.created="2020-01-01T00:00:00.000Z";
  op.restore(OperationState::Completed);op.settings=settings.snapshot();
  OperationItem item;auto& file=item.artifact;
  file.id="image";file.name="image.png";file.mime="image/png";file.category="images";
  file.previewPath=d.filePath(file.name);
  QImage image(320,180,QImage::Format_RGB32);image.fill(Qt::blue);QVERIFY(image.save(file.previewPath));
  item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/image.png";
  op.items.append(item);
  {HistoryStore ledger(operations.databasePath());QVERIFY(!ledger.saveOperation(op));}
  int answers=0;QStringList moves;
  // Controls hidden or disabled on the way, even if they come back in the same turn.
  struct Interruptions final:QObject{
   QWidget* pane=nullptr;QStringList seen;
   bool eventFilter(QObject* object,QEvent* event)override{
    auto* widget=qobject_cast<QWidget*>(object);if(!pane||!widget||!pane->isAncestorOf(widget))return false;
    if(event->type()==QEvent::Hide||(event->type()==QEvent::EnabledChange&&!widget->isEnabled()))seen.append(widget->objectName());
    return false;}
  } interruptions;
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
  HistoryWindow view(fixture.session);view.resize(1280,800);view.show();
  auto* list=view.findChild<QListView*>("historyList");
  auto* link=view.findChild<QLineEdit*>("historyLink");
  auto* open=view.findChild<QPushButton*>("openHistoryLink");QVERIFY(open);
  view.activateWindow();
  PUTGD_TRY_COMPARE(list->model()->rowCount(),1);
  selectRow(list,0);
  PUTGD_TRY_COMPARE(link->text(),item.receipt.directUrl);
  fixture.client.answered=[&answers](const QString& method){if(method=="history.detail")++answers;};
  connect(qApp,&QApplication::focusChanged,&view,[&moves](QWidget*,QWidget* now){moves.append(now?now->objectName():QStringLiteral("nothing"));});
  // Returns once the reply has been handled, not only asked for.
  const auto reload=[&]{moves.clear();interruptions.seen.clear();const int before=answers;emit fixture.session.operationsChanged();PUTGD_TRY_VERIFY(answers>before);};
  // Advanced file details shows the file as History has it: no deletion where there never was one, loaded once or again.
  auto* details=view.findChild<QPlainTextEdit*>("historyDetails");QVERIFY(details);
  for(int loaded=0;loaded<3;++loaded){
   const auto shown=QJsonDocument::fromJson(details->toPlainText().toUtf8()).object();
   QVERIFY(!shown.isEmpty());QVERIFY(!shown.contains("deletion"));reload();
  }
  const auto url=item.receipt.directUrl;
  QScrollArea* area=nullptr;for(auto* w=link->parentWidget();w&&!area;w=w->parentWidget())area=qobject_cast<QScrollArea*>(w);
  QVERIFY(area);auto* bar=area->verticalScrollBar();interruptions.pane=area->widget();qApp->installEventFilter(&interruptions);
  link->setFocus(Qt::MouseFocusReason);link->selectAll();
  reload();
  PUTGD_COMPARE_STEADY(view.focusWidget(),static_cast<QWidget*>(link),100);
  QCOMPARE(moves,QStringList{});QCOMPARE(interruptions.seen,QStringList{});QCOMPARE(link->selectedText(),url);
  link->setSelection(3,7);reload();
  PUTGD_COMPARE_STEADY(link->selectedText(),url.mid(3,7),100);
  QCOMPARE(link->cursorPosition(),10);
  // Marked from right to left, the cursor stays at the left end.
  link->setSelection(10,-7);reload();
  PUTGD_COMPARE_STEADY(link->selectedText(),url.mid(3,7),100);
  QCOMPARE(link->cursorPosition(),3);
  link->deselect();link->setCursorPosition(5);reload();
  PUTGD_COMPARE_STEADY(link->cursorPosition(),5,100);
  QVERIFY(!link->hasSelectedText());QCOMPARE(moves,QStringList{});
  open->setFocus(Qt::TabFocusReason);reload();
  PUTGD_COMPARE_STEADY(view.focusWidget(),static_cast<QWidget*>(open),100);
  QCOMPARE(moves,QStringList{});
  // A person who scrolled away from the focused field stays where they are.
  view.resize(1280,420);link->setFocus(Qt::TabFocusReason);
  PUTGD_TRY_VERIFY(bar->maximum()>0);putgd::test::settle(200);
  bar->triggerAction(QAbstractSlider::SliderToMaximum);const int scrolled=bar->value();QVERIFY(scrolled>0);
  reload();
  PUTGD_COMPARE_STEADY(bar->value(),scrolled,100);
  QCOMPARE(view.focusWidget(),static_cast<QWidget*>(link));QCOMPARE(moves,QStringList{});
  // A fact in the details keeps the text marked in it.
  auto* summary=view.findChild<QWidget*>("historySummary");QVERIFY(summary);
  QPointer<QLabel> fact;for(auto* label:summary->findChildren<QLabel*>())if(label->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard)){fact=label;break;}
  QVERIFY(fact);fact->setFocus(Qt::MouseFocusReason);fact->setSelection(0,2);const auto marked=fact->selectedText();QVERIFY(!marked.isEmpty());
  reload();
  QVERIFY(fact);PUTGD_COMPARE_STEADY(fact->selectedText(),marked,100);
  QCOMPARE(view.focusWidget(),static_cast<QWidget*>(fact.data()));QCOMPARE(moves,QStringList{});
  // The keyboard stays in the list where it was there.
  list->setFocus(Qt::OtherFocusReason);reload();
  PUTGD_COMPARE_STEADY(view.focusWidget(),static_cast<QWidget*>(list),100);
 }
 // #2691: copying a link reloads the selected file. A paint before the reply
 // must still have the link and actions, even if the preview is already cached.
 void copyLinkKeepsDetailsWhileRefreshing(){
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));
  QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;Source source;
  OperationService operations(d.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  Operation op;op.id="capture";op.created="2020-01-01T00:00:00.000Z";
  op.restore(OperationState::Completed);op.settings=settings.snapshot();
  OperationItem item;auto& file=item.artifact;
  file.id="image";file.name="image.png";file.mime="image/png";file.category="images";
  file.previewPath=d.filePath(file.name);
  QImage image(320,180,QImage::Format_RGB32);image.fill(Qt::blue);QVERIFY(image.save(file.previewPath));
  item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/image.png";
  op.items.append(item);
  {HistoryStore ledger(operations.databasePath());QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
  HistoryWindow view(fixture.session);view.resize(1280,800);view.show();
  auto* list=view.findChild<QListView*>("historyList");
  auto* copy=view.findChild<QPushButton*>("copyHistoryLink");
  auto* link=view.findChild<QLineEdit*>("historyLink");
  auto* preview=view.findChild<QLabel*>("historyPreview");
  PUTGD_TRY_COMPARE(list->model()->rowCount(),1);
  selectRow(list,0);
  PUTGD_TRY_VERIFY(copy->isVisible()&&copy->isEnabled()&&!preview->pixmap().isNull());
  QCOMPARE(link->text(),item.receipt.directUrl);
  fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="history.detail";};
  QTest::mouseClick(copy,Qt::LeftButton);
  PUTGD_TRY_COMPARE(source.copies,1);
  PUTGD_TRY_VERIFY(!fixture.client.held.isEmpty());
  QVERIFY(copy->isVisible()&&link->isVisible());
  QCOMPARE(link->text(),item.receipt.directUrl);
  QVERIFY(!preview->pixmap().isNull());
  op.items.first().receipt.directUrl="https://example.invalid/updated.png";
  {HistoryStore ledger(operations.databasePath());QVERIFY(!ledger.saveOperation(op));}
  fixture.client.hold={};
  while(!fixture.client.held.isEmpty())QVERIFY(fixture.client.release());
  PUTGD_TRY_COMPARE(link->text(),op.items.first().receipt.directUrl);
  QCOMPARE(list->currentIndex().row(),0);
  QVERIFY(copy->isVisible()&&copy->isEnabled()&&!preview->pixmap().isNull());
 }
 void offlineSearchUsesOriginalReceiptsAndRemovedLinksAreDisabled() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="synthetic-operation";op.created="2020-01-01T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();OperationItem item;item.artifact.id="old-item";item.artifact.name="old-image.png";item.artifact.mime="image/png";item.artifact.category="images";item.uploadStatus="uploaded";item.remoteStatus="removed";item.receipt.directUrl="https://example.invalid/original.png";op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);HistoryModel model(fixture.session);UiHistoryQuery query;query.search="old-image";model.setQuery(query);PUTGD_TRY_COMPARE(model.rowCount(),1);QVERIFY(!model.linkAvailable(0));
  HistoryWindow window(fixture.session);window.show();auto* list=window.findChild<QListView*>("historyList");PUTGD_TRY_COMPARE(list->model()->rowCount(),1);selectRow(list,0);PUTGD_TRY_VERIFY(!window.findChild<QPushButton*>("copyHistoryLink")->isEnabled());QCOMPARE(source.copies,0);
 }

 // #3259: opening History fresh while history.list is waiting on a slow disk shows "Loading history…"
 // instead of a blank empty box, and transitions cleanly to rows once the reply arrives.
 void freshHistoryShowsLoadingIndicatorWhileInitialListWaits() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="slow-open";op.created="2026-12-23T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();
   OperationItem item;item.artifact.id="slow-item";item.artifact.name="slow.txt";item.artifact.mime="text/plain";item.artifact.category="text";item.uploadStatus="local_only";op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
  fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="history.list";};
  HistoryWindow view(fixture.session);view.resize(1280,800);view.show();
  PUTGD_TRY_VERIFY(!fixture.client.held.isEmpty());
  auto* label=view.findChild<QLabel*>("historyFiltering");
  QVERIFY(label&&label->isVisible());
  QCOMPARE(label->text(),strings::history::window::loading_history());
  QVERIFY(view.historyState()["busy"].toBool());
  QVERIFY(view.historyState()["page"].toObject()["loading"].toBool());
  fixture.client.hold={};
  while(!fixture.client.held.isEmpty())QVERIFY(fixture.client.release());
  auto* list=view.findChild<QListView*>("historyList");
  PUTGD_TRY_COMPARE(list->model()->rowCount(),1);
  QVERIFY(!view.historyState()["busy"].toBool());
  QVERIFY(!label->isVisible());
  // Retrying a failed filtered load shows "Filtering history…" rather than "Loading history…".
  fixture.client.failOnce["history.list"]={"history_io","Synthetic read failure",{}};
  view.command({{"action","setFilter"},{"key","mime"},{"value","text/plain"}},[](Error e,QJsonObject){QVERIFY(!e);});
  PUTGD_TRY_VERIFY(view.findChild<QPushButton*>("historyRetryLoading")->isVisible());
  fixture.client.hold=[](const QString& method,const QJsonObject&){return method=="history.list";};
  view.command({{"action","retryLoading"}},[](Error e,QJsonObject){QVERIFY(!e);});
  PUTGD_TRY_VERIFY(!fixture.client.held.isEmpty());
  QVERIFY(label->isVisible());
  QCOMPARE(label->text(),strings::history::window::filtering_history());
  fixture.client.hold={};
  while(!fixture.client.held.isEmpty())QVERIFY(fixture.client.release());
  PUTGD_TRY_COMPARE(list->model()->rowCount(),1);
  QVERIFY(!view.historyState()["busy"].toBool());
 }

 // #3772: the "Saved ..." banner after Save a copy lives in the footer layout slot so it never
 // overlaps Delete from destination in the details pane, auto-dismisses when idle, pauses on
 // hover/focus, and dismisses when leaving History.
 void savedCopyBannerNeverCoversDeleteAndAutoDismisses() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;registry.add("opaque",std::make_shared<OpaqueProvider>());
  Source source;OperationService operations(d.filePath("data"),settings,registry,source);PUTGD_TRY_VERIFY(operations.ready());
  const auto localFile=d.filePath("source-shot.png");
  QImage img(32,32,QImage::Format_ARGB32);img.fill(Qt::darkCyan);QVERIFY(img.save(localFile,"PNG"));
  {HistoryStore ledger(operations.databasePath());Operation op;op.id="save-copy-op";op.created="2026-12-23T00:00:00.000Z";op.restore(OperationState::Completed);op.settings=settings.snapshot();
   OperationItem item;item.artifact.id="save-copy-item";item.artifact.name="shot.png";item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=QFileInfo(localFile).size();
   item.uploadStatus="uploaded";item.local.status="saved";item.local.path=localFile;item.remoteStatus="present";
   item.receipt.destination={"opaque","synthetic","revision",{{"workspace","one"}},{{"mode","session"},{"reference",QJsonValue::Null}}};
   item.receipt.publicationId="pub-1";item.receipt.directUrl="https://example.invalid/shot.png";item.receipt.objectReference={{"fileId","shot.png"}};
   op.destination=item.receipt.destination;op.items.append(item);QVERIFY(!ledger.saveOperation(op));}
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
  const auto previousDialog=qgetenv("PUTGD_FILE_DIALOG");qputenv("PUTGD_FILE_DIALOG","fallback");
  const auto restoreDialog=qScopeGuard([previousDialog]{if(previousDialog.isNull())qunsetenv("PUTGD_FILE_DIALOG");else qputenv("PUTGD_FILE_DIALOG",previousDialog);});

  HistoryWindow view(fixture.session);view.resize(1280,720);view.show();
  auto* list=view.findChild<QListView*>("historyList");
  PUTGD_TRY_COMPARE(list->model()->rowCount(),1);
  selectRow(list,0);
  auto* deleteBtn=view.findChild<QPushButton*>("deleteHistoryRemote");
  PUTGD_TRY_VERIFY(deleteBtn&&deleteBtn->isVisible());

  auto* timer=view.findChild<QTimer*>("historySavedCopyTimer");QVERIFY(timer);
  const int defaultMs=timer->interval();QVERIFY(defaultMs>=5000);
  timer->setInterval(120);

  // Trigger Save a copy… via the fallback file dialog.
  view.saveAsDialogCommand("open",{},[](Error,QJsonObject){});
  QFileDialog* chooser=nullptr;
  PUTGD_TRY_VERIFY((chooser=view.saveAsDialog().fallbackDialog())&&chooser->isVisible());
  chooser->selectFile(d.filePath("copied-shot.png"));
  QMetaObject::invokeMethod(chooser,"accept");

  auto* banner=view.findChild<QWidget*>("historySavedCopy");QVERIFY(banner);
  PUTGD_TRY_VERIFY(banner->isVisible());
  QVERIFY(view.historyState()["savedCopyVisible"].toBool());

  // Banner must never overlap Delete from destination… in window coordinates!
  const QRect bannerRect(banner->mapTo(&view,QPoint(0,0)),banner->size());
  const QRect deleteRect(deleteBtn->mapTo(&view,QPoint(0,0)),deleteBtn->size());
  QVERIFY2(!bannerRect.intersects(deleteRect),qPrintable(QString("banner %1,%2 %3x%4 overlapped delete %5,%6 %7x%8").arg(bannerRect.x()).arg(bannerRect.y()).arg(bannerRect.width()).arg(bannerRect.height()).arg(deleteRect.x()).arg(deleteRect.y()).arg(deleteRect.width()).arg(deleteRect.height())));

  // Focusing a button inside the banner pauses auto-dismiss.
  auto* showBtn=view.findChild<QPushButton*>("showHistorySavedCopy");QVERIFY(showBtn);
  QFocusEvent focusIn(QEvent::FocusIn);QCoreApplication::sendEvent(showBtn,&focusIn);
  QVERIFY(!timer->isActive());

  // Leaving focus restarts the timer and auto-dismisses the banner.
  QFocusEvent focusOut(QEvent::FocusOut);QCoreApplication::sendEvent(showBtn,&focusOut);
  PUTGD_TRY_VERIFY(!banner->isVisible());
  QVERIFY(!view.historyState()["savedCopyVisible"].toBool());

  // Saving again and hiding History (switching tabs) dismisses the banner immediately.
  timer->setInterval(defaultMs);
  view.saveAsDialogCommand("open",{},[](Error,QJsonObject){});
  PUTGD_TRY_VERIFY((chooser=view.saveAsDialog().fallbackDialog())&&chooser->isVisible());
  chooser->selectFile(d.filePath("copied-shot-2.png"));
  QMetaObject::invokeMethod(chooser,"accept");
  PUTGD_TRY_VERIFY(banner->isVisible());
  view.hide();
  QVERIFY(!view.historyState()["savedCopyVisible"].toBool());
 }

 // #3771: searching History for a failed capture (which stored no file) keeps the header count,
 // total, day section headings, and ui.history state in agreement across List, Grid and Filmstrip views.
 void searchCountsIncludeFailedCapturesAcrossViews() {
  QTemporaryDir d;SettingsService settings(d.filePath("config.json"));QVERIFY(settings.save(configuration(d.path(),true),{}));
  ProviderRegistry registry;Source source;OperationService operations(d.filePath("data"),settings,registry,source);
  PUTGD_TRY_VERIFY(operations.ready());
  const auto today=QDate::currentDate();
  const auto stamp=[](const QDate& day,const QTime& time){return QDateTime(day,time).toUTC().toString(Qt::ISODateWithMs);};
  {
   HistoryStore ledger(operations.databasePath());
   auto addUpload=[&](const QString& id,const QString& name,const QString& when){
    Operation op;op.id=id;op.action="region";op.created=when;op.restore(OperationState::Completed);op.settings=settings.snapshot();
    OperationItem item;item.artifact.id=id+"-item";item.artifact.name=name;item.artifact.mime="image/png";item.artifact.category="images";item.artifact.bytes=128;
    item.uploadStatus="uploaded";item.receipt.directUrl="https://example.invalid/"+name;
    op.items.append(item);QVERIFY(!ledger.saveOperation(op));
   };
   addUpload("ok-today","alpha.png",stamp(today,QTime(11,0)));
   addUpload("ok-yesterday","beta.png",stamp(today.addDays(-1),QTime(15,0)));
   Operation failed;failed.id="failed-region";failed.action="region";failed.created=stamp(today,QTime(12,0));
   failed.restore(OperationState::Failed);failed.error={"capture_failed","Log out and back in to enable region capture.",{}};failed.settings=settings.snapshot();
   QVERIFY(!ledger.saveOperation(failed));
   Operation cancelled;cancelled.id="cancelled-window";cancelled.action="window";cancelled.created=stamp(today,QTime(11,30));
   cancelled.restore(OperationState::Cancelled);cancelled.cancelled=true;cancelled.settings=settings.snapshot();
   QVERIFY(!ledger.saveOperation(cancelled));
  }
  HistoryService history(operations);UiSessionFixture fixture(settings,operations,history);
  HistoryWindow view(fixture.session);view.resize(1280,720);view.show();
  auto* list=view.findChild<QListView*>("historyList");
  auto* count=view.findChild<QLabel*>("historyCount");
  auto* search=view.findChild<QLineEdit*>("historySearch");
  auto* model=qobject_cast<HistoryModel*>(list->model());QVERIFY(model);
  auto inspect=[&]() -> QJsonObject {
   bool done=false;Error err;QJsonObject state;
   view.command({{"action","inspect"}},[&](Error e,QJsonObject s){err=e;state=s;done=true;});
   return done&&!err?state:QJsonObject{};
  };
  auto applySearch=[&](const QString& text){
   search->setText(text);QTest::keyClick(search,Qt::Key_Return);
   PUTGD_TRY_VERIFY(!model->busy()&&model->query().search==text);
  };

  // Unfiltered: 2 stored captures + 1 failed Region capture = 3 items across List, Grid and Filmstrip.
  PUTGD_TRY_COMPARE(model->rowCount(),3);
  PUTGD_TRY_COMPARE(count->text(),strings::history::window::items(3));
  PUTGD_TRY_COMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(2));
  PUTGD_TRY_COMPARE(inspect()["categoryTotals"].toObject()["all"].toInt(),3);
  for(const QString& mode:{QString("list"),QString("gallery"),QString("filmstrip")}){
   view.chooseView(mode);
   const auto state=inspect();
   QCOMPARE(state["view"].toString(),mode);
   QCOMPARE(state["rows"].toInt(),3);
   QCOMPARE(state["total"].toInt(),3);
   QCOMPARE(state["countLabel"].toString(),strings::history::window::items(3));
   QCOMPARE(state["categoryTotals"].toObject()["all"].toInt(),3);
   QCOMPARE(state["categoryTotals"].toObject()["images"].toInt(),2);
   QCOMPARE(state["page"].toObject()["total"].toInt(),3);
   QCOMPARE(state["page"].toObject()["firstItem"].toInt(),1);
   QCOMPARE(state["page"].toObject()["lastItem"].toInt(),3);
   QCOMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(2));
   QCOMPARE(model->index(2).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(1));
   const auto days=state["days"].toArray();QCOMPARE(days.size(),2);
   QCOMPARE(days[0].toObject()["files"].toInt(),2);
   QCOMPARE(days[1].toObject()["files"].toInt(),1);
  }

  // Search matching only the failed Region capture: "1 of 3 items" and "Today · 1 item" in all views.
  const auto oneOfThree=strings::history::window::count_of_total(QLocale().toString(1),strings::history::window::items(3));
  applySearch("region capture");
  PUTGD_TRY_COMPARE(model->rowCount(),1);
  PUTGD_TRY_COMPARE(count->text(),oneOfThree);
  PUTGD_TRY_COMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(1));
  for(const QString& mode:{QString("list"),QString("gallery"),QString("filmstrip")}){
   view.chooseView(mode);
   const auto state=inspect();
   QCOMPARE(state["view"].toString(),mode);
   QCOMPARE(state["rows"].toInt(),1);
   QCOMPARE(state["total"].toInt(),1);
   QCOMPARE(state["countLabel"].toString(),oneOfThree);
   QCOMPARE(state["categoryTotals"].toObject()["all"].toInt(),3);
   QCOMPARE(state["page"].toObject()["pageCount"].toInt(),1);
   QCOMPARE(state["page"].toObject()["firstItem"].toInt(),1);
   QCOMPARE(state["page"].toObject()["lastItem"].toInt(),1);
   QCOMPARE(state["page"].toObject()["total"].toInt(),1);
   QCOMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(1));
   const auto days=state["days"].toArray();QCOMPARE(days.size(),1);
   QCOMPARE(days[0].toObject()["files"].toInt(),1);
  }

  // Search matching only a stored capture still keeps the failed capture in the total ("1 of 3 items").
  applySearch("alpha");
  PUTGD_TRY_COMPARE(model->rowCount(),1);
  PUTGD_TRY_COMPARE(count->text(),oneOfThree);
  PUTGD_TRY_COMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(1));
  QCOMPARE(inspect()["categoryTotals"].toObject()["all"].toInt(),3);
  QCOMPARE(inspect()["days"].toArray()[0].toObject()["files"].toInt(),1);

  // Search matching nothing keeps the total at 3 ("0 of 3 items").
  applySearch("no-such-capture");
  PUTGD_TRY_COMPARE(model->rowCount(),0);
  PUTGD_TRY_COMPARE(count->text(),strings::history::window::count_of_total(QLocale().toString(0),strings::history::window::items(3)));

  // Include cancelled updates both numerator, denominator and day heading while searching.
  applySearch("capture");
  PUTGD_TRY_COMPARE(model->rowCount(),1);
  PUTGD_TRY_COMPARE(count->text(),oneOfThree);
  PUTGD_TRY_COMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(1));
  view.command({{"action","setFilter"},{"key","includeCanceled"},{"value","true"}},[](Error e,QJsonObject){QVERIFY(!e);});
  const auto twoOfFour=strings::history::window::count_of_total(QLocale().toString(2),strings::history::window::items(4));
  PUTGD_TRY_COMPARE(model->rowCount(),2);
  PUTGD_TRY_COMPARE(count->text(),twoOfFour);
  PUTGD_TRY_COMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(2));
  QCOMPARE(inspect()["categoryTotals"].toObject()["all"].toInt(),4);
  QCOMPARE(inspect()["total"].toInt(),2);
  QCOMPARE(inspect()["days"].toArray()[0].toObject()["files"].toInt(),2);
  view.command({{"action","removeFilter"},{"key","includeCanceled"}},[](Error e,QJsonObject){QVERIFY(!e);});
  PUTGD_TRY_COMPARE(model->rowCount(),1);
  PUTGD_TRY_COMPARE(count->text(),oneOfThree);
  PUTGD_TRY_COMPARE(model->index(0).data(HistoryModel::DayCountRole).toString(),strings::history::model::items(1));

  // Images category excludes no-file rows from both match and category totals.
  view.command({{"action","showCategory"},{"category","images"}},[](Error e,QJsonObject){QVERIFY(!e);});
  applySearch("alpha");
  PUTGD_TRY_COMPARE(model->rowCount(),1);
  PUTGD_TRY_COMPARE(count->text(),strings::history::window::count_of_total(QLocale().toString(1),strings::history::window::items(2)));
 }
 // #3845: when no removed-destination target is forgettable, the dialog has only a Close
 // button and must not tell the user to select Remove from History only.
 void removedDestinationDialogMatchesOfferedRemoveButton(){
  const auto makeTarget=[](const QString& id,bool forgettable,const QString& retainedBy){
   QJsonObject receipt{{"destination",QJsonObject{{"profileId","gone"},{"providerId","s3"},{"settings",QJsonObject{{"bucket","b"}}}}},{"objectReference",QJsonObject{{"key",id+".png"}}}};
   return QJsonObject{{"historyId",id},{"receipt",receipt},{"destinationRemoved",true},{"forgettable",forgettable},{"retainedBy",retainedBy}};
  };
  {
   std::unique_ptr<QDialog> dialog(HistoryWindow::deletionConfirmation(nullptr,{{"targets",QJsonArray{makeTarget("kept-1",false,"deletion")}}},{{"kept-1","kept.png"}},{}));
   QVERIFY(!dialog->findChild<QPushButton*>("forgetHistoryRecords"));
   QVERIFY(dialog->findChild<QPushButton*>("confirmCancel"));
   auto* text=dialog->findChild<QLabel*>("deleteConfirmationText");QVERIFY(text);
   QVERIFY2(!text->text().contains("Select Remove from History only"),qPrintable(text->text()));
   QVERIFY2(text->text().contains("Add a destination for the same place again to delete it."),qPrintable(text->text()));
   QVERIFY2(text->text().contains("can't be removed from History yet"),qPrintable(text->text()));
  }
  {
   std::unique_ptr<QDialog> dialog(HistoryWindow::deletionConfirmation(nullptr,{{"targets",QJsonArray{makeTarget("free-1",true,"")}}},{{"free-1","free.png"}},{}));
   auto* forget=dialog->findChild<QPushButton*>("forgetHistoryRecords");QVERIFY(forget);
   auto* text=dialog->findChild<QLabel*>("deleteConfirmationText");QVERIFY(text);
   QVERIFY2(text->text().contains("Select Remove from History only"),qPrintable(text->text()));
   QCOMPARE(dialog->property("forgetIds").toJsonArray(),QJsonArray{"free-1"});
  }
 }
};QTEST_MAIN(HistoryGui)
#include "test_history_view.moc"
