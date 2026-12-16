#include "cli/VersionCountSend.h"
#include "core/VersionCount.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
using namespace putgd;
// The version count's one request: exactly which bytes leave the computer. A
// loopback server stands in for app.put.gd. Qt adds headers of its own (the
// system locale as Accept-Language); nothing about the computer may go.
class CountServer final:public QObject {
 Q_OBJECT
public:
 QByteArray status="204 No Content";QList<QByteArray> requests;
 CountServer(){QVERIFY(server_.listen(QHostAddress::LocalHost));connect(&server_,&QTcpServer::newConnection,this,&CountServer::accept);}
 QByteArray base() const {return "http://127.0.0.1:"+QByteArray::number(server_.serverPort())+"/api/v1/";}
private:
 void accept(){
  while(auto* socket=server_.nextPendingConnection()){
   auto request=std::make_shared<QByteArray>();
   connect(socket,&QTcpSocket::readyRead,socket,[this,socket,request]{
    *request+=socket->readAll();const auto end=request->indexOf("\r\n\r\n");if(end<0)return;
    qsizetype length=0;for(const auto& line:request->left(end).split('\n'))if(line.toLower().startsWith("content-length:"))length=line.mid(15).trimmed().toLongLong();
    if(request->size()<end+4+length)return;
    requests.append(*request);
    socket->write("HTTP/1.1 "+status+"\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");socket->disconnectFromHost();
   });
  }
 }
 QTcpServer server_;
};
class VersionCountSendTest:public QObject {
 Q_OBJECT
 static QByteArray body() {return version_count::due({},QDate(2026,12,10),"26.1209.8533-nightly",true)->body;}
private slots:
 void cleanup(){qunsetenv("PUTGD_VERSION_COUNT_URL");}
 void sendsOnlyTheBody(){
  CountServer server;qputenv("PUTGD_VERSION_COUNT_URL",server.base());
  const auto error=sendVersionCount(body());QVERIFY2(!error,qPrintable(error.message));
  QCOMPARE(server.requests.size(),1);
  const auto request=server.requests.first();const auto end=request.indexOf("\r\n\r\n");
  QCOMPARE(request.mid(end+4),body());
  const auto lines=request.left(end).split('\n');
  QCOMPARE(lines.first().trimmed(),QByteArray("POST /api/v1/version-count HTTP/1.1"));
  QStringList names;
  for(const auto& raw:lines.mid(1)){
   const auto line=raw.trimmed();const auto name=line.left(line.indexOf(':')).toLower();names.append(QString::fromLatin1(name));
   const auto value=line.mid(line.indexOf(':')+1).trimmed();
   if(name=="user-agent")QCOMPARE(value,QByteArray("put.gd-version-count/1"));
   if(name=="accept-language")QCOMPARE(value,QByteArray("en"));
   if(name=="content-type")QCOMPARE(value,QByteArray("application/json"));
   if(name=="x-amz-content-sha256")QCOMPARE(value,QCryptographicHash::hash(body(),QCryptographicHash::Sha256).toHex());
  }
  // Nothing beyond these: no cookie, locale or identifier.
  for(const auto& name:names)QVERIFY2(QStringList({"host","user-agent","accept","accept-language","accept-encoding","connection","cache-control","pragma",
   "content-type","content-length","x-amz-content-sha256"}).contains(name),qPrintable(name));
 }
 void refusalIsAnErrorWithoutRetry(){
  CountServer server;server.status="403 Forbidden";qputenv("PUTGD_VERSION_COUNT_URL",server.base());
  QCOMPARE(sendVersionCount(body()).code,QString("version_count_unavailable"));QCOMPARE(server.requests.size(),1);
 }
 void anyOtherBodyNeverConnects(){
  CountServer server;qputenv("PUTGD_VERSION_COUNT_URL",server.base());
  QCOMPARE(sendVersionCount(R"({"version":"26.1209.8533","os":"linux"})").code,QString("invalid_request"));
  QCOMPARE(server.requests.size(),0);
 }
 void plainHttpElsewhereIsRefused(){
  qputenv("PUTGD_VERSION_COUNT_URL","http://example.com/api/v1/");
  QCOMPARE(sendVersionCount(body()).code,QString("version_count_unavailable"));
 }
};
QTEST_GUILESS_MAIN(VersionCountSendTest)
#include "test_version_count_send.moc"
