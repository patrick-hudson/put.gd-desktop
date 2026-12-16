#include "EncryptCommands.h"
#include "SessionRequest.h"
#include "UpdateCheck.h"
#include "core/BuildInfo.h"
#include "core/CaBundle.h"
#include "encrypt/EncryptCrypto.h"
#include "encrypt/EncryptPage.h"
#include "encrypt/PageBundle.h"
#include <QBuffer>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QUrl>
#include <QUuid>
#include <QtEndian>
#include <cstring>
#include "putgd/strings/cli.h"
namespace putgd::cli {
namespace {
constexpr qint64 maximumPageBytes=96LL*1024*1024;
constexpr qint64 maximumProbeBytes=1024*1024;
int finish(const Error& error,const QJsonObject& result={}) {
 output({{"schemaVersion",1},{"ok",!error},{"result",error?QJsonObject{}:result},{"error",error.toJson()}});
 return error?1:0;
}
// A URL without its query and fragment, for messages: the fragment is the key.
QString shown(const QUrl& url) {return url.adjusted(QUrl::RemoveQuery|QUrl::RemoveFragment|QUrl::RemoveUserInfo).toString();}
QNetworkRequest visitor(const QUrl& url) {
 QNetworkRequest request(url.adjusted(QUrl::RemoveFragment));
 request.setHeader(QNetworkRequest::UserAgentHeader,"put.gd-encrypted-link/1");
 request.setRawHeader("Accept-Language","en");
 request.setAttribute(QNetworkRequest::CookieLoadControlAttribute,QNetworkRequest::Manual);
 request.setAttribute(QNetworkRequest::CookieSaveControlAttribute,QNetworkRequest::Manual);
 request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,QNetworkRequest::AlwaysNetwork);
 request.setAttribute(QNetworkRequest::CacheSaveControlAttribute,false);
 request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::NoLessSafeRedirectPolicy);
 request.setMaximumRedirectsAllowed(3);request.setTransferTimeout(60000);
 return request;
}
struct Fetched {int status=0;QByteArray contentType,disposition;qint64 bytes=0;bool tooLarge=false;QString network;QUrl finalUrl;};
// GETs url into `sink` (at most `limit` bytes).
Fetched fetch(const QUrl& url,qint64 limit,QIODevice& sink) {
 QNetworkAccessManager network;QEventLoop loop;Fetched out;
 auto* reply=network.get(visitor(url));bool writeFailed=false;
 QObject::connect(reply,&QNetworkReply::readyRead,reply,[&]{const auto data=reply->readAll();out.bytes+=data.size();
  if(out.bytes>limit){out.tooLarge=true;reply->abort();return;}if(sink.write(data)!=data.size()){writeFailed=true;reply->abort();}});
 QObject::connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);
 if(!reply->isFinished())loop.exec();
 if(reply->isOpen()&&!out.tooLarge&&!writeFailed){const auto data=reply->readAll();out.bytes+=data.size();if(out.bytes>limit)out.tooLarge=true;else if(sink.write(data)!=data.size())writeFailed=true;}
 out.status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
 out.contentType=reply->rawHeader("Content-Type");out.disposition=reply->rawHeader("Content-Disposition");
 out.finalUrl=reply->url();
 if(reply->error()!=QNetworkReply::NoError&&!out.tooLarge)out.network=networkErrorText(*reply);
 if(writeFailed)out.network="write_failed";
 reply->deleteLater();return out;
}
// The one passphrase-file reader putgd-cli has (SessionRequest.cpp), shared with page share.
QString readPassphrase(const QString& path,Error& error) {return readPassphraseFile(path,error);}
QString safeName(QString name) {
 name=QFileInfo(name).fileName();
 for(auto& c:name)if(c.unicode()<0x20||c=='/'||c=='\\'||c.unicode()==0x7f)c='_';
 if(name.isEmpty()||name=="."||name=="..")name="encrypted-file";
 return name.left(200);
}
// A file name that fits the filesystem's 255 bytes, keeping its extension when it can.
QString fitName(QString name) {
 constexpr qsizetype limit=250;
 if(name.toUtf8().size()<=limit)return name;
 const auto dot=name.lastIndexOf('.');
 const auto extension=dot>0&&name.size()-dot<=16?name.mid(dot):QString();
 auto stem=name.left(name.size()-extension.size());
 while(!stem.isEmpty()&&(stem+extension).toUtf8().size()>limit){stem.chop(1);if(!stem.isEmpty()&&stem.back().isHighSurrogate())stem.chop(1);}
 return stem+extension;
}
// Plain pages need https: on plain http anyone on the network path could replace the page. This
// computer is the exception, as for the Test check.
bool secure(const QUrl& url) {
 if(url.scheme()=="https")return true;
 const auto host=url.host();
 return url.scheme()=="http"&&(host.compare("localhost",Qt::CaseInsensitive)==0||QHostAddress(host).isLoopback());
}
Error pageDamaged() {return {"page_damaged",putgd::strings::cli::encrypt_commands::album_is_damaged(),{}};}
// A page (#2179): the folder `target` (made here, so it didn't exist) with each item as NN-name
// and page.json holding the title and captions. `bundle` is at the bundle's first byte.
int writePage(QIODevice& bundle,qint64 bytes,const QString& target,const QJsonObject& about) {
 encrypt::PageManifest manifest;
 if(auto e=encrypt::readPageBundleHead(bundle,bytes,manifest))return finish(pageDamaged());
 if(QFileInfo::exists(target)||QFileInfo(target).isSymLink())return finish({"encrypt_output_exists",putgd::strings::cli::encrypt_commands::something_with_that_name_is(),{{"path",target}}});
 // The folder and every file in it are owner-only from the moment they exist: the items are plaintext.
 constexpr auto owner=QFile::ReadOwner|QFile::WriteOwner;
 if(!QDir().mkdir(target,owner|QFile::ExeOwner))return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_create_the_folder_the(),{{"path",target}}});
 QStringList written;
 const auto undo=[&]{for(const auto& file:written)QFile::remove(file);QDir().rmdir(target);};
 QJsonArray items;QByteArray buffer;
 for(qsizetype i=0;i<manifest.items.size();++i) {
  const auto& item=manifest.items[i];
  const auto name=fitName(QStringLiteral("%1-%2").arg(i+1,2,10,QChar('0')).arg(encrypt::pageItemName(item.name)));
  QFile out(QDir(target).filePath(name));
  if(!out.open(QIODevice::WriteOnly|QIODevice::NewOnly,owner)){undo();return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_save_an_item_of(),{{"path",out.fileName()}}});}
  written.append(out.fileName());
  for(qint64 left=item.size;left>0;) {
   buffer=bundle.read(qMin<qint64>(left,4*1024*1024));
   if(buffer.isEmpty()){undo();return finish(pageDamaged());}
   if(out.write(buffer)!=buffer.size()){undo();return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_save_an_item_of(),{{"path",out.fileName()}}});}
   left-=buffer.size();
  }
  if(!out.flush()){undo();return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_save_an_item_of(),{{"path",out.fileName()}}});}
  items.append(QJsonObject{{"name",item.name},{"type",item.type},{"size",double(item.size)},{"caption",item.caption},{"file",name}});
 }
 QFile json(QDir(target).filePath("page.json"));
 const auto text=QJsonDocument(QJsonObject{{"title",manifest.title},{"items",items}}).toJson(QJsonDocument::Indented);
 if(!json.open(QIODevice::WriteOnly|QIODevice::NewOnly,owner)){undo();return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_save_page_json(),{{"path",json.fileName()}}});}
 written.append(json.fileName());
 if(json.write(text)!=text.size()||!json.flush()){undo();return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_save_page_json(),{{"path",json.fileName()}}});}
 auto result=about;result["path"]=target;result["page"]=true;result["title"]=manifest.title;result["items"]=items;result["bytes"]=double(bytes);
 return finish({},result);
}
int open(const QStringList& args) {
 QCommandLineParser parser;parser.addOption({{"o","output"},putgd::strings::cli::encrypt_commands::where_to_write_the_opened(),"path"});parser.addOption({"passphrase-file",putgd::strings::cli::encrypt_commands::a_file_holding_the_links(),"file"});
 parser.addPositionalArgument("url",putgd::strings::cli::encrypt_commands::the_link_including_everything_after());
 if(!parser.parse(args)||parser.positionalArguments().size()!=1)return finish({"invalid_request",putgd::strings::cli::encrypt_commands::usage_putgd_cli_open_url(),{}});
 // "-" reads the link from standard input, so its key stays out of the command line and shell history.
 QString text=parser.positionalArguments()[0];
 if(text=="-"){QFile in;if(!in.open(stdin,QIODevice::ReadOnly))return finish({"invalid_request",putgd::strings::cli::encrypt_commands::couldnt_read_the_link(),{}});text=QString::fromUtf8(in.readLine(16384)).trimmed();}
 const QUrl url(text,QUrl::StrictMode);
 if(!url.isValid()||(url.scheme()!="https"&&url.scheme()!="http"))return finish({"invalid_request",putgd::strings::cli::encrypt_commands::the_link_must_be_an(),{}});
 useHostCaBundle();
 // The page is fetched and checked first: only an encrypted form needs a key or a passphrase.
 QBuffer page;page.open(QIODevice::ReadWrite);
 const auto got=fetch(url,maximumPageBytes,page);
 if(got.tooLarge)return finish({"encrypt_page_changed",putgd::strings::cli::encrypt_commands::page_is_larger_than_any(),{}});
 if(!got.network.isEmpty()||got.status!=200)return finish({"encrypt_download_failed",putgd::strings::cli::encrypt_commands::couldnt_download_the_link(),{{"httpStatus",got.status},{"network",got.network},{"url",shown(url)}}});
 encrypt::ParsedPage parsed;if(auto e=encrypt::parsePage(page.data(),parsed))return finish(e);
 page.close();
 const bool plainForm=parsed.form==encrypt::PageForm::Plain;
 const auto finalUrl=got.finalUrl.isValid()&&!got.finalUrl.isEmpty()?got.finalUrl:url;
 // A redirect from https to plain http never gets here: the fetch refuses it (NoLessSafeRedirectPolicy)
 // and that is encrypt_download_failed. What is checked here is a page asked for over http.
 if(plainForm&&(!secure(url)||!secure(finalUrl)))
  return finish({"page_insecure_link",putgd::strings::cli::encrypt_commands::page_came_over_plain_http(),{{"url",shown(finalUrl)}}});
 QByteArray key;QString passphrase;
 if(!plainForm) {
  key=encrypt::keyFromFragment(url.fragment(QUrl::FullyEncoded));
  if(key.isEmpty())return finish({"encrypt_key_missing",putgd::strings::cli::encrypt_commands::link_is_missing_its_key(),{}});
  Error error;passphrase=readPassphrase(parser.value("passphrase-file"),error);if(error)return finish(error);
 }
 // The container, or the plain form's stream, in a private temporary file.
 QTemporaryFile container(QDir::tempPath()+"/putgd-encrypted-XXXXXX");if(!container.open())return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_create_a_temporary_file(),{}});
 if(parsed.split) {
  const auto binUrl=finalUrl.resolved(QUrl("./"+parsed.bin));
  const auto data=fetch(binUrl,encrypt::containerBytes(encrypt::encryptLimit+encrypt::maximumMetaBytes+4)+1,container);
  if(data.tooLarge)return finish({"encrypt_damaged",putgd::strings::cli::encrypt_commands::link_is_incomplete_damaged(),{}});
  if(!data.network.isEmpty()||data.status!=200)return finish({"encrypt_download_failed",putgd::strings::cli::encrypt_commands::couldnt_download_the_encrypted_file(),{{"httpStatus",data.status},{"network",data.network}}});
 }else {
  constexpr qsizetype step=4*1024*1024;
  for(qsizetype at=0;at<parsed.base64.size();at+=step) {
   const auto decoded=QByteArray::fromBase64Encoding(parsed.base64.mid(at,step),QByteArray::AbortOnBase64DecodingErrors);
   if(!decoded||container.write(decoded.decoded)!=decoded.decoded.size())return finish(plainForm?pageDamaged():Error{"encrypt_damaged",putgd::strings::cli::encrypt_commands::link_is_incomplete_damaged(),{}});
  }
  parsed.base64.clear();
 }
 if(!container.flush()||!container.seek(0))return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_read_the_temporary_file(),{}});
 const QJsonObject about{{"form",plainForm?"plain":parsed.split?"split":"inline"},{"encrypted",!plainForm},{"viewerSha256",QString::fromLatin1(parsed.viewerSha256)}};
 const auto pageTarget=[&](const encrypt::Meta& meta){return QDir::current().absoluteFilePath(parser.isSet("output")?parser.value("output"):fitName(safeName(meta.name)));};
 if(plainForm) {
  // u32 BE meta length || meta || bundle, and only ever a page.
  const auto word=container.read(4);if(word.size()!=4)return finish(pageDamaged());
  const qint64 length=qFromBigEndian<quint32>(word.constData());
  encrypt::Meta meta;
  if(length>encrypt::maximumMetaBytes||!encrypt::parseMeta(container.read(length),meta)||meta.type!=QLatin1String(encrypt::pageType)||meta.size!=container.size()-4-length)return finish(pageDamaged());
  return writePage(container,meta.size,pageTarget(meta),about);
 }
 QTemporaryFile plain(QDir::tempPath()+"/putgd-opened-XXXXXX");if(!plain.open())return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_create_a_temporary_file(),{}});
 encrypt::Meta meta;
 if(auto e=encrypt::open(container,container.size(),key,passphrase,[&plain](const char* d,qint64 n){return plain.write(d,n)==n;},&meta))return finish(e);
 if(!plain.flush())return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_write_the_opened_file(),{}});
 // A page in an encrypted form; a viewer from before pages doesn't show them, so with one it's a file.
 if(meta.type==QLatin1String(encrypt::pageType)&&encrypt::viewerShowsPages(parsed.viewerSha256)) {
  if(!plain.seek(0))return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_read_the_temporary_file(),{}});
  return writePage(plain,meta.size,pageTarget(meta),about);
 }
 const auto target=QDir::current().absoluteFilePath(parser.isSet("output")?parser.value("output"):safeName(meta.name));
 if(QFileInfo::exists(target))return finish({"encrypt_output_exists",putgd::strings::cli::encrypt_commands::a_file_with_that_name(),{{"path",target}}});
 plain.setAutoRemove(false);plain.close();
 if(!QFile::rename(plain.fileName(),target)){QFile::remove(plain.fileName());return finish({"encrypt_write_failed",putgd::strings::cli::encrypt_commands::couldnt_save_the_opened_file(),{{"path",target}}});}
 QFile::setPermissions(target,QFile::ReadOwner|QFile::WriteOwner);
 return finish({},{{"path",target},{"name",meta.name},{"type",meta.type},{"bytes",double(meta.size)},{"form",parsed.split?"split":"inline"},{"viewerSha256",QString::fromLatin1(parsed.viewerSha256)}});
}
int probe(const QStringList& args) {
 if(args.size()!=2)return finish({"invalid_request",putgd::strings::cli::encrypt_commands::usage_putgd_cli_encrypt_probe(),{}});
 QString text=args[1];
 if(text=="-"){QFile in;if(!in.open(stdin,QIODevice::ReadOnly))return finish({"invalid_request",putgd::strings::cli::encrypt_commands::couldnt_read_the_address(),{}});text=QString::fromUtf8(in.readLine(16384)).trimmed();}
 const QUrl url(text,QUrl::StrictMode);
 if(!url.isValid()||(url.scheme()!="https"&&url.scheme()!="http"))return finish({"invalid_request",putgd::strings::cli::encrypt_commands::the_address_must_be_http(),{}});
 useHostCaBundle();
 QBuffer body;body.open(QIODevice::ReadWrite);
 const auto got=fetch(url,maximumProbeBytes,body);
 const auto type=QString::fromLatin1(got.contentType).section(';',0,0).trimmed().toLower();
 const auto disposition=QString::fromLatin1(got.disposition).section(';',0,0).trimmed().toLower();
 // Where the page ended up after redirects, scheme and host only: browsers decrypt only on secure pages.
 const auto final=got.finalUrl.isValid()&&!got.finalUrl.isEmpty()?got.finalUrl:url;
 return finish({},{{"httpStatus",got.status},{"network",got.network},{"tooLarge",got.tooLarge},{"contentType",type},{"attachment",disposition=="attachment"},{"finalScheme",final.scheme()},{"finalHost",final.host()},
  {"bytes",double(got.bytes)},{"sha256",QString::fromLatin1(QCryptographicHash::hash(body.data(),QCryptographicHash::Sha256).toHex())}});
}
int upload(const QStringList& args) {
 QCommandLineParser parser;parser.addOption({"encrypt",putgd::strings::cli::encrypt_commands::encrypt_these_uploads()});parser.addOption({"passphrase-file",putgd::strings::cli::encrypt_commands::with_encrypt_a_file_holding(),"file"});
 parser.addOption({"profile",putgd::strings::cli::encrypt_commands::the_destination_the_capture_destination(),"id"});parser.addOption({"socket",putgd::strings::cli::encrypt_commands::session_socket_path(),"path"});parser.addOption({"request-id",putgd::strings::cli::encrypt_commands::correlation_id(),"id"});
 parser.addPositionalArgument("paths",putgd::strings::cli::encrypt_commands::files_to_upload(),"PATH...");
 const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
 if(!parser.parse(args)||parser.positionalArguments().isEmpty())return fail(id,"invalid_request",putgd::strings::cli::encrypt_commands::usage_putgd_cli_upload_encrypt());
 const auto requestId=parser.isSet("request-id")?parser.value("request-id"):id;
 if(parser.isSet("passphrase-file")&&!parser.isSet("encrypt"))return fail(requestId,"invalid_request",putgd::strings::cli::encrypt_commands::passphrase_file_needs_encrypt());
 QJsonArray paths;for(const auto& path:parser.positionalArguments())paths.append(QDir::cleanPath(QDir::current().absoluteFilePath(path)));
 QJsonObject params{{"paths",paths}};
 if(parser.isSet("profile"))params["profileId"]=parser.value("profile");
 if(parser.isSet("encrypt")) {
  QJsonObject encrypt{{"enabled",true}};
  Error error;const auto passphrase=readPassphrase(parser.value("passphrase-file"),error);if(error)return fail(requestId,error.code,error.message);
  if(!passphrase.isEmpty())encrypt["passphrase"]=passphrase;
  params["encrypt"]=encrypt;
 }
 return sendSessionRequest(parser.value("socket"),requestId,"upload.files",params);
}
}
bool isEncryptCommand(int argc,char** argv) {
 return argc>=2&&(std::strcmp(argv[1],"open")==0||std::strcmp(argv[1],"upload")==0||std::strcmp(argv[1],"--encrypt-probe")==0);
}
int runEncryptCommand(int argc,char** argv) {
 QCoreApplication app(argc,argv);QCoreApplication::setOrganizationName("putgd");QCoreApplication::setApplicationName("putgd-cli");QCoreApplication::setApplicationVersion(buildVersion());
 auto args=app.arguments();const auto command=args.value(1);args.removeAt(1);
 if(command=="--encrypt-probe")return probe(args);
 if(command=="open")return open(args);
 return upload(args);
}
}
