#pragma once
#include "core/Error.h"
#include <QByteArray>
#include <QDate>
#include <QJsonObject>
#include <QString>
#include <QUrl>
#include <optional>
namespace putgd {
// The anonymous version count. At most once per UTC day a tagged build sends
// app.put.gd its version and five booleans derived here from put.gd's own
// record of earlier sends; nothing else, and no identifier of any kind. The
// server adds each to a counter keyed by day and version, or by week or month
// and channel, and keeps no request. Nothing in this file performs IO.
namespace version_count {
// The local record, version-count.json in the state folder: the day, ISO week
// and month of the last accepted send and the version it named. Never sent.
struct State {
 QDate day;
 QString week;  // 2026-W50
 QString month; // 2026-12
 QString version;
 bool known=false; // a record was read
 QJsonObject toJson() const;
 static State fromJson(const QJsonObject&);
};
QString isoWeek(QDate);
QString month(QDate);

struct Ping {
 QByteArray body; // the exact request body
 State next;      // the record to save once the server accepted it
};
// The ping due on the UTC day today, or nullopt when one was already accepted
// that day or a later one (a clock moved back up to 31 days). olderInstall: put.gd's settings existed before this run, so an
// install without a record yet is not new.
std::optional<Ping> due(const State&,QDate today,const QString& version,bool olderInstall);

// A request body this version sends: exactly version, week, month, new,
// updated and kept; a release version; and the flags' rules. putgd-cli checks
// what the resident hands it again with this.
bool validBody(const QByteArray&);

// False when the build was configured with PUTGD_VERSION_COUNT=OFF or
// PUTGD_UPDATE_CHECK=OFF.
bool built();
// PUTGD_VERSION_COUNT set to 0, off, false or no: the lab, CI and anyone who
// prefers an environment switch.
bool disabledByEnvironment();
// /etc/putgd/version-count-off exists: one switch for every user and session
// of a computer, for administrators and the lab's builders and guests.
inline constexpr auto machineSwitch="/etc/putgd/version-count-off";
bool disabledOnThisComputer(const QString& path=QString::fromLatin1(machineSwitch));
// https://app.put.gd/api/v1/version-count; when built with BUILD_TESTING=ON,
// PUTGD_VERSION_COUNT_URL replaces the prefix for tests (https, or http on loopback).
QUrl endpoint(Error&);
}
}
