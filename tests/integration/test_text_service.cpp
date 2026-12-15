// Text recognition in the resident (#1428), through OperationService's real
// journal, log and copy queue with the fake backend in place of the helper.
#include "fixtures/U2Fixtures.h"
#include "fixtures/FakeTextBackend.h"
#include "fixtures/Waits.h"
#include "core/Log.h"
#include "core/PaddleModel.h"
#include "app/LocalServer.h"
#include "app/OcrModelService.h"
#include <QLocalSocket>
#include <QDirIterator>
#include <QScopeGuard>
#include <QSignalSpy>

using namespace putgd;using namespace putgd::test;

namespace {
// What the screen "showed": must never be found outside the clipboard and an agent's reply.
const char textCanary[]="CANARY-7f3a-recognized-text";
const char codeCanary[]="CANARY-91bc-code-content";
TextResult recognized() {
 TextResult result;result.text=QStringLiteral("Invoice ")+textCanary;result.lineTops={4};result.words={{QString::fromLatin1(textCanary),QRect(1,4,8,8),90}};
 TextCode code;code.format="QRCode";code.text=codeCanary;code.length=qint64(sizeof(codeCanary)-1);code.quad={{0,12},{4,12},{4,15},{0,15}};result.codes={code};
 result.languagesUsed={"eng"};return result;
}
TextService::Request request(bool copy,bool keepResult) {
 TextService::Request request;request.source="monitor";request.copy=copy;request.keepResult=keepResult;
 request.acquire=[](TextService::Deliver deliver){deliver({},[](Error&){QImage image(32,16,QImage::Format_RGB32);image.fill(Qt::white);return image;});};
 return request;
}
// A desktop that cannot capture a window, for a reason of its own, and would
// deliver pixels for anything it is asked all the same.
class LimitedDesktop final:public SourceAdapter {
public:
 int reads=0;
 quint64 clipboardRevision() const override {return 0;}
 QJsonObject capabilities() const override {
  const QJsonObject available{{"available",true}};
  return {{"capture",QJsonObject{{"window",QJsonObject{{"available",false},{"code","capture_cleanup_pending"},{"error","Log out once to finish an earlier capture"}}},{"monitor",available},{"desktop",available}}}};
 }
 void acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> reply) override {++reads;ClipboardPayload payload;payload.kind="image";payload.image=QImage(16,8,QImage::Format_RGB32);payload.image.fill(Qt::white);reply({payload,{}});}
 void cancelAcquisition() override {}
 void copy(const CopyPayload&,std::function<void(Error)> reply) override {reply({});}
};
// A resident's services over a private data folder, with the fake backend installed.
struct Resident {
 QTemporaryDir dir{QStringLiteral("/tmp/ts-XXXXXX")};ProviderRegistry registry;Source source;SourceAdapter* desktop=&source;
 std::unique_ptr<SettingsService> settings;std::unique_ptr<OperationService> operations;FakeTextBackend* backend=nullptr;
 bool start() {
  settings=std::make_unique<SettingsService>(dir.filePath("config.json"));if(!settings->save(configuration(dir.path(),true),{}))return false;
  operations=std::make_unique<OperationService>(dir.filePath("data"),*settings,registry,*desktop);
  auto fake=std::make_unique<FakeTextBackend>();backend=fake.get();backend->result=recognized();operations->setTextBackend(std::move(fake));
  return waitFor([&]{return operations->ready();});
 }
 // Starts one recognition and returns its operation ID once it was accepted.
 QString recognize(TextService::Request request) {
  QString id;Error refused;operations->text().recognize(std::move(request),[&](Error error,QJsonObject result){refused=error;id=result["operationId"].toString();});
  return waitFor([&]{return !id.isEmpty()||refused;})?id:QString();
 }
 QJsonObject inspect(const QString& id) {QJsonObject record;operations->text().inspect(id,record);return record;}
 bool ended(const QString& id) {const auto state=inspect(id)["state"].toString();return state=="completed"||state=="failed"||state=="cancelled";}
};
bool anyFileHolds(const QString& root,const QByteArray& needle) {
 QDirIterator files(root,QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);
 while(files.hasNext()){QFile file(files.next());if(file.open(QIODevice::ReadOnly)&&file.readAll().contains(needle))return true;}
 return false;
}
}
class TextServiceTest:public QObject {
 Q_OBJECT
private slots:
 void firstRequestWaitsForRuntimeProbe_data(){
  QTest::addColumn<QString>("choice");QTest::addColumn<bool>("loads");QTest::addColumn<QString>("expected");
  QTest::newRow("implicit-ready")<<QString()<<true<<QString("paddle");
  QTest::newRow("implicit-broken")<<QString()<<false<<QString("tesseract");
  QTest::newRow("paddle-ready")<<QString("paddle")<<true<<QString("paddle");
  QTest::newRow("paddle-broken")<<QString("paddle")<<false<<QString();
  QTest::newRow("tesseract-ready")<<QString("tesseract")<<true<<QString("tesseract");
  QTest::newRow("tesseract-broken")<<QString("tesseract")<<false<<QString("tesseract");
 }
 void firstRequestWaitsForRuntimeProbe(){
  QFETCH(QString,choice);QFETCH(bool,loads);QFETCH(QString,expected);
  Resident resident;QVERIFY(resident.start());
  // start() cleans stale model staging, so it must only see this test's data.
  const auto previousDataHome=qgetenv("XDG_DATA_HOME");
  const auto restoreDataHome=qScopeGuard([previousDataHome]{
   if(previousDataHome.isNull())qunsetenv("XDG_DATA_HOME");
   else qputenv("XDG_DATA_HOME",previousDataHome);
  });
  QVERIFY(qputenv("XDG_DATA_HOME",QFile::encodeName(resident.dir.filePath("xdg-data"))));
  if(!choice.isEmpty()){
   auto doc=resident.settings->document();auto prefs=doc["preferences"].toObject();
   prefs["textRecognitionEngine"]=choice;doc["preferences"]=prefs;
   QVERIFY(resident.settings->save(doc,resident.settings->revision()));
  }
  QFile helper(resident.dir.filePath("probe"));QVERIFY(helper.open(QIODevice::WriteOnly));
  helper.write("#!/bin/sh\necho '{\"bundled\":true,\"available\":");
  helper.write(loads?"true}'\n":"false}'\nexit 1\n");helper.close();
  QVERIFY(helper.setPermissions(QFile::ReadOwner|QFile::ExeOwner));
  QString id;Error refused;
  OcrModelService models(*resident.settings,QStringLiteral("/bin/false"),helper.fileName());
  QCOMPARE(models.modelDirectory(),resident.dir.filePath("xdg-data/putgd/models/paddleocr"));
  resident.operations->setOcrModelService(&models);models.start();
  QVERIFY(models.needsInitialProbe());QVERIFY(!models.ortAvailable());
  resident.operations->text().recognize(request(false,false),[&](Error e,QJsonObject r){refused=e;id=r["operationId"].toString();});
  if(choice!="tesseract"){
   QVERIFY(!refused&&id.isEmpty());
   Error busy;resident.operations->text().recognize(request(false,false),[&](Error e,QJsonObject){busy=e;});
   QCOMPARE(busy.code,QString("text_busy"));
  }
  PUTGD_TRY_VERIFY(refused||!id.isEmpty());
  if(expected.isEmpty())QCOMPARE(refused.code,QString("engine_unavailable"));
  else{
   QVERIFY(!refused);PUTGD_TRY_VERIFY(resident.ended(id));
   QCOMPARE(resident.backend->options().engine,expected);
  }
  resident.operations->setOcrModelService(nullptr);
 }
 void defaultUsesBundledPackAndOnlyImplicitChoiceFallsBack(){
  Resident resident;QVERIFY(resident.start());
  OcrModelService models(*resident.settings,QStringLiteral("/bin/false"));
  resident.operations->setOcrModelService(&models);
  models.setOrtStatusForTesting(true);
  const auto caps=resident.operations->textCapabilities();
  QCOMPARE(caps["engine"].toString(),QStringLiteral("paddle"));
  QVERIFY(caps["paddle"].toObject()["bundled"].toBool());
  for(const auto& source:TextService::sources())
   QVERIFY(caps["sources"].toObject().contains(source));
  const auto id=resident.recognize(request(false,false));QVERIFY(!id.isEmpty());
  PUTGD_TRY_VERIFY(resident.ended(id));
  QCOMPARE(resident.backend->options().engine,QStringLiteral("paddle"));
  QVERIFY(resident.backend->options().modelDirectory.isEmpty());
  models.setOrtStatusForTesting(false);
  QCOMPARE(resident.operations->textCapabilities()["engine"].toString(),QStringLiteral("tesseract"));
  const auto fallback=resident.recognize(request(false,false));QVERIFY(!fallback.isEmpty());
  PUTGD_TRY_VERIFY(resident.ended(fallback));
  QCOMPARE(resident.backend->options().engine,QStringLiteral("tesseract"));
  auto doc=resident.settings->document();auto prefs=doc["preferences"].toObject();
  prefs["textRecognitionEngine"]="paddle";prefs["textRecognitionLanguages"]=QJsonArray{"deu","eng"};
  doc["preferences"]=prefs;QVERIFY(resident.settings->save(doc,resident.settings->revision()));
  QVERIFY(!resident.operations->textCapabilities()["available"].toBool());
  QVERIFY(resident.recognize(request(false,false)).isEmpty());
  models.setOrtStatusForTesting(true);
  const auto retry=resident.recognize(request(false,false));QVERIFY(!retry.isEmpty());
  PUTGD_TRY_VERIFY(resident.ended(retry));
  QCOMPARE(resident.backend->options().languages,QStringList({"deu","eng"}));
  prefs["textRecognitionEngine"]="tesseract";doc["preferences"]=prefs;
  QVERIFY(resident.settings->save(doc,resident.settings->revision()));
  QCOMPARE(resident.operations->textCapabilities()["engine"].toString(),QStringLiteral("tesseract"));
  resident.operations->setOcrModelService(nullptr);
 }
 // #1981: the script check runs only for languages nobody chose (no
 // parameter, no saved preference), and its outcome reaches the record; a
 // page whose language data is missing says so in the notification.
 // Recognized text or code content written to the journal, the History database
 // or a log would stay on disk unseen; and a much-used action that kept its rows
 // would grow the journal without limit.
 void completedTextLeavesNoJournalRowAndNothingRecognizedOnDisk() {
  Resident resident;logging::open(resident.dir.filePath("state/logs"));logging::setDebug(true);const auto closeLog=qScopeGuard([]{logging::close();});
  QVERIFY(resident.start());QSignalSpy finished(resident.operations.get(),&OperationService::textFinished);
  const auto id=resident.recognize(request(true,true));QVERIFY(!id.isEmpty());
  PUTGD_TRY_VERIFY(resident.ended(id));
  const auto record=resident.inspect(id);QCOMPARE(record["state"].toString(),QString("completed"));QCOMPARE(record["copyStatus"].toString(),QString("copied"));
  // The clipboard got it, and the agent can read it while it is kept: the canary did travel.
  QVERIFY(resident.source.copied.text.contains(textCanary));QVERIFY(resident.source.copied.text.contains(codeCanary));QVERIFY(record["text"].toString().contains(textCanary));
  // The notification says how much was copied, and nothing of what it was.
  QCOMPARE(finished.size(),1);const auto notification=finished.first().at(2).toString();const auto announced=QJsonDocument(finished.first().at(1).toJsonObject()).toJson();
  QVERIFY(!notification.isEmpty());
  for(const auto* canary:{textCanary,codeCanary}){QVERIFY2(!notification.contains(canary),canary);QVERIFY2(!announced.contains(canary),canary);}
  // No journal row is left, in any state.
  PUTGD_TRY_VERIFY(resident.operations->activeObservations().isEmpty());
  {HistoryStore store(resident.operations->databasePath());Error error;store.operation(id,&error);QCOMPARE(error.code,QString("operation_not_found"));QVERIFY(store.recent(100).isEmpty());}
  // A failed one stays, with its error and nothing else.
  resident.backend->error=textjob::failure("text_job_failed");
  const auto failed=resident.recognize(request(true,false));QVERIFY(!failed.isEmpty());PUTGD_TRY_VERIFY(resident.ended(failed));
  PUTGD_TRY_VERIFY(resident.operations->activeObservations().isEmpty());
  {HistoryStore store(resident.operations->databasePath());const auto kept=store.operation(failed);QCOMPARE(kept.stateName(),QString("failed"));QCOMPARE(kept.error.code,QString("text_job_failed"));QVERIFY(kept.items.isEmpty());}
  // Journal, History database, logs (debug on), diagnostics and the saved configuration.
  logging::flush();
  const auto diagnostics=QJsonDocument(resident.operations->diagnostics()).toJson();
  for(const auto* canary:{textCanary,codeCanary}) {
   QVERIFY2(!anyFileHolds(resident.dir.path(),canary),canary);QVERIFY2(!diagnostics.contains(canary),canary);
   QVERIFY2(!QJsonDocument(resident.inspect(failed)).toJson().contains(canary),canary);
  }
  // The scan itself reads those files: the failed operation's ID is in them.
  QVERIFY(anyFileHolds(resident.dir.path(),failed.toUtf8()));
 }
 // What the user copied while recognition ran is theirs: the text must not replace it.
 // A QR request reserves its revision before background receipt lookup.
 // A source this desktop cannot read must answer with the desktop's own reason.
 // Reading another source in its place would copy text the user never pointed at.
 // An agent's result is kept in the resident's memory: one that never left
 // would hold megabytes, and screen text, for as long as the resident runs.
 // #1941: a kept result lists a code holding a secret (a 2FA enrolment) by kind and corners only: an agent's
 // text.inspect never reads the seed. An ordinary code keeps its text.
 void keptSecretCodeIsWithheld() {
  Resident resident;QVERIFY(resident.start());
  const auto seed=QString("JBSWY3DP")+"EHPK3PXP";
  auto result=recognized();
  TextCode otp;otp.format="QRCode";otp.text="otpauth://totp/Example:alice?secret="+seed;otp.length=otp.text.size();otp.quad={{6,12},{10,12},{10,15},{6,15}};
  result.codes.append(otp);resident.backend->result=result;
  // An agent's recognition that copies: the clipboard gets the code by its kind too, the ordinary code whole.
  auto agentRequest=request(true,true);agentRequest.agent=true;
  const auto id=resident.recognize(std::move(agentRequest));QVERIFY(!id.isEmpty());PUTGD_TRY_VERIFY(resident.ended(id));
  QVERIFY(!resident.source.copied.text.contains(seed));QVERIFY(resident.source.copied.text.contains("[2FA QR code withheld]"));QVERIFY(resident.source.copied.text.contains(codeCanary));
  const auto record=resident.inspect(id);const auto codes=record["codes"].toArray();QCOMPARE(codes.size(),2);
  QCOMPARE(codes.at(0).toObject()["text"].toString(),QString::fromLatin1(codeCanary));
  QCOMPARE(codes.at(1).toObject()["kind"].toString(),QString("withheld"));QCOMPARE(codes.at(1).toObject()["withheld"].toString(),QString("otp"));
  QVERIFY(!codes.at(1).toObject().contains("text"));
  const auto json=QJsonDocument(record).toJson();QVERIFY2(!json.contains(seed.toLatin1())&&!json.contains("otpauth"),json.constData());
 }
 // #1962: History's Copy text and the Copy text action, asked for over the socket, withhold a code holding a
 // secret unless the request comes from the putgd-ui process this resident started.
 void agentHistoryAndActionCopiesWithholdSecretCodes() {
  Resident resident;QVERIFY(resident.start());
  const auto seed=QString("JBSWY3DP")+"EHPK3PXP";
  auto result=recognized();
  TextCode otp;otp.format="QRCode";otp.text="otpauth://totp/Example:alice?secret="+seed;otp.length=otp.text.size();otp.quad={{6,12},{10,12},{10,15},{6,15}};
  result.codes.append(otp);resident.backend->result=result;
  // A History image with its retained local copy, and the region the action reads.
  QImage image(32,16,QImage::Format_RGB32);image.fill(Qt::white);
  const auto path=resident.dir.filePath("kept.png");QVERIFY(image.save(path,"PNG"));
  QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();file.close();
  Operation operation;operation.id="text-operation";operation.restore(OperationState::Completed);
  operation.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);operation.settings=Settings::fromValidated(Settings::defaults());
  OperationItem item;item.artifact.id="text-item";item.artifact.name="kept.png";item.artifact.mime="image/png";item.artifact.bytes=bytes.size();
  item.artifact.sha256=QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
  item.local.status="saved";item.local.path=path;item.uploadStatus="uploaded";operation.items={item};
  {HistoryStore store(resident.operations->databasePath());QVERIFY(!store.saveOperation(operation));}
  resident.source.payload.kind="image";resident.source.payload.image=image;
  HistoryService history(*resident.operations);LocalServer server(*resident.settings,*resident.operations,history);QVERIFY(!server.listen(resident.dir.filePath("runtime")).error);
  QByteArray replies;
  const auto send=[&](const QString& method,const QJsonObject& params)->QByteArray{
   QLocalSocket socket;socket.connectToServer(server.socketPath());if(!socket.waitForConnected(1000))return {};
   socket.write(QJsonDocument(QJsonObject{{"schemaVersion",1},{"requestId","copy-1962"},{"session",server.socketPath()},{"method",method},{"params",params}}).toJson(QJsonDocument::Compact)+'\n');
   QByteArray reply;if(!waitFor([&]{socket.waitForReadyRead(50);reply+=socket.readAll();return reply.endsWith('\n');}))return {};
   replies+=reply;return reply;
  };
  const auto call=[&](const QString& method,const QJsonObject& params)->QString{
   const auto id=QJsonDocument::fromJson(send(method,params)).object()["result"].toObject()["operationId"].toString();
   return !id.isEmpty()&&waitFor([&]{return resident.ended(id);})?id:QString();
  };
  struct Case {QString method;QJsonObject params;};
  const QList<Case> cases{{"history.copyText",{{"id","text-item"}}},{"action.invoke",{{"action","text"}}}};
  for(const auto& c:cases){
   // An agent: no token, or one that is not the resident's. The clipboard gets the code by its kind, the
   // ordinary code whole; each call copies anew (Sol on #1966).
   auto wrong=c.params;wrong["person"]=QString(server.personToken().size(),QChar('0'));
   for(const auto& params:{c.params,wrong}){
    const int copies=resident.source.copies;
    QVERIFY2(!call(c.method,params).isEmpty(),qPrintable(c.method));QCOMPARE(resident.source.copies,copies+1);
    QVERIFY2(!resident.source.copied.text.contains(seed),qPrintable(c.method));QVERIFY2(resident.source.copied.text.contains("[2FA QR code withheld]"),qPrintable(c.method));
    QVERIFY(resident.source.copied.text.contains(codeCanary));
   }
   // The person's putgd-ui, with the token from its private pipe: their own copy keeps it.
   auto person=c.params;person["person"]=server.personToken();
   const int copies=resident.source.copies;
   QVERIFY2(!call(c.method,person).isEmpty(),qPrintable(c.method));QCOMPARE(resident.source.copies,copies+1);
   QVERIFY2(resident.source.copied.text.contains(seed),qPrintable(c.method));
  }
  // The token is the resident's alone: long, and in no reply.
  QVERIFY(server.personToken().size()>=32);QVERIFY(!send("capabilities",{}).isEmpty());
  QVERIFY(!replies.contains(server.personToken().toLatin1()));
 }
 void keptResultExpires() {
  Resident resident;QVERIFY(resident.start());resident.operations->text().setResultLifetimeForTesting(50);
  const auto id=resident.recognize(request(false,true));QVERIFY(!id.isEmpty());PUTGD_TRY_VERIFY(resident.ended(id));
  QVERIFY(resident.operations->text().cachedBytes()>0);QCOMPARE(resident.source.copies,0);
  PUTGD_TRY_VERIFY(resident.inspect(id)["resultExpired"].toBool());
  QCOMPARE(resident.operations->text().cachedBytes(),qsizetype(0));QVERIFY(!resident.inspect(id).contains("text"));QVERIFY(!resident.inspect(id).contains("words"));
  // The next recognition accepted also ends an earlier result's life.
  resident.operations->text().setResultLifetimeForTesting(TextService::resultLifetimeMs);
  const auto kept=resident.recognize(request(false,true));QVERIFY(!kept.isEmpty());PUTGD_TRY_VERIFY(resident.ended(kept));QVERIFY(!resident.inspect(kept)["resultExpired"].toBool());
  const auto next=resident.recognize(request(false,false));QVERIFY(!next.isEmpty());
  QVERIFY(resident.inspect(kept)["resultExpired"].toBool());PUTGD_TRY_VERIFY(resident.ended(next));
 }
 // An older PaddleOCR pack on disk is reported as model_outdated, not as damaged files.
 // #2364: PaddleOCR wires through every TextService surface (region, file, clipboard,
 // history, history.copyText), never falls back silently when model or ORT is missing,
 // refuses unsupported non-English explicit languages, and exposes text.* model IPC.
};
QTEST_GUILESS_MAIN(TextServiceTest)
#include "test_text_service.moc"
