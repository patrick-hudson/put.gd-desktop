#include "storage/dropbox/DropboxProvider.h"
#include "app/DestinationStatus.h"
#include "app/HistoryService.h"
#include "app/OperationService.h"
#include "app/SetupService.h"
#include "core/HistoryStore.h"
#include "core/Settings.h"
#include "core/SettingsService.h"
#include "secrets/CredentialStore.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTimer>
#include <QTest>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <atomic>
#include <thread>

using namespace putgd;
using namespace putgd::dropbox;

namespace {
class MockDropboxServer {
public:
    bool start() {
        proc_.setProgram(QStringLiteral("python3"));
        proc_.setArguments({QString::fromUtf8(DROPBOX_FIXTURE_PATH), QStringLiteral("0")});
        proc_.setProcessChannelMode(QProcess::MergedChannels);
        proc_.start();
        if (!proc_.waitForStarted(5000)) return false;
        QByteArray buf;
        const auto deadline = QDateTime::currentMSecsSinceEpoch() + 5000;
        while (QDateTime::currentMSecsSinceEpoch() < deadline) {
            if (proc_.waitForReadyRead(100)) buf.append(proc_.readAllStandardOutput());
            const int nl = buf.indexOf('\n');
            if (nl >= 0) {
                const QString line = QString::fromUtf8(buf.left(nl)).trimmed();
                if (line.startsWith(QLatin1String("READY "))) {
                    port_ = line.mid(6).toUShort();
                    return port_ > 0;
                }
            }
        }
        return false;
    }

    ~MockDropboxServer() {
        if (proc_.state() != QProcess::NotRunning) {
            proc_.terminate();
            if (!proc_.waitForFinished(3000)) {
                proc_.kill();
                proc_.waitForFinished(1000);
            }
        }
    }

    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:%1").arg(port_); }

    QJsonObject control(const QJsonObject& body) {
        QNetworkAccessManager nam;
        QNetworkRequest req(QUrl(baseUrl() + QStringLiteral("/__control")));
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        QEventLoop loop;
        auto* reply = nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        const auto out = QJsonDocument::fromJson(reply->readAll()).object();
        reply->deleteLater();
        return out;
    }

    QJsonObject state() {
        QNetworkAccessManager nam;
        QEventLoop loop;
        auto* reply = nam.get(QNetworkRequest(QUrl(baseUrl() + QStringLiteral("/__state"))));
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        const auto out = QJsonDocument::fromJson(reply->readAll()).object();
        reply->deleteLater();
        return out;
    }

private:
    QProcess proc_;
    quint16 port_ = 0;
};

// Mock keychain store supporting controlled updateIfGeneration failure / recovery for #2349 tests.
class MockKeychainStore final : public CredentialStore {
public:
    std::atomic_bool failNextUpdate{false};
    int updateCalls = 0;

    void seed(const QString& profileId, const QJsonObject& ref, Credentials value) {
        rememberRead(profileId, ref, std::move(value));
    }

    void unlock(const QString& profileId, const QJsonObject& ref, std::function<void(Error)> reply) override {
        if (cached(profileId, ref)) { reply({}); return; }
        reply({QStringLiteral("credential_setup_required"), QStringLiteral("Not found"), {{"missing", true}}});
    }

    void save(const QString& profileId, const QJsonObject& ref, Credentials value, std::function<void(Error)> reply) override {
        rememberRead(profileId, ref, std::move(value));
        reply({});
    }

    void updateIfGeneration(const QString& profileId, const QJsonObject& ref, quint64 expectedGeneration,
                            Credentials value, std::function<void(Error, quint64)> reply) override {
        ++updateCalls;
        if (failNextUpdate.exchange(false)) {
            reply({QStringLiteral("credential_store_unavailable"), QStringLiteral("Keychain locked"),
                   {{"durableWriteCommitted", false}}}, 0);
            return;
        }
        const auto cur = cached(profileId, ref);
        if (!cur || cur->generation != expectedGeneration) {
            reply({QStringLiteral("credential_stale"), QStringLiteral("Stale generation"),
                   {{"durableWriteCommitted", false}}}, 0);
            return;
        }
        rememberRead(profileId, ref, std::move(value));
        const auto after = cached(profileId, ref);
        reply({}, after ? after->generation : 0);
    }

    void erase(const QString& profileId, const QJsonObject& ref, std::function<void(Error)> reply) override {
        forget(profileId, ref);
        reply({});
    }
};

DropboxProvider::Background syncBackground() {
    return [](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
        Error e;
        auto r = work(e);
        done(e, r);
    };
}

Destination makeDest(const QString& apiUrl, const QString& profileId = QStringLiteral("dbx-1"),
                     const QString& folderPath = QString(), bool shareByDefault = true,
                     const QString& accountId = QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"),
                     const QJsonObject& ref = QJsonObject{{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}) {
    auto s = defaults();
    s["apiUrl"] = apiUrl;
    s["accountId"] = accountId;
    s["accountName"] = QStringLiteral("Alex Synthetic");
    s["folderPath"] = folderPath;
    s["shareByDefault"] = shareByDefault;
    return {providerId, profileId, QStringLiteral("1"), s, ref};
}

void seedSession(CredentialStore& store, MockDropboxServer& srv, const Destination& dest,
                 const QString& appKey = QStringLiteral("test-dropbox-app-key"), bool expired = false) {
    const auto tok = srv.control({{"seed_session", QJsonObject{
        {"client_id", appKey}, {"account_id", dest.settings["accountId"].toString()}, {"expired", expired}}}});
    OAuthSession s;
    s.refreshToken = tok["refresh_token"].toString();
    s.accessToken = expired ? tok["access_token"].toString() : tok["access_token"].toString();
    s.expiresAt = expired ? (QDateTime::currentSecsSinceEpoch() - 60)
                          : (QDateTime::currentSecsSinceEpoch() + 14400);
    s.appKey = appKey;
    s.tokenUri = tokenUriFor(dest.settings);
    s.revokeUri = revokeUriFor(dest.settings);
    s.accountId = dest.settings["accountId"].toString();
    s.accountName = QStringLiteral("Alex Synthetic");
    s.accountEmail = QStringLiteral("alex@example.test");
    s.apiOrigin = canonicalApiUrl(dest.settings);

    Credentials creds;
    creds.values.insert(appKeyKey(), appKey);
    creds.values.insert(oauthSessionKey(), serializeOAuthSession(s));
    if (dest.credentialReference["mode"].toString() == QLatin1String("session")) {
        store.setSession(dest.profileId, creds);
    } else {
        auto* mock = dynamic_cast<MockKeychainStore*>(&store);
        Q_ASSERT(mock);
        mock->seed(dest.profileId, dest.credentialReference, creds);
    }
}

Artifact writeArtifact(QTemporaryDir& dir, const QString& name, const QByteArray& bytes) {
    const QString path = dir.filePath(name);
    QFile f(path);
    f.open(QIODevice::WriteOnly);
    f.write(bytes);
    f.close();
    Artifact a;
    a.path = path;
    a.bytes = bytes.size();
    a.mime = QStringLiteral("application/octet-stream");
    a.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    return a;
}
}

class DropboxIntegrationTest final : public QObject {
    Q_OBJECT
private slots:
    void pkceSignInAndRedirectPortFallback() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        srv.control({{"add_folder", QStringLiteral("/Screenshots")}});
        srv.control({{"add_folder", QStringLiteral("/Archive")}});
        srv.control({{"add_folder", QStringLiteral("/Work")}});
        srv.control({{"list_page_size", 2}});

        // Occupy port 45821 to verify exact-match pool fallback to 45822.
        QTcpServer blocker;
        const bool blockedFirst = blocker.listen(QHostAddress::LocalHost, redirectPortMin);

        CredentialStore store;
        DropboxProvider provider(store);
        Destination dest = makeDest(srv.baseUrl(), QStringLiteral("dbx-signin"), QString(), true, QString());
        Credentials initial;
        initial.values.insert(appKeyKey(), QStringLiteral("test-dropbox-app-key"));
        store.setSession(dest.profileId, initial);

        QUrl emittedAuthUrl;
        Error setupErr;
        QJsonObject setupResult;
        bool finished = false;
        QEventLoop loop;
        QList<QThread*> bgThreads;

        const DropboxProvider::Background threadedBg = [&bgThreads](std::function<QJsonObject(Error&)> work,
                                                                    std::function<void(Error, QJsonObject)> done) {
            auto* t = QThread::create([work = std::move(work), done = std::move(done)]() mutable {
                Error e;
                auto r = work(e);
                QMetaObject::invokeMethod(QCoreApplication::instance(), [done = std::move(done), e, r]() mutable {
                    done(e, r);
                }, Qt::QueuedConnection);
            });
            bgThreads.append(t);
            t->start();
        };

        provider.setup(
            QStringLiteral("connectAccount"), dest, {}, threadedBg,
            [&](Error e, QJsonObject r) {
                setupErr = e;
                setupResult = r;
                finished = true;
                loop.quit();
            },
            [&](QJsonObject ev) {
                if (ev["event"].toString() == QLatin1String("signIn")) {
                    const QString urlStr = ev["url"].toString();
                    QMetaObject::invokeMethod(&loop, [&, urlStr]() {
                        emittedAuthUrl = QUrl(urlStr, QUrl::StrictMode);
                        // Verify auth URL parameters and redirect port fallback.
                        const QUrlQuery q(emittedAuthUrl);
                        const QString redir = q.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded);
                        const QString state = q.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
                        const QString challenge = q.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded);
                        const QString clientId = q.queryItemValue(QStringLiteral("client_id"), QUrl::FullyDecoded);
                        const QString scope = q.queryItemValue(QStringLiteral("scope"), QUrl::FullyDecoded);

                        const auto reg = srv.control({{"register_code", QJsonObject{
                            {"client_id", clientId}, {"redirect_uri", redir},
                            {"code_challenge", challenge}, {"scope", scope}}}});
                        const QString code = reg["code"].toString();

                        // First send a wrong-state probe (listener must stay alive), then valid callback.
                        auto* nam = new QNetworkAccessManager(&loop);
                        QUrl badCb(redir);
                        badCb.setQuery(QStringLiteral("state=wrong&code=nope"));
                        auto* r1 = nam->get(QNetworkRequest(badCb));
                        QObject::connect(r1, &QNetworkReply::finished, &loop, [nam, r1, redir, state, code]() {
                            r1->deleteLater();
                            QUrl goodCb(redir);
                            QUrlQuery cbq;
                            cbq.addQueryItem(QStringLiteral("state"), state);
                            cbq.addQueryItem(QStringLiteral("code"), code);
                            goodCb.setQuery(cbq);
                            auto* r2 = nam->get(QNetworkRequest(goodCb));
                            QObject::connect(r2, &QNetworkReply::finished, r2, &QObject::deleteLater);
                        });
                    }, Qt::QueuedConnection);
                }
            },
            {});

        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        if (!finished) loop.exec();
        for (QThread* t : bgThreads) {
            t->wait(5000);
            delete t;
        }

        QVERIFY2(!setupErr, qPrintable(setupErr.code + ": " + setupErr.message));
        QVERIFY(emittedAuthUrl.isValid());
        QVERIFY(authUrlAllowed(emittedAuthUrl, dest.settings));
        if (blockedFirst) {
            const QUrl redir(QUrlQuery(emittedAuthUrl).queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded));
            QCOMPARE(redir.port(), int(redirectPortMin + 1));
        }
        QCOMPARE(setupResult["accountId"].toString(), QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"));
        QCOMPARE(setupResult["accountName"].toString(), QStringLiteral("Alex Synthetic"));
        // Paginated list_folder + list_folder/continue returned all 3 folders sorted alphabetically.
        const auto folders = setupResult["folders"].toArray();
        QCOMPARE(folders.size(), 3);
        QCOMPARE(folders[0].toObject()["name"].toString(), QStringLiteral("Archive"));
        QCOMPARE(folders[1].toObject()["name"].toString(), QStringLiteral("Screenshots"));
        QCOMPARE(folders[2].toObject()["name"].toString(), QStringLiteral("Work"));
    }

    void singleShotUploadShareRevokeAndAtomicParentRevDelete() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        DropboxProvider provider(store);
        const Destination dest = makeDest(srv.baseUrl());
        seedSession(store, srv, dest);

        // Create subfolder via setup.createFolder.
        Error cfErr;
        QJsonObject cfRes;
        provider.setup(QStringLiteral("createFolder"), dest, {{"name", QStringLiteral("put.gd")}},
                       syncBackground(), [&](Error e, QJsonObject r) { cfErr = e; cfRes = r; }, {}, {});
        QVERIFY2(!cfErr, qPrintable(cfErr.message));
        QCOMPARE(cfRes["folderPath"].toString(), QStringLiteral("/put.gd"));

        Destination subDest = dest;
        subDest.settings["folderPath"] = QStringLiteral("/put.gd");
        subDest.settings["folderName"] = QStringLiteral("put.gd");

        const QString unicodeName = QString::fromUtf8("café-📷.txt");
        NameCheck nc;
        provider.checkName(subDest, unicodeName, [&](NameCheck r) { nc = r; });
        QCOMPARE(nc.status, QStringLiteral("absent"));

        QTemporaryDir tmp;
        const auto art = writeArtifact(tmp, QStringLiteral("payload.txt"), QByteArray("hello dropbox unicode!"));
        UploadRequest upReq;
        upReq.destination = subDest;
        upReq.artifact = art;
        upReq.candidate = unicodeName;
        upReq.publicationId = QStringLiteral("pub-1");
        upReq.condition = QStringLiteral("absent");
        UploadResult upRes;
        provider.upload(upReq, [&](UploadResult r) { upRes = r; });
        QVERIFY2(upRes.status == QLatin1String("uploaded"), qPrintable(upRes.error.code + ": " + upRes.error.message));
        QVERIFY(!upRes.receipt.concurrencyToken.isEmpty());
        QVERIFY(!upRes.receipt.objectReference["fileId"].toString().isEmpty());
        QCOMPARE(upRes.receipt.objectReference["contentHash"].toString().toLatin1(),
                 computeContentHash(QByteArray("hello dropbox unicode!")));

        // Duplicate name hits server-side mode:"add" collision.
        UploadResult dupRes;
        provider.upload(upReq, [&](UploadResult r) { dupRes = r; });
        QCOMPARE(dupRes.status, QStringLiteral("collision"));

        // Stat confirms ownership by receipt; reconcile never adopts by hash alone (returns unknown).
        StatResult stRes;
        provider.stat(upRes.receipt, [&](StatResult r) { stRes = r; });
        QCOMPARE(stRes.status, QStringLiteral("own"));
        StatResult recRes;
        provider.reconcile(upReq, [&](StatResult r) { recRes = r; });
        QCOMPARE(recRes.status, QStringLiteral("unknown"));
        QCOMPARE(recRes.error.code, QStringLiteral("publication_unknown"));

        // Share create, already_exists recovery, inspect, revoke.
        ShareResult sh;
        provider.share({QStringLiteral("s1"), QStringLiteral("create"), upRes.receipt, {}, {}, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { sh = r; });
        QCOMPARE(sh.status, QStringLiteral("shared"));
        QVERIFY(sh.receipt.directUrl.contains(QStringLiteral("/scl/fi/")));

        ShareResult shDup;
        provider.share({QStringLiteral("s1b"), QStringLiteral("create"), upRes.receipt, {}, {}, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { shDup = r; });
        QCOMPARE(shDup.status, QStringLiteral("shared"));
        QCOMPARE(shDup.receipt.directUrl, sh.receipt.directUrl);

        ShareResult insp;
        provider.share({QStringLiteral("s1c"), QStringLiteral("inspect"), sh.receipt, {}, sh.progress, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { insp = r; });
        QCOMPARE(insp.status, QStringLiteral("shared"));

        ShareResult rev;
        provider.share({QStringLiteral("s2"), QStringLiteral("revoke"), sh.receipt, {}, sh.progress, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { rev = r; });
        QCOMPARE(rev.status, QStringLiteral("private"));
        QVERIFY(rev.receipt.directUrl.isEmpty());

        // Atomic parent_rev race guard: server mutates rev AFTER get_metadata, right on delete_v2!
        srv.control({{"simulate_parent_rev_race", true}});
        DeleteResult raceDel;
        provider.remove({QStringLiteral("d-race"), upRes.receipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { raceDel = r; });
        QCOMPARE(raceDel.status, QStringLiteral("changed"));
        QCOMPARE(raceDel.error.code, QStringLiteral("remote_changed"));

        // Upload a second file and verify normal atomic parent_rev delete + already_missing on repeat.
        UploadRequest upReq2 = upReq;
        upReq2.candidate = QStringLiteral("delete-me.txt");
        upReq2.publicationId = QStringLiteral("pub-2");
        UploadResult upRes2;
        provider.upload(upReq2, [&](UploadResult r) { upRes2 = r; });
        QCOMPARE(upRes2.status, QStringLiteral("uploaded"));

        DeleteResult delOk;
        provider.remove({QStringLiteral("d-ok"), upRes2.receipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { delOk = r; });
        QCOMPARE(delOk.status, QStringLiteral("removed"));

        DeleteResult delAgain;
        provider.remove({QStringLiteral("d-again"), upRes2.receipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { delAgain = r; });
        QCOMPARE(delAgain.status, QStringLiteral("already_missing"));
    }

    void resumableUploadSessionAndIncorrectOffsetRecovery() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        DropboxProvider provider(store, UploadPolicy{64 * 1024, 32 * 1024});
        const Destination dest = makeDest(srv.baseUrl());
        seedSession(store, srv, dest);

        srv.control({{"incorrect_offset_once", true}});

        QTemporaryDir tmp;
        QByteArray payload(110 * 1024, '\0');
        for (int i = 0; i < payload.size(); ++i) payload[i] = char((i * 31) & 0xff);
        const auto art = writeArtifact(tmp, QStringLiteral("large.bin"), payload);

        QList<QJsonObject> checkpoints;
        UploadRequest upReq;
        upReq.destination = dest;
        upReq.artifact = art;
        upReq.candidate = QStringLiteral("large.bin");
        upReq.publicationId = QStringLiteral("pub-large");
        upReq.condition = QStringLiteral("absent");
        upReq.checkpoint = [&](const QJsonObject& cp, std::function<void(Error)> ack) {
            checkpoints.append(cp);
            ack({});
        };

        UploadResult upRes;
        provider.upload(upReq, [&](UploadResult r) { upRes = r; });
        QVERIFY2(upRes.status == QLatin1String("uploaded"), qPrintable(upRes.error.code + ": " + upRes.error.message));
        QCOMPARE(upRes.receipt.objectReference["contentHash"].toString().toLatin1(), computeContentHash(payload));
        QVERIFY(checkpoints.size() >= 3);

        const auto st = srv.state()["counts"].toObject();
        QCOMPARE(st["session_start"].toInt(), 1);
        QVERIFY(st["session_append"].toInt() >= 4); // includes the incorrect_offset retry
        QCOMPARE(st["session_finish"].toInt(), 1);
    }

    void testDestinationSharedAndPrivateModesLeaveZeroResidue() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        DropboxProvider provider(store);
        Destination dest = makeDest(srv.baseUrl());
        seedSession(store, srv, dest);

        QJsonObject resOn;
        Error errOn;
        provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                                 [&](QJsonObject r, Error e) { resOn = r; errOn = e; });
        QVERIFY2(!errOn, qPrintable(errOn.code + ": " + errOn.message));
        QVERIFY(resOn["shareTested"].toBool());
        QVERIFY(resOn["shareVerified"].toBool());
        QVERIFY(resOn["publicReachable"].toBool());
        QCOMPARE(resOn["cleanupStatus"].toString(), QStringLiteral("removed"));
        QVERIFY(srv.state()["files"].toObject().isEmpty());
        QVERIFY(srv.state()["shared_links"].toArray().isEmpty());

        dest.settings["shareByDefault"] = false;
        QJsonObject resOff;
        Error errOff;
        provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                                 [&](QJsonObject r, Error e) { resOff = r; errOff = e; });
        QVERIFY2(!errOff, qPrintable(errOff.code + ": " + errOff.message));
        QVERIFY(!resOff["shareTested"].toBool());
        QVERIFY(resOff["publicReachable"].toBool());
        QCOMPARE(resOff["cleanupStatus"].toString(), QStringLiteral("removed"));
        QVERIFY(srv.state()["files"].toObject().isEmpty());

        // Team-only share policy fails testDestination cleanly while still deleting the test file.
        dest.settings["shareByDefault"] = true;
        srv.control({{"share_team_only", true}});
        QJsonObject resPolicy;
        Error errPolicy;
        provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                                 [&](QJsonObject r, Error e) { resPolicy = r; errPolicy = e; });
        QCOMPARE(errPolicy.code, QStringLiteral("dropbox_share_policy_restricted"));
        QCOMPARE(resPolicy["cleanupStatus"].toString(), QStringLiteral("removed"));
        QVERIFY(srv.state()["files"].toObject().isEmpty());
    }

    void signOutRefreshesExpiredAccessTokenAndPreservesSharedGrant() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        MockKeychainStore store;
        DropboxProvider provider(store);
        const QJsonObject kcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/dbx-a")}};
        const Destination dest = makeDest(srv.baseUrl(), QStringLiteral("dbx-a"), QString(), true,
                                          QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), kcRef);
        seedSession(store, srv, dest, QStringLiteral("test-dropbox-app-key"), /*expired=*/true);

        // 1. Shared-reference sign-out detaches without revoking peer's grant.
        QJsonObject doc{{"profiles", QJsonArray{
            QJsonObject{{"id", QStringLiteral("dbx-a")}, {"provider", providerId},
                        {"settings", dest.settings}, {"credentials", kcRef}},
            QJsonObject{{"id", QStringLiteral("dbx-b")}, {"provider", providerId},
                        {"settings", dest.settings}, {"credentials", kcRef}}}}};
        Error soErr;
        QJsonObject soRes;
        provider.setup(
            QStringLiteral("signOut"), dest, {}, syncBackground(),
            [&](Error e, QJsonObject r) { soErr = e; soRes = r; }, {}, {},
            [](const Destination&) { return true; },
            [](const QString&, const QString&, const QString&) { return true; },
            [](const QString&, const QJsonObject&) { return true; },
            [&](const QString& pid, const QJsonObject& expected, const QJsonObject& newRef) -> Result {
                return {DropboxProvider::detachProfileInDocument(doc, pid, expected, dest.settings["apiUrl"], newRef), true, true};
            });
        QVERIFY2(!soErr, qPrintable(soErr.code + ": " + soErr.message));
        QVERIFY(!soRes["revoked"].toBool());
        QVERIFY(soRes["sharedGrantPreserved"].toBool());
        QVERIFY(soRes["credentialReferenceDetached"].toBool());
        QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 0);
        // Peer's keychain entry stays intact!
        QVERIFY(store.cached(QStringLiteral("dbx-b"), kcRef).has_value());

        // 2. Non-shared sign-out on expired access token refreshes first, then revokes!
        Error soErr2;
        QJsonObject soRes2;
        provider.setup(
            QStringLiteral("signOut"), dest, {}, syncBackground(),
            [&](Error e, QJsonObject r) { soErr2 = e; soRes2 = r; }, {}, {},
            [](const Destination&) { return true; });
        QVERIFY2(!soErr2, qPrintable(soErr2.code + ": " + soErr2.message));
        QVERIFY(soRes2["revoked"].toBool());
        QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 1);
        QCOMPARE(srv.state()["revoked_refresh_count"].toInt(), 1);
    }

    void concurrentRefreshSerializationAndRotatedPendingPersistence() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        srv.control({{"rotate_refresh", true}, {"delay_refresh_ms", 250}});

        MockKeychainStore store;
        DropboxProvider provider(store);
        const QJsonObject kcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/dbx-conc")}};
        const Destination dest = makeDest(srv.baseUrl(), QStringLiteral("dbx-conc"), QString(), true,
                                          QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), kcRef);
        seedSession(store, srv, dest, QStringLiteral("test-dropbox-app-key"), /*expired=*/true);

        // Two concurrent requests against an expired session must serialize into ONE refresh!
        NameCheck r1, r2;
        std::atomic_int remaining{2};
        QEventLoop concLoop;
        auto finishOne = [&]() {
            if (remaining.fetch_sub(1) == 1) {
                QMetaObject::invokeMethod(&concLoop, &QEventLoop::quit, Qt::QueuedConnection);
            }
        };
        std::thread t1([&] {
            provider.checkName(dest, QStringLiteral("a.txt"), [&](NameCheck r) { r1 = r; });
            finishOne();
        });
        std::thread t2([&] {
            provider.checkName(dest, QStringLiteral("b.txt"), [&](NameCheck r) { r2 = r; });
            finishOne();
        });
        QTimer::singleShot(15000, &concLoop, &QEventLoop::quit);
        if (remaining.load() > 0) concLoop.exec();
        t1.join();
        t2.join();
        QVERIFY2(r1.status == QLatin1String("absent"), qPrintable(r1.error.code + ": " + r1.error.message));
        QVERIFY2(r2.status == QLatin1String("absent"), qPrintable(r2.error.code + ": " + r2.error.message));
        QCOMPARE(srv.state()["counts"].toObject()["token_refresh"].toInt(), 1);

        // Now force expired access token + fail keychain write once on rotated refresh token:
        // pendingRotations_ must persist the rotated token on the next call WITHOUT a second refresh!
        srv.control({{"expire_all_access", true}, {"reset_counts", true}});
        store.failNextUpdate = true;

        NameCheck failedPersist;
        provider.checkName(dest, QStringLiteral("c.txt"), [&](NameCheck r) { failedPersist = r; });
        QCOMPARE(failedPersist.status, QStringLiteral("inconclusive"));
        QCOMPARE(failedPersist.error.code, QStringLiteral("credential_store_unavailable"));
        QCOMPARE(srv.state()["counts"].toObject()["token_refresh"].toInt(), 1);

        // Retry now that keychain write succeeds: must persist pending rotated token with 0 extra refreshes!
        NameCheck recovered;
        provider.checkName(dest, QStringLiteral("c.txt"), [&](NameCheck r) { recovered = r; });
        QVERIFY2(recovered.status == QLatin1String("absent"), qPrintable(recovered.error.code + ": " + recovered.error.message));
        QCOMPARE(srv.state()["counts"].toObject()["token_refresh"].toInt(), 1);
    }

    void reAddedDestinationResolvesHistoryActionsForAppFolderRoot() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        MockKeychainStore store;
        DropboxProvider provider(store);

        const QJsonObject oldRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/old")}};
        const QJsonObject newRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/new")}};
        const Destination oldDest = makeDest(srv.baseUrl(), QStringLiteral("dbx-old"), QString(), true,
                                             QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), oldRef);
        const Destination newDest = makeDest(srv.baseUrl(), QStringLiteral("dbx-new"), QString(), true,
                                             QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), newRef);
        seedSession(store, srv, oldDest);

        QJsonArray liveProfiles{
            QJsonObject{{"id", QStringLiteral("dbx-old")}, {"provider", providerId},
                        {"settings", oldDest.settings}, {"credentials", oldRef}}};
        provider.setCurrentReferenceLookup([&](const Destination& d) -> std::optional<DropboxProvider::ResolvedCredential> {
            const auto matched = Settings::profileForDestination(d.toJson(), liveProfiles);
            if (matched.isEmpty()) return std::nullopt;
            return DropboxProvider::ResolvedCredential{matched["id"].toString(), matched["credentials"].toObject()};
        });

        QTemporaryDir tmp;
        const auto art = writeArtifact(tmp, QStringLiteral("hist.txt"), QByteArray("history-item"));
        UploadResult up;
        provider.upload({oldDest, art, QStringLiteral("hist.txt"), QStringLiteral("pub-h"), QStringLiteral("absent"), {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}},
                        [&](UploadResult r) { up = r; });
        QCOMPARE(up.status, QStringLiteral("uploaded"));

        // Remove old profile with no replacement -> unlock and delete must be refused.
        liveProfiles = QJsonArray{};
        Error unlockRemoved;
        provider.unlockLinkCredentials(up.receipt, [&](Error e) { unlockRemoved = e; });
        QCOMPARE(unlockRemoved.code, QStringLiteral("credential_setup_required"));

        // Re-add a new Dropbox destination for the same (apiUrl, accountId, folderPath: "") App Folder root!
        seedSession(store, srv, newDest);
        liveProfiles = QJsonArray{
            QJsonObject{{"id", QStringLiteral("dbx-new")}, {"provider", providerId},
                        {"settings", newDest.settings}, {"credentials", newRef}}};

        Error unlockRecovered;
        provider.unlockLinkCredentials(up.receipt, [&](Error e) { unlockRecovered = e; });
        QVERIFY2(!unlockRecovered, qPrintable(unlockRecovered.code + ": " + unlockRecovered.message));

        DeleteResult delRecovered;
        provider.remove({QStringLiteral("d-rec"), up.receipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { delRecovered = r; });
        QCOMPARE(delRecovered.status, QStringLiteral("removed"));
    }

    void solRound1HardeningRegressions() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        srv.control({{"add_app_key", QStringLiteral("second-dropbox-app-key")}});

        MockKeychainStore store;
        DropboxProvider provider(store);
        const QJsonObject kcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/dbx-hard")}};
        const Destination dest = makeDest(srv.baseUrl(), QStringLiteral("dbx-hard"), QString(), true,
                                          QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), kcRef);
        seedSession(store, srv, dest, QStringLiteral("test-dropbox-app-key"));

        // W1: settlesUploads is true; identical-content file uploaded independently collides and
        // reconcile never adopts it as "own" (returns "unknown").
        QVERIFY(provider.capabilities(dest).settlesUploads);
        QTemporaryDir tmp;
        const auto art = writeArtifact(tmp, QStringLiteral("same.txt"), QByteArray("identical-payload"));
        UploadResult firstUp;
        provider.upload({dest, art, QStringLiteral("same.txt"), QStringLiteral("pub-orig"), QStringLiteral("absent"), {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}},
                        [&](UploadResult r) { firstUp = r; });
        QCOMPARE(firstUp.status, QStringLiteral("uploaded"));
        QCOMPARE(firstUp.receipt.objectReference["appNamespace"].toString(), appNamespaceHash(QStringLiteral("test-dropbox-app-key")));

        UploadResult secondUp;
        provider.upload({dest, art, QStringLiteral("same.txt"), QStringLiteral("pub-other"), QStringLiteral("absent"), {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}},
                        [&](UploadResult r) { secondUp = r; });
        QCOMPARE(secondUp.status, QStringLiteral("collision"));

        StatResult recSame;
        provider.reconcile({dest, art, QStringLiteral("same.txt"), QStringLiteral("pub-other"), QStringLiteral("absent"), {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}},
                           [&](StatResult r) { recSame = r; });
        QCOMPARE(recSame.status, QStringLiteral("unknown"));

        // W2 & W8: Move original file to /moved.txt and place an unrelated replacement at /same.txt.
        // Share (create/inspect/revoke) and atomic delete MUST act on original immutable fileId!
        srv.control({{"move_and_replace_file", QJsonObject{
            {"from", QStringLiteral("/same.txt")},
            {"to", QStringLiteral("/moved.txt")},
            {"replacement", QStringLiteral("foreign-replacement")}}}});

        ShareResult shMoved;
        provider.share({QStringLiteral("sh-moved"), QStringLiteral("create"), firstUp.receipt, {}, {}, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { shMoved = r; });
        QCOMPARE(shMoved.status, QStringLiteral("shared"));
        QVERIFY(shMoved.receipt.directUrl.contains(QString::fromLatin1(QUrl::toPercentEncoding(firstUp.receipt.objectReference["fileId"].toString()))));
        QVERIFY(shMoved.receipt.directUrl.contains(QStringLiteral("moved.txt")));

        // W5: HTTP 500 during share create preserves create_intent and reports "unknown" (never "private"),
        // and non-public share whose revoke fails also reports "unknown" (never "private").
        const auto art500 = writeArtifact(tmp, QStringLiteral("s500.txt"), QByteArray("share-500-payload"));
        UploadResult up500;
        provider.upload({dest, art500, QStringLiteral("s500.txt"), QStringLiteral("pub-500"), QStringLiteral("absent"), {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}},
                        [&](UploadResult r) { up500 = r; });
        QCOMPARE(up500.status, QStringLiteral("uploaded"));
        srv.control({{"share_create_500_once", true}});
        ShareResult sh500;
        provider.share({QStringLiteral("sh-500"), QStringLiteral("create"), up500.receipt, {}, {}, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { sh500 = r; });
        QCOMPARE(sh500.status, QStringLiteral("unknown"));
        QCOMPARE(sh500.progress["phase"].toString(), QStringLiteral("create_intent"));

        srv.control({{"share_team_only", true}, {"share_revoke_fail_once", true}});
        ShareResult shTeamFailRevoke;
        provider.share({QStringLiteral("sh-team"), QStringLiteral("create"), up500.receipt, {}, {}, {}},
                       [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                       [&](ShareResult r) { shTeamFailRevoke = r; });
        QCOMPARE(shTeamFailRevoke.status, QStringLiteral("unknown"));
        srv.control({{"share_team_only", false}});

        // W8: Conditional delete acts on original moved fileId, leaving the unrelated /same.txt intact!
        DeleteResult delOrig;
        provider.remove({QStringLiteral("del-orig"), firstUp.receipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { delOrig = r; });
        QCOMPARE(delOrig.status, QStringLiteral("removed"));
        NameCheck replStillThere;
        provider.checkName(dest, QStringLiteral("same.txt"), [&](NameCheck r) { replStillThere = r; });
        QCOMPARE(replStillThere.status, QStringLiteral("present"));

        // W6: Failed durable checkpoint during incorrect_offset recovery must stop with "unknown" and
        // never call upload_session/finish!
        DropboxProvider smallProv(store, {40 * 1024, 24 * 1024});
        const auto bigArt = writeArtifact(tmp, QStringLiteral("cpfail.bin"), QByteArray(70 * 1024, 'K'));
        srv.control({{"incorrect_offset_once", true}, {"reset_counts", true}});
        int cpCount = 0;
        UploadResult cpFailUp;
        UploadRequest cpReq;
        cpReq.destination = dest;
        cpReq.artifact = bigArt;
        cpReq.candidate = QStringLiteral("cpfail.bin");
        cpReq.publicationId = QStringLiteral("pub-cp");
        cpReq.condition = QStringLiteral("absent");
        cpReq.checkpoint = [&](const QJsonObject&, std::function<void(Error)> ack) {
            // Succeed on initial session start checkpoint, fail on corrected-offset checkpoint!
            if (++cpCount >= 2) ack({QStringLiteral("journal_io"), QStringLiteral("Disk full"), {}});
            else ack({});
        };
        smallProv.upload(cpReq, [&](UploadResult r) { cpFailUp = r; });
        QCOMPARE(cpFailUp.status, QStringLiteral("unknown"));
        QCOMPARE(srv.state()["counts"].toObject()["session_finish"].toInt(), 0);

        // W7: Swapping to a second App key on the same account refuses operations on earlier receipts/uploads.
        const Destination dest2 = makeDest(srv.baseUrl(), QStringLiteral("dbx-app2"), QString(), true,
                                           QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"),
                                           QJsonObject{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/dbx-app2")}});
        seedSession(store, srv, dest2, QStringLiteral("second-dropbox-app-key"));
        StorageReceipt wrongNsReceipt = up500.receipt;
        wrongNsReceipt.destination = dest2;
        DeleteResult delWrongNs;
        provider.remove({QStringLiteral("del-ns"), wrongNsReceipt, {}, {}, {}},
                        [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                        [&](DeleteResult r) { delWrongNs = r; });
        QCOMPARE(delWrongNs.status, QStringLiteral("failed"));
        QCOMPARE(delWrongNs.error.code, QStringLiteral("credential_setup_required"));
        QCOMPARE(delWrongNs.error.details["reason"].toString(), QStringLiteral("binding"));

        // W3: Operation paused between credential acquisition and worker admission while local-only
        // sign-out completes (keeping appKey on same credential ref) must fail with credential_setup_required
        // and send zero API requests.
        srv.control({{"reset_counts", true}});
        bool signedOutDuringPause = false;
        provider.setBeforeWorkerLaunchHook([&](const QString&) {
            if (signedOutDuringPause) return;
            signedOutDuringPause = true;
            Error soErr;
            provider.setup(QStringLiteral("signOut"), dest, {{"localOnly", true}}, syncBackground(),
                           [&](Error e, QJsonObject) { soErr = e; }, {}, {},
                           [](const Destination&) { return true; });
            QVERIFY(!soErr);
        });
        NameCheck pausedCheck;
        provider.checkName(dest, QStringLiteral("after-signout.txt"), [&](NameCheck r) { pausedCheck = r; });
        provider.setBeforeWorkerLaunchHook({});
        QCOMPARE(pausedCheck.status, QStringLiteral("inconclusive"));
        QCOMPARE(pausedCheck.error.code, QStringLiteral("credential_setup_required"));
        QCOMPARE(srv.state()["counts"].toObject()["get_metadata"].toInt(), 0);

        // W4: Sign-out with expired access token after user changed App key override must refresh/revoke
        // using the session's bound App key (not the new override).
        seedSession(store, srv, dest, QStringLiteral("test-dropbox-app-key"), /*expired=*/true);
        auto modifiedCreds = store.cached(dest.profileId, kcRef);
        QVERIFY(modifiedCreds.has_value());
        modifiedCreds->values.insert(appKeyKey(), QStringLiteral("second-dropbox-app-key"));
        store.seed(dest.profileId, kcRef, *modifiedCreds);
        srv.control({{"reset_counts", true}});
        Error soMismatchErr;
        QJsonObject soMismatchRes;
        provider.setup(QStringLiteral("signOut"), dest, {}, syncBackground(),
                       [&](Error e, QJsonObject r) { soMismatchErr = e; soMismatchRes = r; }, {}, {},
                       [](const Destination&) { return true; });
        QVERIFY2(!soMismatchErr, qPrintable(soMismatchErr.code + ": " + soMismatchErr.message));
        QVERIFY(soMismatchRes["revoked"].toBool());
        QCOMPARE(srv.state()["counts"].toObject()["token_refresh"].toInt(), 1);
        QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 1);

        // W9: Partial sign-in (token exchange succeeds, get_current_account fails) must revoke the
        // newly received grant and report grantRevoked accurately.
        srv.control({{"fail_get_current_account_once", true}, {"reset_counts", true}});
        Destination signInDest = makeDest(srv.baseUrl(), QStringLiteral("dbx-partial"), QString(), true, QString());
        Credentials initCreds;
        initCreds.values.insert(appKeyKey(), QStringLiteral("test-dropbox-app-key"));
        store.setSession(signInDest.profileId, initCreds);
        Error partialErr;
        bool partialDone = false;
        QEventLoop partialLoop;
        QList<QThread*> partialThreads;
        const DropboxProvider::Background partialBg = [&partialThreads](std::function<QJsonObject(Error&)> work,
                                                                        std::function<void(Error, QJsonObject)> done) {
            auto* t = QThread::create([work = std::move(work), done = std::move(done)]() mutable {
                Error e;
                auto r = work(e);
                QMetaObject::invokeMethod(QCoreApplication::instance(), [done = std::move(done), e, r]() mutable {
                    done(e, r);
                }, Qt::QueuedConnection);
            });
            partialThreads.append(t);
            t->start();
        };
        provider.setup(
            QStringLiteral("connectAccount"), signInDest, {}, partialBg,
            [&](Error e, QJsonObject) { partialErr = e; partialDone = true; partialLoop.quit(); },
            [&](QJsonObject ev) {
                if (ev["event"].toString() == QLatin1String("signIn")) {
                    const QString urlStr = ev["url"].toString();
                    QMetaObject::invokeMethod(&partialLoop, [&, urlStr]() {
                        const QUrl u(urlStr, QUrl::StrictMode);
                        const QUrlQuery q(u);
                        const QString redir = q.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded);
                        const QString state = q.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
                        const auto reg = srv.control({{"register_code", QJsonObject{
                            {"client_id", q.queryItemValue(QStringLiteral("client_id"), QUrl::FullyDecoded)},
                            {"redirect_uri", redir},
                            {"code_challenge", q.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded)},
                            {"scope", q.queryItemValue(QStringLiteral("scope"), QUrl::FullyDecoded)}}}});
                        auto* nam = new QNetworkAccessManager(&partialLoop);
                        QUrl cb(redir);
                        QUrlQuery cbq;
                        cbq.addQueryItem(QStringLiteral("state"), state);
                        cbq.addQueryItem(QStringLiteral("code"), reg["code"].toString());
                        cb.setQuery(cbq);
                        auto* rep = nam->get(QNetworkRequest(cb));
                        QObject::connect(rep, &QNetworkReply::finished, rep, &QObject::deleteLater);
                    }, Qt::QueuedConnection);
                }
            },
            {});
        QTimer::singleShot(15000, &partialLoop, &QEventLoop::quit);
        if (!partialDone) partialLoop.exec();
        for (QThread* t : partialThreads) { t->wait(5000); delete t; }
        QVERIFY(partialErr);
        QVERIFY(partialErr.details["grantRevoked"].toBool());
        QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 1);
    }

    void setupMarksKeychainOnConnectAndHistoryDeletesDirectSignInReceiptAfterReAdd() {
        // U1: Successful Dropbox connectAccount marks keychainWritten so a later App key store
        // with a locked/missing keychain refuses to overwrite the existing OAuth session.
        QTemporaryDir dir;
        SettingsService settings(dir.filePath(QStringLiteral("config.json")),
                                 [](const QString& p, const QJsonObject& s) {
                                     return p == providerId ? validateSettings(s) : Error{};
                                 });
        QJsonObject doc = Settings::developmentTemplate();
        const QJsonObject kcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/u1")}};
        auto s = defaults();
        s["apiUrl"] = QStringLiteral("http://127.0.0.1:45999");
        auto profs = doc["profiles"].toArray();
        profs.append(QJsonObject{
            {"id", QStringLiteral("u1")}, {"label", QStringLiteral("Dropbox U1")},
            {"provider", providerId}, {"settings", s}, {"credentials", kcRef}});
        doc["profiles"] = profs;
        QVERIFY(settings.save(doc, {}));

        DestinationStatus status(dir.filePath(QStringLiteral("status.json")), settings);
        status.load();
        MockKeychainStore store;
        SetupService setup(settings, store, {});
        setup.setDestinationStatus(&status);
        setup.setNamedCredentials([](const QJsonObject& profile, const QMap<QString, QString>& typed, QStringList* names) {
            return namedCredentials(profile, typed, names);
        });
        setup.setProviderSetup([](const QString& kind, const Destination&, const QJsonObject&,
                                  std::function<void(Error, QJsonObject)> done, std::function<void(QJsonObject)>) {
            QCOMPARE(kind, QStringLiteral("connectAccount"));
            done({}, {{"accountId", QStringLiteral("dbid:test")}, {"accountName", QStringLiteral("Alex")}});
        });

        const auto inspectJob = [&setup](const QString& jobId) {
            QJsonObject out;
            setup.inspect(jobId, [&](Error, QJsonObject r) { out = r; });
            return out;
        };

        QString connectJobId;
        setup.start(QStringLiteral("connectAccount"), QStringLiteral("u1"), settings.revision(), {},
                    [&](Error e, QJsonObject r) { QVERIFY(!e); connectJobId = r["setupId"].toString(); });
        QTRY_COMPARE(inspectJob(connectJobId)["state"].toString(), QStringLiteral("completed"));
        QVERIFY(status.keychainSaved(QStringLiteral("putgd/dropbox/u1")));

        // Simulate restart: cache is empty and keychain unlock returns missing (locked keychain).
        // Storing an App key alone MUST refuse with credential_incomplete instead of overwriting!
        QString storeJobId;
        setup.start(QStringLiteral("storeCredentials"), QStringLiteral("u1"), settings.revision(),
                    {{"values", QJsonObject{{appKeyKey(), QStringLiteral("override-app-key")}}}},
                    [&](Error e, QJsonObject r) { QVERIFY(!e); storeJobId = r["setupId"].toString(); });
        QTRY_COMPARE(inspectJob(storeJobId)["state"].toString(), QStringLiteral("failed"));
        QCOMPARE(inspectJob(storeJobId)["error"].toObject()["code"].toString(), QStringLiteral("credential_incomplete"));

        // U2: Receipt created when destination.settings.accountId was empty (only objectReference.accountId set)
        // must be recognized as non-removed and deletable by HistoryService after re-adding the destination!
        MockDropboxServer srv;
        QVERIFY(srv.start());
        SettingsService histSettings(dir.filePath(QStringLiteral("hist-config.json")),
                                     [](const QString& p, const QJsonObject& cfg) {
                                         return p == providerId ? validateSettings(cfg) : Error{};
                                     });
        ProviderRegistry providers;
        auto dbxProv = std::make_shared<DropboxProvider>(store);
        providers.add(providerId, dbxProv);
        UnavailableSource source;
        OperationService ops(dir.filePath(QStringLiteral("ops-data")), histSettings, providers, source);
        HistoryService history(ops);

        const QJsonObject refOld{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/old-u2")}};
        const QJsonObject refNew{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/new-u2")}};
        // Original destination had empty accountId in settings (direct session-API sign-in).
        const Destination destOld = makeDest(srv.baseUrl(), QStringLiteral("old-u2"), QString(), true, QString(), refOld);
        seedSession(store, srv, makeDest(srv.baseUrl(), QStringLiteral("old-u2"), QString(), true,
                                         QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), refOld));
        QTemporaryDir artDir;
        const auto artU2 = writeArtifact(artDir, QStringLiteral("u2.txt"), QByteArray("u2-body"));
        UploadResult upU2;
        dbxProv->upload({destOld, artU2, QStringLiteral("u2.txt"), QStringLiteral("pub-u2"), QStringLiteral("absent"), {}, {}, {}, {}, {}, {}, {}, {}, {}, false, {}},
                        [&](UploadResult r) { upU2 = r; });
        QCOMPARE(upU2.status, QStringLiteral("uploaded"));
        QVERIFY(upU2.receipt.destination.settings["accountId"].toString().isEmpty());
        QCOMPARE(upU2.receipt.objectReference["accountId"].toString(), QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"));

        // Save re-added profile (with accountId populated) in histSettings and wire currentReference lookup.
        const Destination destNew = makeDest(srv.baseUrl(), QStringLiteral("new-u2"), QString(), true,
                                             QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), refNew);
        seedSession(store, srv, destNew);
        QJsonObject histDoc = Settings::developmentTemplate();
        auto histProfs = histDoc["profiles"].toArray();
        histProfs.append(QJsonObject{
            {"id", QStringLiteral("new-u2")}, {"label", QStringLiteral("Dropbox New")},
            {"provider", providerId}, {"settings", destNew.settings}, {"credentials", refNew}});
        histDoc["profiles"] = histProfs;
        QVERIFY(histSettings.save(histDoc, {}));
        dbxProv->setCurrentReferenceLookup([&](const Destination& d) -> std::optional<DropboxProvider::ResolvedCredential> {
            const auto m = Settings::profileForDestination(d.toJson(), histSettings.document()["profiles"].toArray());
            if (m.isEmpty()) return std::nullopt;
            return DropboxProvider::ResolvedCredential{m["id"].toString(), m["credentials"].toObject()};
        });

        // Insert uploaded Operation into HistoryStore and prepare + confirm deletion via HistoryService.
        HistoryStore hstore(ops.databasePath());
        Operation op;
        op.id = QStringLiteral("op-u2");
        op.created = QStringLiteral("2026-12-06T00:00:00.000Z");
        op.action = QStringLiteral("upload");
        op.restore(OperationState::Completed);
        op.destination = destOld;
        OperationItem item;
        item.artifact = artU2;
        item.artifact.id = QStringLiteral("h-u2");
        item.publicationId = QStringLiteral("pub-u2");
        item.candidate = QStringLiteral("u2.txt");
        item.uploadStatus = QStringLiteral("uploaded");
        item.remoteStatus = QStringLiteral("present");
        item.receipt = upU2.receipt;
        op.items.append(item);
        QVERIFY(!hstore.saveOperation(op, &providers));

        QJsonObject detailRes;
        bool detailDone = false;
        history.detail(QStringLiteral("h-u2"), [&](Error e, QJsonObject r) { QVERIFY(!e); detailRes = r; detailDone = true; });
        QTRY_VERIFY(detailDone);
        QVERIFY(!detailRes["destinationRemoved"].toBool());

        QJsonObject prepRes;
        bool prepDone = false;
        history.prepareDelete({QStringLiteral("h-u2")}, [&](Error e, QJsonObject r) { QVERIFY(!e); prepRes = r; prepDone = true; });
        QTRY_VERIFY(prepDone);
        const auto target = prepRes["targets"].toArray().first().toObject();
        QVERIFY(!target["destinationRemoved"].toBool());
        QCOMPARE(target["currentProfileId"].toString(), QStringLiteral("new-u2"));

        // Confirm actual HistoryService deletion through the re-added destination!
        QString delOpId;
        bool delStarted = false;
        history.deleteConfirmed({QStringLiteral("h-u2")}, prepRes["acknowledgement"].toString(),
                                [&](Error e, QJsonObject r) { QVERIFY(!e); delOpId = r["deleteOperationId"].toString(); delStarted = true; });
        QTRY_VERIFY(delStarted);
        QVERIFY(!delOpId.isEmpty());
        const auto inspectDel = [&]() {
            QJsonObject out;
            QEventLoop l;
            history.inspectDelete(delOpId, [&](Error, QJsonObject r) { out = r; l.quit(); });
            l.exec();
            return out;
        };
        QJsonObject finalDel;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            finalDel = inspectDel();
            return finalDel["state"].toString() == QLatin1String("completed");
        }()), 15000);
        QCOMPARE(finalDel["items"].toArray().first().toObject()["status"].toString(), QStringLiteral("removed"));
    }
};

QTEST_GUILESS_MAIN(DropboxIntegrationTest)
#include "test_dropbox_integration.moc"
