// Imgur: the production provider and putgd-imgur-worker against a scripted browser
// (tests/fixtures/imgur_browser.py) that speaks the DevTools pipe as Chromium and WebDriver BiDi
// as Firefox, and plays imgur.com's upload page. Synthetic images only; nothing reaches Imgur.
#include "fixtures/Waits.h"
#include "storage/imgur/ImgurProvider.h"
#include "app/LocalServer.h"
#include <QJsonDocument>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QTest>
#include <QUuid>
#include <csignal>
using namespace putgd;
namespace {
QByteArray png() { return QByteArray("\x89PNG\r\n\x1a\n", 8) + QUuid::createUuid().toByteArray(); }
}
class ImgurIntegration final : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QProcess host_;
    QString base_;
    ImgurProvider provider_;
    QString state() const { return dir_.filePath("state"); }
    QString browser(const QString& name) const { return dir_.filePath("bin/" + name); }
    Destination destination(const QString& name) const {
        QJsonObject s{{"account", "anonymous"}, {"browser", "auto"}, {"browserPath", browser(name)}, {"uploadUrl", base_ + "/upload"}, {"requestTimeoutMs", 60000}};
        return {imgur::providerId, "imgur-fixture", "revision-one", s, {{"mode", "session"}, {"reference", QJsonValue::Null}}};
    }
    // Stored as put.gd stores artifacts: under an ID, without the name's extension.
    Artifact artifact(const QString& name, const QByteArray& bytes) {
        Artifact a;
        a.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        a.path = dir_.filePath("files/" + a.id);
        QDir().mkpath(dir_.filePath("files"));
        QFile f(a.path);
        if (f.open(QIODevice::WriteOnly)) f.write(bytes);
        a.name = name; a.bytes = bytes.size(); a.mime = "image/png"; a.category = "images"; a.sha256 = "0";
        return a;
    }
    UploadResult upload(const Destination& d, const Artifact& a) {
        UploadRequest request;
        request.destination = d; request.artifact = a; request.candidate = a.name; request.publicationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        request.objectReference = {{"nonce", "n1"}};
        request.cancellation = std::make_shared<std::atomic_bool>(false);
        UploadResult out;
        provider_.upload(request, [&](UploadResult r) { out = r; });
        return out;
    }
    QString stat(const StorageReceipt& r) { QString out; provider_.stat(r, [&](StatResult s) { out = s.status; }); return out; }
    QStringList lines(const QString& name) const { QFile f(state() + "/" + name); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts); }
    void mode(const QString& m) { qputenv("IMGUR_FAKE_MODE", m.toUtf8()); }
    // A fake `flatpak` that knows one app with network access and runs the scripted browser for `run --user <id>`,
    // first on PATH; answers the app's exported launcher.
    QString fakeFlatpak(const QString& id) {
        const auto launcher = dir_.filePath("flatpak/inst/exports/bin/" + id);
        QDir().mkpath(dir_.filePath("flatpak/bin")); QDir().mkpath(QFileInfo(launcher).absolutePath()); QDir().mkpath(state());
        const auto write = [&](const QString& path, const QByteArray& text) {
            QFile f(path); if (!f.open(QIODevice::WriteOnly)) return; f.write(text); f.close();
            f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        write(launcher, "#!/bin/sh\nexit 1\n");
        const auto app = id.toUtf8();
        write(dir_.filePath("flatpak/bin/flatpak"), "#!/bin/sh\n"
            "if [ \"$1\" = info ]; then case \"$2\" in\n"
            "  --show-permissions) printf '[Context]\\nshared=network;ipc;\\n' ;;\n"
            "  --show-location) printf '" + dir_.filePath("flatpak/inst").toUtf8() + "/app/%s/x86_64/stable/c1\\n' \"$3\" ;;\n"
            "  " + app + ") printf 'Installation: user\\n' ;;\n"
            "  *) exit 1 ;;\nesac; exit 0; fi\n"
            "if [ \"$1 $2 $3\" = \"run --user " + app + "\" ]; then shift 3; echo \"run --user " + app + "\" >> " + QFile::encodeName(state()) + "/flatpak.log\n"
            "  exec python3 " + QByteArray(IMGUR_FIXTURE_PATH) + " --as chromium \"$@\"; fi\nexit 1\n");
        return launcher;
    }
private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        qputenv("IMGUR_FAKE_STATE", QFile::encodeName(state()));
        // Sign-in profiles and each run's private folder stay inside this test's own folder.
        QDir().mkpath(dir_.filePath("data"));QDir().mkpath(dir_.filePath("tmp"));
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir_.filePath("data")));
        qputenv("TMPDIR", QFile::encodeName(dir_.filePath("tmp")));
        // Home too: sign-out looks in every Snap's folder under it.
        QDir().mkpath(dir_.filePath("home"));
        qputenv("HOME", QFile::encodeName(dir_.filePath("home")));
        QDir().mkpath(dir_.filePath("bin"));
        // The scripted browser under the names the worker recognizes.
        for (const auto* name : {"chromium", "firefox"}) {
            QFile script(browser(name));
            QVERIFY(script.open(QIODevice::WriteOnly));
            script.write("#!/bin/sh\nexec python3 " + QByteArray(IMGUR_FIXTURE_PATH) + " --as " + QByteArray(name) + " \"$@\"\n");
            script.close();
            QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        }
        host_.start("python3", {IMGUR_FIXTURE_PATH, "--serve", "0", state()});
        QVERIFY(host_.waitForStarted() && host_.waitForReadyRead(10000));
        base_ = "http://127.0.0.1:" + QString::fromUtf8(host_.readLine()).trimmed();
    }
    void cleanupTestCase() { host_.terminate(); host_.waitForFinished(); }
    void cleanup() { mode("ok"); }
    // Automatic: the desktop's default browser first; one that won't start its automation channel gives way
    // to the next browser found, and the upload still goes through.
    void automaticFallsBackWhenTheDefaultWontStart() {
        QDir().mkpath(dir_.filePath("auto/bin"));QDir().mkpath(dir_.filePath("auto/data/applications"));QDir().mkpath(dir_.filePath("auto/config"));
        const auto write = [&](const QString& path, const QByteArray& text) {
            QFile f(dir_.filePath(path)); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(text); f.close();
            QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        };
        write("auto/bin/firefox", "#!/bin/sh\nexit 1\n");
        write("auto/bin/chromium", "#!/bin/sh\nexec python3 " + QByteArray(IMGUR_FIXTURE_PATH) + " --as chromium \"$@\"\n");
        write("auto/data/applications/firefox.desktop", "[Desktop Entry]\nType=Application\nName=Firefox\nExec=firefox %u\n");
        write("auto/config/mimeapps.list", "[Default Applications]\nx-scheme-handler/https=firefox.desktop\n");
        const auto saved = [](const char* name) { return qgetenv(name); };
        const auto path = saved("PATH"), config = saved("XDG_CONFIG_HOME"), dirs = saved("XDG_CONFIG_DIRS"), data = saved("XDG_DATA_DIRS"), home = saved("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] { qputenv("PATH", path); qputenv("XDG_CONFIG_HOME", config); qputenv("XDG_CONFIG_DIRS", dirs); qputenv("XDG_DATA_DIRS", data); qputenv("XDG_DATA_HOME", home); });
        qputenv("PATH", QFile::encodeName(dir_.filePath("auto/bin")) + ":/usr/bin:/bin");
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(dir_.filePath("auto/config")));
        qputenv("XDG_CONFIG_DIRS", QFile::encodeName(dir_.filePath("auto/none")));
        qputenv("XDG_DATA_DIRS", QFile::encodeName(dir_.filePath("auto/data")));
        auto d = destination("chromium");
        d.settings["browserPath"] = "";
        const auto r = upload(d, artifact("shot.png", png()));
        QVERIFY2(r.status == "uploaded", qPrintable(r.error.code + ": " + r.error.message));
        QVERIFY(lines("launches.log").last().startsWith("chromium "));
    }
    // An upload through each browser kind: the link and both delete keys come back, the page loads only
    // Imgur's own hosts, the link answers, deletion removes it, and nothing of the browser is left.
    void uploadsAndDeletesThroughEachBrowser_data() { QTest::addColumn<QString>("name"); QTest::newRow("chromium") << "chromium"; QTest::newRow("firefox") << "firefox"; }
    void uploadsAndDeletesThroughEachBrowser() {
        QFETCH(QString, name);
        const auto d = destination(name);
        const auto bytes = png();
        const auto result = upload(d, artifact("shot.png", bytes));
        QVERIFY2(result.status == "uploaded", qPrintable(result.error.code + ": " + result.error.message));
        const auto receipt = result.receipt;
        QVERIFY(receipt.directUrl.startsWith(base_ + "/"));
        QVERIFY(!receipt.objectReference.value("deletehash").toString().isEmpty());
        QVERIFY(!receipt.objectReference.value("albumDeletehash").toString().isEmpty());
        QCOMPARE(receipt.objectReference.value("clientId").toString(), QString("fixtureclient1"));
        QCOMPARE(receipt.objectReference.value("browser").toString(), name);
        // Shown anywhere outside History's store, the delete keys are redacted.
        QCOMPARE(StorageReceipt::publicReference(receipt.objectReference).value("deletehash").toString(), QString("[redacted]"));
        const auto decisions = lines("decisions.log");
        QVERIFY(decisions.contains("refuse https://ads.example.net/track.js"));
        QVERIFY(decisions.contains("allow https://s.imgur.com/desktop-assets/js/main.js"));
        QCOMPARE(stat(receipt), QString("own"));
        DeleteRequest request;
        request.id = "h1"; request.receipt = receipt; request.cancellation = std::make_shared<std::atomic_bool>(false);
        DeleteResult removed;
        provider_.remove(request, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); }, [&](DeleteResult r) { removed = r; });
        QVERIFY2(removed.status == "removed", qPrintable(removed.status + " " + removed.error.message));
        QVERIFY(removed.progress.value("albumDeleted").toBool());
        QCOMPARE(stat(receipt), QString("missing"));
        // Every browser this test started has ended, and the throwaway profiles went with it.
        PUTGD_TRY_VERIFY(QDir(state() + "/pids").entryList(QDir::Files).isEmpty());
        QVERIFY(QDir(dir_.filePath("tmp")).entryList({"imgur-run-*"}, QDir::Dirs).isEmpty());
    }
    // A Chromium-family Flatpak: started as `flatpak run --user <id>` with the DevTools pipe handed through, its
    // throwaway profile and a copy of the image in ~/.var/app/<id>/putgd/, removed with the run. Vivaldi opens
    // no first page, and a tab put.gd opens there answers nothing until it navigates.
    void flatpakChromiumUploads_data() {
        QTest::addColumn<QString>("id"); QTest::addColumn<QString>("mode");
        QTest::newRow("chromium") << "org.chromium.Chromium" << "ok";
        QTest::newRow("vivaldi") << "com.vivaldi.Vivaldi" << "nopage";
    }
    void flatpakChromiumUploads() {
        QFETCH(QString, id); QFETCH(QString, mode);
        const auto launcher = fakeFlatpak(id);
        const auto path = qgetenv("PATH");
        const auto restore = qScopeGuard([&] { qputenv("PATH", path); });
        qputenv("PATH", QFile::encodeName(dir_.filePath("flatpak/bin")) + ":/usr/bin:/bin");
        this->mode(mode);
        auto d = destination("chromium");
        d.settings["browser"] = "chromium";
        d.settings["browserPath"] = launcher;
        const auto r = upload(d, artifact("shot.png", png()));
        QVERIFY2(r.status == "uploaded", qPrintable(r.error.code + ": " + r.error.message));
        QCOMPARE(lines("flatpak.log").last(), "run --user " + id);
        const auto folder = dir_.filePath("home/.var/app/" + id + "/putgd");
        QVERIFY(lines("launches.log").last().contains("--remote-debugging-pipe --user-data-dir=" + folder + "/imgur-run-"));
        QVERIFY(lines("files.log").last().startsWith(folder + "/imgur-run-"));
        QVERIFY(QDir(folder).entryList({"imgur-run-*"}, QDir::Dirs).isEmpty());
        PUTGD_TRY_VERIFY(QDir(state() + "/pids").entryList(QDir::Files).isEmpty());
    }
    // Ending a browser: one that closes when asked gets no signal, as before; one that doesn't gets SIGTERM, so it
    // still shuts down its own way (a Flatpak Chromium's portal sandboxes go with it), and SIGKILL if it ignores that.
    void browsersEndGentlyFirst_data() {
        QTest::addColumn<QString>("mode"); QTest::addColumn<QString>("expected");
        QTest::newRow("closes when asked") << "ok" << "";
        QTest::newRow("ignores close") << "noclose" << "TERM chromium";
        QTest::newRow("ignores SIGTERM too") << "stubborn" << "TERM chromium ignored";
    }
    void browsersEndGentlyFirst() {
        QFETCH(QString, mode); QFETCH(QString, expected);
        QFile::remove(state() + "/signals.log");
        this->mode(mode);
        const auto r = upload(destination("chromium"), artifact("shot.png", png()));
        QVERIFY2(r.status == "uploaded", qPrintable(r.error.code + ": " + r.error.message));
        QCOMPARE(lines("signals.log").join('\n'), expected);
        // A killed browser leaves its pid file; the process itself is gone.
        for (const auto& pid : QDir(state() + "/pids").entryList(QDir::Files)) {
            QCOMPARE(::kill(pid.toInt(), 0), -1);
            QFile::remove(state() + "/pids/" + pid);
        }
    }
    // A worker that dies (SIGKILL, so it can't clean up) leaves a Flatpak Chromium, which gets no death signal, to the
    // guardian: it ends the browser's group with SIGTERM first. Here the browser hangs, so only that signal ends it.
    void aDeadWorkersBrowserIsEnded() {
        QFile::remove(state() + "/signals.log");
        const auto launcher = fakeFlatpak("com.google.Chrome");
        const auto path = qgetenv("PATH");
        const auto restore = qScopeGuard([&] { qputenv("PATH", path); });
        qputenv("PATH", QFile::encodeName(dir_.filePath("flatpak/bin")) + ":/usr/bin:/bin");
        mode("killworker");
        auto d = destination("chromium");
        d.settings["browser"] = "chromium";
        d.settings["browserPath"] = launcher;
        const auto r = upload(d, artifact("shot.png", png()));
        QVERIFY(r.status != "uploaded");
        PUTGD_TRY_COMPARE(lines("signals.log").join('\n'), QString("TERM chromium"));
        PUTGD_TRY_VERIFY(QDir(state() + "/pids").entryList(QDir::Files).isEmpty());
        // A killed worker can't remove its run folder; this test's own goes now.
        QVERIFY(QDir(dir_.filePath("home/.var/app/com.google.Chrome/putgd")).removeRecursively());
    }
    // Test upload and link: a synthetic PNG goes up, its link serves it back byte for byte, and it is deleted.
    void testUploadLeavesNothingBehind() {
        QJsonObject result; Error error;
        provider_.testUpload(destination("chromium"), [&](QJsonObject r, Error e) { result = r; error = e; });
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(result["uploaded"].toBool() && result["linkIsImage"].toBool() && result["linkSame"].toBool());
        QCOMPARE(result["linkAfterDelete"].toString(), QString("missing"));
    }
    // What the page says decides: a challenge, a rate limit and a refused file never count as uploaded,
    // and a page without its file input says Imgur changed it.
    void refusalsAreSaid() {
        const auto a = artifact("shot.png", png());
        mode("ratelimit"); auto r = upload(destination("firefox"), a);
        QCOMPARE(r.status, QString("failed")); QCOMPARE(r.error.code, QString("imgur_rate_limited"));
        mode("refuse"); r = upload(destination("chromium"), a);
        QCOMPARE(r.status, QString("failed")); QCOMPARE(r.error.code, QString("imgur_upload_refused"));
        // put.gd's own words: Imgur's reply text never reaches a message.
        QVERIFY(!r.error.message.contains("We don't support") && r.error.message.contains("HTTP 400"));
        mode("region"); r = upload(destination("firefox"), a);
        QCOMPARE(r.error.code, QString("imgur_unavailable_region"));
        // The upload call went out and its answer never came: it may be on Imgur, never "failed".
        mode("uploadlost"); r = upload(destination("chromium"), a);
        QCOMPARE(r.status, QString("unknown")); QCOMPARE(r.error.code, QString("imgur_outcome_unknown"));
        // A check answered while the upload call was already out is no proof nothing was sent: unknown, never a
        // second upload in a visible window.
        const int launches = lines("launches.log").size();
        mode("captchaupload"); r = upload(destination("firefox"), a);
        QCOMPARE(r.status, QString("unknown")); QCOMPARE(r.error.code, QString("imgur_outcome_unknown"));
        QCOMPARE(lines("launches.log").size(), launches + 1);
    }
    // A check Imgur asks for goes to put.gd's own browser window, visibly, on the same profile, with a note; a
    // person completes it there and the same upload goes on. Albums the unfinished attempts made are deleted.
    // Closed before that, nothing was sent and it says so. put.gd itself never answers the check.
    void challengeGoesToAVisibleWindow_data() { QTest::addColumn<QString>("name"); QTest::newRow("chromium") << "chromium"; QTest::newRow("firefox") << "firefox"; }
    void challengeGoesToAVisibleWindow() {
        QFETCH(QString, name);
        QFile::remove(state() + "/challenges.log");QFile::remove(state() + "/banners.log");QFile::remove(state() + "/albums-deleted.log");
        mode("challenge");
        const auto r = upload(destination(name), artifact("shot.png", png()));
        QVERIFY2(r.status == "uploaded", qPrintable(r.error.code + ": " + r.error.message));
        QCOMPARE(lines("challenges.log"), (QStringList{"headless", "visible"}));
        QVERIFY(!lines("banners.log").isEmpty());
        QCOMPARE(lines("albums-deleted.log").size(), 2); // the headless attempt's album, and the one the check interrupted
        QVERIFY(!lines("albums-deleted.log").contains(r.receipt.objectReference.value("albumDeletehash").toString()));
        const auto launches = lines("launches.log");
        QVERIFY(!launches.last().contains("--headless"));
        mode("challengeclosed");
        const auto closed = upload(destination(name), artifact("shot.png", png()));
        QCOMPARE(closed.status, QString("failed"));QCOMPARE(closed.error.code, QString("imgur_challenge"));
        PUTGD_TRY_VERIFY(QDir(state() + "/pids").entryList(QDir::Files).isEmpty());
    }
    // Every reply the session gives goes without a host's delete keys, at any depth: History's list and detail,
    // a deletion's preparation, acceptance and progress all pass through LocalServer::response.
    void repliesNeverCarryDeleteKeys() {
        const QJsonObject reference{{"deletehash", "SyntheticKey12345"}, {"albumDeletehash", "SyntheticAlb12345"}, {"url", "https://i.imgur.com/AbCdE12.png"}};
        const QJsonObject result{{"items", QJsonArray{QJsonObject{{"receipt", QJsonObject{{"objectReference", reference}}}}}},
                                 {"deleteProgress", QJsonObject{{"target", QJsonObject{{"objectReference", reference}}}}}, {"targets", QJsonArray{QJsonObject{{"objectReference", reference}}}}};
        const auto text = QJsonDocument(LocalServer::response("r1", {}, result)).toJson();
        QVERIFY(!text.contains("SyntheticKey12345") && !text.contains("SyntheticAlb12345"));
        QVERIFY(text.contains("https://i.imgur.com/AbCdE12.png"));
        const auto failed = QJsonDocument(LocalServer::response("r2", {"x", "y", {{"objectReference", reference}}}, {})).toJson();
        QVERIFY(!failed.contains("SyntheticKey12345"));
    }
    // No client ID seen: the upload still keeps its delete keys, and Delete removes the image (through Imgur's delete
    // page) and records that the empty album stayed.
    void uploadWithoutAClientIdStaysDeletable() {
        mode("noclient");
        const auto r = upload(destination("chromium"), artifact("shot.png", png()));
        QVERIFY2(r.status == "uploaded", qPrintable(r.error.code + ": " + r.error.message));
        QVERIFY(r.receipt.objectReference.value("clientId").toString().isEmpty());
        QVERIFY(!r.receipt.objectReference.value("deletehash").toString().isEmpty());
        DeleteRequest request;
        request.id = "h2"; request.receipt = r.receipt; request.cancellation = std::make_shared<std::atomic_bool>(false);
        DeleteResult removed;
        provider_.remove(request, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); }, [&](DeleteResult d) { removed = d; });
        QVERIFY2(removed.status == "removed", qPrintable(removed.status + " " + removed.error.message));
        QVERIFY(!removed.progress.value("albumDeleted").toBool());
        QCOMPARE(stat(r.receipt), QString("missing"));
    }
    // The browser takes the file's type from its name, so it gets a copy named as the upload is, never the
    // stored artifact (whose name has no extension, which Imgur's page refuses as a type it can't take).
    // A name without an image extension gets the artifact's own type.
    void browserGetsTheFileUnderAnImageName_data() {
        QTest::addColumn<QString>("browser"); QTest::addColumn<QString>("name"); QTest::addColumn<QString>("mime"); QTest::addColumn<QString>("handed");
        QTest::newRow("chromium") << "chromium" << "shot.png" << "image/png" << "/upload/shot.png";
        QTest::newRow("firefox") << "firefox" << "shot.png" << "image/png" << "/upload/shot.png";
        QTest::newRow("no extension") << "chromium" << "shot" << "image/jpeg" << "/upload/shot.jpg";
    }
    void browserGetsTheFileUnderAnImageName() {
        QFETCH(QString, browser); QFETCH(QString, name); QFETCH(QString, mime); QFETCH(QString, handed);
        auto a = artifact(name, png());
        a.mime = mime;
        const auto r = upload(destination(browser), a);
        QVERIFY2(r.status == "uploaded", qPrintable(r.error.code + ": " + r.error.message));
        const auto file = lines("files.log").last();
        QVERIFY2(file.startsWith(dir_.filePath("tmp") + "/imgur-run-") && file.endsWith(handed), qPrintable(file));
    }
    // A type Imgur refuses or drops never starts a browser.
    void refusedTypesStartNoBrowser() {
        const int before = lines("launches.log").size();
        const auto r = upload(destination("chromium"), artifact("clip.webp", "RIFFxxxxWEBP"));
        QCOMPARE(r.error.code, QString("destination_type_unsupported"));
        QCOMPARE(lines("launches.log").size(), before);
    }
    // No browser put.gd can drive: the upload is handed to the person (the resident copies the image and opens imgur.com/upload).
    void noBrowserHandsOff() {
        auto d = destination("chromium");
        d.settings["browserPath"] = dir_.filePath("bin/missing-chromium");
        const auto r = upload(d, artifact("shot.png", png()));
        QCOMPARE(r.status, QString("failed"));
        QCOMPARE(r.error.code, QString("imgur_browser_missing"));
        QCOMPARE(r.error.details.value("handoff").toString(), QString("https://imgur.com/upload"));
    }
    // Signed in: the page must say so before anything is sent.
    void signedInNeedsASignedInProfile() {
        auto d = destination("chromium");
        d.settings["account"] = "signedIn";
        // Not signed in: put.gd's own window opens at Imgur's sign-in; closed without signing in, nothing is sent.
        mode("closes");
        const auto r = upload(d, artifact("shot.png", png()));
        QCOMPARE(r.status, QString("failed"));
        QCOMPARE(r.error.code, QString("imgur_sign_in_required"));
        QVERIFY(!lines("launches.log").last().contains("--headless"));
        mode("signedin");
        const auto ok = upload(d, artifact("shot.png", png()));
        QVERIFY2(ok.status == "uploaded", qPrintable(ok.error.message));
        QCOMPARE(ok.receipt.objectReference.value("account").toString(), QString("signedIn"));
        // The sign-in profile is the destination's own, and Sign out removes it.
        QJsonObject out; Error e;
        QVERIFY(QDir(dir_.filePath("data/putgd/imgur/imgur-fixture/chromium")).exists());
        // A sign-in left by a Snap browser since uninstalled goes too; another destination's stays.
        const auto make = [&](const QString& path) { QDir().mkpath(dir_.filePath(path)); QFile f(dir_.filePath(path + "/cookies.sqlite")); f.open(QIODevice::WriteOnly); };
        const auto signOut = [&] { out = {}; e = {}; provider_.signOut(d, [&](QJsonObject r, Error err) { out = r; e = err; }); };
        make("home/snap/firefox/common/putgd/imgur/imgur-fixture");
        make("home/snap/firefox/common/putgd/imgur/other-destination");
        // A sign-in folder reached through a link is never followed, and sign-out says it stayed.
        make("elsewhere/kept");
        QDir().mkpath(dir_.filePath("home/snap/linked/common/putgd/imgur"));
        const auto link = dir_.filePath("home/snap/linked/common/putgd/imgur/imgur-fixture");
        QVERIFY(QFile::link(dir_.filePath("elsewhere/kept"), link));
        signOut();
        QCOMPARE(e.code, QString("imgur_browser_profile_denied"));
        QVERIFY(!out.contains("signedIn"));
        QVERIFY(QFile::exists(dir_.filePath("elsewhere/kept/cookies.sqlite")));
        QVERIFY(QFile::remove(link));
        // One that can't be deleted is said too, never "signed out".
        make("home/snap/firefox/common/putgd/imgur/imgur-fixture/locked");
        const auto locked = dir_.filePath("home/snap/firefox/common/putgd/imgur/imgur-fixture/locked");
        QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner));
        signOut();
        QCOMPARE(e.code, QString("imgur_browser_profile_denied"));
        QVERIFY(!out.contains("signedIn"));
        QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        signOut();
        QVERIFY2(!e, qPrintable(e.message));
        QCOMPARE(out["signedIn"].toBool(true), false);
        QVERIFY(!QDir(dir_.filePath("home/snap/firefox/common/putgd/imgur/imgur-fixture")).exists());
        QVERIFY(QFile::exists(dir_.filePath("home/snap/firefox/common/putgd/imgur/other-destination/cookies.sqlite")));
    }
};
QTEST_GUILESS_MAIN(ImgurIntegration)
#include "test_imgur_integration.moc"
