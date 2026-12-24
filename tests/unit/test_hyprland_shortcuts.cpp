// Hyprland shortcut recovery after config reload refusals (#3682):
// A stand-in Hyprland (Wayland global-shortcuts global + IPC sockets) that refuses
// eval hl.bind once, a few times, or permanently after configreloaded>>.
#include "platform/hyprland/HyprlandIpc.h"
#include "platform/hyprland/HyprlandShortcuts.h"
#include "fixtures/Waits.h"
#include "hyprland-global-shortcuts-v1-server-protocol.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <wayland-server.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using namespace putgd;
using namespace putgd::test;

namespace {
void destroyResource(wl_client*, wl_resource* resource) { wl_resource_destroy(resource); }

class FakeWaylandShortcuts {
public:
    FakeWaylandShortcuts() {
        display_ = wl_display_create();
        ready_ = wl_display_add_socket(display_, "hypr-shortcuts-test") == 0;
        wl_global_create(display_, &hyprland_global_shortcuts_manager_v1_interface, 1, this,
            [](wl_client* client, void*, uint32_t version, uint32_t id) {
                static const struct hyprland_global_shortcuts_manager_v1_interface calls = {
                    [](wl_client* client, wl_resource*, uint32_t shortcutId, const char*, const char*, const char*, const char*) {
                        static const struct hyprland_global_shortcut_v1_interface shortcutCalls = {destroyResource};
                        auto* res = wl_resource_create(client, &hyprland_global_shortcut_v1_interface, 1, shortcutId);
                        wl_resource_set_implementation(res, &shortcutCalls, nullptr, nullptr);
                    },
                    destroyResource
                };
                auto* res = wl_resource_create(client, &hyprland_global_shortcuts_manager_v1_interface, int(version), id);
                wl_resource_set_implementation(res, &calls, nullptr, nullptr);
            });
        thread_ = std::thread([this] {
            while (!stop_) {
                wl_event_loop_dispatch(wl_display_get_event_loop(display_), 10);
                wl_display_flush_clients(display_);
            }
        });
    }
    ~FakeWaylandShortcuts() {
        stop_ = true;
        thread_.join();
        wl_display_destroy_clients(display_);
        wl_display_destroy(display_);
    }
    bool ready() const { return ready_; }

private:
    wl_display* display_ = nullptr;
    bool ready_ = false;
    std::atomic_bool stop_{false};
    std::thread thread_;
};

int listenOn(const QByteArray& path) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.isEmpty() || size_t(path.size()) >= sizeof address.sun_path) { ::close(fd); return -1; }
    std::memcpy(address.sun_path, path.constData(), size_t(path.size()));
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 || ::listen(fd, 16) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

class FakeHyprland {
public:
    using BindHandler = std::function<QByteArray(const QString& action, const QString& keys, QJsonArray& binds)>;

    explicit FakeHyprland(const QString& directory) {
        request_ = listenOn(QFile::encodeName(directory + "/.socket.sock"));
        events_ = listenOn(QFile::encodeName(directory + "/.socket2.sock"));
        thread_ = std::thread([this] { run(); });
    }
    ~FakeHyprland() {
        stop_ = true;
        thread_.join();
        if (request_ >= 0) ::close(request_);
        if (events_ >= 0) ::close(events_);
        for (const int fd : subscribers_) ::close(fd);
    }
    bool ok() const { return request_ >= 0 && events_ >= 0; }

    void setBindHandler(BindHandler handler) {
        std::lock_guard lock(mutex_);
        bindHandler_ = std::move(handler);
    }
    void clearLog() {
        std::lock_guard lock(mutex_);
        log_.clear();
        bindTimesMs_.clear();
    }
    void externalReload() {
        std::lock_guard lock(mutex_);
        binds_ = base_;
        for (const int fd : std::as_const(subscribers_)) (void)::send(fd, "configreloaded>>\n", 17, MSG_NOSIGNAL);
    }
    int ownCount() {
        std::lock_guard lock(mutex_);
        int n = 0;
        for (const auto& value : std::as_const(binds_))
            if (HyprlandShortcuts::ownDescription(value.toObject()["description"].toString())) ++n;
        return n;
    }
    int ownCountFor(const QString& action) {
        std::lock_guard lock(mutex_);
        const QString expected = HyprlandShortcuts::description(action);
        int n = 0;
        for (const auto& value : std::as_const(binds_))
            if (value.toObject()["description"].toString() == expected) ++n;
        return n;
    }
    int countContaining(const QString& needle) {
        std::lock_guard lock(mutex_);
        int n = 0;
        for (const auto& req : std::as_const(log_))
            if (req.contains(needle)) ++n;
        return n;
    }
    int bindRequestCount() { return countContaining("eval hl.bind("); }
    QList<qint64> bindTimesMs() {
        std::lock_guard lock(mutex_);
        return bindTimesMs_;
    }

private:
    static qint64 nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    static QPair<int, QString> parseKeys(const QString& keys) {
        int modmask = 0;
        QString key;
        for (const auto& part : keys.split(" + ")) {
            if (part == "SUPER") modmask |= 64;
            else if (part == "CTRL") modmask |= 4;
            else if (part == "ALT") modmask |= 8;
            else if (part == "SHIFT") modmask |= 1;
            else key = part;
        }
        return {modmask, key};
    }

    QByteArray answer(const QByteArray& request) {
        std::lock_guard lock(mutex_);
        const QString text = QString::fromUtf8(request);
        log_.append(text);
        if (request == "j/binds") return QJsonDocument(binds_).toJson(QJsonDocument::Compact);
        if (request == "binds") return {};
        if (request == "reload") {
            binds_ = base_;
            for (const int fd : std::as_const(subscribers_)) (void)::send(fd, "configreloaded>>\n", 17, MSG_NOSIGNAL);
            return "ok";
        }
        if (request.startsWith("eval ")) {
            const QString lua = text.mid(5);
            if (lua.startsWith("hl.layer_rule(")) return "ok";
            static const QRegularExpression unbind(QStringLiteral("^hl\\.unbind\\(\"([^\"]*)\"\\)$"));
            if (const auto match = unbind.match(lua); match.hasMatch()) {
                const auto [modmask, key] = parseKeys(match.captured(1));
                QJsonArray kept;
                for (const auto& value : std::as_const(binds_)) {
                    const auto b = value.toObject();
                    if (!(b["modmask"].toInt() == modmask && b["key"].toString().compare(key, Qt::CaseInsensitive) == 0))
                        kept.append(b);
                }
                binds_ = kept;
                return "ok";
            }
            static const QRegularExpression bind(QStringLiteral("^hl\\.bind\\(\"([^\"]*)\", hl\\.dsp\\.global\\(\"putgd:([a-z]+)\"\\), \\{ description = \"([^\"]*)\" \\}\\)$"));
            if (const auto match = bind.match(lua); match.hasMatch()) {
                bindTimesMs_.append(nowMs());
                const QString keys = match.captured(1);
                const QString action = match.captured(2);
                const QString desc = match.captured(3);
                if (bindHandler_) {
                    const QByteArray overrideReply = bindHandler_(action, keys, binds_);
                    if (!overrideReply.isEmpty()) return overrideReply;
                }
                const auto [modmask, key] = parseKeys(keys);
                binds_.append(QJsonObject{{"modmask", modmask}, {"key", key}, {"keycode", 0}, {"submap", ""},
                    {"mouse", false}, {"catch_all", false}, {"description", desc}, {"dispatcher", "__lua"}, {"arg", "901"}});
                return "ok";
            }
            return "error: unexpected eval";
        }
        return "unknown request";
    }

    void run() {
        while (!stop_) {
            pollfd fds[2]{{request_, POLLIN, 0}, {events_, POLLIN, 0}};
            if (::poll(fds, 2, 20) <= 0) continue;
            if (fds[1].revents & POLLIN) {
                const int fd = ::accept4(events_, nullptr, nullptr, SOCK_CLOEXEC);
                std::lock_guard lock(mutex_);
                if (fd >= 0) subscribers_.append(fd);
            }
            if (fds[0].revents & POLLIN) {
                const int fd = ::accept4(request_, nullptr, nullptr, SOCK_CLOEXEC);
                if (fd < 0) continue;
                QByteArray in;
                char buffer[4096];
                for (;;) {
                    pollfd p{fd, POLLIN, 0};
                    if (::poll(&p, 1, 1000) <= 0) break;
                    const auto n = ::recv(fd, buffer, sizeof buffer, 0);
                    if (n <= 0) break;
                    in.append(buffer, n);
                }
                const QByteArray out = answer(in);
                qsizetype sent = 0;
                while (sent < out.size()) {
                    const auto n = ::send(fd, out.constData() + sent, size_t(out.size() - sent), MSG_NOSIGNAL);
                    if (n <= 0) break;
                    sent += n;
                }
                ::close(fd);
            }
        }
    }

    QJsonArray base_, binds_;
    QStringList log_;
    QList<qint64> bindTimesMs_;
    QList<int> subscribers_;
    BindHandler bindHandler_;
    int request_ = -1, events_ = -1;
    std::thread thread_;
    std::atomic_bool stop_{false};
    std::mutex mutex_;
};

struct Harness {
    QTemporaryDir runtime{"/tmp/pghs-XXXXXX"};
    QByteArray prevRuntime, prevSignature, prevWayland;
    bool hadRuntime = false, hadSignature = false, hadWayland = false;
    std::unique_ptr<FakeWaylandShortcuts> wayland;
    std::unique_ptr<FakeHyprland> hyprland;
    std::unique_ptr<HyprlandIpc> ipc;
    std::unique_ptr<HyprlandShortcuts> shortcuts;

    bool start() {
        if (!runtime.isValid()) return false;
        if (!QDir().mkpath(runtime.filePath("hypr/test"))) return false;
        hadRuntime = qEnvironmentVariableIsSet("XDG_RUNTIME_DIR");
        hadSignature = qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE");
        hadWayland = qEnvironmentVariableIsSet("WAYLAND_DISPLAY");
        prevRuntime = qgetenv("XDG_RUNTIME_DIR");
        prevSignature = qgetenv("HYPRLAND_INSTANCE_SIGNATURE");
        prevWayland = qgetenv("WAYLAND_DISPLAY");
        qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
        qputenv("HYPRLAND_INSTANCE_SIGNATURE", "test");
        qputenv("WAYLAND_DISPLAY", "hypr-shortcuts-test");
        wayland = std::make_unique<FakeWaylandShortcuts>();
        if (!wayland->ready()) return false;
        hyprland = std::make_unique<FakeHyprland>(runtime.filePath("hypr/test"));
        if (!hyprland->ok()) return false;
        ipc = std::make_unique<HyprlandIpc>();
        shortcuts = std::make_unique<HyprlandShortcuts>(ipc.get());
        return true;
    }
    ~Harness() {
        shortcuts.reset();
        ipc.reset();
        hyprland.reset();
        wayland.reset();
        auto restore = [](const char* name, bool had, const QByteArray& value) {
            if (had) qputenv(name, value); else qunsetenv(name);
        };
        restore("XDG_RUNTIME_DIR", hadRuntime, prevRuntime);
        restore("HYPRLAND_INSTANCE_SIGNATURE", hadSignature, prevSignature);
        restore("WAYLAND_DISPLAY", hadWayland, prevWayland);
    }
};
} // namespace

class HyprlandShortcutsTest final : public QObject {
    Q_OBJECT

private slots:
    void recoversAfterRefusedEvalOnConfigReload() {
        Harness h;
        QVERIFY(h.start());
        PUTGD_TRY_VERIFY(h.ipc->listening() && h.shortcuts->available());

        h.shortcuts->bind({{"region", "Ctrl+Shift+1"}, {"window", "Ctrl+Shift+2"}, {"desktop", "Ctrl+Shift+3"}});
        PUTGD_TRY_COMPARE(h.hyprland->ownCount(), 3);
        PUTGD_TRY_VERIFY(h.shortcuts->status()["region"].toObject()["bound"].toBool());

        // Stand-in Hyprland refuses eval four times after reload (whole first apply + first bind of retry 1).
        h.hyprland->setBindHandler([refusals = 4](const QString&, const QString&, QJsonArray&) mutable -> QByteArray {
            if (refusals > 0) { --refusals; return "error: reloading"; }
            return {};
        });
        h.hyprland->externalReload();
        QCOMPARE(h.hyprland->ownCount(), 0);

        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.hyprland->ownCount(), 3, 6000);
        PUTGD_TRY_VERIFY(h.shortcuts->available());
        for (const QString& action : {QStringLiteral("region"), QStringLiteral("window"), QStringLiteral("desktop")}) {
            QCOMPARE(h.hyprland->ownCountFor(action), 1);
            PUTGD_TRY_COMPARE(h.shortcuts->status()[action].toObject()["state"].toString(), QStringLiteral("bound"));
            QVERIFY(h.shortcuts->status()[action].toObject()["bound"].toBool());
        }

        // A transient refusal whose text mentions "lua" (hitting evalError_) also recovers cleanly.
        h.hyprland->setBindHandler([luaRefusals = 2](const QString&, const QString&, QJsonArray&) mutable -> QByteArray {
            if (luaRefusals > 0) { --luaRefusals; return "error: lua state reloading"; }
            return {};
        });
        h.hyprland->externalReload();
        QCOMPARE(h.hyprland->ownCount(), 0);

        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.hyprland->ownCount(), 3, 6000);
        PUTGD_TRY_VERIFY(h.shortcuts->available());
        QVERIFY(h.shortcuts->error().isEmpty());
        for (const QString& action : {QStringLiteral("region"), QStringLiteral("window"), QStringLiteral("desktop")}) {
            QCOMPARE(h.hyprland->ownCountFor(action), 1);
            PUTGD_TRY_VERIFY(h.shortcuts->status()[action].toObject()["bound"].toBool());
        }
    }

    void partialRefusalRetriesOnlyMissingAndNeverBindsTwice() {
        Harness h;
        QVERIFY(h.start());
        PUTGD_TRY_VERIFY(h.ipc->listening() && h.shortcuts->available());

        h.shortcuts->bind({{"region", "Ctrl+Shift+1"}, {"window", "Ctrl+Shift+2"}, {"desktop", "Ctrl+Shift+3"}});
        PUTGD_TRY_COMPARE(h.hyprland->ownCount(), 3);
        h.hyprland->clearLog();

        h.hyprland->setBindHandler([regionRefusals = 2](const QString& action, const QString&, QJsonArray&) mutable -> QByteArray {
            if (action == "region" && regionRefusals > 0) { --regionRefusals; return "error: busy"; }
            return {};
        });
        h.hyprland->externalReload();
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.hyprland->ownCount(), 3, 6000);

        QCOMPARE(h.hyprland->ownCountFor("desktop"), 1);
        QCOMPARE(h.hyprland->ownCountFor("region"), 1);
        QCOMPARE(h.hyprland->ownCountFor("window"), 1);
        // desktop and window succeeded on the first pass and must not be bound a second time on retry.
        QCOMPARE(h.hyprland->countContaining("putgd:desktop"), 1);
        QCOMPARE(h.hyprland->countContaining("putgd:window"), 1);
        QCOMPARE(h.hyprland->countContaining("putgd:region"), 3);
    }

    void retryRespectsUserBindAddedBeforeRetry() {
        Harness h;
        QVERIFY(h.start());
        PUTGD_TRY_VERIFY(h.ipc->listening() && h.shortcuts->available());

        h.shortcuts->bind({{"region", "Ctrl+Shift+1"}, {"window", "Ctrl+Shift+2"}});
        PUTGD_TRY_COMPARE(h.hyprland->ownCount(), 2);
        h.hyprland->clearLog();

        h.hyprland->setBindHandler([refusedOnce = false](const QString& action, const QString&, QJsonArray& binds) mutable -> QByteArray {
            if (action == "region" && !refusedOnce) {
                refusedOnce = true;
                // Before the retry reads j/binds, the user's own config/bind claims Ctrl+Shift+1.
                binds.append(QJsonObject{{"modmask", 5}, {"key", "1"}, {"keycode", 0}, {"submap", ""},
                    {"mouse", false}, {"catch_all", false}, {"description", "User's own"}, {"dispatcher", "exec"}, {"arg", "app"}});
                return "error: busy";
            }
            return {};
        });
        h.hyprland->externalReload();

        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.shortcuts->status()["region"].toObject()["state"].toString(), QStringLiteral("shortcut_conflict"), 6000);
        QVERIFY(h.shortcuts->status()["region"].toObject()["error"].toString().contains("User's own"));
        QVERIFY(!h.shortcuts->status()["region"].toObject()["bound"].toBool());
        QCOMPARE(h.hyprland->ownCountFor("region"), 0);
        QCOMPARE(h.hyprland->ownCountFor("window"), 1);
        // The retry saw the user's bind in j/binds and never tried to bind region again.
        PUTGD_COMPARE_STEADY(h.hyprland->countContaining("putgd:region"), 1, 600);
    }

    void permanentRefusalGivesUpWithExistingMessageAndGrowingPauses() {
        Harness h;
        QVERIFY(h.start());
        PUTGD_TRY_VERIFY(h.ipc->listening() && h.shortcuts->available());

        h.shortcuts->bind({{"region", "Ctrl+Shift+1"}});
        PUTGD_TRY_COMPARE(h.hyprland->ownCount(), 1);
        h.hyprland->clearLog();

        h.hyprland->setBindHandler([](const QString&, const QString&, QJsonArray&) -> QByteArray {
            return "error: busy";
        });
        h.hyprland->externalReload();

        // Initial apply + 5 retries = 6 total attempts over ~6.5 s, then stops.
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.hyprland->bindRequestCount(), 6, 12000);
        PUTGD_COMPARE_STEADY(h.hyprland->bindRequestCount(), 6, 800);

        const auto times = h.hyprland->bindTimesMs();
        QCOMPARE(times.size(), 6);
        const qint64 firstPause = times[1] - times[0];
        const qint64 lastPause = times[5] - times[4];
        const qint64 totalSpan = times[5] - times[0];
        QVERIFY2(lastPause > firstPause && lastPause >= 2500 && totalSpan >= 5500,
            qPrintable(QString("expected growing pauses, got first=%1 ms last=%2 ms total=%3 ms").arg(firstPause).arg(lastPause).arg(totalSpan)));

        const auto entry = h.shortcuts->status()["region"].toObject();
        QCOMPARE(entry["state"].toString(), QStringLiteral("shortcut_unavailable"));
        QVERIFY(entry["error"].toString().contains("Hyprland refused the bind: error: busy"));

        // A later reload when Hyprland accepts again resets the retry budget and restores the key.
        h.hyprland->setBindHandler({});
        h.hyprland->externalReload();
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.hyprland->ownCount(), 1, 5000);
        PUTGD_TRY_COMPARE(h.shortcuts->status()["region"].toObject()["state"].toString(), QStringLiteral("bound"));
    }

    void permanentLegacyParserGivesUpWithExistingMessage() {
        Harness h;
        QVERIFY(h.start());
        PUTGD_TRY_VERIFY(h.ipc->listening() && h.shortcuts->available());

        h.hyprland->setBindHandler([](const QString&, const QString&, QJsonArray&) -> QByteArray {
            return "error: legacy config cannot eval";
        });
        h.shortcuts->bind({{"region", "Ctrl+Shift+1"}});

        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.hyprland->bindRequestCount(), 6, 12000);
        PUTGD_COMPARE_STEADY(h.hyprland->bindRequestCount(), 6, 800);
        QVERIFY(!h.shortcuts->available());
        QVERIFY(h.shortcuts->error().contains("legacy hyprland.conf parser"));
        QVERIFY(h.shortcuts->error().contains("error: legacy config cannot eval"));
    }

    void disabledHotkeysStayOffAfterReload() {
        Harness h;
        QVERIFY(h.start());
        PUTGD_TRY_VERIFY(h.ipc->listening() && h.shortcuts->available());

        h.shortcuts->bind({{"region", "Ctrl+Shift+1"}, {"window", "Ctrl+Shift+2"}});
        PUTGD_TRY_COMPARE(h.hyprland->ownCount(), 2);

        h.shortcuts->bind({{"region", ""}, {"window", ""}});
        PUTGD_TRY_COMPARE(h.hyprland->ownCount(), 0);
        h.hyprland->clearLog();

        h.hyprland->setBindHandler([](const QString&, const QString&, QJsonArray&) -> QByteArray {
            return "error: should never be called";
        });
        h.hyprland->externalReload();
        PUTGD_COMPARE_STEADY(h.hyprland->bindRequestCount(), 0, 700);
        QCOMPARE(h.hyprland->ownCount(), 0);
    }

    void missingBindInReadBackRetriesAndRecovers() {
        Harness h;
        QVERIFY(h.start());
        PUTGD_TRY_VERIFY(h.ipc->listening() && h.shortcuts->available());

        h.shortcuts->bind({{"region", "Ctrl+Shift+1"}, {"window", "Ctrl+Shift+2"}});
        PUTGD_TRY_COMPARE(h.hyprland->ownCount(), 2);

        // Simulate eval answering "ok" right as a reload clears runtime binds, so readBack sees them missing.
        h.hyprland->setBindHandler([dropped = 2](const QString&, const QString&, QJsonArray&) mutable -> QByteArray {
            if (dropped > 0) { --dropped; return "ok"; }
            return {};
        });
        h.hyprland->externalReload();
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(h.hyprland->ownCount(), 2, 6000);
        QCOMPARE(h.hyprland->ownCountFor("region"), 1);
        QCOMPARE(h.hyprland->ownCountFor("window"), 1);
    }
};

QTEST_GUILESS_MAIN(HyprlandShortcutsTest)
#include "test_hyprland_shortcuts.moc"
