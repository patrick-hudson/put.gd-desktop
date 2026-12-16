// Catbox and Litterbox: the production provider and putgd-catbox-worker against the scripted
// loopback stand-in.
// Synthetic userhash and payloads only; nothing here reaches the real services.
#include "fixtures/FileHostUpload.h"
#include "fixtures/HttpControl.h"
#include "fixtures/Waits.h"
#include "storage/catbox/CatboxProvider.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
using namespace putgd;
using namespace putgd::test;
namespace {
const QString userhash = "SyntheticUserhash0123456789";
class CatboxFixture {
public:
    QProcess process;
    QTemporaryDir directory;
    CredentialStore credentials;
    CatboxProvider catboxHost, litterboxHost;
    QString base;
    CatboxFixture() : catboxHost(credentials, catbox::catboxId), litterboxHost(credentials, catbox::litterboxId) {
        process.start("python3", {CATBOX_FIXTURE_PATH});
        if (!process.waitForStarted() || !process.waitForReadyRead()) qFatal("fixture failed to start");
        base = "http://127.0.0.1:" + QString::fromUtf8(process.readLine()).trimmed();
        reset();
    }
    ~CatboxFixture() { process.terminate(); process.waitForFinished(); }
    CatboxProvider& provider(const QString& id) { return id == catbox::litterboxId ? litterboxHost : catboxHost; }
    QJsonObject settings(const QString& id, const QJsonObject& extra = {}) const {
        auto s = catbox::defaults(id);
        s["apiUrl"] = base + (id == catbox::litterboxId ? "/resources/internals/api.php" : "/user/api.php");
        s["requestTimeoutMs"] = putgd::test::scaled(8000);
        s["connectTimeoutMs"] = putgd::test::scaled(3000);
        for (auto it = extra.begin(); it != extra.end(); ++it) s[it.key()] = it.value();
        return s;
    }
    Destination destination(const QString& id, const QJsonObject& extra = {}, const QString& profile = "fixture-profile") const {
        return {id, profile, "revision-one", settings(id, extra), {{"mode", "session"}, {"reference", QJsonValue::Null}}};
    }
    void storeUserhash(const QString& profile = "fixture-profile", const QString& value = userhash) {
        Credentials stored;
        stored.values = {{catbox::userhashKey(), value}};
        credentials.setSession(profile, stored);
    }
    QJsonObject control(const QString& path, const QJsonObject& value = {}, bool post = false) { return test::httpControl(base, path, value, post); }
    void reset() { control("/__reset", {}, true); }
    void rules(std::initializer_list<QJsonObject> list) { QJsonArray out; for (const auto& rule : list) out.append(rule); control("/__rules", {{"rules", out}}, true); }
    QJsonObject state() { return control("/__state"); }
    QJsonArray uploads() { return state()["uploads"].toArray(); }
    UploadResult upload(const QString& name, const QByteArray& bytes, const Destination& target) {
        return uploadPng(provider(target.providerId), directory, name, bytes, target);
    }
};
}
class CatboxIntegrationTest : public QObject {
    Q_OBJECT
private slots:
    void untrustedRepliesAreNeverRecordedAsLinks_data() {
        QTest::addColumn<QString>("body");
        QTest::newRow("another host") << QString("https://evil.example/abc123.png");
        QTest::newRow("not a link") << QString("Something went wrong");
        QTest::newRow("query") << QString("{link}?track=1");
        QTest::newRow("fragment") << QString("{link}#x");
        QTest::newRow("two lines") << QString("{link}\n{link}");
        QTest::newRow("script") << QString("javascript:alert(1)");
        QTest::newRow("nested path") << QString("{link}/more");
        QTest::newRow("empty") << QString("");
        // A valid link followed by more than put.gd keeps of a reply: the whole reply isn't a link.
        QTest::newRow("oversized") << QString("{link}") + QString(70000, ' ') + "x";
    }
    void untrustedRepliesAreNeverRecordedAsLinks() {
        QFETCH(QString, body);
        CatboxFixture f;
        f.rules({{{"call", "upload"}, {"status", 200}, {"body", body}, {"store", true}}});
        const auto result = f.upload("a.png", "png", f.destination(catbox::catboxId));
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("catbox_response_unusable"));
        QVERIFY(result.receipt.directUrl.isEmpty());
    }
    void aLinkOnTheRealHostIsTheOnlyOneProductionAccepts() {
        const auto catboxSettings = catbox::defaults(catbox::catboxId);
        QCOMPARE(catbox::acceptedLink(catbox::catboxId, catboxSettings, "https://files.catbox.moe/eh871k.png\n"), QString("https://files.catbox.moe/eh871k.png"));
        QVERIFY(catbox::acceptedLink(catbox::catboxId, catboxSettings, "http://files.catbox.moe/eh871k.png").isEmpty());
        QVERIFY(catbox::acceptedLink(catbox::catboxId, catboxSettings, "https://litter.catbox.moe/eh871k.png").isEmpty());
        QVERIFY(catbox::acceptedLink(catbox::catboxId, catboxSettings, "https://files.catbox.moe.evil.example/eh871k.png").isEmpty());
        QVERIFY(catbox::acceptedLink(catbox::catboxId, catboxSettings, "https://user@files.catbox.moe/eh871k.png").isEmpty());
        QVERIFY(catbox::acceptedLink(catbox::catboxId, catboxSettings, "https://files.catbox.moe:8443/eh871k.png").isEmpty());
        QVERIFY(catbox::acceptedLink(catbox::catboxId, catboxSettings, "https://files.catbox.moe/../eh871k.png").isEmpty());
        const auto litter = catbox::defaults(catbox::litterboxId);
        QCOMPARE(catbox::acceptedLink(catbox::litterboxId, litter, "https://litter.catbox.moe/a1b2c3.mp4"), QString("https://litter.catbox.moe/a1b2c3.mp4"));
        QVERIFY(catbox::acceptedLink(catbox::litterboxId, litter, "https://files.catbox.moe/a1b2c3.mp4").isEmpty());
    }
    void aLostReplyIsUnknownAndARefusalIsAFailure() {
        CatboxFixture f;
        f.rules({{{"call", "upload"}, {"store", true}, {"drop", true}}});
        auto result = f.upload("a.png", "png", f.destination(catbox::catboxId));
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("catbox_outcome_unknown"));
        f.rules({{{"call", "upload"}, {"status", 412}, {"body", "File type not allowed."}}});
        result = f.upload("b.png", "png", f.destination(catbox::catboxId));
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("catbox_request_refused"));
        QVERIFY(result.error.message.contains("File type not allowed."));
        f.rules({{{"call", "upload"}, {"status", 502}}});
        result = f.upload("c.png", "png", f.destination(catbox::catboxId));
        QCOMPARE(result.status, QString("unknown"));
    }
    void theUserhashNeverReachesAMessageOrALink() {
        CatboxFixture f;
        f.storeUserhash();
        const auto target = f.destination(catbox::catboxId, {{"useUserhash", true}});
        // A host that repeats the userhash in its refusal.
        f.rules({{{"call", "upload"}, {"status", 412}, {"body", "Bad userhash " + userhash + " for this account"}}});
        auto result = f.upload("a.png", "png", target);
        QCOMPARE(result.status, QString("failed"));
        QVERIFY2(!result.error.message.contains(userhash), qPrintable(result.error.message));
        QVERIFY(result.error.message.contains("[userhash]"));
        QVERIFY(!QJsonDocument(result.error.toJson()).toJson().contains(userhash.toUtf8()));
        // Or in a link it answers with.
        f.rules({{{"call", "upload"}, {"status", 200}, {"body", f.base + "/" + userhash + ".png"}, {"store", true}}});
        result = f.upload("b.png", "png", target);
        QCOMPARE(result.status, QString("unknown"));
        QVERIFY(result.receipt.directUrl.isEmpty());
        QVERIFY(!result.error.message.contains(userhash));
        // Diagnostics settings and capabilities hold no credential either.
        QVERIFY(!QJsonDocument(f.catboxHost.diagnosticSettings(target.settings)).toJson().contains(userhash.toUtf8()));
        QVERIFY(!QJsonDocument(f.catboxHost.capabilities(target).toJson()).toJson().contains(userhash.toUtf8()));
        QVERIFY(!QJsonDocument(f.catboxHost.diagnostics()).toJson().contains(userhash.toUtf8()));
    }
    void aUserhashDestinationWithNoStoredUserhashNeverUploadsAnonymously() {
        CatboxFixture f;
        const auto result = f.upload("a.png", "png", f.destination(catbox::catboxId, {{"useUserhash", true}}));
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("credential_setup_required"));
        QCOMPARE(f.uploads().size(), 0);
    }
    void testConnectionUploadsNothing() {
        CatboxFixture f;
        QJsonObject result;
        Error error;
        f.catboxHost.testDestination(f.destination(catbox::catboxId), [&](QJsonObject r, Error e) { result = r; error = e; });
        QVERIFY2(!error, qPrintable(error.code + ": " + error.message));
        QVERIFY(result["reachable"].toBool());
        QCOMPARE(result["uploaded"].toBool(true), false);
        QCOMPARE(result["userhash"].toString(), QString("anonymous"));
        // With a userhash destination: its shape is checked; a missing one is reported, not sent.
        f.catboxHost.testDestination(f.destination(catbox::catboxId, {{"useUserhash", true}}), [&](QJsonObject r, Error e) { result = r; error = e; });
        QCOMPARE(error.code, QString("credential_setup_required"));
        QCOMPARE(result["userhash"].toString(), QString("missing"));
        f.storeUserhash();
        f.catboxHost.testDestination(f.destination(catbox::catboxId, {{"useUserhash", true}}), [&](QJsonObject r, Error e) { result = r; error = e; });
        QVERIFY(!error);
        QCOMPARE(result["userhash"].toString(), QString("format_ok"));
        f.litterboxHost.testDestination(f.destination(catbox::litterboxId, {{"expiry", "1h"}}), [&](QJsonObject r, Error e) { result = r; error = e; });
        QVERIFY(!error);
        QCOMPARE(result["expiry"].toString(), QString("1h"));
        // Only the front page was asked for: no upload, no deletion.
        QCOMPARE(f.uploads().size(), 0);
        QCOMPARE(f.state()["deletes"].toArray().size(), 0);
        for (const auto& request : f.state()["requests"].toArray()) {
            const auto line = request.toString();
            QVERIFY2(line == "GET /" || line.startsWith("GET /__state") || line.startsWith("POST /__"), qPrintable(line));
        }
        // An unreachable service fails the test without a request anywhere else.
        auto away = f.destination(catbox::catboxId);
        away.settings["apiUrl"] = "http://127.0.0.1:9/user/api.php";
        f.catboxHost.testDestination(away, [&](QJsonObject r, Error e) { result = r; error = e; });
        QCOMPARE(error.code, QString("catbox_connect_failed"));
        QCOMPARE(result["reachable"].toBool(true), false);
    }
};
QTEST_GUILESS_MAIN(CatboxIntegrationTest)
#include "test_catbox_integration.moc"
