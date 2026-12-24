#include "app/LocalIpc.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <csignal>
#include <cstdio>
// A resident left behind by an ended login (#490), or a simulated AppImage
// resident for handover tests (#2976):
//   quit          - answers ui.quit and exits
//   stay          - answers ui.quit and stays until SIGTERM
//   stubborn      - ignores SIGTERM too, so only SIGKILL ends it
//   legacy9027    - answers invalid_request to app.handover (as real 26.1221.9027
//                   LocalServer does for unknown methods with non-empty params),
//                   26.1221.9027 to update.status, shown to ui.show; prints
//                   "UI_QUIT_SEEN" if ui.quit is ever sent
//   legacy_unknown - same as legacy9027, answering unknown_method to app.handover
//   handover_hang - approves app.handover with handedOver:true, then never exits
int main(int argc,char* argv[]) {
 QCoreApplication app(argc,argv);
 if(argc!=3)return 2;
 const QString path=QString::fromLocal8Bit(argv[1]),mode=QString::fromLatin1(argv[2]);
 if(mode=="stubborn")std::signal(SIGTERM,SIG_IGN);
 putgd::LocalIpcServer server;
 if(!server.listen(path))return 3;
 QObject::connect(&server,&putgd::LocalIpcServer::newConnection,&app,[&]{
  while(auto* connection=server.nextPendingConnection()){
   QObject::connect(connection,&putgd::LocalIpcConnection::disconnected,connection,&QObject::deleteLater);
   QObject::connect(connection,&putgd::LocalIpcConnection::readyRead,connection,[&app,connection,mode]{
    const auto request=QJsonDocument::fromJson(connection->readAll()).object();
    connection->stopReading();
    const auto method=request["method"].toString();
    QJsonObject error{{"code",""},{"message",""},{"details",QJsonObject{}}};
    QJsonObject result{{"quitting",true}};
    bool ok=true;
    if(mode=="legacy9027"||mode=="legacy_unknown"){
     if(method=="app.handover"){
      ok=false;result={};
      error=mode=="legacy9027"
       ?QJsonObject{{"code","invalid_request"},{"message","Invalid request."},{"details",QJsonObject{}}}
       :QJsonObject{{"code","unknown_method"},{"message","Unknown session method."},{"details",QJsonObject{}}};
     }else if(method=="update.status"){
      result={{"build",QJsonObject{{"version","26.1221.9027"},{"kind","stable"},{"channel","stable"},{"packageTarget","appimage"}}},
              {"install",QJsonObject{{"image","/nonexistent/putgd-26.1221.9027-x86_64.AppImage"}}}};
     }else if(method=="ui.show"){
      result={{"shown",request["params"].toObject()["view"].toString()}};
     }else if(method=="ui.quit"){
      std::printf("UI_QUIT_SEEN\n");std::fflush(stdout);
     }
    }else if(mode=="handover_hang"){
     if(method=="app.handover"){
      result={{"handedOver",true},{"eligible",true},{"reason","file_gone"},{"runningVersion","26.1223.1-nightly"},{"pid",QCoreApplication::applicationPid()}};
     }
    }
    const QJsonObject response{{"schemaVersion",1},{"requestId",request["requestId"]},{"ok",ok},{"result",result},{"error",error}};
    connection->sendAndClose(QJsonDocument(response).toJson(QJsonDocument::Compact)+'\n');
    if(method=="ui.quit"&&mode=="quit")QTimer::singleShot(0,&app,&QCoreApplication::quit);
   });
  }
 });
 std::printf("ready\n");std::fflush(stdout);
 return app.exec();
}
