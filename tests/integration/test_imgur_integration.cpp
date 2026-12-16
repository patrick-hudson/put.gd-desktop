// Imgur: the production provider and putgd-imgur-worker against a scripted browser
// (tests/fixtures/imgur_browser.py) that speaks the DevTools pipe as Chromium and WebDriver BiDi
// as Firefox, and plays imgur.com's upload page. Synthetic images only; nothing reaches Imgur.
#include "storage/imgur/ImgurProvider.h"
#include "app/LocalServer.h"
#include <QJsonDocument>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
using namespace putgd;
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
    QStringList lines(const QString& name) const { QFile f(state() + "/" + name); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts); }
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
        // The scripted browser under the name the worker recognizes.
        {
            const auto* name = "chromium";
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
    // Test upload and link: a synthetic PNG goes up, its link serves it back byte for byte, and it is deleted.
    void testUploadLeavesNothingBehind() {
        QJsonObject result; Error error;
        provider_.testUpload(destination("chromium"), [&](QJsonObject r, Error e) { result = r; error = e; });
        QVERIFY2(!error, qPrintable(error.message));
        QVERIFY(result["uploaded"].toBool() && result["linkIsImage"].toBool() && result["linkSame"].toBool());
        QCOMPARE(result["linkAfterDelete"].toString(), QString("missing"));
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
    // A type Imgur refuses or drops never starts a browser.
    void refusedTypesStartNoBrowser() {
        const int before = lines("launches.log").size();
        const auto r = upload(destination("chromium"), artifact("clip.webp", "RIFFxxxxWEBP"));
        QCOMPARE(r.error.code, QString("destination_type_unsupported"));
        QCOMPARE(lines("launches.log").size(), before);
    }
};
QTEST_GUILESS_MAIN(ImgurIntegration)
#include "test_imgur_integration.moc"
