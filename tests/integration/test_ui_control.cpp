#include "ipc/UiControl.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <cstring>
using namespace putgd;
class Duplex final:public QIODevice {
public:
 QByteArray input,output; qint64 writeLimit=1024*1024;
 Duplex(){open(QIODevice::ReadWrite|QIODevice::Unbuffered);}
 bool isSequential()const override{return true;}
 qint64 bytesAvailable()const override{return input.size()+QIODevice::bytesAvailable();}
 void deliver(QByteArray bytes){input+=bytes;emit readyRead();}
 void writable(){emit bytesWritten(0);}
 qint64 readData(char* data,qint64 max)override{auto count=qMin(max,qint64(input.size()));memcpy(data,input.constData(),count);input.remove(0,count);return count;}
 qint64 writeData(const char* data,qint64 count)override{auto amount=qMin(count,writeLimit);output.append(data,amount);return amount;}
};
class UiControlTest:public QObject {
 Q_OBJECT
private slots:
 void fragmentedFramesAndPartialWrites(){
  Duplex device;UiControl channel(device);int received=0;Error error;
  connect(&channel,&UiControl::failed,this,[&](Error e){error=e;});
  connect(&channel,&UiControl::frame,this,[&](QString type,QString seq,QJsonObject payload){++received;QCOMPARE(type,QString("ready"));QCOMPARE(seq,QString("1"));QCOMPARE(payload["residentEpoch"].toString(),QString("fixture"));});
  const auto incoming=QJsonDocument(QJsonObject{{"version",1},{"type","ready"},{"sequence","1"},{"payload",QJsonObject{{"residentEpoch","fixture"}}}}).toJson(QJsonDocument::Compact)+'\n';
  device.deliver(incoming.first(7));QCOMPARE(received,0);device.deliver(incoming.mid(7));QCOMPARE(received,1);QVERIFY(!error);
  device.writeLimit=3;QCOMPARE(channel.send("activate",{{"view","settings"}}),QString("1"));
  for(int i=0;i<100&&!device.output.endsWith('\n');++i)device.writable();
  const auto written=QJsonDocument::fromJson(device.output).object();QCOMPARE(written["type"].toString(),QString("activate"));QCOMPARE(written["payload"].toObject()["view"].toString(),QString("settings"));
 }
 void rejectsUnboundedAndInvalidFrames(){
  for(const QByteArray& bad:{QByteArray("{oops}\n"),QByteArray("{\"version\":1,\"type\":\"ready\",\"sequence\":\"2\",\"payload\":{}}\n"),QByteArray(UiControl::maximumFrameBytes+1,'x')}){
   Duplex device;UiControl channel(device);int errors=0;connect(&channel,&UiControl::failed,this,[&](Error e){++errors;QVERIFY(!e.code.isEmpty());QVERIFY(e.details.isEmpty());});
   device.deliver(bad);QCOMPARE(errors,1);device.deliver(bad);QCOMPARE(errors,1);QVERIFY(channel.send("activate").isEmpty());
  }
 }
};
QTEST_GUILESS_MAIN(UiControlTest)
#include "test_ui_control.moc"
