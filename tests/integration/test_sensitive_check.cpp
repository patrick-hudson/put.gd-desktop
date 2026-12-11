// #1804: Check captures for sensitive text before uploading, through the
// resident's operation service, the real editor helper and the real putgd-ocr.
// Only test values: Visa's documented test number and AWS's documented example key.
#include "fixtures/U2Fixtures.h"
#include "core/SanitizedPng.h"
#include "core/SensitiveText.h"
#include "core/AllocatorPolicy.h"
#include "core/QrImage.h"
#include "core/TextJob.h"
#include "app/FalseAlarmReports.h"
#include "app/OcrModelService.h"
#include "app/PageService.h"
#include <QBuffer>
#include <QDirIterator>
#include <QUuid>
#include <QElapsedTimer>
#include <QScopeGuard>
#include "fixtures/Waits.h"
#include <QCoreApplication>
#include <algorithm>
#include <QFileInfo>
#include <QFont>
#include <QPainter>
#include <sys/stat.h>
using namespace putgd;using namespace putgd::test;

namespace {
// Black text on white, large enough to read at once.
QImage page(const QStringList& lines){
 QImage image(900,80+70*int(lines.size()),QImage::Format_RGB32);image.fill(Qt::white);
 QPainter painter(&image);QFont font("DejaVu Sans Mono");font.setPixelSize(40);painter.setFont(font);painter.setPen(Qt::black);
 for(int i=0;i<lines.size();++i)painter.drawText(40,80+70*i,lines[i]);
 return image;
}
struct Call {Error error;QJsonObject result;bool done=false;};
// The answer is kept by the callback itself, so one arriving after the timeout writes nothing of the caller's;
// a call that never answered says so.
Call call(std::function<void(JsonReply)> start){
 auto outcome=std::make_shared<Call>();start([outcome](Error e,QJsonObject r){*outcome={e,r,true};});
 if(!putgd::test::waitFor([&]{return outcome->done;},15000))return {{"test_timeout","No answer within 15 s",{}},{},false};
 return *outcome;
}
struct Fixture {
 QTemporaryDir dir;ProviderRegistry registry;std::shared_ptr<OpaqueProvider> provider=std::make_shared<OpaqueProvider>();
 std::unique_ptr<SettingsService> settings;Source source;std::unique_ptr<FalseAlarmReports> reports;std::unique_ptr<OperationService> operations;
 // `check` replaces the sensitiveTextCheck object; `languages` the recognition languages.
 Fixture(QImage image,bool check=true,bool keepLocal=false,QJsonObject checkObject={},QJsonArray languages={"eng"},QJsonArray terms={},QJsonObject style={}){
  registry.add("opaque",provider);
  settings=std::make_unique<SettingsService>(dir.filePath("config.json"),[this](auto id,auto value){return registry.validate(id,value);});
  auto doc=configuration(dir.path());auto archive=doc["archive"].toObject();archive["keepUploads"]=keepLocal;doc["archive"]=archive;
  auto preferences=doc["preferences"].toObject();preferences["sensitiveTextCheck"]=checkObject.isEmpty()?QJsonObject{{"enabled",check},{"categories",QJsonArray{"card","key"}}}:checkObject;preferences["textRecognitionLanguages"]=languages;if(!terms.isEmpty())preferences["quickRedactTerms"]=terms;if(!style.isEmpty())preferences["captureStyle"]=style;doc["preferences"]=preferences;
  if(!settings->save(doc,{}))qFatal("fixture configuration rejected");
  source.payload.kind="image";source.payload.image=std::move(image);
  operations=std::make_unique<OperationService>(dir.filePath("data"),*settings,registry,source);
 }
 // Declared before operations so FalseAlarmReports outlives any background saveFalseAlarm thread during teardown.
 FalseAlarmReports& enableFalseAlarmReports(){reports=std::make_unique<FalseAlarmReports>(dir.filePath("state/false-alarms"));operations->setFalseAlarmReports(reports.get());return *reports;}
 QJsonObject inspect(const QString& id){return call([&](JsonReply r){operations->inspect(id,r);}).result;}
 // Waits for a phase, and names the error when the operation ended another way.
 bool reaches(const QString& id,const QString& phase,int ms=40000){
  const bool reached=putgd::test::waitFor([&]{const auto op=inspect(id);return op["phase"].toString()==phase||!Operation::activeState(op["state"].toString());},ms)&&inspect(id)["phase"].toString()==phase;
  if(!reached)qWarning().noquote()<<"operation ended"<<inspect(id)["state"].toString()<<QJsonDocument(inspect(id)["error"].toObject()).toJson(QJsonDocument::Compact);
  return reached;
 }
 QString start(const QJsonObject& options={}){return call([&](JsonReply r){operations->invoke("region",r,options);}).result["operationId"].toString();}
};
// #2407: a second saved destination, Spare, on its own provider.
std::shared_ptr<OpaqueProvider> addSpare(Fixture& f){
 auto spare=std::make_shared<OpaqueProvider>();f.registry.add("spare",spare);
 auto doc=f.settings->document();auto profiles=doc["profiles"].toArray();
 profiles.append(QJsonObject{{"id","spare"},{"label","Spare"},{"provider","spare"},{"settings",QJsonObject{{"workspace","fixture-workspace"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});
 doc["profiles"]=profiles;if(!f.settings->save(doc,f.settings->revision()))qFatal("spare destination rejected");
 return spare;
}
const QStringList card{"Card 4111 1111 1111 1111"};
const QStringList key{"key AKIAIOSFODNN7EXAMPLE"};
// The kept original as the operation should name it: one PNG saved directly in the fixture's archive image folder,
// named after the capture with -original, and nothing else.
QJsonObject keptOriginal(const Fixture& f,const QJsonObject& sensitive){
 const auto path=sensitive["original"].toObject()["paths"].toArray().first().toString();
 const QFileInfo file(path);
 if(QDir::cleanPath(path)!=path||!file.isFile()||file.canonicalPath()!=QDir(f.dir.filePath("archive/images")).canonicalPath()||!file.fileName().endsWith("-original.png"))return {};
 return {{"paths",QJsonArray{path}},{"status","saved"}};
}
// The operation's JSON with each value put.gd or the fixture generated for it put aside, at its own place and only
// when it equals what was learned elsewhere: the id from the start call; the artifact and publication ids from the
// journal, the artifact id only as a v4 UUID and the publication id only as the provider issued it; the PNG's size and SHA-256 from the file; the revisions from the settings; the file id, revision id,
// tokens and link from the receipt the fixture's provider issued for a v4 publication id; the file id from the
// fixture's name check of the candidate; and the fixture's folder at the start of each path. They are random hex or numbers and hold 4111 by
// chance (#1889). A value that matches nothing stays, and is scanned with the rest.
// A v4 UUID written the way put.gd writes them (no braces): recognized text can't take this shape.
bool generatedUuid(const QString& value){const auto u=QUuid::fromString(value);return u.version()==QUuid::Random&&u.toString(QUuid::WithoutBraces)==value;}
QString withoutGeneratedValues(Fixture& f,const QString& id,QJsonObject operation){
 const QJsonValue generated(QStringLiteral("(generated)"));
 const auto mask=[&](QJsonObject& o,const QString& key,const QJsonValue& known){
  if(!(known.isString()&&known.toString().isEmpty())&&!known.isUndefined()&&o.contains(key)&&o.value(key)==known)o[key]=generated;};
 const auto within=[&](QJsonObject& parent,const QString& key,const std::function<void(QJsonObject&)>& change){
  if(!parent.value(key).isObject())return;auto o=parent.value(key).toObject();change(o);parent[key]=o;};
 const auto root=f.dir.path()+QLatin1Char('/');
 const auto relative=[&](const QJsonValue& path){const auto p=path.toString();return path.isString()&&p.startsWith(root)?QJsonValue(p.mid(root.size()-1)):path;};
 const QJsonValue revision(f.settings->revision());
 mask(operation,"id",id);mask(operation,"settingsRevision",revision);
 within(operation,"destination",[&](QJsonObject& d){mask(d,"profileRevision",revision);});
 const auto record=HistoryStore(f.operations->databasePath()).operation(id);
 auto items=operation.value("items").toArray();
 for(qsizetype i=0;i<items.size()&&i<record.items.size();++i){
  const auto& known=record.items[i];auto item=items[i].toObject();
  StorageReceipt issued;
  {QMutexLocker lock(&f.provider->mutex);for(const auto& r:std::as_const(f.provider->objects))if(generatedUuid(known.publicationId)&&r.publicationId==known.publicationId)issued=r;}
  within(item,"artifact",[&](QJsonObject& a){
   // The journal is what inspect() reads too, so the artifact id must also be the v4 UUID ArtifactStore makes.
   if(generatedUuid(known.artifact.id))mask(a,"id",known.artifact.id);
   if(!known.artifact.path.isEmpty()){
    QFile file(known.artifact.path);
    if(file.open(QIODevice::ReadOnly)){const auto bytes=file.readAll();mask(a,"bytes",double(bytes.size()));mask(a,"sha256",QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex()));}
   }
   mask(a,"previewPath",f.dir.filePath("data/artifacts/../previews/")+known.artifact.id+".png");
  });
  mask(item,"publicationId",issued.publicationId);mask(item,"concurrencyToken",issued.concurrencyToken);mask(item,"link",issued.directUrl);
  within(item,"objectReference",[&](QJsonObject& r){mask(r,"fileId",OpaqueProvider::fileId(known.candidate));});
  within(item,"receipt",[&](QJsonObject& r){
   mask(r,"publicationId",issued.publicationId);mask(r,"concurrencyToken",issued.concurrencyToken);mask(r,"directUrl",issued.directUrl);
   within(r,"objectReference",[&](QJsonObject& o){mask(o,"fileId",OpaqueProvider::fileId(known.candidate));mask(o,"revisionId",issued.objectReference.value("revisionId"));});
   within(r,"destination",[&](QJsonObject& d){mask(d,"profileRevision",revision);});
  });
  within(item,"local",[&](QJsonObject& l){l["path"]=relative(l.value("path"));});
  items[i]=item;
 }
 if(!items.isEmpty())operation["items"]=items;
 within(operation,"sensitive",[&](QJsonObject& s){within(s,"original",[&](QJsonObject& o){
  if(!o.value("paths").isArray())return;auto paths=o.value("paths").toArray();for(qsizetype i=0;i<paths.size();++i)paths[i]=relative(paths[i]);o["paths"]=paths;});});
 return QString::fromUtf8(QJsonDocument(operation).toJson(QJsonDocument::Compact));
}
// The first piece of the fixture's text left in the operation once the generated values are put aside: either digit
// group of the card, alone or in any form, the line's word, or a piece of the example key. Empty when there is none.
QString fixtureTextIn(Fixture& f,const QString& id,const QJsonObject& operation){
 const auto json=withoutGeneratedValues(f,id,operation);
 for(const auto* piece:{"4111","1111","Card","AKIA","IOSFODNN","EXAMPLE"})if(json.contains(QLatin1String(piece)))return QString::fromLatin1(piece)+QStringLiteral(" in ")+json;
 return {};
}
// #1820: the check object with each kind set; kinds not named are off.
QJsonObject kinds(const QJsonObject& chosen){QJsonObject all{{"email","off"},{"phone","off"},{"ip","off"},{"card","off"},{"key","off"},{"name","off"},{"list","off"}};for(auto it=chosen.begin();it!=chosen.end();++it)all[it.key()]=it.value();return {{"enabled",true},{"kinds",all}};}
const auto everyKind=kinds({{"email","redact"},{"phone","redact"},{"ip","redact"},{"card","redact"},{"key","redact"},{"name","redact"},{"list","redact"}});
// #2179: a Share as one page fixture over the same resident: uploads made with the check off, then the check turned on
// (every kind on Redact) for the page, which pages must pass like any upload.
struct PageFixture:Fixture {
 std::unique_ptr<PageService> pages;
 explicit PageFixture(QImage image):Fixture(std::move(image),false){
  provider->pageable=true;operations->setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","passed"}};},[](const QString&,const QJsonObject&){return QString();});
  pages=std::make_unique<PageService>(*operations);
 }
 // One file uploaded as it is; answers its History ID.
 QString upload(const QString& path){
  const auto started=call([&](JsonReply r){operations->uploadFiles({path},{},{},r,"report");});if(started.error)return {};
  const auto id=started.result["operationId"].toString();
  if(!putgd::test::waitFor([&]{return !Operation::activeState(inspect(id)["state"].toString())&&operations->diagnostics()["activeOperations"].toInt()==0;},40000))return {};
  return inspect(id)["items"].toArray().first().toObject()["artifact"].toObject()["id"].toString();
 }
 void checkEverything(){check(everyKind);}
 void check(const QJsonObject& kinds){auto doc=settings->document();auto preferences=doc["preferences"].toObject();preferences["sensitiveTextCheck"]=kinds;doc["preferences"]=preferences;QVERIFY(settings->save(doc,settings->revision()));}
 QString artifactPath(const QString& historyId){HistoryStore journal(operations->databasePath());const auto op=journal.operation(journal.detail(historyId).value("operationId").toString());for(const auto& item:op.items)if(item.artifact.id==historyId)return item.artifact.path;return {};}
 Call share(const QJsonObject& params){return call([&](JsonReply r){pages->share(params,r);});}
};
QByteArray pngBytes(const QImage& image){QByteArray out;QBuffer buffer(&out);buffer.open(QIODevice::WriteOnly);image.save(&buffer,"PNG");return out;}
// How much of a band of the uploaded or saved image is black: a cover fills the digits' band, text alone does not.
double blackShare(const QImage& image,const QRect& band){
 int black=0;const auto rgb=image.convertToFormat(QImage::Format_RGB32);
 for(int y=band.top();y<=band.bottom();++y)for(int x=band.left();x<=band.right();++x)black+=qGray(rgb.pixel(x,y))<40;
 return double(black)/(band.width()*band.height());
}
// The digits of page()'s line `row` (40 px monospace from x=40, baseline 80+70*row): after the first word.
QRect digits(int row){return QRect(220,52+70*row,320,24);}
QImage uploaded(OperationService& operations,const QString& id){
 HistoryStore journal(operations.databasePath());const auto item=journal.operation(id).items.first();
 QFile artifact(item.artifact.path);if(!artifact.open(QIODevice::ReadOnly))return {};return QImage::fromData(artifact.readAll(),"PNG");
}
}

class SensitiveCheckTest:public QObject {
 Q_OBJECT
private slots:
 void initTestCase(){
  QVERIFY(applyResidentAllocatorPolicy());
  if(!QFileInfo(QCoreApplication::applicationDirPath()+"/putgd-ocr").isExecutable())QSKIP("putgd-ocr is not built here");
 }
 // #1889: an issued v4 UUID link containing "1111" or "4111" is masked out of fixtureTextIn(),
 // while an intentional leak in any field (or an unissued link) still fails the check.
 void fixtureTextInMasksIssuedLinkButCatchesLeaks(){
  Fixture f(page({"clean"}),false);PUTGD_TRY_VERIFY(f.operations->ready());
  const QString opId=QStringLiteral("11114111-1111-4111-8111-111111114111");
  const QString pubId=QStringLiteral("8b681111-4111-447a-8462-87962b784620");
  const QString artId=QStringLiteral("d34b3e21-1111-4740-8a07-5ca3a5cdf1ea");
  QVERIFY(generatedUuid(opId));QVERIFY(generatedUuid(pubId));QVERIFY(generatedUuid(artId));
  const QString candidate=QStringLiteral("previewed.png");
  const QString fileId=OpaqueProvider::fileId(candidate);
  const QString directUrl=QStringLiteral("https://example.invalid/direct?file=")+pubId+QStringLiteral("#unrelated");
  StorageReceipt issued;
  issued.destination={"opaque","test",f.settings->revision(),{{"workspace","fixture-workspace"}},{{"mode","session"},{"reference",QJsonValue::Null}}};
  issued.publicationId=pubId;issued.concurrencyToken=QStringLiteral("opaque-token!")+pubId;
  issued.directUrl=directUrl;issued.objectReference={{"format",1},{"fileId",fileId},{"revisionId",QStringLiteral("opaque-version!")+pubId}};
  {QMutexLocker lock(&f.provider->mutex);f.provider->objects.insert(fileId,issued);}
  Operation op;op.id=opId;op.action=QStringLiteral("region");op.restore(OperationState::Completed);
  op.settings=f.settings->snapshot();op.settingsRevision=f.settings->revision();
  op.destination=issued.destination;
  OperationItem item;item.artifact.id=artId;item.artifact.name=candidate;item.candidate=candidate;
  item.publicationId=pubId;item.uploadStatus=QStringLiteral("uploaded");item.receipt=issued;item.objectReference={{"format",1},{"fileId",fileId}};
  op.items.append(item);
  {HistoryStore journal(f.operations->databasePath());QVERIFY(!journal.saveOperation(op));}
  const auto clean=op.publicJson();
  QCOMPARE(clean["items"].toArray()[0].toObject()["link"].toString(),directUrl);
  {const auto leak=fixtureTextIn(f,opId,clean);QVERIFY2(leak.isEmpty(),qPrintable(leak));}
  auto leakedNote=clean;leakedNote["note"]=QStringLiteral("Card 4111 1111 1111 1111");
  QVERIFY(!fixtureTextIn(f,opId,leakedNote).isEmpty());
  auto leakedKey=clean;leakedKey["note"]=QStringLiteral("AKIAIOSFODNN7EXAMPLE");
  QVERIFY(!fixtureTextIn(f,opId,leakedKey).isEmpty());
  auto unissuedLink=clean;auto items=unissuedLink["items"].toArray();auto first=items[0].toObject();
  first["link"]=QStringLiteral("https://example.invalid/direct?file=1111");items[0]=first;unissuedLink["items"]=items;
  QVERIFY(!fixtureTextIn(f,opId,unissuedLink).isEmpty());
 }
 // Nothing found: the upload goes ahead with no decision and no findings.
 void aCleanCaptureUploadsWithoutAsking(){
  Fixture f(page({"Meeting notes for Tuesday"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();QVERIFY(!id.isEmpty());
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),40000);
  QCOMPARE(f.provider->uploads.load(),1);QVERIFY(!f.inspect(id).contains("sensitive"));
 }
 // The option off is today's behaviour: no check phase at all.
 void theOptionOffNeverChecks(){
  Fixture f(page(card),false);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);
  QCOMPARE(f.provider->uploads.load(),1);
 }
 // A card number pauses the upload until operation.decide; Upload anyway sends the original.
 void aCardNumberWaitsAndUploadAnywaySendsTheOriginal(){
  Fixture f(page(card));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  const auto found=f.inspect(id)["sensitive"].toObject();
  QCOMPARE(found["found"].toObject()["card"].toInt(),1);QVERIFY(found["complete"].toBool());QCOMPARE(f.provider->uploads.load(),0);
  // Only the kinds and counts: nothing recognized reaches the operation, in a field of its own or in any other.
  QCOMPARE(f.inspect(id)["sensitive"].toObject(),(QJsonObject{{"found",QJsonObject{{"card",1}}},{"complete",true},{"prompt",1}}));
  {const auto leak=fixtureTextIn(f,id,f.inspect(id));QVERIFY2(leak.isEmpty(),qPrintable(leak));}
  QCOMPARE(call([&](JsonReply r){f.operations->decideSensitive(id,"later",r);}).error.code,QString("invalid_request"));
  const auto decided=call([&](JsonReply r){f.operations->decideSensitive(id,"upload",r);});QVERIFY2(!decided.error,qPrintable(decided.error.code));
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);
  QCOMPARE(f.provider->uploads.load(),1);
  QCOMPARE(call([&](JsonReply r){f.operations->decideSensitive(id,"upload",r);}).error.code,QString("sensitive_decision_unavailable"));
 }
 // #2134: Not sensitive saves a false-alarm report, the original as captured, the covered image and the findings,
 // and the decision still waits; a second report is refused, and none once the capture was decided. A saved Quick
 // redact word is counted, never written.
 void notSensitiveSavesAReportAndTheDecisionStillWaits(){
  Fixture f(page(card),true,false,{},{"eng"},{"synthetic-private-term"});PUTGD_TRY_VERIFY(f.operations->ready());
  auto& reports=f.enableFalseAlarmReports();
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  const auto saved=call([&](JsonReply r){f.operations->reportFalseAlarm(id,r);});QVERIFY2(!saved.error,qPrintable(saved.error.code+": "+saved.error.message));
  QVERIFY(saved.result["saved"].toBool());const auto path=saved.result["path"].toString();QVERIFY(FalseAlarmReports::reportName(saved.result["name"].toString()));
  QCOMPARE(QFileInfo(path).absolutePath(),QFileInfo(f.dir.filePath("state/false-alarms")).absoluteFilePath());
  // The original exactly as checked, and the covered image as the panel previews it.
  QCOMPARE(QImage(QDir(path).filePath("original.png")).convertToFormat(QImage::Format_RGB32),page(card).convertToFormat(QImage::Format_RGB32));
  const QImage coveredImage(QDir(path).filePath("covered.png"));QVERIFY(!coveredImage.isNull());QVERIFY(blackShare(coveredImage,digits(0))>0.8);
  QFile json(QDir(path).filePath("report.json"));QVERIFY(json.open(QIODevice::ReadOnly));const auto bytes=json.readAll();const auto report=QJsonDocument::fromJson(bytes).object();
  QCOMPARE(report["operationId"].toString(),id);QCOMPARE(report["reportedFrom"].toString(),QString("prompt"));
  QCOMPARE(report["capture"].toObject()["action"].toString(),QString("region"));QCOMPARE(report["capture"].toObject()["source"].toString(),QString("capture"));
  QCOMPARE(report["check"].toObject()["found"].toObject()["card"].toInt(),1);
  const auto finding=report["findings"].toArray().first().toObject();
  QCOMPARE(finding["kind"].toString(),QString("card"));QCOMPARE(finding["rule"].toString(),QString("card"));QVERIFY2(finding["text"].toString().contains("4111"),qPrintable(finding["text"].toString()));
  QVERIFY(report["words"].toObject()["list"].toArray().size()>=4);
  const auto engine=report["recognition"].toObject()["engine"].toObject();QCOMPARE(engine["name"].toString(),QString("tesseract"));QVERIFY(!engine["version"].toString().isEmpty());QVERIFY(engine["scale"].toDouble()>=1);
  QCOMPARE(report["settings"].toObject()["quickRedact"].toObject()["terms"].toInt(),1);QVERIFY(!bytes.contains("synthetic-private-term"));
  // The panel's choices are all still there: the capture waits, and only one report is saved.
  QCOMPARE(f.inspect(id)["phase"].toString(),QString("sensitive_text_found"));QCOMPARE(f.provider->uploads.load(),0);
  // F4: the operation says so, with the report's name.
  PUTGD_TRY_COMPARE(f.inspect(id)["sensitive"].toObject()["falseAlarm"].toObject()["state"].toString(),QString("saved"));
  QCOMPARE(f.inspect(id)["sensitive"].toObject()["falseAlarm"].toObject()["name"].toString(),saved.result["name"].toString());
  QCOMPARE(call([&](JsonReply r){f.operations->reportFalseAlarm(id,r);}).error.code,QString("false_alarm_already_saved"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"upload",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);QCOMPARE(f.provider->uploads.load(),1);
  QCOMPARE(call([&](JsonReply r){f.operations->reportFalseAlarm(id,r);}).error.code,QString("false_alarm_unavailable"));
  QCOMPARE(reports.list()["count"].toInt(),1);
 }
 // #2134 F1, #1889: Redact and upload right after Not sensitive uploads as chosen: the report either was saved first or
 // is dropped, and the helper closes cleanly whether report preparation finishes right at exit or is still busy past it.
 void redactAndUploadRightAfterNotSensitiveStillUploads_data(){
  QTest::addColumn<int>("delayMs");
  QTest::newRow("immediate")<<0;
  QTest::newRow("finishing at exit")<<8;
  QTest::newRow("busy past exit")<<2000;
 }
 void redactAndUploadRightAfterNotSensitiveStillUploads(){
  QFETCH(int,delayMs);
  if(delayMs>0)qputenv("PUTGD_TEST_FALSE_ALARM_DELAY_MS",QByteArray::number(delayMs));
  const auto restore=qScopeGuard([delayMs]{if(delayMs>0)qunsetenv("PUTGD_TEST_FALSE_ALARM_DELAY_MS");});
  Fixture f(page(card));PUTGD_TRY_VERIFY(f.operations->ready());
  auto& reports=f.enableFalseAlarmReports();
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  Call report;f.operations->reportFalseAlarm(id,[&](Error e,QJsonObject r){report={e,r,true};});
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"redact_upload",r);}).error);
  QVERIFY(putgd::test::waitFor([&]{return !Operation::activeState(f.inspect(id)["state"].toString());},20000));
  const auto op=f.inspect(id);
  QVERIFY2(op["state"].toString()=="completed",QJsonDocument(op["error"].toObject()).toJson(QJsonDocument::Compact).constData());
  QCOMPARE(f.provider->uploads.load(),1);
  PUTGD_TRY_VERIFY(report.done);
  QVERIFY2(!report.error||QStringList({"editor_finalizing","editor_closed"}).contains(report.error.code),qPrintable(report.error.code+": "+report.error.message));
  f.operations->shutdown();
  const int count=reports.list()["count"].toInt();
  if(!report.error)QCOMPARE(count,1);
  else if(report.error.code=="editor_finalizing")QCOMPARE(count,0);
  else QVERIFY(count==0||count==1);
 }
 // #2134 N5: Cancel while a report is still being prepared closes the capture at once: the report is simply not saved,
 // and the helper's exit never waits for it.
 void cancelWhileAReportIsPreparedClosesCleanly(){
  qputenv("PUTGD_TEST_FALSE_ALARM_DELAY_MS","9000");const auto restore=qScopeGuard([]{qunsetenv("PUTGD_TEST_FALSE_ALARM_DELAY_MS");});
  Fixture f(page(card));PUTGD_TRY_VERIFY(f.operations->ready());
  auto& reports=f.enableFalseAlarmReports();
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  Call report;f.operations->reportFalseAlarm(id,[&](Error e,QJsonObject r){report={e,r,true};});
  QElapsedTimer clock;clock.start();
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"cancel",r);}).error);
  QVERIFY(putgd::test::waitFor([&]{return !Operation::activeState(f.inspect(id)["state"].toString());},8000));
  QCOMPARE(f.inspect(id)["state"].toString(),QString("cancelled"));
  QVERIFY2(clock.elapsed()<8000,qPrintable(QString::number(clock.elapsed())));
  {const auto error=f.inspect(id)["error"].toObject();QVERIFY2(error["code"].toString().isEmpty()||error["code"]=="cancelled",QJsonDocument(error).toJson().constData());}
  PUTGD_TRY_VERIFY(report.done);QVERIFY(report.error);QCOMPARE(reports.list()["count"].toInt(),0);
 }
 // #2134: the editor the check opened offers Not sensitive too, with the check's findings and covers, not the edit.
 void notSensitiveInTheEditorTheCheckOpened(){
  Fixture f(page(card));PUTGD_TRY_VERIFY(f.operations->ready());
  (void)f.enableFalseAlarmReports();
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"edit",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["phase"].toString(),QString("editing"),20000);
  Call state;PUTGD_TRY_VERIFY((state=call([&](JsonReply r){f.operations->editorCommand(id,"inspect",{},r);}),!state.error));
  QCOMPARE(state.result["falseAlarm"].toObject()["offered"].toBool(),true);
  // An edit after opening changes nothing the report says the check did.
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"view",{{"action","removeSuggestions"}},r);}).error);
  const auto saved=call([&](JsonReply r){f.operations->reportFalseAlarm(id,r);});QVERIFY2(!saved.error,qPrintable(saved.error.code+": "+saved.error.message));
  QFile json(QDir(saved.result["path"].toString()).filePath("report.json"));QVERIFY(json.open(QIODevice::ReadOnly));const auto report=QJsonDocument::fromJson(json.readAll()).object();
  QCOMPARE(report["reportedFrom"].toString(),QString("editor"));QCOMPARE(report["findings"].toArray().size(),1);
  QVERIFY(blackShare(QImage(QDir(saved.result["path"].toString()).filePath("covered.png")),digits(0))>0.8);
  PUTGD_TRY_VERIFY((state=call([&](JsonReply r){f.operations->editorCommand(id,"inspect",{},r);}),state.result["falseAlarm"].toObject()["state"].toString()=="saved"));
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"cancel",{},r);}).error);
  PUTGD_TRY_VERIFY(!Operation::activeState(f.inspect(id)["state"].toString()));QCOMPARE(f.provider->uploads.load(),0);
 }
 // Cancel uploads nothing; with Keep a local copy on, the capture stays as a local item.
 void cancelKeepsOnlyALocalCopy_data(){QTest::addColumn<bool>("keep");QTest::newRow("kept")<<true;QTest::newRow("discarded")<<false;}
 void cancelKeepsOnlyALocalCopy(){
  QFETCH(bool,keep);
  Fixture f(page(key),true,keep);PUTGD_TRY_VERIFY(f.operations->ready());
  // The prompt itself, as the tray and main window ask for it, settled the way an agent settles it.
  const auto id=f.start({{"sensitiveText","prompt"}});
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  QCOMPARE(f.inspect(id)["sensitive"].toObject()["found"].toObject()["key"].toInt(),1);
  // A second decision right behind the first is refused, and the first one stands.
  Call first,second;
  f.operations->decideSensitive(id,"cancel",[&](Error e,QJsonObject r){first={e,r,true};});
  f.operations->decideSensitive(id,"upload",[&](Error e,QJsonObject r){second={e,r,true};});
  PUTGD_TRY_VERIFY(first.done&&second.done);
  QVERIFY2(!first.error,qPrintable(first.error.code));
  QVERIFY2(QStringList({"editor_finalizing","sensitive_decision_unavailable"}).contains(second.error.code),qPrintable(second.error.code));
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString(keep?"completed":"cancelled"),20000);
  QCOMPARE(f.provider->uploads.load(),0);
  if(keep){const auto items=f.inspect(id)["items"].toArray();QCOMPARE(items.size(),1);QCOMPARE(items.first().toObject()["uploadStatus"].toString(),QString("local_only"));}
 }
 // A file from a file manager that changes after its check is never uploaded unchecked.
 void aFileChangedAfterItsCheckIsNotUploaded(){
  Fixture f(page(card));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto path=f.dir.filePath("receipt.png");QVERIFY(page(card).save(path,"PNG"));
  const auto started=call([&](JsonReply r){f.operations->uploadFiles({path},{},{},r,"report");});QVERIFY2(!started.error,qPrintable(started.error.code));
  const auto id=started.result["operationId"].toString();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  QVERIFY(page({"A different receipt 4111 1111 1111 1111"}).save(path,"PNG"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"upload",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("failed"),20000);
  QCOMPARE(f.inspect(id)["error"].toObject()["details"].toObject()["cause"].toString(),QString("file_changed"));
  QCOMPARE(f.provider->uploads.load(),0);
 }
 // Open in editor opens the editor with the suggestions placed; its PNG is what uploads.
 void openInEditorPlacesTheSuggestions(){
  Fixture f(page(card));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  QCOMPARE(call([&](JsonReply r){f.operations->editorCommand(id,"inspect",{},r);}).error.code,QString("editor_unavailable"));
  // #1898: the choice that used to open the editor has a name of its own now.
  QCOMPARE(call([&](JsonReply r){f.operations->decideSensitive(id,"redact",r);}).error.code,QString("invalid_request"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"edit",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["phase"].toString(),QString("editing"),20000);
  Call state;PUTGD_TRY_VERIFY((state=call([&](JsonReply r){f.operations->editorCommand(id,"inspect",{},r);}),!state.error));
  const auto shapes=state.result["shapes"].toArray();QVERIFY(!shapes.isEmpty());
  QRect covered;for(const auto& value:shapes){const auto shape=value.toObject();QCOMPARE(shape["suggested"].toString(),QString("card"));const auto r=shape["rect"].toArray();covered|=QRect(r[0].toInt(),r[1].toInt(),r[2].toInt(),r[3].toInt());}
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"submit",{},r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);
  QCOMPARE(f.provider->uploads.load(),1);
  HistoryStore journal(f.operations->databasePath());const auto item=journal.operation(id).items.first();
  QFile artifact(item.artifact.path);QVERIFY(artifact.open(QIODevice::ReadOnly));const auto bytes=artifact.readAll();QVERIFY(!inspectSanitizedPng(bytes));
  QCOMPARE(QImage::fromData(bytes,"PNG").convertToFormat(QImage::Format_RGB32).pixel(covered.center()),qRgb(0,0,0));
 }
 // #2407: the editor Open in editor opens offers what Edit & upload's does. An image over its destination's limit is
 // refused in the editor with the limit, Upload to … instead and the switcher; the switcher's choice is where the
 // edit goes.
 void openInEditorOffersOtherDestinations(){
  Fixture f(page(card));const auto spare=addSpare(f);f.provider->maximumObjectBytes=1000;
  PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();QVERIFY(f.reaches(id,"sensitive_text_found"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"edit",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["phase"].toString(),QString("editing"),20000);
  // Upload with the PNG over the limit: refused in the editor, which stays open and offers Spare.
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"submit",{},r);}).error);
  QJsonObject upload;PUTGD_TRY_VERIFY((upload=call([&](JsonReply r){f.operations->editorCommand(id,"inspect",{},r);}).result["upload"].toObject(),upload["warning"].isString()));
  QVERIFY2(upload["warning"].toString().contains("Synthetic opaque provider accepts files up to"),qPrintable(QJsonDocument(upload).toJson()));
  QCOMPARE(upload["action"].toString(),QString("Upload to Spare instead"));QVERIFY(upload["switcherShown"].toBool());
  QCOMPARE(f.inspect(id)["phase"].toString(),QString("editing"));
  const auto moved=call([&](JsonReply r){f.operations->editorCommand(id,"destination",{{"profileId","spare"}},r);});
  QVERIFY2(!moved.error,qPrintable(moved.error.code+": "+moved.error.message));
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"submit",{},r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);
  QCOMPARE(spare->uploads.load(),1);QCOMPARE(f.provider->uploads.load(),0);
  QCOMPARE(HistoryStore(f.operations->databasePath()).operation(id).destination.profileId,QString("spare"));
 }
 // #2405 with #2407: encrypted, the editor Open in editor opens checks the page Upload would send. A PNG that fits its
 // destination's limit but whose encrypted page doesn't is refused in the editor, which stays open with the edit.
 void openInEditorChecksAnEncryptedPage(){
  Fixture f(page(card));f.provider->encryptable=true;f.provider->maximumObjectBytes=40*1024;
  {auto doc=f.settings->document();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();profile["encrypt"]=QJsonObject{{"mode","on"}};profiles[0]=profile;doc["profiles"]=profiles;QVERIFY(f.settings->save(doc,f.settings->revision()));}
  f.operations->setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","passed"}};},[](const QString&,const QJsonObject&){return QString();});
  PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();QVERIFY(f.reaches(id,"sensitive_text_found"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"edit",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["phase"].toString(),QString("editing"),20000);
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"submit",{},r);}).error);
  QJsonObject upload;PUTGD_TRY_VERIFY((upload=call([&](JsonReply r){f.operations->editorCommand(id,"inspect",{},r);}).result["upload"].toObject(),upload["warning"].isString()));
  QVERIFY2(upload["warning"].toString().startsWith("Encrypted, this file uploads as a page of up to "),qPrintable(upload["warning"].toString()));
  QCOMPARE(f.inspect(id)["phase"].toString(),QString("editing"));QCOMPARE(f.provider->uploads.load(),0);
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"cancel",{},r);}).error);
 }
 // A single image from the file manager (its route is its captureDefaults) opens the same editor; the switcher's
 // choice goes there, and a choice that can't be used when the edit is handed off keeps it on this computer, a route
 // Retry keeps too, with nothing sent anywhere.
 void openInEditorChoiceForAFileManagerUpload_data(){QTest::addColumn<bool>("usable");QTest::newRow("chosen")<<true;QTest::newRow("unusable")<<false;}
 void openInEditorChoiceForAFileManagerUpload(){
  QFETCH(bool,usable);
  Fixture f(page(card));const auto spare=addSpare(f);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto path=f.dir.filePath("card.png");QVERIFY(page(card).save(path,"PNG"));
  const auto started=call([&](JsonReply r){f.operations->uploadFiles({path},"test",{},std::move(r));});
  QVERIFY2(!started.error,qPrintable(started.error.message));const auto id=started.result["operationId"].toString();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"edit",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["phase"].toString(),QString("editing"),20000);
  const auto moved=call([&](JsonReply r){f.operations->editorCommand(id,"destination",{{"profileId","spare"}},r);});
  QVERIFY2(!moved.error,qPrintable(moved.error.code+": "+moved.error.message));
  // Spare's settings unusable by the hand-off: the choice can't be used.
  if(!usable)spare->refuseSettings=true;
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(id,"submit",{},r);}).error);
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(!Operation::activeState(f.inspect(id)["state"].toString()),20000);
  HistoryStore journal(f.operations->databasePath());const auto op=journal.operation(id);
  if(usable){QCOMPARE(op.stateName(),QString("completed"));QCOMPARE(spare->uploads.load(),1);QCOMPARE(f.provider->uploads.load(),0);QCOMPARE(op.destination.profileId,QString("spare"));return;}
  // The edit is kept on this computer, with no destination, and History says why.
  QCOMPARE(op.stateName(),QString("completed"));QCOMPARE(op.items.first().uploadStatus,QString("local_only"));
  QVERIFY(QFileInfo::exists(op.items.first().artifact.path));QVERIFY(op.destination.profileId.isEmpty());
  QVERIFY2(op.note.contains("Not uploaded: the destination chosen in the editor couldn't take it"),qPrintable(op.note));
  QCOMPARE(op.settings.document["captureDefaults"].toObject()["destination"].toString(),QString("local"));
  QCOMPARE(spare->uploads.load(),0);QCOMPARE(f.provider->uploads.load(),0);
  // As if it was interrupted before it was stored: a Retry of a pending item follows the local route, never the
  // destination the user moved away from.
  {auto doc=op.toJson();auto items=doc["items"].toArray();auto item=items[0].toObject();item["uploadStatus"]="failed";item["phase"]="failed";items[0]=item;doc["items"]=items;doc["state"]="failed";
   const auto stuck=Operation::fromJson(doc);QCOMPARE(stuck.items.first().uploadStatus,QString("failed"));QVERIFY(!journal.saveOperation(stuck));}
  const auto retried=call([&](JsonReply r){f.operations->retry(id,std::move(r));});
  QVERIFY2(!retried.error,qPrintable(retried.error.code+": "+retried.error.message));QVERIFY(retried.result["retryAccepted"].toBool());
  PUTGD_TRY_VERIFY_WITH_TIMEOUT(!journal.operation(id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0,20000);
  QCOMPARE(f.provider->uploads.load(),0);QCOMPARE(spare->uploads.load(),0);
 }
 // #1893 with #1898: Redact and upload with Capture style on covers first, then styles: the covers sit on the digits inside
 // the frame. Open in editor starts styled, and its export is not styled a second time.
 void redactAndUploadWithCaptureStyleCoversInsideTheFrame(){
  const auto style=CaptureStyle::preset("paper");const auto image=page({card.first(),key.first()});
  Fixture f(image,true,true,kinds({{"card","warn"},{"key","warn"}}),{"eng"},{},style.toJson());PUTGD_TRY_VERIFY(f.operations->ready());
  const auto geometry=style.geometry(image.size());
  const auto id=f.start();QVERIFY(f.reaches(id,"sensitive_text_found"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"redact_upload",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);
  const auto styled=uploaded(*f.operations,id);QCOMPARE(styled.size(),geometry.canvas);QVERIFY(f.inspect(id)["style"].toObject()["applied"].toBool());
  for(int row=0;row<2;++row)QVERIFY2(blackShare(styled,digits(row).translated(geometry.padding,geometry.padding))>0.7,"covered inside the frame");
  // The kept original is the capture before covering and before styling.
  const QImage kept(f.inspect(id)["sensitive"].toObject()["original"].toObject()["paths"].toArray().first().toString());QCOMPARE(kept.size(),image.size());
  const auto edited=f.start();QVERIFY(f.reaches(edited,"sensitive_text_found"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(edited,"edit",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(edited)["phase"].toString(),QString("editing"),20000);
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(edited,"submit",{},r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(edited)["state"].toString(),QString("completed"),20000);
  QCOMPARE(uploaded(*f.operations,edited).size(),geometry.canvas);QVERIFY(!f.inspect(edited).contains("style"));
 }
 // #1898: Redact and upload covers exactly what the prompt's preview shows, the suggestions Open in editor places,
 // and uploads with no editor step; the notification's counts name what was covered.
 void redactAndUploadSendsThePreviewedCoversInOneStep(){
  Fixture f(page({card.first(),key.first()}),true,true,kinds({{"card","redact"},{"key","warn"}}));PUTGD_TRY_VERIFY(f.operations->ready());
  // The reference: the same capture through Open in editor, submitted untouched. Each capture has a name of its
  // own, so two in one second never collide and get a random suffix.
  const auto named=[&](const QString& name){return bool(f.settings->patch({{"naming",QJsonObject{{"captureTemplate",name+".{ext}"}}}},f.settings->revision()));};
  QVERIFY(named("reference"));
  const auto edited=f.start();QVERIFY(f.reaches(edited,"sensitive_text_found"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(edited,"edit",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(edited)["phase"].toString(),QString("editing"),20000);
  QVERIFY(!call([&](JsonReply r){f.operations->editorCommand(edited,"submit",{},r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(edited)["state"].toString(),QString("completed"),20000);
  QVERIFY(named("previewed"));
  const auto id=f.start();QVERIFY(f.reaches(id,"sensitive_text_found"));
  QCOMPARE(f.inspect(id)["sensitive"].toObject()["found"].toObject(),(QJsonObject{{"key",1}}));
  bool editing=false;
  const auto decided=call([&](JsonReply r){f.operations->decideSensitive(id,"redact_upload",r);});QVERIFY2(!decided.error,qPrintable(decided.error.code));
  QCOMPARE(decided.result["decided"].toString(),QString("redact_upload"));
  QVERIFY(putgd::test::waitFor([&]{const auto op=f.inspect(id);editing=editing||op["phase"]=="editing";return !Operation::activeState(op["state"].toString());},20000));
  QCOMPARE(f.inspect(id)["state"].toString(),QString("completed"));QVERIFY2(!editing,"no editor step");QCOMPARE(f.provider->uploads.load(),2);
  const auto image=uploaded(*f.operations,id);
  QVERIFY2(blackShare(image,digits(0))>0.7,"the card, on Redact automatically, is covered");QVERIFY2(blackShare(image,digits(1))>0.7,"the key, on Warn, is covered too");
  QCOMPARE(image.convertToFormat(QImage::Format_RGB32),uploaded(*f.operations,edited).convertToFormat(QImage::Format_RGB32));
  const auto sensitive=f.inspect(id)["sensitive"].toObject();
  QCOMPARE(sensitive["covered"].toObject(),(QJsonObject{{"card",1},{"key",1}}));QVERIFY(sensitive["complete"].toBool());
  QCOMPARE(coveredSentence(sensitive["covered"].toObject()),QString("Covered 1 card number and 1 key or token."));
  // With Keep a local copy on, the uncovered original is kept locally, as automatic covers keep it.
  const auto original=sensitive["original"].toObject();QCOMPARE(original["status"].toString(),QString("saved"));QCOMPARE(original["paths"].toArray().size(),1);
  const QImage kept(original["paths"].toArray().first().toString());QVERIFY(blackShare(kept,digits(0))<0.4);QVERIFY(blackShare(kept,digits(1))<0.4);
  QCOMPARE(f.inspect(id)["sensitive"].toObject(),(QJsonObject{{"found",QJsonObject{{"key",1}}},{"covered",QJsonObject{{"card",1},{"key",1}}},{"complete",true},{"original",keptOriginal(f,sensitive)}}));
  {const auto leak=fixtureTextIn(f,id,f.inspect(id));QVERIFY2(leak.isEmpty(),qPrintable(leak));}
 }
 // #1898: Redact and upload covers each file of a selection that asks; the user's own files stay as they are.
 void redactAndUploadCoversEachFileOfASelection(){
  Fixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.dir.filePath("receipt.png"),second=f.dir.filePath("notes.png");QVERIFY(page(card).save(first,"PNG"));QVERIFY(page(key).save(second,"PNG"));
  const auto started=call([&](JsonReply r){f.operations->uploadFiles({first,second},{},{},r,"report");});QVERIFY2(!started.error,qPrintable(started.error.code));
  const auto id=started.result["operationId"].toString();
  for(int prompt=1;prompt<=2;++prompt){
   QVERIFY(putgd::test::waitFor([&]{return f.inspect(id)["sensitive"].toObject()["prompt"].toInt()==prompt;},40000));
   // A selection never opens the editor.
   QCOMPARE(call([&](JsonReply r){f.operations->decideSensitive(id,"edit",r,prompt);}).error.code,QString("sensitive_choice_unavailable"));
   QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"redact_upload",r,prompt);}).error);
  }
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),40000);
  QCOMPARE(f.provider->uploads.load(),2);QCOMPARE(f.inspect(id)["sensitive"].toObject()["covered"].toObject(),(QJsonObject{{"card",1},{"key",1}}));
  HistoryStore journal(f.operations->databasePath());for(const auto& item:journal.operation(id).items){QFile artifact(item.artifact.path);QVERIFY(artifact.open(QIODevice::ReadOnly));QVERIFY(blackShare(QImage::fromData(artifact.readAll()),digits(0))>0.7);}
  QVERIFY(blackShare(QImage(first),digits(0))<0.4);QVERIFY(blackShare(QImage(second),digits(0))<0.4);
 }
 // #1898: a file chosen twice is answered at each place: Redact and upload at the first never becomes the second's
 // Upload anyway, which keeps only the automatic cover, nor the reverse.
 void aFileChosenTwiceKeepsEachPlacesAnswer(){
  Fixture f(page({"nothing"}),true,false,kinds({{"card","redact"},{"key","warn"}}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto path=f.dir.filePath("receipt.png");QVERIFY(page({card.first(),key.first()}).save(path,"PNG"));
  const auto started=call([&](JsonReply r){f.operations->uploadFiles({path,path},{},{},r,"report");});QVERIFY2(!started.error,qPrintable(started.error.code));
  const auto id=started.result["operationId"].toString();
  const QStringList choices{"redact_upload","upload"};
  for(int prompt=1;prompt<=2;++prompt){
   QVERIFY(putgd::test::waitFor([&]{return f.inspect(id)["sensitive"].toObject()["prompt"].toInt()==prompt;},40000));
   QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,choices[prompt-1],r,prompt);}).error);
  }
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),40000);
  HistoryStore journal(f.operations->databasePath());const auto items=journal.operation(id).items;QCOMPARE(items.size(),2);
  QList<double> keys;for(const auto& item:items){QFile artifact(item.artifact.path);QVERIFY(artifact.open(QIODevice::ReadOnly));const auto image=QImage::fromData(artifact.readAll());QVERIFY(blackShare(image,digits(0))>0.7);keys.append(blackShare(image,digits(1)));}
  std::sort(keys.begin(),keys.end());QVERIFY2(keys[0]<0.4&&keys[1]>0.7,"one place covered the key, the other left it as chosen");
 }
 // #1898: a file chosen twice that changes between its two checks never uploads unchecked at the place left uncovered.
 void aFileChosenTwiceThatChangesBetweenChecksIsNotUploaded(){
  Fixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto path=f.dir.filePath("receipt.png");QVERIFY(page({card.first(),key.first()}).save(path,"PNG"));
  const auto started=call([&](JsonReply r){f.operations->uploadFiles({path,path},{},{},r,"report");});QVERIFY2(!started.error,qPrintable(started.error.code));
  const auto id=started.result["operationId"].toString();
  QVERIFY(putgd::test::waitFor([&]{return f.inspect(id)["sensitive"].toObject()["prompt"].toInt()==1;},40000));
  QVERIFY(page({card.first(),key.first(),"changed"}).save(path,"PNG"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"upload",r,1);}).error);
  QVERIFY(putgd::test::waitFor([&]{return f.inspect(id)["sensitive"].toObject()["prompt"].toInt()==2;},40000));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"redact_upload",r,2);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("failed"),40000);
  QCOMPARE(f.inspect(id)["error"].toObject()["details"].toObject()["cause"].toString(),QString("file_changed"));
  QCOMPARE(f.provider->uploads.load(),0);
 }
 // #1898: a check that couldn't finish and found nothing has nothing to cover: Redact and upload is refused.
 void redactAndUploadNeedsSomethingFound(){
  Fixture f(page({"Meeting notes for Tuesday"}),true,false,{},QJsonArray{"eng","zzz"});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();QVERIFY(f.reaches(id,"sensitive_text_found"));
  QVERIFY(!f.inspect(id)["sensitive"].toObject()["complete"].toBool());
  QCOMPARE(call([&](JsonReply r){f.operations->decideSensitive(id,"redact_upload",r);}).error.code,QString("sensitive_choice_unavailable"));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"cancel",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("cancelled"),20000);QCOMPARE(f.provider->uploads.load(),0);
 }
 // #1820: every kind on Redact automatically: the card is covered and the capture uploads with no decision.
 // With Keep a local copy on, the original is kept locally too, beside the covered copy.
 void everyKindOnRedactUploadsCoveredWithoutAsking(){
  Fixture f(page(card),true,true,everyKind);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();QVERIFY(!id.isEmpty());
  bool asked=false;
  const auto settled=[&]{const auto op=f.inspect(id);asked=asked||op["phase"]=="sensitive_text_found";return !Operation::activeState(op["state"].toString());};
  QVERIFY(putgd::test::waitFor(settled,40000));QCOMPARE(f.inspect(id)["state"].toString(),QString("completed"));
  QVERIFY(!asked);QCOMPARE(f.provider->uploads.load(),1);
  const auto sensitive=f.inspect(id)["sensitive"].toObject();
  QCOMPARE(sensitive["covered"].toObject()["card"].toInt(),1);QVERIFY(sensitive["complete"].toBool());QVERIFY(sensitive["found"].toObject().isEmpty());
  const auto image=uploaded(*f.operations,id);QVERIFY(!image.isNull());QVERIFY2(blackShare(image,digits(0))>0.7,qPrintable(QString::number(blackShare(image,digits(0)))));
  // The covered copy and the original, both kept locally.
  const auto items=f.inspect(id)["items"].toArray();QCOMPARE(items.first().toObject()["local"].toObject()["status"].toString(),QString("saved"));
  QVERIFY(blackShare(QImage(items.first().toObject()["local"].toObject()["path"].toString()),digits(0))>0.7);
  const auto original=sensitive["original"].toObject();QCOMPARE(original["status"].toString(),QString("saved"));QCOMPARE(original["paths"].toArray().size(),1);
  const QImage kept(original["paths"].toArray().first().toString());QVERIFY(!kept.isNull());QVERIFY(blackShare(kept,digits(0))<0.4);
  QCOMPARE(f.inspect(id)["sensitive"].toObject(),(QJsonObject{{"found",QJsonObject{}},{"covered",QJsonObject{{"card",1}}},{"complete",true},{"original",keptOriginal(f,sensitive)}}));
  {const auto leak=fixtureTextIn(f,id,f.inspect(id));QVERIFY2(leak.isEmpty(),qPrintable(leak));}
 }
 // #1941: a QR code holding a 2FA secret or a Wi-Fi password is covered with Keys and tokens before the upload: one
 // solid cover over the whole symbol, so the real putgd-ocr finds no code in what was uploaded (it reads the one in
 // the original). The code's content is used only to decide: it reaches no operation record, History, file or
 // notification line, and only its kind and count are reported.
 void aSecretQrCodeIsCoveredBeforeUpload_data(){
  QTest::addColumn<QByteArray>("content");QTest::addColumn<QByteArray>("secret");QTest::addColumn<bool>("warn");
  const QByteArray seed=QByteArray("JBSWY3DP")+"EHPK3PXP"+"KZ4TQ7MA";
  const QByteArray otp="otpauth://totp/Example:alice@example.com?secret="+seed+"&issuer=Example";
  QTest::newRow("2FA enrolment, covered automatically")<<otp<<seed<<false;
  const QByteArray password=QByteArray("orchard")+"-Lantern-"+"4271";
  QTest::newRow("Wi-Fi network, covered automatically")<<("WIFI:T:WPA;S:HomeNet;P:"+password+";;")<<password<<false;
  // Keys and tokens on Warn beside a card on Redact automatically: Redact and upload covers both (Sol on #1952).
  QTest::newRow("2FA enrolment, Redact and upload")<<otp<<seed<<true;
 }
 void aSecretQrCodeIsCoveredBeforeUpload(){
  QFETCH(QByteArray,content);QFETCH(QByteArray,secret);QFETCH(bool,warn);
  qr::Matrix matrix;QVERIFY(!qr::encode(content,matrix));
  const int scale=6;const auto code=qr::image(matrix,scale);
  // page()'s text, then the code below it.
  auto capture=page({warn?card.first():QStringLiteral("Scan to connect")});
  capture=capture.copy(0,0,capture.width(),capture.height()+code.height()+40);
  {QPainter painter(&capture);painter.fillRect(0,150,capture.width(),capture.height()-150,Qt::white);painter.drawImage(40,150,code);}
  const QRect symbol(40+qr::quietZone*scale,150+qr::quietZone*scale,matrix.size*scale,matrix.size*scale);
  Fixture f(capture,true,true,warn?kinds({{"key","warn"},{"card","redact"}}):kinds({{"key","redact"}}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();QVERIFY(!id.isEmpty());
  if(warn){
   QVERIFY(f.reaches(id,"sensitive_text_found",60000));
   const auto found=f.inspect(id)["sensitive"].toObject();
   QCOMPARE(found["found"].toObject(),(QJsonObject{{"key",1}}));QCOMPARE(found["covered"].toObject(),(QJsonObject{{"card",1}}));
   const auto decided=call([&](JsonReply r){f.operations->decideSensitive(id,"redact_upload",r);});QVERIFY2(!decided.error,qPrintable(decided.error.code));
   QVERIFY(putgd::test::waitFor([&]{return !Operation::activeState(f.inspect(id)["state"].toString());},30000));
  }else{
   bool asked=false;
   QVERIFY(putgd::test::waitFor([&]{const auto op=f.inspect(id);asked=asked||op["phase"]=="sensitive_text_found";return !Operation::activeState(op["state"].toString());},60000));
   QVERIFY(!asked);
  }
  QCOMPARE(f.inspect(id)["state"].toString(),QString("completed"));QCOMPARE(f.provider->uploads.load(),1);
  const auto sensitive=f.inspect(id)["sensitive"].toObject();
  QCOMPARE(sensitive["covered"].toObject(),warn?(QJsonObject{{"card",1},{"key",1}}):(QJsonObject{{"key",1}}));
  QCOMPARE(coveredSentence(sensitive["covered"].toObject()),warn?QString("Covered 1 card number and 1 key or token."):QString("Covered 1 key or token."));
  // Solid over the whole symbol, finder patterns and all, and past it.
  const auto image=uploaded(*f.operations,id);QVERIFY(!image.isNull());
  QCOMPARE(blackShare(image,symbol.adjusted(-scale,-scale,scale,scale)),1.0);
  // Read back with the real decoder: the original holds the code, the upload holds none.
  TextJob job(QCoreApplication::applicationDirPath()+"/putgd-ocr");
  QStringList data;for(const auto& d:{QStringLiteral("/usr/share/tesseract-ocr/5/tessdata"),QStringLiteral("/usr/share/tesseract/tessdata"),QStringLiteral("/usr/share/tessdata")})if(QFileInfo::exists(d+"/eng.traineddata"))data.append(d);
  if(data.isEmpty())QSKIP("English language data is not installed");
  job.setDataDirectories(data);TextJob::Options options;options.languages={"eng"};
  Error error;const auto before=job.recognize(capture,options,error);QVERIFY2(!error,qPrintable(error.code));QCOMPARE(before.codes.size(),1);QCOMPARE(before.codes.first().text.toUtf8(),content);
  const auto after=job.recognize(image,options,error);QVERIFY2(!error,qPrintable(error.code));QVERIFY(after.codes.isEmpty());
  // Nothing of the content anywhere the resident writes or answers: the operation, and every file under its data
  // and configuration (History's database and journal, logs, the local copies' names and metadata).
  const auto record=QJsonDocument(f.inspect(id)).toJson();
  for(const QByteArray& part:{secret,QByteArray("otpauth"),QByteArray("WIFI:")})QVERIFY2(!record.contains(part),record.constData());
  for(QDirIterator it(f.dir.path(),QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);it.hasNext();){
   QFile file(it.next());if(!file.open(QIODevice::ReadOnly))continue;
   const auto bytes=file.readAll();QVERIFY2(!bytes.contains(secret),qPrintable(it.filePath()));QVERIFY2(!it.fileName().contains(QString::fromLatin1(secret)),qPrintable(it.filePath()));
  }
 }
 // #1893: with Capture style on too, the check reads the capture as it was and the style goes around the covered image:
 // the cover sits on the digits, offset by the padding, and the original kept is the one from before covering.
 void aCoveredCaptureIsStyledAfterCovering(){
  const auto style=CaptureStyle::preset("paper");const auto image=page(card);
  Fixture f(image,true,true,everyKind,{"eng"},{},style.toJson());PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();QVERIFY(!id.isEmpty());
  QVERIFY(putgd::test::waitFor([&]{return !Operation::activeState(f.inspect(id)["state"].toString());},40000));QCOMPARE(f.inspect(id)["state"].toString(),QString("completed"));
  const auto op=f.inspect(id);QCOMPARE(op["sensitive"].toObject()["covered"].toObject()["card"].toInt(),1);QVERIFY(op["style"].toObject()["applied"].toBool());
  const auto styled=uploaded(*f.operations,id);const auto geometry=style.geometry(image.size());
  QCOMPARE(styled.size(),geometry.canvas);
  QVERIFY2(blackShare(styled,digits(0).translated(geometry.padding,geometry.padding))>0.7,"the card is covered under the style");
  const auto original=op["sensitive"].toObject()["original"].toObject();QCOMPARE(original["status"].toString(),QString("saved"));
  const QImage kept(original["paths"].toArray().first().toString());QCOMPARE(kept.size(),image.size());
 }
 // #1820: card on Redact automatically, key on Warn: the prompt asks about the key only, and Upload anyway keeps the card covered.
 void aMixedSettingAsksForTheWarnKindOnly(){
  Fixture f(page({card.first(),key.first()}),true,false,kinds({{"card","redact"},{"key","warn"}}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  const auto sensitive=f.inspect(id)["sensitive"].toObject();
  QCOMPARE(sensitive["found"].toObject(),(QJsonObject{{"key",1}}));QCOMPARE(sensitive["covered"].toObject(),(QJsonObject{{"card",1}}));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"upload",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);
  QCOMPARE(f.provider->uploads.load(),1);
  const auto image=uploaded(*f.operations,id);
  QVERIFY2(blackShare(image,digits(0))>0.7,"the card stays covered");QVERIFY2(blackShare(image,digits(1))<0.4,"the key, on Warn, was uploaded as it is");
  QCOMPARE(f.inspect(id)["sensitive"].toObject()["covered"].toObject()["card"].toInt(),1);
 }
 // #1820: a word two kinds match goes to the kind covered automatically too: My redaction list on Redact still covers
 // "4111" though Card numbers, on Warn, claims the whole number when the kinds are matched together.
 void aRedactKindKeepsWordsAWarnKindAlsoMatches(){
  Fixture f(page(card),true,false,kinds({{"card","warn"},{"list","redact"}}),QJsonArray{"eng"},QJsonArray{"4111"});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  const auto sensitive=f.inspect(id)["sensitive"].toObject();
  QCOMPARE(sensitive["found"].toObject()["card"].toInt(),1);QCOMPARE(sensitive["covered"].toObject()["list"].toInt(),1);
 }
 // #1820: a Warn match inside text already covered automatically leaves nothing to ask about.
 void aWarnMatchInsideACoverDoesNotAsk(){
  Fixture f(page(card),true,false,kinds({{"card","redact"},{"list","warn"}}),QJsonArray{"eng"},QJsonArray{"4111"});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  bool asked=false;
  const auto settled=[&]{const auto op=f.inspect(id);asked=asked||op["phase"]=="sensitive_text_found";return !Operation::activeState(op["state"].toString());};
  QVERIFY(putgd::test::waitFor(settled,40000));QVERIFY(!asked);QCOMPARE(f.inspect(id)["state"].toString(),QString("completed"));
  QCOMPARE(f.inspect(id)["sensitive"].toObject()["covered"].toObject()["card"].toInt(),1);
 }
 // #1820: Warn kinds are matched one by one, so an IP match the covers take entirely can't hide the phone
 // number beside it, which the IP match would otherwise have claimed a word of first.
 void aCoveredWarnMatchHidesNoOtherWarnMatch(){
  // No zero in the shared word "…:212": where DejaVu Sans Mono is missing (Fedora's toolbox), the fallback
  // Noto Sans Mono draws a zero recognition can read as "@", and "202" came back "2@2".
  Fixture f(page({"Host 192.0.2.1:212 555 1234"}),true,false,kinds({{"ip","warn"},{"phone","warn"},{"list","redact"}}),QJsonArray{"eng"},QJsonArray{"192.0.2.1:212"});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  const auto sensitive=f.inspect(id)["sensitive"].toObject();
  QVERIFY2(sensitive["found"].toObject()["phone"].toInt()>=1,QJsonDocument(sensitive).toJson(QJsonDocument::Compact).constData());
  QCOMPARE(sensitive["covered"].toObject()["list"].toInt(),1);
 }
 // #1820: a check that can't finish asks, even with every kind on Redact automatically; what was found is covered first.
 void anUnfinishedCheckAsksEvenWithEveryKindOnRedact(){
  // A second language with no data installed: the check can't read everything.
  Fixture f(page(card),true,false,everyKind,QJsonArray{"eng","zzz"});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto id=f.start();
  QVERIFY(f.reaches(id,"sensitive_text_found"));
  const auto sensitive=f.inspect(id)["sensitive"].toObject();
  QVERIFY(!sensitive["complete"].toBool());QCOMPARE(sensitive["reason"].toString(),QString("language_missing"));QCOMPARE(sensitive["covered"].toObject()["card"].toInt(),1);
  QCOMPARE(f.provider->uploads.load(),0);
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"upload",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),20000);
  QVERIFY(blackShare(uploaded(*f.operations,id),digits(0))>0.7);
  // The notification never says what was covered after this.
  QVERIFY(!f.inspect(id)["sensitive"].toObject()["complete"].toBool());
 }
 // #1820: a file-manager selection covers each file on its own and uploads the covered copies in their places.
 // #2179: a page item whose bytes changed after Share (same size) is never checked, covered and shared in its new
 // form: the check reads only a copy with the size and SHA-256 the page recorded, so the page fails as changed.
 void aPageItemChangedBeforeItsCheckIsNotCovered(){
  PageFixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  auto first=pngBytes(page(card)),second=pngBytes(page(key));const auto size=std::max(first.size(),second.size());
  // The same size: PNG ignores what follows its end, so each is padded.
  first.append(QByteArray(size-first.size(),'\0'));second.append(QByteArray(size-second.size(),'\0'));
  const auto path=f.dir.filePath("receipt.png");{QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write(first);}
  const auto item=f.upload(path);QVERIFY(!item.isEmpty());const auto uploads=f.provider->uploads.load();
  const auto artifact=f.artifactPath(item);const auto mode=QFile::permissions(artifact);
  QFile::setPermissions(artifact,mode|QFile::WriteOwner);{QFile file(artifact);QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(second);}QFile::setPermissions(artifact,mode);
  f.checkEverything();
  const auto shared=f.share({{"items",QJsonArray{QJsonObject{{"historyId",item}}}},{"sensitiveText","report"}});QVERIFY2(!shared.error,qPrintable(shared.error.message));
  const auto id=shared.result["operationId"].toString();
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("failed"),60000);
  QCOMPARE(f.inspect(id)["error"].toObject()["code"].toString(),QString("page_item_changed"));
  QCOMPARE(f.provider->uploads.load(),uploads);
  HistoryStore journal(f.operations->databasePath());QVERIFY(!journal.operation(id).items.first().page.value("items").toArray().first().toObject().value("covered").toBool());
 }
 // Sol C1 (PR #2300): the check's snapshot of a page item is a file of its own. A History item's file (a kept upload, or
 // the user's own archived file) is never given a second name: a link would change that file's permissions, and the
 // snapshot the check reads would change with it.
 void aPageItemsSnapshotIsItsOwnFile(){
  PageFixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto path=f.dir.filePath("notes.png");QVERIFY(page(key).save(path,"PNG"));
  const auto item=f.upload(path);QVERIFY(!item.isEmpty());
  const auto artifact=f.artifactPath(item);const auto mode=QFile::permissions(artifact);
  struct stat original{};QCOMPARE(::stat(QFile::encodeName(artifact).constData(),&original),0);
  f.check(kinds({{"key","warn"}}));
  const auto shared=f.share({{"items",QJsonArray{QJsonObject{{"historyId",item}}}},{"sensitiveText","report"}});QVERIFY2(!shared.error,qPrintable(shared.error.message));
  const auto id=shared.result["operationId"].toString();
  QVERIFY(putgd::test::waitFor([&]{return f.inspect(id)["sensitive"].toObject()["prompt"].toInt()>=1;},40000));
  // At the prompt the check holds its snapshot: another inode, and the item's file is as it was.
  struct stat snapshot{},now{};QCOMPARE(::stat(QFile::encodeName(f.dir.filePath("data/covered/"+id+"/source-0")).constData(),&snapshot),0);
  QCOMPARE(::stat(QFile::encodeName(artifact).constData(),&now),0);
  QVERIFY(snapshot.st_ino!=original.st_ino);QCOMPARE(now.st_nlink,original.st_nlink);QCOMPARE(QFile::permissions(artifact),mode);
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"cancel",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("cancelled"),40000);
  QCOMPARE(QFile::permissions(artifact),mode);
 }
 // #2179: once the check covered a page item, the journal holds the covered copy before the page builds, and a cancel
 // before the build gives the composer back a draft whose row is that covered copy, never the original.
 void aCoveredPageItemStaysCoveredUntilItsDraftReturns(){
  PageFixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  auto doc=f.settings->document();auto limits=doc["limits"].toObject();limits["concurrentUploads"]=1;doc["limits"]=limits;QVERIFY(f.settings->save(doc,f.settings->revision()));
  const auto path=f.dir.filePath("receipt.png");QVERIFY(page(card).save(path,"PNG"));
  const auto item=f.upload(path);QVERIFY(!item.isEmpty());
  QVERIFY(!call([&](JsonReply r){f.pages->addToDraft({item},r);}).error);
  // Another upload holds the one upload slot, so the page waits to build once its check is done.
  f.provider->dispatcher=this;f.provider->deferUploads=true;
  auto release=qScopeGuard([&]{f.provider->deferUploads=false;(void)putgd::test::waitFor([&]{while(!f.provider->completions.isEmpty())f.provider->completions.takeFirst()();return f.operations->diagnostics()["activeOperations"].toInt()==0;},30000);});
  const auto other=f.dir.filePath("other.png");QVERIFY(page({"nothing"}).save(other,"PNG"));
  QVERIFY(!call([&](JsonReply r){f.operations->uploadFiles({other},{},{},r,"report");}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(int(f.provider->completions.size()),1,20000);
  f.checkEverything();
  const auto shared=f.share({{"fromDraft",true},{"sensitiveText","report"}});QVERIFY2(!shared.error,qPrintable(shared.error.message));
  const auto id=shared.result["operationId"].toString();
  HistoryStore journal(f.operations->databasePath());
  QJsonObject entry;
  // One read per poll: the cover is journaled first with no copy, then with its path, then checked once the copy is
  // in place (adoptPageCovers). Two reads could pair the first state's empty path with the last state's checked.
  QVERIFY(putgd::test::waitFor([&]{const auto page=journal.operation(id).items.first().page;entry=page.value("items").toArray().first().toObject();return entry.value("covered").toBool()&&page.value("checked").toBool();},60000));
  // In the journal before anything is built: the covered copy, its own bytes.
  QVERIFY(journal.operation(id).items.first().page.value("checked").toBool());
  QVERIFY(QFileInfo::exists(entry.value("path").toString()));QVERIFY(blackShare(QImage(entry.value("path").toString()),digits(0))>0.7);
  QVERIFY(!call([&](JsonReply r){f.operations->cancel(id,r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("cancelled"),20000);
  const auto draft=call([&](JsonReply r){f.pages->draft("get",{},r);}).result;
  const auto row=draft["draft"].toObject()["rows"].toArray().first().toObject();
  QCOMPARE(row.value("sha256").toString(),entry.value("sha256").toString());QCOMPARE(row.value("pageSource").toString(),journal.operation(id).items.first().artifact.id);
  QVERIFY(draft["rows"].toArray().first().toObject().value("available").toBool());
 }
 // #2179 Sol P12: Cancel at a later item's prompt, once the check covered an earlier item, keeps that cover: the
 // page's journal and the draft that comes back name the covered copy, so sharing it again never shows the original.
 void cancelAtALaterItemKeepsTheEarlierCover(){
  PageFixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto receipt=f.dir.filePath("receipt.png"),notes=f.dir.filePath("notes.png");QVERIFY(page(card).save(receipt,"PNG"));QVERIFY(page(key).save(notes,"PNG"));
  const auto first=f.upload(receipt),second=f.upload(notes);QVERIFY(!first.isEmpty()&&!second.isEmpty());
  QVERIFY(!call([&](JsonReply r){f.pages->addToDraft({first,second},r);}).error);
  f.check(kinds({{"card","redact"},{"key","warn"}}));
  const auto shared=f.share({{"fromDraft",true},{"sensitiveText","report"}});QVERIFY2(!shared.error,qPrintable(shared.error.message));
  const auto id=shared.result["operationId"].toString();
  QVERIFY(putgd::test::waitFor([&]{return f.inspect(id)["sensitive"].toObject()["prompt"].toInt()>=1;},40000));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"cancel",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("cancelled"),40000);
  HistoryStore journal(f.operations->databasePath());const auto op=journal.operation(id);const auto entries=op.items.first().page.value("items").toArray();
  QVERIFY(entries.at(0).toObject().value("covered").toBool());QVERIFY(!entries.at(1).toObject().value("covered").toBool());
  QVERIFY(!op.items.first().page.value("checked").toBool());
  PUTGD_TRY_VERIFY(!call([&](JsonReply r){f.pages->draft("get",{},r);}).result["draft"].toObject()["rows"].toArray().isEmpty());
  const auto rows=call([&](JsonReply r){f.pages->draft("get",{},r);}).result["draft"].toObject()["rows"].toArray();
  QCOMPARE(rows.at(0).toObject().value("sha256").toString(),entries.at(0).toObject().value("sha256").toString());
  QCOMPARE(rows.at(0).toObject().value("pageSource").toString(),op.items.first().artifact.id);
  QVERIFY(rows.at(1).toObject().value("pageSource").toString().isEmpty());
 }
 // Council 2026-12-02: images added from this computer move into the album at admission, before the draft empties
 // and its copies go. A Cancel at the check gives back a draft whose rows name the album's kept copies (the covered
 // one for the item it redacted), never a draft copy that is gone or a file on disk.
 void aCancelledAlbumOfLocalImagesComesBackOnItsKeptCopies(){
  PageFixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto receipt=f.dir.filePath("receipt.png"),notes=f.dir.filePath("notes.png");QVERIFY(page(card).save(receipt,"PNG"));QVERIFY(page(key).save(notes,"PNG"));
  const auto added=call([&](JsonReply r){f.pages->addImages({receipt,notes},r);});QVERIFY(!added.error);QCOMPARE(added.result["added"].toInt(),2);
  f.check(kinds({{"card","redact"},{"key","warn"}}));
  const auto shared=f.share({{"fromDraft",true},{"sensitiveText","report"}});QVERIFY2(!shared.error,qPrintable(shared.error.message));
  const auto id=shared.result["operationId"].toString();
  QVERIFY(putgd::test::waitFor([&]{return f.inspect(id)["sensitive"].toObject()["prompt"].toInt()>=1;},40000));
  // Admitted: the draft is empty, its copies are gone, and the files on disk are never read again.
  QVERIFY(QDir(f.pages->copiesFolder()).entryList(QDir::Files).isEmpty());QVERIFY(QFile::remove(receipt)&&QFile::remove(notes));
  QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"cancel",r);}).error);
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("cancelled"),40000);
  HistoryStore journal(f.operations->databasePath());const auto op=journal.operation(id);const auto entries=op.items.first().page.value("items").toArray();
  QVERIFY(entries.at(0).toObject().value("covered").toBool());QVERIFY(entries.at(1).toObject().value("kept").toBool());
  PUTGD_TRY_VERIFY(!call([&](JsonReply r){f.pages->draft("get",{},r);}).result["draft"].toObject()["rows"].toArray().isEmpty());
  const auto got=call([&](JsonReply r){f.pages->draft("get",{},r);}).result;const auto rows=got["draft"].toObject()["rows"].toArray();QCOMPARE(rows.size(),2);
  for(int i=0;i<2;++i){const auto row=rows.at(i).toObject();QVERIFY(!row.contains("copyId"));QCOMPARE(row.value("pageSource").toString(),op.items.first().artifact.id);
   QCOMPARE(row.value("sha256").toString(),entries.at(i).toObject().value("sha256").toString());QVERIFY(got["rows"].toArray().at(i).toObject().value("available").toBool());}
 }
 // #2179 Sol P4: keeping a covered copy fails after the check covered the item (here right after the first journal
 // write; in life a full disk or an unreadable copy). The page's record never names the original for that item, so
 // Edit page finds no copy instead of bringing the unredacted original back.
 void aCoverThatCantBeKeptNeverBringsBackTheOriginal(){
  PageFixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto path=f.dir.filePath("receipt.png");QVERIFY(page(card).save(path,"PNG"));
  const auto item=f.upload(path);QVERIFY(!item.isEmpty());const auto uploads=f.provider->uploads.load();
  f.checkEverything();f.operations->setAdoptFailureForTesting(true);
  const auto shared=f.share({{"items",QJsonArray{QJsonObject{{"historyId",item}}}},{"sensitiveText","report"}});QVERIFY2(!shared.error,qPrintable(shared.error.message));
  const auto id=shared.result["operationId"].toString();
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("failed"),60000);
  QCOMPARE(f.provider->uploads.load(),uploads);
  HistoryStore journal(f.operations->databasePath());const auto op=journal.operation(id);
  const auto entry=op.items.first().page.value("items").toArray().first().toObject();
  QVERIFY(entry.value("covered").toBool());QVERIFY(entry.value("path").toString().isEmpty());
  QVERIFY(entry.value("sha256").toString()!=journal.detail(item).value("sha256").toString());
  // Edit page, as the window builds it from page.inspect: the row has no copy left.
  const auto inspected=call([&](JsonReply r){f.pages->inspect(op.items.first().artifact.id,r);}).result["items"].toArray().first().toObject();
  const auto revision=call([&](JsonReply r){f.pages->draft("get",{},r);}).result["revision"].toDouble();
  const QJsonObject draft{{"rows",QJsonArray{QJsonObject{{"historyId",item},{"sha256",inspected.value("sha256").toString()},{"pageSource",op.items.first().artifact.id}}}},{"fromPage",op.items.first().artifact.id},{"editKind","edit"}};
  const auto row=call([&](JsonReply r){f.pages->draft("set",{{"draft",draft},{"revision",revision}},r);}).result["rows"].toArray().first().toObject();
  QVERIFY(!row.value("available").toBool());QCOMPARE(row.value("reason").toString(),QString("covered_lost"));
  // #2179 Sol D5: Edit page of the same page when the item has no History ID (as page.inspect gives an item it can't
  // name): the draft still loads, beside a row that keeps its History ID, and the covered row shows no copy left.
  QVERIFY(!inspected.value("sha256").toString().isEmpty());
  const QJsonObject unnamed{{"rows",QJsonArray{QJsonObject{{"historyId",""},{"sha256",inspected.value("sha256").toString()},{"pageSource",op.items.first().artifact.id}},QJsonObject{{"historyId",item}}}},{"fromPage",op.items.first().artifact.id},{"editKind","edit"}};
  const auto current=call([&](JsonReply r){f.pages->draft("get",{},r);}).result["revision"].toDouble();
  const auto loaded=call([&](JsonReply r){f.pages->draft("set",{{"draft",unnamed},{"revision",current}},r);});
  QVERIFY2(!loaded.error,qPrintable(loaded.error.message));
  const auto rows=loaded.result["rows"].toArray();QCOMPARE(rows.size(),2);
  QVERIFY(!rows.at(0).toObject().value("available").toBool());QCOMPARE(rows.at(0).toObject().value("reason").toString(),QString("covered_lost"));
  QVERIFY(rows.at(1).toObject().value("available").toBool());
 }
 // #2179 Sol CR-04: the check covered the item, but saving its covered copy failed. The item is recorded as covered
 // with no copy: the draft that comes back has it unavailable, saying why, and a later Share with the check turned off
 // never uploads the original in its place.
 void aCoverThatCantBeSavedNeverFallsBackToTheOriginal(){
  PageFixture f(page({"nothing"}));PUTGD_TRY_VERIFY(f.operations->ready());
  const auto path=f.dir.filePath("receipt.png");QVERIFY(page(card).save(path,"PNG"));
  const auto item=f.upload(path);QVERIFY(!item.isEmpty());const auto uploads=f.provider->uploads.load();
  QVERIFY(!call([&](JsonReply r){f.pages->addToDraft({item},r);}).error);
  f.checkEverything();f.operations->setStageFailureForTesting(true);
  const auto shared=f.share({{"fromDraft",true},{"sensitiveText","report"}});QVERIFY2(!shared.error,qPrintable(shared.error.message));
  const auto id=shared.result["operationId"].toString();
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("failed"),60000);
  QCOMPARE(f.provider->uploads.load(),uploads);f.operations->setStageFailureForTesting(false);
  PUTGD_TRY_VERIFY(!call([&](JsonReply r){f.pages->draft("get",{},r);}).result["draft"].toObject()["rows"].toArray().isEmpty());
  const auto answer=call([&](JsonReply r){f.pages->draft("get",{},r);}).result;const auto row=answer["rows"].toArray().first().toObject();
  QVERIFY(!row.value("available").toBool());QCOMPARE(row.value("reason").toString(),QString("covered_lost"));
  // Nothing in the answer leads to the original: no preview, and neither its file nor its preview's path.
  QVERIFY(!row.contains("previewPath"));
  {const auto text=QString::fromUtf8(QJsonDocument(answer).toJson(QJsonDocument::Compact));HistoryStore journal(f.operations->databasePath());
   const auto preview=journal.detail(item).value("previewPath").toString();QVERIFY(!preview.isEmpty());
   for(const auto& original:{f.artifactPath(item),preview,path})if(!original.isEmpty())QVERIFY2(!text.contains(original),qPrintable(original));}
  // The check turned off, then Share again: refused, naming why; nothing goes up.
  auto off=kinds({});off["enabled"]=false;f.check(off);
  const auto again=f.share({{"fromDraft",true}});
  QCOMPARE(again.error.code,QString("page_item_unavailable"));QCOMPARE(again.error.details.value("reason").toString(),QString("covered_lost"));
  QVERIFY2(again.error.message.contains("covered copy couldn't be saved"),qPrintable(again.error.message));
  PUTGD_COMPARE_STEADY(f.provider->uploads.load(),uploads,500);
 }
 void aSelectionUploadsEachFileCovered(){
  Fixture f(page({"nothing"}),true,false,everyKind);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto first=f.dir.filePath("receipt.png"),second=f.dir.filePath("notes.jpg");QVERIFY(page(card).save(first,"PNG"));QVERIFY(page(card).save(second,"JPG",95));
  const auto started=call([&](JsonReply r){f.operations->uploadFiles({first,second},{},{},r,"report");});QVERIFY2(!started.error,qPrintable(started.error.code));
  const auto id=started.result["operationId"].toString();
  PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("completed"),60000);
  QCOMPARE(f.provider->uploads.load(),2);QCOMPARE(f.inspect(id)["sensitive"].toObject()["covered"].toObject()["card"].toInt(),2);
  HistoryStore journal(f.operations->databasePath());const auto items=journal.operation(id).items;QCOMPARE(items.size(),2);
  for(const auto& item:items){QFile artifact(item.artifact.path);QVERIFY(artifact.open(QIODevice::ReadOnly));QVERIFY(blackShare(QImage::fromData(artifact.readAll()),digits(0))>0.7);}
  // The user's own files are untouched, and no covered copy is left behind.
  QVERIFY(blackShare(QImage(first),digits(0))<0.4);
  QVERIFY(QDir(f.dir.filePath("data/covered")).entryList(QDir::NoDotAndDotDot|QDir::AllEntries).isEmpty());
 }
 // #2364: With PaddleOCR selected, a missing model or an unsupported non-English
 // language pauses the upload as an incomplete check (reason=model_missing or
 // language_missing), never silently reporting clean and uploading unchecked.
 void paddleUnavailableAndNonEnglishNeverReportClean(){
  // Missing model -> incomplete check with reason=model_missing (the prompt says to download it,
  // not that recognition is unavailable), upload paused (0 uploads).
  {
   Fixture f(page(card));PUTGD_TRY_VERIFY(f.operations->ready());
   OcrModelService models(*f.settings,QStringLiteral("/bin/false"),{},f.dir.filePath("empty-models"));
   models.setOrtStatusForTesting(true,QStringLiteral("1.21.0"));
   f.operations->setOcrModelService(&models);
   auto doc=f.settings->document();auto prefs=doc["preferences"].toObject();
   prefs["textRecognitionEngine"]="paddle";doc["preferences"]=prefs;
   QVERIFY(f.settings->save(doc,f.settings->revision()));
   const auto id=f.start();QVERIFY(!id.isEmpty());
   QVERIFY(f.reaches(id,"sensitive_text_found"));
   const auto sensitive=f.inspect(id)["sensitive"].toObject();
   QVERIFY(!sensitive["complete"].toBool());
   QCOMPARE(sensitive["reason"].toString(),QString("model_missing"));
   QCOMPARE(f.provider->uploads.load(),0);
   QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"cancel",r);}).error);
   PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("cancelled"),20000);
  }
  // Uncovered language configured with installed PaddleOCR model -> incomplete check
  // with reason=language_missing, never clean. (Runs when PUTGD_PADDLE_MODEL_DIR is supplied.)
  const auto modelDir=qEnvironmentVariable("PUTGD_PADDLE_MODEL_DIR");
  if(!modelDir.isEmpty()){
   Fixture f(page(card),true,false,{},QJsonArray{"rus"});PUTGD_TRY_VERIFY(f.operations->ready());
   OcrModelService models(*f.settings,QStringLiteral("/bin/false"),{},modelDir);
   models.setOrtStatusForTesting(true,QStringLiteral("1.21.0"));
   f.operations->setOcrModelService(&models);
   auto doc=f.settings->document();auto prefs=doc["preferences"].toObject();
   prefs["textRecognitionEngine"]="paddle";doc["preferences"]=prefs;
   QVERIFY(f.settings->save(doc,f.settings->revision()));
   const auto id=f.start();QVERIFY(!id.isEmpty());
   QVERIFY(f.reaches(id,"sensitive_text_found"));
   const auto sensitive=f.inspect(id)["sensitive"].toObject();
   QVERIFY(!sensitive["complete"].toBool());
   QCOMPARE(sensitive["reason"].toString(),QString("language_missing"));
   QCOMPARE(f.provider->uploads.load(),0);
   QVERIFY(!call([&](JsonReply r){f.operations->decideSensitive(id,"cancel",r);}).error);
   PUTGD_TRY_COMPARE_WITH_TIMEOUT(f.inspect(id)["state"].toString(),QString("cancelled"),20000);
  }
 }
};
QTEST_MAIN(SensitiveCheckTest)
#include "test_sensitive_check.moc"
