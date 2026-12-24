// #3761: the desktop portal decides System appearance before Qt's libqgtk3 style hint.
#include "ui/Appearance.h"
#include "fixtures/Waits.h"
#include <QScopeGuard>
#include <QTest>
#ifdef Q_OS_LINUX
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>
#endif

using namespace putgd;
using namespace putgd::test;

#ifdef Q_OS_LINUX
using PortalSettingMap = QMap<QString, QVariantMap>;
Q_DECLARE_METATYPE(PortalSettingMap)

namespace {
// Serves org.freedesktop.portal.Settings on its own thread so PortalSettings's
// bounded blocking ReadAll call receives a live reply on the isolated test bus.
class PortalFixture final : public QDBusVirtualObject {
public:
    PortalFixture() { qDBusRegisterMetaType<PortalSettingMap>(); }

    void setInitial(quint32 portalScheme, const QString& gnomeScheme, const QString& gtkTheme) {
        QMutexLocker lock(&mutex_);
        portalScheme_ = portalScheme;
        gnomeScheme_ = gnomeScheme;
        gtkTheme_ = gtkTheme;
    }

    bool start() {
        thread_.start();
        moveToThread(&thread_);
        bool ok = false;
        QMetaObject::invokeMethod(this, [&] {
            bus_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("appearance-portal"));
            ok = bus_.isConnected()
                && bus_.registerService(QStringLiteral("org.freedesktop.portal.Desktop"))
                && bus_.registerVirtualObject(QStringLiteral("/org/freedesktop/portal/desktop"), this);
        }, Qt::BlockingQueuedConnection);
        return ok;
    }

    void stop() {
        if (!thread_.isRunning()) return;
        QMetaObject::invokeMethod(this, [&] {
            if (bus_.isConnected()) {
                bus_.unregisterObject(QStringLiteral("/org/freedesktop/portal/desktop"));
                bus_.unregisterService(QStringLiteral("org.freedesktop.portal.Desktop"));
            }
            bus_ = QDBusConnection(QString());
            QDBusConnection::disconnectFromBus(QStringLiteral("appearance-portal"));
            moveToThread(QCoreApplication::instance()->thread());
        }, Qt::BlockingQueuedConnection);
        thread_.quit();
        thread_.wait();
    }

    void emitChange(const QString& group, const QString& key, const QVariant& value) {
        {
            QMutexLocker lock(&mutex_);
            if (group == QLatin1String("org.freedesktop.appearance") && key == QLatin1String("color-scheme"))
                portalScheme_ = value.toUInt();
            else if (group == QLatin1String("org.gnome.desktop.interface") && key == QLatin1String("color-scheme"))
                gnomeScheme_ = value.toString();
            else if (group == QLatin1String("org.gnome.desktop.interface") && key == QLatin1String("gtk-theme"))
                gtkTheme_ = value.toString();
        }
        QMetaObject::invokeMethod(this, [&] {
            auto signal = QDBusMessage::createSignal(
                QStringLiteral("/org/freedesktop/portal/desktop"),
                QStringLiteral("org.freedesktop.portal.Settings"),
                QStringLiteral("SettingChanged"));
            signal << group << key << QVariant::fromValue(QDBusVariant(value));
            bus_.send(signal);
        }, Qt::BlockingQueuedConnection);
    }

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        if (message.interface() != QLatin1String("org.freedesktop.portal.Settings")
            || message.member() != QLatin1String("ReadAll"))
            return false;
        PortalSettingMap values;
        {
            QMutexLocker lock(&mutex_);
            values.insert(QStringLiteral("org.freedesktop.appearance"),
                          {{QStringLiteral("color-scheme"), QVariant::fromValue(portalScheme_)}});
            values.insert(QStringLiteral("org.gnome.desktop.interface"),
                          {{QStringLiteral("color-scheme"), gnomeScheme_},
                           {QStringLiteral("gtk-theme"), gtkTheme_}});
        }
        return connection.send(message.createReply(QVariantList{QVariant::fromValue(values)}));
    }

private:
    QThread thread_;
    QDBusConnection bus_{QString()};
    QMutex mutex_;
    quint32 portalScheme_ = 0;
    QString gnomeScheme_;
    QString gtkTheme_;
};
}
#endif

class AppearanceTest final : public QObject {
    Q_OBJECT
private slots:
    void decidePrefersPortalOverQtStyleHints_data() {
        QTest::addColumn<int>("qt");
        QTest::addColumn<int>("portal");
        QTest::addColumn<QString>("gnomeScheme");
        QTest::addColumn<QString>("gtkTheme");
        QTest::addColumn<bool>("kde");
        QTest::addColumn<bool>("gtkDesktop");
        QTest::addColumn<QString>("kdeglobals");
        QTest::addColumn<QString>("expectedScheme");
        QTest::addColumn<QString>("expectedSource");

        // #3761: GNOME Dark Style with libqgtk3 reading legacy light Adwaita.
        QTest::newRow("gnome dark overrides light qt hint")
            << 1 << 1 << QStringLiteral("prefer-dark") << QStringLiteral("Adwaita") << false << true << QString()
            << QStringLiteral("dark") << QStringLiteral("portal");
        QTest::newRow("gnome prefer-dark without appearance key overrides light qt hint")
            << 1 << 0 << QStringLiteral("prefer-dark") << QStringLiteral("Adwaita") << false << true << QString()
            << QStringLiteral("dark") << QStringLiteral("portal-gnome");
        QTest::newRow("gnome default light follows Adwaita gtk theme")
            << 1 << 0 << QStringLiteral("default") << QStringLiteral("Adwaita") << false << true << QString()
            << QStringLiteral("light") << QStringLiteral("portal-gtk-theme");
        QTest::newRow("gnome prefer-light overrides dark qt hint and gtk theme")
            << 2 << 2 << QStringLiteral("prefer-light") << QStringLiteral("Adwaita-dark") << false << true << QString()
            << QStringLiteral("light") << QStringLiteral("portal");

        // Cinnamon Mint: portal leaves color-scheme at 0 and switches gtk-theme.
        QTest::newRow("cinnamon dark gtk theme beats stale light qt hint")
            << 1 << 0 << QStringLiteral("default") << QStringLiteral("Mint-Y-Dark-Aqua") << false << true << QString()
            << QStringLiteral("dark") << QStringLiteral("portal-gtk-theme");
        QTest::newRow("cinnamon light gtk theme")
            << 0 << 0 << QStringLiteral("default") << QStringLiteral("Mint-Y-Aqua") << false << true << QString()
            << QStringLiteral("light") << QStringLiteral("portal-gtk-theme");

        // Hyprland and other plain desktops: qt6ct/Kvantum beats untouched Adwaita gtk-theme
        // when the portal reports no preference, while an explicit portal preference still wins.
        QTest::newRow("hyprland dark qt hint beats Adwaita gtk theme when portal has no preference")
            << 2 << 0 << QStringLiteral("default") << QStringLiteral("Adwaita") << false << false << QString()
            << QStringLiteral("dark") << QStringLiteral("qt");
        QTest::newRow("hyprland light qt hint beats dark gtk theme when portal has no preference")
            << 1 << 0 << QStringLiteral("default") << QStringLiteral("Adwaita-dark") << false << false << QString()
            << QStringLiteral("light") << QStringLiteral("qt");
        QTest::newRow("hyprland dark portal overrides light qt hint")
            << 1 << 1 << QStringLiteral("prefer-dark") << QStringLiteral("Adwaita") << false << false << QString()
            << QStringLiteral("dark") << QStringLiteral("portal");
        QTest::newRow("hyprland falls back to gtk theme when qt hint is unknown")
            << 0 << 0 << QStringLiteral("default") << QStringLiteral("Adwaita") << false << false << QString()
            << QStringLiteral("light") << QStringLiteral("portal-gtk-theme");

        // Plasma: portal when present; kdeglobals beats stray Adwaita gtk-theme when portal is absent.
        QTest::newRow("plasma dark via portal")
            << 2 << 1 << QStringLiteral("prefer-dark") << QStringLiteral("Adwaita") << true << false << QString()
            << QStringLiteral("dark") << QStringLiteral("portal");
        QTest::newRow("plasma light via portal")
            << 1 << 2 << QStringLiteral("default") << QStringLiteral("Adwaita") << true << false << QString()
            << QStringLiteral("light") << QStringLiteral("portal");
        QTest::newRow("plasma dark via kdeglobals without portal")
            << 1 << 0 << QStringLiteral("default") << QStringLiteral("Adwaita") << true << false
            << QStringLiteral("[Colors:Window]\nBackgroundNormal=32,35,38\n")
            << QStringLiteral("dark") << QStringLiteral("kdeglobals");
        QTest::newRow("plasma light via kdeglobals without portal")
            << 2 << 0 << QStringLiteral("default") << QStringLiteral("Adwaita-dark") << true << false
            << QStringLiteral("[Colors:Window]\nBackgroundNormal=239,240,241\n")
            << QStringLiteral("light") << QStringLiteral("kdeglobals");

        // Desktop without portal falls back to Qt style hints.
        QTest::newRow("qt light fallback without portal")
            << 1 << 0 << QString() << QString() << false << false << QString()
            << QStringLiteral("light") << QStringLiteral("qt");
        QTest::newRow("qt dark fallback without portal")
            << 2 << 0 << QString() << QString() << false << false << QString()
            << QStringLiteral("dark") << QStringLiteral("qt");

        // Nothing reported stays unknown (defaults to dark).
        QTest::newRow("unknown when nothing reports")
            << 0 << 0 << QString() << QString() << false << false << QString()
            << QString() << QStringLiteral("unknown");
    }

    void decidePrefersPortalOverQtStyleHints() {
        QFETCH(int, qt);
        QFETCH(int, portal);
        QFETCH(QString, gnomeScheme);
        QFETCH(QString, gtkTheme);
        QFETCH(bool, kde);
        QFETCH(bool, gtkDesktop);
        QFETCH(QString, kdeglobals);
        QFETCH(QString, expectedScheme);
        QFETCH(QString, expectedSource);

        Appearance::Inputs in;
        in.qt = qt;
        in.portal = portal;
        in.gnomeScheme = gnomeScheme;
        in.gtkTheme = gtkTheme;
        in.kde = kde;
        in.gtkDesktop = gtkDesktop;
        in.kdeglobals = kdeglobals;

        const auto [scheme, source] = Appearance::decide(in);
        QCOMPARE(scheme, expectedScheme);
        QCOMPARE(source, expectedSource);
    }

    void systemFollowsLivePortalChangesAndManualOverridesStayPinned() {
#ifndef Q_OS_LINUX
        QSKIP("XDG desktop portal is Linux-only");
#else
        PortalFixture portal;
        portal.setInitial(1u, QStringLiteral("prefer-dark"), QStringLiteral("Adwaita"));
        QVERIFY(portal.start());
        const auto stop = qScopeGuard([&] { portal.stop(); });

        Theme::setScheme(Theme::Scheme::Light);
        Appearance appearance(nullptr, Appearance::Role::Interface);
        QCOMPARE(appearance.scheme(), Theme::Scheme::Dark);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Dark);
        QCOMPARE(appearance.state()["desktop"].toString(), QStringLiteral("dark"));
        QCOMPARE(appearance.state()["desktopSource"].toString(), QStringLiteral("portal"));

        // Live switch from GNOME Dark Style to Default (light Adwaita).
        portal.emitChange(QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme"), 0u);
        portal.emitChange(QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme"), QStringLiteral("default"));
        PUTGD_TRY_COMPARE(appearance.scheme(), Theme::Scheme::Light);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Light);
        QCOMPARE(appearance.state()["desktop"].toString(), QStringLiteral("light"));

        // Live switch back to GNOME Dark Style.
        portal.emitChange(QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme"), 1u);
        portal.emitChange(QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme"), QStringLiteral("prefer-dark"));
        PUTGD_TRY_COMPARE(appearance.scheme(), Theme::Scheme::Dark);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Dark);

        // Hand-chosen Light stays light even while desktop stays or switches dark.
        appearance.setPreference(QStringLiteral("light"));
        QCOMPARE(appearance.scheme(), Theme::Scheme::Light);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Light);
        portal.emitChange(QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme"), 0u);
        portal.emitChange(QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme"), QStringLiteral("default"));
        PUTGD_TRY_COMPARE(appearance.state()["desktop"].toString(), QStringLiteral("light"));
        portal.emitChange(QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme"), 1u);
        portal.emitChange(QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme"), QStringLiteral("prefer-dark"));
        PUTGD_TRY_COMPARE(appearance.state()["desktop"].toString(), QStringLiteral("dark"));
        QCOMPARE(appearance.scheme(), Theme::Scheme::Light);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Light);

        // Hand-chosen Dark stays dark when desktop switches light.
        appearance.setPreference(QStringLiteral("dark"));
        QCOMPARE(appearance.scheme(), Theme::Scheme::Dark);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Dark);
        portal.emitChange(QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme"), 0u);
        portal.emitChange(QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("color-scheme"), QStringLiteral("default"));
        PUTGD_TRY_COMPARE(appearance.state()["desktop"].toString(), QStringLiteral("light"));
        QCOMPARE(appearance.scheme(), Theme::Scheme::Dark);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Dark);

        // Switching back to System follows the current desktop scheme immediately.
        appearance.setPreference(QStringLiteral("system"));
        QCOMPARE(appearance.scheme(), Theme::Scheme::Light);
        QCOMPARE(Theme::scheme(), Theme::Scheme::Light);
#endif
    }
};

QTEST_MAIN(AppearanceTest)
#include "test_appearance.moc"
