#include "encrypt/EncryptCrypto.h"
#include "core/EncryptJob.h"
#include "encrypt/EncryptPage.h"
#include "encrypt/PageBundle.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QDir>
#include <QTemporaryDir>
#include <QEventLoop>
#include <QTimer>
#include <QTest>
#include <memory>
using namespace putgd;
namespace {
const QString vectorsPath=QStringLiteral("tests/fixtures/encrypt/vectors.json");
QByteArray content(const QJsonObject& spec) {
 if(spec.contains("text"))return spec["text"].toString().toUtf8();
 if(spec.contains("hex"))return QByteArray::fromHex(spec["hex"].toString().toLatin1());
 const qint64 size=qint64(spec["pattern"].toDouble());QByteArray out(size,'\0');
 for(qint64 i=0;i<size;++i)out[i]=char((i*31+7)%251);
 return out;
}
struct Vector {QJsonObject json;QByteArray plain,key;encrypt::Fixed fixed;encrypt::Meta meta;QString passphrase;int iterations=0;};
Vector vector(const QJsonObject& json) {
 Vector v;v.json=json;v.plain=content(json["content"].toObject());v.key=QByteArray::fromHex(json["link"].toString().toLatin1());
 v.fixed={QByteArray::fromHex(json["salt"].toString().toLatin1()),QByteArray::fromHex(json["noncePrefix"].toString().toLatin1())};
 v.meta={json["name"].toString(),json["type"].toString(),v.plain.size()};v.passphrase=json["passphrase"].toString();v.iterations=json["iterations"].toInt();
 return v;
}
QJsonObject document() {QFile file(vectorsPath);if(!file.open(QIODevice::ReadOnly))return {};return QJsonDocument::fromJson(file.readAll()).object();}
QByteArray encrypted(const Vector& v) {
 QBuffer input;input.setData(v.plain);input.open(QIODevice::ReadOnly);QByteArray out;
 const auto error=encrypt::encrypt(input,v.meta,v.key,v.passphrase,[&out](const char* d,qint64 n){out.append(d,n);return true;},v.iterations?v.iterations:encrypt::passphraseIterations,v.fixed);
 return error?QByteArray():out;
}
Error opened(const QByteArray& container,const QByteArray& key,const QString& passphrase,QByteArray* plain=nullptr,encrypt::Meta* meta=nullptr) {
 QBuffer input;input.setData(container);input.open(QIODevice::ReadOnly);QByteArray out;
 const auto error=encrypt::open(input,container.size(),key,passphrase,[&out](const char* d,qint64 n){out.append(d,n);return true;},meta);
 if(plain)*plain=out;return error;
}
Vector named(const QString& id) {for(const auto& entry:document()["vectors"].toArray())if(entry.toObject()["id"]==id)return vector(entry.toObject());return {};}
constexpr qint64 full=encrypt::chunkBytes+encrypt::tagBytes;
// A page vector (#2179): its manifest, its bundle and, for the encrypted one, its fixed key material.
struct PageVector {QJsonObject json;encrypt::PageManifest manifest;QList<QByteArray> contents;QByteArray manifestBytes,bundle;};
PageVector pageVector(const QJsonObject& json) {
 PageVector v;v.json=json;v.manifest.title=json.value("title").toString();
 for(const auto entry:json.value("items").toArray()) {
  const auto item=entry.toObject();const auto bytes=content(item.value("content").toObject());
  v.manifest.items.append({item.value("name").toString(),item.value("type").toString(),bytes.size(),item.value("caption").toString()});v.contents.append(bytes);
 }
 v.manifestBytes=encrypt::encodePageManifest(v.manifest);v.bundle=encrypt::pageBundleHead(v.manifestBytes);
 for(const auto& bytes:v.contents)v.bundle+=bytes;
 return v;
}
PageVector namedPage(const QString& id) {for(const auto entry:document().value("pages").toArray())if(entry.toObject().value("id")==id)return pageVector(entry.toObject());return {};}
encrypt::Meta pageMeta(const PageVector& v) {return {encrypt::pageMetaName(v.manifest.title),QString::fromLatin1(encrypt::pageType),v.bundle.size()};}
QString hexSha(const QByteArray& bytes) {return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());}
QJsonObject job(const QString& cli,const QJsonObject& request) {
 QProcess process;process.start(cli,{"--encrypt-job"});if(!process.waitForStarted())return {};
 process.write(QJsonDocument(request).toJson(QJsonDocument::Compact));process.closeWriteChannel();process.waitForFinished(60000);
 return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
}
// The resident's part: each output an empty private file made before the helper starts.
bool made(const QString& path) {QFile out(path);return out.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&out.setPermissions(QFile::ReadOwner|QFile::WriteOwner);}
// Serves one fixed body over loopback http to whoever asks, for putgd-cli open.
class OnePageServer {
public:
 explicit OnePageServer(QByteArray body):body_(std::move(body)) {
  server_.listen(QHostAddress::LocalHost);
  QObject::connect(&server_,&QTcpServer::newConnection,&server_,[this]{
   while(auto* socket=server_.nextPendingConnection()) {
    // The request may arrive in pieces: answer once its headers are all there.
    auto request=std::make_shared<QByteArray>();
    QObject::connect(socket,&QTcpSocket::readyRead,socket,[this,socket,request]{
     request->append(socket->readAll());
     if(!request->contains("\r\n\r\n"))return;
     request->clear();
     socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\nContent-Length: "+QByteArray::number(body_.size())+"\r\n\r\n"+body_);
     socket->disconnectFromHost();});
    QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
   }});
 }
 QString url(const QString& fragment={}) const {return QStringLiteral("http://127.0.0.1:%1/Q7mz2PaX0bLk.html").arg(server_.serverPort())+(fragment.isEmpty()?QString():"#"+fragment);}
private:
 QByteArray body_;QTcpServer server_;
};
// putgd-cli open, run while this thread keeps serving the page.
QJsonObject openWithCli(const QString& cli,const QString& url,const QStringList& extra,const QString& directory) {
 QProcess process;process.setWorkingDirectory(directory);process.start(cli,QStringList{"open",url}+extra);
 if(!process.waitForStarted())return {};
 QEventLoop loop;QObject::connect(&process,&QProcess::finished,&loop,&QEventLoop::quit);
 // A hung CLI fails this check in a minute instead of holding the whole suite, and what it wrote before it hung
 // never counts as its answer.
 bool timedOut=false;
 QTimer::singleShot(60000,&loop,[&]{timedOut=true;process.kill();loop.quit();});
 if(process.state()!=QProcess::NotRunning)loop.exec();
 if(timedOut)return {};
 return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
}
}
// Encrypted links (#2079): the container format against fixed vectors, every way a
// container can be changed, and the pinned viewer page.
class EncryptTest:public QObject {
 Q_OBJECT
 static Error opened_(const QByteArray& container,const QByteArray& key,const QString& passphrase,QByteArray& plain,encrypt::Meta& meta) {return opened(container,key,passphrase,&plain,&meta);}
private slots:
 // Each vector encrypts to the same bytes every time and opens to its file and description.
 // PUTGD_ENCRYPT_WRITE_VECTORS=1 rewrites the hashes and small containers (a format change only).
 void vectorsEncryptAndOpenIdentically() {
  auto doc=document();auto list=doc["vectors"].toArray();QVERIFY(!list.isEmpty());
  const bool write=qEnvironmentVariableIsSet("PUTGD_ENCRYPT_WRITE_VECTORS");
  for(qsizetype i=0;i<list.size();++i) {
   auto json=list[i].toObject();const auto v=vector(json);
   const auto container=encrypted(v);QVERIFY2(!container.isEmpty(),qPrintable(json["id"].toString()));
   QCOMPARE(container.size(),encrypt::containerBytes(encrypt::encodeMeta(v.meta).size()+v.plain.size()));
   const auto digest=QString::fromLatin1(QCryptographicHash::hash(container,QCryptographicHash::Sha256).toHex());
   if(write){json["containerSha256"]=digest;json["container"]=container.size()<65536?QString::fromLatin1(container.toBase64()):QString();list[i]=json;}
   else {
    QCOMPARE(digest,json["containerSha256"].toString());
    if(!json["container"].toString().isEmpty())QCOMPARE(container,QByteArray::fromBase64(json["container"].toString().toLatin1()));
   }
   QByteArray plain;encrypt::Meta meta;const auto error=opened(container,v.key,v.passphrase,&plain,&meta);
   QVERIFY2(!error,qPrintable(json["id"].toString()+": "+error.message));
   QCOMPARE(plain,v.plain);QCOMPARE(meta.name,v.meta.name);QCOMPARE(meta.type,v.meta.type);QCOMPARE(meta.size,v.meta.size);
  }
  if(write){doc["vectors"]=list;QFile file(vectorsPath);QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(doc).toJson(QJsonDocument::Indented));}
 }
 // Every chunk but the last is full; a plaintext of exactly one chunk is one last chunk.
 void boundaryVectorIsOneFullChunk() {
  const auto v=named("boundary");QCOMPARE(encrypt::encodeMeta(v.meta).size()+v.plain.size(),encrypt::chunkBytes);
  QCOMPARE(encrypted(v).size(),qint64(encrypt::headerBytes)+full);
 }
 void changedBytesNeverOpen() {
  const auto v=named("multi");const auto container=encrypted(v);QVERIFY(container.size()>encrypt::headerBytes+2*full);
  const auto damaged=[&](const QByteArray& bytes){return opened(bytes,v.key,{}).code;};
  // One bit anywhere: the header's magic, version, flags, chunk size, salt, nonce prefix,
  // reserved bytes and key check, and the first, middle and last chunk and their tags.
  for(const qint64 at:{0LL,8LL,9LL,13LL,17LL,25LL,55LL,60LL,70LL,96LL,96+full-1,96+full+500,qint64(container.size())-17,qint64(container.size())-1}) {
   auto changed=container;changed[at]=char(changed[at]^0x01);
   const auto code=damaged(changed);QVERIFY2(code=="encrypt_damaged"||code=="encrypt_version",qPrintable(QString::number(at)+" "+code));
  }
  // Cut: the last chunk gone (the new last isn't marked last), one byte gone, all but the header.
  QCOMPARE(damaged(container.left(encrypt::headerBytes+2*full)),QString("encrypt_damaged"));
  QCOMPARE(damaged(container.chopped(1)),QString("encrypt_damaged"));
  QCOMPARE(damaged(container.left(encrypt::headerBytes)),QString("encrypt_damaged"));
  QCOMPARE(damaged(container.left(encrypt::headerBytes+full)),QString("encrypt_damaged"));
  // Reordered chunks, a chunk repeated, bytes added after the end.
  const auto head=container.left(encrypt::headerBytes),c0=container.mid(encrypt::headerBytes,full),c1=container.mid(encrypt::headerBytes+full,full),c2=container.mid(encrypt::headerBytes+2*full);
  QCOMPARE(damaged(head+c1+c0+c2),QString("encrypt_damaged"));
  QCOMPARE(damaged(head+c0+c1+c1+c2),QString("encrypt_damaged"));
  QCOMPARE(damaged(head+c0+c2),QString("encrypt_damaged"));
  QCOMPARE(damaged(container+QByteArray(17,'\0')),QString("encrypt_damaged"));
  // A chunk from another container with the same key but a different salt.
  auto other=v;other.fixed.salt[0]=char(other.fixed.salt[0]^1);const auto second=encrypted(other);
  QCOMPARE(damaged(head+second.mid(encrypt::headerBytes,full)+c1+c2),QString("encrypt_damaged"));
  // Nothing of a chunk that fails is written.
  QByteArray plain;opened(head+c0+c1,v.key,{},&plain);QCOMPARE(plain.size(),encrypt::chunkBytes-encrypt::encodeMeta(v.meta).size());
 }
 void wrongKeyNeverOpens() {
  const auto v=named("hello");const auto container=encrypted(v);
  auto key=v.key;key[31]=char(key[31]^0x80);
  QCOMPARE(opened(container,key,{}).code,QString("encrypt_damaged"));
  QCOMPARE(opened(container,QByteArray(32,'\0'),{}).code,QString("encrypt_damaged"));
  QCOMPARE(opened(container,v.key.left(31),{}).code,QString("encrypt_damaged"));
 }
 // The passphrase is a second factor: the key alone, or a wrong passphrase, opens nothing.
 // Its Unicode form doesn't matter (NFC on both sides).
 void passphraseIsASecondFactor() {
  const auto v=named("passphrase");const auto container=encrypted(v);
  QCOMPARE(opened(container,v.key,{}).code,QString("encrypt_passphrase_required"));
  QCOMPARE(opened(container,v.key,"ete ☃ battery").code,QString("encrypt_passphrase"));
  QCOMPARE(opened(container,v.key,v.passphrase+" ").code,QString("encrypt_passphrase"));
  QByteArray plain;QVERIFY(!opened(container,v.key,QString::fromUtf8("été ☃ battery"),&plain));QCOMPARE(plain,v.plain);
  auto key=v.key;key[0]=char(key[0]^1);QCOMPARE(opened(container,key,v.passphrase).code,QString("encrypt_damaged"));
  // The header records the passphrase: clearing its flag breaks the key check.
  auto cleared=container;cleared[9]=0;for(int i=16;i<20;++i)cleared[i]=0;QCOMPARE(opened(cleared,v.key,{}).code,QString("encrypt_damaged"));
  // A passphrase nobody can type into the viewer's field or a passphrase file is refused, and
  // the 1024-byte limit counts the normalized form both sides derive from.
  for(const auto& bad:{QStringLiteral("two\nlines"),QStringLiteral("cr\rhere"),QString(1025,QChar('a'))}){auto refused=v;refused.passphrase=bad;QVERIFY(encrypted(refused).isEmpty());}
  auto longest=v;longest.passphrase=QString(1024,QChar('a'));QVERIFY(!encrypted(longest).isEmpty());
  // Without a fixed salt every encrypt differs.
  auto random=v;random.fixed={};QVERIFY(encrypted(random)!=encrypted(random));
 }
 void fragmentsCarryOnlyCanonicalKeys() {
  const auto v=named("hello");const auto text=encrypt::fragment(v.key);
  QCOMPARE(text.size(),46);QVERIFY(text.startsWith("v1."));
  QCOMPARE(encrypt::keyFromFragment(text),v.key);QCOMPARE(encrypt::keyFromFragment("#"+text),v.key);
  QVERIFY(encrypt::keyFromFragment(text.chopped(1)).isEmpty());QVERIFY(encrypt::keyFromFragment("v2."+text.mid(3)).isEmpty());
  QVERIFY(encrypt::keyFromFragment(text.left(45)+"+").isEmpty());
  // The last character holds 4 unused bits: a different one decoding to the same key isn't the key's form.
  auto last=text;const QString alphabet="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  last[45]=alphabet[(alphabet.indexOf(text[45])|1)==alphabet.indexOf(text[45])?alphabet.indexOf(text[45])-1:alphabet.indexOf(text[45])+1];
  QVERIFY(encrypt::keyFromFragment(last).isEmpty());
  QCOMPARE(encrypt::randomKey().size(),32);QVERIFY(encrypt::randomKey()!=encrypt::randomKey());
 }
 // The compiled-in viewer is src/encrypt/viewer.html byte for byte, at the pinned hash.
 void viewerIsPinned() {
  QVERIFY(encrypt::viewerIntact());
  QFile file("src/encrypt/viewer.html");QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),encrypt::viewer());
  QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(encrypt::viewer(),QCryptographicHash::Sha256).toHex()),QString::fromLatin1(encrypt::viewerSha256));
  const auto csp=encrypt::pagePrefix(false);
  QVERIFY(csp.contains("default-src 'none'"));QVERIFY(csp.contains("img-src blob:; media-src blob:; connect-src 'none'"));
  QVERIFY(encrypt::pagePrefix(true).contains("connect-src 'self'"));QVERIFY(!encrypt::pagePrefix(true).contains("connect-src 'none'"));
  QVERIFY(!encrypt::viewer().contains("http://")&&!encrypt::viewer().contains("https://"));
 }
 void pagesParseOnlyWhenUnchanged() {
  const auto container=encrypted(named("hello"));
  const auto page=encrypt::pagePrefix(false)+encrypt::dataOpen(false)+container.toBase64()+encrypt::dataClose()+encrypt::pageSuffix();
  encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(page,parsed));QVERIFY(!parsed.split);QCOMPARE(QByteArray::fromBase64(parsed.base64),container);
  const auto split=encrypt::pagePrefix(true)+encrypt::dataOpen(true,"k3Xq9vTa2mPw.bin")+encrypt::dataClose()+encrypt::pageSuffix();
  QVERIFY(!encrypt::parsePage(split,parsed));QVERIFY(parsed.split);QCOMPARE(parsed.bin,QString("k3Xq9vTa2mPw.bin"));
  // Any change outside the data, a split page under the inline CSP, a bad name or data.
  auto changed=page;changed.replace("Encrypted with put.gd","Encrypted with put.gx");QCOMPARE(encrypt::parsePage(changed,parsed).code,QString("encrypt_page_changed"));
  auto script=page;script.replace("\"use strict\";","\"use strict\";fetch('//x');");QCOMPARE(encrypt::parsePage(script,parsed).code,QString("encrypt_page_changed"));
  QCOMPARE(encrypt::parsePage(encrypt::pagePrefix(false)+encrypt::dataOpen(true,"a.bin")+encrypt::dataClose()+encrypt::pageSuffix(),parsed).code,QString("encrypt_page_changed"));
  QCOMPARE(encrypt::parsePage(encrypt::pagePrefix(true)+encrypt::dataOpen(true,"../a.bin")+encrypt::dataClose()+encrypt::pageSuffix(),parsed).code,QString("encrypt_page_changed"));
  QCOMPARE(encrypt::parsePage(encrypt::pagePrefix(false)+encrypt::dataOpen(false)+"QUJD</script><script>x"+encrypt::dataClose()+encrypt::pageSuffix(),parsed).code,QString("encrypt_page_changed"));
  QCOMPARE(encrypt::parsePage(encrypt::pagePrefix(false)+encrypt::dataOpen(false)+"QUJ=D==="+encrypt::dataClose()+encrypt::pageSuffix(),parsed).code,QString("encrypt_page_changed"));
 }
 // The Test check's page is the probe vector, and opens with its public key.
 void probePageIsTheProbeVector() {
  const auto v=named("probe");encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(encrypt::probePage(),parsed));
  QCOMPARE(QByteArray::fromBase64(parsed.base64),encrypted(v));
  QCOMPARE(encrypt::keyFromFragment(encrypt::probeFragment()),v.key);
 }

 // Pages (#2179): each page vector builds to the same bundle, container and plain stream every
 // time, and opens back to its manifest and items. PUTGD_ENCRYPT_WRITE_VECTORS=1 rewrites them.
 void pageVectorsBuildAndOpen() {
  auto doc=document();auto list=doc.value("pages").toArray();QCOMPARE(list.size(),2);
  const bool write=qEnvironmentVariableIsSet("PUTGD_ENCRYPT_WRITE_VECTORS");
  for(qsizetype i=0;i<list.size();++i) {
   auto json=list.at(i).toObject();const auto v=pageVector(json);const auto id=json.value("id").toString();
   QVERIFY2(!encrypt::checkPageManifest(v.manifest),qPrintable(id));
   encrypt::PageManifest back;QVERIFY(!encrypt::decodePageManifest(v.manifestBytes,back));
   QCOMPARE(encrypt::encodePageManifest(back),v.manifestBytes);
   QList<qint64> sizes;for(const auto& item:v.manifest.items)sizes.append(item.size);
   QCOMPARE(encrypt::pageBundleBytes(v.manifestBytes.size(),sizes),v.bundle.size());
   {QBuffer in;in.setData(v.bundle);in.open(QIODevice::ReadOnly);QVERIFY(!encrypt::readPageBundleHead(in,v.bundle.size(),back));QCOMPARE(in.pos(),4+v.manifestBytes.size());}
   const auto meta=pageMeta(v);
   QByteArray formBytes;QString field,digestField;
   if(json.value("encrypt").toBool()) {
    QBuffer in;in.setData(v.bundle);in.open(QIODevice::ReadOnly);
    const encrypt::Fixed fixed{QByteArray::fromHex(json.value("salt").toString().toLatin1()),QByteArray::fromHex(json.value("noncePrefix").toString().toLatin1())};
    const auto key=QByteArray::fromHex(json.value("link").toString().toLatin1());
    QVERIFY(!encrypt::encrypt(in,meta,key,{},[&formBytes](const char* d,qint64 n){formBytes.append(d,n);return true;},encrypt::passphraseIterations,fixed));
    QByteArray opened;encrypt::Meta openedMeta;QVERIFY(!opened_(formBytes,key,{},opened,openedMeta));
    QCOMPARE(opened,v.bundle);QCOMPARE(openedMeta.type,QString::fromLatin1(encrypt::pageType));QCOMPARE(openedMeta.name,v.manifest.title);
    field="container";digestField="containerSha256";
   }else {
    // The plain form's stream: the meta record, then the bundle.
    formBytes=encrypt::encodeMeta(meta)+v.bundle;QCOMPARE(meta.name,QString("put.gd album"));
    field="stream";digestField="streamSha256";
   }
   const auto form=json.value("encrypt").toBool()?encrypt::PageForm::Inline:encrypt::PageForm::Plain;
   encrypt::ParsedPage parsed;
   QVERIFY(!encrypt::parsePage(encrypt::pagePrefix(form)+encrypt::dataOpen(form)+formBytes.toBase64()+encrypt::dataClose()+encrypt::pageSuffix(),parsed));
   QVERIFY(parsed.form==form);QCOMPARE(QByteArray::fromBase64(parsed.base64),formBytes);
   if(write){json["bundleSha256"]=hexSha(v.bundle);json[digestField]=hexSha(formBytes);json[field]=QString::fromLatin1(formBytes.toBase64());list[i]=json;}
   else {QCOMPARE(hexSha(v.bundle),json.value("bundleSha256").toString());QCOMPARE(hexSha(formBytes),json.value(digestField).toString());QCOMPARE(formBytes,QByteArray::fromBase64(json.value(field).toString().toLatin1()));}
  }
  if(write){doc["pages"]=list;QFile file(vectorsPath);QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(doc).toJson(QJsonDocument::Indented));}
 }
 // A bundle that doesn't add up, a manifest past 256 KB or 64 MiB of content opens nothing and
 // builds nothing: the recipient would get a page with an item missing or cut.
 void brokenPagesAreRefused() {
  const auto v=namedPage("page");QVERIFY(!v.bundle.isEmpty());
  encrypt::PageManifest m;
  const auto head=[&](const QByteArray& bundle){QBuffer in;in.setData(bundle);in.open(QIODevice::ReadOnly);return encrypt::readPageBundleHead(in,bundle.size(),m).code;};
  QCOMPARE(head(v.bundle.chopped(1)),QString("page_damaged"));
  QCOMPARE(head(v.bundle+'x'),QString("page_damaged"));
  // A manifest past 256 KB: 50 items whose captions escape to six bytes a character.
  encrypt::PageManifest big;for(int i=0;i<50;++i)big.items.append({"a.png","image/png",1,QString(1000,QChar(1))});
  QVERIFY(!encrypt::checkPageManifest(big));const auto bigBytes=encrypt::encodePageManifest(big);QVERIFY(bigBytes.size()>encrypt::maximumManifestBytes);
  QCOMPARE(encrypt::decodePageManifest(bigBytes,m).code,QString("page_damaged"));
  QCOMPARE(head(encrypt::pageBundleHead(bigBytes)+QByteArray(50,'x')),QString("page_damaged"));
  // Rules the composer and the resident rely on, and one byte form per manifest.
  auto bad=v.manifest;bad.items[0].name="a/b.png";QCOMPARE(encrypt::checkPageManifest(bad).code,QString("page_damaged"));
  QCOMPARE(encrypt::pageItemName("a/b\\c\nd.png"),QString("a_b_c_d.png"));
  bad=v.manifest;bad.title="two\nlines";QCOMPARE(encrypt::checkPageManifest(bad).code,QString("page_damaged"));
  bad=v.manifest;bad.items.clear();QCOMPARE(encrypt::checkPageManifest(bad).code,QString("page_damaged"));
  auto spaced=v.manifestBytes;spaced.replace("\"v\":1,","\"v\": 1,");QCOMPARE(encrypt::decodePageManifest(spaced,m).code,QString("page_damaged"));
  // Over 64 MiB in all, though each item alone fits.
  QCOMPARE(encrypt::pageBundleBytes(100,{encrypt::pageLimit-104,1}),encrypt::pageLimit+1);
 }
 // Links already shared carry an earlier viewer: each one released stays compiled in and its
 // pages still parse, in the forms it had. Only viewers that show pages have the plain form.
 void earlierViewersStillParse() {
  QVERIFY(encrypt::earlierViewerCount>=1);
  const auto container=encrypted(named("hello"));
  for(int i=0;i<encrypt::earlierViewerCount;++i) {
   const QByteArray pin(encrypt::earlierViewerSha256[i]);const auto bytes=encrypt::earlierViewer(pin);
   QVERIFY2(!bytes.isEmpty(),pin.constData());QCOMPARE(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex(),pin);
   QFile kept("src/encrypt/viewers/"+QString::fromLatin1(pin)+".html");QVERIFY(kept.open(QIODevice::ReadOnly));QCOMPARE(kept.readAll(),bytes);
   const auto at=bytes.indexOf("<!--putgd-sealed-->");const auto prefix=bytes.left(at),suffix=bytes.mid(at+19);
   encrypt::ParsedPage parsed;
   QVERIFY(!encrypt::parsePage(prefix+encrypt::dataOpen(false)+container.toBase64()+encrypt::dataClose()+suffix,parsed));
   QCOMPARE(parsed.viewerSha256,pin);QVERIFY(parsed.form==encrypt::PageForm::Inline);QCOMPARE(QByteArray::fromBase64(parsed.base64),container);
   auto split=prefix;split.replace("connect-src 'none'","connect-src 'self'");
   QVERIFY(!encrypt::parsePage(split+encrypt::dataOpen(true,"k3Xq9vTa2mPw.bin")+encrypt::dataClose()+suffix,parsed));QVERIFY(parsed.split);QCOMPARE(parsed.viewerSha256,pin);
   // The plain form only with a viewer that shows pages: a page shared before a newer viewer still opens.
   const auto plain=prefix+encrypt::dataOpen(encrypt::PageForm::Plain)+container.toBase64()+encrypt::dataClose()+suffix;
   if(encrypt::viewerShowsPages(pin)){QVERIFY(!encrypt::parsePage(plain,parsed));QVERIFY(parsed.form==encrypt::PageForm::Plain);QCOMPARE(parsed.viewerSha256,pin);}
   else QCOMPARE(encrypt::parsePage(plain,parsed).code,QString("encrypt_page_changed"));
  }
  QVERIFY(!encrypt::viewerShowsPages(encrypt::earlierViewerSha256[0]));QVERIFY(encrypt::viewerShowsPages(encrypt::viewerSha256));
  // The first viewer to show pages, released in nightly 26.1202.7925.
  QVERIFY(encrypt::viewerShowsPages("46f1817328c4adfe9eaf34d91bc8044ea792aaec95c6d548cdea96fe566c0634"));
  // The album redesign's viewer (#2298), released in nightly 26.1203.8038.
  QVERIFY(encrypt::viewerShowsPages("e50c62a89664fe9a71f4784a5340d4810826d5bf8faaa83666d3a3e67e430db6"));
  QVERIFY(!encrypt::viewerShowsPages(QByteArray(64,'0')));
  encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(encrypt::probePage(),parsed));QCOMPARE(parsed.viewerSha256,QByteArray(encrypt::viewerSha256));
 }
 // The page job through the real helper and EncryptJob: both forms write the bundle and a page
 // that opens to it; a plain page gets no key; an item that changed after Share builds nothing
 // and names its index; a passphrase never goes with a plain page; over 64 MiB builds nothing.
 void pageJobBuildsBothForms() {
  const auto cli=qEnvironmentVariable("PUTGD_TEST_CLI");if(cli.isEmpty())QSKIP("PUTGD_TEST_CLI is not set");
  QTemporaryDir dir;QVERIFY(dir.isValid());
  const auto v=namedPage("page");QList<EncryptJob::PageInput> inputs;
  for(qsizetype i=0;i<v.contents.size();++i){QFile f(dir.filePath(QString::number(i)));QVERIFY(f.open(QIODevice::WriteOnly));f.write(v.contents[i]);f.close();inputs.append({f.fileName(),v.contents[i].size(),hexSha(v.contents[i])});}
  const EncryptJob builder(cli);
  for(const bool encrypting:{true,false}) {
   const auto title=encrypting?v.manifest.title:QString();auto manifest=v.manifest;manifest.title=title;const auto bytes=encrypt::encodePageManifest(manifest);
   auto bundle=encrypt::pageBundleHead(bytes);for(const auto& c:v.contents)bundle+=c;
   const auto result=builder.runPage(bytes,inputs,title,encrypting,dir.path(),encrypting?QStringLiteral("hunter2"):QString());
   QVERIFY2(!result.error,qPrintable(result.error.code+" "+result.error.message));
   QCOMPARE(result.bundle.mime,QString::fromLatin1(encrypt::pageType));QCOMPARE(result.page.mime,QString("text/html"));
   QFile b(result.bundle.path);QVERIFY(b.open(QIODevice::ReadOnly));QCOMPARE(b.readAll(),bundle);
   QFile p(result.page.path);QVERIFY(p.open(QIODevice::ReadOnly));encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(p.readAll(),parsed));
   const auto stream=QByteArray::fromBase64(parsed.base64);
   if(encrypting) {
    QVERIFY(parsed.form==encrypt::PageForm::Inline);
    QByteArray opened;encrypt::Meta meta;QVERIFY(!opened_(stream,encrypt::keyFromFragment(result.key),"hunter2",opened,meta));QCOMPARE(opened,bundle);
   }else {
    // A plain page is never recorded as encrypted: no key, and the plain form.
    QVERIFY(result.key.isEmpty());QVERIFY(parsed.form==encrypt::PageForm::Plain);
    QCOMPARE(stream,encrypt::encodeMeta({"put.gd album",QString::fromLatin1(encrypt::pageType),bundle.size()})+bundle);
   }
  }
  // Item 2 changed after Share: refused with its index, and nothing is left in the folder.
  auto changed=inputs;{QFile f(changed[1].path);QVERIFY(f.open(QIODevice::WriteOnly|QIODevice::Truncate));f.write(QByteArray(v.contents[1]).replace('s','S'));}
  const auto before=QDir(dir.path()).entryList(QDir::Files).size();
  const auto refused=builder.runPage(v.manifestBytes,changed,v.manifest.title,false,dir.path(),{});
  QCOMPARE(refused.error.code,QString("page_item_changed"));QCOMPARE(refused.error.details.value("index").toInt(-1),1);
  QVERIFY(refused.bundle.path.isEmpty()&&refused.page.path.isEmpty());QCOMPARE(QDir(dir.path()).entryList(QDir::Files).size(),before);
  // A plain page with a passphrase, and a bundle over 64 MiB, at the helper itself.
  auto request=QJsonObject{{"kind","page"},{"manifest",QString::fromLatin1(v.manifestBytes.toBase64())},{"title",v.manifest.title},{"encrypt",false},
   {"bundle",dir.filePath("b1")},{"page",dir.filePath("p1")},{"passphrase","x"}};
  QJsonArray list;for(const auto& input:inputs)list.append(QJsonObject{{"path",input.path},{"bytes",double(input.bytes)},{"sha256",input.sha256}});request["inputs"]=list;
  QVERIFY(made(dir.filePath("b1"))&&made(dir.filePath("p1")));
  QCOMPARE(job(cli,request).value("ok"),QJsonValue(false));QCOMPARE(QFileInfo(dir.filePath("p1")).size(),0);
  encrypt::PageManifest huge;huge.items={{"a.webm","video/webm",encrypt::pageLimit-10,""},{"b.webm","video/webm",100,""}};
  const auto hugeBytes=encrypt::encodePageManifest(huge);request["manifest"]=QString::fromLatin1(hugeBytes.toBase64());request["title"]="";request.remove("passphrase");
  request["inputs"]=QJsonArray{QJsonObject{{"path",dir.filePath("none")},{"bytes",double(encrypt::pageLimit-10)},{"sha256",QString(64,'0')}},QJsonObject{{"path",dir.filePath("none")},{"bytes",100.0},{"sha256",QString(64,'0')}}};
  const auto tooLarge=job(cli,request);QCOMPARE(tooLarge.value("error").toObject().value("code").toString(),QString("page_too_large"));
 }
 // putgd-cli open: a link made with an earlier viewer still opens as its file; a page opens into
 // a new folder, item by item in order with page.json; a folder already there is never written into.
 void cliOpensPagesAndOldLinks() {
  const auto cli=qEnvironmentVariable("PUTGD_TEST_CLI");if(cli.isEmpty())QSKIP("PUTGD_TEST_CLI is not set");
  QTemporaryDir dir;QVERIFY(dir.isValid());
  {const auto hello=named("hello");const auto old=encrypt::earlierViewer(encrypt::earlierViewerSha256[0]);const auto at=old.indexOf("<!--putgd-sealed-->");
   OnePageServer server(old.left(at)+encrypt::dataOpen(false)+encrypted(hello).toBase64()+encrypt::dataClose()+old.mid(at+19));
   const auto answer=openWithCli(cli,server.url(encrypt::fragment(hello.key)),{"-o","hello.txt"},dir.path());
   QVERIFY2(answer.value("ok").toBool(),QJsonDocument(answer).toJson().constData());
   QFile file(dir.filePath("hello.txt"));QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),hello.plain);}
  for(const auto& id:{QStringLiteral("page"),QStringLiteral("plainpage")}) {
   const auto v=namedPage(id);const auto json=v.json;const bool encrypting=json.value("encrypt").toBool();
   const auto form=encrypting?encrypt::PageForm::Inline:encrypt::PageForm::Plain;
   const auto data=QByteArray::fromBase64(json.value(encrypting?"container":"stream").toString().toLatin1());
   OnePageServer server(encrypt::pagePrefix(form)+encrypt::dataOpen(form)+data.toBase64()+encrypt::dataClose()+encrypt::pageSuffix());
   const auto fragment=encrypting?encrypt::fragment(QByteArray::fromHex(json.value("link").toString().toLatin1())):QString();
   QVERIFY(QDir(dir.path()).mkdir("taken"));QFile mine(dir.filePath("taken/mine.txt"));QVERIFY(mine.open(QIODevice::WriteOnly));mine.write("mine");mine.close();
   const auto refused=openWithCli(cli,server.url(fragment),{"-o","taken"},dir.path());
   QCOMPARE(refused.value("error").toObject().value("code").toString(),QString("encrypt_output_exists"));
   QCOMPARE(QDir(dir.filePath("taken")).entryList(QDir::Files),QStringList{"mine.txt"});
   QVERIFY(QFile::remove(mine.fileName())&&QDir(dir.path()).rmdir("taken"));
   const auto answer=openWithCli(cli,server.url(fragment),{"-o",id},dir.path());
   QVERIFY2(answer.value("ok").toBool(),QJsonDocument(answer).toJson().constData());
   QCOMPARE(answer.value("result").toObject().value("encrypted").toBool(),encrypting);
   const QDir out(dir.filePath(id));
   for(qsizetype i=0;i<v.manifest.items.size();++i) {
    QFile item(out.filePath(QStringLiteral("%1-%2").arg(i+1,2,10,QChar('0')).arg(v.manifest.items[i].name)));
    QVERIFY2(item.open(QIODevice::ReadOnly),qPrintable(item.fileName()));QCOMPARE(item.readAll(),v.contents[i]);
   }
   QFile about(out.filePath("page.json"));QVERIFY(about.open(QIODevice::ReadOnly));const auto page=QJsonDocument::fromJson(about.readAll()).object();
   QCOMPARE(page.value("title").toString(),v.manifest.title);
   const auto items=page.value("items").toArray();QCOMPARE(items.size(),v.manifest.items.size());
   for(qsizetype i=0;i<items.size();++i)QCOMPARE(items.at(i).toObject().value("caption").toString(),v.manifest.items[i].caption);
   QCOMPARE(out.entryList(QDir::Files).size(),v.manifest.items.size()+1);
  }
  // A page shared with an earlier viewer that shows pages still opens as a page, plain or encrypted.
  for(int e=0;e<encrypt::earlierViewerCount;++e) {
   const QByteArray pin(encrypt::earlierViewerSha256[e]);if(!encrypt::viewerShowsPages(pin))continue;
   const auto old=encrypt::earlierViewer(pin);const auto at=old.indexOf("<!--putgd-sealed-->");
   for(const auto& id:{QStringLiteral("page"),QStringLiteral("plainpage")}) {
    const auto v=namedPage(id);const auto json=v.json;const bool encrypting=json.value("encrypt").toBool();
    const auto form=encrypting?encrypt::PageForm::Inline:encrypt::PageForm::Plain;
    const auto data=QByteArray::fromBase64(json.value(encrypting?"container":"stream").toString().toLatin1());
    OnePageServer server(old.left(at)+encrypt::dataOpen(form)+data.toBase64()+encrypt::dataClose()+old.mid(at+19));
    const auto fragment=encrypting?encrypt::fragment(QByteArray::fromHex(json.value("link").toString().toLatin1())):QString();
    const auto target=id+"-"+QString::fromLatin1(pin.left(8));
    const auto answer=openWithCli(cli,server.url(fragment),{"-o",target},dir.path());
    QVERIFY2(answer.value("ok").toBool(),QJsonDocument(answer).toJson().constData());
    const auto result=answer.value("result").toObject();
    QVERIFY(result.value("page").toBool());QCOMPARE(result.value("viewerSha256").toString(),QString::fromLatin1(pin));
    QCOMPARE(QDir(dir.filePath(target)).entryList(QDir::Files).size(),v.manifest.items.size()+1);
   }
  }
 }
 // The resident's helper: putgd-cli --encrypt-job writes a page (and a data file) and answers the key.
 void encryptJobWritesPagesThatOpen() {
  const auto cli=qEnvironmentVariable("PUTGD_TEST_CLI");if(cli.isEmpty())QSKIP("PUTGD_TEST_CLI is not set");
  QTemporaryDir dir;QVERIFY(dir.isValid());
  const auto v=named("multi");QFile in(dir.filePath("in"));QVERIFY(in.open(QIODevice::WriteOnly));in.write(v.plain);in.close();
  for(const bool split:{false,true}) {
   QJsonObject request{{"input",in.fileName()},{"bytes",double(v.plain.size())},{"name","pattern.bin"},{"type","application/octet-stream"},{"form",split?"split":"inline"},
    {"page",dir.filePath(split?"split.html":"inline.html")},{"passphrase","hunter2"}};
   if(split){request["data"]=dir.filePath("split.bin");request["bin"]="Abc123.bin";}
   // The resident makes the outputs, empty and private; the helper only writes into them.
   for(const auto* key:{"page","data"})if(request.contains(key)){QFile out(request[key].toString());QVERIFY(out.open(QIODevice::WriteOnly|QIODevice::NewOnly));QVERIFY(out.setPermissions(QFile::ReadOwner|QFile::WriteOwner));}
   // An output that isn't the resident's empty private file is refused and left as it is.
   {QFile shared(dir.filePath("shared.html"));QVERIFY(shared.open(QIODevice::WriteOnly));shared.close();QVERIFY(QFile::setPermissions(shared.fileName(),QFile::ReadOwner|QFile::WriteOwner|QFile::ReadOther));auto loose=request;loose["page"]=shared.fileName();
    QProcess job;job.start(cli,{"--encrypt-job"});QVERIFY(job.waitForStarted());job.write(QJsonDocument(loose).toJson());job.closeWriteChannel();QVERIFY(job.waitForFinished(60000));
    QCOMPARE(QJsonDocument::fromJson(job.readAllStandardOutput()).object()["ok"],QJsonValue(false));QVERIFY(QFileInfo::exists(shared.fileName()));QCOMPARE(QFileInfo(shared.fileName()).size(),0);}
   QProcess job;job.start(cli,{"--encrypt-job"});QVERIFY(job.waitForStarted());job.write(QJsonDocument(request).toJson());job.closeWriteChannel();QVERIFY(job.waitForFinished(60000));
   const auto answer=QJsonDocument::fromJson(job.readAllStandardOutput()).object();QVERIFY2(answer["ok"].toBool(),job.readAllStandardError().constData());
   const auto key=encrypt::keyFromFragment(answer["key"].toString());QCOMPARE(key.size(),32);
   QFile page(request["page"].toString());QVERIFY(page.open(QIODevice::ReadOnly));const auto bytes=page.readAll();
   QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex()),answer["page"].toObject()["sha256"].toString());
   const auto shared=QFile::ReadGroup|QFile::WriteGroup|QFile::ExeGroup|QFile::ReadOther|QFile::WriteOther|QFile::ExeOther;
   QVERIFY((page.permissions()&shared)==0);
   if(split)QVERIFY((QFile(request["data"].toString()).permissions()&shared)==0);
   encrypt::ParsedPage parsed;QVERIFY(!encrypt::parsePage(bytes,parsed));QCOMPARE(parsed.split,split);
   QByteArray container;
   if(split){QCOMPARE(parsed.bin,QString("Abc123.bin"));QFile data(request["data"].toString());QVERIFY(data.open(QIODevice::ReadOnly));container=data.readAll();
    QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(container,QCryptographicHash::Sha256).toHex()),answer["data"].toObject()["sha256"].toString());}
   else container=QByteArray::fromBase64(parsed.base64);
   QByteArray plain;QVERIFY(!opened(container,key,"hunter2",&plain));QCOMPARE(plain,v.plain);
   // A written output is never overwritten.
   QProcess again;again.start(cli,{"--encrypt-job"});QVERIFY(again.waitForStarted());again.write(QJsonDocument(request).toJson());again.closeWriteChannel();QVERIFY(again.waitForFinished(60000));
   QCOMPARE(again.exitStatus(),QProcess::NormalExit);QVERIFY(again.exitCode()!=0);
   const auto refused=QJsonDocument::fromJson(again.readAllStandardOutput()).object();
   QCOMPARE(refused["ok"],QJsonValue(false));QCOMPARE(refused["error"].toObject()["code"].toString(),QString("encrypt_failed"));
   QFile kept(request["page"].toString());QVERIFY(kept.open(QIODevice::ReadOnly));QCOMPARE(kept.readAll(),bytes);
  }
 }
};
QTEST_GUILESS_MAIN(EncryptTest)
#include "test_encrypt.moc"
