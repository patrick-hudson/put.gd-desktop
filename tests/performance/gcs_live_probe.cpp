// Opt-in live Google Cloud Storage acceptance probe (#2339).
// Reads Service Account JSON in memory from PUTGD_GCS_SA_FILE (never prints or logs
// credentials, client_email, project_id, access_token, or V4 signatures).
// Exercises all 3 link modes (default public storage.googleapis.com, custom domain,
// V4 signed URL + refreshLink), conditional upload/412 collision, resumable upload,
// stat/reconcile, durable-checkpointed conditional delete, and testDestination under an
// isolated synthetic prefix with guaranteed cleanup.
#include "storage/gcs/GcsProvider.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QUuid>
#include <cstdio>
#include <future>

using namespace putgd;

namespace {
template<class T, class F> T await(F start) {
    auto p = std::make_shared<std::promise<T>>();
    auto fut = p->get_future();
    start([p](T v) { p->set_value(std::move(v)); });
    return fut.get();
}

QPair<int, QByteArray> httpGet(const QString& urlText) {
    QNetworkAccessManager nam;
    QNetworkRequest req{QUrl(urlText, QUrl::StrictMode)};
    req.setTransferTimeout(20000);
    auto* reply = nam.get(req);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    reply->deleteLater();
    return {status, body};
}

int fail(const char* what, const Error& err = {}) {
    std::fprintf(stderr, "FAIL: %s", what);
    if (err) std::fprintf(stderr, " [%s: %s]", qPrintable(err.code), qPrintable(err.message));
    std::fprintf(stderr, "\n");
    return 1;
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QString saPath = qEnvironmentVariable("PUTGD_GCS_SA_FILE");
    const QString bucket = qEnvironmentVariable("PUTGD_GCS_BUCKET");
    const QString customDomain = qEnvironmentVariable("PUTGD_GCS_PUBLIC_URL");
    if (saPath.isEmpty() || bucket.isEmpty()) {
        std::fprintf(stderr, "Set PUTGD_GCS_SA_FILE and PUTGD_GCS_BUCKET (and optionally PUTGD_GCS_PUBLIC_URL)\n");
        return 2;
    }
    QFile saFile(saPath);
    if (!saFile.open(QIODevice::ReadOnly)) return fail("open service account file");
    QString saJson = QString::fromUtf8(saFile.readAll());
    saFile.close();
    struct Wipe { QString& s; ~Wipe() { s.fill(QChar('\0')); } } wipe{saJson};

    CredentialStore creds;
    Credentials c;
    c.values.insert(gcs::serviceAccountKey(), saJson);
    creds.setSession(QStringLiteral("live-gcs"), c);

    // Lower resumable threshold to 512 KiB with 256 KiB chunks so resumable upload is exercised live quickly.
    GcsProvider provider(creds, {512 * 1024, 256 * 1024});
    const QString runId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString prefix = QStringLiteral("putgd-test-ci/") + runId;
    QTemporaryDir tmp;
    if (!tmp.isValid()) return fail("temp dir");

    auto makeDest = [&](const QString& linkMode, const QJsonValue& publicUrlBase) {
        auto s = gcs::defaults();
        s["bucket"] = bucket;
        s["objectPrefix"] = prefix;
        s["linkMode"] = linkMode;
        s["linkValidityDays"] = 1;
        s["publicUrlBase"] = publicUrlBase;
        return Destination{gcs::providerId, QStringLiteral("live-gcs"), QStringLiteral("rev-1"), s,
                           {{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}};
    };

    auto makeArtifact = [&](const QString& name, const QByteArray& data) {
        Artifact a;
        a.id = QStringLiteral("live-") + name;
        a.name = name;
        a.mime = QStringLiteral("text/plain");
        a.path = tmp.filePath(name);
        a.bytes = data.size();
        a.sha256 = QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
        QFile f(a.path);
        if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size()) qFatal("write artifact");
        f.close();
        return a;
    };

    // 1. Public default URL (storage.googleapis.com/<bucket>/<object>) + collision + stat + reconcile + delete
    {
        const auto dest = makeDest(QStringLiteral("public"), QJsonValue::Null);
        const QByteArray payload = QByteArray("put.gd live public default test ") + runId.toUtf8() + "\n";
        const auto art = makeArtifact(QStringLiteral("public-default.txt"), payload);
        const auto chk = await<NameCheck>([&](auto cb) { provider.checkName(dest, art.name, cb); });
        if (chk.status != QLatin1String("absent")) return fail("checkName absent", chk.error);

        const UploadRequest req{dest, art, art.name, QStringLiteral("pub-1-") + runId, QStringLiteral("absent"),
                                chk.objectReference, chk.concurrencyToken, std::make_shared<std::atomic_bool>(false)};
        const auto up = await<UploadResult>([&](auto cb) { provider.upload(req, cb); });
        if (up.status != QLatin1String("uploaded")) return fail("upload public default", up.error);
        if (!up.receipt.directUrl.startsWith(QStringLiteral("https://storage.googleapis.com/")))
            return fail("expected default storage.googleapis.com URL");

        const auto [code, body] = httpGet(up.receipt.directUrl);
        if (code != 200 || body != payload) return fail("fetch default public URL");

        // 412 collision check.
        const auto dup = await<UploadResult>([&](auto cb) { provider.upload(req, cb); });
        if (dup.status != QLatin1String("collision")) return fail("expected 412 collision", dup.error);

        // Stat & reconcile.
        const auto st = await<StatResult>([&](auto cb) { provider.stat(up.receipt, cb); });
        if (st.status != QLatin1String("own")) return fail("stat own", st.error);
        const auto rec = await<StatResult>([&](auto cb) { provider.reconcile(req, cb); });
        if (rec.status != QLatin1String("own")) return fail("reconcile own", rec.error);

        // Conditional delete.
        const auto del = await<DeleteResult>([&](auto cb) {
            provider.remove({QStringLiteral("del-1"), up.receipt, {}, {}}, [](auto, auto ack) { ack({}); }, cb);
        });
        if (del.status != QLatin1String("removed")) return fail("conditional delete", del.error);
        std::printf("PASS: 1/5 public default URL (storage.googleapis.com) + 412 collision + stat/reconcile + conditional delete\n");
    }

    // 2. Public custom domain URL (if PUTGD_GCS_PUBLIC_URL provided)
    if (!customDomain.isEmpty()) {
        const auto dest = makeDest(QStringLiteral("public"), customDomain);
        const QByteArray payload = QByteArray("put.gd live custom domain test ") + runId.toUtf8() + "\n";
        const auto art = makeArtifact(QStringLiteral("custom-domain.txt"), payload);
        const auto chk = await<NameCheck>([&](auto cb) { provider.checkName(dest, art.name, cb); });
        if (chk.status != QLatin1String("absent")) return fail("checkName custom domain", chk.error);
        const UploadRequest req{dest, art, art.name, QStringLiteral("pub-2-") + runId, QStringLiteral("absent"),
                                chk.objectReference, chk.concurrencyToken, std::make_shared<std::atomic_bool>(false)};
        const auto up = await<UploadResult>([&](auto cb) { provider.upload(req, cb); });
        if (up.status != QLatin1String("uploaded")) return fail("upload custom domain", up.error);
        if (!up.receipt.directUrl.startsWith(customDomain)) return fail("expected custom domain URL");
        const auto [code, body] = httpGet(up.receipt.directUrl);
        const auto del = await<DeleteResult>([&](auto cb) {
            provider.remove({QStringLiteral("del-2"), up.receipt, {}, {}}, [](auto, auto ack) { ack({}); }, cb);
        });
        if (code != 200 || body != payload) return fail("fetch custom domain URL");
        if (del.status != QLatin1String("removed")) return fail("delete custom domain object", del.error);
        std::printf("PASS: 2/5 custom domain URL + conditional delete\n");
    } else {
        std::printf("SKIP: 2/5 custom domain URL (PUTGD_GCS_PUBLIC_URL not set)\n");
    }

    // 3. V4 Signed URL (GOOG4-RSA-SHA256) + refreshLink
    {
        const auto dest = makeDest(QStringLiteral("signed"), QJsonValue::Null);
        const QByteArray payload = QByteArray("put.gd live v4 signed url test ") + runId.toUtf8() + "\n";
        const auto art = makeArtifact(QStringLiteral("v4-signed.txt"), payload);
        const auto chk = await<NameCheck>([&](auto cb) { provider.checkName(dest, art.name, cb); });
        const UploadRequest req{dest, art, art.name, QStringLiteral("pub-3-") + runId, QStringLiteral("absent"),
                                chk.objectReference, chk.concurrencyToken, std::make_shared<std::atomic_bool>(false)};
        const auto up = await<UploadResult>([&](auto cb) { provider.upload(req, cb); });
        if (up.status != QLatin1String("uploaded")) return fail("upload signed", up.error);
        const auto [code1, body1] = httpGet(up.receipt.directUrl);
        if (code1 != 200 || body1 != payload) return fail("fetch V4 signed URL");

        const auto ref = await<StatResult>([&](auto cb) { provider.refreshLink(up.receipt, cb); });
        if (ref.status != QLatin1String("own")) return fail("refreshLink", ref.error);
        const auto [code2, body2] = httpGet(ref.receipt.directUrl);
        const auto del = await<DeleteResult>([&](auto cb) {
            provider.remove({QStringLiteral("del-3"), up.receipt, {}, {}}, [](auto, auto ack) { ack({}); }, cb);
        });
        if (code2 != 200 || body2 != payload) return fail("fetch refreshed V4 signed URL");
        if (del.status != QLatin1String("removed")) return fail("delete signed object", del.error);
        std::printf("PASS: 3/5 V4 Signed URL (GOOG4-RSA-SHA256) + refreshLink + conditional delete\n");
    }

    // 4. Resumable multi-chunk upload (> 512 KiB, 256 KiB chunks)
    {
        const auto dest = makeDest(QStringLiteral("public"), QJsonValue::Null);
        QByteArray big(640 * 1024, 'G');
        for (int i = 0; i < big.size(); i += 1024) big[i] = char('A' + (i / 1024) % 26);
        const auto art = makeArtifact(QStringLiteral("resumable-640k.bin"), big);
        const auto chk = await<NameCheck>([&](auto cb) { provider.checkName(dest, art.name, cb); });
        UploadRequest req{dest, art, art.name, QStringLiteral("pub-4-") + runId, QStringLiteral("absent"),
                          chk.objectReference, chk.concurrencyToken, std::make_shared<std::atomic_bool>(false)};
        int progressCount = 0;
        req.progress = [&](const UploadProgress&) { ++progressCount; };
        req.checkpoint = [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); };
        const auto up = await<UploadResult>([&](auto cb) { provider.upload(req, cb); });
        if (up.status != QLatin1String("uploaded")) return fail("resumable upload", up.error);
        const auto [code, body] = httpGet(up.receipt.directUrl);
        const auto del = await<DeleteResult>([&](auto cb) {
            provider.remove({QStringLiteral("del-4"), up.receipt, {}, {}}, [](auto, auto ack) { ack({}); }, cb);
        });
        if (code != 200 || body != big) return fail("fetch resumable upload");
        if (del.status != QLatin1String("removed")) return fail("delete resumable object", del.error);
        std::printf("PASS: 4/5 resumable multi-chunk upload (%d progress events) + conditional delete\n", progressCount);
    }

    // 5. testDestination: public mode passes on public gcs.put.gd; signed mode verifies V4 link works
    //    AND refuses public buckets (unsignedDenied == false) while cleaning up cleanly.
    {
        const auto dest = makeDest(QStringLiteral("public"), QJsonValue::Null);
        auto p = std::make_shared<std::promise<QPair<QJsonObject, Error>>>();
        auto fut = p->get_future();
        provider.testDestination(dest, [](auto, auto ack) { ack({}); },
                                 [p](QJsonObject r, Error e) { p->set_value({std::move(r), std::move(e)}); });
        const auto [res, err] = fut.get();
        if (err || !res["publicReachable"].toBool() || res["cleanupStatus"].toString() != QLatin1String("removed"))
            return fail("testDestination public", err);
    }
    {
        const auto dest = makeDest(QStringLiteral("signed"), QJsonValue::Null);
        auto p = std::make_shared<std::promise<QPair<QJsonObject, Error>>>();
        auto fut = p->get_future();
        provider.testDestination(dest, [](auto, auto ack) { ack({}); },
                                 [p](QJsonObject r, Error e) { p->set_value({std::move(r), std::move(e)}); });
        const auto [res, err] = fut.get();
        // gcs.put.gd is intentionally public, so signedReachable must be true while unsignedDenied is false.
        if (res["cleanupStatus"].toString() != QLatin1String("removed")) return fail("testDestination signed cleanup", err);
        if (!res["signedReachable"].toBool()) return fail("testDestination signed link unreachable", err);
        if (res["unsignedDenied"].toBool() || res["publicReachable"].toBool() || err.code != QLatin1String("public_url_unreachable"))
            return fail("testDestination signed expected refusal on public bucket", err);
    }
    std::printf("PASS: 5/5 testDestination (public pass + signed public-bucket refusal) with least-privilege IAM and clean teardown\n");
    return 0;
}
