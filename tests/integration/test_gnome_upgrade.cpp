#include "platform/gnome/GnomeAdapter.h"
#include "platform/gnome/GnomeProtocol.h"
#include "platform/gnome/GnomeExtensionSetup.h"
#include "putgd/strings/platform.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QTemporaryDir>
#include <QFile>
#include "fixtures/Waits.h"

using namespace putgd;

// Runs on an isolated bus without activation. A successful acquisition reaches
// the selector, which returns Escape instead of reading the screen.
class Shell final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.putgd.Gnome50")
public:
    QJsonObject hello, preview, acquisition, bindings;
    QString prepared;
    static QString json(const QJsonObject& value) {
        return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
    }
public slots:
    QString Hello() { return json(hello); }
    QString SetUiProcess(uint) { return "{}"; }
    QString Bind(const QString& request) {
        bindings = QJsonDocument::fromJson(request.toUtf8()).object();
        QJsonObject result;
        for (const auto& key : bindings.keys()) {
            if (key == "copyimage" && hello["extensionVersion"].toInt() < 26) continue;
            result[key] = QJsonObject{{"bound", !bindings[key].toObject()["accelerator"].toString().isEmpty()}};
        }
        return json({{"bindings", result}});
    }
    QString Prepare(const QString& id, const QString& action) {
        prepared = action;
        return json({{"requestId", id}, {"version", 1}});
    }
    QString Preview(const QString&, const QString& options) {
        preview = QJsonDocument::fromJson(options.toUtf8()).object();
        return "{}";
    }
    QString Acquire(const QString&, const QString& options) {
        acquisition = QJsonDocument::fromJson(options.toUtf8()).object();
        return json({{"error", QJsonObject{{"code", "cancelled"}}}});
    }
    QString Release(const QString&) { return "{}"; }
};

class Extensions final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.gnome.Shell.Extensions")
    Q_PROPERTY(QString ShellVersion READ version)
public:
    QString version() const { return "50.1"; }
public slots:
    QVariantMap GetExtensionInfo(const QString&) { return {{"version", 25}, {"state", 1}}; }
};

class UpgradeTest final : public QObject {
    Q_OBJECT
    Shell shell;
    Extensions extensions;
    QTemporaryDir data;
private slots:
    void initTestCase() {
        qputenv("XDG_CURRENT_DESKTOP", "GNOME");
        qputenv("XDG_SESSION_TYPE", "wayland");
        qputenv("WAYLAND_DISPLAY", "wayland-test");
        qputenv("QT_QPA_PLATFORM", "wayland");
        // A private system extension and no real settings writer. A connected
        // helper plus staged files suffices to report the pending update.
        QVERIFY(data.isValid());
        qputenv("XDG_DATA_HOME", data.filePath("user").toUtf8());
        qputenv("XDG_DATA_DIRS", data.path().toUtf8());
        qputenv("PATH", data.path().toUtf8());
        const auto path = data.filePath("gnome-shell/extensions/putgd@put.gd");
        QVERIFY(QDir().mkpath(path));
        QFile metadata(path + "/metadata.json");
        QVERIFY(metadata.open(QIODevice::WriteOnly));
        metadata.write(Shell::json({{"version", gnome::extensionVersion}}).toUtf8());
        metadata.close();
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerObject("/org/gnome/Shell", &extensions,
                                   QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllProperties));
        QVERIFY(bus.registerService("org.gnome.Shell"));
        QVERIFY(bus.registerObject("/org/gnome/Shell/Extensions/Putgd", &shell, QDBusConnection::ExportAllSlots));
    }

    void capture_data() {
        QTest::addColumn<int>("loaded");
        QTest::addColumn<int>("capture");
        QTest::addColumn<int>("preview");
        QTest::addColumn<QString>("failure");
        QTest::newRow("stable") << 25 << 2 << 1 << QString{};
        QTest::newRow("current") << gnome::extensionVersion << 2 << 1 << QString{};
        QTest::newRow("older selector") << 24 << 2 << 1 << QString("helper_outdated");
        QTest::newRow("no preview") << 25 << 2 << 0 << QString("helper_outdated");
        QTest::newRow("unknown preview") << gnome::extensionVersion << 2 << 2 << QString("helper_incompatible");
        QTest::newRow("unknown capture") << gnome::extensionVersion << 3 << 1 << QString("helper_incompatible");
        QTest::newRow("legacy capture") << 25 << 1 << 1 << QString("helper_outdated");
    }
    void capture() {
        QFETCH(int, loaded);
        QFETCH(int, capture);
        QFETCH(int, preview);
        QFETCH(QString, failure);
        shell.hello = {{"version", 1}, {"shellMajor", 50}, {"extensionVersion", loaded},
                       {"captureVersion", capture}, {"recordingVersion", 3}, {"uiProcessVersion", 1}};
        if (preview) shell.hello["previewVersion"] = preview;
        GnomeAdapter adapter;
        QSignalSpy notices(&adapter, &GnomeAdapter::setupNotice);
        PUTGD_TRY_VERIFY(adapter.capabilities()["helper"].toObject()["available"].toBool());
        PUTGD_TRY_COMPARE(adapter.desktopSetup()["state"].toString(),
                     loaded < gnome::extensionVersion ? QString("login_required") : QString("ready"));
        if (loaded < gnome::extensionVersion)
            QCOMPARE(adapter.desktopSetup()["code"].toString(), QString("gnome_extension_updated"));
        adapter.bindShortcuts({{"region", "Ctrl+Shift+R"}, {"copyimage", "Ctrl+Shift+I"}});
        auto bindings = [&] { return adapter.capabilities()["shortcuts"].toObject()["bindings"].toObject(); };
        PUTGD_TRY_VERIFY(bindings()["region"].toObject()["bound"].toBool());
        QCOMPARE(bindings()["copyimage"].toObject()["bound"].toBool(), loaded >= 26);
        if (loaded < 26) {
            QCOMPARE(bindings()["copyimage"].toObject()["error"].toString(), QString("helper_outdated"));
            QVERIFY(shell.bindings["copyimage"].toObject()["accelerator"].toString().isEmpty());
        }
        const auto capabilities = adapter.capabilities()["capture"].toObject();
        QVERIFY(capabilities["window"].toObject()["available"].toBool());
        QVERIFY(capabilities["desktop"].toObject()["available"].toBool());
        QCOMPARE(capabilities["monitor"].toObject()["available"].toBool(), capture == 2);
        if (capture != 2) {
            const auto monitorError = capabilities["monitor"].toObject()["error"].toObject();
            QCOMPARE(monitorError["code"].toString(), failure);
            if (failure == "helper_outdated") {
                QVERIFY(monitorError["details"].toObject()["loginRequired"].toBool());
                QVERIFY(monitorError["message"].toString().startsWith(strings::platform::gnome_extension_setup::the_put_gd_gnome_shell()));
                QVERIFY(monitorError["message"].toString().contains(strings::platform::gnome_adapter::update_for_monitor_capture()));
            }
        }
        QVERIFY(adapter.selectsRegions());
        QVERIFY(adapter.clickCapability()["available"].toBool());
        const QJsonObject appearance{{"tokens", QJsonObject{{"accent", "#102030"}}}};
        adapter.setCaptureAppearance(appearance);
        adapter.setCaptureOutcome("synthetic");
        for (bool frozen : {false, true}) {
            adapter.setRegionScreenshotFirst(frozen);
            for (const auto& action : QStringList{"region", "text", "copyimage"}) {
                shell.prepared.clear();
                shell.preview = shell.acquisition = {};
                const auto advertised = capabilities[action].toObject();
                QCOMPARE(advertised["available"].toBool(), failure.isEmpty());
                Error result;
                adapter.acquire(action, {}, [&](PayloadResult value) { result = value.error; });
                PUTGD_TRY_VERIFY(!result.code.isEmpty());
                if (!failure.isEmpty()) {
                    QCOMPARE(result.code, failure);
                    QCOMPARE(result.toJson(), advertised["error"].toObject());
                    QCOMPARE(result.details["loaded"].toInt(), loaded);
                    QCOMPARE(result.details["packaged"].toInt(), gnome::extensionVersion);
                    if (failure == "helper_outdated") {
                        QVERIFY(result.details["loginRequired"].toBool());
                        QVERIFY(result.message.startsWith(strings::platform::gnome_extension_setup::the_put_gd_gnome_shell()));
                    } else {
                        QVERIFY(!result.details.contains("loginRequired"));
                    }
                    QVERIFY(shell.prepared.isEmpty());
                    QVERIFY(shell.preview.isEmpty() && shell.acquisition.isEmpty());
                    continue;
                }
                QCOMPARE(result.code, QString("cancelled"));
                QCOMPARE(shell.prepared, QString("region"));
                QCOMPARE(shell.preview.isEmpty(), frozen);
                QCOMPARE(shell.acquisition["regionMode"].toString(), frozen ? QString("screenshot_first") : QString{});
                const auto options = frozen ? shell.acquisition : shell.preview;
                QCOMPARE(options["appearance"].toObject(), appearance);
                QCOMPARE(options["outcome"].toString(), QString("synthetic"));
            }
        }
        QVERIFY(notices.isEmpty());
    }
    void incompatibleRecordingProtocol() {
        shell.hello = {{"version", 1}, {"shellMajor", 50}, {"extensionVersion", 25},
                       {"captureVersion", 2}, {"previewVersion", 1}, {"recordingVersion", 4}};
        GnomeAdapter adapter;
        PUTGD_TRY_VERIFY(adapter.capabilities()["helper"].toObject()["available"].toBool());
        QVERIFY(adapter.capabilities()["capture"].toObject()["region"].toObject()["available"].toBool());
        PUTGD_TRY_COMPARE(adapter.desktopSetup()["code"].toString(), QString("gnome_extension_updated"));
        adapter.setUiProcess(123);
        const auto window = adapter.capabilities()["capture"].toObject()["window"].toObject();
        QVERIFY(!window["available"].toBool());
        adapter.acquire("window", {}, [&](PayloadResult result) {
            QCOMPARE(result.error.toJson(), window["error"].toObject());
            QCOMPARE(result.error.code, QString("helper_outdated"));
        });
        QVERIFY(!adapter.selectsRegions());
        QVERIFY(!adapter.scrollShell()->selectsRegions());
        QVERIFY(!adapter.clickCapability()["available"].toBool());
        Error result;
        adapter.listWindows([&](Error error, QJsonObject) { result = error; });
        QCOMPARE(result.code, QString("helper_outdated"));
        QCOMPARE(result.toJson(), adapter.windowListError().toJson());
        adapter.selectRegion([&](Error error, QJsonObject) { result = error; });
        QCOMPARE(result.toJson(), adapter.regionError().toJson());
    }
    void outdatedWithoutLoginRequired() {
        const auto savedDirs = qgetenv("XDG_DATA_DIRS");
        const auto restoreDirs = qScopeGuard([&] { qputenv("XDG_DATA_DIRS", savedDirs); });
        qputenv("XDG_DATA_DIRS", data.filePath("empty").toUtf8());
        shell.hello = {{"version", 1}, {"shellMajor", 50}, {"extensionVersion", 25},
                       {"captureVersion", 1}, {"previewVersion", 1}, {"recordingVersion", 3}, {"uiProcessVersion", 1}};
        GnomeAdapter adapter;
        PUTGD_TRY_VERIFY(adapter.capabilities()["helper"].toObject()["available"].toBool());
        PUTGD_TRY_VERIFY(adapter.desktopSetup()["state"].toString() != QString("checking"));
        QVERIFY(adapter.desktopSetup()["state"].toString() != QString("login_required"));
        const auto monitorError = adapter.capabilities()["capture"].toObject()["monitor"].toObject()["error"].toObject();
        QCOMPARE(monitorError["code"].toString(), QString("helper_outdated"));
        QVERIFY(!monitorError["details"].toObject().contains("loginRequired"));
    }
    void setupRecovery() {
        const gnome::SetupStatus login{"login_required", "gnome_login_required", "first login", {}};
        QCOMPARE(gnome::reportedSetup(login, false, 0, 28).code, login.code);
        QCOMPARE(gnome::reportedSetup(login, true, 25, 28).code, QString("gnome_extension_updated"));
        QCOMPARE(gnome::reportedSetup(login, true, 28, 28).state, QString("ready"));
        for (const auto& state : QStringList{"install_failed", "disabled_by_user", "system_copy_outdated", "checking"}) {
            const gnome::SetupStatus status{state, state == "checking" ? QString{} : state, "setup guidance", {}};
            QCOMPARE(gnome::reportedSetup(status, true, 25, 28).toJson(), status.toJson());
        }
    }
    // Every Shell major metadata.json declares is set up; any other is refused. After an update
    // that adds this GNOME, the Shell still holds the OUT_OF_DATE it decided at login: a copy on
    // disk that lists this Shell needs a login, one that doesn't is a failure.
    void setupShellVersions_data() {
        QTest::addColumn<QString>("shell");
        QTest::addColumn<int>("state");
        QTest::addColumn<QJsonArray>("declared");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<int>("loadingFor");
        QTest::addColumn<QString>("error");
        QTest::newRow("50 active") << QString("50.6") << 1 << QJsonArray{"50", "51"} << QString("ready") << 0 << QString();
        QTest::newRow("51 active") << QString("51.2") << 1 << QJsonArray{"50", "51"} << QString("ready") << 0 << QString();
        QTest::newRow("51 after update") << QString("51.2") << 4 << QJsonArray{"50", "51"} << QString("login_required") << 0 << QString();
        QTest::newRow("51 old copy") << QString("51.2") << 4 << QJsonArray{"50"} << QString("extension_error") << 0 << QString();
        QTest::newRow("51 not loaded yet") << QString("51.2") << -1 << QJsonArray{"50", "51"} << QString("login_required") << 0 << QString();
        QTest::newRow("51 not loaded, old copy") << QString("51.2") << -1 << QJsonArray{"50"} << QString("extension_error") << 0 << QString();
        QTest::newRow("49") << QString("49.3") << 1 << QJsonArray{"49"} << QString("unsupported_shell") << 0 << QString();
        QTest::newRow("unknown future") << QString("99.0") << 1 << QJsonArray{"99"} << QString("unsupported_shell") << 0 << QString();
        QTest::newRow("active after loading") << QString("50.6") << 1 << QJsonArray{"50", "51"} << QString("ready") << 5 << QString();
        QTest::newRow("fails after loading") << QString("50.6") << 3 << QJsonArray{"50", "51"} << QString("extension_error") << 5 << QString("SyntaxError");
    }
    void setupShellVersions() {
        QFETCH(QString, shell);
        QFETCH(int, state);
        QFETCH(QJsonArray, declared);
        QFETCH(QString, expected);
        QFETCH(int, loadingFor);
        QFETCH(QString, error);
        QTemporaryDir system;
        QVERIFY(system.isValid());
        const auto path = system.filePath("gnome-shell/extensions/putgd@put.gd");
        QVERIFY(QDir().mkpath(path));
        QFile metadata(path + "/metadata.json");
        QVERIFY(metadata.open(QIODevice::WriteOnly));
        metadata.write(Shell::json({{"version", gnome::extensionVersion}, {"shell-version", declared}}).toUtf8());
        metadata.close();
        gnome::SetupInputs in;
        in.dataHome = system.filePath("user");
        in.dataDirs = {system.path()};
        in.packagedVersion = gnome::extensionVersion;
        in.settingsConfirmed = true;
        // state -1: the Shell doesn't know the extension yet (installed after this login).
        // loadingFor: how many looks find it still loading, which the Shell calls an error without a text (#2879).
        in.shell = [&] {
            QJsonObject extension{{"version", gnome::extensionVersion}, {"state", state}, {"error", error}};
            if (loadingFor-- > 0) extension = {{"version", gnome::extensionVersion}, {"state", 3}, {"error", ""}};
            return gnome::ShellFacts{shell, state < 0 ? QJsonObject{} : extension};
        };
        in.gsettings = [](const QProcessEnvironment&, const QStringList& args) {
            const auto key = args.value(2);
            const QString reply = key == "enabled-extensions" ? "['putgd@put.gd']"
                                  : key == "disable-user-extensions" ? "false" : "@as []";
            return gnome::ProcessResult{true, 0, reply + "\n", {}};
        };
        const auto result = gnome::runExtensionSetup(in);
        QCOMPARE(result.state, expected);
        QVERIFY(result.message.contains(error));
        QCOMPARE(gnome::supportedShellMajor(shell.split('.').first().toInt()), expected != "unsupported_shell");
    }
    void bannerDismissCapabilityAndOwnNotificationIds() {
        // Older extension (no bannerDismissVersion): hidesOwnBanners is false and ownNotificationIds is not sent.
        shell.hello = {{"version", 1}, {"shellMajor", 50}, {"extensionVersion", 31},
                       {"captureVersion", 2}, {"previewVersion", 1}, {"recordingVersion", 3}, {"uiProcessVersion", 1}};
        {
            GnomeAdapter adapter;
            adapter.setOwnNotificationIdsProvider([] { return QList<uint>{42u, 99u}; });
            PUTGD_TRY_VERIFY(adapter.capabilities()["helper"].toObject()["available"].toBool());
            // Let the background setup probe finish before ~GnomeAdapter() joins its worker thread:
            // that probe calls org.gnome.Shell on this process's main thread.
            PUTGD_TRY_COMPARE(adapter.desktopSetup()["state"].toString(), QString("login_required"));
            QVERIFY(!adapter.hidesOwnBanners());
            QCOMPARE(adapter.capabilities()["helper"].toObject()["bannerDismissVersion"].toInt(), 0);
            shell.preview = shell.acquisition = {};
            Error err;
            adapter.acquire("region", {}, [&](PayloadResult r) { err = r.error; });
            PUTGD_TRY_COMPARE(err.code, QString("cancelled"));
            QVERIFY(!shell.preview.contains("ownNotificationIds"));
            QVERIFY(!shell.acquisition.contains("ownNotificationIds"));
        }

        // Current extension (bannerDismissVersion: 1): hidesOwnBanners is true and ownNotificationIds is forwarded
        // for screen captures (region/desktop) but not for window captures.
        shell.hello["extensionVersion"] = gnome::extensionVersion;
        shell.hello["bannerDismissVersion"] = 1;
        {
            GnomeAdapter adapter;
            adapter.setOwnNotificationIdsProvider([] { return QList<uint>{42u, 99u}; });
            PUTGD_TRY_VERIFY(adapter.capabilities()["helper"].toObject()["available"].toBool());
            PUTGD_TRY_COMPARE(adapter.desktopSetup()["state"].toString(), QString("ready"));
            QVERIFY(adapter.hidesOwnBanners());
            QCOMPARE(adapter.capabilities()["helper"].toObject()["bannerDismissVersion"].toInt(), 1);
            shell.preview = shell.acquisition = {};
            Error err;
            adapter.acquire("region", {}, [&](PayloadResult r) { err = r.error; });
            PUTGD_TRY_COMPARE(err.code, QString("cancelled"));
            QCOMPARE(shell.preview["ownNotificationIds"].toArray(), (QJsonArray{42, 99}));
            QCOMPARE(shell.acquisition["ownNotificationIds"].toArray(), (QJsonArray{42, 99}));

            shell.acquisition = {};
            err = {};
            adapter.acquire("desktop", {}, [&](PayloadResult r) { err = r.error; });
            PUTGD_TRY_COMPARE(err.code, QString("cancelled"));
            QCOMPARE(shell.acquisition["ownNotificationIds"].toArray(), (QJsonArray{42, 99}));

            shell.acquisition = {};
            err = {};
            adapter.acquire("window", {}, [&](PayloadResult r) { err = r.error; });
            PUTGD_TRY_COMPARE(err.code, QString("cancelled"));
            QVERIFY(!shell.acquisition.contains("ownNotificationIds"));
        }
    }
    void missing() {
        QVERIFY(QDBusConnection::sessionBus().unregisterService("org.gnome.Shell"));
        GnomeAdapter adapter;
        const auto region = adapter.capabilities()["capture"].toObject()["region"].toObject();
        QVERIFY(!region["available"].toBool());
        Error result;
        adapter.acquire("region", {}, [&](PayloadResult value) { result = value.error; });
        QCOMPARE(result.code, QString("helper_unavailable"));
        QCOMPARE(result.toJson(), region["error"].toObject());
    }
};
QTEST_GUILESS_MAIN(UpgradeTest)
#include "test_gnome_upgrade.moc"
