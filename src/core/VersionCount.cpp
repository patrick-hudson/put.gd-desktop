#include "VersionCount.h"
#include "core/Update.h"
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
namespace putgd::version_count {
namespace {
// The calendar release versions (ReleaseLink): YY.MDD.N, with -nightly on a
// nightly. The server accepts the same grammar and nothing longer.
const QRegularExpression& releaseVersion() {
 static const QRegularExpression value(R"(^[2-9][0-9]\.[1-9][0-9]{2,3}\.[1-9][0-9]{0,8}(-nightly)?$)");return value;
}
const QStringList& flags() {static const QStringList value{"week","month","new","updated","kept"};return value;}
}
QString isoWeek(QDate day) {int year=0;const int week=day.weekNumber(&year);return QStringLiteral("%1-W%2").arg(year,4,10,QChar('0')).arg(week,2,10,QChar('0'));}
QString month(QDate day) {return day.toString(QStringLiteral("yyyy-MM"));}
QJsonObject State::toJson() const {
 return {{"schemaVersion",1},{"day",day.toString(Qt::ISODate)},{"week",week},{"month",month},{"version",version}};
}
State State::fromJson(const QJsonObject& object) {
 State state;if(object.value("schemaVersion")!=1)return state;
 state.day=QDate::fromString(object.value("day").toString(),Qt::ISODate);
 if(!state.day.isValid())return {};
 state.week=object.value("week").toString();state.month=object.value("month").toString();state.version=object.value("version").toString();state.known=true;
 return state;
}
std::optional<Ping> due(const State& state,QDate today,const QString& version,bool olderInstall) {
 if(!today.isValid()||!releaseVersion().match(version).hasMatch())return std::nullopt;
 // Nothing more on the day of the last send, or after the clock moved back
 // to an earlier day: that day was counted already. A record more than a
 // month ahead came from a wrong clock and stops nothing.
 if(state.known&&today<=state.day&&today.daysTo(state.day)<=31)return std::nullopt;
 const auto week=isoWeek(today),thisMonth=month(today);
 const bool firstMonth=!state.known||state.month!=thisMonth;
 QJsonObject body{{"version",version},{"week",!state.known||state.week!=week},{"month",firstMonth},
  // New only without a record and without older settings: put.gd ran before
  // this build counted, so the first send after updating is not a new install.
  {"new",!state.known&&!olderInstall},
  {"updated",state.known&&!state.version.isEmpty()&&state.version!=version},
  // Kept: the first send this month, after one last month.
  {"kept",state.known&&firstMonth&&state.month==month(today.addMonths(-1))}};
 Ping ping;ping.body=QJsonDocument(body).toJson(QJsonDocument::Compact);
 ping.next={today,week,thisMonth,version,true};
 return ping;
}
bool validBody(const QByteArray& bytes) {
 if(bytes.size()>160)return false;
 QJsonParseError parsed;const auto document=QJsonDocument::fromJson(bytes,&parsed);
 if(parsed.error!=QJsonParseError::NoError||!document.isObject())return false;
 const auto body=document.object();
 if(body.size()!=6||!body.value("version").isString()||!releaseVersion().match(body.value("version").toString()).hasMatch())return false;
 for(const auto& flag:flags())if(!body.value(flag).isBool())return false;
 const auto on=[&](const char* flag){return body.value(QLatin1String(flag)).toBool();};
 if(on("new")&&(!on("week")||!on("month")||on("updated")||on("kept")))return false;
 if(on("kept")&&!on("month"))return false;
 return true;
}
bool disabledByEnvironment() {
 const auto value=qEnvironmentVariable("PUTGD_VERSION_COUNT").trimmed().toLower();
 return value=="0"||value=="off"||value=="false"||value=="no";
}
bool disabledOnThisComputer(const QString& path) {return QFileInfo::exists(path);}
QUrl endpoint(Error& error) {
#ifdef PUTGD_TESTING_HOOKS
 return update::located("PUTGD_VERSION_COUNT_URL",QStringLiteral("https://app.put.gd/api/v1/"),QStringLiteral("version-count"),"version_count_unavailable",error);
#else
 Q_UNUSED(error);
 return QUrl(QStringLiteral("https://app.put.gd/api/v1/version-count"));
#endif
}
}
