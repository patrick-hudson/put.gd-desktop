// Imgur: the production provider and putgd-imgur-worker against a scripted browser
// (tests/fixtures/imgur_browser.py) that speaks the DevTools pipe as Chromium and WebDriver BiDi
// as Firefox, and plays imgur.com's upload page. Synthetic images only; nothing reaches Imgur.
#include "fixtures/Waits.h"
#include "storage/imgur/ImgurProvider.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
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
    Artifact artifact(const QString& name, const QByteArray& bytes) {
        Artifact a;
        a.path = dir_.filePath("files/" + name);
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
private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        qputenv("IMGUR_FAKE_STATE", QFile::encodeName(state()));
        // Sign-in profiles and each run's private folder stay inside this test's own folder.
        QDir().mkpath(dir_.filePath("data"));QDir().mkpath(dir_.filePath("tmp"));
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir_.filePath("data")));
        qputenv("TMPDIR", QFile::encodeName(dir_.filePath("tmp")));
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
        mode("challenge"); auto r = upload(destination("chromium"), a);
        QCOMPARE(r.status, QString("failed")); QCOMPARE(r.error.code, QString("imgur_challenge"));
        mode("ratelimit"); r = upload(destination("firefox"), a);
        QCOMPARE(r.status, QString("failed")); QCOMPARE(r.error.code, QString("imgur_rate_limited"));
        mode("refuse"); r = upload(destination("chromium"), a);
        QCOMPARE(r.status, QString("failed")); QCOMPARE(r.error.code, QString("imgur_upload_refused"));
        QVERIFY(r.error.message.contains("We don't support that file type!"));
        mode("region"); r = upload(destination("firefox"), a);
        QCOMPARE(r.error.code, QString("imgur_unavailable_region"));
    }
    // A type Imgur refuses or drops never starts a browser.
    void refusedTypesStartNoBrowser() {
        const int before = lines("launches.log").size();
        const auto r = upload(destination("chromium"), artifact("clip.webp", "RIFFxxxxWEBP"));
        QCOMPARE(r.error.code, QString("destination_type_unsupported"));
        QCOMPARE(lines("launches.log").size(), before);
    }
    // Signed in: the page must say so before anything is sent.
    void signedInNeedsASignedInProfile() {
        auto d = destination("chromium");
        d.settings["account"] = "signedIn";
        const auto r = upload(d, artifact("shot.png", png()));
        QCOMPARE(r.error.code, QString("imgur_sign_in_required"));
        mode("signedin");
        const auto ok = upload(d, artifact("shot.png", png()));
        QVERIFY2(ok.status == "uploaded", qPrintable(ok.error.message));
        QCOMPARE(ok.receipt.objectReference.value("account").toString(), QString("signedIn"));
        // The sign-in profile is the destination's own, and Sign out removes it.
        QJsonObject out; Error e;
        QVERIFY(QDir(dir_.filePath("data/putgd/imgur/imgur-fixture/chromium")).exists());
        provider_.signOut(d, [&](QJsonObject r, Error err) { out = r; e = err; });
        QVERIFY(!e);QVERIFY(out["profileRemoved"].toBool());
        QVERIFY(!QDir(dir_.filePath("data/putgd/imgur/imgur-fixture/chromium")).exists());
    }
};
QTEST_GUILESS_MAIN(ImgurIntegration)
#include "test_imgur_integration.moc"
