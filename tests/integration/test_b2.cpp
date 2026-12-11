// Backblaze B2 native destination (#282) against the offline b2api v3 oracle.
#include "storage/b2/B2Provider.h"
#include "storage/worker/ProviderExchange.h"
#include "core/BuildInfo.h"
#include "fixtures/U2Fixtures.h"
#include "fixtures/ChildProcesses.h"
#include "fixtures/Waits.h"
#include "fixtures/HttpControl.h"
#include <csignal>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <future>
#include <thread>
using namespace putgd;
namespace {
constexpr qint64 mib = 1024 * 1024;
QByteArray synthetic(qint64 bytes, quint32 seed = 282) {
    QByteArray out(bytes, Qt::Uninitialized);
    quint32 x = seed;
    for (qint64 i = 0; i < bytes; ++i) { x = x * 1664525u + 1013904223u; out[i] = char(x >> 24); }
    return out;
}
class B2Fixture {
public:
    QProcess process;
    QTemporaryDir directory;
    CredentialStore credentials;
    B2Provider provider;
    QString base;
    Destination destination;
    explicit B2Fixture(b2::UploadPolicy policy = {6 * mib, 5 * mib}) : provider(credentials, policy) {
        process.start("python3", {B2_FIXTURE_PATH});
        if (!process.waitForStarted() || !process.waitForReadyRead()) qFatal("fixture failed to start");
        base = "http://127.0.0.1:" + QString::fromUtf8(process.readLine()).trimmed();
        auto settings = b2::defaults();
        settings["apiUrl"] = base;
        settings["bucket"] = "putgd-fixture-public";
        settings["objectPrefix"] = "prefix é";
        settings["requestTimeoutMs"] = 5000;
        settings["connectTimeoutMs"] = 1000;
        destination = {"backblaze-b2", "fixture-profile", "revision-one", settings, {{"mode", "session"}, {"reference", QJsonValue::Null}}};
        credentials.setSession(destination.profileId, {"PUTGD_SYNTHETIC_B2_KEY_ID", "putgd-synthetic-b2-application-key-not-real", {}});
    }
    ~B2Fixture() { process.terminate(); process.waitForFinished(); }
    QJsonObject control(const QString& path, const QJsonObject& value = {}, bool post = false) { return test::httpControl(base, path, value, post); }
    void reset(const QJsonObject& value = {}) { control("/__reset", value, true); }
    void rules(const QJsonArray& rules) { control("/__rules", {{"rules", rules}}, true); }
    QJsonObject state() { return control("/__state"); }
    QJsonArray events(const QString& call = {}) {
        QJsonArray out;
        for (const auto& e : state()["events"].toArray())
            if (call.isEmpty() || e.toObject()["call"] == call) out.append(e);
        return out;
    }
    QJsonArray versions(const QString& name = {}) {
        QJsonArray out;
        for (const auto& v : state()["versions"].toArray())
            if (name.isEmpty() || v.toObject()["fileName"] == name) out.append(v);
        return out;
    }
    template<class T, class F> T await(F start) {
        auto promise = std::make_shared<std::promise<T>>();
        auto future = promise->get_future();
        start([promise](T value) { promise->set_value(std::move(value)); });
        return future.get();
    }
    struct Journal {
        QList<QJsonObject> saved;
        void attach(UploadRequest& request) { request.checkpoint = [this](const QJsonObject& value, std::function<void(Error)> ack) { saved.append(value); ack({}); }; }
        QJsonObject last() const { return saved.isEmpty() ? QJsonObject{} : saved.last(); }
    };
    UploadRequest request(const QString& name = "a b.png", const QByteArray& bytes = "synthetic payload") {
        Artifact artifact;
        artifact.id = "synthetic-item";
        artifact.path = directory.filePath(name);
        artifact.name = name;
        artifact.mime = "image/png";
        artifact.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        artifact.bytes = bytes.size();
        QFile file(artifact.path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) qFatal("artifact fixture failed");
        file.close();
        const auto checked = await<NameCheck>([&](auto cb) { provider.checkName(destination, name, cb); });
        UploadRequest out{destination, artifact, name, "synthetic-operation/item", "absent", checked.objectReference, checked.concurrencyToken, std::make_shared<std::atomic_bool>(false)};
        return out;
    }
    UploadResult upload(const UploadRequest& r) { return await<UploadResult>([&](auto cb) { provider.upload(r, cb); }); }
    DeleteResult remove(const StorageReceipt& receipt, QJsonObject progress = {}, DurableCheckpoint save = {}) {
        if (!save) save = [](auto, auto ack) { ack({}); };
        return await<DeleteResult>([&](auto cb) { provider.remove({"synthetic-delete", receipt, progress, {}}, save, cb); });
    }
};
}
class B2Test : public QObject {
    Q_OBJECT
private slots:

    // Application keys never go to a plain-HTTP API endpoint.
    void plainHttpApiIsRefused() {
        auto s = b2::defaults();
        s["bucket"] = "putgd-fixture";
        QVERIFY(!b2::validateSettings(s));
        s["apiUrl"] = "http://api.backblazeb2.com";
        QVERIFY(b2::validateSettings(s));
    }
    // Each request runs in a new worker. A later one reuses the authorization an earlier one made
    // for this key and bucket, which the resident keeps in memory, so one file's name check, upload
    // and stat authorize once. A failed request drops it, and Test connection always authorizes.
    void laterWorkersReuseTheAuthorizationUntilARequestFails() {
        B2Fixture f;
        f.reset();
        const auto request = f.request();
        const auto uploaded = f.upload(request);
        QCOMPARE(uploaded.status, QString("uploaded"));
        const auto stat = f.await<StatResult>([&](auto cb) { f.provider.stat(uploaded.receipt, cb); });
        QCOMPARE(stat.status, QString("own"));
        // The account token never reaches a name check, receipt or stat that History keeps.
        for (const auto& kept : {QJsonDocument(request.objectReference).toJson(), QJsonDocument(uploaded.receipt.toJson()).toJson(), QJsonDocument(stat.receipt.toJson()).toJson()})
            QVERIFY(!kept.contains("account-token"));
        QCOMPARE(f.events("b2_authorize_account").size(), 1);
        QCOMPARE(f.events("b2_list_buckets").size(), 1);
        f.rules({QJsonObject{{"call", "b2_get_file_info"}, {"status", 401}, {"code", "unauthorized"}}});
        QCOMPARE(f.await<StatResult>([&](auto cb) { f.provider.stat(uploaded.receipt, cb); }).status, QString("unknown"));
        QCOMPARE(f.events("b2_authorize_account").size(), 1);
        QCOMPARE(f.await<StatResult>([&](auto cb) { f.provider.stat(uploaded.receipt, cb); }).status, QString("own"));
        QCOMPARE(f.events("b2_authorize_account").size(), 2);
        QCOMPARE(f.events("b2_list_buckets").size(), 2);
        const auto tested = f.await<std::pair<QJsonObject, Error>>([&](auto cb) {
            f.provider.testDestination(f.destination, [](auto, auto ack) { ack({}); }, [cb](QJsonObject value, Error e) { cb({std::move(value), std::move(e)}); });
        });
        QVERIFY2(!tested.second, qPrintable(tested.second.message));
        QVERIFY(!QJsonDocument(tested.first).toJson().contains("account-token"));
        QCOMPARE(f.events("b2_authorize_account").size(), 3);
        // No secret reaches the oracle's record.
        QVERIFY(!QJsonDocument(f.state()).toJson().contains("putgd-synthetic-b2-application-key"));
    }
    void singleUploadPublicLinkStatAndExactDeletion() {
        B2Fixture f;
        f.reset();
        auto request = f.request();
        QCOMPARE(request.objectReference["baseline"].toArray().size(), 0);
        const auto uploaded = f.upload(request);
        QCOMPARE(uploaded.status, QString("uploaded"));
        const auto key = QString("prefix é/a b.png");
        QCOMPARE(uploaded.receipt.objectReference["key"].toString(), key);
        const auto fileId = uploaded.receipt.objectReference["fileId"].toString();
        QVERIFY(!fileId.isEmpty());
        QCOMPARE(uploaded.receipt.concurrencyToken, fileId);
        QCOMPARE(uploaded.receipt.directUrl, f.base + "/file/putgd-fixture-public/prefix%20%C3%A9/a%20b.png");
        const auto upload = f.events("upload_file")[0].toObject();
        QCOMPARE(upload["name"].toString(), key);
        QCOMPARE(upload["info"].toObject()["putgd-publication"].toString(), QString("synthetic-operation/item"));
        QCOMPARE(upload["info"].toObject()["putgd-sha256"].toString(), request.artifact.sha256);
        QCOMPARE(upload["headers"].toObject()["content-type"].toString(), QString("image/png"));
        // Keys never reach the oracle's recorded headers, and only the authorize call carries Basic auth.
        QVERIFY(!QJsonDocument(f.state()).toJson().contains("putgd-synthetic-b2-application-key"));
        const auto stat = f.await<StatResult>([&](auto cb) { f.provider.stat(uploaded.receipt, cb); });
        QCOMPARE(stat.status, QString("own"));
        QCOMPARE(stat.receipt.objectReference, uploaded.receipt.objectReference);
        QStringList phases;
        const auto removed = f.remove(uploaded.receipt, {}, [&](auto progress, auto ack) { phases << progress["phase"].toString(); ack({}); });
        QCOMPARE(removed.status, QString("removed"));
        QCOMPARE(phases, QStringList({"delete_intent", "done"}));
        QCOMPARE(f.events("b2_delete_file_version")[0].toObject()["body"].toObject()["fileId"].toString(), fileId);
        QVERIFY(f.versions(key).isEmpty());
        QCOMPARE(f.remove(uploaded.receipt).status, QString("missing"));
    }
    void concurrentUploadOfTheSameNameIsACollisionAndOurCopyGoes() {
        B2Fixture f;
        f.reset();
        auto request = f.request("race.png");
        f.rules({QJsonObject{{"call", "upload_file"}, {"competitor", true}}});
        const auto result = f.upload(request);
        QCOMPARE(result.status, QString("collision"));
        QCOMPARE(result.error.code, QString("precondition_changed"));
        const auto left = f.versions("prefix é/race.png");
        QCOMPARE(left.size(), 1);
        QVERIFY(left[0].toObject()["fileId"].toString().startsWith("competitor-"));
    }
    // A name that holds a visible file meets the collision policy before any bytes go
    // up, even when the name check that chose it is stale.
    void existingFileIsACollisionBeforeAnyBytes() {
        B2Fixture f;
        f.reset();
        auto stale = f.request("taken.png");
        QCOMPARE(stale.objectReference["baseline"].toArray().size(), 0);
        auto first = stale;
        first.publicationId = "someone-else/item";
        QCOMPARE(f.upload(first).status, QString("uploaded"));
        const auto result = f.upload(stale);
        QCOMPARE(result.status, QString("collision"));
        QCOMPARE(result.error.code, QString("precondition_changed"));
        QCOMPARE(result.error.details["requestStage"].toString(), QString("before_upload"));
        QCOMPARE(f.events("upload_file").size(), 1);
        QCOMPARE(f.versions("prefix é/taken.png").size(), 1);
    }
    // Two uploads race for one name and each sees the other: both remove their own
    // copy and report collision, so no link points at bytes that are gone.
    void racersThatSeeEachOtherBothRemoveTheirCopies() {
        B2Fixture f;
        f.reset();
        auto a = f.request("race2.png");
        auto b = a;
        b.publicationId = "racing-operation/item";
        b.cancellation = std::make_shared<std::atomic_bool>(false);
        f.rules({QJsonObject{{"call", "upload_file"}, {"race", 2}, {"remaining", 2}}});
        UploadResult ra, rb;
        std::thread one([&] { ra = f.upload(a); });
        std::thread two([&] { rb = f.upload(b); });
        one.join();
        two.join();
        QCOMPARE(f.events("upload_file").size(), 2);
        for (const auto* result : {&ra, &rb}) {
            QCOMPARE(result->status, QString("collision"));
            QCOMPARE(result->error.code, QString("precondition_changed"));
            QVERIFY(result->error.details["exposedMs"].toDouble() >= 0);
            QVERIFY(result->receipt.directUrl.isEmpty());
        }
        QVERIFY(f.versions("prefix é/race2.png").isEmpty());
    }
    void overwriteIsRefused() {
        B2Fixture f;
        f.reset();
        auto request = f.request();
        request.condition = "match";
        const auto result = f.upload(request);
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("unsupported_capability"));
        QVERIFY(f.events("upload_file").isEmpty());
        QVERIFY(!f.provider.capabilities(f.destination).conditionalReplace);
    }
    void lostSingleUploadReplyIsRecoveredByItsPublicationIdentity() {
        B2Fixture f;
        f.reset();
        auto request = f.request("lost.png");
        f.rules({QJsonObject{{"call", "upload_file"}, {"store", true}}});
        const auto result = f.upload(request);
        QCOMPARE(result.status, QString("uploaded"));
        QCOMPARE(f.events("upload_file").size(), 1);
        QCOMPARE(f.versions("prefix é/lost.png").size(), 1);
    }
    void uncertainFinishResumesWithoutResendingParts() {
        B2Fixture f;
        f.reset();
        auto request = f.request("resume.bin", synthetic(11 * mib));
        B2Fixture::Journal journal;
        journal.attach(request);
        f.rules({QJsonObject{{"call", "b2_finish_large_file"}, {"status", 503}}});
        const auto first = f.upload(request);
        QCOMPARE(first.status, QString("unknown"));
        QVERIFY(journal.last()["uploadId"].isString());
        QCOMPARE(f.events("upload_part").size(), 3);
        request.resume = journal.last();
        const auto again = f.upload(request);
        QCOMPARE(again.status, QString("uploaded"));
        QCOMPARE(f.events("upload_part").size(), 3);
        QCOMPARE(f.events("b2_list_parts").size(), 1);
    }
    void failedPartCancelsTheLargeFile() {
        B2Fixture f;
        f.reset();
        auto request = f.request("denied.bin", synthetic(11 * mib));
        B2Fixture::Journal journal;
        journal.attach(request);
        f.rules({QJsonObject{{"call", "upload_part"}, {"partNumber", 2}, {"status", 401}, {"code", "unauthorized"}}});
        const auto result = f.upload(request);
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("b2_permission_denied"));
        QCOMPARE(result.error.details["partNumber"].toInt(), 2);
        QCOMPARE(f.events("b2_cancel_large_file").size(), 1);
        QVERIFY(f.versions("prefix é/denied.bin").isEmpty());
        QVERIFY(journal.last().isEmpty());
    }
    // #1792. Lent upload slots carry extra parts of one large file at once, each on its own
    // connection and part URL; the finish still lists the SHA-1s in part order, so the stored
    // file is the artifact. Without a loan, parts go one at a time as before. The fixture holds
    // each part until all four are in flight: at a fixed byte pace the short last part could
    // finish before a lane slowed by a busy machine had started (#1318).
    void largeFileSendsPartsOnLentSlots() {
        B2Fixture f;
        f.reset({{"partsTogether", b2::maximumPartLanes}});
        const auto bytes = synthetic(16 * mib, 1792);
        auto request = f.request("lanes.bin", bytes);
        std::atomic_int asked{-1};
        request.extraLanes = [&asked](int wanted) { asked = wanted; return wanted; };
        const auto result = f.upload(request);
        QVERIFY2(result.status == "uploaded", qPrintable(result.status + " " + result.error.code + " " + result.error.message));
        QCOMPARE(asked.load(), b2::maximumPartLanes - 1);
        QCOMPARE(f.state()["maxPartsInFlight"].toInt(), b2::maximumPartLanes);
        QCOMPARE(f.events("upload_part").size(), 4);
        QCOMPARE(f.events("b2_get_upload_part_url").size(), 4);
        const auto stored = f.versions("prefix é/lanes.bin");
        QCOMPARE(stored.size(), 1);
        QCOMPARE(qint64(stored[0].toObject()["contentLength"].toDouble()), bytes.size());
    }
    // The first part error stops every lane, cutting parts still in flight, and only then is
    // the large file cancelled: nothing unfinished is left, and the error names that part.
    // The fixture holds part 4 until all four parts are in flight, then refuses it, and holds
    // parts 1 to 3 until the large file is cancelled: a fixed byte pace let the short part 4
    // finish before a lane slowed by a busy machine had started (#1318).
    void partErrorStopsEveryLaneBeforeTheCancel() {
        B2Fixture f;
        f.reset({{"partsTogether", b2::maximumPartLanes}, {"holdParts", QJsonArray{1, 2, 3}}});
        auto request = f.request("lane-error.bin", synthetic(16 * mib + 512 * 1024, 1793));
        request.extraLanes = [](int wanted) { return wanted; };
        f.rules({QJsonObject{{"call", "upload_part"}, {"partNumber", 4}, {"status", 401}, {"code", "unauthorized"}}});
        QElapsedTimer clock;
        clock.start();
        const auto result = f.upload(request);
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("b2_permission_denied"));
        QCOMPARE(result.error.details["partNumber"].toInt(), 4);
        // Parts 1 to 3 end only when cut: waiting for them would last the fixture's 10 s hold.
        QVERIFY2(clock.elapsed() < 4000 * test::timeScale(), qPrintable(QString::number(clock.elapsed())));
        QCOMPARE(f.state()["maxPartsInFlight"].toInt(), b2::maximumPartLanes);
        QCOMPARE(f.events("upload_part").size(), 1);
        QCOMPARE(f.events("b2_cancel_large_file").size(), 1);
        QCOMPARE(f.events("b2_finish_large_file").size(), 0);
        QVERIFY(f.versions("prefix é/lane-error.bin").isEmpty());
    }
    // Cancel cuts every lane's part in flight and cancels the large file. The fixture holds
    // every part until the large file is cancelled, and the cancel comes once all four are in
    // flight: a cancel at a fixed time, with parts read at a fixed byte pace, could come before
    // a lane slowed by a busy machine had started, or after the short last part had ended (#1318).
    void cancelStopsEveryLaneAndCancelsTheLargeFile() {
        B2Fixture f;
        f.reset({{"holdParts", QJsonArray{1, 2, 3, 4}}});
        auto request = f.request("lane-cancel.bin", synthetic(16 * mib, 1794));
        request.extraLanes = [](int wanted) { return wanted; };
        UploadResult result;
        std::thread uploader([&] { result = f.upload(request); });
        const bool together = test::waitFor([&] { return f.state()["partsInFlight"].toInt() == b2::maximumPartLanes; });
        request.cancellation->store(true);
        uploader.join();
        QVERIFY(together);
        QCOMPARE(result.status, QString("failed"));
        QCOMPARE(result.error.code, QString("cancelled"));
        QCOMPARE(f.state()["maxPartsInFlight"].toInt(), b2::maximumPartLanes);
        // No part ran to its end: every lane was cut.
        QVERIFY(f.events("upload_part").isEmpty());
        QCOMPARE(f.events("b2_cancel_large_file").size(), 1);
        QCOMPARE(f.events("b2_finish_large_file").size(), 0);
        QVERIFY(f.versions("prefix é/lane-cancel.bin").isEmpty());
    }
    void authorizedLinksCarryATokenForExactlyTheName() {
        B2Fixture f;
        f.reset();
        f.destination.settings["bucket"] = "putgd-fixture-private";
        f.destination.settings["linkMode"] = "authorized";
        f.destination.settings["linkValidityDays"] = 3;
        const auto uploaded = f.upload(f.request("private.png"));
        QCOMPARE(uploaded.status, QString("uploaded"));
        QVERIFY(uploaded.receipt.directUrl.endsWith("/file/putgd-fixture-private/prefix%20%C3%A9/private.png?Authorization=dl%3Aprefix%20%C3%A9%2Fprivate.png"));
        const auto expires = QDateTime::fromString(uploaded.receipt.objectReference["linkExpiresAt"].toString(), Qt::ISODateWithMs);
        QVERIFY(qAbs(QDateTime::currentDateTimeUtc().secsTo(expires) - 3 * 86400) < 120);
        const auto auth = f.events("b2_get_download_authorization")[0].toObject()["body"].toObject();
        QCOMPARE(auth["fileNamePrefix"].toString(), QString("prefix é/private.png"));
        QCOMPARE(auth["validDurationInSeconds"].toInt(), 3 * 86400);
        auto expired=uploaded.receipt;expired.objectReference["linkExpiresAt"]="2000-01-01T00:00:00.000Z";
        const auto fresh=f.await<StatResult>([&](auto cb){f.provider.refreshLink(expired,cb);});
        QCOMPARE(fresh.status,QString("own"));QVERIFY(!fresh.error);
        QCOMPARE(fresh.receipt.destination.toJson(),expired.destination.toJson());
        auto original=expired.objectReference,renewed=fresh.receipt.objectReference;original.remove("linkExpiresAt");renewed.remove("linkExpiresAt");QCOMPARE(original,renewed);
        QVERIFY(QDateTime::fromString(fresh.receipt.objectReference["linkExpiresAt"].toString(),Qt::ISODateWithMs)>QDateTime::currentDateTimeUtc());
        QCOMPARE(f.events("b2_get_download_authorization").size(),2);
        // A retained old version is not proof that a filename-based link still serves it.
        const auto recorded=f.versions().first().toObject();auto replacement=recorded;replacement["fileId"]="newer-foreign-version";replacement["fileInfo"]=QJsonObject{};
        f.reset({{"versions",QJsonArray{recorded,replacement}}});
        const auto refused=f.await<StatResult>([&](auto cb){f.provider.refreshLink(expired,cb);});
        QCOMPARE(refused.status,QString("foreign"));QVERIFY(f.events("b2_get_download_authorization").isEmpty());
    }
    // Test upload and link opens its authorized link, but the journal and the result keep it
    // without the download token (#1680).
    void authorizedLinkTestKeepsNoTokenInItsJournal() {
        B2Fixture f;
        f.reset();
        f.destination.settings["bucket"] = "putgd-fixture-private";
        f.destination.settings["linkMode"] = "authorized";
        QJsonArray journal;
        const auto tested = f.await<std::pair<QJsonObject, Error>>([&](auto cb) {
            f.provider.testDestination(f.destination, [&journal](auto value, auto ack) { journal.append(value); ack({}); },
                                       [cb](QJsonObject value, Error e) { cb({std::move(value), std::move(e)}); });
        });
        QVERIFY2(!tested.second, qPrintable(tested.second.message));
        QVERIFY(tested.first["publicReachable"].toBool());
        QCOMPARE(tested.first["cleanupStatus"].toString(), QString("removed"));
        QVERIFY(!journal.isEmpty());
        QVERIFY(!f.events("b2_get_download_authorization").isEmpty());
        for (const auto& written : {QJsonDocument(journal).toJson(), QJsonDocument(tested.first).toJson()})
            QVERIFY(!written.contains("Authorization="));
    }
    // #1690: whatever Test upload and link may have left in the bucket, its journal names it. The
    // synthetic upload is recorded before it is sent and sent once: after an unclear reply (no
    // reply, or a success without a file ID) it stays unknown, never "failed", instead of storing
    // a second version nothing records. The large-file probe records its name and file ID; a
    // start without a file ID is unknown, and a refused cancel is not taken for done.
    void testJournalNamesWhatAnUnclearStepMayHaveLeft_data() {
        QTest::addColumn<QJsonArray>("faults");QTest::addColumn<QString>("uploadStatus");QTest::addColumn<QString>("largeStart");QTest::addColumn<QString>("cancel");
        QTest::newRow("upload-reply-lost") << QJsonArray{QJsonObject{{"call", "upload_file"}, {"drop", true}}} << QString("unknown") << QString() << QString();
        QTest::newRow("upload-reply-lost-lookup-failed")
            << QJsonArray{QJsonObject{{"call", "upload_file"}, {"store", true}}, QJsonObject{{"call", "b2_list_file_versions"}, {"status", 500}, {"after", 2}, {"remaining", 10}}}
            << QString("unknown") << QString() << QString();
        QTest::newRow("upload-without-file-id") << QJsonArray{QJsonObject{{"call", "upload_file"}, {"noFileId", true}}} << QString("unknown") << QString() << QString();
        QTest::newRow("large-start-without-file-id") << QJsonArray{QJsonObject{{"call", "b2_start_large_file"}, {"noFileId", true}}} << QString("uploaded") << QString("unknown") << QString();
        QTest::newRow("large-cancel-refused") << QJsonArray{QJsonObject{{"call", "b2_cancel_large_file"}, {"status", 400}, {"code", "bad_request"}}}
            << QString("uploaded") << QString("ok") << QString("not_confirmed");
    }
    void testJournalNamesWhatAnUnclearStepMayHaveLeft() {
        QFETCH(QJsonArray, faults);QFETCH(QString, uploadStatus);QFETCH(QString, largeStart);QFETCH(QString, cancel);
        B2Fixture f;
        f.reset();
        f.rules(faults);
        QJsonArray journal;
        const auto tested = f.await<std::pair<QJsonObject, Error>>([&](auto cb) {
            f.provider.testDestination(f.destination, [&journal](auto value, auto ack) { journal.append(value); ack({}); },
                                       [cb](QJsonObject value, Error e) { cb({std::move(value), std::move(e)}); });
        });
        QVERIFY(tested.second);
        QCOMPARE(tested.first["uploadStatus"].toString(), uploadStatus);
        const auto intent = journal.first().toObject();
        QCOMPARE(intent["phase"].toString(), QString("synthetic_upload_intent"));
        QVERIFY(intent["objectReference"].toObject()["key"].toString().contains("putgd-test-"));
        QCOMPARE(f.events("upload_file").size(), 1);
        if (largeStart.isEmpty()) return;
        const auto large = tested.first["largeFile"].toObject();
        QCOMPARE(large["start"].toString(), largeStart);
        bool intended = false, started = false;
        for (const auto& value : journal) {
            intended = intended || (value.toObject()["phase"] == "synthetic_large_intent" && value.toObject()["name"].toString().contains("putgd-test-large-"));
            started = started || (value.toObject()["phase"] == "synthetic_large_started" && !value.toObject()["fileId"].toString().isEmpty());
        }
        QVERIFY(intended);
        QCOMPARE(started, largeStart == "ok");
        QCOMPARE(large["cancel"].toString(), cancel);
        // The unfinished large file is still there, and the journal names it.
        QVERIFY(f.versions().size() == 1 && f.versions()[0].toObject()["action"] == "start");
    }
    // #1602, review of #1603. Copy Link renews an expired authorized link and its request
    // stalls, holding the file; a deletion of the same file waits behind it. Quit kills the
    // renewal's helper as it does a deletion's: shutdown ends quickly, no helper survives,
    // the recorded link stays as it was and the waiting deletion sent nothing.
    void quitKillsAStalledLinkRenewal() {
        B2Fixture f;
        f.reset();
        f.destination.settings["bucket"] = "putgd-fixture-private";
        f.destination.settings["linkMode"] = "authorized";
        f.destination.settings["linkValidityDays"] = 3;
        f.destination.settings["requestTimeoutMs"] = 30000;
        ProviderRegistry registry;
        registry.add("backblaze-b2", std::make_shared<B2Provider>(f.credentials));
        SettingsService settings(f.directory.filePath("config.json"), [&](auto id, auto value) { return registry.validate(id, value); });
        auto doc = test::configuration(f.directory.path());
        doc["profiles"] = QJsonArray{QJsonObject{{"id", f.destination.profileId}, {"label", "Synthetic B2"}, {"provider", "backblaze-b2"}, {"settings", f.destination.settings}, {"credentials", f.destination.credentialReference}}};
        auto actions = doc["actions"].toObject();
        for (const auto& key : Settings::actionNames()) { auto action = actions[key].toObject(); action["profileId"] = f.destination.profileId; actions[key] = action; }
        doc["actions"] = actions;
        const auto saved = settings.save(doc, {});
        QVERIFY2(saved, qPrintable(saved.error.code + ": " + saved.error.message));
        test::Source source;
        source.payload.kind = "files";
        source.payload.files = {test::fixture(f.directory.path(), "renew.png", "synthetic renewal")};
        OperationService operations(f.directory.filePath("data"), settings, registry, source);
        HistoryService history(operations);
        PUTGD_TRY_VERIFY(operations.ready());
        QString operationId;
        operations.invoke("clipboard", [&](auto error, auto value) { QVERIFY(!error); operationId = value["operationId"].toString(); });
        PUTGD_TRY_VERIFY(!operationId.isEmpty());
        Operation uploaded;
        PUTGD_TRY_VERIFY_WITH_TIMEOUT((uploaded = HistoryStore(operations.databasePath()).operation(operationId)).stateName() == "completed", 15000);
        const auto id = uploaded.items[0].artifact.id;
        // Every save of the upload is done, so none rewrites the record below.
        PUTGD_TRY_COMPARE(operations.diagnostics()["activeOperations"].toInt(), 0);
        // The recorded link has expired, so Copy Link renews it.
        {
            const auto connection = QString("b2-renewal-fixture");
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", connection);
                db.setDatabaseName(operations.databasePath());
                QVERIFY(db.open());
                QSqlQuery query(db);
                query.prepare("UPDATE history SET data=json_set(data,'$.linkExpiresAt',?,'$.receipt.objectReference.linkExpiresAt',?) WHERE id=?");
                query.addBindValue("2000-01-01T00:00:00.000Z");query.addBindValue("2000-01-01T00:00:00.000Z");query.addBindValue(id);
                QVERIFY(query.exec());
            }
            QSqlDatabase::removeDatabase(connection);
        }
        const auto recorded = HistoryStore(operations.databasePath()).detail(id);
        QVERIFY(recorded["linkRefreshable"].toBool());
        const auto authorizations = f.events("b2_get_download_authorization").size();
        f.rules(QJsonArray{QJsonObject{{"call", "b2_get_download_authorization"}, {"delay", 20}}});
        history.copyLink(id, [](Error, QJsonObject) {});
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(f.events("b2_get_download_authorization").size() == authorizations + 1, 15000);
        QJsonObject preview;
        history.prepareDelete({id}, [&](Error e, QJsonObject r) { QVERIFY2(!e, qPrintable(e.code)); preview = r; });
        PUTGD_TRY_VERIFY(!preview.isEmpty());
        QString deletion;
        history.deleteConfirmed({id}, preview["acknowledgement"].toString(), [&](Error e, QJsonObject r) { QVERIFY2(!e, qPrintable(e.code)); deletion = r["deleteOperationId"].toString(); });
        PUTGD_TRY_VERIFY(!deletion.isEmpty());
        QVERIFY(!test::childProcesses("putgd-b2-worker").isEmpty());
        QElapsedTimer quit;
        quit.start();
        history.stopDeletions();
        operations.shutdown();
        QVERIFY2(quit.elapsed() < 3000, qPrintable(QString::number(quit.elapsed())));
        QVERIFY(test::childProcesses("putgd-b2-worker").isEmpty());
        const auto after = HistoryStore(operations.databasePath()).detail(id);
        QCOMPARE(after["receipt"].toObject()["objectReference"].toObject()["linkExpiresAt"].toString(), QString("2000-01-01T00:00:00.000Z"));
        QCOMPARE(after["receipt"].toObject(), recorded["receipt"].toObject());
        QCOMPARE(HistoryStore(operations.databasePath()).deletion(deletion)["items"].toArray()[0].toObject()["status"].toString(), QString("pending"));
        QVERIFY(f.events("b2_delete_file_version").isEmpty());
    }
    // #1782. A file or part whose bytes take longer than the request timeout still uploads, in
    // one request each: the timeout bounds only requests that carry no file data. On the fast
    // links developers and CI use the cut never shows; on a slow uplink an upload never finished.
    void uploadOutlastsTheRequestTimeoutWhileItsBytesMove() {
        B2Fixture f;
        f.reset({{"uploadPace", 2 * mib}});
        f.destination.settings["requestTimeoutMs"] = 1000;
        const auto small = f.upload(f.request("slow-small.bin", synthetic(4 * mib)));
        QVERIFY2(small.status == "uploaded", qPrintable(small.status + " " + small.error.code + " " + small.error.message));
        QCOMPARE(f.events("upload_file").size(), 1);
        const auto large = f.upload(f.request("slow-large.bin", synthetic(7 * mib, 1782)));
        QVERIFY2(large.status == "uploaded", qPrintable(large.status + " " + large.error.code + " " + large.error.message));
        QCOMPARE(f.events("upload_part").size(), 2);
        // No lent slots: one part at a time.
        QCOMPARE(f.state()["maxPartsInFlight"].toInt(), 1);
    }
    // #1782. Cancel cuts a slow upload in flight before the transport has read the whole file.
    // B2 can't have stored it, so the upload ends failed, not unknown, with nothing to look up.
    void cancelledSlowUploadIsFailedWhenNothingWasStored() {
        B2Fixture f({64 * mib, 16 * mib});
        f.reset({{"uploadPace", 512 * 1024}});
        auto request = f.request("cancel.bin", synthetic(24 * mib));
        request.progress = [cancel = request.cancellation](const UploadProgress& p) {
            if (p.bytesTransferred.value_or(0) >= mib) cancel->store(true);
        };
        const auto listings = f.events("b2_list_file_versions").size();
        const auto uploaded = f.upload(request);
        QVERIFY2(uploaded.status == "failed", qPrintable(uploaded.status + " " + uploaded.error.code));
        QCOMPARE(uploaded.error.code, QString("cancelled"));
        // Only the check before the upload lists the name.
        QCOMPARE(f.events("b2_list_file_versions").size(), listings + 1);
        QVERIFY(f.versions().isEmpty());
    }
    // #1782. A reply lost after the whole file went out leaves the upload unknown when the lookup
    // finds nothing: B2 may still commit it, so put.gd neither fails it nor sends a second copy.
    void lostReplyAfterTheWholeFileIsUnknownAndNotResent() {
        B2Fixture f;
        f.reset();
        f.rules(QJsonArray{QJsonObject{{"call", "upload_file"}, {"drop", true}}});
        const auto uploaded = f.upload(f.request());
        QVERIFY2(uploaded.status == "unknown", qPrintable(uploaded.status + " " + uploaded.error.code));
        QCOMPARE(f.events("upload_file").size(), 1);
    }
    // A 2xx upload reply cut before it named the file: B2 stored it, so the upload is unknown,
    // never a definite failure that Retry would turn into a second copy.
    void uploadReplyWithoutFileIdIsUnknown() {
        B2Fixture f;
        f.reset();
        f.rules(QJsonArray{QJsonObject{{"call", "upload_file"}, {"noFileId", true}}});
        const auto uploaded = f.upload(f.request());
        QVERIFY2(uploaded.status == "unknown", qPrintable(uploaded.status + " " + uploaded.error.code));
        QCOMPARE(uploaded.error.code, QString("b2_upload_unconfirmed"));
        QCOMPARE(f.events("upload_file").size(), 1);
    }
    void changedVersionIsNotDeleted() {
        B2Fixture f;
        f.reset();
        const auto uploaded = f.upload(f.request());
        QCOMPARE(uploaded.status, QString("uploaded"));
        auto altered = uploaded.receipt;
        altered.publicationId = "someone-else";
        QCOMPARE(f.remove(altered).status, QString("changed"));
        QVERIFY(f.events("b2_delete_file_version").isEmpty());
    }
    // #2397 supervision contract: wrong build/nonce rejection, result without idle discarded
    // (no silent wrong outcome), cancel/timeout kills worker without reuse, dead idle worker
    // replaced once, and scope/eviction isolation prevents cross-account reuse.
    void keptSessionSupervisionContract() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto writeHelper = [&](const QString& name, const QByteArray& body) -> QString {
            const auto path = dir.filePath(name);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size()) return {};
            file.close();
            if (!QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)) return {};
            return path;
        };
        const QByteArray script =
            "#!/usr/bin/env python3\n"
            "import json, os, sys, time\n"
            "mode = sys.argv[0].rsplit('/', 1)[-1]\n"
            "boot = json.loads(sys.stdin.readline())\n"
            "nonce = boot['nonce']\n"
            "build = boot['build']\n"
            "if mode == 'wrong_build':\n"
            "    build = dict(build, version='0.0.0-wrong')\n"
            "elif mode == 'wrong_nonce_ready':\n"
            "    nonce = '00000000-0000-0000-0000-000000000000'\n"
            "sys.stdout.write(json.dumps({'event':'ready','schemaVersion':1,'nonce':nonce,'build':build}) + '\\n')\n"
            "sys.stdout.flush()\n"
            "for raw in sys.stdin:\n"
            "    msg = json.loads(raw)\n"
            "    if msg.get('event') == 'shutdown':\n"
            "        sys.exit(0)\n"
            "    if 'method' not in msg:\n"
            "        continue\n"
            "    seq = msg['seq']\n"
            "    act_nonce = 'wrong' if msg.get('fault') == 'wrong_nonce_activated' else boot['nonce']\n"
            "    sys.stdout.write(json.dumps({'event':'activated','nonce':act_nonce,'seq':seq,'method':msg['method']}) + '\\n')\n"
            "    sys.stdout.flush()\n"
            "    fault = msg.get('fault', '')\n"
            "    if fault == 'hang':\n"
            "        time.sleep(30)\n"
            "        sys.exit(0)\n"
            "    sys.stdout.write(json.dumps({'nonce':boot['nonce'],'seq':seq,'ok':True,'result':{'pid':os.getpid(),'seq':seq}}) + '\\n')\n"
            "    sys.stdout.flush()\n"
            "    if fault == 'exit_before_idle':\n"
            "        sys.exit(0)\n"
            "    ack = json.loads(sys.stdin.readline())\n"
            "    if ack.get('event') == 'resultAck':\n"
            "        sys.stdout.write(json.dumps({'event':'idle','nonce':boot['nonce'],'seq':seq}) + '\\n')\n"
            "        sys.stdout.flush()\n";
        const auto goodHelper = writeHelper("good_helper", script);
        const auto wrongBuildHelper = writeHelper("wrong_build", script);
        const auto wrongNonceHelper = writeHelper("wrong_nonce_ready", script);
        QVERIFY(!goodHelper.isEmpty() && !wrongBuildHelper.isEmpty() && !wrongNonceHelper.isEmpty());

        const worker::ExchangePolicy policy{"test", "Test", "Test", "test_transport_unknown",
                                            "install", "stalled", "missing", {}, true, true};
        worker::SessionPool pool(4, {2000, 2000, 300, 500, 300, 1000});
        std::atomic_bool stopping{false};

        // 1. Wrong build manifest and wrong bootstrap nonce are rejected with uncertain == false.
        {
            const auto session = pool.openSession("scope-boot");
            Error e;
            bool uncertain = true;
            QVERIFY(pool.exchange(wrongBuildHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}}, 1000,
                                  policy, stopping, e, &uncertain, "scope-boot", "id-1", "ev-1", true).isEmpty());
            QCOMPARE(e.code, QString("test_worker_start"));
            QCOMPARE(e.details["reason"].toString(), QString("wrong_build"));
            QVERIFY(!uncertain);
            QCOMPARE(pool.retainedWorkers(), 0);

            e = {};
            uncertain = true;
            QVERIFY(pool.exchange(wrongNonceHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}}, 1000,
                                  policy, stopping, e, &uncertain, "scope-boot", "id-1", "ev-1", true).isEmpty());
            QCOMPARE(e.code, QString("test_worker_start"));
            QCOMPARE(e.details["reason"].toString(), QString("wrong_nonce"));
            QVERIFY(!uncertain);
            QCOMPARE(pool.retainedWorkers(), 0);
        }

        // 2. Result without idle is discarded (no silent wrong outcome); wrong nonce on activated rejected.
        {
            const auto session = pool.openSession("scope-fault");
            Error e;
            bool uncertain = false;
            const auto noIdle = pool.exchange(goodHelper, "upload",
                                              {{"schemaVersion", 1}, {"method", "upload"}, {"fault", "exit_before_idle"}},
                                              1000, policy, stopping, e, &uncertain, "scope-fault", "id-1", "ev-1", true);
            QVERIFY(noIdle.isEmpty());
            QCOMPARE(e.code, QString("test_transport_unknown"));
            QCOMPARE(e.details["reason"].toString(), QString("no_idle"));
            QVERIFY(uncertain);
            QCOMPARE(pool.retainedWorkers(), 0);

            e = {};
            uncertain = false;
            QVERIFY(pool.exchange(goodHelper, "upload",
                                  {{"schemaVersion", 1}, {"method", "upload"}, {"fault", "wrong_nonce_activated"}},
                                  1000, policy, stopping, e, &uncertain, "scope-fault", "id-1", "ev-1", true).isEmpty());
            QCOMPARE(e.code, QString("test_protocol"));
            QVERIFY(uncertain);
            QCOMPARE(pool.retainedWorkers(), 0);
        }

        // 3. Timeout/stall and cancel kill the worker cleanly and never park it.
        {
            const auto session = pool.openSession("scope-hang");
            Error e;
            bool uncertain = false;
            QVERIFY(pool.exchange(goodHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}, {"fault", "hang"}},
                                  1000, policy, stopping, e, &uncertain, "scope-hang", "id-1", "ev-1", true).isEmpty());
            QCOMPARE(e.code, QString("test_transport_unknown"));
            QCOMPARE(e.details["reason"].toString(), QString("deadline"));
            QVERIFY(uncertain);
            QCOMPARE(pool.retainedWorkers(), 0);

            auto cancel = std::make_shared<std::atomic_bool>(true);
            e = {};
            uncertain = false;
            QVERIFY(pool.exchange(goodHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}, {"fault", "hang"}},
                                  1000, policy, stopping, e, &uncertain, "scope-hang", "id-1", "ev-1", true, cancel).isEmpty());
            QCOMPARE(e.code, QString("cancelled"));
            QVERIFY(!uncertain);
            QCOMPARE(pool.retainedWorkers(), 0);

            auto lateCancel = std::make_shared<std::atomic_bool>(false);
            std::thread trigger([lateCancel] {
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
                lateCancel->store(true);
            });
            e = {};
            uncertain = false;
            QVERIFY(pool.exchange(goodHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}, {"fault", "hang"}},
                                  1000, policy, stopping, e, &uncertain, "scope-hang", "id-1", "ev-1", true, lateCancel).isEmpty());
            trigger.join();
            QCOMPARE(e.code, QString("test_transport_unknown"));
            QCOMPARE(e.details["reason"].toString(), QString("cancelled"));
            QVERIFY(uncertain);
            QCOMPARE(pool.retainedWorkers(), 0);
        }

        // 4. Valid reuse, dead idle recovery, scope/identity isolation, eviction, and clean exit on session close.
        qint64 pidA = 0, pidB = 0;
        {
            const auto sessA = pool.openSession("scope-A");
            const auto sessB = pool.openSession("scope-B");
            Error e;
            const auto r1 = pool.exchange(goodHelper, "checkName", {{"schemaVersion", 1}, {"method", "checkName"}},
                                          1000, policy, stopping, e, nullptr, "scope-A", "id-A1", "ev-A", true);
            QVERIFY(!e);
            pidA = qint64(r1["result"].toObject()["pid"].toDouble());
            QVERIFY(pidA > 0 && test::processAlive(pidA));

            const auto r2 = pool.exchange(goodHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}},
                                          1000, policy, stopping, e, nullptr, "scope-A", "id-A1", "ev-A", true);
            QVERIFY(!e);
            QCOMPARE(qint64(r2["result"].toObject()["pid"].toDouble()), pidA);

            const auto rB = pool.exchange(goodHelper, "checkName", {{"schemaVersion", 1}, {"method", "checkName"}},
                                          1000, policy, stopping, e, nullptr, "scope-B", "id-B1", "ev-B", true);
            QVERIFY(!e);
            pidB = qint64(rB["result"].toObject()["pid"].toDouble());
            QVERIFY(pidB > 0 && pidB != pidA);
            QCOMPARE(pool.retainedWorkers(), 2);

            // Dead idle worker is replaced transparently on the next call.
            QCOMPARE(::kill(pid_t(pidA), SIGKILL), 0);
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(!test::processAlive(pidA), 5000);
            const auto r3 = pool.exchange(goodHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}},
                                          1000, policy, stopping, e, nullptr, "scope-A", "id-A1", "ev-A", true);
            QVERIFY(!e);
            const auto replacedA = qint64(r3["result"].toObject()["pid"].toDouble());
            QVERIFY(replacedA > 0 && replacedA != pidA && replacedA != pidB);

            // Identity change under the same scope retires the old worker and starts a new one.
            const auto r4 = pool.exchange(goodHelper, "upload", {{"schemaVersion", 1}, {"method", "upload"}},
                                          1000, policy, stopping, e, nullptr, "scope-A", "id-A2", "ev-A", true);
            QVERIFY(!e);
            const auto switchedA = qint64(r4["result"].toObject()["pid"].toDouble());
            QVERIFY(switchedA > 0 && switchedA != replacedA);
            QVERIFY(!test::processAlive(replacedA));

            // Evicting ev-A shuts down only A's worker while B stays warm.
            pool.evict("ev-A");
            QVERIFY(!test::processAlive(switchedA));
            QVERIFY(test::processAlive(pidB));
            QCOMPARE(pool.retainedWorkers(), 1);
        }
        // Releasing sessions synchronously shuts down and reaps all remaining workers.
        QVERIFY(!test::processAlive(pidB));
        QCOMPARE(pool.retainedWorkers(), 0);
    }
    // #2397: openSession keeps one putgd-b2-worker across checkName, upload and stat, replaces
    // one that dies while idle, isolates distinct keys/profiles, and exits before the session ends.
    void sessionKeepsOneWorkerUntilItEnds() {
        B2Fixture f;
        f.reset();
        const auto workers = [] { return test::childProcesses("putgd-b2-worker"); };
        {
            const auto session = f.provider.openSession(f.destination);
            const auto request = f.request("kept.txt", "kept bytes");
            const auto kept = workers();
            QCOMPARE(kept.size(), 1);
            QCOMPARE(f.provider.diagnostics()["retainedHelpers"].toInt(), 1);
            const auto uploaded = f.upload(request);
            QCOMPARE(uploaded.status, QString("uploaded"));
            QCOMPARE(workers(), kept);
            const auto stat = f.await<StatResult>([&](auto cb) { f.provider.stat(uploaded.receipt, cb); });
            QCOMPARE(stat.status, QString("own"));
            QCOMPARE(workers(), kept);
            // A kept worker that dies while idle is replaced transparently on the next call.
            QCOMPARE(::kill(pid_t(kept.first()), SIGKILL), 0);
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(!test::processAlive(kept.first()), 5000);
            const auto again = f.await<StatResult>([&](auto cb) { f.provider.stat(uploaded.receipt, cb); });
            QCOMPARE(again.status, QString("own"));
            const auto replaced = workers();
            QCOMPARE(replaced.size(), 1);
            QVERIFY(replaced != kept);
        }
        QVERIFY(workers().isEmpty());
        QCOMPARE(f.provider.diagnostics()["retainedHelpers"].toInt(), 0);
        // Outside a session, requests stay one-shot.
        const auto oneShot = f.request("one-shot.txt", "one shot");
        QCOMPARE(oneShot.condition, QString("absent"));
        QVERIFY(workers().isEmpty());
        QCOMPARE(f.provider.diagnostics()["retainedHelpers"].toInt(), 0);
    }
};
QTEST_GUILESS_MAIN(B2Test)
#include "test_b2.moc"
