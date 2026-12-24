// #3822: GNOME on Wayland with Xwayland running issues xdg-activation tokens
// ending in _TIME<number>. Outside X11, activateWindow() must still hand those
// tokens to Qt via XDG_ACTIVATION_TOKEN rather than treating them as X11 times.
#include "core/ActivationToken.h"
#include "ui/WindowActivation.h"

#include <QEvent>
#include <QTest>
#include <QWidget>

using namespace putgd;

namespace {
class TokenCaptureWidget final : public QWidget {
public:
    QString tokenOnShow;
    QString tokenOnRestore;
    bool sawShow = false;
    bool sawRestore = false;

protected:
    bool event(QEvent* e) override
    {
        if (e->type() == QEvent::Show) {
            sawShow = true;
            tokenOnShow = qEnvironmentVariable("XDG_ACTIVATION_TOKEN");
        } else if (e->type() == QEvent::WindowStateChange && !isMinimized()) {
            sawRestore = true;
            tokenOnRestore = qEnvironmentVariable("XDG_ACTIVATION_TOKEN");
        }
        return QWidget::event(e);
    }
};
}

class WindowActivationTest final : public QObject {
    Q_OBJECT
private slots:
    void passesTimeSuffixedTokenOffX11()
    {
        const QString gnomeToken = QStringLiteral("gnome-shell/put.gd/1234-1-host_TIME56789");
        QVERIFY(validActivationToken(gnomeToken));
        QVERIFY(x11ActivationTime(gnomeToken).has_value());

        qputenv("XDG_ACTIVATION_TOKEN", "stale-token");
        TokenCaptureWidget window;
        window.resize(80, 60);

        activateWindow(&window, gnomeToken);
        QVERIFY(window.sawShow);
        QCOMPARE(window.tokenOnShow, gnomeToken);
        QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));

        // Restoring a minimised window off X11 also carries the token.
        window.setWindowState(Qt::WindowMinimized);
        window.sawRestore = false;
        window.tokenOnRestore.clear();

        activateWindow(&window, gnomeToken);
        QVERIFY(window.sawRestore);
        QCOMPARE(window.tokenOnRestore, gnomeToken);
        QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));
    }

    void stripsStaleAndInvalidTokens()
    {
        qputenv("XDG_ACTIVATION_TOKEN", "stale-token");
        TokenCaptureWidget window;
        activateWindow(&window, QStringLiteral("bad token"));
        QVERIFY(window.sawShow);
        QVERIFY(window.tokenOnShow.isEmpty());
        QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));

        qputenv("XDG_ACTIVATION_TOKEN", "stale-token");
        TokenCaptureWidget hypr;
        activateWindow(&hypr, hyprlandActivationToken());
        QVERIFY(hypr.sawShow);
        QVERIFY(hypr.tokenOnShow.isEmpty());
        QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));
    }
};

QTEST_MAIN(WindowActivationTest)
#include "test_window_activation.moc"
