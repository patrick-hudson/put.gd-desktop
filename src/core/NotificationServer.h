#pragma once
#include <QString>
#include <QStringList>
#include <QVariantMap>

// Notification servers, by the name GetServerInformation returns.
namespace putgd::notifications {
// The hints every notice of put.gd's carries. A warning has the same urgency as
// the rest: it says what already happened, and the error log keeps it. Critical
// means "until the person closes it": Cinnamon shows one banner at a time and
// holds every program's later ones behind a critical one (#3384), and Omarchy
// showed an old one again after every reboot (#1298). The urgency is a byte:
// GNOME Shell shows no banner for an int or for 0 (#1105). The vendor hint tells
// put.gd's warnings apart for whoever watches the bus, such as the lab's checks.
inline QVariantMap noticeHints(bool warning) {
    QVariantMap hints{{"urgency", QVariant::fromValue(static_cast<uchar>(1))}};
    if (warning) hints.insert("x-putgd-warning", true);
    return hints;
}
// CloseNotification takes a notification off the screen on GNOME Shell,
// Plasma, Cinnamon, Budgie and most others. Omarchy's shell (a quickshell
// configuration) answers it with NotificationClosed and leaves a card that is
// already showing where it is ("Visible snapshots outlive their sender",
// plugins/notifications/Service.qml of Omarchy 4.5), a critical one until the
// user dismisses it; and it shows every card for at least five seconds
// whatever expire_timeout asks. put.gd's own notices then stood in the next
// scroll capture's picture (#1376, lab guest of 2026-11-11). The shell's own
// IPC takes cards off by summary, the call omarchy-notification-dismiss
// wraps; `qs ipc --pid` reaches the shell that owns the bus name without
// Omarchy's environment, given the shell's XDG_RUNTIME_DIR (the caller runs
// it with the owner's). This is that command for one summary, empty where
// CloseNotification is enough. A quickshell configuration without the target
// refuses the call, which costs nothing.
inline QStringList dismissCommand(const QString& server, qint64 serverPid, const QString& summary) {
    if (server != QLatin1String("quickshell") || serverPid <= 0 || summary.isEmpty() || summary.startsWith(QLatin1Char('-'))) return {};
    return {QStringLiteral("qs"), QStringLiteral("ipc"), QStringLiteral("--pid"), QString::number(serverPid), QStringLiteral("call"),
            QStringLiteral("notifications"), QStringLiteral("dismiss"), summary};
}
}
