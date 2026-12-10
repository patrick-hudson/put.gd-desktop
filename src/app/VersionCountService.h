#pragma once
#include "core/SettingsService.h"
#include "core/Update.h"
#include "core/VersionCount.h"
#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <functional>
namespace putgd {
// The anonymous version count (app.put.gd/versions). Once per UTC day, while
// Settings' "Send an anonymous version count" is on, the resident runs
// `putgd-cli --send-version-count BODY`, BODY from version_count::due. The
// first attempt waits 5 to 45 minutes after start, so the time of a send
// doesn't tell when someone logged in; after that an hourly look sends when
// the UTC day has changed. Only an accepted send is recorded (in
// version-count.json in the state folder); a failed one is tried again at the
// next hourly look, never in a loop, and never shown to the user.
//
// Nothing is sent by a build without a package channel, one configured with
// PUTGD_VERSION_COUNT=OFF or PUTGD_UPDATE_CHECK=OFF, a session started with
// PUTGD_VERSION_COUNT=0, or a computer with /etc/putgd/version-count-off,
// whatever the setting says.
class VersionCountService final:public QObject {
 Q_OBJECT
public:
 static constexpr qint64 startupMinimumMs=5LL*60*1000,startupMaximumMs=45LL*60*1000;
 static constexpr int intervalMs=60*60*1000;
 // The child's own transfer limit is 10 s.
 static constexpr int childTimeoutMs=20000;
 // olderInstall: put.gd's settings existed before this run.
 VersionCountService(SettingsService&,QString stateRoot,QString program,bool olderInstall,QObject* parent=nullptr);
 // Reads the record and schedules the first attempt; call once at startup.
 void start();
 // enabled, why not (reason) and the UTC day of the last accepted send.
 QJsonObject status() const;
 bool enabled() const;
 // Test seams.
 void setClock(std::function<QDateTime()> clock) {clock_=std::move(clock);}
 void setRandom(std::function<qint64(qint64,qint64)> random) {random_=std::move(random);}
 void setBuild(update::Build build,bool built) {build_=std::move(build);built_=built;}
 void setProgram(QString program,QStringList prefix={}) {program_=std::move(program);prefix_=std::move(prefix);}
 void setMachineSwitch(QString path) {machineSwitch_=std::move(path);}
 // Attempts now when one is due, as the timer would.
 void attempt();
signals:
 void sent();
private:
 QString reason() const;
 QDateTime now() const {return clock_?clock_():QDateTime::currentDateTimeUtc();}
 void finished(const QByteArray& output,const version_count::State& next);
 void save();
 SettingsService& settings_;
 QString statePath_,program_;QStringList prefix_;
 QString machineSwitch_=QString::fromLatin1(version_count::machineSwitch);
 bool olderInstall_=false;
 update::Build build_;bool built_=false;
 version_count::State state_;
 QTimer timer_,deadline_;
 QPointer<QProcess> process_;
 std::function<QDateTime()> clock_;
 std::function<qint64(qint64,qint64)> random_;
};
}
