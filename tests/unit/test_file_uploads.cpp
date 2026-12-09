#include "app/FileUploads.h"
#include "core/ArtifactStore.h"
#include "core/ByteSize.h"
#include "app/UploadClient.h"
#include "app/HistoryService.h"
#include "app/LocalServer.h"
#include "core/Log.h"
#include "encrypt/EncryptPage.h"
#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include "core/HistoryStore.h"
#include <QUuid>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <atomic>
#include <optional>
#include <thread>
#include <fcntl.h>
#include <unistd.h>
using namespace putgd;
// "Upload with put.gd" from a file manager (#1105): the checks upload.files
// runs before an operation exists, its stored route, and the --upload client's
// pure parts (cgroup leaf, library path, URI resolution and gio parsing).
namespace {
QJsonObject wait(std::function<void(JsonReply)> start,Error* error=nullptr) {
 bool done=false;QJsonObject value;
 start([&](Error e,QJsonObject result){if(error)*error=e;value=result;done=true;});
 if(!putgd::test::waitFor([&]{return done;},20000))qWarning("timed out");
 return value;
}
QJsonObject profile(const QString& id){return {{"id",id},{"label","Synthetic "+id},{"provider","opaque"},{"settings",QJsonObject{{"workspace","fixture-workspace"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};}
Settings settingsWith(const QJsonArray& profiles,const QJsonObject& captureDefaults={},const QJsonObject& preferences={}){
 auto document=test::configuration(QDir::tempPath());document["profiles"]=profiles;
 auto actions=document["actions"].toObject();for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["profileId"]=profiles.isEmpty()?QJsonValue(QJsonValue::Null):profiles.first().toObject()["id"];actions[name]=action;}document["actions"]=actions;
 if(!captureDefaults.isEmpty())document["captureDefaults"]=captureDefaults;
 auto prefs=document["preferences"].toObject();for(auto it=preferences.begin();it!=preferences.end();++it)prefs[it.key()]=it.value();document["preferences"]=prefs;
 return Settings::fromValidated(document);
}
QString write(const QString& path,const QByteArray& bytes){QDir().mkpath(QFileInfo(path).absolutePath());QFile file(path);if(!file.open(QIODevice::WriteOnly))return {};file.write(bytes);return path;}
// A destination with file rules of its own (as Catbox and Litterbox have), for the shared destination check.
// Nothing is ever uploaded through it here.
class RulesProvider final:public StorageProvider {
public:
 ProviderCapabilities rules;bool privateUploads=false,encryptable=false;
 ProviderCapabilities capabilities(const Destination&) const override {auto c=rules;c.privateUploads=privateUploads;if(encryptable)c.encryptUnavailable.clear();return c;}
 QString serializationKey(const Destination&,const QJsonObject&,const QString& candidate) const override {return candidate;}
 Error validateSettings(const QJsonObject& s) const override {return s.value("broken").toBool()?Error{"config_invalid","Broken on purpose",{}}:Error{};}
 void checkName(const Destination&,const QString&,std::function<void(NameCheck)> cb,std::shared_ptr<std::atomic_bool>) override {cb({"inconclusive",{},{},{"unsupported","Not here",{}}});}
 void upload(const UploadRequest&,std::function<void(UploadResult)> cb) override {cb({"failed",{},{"unsupported","Not here",{}}});}
 void stat(const StorageReceipt& r,std::function<void(StatResult)> cb) override {cb({"unknown",r,{}});}
 void reconcile(const UploadRequest&,std::function<void(StatResult)> cb) override {cb({"unknown",{},{}});}
 void remove(const DeleteRequest&,DurableCheckpoint,std::function<void(DeleteResult)> cb) override {cb({"failed",{},{}});}
};
std::shared_ptr<RulesProvider> rulesProvider(qint64 maximum,const QStringList& refused={},const QMap<QString,qint64>& typed={}){
 auto provider=std::make_shared<RulesProvider>();provider->rules.maximumObjectBytes=maximum;provider->rules.refusedTypes=refused;provider->rules.typeMaximumBytes=typed;return provider;
}
QJsonObject rulesProfile(const QString& id,const QString& provider,const QString& label,bool broken=false){
 return {{"id",id},{"label",label},{"provider",provider},{"settings",broken?QJsonObject{{"broken",true}}:QJsonObject{}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
}
}
class FileUploadsContract final:public QObject {
 Q_OBJECT
 QTemporaryDir dir_;
 std::shared_ptr<test::OpaqueProvider> provider_=std::make_shared<test::OpaqueProvider>();
 std::unique_ptr<ProviderRegistry> registry_;std::unique_ptr<SettingsService> settings_;std::unique_ptr<test::Source> source_;
 std::unique_ptr<OperationService> operations_;
 QString files(const QString& name) const {return dir_.filePath("files/"+name);}
 void patch(const QJsonObject& value){
  auto document=settings_->document();for(auto it=value.begin();it!=value.end();++it)document[it.key()]=it.value();
  QVERIFY(settings_->save(document,settings_->revision()));
 }
 QJsonObject finished(const QString& id){
  QJsonObject operation;
  putgd::test::waitFor([&]{operation=wait([&](JsonReply reply){operations_->inspect(id,std::move(reply));});return !Operation::activeState(operation["state"].toString());},30000);
  return operation;
 }
 // Finished and no longer holding its slot: what operation.retry needs (a settling one answers operation_settling).
 QJsonObject settled(const QString& id){
  QJsonObject operation;
  putgd::test::waitFor([&]{operation=wait([&](JsonReply reply){operations_->inspect(id,std::move(reply));});return !Operation::activeState(operation["state"].toString())&&!operation["settling"].toBool();},30000);
  return operation;
 }
private slots:
 // Sizes are KB, MB and GB with 1024 math, never a raw byte count or Qt's "kB" (#2028).
 // #2405: an encrypted upload is checked by what it sends. An unknown size (a recording before its export) checks
 // only the page's type; a size that is only a bound (a folder before it is zipped) is refused only when every form
 // it could take is, so a destination that refuses .bin still takes a folder that may zip under the inline limit.
 void encryptedChecksFollowWhatIsKnownAboutTheSize(){
  FileUploads::Policy policy;policy.encrypt=true;policy.encryptInlineBytes=1024*1024;
  ProviderCapabilities caps;caps.maximumObjectBytes=10*1024;
  // Unknown: no size limit applies yet, whatever it is.
  QVERIFY(!FileUploads::fileProblem(caps,{"recording.webm",-1},"Tiny",policy));
  caps.refusedTypes={"html"};
  auto problem=FileUploads::fileProblem(caps,{"recording.webm",-1},"Tiny",policy);
  QCOMPARE(problem.code,QString("destination_type_unsupported"));QCOMPARE(problem.message,QString("Tiny doesn't accept .html files, and encrypted, this file uploads as a .html page."));
  // A bound over the inline limit, where a page and data file would be refused for .bin but a page alone would fit.
  ProviderCapabilities noBin;noBin.refusedTypes={"bin"};
  QCOMPARE(FileUploads::fileProblem(noBin,{"folder.zip",2*1024*1024},"No bin",policy).code,QString("destination_type_unsupported"));
  QVERIFY(!FileUploads::fileProblem(noBin,{"folder.zip",2*1024*1024},"No bin",policy,true));
  // A bound refused in each form it could take: the data file's limit and the inline page's both.
  ProviderCapabilities small;small.maximumObjectBytes=encrypt::encryptedSize(0,true).page+16;
  problem=FileUploads::fileProblem(small,{"folder.zip",2*1024*1024},"Small",policy,true);
  QCOMPARE(problem.code,QString("destination_object_too_large"));
  QVERIFY2(problem.message.startsWith("Encrypted, this file's data uploads beside its page as a file of up to "),qPrintable(problem.message));
  // An exact size says the page's size, and a bound says "up to".
  ProviderCapabilities typed;typed.typeMaximumBytes={{"html",2048}};
  const auto typedMessage=FileUploads::fileProblem(typed,{"notes.txt",10},"Typed",policy).message;
  QCOMPARE(typedMessage,QStringLiteral("Encrypted, this file uploads as a page of up to %1. Typed accepts .html files up to %2.").arg(ByteSize::fileSummary(encrypt::encryptedSize(10,false).page),ByteSize::fileSummary(2048)));
  QCOMPARE(FileUploads::encryptedFileProblem(typed,FileUploads::EncryptedPart::Page,4096,"Typed").message,QStringLiteral("Encrypted, this file uploads as a %1 page. Typed accepts .html files up to %2.").arg(ByteSize::fileSummary(4096),ByteSize::fileSummary(2048)));
  // An image-only host takes the image, never its page.
  ProviderCapabilities images;images.acceptedTypes={"png","jpg"};
  QVERIFY(!FileUploads::fileProblem(images,{"shot.png",10},"Images",FileUploads::Policy{}));
  QCOMPARE(FileUploads::fileProblem(images,{"shot.png",10},"Images",policy).code,QString("destination_type_unsupported"));
 }
 void sizesAreKilobytesNotBytes(){
  QCOMPARE(ByteSize::fileSummary(0),QString("0 KB"));QCOMPARE(ByteSize::fileSummary(7),QString("<0.1 KB"));QCOMPARE(ByteSize::fileSummary(512),QString("0.5 KB"));
  QCOMPARE(ByteSize::fileSummary(1536),QString("1.5 KB"));QCOMPARE(ByteSize::fileSummary(20*1024),QString("20 KB"));QCOMPARE(ByteSize::fileSummary(3*1024*1024),QString("3 MB"));
  QCOMPARE(ByteSize::fileSummary(102),QString("<0.1 KB"));QCOMPARE(ByteSize::fileSummary(1023),QString("1.0 KB"));
  for(const auto& locale:{QLocale::c(),QLocale(QLocale::French,QLocale::France)}){
   QCOMPARE(ByteSize::localized(0,1,locale),QString("0 KB"));QCOMPARE(ByteSize::localized(7,1,locale),QString("<0.1 KB"));
   QCOMPARE(ByteSize::localized(512,1,locale),locale.toString(0.5,'f',1)+" KB");QCOMPARE(ByteSize::localized(1023,1,locale),locale.toString(1.0,'f',1)+" KB");
   QCOMPARE(ByteSize::localized(1536,1,locale),locale.toString(1.5,'f',1)+" KB");QCOMPARE(ByteSize::localized(5*1024*1024,1,locale),locale.toString(5.0,'f',1)+" MB");}
  QCOMPARE(ByteSize::admissionLimit(0),QString("0 MB"));QCOMPARE(ByteSize::localized(qint64(1)<<50,1,QLocale::c()),QString("1.0 PB"));QCOMPARE(ByteSize::localized(qint64(1)<<60,1,QLocale::c()),QString("1.0 EB"));
 }
 void initTestCase() {
  QVERIFY(dir_.isValid());logging::open(dir_.filePath("state/logs"));
  registry_=std::make_unique<ProviderRegistry>();registry_->add("opaque",provider_);
  auto* registry=registry_.get();
  settings_=std::make_unique<SettingsService>(dir_.filePath("config.json"),[registry](const auto& id,const auto& value){return registry->validate(id,value);});
  QVERIFY(settings_->save(test::configuration(dir_.path()),{}));
  source_=std::make_unique<test::Source>();source_->payload=test::textPayload();
  operations_=std::make_unique<OperationService>(dir_.filePath("data"),*settings_,*registry_,*source_);PUTGD_TRY_VERIFY(operations_->ready());
  operations_->setInstallation("system");
 }
 void cleanupTestCase() {operations_->shutdown();logging::close();}

 // Routing: requested profile, else a capture default with a profile, else the only destination.
 void routeResolution() {
  const auto two=QJsonArray{profile("a"),profile("b")};
  auto route=FileUploads::resolve(settingsWith(two,{{"destination","upload"},{"profileId","b"},{"publicationMode","private"}}));
  QVERIFY(!route.error);QCOMPARE(route.profileId,QString("b"));QCOMPARE(route.publicationMode,QString("private"));
  route=FileUploads::resolve(settingsWith(two,{{"destination","upload"},{"profileId","b"},{"publicationMode","share"}}),"a");
  QCOMPARE(route.profileId,QString("a"));QCOMPARE(route.publicationMode,QString("share"));
  QCOMPARE(FileUploads::resolve(settingsWith(two),"missing").error.code,QString("profile_not_found"));
  // A capture default with a null profile, or a local one, does not choose.
  QCOMPARE(FileUploads::resolve(settingsWith(two,{{"destination","upload"},{"profileId",QJsonValue::Null},{"publicationMode","default"}})).error.code,QString("destination_required"));
  QCOMPARE(FileUploads::resolve(settingsWith(two,{{"destination","local"},{"profileId","a"},{"publicationMode","default"}})).error.code,QString("destination_required"));
  route=FileUploads::resolve(settingsWith(QJsonArray{profile("only")},{{"destination","local"},{"profileId",QJsonValue::Null},{"publicationMode","default"}}));
  QVERIFY(!route.error);QCOMPARE(route.profileId,QString("only"));
  QCOMPARE(FileUploads::resolve(settingsWith({})).error.code,QString("destination_required"));
  // The operation's own settings carry the route and still validate.
  const auto document=FileUploads::routedDocument(settingsWith(two),{{},"b","private"});
  QVERIFY(!Settings::validate(document,[](const QString&,const QJsonObject&){return Error{};}));
  QCOMPARE(document["captureDefaults"]["profileId"].toString(),QString("b"));QCOMPARE(document["captureDefaults"]["publicationMode"].toString(),QString("private"));
 }
 void installationIdentity() {
  QVERIFY(!FileUploads::matchInstallation("system","system"));
  const auto error=FileUploads::matchInstallation("appimage","system");
  QCOMPARE(error.code,QString("installation_mismatch"));QVERIFY(error.message.contains("installed package"));
 }
 // Every bad item is named; nothing is accepted when any is bad.
 void selectionNamesEveryBadFile() {
  const auto settings=settingsWith(QJsonArray{profile("a")});
  const auto good=write(files("good.txt"),"content"),empty=write(files("empty.txt"),{}),newline=write(files("bad\nname.txt"),"x");
  auto selection=FileUploads::select({good},settings,"files",0,-1);
  QVERIFY(!selection.error);QCOMPARE(selection.files,QStringList{good});QCOMPARE(selection.origins,QStringList{good});
  selection=FileUploads::select({good,empty,newline,files("missing.txt"),"relative.txt"},settings,"files",0,-1);
  QCOMPARE(selection.error.code,QString("files_rejected"));QVERIFY(selection.files.isEmpty());
  const auto bad=selection.error.details["files"].toArray();QCOMPARE(bad.size(),4);
  QVERIFY(selection.error.message.contains("empty.txt"));QVERIFY(selection.error.message.contains("missing.txt"));
  // Sizes: the destination's largest object, the file limit, the batch limit and the disk.
  selection=FileUploads::select({good},settings,"files",3,-1);QCOMPARE(selection.error.code,QString("destination_object_too_large"));
  // #2428: one file too large while others fit: the rest upload and it is named as left out.
  const auto small=write(files("small.txt"),"ab");
  selection=FileUploads::select({good,small},settings,"files",3,-1);
  QVERIFY2(!selection.error,qPrintable(selection.error.message));QCOMPARE(selection.files,QStringList{small});
  QCOMPARE(selection.skipped.size(),1);QCOMPARE(selection.skipped.first().toObject()["path"].toString(),good);
  QCOMPARE(selection.skipped.first().toObject()["code"].toString(),QString("destination_object_too_large"));
  QCOMPARE(selection.skipped.first().toObject()["maximumObjectBytes"].toDouble(),3.0);
  // ...but any whole-request problem still refuses everything, the large file named with it.
  selection=FileUploads::select({good,small,files("missing.txt")},settings,"files",3,-1);
  QCOMPARE(selection.error.code,QString("files_rejected"));QVERIFY(selection.files.isEmpty());QVERIFY(selection.skipped.isEmpty());
  QCOMPARE(selection.error.details["files"].toArray().size(),2);
  // Files in a batch counts every selected file, left out or not, whatever their order (Sol S3).
  {auto one=settings;one.limits.maxFiles=1;
   // A folder zipped counts as one file too.
   QVERIFY(QDir().mkpath(files("counted")));write(files("counted")+"/inside.txt","twelve bytes");
   QVERIFY(FileUploads::select({small,files("counted")},one,"files",3,-1).error);
   for(const auto& order:{QStringList{good,small},QStringList{small,good}}){const auto refused=FileUploads::select(order,one,"files",3,-1);QVERIFY(refused.error);QVERIFY(refused.files.isEmpty());QVERIFY(refused.skipped.isEmpty());}}
  // Files left out at two steps of one request are named together, against what it named (Sol S4).
  {QJsonObject request;QString note=QStringLiteral("Earlier note.");
   FileUploads::markLeftOut(request,note,settings,"a",QJsonArray{QJsonObject{{"name","a.png"},{"code","destination_object_too_large"},{"bytes",30.0},{"maximumObjectBytes",20.0}}},5);
   FileUploads::markLeftOut(request,note,settings,"a",QJsonArray{QJsonObject{{"path","/x/b.png"},{"code","input_excessive"},{"bytes",40.0},{"maximumObjectBytes",20.0}}},4);
   QCOMPARE(request["skipped"].toArray().size(),2);QCOMPARE(request["selected"].toInt(),5);
   QVERIFY2(request["leftOut"].toString().startsWith("2 of these 5 files are too large to upload (a.png and b.png)"),qPrintable(request["leftOut"].toString()));
   QCOMPARE(note,QStringLiteral("Earlier note. ")+request["leftOut"].toString());}
  // A size refusal by the linked destination (Other uploads) is the link's own rule: the request doesn't start.
  FileRule linked;linked.check=[&](const QString& name,qint64){return name=="good.txt"?Error{"destination_object_too_large","too large for Files",{{"followed",true},{"maximumObjectBytes",3.0}}}:Error{};};
  selection=FileUploads::select({good,small},settings,"files",linked,-1);
  QCOMPARE(selection.error.code,QString("destination_object_too_large"));QVERIFY(selection.skipped.isEmpty());
  selection=FileUploads::select({good},settings,"files",0,2);QCOMPARE(selection.error.code,QString("disk_space_insufficient"));
  // Out of room only because of the reserve: the message says so, in true sizes.
  ArtifactStore::DiskBudget disk;disk.freeBytes=700*1024*1024;disk.reserveBytes=1024*1024*1024;
  selection=FileUploads::select({good},settings,"files",0,disk);QCOMPARE(selection.error.code,QString("disk_space_insufficient"));
  const auto needs=QFileInfo(good).size();QVERIFY(needs<1024);
  QCOMPARE(selection.error.message,QStringLiteral("Not enough free disk space. This upload needs %1. The disk with put.gd's data folder has 700 MB free, and put.gd reserves 1 GB for the system. Free up at least 325 MB and try again.").arg(ByteSize::fileSummary(needs)));
  // Bytes other uploads hold aren't the system's, and the advice rounds up, so it is always enough.
  disk.reservedBytes=20*1024*1024;
  selection=FileUploads::select({good},settings,"files",0,disk);
  QCOMPARE(selection.error.message,QStringLiteral("Not enough free disk space. This upload needs %1. The disk with put.gd's data folder has 700 MB free, and put.gd reserves 1 GB for the system and 20 MB for uploads in progress. Free up at least 345 MB and try again.").arg(ByteSize::fileSummary(needs)));
  QCOMPARE(selection.error.details["requiredBytes"].toInteger(),needs);QCOMPARE(selection.error.details["availableBytes"].toInteger(),0LL);
  // Spaces, quotes, Unicode and a leading '-' upload.
  for(const auto& name:{QStringLiteral("a b.txt"),QStringLiteral("it's \"q\".txt"),QStringLiteral("é ü.txt"),QStringLiteral("-rf.txt"),QStringLiteral("${USER}.txt")}){
   const auto path=write(files(name),"x");QVERIFY(!FileUploads::select({path},settings,"files",0,-1).error);
  }
 }
 void foldersFollowTheSetting() {
  const auto root=dir_.filePath("tree/Photos");
  write(root+"/a.jpg","a");write(root+"/nested/b.jpg","bb");write(root+"/.hidden","h");QDir().mkpath(root+"/empty");
  QFile::link(root+"/a.jpg",root+"/link.jpg");
  auto selection=FileUploads::select({root},settingsWith(QJsonArray{profile("a")},{},{{"fileManagerFolders","files"}}),"files",0,-1);
  QVERIFY2(!selection.error,qPrintable(selection.error.message));
  QCOMPARE(selection.files.size(),3); // the symlink is skipped
  for(const auto& origin:selection.origins)QCOMPARE(origin,root);
  QVERIFY(!selection.zipFolders);
  selection=FileUploads::select({root},settingsWith(QJsonArray{profile("a")}),"files",0,-1);
  QVERIFY2(!selection.error,qPrintable(selection.error.message));QVERIFY(selection.zipFolders);QCOMPARE(selection.files,QStringList{root});
  QVERIFY(selection.diskBytes>=selection.sourceBytes);
  // A backslash can't go into a zip portably: refused by name, like files mode's naming policy.
  const auto odd=dir_.filePath("tree/Odd");write(odd+"/a\\b.txt","x");
  selection=FileUploads::select({odd},settingsWith(QJsonArray{profile("a")}),"files",0,-1);
  QCOMPARE(selection.error.code,QString("files_rejected"));QVERIFY(selection.error.message.contains("backslash"));
  // Names that are not UTF-8 can't keep their name in a zip, and could collide.
  const auto latin=dir_.filePath("tree/Latin");QDir().mkpath(latin);
  {const auto name=QFile::encodeName(latin)+"/a\xff.txt";const int fd=::open(name.constData(),O_WRONLY|O_CREAT|O_TRUNC,0600);QVERIFY(fd>=0);QCOMPARE(::write(fd,"x",1),ssize_t(1));::close(fd);}
  selection=FileUploads::select({latin},settingsWith(QJsonArray{profile("a")}),"files",0,-1);
  QCOMPARE(selection.error.code,QString("files_rejected"));QVERIFY(selection.error.message.contains("UTF-8"));
  // A valid name may start with U+FEFF, which a QString round trip would drop.
  const auto bom=dir_.filePath(QStringLiteral("tree/\uFEFFphotos"));write(bom+"/a.jpg","a");
  QVERIFY2(!FileUploads::select({bom},settingsWith(QJsonArray{profile("a")}),"files",0,-1).error,"a U+FEFF folder name is valid UTF-8");
  // Over the file limit in files mode: the folder is named.
  auto document=settingsWith(QJsonArray{profile("a")},{},{{"fileManagerFolders","files"}}).document;auto limits=document["limits"].toObject();limits["maxFiles"]=2;document["limits"]=limits;
  selection=FileUploads::select({root},Settings::fromValidated(document),"files",0,-1);
  QCOMPARE(selection.error.code,QString("input_excessive"));QVERIFY(selection.error.message.contains("Photos"));
 }

 // The session method end to end: an operation that uploads, links and copies like a capture.
 void uploadsThroughTheStoredRoute() {
  const auto a=write(files("route-a.txt"),"alpha"),b=write(files("route-b.txt"),"beta");
  Error error;const auto accepted=wait([&](JsonReply reply){operations_->uploadFiles({a,b},{},"system",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  const auto operation=finished(accepted["operationId"].toString());
  QCOMPARE(operation["state"].toString(),QString("completed"));QCOMPARE(operation["action"].toString(),QString(OperationService::fileManagerAction));
  QCOMPARE(operation["items"].toArray().size(),2);
  for(const auto& item:operation["items"].toArray())QCOMPARE(item.toObject()["uploadStatus"].toString(),QString("uploaded"));
  QCOMPARE(operation["destination"]["profileId"].toString(),QString("test"));
 }
 // #2479: a file-manager upload keeps its own name, so its name is checked even where a capture's isn't.
 void fileManagerUploadsStillCheckTheirName() {
  provider_->absentReferences=true;const auto restore=qScopeGuard([&]{provider_->absentReferences=false;});
  const int before=provider_->checks.load();
  const auto a=write(files("checked-name.png"),"png bytes");
  Error error;const auto accepted=wait([&](JsonReply reply){operations_->uploadFiles({a},{},"system",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  QCOMPARE(finished(accepted["operationId"].toString())["state"].toString(),QString("completed"));
  QCOMPARE(provider_->checks.load(),before+1);
 }
 void refusalsComeBeforeAnyOperation() {
  const auto a=write(files("refused.txt"),"x");
  Error error;wait([&](JsonReply reply){operations_->uploadFiles({a},{},"appimage",std::move(reply));},&error);
  QCOMPARE(error.code,QString("installation_mismatch"));
  wait([&](JsonReply reply){operations_->uploadFiles({a,files("gone.txt")},{},"system",std::move(reply));},&error);
  QCOMPARE(error.code,QString("files_rejected"));
  wait([&](JsonReply reply){operations_->uploadFiles({a},"nope","system",std::move(reply));},&error);
  QCOMPARE(error.code,QString("profile_not_found"));
  // No destination: refused, Settings opens, nothing saved locally.
  auto document=settings_->document();const auto saved=document;
  auto actions=document["actions"].toObject();for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["profileId"]=QJsonValue::Null;action["destination"]="local";actions[name]=action;}
  document["actions"]=actions;document["profiles"]=QJsonArray{};QVERIFY(settings_->save(document,settings_->revision()));
  QSignalSpy opened(operations_.get(),&OperationService::destinationRequired);
  wait([&](JsonReply reply){operations_->uploadFiles({a},{},"system",std::move(reply));},&error);
  QCOMPARE(error.code,QString("destination_required"));QCOMPARE(opened.size(),1);
  QVERIFY(settings_->save(saved,settings_->revision()));
 }

 // The shared destination check: a refused type, a file over the limit, a lower limit for one type, and the
 // saved destinations that would take the file instead, as encryption and private sharing allow.
 void destinationCheckNamesSizeLimitAndAlternatives() {
  constexpr qint64 mib=1024*1024;
  ProviderRegistry registry;
  auto boxes=rulesProvider(200*mib,{"exe","doc*"},{{"gif",20*mib}}),litter=rulesProvider(1024*mib,{"exe","doc*"}),plain=rulesProvider(0);
  // Like S3 with public links: it can encrypt, as a page alone or with a data file beside it.
  plain->privateUploads=true;plain->encryptable=true;plain->rules.encryptSplit=true;
  registry.add("boxes",boxes);registry.add("litter",litter);registry.add("plain",plain);
  const auto settings=settingsWith(QJsonArray{rulesProfile("cat","boxes","Catbox"),rulesProfile("lit","litter","Litterbox"),rulesProfile("s3","plain","Backup S3"),rulesProfile("bad","plain","Broken",true),rulesProfile("gone","missing","Missing provider")});
  const FileUploads::Policy policy;
  const auto ids=[](const QList<FileUploads::Candidate>& list){QStringList out;for(const auto& c:list)out.append(c.profileId);return out;};
  // Over the limit: the size and the limit, and every usable destination that takes it.
  auto fit=FileUploads::fit(settings,registry,"cat",policy,{{"clip.mp4",300*mib}});
  QCOMPARE(fit.problem.code,QString("destination_object_too_large"));
  QCOMPARE(fit.problem.message,QString("This file is 300 MB. Catbox accepts files up to 200 MB."));
  QCOMPARE(ids(fit.alternatives),(QStringList{"lit","s3"}));
  auto said=FileUploads::withAlternatives(fit.problem,fit.alternatives);
  QCOMPARE(said.message,QString("This file is 300 MB. Catbox accepts files up to 200 MB. You can upload it to Litterbox or Backup S3 instead."));
  QCOMPARE(said.details["alternatives"].toArray().size(),2);QCOMPARE(said.details["alternatives"].toArray()[0].toObject()["profileId"].toString(),QString("lit"));
  QCOMPARE(said.details["maximumObjectBytes"].toDouble(),double(200*mib));
  // A type with its own lower limit says so.
  fit=FileUploads::fit(settings,registry,"cat",policy,{{"loop.gif",25*mib}});
  QVERIFY2(fit.problem.message.contains("Catbox accepts .gif files up to 20 MB."),qPrintable(fit.problem.message));QCOMPARE(ids(fit.alternatives),(QStringList{"lit","s3"}));
  QVERIFY(!FileUploads::fit(settings,registry,"cat",policy,{{"loop.gif",19*mib}}).problem);
  // A refused type: only a destination that takes it, and no "choose another" once one is named.
  fit=FileUploads::fit(settings,registry,"cat",policy,{{"setup.EXE",1024}});
  QCOMPARE(fit.problem.code,QString("destination_type_unsupported"));QCOMPARE(ids(fit.alternatives),QStringList{"s3"});
  said=FileUploads::withAlternatives(fit.problem,fit.alternatives);
  QCOMPARE(said.message,QString("Catbox doesn't accept .exe files. You can upload it to Backup S3 instead."));
  // Too large for every host with a limit.
  QCOMPARE(ids(FileUploads::fit(settings,registry,"cat",policy,{{"long.mp4",2048*mib}}).alternatives),QStringList{"s3"});
  // Every file of a batch must fit an alternative.
  QCOMPARE(ids(FileUploads::fit(settings,registry,"cat",policy,{{"a.mp4",300*mib},{"b.docx",10}}).alternatives),QStringList{"s3"});
  // Encrypted: only a destination that can encrypt and passed its check; none leaves the message as it was.
  FileUploads::Policy encrypted;encrypted.encrypt=true;encrypted.encryptReady=[](const QString& id,const QJsonObject&){return id=="s3";};
  QCOMPARE(ids(FileUploads::fit(settings,registry,"cat",encrypted,{{"clip.mp4",300*mib}}).alternatives),QStringList{"s3"});
  encrypted.encryptReady=[](const QString&,const QJsonObject&){return false;};
  fit=FileUploads::fit(settings,registry,"cat",encrypted,{{"clip.mp4",300*mib}});
  QVERIFY(fit.alternatives.isEmpty());
  said=FileUploads::withAlternatives(fit.problem,fit.alternatives);
  QCOMPARE(said.message,fit.problem.message);QVERIFY(!said.details.contains("alternatives"));
  // A private route: only destinations that upload privately.
  FileUploads::Policy privately;privately.publicationMode="private";
  QCOMPARE(ids(FileUploads::fit(settings,registry,"cat",privately,{{"clip.mp4",300*mib}}).alternatives),QStringList{"s3"});
  // The one list every surface asks: with no file, every usable destination; with files, those that take them all.
  QCOMPARE(ids(FileUploads::eligibleDestinations(settings,registry,policy,{},"cat")),(QStringList{"lit","s3"}));
  QCOMPARE(ids(FileUploads::eligibleDestinations(settings,registry,policy,{{"clip.mp4",300*mib}})),(QStringList{"lit","s3"}));
  QCOMPARE(ids(FileUploads::eligibleDestinations(settings,registry,policy,{{"clip.mp4",100*mib}})),(QStringList{"cat","lit","s3"}));
  // A file that fits has neither a problem nor alternatives.
  fit=FileUploads::fit(settings,registry,"cat",policy,{{"clip.mp4",100*mib}});QVERIFY(!fit.problem);QVERIFY(fit.alternatives.isEmpty());
  // Past three names the message stays short.
  auto many=QList<FileUploads::Candidate>{{"a","A",{}},{"b","B",{}},{"c","C",{}},{"d","D",{}}};
  QVERIFY(FileUploads::withAlternatives({"destination_object_too_large","Too big.",{}},many).message.endsWith("You can upload it to A, B, C or another saved destination instead."));
  // The review and the editor get each destination's rules in the capabilities' own field names.
  const auto described=FileUploads::describe(settings,registry,*FileUploads::candidate(settings,registry,policy,"cat"),"default");
  const auto rules=described["fileRules"].toObject();
  QCOMPARE(rules["maximumObjectBytes"].toDouble(),double(200*mib));QCOMPARE(rules["refusedTypes"].toArray(),(QJsonArray{"exe","doc*"}));
  QCOMPARE(rules["typeMaximumBytes"].toObject()["gif"].toDouble(),double(20*mib));
  QCOMPARE(described["label"].toString(),QString("Catbox"));QVERIFY(described["summary"].toString().startsWith("Upload to Catbox"));
  // A destination whose settings don't validate, or whose provider is missing, is never offered.
  QVERIFY(!FileUploads::candidate(settings,registry,policy,"bad"));QVERIFY(!FileUploads::candidate(settings,registry,policy,"gone"));
  // upload.files' selection asks the same check of every file.
  const auto exe=write(files("tool.exe"),"MZ");
  FileRule rule;rule.check=[&](const QString& name,qint64 bytes){return boxes->capabilities({}).fileProblem(name,bytes,"Catbox");};
  const auto selection=FileUploads::select({exe},settings,"files",rule,-1);
  QCOMPARE(selection.error.code,QString("destination_type_unsupported"));QVERIFY2(selection.error.message.contains("tool.exe: Catbox doesn't accept .exe files."),qPrintable(selection.error.message));
 }
 // upload.files and a capture's upload say the destination's limit, and the saved destination that takes the file.
 void refusalsNameADestinationThatTakesTheFile() {
  auto roomy=rulesProvider(0);registry_->add("roomy",roomy);
  const auto saved=settings_->document();
  auto document=saved;auto profiles=document["profiles"].toArray();profiles.append(rulesProfile("roomy","roomy","Roomy"));document["profiles"]=profiles;
  QVERIFY(settings_->save(document,settings_->revision()));
  provider_->maximumObjectBytes=3;const int uploadsBefore=provider_->uploads.load();
  const auto restore=qScopeGuard([&]{provider_->maximumObjectBytes=0;settings_->save(saved,settings_->revision());});
  const auto big=write(files("big.txt"),"twelve bytes");
  Error error;wait([&](JsonReply reply){operations_->uploadFiles({big},"test","system",std::move(reply));},&error);
  QCOMPARE(error.code,QString("destination_object_too_large"));
  QVERIFY2(error.message.contains("Synthetic opaque provider accepts files up to")&&error.message.endsWith("You can upload it to Roomy instead."),qPrintable(error.message));
  QCOMPARE(error.details["alternatives"].toArray().first().toObject()["profileId"].toString(),QString("roomy"));
  // A capture is checked by the artifact store before anything is copied: History says the same.
  const auto accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  const auto operation=finished(accepted["operationId"].toString());
  QCOMPARE(operation["state"].toString(),QString("failed"));
  const auto refused=operation["error"].toObject();
  QCOMPARE(refused["code"].toString(),QString("destination_object_too_large"));
  QVERIFY2(refused["message"].toString().startsWith("This file is ")&&refused["message"].toString().endsWith("You can upload it to Roomy instead."),qPrintable(refused["message"].toString()));
  QCOMPARE(refused["details"].toObject()["alternatives"].toArray().first().toObject()["label"].toString(),QString("Roomy"));
  QCOMPARE(provider_->uploads.load(),uploadsBefore);
  // A folder is checked by its zip's upper bound, and only destinations that take that zip are offered: not one that
  // refuses .zip files, listed first.
  auto noZip=rulesProvider(0,{"zip"});registry_->add("nozip",noZip);
  document=settings_->document();profiles=document["profiles"].toArray();profiles.insert(1,rulesProfile("nozip","nozip","No zip"));document["profiles"]=profiles;
  QVERIFY(settings_->save(document,settings_->revision()));
  const auto folder=files("folder");write(folder+"/inside.txt","twelve bytes");
  wait([&](JsonReply reply){operations_->uploadFiles({folder},"test","system",std::move(reply));},&error);
  QCOMPARE(error.code,QString("destination_object_too_large"));
  QVERIFY2(error.message.endsWith("You can upload it to Roomy instead."),qPrintable(error.message));
  QVERIFY(!error.message.contains("No zip"));
  // #2428: with a file beside it that fits, that file uploads and the folder is left out.
  const auto small=write(files("small.txt"),"x");
  const auto partial=wait([&](JsonReply reply){operations_->uploadFiles({folder,small},"test","system",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  // Agents get what was left out with its reason; the notice and History name it once.
  QCOMPARE(partial["skipped"].toArray().size(),1);QCOMPARE(partial["skipped"].toArray().first().toObject().value("path").toString(),folder);
  QCOMPARE(partial["skipped"].toArray().first().toObject().value("code").toString(),QString("destination_object_too_large"));
  const auto uploaded=finished(partial["operationId"].toString());
  QCOMPARE(uploaded["state"].toString(),QString("completed"));QCOMPARE(uploaded["items"].toArray().size(),1);
  QCOMPARE(uploaded["request"].toObject().value("selected").toInt(),2);
  QVERIFY2(uploaded["request"].toObject().value("leftOut").toString().startsWith("folder is ")&&uploaded["request"].toObject().value("leftOut").toString().endsWith(", so it wasn't sent."),qPrintable(uploaded["request"].toObject().value("leftOut").toString()));
  QVERIFY(uploaded["note"].toString().contains(uploaded["request"].toObject().value("leftOut").toString()));
 }
 // #2429/#2430: what the input refused before anything was sent is not a failure, and leaves a "Didn't start" row.
 void inputRefusalsAreNotFailures() {
  Error error;
  const auto gone=files("gone.txt");
  wait([&](JsonReply reply){operations_->uploadFiles({gone},"test","system",std::move(reply));},&error);
  QVERIFY(isRuleRefusal(error));QVERIFY(!otherUploadsFixes(error.details));
  QCOMPARE(error.message,QString("gone.txt was moved or deleted. Select it again from where it is now."));
  auto recorded=finished(error.details["operationId"].toString());
  QCOMPARE(recorded["state"].toString(),QString("failed"));QVERIFY(refusedByRule(recorded));
  QCOMPARE(recorded["action"].toString(),QString("files"));QCOMPARE(recorded["error"].toObject().value("details").toObject().value("selected").toObject().value("count").toInt(),1);
  // A file on a GVfs mount that is gone keeps the file manager client's network-share diagnosis (Sol S8).
  if(const auto runtime=qEnvironmentVariable("XDG_RUNTIME_DIR");!runtime.isEmpty()){
   wait([&](JsonReply reply){operations_->uploadFiles({runtime+"/gvfs/smb-share:server=lab,share=gone/a.txt"},"test","system",std::move(reply));},&error);
   QVERIFY(error);QVERIFY(!isRuleRefusal(error));
  }
  // A copied file deleted since it was copied: Upload clipboard says so, as a refusal that names what was copied.
  const auto kept=write(files("kept.txt"),"kept");
  source_->payload.kind="files";source_->payload.files={kept,gone};source_->payload.bytes.clear();
  const auto restoreSource=qScopeGuard([&]{source_->payload=test::textPayload();});
  auto accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  auto operation=finished(accepted["operationId"].toString());
  QVERIFY(refusedByRule(operation));QCOMPARE(operation["error"].toObject().value("code").toString(),QString("source_missing"));
  QCOMPARE(operation["error"].toObject().value("message").toString(),QString("gone.txt was moved or deleted after it was copied. Copy it again from where it is now."));
  QCOMPARE(operation["error"].toObject().value("details").toObject().value("copied").toObject().value("kind").toString(),QString("files"));QCOMPARE(operation["error"].toObject().value("details").toObject().value("copied").toObject().value("count").toInt(),2);
  // #2428: a copied list with one file too large for the destination uploads the rest and names it.
  provider_->maximumObjectBytes=6;const auto restoreLimit=qScopeGuard([&]{provider_->maximumObjectBytes=0;});
  const auto big=write(files("big.txt"),"twelve bytes");
  source_->payload.files={kept,big};
  accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  operation=finished(accepted["operationId"].toString());
  QCOMPARE(operation["state"].toString(),QString("completed"));QCOMPARE(operation["items"].toArray().size(),1);
  QCOMPARE(operation["request"].toObject().value("selected").toInt(),2);
  const auto leftOut=operation["request"].toObject().value("leftOut").toString();
  QVERIFY2(leftOut.startsWith("big.txt is ")&&leftOut.contains(" accepts files up to ")&&leftOut.endsWith(", so it wasn't sent."),qPrintable(leftOut));
  QVERIFY(operation["note"].toString().contains(leftOut));QVERIFY(!refusedByRule(operation));
 }
 // "Other uploads go to": an image host refuses other files with the fix said, and sends them to the destination
 // it links instead: a file batch splits into one operation per destination, clipboard text moves to the link,
 // and the routes, the file manager's types and Settings' validation all agree.
 void imageHostSendsOtherUploadsToItsLink() {
  auto host=std::make_shared<test::OpaqueProvider>();host->acceptedTypes={"png","jp*"};registry_->add("imagehost",host);
  const auto saved=settings_->document();
  const auto restore=qScopeGuard([&]{settings_->save(saved,settings_->revision());});
  const auto linked=[&](bool link){
   auto document=saved;auto profiles=document["profiles"].toArray();
   QJsonObject pics{{"id","pics"},{"label","Pics"},{"provider","imagehost"},{"settings",QJsonObject{{"workspace","pics"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
   if(link)pics["otherUploads"]="test";
   profiles.append(pics);document["profiles"]=profiles;
   auto actions=document["actions"].toObject();for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["destination"]="upload";action["profileId"]="pics";actions[name]=action;}document["actions"]=actions;
   document["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","pics"},{"publicationMode","default"}};
   return document;
  };
  const auto png=write(files("photo.png"),"not really a png"),txt=write(files("notes.txt"),"plain text");
  const int hostBefore=host->uploads.load(),otherBefore=provider_->uploads.load();
  // No link: the whole selection is refused before anything is accepted, with the fix said.
  QVERIFY(settings_->save(linked(false),settings_->revision()));
  QCOMPARE(operations_->fileManagerTypes(),(QStringList{"png","jp*"}));
  auto routes=operations_->routes();
  QCOMPARE(routes["clipboard"].toObject()["reasonCode"].toString(),QString("destination_type_unsupported"));
  QVERIFY2(routes["clipboard"].toObject()["reason"].toString().endsWith("Choose where other uploads go in Destinations → Pics, then upload again."),qPrintable(routes["clipboard"].toObject()["reason"].toString()));
  QVERIFY(routes["clipboard"].toObject()["available"].toBool());QVERIFY(!routes["region"].toObject().contains("reason"));
  QVERIFY(routes["record"].toObject().contains("reason"));
  Error error;wait([&](JsonReply reply){operations_->uploadFiles({png,txt},{},"system",std::move(reply));},&error);
  // Image-only council 2026-12-08: a rule refusal, the notice's exact body, and who refused it.
  QCOMPARE(error.code,QString("destination_type_unsupported"));
  QCOMPARE(error.message,QString("Pics doesn't accept 1 of these 2 files (notes.txt). Choose where other uploads go in Destinations → Pics, then upload again."));
  QVERIFY(isRuleRefusal(error));QVERIFY(otherUploadsFixes(error.details));
  QVERIFY(error.details["otherUploads"].isNull());QCOMPARE(error.details["refusedBy"].toString(),QString("pics"));
  // Clipboard text is refused the same way, in History, and nothing is sent.
  auto accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  auto operation=finished(accepted["operationId"].toString());
  QCOMPARE(operation["state"].toString(),QString("failed"));QCOMPARE(operation.value("error").toObject().value("code").toString(),QString("destination_type_unsupported"));
  QCOMPARE(operation.value("error").toObject().value("message").toString(),QString("Pics doesn't accept copied text. Choose where other uploads go in Destinations → Pics, then upload again."));
  // Not a failure: nothing stored, History's "Didn't start".
  QVERIFY(refusedByRule(operation));
  QCOMPARE(host->uploads.load(),hostBefore);QCOMPARE(provider_->uploads.load(),otherBefore);
  // Linked: the batch splits, the image to Pics and the text to the linked destination, each its own operation.
  QVERIFY(settings_->save(linked(true),settings_->revision()));
  QVERIFY(operations_->fileManagerTypes().isEmpty());
  routes=operations_->routes();
  QCOMPARE(routes["clipboard"].toObject()["otherUploads"].toString(),QString("test"));QVERIFY(!routes["clipboard"].toObject().contains("reason"));
  accepted=wait([&](JsonReply reply){operations_->uploadFiles({txt,png},{},"system",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  const auto ids=accepted["operations"].toArray();QCOMPARE(ids.size(),2);QCOMPARE(accepted["operationId"].toString(),ids[0].toString());
  const auto own=finished(ids[0].toString()),moved=finished(ids[1].toString());
  QCOMPARE(own["state"].toString(),QString("completed"));QCOMPARE(own["destination"]["profileId"].toString(),QString("pics"));
  QCOMPARE(own["items"].toArray().size(),1);QCOMPARE(own["items"][0]["artifact"]["name"].toString(),QString("photo.png"));
  QCOMPARE(moved["state"].toString(),QString("completed"));QCOMPARE(moved["destination"]["profileId"].toString(),QString("test"));
  QCOMPARE(moved["items"].toArray().size(),1);QCOMPARE(moved["items"][0]["artifact"]["name"].toString(),QString("notes.txt"));
  QVERIFY2(moved["note"].toString().startsWith("Destination changed to ")&&moved["note"].toString().endsWith(" because Pics doesn't accept .txt files."),qPrintable(moved["note"].toString()));
  // One notice for the request: both parts name it and each other (build note 1).
  QCOMPARE(own["request"]["id"].toString(),moved["request"]["id"].toString());QCOMPARE(own["request"]["parts"].toArray(),ids);
  // Clipboard text goes to the linked destination, and History says why.
  accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  operation=finished(accepted["operationId"].toString());
  QCOMPARE(operation["state"].toString(),QString("completed"));QCOMPARE(operation.value("destination").toObject().value("profileId").toString(),QString("test"));
  QVERIFY2(operation["note"].toString().endsWith(" because Pics doesn't accept copied text."),qPrintable(operation["note"].toString()));
  QCOMPARE(host->uploads.load(),hostBefore+1);QCOMPARE(provider_->uploads.load(),otherBefore+2);
  // A copied file list mixing both splits after it is read (build note 4): each part recorded and named by the other,
  // the image to Pics, the text to the linked destination.
  source_->payload.kind="files";source_->payload.files={png,txt};source_->payload.bytes.clear();
  const auto restoreSource=qScopeGuard([&]{source_->payload=test::textPayload();});
  accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
  operation=finished(accepted["operationId"].toString());
  const auto parts=operation.value("request").toObject().value("parts").toArray();QCOMPARE(parts.size(),2);QCOMPARE(operation.value("operations").toArray(),parts);
  const auto copiedOther=finished(parts[1].toString());
  QCOMPARE(operation.value("state").toString(),QString("completed"));QCOMPARE(operation.value("destination").toObject().value("profileId").toString(),QString("pics"));
  QCOMPARE(operation.value("items").toArray().size(),1);QCOMPARE(operation.value("items").toArray().first().toObject().value("artifact").toObject().value("name").toString(),QString("photo.png"));
  QCOMPARE(copiedOther["state"].toString(),QString("completed"));QCOMPARE(copiedOther["destination"]["profileId"].toString(),QString("test"));
  QCOMPARE(copiedOther["items"][0]["artifact"]["name"].toString(),QString("notes.txt"));
  QCOMPARE(host->uploads.load(),hostBefore+2);QCOMPARE(provider_->uploads.load(),otherBefore+3);
  // Sol A1: each part is under Largest batch, the whole copied selection is not. It is refused as one, as it was before
  // it could split, and nothing is sent.
  {auto limited=linked(true);auto limits=limited["limits"].toObject();limits["maxFileBytes"]=20;limits["maxBatchBytes"]=20;limited["limits"]=limits;
   QVERIFY(settings_->save(limited,settings_->revision()));
   accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
   QVERIFY2(!error,qPrintable(error.message));
   operation=finished(accepted["operationId"].toString());
   QCOMPARE(operation.value("state").toString(),QString("failed"));QCOMPARE(operation.value("error").toObject().value("code").toString(),QString("input_excessive"));
   QVERIFY(operation.value("request").toObject().isEmpty());
   QCOMPARE(host->uploads.load(),hostBefore+2);QCOMPARE(provider_->uploads.load(),otherBefore+3);
   QVERIFY(settings_->save(linked(true),settings_->revision()));}
  // Sol A12: a copied folder this payload doesn't zip is refused by its acquisition, so the PNG beside it doesn't
  // upload on its own either: all or nothing.
  {const auto folder=files("copied-folder");write(folder+"/inside.txt","x");
   source_->payload.files={png,folder};source_->payload.zipFolders=false;
   accepted=wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply));},&error);
   QVERIFY2(!error,qPrintable(error.message));
   operation=finished(accepted["operationId"].toString());
   QCOMPARE(operation.value("state").toString(),QString("failed"));QVERIFY(operation.value("request").toObject().value("parts").toArray().isEmpty());
   QCOMPARE(host->uploads.load(),hostBefore+2);QCOMPARE(provider_->uploads.load(),otherBefore+3);
   source_->payload.files={png,txt};}
  // Sol A2: a retried part of a split is a request of its own; it names no siblings that ended long ago.
  {provider_->failUpload=true;const auto restoreFail=qScopeGuard([&]{provider_->failUpload=false;});
   accepted=wait([&](JsonReply reply){operations_->uploadFiles({txt,png},{},"system",std::move(reply));},&error);
   QVERIFY2(!error,qPrintable(error.message));
   const auto parts=accepted["operations"].toArray();QCOMPARE(parts.size(),2);
   const auto failedPart=settled(parts[1].toString());QVERIFY2(QStringList({"failed","partial"}).contains(failedPart.value("state").toString()),qPrintable(failedPart.value("state").toString()));
   QCOMPARE(failedPart.value("request").toObject().value("parts").toArray(),parts);
   provider_->failUpload=false;
   wait([&](JsonReply reply){operations_->retry(parts[1].toString(),std::move(reply));},&error);
   QVERIFY2(!error,qPrintable(error.message));
   const auto retried=finished(parts[1].toString());
   QCOMPARE(retried.value("state").toString(),QString("completed"));
   QVERIFY(!retried.value("request").toObject().contains("parts"));QVERIFY(!retried.value("request").toObject().contains("id"));
   // Why it went there stays.
   QVERIFY(retried.value("request").toObject().contains("routedFrom"));}
  // Settings: one step to another saved destination; removing it unlinks.
  const auto validator=[](const QString&,const QJsonObject&){return Error{};};
  auto document=linked(true);auto profiles=document["profiles"].toArray();
  auto self=profiles.last().toObject();self["otherUploads"]="pics";profiles[profiles.size()-1]=self;document["profiles"]=profiles;
  QCOMPARE(Settings::validate(document,validator).details["path"].toString(),QString("/profiles/otherUploads"));
  document=linked(true);profiles=document["profiles"].toArray();auto first=profiles.first().toObject();first["otherUploads"]="pics";profiles[0]=first;document["profiles"]=profiles;
  QCOMPARE(Settings::validate(document,validator).details["path"].toString(),QString("/profiles/otherUploads"));
  document=linked(true);profiles=document["profiles"].toArray();auto unlinked=profiles.last().toObject();unlinked["otherUploads"]="gone";profiles[profiles.size()-1]=unlinked;document["profiles"]=profiles;
  QVERIFY(!Settings::validate(document,validator));
  QVERIFY(!Settings::fromValidated(document).profiles.value("pics").contains("otherUploads"));
 }
 // Security (CodeRabbit, Sr Manager): an encrypted upload never reaches an image-only host, and when it follows that
 // host's Other uploads link it keeps the host's passphrase rule on every route (upload.files, an encrypted capture, a
 // recording) or is refused. A diagnostics package goes only where it was sent, never to Other uploads.
 void imageHostLinkKeepsDiagnosticsAndPassphrase() {
  auto host=std::make_shared<test::OpaqueProvider>();host->acceptedTypes={"png","jp*"};registry_->add("imagehost-sec",host);
  const auto saved=settings_->document();
  const auto restore=qScopeGuard([&]{settings_->save(saved,settings_->revision());provider_->encryptable=false;operations_->setEncryptHooks({},{});});
  // The link's encrypted-page check has passed, so only the passphrase rule can refuse.
  operations_->setEncryptHooks([](const QString&,const QJsonObject&){return QJsonObject{{"state","passed"}};},[](const QString&,const QJsonObject&){return QString();});
  provider_->encryptable=true;
  const auto settingsWith=[&](bool link,const QString& ownMode,const QString& linkMode){
   auto document=saved;auto profiles=document["profiles"].toArray();
   for(qsizetype i=0;i<profiles.size();++i){auto other=profiles[i].toObject();if(other["id"]=="test"){if(linkMode=="off")other.remove("encrypt");else other["encrypt"]=QJsonObject{{"mode",linkMode},{"passphraseCredentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};profiles[i]=other;}}
   QJsonObject pics{{"id","pics"},{"label","Pics"},{"provider","imagehost-sec"},{"settings",QJsonObject{{"workspace","pics"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
   if(link)pics["otherUploads"]="test";
   if(ownMode!="off")pics["encrypt"]=QJsonObject{{"mode",ownMode},{"passphraseCredentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
   profiles.append(pics);document["profiles"]=profiles;
   auto actions=document["actions"].toObject();for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["destination"]="upload";action["profileId"]="pics";actions[name]=action;}document["actions"]=actions;
   document["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","pics"},{"publicationMode","default"}};
   return document;
  };
  // A file manager's encrypted request, as upload.files runs it (LocalServer): the encrypted entry's check, then the upload.
  const auto menuUpload=[&](const QStringList& paths){
   if(auto refused=operations_->encryptRefusal(QString::fromLatin1(OperationService::fileManagerAction),{},"system"))return refused;
   Error error;wait([&](JsonReply reply){operations_->uploadFiles(paths,{},"system",std::move(reply),"report",{{"enabled",true}});},&error);
   return error;
  };
  const auto png=write(files("secret.png"),"not really a png");
  // 1. No link: an encrypted upload to the image host is refused before anything is sent; it never reaches the host.
  QVERIFY(settings_->save(settingsWith(false,"off","off"),settings_->revision()));
  auto error=menuUpload({png});
  QCOMPARE(error.code,QString("encrypt_unavailable"));QVERIFY(isRuleRefusal(error));
  // 2. The host requires a passphrase and its link encrypts with a key only: refused on every route.
  QVERIFY(settings_->save(settingsWith(true,"passphrase","on"),settings_->revision()));
  error=menuUpload({png});
  QCOMPARE(error.code,QString("encrypt_passphrase_required"));
  wait([&](JsonReply reply){operations_->uploadFiles({png},{},"system",std::move(reply));},&error);
  QCOMPARE(error.code,QString("encrypt_passphrase_required"));
  wait([&](JsonReply reply){operations_->invoke("clipboard",std::move(reply),{{"encrypt",true}});},&error);
  QCOMPARE(error.code,QString("encrypt_passphrase_required"));
  {Operation clip;clip.action=Settings::recordingActionName();clip.settings=settings_->snapshot();
   const auto profile=clip.settings.profiles.value("pics");clip.destination={"imagehost-sec","pics",{},profile["settings"].toObject(),profile["credentials"].toObject()};
   QCOMPARE(operations_->recordingUploadCheck(clip,"test","recording.mp4",-1,true).code,QString("encrypt_passphrase_required"));
   QCOMPARE(operations_->recordingUploadCheck(clip,"test","recording.mp4",4096,true).code,QString("encrypt_passphrase_required"));
   // Not encrypted, the clip follows the link as before: the passphrase rule is about encryption only.
   QVERIFY(operations_->recordingUploadCheck(clip,"test","recording.mp4",4096,false).code!=QLatin1String("encrypt_passphrase_required"));}
  // 3. A passphrase sent with the request keeps it passphrase-protected: that upload may follow the link.
  QVERIFY(!operations_->passphraseCarried(settings_->snapshot(),"pics","test",true));
  // Retry: an encrypted upload already routed to the key-only link (before this rule) is never sent again that way.
  {Operation routed;routed.id=QUuid::createUuid().toString(QUuid::WithoutBraces);routed.action=QString::fromLatin1(OperationService::fileManagerAction);
   routed.settings=settings_->snapshot();routed.settingsRevision=settings_->revision();routed.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
   const auto profile=routed.settings.profiles.value("test");routed.destination={profile["provider"].toString(),"test",settings_->revision(),profile["settings"].toObject(),profile["credentials"].toObject()};
   routed.encrypt={{"requested",true}};routed.request={{"routedFrom",QJsonObject{{"profileId","pics"},{"label","Pics"}}},{"reason","encryptedLinks"}};
   OperationItem item;item.artifact.id=QUuid::createUuid().toString(QUuid::WithoutBraces);item.artifact.name="secret.png";item.artifact.path=png;item.artifact.mime="image/png";item.artifact.bytes=16;
   item.uploadStatus="failed";item.publicationId=QUuid::createUuid().toString(QUuid::WithoutBraces);routed.items.append(item);routed.restore(OperationState::Failed);
   {HistoryStore store(operations_->databasePath());const auto saved=store.saveOperation(routed);QVERIFY2(!saved,qPrintable(saved.message));}
   const int uploads=provider_->uploads.load();
   Error retried;wait([&](JsonReply reply){operations_->retry(routed.id,std::move(reply));},&retried);
   QCOMPARE(retried.code,QString("encrypt_passphrase_required"));QCOMPARE(provider_->uploads.load(),uploads);}
  // 4. The link uses a passphrase too: the same rule holds there, so the upload goes to the link, never to the host.
  QVERIFY(settings_->save(settingsWith(true,"passphrase","passphrase"),settings_->revision()));
  QVERIFY(!operations_->passphraseCarried(settings_->snapshot(),"pics","test",false));
  QCOMPARE(host->uploads.load(),0);
  // A diagnostics package for Pics, which takes no .zip, stays with Pics and is refused there; nothing goes to its link
  // (before the fix it followed Other uploads and reached the link's destination).
  {QVERIFY(settings_->save(settingsWith(true,"off","off"),settings_->revision()));
   const auto uploads=provider_->uploads.load();
   const auto package=write(files("putgd-diagnostics-20261208-120000Z.zip"),"not really a zip");
   Error refused;bool answered=false;std::optional<Operation> ended;
   operations_->uploadDiagnostics(package,"pics",[&](Error e,QJsonObject){refused=e;answered=true;},[&](const Operation& op){ended=op;});
   PUTGD_TRY_VERIFY(ended.has_value());
   QVERIFY2(answered&&!refused,qPrintable(refused.message));
   QCOMPARE(ended->destination.profileId,QString("pics"));QCOMPARE(ended->state(),OperationState::Failed);
   QCOMPARE(ended->error.code,QString("destination_type_unsupported"));
   QCOMPARE(provider_->uploads.load(),uploads);QCOMPARE(host->uploads.load(),0);}
 }
 // #2465: Other uploads belongs to a destination that takes only some types, the only kind whose Settings page shows the
 // card. A link stored on any other destination (by hand, or through the settings API) does nothing: encrypted uploads
 // and new albums stay with that destination, which says it can't make them, and nothing names the link.
 void otherUploadsOnlyWhereTheCardShows() {
  auto general=std::make_shared<test::OpaqueProvider>();registry_->add("general-2465",general);
  auto host=std::make_shared<test::OpaqueProvider>();host->acceptedTypes={"png"};registry_->add("switching-2465",host);
  const auto saved=settings_->document();
  const auto restore=qScopeGuard([&]{settings_->save(saved,settings_->revision());provider_->encryptable=false;provider_->pageable=false;});
  // The link: it can make encrypted links and show albums.
  provider_->encryptable=true;provider_->pageable=true;
  const auto linkedFrom=[&](const QString& id,const QString& providerId){
   auto document=saved;auto profiles=document["profiles"].toArray();
   profiles.append(QJsonObject{{"id",id},{"label","Box"},{"provider",providerId},{"settings",QJsonObject{{"workspace",id}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}},{"otherUploads","test"}});
   document["profiles"]=profiles;
   auto actions=document["actions"].toObject();for(const auto& name:Settings::actionNames()){auto action=actions[name].toObject();action["destination"]="upload";action["profileId"]=id;actions[name]=action;}document["actions"]=actions;
   document["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId",id},{"publicationMode","default"}};
   return document;
  };
  const auto ignored=[&](const QString& id){
   const auto snapshot=settings_->snapshot();
   QVERIFY(snapshot.profiles.value(id).contains("otherUploads"));
   QVERIFY(FileUploads::otherUploads(snapshot,*registry_,id).isEmpty());
   QVERIFY(operations_->encryptingProfile(snapshot,id).isEmpty());
   QCOMPARE(operations_->defaultProfileId(),id);
   QString from;Error refusal;QCOMPARE(operations_->albumProfile({},from,refusal),id);QVERIFY(from.isEmpty());
   const auto entry=operations_->encryptedEntryState();QVERIFY(!entry["shown"].toBool());QCOMPARE(entry["profileId"].toString(),id);
   QVERIFY(!operations_->encryptedRegionEntry()["shown"].toBool());
   QVERIFY(!operations_->routes()["clipboard"].toObject().contains("otherUploads"));
   // An encrypted request is refused with the destination's own reason; it never goes to the link.
   const auto refused=operations_->encryptRefusal(QString::fromLatin1(OperationService::fileManagerAction));
   QCOMPARE(refused.code,QString("encrypt_unavailable"));QCOMPARE(refused.details["profileId"].toString(),id);
  };
  // A destination that takes every type (Catbox, say) with a link written into its settings.
  QVERIFY(settings_->save(linkedFrom("box","general-2465"),settings_->revision()));
  ignored("box");
  // A destination that took only images had the card and its link was followed; switched to take any file (a custom
  // uploader's Accepts), the stored link stays and does nothing, as the card is gone.
  QVERIFY(settings_->save(linkedFrom("pics","switching-2465"),settings_->revision()));
  QCOMPARE(FileUploads::otherUploads(settings_->snapshot(),*registry_,"pics"),QString("test"));
  QCOMPARE(operations_->encryptingProfile(settings_->snapshot(),"pics"),QString("test"));QCOMPARE(operations_->defaultProfileId(),QString("test"));
  host->acceptedTypes.clear();
  ignored("pics");
 }
 // The words every refusal and the Settings card build on (image-only council 2026-12-08).
 void imageHostWords() {
  QCOMPARE(FileUploads::typePhrase({"png","apng","jpg","jpeg","gif"}),QString("PNG, JPEG and GIF"));
  QCOMPARE(FileUploads::typePhrase(destinationrules::imageTypes()),QString("images"));
  QCOMPARE(FileUploads::typePhrase({}),QString());
  QCOMPARE(FileUploads::refusedPhrase({"payload.txt"},1),QString(".txt files"));
  QCOMPARE(FileUploads::refusedPhrase({"README"},1),QString("files without an extension"));
  QCOMPARE(FileUploads::refusedPhrase({"payload.txt","notes.zip"},2),QString("these 2 files (payload.txt and notes.zip)"));
  QCOMPARE(FileUploads::refusedPhrase({"payload.txt"},5),QString("1 of these 5 files (payload.txt)"));
  QCOMPARE(FileUploads::refusedPhrase({"payload.txt","notes.zip","tool.exe"},5),QString("3 of these 5 files (payload.txt, notes.zip and 1 more)"));
  QVERIFY(FileUploads::shortName("a-very-long-file-name-that-goes-on-and-on.txt").size()<=28);
 }
 // A resident started for an upload holds it until its saved credentials are read (#1105).
 void uploadGateRefusesRetryably() {
  const auto a=write(files("gated.txt"),"x");
  operations_->setUploadGate([]{return Error{"initializing","put.gd is reading its saved credentials",{}};});
  Error error;wait([&](JsonReply reply){operations_->uploadFiles({a},{},"system",std::move(reply));},&error);
  QCOMPARE(error.code,QString("initializing"));
  operations_->setUploadGate({});
  wait([&](JsonReply reply){operations_->uploadFiles({a},{},"system",std::move(reply));},&error);
  QVERIFY2(!error,qPrintable(error.message));
 }
 void cgroupLeaf() {
  QVERIFY(UploadClient::leafUnitIsService("0::/user.slice/user-1000.slice/user@1000.service/app.slice/dbus-:1.2-org.gnome.Nautilus@0.service\n"));
  QVERIFY(!UploadClient::leafUnitIsService("0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-gnome-org.gnome.Terminal-1234.scope\n"));
  QVERIFY(!UploadClient::leafUnitIsService("0::/user.slice/user-1000.slice/session-2.scope\n"));
  QVERIFY(!UploadClient::leafUnitIsService("1:name=systemd:/user.slice/x.service\n"));
 }
 void privateLibrariesOnly() {
  QCOMPARE(UploadClient::withoutPrivateLibraries("/usr/bin/../lib/x86_64-linux-gnu/putgd:/home/u/lib","/usr/bin"),QString("/home/u/lib"));
  QCOMPARE(UploadClient::withoutPrivateLibraries("/usr/bin/../lib64/putgd","/usr/bin"),QString());
  QCOMPARE(UploadClient::withoutPrivateLibraries("/opt/putgd:/usr/lib","/usr/bin"),QString("/opt/putgd:/usr/lib"));
 }
 void uriResolution() {
  QVERIFY(UploadClient::decodedNewline("sftp://host/a%0Ab.txt"));QVERIFY(!UploadClient::decodedNewline("sftp://host/a%20b.txt"));
  QCOMPARE(UploadClient::normalizedUri("SFTP://Host:22/a%20b"),UploadClient::normalizedUri("sftp://host/a%20b"));
  const auto parsed=UploadClient::parseGioInfo("type: regular\nuri: sftp://host/%C3%A9.txt\nlocal path: /run/user/1000/gvfs/sftp:host=host/é.txt\nattributes:\n  standard::type: 1\n"
                                               "type: regular\nuri: smb://srv/share/x\nattributes:\n");
  QCOMPARE(parsed.value(UploadClient::normalizedUri("sftp://host/%C3%A9.txt")),QString("/run/user/1000/gvfs/sftp:host=host/é.txt"));
  QVERIFY(!parsed.contains(UploadClient::normalizedUri("smb://srv/share/x")));
  // Recent and Starred items: no local path, a file:// target (#1105).
  const auto recent=UploadClient::parseGioInfo("type: shortcut\nuri: recent:///0c78a927\nattributes:\n  standard::type: 6\n  standard::target-uri: file:///home/lab/a%20b.png\n");
  QCOMPARE(recent.value(UploadClient::normalizedUri("recent:///0c78a927")),QString("/home/lab/a b.png"));
  // AppImage: file:// is decoded in-process; other schemes go to the host gio, newlines never do.
  QStringList asked;
  const auto result=UploadClient::resolve({"/abs/a.txt","file:///tmp/b%20c.txt","sftp://host/%C3%A9.txt","sftp://host/a%0Ab.txt","relative","-platform"},true,[&](const QStringList& uris){
   asked=uris;UploadClient::GioAnswer answer;answer.found.insert(UploadClient::normalizedUri("sftp://host/%C3%A9.txt"),"/run/user/1000/gvfs/sftp:host=host/é.txt");return answer;});
  QCOMPARE(asked,QStringList{"sftp://host/%C3%A9.txt"});
  QCOMPARE(result.paths,(QStringList{"/abs/a.txt","/tmp/b c.txt","/run/user/1000/gvfs/sftp:host=host/é.txt"}));
  QCOMPARE(result.unresolved,(QStringList{"sftp://host/a%0Ab.txt","relative","-platform"}));
  QVERIFY(result.needingGio.isEmpty());
  // A gio that couldn't run is told apart from one that found no local path.
  // Only what gio had to resolve is put down to it.
  const auto gioCantRun=[](const QStringList&){UploadClient::GioAnswer answer;answer.unavailable=true;return answer;};
  const auto noGio=UploadClient::resolve({"recent:///43a92608","relative.txt","/abs/a.txt"},true,gioCantRun);
  QCOMPARE(noGio.unresolved,(QStringList{"recent:///43a92608","relative.txt"}));QCOMPARE(noGio.needingGio,QStringList{"recent:///43a92608"});
  QVERIFY(UploadClient::resolve({"file:///tmp/x"},true,gioCantRun).needingGio.isEmpty());
  QVERIFY(UploadClient::resolve({"recent:///43a92608"},true,[](const QStringList&){return UploadClient::GioAnswer{};}).needingGio.isEmpty());
  // DEB/RPM: GIO in-process.
  QCOMPARE(UploadClient::resolve({"file:///tmp/x%20y"},false,{}).paths,QStringList{"/tmp/x y"});
 }
 void refusalNames() {
  QCOMPARE(UploadClient::noticeName("smb://srv/share/a%20b.png"),QString("a b.png"));
  // Recent's last segment is a hash of the item, not its name.
  QCOMPARE(UploadClient::noticeName("recent:///43a926080238a02829512b7d6ae7ba8b"),QString("recent:///43a926080238a02829512b7d6ae7ba8b"));
  QCOMPARE(UploadClient::noticeName("relative.txt"),QString("relative.txt"));
  QCOMPARE(UploadClient::noticeName("sftp://alice:secret@host/?token=x"),QString("sftp://host/"));
 }
 // A build before upload.files answers invalid_request to any unknown method
 // with parameters; without them, unknown_method. A current resident's
 // invalid_request stays that resident's own refusal.
 void residentBeforeTheFeature() {
  int asked=0;
  const auto answering=[&](const QString& code){return [&asked,code]{++asked;return code;};};
  QVERIFY(UploadClient::residentLacksUpload("unknown_method",answering("")));QCOMPARE(asked,0);
  QVERIFY(UploadClient::residentLacksUpload("invalid_request",answering("unknown_method")));QCOMPARE(asked,1);
  QVERIFY(!UploadClient::residentLacksUpload("invalid_request",answering("invalid_request")));QCOMPARE(asked,2);
  QVERIFY(!UploadClient::residentLacksUpload("invalid_request",answering("client_unavailable")));QCOMPARE(asked,3);
  QVERIFY(!UploadClient::residentLacksUpload("files_rejected",answering("unknown_method")));QCOMPARE(asked,3);
 }
 // `--upload [--encrypt] --` (#2119): anything else is a usage error, so a build without
 // --encrypt refuses an encrypted entry's command line instead of uploading it plainly.
 void encryptOptionComesBeforeTheSeparator() {
  const auto first=[](QList<QByteArray> words,bool& encrypt){
   std::vector<char*> argv;for(auto& word:words)argv.push_back(word.data());
   return UploadClient::firstPath(int(argv.size()),argv.data(),encrypt);
  };
  bool encrypt=true;
  QCOMPARE(first({"putgd","--upload","--","/a"},encrypt),3);QVERIFY(!encrypt);
  QCOMPARE(first({"putgd","--upload","--encrypt","--","/a","--encrypt"},encrypt),4);QVERIFY(encrypt);
  QCOMPARE(first({"putgd","--upload","--encrypt","--"},encrypt),4);
  QCOMPARE(first({"putgd","--upload","--encrypt","/a"},encrypt),-1);
  QCOMPARE(first({"putgd","--upload","--","--encrypt"},encrypt),3);QVERIFY(!encrypt);
  QCOMPARE(first({"putgd","--upload","--encrypted","--","/a"},encrypt),-1);
  QCOMPARE(first({"putgd","--upload"},encrypt),-1);
 }
 // #2119: an encrypted request asks for capabilities first. A resident without
 // uploadFiles.encrypt (before #2079, or before the up-front check) gets no upload request at all.
 void residentWithoutEncryptGetsNoUpload() {
  QStringList asked;QJsonObject capabilities,sent;
  const UploadClient::Requester send=[&](const QString& method,const QJsonObject& params,Error& error){error={};asked<<method;if(method=="upload.files")sent=params;return method=="capabilities"?capabilities:QJsonObject{{"operationId","synthetic"}};};
  const QJsonObject encrypted{{"paths",QJsonArray{"/a"}},{"installation","system"},{"encrypt",QJsonObject{{"enabled",true}}}};
  Error error;
  for(const auto& older:{QJsonObject{},QJsonObject{{"schemaVersion",1}},QJsonObject{{"uploadFiles",QJsonObject{{"encrypt",false}}}}}) {
   asked.clear();capabilities=older;
   QVERIFY(UploadClient::sendUpload(send,encrypted,error).isEmpty());
   QCOMPARE(asked,QStringList{"capabilities"});QCOMPARE(error.code,QString("resident_outdated"));
   QCOMPARE(error.message,QString("put.gd was updated. Quit put.gd and open it again, then try again."));
  }
  // A resident that says yes gets the request exactly as built: encryption on, and a passphrase when one was given.
  asked.clear();capabilities={{"uploadFiles",QJsonObject{{"encrypt",true}}}};
  QCOMPARE(UploadClient::sendUpload(send,encrypted,error)["operationId"].toString(),QString("synthetic"));QVERIFY(!error);
  QCOMPARE(asked,(QStringList{"capabilities","upload.files"}));QCOMPARE(sent,encrypted);QVERIFY(sent["encrypt"].toObject()["enabled"].toBool());
  auto withPassphrase=encrypted;withPassphrase["encrypt"]=QJsonObject{{"enabled",true},{"passphrase","synthetic phrase"}};
  UploadClient::sendUpload(send,withPassphrase,error);QCOMPARE(sent["encrypt"].toObject()["passphrase"].toString(),QString("synthetic phrase"));QVERIFY(sent["encrypt"].toObject()["enabled"].toBool());
  // A plain upload asks nothing first.
  asked.clear();UploadClient::sendUpload(send,{{"paths",QJsonArray{"/a"}}},error);QCOMPARE(asked,QStringList{"upload.files"});
  // A capabilities request that fails, even after it was sent, sends nothing and is no unknown outcome.
  asked.clear();
  const UploadClient::Requester down=[&](const QString& method,const QJsonObject&,Error& e){asked<<method;e={"client_timeout","synthetic",{{"outcomeUnknown",true}}};return QJsonObject{};};
  UploadClient::sendUpload(down,encrypted,error);QCOMPARE(asked,QStringList{"capabilities"});QCOMPARE(error.code,QString("client_timeout"));QVERIFY(!error.details.contains("outcomeUnknown"));
  QCOMPARE(operations_->capabilities()["uploadFiles"].toObject()["encrypt"].toBool(),true);
 }
 // #2118, #2119: an encrypted upload.files to a destination that hasn't passed its encrypted-page
 // check is refused before anything is accepted, naming that destination. Only a menu entry (it
 // names its installation) opens the destination's Encrypted links card; another installation's
 // entry is refused as that first.
 void encryptedUploadToAnUntestedDestinationOpensItsTest() {
  HistoryService history(*operations_);LocalServer server(*settings_,*operations_,history);
  const auto a=write(files("encrypted.txt"),"secret");
  // A destination type that can encrypt, whose check hasn't run in this fixture.
  provider_->encryptable=true;
  QSignalSpy opened(operations_.get(),&OperationService::encryptCheckRequired);
  const auto refused=[&](const QJsonObject& params){
   QJsonObject result;Error error;bool done=false;
   server.dispatch({{"schemaVersion",1},{"requestId","encrypted-menu-upload"},{"session",server.socketPath()},{"method","upload.files"},{"params",params}},[&](Error e,QJsonObject r){error=e;result=r;done=true;});
   if(!putgd::test::waitFor([&]{return done;},20000))qWarning("upload.files timed out");
   return error;
  };
  const QJsonObject encrypt{{"enabled",true}};
  auto error=refused({{"paths",QJsonArray{a}},{"installation","system"},{"encrypt",encrypt}});
  QCOMPARE(error.code,QString("encrypt_check_required"));QCOMPARE(error.details["profileId"].toString(),QString("test"));
  QCOMPARE(opened.size(),1);QCOMPARE(opened.first().first().toString(),QString("test"));
  // The CLI and MCP name no installation: the same refusal, and no window.
  error=refused({{"paths",QJsonArray{a}},{"encrypt",encrypt}});
  QCOMPARE(error.code,QString("encrypt_check_required"));QCOMPARE(opened.size(),1);
  error=refused({{"paths",QJsonArray{a}},{"installation","appimage"},{"encrypt",encrypt}});
  QCOMPARE(error.code,QString("installation_mismatch"));QCOMPARE(opened.size(),1);
  provider_->encryptable=false;
 }
 void fuseMountThatStopped() {
  QTemporaryDir runtime;QVERIFY(QDir(runtime.path()).mkpath("gvfs/smb-share:server=live"));
  const auto gvfs=runtime.filePath("gvfs/");
  const auto missing=[](const QString& path,const QString& code="source_missing"){return QJsonObject{{"path",path},{"code",code},{"message","no longer exists"}};};
  // The mount answers: that file really is gone.
  QVERIFY(UploadClient::unreachableOverFuse({missing(gvfs+"smb-share:server=live/a.png")},runtime.path()).isEmpty());
  QCOMPARE(UploadClient::unreachableOverFuse({missing(gvfs+"smb-share:server=gone/d/a.png"),missing(gvfs+"smb-share:server=live/b.png"),missing(gvfs+"smb-share:server=gone/c.png")},runtime.path()),(QStringList{"a.png","c.png"}));
  // Not GVfs's folder, or not this problem.
  QVERIFY(UploadClient::unreachableOverFuse({missing("/home/lab/a.png")},runtime.path()).isEmpty());
  QVERIFY(UploadClient::unreachableOverFuse({missing(gvfs+"smb-share:server=gone/a.png","source_empty")},runtime.path()).isEmpty());
  QVERIFY(UploadClient::unreachableOverFuse({missing("gvfs/smb-share:server=gone/a.png")},QString()).isEmpty());
 }
 // No notification server: the first dialog tool that shows it, in the host's environment.
 void dialogWithoutNotificationServer() {
  QTemporaryDir tools;const auto receipt=tools.filePath("receipt");
  const auto tool=[&](const QString& name,int exitCode){
   QFile file(tools.filePath(name));QVERIFY(file.open(QIODevice::WriteOnly));
   file.write(QStringLiteral("#!/bin/sh\nprintf '%s\\0' %1 \"$@\" >> \"$RECEIPT\"\nexit %2\n").arg(name).arg(exitCode).toUtf8());file.close();
   QVERIFY(file.setPermissions(file.permissions()|QFile::ExeOwner));
  };
  QProcessEnvironment environment;environment.insert("PATH",tools.path());environment.insert("RECEIPT",receipt);
  const auto received=[&]{QFile file(receipt);if(!file.open(QIODevice::ReadOnly))return QStringList{};const auto text=QString::fromUtf8(file.readAll());file.remove();return text.split(QChar(0),Qt::SkipEmptyParts);};
  tool("kdialog",0);
  // No display: nothing can show it, so nothing runs.
  QVERIFY(!UploadClient::showDialog("Title","<b>Body & more",environment));QVERIFY(received().isEmpty());
  environment.insert("DISPLAY",":9");
  QVERIFY(UploadClient::showDialog("Title","<b>Body & more",environment));
  QCOMPARE(received(),(QStringList{"kdialog","--title","Title","--error","<b>Body & more"}));
  // A tool that can't show it passes to the next; zenity takes the text literally.
  tool("zenity",1);
  QVERIFY(UploadClient::showDialog("Title","<b>Body & more",environment));
  QCOMPARE(received(),(QStringList{"zenity","--error","--no-markup","--title=Title","--text=<b>Body & more","kdialog","--title","Title","--error","<b>Body & more"}));
  QVERIFY(QFile::remove(tools.filePath("kdialog")));QVERIFY(QFile::remove(tools.filePath("zenity")));
  // xmessage doesn't wrap by itself.
  tool("xmessage",0);
  QVERIFY(UploadClient::showDialog("Title",QString(50,'a')+" "+QString(50,'b'),environment));
  QCOMPARE(received(),(QStringList{"xmessage","-center","Title\n\n"+QString(50,'a')+"\n"+QString(50,'b')+"\n"}));
  QVERIFY(QFile::remove(tools.filePath("xmessage")));
  QVERIFY(!UploadClient::showDialog("Title","Body",environment));
 }
 // The real client refuses what it can't resolve before anything else, with no resident needed.
 // #1149: the client's requests cross the resident's raw session socket with
 // SessionClient's envelope: replies and refusals arrive as the resident sent
 // them, and a missing resident is client_unavailable with no unknown outcome.
 void requestOverTheRawSessionSocket() {
  HistoryService history(*operations_);LocalServer server(*settings_,*operations_,history);
  const auto runtime=dir_.filePath("rt");QVERIFY(QDir().mkpath(runtime));QVERIFY(!server.listen(runtime).error);
  const auto path=server.socketPath();
  // The resident answers from this thread's event loop, so the synchronous client runs beside it.
  auto ask=[&](const QString& socket,const QString& method,const QJsonObject& params,Error& error){
   QJsonObject result;std::atomic<bool> done{false};
   std::thread client([&]{result=UploadClient::request(socket,method,params,error);done=true;});
   if(!putgd::test::waitFor([&]{return done.load();},20000))qWarning("request timed out");
   client.join();return result;
  };
  Error error;const auto capabilities=ask(path,"capabilities",{},error);
  QVERIFY2(!error,qPrintable(error.code));QVERIFY(capabilities.contains("methods")||!capabilities.isEmpty());
  const auto unknown=ask(path,"no.such.method",{},error);
  QCOMPARE(error.code,QString("unknown_method"));QVERIFY(unknown.isEmpty());QVERIFY(!error.details.contains("outcomeUnknown"));
  const auto refused=ask(path,"upload.files",{{"paths",QJsonArray{"relative.txt"}},{"installation","system"}},error);
  QVERIFY(error);QVERIFY(refused.isEmpty());
  ask(dir_.filePath("rt/none/session.sock"),"capabilities",{},error);
  QCOMPARE(error.code,QString("client_unavailable"));QVERIFY(!error.details.contains("outcomeUnknown"));
 }
 void clientRefusesWithoutLocalPaths() {
  const auto putgd=qEnvironmentVariable("PUTGD_BINARY");
  if(putgd.isEmpty())QSKIP("PUTGD_BINARY is not set");
  QProcess client;auto environment=QProcessEnvironment::systemEnvironment();environment.remove("DBUS_SESSION_BUS_ADDRESS");environment.insert("XDG_RUNTIME_DIR",dir_.filePath("runtime"));
  client.setProcessEnvironment(environment);client.start(putgd,{"--upload","--","relative.txt"});QVERIFY(client.waitForFinished(20000));
  QCOMPARE(client.exitCode(),1);QVERIFY(client.readAllStandardError().contains("no local path"));
  // The encrypted entry's command line (#2119) is read the same way; an unknown option is a usage error.
  client.start(putgd,{"--upload","--encrypt","--","relative.txt"});QVERIFY(client.waitForFinished(20000));
  QCOMPARE(client.exitCode(),1);QVERIFY(client.readAllStandardError().contains("no local path"));
  client.start(putgd,{"--upload","--sealed","--","/a"});QVERIFY(client.waitForFinished(20000));
  QCOMPARE(client.exitCode(),2);QVERIFY(client.readAllStandardError().contains("Usage: putgd --upload [--encrypt] --"));
 }
};
QTEST_GUILESS_MAIN(FileUploadsContract)
#include "test_file_uploads.moc"
