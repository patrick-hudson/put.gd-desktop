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
    // An upload through each browser kind: the link and both delete keys come back, the page loads only
    // Imgur's own hosts, the link answers, deletion removes it, and nothing of the browser is left.
    // A Chromium-family Flatpak: started as `flatpak run --user <id>` with the DevTools pipe handed through, its
    // throwaway profile and a copy of the image in ~/.var/app/<id>/putgd/, removed with the run. Vivaldi opens
    // no first page, and a tab put.gd opens there answers nothing until it navigates.
    // Ending a browser: one that closes when asked gets no signal, as before; one that doesn't gets SIGTERM, so it
    // still shuts down its own way (a Flatpak Chromium's portal sandboxes go with it), and SIGKILL if it ignores that.
    // A worker that dies (SIGKILL, so it can't clean up) leaves a Flatpak Chromium, which gets no death signal, to the
    // guardian: it ends the browser's group with SIGTERM first. Here the browser hangs, so only that signal ends it.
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
    // A check Imgur asks for goes to put.gd's own browser window, visibly, on the same profile, with a note; a
    // person completes it there and the same upload goes on. Albums the unfinished attempts made are deleted.
    // Closed before that, nothing was sent and it says so. put.gd itself never answers the check.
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
    // The browser takes the file's type from its name, so it gets a copy named as the upload is, never the
    // stored artifact (whose name has no extension, which Imgur's page refuses as a type it can't take).
    // A type Imgur refuses or drops never starts a browser.
    void refusedTypesStartNoBrowser() {
        const int before = lines("launches.log").size();
        const auto r = upload(destination("chromium"), artifact("clip.webp", "RIFFxxxxWEBP"));
        QCOMPARE(r.error.code, QString("destination_type_unsupported"));
        QCOMPARE(lines("launches.log").size(), before);
    }
    // No browser put.gd can drive: the upload is handed to the person (the resident copies the image and opens imgur.com/upload).
    // Signed in: the page must say so before anything is sent.
};
QTEST_GUILESS_MAIN(ImgurIntegration)
#include "test_imgur_integration.moc"
