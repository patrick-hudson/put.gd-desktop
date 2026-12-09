#include "SessionRequest.h"
#include <QStringDecoder>
#include "app/LocalServer.h"
#include "encrypt/EncryptCrypto.h"
#include "client/SessionProtocol.h"
#include <QDeadlineTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <cstdio>
#include "putgd/strings/cli.h"
namespace putgd::cli {
void output(const QJsonObject& result) {const auto bytes=QJsonDocument(result).toJson(QJsonDocument::Compact)+'\n';std::fwrite(bytes.constData(),1,bytes.size(),stdout);std::fflush(stdout);}
int fail(const QString& id,const QString& code,const QString& message,const QJsonObject& details) {output(LocalServer::response(id,{code,message,details},{}));return 1;}
int sendSessionRequest(const QString& socketPath,const QString& id,const QString& method,const QJsonObject& params) {
 const auto path=socketPath.isEmpty()?LocalServer::defaultSocketPath():socketPath;QLocalSocket socket;socket.connectToServer(path);
 if(!socket.waitForConnected(3000))return fail(id,"session_unavailable",putgd::strings::cli::session_request::put_gd_isnt_running_start());
 // Once any byte reached the socket the resident may have applied the request,
 // so every later failure says outcomeUnknown, as SessionClient and UploadClient
 // do: a script must inspect before retrying, never replay a mutation (#2199).
 qint64 sent=0,written=0;QObject::connect(&socket,&QLocalSocket::bytesWritten,&socket,[&sent](qint64 count){sent+=count;});
 // Bytes that left the socket's own buffer, whether or not bytesWritten was emitted for them.
 const auto submitted=[&]{return sent>0||(written>0&&socket.bytesToWrite()<written);};
 const auto unknown=[&](const QString& code,const QString& message){return fail(id,code,message,submitted()?QJsonObject{{"outcomeUnknown",true}}:QJsonObject{});};
 written=socket.write(SessionProtocol::encodeRequest(id,path,method,params));
 if(written<=0)return unknown("transport_failed",putgd::strings::cli::session_request::couldnt_send_the_request_to());
 // One 3 s budget for the whole request, however many writes it takes.
 const QDeadlineTimer sendDeadline(3000);
 while(socket.bytesToWrite()>0)if(!socket.waitForBytesWritten(int(sendDeadline.remainingTime())))return unknown("transport_failed",putgd::strings::cli::session_request::couldnt_send_the_request_to());
 QDeadlineTimer deadline(LocalServer::replyDeadlineMs(method));
 QByteArray reply;while(!reply.contains('\n')) {if(!socket.waitForReadyRead(int(deadline.remainingTime())))return unknown("transport_failed",putgd::strings::cli::session_request::put_gd_didnt_a_complete());reply+=socket.readAll();if(reply.size()>SessionProtocol::maximumResponse)return unknown("response_too_large",putgd::strings::cli::session_request::response_from_put_gd_exceeds());}
 // The whole envelope, as every other session client checks it: an ok without
 // a result object, or an error without code, message and details, is invalid.
 Error error;QJsonObject result;
 if(!SessionProtocol::decodeReply(reply,id,error,result))return unknown("invalid_response",putgd::strings::cli::session_request::response_from_put_gd_was());
 output(QJsonDocument::fromJson(reply).object());return error?1:0;
}
QString readPassphraseFile(const QString& path,Error& error) {
 if(path.isEmpty())return {};
 QFile file(path);if(!file.open(QIODevice::ReadOnly)){error={"encrypt_passphrase_file",putgd::strings::cli::session_request::couldnt_read_the_passphrase_file(),{}};return {};}
 // The whole file is the passphrase and one optional line ending: nothing beyond it is ignored.
 // Decomposed text can be up to 4 bytes per normalized byte; the limit is on the normalized form.
 const auto raw=file.read(4*encrypt::maximumPassphraseBytes+3);const bool more=!file.atEnd();
 // Bytes that aren't UTF-8 would silently become U+FFFD, a different and weaker passphrase than the file holds.
 QStringDecoder utf8(QStringDecoder::Utf8);auto text=QString(utf8(raw));
 if(utf8.hasError()){error={"encrypt_passphrase_file",putgd::strings::cli::session_request::the_passphrase_file_isnt_utf(),{}};return {};}
 if(text.endsWith('\n'))text.chop(1);
 if(text.endsWith('\r'))text.chop(1);
 if(more||text.isEmpty()||text.contains('\n')||text.contains('\r')||text.normalized(QString::NormalizationForm_C).toUtf8().size()>encrypt::maximumPassphraseBytes){error={"encrypt_passphrase_file",putgd::strings::cli::session_request::the_passphrase_file_must_hold(),{}};return {};}
 return text;
}
}
