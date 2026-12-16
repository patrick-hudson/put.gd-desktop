// Google Cloud Storage JSON API v1 destination (#2339) against the offline mock GCS oracle.
#include "storage/gcs/GcsProvider.h"
#include "storage/gcs/GcsCrypto.h"
#include "fixtures/ChildProcesses.h"
#include "fixtures/HttpControl.h"
#include "fixtures/U2Fixtures.h"
#include "fixtures/Waits.h"
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>

using namespace putgd;

namespace {
constexpr qint64 kib = 1024;
QByteArray synthetic(qint64 bytes, quint32 seed = 2339) {
    QByteArray out(bytes, Qt::Uninitialized);
    quint32 x = seed;
    for (qint64 i = 0; i < bytes; ++i) { x = x * 1664525u + 1013904223u; out[i] = char(x >> 24); }
    return out;
}

struct RsaPair {
    QString privatePem;
    QString publicPem;
};

RsaPair generateKeyPair() {
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr), &EVP_PKEY_CTX_free);
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_CTX_set_rsa_keygen_bits(ctx.get(), 2048) != 1)
        qFatal("failed to initialize RSA keygen context");
    EVP_PKEY* raw = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &raw) != 1 || !raw)
        qFatal("failed to generate RSA keypair");
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pkey(raw, &EVP_PKEY_free);

    std::unique_ptr<BIO, decltype(&BIO_free)> privBio(BIO_new(BIO_s_mem()), &BIO_free);
    if (!privBio || PEM_write_bio_PrivateKey(privBio.get(), pkey.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1)
        qFatal("failed to serialize RSA private key");
    char* privPtr = nullptr;
    const long privLen = BIO_get_mem_data(privBio.get(), &privPtr);

    std::unique_ptr<BIO, decltype(&BIO_free)> pubBio(BIO_new(BIO_s_mem()), &BIO_free);
    if (!pubBio || PEM_write_bio_PUBKEY(pubBio.get(), pkey.get()) != 1)
        qFatal("failed to serialize RSA public key");
    char* pubPtr = nullptr;
    const long pubLen = BIO_get_mem_data(pubBio.get(), &pubPtr);
    if (!privPtr || privLen <= 0 || !pubPtr || pubLen <= 0)
        qFatal("empty RSA key PEM");

    return {QString::fromLatin1(privPtr, qsizetype(privLen)), QString::fromLatin1(pubPtr, qsizetype(pubLen))};
}

class GcsFixture {
public:
    QProcess process;
    QTemporaryDir directory;
    CredentialStore credentials;
    GcsProvider provider;
    RsaPair keyPair;
    QString base;
    Destination destination;

    explicit GcsFixture(gcs::UploadPolicy policy = {512 * kib, 256 * kib})
        : provider(credentials, policy), keyPair(generateKeyPair()) {
        process.start(QStringLiteral("python3"), {QStringLiteral(GCS_FIXTURE_PATH)});
        if (!process.waitForStarted() || !process.waitForReadyRead()) qFatal("gcs fixture failed to start");
        base = QStringLiteral("http://127.0.0.1:") + QString::fromUtf8(process.readLine()).trimmed();
        auto settings = gcs::defaults();
        settings["apiUrl"] = base;
        settings["bucket"] = QStringLiteral("gcs.put.gd");
        settings["objectPrefix"] = QStringLiteral("prefix é");
        settings["requestTimeoutMs"] = 10000;
        settings["connectTimeoutMs"] = 2000;
        destination = {gcs::providerId, QStringLiteral("fixture-gcs"), QStringLiteral("rev-1"), settings,
                       {{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}};
        const QJsonObject sa{
            {"type", QStringLiteral("service_account")},
            {"client_email", QStringLiteral("synthetic@example-project.iam.gserviceaccount.com")},
            {"private_key", keyPair.privatePem},
            {"token_uri", base + QStringLiteral("/token")},
        };
        Credentials c;
        c.values.insert(gcs::serviceAccountKey(), QString::fromUtf8(QJsonDocument(sa).toJson(QJsonDocument::Compact)));
        credentials.setSession(destination.profileId, c);
    }
    ~GcsFixture() { process.terminate(); process.waitForFinished(); }

    QJsonObject control(const QString& path, const QJsonObject& value = {}, bool post = false) {
        return test::httpControl(base, path, value, post);
    }
    void reset(QJsonObject value = {}) {
        value["publicKeyPem"] = keyPair.publicPem;
        value["clientEmail"] = QStringLiteral("synthetic@example-project.iam.gserviceaccount.com");
        control(QStringLiteral("/__reset"), value, true);
    }
    void rules(const QJsonArray& list) { control(QStringLiteral("/__rules"), {{"rules", list}}, true); }
    QJsonObject state() { return control(QStringLiteral("/__state")); }
    QJsonObject putForeign(const QString& name, const QString& body = QStringLiteral("foreign"), const QJsonObject& metadata = {}) {
        QJsonObject req{{"name", name}, {"body", body}};
        if (!metadata.isEmpty()) req["metadata"] = metadata;
        return control(QStringLiteral("/__put_foreign"), req, true);
    }

    template<class T, class F> T await(F start) {
        auto promise = std::make_shared<std::promise<T>>();
        auto future = promise->get_future();
        start([promise](T value) { promise->set_value(std::move(value)); });
        return future.get();
    }

    UploadRequest request(const QString& name = QStringLiteral("a b.png"), const QByteArray& bytes = "synthetic gcs payload") {
        Artifact artifact;
        artifact.id = QStringLiteral("synthetic-item-") + name;
        artifact.path = directory.filePath(name);
        artifact.name = name;
        artifact.mime = QStringLiteral("image/png");
        artifact.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        artifact.bytes = bytes.size();
        QFile file(artifact.path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) qFatal("artifact write failed");
        file.close();
        const auto checked = await<NameCheck>([&](auto cb) { provider.checkName(destination, name, cb); });
        return UploadRequest{destination, artifact, name, QStringLiteral("pub-") + name, QStringLiteral("absent"),
                             checked.objectReference, checked.concurrencyToken, std::make_shared<std::atomic_bool>(false)};
    }

    UploadResult upload(const UploadRequest& r) { return await<UploadResult>([&](auto cb) { provider.upload(r, cb); }); }
    StatResult stat(const StorageReceipt& receipt) { return await<StatResult>([&](auto cb) { provider.stat(receipt, cb); }); }
    StatResult refresh(const StorageReceipt& receipt) { return await<StatResult>([&](auto cb) { provider.refreshLink(receipt, cb); }); }
    StatResult reconcile(const UploadRequest& r) { return await<StatResult>([&](auto cb) { provider.reconcile(r, cb); }); }
    DeleteResult remove(const StorageReceipt& receipt, QJsonObject progress = {}, DurableCheckpoint save = {}) {
        if (!save) save = [](auto, auto ack) { ack({}); };
        return await<DeleteResult>([&](auto cb) { provider.remove({QStringLiteral("del-1"), receipt, progress, {}}, save, cb); });
    }
    QPair<int, QByteArray> fetch(const QString& urlText) {
        QNetworkAccessManager nam;
        QNetworkRequest req{QUrl(urlText, QUrl::StrictMode)};
        auto* reply = nam.get(req);
        QEventLoop loop;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        return {status, body};
    }
};
}

class GcsIntegrationTest : public QObject {
    Q_OBJECT
private slots:
    void multipartUploadPublicAndCustomDomainStatReconcileDelete() {
        GcsFixture f;
        f.reset();
        const auto caps = f.provider.capabilities(f.destination);
        QVERIFY(caps.conditionalCreate);
        QVERIFY(caps.conditionalReplace);
        QVERIFY(caps.conditionalDelete);
        QVERIFY(caps.versionAddressing);
        QVERIFY(caps.safeRemoval());
        QVERIFY(caps.encryptUnavailable.isEmpty());
        QVERIFY(caps.encryptSplit);
        QVERIFY(caps.pageUnavailable.isEmpty());

        const QByteArray payload = "hello google cloud storage!";
        auto req = f.request(QStringLiteral("shot 1.png"), payload);
        const auto uploaded = f.upload(req);
        QCOMPARE(uploaded.status, QString("uploaded"));
        QVERIFY(!uploaded.error);
        const auto& receipt = uploaded.receipt;
        const QString expectedKey = QStringLiteral("prefix é/shot 1.png");
        QCOMPARE(receipt.objectReference["key"].toString(), expectedKey);
        QVERIFY(!receipt.objectReference["generation"].toString().isEmpty());
        QVERIFY(!receipt.objectReference["metageneration"].toString().isEmpty());
        QCOMPARE(receipt.directUrl, f.base + QStringLiteral("/gcs.put.gd/prefix%20%C3%A9/shot%201.png"));

        // Anonymous public fetch works.
        const auto [status, body] = f.fetch(receipt.directUrl);
        QCOMPARE(status, 200);
        QCOMPARE(body, payload);

        // Stat confirms own without mutating URL.
        const auto st = f.stat(receipt);
        QCOMPARE(st.status, QString("own"));
        QCOMPARE(st.receipt.directUrl, receipt.directUrl);

        // Reconcile finds own object by putgd-publication-id + sha256.
        const auto rec = f.reconcile(req);
        QCOMPARE(rec.status, QString("own"));
        QCOMPARE(rec.receipt.objectReference["generation"], receipt.objectReference["generation"]);

        // Second upload with condition=absent hits HTTP 412 -> collision.
        const auto dup = f.upload(req);
        QCOMPARE(dup.status, QString("collision"));
        QCOMPARE(dup.error.code, QString("precondition_changed"));

        // Conditional delete checkpoints delete_intent BEFORE DELETE, then marks done.
        QList<QJsonObject> checkpoints;
        const auto del = f.remove(receipt, {}, [&](const QJsonObject& cp, std::function<void(Error)> ack) {
            checkpoints.append(cp);
            ack({});
        });
        QCOMPARE(del.status, QString("removed"));
        QVERIFY(checkpoints.size() >= 2);
        QCOMPARE(checkpoints.first()["phase"].toString(), QString("delete_intent"));
        QCOMPARE(checkpoints.last()["phase"].toString(), QString("done"));
        QCOMPARE(f.stat(receipt).status, QString("missing"));

        // Custom domain URL formatting & fetch.
        f.destination.settings["publicUrlBase"] = f.base + QStringLiteral("/cdn");
        auto reqCdn = f.request(QStringLiteral("cdn.png"), payload);
        const auto upCdn = f.upload(reqCdn);
        QCOMPARE(upCdn.status, QString("uploaded"));
        QCOMPARE(upCdn.receipt.directUrl, f.base + QStringLiteral("/cdn/prefix%20%C3%A9/cdn.png"));
        const auto [cdnStatus, cdnBody] = f.fetch(upCdn.receipt.directUrl);
        QCOMPARE(cdnStatus, 200);
        QCOMPARE(cdnBody, payload);
    }

    void v4SignedUrlPrivateBucketAndRefreshLink() {
        GcsFixture f;
        f.reset({{"publicBucket", false}});
        f.destination.settings["linkMode"] = QStringLiteral("signed");
        f.destination.settings["linkValidityDays"] = 3;

        const auto caps = f.provider.capabilities(f.destination);
        QVERIFY(caps.encryptUnavailable.isEmpty());
        QVERIFY(!caps.encryptSplit); // Signed URLs sign one object only.

        const QByteArray payload = "private gcs payload";
        auto req = f.request(QStringLiteral("priv.png"), payload);
        const auto uploaded = f.upload(req);
        QCOMPARE(uploaded.status, QString("uploaded"));
        const auto& receipt = uploaded.receipt;
        QVERIFY(receipt.directUrl.contains(QStringLiteral("X-Goog-Algorithm=GOOG4-RSA-SHA256")));
        QVERIFY(receipt.directUrl.contains(QStringLiteral("X-Goog-Signature=")));
        QVERIFY(!receipt.objectReference["linkExpiresAt"].toString().isEmpty());

        // Unsigned URL is rejected (403); signed URL passes full RS256 verification on fixture (200).
        const QString unsignedUrl = f.base + QStringLiteral("/gcs.put.gd/prefix%20%C3%A9/priv.png");
        QCOMPARE(f.fetch(unsignedUrl).first, 403);
        const auto [signedStatus, signedBody] = f.fetch(receipt.directUrl);
        QCOMPARE(signedStatus, 200);
        QCOMPARE(signedBody, payload);

        // stat NEVER mutates saved signed URL or linkExpiresAt.
        const auto st = f.stat(receipt);
        QCOMPARE(st.status, QString("own"));
        QCOMPARE(st.receipt.directUrl, receipt.directUrl);
        QCOMPARE(st.receipt.objectReference["linkExpiresAt"], receipt.objectReference["linkExpiresAt"]);

        // refreshLink generates a fresh valid V4 signed URL without mutating any other receipt field.
        QTest::qSleep(1100);
        const auto refreshed = f.refresh(receipt);
        QCOMPARE(refreshed.status, QString("own"));
        QVERIFY(refreshed.receipt.directUrl != receipt.directUrl);
        QVERIFY(refreshed.receipt.objectReference["linkExpiresAt"] != receipt.objectReference["linkExpiresAt"]);
        QCOMPARE(refreshed.receipt.objectReference["generation"], receipt.objectReference["generation"]);
        const auto [refStatus, refBody] = f.fetch(refreshed.receipt.directUrl);
        QCOMPARE(refStatus, 200);
        QCOMPARE(refBody, payload);

        // Replacing object with a foreign object makes stat/refreshLink/remove refuse cleanly!
        f.putForeign(QStringLiteral("prefix é/priv.png"), QStringLiteral("replaced"));
        QCOMPARE(f.stat(receipt).status, QString("foreign"));
        QCOMPARE(f.refresh(receipt).status, QString("foreign"));
        QCOMPARE(f.remove(receipt).status, QString("changed"));
    }

    void resumableUploadMultiChunkRetryAndAbort() {
        GcsFixture f({256 * kib, 256 * kib});
        f.reset();
        const QByteArray big = synthetic(700 * kib);
        auto req = f.request(QStringLiteral("large.bin"), big);
        QList<QJsonObject> checkpoints;
        req.checkpoint = [&](const QJsonObject& cp, std::function<void(Error)> ack) {
            checkpoints.append(cp);
            ack({});
        };
        QList<UploadProgress> updates;
        req.progress = [&](const UploadProgress& p) { updates.append(p); };

        // Inject a 503 on the second chunk: worker probes offset and resumes cleanly!
        f.rules({QJsonObject{{"call", "resumable_chunk"}, {"times", 1}, {"status", 503}}});
        const auto uploaded = f.upload(req);
        QCOMPARE(uploaded.status, QString("uploaded"));
        QVERIFY(!checkpoints.isEmpty());
        QVERIFY(checkpoints.first()["uploadId"].isString());
        QVERIFY(checkpoints.last().isEmpty()); // Journal cleared on completion.
        QVERIFY(!updates.isEmpty());

        const auto [status, body] = f.fetch(uploaded.receipt.directUrl);
        QCOMPARE(status, 200);
        QCOMPARE(body, big);

        // Test versioned bucket permanent delete (leaves zero noncurrent copies!).
        f.reset({{"versioning", true}});
        auto vReq = f.request(QStringLiteral("ver.txt"), "versioned data");
        const auto vUp = f.upload(vReq);
        QCOMPARE(vUp.status, QString("uploaded"));
        const auto vDel = f.remove(vUp.receipt);
        QCOMPARE(vDel.status, QString("removed"));
        QCOMPARE(f.state()["noncurrent"].toArray().size(), 0);
        QCOMPARE(f.state()["objects"].toObject().size(), 0);
    }

    void failedCheckpointBlocksDestructiveDelete() {
        GcsFixture f;
        f.reset();
        auto req = f.request(QStringLiteral("keep.txt"), "must not delete");
        const auto up = f.upload(req);
        QCOMPARE(up.status, QString("uploaded"));

        const auto del = f.remove(up.receipt, {}, [](const QJsonObject&, std::function<void(Error)> ack) {
            ack({QStringLiteral("journal_failed"), QStringLiteral("disk full"), {}});
        });
        QCOMPARE(del.status, QString("failed"));
        QCOMPARE(f.stat(up.receipt).status, QString("own"));
    }

    void testDestinationWorksWithLeastPrivilegeObjectOnlyIam() {
        GcsFixture f;
        // Both buckets.get (403) AND objects.list (403) denied! Only objects.get/create/delete work.
        f.reset({{"publicBucket", false}, {"bucketGetStatus", 403}, {"listStatus", 403}});
        f.destination.settings["linkMode"] = QStringLiteral("signed");

        QList<QJsonObject> checkpoints;
        QJsonObject out;
        Error err;
        auto promise = std::make_shared<std::promise<void>>();
        auto future = promise->get_future();
        f.provider.testDestination(
            f.destination,
            [&](const QJsonObject& cp, std::function<void(Error)> ack) {
                checkpoints.append(cp);
                ack({});
            },
            [&](QJsonObject result, Error e) {
                out = std::move(result);
                err = std::move(e);
                promise->set_value();
            });
        future.get();

        QVERIFY2(!err, qPrintable(err.code + ": " + err.message));
        QVERIFY(!out.contains("bucketListProbe"));
        QCOMPARE(out["uploadStatus"].toString(), QString("uploaded"));
        QVERIFY(out["signedReachable"].toBool());
        QVERIFY(out["unsignedDenied"].toBool());
        QVERIFY(out["publicReachable"].toBool());
        QCOMPARE(out["cleanupStatus"].toString(), QString("removed"));
        QCOMPARE(out["resumable"].toObject()["start"].toString(), QString("ok"));
        QCOMPARE(out["resumable"].toObject()["cancel"].toString(), QString("cancelled"));
        // Verify resumable session was durably checkpointed BEFORE cancellation.
        bool sawResumableStarted = false;
        for (const auto& cp : checkpoints) {
            if (cp["phase"].toString() == QLatin1String("synthetic_resumable_started") && !cp["uploadId"].toString().isEmpty())
                sawResumableStarted = true;
            const auto raw = QString::fromUtf8(QJsonDocument(cp).toJson(QJsonDocument::Compact));
            QVERIFY(!raw.contains("X-Goog-Signature"));
        }
        QVERIFY(sawResumableStarted);
        // Verify V4 signature was scrubbed from recorded receipt.
        QVERIFY(!out["receipt"].toObject()["directUrl"].toString().contains("X-Goog-Signature"));
        // Bucket is completely clean after testDestination.
        QCOMPARE(f.state()["objects"].toObject().size(), 0);

        // S4: signed-mode testDestination MUST fail on a publicly readable bucket (unsignedDenied == false).
        f.reset({{"publicBucket", true}});
        QJsonObject pubOut;
        Error pubErr;
        auto p2 = std::make_shared<std::promise<void>>();
        auto fut2 = p2->get_future();
        f.provider.testDestination(
            f.destination,
            [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
            [&](QJsonObject result, Error e) { pubOut = std::move(result); pubErr = std::move(e); p2->set_value(); });
        fut2.get();
        QCOMPARE(pubErr.code, QString("public_url_unreachable"));
        QVERIFY(pubOut["signedReachable"].toBool());
        QVERIFY(!pubOut["unsignedDenied"].toBool());
        QVERIFY(!pubOut["publicReachable"].toBool());
        QCOMPARE(pubOut["cleanupStatus"].toString(), QString("removed"));
        QCOMPARE(f.state()["objects"].toObject().size(), 0);
    }

    void solReviewRegressions() {
        // S9: serializationKey canonicalizes trailing slashes and host case.
        {
            GcsFixture f;
            auto d1 = f.destination;
            auto d2 = f.destination;
            d1.settings["apiUrl"] = QStringLiteral("https://storage.googleapis.com");
            d2.settings["apiUrl"] = QStringLiteral("HTTPS://STORAGE.GOOGLEAPIS.COM:443/");
            QCOMPARE(f.provider.serializationKey(d1, {}, QStringLiteral("shot.png")),
                     f.provider.serializationKey(d2, {}, QStringLiteral("shot.png")));
        }

        // S2: HTTP 308 without Range header never advances offset and fails cleanly.
        {
            GcsFixture f({256 * kib, 256 * kib});
            f.reset();
            auto req = f.request(QStringLiteral("norange.bin"), synthetic(600 * kib));
            req.checkpoint = [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); };
            f.rules({QJsonObject{{"call", "resumable_chunk"}, {"times", 6}, {"status", 308}, {"body", ""}}});
            const auto up = f.upload(req);
            QCOMPARE(up.status, QString("failed"));
            QCOMPARE(up.error.code, QString("gcs_protocol"));
            QCOMPARE(f.state()["objects"].toObject().size(), 0);
        }

        // S3: HTTP 200 with generation/metageneration but missing size/name stays unknown and keeps journal.
        {
            GcsFixture f({256 * kib, 256 * kib});
            f.reset();
            auto req = f.request(QStringLiteral("empty200.bin"), synthetic(300 * kib));
            QList<QJsonObject> cps;
            req.checkpoint = [&](const QJsonObject& cp, std::function<void(Error)> ack) { cps.append(cp); ack({}); };
            f.rules({QJsonObject{{"call", "resumable_chunk"}, {"times", 1}, {"status", 200},
                                 {"body", R"({"generation":"99","metageneration":"1"})"}}});
            const auto up = f.upload(req);
            QCOMPARE(up.status, QString("unknown"));
            QCOMPARE(up.error.code, QString("gcs_upload_unconfirmed"));
            QVERIFY(!cps.isEmpty() && !cps.last().isEmpty()); // Journal was NOT cleared!
        }

        // S2 recovery probe: malformed Range on 308 probe fails with gcs_protocol instead of advancing.
        {
            GcsFixture f({256 * kib, 256 * kib});
            f.reset();
            auto req = f.request(QStringLiteral("badprobe.bin"), synthetic(600 * kib));
            req.checkpoint = [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); };
            f.rules({QJsonObject{{"call", "resumable_chunk"}, {"times", 1}, {"status", 503}},
                     QJsonObject{{"call", "resumable_probe"}, {"times", 1}, {"status", 308},
                                 {"headers", QJsonObject{{"Range", "bytes=garbage"}}}}});
            const auto up = f.upload(req);
            QCOMPARE(up.status, QString("failed"));
            QCOMPARE(up.error.code, QString("gcs_protocol"));
        }

        // S7 invalid URI: mismatched saved session with invalid URI returns error and never clears journal.
        {
            GcsFixture f({256 * kib, 256 * kib});
            f.reset();
            auto req = f.request(QStringLiteral("baduri.bin"), synthetic(300 * kib));
            req.resume = QJsonObject{
                {"schemaVersion", 1}, {"bucket", "gcs.put.gd"}, {"key", "prefix é/other.bin"},
                {"uploadId", "https://evil.example.com/upload/storage/v1/b/gcs.put.gd/o?upload_id=x"},
                {"artifactId", "other"}, {"sha256", "other"}, {"bytes", 1234}};
            bool journalCleared = false;
            req.checkpoint = [&](const QJsonObject& cp, std::function<void(Error)> ack) {
                if (cp.isEmpty()) journalCleared = true;
                ack({});
            };
            const auto up = f.upload(req);
            QCOMPARE(up.status, QString("failed"));
            QCOMPARE(up.error.code, QString("gcs_journal_invalid"));
            QVERIFY(!journalCleared);
        }

        // S11: if synthetic_resumable_started checkpoint fails, worker still cancels the created session.
        {
            GcsFixture f;
            f.reset({{"publicBucket", true}});
            QJsonObject out;
            Error err;
            auto p = std::make_shared<std::promise<void>>();
            auto fut = p->get_future();
            f.provider.testDestination(
                f.destination,
                [](const QJsonObject& cp, std::function<void(Error)> ack) {
                    if (cp["phase"].toString() == QLatin1String("synthetic_resumable_started"))
                        ack({QStringLiteral("journal_failed"), QStringLiteral("disk full"), {}});
                    else
                        ack({});
                },
                [&](QJsonObject result, Error e) { out = std::move(result); err = std::move(e); p->set_value(); });
            fut.get();
            QCOMPARE(err.code, QString("journal_failed"));
            QCOMPARE(out["resumable"].toObject()["cancel"].toString(), QString("cancelled"));
            int active = 0;
            const auto map = f.state()["resumable"].toObject();
            for (auto it = map.begin(); it != map.end(); ++it)
                if (!it.value().toObject()["aborted"].toBool()) ++active;
            QCOMPARE(active, 0);
        }

        // S5: reconcile requires exact publication ID, SHA-256, and size (rejects missing putgd-sha256).
        {
            GcsFixture f;
            f.reset();
            const QByteArray payload = "reconcile strict payload";
            auto req = f.request(QStringLiteral("strict.txt"), payload);
            f.putForeign(QStringLiteral("prefix é/strict.txt"), QString::fromUtf8(payload),
                         QJsonObject{{"putgd-publication-id", req.publicationId}}); // Missing putgd-sha256!
            const auto rec = f.reconcile(req);
            QCOMPARE(rec.status, QString("foreign"));
        }

        // S7: failed abort of mismatched saved resumable session retains journal and fails cleanly.
        {
            GcsFixture f({256 * kib, 256 * kib});
            f.reset();
            auto req = f.request(QStringLiteral("mismatch.bin"), synthetic(300 * kib));
            req.resume = QJsonObject{
                {"schemaVersion", 1}, {"bucket", "gcs.put.gd"}, {"key", "prefix é/other.bin"},
                {"uploadId", f.base + QStringLiteral("/upload/storage/v1/b/gcs.put.gd/o?uploadType=resumable&upload_id=stale")},
                {"artifactId", "other"}, {"sha256", "other"}, {"bytes", 1234}};
            bool journalCleared = false;
            req.checkpoint = [&](const QJsonObject& cp, std::function<void(Error)> ack) {
                if (cp.isEmpty()) journalCleared = true;
                ack({});
            };
            f.rules({QJsonObject{{"call", "resumable_abort"}, {"times", 5}, {"status", 500}}});
            const auto up = f.upload(req);
            QCOMPARE(up.status, QString("failed"));
            QVERIFY(up.error.details["incompleteUpload"].toBool());
            QVERIFY(!journalCleared);
        }

        // S8: noncurrent-generation purge on delete retry checkpoints BEFORE destructive DELETE.
        {
            GcsFixture f;
            f.reset({{"versioning", true}});
            auto req = f.request(QStringLiteral("ver-retry.txt"), "versioned retry");
            const auto up = f.upload(req);
            QCOMPARE(up.status, QString("uploaded"));
            // Replace with a foreign object so our generation becomes noncurrent while live object is foreign,
            // then delete the foreign live object so live lookup returns missing while our generation stays noncurrent.
            f.putForeign(QStringLiteral("prefix é/ver-retry.txt"), QStringLiteral("other"));
            // Remove live foreign object via reset? Simpler: simulate retry with delete_intent while noncurrent exists.
            // First put our version back as noncurrent by removing the live one via DELETE without generation.
            {
                QNetworkAccessManager nam;
                QNetworkRequest r(QUrl(f.base + QStringLiteral("/storage/v1/b/gcs.put.gd/o/prefix%20%C3%A9%2Fver-retry.txt")));
                r.setRawHeader("Authorization", "Bearer synthetic-gcs-access-token");
                auto* rep = nam.deleteResource(r);
                QEventLoop loop;
                QObject::connect(rep, &QNetworkReply::finished, &loop, &QEventLoop::quit);
                loop.exec();
                rep->deleteLater();
            }
            QCOMPARE(f.state()["noncurrent"].toArray().size(), 2);
            QJsonObject priorProgress{{"schemaVersion", 1}, {"target", up.receipt.toJson()}, {"phase", "delete_intent"}};
            bool sawPurgeCheckpoint = false;
            const auto blocked = f.remove(up.receipt, priorProgress, [&](const QJsonObject& cp, std::function<void(Error)> ack) {
                if (cp["phase"].toString() == QLatin1String("purge_generation_intent")) sawPurgeCheckpoint = true;
                ack({QStringLiteral("journal_failed"), QStringLiteral("disk full"), {}});
            });
            QVERIFY(sawPurgeCheckpoint);
            QCOMPARE(blocked.status, QString("failed"));
            QCOMPARE(f.state()["noncurrent"].toArray().size(), 2); // Not purged when checkpoint failed!
        }

        // S6: OperationService::cleanup discovers GCS resumable journal via uploadId and calls abandonUpload().
        {
            GcsFixture f({256 * kib, 256 * kib});
            f.reset();
            auto req = f.request(QStringLiteral("orphan.bin"), synthetic(600 * kib));
            QJsonObject savedJournal;
            req.checkpoint = [&](const QJsonObject& cp, std::function<void(Error)> ack) {
                if (!cp.isEmpty()) savedJournal = cp;
                ack({});
            };
            // Fail all chunk uploads so upload fails with an active resumable session kept in journal.
            f.rules({QJsonObject{{"call", "resumable_chunk"}, {"times", 10}, {"status", 503}}});
            const auto failed = f.upload(req);
            QVERIFY(failed.status != QString("uploaded"));
            QVERIFY(!savedJournal["uploadId"].toString().isEmpty());
            const auto activeResumables = [&] {
                int count = 0;
                const auto map = f.state()["resumable"].toObject();
                for (auto it = map.begin(); it != map.end(); ++it)
                    if (!it.value().toObject()["aborted"].toBool()) ++count;
                return count;
            };
            QCOMPARE(activeResumables(), 1);

            // Persist into HistoryStore and run OperationService::cleanup() end-to-end.
            QTemporaryDir appDir;
            SettingsService settings(appDir.filePath("config.json"), [&](const QString& prov, const QJsonObject& s) {
                return prov == gcs::providerId ? gcs::validateSettings(s) : Error{};
            });
            auto doc = Settings::defaults();
            doc["profiles"] = QJsonArray{QJsonObject{{"id", f.destination.profileId}, {"label", "GCS"}, {"provider", "gcs"},
                                                     {"settings", f.destination.settings}, {"credentials", f.destination.credentialReference}}};
            QVERIFY(settings.save(doc, {}));
            ProviderRegistry providers;
            providers.add(gcs::providerId, std::shared_ptr<StorageProvider>(&f.provider, [](StorageProvider*) {}));
            test::Source source;
            OperationService ops(appDir.path(), settings, providers, source);
            PUTGD_TRY_VERIFY(ops.ready());
            HistoryStore store(ops.databasePath());
            QVERIFY2(!store.error(), qPrintable(store.error().code + ": " + store.error().message));
            Operation op;
            op.id = QStringLiteral("op-gcs-cleanup");
            op.action = QStringLiteral("upload");
            op.advance(OperationState::Failed);
            op.created = QDateTime::currentDateTimeUtc().addDays(-10).toString(Qt::ISODateWithMs);
            op.destination = f.destination;
            OperationItem item;
            item.artifact = req.artifact;
            item.artifact.category = QStringLiteral("other");
            item.candidate = req.candidate;
            item.publicationId = req.publicationId;
            item.uploadStatus = QStringLiteral("failed");
            item.uploadJournal = savedJournal;
            op.items = {item};
            const auto saveErr = store.saveOperation(op);
            QVERIFY2(!saveErr, qPrintable(saveErr.code + ": " + saveErr.message));
            QCOMPARE(store.journaledOperations(), QStringList{op.id});

            // Public HistoryStore::detail must never expose private uploadJournal session URIs.
            Error detailErr;
            const auto detail = store.detail(item.artifact.id, &detailErr);
            QVERIFY2(!detailErr, qPrintable(detailErr.code + ": " + detailErr.message));
            QVERIFY(!detail.contains("uploadJournal"));

            QJsonObject cleanupOut;
            Error cleanupErr;
            QEventLoop loop;
            ops.cleanup([&](Error e, QJsonObject r) { cleanupErr = e; cleanupOut = r; loop.quit(); });
            loop.exec();
            QVERIFY2(!cleanupErr, qPrintable(cleanupErr.code + ": " + cleanupErr.message));
            QCOMPARE(cleanupOut["abortedUploads"].toInt(), 1);
            QCOMPARE(activeResumables(), 0);
            QVERIFY(store.journaledOperations().isEmpty());
        }

        // S2 overflow guard: Range: bytes=0-9223372036854775807 (INT64_MAX) must reject cleanly without signed overflow.
        {
            GcsFixture f({256 * kib, 256 * kib});
            f.reset();
            auto req = f.request(QStringLiteral("max-range.bin"), synthetic(600 * kib));
            f.rules({QJsonObject{{"call", "resumable_chunk"}, {"times", 1}, {"status", 308},
                                 {"headers", QJsonObject{{"Range", "bytes=0-9223372036854775807"}}}}});
            const auto out = f.upload(req);
            QCOMPARE(out.status, QString("failed"));
            QCOMPARE(out.error.code, QString("gcs_protocol"));
        }

        // Multipart retry: a transient 503 followed by 200 must clear the prior attempt's error and succeed.
        {
            GcsFixture f;
            f.reset();
            auto req = f.request(QStringLiteral("retry-ok.txt"), QByteArray("hello retry"));
            f.rules({QJsonObject{{"call", "upload_multipart"}, {"times", 1}, {"status", 503}}});
            const auto out = f.upload(req);
            QCOMPARE(out.status, QString("uploaded"));
            QVERIFY(!out.error);
        }

        // Uncertainty preservation: if a multipart upload gets 503 after sending the body and the follow-up
        // metadata lookup fails with 403 (gcs_permission_denied), the upload outcome stays unknown (not failed).
        {
            GcsFixture f;
            f.reset();
            auto req = f.request(QStringLiteral("uncertain-403.txt"), QByteArray("uncertain body"));
            f.rules({QJsonObject{{"call", "upload_multipart"}, {"times", 1}, {"status", 503}},
                     QJsonObject{{"call", "object_get"}, {"times", 1}, {"status", 403}}});
            const auto out = f.upload(req);
            QCOMPARE(out.status, QString("unknown"));
            QCOMPARE(out.error.code, QString("gcs_permission_denied"));
        }

        // S14: cancellation arriving during synthetic cleanup's identity lookup must NOT abort cleanup or
        // orphan the test object, and must still skip the resumable probe and report cancelled.
        {
            GcsFixture f;
            f.reset();
            auto cancel = std::make_shared<std::atomic_bool>(false);
            std::thread trigger;
            QJsonObject out;
            Error err;
            f.provider.testDestination(f.destination,
                [&](const QJsonObject& cp, std::function<void(Error)> ack) {
                    if (cp["phase"].toString() == QLatin1String("synthetic_uploaded")) {
                        f.rules({QJsonObject{{"call", "object_get"}, {"times", 1}, {"delayMs", 500}}});
                        trigger = std::thread([cancel] {
                            std::this_thread::sleep_for(std::chrono::milliseconds(150));
                            cancel->store(true);
                        });
                    }
                    ack({});
                },
                [&](QJsonObject r, Error e) { out = r; err = e; },
                cancel);
            if (trigger.joinable()) trigger.join();
            QCOMPARE(out["cleanupStatus"].toString(), QString("removed"));
            QVERIFY(f.state()["objects"].toObject().isEmpty());
            QVERIFY(!out.contains("resumable"));
            QCOMPARE(err.code, QString("cancelled"));
        }

        // S15: cancellation arriving during resumable-probe DELETE must NOT be discarded when abort finishes;
        // the session must be aborted cleanly and testDestination must still report cancelled.
        {
            GcsFixture f;
            f.reset();
            auto cancel = std::make_shared<std::atomic_bool>(false);
            std::thread trigger;
            QJsonObject out;
            Error err;
            f.provider.testDestination(f.destination,
                [&](const QJsonObject& cp, std::function<void(Error)> ack) {
                    if (cp["phase"].toString() == QLatin1String("synthetic_resumable_started")) {
                        f.rules({QJsonObject{{"call", "resumable_abort"}, {"times", 1}, {"delayMs", 500}}});
                        trigger = std::thread([cancel] {
                            std::this_thread::sleep_for(std::chrono::milliseconds(150));
                            cancel->store(true);
                        });
                    }
                    ack({});
                },
                [&](QJsonObject r, Error e) { out = r; err = e; },
                cancel);
            if (trigger.joinable()) trigger.join();
            QCOMPARE(out["cleanupStatus"].toString(), QString("removed"));
            QCOMPARE(out["resumable"].toObject()["cancel"].toString(), QString("cancelled"));
            QVERIFY(f.state()["objects"].toObject().isEmpty());
            QCOMPARE(err.code, QString("cancelled"));
        }
    }

    // #2397: openSession keeps one putgd-gcs-worker and its OAuth2 access token across checkName,
    // upload and stat, exits cleanly when the session ends, and never shares workers across accounts.
    void sessionKeepsWorkerAndCachesTokenWithoutAccountBleed() {
        GcsFixture f;
        f.reset();
        const auto workers = [] { return test::childProcesses("putgd-gcs-worker"); };
        const auto tokenEvents = [&] {
            int count = 0;
            for (const auto& e : f.state()["events"].toArray())
                if (e.toObject()["call"].toString() == QLatin1String("token")) ++count;
            return count;
        };
        {
            const auto session = f.provider.openSession(f.destination);
            const auto req = f.request("kept-gcs.txt", "gcs kept payload");
            const auto kept = workers();
            QCOMPARE(kept.size(), 1);
            QCOMPARE(f.provider.diagnostics()["retainedHelpers"].toInt(), 1);
            QCOMPARE(tokenEvents(), 1);

            const auto uploaded = f.upload(req);
            QCOMPARE(uploaded.status, QString("uploaded"));
            QCOMPARE(workers(), kept);
            QCOMPARE(tokenEvents(), 1); // Token reused inside the kept worker!

            const auto st = f.await<StatResult>([&](auto cb) { f.provider.stat(uploaded.receipt, cb); });
            QCOMPARE(st.status, QString("own"));
            QCOMPARE(workers(), kept);
            QCOMPARE(tokenEvents(), 1);

            // Second destination with a different service account must NOT reuse the first worker or token.
            auto destB = f.destination;
            destB.profileId = QStringLiteral("gcs-fixture-b");
            const QJsonObject saB{
                {"type", QStringLiteral("service_account")},
                {"client_email", QStringLiteral("second-account@synthetic-project.iam.gserviceaccount.com")},
                {"private_key", f.keyPair.privatePem},
                {"token_uri", f.base + QStringLiteral("/token")},
            };
            Credentials credB;
            credB.values.insert(gcs::serviceAccountKey(), QString::fromUtf8(QJsonDocument(saB).toJson(QJsonDocument::Compact)));
            f.credentials.setSession(destB.profileId, credB);
            const auto sessB = f.provider.openSession(destB);
            const auto checkB = f.await<NameCheck>([&](auto cb) { f.provider.checkName(destB, QStringLiteral("other.txt"), cb); });
            QCOMPARE(checkB.status, QString("absent"));
            QCOMPARE(workers().size(), 2);
            QCOMPARE(tokenEvents(), 2);
        }
        QVERIFY(workers().isEmpty());
        QCOMPARE(f.provider.diagnostics()["retainedHelpers"].toInt(), 0);

        // Outside a session, requests stay one-shot.
        const auto oneShot = f.request("one-shot-gcs.txt", "one shot");
        QCOMPARE(oneShot.condition, QString("absent"));
        QVERIFY(workers().isEmpty());
        QCOMPARE(f.provider.diagnostics()["retainedHelpers"].toInt(), 0);
    }
};

QTEST_GUILESS_MAIN(GcsIntegrationTest)
#include "test_gcs.moc"
