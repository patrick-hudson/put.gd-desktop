#include "ui/NativeTray.h"
#include "ui/TrayController.h"
#include "record/RaiseWatch.h"
#include "platform/HostOpen.h"
#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVirtualObject>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QWindow>
using namespace putgd;
using namespace putgd::test;
// The desktop's notification server and its portal, on the test's own bus.
class DesktopFixture : public QDBusVirtualObject {
public:
    QString server = "fixture";
    QString appIcon;
    QStringList actions;
    QVariantMap hints;
    QString opened;
    QVariantMap options;
    uint nextId = 7;
    bool holdNotifyReply = false;
    bool dropCloseNotification = false;
    bool failMakoDismiss = false;
    QList<QDBusMessage> heldNotifyCalls;
    QList<uint> closedIds;
    QList<QVariantMap> makoDismissCalls;
    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        const auto args = message.arguments();
        if (message.member() == "GetServerInformation") return connection.send(message.createReply(QVariantList{server, "", "", ""}));
        if (message.member() == "GetCapabilities") return connection.send(message.createReply(QVariantList{QStringList{"actions", "body"}}));
        if (message.member() == "Notify") {
            appIcon = args.value(2).toString();
            actions = args.value(5).toStringList();
            hints = qdbus_cast<QVariantMap>(args.value(6).value<QDBusArgument>());
            if (holdNotifyReply) { heldNotifyCalls.append(message); return true; }
            return connection.send(message.createReply(QVariantList{nextId++}));
        }
        if (message.member() == "DismissNotifications" && message.interface() == "fr.emersion.Mako") {
            const auto params = qdbus_cast<QVariantMap>(args.value(0).value<QDBusArgument>());
            makoDismissCalls.append(params);
            if (failMakoDismiss) return connection.send(message.createErrorReply(QDBusError::UnknownMethod, "unsupported"));
            return connection.send(message.createReply());
        }
        if (message.member() == "CloseNotification") {
            const uint id = args.value(0).toUInt();
            closedIds.append(id);
            if (dropCloseNotification) return true;
            connection.send(message.createReply());
            auto sig = QDBusMessage::createSignal("/org/freedesktop/Notifications", "org.freedesktop.Notifications", "NotificationClosed");
            sig << id << 3u;
            return connection.send(sig);
        }
        if (message.member() == "OpenURI") {
            opened = args.value(1).toString();
            options = qdbus_cast<QVariantMap>(args.value(2).value<QDBusArgument>());
            const auto handle = "/org/freedesktop/portal/desktop/request/" + message.service().mid(1).replace('.', '_') + '/' + options.value("handle_token").toString();
            connection.send(message.createReply(QVariantList{QVariant::fromValue(QDBusObjectPath(handle))}));
            auto response = QDBusMessage::createSignal(handle, "org.freedesktop.portal.Request", "Response");
            response << 0u << QVariantMap();
            return connection.send(response);
        }
        return false;
    }
};
class NotificationLinkTest : public QObject {
    Q_OBJECT
private slots:
    // #3156: the recording helper says a window it raised stayed behind, then that it came forward; one that is in front says nothing.
    void aRaisedWindowThatStaysBehindIsReported() {
        QList<bool> said;
        record::RaiseWatch watch([&said](bool behind) { said << behind; }, 50);
        watch.watch();
        PUTGD_TRY_COMPARE(said, QList<bool>{true});
        QList<bool> early;
        record::RaiseWatch inTime([&early](bool behind) { early << behind; }, 2000);
        inTime.watch();
        QWindow window;
        window.show();
        window.requestActivate();
        PUTGD_TRY_COMPARE(said, (QList<bool>{true, false}));
        watch.watch();
        PUTGD_COMPARE_STEADY(said.size(), 2, 2200);
        QVERIFY(early.isEmpty());
    }
    // #3384: Cinnamon holds every program's later notifications behind a critical one until the person closes it.
    void aWarningIsNotCritical() {
        auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "desktop");
        DesktopFixture desktop;
        // The one server put.gd used to send warnings to as critical and gone for good once closed.
        desktop.server = "quickshell";
        const auto leave = qScopeGuard([&bus] {
            bus.unregisterService("org.freedesktop.Notifications");
            bus.unregisterObject("/org/freedesktop/Notifications");
            QDBusConnection::disconnectFromBus("desktop");
        });
        QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications", &desktop) && bus.registerService("org.freedesktop.Notifications"));
        NativeTray tray(QDBusConnection::sessionBus());
        // The warning goes second: by then the server's name has been answered.
        for (const bool warning : {false, true}) {
            desktop.hints.clear();
            tray.notify("Scrolling capture stopped", "Stopped at 2,500 px.", warning);
            PUTGD_TRY_VERIFY(!desktop.hints.isEmpty());
            // GNOME Shell shows no banner for an int or for 0 (#1105).
            QCOMPARE(desktop.hints["urgency"].metaType(), QMetaType::fromType<uchar>());
            QCOMPARE(desktop.hints["urgency"].toInt(), 1);
            QVERIFY(!desktop.hints.contains("transient"));
            QCOMPARE(desktop.hints.contains("x-putgd-warning"), warning);
            QCOMPARE(desktop.hints["desktop-entry"].toString(), QStringLiteral("putgd"));
        }
        // #3941: when running inside an AppImage with putgd-ui.desktop registered, Notify names putgd-ui.
        QTemporaryDir xdg;
        QVERIFY(xdg.isValid());
        const auto savedAppDir = qEnvironmentVariable("APPDIR");
        const bool hadAppDir = qEnvironmentVariableIsSet("APPDIR");
        const auto savedDataHome = qEnvironmentVariable("XDG_DATA_HOME");
        const bool hadDataHome = qEnvironmentVariableIsSet("XDG_DATA_HOME");
        const auto savedDataDirs = qEnvironmentVariable("XDG_DATA_DIRS");
        const bool hadDataDirs = qEnvironmentVariableIsSet("XDG_DATA_DIRS");
        const auto savedCacheHome = qEnvironmentVariable("XDG_CACHE_HOME");
        const bool hadCacheHome = qEnvironmentVariableIsSet("XDG_CACHE_HOME");
        const auto restoreEnv = qScopeGuard([&] {
            if (hadAppDir) qputenv("APPDIR", savedAppDir.toUtf8()); else qunsetenv("APPDIR");
            if (hadDataHome) qputenv("XDG_DATA_HOME", savedDataHome.toUtf8()); else qunsetenv("XDG_DATA_HOME");
            if (hadDataDirs) qputenv("XDG_DATA_DIRS", savedDataDirs.toUtf8()); else qunsetenv("XDG_DATA_DIRS");
            if (hadCacheHome) qputenv("XDG_CACHE_HOME", savedCacheHome.toUtf8()); else qunsetenv("XDG_CACHE_HOME");
        });
        const auto exeDir = QFileInfo(QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath()).absolutePath();
        qputenv("APPDIR", exeDir.toUtf8());
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());
        qputenv("XDG_DATA_DIRS", xdg.filePath("empty-sys").toUtf8());
        qputenv("XDG_CACHE_HOME", xdg.filePath("cache").toUtf8());
        desktop.hints.clear();
        tray.notify("Local save failed", "No putgd-ui.desktop yet.", true);
        PUTGD_TRY_VERIFY(!desktop.hints.isEmpty());
        QCOMPARE(desktop.hints["desktop-entry"].toString(), QStringLiteral("putgd"));
        QCOMPARE(desktop.appIcon, QStringLiteral("putgd"));
        QVERIFY(QDir().mkpath(xdg.filePath("applications")));
        { QFile entry(xdg.filePath("applications/putgd-ui.desktop")); QVERIFY(entry.open(QIODevice::WriteOnly)); }
        QVERIFY(QDir().mkpath(xdg.filePath("cache/putgd")));
        const auto cachedSvg = xdg.filePath("cache/putgd/putgd.svg");
        { QFile svg(cachedSvg); QVERIFY(svg.open(QIODevice::WriteOnly)); }
        desktop.hints.clear();
        tray.notify("Local save failed", "AppImage entry present.", true);
        PUTGD_TRY_VERIFY(!desktop.hints.isEmpty());
        QCOMPARE(desktop.hints["desktop-entry"].toString(), QStringLiteral("putgd-ui"));
        QCOMPARE(desktop.appIcon, cachedSvg);
    }
    // #3109: a click on a notification with a link hands the desktop's permission on, so a hidden browser comes forward.
    void clickBringsTheBrowserForward() {
        // A connection of its own, as on a real desktop: its answer to a notification then always arrives before the click.
        auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "desktop");
        DesktopFixture desktop;
        QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications", &desktop));
        QVERIFY(bus.registerVirtualObject("/org/freedesktop/portal/desktop", &desktop));
        QVERIFY(bus.registerService("org.freedesktop.Notifications") && bus.registerService("org.freedesktop.portal.Desktop"));
        NativeTray tray(QDBusConnection::sessionBus());
        QJsonObject answer;
        connect(&tray, &NativeTray::notificationActivated, this, [&answer](const QUrl& link, const QString& token) {
            host::openLink(link, [&answer](const QJsonObject& result) { answer = result; }, token);
        });
        tray.notify("Upload complete", "Click to open in browser.", false, QUrl("https://example.com/a.png"));
        PUTGD_TRY_VERIFY(desktop.actions.contains("default"));
        const auto signal = [&](const char* name, const QString& value) {
            auto message = QDBusMessage::createSignal("/org/freedesktop/Notifications", "org.freedesktop.Notifications", name);
            message << 7u << value;
            return bus.send(message);
        };
        QVERIFY(signal("ActivationToken", "synthetic-token") && signal("ActionInvoked", "default"));
        PUTGD_TRY_VERIFY(answer["opened"].toBool());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(answer["route"].toString(), QString("portal"));
        QCOMPARE(desktop.opened, QString("https://example.com/a.png"));
        QCOMPARE(desktop.options.value("activation_token").toString(), QString("synthetic-token"));
        bus.unregisterObject("/org/freedesktop/Notifications");
        bus.unregisterObject("/org/freedesktop/portal/desktop");
        QDBusConnection::disconnectFromBus("desktop");
    }
    // #3763: closeRecentBanners closes only recent routine notices, never warnings or notices with buttons,
    // and does zero work when none is open or recent.
    void closeRecentBannersOnlyClosesRecentRoutineNotices() {
        auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "desktop");
        DesktopFixture desktop;
        desktop.server = "gnome-shell";
        const auto leave = qScopeGuard([&bus] {
            bus.unregisterService("org.freedesktop.Notifications");
            bus.unregisterObject("/org/freedesktop/Notifications");
            QDBusConnection::disconnectFromBus("desktop");
        });
        QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications", &desktop) && bus.registerService("org.freedesktop.Notifications"));
        NativeTray tray(QDBusConnection::sessionBus());

        // 1. Nothing open -> returns 0 immediately, callback not called.
        int goneCount = 0;
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }), 0);
        QVERIFY(desktop.closedIds.isEmpty());
        QCOMPARE(goneCount, 0);

        // 2. Warning and action-button notices (e.g. private-text prompt, error with Save diagnostics) are never closed.
        tray.notify("Review before uploading", "Found private text.", false, {}, {{"show-sensitive", "Show", "op-1", true}});
        tray.notify("Upload failed", "Could not reach server.", true, {}, {{"save-diagnostics", "Save diagnostics", "op-2"}});
        tray.notify("Action failed", "Something failed.", true, {}, {});
        PUTGD_TRY_COMPARE(tray.openNotificationIds().size(), 3);
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }), 0);
        QVERIFY(desktop.closedIds.isEmpty());
        QCOMPARE(goneCount, 0);

        // 3. Routine notice ("Saved locally") IS closed, leaving the 3 important notices intact.
        tray.notify("Saved locally", "Saved locally and copied to clipboard.", false, {}, {});
        PUTGD_TRY_COMPARE(tray.openNotificationIds().size(), 4);
        // Zero maxAgeMs treats it as already faded -> zero D-Bus calls.
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }, 0), 0);
        QVERIFY(desktop.closedIds.isEmpty());
        // Normal window -> closes only the routine notice (id 10) and signals gone on NotificationClosed.
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }, 8000), 1);
        PUTGD_TRY_COMPARE(goneCount, 1);
        QCOMPARE(desktop.closedIds, QList<uint>{10u});
        QCOMPARE(tray.openNotificationIds().size(), 3);

        // 4. In-flight routine Notify is closed as soon as its reply arrives.
        desktop.closedIds.clear();
        desktop.holdNotifyReply = true;
        tray.notify("Saved locally", "Second capture.", false, {}, {});
        PUTGD_TRY_COMPARE(desktop.heldNotifyCalls.size(), 1);
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }, 8000), 1);
        QCOMPARE(goneCount, 1);
        const auto held = desktop.heldNotifyCalls.takeFirst();
        QVERIFY(bus.send(held.createReply(QVariantList{desktop.nextId++})));
        PUTGD_TRY_COMPARE(goneCount, 2);
        QCOMPARE(desktop.closedIds, QList<uint>{11u});
        QCOMPARE(tray.openNotificationIds().size(), 3);
    }
    // #3857: on mako, closeRecentBanners dismisses only put.gd's exact id via fr.emersion.Mako.DismissNotifications
    // so it stays in mako's history, falls back to CloseNotification on error, and never blocks forever if unanswered.
    void makoDismissesByIdIntoHistoryAndSilentServerStillCompletes() {
        auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "desktop");
        DesktopFixture desktop;
        desktop.server = "mako";
        const auto leave = qScopeGuard([&bus] {
            bus.unregisterService("org.freedesktop.Notifications");
            bus.unregisterObject("/org/freedesktop/Notifications");
            bus.unregisterObject("/fr/emersion/Mako");
            QDBusConnection::disconnectFromBus("desktop");
        });
        QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications", &desktop));
        QVERIFY(bus.registerVirtualObject("/fr/emersion/Mako", &desktop));
        QVERIFY(bus.registerService("org.freedesktop.Notifications"));
        NativeTray tray(QDBusConnection::sessionBus());
        PUTGD_TRY_COMPARE(tray.notificationServer(), QString("mako"));

        // 1. DismissNotifications is called with only put.gd's id (never "all"), no CloseNotification needed.
        tray.notify("Saved locally", "Saved locally and copied to clipboard.", false, {}, {});
        PUTGD_TRY_COMPARE(tray.openNotificationIds(), QList<uint>{7u});
        int goneCount = 0;
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }, 8000), 1);
        PUTGD_TRY_COMPARE(goneCount, 1);
        QCOMPARE(desktop.makoDismissCalls.size(), 1);
        QCOMPARE(desktop.makoDismissCalls.first().value("id").toUInt(), 7u);
        QVERIFY(!desktop.makoDismissCalls.first().contains("all"));
        QVERIFY(desktop.closedIds.isEmpty());

        // 2. Older mako without DismissNotifications(a{sv}) falls back cleanly to CloseNotification(id).
        desktop.makoDismissCalls.clear();
        desktop.failMakoDismiss = true;
        tray.notify("Saved locally", "Fallback test.", false, {}, {});
        PUTGD_TRY_COMPARE(tray.openNotificationIds(), QList<uint>{8u});
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }, 8000), 1);
        PUTGD_TRY_COMPARE(goneCount, 2);
        QCOMPARE(desktop.makoDismissCalls.size(), 1);
        QCOMPARE(desktop.closedIds, QList<uint>{8u});

        // 3. Notification server that never answers still fires the completion callback at the bounded deadline.
        desktop.closedIds.clear();
        desktop.dropCloseNotification = true;
        tray.notify("Saved locally", "Unanswered server.", false, {}, {});
        PUTGD_TRY_COMPARE(tray.openNotificationIds(), QList<uint>{9u});
        QElapsedTimer elapsed; elapsed.start();
        QCOMPARE(tray.closeRecentBanners([&] { ++goneCount; }, 8000), 1);
        PUTGD_TRY_COMPARE(goneCount, 3);
        QVERIFY2(elapsed.elapsed() >= NativeTray::recentCloseConfirmMs - 50 && elapsed.elapsed() < 2000,
                 qPrintable(QString::number(elapsed.elapsed())));
    }
    // #3828: QApplication fallback tray path also offers default for show-sensitive and consumes each id once.
    void fallbackTraySensitivePromptOffersDefaultAndConsumesOnce() {
        auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "desktop-fallback");
        DesktopFixture desktop;
        desktop.server = "mako";
        const auto leave = qScopeGuard([&bus] {
            bus.unregisterService("org.freedesktop.Notifications");
            bus.unregisterObject("/org/freedesktop/Notifications");
            QDBusConnection::disconnectFromBus("desktop-fallback");
        });
        QVERIFY(bus.registerVirtualObject("/org/freedesktop/Notifications", &desktop) && bus.registerService("org.freedesktop.Notifications"));
        QTemporaryDir dir;
        ProviderRegistry registry;
        SettingsService settings(dir.filePath("config.json"), [&registry](auto id, auto value) { return registry.validate(id, value); });
        Source source;
        QVERIFY(settings.save(configuration(dir.path(), true), {}));
        OperationService operations(dir.filePath("data"), settings, registry, source);
        TrayController tray(operations, [](const QString&, const QString&) {}, [] {});
        PUTGD_TRY_VERIFY(operations.ready());
        const auto send = [&](uint id, const QString& key) {
            auto signal = QDBusMessage::createSignal("/org/freedesktop/Notifications", "org.freedesktop.Notifications", "ActionInvoked");
            signal << id << key;
            return bus.send(signal);
        };

        emit operations.sensitivePromptShown("op-fallback-1");
        PUTGD_TRY_COMPARE(desktop.actions, (QStringList{"show-sensitive", "Show", "default", "Show"}));
        PUTGD_TRY_VERIFY(tray.openNotificationIds().contains(7u));
        QVERIFY(send(7u, "default") && send(7u, "show-sensitive"));
        PUTGD_TRY_COMPARE(desktop.closedIds, QList<uint>{7u});
        PUTGD_COMPARE_STEADY(desktop.closedIds.size(), 1, 150);

        desktop.actions.clear();
        emit operations.sensitivePromptShown("op-fallback-2");
        PUTGD_TRY_COMPARE(desktop.actions, (QStringList{"show-sensitive", "Show", "default", "Show"}));
        PUTGD_TRY_VERIFY(tray.openNotificationIds().contains(8u));
        QVERIFY(send(8u, "show-sensitive") && send(8u, "default"));
        PUTGD_TRY_COMPARE(desktop.closedIds, (QList<uint>{7u, 8u}));
        PUTGD_COMPARE_STEADY(desktop.closedIds.size(), 2, 150);
        operations.shutdown();
    }
};
QTEST_MAIN(NotificationLinkTest)
#include "test_notification_link.moc"
