// The tray icon follows each stage of the work, and a failure leaves it without staying on it.
#include "fixtures/U2Fixtures.h"
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include "ui/TrayController.h"
#include "ui/TrayMenuSettle.h"
#include "ui/TrayMenu.h"
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include "ui/Ui.h"
#include <QAction>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QApplication>
#include <QMenu>
#include <QSystemTrayIcon>
#include <QTimer>
#include "fixtures/Waits.h"

using namespace putgd;
using namespace putgd::test;
namespace {
// The clipboard sentence as completionMessage built it before it was built whole from state: built, then rewritten
// with replace(). Kept here only as the reference the new sentences must match byte for byte.
QString clipboardSentenceBefore(const QJsonObject& operation){
 const auto error=operation["error"].toObject();const auto items=operation["items"].toArray();const auto state=operation["state"].toString();
 const auto copy=operation["copyStatus"].toString();
 bool localOnly=!items.isEmpty();
 for(const auto& value:items)localOnly=localOnly&&value.toObject()["uploadStatus"]=="local_only";
 // A suppressed copy (#473) is deliberate: the clipboard moved on, or a newer
 // copy took its place, between the capture and the link. Say so, and where
 // the link still is.
 bool encrypted=!items.isEmpty(),passphrase=false;
 for(const auto& value:items){const auto encrypt=value.toObject()["encrypt"].toObject();encrypted&=encrypt["status"]=="encrypted";passphrase|=encrypt["passphrase"].toBool();}
 // The notice counts the links the clipboard commits actually held (a removed or failed one isn't among
 // them), and what was to be copied. With "list" (#2127) several links went once, as one list; with
 // each_link (#2289) each went on its own as its file finished, so the clipboard holds the last.
 const auto copyInfo=operation["copy"].toObject();
 const int links=copyInfo.contains("copied")?copyInfo["copied"].toInt():1,wanted=copyInfo.contains("links")?copyInfo["links"].toInt():1;
 const bool copiedEncrypted=copyInfo.contains("encrypted")?copyInfo["encrypted"].toBool():encrypted;
 const QString oneAtATime=links>1&&copyInfo["separately"].toBool()?QStringLiteral(" one at a time"):QString();
 const bool page=operation["action"]=="page";
 QString copied=copy=="copied"&&page?(copiedEncrypted?QStringLiteral("Encrypted album link copied to clipboard."):QStringLiteral("Album link copied to clipboard."))+(copiedEncrypted&&passphrase?QStringLiteral(" Send the passphrase separately."):QString()):
  copy=="copied"?(localOnly?"Result copied to clipboard.":copiedEncrypted?(links>1?QStringLiteral("%1 encrypted links copied to clipboard%2.").arg(links).arg(oneAtATime):QStringLiteral("Encrypted link copied to clipboard."))+(passphrase?QStringLiteral(" Send the passphrase separately."):QString()):links>1?QStringLiteral("%1 links copied to clipboard%2.").arg(links).arg(oneAtATime):QStringLiteral("Link copied to clipboard.")):copy=="failed"?(localOnly?"Couldn't copy the result.":wanted>1?"Couldn't copy the links.":"Couldn't copy the link."):
  copy=="suppressed"?(localOnly?"Result not copied because your clipboard changed. Copy it from History.":wanted>1?"Links not copied because your clipboard changed. Copy them from History.":"Link not copied because your clipboard changed. Copy it from History."):
  // #2289: each_link copied some of several links, then a clipboard change or a failed copy stopped the rest.
  copy=="partial"&&!localOnly&&!page&&links>0&&wanted>links?QStringLiteral("%1 of %2 %3 copied to clipboard%4. Copy the rest from History.").arg(links).arg(wanted).arg(copiedEncrypted?QStringLiteral("encrypted links"):QStringLiteral("links"),oneAtATime)+(copiedEncrypted&&passphrase?QStringLiteral(" Send the passphrase separately."):QString()):QString{};
 // #2180: a Markdown or HTML copy says so, since the clipboard doesn't hold a bare link.
 if(const auto format=copyInfo["format"].toString();(copy=="copied"||copy=="partial")&&!localOnly&&(format=="markdown"||format=="html")){copied.replace(QStringLiteral("copied to clipboard"),format=="html"?QStringLiteral("copied as HTML"):QStringLiteral("copied as Markdown"));
  // History's Copy link is the bare link, so the rest of a Markdown copy names the action that gives it back.
  if(format=="markdown")copied.replace(QStringLiteral("Copy the rest from History."),QStringLiteral("Use Copy as Markdown in History for the rest."));
  // History has no HTML copy: its Copy link gives the bare link.
  else copied.replace(QStringLiteral("Copy the rest from History."),QStringLiteral("Copy the rest from History as plain links."));}
 // History's Copy link is the bare link, so a Markdown copy that didn't land names the action that gives it back.
 else if(copy=="suppressed"&&!localOnly&&format=="markdown")copied.replace(QRegularExpression(QStringLiteral("Copy (it|them) from History\\.$")),QStringLiteral("Use Copy as Markdown in History."));
 // #2289: links copied one at a time each replaced the one before, so a paste gives only the last. Sr Manager
 // 2026-12-08: said as its own sentence after the count.
 if(copy=="copied"&&!oneAtATime.isEmpty())copied.replace(QStringLiteral(" one at a time."),QStringLiteral(". Each link was copied as it finished; the clipboard has the last one."));
 (void)error;(void)state;
 return copied;
}
}

class ResidentTray final : public QObject {
 Q_OBJECT
private slots:
 void initTestCase(){
  // This suite posts synthetic critical failures. On a desktop's real bus they land in its notifications (#1307),
  // so it runs only where nothing can show them: no bus, or a private one with no notification server to reach.
  const auto bus=QDBusConnection::sessionBus();
  if(bus.isConnected()&&bus.interface()){
   const QString server("org.freedesktop.Notifications");
   if(bus.interface()->isServiceRegistered(server).value()||bus.interface()->activatableServiceNames().value().contains(server))
    QFAIL("Refusing a session bus with a notification server: run through ctest (gui_tray), which uses dbus-run-session with tests/fixtures/dbus-session-isolated.conf");
  }
  // Outside any seasonal artwork, so the icons compare with the plain tray glyph.
  qputenv("PUTGD_TRAY_CALENDAR_NOW","2026-06-15T12:00:00");
 }
 // A failure badges the icon, then lets it go back to normal; the menu row stays until it is reviewed.
 void failuresClearFromTheIconButStayInTheMenu() {
  QTemporaryDir directory;ProviderRegistry providers;SettingsService settings(directory.filePath("config.json"));Source source;
  OperationService operations(directory.filePath("data"),settings,providers,source);PUTGD_TRY_VERIFY(operations.ready());
  QStringList views;TrayController controller(operations,[&](const QString& view){views<<view;},[]{});auto* tray=controller.findChild<QSystemTrayIcon*>();
  auto* failureTimer=controller.findChild<QTimer*>("trayFailureTimer");QVERIFY(failureTimer);failureTimer->setInterval(600);
  const auto idle=tray->icon().pixmap(24,24).toImage();const auto failed=Ui::icon("tray",Theme::trayTints(false).error,-2).pixmap(24,24).toImage();
  controller.notifyFailure({"fixture_failed","Synthetic error",{}});QCOMPARE(tray->icon().pixmap(24,24).toImage(),failed);
  QCOMPARE(controller.trayIconState()["activity"].toString(),QString("failed"));
  PUTGD_TRY_COMPARE(tray->icon().pixmap(24,24).toImage(),idle);
  auto* entry=tray->contextMenu()->findChild<QAction*>("trayFailedUploads");QVERIFY(entry->isVisible());entry->trigger();QCOMPARE(views,QStringList{"history"});
  QStringList seen;for(const auto& value:controller.trayIconState()["history"].toArray())seen<<value.toObject()["activity"].toString();
  QCOMPARE(seen,(QStringList{"failed","idle"}));
 }
 // An upload the provider finishes at once ends before the batched observations show its
 // processing or upload, and inside the capture stage's dwell: the icon still walks every
 // stage the outcome proves ran and ends idle, moved only by its own timers.
 void aFastUploadStepsThroughEveryStageAndEndsIdle() {
  QTemporaryDir directory;ProviderRegistry providers;auto provider=std::make_shared<OpaqueProvider>();providers.add("opaque",provider);
  SettingsService settings(directory.filePath("config.json"),[&](auto id,auto value){return providers.validate(id,value);});QVERIFY(settings.save(configuration(directory.path()),{}));
  Source source;source.payload=textPayload();
  OperationService operations(directory.filePath("data"),settings,providers,source);PUTGD_TRY_VERIFY(operations.ready());
  TrayController controller(operations,[](const QString&){},[]{});
  operations.invoke("clipboard",[](Error e,QJsonObject){QVERIFY(!e);});
  PUTGD_TRY_COMPARE(controller.trayIconState()["activity"].toString(),QString("complete"));
  PUTGD_TRY_COMPARE(controller.trayIconState()["activity"].toString(),QString("idle"));
  QStringList seen;for(const auto& value:controller.trayIconState()["history"].toArray())seen<<value.toObject()["activity"].toString();
  QCOMPARE(seen,(QStringList{"capturing","processing","uploading","complete","idle"}));
 }
 // KDE holds the default Ctrl+Shift+1 as Ctrl+! (its "effective" chord); the menu still
 // names the configured key, as the Hotkeys page does, not the shifted symbol.
 void menuHintsShowTheConfiguredHotkeyNotTheDesktopsShiftedSymbol() {
  QTemporaryDir directory;ProviderRegistry providers;SettingsService settings(directory.filePath("config.json"));Source source;
  const auto bound=[](const char* requested,const char* effective,const char* actual){return QJsonObject{{"requested",requested},{"effective",effective},{"actual",QJsonArray{actual}},{"bound",true},{"state","bound"}};};
  source.shortcuts={{"available",true},{"bindings",QJsonObject{{"region",bound("Ctrl+Shift+1","Ctrl+!","Ctrl+!")},{"window",bound("Ctrl+Shift+2","Ctrl+Shift+2","Meta+W")}}}};
  OperationService operations(directory.filePath("data"),settings,providers,source);PUTGD_TRY_VERIFY(operations.ready());
  TrayController controller(operations,[](const QString&){},[]{});auto* menu=controller.findChild<QSystemTrayIcon*>()->contextMenu();
  const auto row=[menu](const char* name){auto* entry=menu->findChild<QAction*>(name);return entry?entry->text():QString("missing");};
  QCOMPARE(row("region"),Settings::actionLabel("region")+"\tCtrl+Shift+1");
  // A chord rebound in the desktop (Budgie's rc.xml entry, still bound) is what fires, so it is what the row names.
  QCOMPARE(row("window"),Settings::actionLabel("window")+"\tMeta+W");
  QCOMPARE(row("desktop"),Settings::actionLabel("desktop"));
 }
 // New work always shows; a failure or completion shows only once the work has ended.
 // A wrong row here shows an old error over a new upload, or a finished glyph for work still running.
 void activityFollowsTheInputs_data() {
  using A=TrayController::Activity;
  QTest::addColumn<int>("working");QTest::addColumn<bool>("failure");QTest::addColumn<bool>("complete");QTest::addColumn<int>("expected");
  const auto row=[](const char* name,A working,bool failure,bool complete,A expected){QTest::newRow(name)<<int(working)<<failure<<complete<<int(expected);};
  row("idle",A::Idle,false,false,A::Idle);
  row("capturing",A::Capturing,false,false,A::Capturing);
  row("processing",A::Processing,false,false,A::Processing);
  row("uploading",A::Uploading,false,false,A::Uploading);
  row("complete",A::Idle,false,true,A::Complete);
  row("failed",A::Idle,true,false,A::Failed);
  row("failure beats an older completion",A::Idle,true,true,A::Failed);
  row("new work hides a failure",A::Capturing,true,false,A::Capturing);
  row("new work hides a completion",A::Processing,false,true,A::Processing);
 }
 void activityFollowsTheInputs() {
  QFETCH(int,working);QFETCH(bool,failure);QFETCH(bool,complete);QFETCH(int,expected);
  QCOMPARE(int(TrayController::activityFor({TrayController::Activity(working),failure,complete})),expected);
 }
 // Which stage an operation's own state shows.
 void stageFollowsTheOperation_data() {
  using A=TrayController::Activity;
  QTest::addColumn<QJsonObject>("operation");QTest::addColumn<int>("expected");
  const QJsonObject upload{{"providerId","s3"}};
  const auto op=[](const QString& action,const QString& state,const QString& phase,const QJsonObject& destination={},const QJsonArray& items={}){
   return QJsonObject{{"action",action},{"state",state},{"phase",phase},{"destination",destination},{"items",items}};};
  QTest::newRow("accepted")<<op("region","accepted","accepted")<<int(A::Capturing);
  QTest::newRow("selecting a region")<<op("region","acquiring","acquiring")<<int(A::Capturing);
  QTest::newRow("editing")<<op("edit","editing","editing")<<int(A::Processing);
  QTest::newRow("reading text")<<op("text","recognizing","recognizing")<<int(A::Processing);
  QTest::newRow("saving a local copy only")<<op("region","running","saving_local")<<int(A::Processing);
  QTest::newRow("captured, its artifact being prepared")<<op("region","acquiring","preparing")<<int(A::Processing);
  QTest::newRow("captured, queued for import")<<op("region","acquiring","queued")<<int(A::Processing);
  QTest::newRow("stored, still preparing its artifact")<<op("region","stored","preparing",upload)<<int(A::Processing);
  QTest::newRow("checking the destination")<<op("region","running","preflight",upload)<<int(A::Processing);
  QTest::newRow("upload phase")<<op("region","running","uploading",upload)<<int(A::Uploading);
  QTest::newRow("an item uploading")<<op("region","running","saving_local",upload,QJsonArray{QJsonObject{{"uploadStatus","uploading"}}})<<int(A::Uploading);
  QTest::newRow("recording keeps its badge")<<op("record","recording","recording",upload)<<int(A::Idle);
  QTest::newRow("recording review keeps its badge")<<op("record","recording","review",upload)<<int(A::Idle);
  QTest::newRow("recording encoding after Upload")<<op("record","recording","encoding",upload)<<int(A::Processing);
 }
 void stageFollowsTheOperation() {
  QFETCH(QJsonObject,operation);QFETCH(int,expected);
  QCOMPARE(int(TrayController::stageOf(operation)),expected);
 }
 // A file that is on the storage and only lacks its link is never called a failed upload: a user told
 // so uploads it again or gives up on a file that is already stored (#1399). Every other case keeps its text.
 void uploadedFilesWithoutTheirLinkAreNotFailedUploads_data() {
  QTest::addColumn<QJsonArray>("items");QTest::addColumn<QString>("expected");
  const auto item=[](const QString& upload,const QString& share,const QString& errorCode={},const QString& intent={}){
   return QJsonObject{{"uploadStatus",upload},{"shareStatus",share},{"shareIntent",intent},{"error",errorCode.isEmpty()?QJsonObject{}:QJsonObject{{"code",errorCode},{"message","Synthetic"}}}};};
  // A link still wanted names History's one-click Finish share link, or Retry upload while a file still needs its upload (#1496).
  QTest::newRow("wanted link unconfirmed")<<QJsonArray{item("uploaded","unknown",{},"create")}<<"Uploaded, but the share link couldn't be confirmed. Select Finish share link in History.";
  QTest::newRow("wanted link not made after inspection")<<QJsonArray{item("uploaded","private",{},"create")}<<"Uploaded, but the share link couldn't be created. Select Finish share link in History.";
  {auto deleted=item("uploaded","unknown",{},"create");deleted["remoteStatus"]="removed";QTest::newRow("wanted link of a deleted file")<<QJsonArray{deleted}<<"Uploaded, but the share link couldn't be confirmed. Select Inspect link in History.";}
  QTest::newRow("wanted link with a failed upload")<<QJsonArray{item("failed","not_requested","permission_denied"),item("uploaded","unknown",{},"create")}<<"1 of 2 files uploaded. 1 failed: access denied by the destination. 1 share link couldn't be confirmed. Select Retry upload in History.";
  QTest::newRow("link unknown")<<QJsonArray{item("uploaded","unknown")}<<"Uploaded, but the share link couldn't be confirmed. Select Inspect link in History.";
  QTest::newRow("link changed")<<QJsonArray{item("uploaded","changed")}<<"Uploaded, but the share link couldn't be confirmed. Select Inspect link in History.";
  QTest::newRow("link failed")<<QJsonArray{item("uploaded","failed","permission_denied")}<<"Uploaded, but the share link couldn't be created: access denied by the destination. Select Create share link in History.";
  QTest::newRow("batch, one link")<<QJsonArray{item("uploaded","shared"),item("uploaded","unknown")}<<"2 files uploaded, but 1 share link couldn't be confirmed. Select Inspect link in History.";
  QTest::newRow("batch, upload and link")<<QJsonArray{item("failed","not_requested","permission_denied"),item("uploaded","failed")}<<"1 of 2 files uploaded. 1 failed: access denied by the destination. 1 share link couldn't be created. Select Create share link in History.";
  QTest::newRow("failed upload, unchanged")<<QJsonArray{item("failed","not_requested","permission_denied")}<<"Upload failed: access denied by the destination.";
 }
 void uploadedFilesWithoutTheirLinkAreNotFailedUploads() {
  QFETCH(QJsonArray,items);QFETCH(QString,expected);
  const QJsonObject operation{{"state","partial"},{"copyStatus","no_result"},{"items",items}};
  QCOMPARE(TrayController::completionMessage(operation,false),expected);
 }
 // Image-only council 2026-12-08: one notice for a split request (TrayController::requestNotice), one row per case Sol
 // found. The parts are the operations' finished records; Pics is the image host, Files its Other uploads destination.
 void aSplitRequestSaysEveryPartOnce_data() {
  QTest::addColumn<QJsonArray>("parts");QTest::addColumn<QString>("title");QTest::addColumn<bool>("warning");
  QTest::addColumn<QString>("diagnostics");QTest::addColumn<QString>("message");
  const auto file=[](const QString& name,const QString& status,const QJsonObject& extra={}){QJsonObject item{{"uploadStatus",status},{"artifact",QJsonObject{{"name",name}}}};
   if(status=="uploaded"){item["shareStatus"]="shared";item["receipt"]=QJsonObject{{"directUrl","https://x/"+name}};}for(auto it=extra.begin();it!=extra.end();++it)item[it.key()]=it.value();return item;};
  const auto part=[](const QString& id,const QString& profile,const QString& state,const QJsonArray& items,const QString& copyStatus,const QJsonObject& copy,const QJsonObject& extra={}){
   QJsonObject op{{"id",id},{"state",state},{"destination",QJsonObject{{"profileId",profile}}},{"items",items},{"copyStatus",copyStatus},{"copy",copy},{"request",QJsonObject{{"files",qMax(1,int(items.size()))}}}};
   for(auto it=extra.begin();it!=extra.end();++it)op[it.key()]=it.value();return op;};
  const auto copy=[](int links,int copied,bool listed){return QJsonObject{{"links",links},{"copied",copied},{"listed",listed}};};
  const QJsonObject noCopy{{"links",0},{"copied",0}};
  const QJsonObject refusal{{"code","destination_object_too_large"},{"message","photo.png: This file is 30 MB. Pics accepts files up to 20 MB."},
                            {"details",QJsonObject{{"ruleRefusal",true},{"profileId","pics"},{"cause","photo.png: This file is 30 MB. Pics accepts files up to 20 MB."}}}};
  const auto refused=[&](const QString& id){return part(id,"pics","failed",{},"pending",{},{{"error",refusal}});};
  const auto denied=QJsonObject{{"error",QJsonObject{{"code","access_denied"},{"message","Access denied"}}}};
  const auto uploadedFiles=part("f","files","completed",{file("a.txt","uploaded")},"copied",copy(1,1,true));
  const auto uploadedPics=part("p","pics","completed",{file("a.png","uploaded"),file("b.png","uploaded")},"copied",copy(2,2,true));
  QTest::newRow("all uploaded, one list")<<QJsonArray{uploadedPics,uploadedFiles}<<"Upload complete"<<false<<""
   <<"2 files uploaded to Pics and 1 to Files. 3 links copied to clipboard.";
  QTest::newRow("A6 each link on its own")<<QJsonArray{part("p","pics","completed",{file("a.png","uploaded")},"copied",copy(1,1,false)),part("f","files","completed",{file("a.txt","uploaded")},"copied",copy(1,1,false))}
   <<"Upload complete"<<false<<""<<"1 file uploaded to Pics and 1 to Files. 2 links copied to clipboard. Each link was copied as it finished; the clipboard has the last one.";
  QTest::newRow("A3 one part refused by a rule")<<QJsonArray{uploadedFiles,refused("r")}<<"1 of 2 uploaded"<<false<<""
   <<"1 file uploaded to Files. photo.png: This file is 30 MB. Pics accepts files up to 20 MB. Link copied to clipboard.";
  QTest::newRow("A5 uploaded, share link failed")<<QJsonArray{uploadedPics,part("f","files","partial",{file("a.txt","uploaded",{{"shareStatus","failed"}})},"no_result",noCopy)}
   <<"Finished with errors"<<true<<"f"<<"2 files uploaded to Pics. 1 file uploaded to Files. Its share link couldn't be created or confirmed. Check it in History. 2 links copied to clipboard.";
  QTest::newRow("A15 uploaded, local copy failed")<<QJsonArray{uploadedPics,part("f","files","completed",{file("a.txt","uploaded",{{"local",QJsonObject{{"status","failed"}}}})},"copied",copy(1,1,true))}
   <<"Finished with errors"<<true<<"f"<<"2 files uploaded to Pics. 1 file uploaded to Files. Its local copy couldn't be saved. 3 links copied to clipboard.";
  QTest::newRow("A16 failed part has nothing to copy")<<QJsonArray{part("e","pics","failed",{file("photo.png","failed",denied)},"no_result",noCopy),part("f","files","completed",{file("a.txt","uploaded"),file("b.txt","uploaded")},"copied",copy(2,2,true))}
   <<"Finished with errors"<<true<<"e"<<"2 files uploaded to Files. photo.png couldn't upload to Pics (access denied by the destination). 2 links copied to clipboard.";
  QTest::newRow("A18 a part copied by hand")<<QJsonArray{uploadedPics,part("f","files","completed",{file("a.txt","uploaded")},"copied",copy(1,1,false))}
   <<"Upload complete"<<false<<""<<"2 files uploaded to Pics and 1 to Files. 3 links copied to clipboard. Each link was copied as it finished; the clipboard has the last one.";
  QTest::newRow("A20 a part cancelled before it started")<<QJsonArray{uploadedFiles,part("c","pics","cancelled",{},"pending",{},{{"cancelled",true}})}
   <<"1 of 2 uploaded"<<false<<""<<"1 file uploaded to Files. 1 file for Pics was cancelled. Link copied to clipboard.";
  QTest::newRow("A21 copied beats suppressed")<<QJsonArray{part("p","pics","completed",{file("a.png","uploaded"),file("b.png","uploaded")},"partial",copy(2,1,false)),part("f","files","completed",{file("a.txt","uploaded")},"suppressed",copy(1,0,false))}
   <<"Upload complete"<<false<<""<<"2 files uploaded to Pics and 1 to Files. 1 of 3 links copied to clipboard. Copy the rest from History.";
  QTest::newRow("A22 link and local copy both failed")<<QJsonArray{uploadedPics,part("f","files","partial",{file("a.txt","uploaded",{{"shareStatus","failed"},{"local",QJsonObject{{"status","failed"}}}})},"no_result",noCopy)}
   <<"Finished with errors"<<true<<"f"<<"2 files uploaded to Pics. 1 file uploaded to Files. Its share link couldn't be created or confirmed. Check it in History. Its local copy couldn't be saved. 2 links copied to clipboard.";
  QTest::newRow("A23 a part skipped its file (name exists)")<<QJsonArray{part("p","pics","completed",{file("a.png","uploaded")},"copied",copy(1,1,true)),part("f","files","completed",{file("a.txt","skipped")},"no_result",noCopy)}
   <<"1 of 2 uploaded"<<false<<""<<"1 file uploaded to Pics. 1 file for Files was skipped because its name already exists there. Link copied to clipboard.";
  QTest::newRow("A24 a part that uploaded nothing lost its local copy")<<QJsonArray{uploadedPics,part("f","files","failed",{file("a.txt","failed",{{"error",QJsonObject{{"code","access_denied"},{"message","Access denied"}}},{"local",QJsonObject{{"status","failed"}}}})},"no_result",noCopy)}
   <<"Finished with errors"<<true<<"f"<<"2 files uploaded to Pics. a.txt couldn't upload to Files (access denied by the destination). The local copy for Files couldn't be saved. 2 links copied to clipboard.";
  QTest::newRow("CodeRabbit two files with the same name")<<QJsonArray{part("p","pics","completed",{file("a.png","uploaded")},"copied",copy(1,1,true)),part("f","files","completed",{file("report.txt","conflict"),file("report.txt","conflict")},"no_result",noCopy)}
   <<"1 of 3 uploaded"<<false<<""<<"1 file uploaded to Pics. 2 files for Files weren't uploaded because they share a name with another file in this upload. Link copied to clipboard.";
  QTest::newRow("mixed: copied and failed copy")<<QJsonArray{uploadedPics,part("f","files","completed",{file("a.txt","uploaded")},"failed",copy(1,0,true))}
   <<"Upload complete"<<false<<""<<"2 files uploaded to Pics and 1 to Files. 2 of 3 links copied to clipboard. Copy the rest from History.";
  QTest::newRow("mixed: every copy suppressed")<<QJsonArray{part("p","pics","completed",{file("a.png","uploaded")},"suppressed",copy(1,0,true)),part("f","files","completed",{file("a.txt","uploaded")},"suppressed",copy(1,0,true))}
   <<"Upload complete"<<false<<""<<"1 file uploaded to Pics and 1 to Files. Links not copied because your clipboard changed. Copy them from History.";
 }
 void aSplitRequestSaysEveryPartOnce() {
  QFETCH(QJsonArray,parts);QFETCH(QString,title);QFETCH(bool,warning);QFETCH(QString,diagnostics);QFETCH(QString,message);
  QList<QJsonObject> list;for(const auto& value:std::as_const(parts))list.append(value.toObject());
  const auto notice=TrayController::requestNotice(list,[](const QString& id){return id=="pics"?QStringLiteral("Pics"):QStringLiteral("Files");});
  QCOMPARE(notice.title,title);QCOMPARE(notice.warning,warning);QCOMPARE(notice.diagnosticsOperation,diagnostics);QCOMPARE(notice.message,message);QVERIFY(!notice.refusal);
 }
 // Every part stopped by a rule: the request didn't start, said as the refusal it is (Sol A3).
 void aSplitRequestAllRefusedDidntStart() {
  const QJsonObject refusal{{"code","destination_type_unsupported"},{"message","Pics doesn't accept .txt files. R"},{"details",QJsonObject{{"ruleRefusal",true},{"fixIn","otherUploads"},{"profileId","pics"}}}};
  const QJsonObject a{{"id","a"},{"state","failed"},{"items",QJsonArray{}},{"error",refusal}};auto b=a;b["id"]="b";
  const auto notice=TrayController::requestNotice({a,b},[](const QString&){return QStringLiteral("Pics");});
  QVERIFY(notice.refusal);QCOMPARE(notice.title,QString("Upload didn't start"));QCOMPARE(notice.message,QString("Pics doesn't accept .txt files. R"));
 }
 // #2436: an uploaded page whose link wasn't given out (plain http) says why, alone, beside a copied sibling, and in a
 // batch where another file failed.
 void withheldPageLinkSaysWhy() {
  const QString why=QStringLiteral("The destination answered with a plain http link, so put.gd didn't give out this encrypted link.");
  const QJsonObject withheld{{"uploadStatus","uploaded"},{"shareStatus","shared"},{"encrypt",QJsonObject{{"status","encrypted"},{"keyForgotten",true}}},{"error",QJsonObject{{"code","page_link_insecure"},{"message",why}}}};
  const QJsonObject copied{{"uploadStatus","uploaded"},{"shareStatus","shared"},{"receipt",QJsonObject{{"directUrl","https://a"}}}};
  const QJsonObject failed{{"uploadStatus","failed"},{"shareStatus","not_requested"},{"error",QJsonObject{{"code","permission_denied"},{"message","Access denied"}}}};
  QVERIFY(TrayController::completionMessage({{"state","completed"},{"copyStatus","no_result"},{"items",QJsonArray{withheld}}},false).contains(why));
  QVERIFY(TrayController::completionMessage({{"state","completed"},{"copyStatus","copied"},{"items",QJsonArray{copied,withheld}},{"copy",QJsonObject{{"links",1},{"copied",1}}}},false).contains(why));
  const auto partial=TrayController::completionMessage({{"state","partial"},{"copyStatus","no_result"},{"items",QJsonArray{withheld,failed}}},false);
  QVERIFY2(partial.contains(why)&&partial.contains("1 failed"),qPrintable(partial));
 }
 // #2127: one request's several links copied as one list ("list"); the notice says how many. #2289: with
 // each_link they were copied one at a time, so the clipboard holds the last, and the notice says that.
 void severalLinksCopiedSayHowMany() {
  const auto item=[](const QString& url,bool encrypted){QJsonObject value{{"uploadStatus","uploaded"},{"shareStatus","shared"},{"receipt",QJsonObject{{"directUrl",url}}}};if(encrypted)value["encrypt"]=QJsonObject{{"status","encrypted"}};return value;};
  const auto copy=[](int links,int copied,bool encrypted){return QJsonObject{{"links",links},{"copied",copied},{"encrypted",encrypted}};};
  QJsonObject operation{{"state","completed"},{"copyStatus","copied"},{"items",QJsonArray{item("https://a",false),item("https://b",false),item("https://c",false)}},{"copy",copy(3,3,false)}};
  QCOMPARE(TrayController::completionMessage(operation,false),QString("3 files uploaded. 3 links copied to clipboard."));
  // The count is what the clipboard held: a link removed before the copy isn't counted.
  operation["copy"]=copy(2,2,false);
  QCOMPARE(TrayController::completionMessage(operation,false),QString("3 files uploaded. 2 links copied to clipboard."));
  operation["items"]=QJsonArray{item("https://a#v1.k",true),item("https://b#v1.k",true)};operation["copy"]=copy(2,2,true);
  QCOMPARE(TrayController::completionTitle(operation),QString("Encrypted links copied"));
  QCOMPARE(TrayController::completionMessage(operation,false),QString("2 files uploaded. 2 encrypted links copied to clipboard."));
  operation["copy"]=copy(2,1,true);
  QCOMPARE(TrayController::completionTitle(operation),QString("Encrypted link copied"));
  QCOMPARE(TrayController::completionMessage(operation,false),QString("2 files uploaded. Encrypted link copied to clipboard."));
  // #2289: each_link copied every link on its own; a single link copied that way reads as before.
  {auto info=copy(2,2,true);info["separately"]=true;operation["copy"]=info;}
  QCOMPARE(TrayController::completionTitle(operation),QString("Encrypted links copied"));
  QCOMPARE(TrayController::completionMessage(operation,false),QString("2 files uploaded. 2 encrypted links copied to clipboard. Each link was copied as it finished; the clipboard has the last one."));
  operation["items"]=QJsonArray{item("https://a",false),item("https://b",false),item("https://c",false),item("https://d",false)};
  {auto info=copy(4,4,false);info["separately"]=true;operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("4 files uploaded. 4 links copied to clipboard. Each link was copied as it finished; the clipboard has the last one."));
  {auto info=copy(4,4,false);info["separately"]=true;info["format"]="markdown";operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("4 files uploaded. 4 links copied as Markdown. Each link was copied as it finished; the clipboard has the last one."));
  {auto info=copy(4,1,false);info["separately"]=true;operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("4 files uploaded. Link copied to clipboard."));
  // Some copied, then a clipboard change or a failed copy stopped the rest: say how many, and where the rest are.
  operation["copyStatus"]="partial";{auto info=copy(4,2,false);info["separately"]=true;operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("4 files uploaded. 2 of 4 links copied to clipboard one at a time. Copy the rest from History."));
  operation["copy"]=copy(4,1,false);
  QCOMPARE(TrayController::completionMessage(operation,false),QString("4 files uploaded. 1 of 4 links copied to clipboard. Copy the rest from History."));
  {auto info=copy(4,2,false);info["separately"]=true;info["format"]="markdown";operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("4 files uploaded. 2 of 4 links copied as Markdown one at a time. Use Copy as Markdown in History for the rest."));
  // History has no HTML copy, so the rest come back as plain links.
  {auto info=copy(4,2,false);info["separately"]=true;info["format"]="html";operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("4 files uploaded. 2 of 4 links copied as HTML one at a time. Copy the rest from History as plain links."));
  operation["copyStatus"]="copied";
  operation["items"]=QJsonArray{item("https://a#v1.k",true),item("https://b#v1.k",true)};
  // Several links that weren't copied are spoken of in the plural.
  operation["copyStatus"]="suppressed";operation["copy"]=copy(2,0,false);
  QVERIFY2(TrayController::completionMessage(operation,false).contains("Links not copied because your clipboard changed. Copy them from History."),qPrintable(TrayController::completionMessage(operation,false)));
  operation["copyStatus"]="failed";
  QVERIFY2(TrayController::completionMessage(operation,false).contains("Couldn't copy the links."),qPrintable(TrayController::completionMessage(operation,false)));
  operation=QJsonObject{{"state","completed"},{"copyStatus","copied"},{"items",QJsonArray{item("https://a",false)}},{"copy",copy(1,1,false)}};
  QCOMPARE(TrayController::completionMessage(operation,false),QString("Uploaded. Link copied to clipboard."));
  // #2180: a Markdown or HTML copy is named as one.
  {auto info=copy(2,2,false);info["format"]="markdown";operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("Uploaded. 2 links copied as Markdown."));
  {auto info=copy(1,1,false);info["format"]="html";operation["copy"]=info;}
  QCOMPARE(TrayController::completionMessage(operation,false),QString("Uploaded. Link copied as HTML."));
  // A Markdown copy that didn't land names the History action that gives it back (Copy link is bare).
  operation["copyStatus"]="suppressed";{auto info=copy(1,0,false);info["format"]="markdown";operation["copy"]=info;}
  QVERIFY2(TrayController::completionMessage(operation,false).contains("Link not copied because your clipboard changed. Use Copy as Markdown in History."),qPrintable(TrayController::completionMessage(operation,false)));
 }
 // Show recording's short phase comes from the phase id, never from the phase's words: with the words changed,
 // each phase still gets its word, and an unknown phase reads as live.
 void showRecordingRowFollowsThePhaseId() {
  const QHash<QString,QString> expected{{"preparing","setup"},{"ready","ready"},{"recording","live"},{"paused","paused"},{"stopping","ending"},
   {"reviewing","review"},{"exporting","saving"},{"encoding","encode"},{"something_new","live"}};
  for(auto it=expected.cbegin();it!=expected.cend();++it){traymenu::State state;state.recording="Reworded phase";state.recordingPhase=it.key();
   QCOMPARE(traymenu::shown(43,state).label,QString("Show recording (%1)").arg(it.value()));}
  traymenu::State idle;QCOMPARE(traymenu::shown(43,idle).label,QString("Show recording"));QVERIFY(!traymenu::shown(43,idle).visible);
 }
 // The clipboard sentence is built whole from the copy's state, never by rewriting a built sentence: for every
 // copy outcome, kind, count, format and encryption it reads byte for byte as the replace()-built one did.
 void clipboardSentenceIsBuiltFromStateNotRewritten() {
  int checked=0;
  for(const QString copy:{"copied","failed","suppressed","partial","no_result"})for(const bool page:{false,true})for(const bool local:{false,true})
  for(const bool encrypted:{false,true})for(const bool passphrase:{false,true})for(const int links:{0,1,2,3})for(const int wanted:{1,2,4})
  for(const bool separately:{false,true})for(const QString format:{"","markdown","html"})for(const QString state:{"completed","failed"}){
   if(state=="completed"&&local)continue;// a local-only success says its own words, with no clipboard sentence
   QJsonArray items;for(int i=0;i<2;++i){QJsonObject item{{"uploadStatus",local?"local_only":state=="completed"?"uploaded":"failed"}};if(encrypted)item["encrypt"]=QJsonObject{{"status","encrypted"},{"passphrase",passphrase}};items.append(item);}
   QJsonObject info{{"copied",links},{"links",wanted},{"encrypted",encrypted},{"separately",separately}};if(!format.isEmpty())info["format"]=format;
   QJsonObject operation{{"state",state},{"copyStatus",copy},{"items",items},{"copy",info}};if(page)operation["action"]="page";
   auto without=operation;without["copyStatus"]="none";
   const auto before=clipboardSentenceBefore(operation);
   const auto expected=TrayController::completionMessage(without,false)+(before.isEmpty()?QString():" "+before);
   QCOMPARE(TrayController::completionMessage(operation,false),expected);++checked;
  }
  QVERIFY(checked>2000);
 }
 // #2427: the diagnostics button names what the person did, never "operation"; #2428: a file left out for its size.
 void diagnosticsNameTheActionAndLeftOutFilesAreSaid() {
  for(const auto& action:Settings::invocableActionNames()+QStringList{"files","page","diagnostics","regionencrypted",""}){
   const auto text=TrayController::diagnosticsActionText(QJsonObject{{"action",action},{"state","failed"},{"items",QJsonArray{}}});
   QVERIFY2(text.startsWith("Save diagnostics for this ")&&!text.contains("operation"),qPrintable(action+": "+text));
  }
  QCOMPARE(TrayController::diagnosticsActionText(QJsonObject{{"action","clipboard"},{"items",QJsonArray{}}}),QString("Save diagnostics for this upload"));
  const auto item=[](const QString& url){return QJsonObject{{"uploadStatus","uploaded"},{"shareStatus","shared"},{"receipt",QJsonObject{{"directUrl",url}}}};};
  const QJsonObject request{{"skipped",QJsonArray{QJsonObject{{"name","big.mov"}}}},{"selected",5},{"leftOut","big.mov is 3.1 GB and Files accepts files up to 2 GB, so it wasn't sent."}};
  QJsonObject operation{{"state","completed"},{"copyStatus","copied"},{"items",QJsonArray{item("https://a"),item("https://b"),item("https://c"),item("https://d")}},{"copy",QJsonObject{{"links",4},{"copied",4}}},{"request",request}};
  QCOMPARE(TrayController::completionTitle(operation),QString("4 of 5 files uploaded"));
  QCOMPARE(TrayController::completionMessage(operation,false),QString("big.mov is 3.1 GB and Files accepts files up to 2 GB, so it wasn't sent. 4 links copied to clipboard."));
  // Only what was sent counts: a file kept by the name-collision rule wasn't uploaded (Sol S9).
  {auto kept=operation;auto items=kept["items"].toArray();auto skipped=items[3].toObject();skipped["uploadStatus"]="skipped";items[3]=skipped;kept["items"]=items;
   QCOMPARE(TrayController::completionTitle(kept),QString("3 of 5 files uploaded"));}
  // A request split in two names it once, after what each part uploaded.
  auto first=operation;first["id"]="a";first["items"]=QJsonArray{item("https://a"),item("https://b"),item("https://c")};first["copy"]=QJsonObject{{"links",3},{"copied",3}};
  auto second=operation;second["id"]="b";second.remove("request");second["items"]=QJsonArray{item("https://d")};second["copy"]=QJsonObject{{"links",1},{"copied",1}};
  first["request"]=QJsonObject{{"label","Imgur"},{"skipped",request["skipped"]},{"selected",5},{"leftOut",request["leftOut"]}};second["request"]=QJsonObject{{"label","Files"}};
  const auto notice=TrayController::requestNotice({first,second},[](const QString& id){return id;});
  QCOMPARE(notice.title,QString("4 of 5 files uploaded"));
  QCOMPARE(notice.message,QString("3 files uploaded to Imgur and 1 to Files. big.mov is 3.1 GB and Files accepts files up to 2 GB, so it wasn't sent. 4 links copied to clipboard."));
  // One part refused by a rule beside a file left out for its size: the count is still of everything named (Sol S12).
  {auto own=first;own["items"]=QJsonArray{item("https://a")};own["copy"]=QJsonObject{{"links",1},{"copied",1}};
   own["request"]=QJsonObject{{"label","Imgur"},{"skipped",request["skipped"]},{"selected",3},{"leftOut",request["leftOut"]},{"files",1}};
   QJsonObject refused{{"id","b"},{"state","failed"},{"items",QJsonArray{}},{"request",QJsonObject{{"label","Files"},{"files",1}}},
    {"error",QJsonObject{{"code","destination_type_unsupported"},{"message","Neither Imgur nor Files accepts .exe files."},{"details",QJsonObject{{"ruleRefusal",true}}}}}};
   const auto mixed=TrayController::requestNotice({own,refused},[](const QString& id){return id;});
   QCOMPARE(mixed.title,QString("1 of 3 uploaded"));}
 }
 // #1820: an upload the sensitive text check covered says what it covered, never after a check that couldn't finish.
 void aCoveredUploadSaysWhatWasCovered() {
  QJsonObject item;item["uploadStatus"]="uploaded";item["shareStatus"]="shared";
  QJsonObject covered;covered["key"]=2;covered["card"]=1;
  QJsonObject sensitive;sensitive["found"]=QJsonObject();sensitive["complete"]=true;sensitive["covered"]=covered;
  QJsonObject operation;operation["state"]="completed";operation["copyStatus"]="copied";operation["items"]=QJsonArray{item};operation["sensitive"]=sensitive;
  QCOMPARE(TrayController::completionMessage(operation,false),QString("Uploaded. Covered 1 card number and 2 keys or tokens. Link copied to clipboard."));
  sensitive["complete"]=false;sensitive["reason"]="truncated";operation["sensitive"]=sensitive;
  QCOMPARE(TrayController::completionMessage(operation,false),QString("Uploaded. Link copied to clipboard."));
  // A failed upload still says the original wasn't kept.
  QJsonObject original;original["status"]="failed";sensitive["original"]=original;operation["sensitive"]=sensitive;operation["state"]="failed";
  item["uploadStatus"]="failed";operation["items"]=QJsonArray{item};
  QVERIFY(TrayController::completionMessage(operation,false).contains("Couldn't save the unredacted original locally."));
 }
 // #2081: how long each desktop keeps a closed menu on the screen, from its own settings.
 void aClosedMenuFadesForTheDesktopsTime_data() {
  QTest::addColumn<QString>("desktop");QTest::addColumn<QString>("fadingPopups");QTest::addColumn<QString>("factor");
  QTest::addColumn<int>("animations");QTest::addColumn<int>("ms");QTest::addColumn<QString>("source");
  // KWin: 600 ms OutQuart, invisible after 70 % of it, plus a frame.
  QTest::newRow("plasma")<<"KDE"<<""<<""<<-1<<456<<"kwin-fadingpopups";
  QTest::newRow("plasma half speed")<<"KDE"<<"true"<<"2"<<-1<<877<<"kwin-fadingpopups";
  QTest::newRow("plasma instant")<<"KDE"<<""<<"0"<<-1<<34<<"kwin-animations-instant";
  QTest::newRow("plasma no popup fade")<<"KDE"<<"false"<<"1"<<-1<<34<<"kwin-fadingpopups-off";
  QTest::newRow("plasma bad factor")<<"KDE"<<""<<"fast"<<-1<<456<<"kwin-fadingpopups";
  QTest::newRow("gnome")<<"GNOME"<<""<<""<<-1<<184<<"gnome-popup-animation";
  QTest::newRow("ubuntu gnome off")<<"ubuntu:GNOME"<<""<<""<<0<<34<<"gnome-animations-off";
  // Cinnamon shows no fade, with or without its menu effects: one frame.
  QTest::newRow("cinnamon")<<"X-Cinnamon"<<""<<""<<-1<<34<<"cinnamon-menu";
  QTest::newRow("unmeasured")<<"Hyprland"<<""<<""<<-1<<traysettle::unknownFadeMs<<"unmeasured-desktop";
 }
 void aClosedMenuFadesForTheDesktopsTime() {
  QFETCH(QString,desktop);QFETCH(QString,fadingPopups);QFETCH(QString,factor);QFETCH(int,animations);QFETCH(int,ms);QFETCH(QString,source);
  traysettle::FadeInputs in;in.desktop=desktop;in.kwinFadingPopups=fadingPopups;in.kdeAnimationFactor=factor;
  if(animations>=0)in.gnomeAnimations=animations==1;
  const auto fade=traysettle::fade(in);
  QCOMPARE(fade.ms,ms);QCOMPARE(fade.source,source);
  QCOMPARE(traysettle::remainingMs(fade,ms+500),0);QCOMPARE(traysettle::remainingMs(fade,-5),ms);QCOMPARE(traysettle::remainingMs(fade,10),qMax(0,ms-10));
 }
 // Through the controller: a capture chosen in the tray menu waits for the fade, a hotkey starts at once.
 void aMenuCaptureWaitsAndAHotkeyDoesNot() {
  QTemporaryDir directory;
  // KDE at a quarter of the animation speed: a 1.7 s fade, far from a hotkey's start.
  QDir(directory.path()).mkpath("xdg");
  {QFile file(directory.filePath("xdg/kdeglobals"));QVERIFY(file.open(QIODevice::WriteOnly));file.write("[KDE]\nAnimationDurationFactor=4\n");}
  const auto oldConfig=qgetenv("XDG_CONFIG_HOME"),oldDesktop=qgetenv("XDG_CURRENT_DESKTOP");
  const auto restore=qScopeGuard([&]{qputenv("XDG_CONFIG_HOME",oldConfig);qputenv("XDG_CURRENT_DESKTOP",oldDesktop);});
  qputenv("XDG_CONFIG_HOME",directory.filePath("xdg").toUtf8());qputenv("XDG_CURRENT_DESKTOP","KDE");
  ProviderRegistry providers;auto provider=std::make_shared<OpaqueProvider>();providers.add("opaque",provider);
  SettingsService settings(directory.filePath("config.json"),[&](auto id,auto value){return providers.validate(id,value);});QVERIFY(settings.save(configuration(directory.path()),{}));
  Source source;source.payload=textPayload();
  OperationService operations(directory.filePath("data"),settings,providers,source);PUTGD_TRY_VERIFY(operations.ready());
  TrayController controller(operations,[](const QString&){},[]{});auto* tray=controller.findChild<QSystemTrayIcon*>();QVERIFY(tray);
  QElapsedTimer clock;qint64 started=-1;
  connect(&operations,&OperationService::changed,&controller,[&]{if(started<0)started=clock.elapsed();});
  auto* row=tray->contextMenu()->findChild<QAction*>("region");QVERIFY(row);
  clock.start();row->trigger();
  PUTGD_COMPARE_STEADY(started,qint64(-1),1000);
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(started>=0,5000);QVERIFY2(started>=1600,qPrintable(QString::number(started)));
  QCOMPARE(controller.trayMenuState()["settle"].toObject()["command"].toString(),QString("region"));
  QCOMPARE(controller.trayMenuState()["settle"].toObject()["fadeSource"].toString(),QString("kwin-fadingpopups"));
  PUTGD_TRY_VERIFY(operations.activeObservations().isEmpty());
  started=-1;clock.start();controller.invokeShortcut("region");
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(started>=0,1500);QVERIFY2(started<800,qPrintable(QString::number(started)));
 }
 // Only rows that read the screen wait; the others answer the click at once.
 void onlyScreenReadingRowsWait() {
  for(const auto* row:{"region","repeat","window","monitor","desktop","scroll","edit","scrolledit","record","text","copyimage"})QVERIFY2(traysettle::readsScreen(row),row);
  for(const auto* row:{"clipboard","edit-clipboard","edit-file","settings","history","delay-3","show-recording","quit"})QVERIFY2(!traysettle::readsScreen(row),row);
 }
 // The capture starts only after the host's close and the fade after it, in each order hosts send them.
 void aCaptureWaitsUntilTheMenuIsGone() {
  constexpr int fadeMs=120;
  const auto started=[](TrayMenuSettle& settle,const QString& command,QElapsedTimer& clock,qint64& at){clock.start();at=-1;settle.afterMenu(command,[&clock,&at]{at=clock.elapsed();});};
  QElapsedTimer clock;qint64 at=-1;
  {
   // Plasma: "closed" arrives just before "clicked"; the fade runs from the close.
   TrayMenuSettle settle;settle.setFade({fadeMs,"test"});
   settle.menuShown();settle.menuClosed();started(settle,"repeat",clock,at);
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(at>=0,3000);QVERIFY2(at>=fadeMs-5,qPrintable(QString::number(at)));
   QCOMPARE(settle.state()["awaitedClose"].toBool(),false);QCOMPARE(settle.state()["fadeMs"].toInt(),fadeMs);QCOMPARE(settle.state()["command"].toString(),QString("repeat"));
  }
  {
   // GNOME: "clicked" first, "closed" after it. A host that has reported a close before is waited for,
   // even past the fade, and the fade counts from its close.
   TrayMenuSettle settle;settle.setFade({fadeMs,"test"});
   settle.menuShown();settle.menuClosed();settle.menuShown();started(settle,"desktop",clock,at);
   PUTGD_COMPARE_STEADY(at,qint64(-1),fadeMs+60);
   const auto closedAt=clock.elapsed();settle.menuClosed();
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(at>=0,3000);QVERIFY2(at>=closedAt+fadeMs-5,qPrintable(QString("%1 %2").arg(at).arg(closedAt)));
   QCOMPARE(settle.state()["awaitedClose"].toBool(),true);
  }
  {
   // GNOME's first menu: no close reported before, so the fade starts at the click; the
   // close that follows late starts it again, so the capture still waits a whole fade after it.
   TrayMenuSettle settle;settle.setFade({fadeMs,"test"});
   settle.menuShown();started(settle,"repeat",clock,at);
   PUTGD_COMPARE_STEADY(at,qint64(-1),60);
   const auto closedAt=clock.elapsed();settle.menuClosed();
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(at>=0,3000);QVERIFY2(at>=closedAt+fadeMs-5,qPrintable(QString("%1 %2").arg(at).arg(closedAt)));
   QCOMPARE(settle.state()["rebasedOnClose"].toBool(),true);
  }
  {
   // A host that sends "opened" reports its close: on its first menu, with animations off,
   // a close 80 ms after the click is still waited for (bounded by closeWaitMs).
   TrayMenuSettle settle;settle.setFade({traysettle::frameMarginMs,"test"});
   settle.menuShown(true);started(settle,"desktop",clock,at);
   PUTGD_COMPARE_STEADY(at,qint64(-1),80);
   const auto closedAt=clock.elapsed();settle.menuClosed();
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(at>=0,3000);QVERIFY2(at>=closedAt+traysettle::frameMarginMs-5,qPrintable(QString("%1 %2").arg(at).arg(closedAt)));
   QCOMPARE(settle.state()["awaitedClose"].toBool(),true);
  }
  {
   // Cinnamon and Budgie report the menu showing but never its close: the fade runs from the click.
   TrayMenuSettle settle;settle.setFade({fadeMs,"test"});
   settle.menuShown();started(settle,"monitor",clock,at);
   PUTGD_TRY_VERIFY_WITH_TIMEOUT(at>=0,3000);QVERIFY2(at>=fadeMs-5&&at<traysettle::closeWaitMs+fadeMs,qPrintable(QString::number(at)));
   QCOMPARE(settle.state()["awaitedClose"].toBool(),false);
  }
  {
   // A close that never comes holds the capture for closeWaitMs at most; the fade then counts from the click.
   for(const int fade:{fadeMs,traysettle::closeWaitMs+150}){
    TrayMenuSettle settle;settle.setFade({fade,"test"});
    settle.menuShown();settle.menuClosed();settle.menuShown();started(settle,"region",clock,at);
    PUTGD_TRY_VERIFY_WITH_TIMEOUT(at>=0,3000);
    QVERIFY2(at>=qMax(fade,traysettle::closeWaitMs)-5,qPrintable(QString("%1 %2").arg(at).arg(fade)));
   }
  }
 }
};

QTEST_MAIN(ResidentTray)
#include "test_tray.moc"
