// Uguu: the production provider and putgd-uguu-worker against the scripted loopback Uguu
// server, and an upload through the real operation and History services. Synthetic payloads
// only; nothing here reaches a real server.
#include "fixtures/U2Fixtures.h"
#include "fixtures/HttpControl.h"
#include "fixtures/Waits.h"
#include "storage/uguu/UguuProvider.h"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QUuid>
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
    Artifact artifact(const QString& name, const QByteArray& bytes, const QString& mime = "image/png") {
        Artifact out;
        out.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        out.path = fixture(directory.path(), out.id, bytes);
        out.name = name;
        out.mime = mime;
        out.category = mime.startsWith("image/") ? "images" : "files";
        out.bytes = bytes.size();
        out.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        return out;
    }
    UploadResult upload(const Artifact& artifact, const Destination& target) {
        NameCheck check;
        uguu.checkName(target, artifact.name, [&](NameCheck result) { check = result; });
        if (check.status != "absent") return {"failed", {}, check.error};
        UploadRequest request{target, artifact, artifact.name, "publication-" + artifact.id, "absent", check.objectReference, check.concurrencyToken, {}};
        UploadResult out;
        uguu.upload(request, [&](UploadResult result) { out = result; });
        return out;
    }
    QPair<int, QByteArray> fetch(const QString& link) {
        const QUrl url(link);
        QTcpSocket socket;
        socket.connectToHost(url.host(), quint16(url.port()));
        if (!socket.waitForConnected(5000)) return {0, {}};
        socket.write("GET " + url.toEncoded(QUrl::RemoveScheme | QUrl::RemoveAuthority) + " HTTP/1.1\r\nHost: " + url.authority().toUtf8() + "\r\nConnection: close\r\n\r\n");
        QByteArray response;
        while (socket.waitForReadyRead(3000)) response += socket.readAll();
        response += socket.readAll();
        const auto boundary = response.indexOf("\r\n\r\n");
        return {response.mid(9, 3).toInt(), boundary < 0 ? QByteArray() : response.mid(boundary + 4)};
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
    static QJsonObject configuration(UguuFixture& f) {
        auto doc = putgd::test::configuration(f.directory.path());
        auto naming = doc["naming"].toObject();
        naming["mode"] = "original";
        doc["naming"] = naming;
        doc["profiles"] = QJsonArray{QJsonObject{{"id", "fixture-profile"}, {"label", "Uguu"}, {"provider", uguu::providerId},
                                                 {"settings", f.settings()}, {"credentials", QJsonObject{{"mode", "session"}, {"reference", QJsonValue::Null}}}}};
        auto actions = doc["actions"].toObject();
        for (const auto& key : Settings::actionNames()) {
            auto action = actions[key].toObject();
            action["profileId"] = "fixture-profile";
            actions[key] = action;
        }
        doc["actions"] = actions;
        return doc;
    }
    static Operation waitOperation(OperationService& operations, const QString& id) {
        Operation result;
        const bool terminal = waitFor([&] {
            HistoryStore store(operations.databasePath());
            result = store.operation(id);
            return QStringList{"completed", "partial", "failed", "cancelled"}.contains(result.stateName());
        }, 20000);
        if (!terminal) QTest::qFail("Operation did not reach a terminal state", __FILE__, __LINE__);
        return result;
    }
private slots:
    void anUploadRecordsTheServersLinkAndTheSameBytes() {
        UguuFixture f;
        const QByteArray bytes("\x89PNG synthetic uguu bytes");
        const auto result = f.upload(f.artifact("shot one.png", bytes), f.destination());
        QVERIFY2(result.status == "uploaded", qPrintable(result.error.code + ": " + result.error.message));
        QVERIFY(result.receipt.directUrl.startsWith(f.base + "/files/"));
        QVERIFY(result.receipt.directUrl.endsWith(".png"));
        QCOMPARE(f.fetch(result.receipt.directUrl).second, bytes);
        const auto uploads = f.uploads();
        QCOMPARE(uploads.size(), 1);
        // Uguu's own form field, and a plain ASCII name: the server keeps only its extension.
        QCOMPARE(uploads[0].toObject()["field"].toString(), QString("files[]"));
        QCOMPARE(uploads[0].toObject()["filename"].toString(), QString("shot_one.png"));
        QCOMPARE(uploads[0].toObject()["mime"].toString(), QString("image/png"));
        // A long name is shortened before its extension, which decides what the server accepts.
        const auto longName = f.upload(f.artifact(QString(250, 'n') + ".png", bytes), f.destination());
        QCOMPARE(longName.status, QString("uploaded"));
        const auto sentName = f.uploads()[1].toObject()["filename"].toString();
        QVERIFY2(sentName.endsWith(".png") && sentName.size() <= 200, qPrintable(sentName));
        QVERIFY(longName.receipt.directUrl.endsWith(".png"));
        QCOMPARE(uploads[0].toObject()["sha256"].toString(), QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()));
        QCOMPARE(result.receipt.objectReference["url"].toString(), result.receipt.directUrl);
        // History can never delete it, and says what to do instead.
        const auto caps = f.uguu.receiptCapabilities(result.receipt);
        QVERIFY(!caps.remove);
        QVERIFY(!caps.safeRemoval());
        QVERIFY(caps.removeUnavailable.contains("Delete it on your Uguu server"));
        DeleteResult removal;
        f.uguu.remove({"delete-1", result.receipt, {}, {}}, {}, [&](DeleteResult r) { removal = r; });
        QCOMPARE(removal.status, QString("failed"));
        QCOMPARE(removal.error.code, QString("delete_unsupported"));
        QCOMPARE(f.state()["requests"].toArray().last().toString(), QString("GET /__state"));
    }
    void aTypeTheServerRefusesFailsInItsOwnWords() {
        UguuFixture f;
        const auto result = f.upload(f.artifact("tool.exe", "MZ synthetic", "application/octet-stream"), f.destination());
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("uguu_type_refused"));
        QVERIFY2(result.error.message.contains("Filetype not allowed"), qPrintable(result.error.message));
        QVERIFY(result.error.message.contains("127.0.0.1"));
        QCOMPARE(f.state()["stored"].toArray().size(), 0);
    }
    void aFileOverTheServersLimitSaysTooLargeWithoutItsHtmlPage() {
        UguuFixture f;
        f.control("/__limit", {{"bytes", 64}}, true);
        const auto result = f.upload(f.artifact("big.png", QByteArray(4096, 'x')), f.destination());
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("uguu_too_large"));
        QVERIFY2(!result.error.message.contains('<'), qPrintable(result.error.message));
        QVERIFY(result.error.message.contains("HTTP 413"));
    }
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
        const auto result = f.upload(f.artifact("a.png", "png bytes"), f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_response_unusable"));
        QVERIFY(result.receipt.directUrl.isEmpty());
        QVERIFY2(!result.error.message.contains("elsewhere.example"), qPrintable(result.error.message));
    }
    void aLostReplyIsUnknownAndUguusOwnRefusalIsAFailure() {
        UguuFixture f;
        f.rules({{{"call", "upload"}, {"store", true}, {"drop", true}}});
        auto result = f.upload(f.artifact("a.png", "png"), f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_outcome_unknown"));
        // Uguu answers its rate limit with a 500 and its own JSON: refused, nothing stored.
        f.rules({{{"call", "upload"}, {"status", 500}, {"body", "{\"success\":false,\"errorcode\":500,\"description\":\"Rate limit, please wait 60 seconds before uploading again.\"}"}}});
        result = f.upload(f.artifact("b.png", "png"), f.destination());
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("uguu_rate_limited"));
        QVERIFY(result.error.message.contains("Rate limit, please wait 60 seconds"));
        // Uguu also answers in that JSON after it stored the file ("Failed to change file
        // permissions", HTTP 500): the outcome is unknown, never a plain failure.
        f.rules({{{"call", "upload"}, {"status", 500}, {"store", true}, {"body", "{\"success\":false,\"errorcode\":500,\"description\":\"Failed to change file permissions.\"}"}}});
        result = f.upload(f.artifact("p.png", "png"), f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_outcome_unknown"));
        QVERIFY(result.error.message.contains("Failed to change file permissions"));
        // A proxy's own "Rate limit" page is not Uguu's refusal: unknown too.
        f.rules({{{"call", "upload"}, {"status", 502}, {"store", true}, {"body", "Rate limit exceeded at the proxy"}, {"contentType", "text/plain"}}});
        result = f.upload(f.artifact("q.png", "png"), f.destination());
        QCOMPARE(result.status, QString("unknown"));
        // A gateway that gave up says nothing about what was stored.
        f.rules({{{"call", "upload"}, {"status", 502}, {"body", "<html>Bad Gateway</html>"}, {"contentType", "text/html"}}});
        result = f.upload(f.artifact("c.png", "png"), f.destination());
        QCOMPARE(result.status, QString("unknown"));
        // A redirect is never followed. Once the whole file was sent, it says nothing about what
        // the server kept, so the upload is unknown.
        f.rules({{{"call", "upload"}, {"status", 301}, {"body", ""}, {"store", true}}});
        result = f.upload(f.artifact("d.png", "png"), f.destination());
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("uguu_redirected"));
        QVERIFY(result.receipt.directUrl.isEmpty());
    }
    void anUnsetServerNeverStartsARequest() {
        UguuFixture f;
        const auto result = f.upload(f.artifact("a.png", "png"), f.destination({{"server", ""}}));
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("uguu_settings_invalid"));
        QCOMPARE(f.uploads().size(), 0);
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
    void neitherAlbumsNorEncryptedLinksAreOffered() {
        UguuFixture f;
        const auto caps = f.uguu.capabilities(f.destination()).toJson();
        QCOMPARE(caps["encryptedLinks"].toBool(true), false);
        QCOMPARE(caps["pages"].toBool(true), false);
        QVERIFY(caps["encryptUnavailable"].toString().contains(".html"));
        QVERIFY(!caps.contains("maximumObjectBytes") || caps["maximumObjectBytes"].toDouble() == 0);
    }
    void aCaptureUploadThroughTheResidentCompletesAndHistoryCantDeleteIt() {
        UguuFixture f;
        ProviderRegistry registry;
        auto provider = std::make_shared<UguuProvider>();
        registry.add(uguu::providerId, provider);
        SettingsService settings(f.directory.filePath("config.json"), [&](auto id, auto value) { return registry.validate(id, value); });
        const auto saved = settings.save(configuration(f), {});
        QVERIFY2(saved, qPrintable(saved.error.code + ": " + saved.error.message));
        Source source;
        source.payload.kind = "files";
        source.payload.files = {fixture(f.directory.path(), "report.txt", "synthetic report")};
        OperationService operations(f.directory.filePath("data"), settings, registry, source);
        HistoryService history(operations);
        PUTGD_TRY_VERIFY(operations.ready());
        QString id;
        operations.invoke("clipboard", [&](auto error, auto result) { QVERIFY(!error); id = result["operationId"].toString(); });
        PUTGD_TRY_VERIFY(!id.isEmpty());
        const auto operation = waitOperation(operations, id);
        QVERIFY2(operation.stateName() == "completed", qPrintable(operation.stateName() + " " + operation.items.value(0).error.code + ": " + operation.items.value(0).error.message));
        const auto item = operation.items[0];
        QCOMPARE(item.uploadStatus, QString("uploaded"));
        QCOMPARE(f.fetch(item.receipt.directUrl).second, QByteArray("synthetic report"));
        Error refused;
        bool answered = false;
        history.prepareDelete({item.artifact.id}, [&](Error e, QJsonObject) { refused = e; answered = true; });
        PUTGD_TRY_VERIFY(answered);
        QCOMPARE(refused.code, QString("unsupported_capability"));
        QVERIFY2(refused.message.contains("Uguu has no way"), qPrintable(refused.message));
        QCOMPARE(f.state()["stored"].toArray().size(), 1);
    }
};
QTEST_GUILESS_MAIN(UguuIntegrationTest)
#include "test_uguu_integration.moc"
