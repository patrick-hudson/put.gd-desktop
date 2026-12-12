#include "ipc/CaptureControl.h"
#include "platform/x11/CaptureArtifactLease.h"
#include "ipc/StdioDevice.h"
#include "core/BuildInfo.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <QImage>
#include <QCryptographicHash>
#include <QTimer>
namespace {
bool cursorId(const QJsonValue& value){
 bool ok=false;const auto id=value.toString().toULongLong(&ok);
 return value.isString()&&ok&&id<=std::numeric_limits<quint32>::max()&&QString::number(id)==value.toString();
}
}
int main(int argc,char** argv){
 putgd::UiControlPipes handles;if(!handles.valid())return 2;QCoreApplication app(argc,argv);putgd::StdioDevice pipe(handles.input(),handles.output());putgd::CaptureControl control(pipe);putgd::CaptureArtifactLease artifact;QJsonObject identity,bootstrap;QString previewCursor;bool bootstrapped=false,previewed=false,begun=false,terminal=false;const auto mode=qEnvironmentVariable("PUTGD_TEST_CAPTURE_MODE");
 QObject::connect(&control,&putgd::CaptureControl::frame,&app,[&](const QString& type,const QJsonObject& payload){
  if(type=="bootstrap"){
   const auto cursor=payload["cursor"].toObject();
   if(payload.size()!=((payload.contains("outcome")?10:9)+int(payload.contains("appearance"))+int(payload.contains("regionMode"))+int(payload.contains("delay")))||cursor.size()!=3||!cursorId(cursor["id"])||!cursor["cache"].isBool()||!cursor["observe"].isBool()||(payload.contains("outcome")&&(!payload["outcome"].isString()||payload["outcome"].toString().size()>256))){app.exit(4);return;}
   if(!artifact.acquire(payload["path"].toString(),payload["device"].toString(),payload["inode"].toString())){app.exit(5);return;}
   if(bootstrapped){app.exit(4);return;}bootstrapped=true;bootstrap=payload;
   identity={{"nonce",payload["nonce"]},{"generation",payload["generation"]}};auto ready=identity;ready["cursor"]=QJsonObject{};
   ready["build"]=QJsonDocument::fromJson(putgd::buildManifestJson()).object();
   control.send("ready",ready);
   return;
  }
  if(!bootstrapped||payload.size()!=(type=="preview"?4:type=="begin"?3:2)||payload["nonce"]!=identity["nonce"]||payload["generation"]!=identity["generation"]){control.stop();app.exit(4);return;}
  if(type=="preview"){
   if(previewed||begun||terminal||bootstrap["target"].toObject()["action"]!="region"||!cursorId(payload["cursor"])){control.stop();app.exit(4);return;}
   QFile output(bootstrap["path"].toString());if(output.size()!=0){control.stop();app.exit(5);return;}
   previewed=true;previewCursor=payload["cursor"].toString();
   if(mode=="preview-error"){
    terminal=true;auto reply=identity;reply["code"]="capture_geometry";
    reply["reason"]="Synthetic selection outside the layout";
    reply["details"]=QJsonObject{{"stage","select"},{"check","fixture_selection"},{"selection",QJsonArray{0,1080,100,100}}};
    control.send("error",reply);
    // Keep the child alive briefly so tests distinguish early notification from
    // final process completion. The controller must retain the ticket's error.
    QTimer::singleShot(200,&app,&QCoreApplication::quit);
   }
   return;
  }
  if(type=="begin"){
   const bool region=bootstrap["target"].toObject()["action"]=="region";
   if(begun||terminal||!cursorId(payload["cursor"])||(region&&(!previewed||payload["cursor"]!=previewCursor))){control.stop();app.exit(4);return;}
   begun=true;if(mode=="waiting")return;
   QFile output(bootstrap["path"].toString());if(!output.open(QIODevice::WriteOnly)){app.exit(5);return;}QImage image(3,2,QImage::Format_ARGB32);image.fill(Qt::blue);image.save(&output,"PNG");output.close();if(!output.open(QIODevice::ReadOnly)){app.exit(5);return;}const auto bytes=output.readAll();output.close();auto result=identity;result["bytes"]=QString::number(bytes.size());result["sha256"]=QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());result["width"]=image.width();result["height"]=image.height();
   // A region result names its logical selection (#1363); other actions never do.
   if(bootstrap["target"].toObject()["action"]=="region"){result["selection"]=QJsonArray{10,20,30,40};result["layout"]=QJsonArray{QJsonObject{{"identity","monitor"},{"logical",QJsonArray{0,0,640,480}},{"native",QJsonArray{0,0,640,480}},{"rotation",0}}};}
   control.send("result",result);return;
  }
  if(type=="accept"&&begun){app.quit();return;}
  if(type=="cancel"){auto reply=identity;reply["code"]="cancelled";reply["reason"]="";reply["details"]=QJsonObject{};control.send("cancelled",reply);app.quit();return;}
 });QObject::connect(&pipe,&QIODevice::readChannelFinished,&app,[&]{app.exit(3);});QTimer::singleShot(15000,&app,[&]{app.exit(9);});return app.exec();
}
