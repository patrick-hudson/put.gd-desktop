// Catbox and Litterbox: the production provider and putgd-catbox-worker against the scripted
// loopback stand-in, and History deletion through the real operation and history services.
// Synthetic userhash and payloads only; nothing here reaches the real services.
#include "fixtures/U2Fixtures.h"
#include "fixtures/HttpControl.h"
#include "fixtures/Waits.h"
#include "storage/catbox/CatboxProvider.h"
#include "storage/http/HttpProvider.h"
#include <QCryptographicHash>
#include <QDirIterator>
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
        auto& host = provider(target.providerId);
        NameCheck check;
        host.checkName(target, artifact.name, [&](NameCheck result) { check = result; });
        if (check.status != "absent") return {"failed", {}, check.error};
        UploadRequest request{target, artifact, artifact.name, "publication-" + artifact.id, "absent", check.objectReference, check.concurrencyToken, {}};
        UploadResult out;
        host.upload(request, [&](UploadResult result) { out = result; });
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
    // Whether the userhash is in any file under `root`: configuration, journals, History, artifacts.
    bool userhashOnDisk(const QString& root) {
        QDirIterator files(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            QFile file(files.next());
            if (file.open(QIODevice::ReadOnly) && file.readAll().contains(userhash.toUtf8())) return true;
        }
        return false;
    }
};
}
class CatboxIntegrationTest : public QObject {
    Q_OBJECT
    static QJsonObject configuration(CatboxFixture& f, const QString& provider, const QJsonObject& extra = {}) {
        auto doc = putgd::test::configuration(f.directory.path());
        auto naming = doc["naming"].toObject();
        naming["mode"] = "original";
        doc["naming"] = naming;
        // Keychain mode with no entry: a stored userhash comes only from the session cache the
        // fixture fills, so the test proves the resident never writes it anywhere.
        doc["profiles"] = QJsonArray{QJsonObject{{"id", "fixture-profile"}, {"label", catbox::serviceName(provider)}, {"provider", provider},
                                                 {"settings", f.settings(provider, extra)}, {"credentials", QJsonObject{{"mode", "session"}, {"reference", QJsonValue::Null}}}}};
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
    void anonymousCatboxUploadCarriesNoUserhashAndCannotBeDeleted() {
        CatboxFixture f;
        const auto target = f.destination(catbox::catboxId);
        const auto result = f.upload(f.artifact("shot one.png", "\x89PNG synthetic bytes"), target);
        QVERIFY2(result.status == "uploaded", qPrintable(result.error.code + ": " + result.error.message));
        QVERIFY(result.receipt.directUrl.startsWith(f.base + "/"));
        QVERIFY(result.receipt.directUrl.endsWith(".png"));
        QCOMPARE(f.fetch(result.receipt.directUrl).second, QByteArray("\x89PNG synthetic bytes"));
        const auto uploads = f.uploads();
        QCOMPARE(uploads.size(), 1);
        QVERIFY(uploads[0].toObject()["userhash"].isNull());
        QCOMPARE(uploads[0].toObject()["reqtype"].toString(), QString("fileupload"));
        QCOMPARE(uploads[0].toObject()["mime"].toString(), QString("image/png"));
        // The host keeps only the extension; the sent name is plain ASCII.
        QCOMPARE(uploads[0].toObject()["filename"].toString(), QString("shot_one.png"));
        QCOMPARE(result.receipt.objectReference["userhash"].toBool(true), false);
        const auto caps = f.catboxHost.receiptCapabilities(result.receipt);
        QVERIFY(!caps.remove);
        QVERIFY(!caps.safeRemoval());
        QVERIFY(caps.removeUnavailable.contains("anonymously"));
        // A userhash added later doesn't make an anonymous file deletable.
        auto later = result.receipt;
        later.destination.settings["useUserhash"] = true;
        QVERIFY(!f.catboxHost.receiptCapabilities(later).remove);
    }
    void userhashUploadIsDeletedFromHistory() {
        CatboxFixture f;
        ProviderRegistry registry;
        auto provider = std::make_shared<CatboxProvider>(f.credentials, catbox::catboxId);
        registry.add(catbox::catboxId, provider);
        SettingsService settings(f.directory.filePath("config.json"), [&](auto id, auto value) { return registry.validate(id, value); });
        const auto saved = settings.save(configuration(f, catbox::catboxId, {{"useUserhash", true}}), {});
        QVERIFY2(saved, qPrintable(saved.error.code + ": " + saved.error.message));
        f.storeUserhash();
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
        QVERIFY(item.receipt.objectReference["userhash"].toBool());
        QCOMPARE(f.uploads()[0].toObject()["userhash"].toString(), userhash);
        QCOMPARE(f.fetch(item.receipt.directUrl).second, QByteArray("synthetic report"));
        QJsonObject preparation;
        history.prepareDelete({item.artifact.id}, [&](Error e, QJsonObject data) { QVERIFY2(!e, qPrintable(e.code + ": " + e.message)); preparation = data; });
        PUTGD_TRY_VERIFY(!preparation.isEmpty());
        QVERIFY(preparation["targets"].toArray()[0].toObject()["effect"].toString().contains("userhash"));
        bool confirmed = false;
        history.deleteConfirmed({item.artifact.id}, preparation["acknowledgement"].toString(), [&](Error e, QJsonObject) { QVERIFY2(!e, qPrintable(e.code + ": " + e.message)); confirmed = true; });
        PUTGD_TRY_VERIFY(confirmed);
        PUTGD_TRY_COMPARE_WITH_TIMEOUT(HistoryStore(operations.databasePath()).detail(item.artifact.id)["remoteStatus"].toString(), QString("removed"), 20000);
        const auto deletes = f.state()["deletes"].toArray();
        QCOMPARE(deletes.size(), 1);
        QCOMPARE(deletes[0].toObject()["userhash"].toString(), userhash);
        QCOMPARE(deletes[0].toObject()["files"].toArray()[0].toString(), catbox::fileNameOfLink(item.receipt.directUrl));
        QCOMPARE(f.fetch(item.receipt.directUrl).first, 404);
        // The userhash is in no file the resident wrote: configuration, journals, History, artifacts.
        QVERIFY(!f.userhashOnDisk(f.directory.path()));
    }
    void aDeletionCatboxRefusesFailsAndSaysWhy() {
        CatboxFixture f;
        f.storeUserhash();
        const auto target = f.destination(catbox::catboxId, {{"useUserhash", true}});
        const auto uploaded = f.upload(f.artifact("a.png", "png bytes"), target);
        QCOMPARE(uploaded.status, QString("uploaded"));
        // Another userhash now: Catbox refuses, nothing is deleted, the message says what to check.
        f.storeUserhash("fixture-profile", "AnotherSyntheticHash99");
        DeleteResult out;
        f.catboxHost.remove({"delete-1", uploaded.receipt, {}, {}}, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); }, [&](DeleteResult r) { out = r; });
        QCOMPARE(out.status, QString("failed"));
        QVERIFY2(out.error.code == "catbox_request_refused", qPrintable(out.error.code + ": " + out.error.message + " " + QJsonDocument(uploaded.receipt.destination.settings).toJson(QJsonDocument::Compact)));
        QVERIFY2(out.error.message.contains("userhash in Destinations"), qPrintable(out.error.message));
        QCOMPARE(f.fetch(uploaded.receipt.directUrl).first, 200);
        // A 2xx reply that isn't Catbox's confirmation (an empty body, a proxy's page) is no deletion.
        f.storeUserhash();
        for (const auto& body : {QString(), QString("<html>OK</html>"), QString("Files not successfully deleted.")}) {
            f.rules({{{"call", "delete"}, {"status", 200}, {"body", body}}});
            f.catboxHost.remove({"delete-2", uploaded.receipt, {}, {}}, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); }, [&](DeleteResult r) { out = r; });
            QCOMPARE(out.status, QString("unknown"));
            QCOMPARE(out.error.code, QString("catbox_outcome_unknown"));
        }
        QCOMPARE(f.fetch(uploaded.receipt.directUrl).first, 200);
    }
    // A long name is shortened in its stem: the extension sent is the one the rules checked.
    void aLongNameKeepsItsExtension() {
        CatboxFixture f;
        const auto result = f.upload(f.artifact(QString(300, 'a') + ".png", "png"), f.destination(catbox::catboxId));
        QVERIFY2(result.status == "uploaded", qPrintable(result.error.message));
        const auto sent = f.uploads()[0].toObject()["filename"].toString();
        QVERIFY(sent.endsWith(".png"));
        QVERIFY(sent.size() <= 200);
        QVERIFY(result.receipt.directUrl.endsWith(".png"));
        // Once stored, the upload is the file at that address, whatever nonce it began with.
        const auto key = f.catboxHost.serializationKey(f.destination(catbox::catboxId), result.receipt.objectReference, "x.png");
        QVERIFY(key.endsWith("#" + result.receipt.directUrl));
    }
    void litterboxSendsEachExpiryAndRecordsIt_data() {
        QTest::addColumn<QString>("expiry");
        QTest::addColumn<int>("seconds");
        QTest::newRow("1h") << QString("1h") << 3600;
        QTest::newRow("12h") << QString("12h") << 12 * 3600;
        QTest::newRow("24h") << QString("24h") << 24 * 3600;
        QTest::newRow("72h") << QString("72h") << 72 * 3600;
    }
    void litterboxSendsEachExpiryAndRecordsIt() {
        QFETCH(QString, expiry);
        QFETCH(int, seconds);
        CatboxFixture f;
        // A stored userhash is never sent to Litterbox.
        f.storeUserhash();
        const auto before = QDateTime::currentDateTimeUtc();
        const auto result = f.upload(f.artifact("clip.mp4", "synthetic video", "video/mp4"), f.destination(catbox::litterboxId, {{"expiry", expiry}}));
        QVERIFY2(result.status == "uploaded", qPrintable(result.error.code + ": " + result.error.message));
        const auto sent = f.uploads()[0].toObject();
        QCOMPARE(sent["time"].toString(), expiry);
        QVERIFY(sent["userhash"].isNull());
        QCOMPARE(sent["service"].toString(), QString("litterbox"));
        QCOMPARE(result.receipt.objectReference["expiry"].toString(), expiry);
        const auto expires = QDateTime::fromString(result.receipt.objectReference["linkExpiresAt"].toString(), Qt::ISODateWithMs);
        QCOMPARE(result.receipt.objectReference["linkRenewable"].toBool(true), false);
        QVERIFY(expires.isValid());
        QVERIFY(qAbs(before.secsTo(expires) - seconds) <= 60);
        const auto caps = f.litterboxHost.receiptCapabilities(result.receipt);
        QVERIFY(!caps.remove);
        QVERIFY(caps.removeUnavailable.contains("can't be deleted early"));
    }
    void refusedTypesNeverStartARequest_data() {
        QTest::addColumn<QString>("provider");
        QTest::addColumn<QString>("name");
        for (const auto& provider : {catbox::catboxId, catbox::litterboxId})
            for (const auto& name : {"setup.exe", "saver.scr", "panel.cpl", "letter.doc", "letter.DOCX", "macro.docm", "app.jar"})
                QTest::newRow(qPrintable(provider + "/" + name)) << provider << QString(name);
    }
    void refusedTypesNeverStartARequest() {
        QFETCH(QString, provider);
        QFETCH(QString, name);
        CatboxFixture f;
        const auto result = f.upload(f.artifact(name, "synthetic", "application/octet-stream"), f.destination(provider));
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("destination_type_unsupported"));
        QVERIFY2(result.error.message.contains(catbox::serviceName(provider) + " doesn't accept ."), qPrintable(result.error.message));
        QCOMPARE(f.uploads().size(), 0);
        for (const auto& request : f.state()["requests"].toArray()) QVERIFY2(!request.toString().contains("api.php"), qPrintable(request.toString()));
    }
    void filesOverTheHostsLimitNeverStartARequest_data() {
        QTest::addColumn<QString>("provider");
        QTest::addColumn<QString>("name");
        QTest::addColumn<qint64>("bytes");
        QTest::addColumn<bool>("refused");
        QTest::newRow("catbox gif over 20 MB") << catbox::catboxId << QString("anim.gif") << catbox::catboxGifMaximumBytes + 1 << true;
        QTest::newRow("catbox gif at 20 MB") << catbox::catboxId << QString("anim.gif") << catbox::catboxGifMaximumBytes << false;
        QTest::newRow("catbox mp4 over 200 MB") << catbox::catboxId << QString("clip.mp4") << catbox::catboxMaximumBytes + 1 << true;
        QTest::newRow("litterbox gif at 900 MB") << catbox::litterboxId << QString("anim.gif") << 900LL * 1024 * 1024 << false;
        QTest::newRow("litterbox over 1 GB") << catbox::litterboxId << QString("clip.mp4") << catbox::litterboxMaximumBytes + 1 << true;
    }
    void filesOverTheHostsLimitNeverStartARequest() {
        QFETCH(QString, provider);
        QFETCH(QString, name);
        QFETCH(qint64, bytes);
        QFETCH(bool, refused);
        CatboxFixture f;
        const auto caps = f.provider(provider).capabilities(f.destination(provider));
        const auto problem = caps.fileProblem(name, bytes, catbox::serviceName(provider));
        QCOMPARE(bool(problem), refused);
        if (!refused) return;
        QCOMPARE(problem.code, QString("destination_object_too_large"));
        QVERIFY2(problem.message.contains(catbox::serviceName(provider) + " accepts"), qPrintable(problem.message));
        // The provider refuses before its helper starts: a small file that says it is this big.
        auto artifact = f.artifact(name, "small synthetic stand-in");
        artifact.bytes = bytes;
        const auto result = f.upload(artifact, f.destination(provider));
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("destination_object_too_large"));
        QCOMPARE(f.uploads().size(), 0);
    }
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
        const auto result = f.upload(f.artifact("a.png", "png"), f.destination(catbox::catboxId));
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
        auto result = f.upload(f.artifact("a.png", "png"), f.destination(catbox::catboxId));
        QCOMPARE(result.status, QString("unknown"));
        QCOMPARE(result.error.code, QString("catbox_outcome_unknown"));
        f.rules({{{"call", "upload"}, {"status", 412}, {"body", "File type not allowed."}}});
        result = f.upload(f.artifact("b.png", "png"), f.destination(catbox::catboxId));
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("catbox_request_refused"));
        QVERIFY(result.error.message.contains("File type not allowed."));
        f.rules({{{"call", "upload"}, {"status", 502}}});
        result = f.upload(f.artifact("c.png", "png"), f.destination(catbox::catboxId));
        QCOMPARE(result.status, QString("unknown"));
    }
    void theUserhashNeverReachesAMessageOrALink() {
        CatboxFixture f;
        f.storeUserhash();
        const auto target = f.destination(catbox::catboxId, {{"useUserhash", true}});
        // A host that repeats the userhash in its refusal.
        f.rules({{{"call", "upload"}, {"status", 412}, {"body", "Bad userhash " + userhash + " for this account"}}});
        auto result = f.upload(f.artifact("a.png", "png"), target);
        QCOMPARE(result.status, QString("failed"));
        QVERIFY2(!result.error.message.contains(userhash), qPrintable(result.error.message));
        QVERIFY(result.error.message.contains("[userhash]"));
        QVERIFY(!QJsonDocument(result.error.toJson()).toJson().contains(userhash.toUtf8()));
        // Or in a link it answers with.
        f.rules({{{"call", "upload"}, {"status", 200}, {"body", f.base + "/" + userhash + ".png"}, {"store", true}}});
        result = f.upload(f.artifact("b.png", "png"), target);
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
        const auto result = f.upload(f.artifact("a.png", "png"), f.destination(catbox::catboxId, {{"useUserhash", true}}));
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
    void neitherHostOffersAlbumsOrEncryptedLinks() {
        CatboxFixture f;
        for (const auto& id : {catbox::catboxId, catbox::litterboxId}) {
            const auto caps = f.provider(id).capabilities(f.destination(id));
            QVERIFY(!caps.pageUnavailable.isEmpty());
            QVERIFY(!caps.encryptUnavailable.isEmpty());
            QVERIFY(!caps.privateUploads);
            QVERIFY(caps.serverNamesObjects);
            const auto json = caps.toJson();
            QCOMPARE(json["pages"].toBool(true), false);
            QCOMPARE(json["encryptedLinks"].toBool(true), false);
            QCOMPARE(json["refusedTypes"].toArray().size(), catbox::refusedTypes().size());
        }
        // Only a Catbox destination with a userhash can delete at all.
        QVERIFY(!f.catboxHost.capabilities(f.destination(catbox::catboxId)).remove);
        QVERIFY(f.catboxHost.capabilities(f.destination(catbox::catboxId, {{"useUserhash", true}})).remove);
        QVERIFY(!f.litterboxHost.capabilities(f.destination(catbox::litterboxId)).remove);
    }
 // Albums are offered while one destination can show them; with only Catbox and Litterbox they say why.
 // The answer comes from each provider's pageUnavailable, so a later constrained host fits the same seam.
 void albumsNeedADestinationThatCanShowThem() {
  CatboxFixture f;
  ProviderRegistry registry;
  registry.add(catbox::catboxId, std::make_shared<CatboxProvider>(f.credentials, catbox::catboxId));
  registry.add(catbox::litterboxId, std::make_shared<CatboxProvider>(f.credentials, catbox::litterboxId));
  registry.add("custom-http", std::make_shared<HttpUploaderProvider>(f.credentials));
  SettingsService settings(f.directory.filePath("config.json"), [&](auto id, auto value) { return registry.validate(id, value); });
  auto doc = configuration(f, catbox::catboxId);
  auto profiles = doc["profiles"].toArray();
  profiles.append(QJsonObject{{"id", "litter"}, {"label", "Litterbox"}, {"provider", catbox::litterboxId}, {"settings", f.settings(catbox::litterboxId)},
                              {"credentials", QJsonObject{{"mode", "session"}, {"reference", QJsonValue::Null}}}});
  doc["profiles"] = profiles;
  QVERIFY(settings.save(doc, {}));
  Source source;
  OperationService operations(f.directory.filePath("data"), settings, registry, source);
  PUTGD_TRY_VERIFY(operations.ready());
  auto entry = operations.albumEntry();
  QCOMPARE(entry["available"].toBool(true), false);
  QCOMPARE(entry["reasonCode"].toString(), QString("page_unavailable"));
  QVERIFY2(entry["reason"].toString().contains("Add a destination that can show albums"), qPrintable(entry["reason"].toString()));
  QCOMPARE(operations.capabilities()["album"].toObject(), entry);
  // Every page destination says why it can't, from its own provider.
  for (const auto& value : operations.pageDestinations()) QVERIFY(value.toObject()["pageUnavailable"].toString().contains("serves HTML files as plain text"));
  // Encrypted links are refused the same way, from the provider's encryptUnavailable.
  QVERIFY(operations.encryptUnavailableFor("fixture-profile").contains("Catbox serves HTML files as plain text"));
  QVERIFY(operations.encryptUnavailableFor("litter").contains("Litterbox serves HTML files as plain text"));
  // A destination that can show albums brings them back.
  auto uploader = http::defaults();
  uploader["requestUrl"] = "https://files.example.test/upload";
  profiles.append(QJsonObject{{"id", "own"}, {"label", "Own server"}, {"provider", "custom-http"}, {"settings", uploader},
                              {"credentials", QJsonObject{{"mode", "session"}, {"reference", QJsonValue::Null}}}});
  doc["profiles"] = profiles;
  QVERIFY(settings.save(doc, settings.revision()));
  PUTGD_TRY_VERIFY(operations.albumEntry()["available"].toBool());
 }
};
QTEST_GUILESS_MAIN(CatboxIntegrationTest)
#include "test_catbox_integration.moc"
