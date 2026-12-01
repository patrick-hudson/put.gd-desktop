#include "SessionRequest.h"
#include <QStringDecoder>
#include "app/LocalServer.h"
#include "encrypt/EncryptCrypto.h"
#include <QDeadlineTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <cstdio>
namespace putgd::cli {
void output(const QJsonObject& result) {const auto bytes=QJsonDocument(result).toJson(QJsonDocument::Compact)+'\n';std::fwrite(bytes.constData(),1,bytes.size(),stdout);std::fflush(stdout);}
int fail(const QString& id,const QString& code,const QString& message,const QJsonObject& details) {output(LocalServer::response(id,{code,message,details},{}));return 1;}
int sendSessionRequest(const QString& socketPath,const QString& id,const QString& method,const QJsonObject& params) {
 const auto path=socketPath.isEmpty()?LocalServer::defaultSocketPath():socketPath;QLocalSocket socket;socket.connectToServer(path);
 if(!socket.waitForConnected(3000))return fail(id,"session_unavailable","put.gd isn't running. Start put.gd in this user session first.");
 QJsonObject request{{"schemaVersion",1},{"requestId",id},{"session",path},{"method",method},{"params",params}};
 socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n');if(!socket.waitForBytesWritten(3000))return fail(id,"transport_failed","Couldn't send the request to put.gd.");
 QDeadlineTimer deadline(LocalServer::replyDeadlineMs(method));
 QByteArray reply;while(!reply.contains('\n')) {if(!socket.waitForReadyRead(int(deadline.remainingTime())))return fail(id,"transport_failed","put.gd didn't return a complete response.");reply+=socket.readAll();if(reply.size()>16*1024*1024)return fail(id,"response_too_large","Response from put.gd exceeds 16 MB.");}
 QJsonParseError parseError;auto response=QJsonDocument::fromJson(reply,&parseError);
 if(parseError.error!=QJsonParseError::NoError||!response.isObject()||response.object()["schemaVersion"]!=1||response.object()["requestId"]!=id||!response.object()["ok"].isBool())return fail(id,"invalid_response","Response from put.gd was invalid or didn't match the request.");
 output(response.object());return response.object()["ok"].toBool()?0:1;
}
QString readPassphraseFile(const QString& path,Error& error) {
 if(path.isEmpty())return {};
 QFile file(path);if(!file.open(QIODevice::ReadOnly)){error={"encrypt_passphrase_file","Couldn't read the passphrase file.",{}};return {};}
 // The whole file is the passphrase and one optional line ending: nothing beyond it is ignored.
 // Decomposed text can be up to 4 bytes per normalized byte; the limit is on the normalized form.
 const auto raw=file.read(4*encrypt::maximumPassphraseBytes+3);const bool more=!file.atEnd();
 // Bytes that aren't UTF-8 would silently become U+FFFD, a different and weaker passphrase than the file holds.
 QStringDecoder utf8(QStringDecoder::Utf8);auto text=QString(utf8(raw));
 if(utf8.hasError()){error={"encrypt_passphrase_file","The passphrase file isn't UTF-8 text.",{}};return {};}
 if(text.endsWith('\n'))text.chop(1);
 if(text.endsWith('\r'))text.chop(1);
 if(more||text.isEmpty()||text.contains('\n')||text.contains('\r')||text.normalized(QString::NormalizationForm_C).toUtf8().size()>encrypt::maximumPassphraseBytes){error={"encrypt_passphrase_file","The passphrase file must hold one line of at most 1 KB.",{}};return {};}
 return text;
}
}
