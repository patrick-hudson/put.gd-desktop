#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include "encrypt/EncryptCrypto.h"
#include "encrypt/EncryptPage.h"
#include "app/EncryptCheck.h"
#include "core/EncryptJob.h"
#include "app/DestinationStatus.h"
#include "app/SetupService.h"
#include "app/LocalServer.h"
#include "app/HistoryService.h"
#include "core/HistoryStore.h"
#include "core/ByteSize.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <future>
#include <atomic>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUuid>
#include <QSqlQuery>
#include <QSqlDatabase>
using namespace putgd;using namespace putgd::test;
namespace {
// A destination that keeps what it was sent, by name, and serves it under one public folder:
// the encrypted page and its data file are read back from here as a browser would get them.
class KeepingProvider final:public StorageProvider {
public:
 OpaqueProvider storage;mutable QMutex mutex;QHash<QString,QByteArray> files;QString encryptUnavailable;bool encryptSplit=true,privateUploads=false;int failNext=0;QString linkBase=QStringLiteral("https://files.example.invalid/f/");
 // Like SFTP: an upload journals its temporary file through the checkpoint first, and refuses without one.
 bool requireCheckpoint=false;std::atomic_bool checkpointAnswered{false};QStringList revisionsSeen;
 int maximumConcurrentRequests(const Destination&) const override {return concurrency;}
 int concurrency=1;
 QStringList refusedTypes,acceptedTypes;bool serverNames=false;
 ProviderCapabilities capabilities(const Destination& d) const override {auto c=storage.capabilities(d);c.encryptUnavailable=encryptUnavailable;c.encryptSplit=encryptSplit;c.privateUploads=privateUploads;c.refusedTypes=refusedTypes;c.acceptedTypes=acceptedTypes;if(serverNames)c.serverNamesObjects=true;return c;}
 QString serializationKey(const Destination& d,const QJsonObject& o,const QString& n) const override {return storage.serializationKey(d,o,n);}
 Error validateSettings(const QJsonObject& s) const override {return storage.validateSettings(s);}
 void checkName(const Destination& d,const QString& n,std::function<void(NameCheck)> cb,std::shared_ptr<std::atomic_bool> c={}) override {storage.checkName(d,n,cb,c);}
 void upload(const UploadRequest& r,std::function<void(UploadResult)> cb) override {
  {QMutexLocker lock(&mutex);revisionsSeen.append(r.destination.profileRevision);if(failNext>0){--failNext;cb({"failed",{},{"fixture_failed","Synthetic failure",{}}});return;}}
  if(requireCheckpoint) {
   if(!r.checkpoint){cb({"failed",{},{"checkpoint_failed","This request keeps no journal",{}}});return;}
   std::promise<Error> acked;r.checkpoint({{"schemaVersion",1},{"temporary","synthetic"}},[&acked](Error e){acked.set_value(e);});
   if(acked.get_future().get()){cb({"failed",{},{"checkpoint_failed","Checkpoint refused",{}}});return;}
   checkpointAnswered=true;
  }
  QFile file(r.artifact.path);QByteArray bytes;if(file.open(QIODevice::ReadOnly))bytes=file.readAll();
  storage.upload(r,[this,r,bytes,cb](UploadResult result){
   if(result.status=="uploaded"){QMutexLocker lock(&mutex);files.insert(r.candidate,bytes);result.receipt.directUrl=linkBase+r.candidate;}
   cb(result);
  });
 }
 void stat(const StorageReceipt& r,std::function<void(StatResult)> cb) override {storage.stat(r,cb);}
 // A reconciled upload answers with this destination's own link, as its upload would have.
 void reconcile(const UploadRequest& r,std::function<void(StatResult)> cb) override {storage.reconcile(r,[this,r,cb](StatResult stat){if(stat.status=="own")stat.receipt.directUrl=linkBase+r.candidate;cb(stat);});}
 void remove(const DeleteRequest& r,DurableCheckpoint d,std::function<void(DeleteResult)> cb) override {storage.remove(r,d,cb);}
 QByteArray file(const QString& name) const {QMutexLocker lock(&mutex);return files.value(name);}
 int count() const {QMutexLocker lock(&mutex);return int(files.size());}
};
// A stand-in for putgd-cli --encrypt-job: reads the request, sets $page to its page path, then runs `body`.
QString encryptHelper(const QTemporaryDir& dir,const QString& body) {
 const auto path=dir.filePath("helper.sh");QFile script(path);
 if(!script.open(QIODevice::WriteOnly))return {};
 script.write(("#!/bin/sh\nrequest=$(cat)\npage=$(printf '%s' \"$request\" | sed -n 's/.*\"page\":\"\\([^\"]*\\)\".*/\\1/p')\n"+body).toUtf8());script.close();
 QFile::setPermissions(path,QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);return path;
}
Artifact input(const QTemporaryDir& dir) {Artifact file;file.path=fixture(dir.path(),"in.txt","plain");file.bytes=5;file.name="in.txt";file.mime="text/plain";return file;}
QByteArray read(const QString& path) {QFile file(path);return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();}
// Every History record (the projection agents and the window read), raw.
QByteArray rawHistory(const QString& path){QByteArray out;{auto db=QSqlDatabase::addDatabase("QSQLITE","raw-history");db.setDatabaseName(path);if(db.open()){QSqlQuery q(db);if(q.exec("SELECT data FROM history"))while(q.next())out+=q.value(0).toByteArray();}db.close();}QSqlDatabase::removeDatabase("raw-history");return out;}
QByteArray pattern(qint64 size) {QByteArray out(size,'\0');for(qint64 i=0;i<size;++i)out[i]=char((i*131+17)%253);return out;}
// Opens an encrypted page as a recipient would: the page, and for the split form its data file beside it.
Error open(const KeepingProvider& provider,const QString& link,const QString& passphrase,QByteArray& plain,encrypt::Meta& meta) {
 const auto hash=link.indexOf('#');if(hash<0)return {"no_key","no key",{}};
 const auto name=QUrl(link.left(hash)).fileName();encrypt::ParsedPage parsed;
 if(auto e=encrypt::parsePage(provider.file(name),parsed))return e;
 const auto container=parsed.split?provider.file(parsed.bin):QByteArray::fromBase64(parsed.base64);
 QBuffer input;input.setData(container);input.open(QIODevice::ReadOnly);plain.clear();
 return encrypt::open(input,container.size(),encrypt::keyFromFragment(link.mid(hash)),passphrase,[&plain](const char* d,qint64 n){plain.append(d,n);return true;},&meta);
}
struct Fixture {
 QTemporaryDir dir;ProviderRegistry registry;std::shared_ptr<KeepingProvider> provider=std::make_shared<KeepingProvider>();
 std::unique_ptr<SettingsService> settings;Source source;std::unique_ptr<OperationService> operations;
 QString checkState="passed",passphrase;
 explicit Fixture(const QJsonObject& encrypt,const QString& sharing={}) {
  registry.add("opaque",provider);provider->privateUploads=sharing=="private";
  settings=std::make_unique<SettingsService>(dir.filePath("config.json"),[this](auto id,auto value){return registry.validate(id,value);});
  auto doc=configuration(dir.path());auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();if(!encrypt.isEmpty())profile["encrypt"]=encrypt;profiles[0]=profile;doc["profiles"]=profiles;
  if(!sharing.isEmpty())doc["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId","test"},{"publicationMode",sharing}};
  if(!settings->save(doc,{}))qFatal("settings");
  operations=std::make_unique<OperationService>(dir.filePath("data"),*settings,registry,source);
  operations->setEncryptHelperForTesting(QStringLiteral(PUTGD_CLI_PATH));
  operations->setEncryptHooks([this](const QString&,const QJsonObject&){return QJsonObject{{"state",checkState},{"reason","Synthetic check refusal."}};},[this](const QString&,const QJsonObject&){return passphrase;});
 }
 // Uploads one file and waits until its operation ends; returns the operation.
 Operation upload(const QByteArray& bytes,const QString& name,const QJsonObject& encrypt={}) {
  const auto path=fixture(dir.path(),name,bytes);QString id;
  operations->uploadFiles({path},"test",{},[&](Error e,QJsonObject r){if(!e)id=r["operationId"].toString();else id="error:"+e.code;},"report",encrypt);
  if(!waitFor([&]{return !id.isEmpty();},10000)||id.startsWith("error:"))return {};
  HistoryStore journal(operations->databasePath());
  (void)waitFor([&]{return !journal.operation(id).active()&&operations->diagnostics()["activeOperations"].toInt()==0;},120000);
  return journal.operation(id);
 }
 QJsonObject detail(const QString& id) {HistoryStore journal(operations->databasePath());return journal.detail(id);}
 // Upload files…'s answer for one file: the refusal, or Error{} once an operation was accepted.
 Error refusal(const QByteArray& bytes,const QString& name,const QJsonObject& encrypt={}) {
  const auto path=fixture(dir.path(),name,bytes);
  // The answer is kept by the callback itself: one arriving after a timeout writes nothing of this frame's.
  struct Answer {Error error;std::atomic_bool done{false};};auto answer=std::make_shared<Answer>();
  operations->uploadFiles({path},"test",{},[answer](Error e,QJsonObject){answer->error=e;answer->done=true;},"report",encrypt);
  if(!waitFor([&]{return answer->done.load();},10000))return {"test_timeout","No answer to Upload files",{}};
  if(!answer->error&&!waitFor([&]{return operations->diagnostics()["activeOperations"].toInt()==0;},120000))return {"test_timeout","The upload didn't finish",{}};
  return answer->error;
 }
 // A second saved destination, on its own provider, that encrypts and has no limit.
 std::shared_ptr<KeepingProvider> addRoomy() {
  auto roomy=std::make_shared<KeepingProvider>();registry.add("roomy",roomy);
  auto doc=settings->document();auto profiles=doc["profiles"].toArray();
  profiles.append(QJsonObject{{"id","roomy"},{"label","Roomy"},{"provider","roomy"},{"settings",QJsonObject{{"workspace","fixture-workspace"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}},{"encrypt",QJsonObject{{"mode","on"}}}});
  doc["profiles"]=profiles;if(!settings->save(doc,settings->revision()))qFatal("settings");return roomy;
 }
 // Several files in one upload.
 Operation uploadAll(const QStringList& names) {
  QStringList paths;for(const auto& name:names)paths.append(fixture(dir.path(),name,name.toUtf8()));QString id;
  operations->uploadFiles(paths,"test",{},[&](Error e,QJsonObject r){id=e?"error:"+e.code:r["operationId"].toString();},"report");
  if(!waitFor([&]{return !id.isEmpty();},10000)||id.startsWith("error:"))return {};
  HistoryStore journal(operations->databasePath());
  (void)waitFor([&]{return !journal.operation(id).active()&&operations->diagnostics()["activeOperations"].toInt()==0;},120000);
  return journal.operation(id);
 }
};
// Serves what the provider keeps at http://127.0.0.1:<port>/f/<name> as text/html, as a link
// address would, with `extra` bytes after it; a probe on this computer may use plain http.
struct LinkServer {
 const KeepingProvider& provider;QByteArray extra;int listener=-1;quint16 port=0;std::thread thread;std::atomic_bool stop{false};
 LinkServer(const KeepingProvider& keeping,QByteArray more):provider(keeping),extra(std::move(more)) {
  listener=::socket(AF_INET,SOCK_STREAM,0);sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
  socklen_t size=sizeof(address);
  if(::bind(listener,reinterpret_cast<sockaddr*>(&address),size)!=0||::listen(listener,8)!=0||::getsockname(listener,reinterpret_cast<sockaddr*>(&address),&size)!=0)return;
  port=ntohs(address.sin_port);
  thread=std::thread([this]{while(!stop){const int client=::accept(listener,nullptr,nullptr);if(client<0)break;
   QByteArray request;char chunk[4096];while(!request.contains("\r\n\r\n")){const auto n=::read(client,chunk,sizeof(chunk));if(n<=0)break;request.append(chunk,n);}
   const auto target=request.split(' ').value(1);const auto body=provider.file(QString::fromLatin1(target.mid(target.lastIndexOf('/')+1)))+extra;
   const auto reply="HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: "+QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body;
   for(qsizetype sent=0;sent<reply.size();){const auto n=::send(client,reply.constData()+sent,size_t(reply.size()-sent),MSG_NOSIGNAL);if(n<=0)break;sent+=n;}
   ::close(client);}});
 }
 QString base() const {return QStringLiteral("http://127.0.0.1:%1/f/").arg(port);}
 ~LinkServer(){stop=true;::shutdown(listener,SHUT_RDWR);::close(listener);if(thread.joinable())thread.join();}
};
// A Test through SetupService whose destination test is held until `complete` is called, and
// whose encrypted-link check is held until `encryptDone` is.
struct HeldTest {
 Fixture fixture{QJsonObject{}};CredentialStore secrets;DestinationStatus status{fixture.dir.filePath("destinations.json"),*fixture.settings};
 std::function<void(Error)> complete;std::function<void(QJsonObject)> encryptDone;int checks=0;
 SetupService setup{*fixture.settings,secrets,[this](const QString&,const QJsonObject&,auto reply){complete=std::move(reply);}};
 QString id;
 HeldTest() {setup.setDestinationStatus(&status);setup.setEncryptChecker([this](const QString&,const QJsonObject&,std::shared_ptr<std::atomic_bool>,std::function<void(QJsonObject)> done){++checks;encryptDone=std::move(done);});}
 QJsonObject job() {QJsonObject out;setup.inspect(id,[&out](Error,QJsonObject value){out=value;});return out;}
};
}
// Encrypted links (#2079) through the upload pipeline: what is sent, the link, Retry and History.
class EncryptedUploadsTest:public QObject {
 Q_OBJECT
private slots:
 void initTestCase() {QVERIFY(QFileInfo(QStringLiteral(PUTGD_CLI_PATH)).isExecutable());}
 // A destination set to encrypt uploads an encrypted page under a random name; its link carries the
 // key after #, opens to the file with its name, and is what History and the clipboard copy.
 void encryptedUploadSendsOnlyThePage() {
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto bytes=QByteArray("a secret capture, not for the bucket\n");
  const auto op=f.upload(bytes,"Screen-Capture-secret.txt");
  QCOMPARE(op.stateName(),QString("completed"));const auto item=op.items.first();
  QVERIFY(item.encrypted());QCOMPARE(item.encrypt["form"].toString(),QString("inline"));QVERIFY(!item.encrypt["passphrase"].toBool());
  QVERIFY2(QRegularExpression("^[A-Za-z0-9]{12}\\.html$").match(item.candidate).hasMatch(),qPrintable(item.candidate));
  QCOMPARE(f.provider->count(),1);QVERIFY(!f.provider->file(item.candidate).contains("secret"));
  // #2405: the size checked before upload is never smaller than the page sent, and only the meta record's room apart.
  const auto bound=encrypt::encryptedSize(bytes.size(),false);const auto sentPage=f.provider->file(item.candidate).size();
  QVERIFY2(sentPage<=bound.page&&bound.page-sentPage<=(encrypt::maximumMetaBytes+4)*4/3+4,qPrintable(QString("%1 %2").arg(sentPage).arg(bound.page)));QCOMPARE(bound.data,qint64(0));
  // The artifact is still the file: previews and local copies use it.
  QCOMPARE(item.artifact.name,QString("Screen-Capture-secret.txt"));
  const auto link=item.link();QVERIFY(link.startsWith(item.receipt.directUrl+"#v1."));QCOMPARE(link.size(),item.receipt.directUrl.size()+47);
  QByteArray plain;encrypt::Meta meta;const auto e=open(*f.provider,link,{},plain,meta);QVERIFY2(!e,qPrintable(e.message));
  QCOMPARE(plain,bytes);QCOMPARE(meta.name,QString("Screen-Capture-secret.txt"));QCOMPARE(meta.type,item.artifact.mime);
  QVERIFY(f.source.copiedTexts.contains(link));
  const auto record=f.detail(item.artifact.id);QCOMPARE(record["link"].toString(),link);QVERIFY(record["encrypted"].toBool());
  QVERIFY(!record["encrypt"].toObject()["page"].toObject().contains("path"));
  // The public operation keeps the private files private.
  QVERIFY(!op.publicJson()["items"].toArray()[0].toObject()["encrypt"].toObject()["page"].toObject().contains("path"));
 }
 // The upload's own choice beats the destination's, both ways.
 // One upload's encrypted links keep their keys on either clipboard setting. With "list" they are copied
 // once, in file order, whatever order the files finish in (#2127); with each_link each is copied on its own
 // as its file finishes (#2289). A file that failed adds no link, and the recorded count is what the
 // clipboard commits held.
 void oneUploadsEncryptedLinksFollowTheClipboardSetting_data() {QTest::addColumn<QString>("mode");QTest::newRow("each-link")<<QString("each_link");QTest::newRow("list")<<QString("list");}
 void oneUploadsEncryptedLinksFollowTheClipboardSetting() {
  QFETCH(QString,mode);Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  auto doc=f.settings->document();auto limits=doc["limits"].toObject();limits["concurrentUploads"]=3;doc["limits"]=limits;
  auto prefs=doc["preferences"].toObject();prefs["uploadClipboardBehavior"]=mode;doc["preferences"]=prefs;QVERIFY(f.settings->save(doc,f.settings->revision()));
  f.provider->concurrency=3;f.provider->storage.dispatcher=this;f.provider->storage.deferUploads=true;f.provider->failNext=1;
  // A failed check below still lets every held transfer finish, so the fixture tears down.
  // Completions queued meanwhile are drained inside the wait, so none is left blocked.
  auto drain=qScopeGuard([&]{f.provider->storage.deferUploads=false;(void)waitFor([&]{while(!f.provider->storage.completions.isEmpty())f.provider->storage.completions.takeFirst()();return f.operations->diagnostics()["activeOperations"].toInt()==0;},30000);});
  QStringList paths;for(const auto* name:{"a.txt","b.txt","c.txt","d.txt"})paths.append(fixture(f.dir.path(),name,QByteArray("synthetic ")+name));
  QString id;f.operations->uploadFiles(paths,"test",{},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));id=r["operationId"].toString();},"report",{});
  // Three transfers wait (the fourth file failed at once); they finish last first.
  PUTGD_TRY_COMPARE(f.provider->storage.completions.size(),3);
  while(!f.provider->storage.completions.isEmpty())f.provider->storage.completions.takeLast()();
  HistoryStore journal(f.operations->databasePath());
  PUTGD_TRY_VERIFY(!journal.operation(id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0);
  const auto op=journal.operation(id);QStringList links;int failed=0;
  for(const auto& item:op.items){if(item.uploadStatus=="failed"){++failed;QVERIFY(item.link().isEmpty()||!item.linkAvailable());continue;}QVERIFY(item.encrypted());QVERIFY(item.link().contains("#v1."));links.append(item.link());}
  QCOMPARE(failed,1);QCOMPARE(links.size(),3);
  QCOMPARE(op.copy["copied"].toInt(),3);QCOMPARE(op.copy["links"].toInt(),3);QVERIFY(op.copy["encrypted"].toBool());
  if(mode=="list"){QCOMPARE(f.source.copiedTexts,QStringList{links.join('\n')});QVERIFY(!op.copy.contains("separately"));return;}
  // each_link: three copies, each one whole link with its key, never a list.
  QCOMPARE(f.source.copiedTexts.size(),3);for(const auto& text:f.source.copiedTexts)QVERIFY2(!text.contains('\n')&&links.contains(text),qPrintable(text));
  auto copied=f.source.copiedTexts;copied.sort();links.sort();QCOMPARE(copied,links);QVERIFY(op.copy["separately"].toBool());
 }
 void perUploadChoiceOverridesTheDestination() {
  Fixture off({});PUTGD_TRY_VERIFY(off.operations->ready());
  auto op=off.upload("plain","a.txt",{{"enabled",true}});QVERIFY(op.items.first().encrypted());
  Fixture on({{"mode","on"}});PUTGD_TRY_VERIFY(on.operations->ready());
  op=on.upload("plain","b.txt",{{"enabled",false}});QVERIFY(op.items.first().encrypt.isEmpty());QCOMPARE(on.provider->file("b.txt"),QByteArray("plain"));
 }
 // Encrypting that was asked for and can't happen here never uploads the file unencrypted.
 void encryptingThatCantHappenUploadsNothing_data() {
  QTest::addColumn<QString>("check");QTest::addColumn<QString>("unavailable");QTest::addColumn<QString>("mode");QTest::addColumn<QString>("code");
  QTest::newRow("untested")<<"untested"<<""<<"on"<<"encrypt_check_required";
  QTest::newRow("check-failed")<<"failed"<<""<<"on"<<"encrypt_check_required";
  QTest::newRow("destination-type")<<"passed"<<"Proton Drive already encrypts files end to end."<<"on"<<"encrypt_unavailable";
  QTest::newRow("passphrase-not-loaded")<<"passed"<<""<<"passphrase"<<"encrypt_passphrase_locked";
 }
 void encryptingThatCantHappenUploadsNothing() {
  QFETCH(QString,check);QFETCH(QString,unavailable);QFETCH(QString,mode);QFETCH(QString,code);
  QJsonObject encrypt{{"mode",mode}};if(mode=="passphrase")encrypt["passphraseCredentials"]=QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}};
  Fixture f(encrypt);f.checkState=check;f.provider->encryptUnavailable=unavailable;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("must stay home","c.txt");
  QCOMPARE(op.items.first().uploadStatus,QString("failed"));QCOMPARE(op.items.first().error.code,code);QCOMPARE(f.provider->count(),0);
  // Once what refused it is put right, Retry encrypts it and sends the page, never the file.
  f.checkState="passed";f.provider->encryptUnavailable.clear();f.passphrase="put right";
  bool accepted=false;f.operations->retry(op.id,[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.message));accepted=true;});PUTGD_TRY_VERIFY(accepted);
  HistoryStore journal(f.operations->databasePath());PUTGD_TRY_COMPARE(journal.operation(op.id).items.first().uploadStatus,QString("uploaded"));
  const auto item=journal.operation(op.id).items.first();QVERIFY(item.encrypted());QCOMPARE(f.provider->count(),1);QVERIFY(f.provider->file(item.candidate).startsWith("<!doctype html>"));
 }
 // #2118: an upload that can't encrypt because the destination's check hasn't passed names the
 // destination, says why, and points at Test upload and link; one that asks to encrypt from
 // putgd-cli or MCP is refused before anything is sent, and none is once the check passed.
 void checkRequiredSaysWhyAndWhatToDo_data() {
  QTest::addColumn<QString>("check");QTest::addColumn<QString>("says");
  QTest::newRow("untested")<<"untested"<<"needs one passed Test upload and link before it can encrypt. It checks that encrypted pages open over https (or over http on this computer). Select it in Destinations → %1.";
  QTest::newRow("changed")<<"changed"<<"changed after its encrypted-page check. Select Test upload and link in Destinations → %1 again.";
  QTest::newRow("failed")<<"failed"<<"didn't pass the encrypted-page check: Synthetic check refusal. Fix that, then select Test upload and link in Destinations → %1.";
 }
 void checkRequiredSaysWhyAndWhatToDo() {
  QFETCH(QString,check);QFETCH(QString,says);
  Fixture f({{"mode","on"}});f.checkState=check;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto label=f.settings->snapshot().profiles.value("test").value("label").toString();QVERIFY(!label.isEmpty());says=says.arg(label);
  const auto refusal=f.operations->encryptRefusal(QString::fromLatin1(OperationService::fileManagerAction),"test");
  QCOMPARE(refusal.code,QString("encrypt_check_required"));QCOMPARE(refusal.message,label+" "+says+" Or upload it without encryption.");
  const auto op=f.upload("must stay home","w.txt");
  QCOMPARE(op.items.first().error.code,QString("encrypt_check_required"));QCOMPARE(op.items.first().error.message,label+" "+says+" Or turn off Encrypt to upload it as an ordinary link.");
  QCOMPARE(f.provider->count(),0);
  f.checkState="passed";QVERIFY(!f.operations->encryptRefusal(QString::fromLatin1(OperationService::fileManagerAction),"test"));
 }
 // #2118, through the session socket as putgd-cli and MCP send them: a request that asks to encrypt
 // where the check hasn't passed gets its error envelope, and no operation, History row or capture
 // starts. Another installation is refused for that first; a recording asking to encrypt keeps its
 // own invalid_request.
 void encryptRequestsAreRefusedAtTheSocket() {
  Fixture f({});f.checkState="untested";f.operations->setInstallation("appimage");PUTGD_TRY_VERIFY(f.operations->ready());
  HistoryService history(*f.operations);LocalServer server(*f.settings,*f.operations,history);QVERIFY(server.listen(f.dir.filePath("runtime")));
  const auto call=[&](const QString& method,const QJsonObject& params){auto answer=std::make_shared<std::pair<bool,Error>>();
   server.dispatch({{"schemaVersion",1},{"requestId","encrypt-refusal"},{"session",server.socketPath()},{"method",method},{"params",params}},[answer](Error e,QJsonObject){answer->first=true;answer->second=e;});
   (void)waitFor([&]{return answer->first;});return answer->second;};
  const auto path=fixture(f.dir.path(),"r.txt","stays home");const QJsonObject encrypt{{"enabled",true}};
  const auto says=QString("Synthetic opaque provider needs one passed Test upload and link before it can encrypt.");
  auto e=call("upload.files",{{"paths",QJsonArray{path}},{"profileId","test"},{"encrypt",encrypt}});
  QCOMPARE(e.code,QString("encrypt_check_required"));QVERIFY2(e.message.startsWith(says),qPrintable(e.message));QVERIFY(e.message.endsWith("Or upload it without encryption."));
  e=call("upload.files",{{"paths",QJsonArray{path}},{"encrypt",encrypt}});QCOMPARE(e.code,QString("encrypt_check_required"));
  e=call("upload.files",{{"paths",QJsonArray{path}},{"installation","system"},{"encrypt",encrypt}});QCOMPARE(e.code,QString("installation_mismatch"));
  e=call("action.invoke",{{"action","region"},{"encrypt",true}});QCOMPARE(e.code,QString("encrypt_check_required"));QVERIFY(e.message.startsWith(says));
  e=call("action.invoke",{{"action","record"},{"encrypt",true}});QCOMPARE(e.code,QString("invalid_request"));
  QCOMPARE(f.source.reads,0);QCOMPARE(f.operations->diagnostics()["activeOperations"].toInt(),0);
  HistoryStore journal(f.operations->databasePath());QCOMPARE(journal.list({}).total,qint64(0));QCOMPARE(f.provider->count(),0);
 }
 // #2464: a capture asking to encrypt where the destination can never encrypt (the Capture region
 // (encrypted) hotkey, or putgd-cli and MCP) is refused before the selector opens, with the
 // destination's reason, as a destination rule: nothing is read, no operation or History row starts.
 void captureWhereEncryptingCantWorkIsRefusedBeforeCapturing() {
  Fixture f({});f.provider->encryptUnavailable="Catbox serves HTML files as plain text, so an encrypted page can't open there.";
  for(const auto& check:{"untested","passed"}) {
   f.checkState=check;PUTGD_TRY_VERIFY(f.operations->ready());
   HistoryService history(*f.operations);LocalServer server(*f.settings,*f.operations,history);QVERIFY(server.listen(f.dir.filePath(QStringLiteral("runtime-")+check)));
   for(const auto& action:{"region","window","desktop","edit"}) {
    auto answer=std::make_shared<std::pair<bool,Error>>();
    server.dispatch({{"schemaVersion",1},{"requestId","encrypt-capture"},{"session",server.socketPath()},{"method","action.invoke"},{"params",QJsonObject{{"action",action},{"encrypt",true}}}},[answer](Error e,QJsonObject){answer->first=true;answer->second=e;});
    QVERIFY(waitFor([&]{return answer->first;}));const auto e=answer->second;
    QCOMPARE(e.code,QString("encrypt_unavailable"));QVERIFY2(isRuleRefusal(e),qPrintable(action));QVERIFY(!otherUploadsFixes(e.details));
    QCOMPARE(e.message,f.provider->encryptUnavailable+" Or upload it without encryption.");QCOMPARE(e.details["profileId"].toString(),QString("test"));
   }
  }
  QCOMPARE(f.source.reads,0);QCOMPARE(f.operations->diagnostics()["activeOperations"].toInt(),0);
  HistoryStore journal(f.operations->databasePath());QCOMPARE(journal.list({}).total,qint64(0));QCOMPARE(f.provider->count(),0);
 }
 // Another installation's file-manager entry is refused as installation_mismatch before anything
 // about this resident's destinations, so it never learns or opens them.
 void anotherInstallationIsRefusedBeforeTheCheck() {
  Fixture f({{"mode","on"}});f.checkState="untested";f.operations->setInstallation("appimage");PUTGD_TRY_VERIFY(f.operations->ready());
  const auto files=QString::fromLatin1(OperationService::fileManagerAction);
  QCOMPARE(f.operations->encryptRefusal(files,"test","system").code,QString("installation_mismatch"));
  QCOMPARE(f.operations->encryptRefusal(files,"test","appimage").code,QString("encrypt_check_required"));
  QCOMPARE(f.operations->encryptRefusal(files,"test").code,QString("encrypt_check_required"));
 }
 // #2136: file managers hide Upload encrypted with put.gd only where encrypting can't work
 // whatever is tested: a destination that can't serve an encrypted page, or none at all. An
 // untested destination shows it (choosing it opens the check, #2118). Choosing a hidden one
 // anyway, from a file manager that can't hide it, is refused before anything is copied.
 void encryptedEntryHidesOnlyWhereEncryptingCantWork() {
  Fixture f({{"mode","on"}});f.checkState="untested";f.operations->setInstallation("appimage");PUTGD_TRY_VERIFY(f.operations->ready());
  const auto files=QString::fromLatin1(OperationService::fileManagerAction);
  auto state=f.operations->encryptedEntryState();
  QVERIFY(state["shown"].toBool());QVERIFY(!state.contains("reason"));
  QCOMPARE(state["profileId"].toString(),QString("test"));QCOMPARE(state["provider"].toString(),QString("opaque"));
  QCOMPARE(f.operations->capabilities()["uploadFiles"].toObject()["encryptedEntry"].toObject(),state);
  QCOMPARE(f.operations->encryptRefusal(files,{},"appimage").code,QString("encrypt_check_required"));
  // Proton Drive, Nextcloud, SFTP without a Link address: hidden, tested or not.
  f.provider->encryptUnavailable="Proton Drive already encrypts files end to end.";
  for(const auto& check:{"untested","passed"}) {
   f.checkState=check;state=f.operations->encryptedEntryState();
   QVERIFY(!state["shown"].toBool());QCOMPARE(state["reason"].toString(),QString("encrypt_unavailable"));
   QCOMPARE(state["message"].toString(),f.provider->encryptUnavailable);QCOMPARE(state["provider"].toString(),QString("opaque"));
   // Encrypted links is on for this destination, so Upload with put.gd would encrypt too.
   auto refusal=f.operations->encryptRefusal(files,{},"appimage");
   QCOMPARE(refusal.code,QString("encrypt_unavailable"));QCOMPARE(refusal.message,QString("Proton Drive already encrypts files end to end. Turn off Encrypted links for this destination."));
   QCOMPARE(refusal.details["profileId"].toString(),QString("test"));
   // putgd-cli and MCP send no installation, and can still upload without encryption.
   QCOMPARE(f.operations->encryptRefusal(files).message,QString("Proton Drive already encrypts files end to end. Or upload it without encryption."));
  }
  // With Encrypted links off, Upload with put.gd uploads plainly, so the refusal names it.
  {
   Fixture off({});off.provider->encryptUnavailable="Proton Drive already encrypts files end to end.";off.operations->setInstallation("appimage");PUTGD_TRY_VERIFY(off.operations->ready());
   QCOMPARE(off.operations->encryptRefusal(files,{},"appimage").message,QString("Proton Drive already encrypts files end to end. Select Upload with put.gd instead."));
  }
  // #2464: a capture is refused the same way before it captures, as a destination rule.
  {const auto capture=f.operations->encryptRefusal("region");QCOMPARE(capture.code,QString("encrypt_unavailable"));QVERIFY(isRuleRefusal(capture));
   QCOMPARE(capture.message,QString("Proton Drive already encrypts files end to end. Or upload it without encryption."));}
  f.provider->encryptUnavailable.clear();state=f.operations->encryptedEntryState();
  QVERIFY(state["shown"].toBool());QVERIFY(!f.operations->encryptRefusal(files,{},"appimage"));
  // No destination at all: hidden, and Upload with put.gd says to add one.
  QVERIFY(f.settings->save(configuration(f.dir.path(),true),f.settings->revision()));
  state=f.operations->encryptedEntryState();
  QCOMPARE(state,(QJsonObject{{"shown",false},{"reason","no_destination"}}));
 }
 // Council 2026-12-02: Upload encrypted files… (Upload clipboard's ▾, the tray, ui.show uploadFiles encrypt) shows
 // and opens exactly as the file manager's encrypted entry does. Where the destination's check hasn't passed it
 // opens that destination's Encrypted links card and no picker, so no file can be chosen into an unencrypted upload;
 // where encrypting can't work it opens nothing. A route that can take no files opens neither picker.
 void uploadFilesOpensWhatTheFileManagerEntryWould() {
  Fixture f({{"mode","on"}});f.checkState="untested";PUTGD_TRY_VERIFY(f.operations->ready());
  HistoryService history(*f.operations);LocalServer server(*f.settings,*f.operations,history);QVERIFY(server.listen(f.dir.filePath("runtime")));
  QStringList views;server.setUiActivation([&](const QString& view,std::function<void(Error)> done){views.append(view);done({});});
  const auto show=[&](const QJsonObject& params){auto answer=std::make_shared<std::pair<bool,Error>>();
   server.dispatch({{"schemaVersion",1},{"requestId","upload-files"},{"session",server.socketPath()},{"method","ui.show"},{"params",params}},[answer](Error e,QJsonObject){answer->first=true;answer->second=e;});
   (void)waitFor([&]{return answer->first;});return answer->second;};
  const QJsonObject encrypted{{"view","uploadFiles"},{"encrypt",true}},plain{{"view","uploadFiles"}};
  QVERIFY(f.operations->encryptedEntryState()["shown"].toBool());
  auto e=show(encrypted);QCOMPARE(e.code,QString("encrypt_check_required"));QCOMPARE(views,QStringList{"encryptedLinks:test"});
  f.checkState="passed";views.clear();QVERIFY(!show(encrypted));QCOMPARE(views,QStringList{"uploadFiles:encrypted"});
  views.clear();QVERIFY(!show(plain));QCOMPARE(views,QStringList{"uploadFiles"});
  // Where encrypting can't work the entry hides, and choosing it anyway opens nothing.
  f.provider->encryptUnavailable="Proton Drive already encrypts files end to end.";QVERIFY(!f.operations->encryptedEntryState()["shown"].toBool());
  views.clear();QCOMPARE(show(encrypted).code,QString("encrypt_unavailable"));QVERIFY(views.isEmpty());
  // No destination for the file manager's route: neither picker opens; ui.fileDialog's open is refused alike.
  QVERIFY(f.settings->save(configuration(f.dir.path(),true),f.settings->revision()));
  QCOMPARE(show(plain).code,QString("destination_required"));QCOMPARE(show(encrypted).code,QString("destination_required"));QVERIFY(views.isEmpty());
  QCOMPARE(f.provider->count(),0);QCOMPARE(f.operations->diagnostics()["activeOperations"].toInt(),0);
 }
 // #2145: where the destination can never encrypt (Proton Drive, Nextcloud, SFTP without a Link
 // address), the editor and recording review get no Encrypt toggle, only its reason for an agent;
 // the tray's encrypted row stays hidden and ui.encryptedLinks show opens nothing. A destination
 // that can encrypt keeps the toggle, tested or not.
 void encryptToggleHiddenWhereTheDestinationCantEncrypt() {
  Fixture f({});f.checkState="untested";PUTGD_TRY_VERIFY(f.operations->ready());
  const auto region=[&]{Operation op;op.action="region";op.settings=f.settings->snapshot();const auto profile=op.settings.profiles.value("test");
   op.destination={profile["provider"].toString(),"test",{},profile["settings"].toObject(),profile["credentials"].toObject()};return op;};
  auto toggle=f.operations->encryptToggle(region());
  QVERIFY(!toggle.isEmpty());QVERIFY(toggle.value("shown").toBool(true));QVERIFY(!toggle["available"].toBool());
  QVERIFY(f.operations->encryptUnavailableFor("test").isEmpty());
  HistoryService history(*f.operations);LocalServer server(*f.settings,*f.operations,history);QVERIFY(server.listen(f.dir.filePath("runtime")));
  QStringList opened;server.setUiActivation([&opened](const QString& view,std::function<void(Error)> done){opened.append(view);done({});});
  const auto show=[&]{auto answer=std::make_shared<std::pair<bool,Error>>();
   server.dispatch({{"schemaVersion",1},{"requestId","encrypted-links-show"},{"session",server.socketPath()},{"method","ui.encryptedLinks"},{"params",QJsonObject{{"action","show"},{"profileId","test"}}}},[answer](Error e,QJsonObject){answer->first=true;answer->second=e;});
   (void)waitFor([&]{return answer->first;});return answer->second;};
  QVERIFY(!show());QCOMPARE(opened,QStringList{"encryptedLinks:test"});
  const auto reason=QString("Proton Drive already encrypts files end to end.");f.provider->encryptUnavailable=reason;
  for(const auto& check:{"untested","passed"}) {
   f.checkState=check;toggle=f.operations->encryptToggle(region());
   QVERIFY(!toggle["shown"].toBool(true));QVERIFY(!toggle["available"].toBool());QVERIFY(!toggle["on"].toBool());QCOMPARE(toggle["reason"].toString(),reason);
   // The tray's Capture region (encrypted) shows only while encrypting is available or a check would make it so.
   const auto tray=f.operations->encryptStateFor("region");QVERIFY(!tray["available"].toBool());QVERIFY(!tray["checkRequired"].toBool());
   QCOMPARE(f.operations->encryptUnavailableFor("test"),reason);
   const auto refused=show();QCOMPARE(refused.code,QString("encrypt_unavailable"));QCOMPARE(refused.message,reason);QCOMPARE(opened.size(),1);
  }
  // A choice still on there (Encrypted links on, Link address cleared) keeps the toggle, checked, so Off is reachable.
 {Fixture on({{"mode","on"}});on.provider->encryptUnavailable="Encrypted links need a Link address for this destination.";PUTGD_TRY_VERIFY(on.operations->ready());
  Operation op;op.action="region";op.settings=on.settings->snapshot();const auto profile=op.settings.profiles.value("test");
  op.destination={profile["provider"].toString(),"test",{},profile["settings"].toObject(),profile["credentials"].toObject()};
  const auto kept=on.operations->encryptToggle(op);QVERIFY(kept.value("shown").toBool(true));QVERIFY(kept["on"].toBool());QVERIFY(!kept["available"].toBool());
  // Settings keeps that destination's card, so ui.encryptedLinks show opens it.
  HistoryService onHistory(*on.operations);LocalServer onServer(*on.settings,*on.operations,onHistory);QVERIFY(onServer.listen(on.dir.filePath("runtime")));
  QStringList onOpened;onServer.setUiActivation([&onOpened](const QString& view,std::function<void(Error)> done){onOpened.append(view);done({});});
  auto answer=std::make_shared<std::pair<bool,Error>>();
  onServer.dispatch({{"schemaVersion",1},{"requestId","encrypted-links-show-on"},{"session",onServer.socketPath()},{"method","ui.encryptedLinks"},{"params",QJsonObject{{"action","show"},{"profileId","test"}}}},[answer](Error e,QJsonObject){answer->first=true;answer->second=e;});
  QVERIFY(waitFor([&]{return answer->first;}));QVERIFY2(!answer->second,qPrintable(answer->second.code));QCOMPARE(onOpened,QStringList{"encryptedLinks:test"});}
 // A route that doesn't upload has no toggle at all.
  auto local=region();local.destination={};QVERIFY(f.operations->encryptToggle(local).isEmpty());
 }
 // Private sharing shows the entry (a setting to change, not the destination's type), and
 // choosing it says what to change before anything is copied. Upload with put.gd is named only
 // while the destination's Encrypted links is off: when it's on, that entry encrypts too.
 void privateSharingShowsTheEntryAndSaysWhy_data() {
  QTest::addColumn<QString>("mode");QTest::addColumn<QString>("instead");
  QTest::newRow("encrypted-links-on")<<"on"<<"turn off Encrypted links for this destination.";
  QTest::newRow("encrypted-links-off")<<"off"<<"select Upload with put.gd instead.";
 }
 void privateSharingShowsTheEntryAndSaysWhy() {
  QFETCH(QString,mode);QFETCH(QString,instead);
  Fixture f(mode=="off"?QJsonObject{}:QJsonObject{{"mode",mode}},"private");f.operations->setInstallation("appimage");PUTGD_TRY_VERIFY(f.operations->ready());
  QVERIFY(f.operations->encryptedEntryState()["shown"].toBool());
  const auto refusal=f.operations->encryptRefusal(QString::fromLatin1(OperationService::fileManagerAction),{},"appimage");
  QCOMPARE(refusal.code,QString("encrypt_needs_link"));
  QCOMPARE(refusal.message,"Encrypted files open only from their link, and Sharing is set to Private upload. Change Sharing in Settings → Save & share, or "+instead);
  // putgd-cli and MCP keep the general wording.
  QVERIFY(f.operations->encryptRefusal(QString::fromLatin1(OperationService::fileManagerAction)).message.endsWith("or turn off Encrypt to upload it privately."));
 }
 // A private upload gets no link, and an encrypted file opens only from its link: it is refused
 // before encrypting, never sent, and the editor's toggle says why.
 void privateUploadIsNeverEncrypted() {
  Fixture f({{"mode","on"}},"private");PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("no link to open it","p.txt");const auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("failed"));QCOMPARE(item.error.code,QString("encrypt_needs_link"));QVERIFY(item.error.message.contains("Private upload"));
  QVERIFY(item.encrypt.isEmpty());QCOMPARE(f.provider->count(),0);QCOMPARE(f.provider->storage.uploads.load(),0);
  // Encrypt off, the same upload goes out privately.
  const auto plain=f.upload("no link to open it","q.txt",{{"enabled",false}});QCOMPARE(plain.items.first().uploadStatus,QString("uploaded"));QCOMPARE(f.provider->count(),1);
 }
 // With a passphrase, the link alone opens nothing.
 void passphraseIsNeededBesideTheLink() {
  Fixture f({{"mode","passphrase"},{"passphraseCredentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}});
  f.passphrase="correct horse";PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("behind two locks","d.txt");const auto item=op.items.first();
  QVERIFY(item.encrypted());QVERIFY(item.encrypt["passphrase"].toBool());
  QByteArray plain;encrypt::Meta meta;
  QCOMPARE(open(*f.provider,item.link(),{},plain,meta).code,QString("encrypt_passphrase_required"));
  QCOMPARE(open(*f.provider,item.link(),"wrong",plain,meta).code,QString("encrypt_passphrase"));
  QVERIFY(!open(*f.provider,item.link(),"correct horse",plain,meta));QCOMPARE(plain,QByteArray("behind two locks"));
  QVERIFY(!QJsonDocument(op.toJson()).toJson().contains("correct horse"));
 }
 // A passphrase that came with the request (putgd-cli upload --passphrase-file) is never kept:
 // a Retry that still has to encrypt refuses rather than encrypt without it.
 void retryNeverEncryptsWithoutTheRequestsPassphrase() {
  Fixture f({{"mode","on"}});f.checkState="untested";PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("needs its passphrase","p.txt",{{"enabled",true},{"passphrase","given once"}});
  QCOMPARE(op.items.first().error.code,QString("encrypt_check_required"));QCOMPARE(op.encrypt["passphraseFrom"].toString(),QString("request"));
  QVERIFY(!QJsonDocument(op.toJson()).toJson().contains("given once"));
  f.checkState="passed";bool accepted=false;f.operations->retry(op.id,[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.message));accepted=true;});PUTGD_TRY_VERIFY(accepted);
  HistoryStore journal(f.operations->databasePath());PUTGD_TRY_COMPARE(journal.operation(op.id).items.first().error.code,QString("encrypt_passphrase_missing"));
  QCOMPARE(f.provider->count(),0);
 }
 // The Test check's requests carry the destination's settings revision like any other: a worker
 // refuses one without it, so the check never sends such a request (#2079, lab d69).
 // The destination the production check builds carries the accepted revision, and the provider
 // sees it on every request; an upload that journals (SFTP) gets its checkpoints answered.
 void encryptCheckSendsTheRevisionAndAnswersCheckpoints() {
  KeepingProvider provider;provider.requireCheckpoint=true;QTemporaryDir dir;
  const QJsonObject profile{{"provider","opaque"},{"settings",QJsonObject{{"workspace","w"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
  const auto destination=encryptCheckDestination("test",profile,"revision-7");
  QCOMPARE(destination.profileRevision,QString("revision-7"));QCOMPARE(destination.profileId,QString("test"));QCOMPARE(destination.providerId,QString("opaque"));
  const auto result=runEncryptCheck(provider,destination,dir.filePath("encrypt-check"),QStringLiteral(PUTGD_CLI_PATH),{});
  // Its link (an .invalid address) can't be opened, so the check fails after the upload.
  QCOMPARE(result["state"].toString(),QString("failed"));QCOMPARE(result["reason"].toString(),QString("Couldn't open the test page's link."));
  QCOMPARE(provider.storage.uploads.load(),1);QCOMPARE(provider.revisionsSeen,QStringList({"revision-7"}));QVERIFY(provider.checkpointAnswered);
 }
 // The probe passes only for exactly the page sent: one byte more, or more than any page, fails.
 void encryptCheckNeedsExactlyThePage_data() {
  QTest::addColumn<QByteArray>("extra");QTest::addColumn<QString>("state");
  QTest::newRow("exact")<<QByteArray()<<"passed";QTest::newRow("one byte more")<<QByteArray("x")<<"failed";QTest::newRow("larger than any page")<<QByteArray(2*1024*1024,'x')<<"failed";
 }
 void encryptCheckNeedsExactlyThePage() {
  QFETCH(QByteArray,extra);QFETCH(QString,state);
  KeepingProvider provider;QTemporaryDir dir;LinkServer server(provider,extra);QVERIFY(server.port);provider.linkBase=server.base();
  const QJsonObject profile{{"provider","opaque"},{"settings",QJsonObject{{"workspace","w"}}},{"credentials",QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}}};
  const auto result=runEncryptCheck(provider,encryptCheckDestination("test",profile,"revision-7"),dir.filePath("encrypt-check"),QStringLiteral(PUTGD_CLI_PATH),{});
  QCOMPARE(result["state"].toString(),state);
  if(state=="failed")QCOMPARE(result["reason"].toString(),QString("The destination changed the test page's bytes, so put.gd's encrypted links and albums can't open there."));
 }
 // A Test whose destination changed while it ran checks nothing for encrypted links: untested.
 void encryptCheckSkipsAConnectionChangedDuringTheTest() {
  HeldTest t;PUTGD_TRY_VERIFY(t.fixture.operations->ready());
  t.setup.start("testDestination","test",t.fixture.settings->revision(),{},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));t.id=r["setupId"].toString();});
  QVERIFY(t.complete);
  auto doc=t.fixture.settings->document();auto profiles=doc["profiles"].toArray();auto profile=profiles[0].toObject();
  profile["settings"]=QJsonObject{{"workspace","another-workspace"}};profiles[0]=profile;doc["profiles"]=profiles;QVERIFY(t.fixture.settings->save(doc,t.fixture.settings->revision()));
  t.complete({});
  PUTGD_TRY_COMPARE(t.job()["state"].toString(),QString("completed"));
  QCOMPARE(t.checks,0);QCOMPARE(t.job()["result"].toObject()["encrypt"].toObject()["state"].toString(),QString("untested"));
 }
 // A Cancel during the encrypted-link check, even one its answer doesn't show, ends the Test
 // cancelled; the connection it checked keeps its pass.
 void cancelDuringTheEncryptCheckCancelsTheTest() {
  HeldTest t;PUTGD_TRY_VERIFY(t.fixture.operations->ready());
  t.setup.start("testDestination","test",t.fixture.settings->revision(),{},[&](Error e,QJsonObject r){QVERIFY2(!e,qPrintable(e.message));t.id=r["setupId"].toString();});
  QVERIFY(t.complete);t.complete({});PUTGD_TRY_VERIFY(t.encryptDone);
  bool asked=false;t.setup.cancel(t.id,[&](Error,QJsonObject r){asked=r["cancelRequested"].toBool();});QVERIFY(asked);
  t.encryptDone({{"state","passed"},{"cleanup","removed"}});
  PUTGD_TRY_COMPARE(t.job()["state"].toString(),QString("failed"));
  const auto job=t.job();QCOMPARE(job["error"].toObject()["code"].toString(),QString("cancelled"));QCOMPARE(job["result"].toObject()["encrypt"].toObject()["state"].toString(),QString("cancelled"));
  QCOMPARE(t.status.publicJson()["test"].toObject()["state"].toString(),QString("passed"));
 }
 void encryptCheckNeedsTheSettingsRevision() {
  KeepingProvider provider;QTemporaryDir dir;
  const Destination destination{"opaque","test",{},QJsonObject{{"workspace","w"}},QJsonObject{{"mode","session"},{"reference",QJsonValue::Null}}};
  const auto result=runEncryptCheck(provider,destination,dir.filePath("encrypt-check"),QStringLiteral(PUTGD_CLI_PATH),{});
  QCOMPARE(result["state"].toString(),QString("failed"));QCOMPARE(provider.storage.checks.load(),0);QCOMPARE(provider.storage.uploads.load(),0);
 }
 // A data file in flight when put.gd stopped is reconciled on Retry, never sent blindly again.
 void recoveryMarksAnInFlightDataFileUnknown() {
  QTemporaryDir dir;const auto path=dir.filePath("history.sqlite");
  Operation op;op.id=QUuid::createUuid().toString(QUuid::WithoutBraces);op.restore(operationState("running"));op.settings=Settings::fromValidated(Settings::defaults());
  OperationItem item;item.artifact.id="encrypted-item";item.uploadStatus="stored";item.publicationId="page";
  item.encrypt={{"status","encrypted"},{"form","split"},{"key","v1.x"},{"data",QJsonObject{{"uploadStatus","uploading"},{"candidate","abc.bin"},{"publicationId","data"}}}};
  op.items={item};
  {HistoryStore store(path);QVERIFY(!store.saveOperation(op));}
  HistoryStore reopened(path);Error error;reopened.recover(&error);QVERIFY(!error);
  const auto recovered=reopened.operation(op.id).items.first();
  QCOMPARE(recovered.encrypt["data"].toObject()["uploadStatus"].toString(),QString("unknown"));QCOMPARE(recovered.uploadStatus,QString("unknown"));
 }
 // The page and its data file share one random stem.
 void splitNamesShareOneStem() {
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto item=f.upload(pattern(encrypt::inlineLimit+1),"v.webm").items.first();
  QCOMPARE(item.encrypt["data"].toObject()["candidate"].toString(),item.candidate.chopped(5)+".bin");
 }
 // Retry sends the same encrypted page, so a link someone already has keeps working.
 void retryUploadsTheSameCiphertext() {
  Fixture f({{"mode","on"}});f.provider->failNext=1;PUTGD_TRY_VERIFY(f.operations->ready());
  auto op=f.upload("retry me","e.txt");auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("failed"));QVERIFY(item.encrypted());
  const auto key=item.encrypt["key"].toString(),page=item.encrypt["page"].toObject()["sha256"].toString(),name=item.candidate;
  bool accepted=false;f.operations->retry(op.id,[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.message));accepted=true;});PUTGD_TRY_VERIFY(accepted);
  HistoryStore journal(f.operations->databasePath());PUTGD_TRY_COMPARE(journal.operation(op.id).items.first().uploadStatus,QString("uploaded"));
  item=journal.operation(op.id).items.first();
  QCOMPARE(item.encrypt["key"].toString(),key);QCOMPARE(item.encrypt["page"].toObject()["sha256"].toString(),page);QCOMPARE(item.candidate,name);
  QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(f.provider->file(name),QCryptographicHash::Sha256).toHex()),page);
 }
 // Over 64 MB: the page and its data file side by side; the page fetches ./NAME.bin.
 void largeFilesEncryptAsPageAndDataFile() {
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto bytes=pattern(encrypt::inlineLimit+12345);
  const auto op=f.upload(bytes,"recording.webm");const auto item=op.items.first();
  QCOMPARE(op.stateName(),QString("completed"));QVERIFY(item.encrypted());QCOMPARE(item.encrypt["form"].toString(),QString("split"));
  const auto data=item.encrypt["data"].toObject();QCOMPARE(data["uploadStatus"].toString(),QString("uploaded"));
  QVERIFY(QRegularExpression("^[A-Za-z0-9]{12}\\.bin$").match(data["candidate"].toString()).hasMatch());
  QCOMPARE(f.provider->count(),2);
  // The page is the viewer and its data element only; the bytes are in the data file.
  QVERIFY(f.provider->file(item.candidate).size()<encrypt::viewer().size()+1024);
  // #2405: the bound checked before upload covers both, and the data file only by the meta record's room.
  const auto bound=encrypt::encryptedSize(bytes.size(),true);const auto sentData=f.provider->file(data["candidate"].toString()).size();
  QCOMPARE(qint64(f.provider->file(item.candidate).size()),bound.page);
  QVERIFY2(sentData<=bound.data&&bound.data-sentData<=encrypt::maximumMetaBytes+4,qPrintable(QString("%1 %2").arg(sentData).arg(bound.data)));
  QByteArray plain;encrypt::Meta meta;const auto e=open(*f.provider,item.link(),{},plain,meta);QVERIFY2(!e,qPrintable(e.message));QCOMPARE(plain,bytes);
 }
 // #2405: an encrypted upload is checked by what it sends, its page, before anything is encrypted: a file that
 // fits the destination's limit as itself but not as a page is refused with the page's size, the limit and the
 // saved destinations that take it encrypted. Unencrypted, the same file goes out.
 void encryptedPageOverTheLimitIsRefusedBeforeEncrypting() {
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto bytes=pattern(30000);const auto page=encrypt::encryptedSize(bytes.size(),false).page;
  f.provider->storage.maximumObjectBytes=page-1;QVERIFY(bytes.size()<f.provider->storage.maximumObjectBytes);
  auto refused=f.refusal(bytes,"notes.txt");
  QCOMPARE(refused.code,QString("destination_object_too_large"));
  QVERIFY2(refused.message.contains("notes.txt: Encrypted, this file uploads as a page of up to ")&&refused.message.contains(". Synthetic opaque provider accepts files up to "),qPrintable(refused.message));
  QCOMPARE(f.provider->count(),0);QCOMPARE(f.provider->storage.uploads.load(),0);
  // A saved destination that takes the page is offered.
  f.addRoomy();
  refused=f.refusal(bytes,"notes-again.txt");QCOMPARE(refused.code,QString("destination_object_too_large"));
  QVERIFY2(refused.message.endsWith("You can upload it to Roomy instead."),qPrintable(refused.message));
  QCOMPARE(refused.details["alternatives"].toArray().first().toObject()["profileId"].toString(),QString("roomy"));
  // Turned off for this upload, the file itself fits and goes out.
  QVERIFY(!f.refusal(bytes,"notes-plain.txt",{{"enabled",false}}));QCOMPARE(f.provider->count(),1);
 }
 // Over 64 MB the data file beside the page is what's large, and it is checked too.
 void encryptedDataFileOverTheLimitIsRefusedBeforeEncrypting() {
  Fixture f({{"mode","on"}});f.operations->setEncryptLimitsForTesting(1024,1LL<<30);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto bytes=pattern(200000);const auto sent=encrypt::encryptedSize(bytes.size(),true);
  f.provider->storage.maximumObjectBytes=sent.data-1;QVERIFY(sent.page<f.provider->storage.maximumObjectBytes);
  const auto refused=f.refusal(bytes,"clip.webm");
  QCOMPARE(refused.code,QString("destination_object_too_large"));
  QVERIFY2(refused.message.contains("clip.webm: Encrypted, this file's data uploads beside its page as a file of up to "),qPrintable(refused.message));QCOMPARE(f.provider->count(),0);
 }
 // The check before encrypting is never smaller than what is sent: at the bound itself the upload goes out,
 // including where the meta record's allowance crosses a chunk and adds a tag.
 void encryptedUploadAtTheBoundGoesOut_data(){
  QTest::addColumn<qint64>("size");
  QTest::newRow("small")<<qint64(30000);
  // The bound's largest meta record takes the plaintext one byte into a second chunk; the real one doesn't.
  QTest::newRow("chunk-minus-meta")<<qint64(encrypt::chunkBytes-encrypt::maximumMetaBytes-4+1);
  QTest::newRow("chunk")<<qint64(encrypt::chunkBytes);
 }
 void encryptedUploadAtTheBoundGoesOut(){
  QFETCH(qint64,size);Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto bound=encrypt::encryptedSize(size,false).page;f.provider->storage.maximumObjectBytes=bound;
  const auto bytes=pattern(size);const auto op=f.upload(bytes,"at-bound.bin");
  QCOMPARE(op.stateName(),QString("completed"));const auto sent=qint64(f.provider->file(op.items.first().candidate).size());
  QVERIFY2(sent<=bound&&bound-sent<=(encrypt::maximumMetaBytes+4+encrypt::tagBytes)*4/3+4,qPrintable(QString("%1 %2").arg(sent).arg(bound)));
 }
 // Over the inline limit, a saved destination whose links can't serve a page and a data file beside it isn't offered.
 void alternativesForASplitUploadMustServeIt(){
  Fixture f({{"mode","on"}});f.operations->setEncryptLimitsForTesting(1024,1LL<<30);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto bytes=pattern(200000);f.provider->storage.maximumObjectBytes=encrypt::encryptedSize(bytes.size(),true).data-1;
  auto roomy=f.addRoomy();roomy->encryptSplit=false;
  auto refused=f.refusal(bytes,"clip.webm");QCOMPARE(refused.code,QString("destination_object_too_large"));
  QVERIFY2(!refused.message.contains("You can upload it to"),qPrintable(refused.message));
  roomy->encryptSplit=true;
  refused=f.refusal(bytes,"clip-again.webm");QVERIFY2(refused.message.endsWith("You can upload it to Roomy instead."),qPrintable(refused.message));
 }
 // An image-only host (accepted types) takes an image, never the page an encrypted link uploads.
 void imageOnlyHostTakesTheImageNotItsPage(){
  Fixture f({{"mode","on"}});f.provider->acceptedTypes={"png"};PUTGD_TRY_VERIFY(f.operations->ready());
  const auto refused=f.refusal("synthetic png bytes","shot.png");
  QCOMPARE(refused.code,QString("destination_type_unsupported"));QVERIFY2(refused.message.contains("doesn't accept .html files"),qPrintable(refused.message));
  QVERIFY(!f.refusal("synthetic png bytes","shot-plain.png",{{"enabled",false}}));QCOMPARE(f.provider->count(),1);
 }
 // A destination that refuses .html files can't take an encrypted link, whatever the file is.
 void encryptedPageOfARefusedTypeIsRefusedBeforeEncrypting() {
  Fixture f({{"mode","on"}});f.provider->refusedTypes={"html"};PUTGD_TRY_VERIFY(f.operations->ready());
  const auto refused=f.refusal("plain text","notes.txt");
  QCOMPARE(refused.code,QString("destination_type_unsupported"));
  QVERIFY2(refused.message.contains("Synthetic opaque provider doesn't accept .html files, and encrypted, this file uploads as a .html page."),qPrintable(refused.message));
  QCOMPARE(f.provider->count(),0);
  QVERIFY(!f.refusal("plain text","notes-plain.txt",{{"enabled",false}}));QCOMPARE(f.provider->count(),1);
 }
 // A Retry that would encrypt now (the first attempt stopped before encrypting) is checked by the page encrypting
 // will write before it starts (#2406); nothing is encrypted or sent. (What encrypting wrote is checked again by its
 // exact size before it is sent, #2405.)
 void retryThatWouldEncryptIsCheckedFirst() {
  Fixture f({{"mode","on"}});f.checkState="failed";PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("small secret","small.txt");QCOMPARE(op.items.first().error.code,QString("encrypt_check_required"));
  const auto folder=QFileInfo(op.items.first().artifact.path).absolutePath();
  const auto files=[&]{QStringList out;for(QDirIterator it(folder,QDir::Files);it.hasNext();){it.next();out.append(it.fileName());}out.sort();return out;};
  const auto before=files();QVERIFY(!before.isEmpty());
  f.checkState="passed";f.provider->storage.maximumObjectBytes=2048;
  Error refused;bool answered=false;f.operations->retry(op.id,[&](Error e,QJsonObject){refused=e;answered=true;});PUTGD_TRY_VERIFY(answered);
  QCOMPARE(refused.code,QString("destination_object_too_large"));
  QVERIFY2(refused.message.startsWith("Retry didn't start. small.txt: Encrypted, this file uploads as a page of up to ")&&refused.message.contains(". Synthetic opaque provider accepts files up to "),qPrintable(refused.message));
  QVERIFY(refused.details["encrypted"].toBool());
  HistoryStore journal(f.operations->databasePath());QCOMPARE(journal.operation(op.id).items.first().error.code,QString("encrypt_check_required"));
  QCOMPARE(f.provider->count(),0);QCOMPARE(f.provider->storage.uploads.load(),0);QCOMPARE(files(),before);
 }
 // #2406: Retry checks the destination's file rules again before any request, as the first attempt did. A file the
 // destination is bound to refuse is said with the reason and the saved destinations that take it; the upload stays
 // as it was, and once the destination takes it a Retry sends it.
 void retryChecksTheDestinationsFileRulesFirst() {
  Fixture f({});PUTGD_TRY_VERIFY(f.operations->ready());f.provider->failNext=1;
  const auto op=f.upload("synthetic notes","notes.txt",{{"enabled",false}});QCOMPARE(op.items.first().uploadStatus,QString("failed"));
  f.provider->refusedTypes={"txt"};f.addRoomy();
  const auto retried=[&]{auto answer=std::make_shared<std::pair<Error,std::atomic_bool>>();f.operations->retry(op.id,[answer](Error e,QJsonObject){answer->first=e;answer->second=true;});
   if(!waitFor([&]{return answer->second.load();},10000))return Error{"test_timeout","No answer to Retry",{}};return answer->first;};
  auto refused=retried();
  QCOMPARE(refused.code,QString("destination_type_unsupported"));
  QCOMPARE(refused.message,QString("Retry didn't start. notes.txt: Synthetic opaque provider doesn't accept .txt files. You can upload it to Roomy instead."));
  QCOMPARE(refused.details["itemId"].toString(),op.items.first().artifact.id);
  HistoryStore journal(f.operations->databasePath());
  QCOMPARE(journal.operation(op.id).items.first().uploadStatus,QString("failed"));QCOMPARE(f.provider->count(),0);QCOMPARE(f.operations->diagnostics()["activeOperations"].toInt(),0);
  // No request was made: the destination saw only the first attempt.
  {QMutexLocker lock(&f.provider->mutex);QCOMPARE(f.provider->revisionsSeen.size(),1);}
  f.provider->refusedTypes.clear();
  QVERIFY(!retried());
  PUTGD_TRY_VERIFY(!journal.operation(op.id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0);
  QCOMPARE(journal.operation(op.id).items.first().uploadStatus,QString("uploaded"));QCOMPARE(f.provider->count(),1);
 }
 // An upload whose outcome isn't known may already have landed: Retry starts and reconciles it whatever the rules say
 // now, also in a batch with a file the rules refuse. Found missing, nothing is sent again where the rules refuse it.
 void retryOfAnUnknownOutcomeReconcilesAndSendsNothingRefused() {
  Fixture f({});PUTGD_TRY_VERIFY(f.operations->ready());f.provider->failNext=2;
  const auto op=f.uploadAll({"a-notes.txt","b-notes.txt"});QCOMPARE(op.items.size(),qsizetype(2));
  for(const auto& item:op.items)QCOMPARE(item.uploadStatus,QString("failed"));
  HistoryStore journal(f.operations->databasePath());
  {auto doc=journal.operation(op.id).toJson();auto items=doc["items"].toArray();auto item=items[0].toObject();item["uploadStatus"]="unknown";items[0]=item;doc["items"]=items;
   QVERIFY(!journal.saveOperation(Operation::fromJson(doc)));}
  int attempts=0;{QMutexLocker lock(&f.provider->mutex);attempts=f.provider->revisionsSeen.size();}
  f.provider->refusedTypes={"txt"};
  auto answer=std::make_shared<std::pair<Error,std::atomic_bool>>();f.operations->retry(op.id,[answer](Error e,QJsonObject){answer->first=e;answer->second=true;});
  PUTGD_TRY_VERIFY(answer->second.load());QVERIFY2(!answer->first,qPrintable(answer->first.code+": "+answer->first.message));
  PUTGD_TRY_VERIFY(!journal.operation(op.id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0);
  // Reconciled as missing, then refused by the rules before any bytes went out; the other refused too.
  for(const auto& item:journal.operation(op.id).items){QCOMPARE(item.uploadStatus,QString("failed"));QCOMPARE(item.error.code,QString("destination_type_unsupported"));}
  {QMutexLocker lock(&f.provider->mutex);QCOMPARE(f.provider->revisionsSeen.size(),attempts);}
  QCOMPARE(f.provider->count(),0);
 }
 // A destination that names its own objects can't be asked whether an uncertain upload landed: refused by the rules on
 // Retry, the upload stays unknown (its first copy may be there), never failed.
 void refusedResendOfAnUnknownServerNamedUploadStaysUnknown() {
  Fixture f({});f.provider->serverNames=true;PUTGD_TRY_VERIFY(f.operations->ready());f.provider->failNext=1;
  const auto op=f.upload("synthetic notes","notes.txt",{{"enabled",false}});QCOMPARE(op.items.first().uploadStatus,QString("failed"));
  HistoryStore journal(f.operations->databasePath());
  {auto doc=journal.operation(op.id).toJson();auto items=doc["items"].toArray();auto item=items[0].toObject();item["uploadStatus"]="unknown";items[0]=item;doc["items"]=items;
   QVERIFY(!journal.saveOperation(Operation::fromJson(doc)));}
  int attempts=0;{QMutexLocker lock(&f.provider->mutex);attempts=f.provider->revisionsSeen.size();}
  f.provider->refusedTypes={"txt"};
  auto answer=std::make_shared<std::pair<Error,std::atomic_bool>>();f.operations->retry(op.id,[answer](Error e,QJsonObject){answer->first=e;answer->second=true;});
  PUTGD_TRY_VERIFY(answer->second.load());QVERIFY2(!answer->first,qPrintable(answer->first.code+": "+answer->first.message));
  PUTGD_TRY_VERIFY(!journal.operation(op.id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0);
  const auto item=journal.operation(op.id).items.first();
  QCOMPARE(item.uploadStatus,QString("unknown"));QCOMPARE(item.error.code,QString("destination_type_unsupported"));
  {QMutexLocker lock(&f.provider->mutex);QCOMPARE(f.provider->revisionsSeen.size(),attempts);}
 }
 // A split upload whose data file's outcome isn't known: Retry reconciles the data file first, then sends nothing the
 // rules now refuse (the page here). A data file with an upload journal stays unknown until the provider settles it.
 void retryOfASplitUploadReconcilesItsDataFileFirst_data(){QTest::addColumn<bool>("journaled");QTest::newRow("reconciled")<<false;QTest::newRow("journaled")<<true;}
 void retryOfASplitUploadReconcilesItsDataFileFirst() {
  QFETCH(bool,journaled);
  Fixture f({{"mode","on"}});f.operations->setEncryptLimitsForTesting(64,1LL<<30);PUTGD_TRY_VERIFY(f.operations->ready());f.provider->failNext=1;
  const auto op=f.upload(pattern(200),"clip.webm");const auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("failed"));QCOMPARE(item.encrypt["form"].toString(),QString("split"));
  HistoryStore journal(f.operations->databasePath());
  {auto doc=journal.operation(op.id).toJson();auto items=doc["items"].toArray();auto entry=items[0].toObject();auto encrypt=entry["encrypt"].toObject();auto data=encrypt["data"].toObject();
   data["uploadStatus"]="unknown";if(journaled)data["uploadJournal"]=QJsonObject{{"schemaVersion",1},{"temporary","synthetic"}};encrypt["data"]=data;entry["encrypt"]=encrypt;entry["uploadStatus"]="unknown";items[0]=entry;doc["items"]=items;
   QVERIFY(!journal.saveOperation(Operation::fromJson(doc)));}
  int attempts=0;{QMutexLocker lock(&f.provider->mutex);attempts=f.provider->revisionsSeen.size();}
  f.provider->refusedTypes={"html"};
  auto answer=std::make_shared<std::pair<Error,std::atomic_bool>>();f.operations->retry(op.id,[answer](Error e,QJsonObject){answer->first=e;answer->second=true;});
  PUTGD_TRY_VERIFY(answer->second.load());QVERIFY2(!answer->first,qPrintable(answer->first.code+": "+answer->first.message));
  PUTGD_TRY_VERIFY(!journal.operation(op.id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0);
  const auto after=journal.operation(op.id).items.first();const auto data=after.encrypt["data"].toObject();
  QCOMPARE(after.error.code,QString("destination_type_unsupported"));
  if(journaled){QCOMPARE(data["uploadStatus"].toString(),QString("unknown"));QCOMPARE(after.uploadStatus,QString("unknown"));}
  else {QVERIFY2(data["uploadStatus"].toString()!="unknown",qPrintable(data["uploadStatus"].toString()));QCOMPARE(after.uploadStatus,QString("failed"));}
  {QMutexLocker lock(&f.provider->mutex);QCOMPARE(f.provider->revisionsSeen.size(),attempts);}
 }
 // An encrypted file whose page was written but not sent is checked by that page's exact size.
 void retryChecksAnEncryptedPageByItsSize() {
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());f.provider->failNext=1;
  const auto op=f.upload("small secret","small.txt");const auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("failed"));QVERIFY(item.encrypted());
  f.provider->storage.maximumObjectBytes=2048;
  Error refused;bool answered=false;f.operations->retry(op.id,[&](Error e,QJsonObject){refused=e;answered=true;});PUTGD_TRY_VERIFY(answered);
  QCOMPARE(refused.code,QString("destination_object_too_large"));
  const auto page=qint64(item.encrypt["page"].toObject()["bytes"].toDouble());
  QCOMPARE(refused.message,QStringLiteral("Retry didn't start. small.txt: Encrypted, this file uploads as a %1 page. Synthetic opaque provider accepts files up to %2.").arg(ByteSize::fileSummary(page),ByteSize::fileSummary(2048)));
  QCOMPARE(f.provider->count(),0);
 }
 // #2436: an encrypted link is given out only where its page opens safely: https, or http on this computer. A destination
 // that answers an upload with a plain http link elsewhere keeps the upload, but no link is copied or recorded, and the
 // reason is said.
 void encryptedLinkOnPlainHttpIsNotGivenOut_data(){QTest::addColumn<QString>("base");QTest::addColumn<bool>("given");
  QTest::newRow("https")<<"https://files.example.invalid/f/"<<true;
  QTest::newRow("http-elsewhere")<<"http://files.example.invalid/f/"<<false;
  QTest::newRow("http-this-computer")<<"http://127.0.0.1:9/f/"<<true;}
 void encryptedLinkOnPlainHttpIsNotGivenOut(){
  QFETCH(QString,base);QFETCH(bool,given);
  Fixture f({{"mode","on"}});f.provider->linkBase=base;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("a secret, not for plain http","secret.txt");const auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("uploaded"));QVERIFY(item.encrypted());QCOMPARE(f.provider->count(),1);
  QCOMPARE(item.linkAvailable(),given);
  const auto record=f.detail(item.artifact.id);
  const QRegularExpression anyKey(QStringLiteral("v1\\.[A-Za-z0-9_-]{43}"));
  const auto keyOnDisk=[&]{for(QDirIterator it(f.dir.path(),QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);it.hasNext();){QFile file(it.next());if(file.open(QIODevice::ReadOnly)&&anyKey.match(QString::fromLatin1(file.readAll())).hasMatch())return true;}return false;};
  // A safe link's key is kept (for its link and Forget key): the scan below finds keys where they are.
  if(given){QVERIFY(item.link().startsWith(base));QVERIFY(f.source.copiedTexts.contains(item.link()));QCOMPARE(record["link"].toString(),item.link());QVERIFY(keyOnDisk());return;}
  QVERIFY(item.link().isEmpty());QCOMPARE(item.error.code,QString("page_link_insecure"));
  QVERIFY2(item.error.message.contains("plain http")&&item.error.message.contains("Its key was forgotten"),qPrintable(item.error.message));
  // The key is gone everywhere: the operation, an agent's view of it, History's record; nothing was copied.
  QVERIFY(item.encrypt["key"].toString().isEmpty());QVERIFY(item.encrypt["keyForgotten"].toBool());
  const auto shown=QJsonDocument(op.publicJson()).toJson(QJsonDocument::Compact)+QJsonDocument(record).toJson(QJsonDocument::Compact);
  QVERIFY2(!shown.contains("#v1.")&&!shown.contains("\"key\":\"v1."),shown.constData());
  for(const auto& text:f.source.copiedTexts)QVERIFY2(!text.contains("#v1."),qPrintable(text));
  QVERIFY(record["link"].toString().isEmpty());
  // What was uploaded stays in History, with its key forgotten, as Forget key leaves it (Delete stays offered there).
  QVERIFY(!record.isEmpty());QVERIFY(record["encrypt"].toObject()["keyForgotten"].toBool());
  // No key is left anywhere put.gd wrote (its History database, freed pages included, journals, logs and files):
  // nothing on disk can pair a key with the address that wasn't safe.
  QVERIFY(!keyOnDisk());
 }
 // #2436: a key leaves put.gd only inside a link safe to give out. The operation as agents see it carries that link
 // (the tray opens it) but never the bare key, nor do History's replies, also for a record saved before this check whose
 // link is plain http (rewritten here): it gives out no link. Its receipt stays whole, so Delete still has it.
 void keysStayInsideSafeLinks(){
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("a secret","secret.txt");const auto item=op.items.first();QVERIFY(item.linkAvailable());
  const auto key=item.encrypt["key"].toString();QVERIFY(!key.isEmpty());
  QCOMPARE(op.publicJson()["items"].toArray()[0].toObject()["link"].toString(),item.link());
  QVERIFY(!QJsonDocument(op.publicJson()["items"].toArray()[0].toObject()["encrypt"].toObject()).toJson().contains(key.toUtf8()));
  HistoryService history(*f.operations);
  const auto detail=[&]{QJsonObject out;bool done=false;history.detail(item.artifact.id,[&](Error,QJsonObject d){out=d;done=true;});(void)waitFor([&]{return done;},10000);return out;};
  auto shown=detail();QVERIFY(shown["link"].toString().endsWith("#"+key));QVERIFY(!shown["encrypt"].toObject().contains("key"));
  HistoryStore journal(f.operations->databasePath());
  QVERIFY(rawHistory(f.operations->databasePath()).contains(key.toUtf8()));  // the raw read sees a safe link's key
  {auto doc=journal.operation(op.id).toJson();auto items=doc["items"].toArray();auto entry=items[0].toObject();auto receipt=entry["receipt"].toObject();
   receipt["directUrl"]=QStringLiteral("http://files.example.invalid/f/")+entry["candidate"].toString();entry["receipt"]=receipt;items[0]=entry;doc["items"]=items;
   // A checkpoint that names none of its items as changed still rewrites this one's History record.
   QVERIFY(!journal.checkpointOperation(Operation::fromJson(doc),{}));}
  // Whoever writes it, no record pairs a key with an address that isn't safe: the store forgot it on that write.
  QVERIFY(journal.operation(op.id).items.first().encrypt["key"].toString().isEmpty());
  QVERIFY(!rawHistory(f.operations->databasePath()).contains(key.toUtf8()));
  shown=detail();
  QVERIFY(shown["link"].toString().isEmpty());QVERIFY(!shown["linkAvailable"].toBool());
  QVERIFY2(!QJsonDocument(shown).toJson(QJsonDocument::Compact).contains(key.toUtf8()),"no key in History's reply");
  // Delete is prepared from the whole receipt.
  QJsonObject prepared;Error prepareError;bool done=false;history.prepareDelete({item.artifact.id},[&](Error e,QJsonObject d){prepareError=e;prepared=d;done=true;});PUTGD_TRY_VERIFY(done);
  QVERIFY2(!prepareError,qPrintable(prepareError.code+": "+prepareError.message));QCOMPARE(prepared["targets"].toArray().size(),qsizetype(1));
  QVERIFY(!QJsonDocument(prepared).toJson(QJsonDocument::Compact).contains(key.toUtf8()));
 }
 // A record an older put.gd left pairing a key with a plain http address (written here behind the store's back) has
 // its key forgotten when the resident starts.
 void unsafeKeysLeftByAnOlderWriterAreForgottenAtStartup_data(){
  QTest::addColumn<QString>("change");
  QTest::newRow("plain-http")<<QStringLiteral("UPDATE operations SET data=json_set(data,'$.items[0].receipt.directUrl','http://files.example.invalid/f/x.html') WHERE id='%1'");
  QTest::newRow("https-without-host")<<QStringLiteral("UPDATE operations SET data=json_set(data,'$.items[0].receipt.directUrl','https:///f/x.html') WHERE id='%1'");
  QTest::newRow("plain-http-renewed-as-https")<<QStringLiteral("UPDATE operations SET data=json_set(data,'$.items[0].receipt.directUrl','http://files.example.invalid/f/x.html') WHERE id='%1'; "
                                                "UPDATE item_state SET data=json_set(data,'$.shareReceipt',json_set((SELECT json_extract(data,'$.items[0].receipt') FROM operations WHERE id='%1'),'$.directUrl','https://files.example.test/f/x.html')) WHERE operation_id='%1'");
  QTest::newRow("renewed-plain-http")<<QStringLiteral("UPDATE item_state SET data=json_set(data,'$.shareReceipt',json_set((SELECT json_extract(data,'$.items[0].receipt') FROM operations WHERE id='%1'),'$.directUrl','http://files.example.invalid/f/x.html')) WHERE operation_id='%1'");
 }
 void unsafeKeysLeftByAnOlderWriterAreForgottenAtStartup(){
  QFETCH(QString,change);
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("a secret","secret.txt");const auto key=op.items.first().encrypt["key"].toString();QVERIFY(!key.isEmpty());
  f.operations.reset();
  {auto db=QSqlDatabase::addDatabase("QSQLITE","raw-2436");db.setDatabaseName(f.dir.filePath("data/history.sqlite"));QVERIFY(db.open());
   QSqlQuery raw(db);for(const auto& statement:change.arg(op.id).split("; ")){QVERIFY(raw.exec(statement));QCOMPARE(raw.numRowsAffected(),1);}
   raw.finish();db.close();}
  QSqlDatabase::removeDatabase("raw-2436");
  {HistoryStore before(f.dir.filePath("data/history.sqlite"));QCOMPARE(before.operation(op.id).items.first().encrypt["key"].toString(),key);}
  f.operations=std::make_unique<OperationService>(f.dir.filePath("data"),*f.settings,f.registry,f.source);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto after=HistoryStore(f.operations->databasePath()).operation(op.id).items.first();
  QVERIFY(after.encrypt["key"].toString().isEmpty());QVERIFY(after.encrypt["keyForgotten"].toBool());QVERIFY(!after.linkAvailable());
  QCOMPARE(after.error.code,QString("page_link_insecure"));  // History says why
  QVERIFY(!rawHistory(f.operations->databasePath()).contains(key.toUtf8()));
 }
 // A split upload whose data file comes back on plain http: its key is forgotten before anything records that address.
 // The page is still sent, so the item settles as uploaded and Delete covers both files. Nothing on disk holds a key.
 void splitUploadWithAnUnsafeDataLinkForgetsItsKey(){
  Fixture f({{"mode","on"}});f.operations->setEncryptLimitsForTesting(64,1LL<<30);f.provider->linkBase=QStringLiteral("http://files.example.invalid/f/");PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload(pattern(200),"clip.webm");const auto item=op.items.first();
  QCOMPARE(item.encrypt["form"].toString(),QString("split"));QCOMPARE(f.provider->count(),2);QCOMPARE(item.uploadStatus,QString("uploaded"));
  QCOMPARE(item.error.code,QString("page_link_insecure"));QVERIFY(item.encrypt["key"].toString().isEmpty());QVERIFY(!item.linkAvailable());
  HistoryService history(*f.operations);
  QJsonObject prepared;Error prepareError;bool done=false;history.prepareDelete({item.artifact.id},[&](Error e,QJsonObject d){prepareError=e;prepared=d;done=true;});PUTGD_TRY_VERIFY(done);
  QVERIFY2(!prepareError,qPrintable(prepareError.code+": "+prepareError.message));
  QVERIFY(!prepared["targets"].toArray()[0].toObject()["encryptData"].toObject().isEmpty());
  const QRegularExpression anyKey(QStringLiteral("v1\\.[A-Za-z0-9_-]{43}"));
  for(QDirIterator it(f.dir.path(),QDir::Files|QDir::Hidden,QDirIterator::Subdirectories);it.hasNext();){QFile file(it.next());if(file.open(QIODevice::ReadOnly))QVERIFY2(!anyKey.match(QString::fromLatin1(file.readAll())).hasMatch(),qPrintable(it.filePath()));}
 }
 // A Retry that finds an earlier upload landed (reconciled as its own) applies the same rule as a fresh upload.
 void reconciledUploadOnPlainHttpGivesNoLink(){
  Fixture f({{"mode","on"}});f.provider->linkBase=QStringLiteral("http://files.example.invalid/f/");f.provider->storage.loseReply=true;PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("a secret","secret.txt");QCOMPARE(op.items.first().uploadStatus,QString("unknown"));
  f.provider->storage.loseReply=false;
  bool done=false;f.operations->retry(op.id,[&](Error,QJsonObject){done=true;});PUTGD_TRY_VERIFY(done);
  HistoryStore journal(f.operations->databasePath());
  PUTGD_TRY_VERIFY(!journal.operation(op.id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0);
  const auto item=journal.operation(op.id).items.first();
  QCOMPARE(item.uploadStatus,QString("uploaded"));QVERIFY(!item.linkAvailable());QVERIFY(item.encrypt["key"].toString().isEmpty());QCOMPARE(item.error.code,QString("page_link_insecure"));
  for(const auto& t:f.source.copiedTexts)QVERIFY2(!t.contains("#v1."),qPrintable(t));
 }
 // An encrypted request that encrypting can't take is never sent unencrypted: it fails before anything
 // goes out, and Retry keeps it encrypted (#2079, the design's limits).
 void fileTooLargeToEncryptIsNeverSent() {
  Fixture f({{"mode","on"}});f.operations->setEncryptLimitsForTesting(64,128);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload(pattern(129),"huge.bin");const auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("failed"));QCOMPARE(item.error.code,QString("encrypt_too_large"));QVERIFY(item.error.message.contains("2 GB"));
  QVERIFY(item.encrypt.isEmpty());QCOMPARE(f.provider->count(),0);
  bool accepted=false;f.operations->retry(op.id,[&](Error e,QJsonObject){QVERIFY2(!e,qPrintable(e.message));accepted=true;});PUTGD_TRY_VERIFY(accepted);
  // The Retry itself finishes, and fails the same way, before anything is asked of the destination.
  HistoryStore journal(f.operations->databasePath());
  PUTGD_TRY_VERIFY(!journal.operation(op.id).active()&&f.operations->diagnostics()["activeOperations"].toInt()==0);
  // A failed file never leaves its operation completed (put.gd reports it partial).
  QVERIFY(journal.operation(op.id).stateName()!="completed");QCOMPARE(journal.operation(op.id).items.first().error.code,QString("encrypt_too_large"));
  QCOMPARE(f.provider->count(),0);QCOMPARE(f.provider->storage.uploads.load(),0);QCOMPARE(f.provider->storage.checks.load(),0);
  // Turning Encrypt off for a new upload is how it goes out as an ordinary link.
  const auto plain=f.upload(pattern(129),"huge-again.bin",{{"enabled",false}});QCOMPARE(plain.items.first().uploadStatus,QString("uploaded"));QCOMPARE(f.provider->count(),1);
 }
 void twoFilesWhereLinksCantServeThemIsNeverSent() {
  Fixture f({{"mode","on"}});f.provider->encryptSplit=false;f.operations->setEncryptLimitsForTesting(64,1LL<<30);PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload(pattern(65),"big.bin");const auto item=op.items.first();
  QCOMPARE(item.uploadStatus,QString("failed"));QCOMPARE(item.error.code,QString("encrypt_split_unavailable"));QVERIFY(item.encrypt.isEmpty());QCOMPARE(f.provider->count(),0);
  QCOMPARE(f.provider->storage.uploads.load(),0);QCOMPARE(f.provider->storage.checks.load(),0);QVERIFY(op.stateName()!="completed");
  // The same file fits one page where the limit allows it, and encrypts.
  const auto small=f.upload(pattern(64),"fits.bin");QVERIFY(small.items.first().encrypted());QCOMPARE(f.provider->count(),1);
 }
 // Encrypting jobs remove only files they made (#2079). The resident creates both outputs itself and
 // removes a path only while it is still that file, so a file already there, or one that took
 // the path's place while the helper ran, survives a refusal, a crash or a Cancel.
 void foreignFileAtAnOutputPathSurvives() {
  QTemporaryDir dir;const auto marker=dir.filePath("started");
  const auto helper=encryptHelper(dir,"touch '"+marker+"'\necho '{\"ok\":false}'\n");
  const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);QVERIFY(!fixture(dir.path(),id,"not ours").isEmpty());
  EncryptJob job(helper);job.setOutputIdsForTesting(id,{});
  const auto result=job.run(input(dir),dir.path(),"inline","a.html",{},{});
  QCOMPARE(result.error.code,QString("encrypt_failed"));QVERIFY(!QFileInfo::exists(marker));QCOMPARE(read(dir.filePath(id)),QByteArray("not ours"));
 }
 void cancelLeavesAFileThatTookAnOutputPath_data() {QTest::addColumn<bool>("swapped");QTest::newRow("own file")<<false;QTest::newRow("path taken over")<<true;}
 void cancelLeavesAFileThatTookAnOutputPath() {
  QFETCH(bool,swapped);
  QTemporaryDir dir;const auto marker=dir.filePath("started");
  // The helper (or a racer while it runs) replaces the page path with another file, then hangs until killed.
  const QString swap=swapped?"printf 'not ours' > \"$page.new\"\nmv -f \"$page.new\" \"$page\"\n":"";
  const auto helper=encryptHelper(dir,swap+"touch '"+marker+"'\nexec sleep 30\n");
  const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);EncryptJob job(helper);job.setOutputIdsForTesting(id,{});
  auto cancelled=std::make_shared<std::atomic_bool>(false);
  std::thread canceller([&]{for(int i=0;i<2000&&!QFileInfo::exists(marker);++i)std::this_thread::sleep_for(std::chrono::milliseconds(5));cancelled->store(true);});
  const auto result=job.run(input(dir),dir.path(),"inline","a.html",{},{},cancelled);canceller.join();
  QCOMPARE(result.error.code,QString("cancelled"));
  if(swapped)QCOMPARE(read(dir.filePath(id)),QByteArray("not ours"));else QVERIFY(!QFileInfo::exists(dir.filePath(id)));
 }
 // A Cancel while the helper's output is checked is a cancel, not a mismatch, and what it wrote goes.
 void cancelWhileTheOutputIsCheckedIsACancel() {
  QTemporaryDir dir;
  const auto helper=encryptHelper(dir,"printf 'encrypted' >> \"$page\"\necho '{\"ok\":true,\"page\":{\"bytes\":6,\"sha256\":\"mismatch\"}}'\n");
  const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);EncryptJob job(helper);job.setOutputIdsForTesting(id,{});
  auto cancelled=std::make_shared<std::atomic_bool>(false);job.setVerifyingForTesting([cancelled]{cancelled->store(true);});
  const auto result=job.run(input(dir),dir.path(),"inline","a.html",{},{},cancelled);
  QCOMPARE(result.error.code,QString("cancelled"));QVERIFY(result.page.path.isEmpty());QVERIFY(!QFileInfo::exists(dir.filePath(id)));
  // Without the Cancel the same answer is a mismatch.
  EncryptJob plain(helper);plain.setOutputIdsForTesting(QUuid::createUuid().toString(QUuid::WithoutBraces),{});
  // The mismatch itself, not a later check such as the key, is what refuses it.
  const auto mismatch=plain.run(input(dir),dir.path(),"inline","a.html",{},{},std::make_shared<std::atomic_bool>(false)).error;
  QCOMPARE(mismatch.code,QString("encrypt_failed"));QCOMPARE(mismatch.message,QString("The encrypted file didn't match what putgd-cli reported, so the upload didn't start."));
 }
 // Forget key: History keeps no way to open it, and offers no link.
 void forgetKeyLeavesNoLink() {
  Fixture f({{"mode","on"}});PUTGD_TRY_VERIFY(f.operations->ready());
  const auto op=f.upload("forget me","g.txt");const auto id=op.items.first().artifact.id;
  HistoryStore journal(f.operations->databasePath());QVERIFY(!journal.forgetEncryptKey(id));
  const auto record=f.detail(id);QVERIFY(!record["linkAvailable"].toBool());QVERIFY(record["link"].toString().isEmpty());QVERIFY(record["encrypt"].toObject()["keyForgotten"].toBool());
  QVERIFY(journal.operation(op.id).items.first().encrypt["key"].toString().isEmpty());
  // A writer that read the operation before Forget key can't put the key back.
  QVERIFY(!journal.saveOperation(op));
  QVERIFY(journal.operation(op.id).items.first().encrypt["key"].toString().isEmpty());QVERIFY(f.detail(id)["link"].toString().isEmpty());
  QCOMPARE(journal.forgetEncryptKey("missing-id").code,QString("history_not_found"));
  // The mark lives in the operation's journal: removing the History record doesn't lift it, and
  // the other file of the same upload keeps its key.
  const auto pair=f.uploadAll({"one.txt","two.txt"});QCOMPARE(pair.items.size(),2);
  const auto first=pair.items[0].artifact.id,second=pair.items[1].artifact.id;const auto secondKey=pair.items[1].encrypt["key"].toString();QVERIFY(!secondKey.isEmpty());
  QVERIFY(!journal.forgetEncryptKey(first));
  int removed=0;QVERIFY(!journal.forget({first},{},&removed));QCOMPARE(removed,1);
  QVERIFY(!journal.saveOperation(pair));
  const auto saved=journal.operation(pair.id);
  QVERIFY(saved.items[0].encrypt["key"].toString().isEmpty());QVERIFY(saved.items[0].encrypt["keyForgotten"].toBool());
  QCOMPARE(saved.items[1].encrypt["key"].toString(),secondKey);
  const auto plain=f.upload("not encrypted","h.txt",{{"enabled",false}});QCOMPARE(journal.forgetEncryptKey(plain.items.first().artifact.id).code,QString("history_not_encrypted"));
 }
};
QTEST_GUILESS_MAIN(EncryptedUploadsTest)
#include "test_encrypted_uploads.moc"
