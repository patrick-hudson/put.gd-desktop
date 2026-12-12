// Uguu: the production provider and putgd-uguu-worker against the scripted loopback Uguu
// server. Synthetic payloads only.
#include "fixtures/FileHostUpload.h"
#include "fixtures/HttpControl.h"
#include "fixtures/Waits.h"
#include "storage/uguu/UguuProvider.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
using namespace putgd;
using namespace putgd::test;
namespace {
class UguuFixture {
public:
    QProcess process;
    QTemporaryDir directory;
    UguuProvider uguu;
    QString base;
    UguuFixture() {
        process.start("python3", {UGUU_FIXTURE_PATH});
        if (!process.waitForStarted() || !process.waitForReadyRead()) qFatal("fixture failed to start");
        base = "http://127.0.0.1:" + QString::fromUtf8(process.readLine()).trimmed();
        reset();
    }
    ~UguuFixture() { process.terminate(); process.waitForFinished(); }
    QJsonObject settings(const QJsonObject& extra = {}) const {
        auto s = uguu::defaults();
        s["server"] = base;
        s["requestTimeoutMs"] = putgd::test::scaled(8000);
        s["connectTimeoutMs"] = putgd::test::scaled(3000);
        for (auto it = extra.begin(); it != extra.end(); ++it) s[it.key()] = it.value();
        return s;
    }
    Destination destination(const QJsonObject& extra = {}) const {
        return {uguu::providerId, "fixture-profile", "revision-one", settings(extra), {{"mode", "session"}, {"reference", QJsonValue::Null}}};
    }
    QJsonObject control(const QString& path, const QJsonObject& value = {}, bool post = false) { return test::httpControl(base, path, value, post); }
    void reset() { control("/__reset", {}, true); }
    void rules(std::initializer_list<QJsonObject> list) { QJsonArray out; for (const auto& rule : list) out.append(rule); control("/__rules", {{"rules", out}}, true); }
    QJsonObject state() { return control("/__state"); }
    QJsonArray uploads() { return state()["uploads"].toArray(); }
    UploadResult upload(const QString& name, const QByteArray& bytes, const Destination& target) {
        return uploadPng(uguu, directory, name, bytes, target);
    }
    QPair<QJsonObject, Error> test(const Destination& target) {
        QJsonObject result;
        Error error;
        uguu.testDestination(target, [&](QJsonObject r, Error e) { result = r; error = e; });
        return {result, error};
    }
};
}
class UguuIntegrationTest : public QObject {
    Q_OBJECT
private slots:
    void untrustedRepliesAreNeverRecordedAsLinks_data() {
        QTest::addColumn<QString>("body");
        QTest::newRow("another host") << "{\"success\":true,\"files\":[{\"url\":\"https://elsewhere.example/abcdefgh.png\",\"size\":{size}}]}";
        QTest::newRow("query") << "{\"success\":true,\"files\":[{\"url\":\"{url}?x=1\",\"size\":{size}}]}";
        QTest::newRow("wrong size") << "{\"success\":true,\"files\":[{\"url\":\"{url}\",\"size\":1}]}";
        QTest::newRow("two files") << "{\"success\":true,\"files\":[{\"url\":\"{url}\"},{\"url\":\"{url}\"}]}";
        QTest::newRow("not json") << "{url}";
        QTest::newRow("no success") << "{\"files\":[{\"url\":\"{url}\"}]}";
        QTest::newRow("user info") << "{\"success\":true,\"files\":[{\"url\":\"http://user@127.0.0.1/files/abcdefgh.png\"}]}";
        QTest::newRow("path") << "{\"success\":true,\"files\":[{\"url\":\"{url}/../../etc\"}]}";
    }
    void untrustedRepliesAreNeverRecordedAsLinks() {
        QFETCH(QString, body);
        UguuFixture f;
        f.rules({{{"call", "upload"}, {"status", 200}, {"body", body}, {"store", true}}});
        const auto result = f.upload("a.png", "png bytes", f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_response_unusable"));
        QVERIFY(result.receipt.directUrl.isEmpty());
        QVERIFY2(!result.error.message.contains("elsewhere.example"), qPrintable(result.error.message));
    }
    void aLostReplyIsUnknownAndUguusOwnRefusalIsAFailure() {
        UguuFixture f;
        f.rules({{{"call", "upload"}, {"store", true}, {"drop", true}}});
        auto result = f.upload("a.png", "png", f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_outcome_unknown"));
        // Uguu answers its rate limit with a 500 and its own JSON: refused, nothing stored.
        f.rules({{{"call", "upload"}, {"status", 500}, {"body", "{\"success\":false,\"errorcode\":500,\"description\":\"Rate limit, please wait 60 seconds before uploading again.\"}"}}});
        result = f.upload("b.png", "png", f.destination());
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("uguu_rate_limited"));
        QVERIFY(result.error.message.contains("Rate limit, please wait 60 seconds"));
        // Uguu also answers in that JSON after it stored the file ("Failed to change file
        // permissions", HTTP 500): the outcome is unknown, never a plain failure.
        f.rules({{{"call", "upload"}, {"status", 500}, {"store", true}, {"body", "{\"success\":false,\"errorcode\":500,\"description\":\"Failed to change file permissions.\"}"}}});
        result = f.upload("p.png", "png", f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_outcome_unknown"));
        QVERIFY(result.error.message.contains("Failed to change file permissions"));
        // A proxy's own "Rate limit" page is not Uguu's refusal: unknown too.
        f.rules({{{"call", "upload"}, {"status", 502}, {"store", true}, {"body", "Rate limit exceeded at the proxy"}, {"contentType", "text/plain"}}});
        result = f.upload("q.png", "png", f.destination());
        QCOMPARE(result.status, QString("unknown"));
        // A gateway that gave up says nothing about what was stored.
        f.rules({{{"call", "upload"}, {"status", 502}, {"body", "<html>Bad Gateway</html>"}, {"contentType", "text/html"}}});
        result = f.upload("c.png", "png", f.destination());
        QCOMPARE(result.status, QString("unknown"));
        // A redirect is never followed. Once the whole file was sent, it says nothing about what
        // the server kept, so the upload is unknown.
        f.rules({{{"call", "upload"}, {"status", 301}, {"body", ""}, {"store", true}}});
        result = f.upload("d.png", "png", f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_redirected"));
        QVERIFY(result.receipt.directUrl.isEmpty());
    }
    void testConnectionUploadsNothing() {
        UguuFixture f;
        auto [result, error] = f.test(f.destination());
        QVERIFY2(!error, qPrintable(error.code + ": " + error.message));
        QVERIFY(result["reachable"].toBool());
        QVERIFY(result["uguu"].toBool());
        QCOMPARE(result["uploaded"].toBool(true), false);
        QCOMPARE(result["httpStatus"].toInt(), 400);
        // Something that answers, but not as Uguu.
        f.rules({{{"call", "probe"}, {"status", 200}, {"body", "<html>A blog</html>"}}});
        std::tie(result, error) = f.test(f.destination());
        QCOMPARE(error.code, QString("uguu_not_detected"));
        QCOMPARE(result["uguu"].toBool(true), false);
        // Another service's JSON refusal is not Uguu's.
        f.rules({{{"call", "probe"}, {"status", 401}, {"body", "{\"success\":false,\"errorcode\":401,\"description\":\"Unauthorized\"}"}, {"contentType", "application/json"}}});
        std::tie(result, error) = f.test(f.destination());
        QCOMPARE(error.code, QString("uguu_not_detected"));
        f.rules({{{"call", "probe"}, {"status", 301}, {"body", ""}}});
        std::tie(result, error) = f.test(f.destination());
        QCOMPARE(error.code, QString("uguu_redirected"));
        // Only the upload route was asked, and only with GET.
        QCOMPARE(f.uploads().size(), 0);
        for (const auto& request : f.state()["requests"].toArray()) {
            const auto line = request.toString();
            QVERIFY2(line == "GET /upload.php" || line.startsWith("GET /__state") || line.startsWith("POST /__"), qPrintable(line));
        }
        // An unreachable server fails the test.
        std::tie(result, error) = f.test(f.destination({{"server", "http://127.0.0.1:9"}}));
        QCOMPARE(error.code, QString("uguu_connect_failed"));
        QCOMPARE(result["reachable"].toBool(true), false);
    }
};
QTEST_GUILESS_MAIN(UguuIntegrationTest)
#include "test_uguu_integration.moc"
