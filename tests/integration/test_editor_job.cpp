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
#include <QtEndian>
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
 for(int waited=0;waited<ms;waited+=20){
  const auto current=session.phase();
  if(current==phase)return true;
  if(phase!="closed"&&current=="closed")return false;
  QTest::qSleep(20);
 }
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
quint32 pngCrc32(const QByteArray& data){
 quint32 crc=0xffffffffU;
 for(unsigned char byte:data){crc^=byte;for(int bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320U&(~(crc&1U)+1U));}
 return ~crc;
}
QByteArray pngChunk(const char type[4],const QByteArray& body){
 QByteArray chunk;chunk.reserve(12+body.size());
 char length[4];qToBigEndian(quint32(body.size()),length);
 chunk.append(length,4);chunk.append(type,4);chunk.append(body);
 char crc[4];qToBigEndian(pngCrc32(chunk.mid(4)),crc);
 chunk.append(crc,4);
 return chunk;
}
// Minimal valid static PNG of any bit depth (8 or 16) and color type (0=grey, 2=RGB, 4=grey+alpha, 6=RGBA),
// filled with one repeated pixel sample so large boundary images compress cleanly and quickly.
QByteArray makeSolidPng(int width,int height,int bitDepth,int colorType,const QByteArray& pixel,const QByteArray& trns={}){
 QByteArray ihdr(13,Qt::Uninitialized);
 qToBigEndian(quint32(width),ihdr.data());
 qToBigEndian(quint32(height),ihdr.data()+4);
 ihdr[8]=char(bitDepth);ihdr[9]=char(colorType);ihdr[10]=0;ihdr[11]=0;ihdr[12]=0;
 QByteArray row;row.reserve(1+width*pixel.size());
 row.append('\0');
 for(int x=0;x<width;++x)row.append(pixel);
 QByteArray compressed;
 {
  QByteArray raw;raw.reserve(qint64(row.size())*height);
  for(int y=0;y<height;++y)raw.append(row);
  // qCompress prepends a 4-byte big-endian uncompressed length before the standard zlib stream.
  compressed=qCompress(raw,1).mid(4);
 }
 QByteArray png("\x89PNG\r\n\x1a\n",8);
 png.append(pngChunk("IHDR",ihdr));
 if(!trns.isEmpty())png.append(pngChunk("tRNS",trns));
 png.append(pngChunk("IDAT",compressed));
 png.append(pngChunk("IEND",{}));
 return png;
}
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

 // #1893: a new capture's editor starts with the saved capture style, and Upload hands off the styled image:
 // the checkpoint's size is the styled canvas, which the resident checks against the PNG.

 // #2079: the Encrypt toggle rides the bootstrap frame; the window shows it, the encrypt command flips
 // it as a click does, and each change reaches the resident's encrypt handler.
 // The Upload to switcher: choosing a saved destination there reaches the resident's destination
 // handler, and the editor keeps running and hands off its image (the frame type was once unknown
 // to the control channel, so the choice closed the editor).
 // #2405: with Encrypt on, what goes out is a page, not the PNG: the editor checks the page Upload would send (from
 // the frames the resident gives it), keeps the edit open when it can't go, and hands off one that fits even where
 // the PNG itself is over the limit's PNG-only reading. With Encrypt off the PNG is what's checked.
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
 // #1618: the saved Quick redact words and patterns ride the bootstrap frame, only when
 // not empty, and the editor accepts them (its exact key count allows both). redactText's own
 // checks answer at once, before any recognition: terms and patterns need the list category.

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
 // #3746: static 8-bit and 16-bit PNGs (RGB, RGBA, greyscale, with and without transparency) open up to
 // the 24-megapixel admission and convert to sanitized 8-bit sRGB on export; files over the limit fail with
 // edit_input_too_large rather than source_unsupported.
 void staticPngFormatsOpenUpToTheAdmissionLimit_data(){
  QTest::addColumn<int>("width");QTest::addColumn<int>("height");
  QTest::addColumn<int>("bitDepth");QTest::addColumn<int>("colorType");
  QTest::addColumn<QByteArray>("pixel");QTest::addColumn<QByteArray>("trns");
  QTest::addColumn<bool>("expectOpen");QTest::addColumn<bool>("checkExport");
  const QByteArray g8("\x80",1);
  const QByteArray ga8("\x80\x40",2);
  const QByteArray rgb8("\x20\x60\xa0",3);
  const QByteArray rgba8("\x20\x60\xa0\x80",4);
  const QByteArray g16("\x80\x80",2);
  const QByteArray ga16("\x80\x80\x40\x40",4);
  const QByteArray rgb16("\x20\x20\x60\x60\xa0\xa0",6);
  const QByteArray rgba16("\x20\x20\x60\x60\xa0\xa0\x80\x80",8);
  const QByteArray trns16("\x80\x80",2);
  // Above the old ~524K-pixel failure threshold (where 4 B/px + 2 MiB rejected 8 B/px 16-bit PNGs).
  QTest::newRow("8-bit grey 1000x700")<<1000<<700<<8<<0<<g8<<QByteArray()<<true<<false;
  QTest::newRow("8-bit grey+alpha 1000x700")<<1000<<700<<8<<4<<ga8<<QByteArray()<<true<<false;
  QTest::newRow("8-bit RGB 1000x700")<<1000<<700<<8<<2<<rgb8<<QByteArray()<<true<<false;
  QTest::newRow("8-bit RGBA 1000x700")<<1000<<700<<8<<6<<rgba8<<QByteArray()<<true<<false;
  QTest::newRow("16-bit grey 1000x700")<<1000<<700<<16<<0<<g16<<QByteArray()<<true<<false;
  QTest::newRow("16-bit grey+alpha 1000x700")<<1000<<700<<16<<4<<ga16<<QByteArray()<<true<<false;
  QTest::newRow("16-bit grey+tRNS 1000x700")<<1000<<700<<16<<0<<g16<<trns16<<true<<false;
  QTest::newRow("16-bit RGB 1000x700")<<1000<<700<<16<<2<<rgb16<<QByteArray()<<true<<false;
  QTest::newRow("16-bit RGBA 1000x700")<<1000<<700<<16<<6<<rgba16<<QByteArray()<<true<<true;
  // Exact 24-megapixel admission boundary: just at (6000x4000 = 24,000,000 px) and just over (6000x4001).
  QTest::newRow("8-bit grey at 24MP")<<6000<<4000<<8<<0<<g8<<QByteArray()<<true<<false;
  QTest::newRow("8-bit RGBA at 24MP")<<6000<<4000<<8<<6<<rgba8<<QByteArray()<<true<<false;
  QTest::newRow("16-bit grey at 24MP")<<6000<<4000<<16<<0<<g16<<QByteArray()<<true<<false;
  QTest::newRow("16-bit grey+alpha at 24MP")<<6000<<4000<<16<<4<<ga16<<QByteArray()<<true<<false;
  QTest::newRow("16-bit RGB at 24MP")<<6000<<4000<<16<<2<<rgb16<<QByteArray()<<true<<false;
  QTest::newRow("16-bit RGBA at 24MP")<<6000<<4000<<16<<6<<rgba16<<QByteArray()<<true<<false;
  QTest::newRow("8-bit grey over 24MP")<<6000<<4001<<8<<0<<g8<<QByteArray()<<false<<false;
  QTest::newRow("8-bit RGBA over 24MP")<<6000<<4001<<8<<6<<rgba8<<QByteArray()<<false<<false;
  QTest::newRow("16-bit grey over 24MP")<<6000<<4001<<16<<0<<g16<<QByteArray()<<false<<false;
  QTest::newRow("16-bit RGBA over 24MP")<<6000<<4001<<16<<6<<rgba16<<QByteArray()<<false<<false;
 }
 void staticPngFormatsOpenUpToTheAdmissionLimit(){
  QFETCH(int,width);QFETCH(int,height);QFETCH(int,bitDepth);QFETCH(int,colorType);
  QFETCH(QByteArray,pixel);QFETCH(QByteArray,trns);QFETCH(bool,expectOpen);QFETCH(bool,checkExport);
  QTemporaryDir root;const auto staging=root.filePath("editing");const auto path=root.filePath("input.png");
  {
   QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));
   const auto png=makeSolidPng(width,height,bitDepth,colorType,pixel,trns);
   QCOMPARE(file.write(png),png.size());
  }
  auto session=std::make_shared<EditorSession>();EditorResult result;
  std::thread worker([&]{result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).runFile(path,256*1024*1024,"Upload",64*1024*1024,session);});
  auto joined=qScopeGuard([&]{session->cancel();if(worker.joinable())worker.join();});
  if(!expectOpen){
   if(worker.joinable())worker.join();
   QCOMPARE(result.error.code,QString("edit_input_too_large"));
   QVERIFY2(result.error.message.contains("too large"),qPrintable(result.error.message));
   QCOMPARE(filesUnder(staging),0);
   return;
  }
  if(!waitPhase(*session,"editing")){
   session->cancel();if(worker.joinable())worker.join();
   QFAIL(qPrintable(result.error.code+": "+result.error.message));
  }
  const auto state=ask(*session,"inspect");QVERIFY2(!state.error,qPrintable(state.error.code));
  QCOMPARE(state.result["width"].toInt(),width);QCOMPARE(state.result["height"].toInt(),height);
  if(checkExport){
   QVERIFY(!ask(*session,"submit").error);
   if(worker.joinable())worker.join();
   QVERIFY2(!result.error,qPrintable(result.error.code+": "+result.error.message));
   QVERIFY(!inspectSanitizedPng(result.png));
   QCOMPARE(QSize(result.width,result.height),QSize(width,height));
   const auto exported=QImage::fromData(result.png,"PNG").convertToFormat(QImage::Format_ARGB32);
   QCOMPARE(exported.size(),QSize(width,height));
   QCOMPARE(exported.pixel(0,0),qRgba(0x20,0x60,0xa0,0x80));
   return;
  }
  QVERIFY(!ask(*session,"cancel").error);
  if(worker.joinable())worker.join();
  QCOMPARE(result.error.code,QString("cancelled"));
  QCOMPARE(filesUnder(staging),0);
 }
 void corruptPngStillReportsSourceUnsupported(){
  QTemporaryDir root;const auto staging=root.filePath("editing");const auto path=root.filePath("corrupt.png");
  {
   QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));
   QByteArray bad=makeSolidPng(16,16,16,6,QByteArray("\x20\x00\x60\x00\xa0\x00\x80\x00",8));
   bad.truncate(bad.size()/2);
   QCOMPARE(file.write(bad),bad.size());
  }
  auto session=std::make_shared<EditorSession>();
  const auto result=EditorJob(staging,PUTGD_PRODUCT_UI_PATH).runFile(path,256*1024*1024,"Upload",64*1024*1024,session);
  QCOMPARE(result.error.code,QString("source_unsupported"));
  QCOMPARE(filesUnder(staging),0);
 }
};
QTEST_GUILESS_MAIN(EditorJobTest)
#include "test_editor_job.moc"
