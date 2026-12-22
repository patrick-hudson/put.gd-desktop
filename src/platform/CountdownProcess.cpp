#include "CountdownProcess.h"
#include "core/BuildInfo.h"
#include "SessionLock.h"
#include <QCoreApplication>
#include <QFileInfo>
#include <QPointer>
#include <utility>
#include "putgd/strings/platform.h"
namespace putgd {
namespace {
Error unavailable(const QString& check,QJsonObject details={}){details["check"]=check;return {"delay_unavailable",putgd::strings::platform::countdown_process::couldnt_show_the_capture_countdown(),details};}
}
CountdownProcess::CountdownProcess(QString helper,QObject* parent):QObject(parent),helper_(helper.contains('/')?std::move(helper):QCoreApplication::applicationDirPath()+'/'+helper){
 deadline_.setSingleShot(true);
 connect(&deadline_,&QTimer::timeout,this,[this]{if(!process_)return;process_->kill();finish(unavailable("deadline"));});
}
CountdownProcess::~CountdownProcess(){
 reply_={};
 if(process_){process_->disconnect(this);process_->kill();process_->waitForFinished(1000);}
}
void CountdownProcess::start(int seconds,const QJsonObject& appearance,std::function<void(Error)> reply,const Locate& locate){
 if(busy()){reply({"busy_selecting",putgd::strings::platform::failure::countdown_active(),{}});return;}
 if(seconds<1||seconds>60){reply(unavailable("seconds"));return;}
 if(!QFileInfo(helper_).isExecutable()){reply(unavailable("helper_missing"));return;}
 reply_=std::move(reply);cancelling_=false;
 const auto scheme=appearance["scheme"].toString()=="light"?QStringLiteral("light"):QStringLiteral("dark");
 if(!locate){launch(seconds,scheme,{});return;}
 const auto answer=[guard=QPointer<CountdownProcess>(this),request=++locating_,seconds,scheme](const QString& output){
  if(!guard||guard->locating_!=request||guard->cancelling_)return;
  ++guard->locating_;guard->launch(seconds,scheme,output);
 };
 QTimer::singleShot(locateMs,this,[answer]{answer({});});
 locate(answer);
}
void CountdownProcess::launch(int seconds,const QString& scheme,const QString& output){
 auto* child=new QProcess(this);process_=child;
 child->setProcessChannelMode(QProcess::ForwardedErrorChannel);child->setStandardInputFile(QProcess::nullDevice());child->setStandardOutputFile(QProcess::nullDevice());
 connect(child,&QProcess::errorOccurred,this,[this,child](QProcess::ProcessError error){if(process_==child&&error==QProcess::FailedToStart)finish(unavailable("start"));});
 connect(child,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this,child](int code,QProcess::ExitStatus status){
  if(process_!=child)return;
  if(cancelling_||(status==QProcess::NormalExit&&code==cancelledExit))finish({"cancelled",putgd::strings::platform::countdown_process::capture_countdown_cancelled(),{}});
  else if(status==QProcess::NormalExit&&code==0)finish({});
  else if(status==QProcess::NormalExit&&code==hiddenExit)finish(countdownNotShown());
  else if(status==QProcess::NormalExit&&code==buildExit)finish({"capture_unavailable",putgd::strings::platform::countdown_process::put_gd_was_updated_running(),{{"check","countdown_build"}}});
  else finish(unavailable("exit",{{"exitCode",code},{"crashed",status!=QProcess::NormalExit}}));
 });
 // The helper may take a moment to map its pill; the delay itself is its own.
 deadline_.start((seconds+15)*1000);
 QStringList arguments{QString::fromLatin1(argument),QString::number(seconds),scheme,QString::fromLatin1(buildVersion())};
 if(!output.isEmpty())arguments.append(output);
 child->start(helper_,arguments);
}
void CountdownProcess::cancel(){
 if(!busy()||cancelling_)return;
 cancelling_=true;
 // No helper yet: the monitor is still being looked up.
 if(!process_){QTimer::singleShot(0,this,[this]{if(cancelling_&&!process_)finish({"cancelled",putgd::strings::platform::countdown_process::capture_countdown_cancelled(),{}});});return;}
 process_->terminate();
 // A helper that ignores SIGTERM is killed; either way the pill's process is gone.
 QTimer::singleShot(1000,process_,[process=process_]{if(process->state()!=QProcess::NotRunning)process->kill();});
}
void CountdownProcess::finish(Error error){
 deadline_.stop();++locating_;
 if(auto* child=std::exchange(process_,nullptr)){child->disconnect(this);if(child->state()!=QProcess::NotRunning)child->kill();child->deleteLater();}
 if(auto reply=std::exchange(reply_,{}))reply(std::move(error));
}
}
