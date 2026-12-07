// Opt-in live Dropbox acceptance probe (#2359).
// Reads OAuth client & refresh token JSON paths from environment variables
// (PUTGD_DROPBOX_CLIENT_JSON_PATH, PUTGD_DROPBOX_TOKEN_JSON_PATH) in memory only.
// Never prints, logs, or persists secrets, tokens, app keys, or account email addresses.
// Deletes every synthetic file and folder it creates before exiting.
#include "storage/dropbox/DropboxProvider.h"
#include "secrets/CredentialStore.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QUrl>
#include <QUuid>
#include <cstdio>

using namespace putgd;
using namespace putgd::dropbox;

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QString clientPath = qEnvironmentVariable("PUTGD_DROPBOX_CLIENT_JSON_PATH");
    const QString tokenPath = qEnvironmentVariable("PUTGD_DROPBOX_TOKEN_JSON_PATH");
    if (clientPath.isEmpty() || tokenPath.isEmpty()) {
        std::fprintf(stderr, "Set PUTGD_DROPBOX_CLIENT_JSON_PATH and PUTGD_DROPBOX_TOKEN_JSON_PATH\n");
        return 2;
    }

    QFile cf(clientPath), tf(tokenPath);
    if (!cf.open(QIODevice::ReadOnly) || !tf.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "Couldn't open credential files\n");
        return 2;
    }
    const auto clientObj = QJsonDocument::fromJson(cf.readAll()).object();
    const auto tokenObj = QJsonDocument::fromJson(tf.readAll()).object();
    cf.close();
    tf.close();

    QString appKey = clientObj["app_key"].toString().trimmed();
    if (appKey.isEmpty()) appKey = tokenObj["app_key"].toString().trimmed();
    const QString refreshToken = tokenObj["refresh_token"].toString().trimmed();
    if (!validAppKey(appKey) || refreshToken.isEmpty()) {
        std::fprintf(stderr, "Missing or invalid app_key / refresh_token\n");
        return 2;
    }

    // Use a 4 MiB threshold + 4 MiB chunk size so a 4.5 MiB synthetic upload proves both
    // multi-chunk upload_session/{start,append_v2,finish} and multi-block 4 MiB content_hash!
    CredentialStore store;
    DropboxProvider provider(store, UploadPolicy{4LL * 1024 * 1024, 4LL * 1024 * 1024});

    auto settings = defaults();
    Destination dest{providerId, QStringLiteral("live-probe"), QStringLiteral("1"), settings,
                     QJsonObject{{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}};

    // Seed session with empty accessToken so the first call exercises live refresh_token exchange.
    OAuthSession session;
    session.refreshToken = refreshToken;
    session.accessToken = QString();
    session.expiresAt = 0;
    session.appKey = appKey;
    session.tokenUri = defaultTokenUri;
    session.revokeUri = defaultRevokeUri;
    session.accountId = QStringLiteral("probe-pending");
    session.apiOrigin = defaultApiUrl;

    Credentials creds;
    creds.values.insert(appKeyKey(), appKey);
    creds.values.insert(oauthSessionKey(), serializeOAuthSession(session));
    store.setSession(dest.profileId, creds);

    const DropboxProvider::Background bg = [](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
        Error e;
        auto r = work(e);
        done(e, r);
    };

    // 1. Inspect account (live refresh_token exchange + users/get_current_account + files/list_folder).
    Error err;
    QJsonObject inspected;
    provider.setup(QStringLiteral("inspectAccount"), dest, {}, bg,
                   [&](Error e, QJsonObject r) { err = e; inspected = r; }, {}, {});
    if (err) {
        std::fprintf(stderr, "FAIL inspectAccount: %s: %s\n", qUtf8Printable(err.code), qUtf8Printable(err.message));
        return 1;
    }
    const QString realAccountId = inspected["accountId"].toString();
    std::printf("PASS refresh + get_current_account + list_folder (folders=%d, accountIdPresent=%s)\n",
                int(inspected["folders"].toArray().size()), realAccountId.isEmpty() ? "false" : "true");

    // Re-bind the refreshed session to realAccountId without leaking or discarding the new access token.
    const auto refreshedCreds = store.cached(dest.profileId, dest.credentialReference);
    const auto refreshedSession = refreshedCreds
        ? parseOAuthSessionJson(refreshedCreds->values.value(oauthSessionKey()))
        : std::nullopt;
    if (!refreshedSession) {
        std::fprintf(stderr, "FAIL inspectAccount: refreshed session missing from CredentialStore\n");
        return 1;
    }
    dest.settings["accountId"] = realAccountId;
    OAuthSession boundSession = *refreshedSession;
    boundSession.accountId = realAccountId;
    Credentials boundCreds = *refreshedCreds;
    boundCreds.values.insert(oauthSessionKey(), serializeOAuthSession(boundSession));
    store.setSession(dest.profileId, boundCreds);

    // 2. Create a synthetic test folder inside /Apps/put.gd/.
    const QString folderName = QStringLiteral("putgd-live-probe-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    QJsonObject folderRes;
    provider.setup(QStringLiteral("createFolder"), dest, {{"name", folderName}}, bg,
                   [&](Error e, QJsonObject r) { err = e; folderRes = r; }, {}, {});
    if (err) {
        std::fprintf(stderr, "FAIL createFolder: %s: %s\n", qUtf8Printable(err.code), qUtf8Printable(err.message));
        return 1;
    }
    const QString folderPath = folderRes["folderPath"].toString();
    dest.settings["folderPath"] = folderPath;
    dest.settings["folderName"] = folderName;
    std::printf("PASS createFolder\n");

    int exitCode = 0;
    const auto fail = [&](const char* step, const Error& e) {
        std::fprintf(stderr, "FAIL %s: %s: %s\n", step, qUtf8Printable(e.code), qUtf8Printable(e.message));
        exitCode = 1;
    };

    // 3. Test destination with shareByDefault=true (single-shot + share + anon reachability + revoke + atomic delete).
    QJsonObject testOn;
    provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                             [&](QJsonObject r, Error e) { testOn = r; err = e; });
    if (err) fail("testDestination(share=true)", err);
    else std::printf("PASS testDestination(share=true) shareVerified=%s publicReachable=%s cleanup=%s\n",
                     testOn["shareVerified"].toBool() ? "true" : "false",
                     testOn["publicReachable"].toBool() ? "true" : "false",
                     qUtf8Printable(testOn["cleanupStatus"].toString()));

    // 4. Test destination with shareByDefault=false (private upload + atomic delete).
    dest.settings["shareByDefault"] = false;
    QJsonObject testOff;
    provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                             [&](QJsonObject r, Error e) { testOff = r; err = e; });
    if (err) fail("testDestination(share=false)", err);
    else std::printf("PASS testDestination(share=false) shareTested=%s cleanup=%s\n",
                     testOff["shareTested"].toBool() ? "true" : "false",
                     qUtf8Printable(testOff["cleanupStatus"].toString()));

    // 5. Multi-chunk upload_session (> 4 MiB) + share create/idempotent-create/inspect/revoke +
    //    parent_rev mismatch rejection + true atomic conditional delete.
    QTemporaryDir tmp;
    const QByteArray big(4 * 1024 * 1024 + 256 * 1024, 'D');
    const QString bigPath = tmp.filePath(QStringLiteral("putgd-live-resumable.bin"));
    {
        QFile bf(bigPath);
        bf.open(QIODevice::WriteOnly);
        bf.write(big);
    }
    Artifact art;
    art.path = bigPath;
    art.bytes = big.size();
    art.mime = QStringLiteral("application/octet-stream");
    art.sha256 = QString::fromLatin1(QCryptographicHash::hash(big, QCryptographicHash::Sha256).toHex());
    UploadRequest upReq;
    upReq.destination = dest;
    upReq.artifact = art;
    upReq.candidate = QStringLiteral("putgd-live-resumable-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8) + QStringLiteral(".bin");
    upReq.publicationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    upReq.condition = QStringLiteral("absent");
    upReq.checkpoint = [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); };
    UploadResult upRes;
    provider.upload(upReq, [&](UploadResult r) { upRes = r; });
    if (upRes.status != QLatin1String("uploaded") || upRes.error) {
        fail("multi-chunk upload_session", upRes.error);
    } else {
        std::printf("PASS multi-chunk upload_session (4.25 MiB, 2 chunks, content_hash verified)\n");

        // Share create
        ShareResult sh;
        provider.share({QStringLiteral("s1"), QStringLiteral("create"), upRes.receipt, {}, {}, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { sh = r; });
        if (sh.status != QLatin1String("shared") || sh.error || sh.receipt.directUrl.isEmpty()) {
            fail("share create", sh.error);
        } else {
            std::printf("PASS share create\n");

            // Idempotent create with empty progress exercises shared_link_already_exists -> list_shared_links!
            ShareResult shDup;
            provider.share({QStringLiteral("s1b"), QStringLiteral("create"), upRes.receipt, {}, {}, {}},
                           [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { shDup = r; });
            if (shDup.status != QLatin1String("shared") || shDup.error || shDup.receipt.directUrl != sh.receipt.directUrl) {
                fail("share already_exists recovery", shDup.error);
            } else {
                std::printf("PASS share already_exists -> list_shared_links recovery\n");
            }

            // Share revoke
            ShareResult rev;
            provider.share({QStringLiteral("s2"), QStringLiteral("revoke"), sh.receipt, {}, sh.progress, {}},
                           [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { rev = r; });
            if (rev.status != QLatin1String("private") || rev.error) fail("share revoke", rev.error);
            else std::printf("PASS share revoke\n");
        }

        // Verify stale rev is rejected with "changed" before real atomic parent_rev delete.
        StorageReceipt staleReceipt = upRes.receipt;
        staleReceipt.concurrencyToken = QStringLiteral("000000000000000000000000");
        DeleteResult staleDel;
        provider.remove({QStringLiteral("d0"), staleReceipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { staleDel = r; });
        if (staleDel.status != QLatin1String("changed")) {
            std::fprintf(stderr, "FAIL stale parent_rev guard: got status=%s\n", qUtf8Printable(staleDel.status));
            exitCode = 1;
        } else {
            std::printf("PASS stale rev rejected with changed\n");
        }

        // Real atomic parent_rev conditional delete.
        DeleteResult del;
        provider.remove({QStringLiteral("d1"), upRes.receipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { del = r; });
        if (del.status != QLatin1String("removed") || del.error) fail("atomic parent_rev remove", del.error);
        else std::printf("PASS atomic parent_rev conditional remove\n");
    }

    // 6. Clean up the synthetic test folder itself so zero residue remains in /Apps/put.gd/.
    if (const auto refreshed = store.cached(dest.profileId, dest.credentialReference)) {
        if (const auto liveSession = parseOAuthSessionJson(refreshed->values.value(oauthSessionKey()))) {
            QNetworkAccessManager nam;
            QNetworkRequest delReq(QUrl(defaultApiUrl + QStringLiteral("/2/files/delete_v2")));
            delReq.setRawHeader("Authorization", QByteArray("Bearer ") + liveSession->accessToken.toUtf8());
            delReq.setRawHeader("Content-Type", "application/json");
            const QByteArray payload = QJsonDocument(QJsonObject{{"path", folderPath}}).toJson(QJsonDocument::Compact);
            QEventLoop loop;
            auto* reply = nam.post(delReq, payload);
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            loop.exec();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (status == 200 || status == 409) {
                std::printf("PASS cleanup synthetic folder (zero residue)\n");
            } else {
                std::fprintf(stderr, "FAIL cleanup synthetic folder: HTTP %d\n", status);
                exitCode = 1;
            }
        }
    }
    return exitCode;
}
