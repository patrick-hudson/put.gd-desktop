#include "core/EditorJob.h"
#include "core/SanitizedPng.h"
#include <QDir>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QTest>
#include "fixtures/Waits.h"
#include <thread>
#include <mutex>
#include <atomic>
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
using namespace putgd;

namespace {
QImage noise(QSize size,quint32 seed){
 QImage image(size,QImage::Format_RGB32);QRandomGenerator random(seed);
 for(int y=0;y<size.height();++y){auto* line=reinterpret_cast<QRgb*>(image.scanLine(y));for(int x=0;x<size.width();++x)line[x]=random.generate()|0xff000000U;}
 return image;
}
struct Answer {Error error;QJsonObject result;};
// Commands are queued from this thread while the job worker supervises the helper.
// The answer lives with the callback, so one arriving after the timeout writes nothing of the caller's.
Answer ask(EditorSession& session,const QString& command,const QJsonObject& params={}){
 struct Pending {QSemaphore done;std::mutex mutex;Answer answer;};auto pending=std::make_shared<Pending>();
 session.request(command,params,[pending](Error e,QJsonObject r){{std::lock_guard lock(pending->mutex);pending->answer={e,r};}pending->done.release();});
 if(!pending->done.tryAcquire(1,15000))return {{"test_timeout","No editor answer",{}},{}};
 std::lock_guard lock(pending->mutex);return pending->answer;
}
bool waitPhase(EditorSession& session,const QString& phase,int ms=20000){
 for(int waited=0;waited<ms;waited+=20){if(session.phase()==phase)return true;QTest::qSleep(20);}
 return false;
}
// Direct children of this test process with the given executable name.
QList<int> childProcesses(const QByteArray& name){
 QList<int> pids;
 for(const auto& entry:QDir("/proc").entryList(QDir::Dirs|QDir::NoDotAndDotDot)){
  bool numeric=false;const int pid=entry.toInt(&numeric);if(!numeric)continue;
  QFile stat("/proc/"+entry+"/stat");if(!stat.open(QIODevice::ReadOnly))continue;
  const auto line=stat.readAll();const auto open=line.indexOf('('),close=line.lastIndexOf(')');if(open<0||close<0)continue;
  const auto fields=line.mid(close+2).split(' ');
  if(line.mid(open+1,close-open-1).startsWith(name.left(15))&&fields.size()>1&&fields[1].toInt()==int(::getpid()))pids.append(pid);
 }
 return pids;
}
int filesUnder(const QString& root){int count=0;QDirIterator it(root,QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);while(it.hasNext()){it.next();++count;}return count;}
}

class EditorJobTest:public QObject {
 Q_OBJECT
private slots:
 void agentEditsPreviewSaveAndSubmitSanitizedResult(){
  QTemporaryDir root;const auto staging=root.filePath("editing");
  const auto original=noise({320,200},21);const QRect secret(40,30,80,40);
  auto session=std::make_shared<EditorSession>();EditorResult result;
  std::thread worker([&]{auto image=original;result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withAppearance("light").run(image,"Upload to synthetic destination",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  auto state=ask(*session,"inspect");QVERIFY2(!state.error,qPrintable(state.error.code));
  QCOMPARE(state.result["width"].toInt(),320);QCOMPARE(state.result["phase"].toString(),QString("editing"));QCOMPARE(state.result["destination"].toString(),QString("Upload to synthetic destination"));
  const QJsonArray commands{
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","redact"},{"rect",QJsonArray{secret.x(),secret.y(),secret.width(),secret.height()}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","blur"},{"rect",QJsonArray{150,30,60,60}},{"strength",24}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","arrow"},{"from",QJsonArray{300,190}},{"to",QJsonArray{220,120}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","text"},{"at",QJsonArray{10,170}},{"text","synthetic"}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","highlight"},{"rect",QJsonArray{230,10,60,20}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","rectangle"},{"rect",QJsonArray{20,20,120,60}}}}},
   QJsonObject{{"op","crop"},{"rect",QJsonArray{10,10,300,180}}}};
  auto applied=ask(*session,"apply",{{"commands",commands}});QVERIFY2(!applied.error,qPrintable(applied.error.message));
  QCOMPARE(applied.result["created"].toArray().size(),6);QCOMPARE(applied.result["state"].toObject()["shapes"].toArray().size(),6);
  auto bad=ask(*session,"apply",{{"commands",QJsonArray{QJsonObject{{"op","remove"},{"shapeId",999}}}}});QCOMPARE(bad.error.code,QString("edit_shape_missing"));
  QCOMPARE(ask(*session,"inspect").result["shapes"].toArray().size(),6);
  auto undo=ask(*session,"apply",{{"commands",QJsonArray{QJsonObject{{"op","undo"}},QJsonObject{{"op","redo"}}}}});QVERIFY(!undo.error);
  // editor.view drives the window's own tool, zoom and crop controls; inspect reports them.
  auto view=ask(*session,"view",{{"action","tool"},{"tool","crop"}});QVERIFY2(!view.error,qPrintable(view.error.message));
  QCOMPARE(view.result["tool"].toString(),QString("crop"));QVERIFY(view.result["cropPending"].toBool());QCOMPARE(view.result["geometry"].toArray(),QJsonArray({10,10,300,180}));
  QVERIFY(!ask(*session,"view",{{"action","cancelCrop"}}).error);
  auto zoomed=ask(*session,"view",{{"action","zoom"},{"percent",200}});QVERIFY(!zoomed.error);QCOMPARE(zoomed.result["zoomPercent"].toDouble(),200.0);
  QCOMPARE(ask(*session,"inspect").result["view"].toObject()["zoomPercent"].toDouble(),200.0);
  QCOMPARE(ask(*session,"view",{{"action","explode"}}).error.code,QString("invalid_request"));
  QCOMPARE(ask(*session,"view",{{"action","select"},{"shapeId",999}}).error.code,QString("edit_shape_missing"));
  // A failed copy names its reason and the window offers another location; the draft stays.
  auto refused=ask(*session,"saveCopy",{{"path",root.filePath("missing-folder/copy.png")}});QCOMPARE(refused.error.code,QString("save_failed"));
  QCOMPARE(ask(*session,"view").result["lastSave"].toObject()["status"].toString(),QString("failed"));
  auto preview=ask(*session,"preview",{{"maxEdge",150}});QVERIFY2(!preview.error,qPrintable(preview.error.code));
  const auto previewImage=QImage::fromData(QByteArray::fromBase64(preview.result["png"].toString().toLatin1()),"PNG");
  QCOMPARE(previewImage.width(),150);QCOMPARE(preview.result["sourceWidth"].toInt(),300);
  QCOMPARE(ask(*session,"preview",{{"maxEdge",10}}).error.code,QString("invalid_request"));
  const auto copy=root.filePath("copy.png");
  auto saved=ask(*session,"saveCopy",{{"path",copy}});QVERIFY2(!saved.error,qPrintable(saved.error.message));
  QCOMPARE(ask(*session,"view").result["lastSave"].toObject()["path"].toString(),QFileInfo(copy).absoluteFilePath());
  QCOMPARE(ask(*session,"saveCopy",{{"path",copy}}).error.code,QString("file_exists"));
  QCOMPARE(ask(*session,"saveCopy",{{"path","relative.png"}}).error.code,QString("invalid_request"));
  QCOMPARE(ask(*session,"shell").error.code,QString("invalid_request"));
  QVERIFY(!ask(*session,"raise").error);
  // View-only work must not change another copy or the bytes handed to Upload.
  QVERIFY(!ask(*session,"view",{{"action","zoom"},{"percent",125}}).error);
  QVERIFY(!ask(*session,"preview",{{"maxEdge",128}}).error);
  const auto repeated=ask(*session,"saveCopy",{{"path",root.filePath("copy-after-preview.png")}});
  QVERIFY2(!repeated.error,qPrintable(repeated.error.message));QCOMPARE(repeated.result["sha256"],saved.result["sha256"]);
  QVERIFY(!ask(*session,"submit").error);
  if(worker.joinable())worker.join();
  QVERIFY2(!result.error,qPrintable(result.error.code+": "+result.error.message));
  QVERIFY(!inspectSanitizedPng(result.png));QCOMPARE(QSize(result.width,result.height),QSize(300,180));
  const auto uploaded=QImage::fromData(result.png,"PNG").convertToFormat(QImage::Format_RGB32);
  // Crop moved the origin by (10,10); every covered source pixel is black.
  for(int y=secret.top();y<=secret.bottom();++y)for(int x=secret.left();x<=secret.right();++x)QCOMPARE(uploaded.pixel(x-10,y-10),qRgb(0,0,0));
  QCOMPARE(uploaded.pixel(0,0),original.pixel(10,10));
  QFile copyFile(copy);QVERIFY(copyFile.open(QIODevice::ReadOnly));QCOMPARE(copyFile.readAll(),result.png);
  QCOMPARE(filesUnder(staging),0);QCOMPARE(session->phase(),QString("closed"));
  QCOMPARE(ask(*session,"inspect").error.code,QString("editor_finalizing"));
 }

 // #2183: a scrolling capture over the 24 MP admission is offered without editing instead of refused:
 // the panel says so (inspect), Save a copy writes the capture byte for byte, editing commands are
 // refused, and Upload without editing hands the original back by its size. Discard is a cancel.
 void tooLargeScrollCaptureIsOfferedWithoutEditing(){
  QTemporaryDir root;const auto staging=root.filePath("editing");const auto input=root.filePath("scroll.png");
  {QImage tall(1000,24001,QImage::Format_RGB32);tall.fill(QColor("#336699"));QVERIFY(tall.save(input,"PNG"));}
  QFile file(input);QVERIFY(file.open(QIODevice::ReadOnly));const auto original=file.readAll();file.close();
  for(const bool upload:{true,false}){
   auto session=std::make_shared<EditorSession>();EditorResult result;
   std::thread worker([&]{result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withTooLarge(true).withRoute("synthetic destination","share").runFile(input,256*1024*1024,"Upload to synthetic destination",64*1024*1024,session);});
   auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
   QVERIFY(waitPhase(*session,"editing"));
   auto state=ask(*session,"inspect");QVERIFY2(!state.error,qPrintable(state.error.code));
   QCOMPARE(state.result["phase"].toString(),QString("too_large"));QCOMPARE(state.result["width"].toInt(),1000);QCOMPARE(state.result["height"].toInt(),24001);
   QCOMPARE(state.result["megapixels"].toDouble(),24.1);QCOMPARE(state.result["choices"].toArray(),QJsonArray({"upload","saveCopy","cancel"}));
   QCOMPARE(ask(*session,"apply",{{"commands",QJsonArray{QJsonObject{{"op","undo"}}}}}).error.code,QString("editor_too_large"));
   if(upload){
    const auto copy=root.filePath("copy.png");
    auto saved=ask(*session,"saveCopy",{{"path",copy}});QVERIFY2(!saved.error,qPrintable(saved.error.message));
    QFile written(copy);QVERIFY(written.open(QIODevice::ReadOnly));QCOMPARE(written.readAll(),original);
    QCOMPARE(ask(*session,"inspect").result["saved"].toString(),copy);
    QCOMPARE(ask(*session,"saveCopy",{{"path",copy}}).error.code,QString("file_exists"));
    QVERIFY(!ask(*session,"submit").error);
   }else QVERIFY(!ask(*session,"cancel").error);
   if(worker.joinable())worker.join();
   if(upload){QVERIFY2(!result.error,qPrintable(result.error.code));QCOMPARE(result.check,QString("upload_original"));QCOMPARE(QSize(result.width,result.height),QSize(1000,24001));QCOMPARE(result.png,original);}
   else QCOMPARE(result.error.code,QString("cancelled"));
   QCOMPARE(filesUnder(staging),0);
  }
  // Without the offer (an image file someone chose) the editor still refuses it.
  auto session=std::make_shared<EditorSession>();
  const auto refused=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).runFile(input,256*1024*1024,"Upload to synthetic destination",64*1024*1024,session);
  QCOMPARE(refused.error.code,QString("edit_input_too_large"));
 }

 // #1893: a new capture's editor starts with the saved capture style, and Upload hands off the styled image:
 // the checkpoint's size is the styled canvas, which the resident checks against the PNG.
 void aStyledEditUploadsTheStyledImage(){
  QTemporaryDir root;const auto staging=root.filePath("editing");const auto original=noise({240,150},31);
  auto session=std::make_shared<EditorSession>();EditorResult result;
  std::thread worker([&]{auto image=original;result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withStyle(CaptureStyle::preset("paper"),true).run(image,"Upload to synthetic destination",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  const auto state=ask(*session,"inspect").result;
  QVERIFY(state["style"].toObject()["enabled"].toBool());QCOMPARE(state["style"].toObject()["preset"].toString(),QString("paper"));QVERIFY(!state["modified"].toBool());
  auto applied=ask(*session,"apply",{{"commands",QJsonArray{QJsonObject{{"op","style"},{"padding","large"}}}}});QVERIFY2(!applied.error,qPrintable(applied.error.message));
  const auto size=applied.result["state"].toObject()["exportSize"].toArray();
  const auto expected=CaptureStyle::preset("paper").geometry(original.size(),2).canvas;QCOMPARE(QSize(size[0].toInt(),size[1].toInt()),expected);
  QVERIFY(!ask(*session,"submit").error);worker.join();
  QVERIFY2(!result.error,qPrintable(result.error.code+": "+result.error.message));
  QCOMPARE(QSize(result.width,result.height),expected);QCOMPARE(QImage::fromData(result.png,"PNG").size(),expected);
 }

 // #2079: the Encrypt toggle rides the bootstrap frame; the window shows it, the encrypt command flips
 // it as a click does, and each change reaches the resident's encrypt handler.
 void encryptToggleStartsShownAndReportsChanges(){
  QTemporaryDir root;const auto staging=root.filePath("editing");
  auto session=std::make_shared<EditorSession>();EditorResult result;std::atomic_int changes{0};std::atomic_bool last{false};
  session->setEncryptHandler([&](bool on){last=on;++changes;});
  std::thread worker([&]{auto image=noise({160,90},7);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withLinks(true).withEncrypt({{"available",true},{"on",false}}).run(image,"Upload to synthetic destination",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  auto state=ask(*session,"inspect").result;QVERIFY2(state["view"].toObject()["encrypt"].toObject()["shown"].toBool()||state["encrypt"].toObject()["shown"].toBool(),qPrintable(QJsonDocument(state).toJson()));
  const auto turned=ask(*session,"encrypt",{{"on",true}});QVERIFY2(!turned.error,qPrintable(turned.error.message));QVERIFY(turned.result["on"].toBool());
  PUTGD_TRY_COMPARE(changes.load(),1);QVERIFY(last.load());
  QVERIFY(!ask(*session,"submit").error);worker.join();QVERIFY2(!result.error,qPrintable(result.error.code+": "+result.error.message));
 }
 // The Upload to switcher: choosing a saved destination there reaches the resident's destination
 // handler, and the editor keeps running and hands off its image (the frame type was once unknown
 // to the control channel, so the choice closed the editor).
 void destinationChoiceReachesTheResidentAndTheEditorStaysOpen(){
  QTemporaryDir root;const auto staging=root.filePath("editing");
  auto session=std::make_shared<EditorSession>();EditorResult result;std::mutex mutex;QStringList chosen;
  session->setDestinationHandler([&](QString profileId){std::lock_guard lock(mutex);chosen.append(profileId);});
  const QJsonObject upload{{"profileId","own"},{"label","Own destination"},{"fileRules",QJsonObject{}},
   {"alternatives",QJsonArray{QJsonObject{{"profileId","other"},{"label","Other destination"},{"summary","Upload to Other destination · Shared link"},{"links",true},{"encrypt",false},{"fileRules",QJsonObject{}}}}}};
  std::thread worker([&]{auto image=noise({160,90},10);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withLinks(true).withUpload(upload).run(image,"Upload to Own destination · Shared link",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  const auto moved=ask(*session,"destination",{{"profileId","other"}});QVERIFY2(!moved.error,qPrintable(moved.error.code+": "+moved.error.message));
  QCOMPARE(moved.result["profileId"].toString(),QString("other"));
  PUTGD_TRY_COMPARE([&]{std::lock_guard lock(mutex);return chosen;}(),QStringList{"other"});
  QCOMPARE(session->phase(),QString("editing"));
  const auto back=ask(*session,"destination",{{"profileId",""}});QVERIFY2(!back.error,qPrintable(back.error.code+": "+back.error.message));
  PUTGD_TRY_COMPARE([&]{std::lock_guard lock(mutex);return chosen;}(),(QStringList{"other",""}));
  QVERIFY(!ask(*session,"submit").error);worker.join();QVERIFY2(!result.error,qPrintable(result.error.code+": "+result.error.message));
 }
 // #2405: with Encrypt on, what goes out is a page, not the PNG: the editor checks the page Upload would send (from
 // the frames the resident gives it), keeps the edit open when it can't go, and hands off one that fits even where
 // the PNG itself is over the limit's PNG-only reading. With Encrypt off the PNG is what's checked.
 void encryptedEditIsCheckedByItsPage_data(){
  QTest::addColumn<bool>("encrypting");QTest::addColumn<qint64>("limit");QTest::addColumn<bool>("handsOff");
  QTest::newRow("encrypted-page-over")<<true<<qint64(1000)<<false;
  QTest::newRow("encrypted-page-fits")<<true<<qint64(64*1024*1024)<<true;
  QTest::newRow("plain-over")<<false<<qint64(100)<<false;
 }
 void encryptedEditIsCheckedByItsPage(){
  QFETCH(bool,encrypting);QFETCH(qint64,limit);QFETCH(bool,handsOff);QTemporaryDir root;const auto staging=root.filePath("editing");
  auto session=std::make_shared<EditorSession>();EditorResult result;session->setEncryptHandler([](bool){});
  const QJsonObject upload{{"profileId","own"},{"label","Tiny"},{"fileRules",QJsonObject{{"maximumObjectBytes",double(limit)}}},{"alternatives",QJsonArray{}},
   {"encryptedForms",QJsonObject{{"inlineFrame",70000},{"splitFrame",69000},{"inlineLimit",64*1024*1024}}}};
  std::thread worker([&]{auto image=noise({160,90},11);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withLinks(true).withEncrypt({{"available",true},{"on",encrypting}}).withUpload(upload).run(image,"Upload to Tiny · Shared link",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  QVERIFY(!ask(*session,"submit").error);
  if(handsOff){worker.join();QVERIFY2(!result.error,qPrintable(result.error.code+": "+result.error.message));QVERIFY(!result.png.isEmpty());return;}
  // Refused before hand-off: the editor stays open with the edit and says why.
  PUTGD_TRY_VERIFY(ask(*session,"inspect").result["upload"].toObject()["warning"].isString());
  const auto warning=ask(*session,"inspect").result["upload"].toObject()["warning"].toString();
  QVERIFY2(warning.contains(encrypting?"Encrypted, this file uploads as a page of up to ":"This image is "),qPrintable(warning));
  QCOMPARE(session->phase(),QString("editing"));QVERIFY(!ask(*session,"cancel").error);
 }
 // #2405: the refusal and its Upload to … instead follow the Encrypt toggle: off, the first destination that takes
 // the PNG; on, the first that takes the encrypted page and can encrypt (and, over the inline limit, can serve a page
 // with a data file beside it).
 void uploadInsteadFollowsTheEncryptToggle(){
  QTemporaryDir root;const auto staging=root.filePath("editing");
  auto session=std::make_shared<EditorSession>();EditorResult result;session->setEncryptHandler([](bool){});
  const auto rules=[](qint64 maximum,bool split=true){return QJsonObject{{"maximumObjectBytes",double(maximum)},{"encryptSplit",split}};};
  const QJsonObject upload{{"profileId","own"},{"label","Tiny"},{"fileRules",rules(100)},
   {"alternatives",QJsonArray{QJsonObject{{"profileId","plain"},{"label","Plain"},{"fileRules",rules(64*1024*1024)},{"encrypt",false}},
                              QJsonObject{{"profileId","nosplit"},{"label","No split"},{"fileRules",rules(64*1024*1024,false)},{"encrypt",true}},
                              QJsonObject{{"profileId","safe"},{"label","Safe"},{"fileRules",rules(64*1024*1024)},{"encrypt",true}}}},
   // A tiny inline limit, so this edit's encrypted form is a page with a data file beside it.
   {"encryptedForms",QJsonObject{{"inlineFrame",70000},{"splitFrame",69000},{"inlineLimit",1000}}}};
  std::thread worker([&]{auto image=noise({160,90},12);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withLinks(true).withEncrypt({{"available",true},{"on",false}}).withUpload(upload).run(image,"Upload to Tiny · Shared link",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  QVERIFY(!ask(*session,"submit").error);
  QJsonObject state;PUTGD_TRY_VERIFY((state=ask(*session,"inspect").result["upload"].toObject(),state["warning"].isString()));
  QCOMPARE(state["action"].toString(),QString("Upload to Plain instead"));
  QVERIFY(!ask(*session,"encrypt",{{"on",true}}).error);
  PUTGD_TRY_COMPARE(ask(*session,"inspect").result["upload"].toObject()["action"].toString(),QString("Upload to Safe instead"));
  state=ask(*session,"inspect").result["upload"].toObject();
  QVERIFY2(state["warning"].toString().startsWith("Encrypted, "),qPrintable(state["warning"].toString()));
  for(const auto& value:state["choices"].toArray()){const auto choice=value.toObject();if(choice["profileId"]=="plain"||choice["profileId"]=="nosplit")QVERIFY2(!choice["eligible"].toBool(),qPrintable(choice["profileId"].toString()));}
  QVERIFY(!ask(*session,"encrypt",{{"on",false}}).error);
  PUTGD_TRY_COMPARE(ask(*session,"inspect").result["upload"].toObject()["action"].toString(),QString("Upload to Plain instead"));
  QVERIFY(!ask(*session,"cancel").error);
 }
 // #2405: a refusal Encrypt alone causes goes when Encrypt is turned off and comes back when it is turned on again,
 // for as long as the edit's PNG size is known.
 void encryptToggleSaysARefusalAgain(){
  QTemporaryDir root;const auto staging=root.filePath("editing");
  auto session=std::make_shared<EditorSession>();EditorResult result;session->setEncryptHandler([](bool){});
  // The PNG fits 100 KB; its encrypted page (about 70 KB of viewer plus the PNG in base64) doesn't.
  const QJsonObject upload{{"profileId","own"},{"label","Small"},{"fileRules",QJsonObject{{"maximumObjectBytes",100*1024}}},{"alternatives",QJsonArray{}},
   {"encryptedForms",QJsonObject{{"inlineFrame",70000},{"splitFrame",69000},{"inlineLimit",64*1024*1024}}}};
  std::thread worker([&]{auto image=noise({160,90},13);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withLinks(true).withEncrypt({{"available",true},{"on",true}}).withUpload(upload).run(image,"Upload to Small · Shared link",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  QVERIFY(!ask(*session,"submit").error);
  PUTGD_TRY_VERIFY(ask(*session,"inspect").result["upload"].toObject()["warning"].toString().startsWith("Encrypted, "));
  QVERIFY(!ask(*session,"encrypt",{{"on",false}}).error);
  PUTGD_TRY_VERIFY(ask(*session,"inspect").result["upload"].toObject()["warning"].isNull());
  QVERIFY(!ask(*session,"encrypt",{{"on",true}}).error);
  PUTGD_TRY_VERIFY(ask(*session,"inspect").result["upload"].toObject()["warning"].toString().startsWith("Encrypted, "));
  QVERIFY(!ask(*session,"cancel").error);
 }
 // A destination that can't encrypt: the toggle shows its reason and refuses On.
 void encryptToggleRefusesOnWhereUnavailable(){
  QTemporaryDir root;const auto staging=root.filePath("editing");
  auto session=std::make_shared<EditorSession>();EditorResult result;
  std::thread worker([&]{auto image=noise({160,90},8);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withEncrypt({{"available",false},{"on",false},{"reason","Select Test upload and link for this destination first."}}).run(image,"Upload to synthetic destination",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  const auto refused=ask(*session,"encrypt",{{"on",true}});
  QCOMPARE(refused.error.code,QString("encrypt_unavailable"));QCOMPARE(refused.error.message,QString("Select Test upload and link for this destination first."));
  const auto state=ask(*session,"inspect").result;const auto encrypt=state["view"].toObject().contains("encrypt")?state["view"].toObject()["encrypt"].toObject():state["encrypt"].toObject();
  QVERIFY2(!encrypt["on"].toBool()&&!encrypt["available"].toBool(),qPrintable(QJsonDocument(state).toJson()));QCOMPARE(encrypt["reason"].toString(),QString("Select Test upload and link for this destination first."));
  // Off where it is already off succeeds: automation can make sure encrypting is off.
  const auto off=ask(*session,"encrypt",{{"on",false}});QVERIFY2(!off.error,qPrintable(off.error.code+": "+off.error.message));QVERIFY(!off.result["on"].toBool());
  QVERIFY(!ask(*session,"cancel").error);
 }
 // #2145: a destination that can never encrypt (Proton Drive, Nextcloud, SFTP without a Link
 // address) shows no toggle; an agent asking for On is told why, and Off succeeds.
 void encryptToggleHiddenWhereTheDestinationCantEncrypt(){
  QTemporaryDir root;const auto staging=root.filePath("editing");const auto reason=QString("Proton Drive already encrypts files end to end.");
  auto session=std::make_shared<EditorSession>();EditorResult result;std::atomic_int changes{0};session->setEncryptHandler([&](bool){++changes;});
  std::thread worker([&]{auto image=noise({160,90},9);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withLinks(true).withEncrypt({{"available",false},{"on",false},{"reason",reason},{"shown",false}}).run(image,"Upload to synthetic destination",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  const auto encryptOf=[&]{const auto state=ask(*session,"inspect").result;return state["view"].toObject().contains("encrypt")?state["view"].toObject()["encrypt"].toObject():state["encrypt"].toObject();};
  auto encrypt=encryptOf();QVERIFY2(!encrypt["shown"].toBool()&&!encrypt["available"].toBool()&&!encrypt["on"].toBool(),qPrintable(QJsonDocument(encrypt).toJson()));QCOMPARE(encrypt["reason"].toString(),reason);
  const auto refused=ask(*session,"encrypt",{{"on",true}});QCOMPARE(refused.error.code,QString("encrypt_unavailable"));QCOMPARE(refused.error.message,reason);
  const auto off=ask(*session,"encrypt",{{"on",false}});QVERIFY2(!off.error,qPrintable(off.error.code+": "+off.error.message));
  QVERIFY(!encryptOf()["shown"].toBool());QCOMPARE(changes.load(),0);
  QVERIFY(!ask(*session,"cancel").error);
 }
 // #1618: the saved Quick redact words and patterns ride the bootstrap frame, only when
 // not empty, and the editor accepts them (its exact key count allows both). redactText's own
 // checks answer at once, before any recognition: terms and patterns need the list category.
 void savedRedactListReachesTheEditorAndRedactTextChecksItsTerms_data(){
  QTest::addColumn<QStringList>("terms");QTest::addColumn<QStringList>("patterns");QTest::addColumn<bool>("allCores");
  QTest::newRow("neither")<<QStringList{}<<QStringList{}<<false;
  QTest::newRow("words only")<<QStringList{"build-host-7","Project Aurora"}<<QStringList{}<<false;
  QTest::newRow("patterns only")<<QStringList{}<<QStringList{"\\bJIRA-\\d+\\b"}<<false;
  QTest::newRow("both")<<QStringList{"build-host-7"}<<QStringList{"\\bJIRA-\\d+\\b"}<<false;
  // #1937: Unhinged mode adds allCores to the bootstrap, which the key count allows too.
  QTest::newRow("both, Unhinged mode")<<QStringList{"build-host-7"}<<QStringList{"\\bJIRA-\\d+\\b"}<<true;
  // A list the editor would refuse is never sent, so the editor still starts.
  QTest::newRow("a word with a line break is dropped")<<QStringList{"two\nlines"}<<QStringList{}<<false;
 }
 void savedRedactListReachesTheEditorAndRedactTextChecksItsTerms(){
  QFETCH(QStringList,terms);QFETCH(QStringList,patterns);QFETCH(bool,allCores);
  QTemporaryDir root;const auto staging=root.filePath("editing");
  auto session=std::make_shared<EditorSession>();EditorResult result;
  std::thread worker([&]{auto image=noise({160,100},7);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).withRedactList(terms,patterns).withAllCores(allCores).run(image,"Upload to synthetic destination",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  const auto redact=[&](const QJsonObject& command){return ask(*session,"apply",{{"commands",QJsonArray{command}}});};
  QCOMPARE(redact({{"op","redactText"},{"categories",QJsonArray{"email"}},{"terms",QJsonArray{"x"}}}).error.code,QString("edit_command_invalid"));
  QCOMPARE(redact({{"op","redactText"},{"categories",QJsonArray{"username"}}}).error.code,QString("edit_command_invalid"));
  QCOMPARE(redact({{"op","redactText"},{"categories",QJsonArray{"list"}},{"terms",QJsonArray{"two\nlines"}}}).error.code,QString("edit_command_invalid"));
  const auto tooMany=redact({{"op","redactText"},{"categories",QJsonArray{"email","phone","ip","card","key","name","list","email"}}});
  QCOMPARE(tooMany.error.code,QString("edit_command_invalid"));QVERIFY2(tooMany.error.message.contains("1 to 7"),qPrintable(tooMany.error.message));
  QCOMPARE(ask(*session,"inspect").result["shapes"].toArray().size(),0);
 }

 // #1362: Copy image hands the resident the same sanitized PNG as Save a copy
 // and Upload; the helper's staged copy never stays behind.
 void copyImageHandsTheSanitizedPngToTheClipboardOnly(){
  QTemporaryDir root;const auto staging=root.filePath("editing");const QRect secret(40,30,80,40);
  auto session=std::make_shared<EditorSession>();EditorResult result;
  std::mutex mutex;QList<QByteArray> clipboard;Error refuse;
  session->setCopyHandler([&](QByteArray png,std::function<void(Error)> done){Error answer;{std::lock_guard lock(mutex);clipboard.append(png);answer=refuse;}done(answer);});
  std::thread worker([&]{auto image=noise({320,200},53);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).run(image,"Upload to synthetic destination",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  const QJsonArray commands{
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","step"},{"at",QJsonArray{200,150}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","pen"},{"points",QJsonArray{QJsonArray{20,150},QJsonArray{80,120},QJsonArray{140,160}}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","ellipse"},{"rect",QJsonArray{160,40,100,60}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","line"},{"from",QJsonArray{10,190}},{"to",QJsonArray{300,190}}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","blur"},{"rect",QJsonArray{180,110,100,40}},{"style","pixelate"},{"strength",10}}}},
   QJsonObject{{"op","add"},{"shape",QJsonObject{{"kind","redact"},{"rect",QJsonArray{secret.x(),secret.y(),secret.width(),secret.height()}}}}}};
  auto applied=ask(*session,"apply",{{"commands",commands}});QVERIFY2(!applied.error,qPrintable(applied.error.message));
  QCOMPARE(applied.result["state"].toObject()["shapes"].toArray()[0].toObject()["number"].toInt(),1);
  QCOMPARE(ask(*session,"copy",{{"format","png"}}).error.code,QString("invalid_request"));
  auto copied=ask(*session,"copy");QVERIFY2(!copied.error,qPrintable(copied.error.code+": "+copied.error.message));
  QVERIFY(copied.result["copied"].toBool());QCOMPARE(copied.result["width"].toInt(),320);
  QByteArray png;{std::lock_guard lock(mutex);QCOMPARE(clipboard.size(),1);png=clipboard.first();}
  QVERIFY(!inspectSanitizedPng(png));QCOMPARE(copied.result["bytes"].toDouble(),double(png.size()));
  QCOMPARE(copied.result["sha256"].toString(),QString::fromLatin1(QCryptographicHash::hash(png,QCryptographicHash::Sha256).toHex()));
  const auto pasted=QImage::fromData(png,"PNG").convertToFormat(QImage::Format_RGB32);
  for(int y=secret.top();y<=secret.bottom();++y)for(int x=secret.left();x<=secret.right();++x)QCOMPARE(pasted.pixel(x,y),qRgb(0,0,0));
  // Nothing of the copy stays in private staging: only the input and the empty output.
  QCOMPARE(filesUnder(staging),2);
  auto view=ask(*session,"view");QCOMPARE(view.result["lastCopy"].toObject()["status"].toString(),QString("copied"));QVERIFY(!view.result["copying"].toBool());
  // The same bytes as Save a copy.
  auto saved=ask(*session,"saveCopy",{{"path",root.filePath("saved.png")}});QVERIFY2(!saved.error,qPrintable(saved.error.message));QCOMPARE(saved.result["sha256"],copied.result["sha256"]);
  // A clipboard refusal reaches the agent and the window; editing goes on.
  {std::lock_guard lock(mutex);refuse={"clipboard_unavailable","No clipboard owner",{}};}
  auto failed=ask(*session,"copy");QCOMPARE(failed.error.code,QString("clipboard_unavailable"));
  view=ask(*session,"view");QCOMPARE(view.result["lastCopy"].toObject()["status"].toString(),QString("failed"));QCOMPARE(view.result["message"].toObject()["tone"].toString(),QString("error"));
  QCOMPARE(filesUnder(staging),2);QCOMPARE(session->phase(),QString("editing"));
  // Upload hands off exactly the copied PNG.
  QVERIFY(!ask(*session,"submit").error);worker.join();
  QVERIFY2(!result.error,qPrintable(result.error.code));QCOMPARE(result.png,png);
 }
 void helperCrashWhileEditingFailsClosed(){
  QTemporaryDir root;const auto staging=root.filePath("editing");auto session=std::make_shared<EditorSession>();EditorResult result;
  std::thread worker([&]{auto image=noise({64,64},4);result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).run(image,"Upload",1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  QVERIFY(waitPhase(*session,"editing"));
  const auto helpers=childProcesses("putgd-ui");QCOMPARE(helpers.size(),1);QCOMPARE(::kill(helpers.first(),SIGKILL),0);
  if(worker.joinable())worker.join();
  QCOMPARE(result.error.code,QString("editor_exit"));QVERIFY(result.png.isEmpty());QCOMPARE(filesUnder(staging),0);QCOMPARE(session->phase(),QString("closed"));
 }
 // #2011: a helper that handed off its image and then doesn't close is stopped, and the
 // image it handed off still goes on: the edit is not failed with editor_exit.
 void helperThatDoesNotCloseAfterHandoffStillHandsOff(){
  qputenv("PUTGD_TEST_EDITOR_MODE","linger");auto restore=qScopeGuard([]{qunsetenv("PUTGD_TEST_EDITOR_MODE");});
  QTemporaryDir root;const auto staging=root.filePath("editing");auto session=std::make_shared<EditorSession>();
  auto image=noise({32,32},7);
  const auto result=EditorJob(staging,PUTGD_EDITOR_FIXTURE).run(image,"Upload",1024*1024,session);
  QVERIFY2(!result.error,qPrintable(result.error.code+": "+result.error.message));
  QCOMPARE(result.width,4);QCOMPARE(result.height,4);QVERIFY(!inspectSanitizedPng(result.png));
  QCOMPARE(filesUnder(staging),0);QVERIFY(childProcesses("test_editor_hel").isEmpty());
 }
 // An untrusted helper's bad output never becomes the image. Only the timeout row has
 // short deadlines; the others get ones a slow machine cannot reach first.
 void misbehavingHelpersNeverHandOffAnImage_data(){
  QTest::addColumn<QString>("mode");QTest::addColumn<QString>("code");QTest::addColumn<int>("deadlineMs");
  QTest::newRow("crash while editing")<<"crash"<<"editor_exit"<<60000;
  QTest::newRow("hang while finalizing (finalize timeout)")<<"hang-finalizing"<<"editor_timeout"<<800;
  QTest::newRow("output is not a PNG")<<"bad-png"<<"edit_output_invalid"<<60000;
  QTest::newRow("output digest mismatch")<<"wrong-digest"<<"editor_io"<<60000;
 }
 void misbehavingHelpersNeverHandOffAnImage(){
  QFETCH(QString,mode);QFETCH(QString,code);QFETCH(int,deadlineMs);
  qputenv("PUTGD_TEST_EDITOR_MODE",mode.toUtf8());auto restore=qScopeGuard([]{qunsetenv("PUTGD_TEST_EDITOR_MODE");});
  QTemporaryDir root;const auto staging=root.filePath("editing");auto session=std::make_shared<EditorSession>();
  auto image=noise({32,32},6);
  const auto result=EditorJob(staging,PUTGD_EDITOR_FIXTURE,deadlineMs,deadlineMs,deadlineMs).run(image,"Upload",1024*1024,session);
  QCOMPARE(result.error.code,code);QVERIFY(result.png.isEmpty());QCOMPARE(filesUnder(staging),0);QCOMPARE(session->phase(),QString("closed"));
  QVERIFY(childProcesses("test_editor_hel").isEmpty());
 }
};
QTEST_GUILESS_MAIN(EditorJobTest)
#include "test_editor_job.moc"
