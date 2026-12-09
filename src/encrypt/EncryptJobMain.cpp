#include "EncryptJobMain.h"
#include "EncryptCrypto.h"
#include "EncryptPage.h"
#include "PageBundle.h"
#include <QCryptographicHash>
#include <QFile>
#include <QScopeGuard>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <openssl/crypto.h>
#include <unistd.h>
#include "putgd/strings/encrypt.h"
namespace putgd::encrypt {
namespace {
int reply(const QJsonObject& object) {
 const auto bytes=QJsonDocument(object).toJson(QJsonDocument::Compact)+'\n';
 std::fwrite(bytes.constData(),1,size_t(bytes.size()),stdout);std::fflush(stdout);
 return object["ok"].toBool()?0:1;
}
int refuse(const Error& error) {return reply({{"ok",false},{"error",error.toJson()}});}
// The output the resident made for this job: an empty private regular file of this user, never
// a link. The helper creates and deletes nothing; what it wrote goes with the resident's file.
bool create(QFile& file,const QString& path) {
 const int fd=::open(QFile::encodeName(path).constData(),O_WRONLY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return false;
 struct stat info{};
 if(::fstat(fd,&info)!=0||!S_ISREG(info.st_mode)||info.st_size!=0||info.st_uid!=::geteuid()||(info.st_mode&077)!=0){::close(fd);return false;}
 return file.open(fd,QIODevice::WriteOnly,QFileDevice::AutoCloseHandle);
}
// Writes to a file and hashes what it wrote.
struct Output {
 QFile file;QCryptographicHash hash{QCryptographicHash::Sha256};qint64 bytes=0;bool ok=true;
 bool write(const char* data,qint64 size){if(!ok)return false;ok=file.write(data,size)==size;hash.addData(QByteArrayView(data,size));bytes+=size;return ok;}
 QJsonObject result(){return {{"bytes",double(bytes)},{"sha256",QString::fromLatin1(hash.result().toHex())}};}
};
// Base64 of a byte stream in 3-byte groups.
struct Base64Sink {
 Output& out;QByteArray pending;
 bool write(const char* data,qint64 size){pending.append(data,size);const auto whole=pending.size()-pending.size()%3;
  if(whole<=0)return true;const auto text=pending.left(whole).toBase64();pending.remove(0,whole);return out.write(text.constData(),text.size());}
 bool finish(){const auto text=pending.toBase64();pending.clear();return out.write(text.constData(),text.size());}
};
Error invalid() {return {"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::the_encryption_request_is_invalid(),{}};}
// One item of a page as the resident described it.
struct PageInput {QString path,sha256,name;qint64 bytes=0;};
// The bundle as one stream: its head, then each item read from its own file, hashed as it is read
// and checked against the size and SHA-256 the resident recorded. Everything read also goes into
// the bundle output. An item that is missing, has another size or another hash stops the stream
// with page_item_changed; nothing after it is read.
class BundleSource final:public QIODevice {
public:
 BundleSource(QByteArray head,QList<PageInput> inputs,Output& bundle):head_(std::move(head)),inputs_(std::move(inputs)),bundle_(bundle) {}
 Error error;
 bool isSequential() const override {return true;}
 // Checks the items after the last byte read: only empty ones can be left.
 bool complete() {
  while(error.code.isEmpty()&&index_<inputs_.size()){if(!file_.isOpen()&&!start())return false;if(remaining_!=0)return false;if(!end())return false;}
  return error.code.isEmpty()&&headAt_==head_.size();
 }
protected:
 qint64 readData(char* data,qint64 maximum) override {
  qint64 done=0;
  while(done<maximum&&error.code.isEmpty()) {
   if(headAt_<head_.size()) {
    const auto take=qMin<qint64>(maximum-done,head_.size()-headAt_);std::memcpy(data+done,head_.constData()+headAt_,size_t(take));
    if(!tee(data+done,take))return -1;
    headAt_+=take;done+=take;continue;
   }
   if(index_>=inputs_.size())break;
   if(!file_.isOpen()&&!start())return -1;
   if(remaining_>0) {
    const auto got=file_.read(data+done,qMin(maximum-done,remaining_));
    if(got<=0){changed();return -1;}
    hash_.addData(QByteArrayView(data+done,got));if(!tee(data+done,got))return -1;
    remaining_-=got;done+=got;
   }
   if(remaining_==0&&!end())return -1;
  }
  return error.code.isEmpty()?done:-1;
 }
 qint64 writeData(const char*,qint64) override {return -1;}
private:
 QByteArray head_;QList<PageInput> inputs_;Output& bundle_;
 qsizetype headAt_=0,index_=0;qint64 remaining_=0;QFile file_;QCryptographicHash hash_{QCryptographicHash::Sha256};
 void changed() {
  const auto& input=inputs_[index_];
  error={"page_item_changed",putgd::strings::encrypt::encrypt_job_main::item_index_name_changed_after(index_+1, input.name),
   {{"index",int(index_)},{"name",input.name}}};
  file_.close();
 }
 bool tee(const char* data,qint64 size) {
  if(bundle_.write(data,size))return true;
  error={"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_write_the_pages_bundle(),{}};return false;
 }
 bool start() {
  file_.setFileName(inputs_[index_].path);hash_.reset();
  if(!file_.open(QIODevice::ReadOnly)||file_.size()!=inputs_[index_].bytes){changed();return false;}
  remaining_=inputs_[index_].bytes;return true;
 }
 bool end() {
  // The file grew while it was read, or its bytes aren't the ones recorded.
  char extra;
  if(file_.read(&extra,1)!=0||QString::fromLatin1(hash_.result().toHex())!=inputs_[index_].sha256){changed();return false;}
  file_.close();++index_;return true;
 }
};
bool hex64(const QString& text) {
 if(text.size()!=64)return false;
 for(const QChar c:text)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;
 return true;
}
// A page (#2179): the plaintext bundle and the page that holds it, encrypted or plain.
int runPageJob(const QJsonObject& request,const QString& passphrase) {
 const bool encrypting=request.value("encrypt").toBool();
 if(!request.value("encrypt").isBool()||!request.value("manifest").isString()||!request.value("title").isString()||!request.value("inputs").isArray()
    ||!request.value("bundle").isString()||!request.value("page").isString()||(!encrypting&&!passphrase.isEmpty()))return refuse(invalid());
 const auto decoded=QByteArray::fromBase64Encoding(request.value("manifest").toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
 if(!decoded)return refuse(invalid());
 const auto manifestBytes=decoded.decoded;
 PageManifest manifest;
 if(auto e=decodePageManifest(manifestBytes,manifest))return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::page_request_invalid(e.details.value("rule").toString()),e.details});
 const auto title=request.value("title").toString();const auto list=request.value("inputs").toArray();
 if(title!=manifest.title||list.size()!=manifest.items.size())return refuse(invalid());
 QList<PageInput> inputs;QList<qint64> sizes;
 for(qsizetype i=0;i<list.size();++i) {
  const auto entry=list.at(i).toObject();const auto& item=manifest.items[i];
  if(!entry.value("path").isString()||!hex64(entry.value("sha256").toString())||!entry.value("bytes").isDouble()||qint64(entry.value("bytes").toDouble())!=item.size)return refuse(invalid());
  inputs.append({entry.value("path").toString(),entry.value("sha256").toString(),item.name,item.size});sizes.append(item.size);
 }
 const qint64 total=pageBundleBytes(manifestBytes.size(),sizes);
 if(total>pageLimit)return refuse({"page_too_large",putgd::strings::encrypt::encrypt_job_main::page_holds_more_than_64(),{{"contentBytes",double(total)},{"limitBytes",double(pageLimit)}}});
 QByteArray key;
 const auto wipeKey=qScopeGuard([&key]{if(!key.isEmpty())OPENSSL_cleanse(key.data(),size_t(key.size()));});
 if(encrypting){key=randomKey();if(key.isEmpty())return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_make_a_key(),{}});}
 Output bundle,page;
 if(!create(bundle.file,request.value("bundle").toString()))return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_open_the_file_the(),{}});
 if(!create(page.file,request.value("page").toString()))return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_open_the_file_the_2(),{}});
 const Meta meta{pageMetaName(title),QString::fromLatin1(pageType),total};
 const auto form=encrypting?PageForm::Inline:PageForm::Plain;
 const auto prefix=pagePrefix(form),suffix=pageSuffix(),open=dataOpen(form);
 page.write(prefix.constData(),prefix.size());page.write(open.constData(),open.size());
 BundleSource source(pageBundleHead(manifestBytes),inputs,bundle);source.open(QIODevice::ReadOnly|QIODevice::Unbuffered);
 Base64Sink text{page,{}};
 if(encrypting) {
  const auto e=encrypt(source,meta,key,passphrase,[&text](const char* d,qint64 n){return text.write(d,n);});
  if(source.error)return refuse(source.error);
  if(e)return refuse(e);
 }else {
  const auto head=encodeMeta(meta);text.write(head.constData(),head.size());
  QByteArray buffer(1048576,'\0');qint64 read=0;
  while(read<total) {
   const auto got=source.read(buffer.data(),qMin<qint64>(buffer.size(),total-read));
   if(got<=0)return refuse(source.error?source.error:Error{"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_read_the_pages_items(),{}});
   text.write(buffer.constData(),got);read+=got;
  }
 }
 if(!source.complete())return refuse(source.error?source.error:invalid());
 text.finish();
 const auto close=dataClose();page.write(close.constData(),close.size());page.write(suffix.constData(),suffix.size());
 if(!bundle.ok||bundle.bytes!=total||!bundle.file.flush()||::fsync(bundle.file.handle())!=0)return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_write_the_pages_bundle(),{}});
 if(!page.ok||!page.file.flush()||::fsync(page.file.handle())!=0)return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_write_the_page(),{}});
 QJsonObject result{{"ok",true},{"bundle",bundle.result()},{"page",page.result()}};
 if(encrypting)result["key"]=fragment(key);
 return reply(result);
}
}
bool isEncryptJob(int argc,char** argv) {return argc==2&&std::strcmp(argv[1],"--encrypt-job")==0;}
int runEncryptJob() {
 QByteArray input;char chunk[4096];
 // The request carries the passphrase: both buffers are wiped on every way out.
 const auto wipeInput=qScopeGuard([&]{OPENSSL_cleanse(chunk,sizeof(chunk));if(input.capacity()>0){input.resize(input.capacity());OPENSSL_cleanse(input.data(),size_t(input.size()));}});
 // A page's request carries its manifest (up to 256 KiB) and every item's path; a file's is small.
 while(const auto count=std::fread(chunk,1,sizeof(chunk),stdin)){input.append(chunk,qsizetype(count));if(input.size()>524288)return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::the_encryption_request_is_too(),{}});}
 const auto requestBytes=input.size();
 auto request=QJsonDocument::fromJson(input).object();OPENSSL_cleanse(input.data(),size_t(input.size()));
 const bool pageRequest=request.value("kind")==QJsonValue("page");
 if(!pageRequest&&requestBytes>65536)return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::the_encryption_request_is_too(),{}});
 // A passphrase that is there but not text is refused, never read as none.
 if(request.contains("passphrase")&&!request["passphrase"].isString())return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::the_encryption_request_is_invalid(),{}});
 QString passphrase=request["passphrase"].toString();request.remove("passphrase");
 // The passphrase's own copy is wiped on every way out too. The parsed request's storage is
 // freed above; this child exits right after, with core dumps off (EncryptJob sets RLIMIT_CORE 0).
 const auto wipePassphrase=qScopeGuard([&passphrase]{if(!passphrase.isEmpty())OPENSSL_cleanse(passphrase.data(),size_t(passphrase.size())*sizeof(QChar));});
 if(!viewerIntact())return refuse({"encrypt_viewer_changed",putgd::strings::encrypt::encrypt_job_main::builds_encrypted_link_viewer_doesnt(),{}});
 if(pageRequest)return runPageJob(request,passphrase);
 const bool split=request["form"].toString()=="split";
 const qint64 bytes=qint64(request["bytes"].toDouble(-1));
 if(!request["input"].isString()||!request["page"].isString()||bytes<0||bytes>encryptLimit||(!split&&bytes>inlineLimit)||(request["form"]!="inline"&&!split))
  return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::the_encryption_request_is_invalid(),{}});
 if(split&&(!request["data"].isString()||!validBinName(request["bin"].toString())))return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::the_encryption_request_is_invalid(),{}});
 QFile source(request["input"].toString());
 if(!source.open(QIODevice::ReadOnly)||source.size()!=bytes)return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_read_the_file_to(),{}});
 auto key=randomKey();if(key.isEmpty())return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_make_a_key(),{}});
 const auto wipeKey=qScopeGuard([&key]{OPENSSL_cleanse(key.data(),size_t(key.size()));});
 const Meta meta{request["name"].toString(),request["type"].toString(),bytes};
 Output page;if(!create(page.file,request["page"].toString()))return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_open_the_file_the_3(),{}});
 const auto prefix=pagePrefix(split),suffix=pageSuffix(),open=dataOpen(split,request["bin"].toString());
 page.write(prefix.constData(),prefix.size());page.write(open.constData(),open.size());
 QJsonObject result{{"ok",true}};
 if(split) {
  Output data;if(!create(data.file,request["data"].toString()))return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_open_the_file_the_4(),{}});
  if(auto e=encrypt(source,meta,key,passphrase,[&data](const char* d,qint64 n){return data.write(d,n);}))return refuse(e);
  if(!data.ok||!data.file.flush()||::fsync(data.file.handle())!=0)return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_write_the_encrypted_data(),{}});
  result["data"]=data.result();
 }else {
  Base64Sink text{page,{}};
  if(auto e=encrypt(source,meta,key,passphrase,[&text](const char* d,qint64 n){return text.write(d,n);}))return refuse(e);
  text.finish();
 }
 const auto close=dataClose();page.write(close.constData(),close.size());page.write(suffix.constData(),suffix.size());
 if(!page.ok||!page.file.flush()||::fsync(page.file.handle())!=0)return refuse({"encrypt_failed",putgd::strings::encrypt::encrypt_job_main::couldnt_write_the_encrypted_page(),{}});
 result["page"]=page.result();result["key"]=fragment(key);
 return reply(result);
}
}
