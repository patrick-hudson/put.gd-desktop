#include "EncryptJob.h"
#include "HelperFiles.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRandomGenerator>
#include <QUuid>
#include <QScopeGuard>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include "putgd/strings/core.h"
namespace putgd {
namespace {
Error failure(const QString& message) {return {"encrypt_failed",message,{}};}
Error cancelledError() {return {"cancelled",putgd::strings::core::encrypt_job::encryption_was_cancelled_so_the(),{}};}
// The outputs of one helper run. The resident makes each itself, with an exclusive create, and
// keeps each one's descriptor; the helper only writes into them. A path is removed only while it
// is still the file made here (same device and inode), so nothing put.gd didn't create is ever
// deleted. Same-user processes are trusted: the operation folder is put.gd's own private data;
// the guard here is against collisions with files put.gd did not create, not against another
// process of this user racing it.
struct Outputs {
 struct Owned {QString path;int fd=-1;};
 std::vector<Owned> owned;
 ~Outputs() {for(const auto& file:owned)::close(file.fd);}
 bool make(const QString& path) {
  const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0)return false;owned.push_back({path,fd});return true;
 }
 void discard() const {
  for(const auto& file:owned){struct stat mine{},there{};
   if(::fstat(file.fd,&mine)==0&&::lstat(QFile::encodeName(file.path).constData(),&there)==0&&mine.st_dev==there.st_dev&&mine.st_ino==there.st_ino)QFile::remove(file.path);}
 }
 // Checks a written file through the descriptor made here, so what is checked is the file
 // put.gd created, against the size and SHA-256 the helper reported.
 bool artifact(const QString& id,const QString& path,const QString& name,const QString& mime,const QJsonObject& reported,const EncryptJob::Cancel& cancelled,Artifact& out) const {
  int fd=-1;for(const auto& file:owned)if(file.path==path)fd=file.fd;
  QFile written;if(fd<0||::lseek(fd,0,SEEK_SET)!=0||!written.open(fd,QIODevice::ReadOnly,QFileDevice::DontCloseHandle))return false;
  const auto sha=helperfiles::digest(written,written.size(),[&]{return cancelled&&cancelled->load();});
  if(sha.isEmpty()||written.size()!=qint64(reported.value("bytes").toDouble(-1))||sha!=reported.value("sha256").toString())return false;
  out.id=id;out.path=path;out.name=name;out.mime=mime;out.category="other";out.sha256=sha;out.bytes=written.size();out.namingPrepared=true;
  return true;
 }
};
// Runs `putgd-cli --encrypt-job` with one request and returns its answer. The request (which may
// hold the passphrase) is wiped once written. On any failure `error` is set and nothing is kept.
QJsonObject execute(const QString& helper,int timeoutMs,QByteArray input,const EncryptJob::Cancel& cancelled,Error& error) {
 QProcess process;process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_UNIX
 process.setChildProcessModifier([]{const rlimit none{0,0};::setrlimit(RLIMIT_CORE,&none);::setpriority(PRIO_PROCESS,0,5);});
#endif
 QElapsedTimer clock;clock.start();
 process.start(helper,{"--encrypt-job"});
 if(!process.waitForStarted(10000)){input.fill('\0');error=failure(putgd::strings::core::encrypt_job::couldnt_start_putgd_cli_to());return {};}
 process.write(input);input.fill('\0');process.closeWriteChannel();
 QByteArray output;
 while(process.state()!=QProcess::NotRunning) {
  if(cancelled&&cancelled->load()){process.kill();process.waitForFinished(2000);error=cancelledError();return {};}
  if(clock.elapsed()>timeoutMs){process.kill();process.waitForFinished(2000);error=failure(putgd::strings::core::encrypt_job::encryption_took_too_so_the());return {};}
  process.waitForReadyRead(100);output+=process.readAllStandardOutput();if(output.size()>65536)break;
 }
 if(process.state()!=QProcess::NotRunning){process.kill();process.waitForFinished(2000);}
 output+=process.readAllStandardOutput();
 const auto answer=QJsonDocument::fromJson(output.trimmed()).object();
 if(process.exitStatus()!=QProcess::NormalExit||!answer.value("ok").toBool()) {
  // The helper's refusal as it gave it, details included (page_item_changed names its item).
  const auto e=answer.value("error").toObject();
  error=e.value("code").isString()?Error{e.value("code").toString(),e.value("message").toString(),e.value("details").toObject()}:failure(putgd::strings::core::encrypt_job::couldnt_encrypt_the_file_because());
  return {};
 }
 // Cancel that came as the helper finished: nothing is checked or kept.
 if(cancelled&&cancelled->load()){error=cancelledError();return {};}
 return answer;
}
bool usableKey(const QString& key) {return key.size()==46&&key.startsWith("v1.");}
}
EncryptJob::EncryptJob(QString helperPath,int timeoutMs):helperPath_(helperPath.isEmpty()?defaultHelper():std::move(helperPath)),timeoutMs_(timeoutMs) {}
QString EncryptJob::defaultHelper() {return QCoreApplication::applicationDirPath()+"/putgd-cli";}
QString EncryptJob::randomName(const QString& extension) {
 static const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
 QString name;auto* random=QRandomGenerator::system();
 for(int i=0;i<12;++i)name.append(QLatin1Char(alphabet[random->bounded(62)]));
 return name+"."+extension;
}
EncryptJob::Result EncryptJob::run(const Artifact& file,const QString& directory,const QString& form,const QString& pageName,const QString& binName,const QString& passphrase,Cancel cancelled) const {
 Result result;
 const QFileInfo helper(helperPath_);
 if(!helper.isFile()||!helper.isExecutable()){result.error=failure(putgd::strings::core::encrypt_job::couldnt_encrypt_the_file_because_2());return result;}
 const bool split=form=="split";
 const auto pageId=pageIdForTesting_.isEmpty()?QUuid::createUuid().toString(QUuid::WithoutBraces):pageIdForTesting_;
 const auto dataId=dataIdForTesting_.isEmpty()?QUuid::createUuid().toString(QUuid::WithoutBraces):dataIdForTesting_;
 const auto pagePath=directory+"/"+pageId,dataPath=directory+"/"+dataId;
 Outputs outputs;
 if(!outputs.make(pagePath)||(split&&!outputs.make(dataPath))){outputs.discard();result.error=failure(putgd::strings::core::encrypt_job::couldnt_create_the_encrypted_files());return result;}
 QJsonObject request{{"input",file.path},{"bytes",double(file.bytes)},{"name",file.name},{"type",file.mime},{"form",split?"split":"inline"},{"page",pagePath}};
 if(split){request["data"]=dataPath;request["bin"]=binName;}
 if(!passphrase.isEmpty())request["passphrase"]=passphrase;
 const auto answer=execute(helperPath_,timeoutMs_,QJsonDocument(request).toJson(QJsonDocument::Compact),cancelled,result.error);
 if(result.error){outputs.discard();return result;}
 if(verifyingForTesting_)verifyingForTesting_();
 if(!outputs.artifact(pageId,pagePath,pageName,"text/html",answer.value("page").toObject(),cancelled,result.page)
    ||(split&&!outputs.artifact(dataId,dataPath,binName,"application/octet-stream",answer.value("data").toObject(),cancelled,result.data))) {
  outputs.discard();result.page={};result.data={};
  // A check cut short by Cancel is a cancelled upload, not a mismatch.
  result.error=cancelled&&cancelled->load()?cancelledError():failure(putgd::strings::core::encrypt_job::the_encrypted_file_didnt_match());return result;
 }
 result.key=answer.value("key").toString();
 if(!usableKey(result.key)){outputs.discard();result.error=failure(putgd::strings::core::encrypt_job::putgd_cli_returned_no_usable());result.page={};result.data={};}
 return result;
}
EncryptJob::PageResult EncryptJob::runPage(const QByteArray& manifest,const QList<PageInput>& inputs,const QString& title,bool encrypt,const QString& directory,const QString& passphrase,Cancel cancelled) const {
 PageResult result;
 const QFileInfo helper(helperPath_);
 if(!helper.isFile()||!helper.isExecutable()){result.error=failure(putgd::strings::core::encrypt_job::couldnt_build_the_page_because());return result;}
 if(!encrypt&&!passphrase.isEmpty()){result.error=failure(putgd::strings::core::encrypt_job::a_plain_page_has_no());return result;}
 const auto pageId=pageIdForTesting_.isEmpty()?QUuid::createUuid().toString(QUuid::WithoutBraces):pageIdForTesting_;
 const auto bundleId=dataIdForTesting_.isEmpty()?QUuid::createUuid().toString(QUuid::WithoutBraces):dataIdForTesting_;
 const auto pagePath=directory+"/"+pageId,bundlePath=directory+"/"+bundleId;
 Outputs outputs;
 if(!outputs.make(bundlePath)||!outputs.make(pagePath)){outputs.discard();result.error=failure(putgd::strings::core::encrypt_job::couldnt_create_the_pages_working());return result;}
 QJsonArray list;for(const auto& input:inputs)list.append(QJsonObject{{"path",input.path},{"bytes",double(input.bytes)},{"sha256",input.sha256}});
 QJsonObject request{{"kind","page"},{"manifest",QString::fromLatin1(manifest.toBase64())},{"title",title},{"inputs",list},{"encrypt",encrypt},{"bundle",bundlePath},{"page",pagePath}};
 if(!passphrase.isEmpty())request["passphrase"]=passphrase;
 const auto answer=execute(helperPath_,timeoutMs_,QJsonDocument(request).toJson(QJsonDocument::Compact),cancelled,result.error);
 if(result.error){outputs.discard();return result;}
 if(verifyingForTesting_)verifyingForTesting_();
 const auto bundleName=title.isEmpty()?putgd::strings::core::encrypt_job::put_gd_album():title;
 if(!outputs.artifact(bundleId,bundlePath,bundleName,"application/vnd.putgd.page",answer.value("bundle").toObject(),cancelled,result.bundle)
    ||!outputs.artifact(pageId,pagePath,randomName("html"),"text/html",answer.value("page").toObject(),cancelled,result.page)) {
  outputs.discard();result.bundle={};result.page={};
  result.error=cancelled&&cancelled->load()?cancelledError():failure(putgd::strings::core::encrypt_job::the_page_didnt_match_what());return result;
 }
 result.key=answer.value("key").toString();
 // A plain page never has a key, and an encrypted one always has one.
 if(encrypt?!usableKey(result.key):!result.key.isEmpty()){outputs.discard();result.error=failure(putgd::strings::core::encrypt_job::putgd_cli_returned_no_usable());result.bundle={};result.page={};result.key.clear();}
 return result;
}
}
