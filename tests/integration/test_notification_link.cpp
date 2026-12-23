#include "ui/NativeTray.h"
#include "record/RaiseWatch.h"
#include "platform/HostOpen.h"
#include "fixtures/Waits.h"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVirtualObject>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTest>
#include <QWindow>
using namespace putgd;
// The desktop's notification server and its portal, on the test's own bus.
class DesktopFixture : public QDBusVirtualObject {
public:
    QString server = "fixture";
    QStringList actions;
    QVariantMap hints;
    QString opened;
    QVariantMap options;
    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        const auto args = message.arguments();
        if (message.member() == "GetServerInformation") return connection.send(message.createReply(QVariantList{server, "", "", ""}));
        if (message.member() == "Notify") {
            actions = args.value(5).toStringList();
            hints = qdbus_cast<QVariantMap>(args.value(6).value<QDBusArgument>());
            return connection.send(message.createReply(QVariantList{7u}));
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
        }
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
};
QTEST_MAIN(NotificationLinkTest)
#include "test_notification_link.moc"
