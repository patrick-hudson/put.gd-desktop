// Opt-in live Google Drive acceptance probe (#2346).
// Reads OAuth Desktop client JSON and refresh token JSON paths from environment variables
// (PUTGD_GDRIVE_CLIENT_JSON_PATH, PUTGD_GDRIVE_TOKEN_JSON_PATH) in memory only.
// Never prints, logs, or persists secrets, tokens, or account email addresses.
// Deletes every synthetic file and folder it creates before exiting.
#include "storage/gdrive/GDriveProvider.h"
#include "secrets/CredentialStore.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QUrl>
#include <QUuid>
#include <cstdio>

using namespace putgd;
using namespace putgd::gdrive;

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QString clientPath = qEnvironmentVariable("PUTGD_GDRIVE_CLIENT_JSON_PATH");
    const QString tokenPath = qEnvironmentVariable("PUTGD_GDRIVE_TOKEN_JSON_PATH");
    if (clientPath.isEmpty() || tokenPath.isEmpty()) {
        std::fprintf(stderr, "Set PUTGD_GDRIVE_CLIENT_JSON_PATH and PUTGD_GDRIVE_TOKEN_JSON_PATH\n");
        return 2;
    }

    QFile cf(clientPath), tf(tokenPath);
    if (!cf.open(QIODevice::ReadOnly) || !tf.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "Couldn't open credential files\n");
        return 2;
    }
    const QString clientJson = QString::fromUtf8(cf.readAll());
    const auto tokenObj = QJsonDocument::fromJson(tf.readAll()).object();
    cf.close();
    tf.close();

    Error parseErr;
    const auto client = parseOAuthClientJson(clientJson, false, &parseErr);
    if (!client) {
        std::fprintf(stderr, "Invalid OAuth client JSON: %s\n", qUtf8Printable(parseErr.message));
        return 2;
    }
    const QString refreshToken = tokenObj["refresh_token"].toString();
    if (refreshToken.isEmpty()) {
        std::fprintf(stderr, "Missing refresh_token\n");
        return 2;
    }

    CredentialStore store;
    GDriveProvider provider(store, UploadPolicy{512 * 1024, 256 * 1024});

    auto settings = defaults();
    settings["folderId"] = rootFolderId;
    settings["folderName"] = QStringLiteral("My Drive (root)");
    Destination dest{providerId, QStringLiteral("live-probe"), QStringLiteral("1"), settings,
                     QJsonObject{{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}};

    // Seed session with empty accessToken so the first call exercises live refresh_token exchange!
    OAuthSession session;
    session.refreshToken = refreshToken;
    session.accessToken = QString();
    session.expiresAt = 0;
    session.clientId = client->clientId;
    session.tokenUri = client->tokenUri;
    session.revokeUri = client->revokeUri;
    session.accountId = QStringLiteral("probe-pending");
    session.apiOrigin = defaultApiUrl;

    Credentials creds;
    creds.values.insert(oauthClientKey(), clientJson);
    creds.values.insert(oauthSessionKey(), serializeOAuthSession(session));
    store.setSession(dest.profileId, creds);

    const GDriveProvider::Background bg = [](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
        Error e;
        auto r = work(e);
        done(e, r);
    };

    // 1. Inspect account (triggers live refresh_token exchange + drive/v3/about + folder listing).
    Error err;
    QJsonObject inspected;
    provider.setup(QStringLiteral("inspectAccount"), dest, {}, bg,
                   [&](Error e, QJsonObject r) { err = e; inspected = r; }, {}, {});
    if (err) {
        std::fprintf(stderr, "FAIL inspectAccount: %s: %s\n", qUtf8Printable(err.code), qUtf8Printable(err.message));
        return 1;
    }
    const QString realAccountId = inspected["accountId"].toString();
    std::printf("PASS refresh + inspectAccount (folders=%d, accountIdPresent=%s)\n",
                int(inspected["folders"].toArray().size()), realAccountId.isEmpty() ? "false" : "true");

    // Re-bind the refreshed session from CredentialStore to realAccountId, preserving the
    // newly refreshed access token and any rotated refresh token.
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

    // 2. Create a synthetic test folder.
    const QString folderName = QStringLiteral("putgd-live-probe-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    QJsonObject folderRes;
    provider.setup(QStringLiteral("createFolder"), dest, {{"name", folderName}}, bg,
                   [&](Error e, QJsonObject r) { err = e; folderRes = r; }, {}, {});
    if (err) {
        std::fprintf(stderr, "FAIL createFolder: %s: %s\n", qUtf8Printable(err.code), qUtf8Printable(err.message));
        return 1;
    }
    const QString folderId = folderRes["folderId"].toString();
    dest.settings["folderId"] = folderId;
    dest.settings["folderName"] = folderName;
    std::printf("PASS createFolder\n");

    int exitCode = 0;
    const auto fail = [&](const char* step, const Error& e) {
        std::fprintf(stderr, "FAIL %s: %s: %s\n", step, qUtf8Printable(e.code), qUtf8Printable(e.message));
        exitCode = 1;
    };

    // 3. Test destination with shareByDefault=true (multipart + share + anonymous reachability + revoke + delete + resumable probe).
    QJsonObject testOn;
    provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                             [&](QJsonObject r, Error e) { testOn = r; err = e; });
    if (err) fail("testDestination(share=true)", err);
    else std::printf("PASS testDestination(share=true) cleanup=%s resumable=%s/%s\n",
                     qUtf8Printable(testOn["cleanupStatus"].toString()),
                     qUtf8Printable(testOn["resumable"].toObject()["start"].toString()),
                     qUtf8Printable(testOn["resumable"].toObject()["cancel"].toString()));

    // 4. Test destination with shareByDefault=false (private upload).
    dest.settings["shareByDefault"] = false;
    QJsonObject testOff;
    provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                             [&](QJsonObject r, Error e) { testOff = r; err = e; });
    if (err) fail("testDestination(share=false)", err);
    else std::printf("PASS testDestination(share=false) shareTested=%s cleanup=%s\n",
                     testOff["shareTested"].toBool() ? "true" : "false",
                     qUtf8Printable(testOff["cleanupStatus"].toString()));

    // 5. Resumable upload (> 512 KiB threshold) + share create/inspect/revoke + conditional delete.
    QTemporaryDir tmp;
    const QByteArray big(600 * 1024, 'P');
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
        fail("resumable upload", upRes.error);
    } else {
        std::printf("PASS resumable upload (600 KiB)\n");
        ShareResult sh;
        provider.share({QStringLiteral("s1"), QStringLiteral("create"), upRes.receipt, {}, {}, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { sh = r; });
        if (sh.status != QLatin1String("shared") || sh.error) fail("share create", sh.error);
        else {
            std::printf("PASS share create\n");
            ShareResult rev;
            provider.share({QStringLiteral("s2"), QStringLiteral("revoke"), sh.receipt, {}, sh.progress, {}},
                           [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { rev = r; });
            if (rev.status != QLatin1String("private") || rev.error) fail("share revoke", rev.error);
            else std::printf("PASS share revoke\n");
        }
        DeleteResult del;
        provider.remove({QStringLiteral("d1"), upRes.receipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { del = r; });
        if (del.status != QLatin1String("removed") || del.error) fail("remove file", del.error);
        else std::printf("PASS conditional remove file\n");
    }

    // 6. Clean up the synthetic test folder itself so zero residue remains in Google Drive.
    if (const auto refreshed = store.cached(dest.profileId, dest.credentialReference)) {
        if (const auto liveSession = parseOAuthSessionJson(refreshed->values.value(oauthSessionKey()))) {
            QNetworkAccessManager nam;
            QNetworkRequest delReq(QUrl(defaultApiUrl + QStringLiteral("/drive/v3/files/") + QString::fromLatin1(QUrl::toPercentEncoding(folderId))));
            delReq.setRawHeader("Authorization", QByteArray("Bearer ") + liveSession->accessToken.toUtf8());
            QEventLoop loop;
            auto* reply = nam.deleteResource(delReq);
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            loop.exec();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (status == 204 || status == 200 || status == 404) {
                std::printf("PASS cleanup synthetic folder\n");
            } else {
                std::fprintf(stderr, "FAIL cleanup synthetic folder: HTTP %d\n", status);
                exitCode = 1;
            }
        }
    }
    return exitCode;
}
