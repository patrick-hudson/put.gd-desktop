#pragma once
#include "core/Error.h"
#include <QElapsedTimer>
#include <QIODevice>
#include <QObject>
#include <QPointer>
namespace putgd {
// Private framing on the supervised helper's pipes; never a service command API.
class UiControl final : public QObject {
 Q_OBJECT
public:
 static constexpr qsizetype maximumFrameBytes=10*1024*1024;
 explicit UiControl(QIODevice&,QObject* parent=nullptr);
 QString send(const QString& type,const QJsonObject& payload={});
 void stop();
 // For a helper that is kept for many requests: what the other side may send in a second is counted
 // for each request. Only put.gd's own next request starts the count again, never a helper's message.
 void startRequest(){rate_.restart();receivedBytes_=0;receivedFrames_=0;}
 // How many messages came in the second being counted.
 int recentFrames()const{return receivedFrames_;}
signals:
 void frame(const QString& type,const QString& sequence,const QJsonObject& payload);
 void failed(putgd::Error error);
private:
 void read();void write();void fail(const QString& code);
 QPointer<QIODevice> device_;
 QByteArray input_,output_;
 quint64 sent_=0,received_=0;
 QElapsedTimer rate_;qint64 receivedBytes_=0;qsizetype scanned_=0; // input_ before scanned_ holds no newline
 bool stopped_=false,writing_=false;int receivedFrames_=0;
};
}
