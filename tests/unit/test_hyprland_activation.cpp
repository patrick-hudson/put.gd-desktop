// Bringing a window forward on Hyprland when misc:focus_on_activate is off (#3550):
// putgd::activateWindow() asks Hyprland over its IPC socket to focus this process's own window,
// only when a click or hotkey carried a token, and never by itself.
#include "core/ActivationToken.h"
#include "core/HostEnvironment.h"
#include "ui/WindowActivation.h"

#include <QApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>
#include "fixtures/Waits.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>
#include <functional>
#include <memory>

using namespace putgd;
using namespace putgd::test;

namespace {
class FakeHyprlandSocket final : public QObject {
public:
    QStringList received;
    std::function<QByteArray(const QString&)> respond;

    bool listen(const QString& path)
    {
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd_ < 0) return false;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const QByteArray encoded = QFile::encodeName(path);
        if (encoded.isEmpty() || size_t(encoded.size()) >= sizeof addr.sun_path) return false;
        std::memcpy(addr.sun_path, encoded.constData(), size_t(encoded.size()));
        if (::bind(fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) return false;
        if (::listen(fd_, 16) != 0) return false;
        accept_ = new QSocketNotifier(fd_, QSocketNotifier::Read, this);
        connect(accept_, &QSocketNotifier::activated, this, &FakeHyprlandSocket::acceptAll);
        return true;
    }
    ~FakeHyprlandSocket() override
    {
        for (const int client : std::as_const(deferred_)) ::close(client);
        if (fd_ >= 0) ::close(fd_);
    }

    bool holdReplies = false;
    void releaseHeld()
    {
        holdReplies = false;
        const auto list = std::exchange(deferred_, {});
        for (const int client : list) {
            const auto req = deferredRequests_.take(client);
            replyAndClose(client, req);
        }
    }

private:
    void acceptAll()
    {
        for (;;) {
            const int client = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (client < 0) break;
            auto* buffer = new QByteArray;
            auto* notifier = new QSocketNotifier(client, QSocketNotifier::Read, this);
            connect(notifier, &QSocketNotifier::activated, this, [this, client, buffer, notifier] {
                char chunk[4096];
                for (;;) {
                    const auto n = ::recv(client, chunk, sizeof chunk, 0);
                    if (n > 0) { buffer->append(chunk, n); continue; }
                    if (n < 0 && (errno == EINTR)) continue;
                    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
                    break;
                }
                notifier->setEnabled(false);
                notifier->deleteLater();
                const QString req = QString::fromUtf8(*buffer);
                delete buffer;
                received.append(req);
                if (holdReplies) {
                    deferred_.append(client);
                    deferredRequests_.insert(client, req);
                } else {
                    replyAndClose(client, req);
                }
            });
        }
    }
    void replyAndClose(int client, const QString& req)
    {
        const QByteArray data = respond ? respond(req) : QByteArray("ok");
        qsizetype written = 0;
        while (written < data.size()) {
            const auto n = ::send(client, data.constData() + written, size_t(data.size() - written), MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            written += n;
        }
        ::close(client);
    }

    int fd_ = -1;
    QSocketNotifier* accept_ = nullptr;
    QList<int> deferred_;
    QHash<int, QString> deferredRequests_;
};

QByteArray clientsJson(const QJsonArray& array) { return QJsonDocument(array).toJson(QJsonDocument::Compact); }
QJsonObject clientEntry(const QString& address, qint64 pid, const QString& title, bool mapped = true, bool floating = false)
{
    return {{"address", address}, {"pid", double(pid)}, {"title", title}, {"mapped", mapped}, {"floating", floating}};
}
}

class HyprlandActivationTest final : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> runtime_;
    std::unique_ptr<FakeHyprlandSocket> server_;

    void resetEnv(const QByteArray& desktop = "Hyprland")
    {
        qputenv("XDG_RUNTIME_DIR", runtime_->path().toUtf8());
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "test");
        qputenv("XDG_CURRENT_DESKTOP", desktop);
    }

private slots:
    void init()
    {
        runtime_ = std::make_unique<QTemporaryDir>("/tmp/pgh-XXXXXX");
        QVERIFY(runtime_->isValid());
        QVERIFY(QDir().mkpath(runtime_->filePath("hypr/test")));
        server_ = std::make_unique<FakeHyprlandSocket>();
        QVERIFY(server_->listen(runtime_->filePath("hypr/test/.socket.sock")));
        resetEnv();
    }
    void cleanup()
    {
        server_.reset();
        runtime_.reset();
        qunsetenv("XDG_ACTIVATION_TOKEN");
    }

    void focusesOwnWindowWithDesktopToken()
    {
        const qint64 self = QCoreApplication::applicationPid();
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({
                clientEntry("0xaaaa", self + 99999, "Review recording — put.gd"),
                clientEntry("0x1a2b", self, "Review recording — put.gd"),
            });
            return "ok";
        };
        QWidget window;
        window.setWindowTitle("Review recording — put.gd");
        activateWindow(&window, "waybar-token-123");
        PUTGD_TRY_COMPARE(server_->received.size(), 2);
        QCOMPARE(server_->received.at(0), QString("j/clients"));
        QCOMPARE(server_->received.at(1), QString("dispatch hl.dsp.focus({ window = \"address:0x1a2b\" })"));
        QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));
    }

    void focusesOwnWindowWithHyprlandMarkerToken()
    {
        QVERIFY(validActivationToken(hyprlandActivationToken()));
        QVERIFY(isHyprlandActivationToken(hyprlandActivationToken()));
        QVERIFY(!x11ActivationTime(hyprlandActivationToken()));
        const qint64 self = QCoreApplication::applicationPid();
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({clientEntry("0xbeef", self, "Review recording — put.gd")});
            return "ok";
        };
        QWidget window;
        window.setWindowTitle("Review recording — put.gd");
        activateWindow(&window, hyprlandActivationToken());
        PUTGD_TRY_COMPARE(server_->received.size(), 2);
        QCOMPARE(server_->received.at(0), QString("j/clients"));
        QCOMPARE(server_->received.at(1), QString("dispatch hl.dsp.focus({ window = \"address:0xbeef\" })"));
        QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));
    }

    void staysSilentWithoutUserToken()
    {
        const qint64 self = QCoreApplication::applicationPid();
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({clientEntry("0x1a2b", self, "Review recording — put.gd")});
            return "ok";
        };
        QWidget window;
        window.setWindowTitle("Review recording — put.gd");
        activateWindow(&window);
        activateWindow(&window, "");
        activateWindow(&window, "invalid token with space");
        PUTGD_COMPARE_STEADY(server_->received.size(), 0, 200);
    }

    void fallsBackToLegacyFocusWindow()
    {
        const qint64 self = QCoreApplication::applicationPid();
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({clientEntry("0xcafe", self, "Review recording — put.gd")});
            if (req.startsWith("dispatch hl.dsp.focus")) return "Invalid dispatcher";
            return "ok";
        };
        QWidget window;
        window.setWindowTitle("Review recording — put.gd");
        activateWindow(&window, "waybar-token");
        PUTGD_TRY_COMPARE(server_->received.size(), 3);
        QCOMPARE(server_->received.at(0), QString("j/clients"));
        QCOMPARE(server_->received.at(1), QString("dispatch hl.dsp.focus({ window = \"address:0xcafe\" })"));
        QCOMPARE(server_->received.at(2), QString("dispatch focuswindow address:0xcafe"));
    }

    void refusesOtherPidsUnmappedAmbiguousAndMalformedAddresses()
    {
        const qint64 self = QCoreApplication::applicationPid();
        const QList<QJsonArray> cases{
            // Only another process's window matches the title.
            {clientEntry("0x1111", self + 99999, "Review recording — put.gd")},
            // Unmapped window.
            {clientEntry("0x2222", self, "Review recording — put.gd", false)},
            // Ambiguous: two mapped windows of this process share the title.
            {clientEntry("0x3333", self, "Review recording — put.gd"),
             clientEntry("0x4444", self, "Review recording — put.gd")},
            // Malformed address that could inject Lua/dispatcher syntax.
            {clientEntry("0x5555\" }) ; exec evil", self, "Review recording — put.gd")},
        };
        QWidget window;
        window.setWindowTitle("Review recording — put.gd");
        for (const auto& clients : cases) {
            server_->received.clear();
            server_->respond = [clients](const QString& req) -> QByteArray {
                return req == "j/clients" ? clientsJson(clients) : QByteArray("ok");
            };
            activateWindow(&window, "waybar-token");
            PUTGD_TRY_COMPARE(server_->received.size(), 1);
            PUTGD_COMPARE_STEADY(server_->received.size(), 1, 150);
        }
    }

    void staysSilentOutsideHyprland()
    {
        resetEnv("GNOME");
        QWidget window;
        window.setWindowTitle("Review recording — put.gd");
        activateWindow(&window, "gnome-token");
        PUTGD_COMPARE_STEADY(server_->received.size(), 0, 200);
    }

    void windowDestroyedBeforeReplySendsNoDispatch()
    {
        const qint64 self = QCoreApplication::applicationPid();
        server_->holdReplies = true;
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({clientEntry("0xdead", self, "Review recording — put.gd")});
            return "ok";
        };
        auto window = std::make_unique<QWidget>();
        window->setWindowTitle("Review recording — put.gd");
        activateWindow(window.get(), "waybar-token");
        PUTGD_TRY_COMPARE(server_->received.size(), 1);
        window.reset();
        server_->releaseHeld();
        PUTGD_COMPARE_STEADY(server_->received.size(), 1, 200);
    }

    // #3828: focusing a floating prompt also brings it above covering floating windows.
    void raisesFloatingWindowToTopOnHyprland()
    {
        const qint64 self = QCoreApplication::applicationPid();
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({clientEntry("0xfeed", self, "Sensitive text found — put.gd", true, true)});
            return "ok";
        };
        QWidget window;
        window.setWindowTitle("Sensitive text found — put.gd");
        activateWindow(&window, "mako-token");
        PUTGD_TRY_COMPARE(server_->received.size(), 3);
        QCOMPARE(server_->received.at(0), QString("j/clients"));
        QCOMPARE(server_->received.at(1), QString("dispatch hl.dsp.focus({ window = \"address:0xfeed\" })"));
        QCOMPARE(server_->received.at(2), QString("dispatch hl.dsp.window.alter_zorder({ mode = \"top\", window = \"address:0xfeed\" })"));

        server_->received.clear();
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({clientEntry("0xf00d", self, "Sensitive text found — put.gd", true, true)});
            if (req.startsWith("dispatch hl.dsp.focus")) return "Invalid dispatcher";
            return "ok";
        };
        activateWindow(&window, "mako-token");
        PUTGD_TRY_COMPARE(server_->received.size(), 4);
        QCOMPARE(server_->received.at(2), QString("dispatch focuswindow address:0xf00d"));
        QCOMPARE(server_->received.at(3), QString("dispatch alterzorder top,address:0xf00d"));
    }

    // #3828: putgd-ui --edit-image clears XDG_CURRENT_DESKTOP after host::keep(); Hyprland activation still runs.
    void focusesOwnWindowWhenCurrentDesktopWasClearedAndKept()
    {
        const qint64 self = QCoreApplication::applicationPid();
        server_->respond = [self](const QString& req) -> QByteArray {
            if (req == "j/clients") return clientsJson({clientEntry("0xabcd", self, "Sensitive text found — put.gd", true, true)});
            return "ok";
        };
        host::keep("XDG_CURRENT_DESKTOP");
        qunsetenv("XDG_CURRENT_DESKTOP");
        QWidget window;
        window.setWindowTitle("Sensitive text found — put.gd");
        activateWindow(&window, "mako-token");
        PUTGD_TRY_COMPARE(server_->received.size(), 3);
        QCOMPARE(server_->received.at(1), QString("dispatch hl.dsp.focus({ window = \"address:0xabcd\" })"));
        QCOMPARE(server_->received.at(2), QString("dispatch hl.dsp.window.alter_zorder({ mode = \"top\", window = \"address:0xabcd\" })"));
    }
};

QTEST_MAIN(HyprlandActivationTest)
#include "test_hyprland_activation.moc"
