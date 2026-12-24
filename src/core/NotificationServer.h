#pragma once
#include "core/HostEnvironment.h"
#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QVariantMap>

// Notification servers, by the name GetServerInformation returns.
namespace putgd::notifications {
// Desktop entry id and icon for Notify (#3941): when running from an AppImage,
// name putgd-ui if putgd-ui.desktop exists in XDG applications dirs, and pass
// AppRun's cached (or mounted) SVG so the popup never shows a blank icon.
inline bool hasDesktopEntry(const QString& name, const QProcessEnvironment& env) {
    QStringList dirs;
    const auto dataHome = env.value(QStringLiteral("XDG_DATA_HOME"));
    if (QDir::isAbsolutePath(dataHome)) dirs.append(dataHome);
    else if (const auto home = env.value(QStringLiteral("HOME")); QDir::isAbsolutePath(home)) dirs.append(home + QStringLiteral("/.local/share"));
    const auto dataDirs = env.value(QStringLiteral("XDG_DATA_DIRS"));
    for (const auto& dir : dataDirs.isEmpty() ? QStringList{QStringLiteral("/usr/local/share"), QStringLiteral("/usr/share")} : dataDirs.split(QLatin1Char(':'), Qt::SkipEmptyParts))
        if (QDir::isAbsolutePath(dir)) dirs.append(dir);
    const auto relative = QStringLiteral("/applications/") + name + QStringLiteral(".desktop");
    for (const auto& dir : dirs) if (QFileInfo(dir + relative).isFile()) return true;
    return false;
}
inline QString desktopEntry(const QProcessEnvironment& env, const QString& executable) {
    return host::insideAppDir(env, executable) && hasDesktopEntry(QStringLiteral("putgd-ui"), env)
        ? QStringLiteral("putgd-ui") : QStringLiteral("putgd");
}
inline QString desktopEntry() {
    return desktopEntry(QProcessEnvironment::systemEnvironment(), QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath());
}
inline QString appIcon(const QProcessEnvironment& env, const QString& executable) {
    if (!host::insideAppDir(env, executable)) return QStringLiteral("putgd");
    const auto cache = env.value(QStringLiteral("XDG_CACHE_HOME")), home = env.value(QStringLiteral("HOME"));
    const auto base = QDir::isAbsolutePath(cache) ? cache : (QDir::isAbsolutePath(home) ? home + QStringLiteral("/.cache") : QString());
    if (!base.isEmpty() && QFileInfo(base + QStringLiteral("/putgd/putgd.svg")).isFile()) return base + QStringLiteral("/putgd/putgd.svg");
    const auto mounted = env.value(QStringLiteral("APPDIR")) + QStringLiteral("/usr/share/icons/hicolor/scalable/apps/putgd.svg");
    return QDir::isAbsolutePath(mounted) && QFileInfo(mounted).isFile() ? mounted : QStringLiteral("putgd");
}
inline QString appIcon() {
    return appIcon(QProcessEnvironment::systemEnvironment(), QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath());
}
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
