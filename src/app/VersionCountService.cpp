#include "VersionCountService.h"
#include "core/BuildInfo.h"
#include "core/SaveFile.h"
#include "core/Log.h"
#include <QFile>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSaveFile>
#include <utility>
namespace putgd {
namespace {
constexpr qint64 maximumOutput=16*1024;
}
VersionCountService::VersionCountService(SettingsService& settings,QString stateRoot,QString program,bool olderInstall,QObject* parent):QObject(parent),settings_(settings),
 statePath_(stateRoot+"/version-count.json"),program_(std::move(program)),olderInstall_(olderInstall),
 build_(update::build(QJsonDocument::fromJson(buildManifestJson()).object())),built_(version_count::built()),timer_(this),deadline_(this) {
 timer_.setSingleShot(true);connect(&timer_,&QTimer::timeout,this,[this]{attempt();timer_.start(intervalMs);});
 deadline_.setSingleShot(true);deadline_.setInterval(childTimeoutMs);
 connect(&deadline_,&QTimer::timeout,this,[this]{if(process_)process_->kill();});
}
QString VersionCountService::reason() const {
 if(!built_)return "disabled_at_build";
 if(!build_.supported)return build_.reason.isEmpty()?QStringLiteral("development_build"):build_.reason;
 if(version_count::disabledByEnvironment())return "disabled_by_environment";
 if(version_count::disabledOnThisComputer(machineSwitch_))return "disabled_on_this_computer";
 // Until a configuration was accepted, or while the file is rejected, the
 // snapshot holds defaults that may not be the user's choice: send nothing.
 if(settings_.revision().isEmpty()||!settings_.metadata().value("validation").toObject().value("ok").toBool())return "settings_unavailable";
 if(!settings_.snapshot().sendVersionCount)return "disabled_in_settings";
 return {};
}
bool VersionCountService::enabled() const {return reason().isEmpty();}
QJsonObject VersionCountService::status() const {
 const auto why=reason();
 return {{"setting",settings_.snapshot().sendVersionCount},{"enabled",why.isEmpty()},{"reason",why.isEmpty()?QJsonValue():QJsonValue(why)},
  {"lastSentDay",state_.known?QJsonValue(state_.day.toString(Qt::ISODate)):QJsonValue()}};
}
void VersionCountService::start() {
 QFile file(statePath_);
 if(file.open(QIODevice::ReadOnly)&&file.size()<maximumOutput)state_=version_count::State::fromJson(QJsonDocument::fromJson(file.readAll()).object());
 const qint64 low=startupMinimumMs,high=startupMaximumMs;
 const auto delay=random_?random_(low,high):low+qint64(QRandomGenerator::global()->bounded(quint64(high-low+1)));
 timer_.start(int(delay));
}
void VersionCountService::attempt() {
 if(process_||!enabled())return;
 const auto ping=version_count::due(state_,now().toUTC().date(),build_.version,olderInstall_);
 if(!ping)return;
 auto* process=new QProcess(this);process_=process;process->setProcessChannelMode(QProcess::SeparateChannels);
 auto output=std::make_shared<QByteArray>();const auto next=ping->next;
 connect(process,&QProcess::readyReadStandardOutput,process,[process,output]{*output+=process->readAllStandardOutput();if(output->size()>maximumOutput)process->kill();});
 connect(process,&QProcess::errorOccurred,this,[this,process,next](QProcess::ProcessError error){
  if(error!=QProcess::FailedToStart||process_!=process)return;
  deadline_.stop();process_=nullptr;process->deleteLater();finished({},next);
 });
 connect(process,&QProcess::finished,this,[this,process,output,next]{
  if(process_!=process)return;
  deadline_.stop();*output+=process->readAllStandardOutput();process_=nullptr;process->deleteLater();finished(*output,next);
 });
 deadline_.start();process->start(program_,prefix_+QStringList{"--send-version-count",QString::fromUtf8(ping->body)},QIODevice::ReadOnly);
}
void VersionCountService::finished(const QByteArray& output,const version_count::State& next) {
 const auto reply=QJsonDocument::fromJson(output.trimmed()).object();
 if(reply.value("schemaVersion")!=1||reply.value("ok")!=true){
  // Only the code: the next hourly look tries again; nothing is shown.
  logging::info(logApp(),"The version count was not sent",{{"code",reply.value("error").toObject().value("code").toString("version_count_failed")}});
  return;
 }
 state_=next;save();
 logging::info(logApp(),"Sent the anonymous version count",{{"day",next.day.toString(Qt::ISODate)}});
 emit sent();
}
void VersionCountService::save() {
 const auto bytes=QJsonDocument(state_.toJson()).toJson(QJsonDocument::Compact);
 QSaveFile state(statePath_);state.setDirectWriteFallback(false);
 if(!state.open(QIODevice::WriteOnly)||!state.setPermissions(QFile::ReadOwner|QFile::WriteOwner)||state.write(bytes)!=bytes.size()||!putgd::commitSaved(state))
  logging::warning(logApp(),"Cannot save the version count record; the next look sends again");
}
}
