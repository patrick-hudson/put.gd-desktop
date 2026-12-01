#include "SessionRequest.h"
#include "app/LocalServer.h"
#include "client/SessionProtocol.h"
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QLocalSocket>
#include <cstdio>
namespace putgd::cli {
void output(const QJsonObject& result) {const auto bytes=QJsonDocument(result).toJson(QJsonDocument::Compact)+'\n';std::fwrite(bytes.constData(),1,bytes.size(),stdout);std::fflush(stdout);}
int fail(const QString& id,const QString& code,const QString& message,const QJsonObject& details) {output(LocalServer::response(id,{code,message,details},{}));return 1;}
int sendSessionRequest(const QString& socketPath,const QString& id,const QString& method,const QJsonObject& params) {
 const auto path=socketPath.isEmpty()?LocalServer::defaultSocketPath():socketPath;QLocalSocket socket;socket.connectToServer(path);
 if(!socket.waitForConnected(3000))return fail(id,"session_unavailable","put.gd isn't running. Start put.gd in this user session first.");
 // Once any byte reached the socket the resident may have applied the request,
 // so every later failure says outcomeUnknown, as SessionClient and UploadClient
 // do: a script must inspect before retrying, never replay a mutation (#2199).
 qint64 sent=0,written=0;QObject::connect(&socket,&QLocalSocket::bytesWritten,&socket,[&sent](qint64 count){sent+=count;});
 // Bytes that left the socket's own buffer, whether or not bytesWritten was emitted for them.
 const auto submitted=[&]{return sent>0||(written>0&&socket.bytesToWrite()<written);};
 const auto unknown=[&](const QString& code,const QString& message){return fail(id,code,message,submitted()?QJsonObject{{"outcomeUnknown",true}}:QJsonObject{});};
 written=socket.write(SessionProtocol::encodeRequest(id,path,method,params));
 if(written<=0)return unknown("transport_failed","Couldn't send the request to put.gd.");
 // One 3 s budget for the whole request, however many writes it takes.
 const QDeadlineTimer sendDeadline(3000);
 while(socket.bytesToWrite()>0)if(!socket.waitForBytesWritten(int(sendDeadline.remainingTime())))return unknown("transport_failed","Couldn't send the request to put.gd.");
 QDeadlineTimer deadline(LocalServer::replyDeadlineMs(method));
 QByteArray reply;while(!reply.contains('\n')) {if(!socket.waitForReadyRead(int(deadline.remainingTime())))return unknown("transport_failed","put.gd didn't return a complete response.");reply+=socket.readAll();if(reply.size()>SessionProtocol::maximumResponse)return unknown("response_too_large","Response from put.gd exceeds 16 MB.");}
 // The whole envelope, as every other session client checks it: an ok without
 // a result object, or an error without code, message and details, is invalid.
 Error error;QJsonObject result;
 if(!SessionProtocol::decodeReply(reply,id,error,result))return unknown("invalid_response","Response from put.gd was invalid or didn't match the request.");
 output(QJsonDocument::fromJson(reply).object());return error?1:0;
}
}
