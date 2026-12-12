// Exercise the production recovery worker and measure the resident's event loop
// while History has missing previews. Synthetic entries only, no destinations.
#include "fixtures/U2Fixtures.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <cstdio>
using namespace putgd;
using namespace putgd::test;

int main(int argc,char** argv){
 QCoreApplication app(argc,argv);
 const int rows=app.arguments().value(1).toInt();
 if(!QList<int>{1000,10000,100000}.contains(rows))return 2;
 const auto socket=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)+"/putgd/session.sock";
 if(socket.toUtf8().size()>107)return 2;
 QTemporaryDir dir;if(!dir.isValid())return 2;
 SettingsService settings(dir.filePath("config.json"),[](auto,auto){return Error{};});
 if(!settings.save(configuration(dir.path(),true),{}))return 2;
 Source source;ProviderRegistry providers;
 OperationService operations(dir.filePath("data"),settings,providers,source);
 HistoryService history(operations);
 QObject::connect(&operations,&OperationService::initialized,&app,[&]{
  if(!operations.ready()){app.exit(2);return;}
  // Seeding is outside the measurement. Avoid a filesystem sync for each
  // synthetic insert on this disposable writer only. Close it before timing.
  {
  const auto existing=QSqlDatabase::connectionNames();
  HistoryStore journal(operations.databasePath());
  for(const auto& name:QSqlDatabase::connectionNames()){
   if(existing.contains(name))continue;
   auto db=QSqlDatabase::database(name,false);
   if(db.isValid()&&db.databaseName()==operations.databasePath()){
    QSqlQuery query(db);
    if(!query.exec("PRAGMA synchronous=OFF")){app.exit(2);return;}
   }
  }
  Operation op;op.settings=settings.snapshot();op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  op.restore(OperationState::Completed);
  OperationItem item;item.artifact.name="synthetic.png";item.artifact.category="images";item.artifact.mime="image/png";
  item.artifact.bytes=100;item.artifact.sha256=QString(64,'a');item.uploadStatus="local_only";
  // Keep every tenth pair intact. Exercise the header-only usage pass
  // and the scan's fast path for existing detail files at each scale.
  const auto previews=dir.filePath("data/previews/");
  if(!QDir().mkpath(previews+"detail")){app.exit(2);return;}
  QImage sample(1280,720,QImage::Format_RGB32);sample.fill(Qt::blue);
  if(!sample.save(dir.filePath("detail.png"))||!sample.scaledToWidth(256).save(dir.filePath("thumb.png"))){app.exit(2);return;}
  for(int n=0;n<rows;++n){
   op.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
   item.artifact.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
   const auto name=item.artifact.id+".png";
   item.artifact.previewPath=n%10==0?previews+name:QString{};
   if(n%10==0&&(!QFile::copy(dir.filePath("thumb.png"),previews+name)||
                !QFile::copy(dir.filePath("detail.png"),previews+"detail/"+name))){app.exit(2);return;}
   op.items={item};if(journal.saveOperation(op)){app.exit(2);return;}
  }
  }
  auto* timer=new QTimer(&app);timer->setTimerType(Qt::PreciseTimer);
  QElapsedTimer clock;clock.start();
  history.previewStorage({{"action","usage"}},[&](Error error,QJsonObject){if(error)app.exit(2);});
  QObject::connect(timer,&QTimer::timeout,&app,[&,clock,last=qint64(0),peak=qint64(0),ticks=0]()mutable{
   const auto now=clock.elapsed();peak=qMax(peak,now-last);last=now;++ticks;
   history.previewStorage({{"action","status"}},[&](Error error,QJsonObject state){
    if(error){app.exit(2);return;}
    if(state["state"]=="running")return;
    state["elapsedMs"]=now;state["longestTickMs"]=peak;state["ticks"]=ticks;
    std::puts(QJsonDocument(state).toJson(QJsonDocument::Compact).constData());
    if(state["state"]!="done"||state["missing"].toInt()!=rows-rows/10||state["details"].toInt()!=rows/10){app.exit(1);return;}
    if(state["action"]=="usage"){
     clock.restart();last=0;peak=0;ticks=0;
     history.previewStorage({{"action","scan"}},[&](Error e,QJsonObject){if(e)app.exit(2);});
    }else app.exit(0);
   });
  });
  timer->start(10);
 });
 return app.exec();
}
