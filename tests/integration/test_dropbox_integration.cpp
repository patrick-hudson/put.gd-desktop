#include "storage/dropbox/DropboxProvider.h"
#include "fixtures/Waits.h"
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
#include <QDeadlineTimer>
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
        if (!proc_.waitForStarted(putgd::test::scaled(10000))) return false;
        QByteArray buf;
        QDeadlineTimer deadline(putgd::test::scaled(10000), Qt::PreciseTimer);
        while (!deadline.hasExpired()) {
            const int slice = qMin<int>(100, qMax<int>(1, int(deadline.remainingTime())));
            if (proc_.waitForReadyRead(slice) || proc_.bytesAvailable() > 0)
                buf.append(proc_.readAllStandardOutput());
            const int nl = buf.indexOf('\n');
            if (nl >= 0) {
                const QString line = QString::fromUtf8(buf.left(nl)).trimmed();
                if (line.startsWith(QLatin1String("READY "))) {
                    port_ = line.mid(6).toUShort();
                    return port_ > 0;
                }
            }
            if (proc_.state() == QProcess::NotRunning && proc_.bytesAvailable() == 0) break;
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
        return requestJson(QStringLiteral("POST"), QStringLiteral("/__control"), &body);
    }

    QJsonObject state() {
        return requestJson(QStringLiteral("GET"), QStringLiteral("/__state"), nullptr);
    }

private:
    QJsonObject requestJson(const QString& verb, const QString& path, const QJsonObject* body) {
        QNetworkAccessManager nam;
        QNetworkRequest req(QUrl(baseUrl() + path));
        QEventLoop loop;
        QNetworkReply* reply = nullptr;
        if (body) {
            req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
            reply = nam.post(req, QJsonDocument(*body).toJson(QJsonDocument::Compact));
        } else {
            reply = nam.get(req);
        }
        bool timedOut = false;
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, [reply, &loop, &timedOut]() {
            timedOut = true;
            reply->abort();
            loop.quit();
        });
        timeout.start(putgd::test::scaled(15000));
        if (!reply->isFinished()) loop.exec();
        timeout.stop();
        const auto netErr = reply->error();
        const auto errStr = reply->errorString();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->readAll();
        reply->deleteLater();
        if (timedOut) {
            QTest::qFail(qPrintable(QStringLiteral("MockDropboxServer %1 %2 timed out").arg(verb, path)), __FILE__, __LINE__);
            return {};
        }
        if (netErr != QNetworkReply::NoError || httpStatus != 200) {
            QTest::qFail(qPrintable(QStringLiteral("MockDropboxServer %1 %2 failed: http=%3 error=%4 body=%5")
                                        .arg(verb, path)
                                        .arg(httpStatus)
                                        .arg(errStr, QString::fromUtf8(raw.left(256)))),
                         __FILE__, __LINE__);
            return {};
        }
        QJsonParseError parseErr;
        const auto doc = QJsonDocument::fromJson(raw, &parseErr);
        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            QTest::qFail(qPrintable(QStringLiteral("MockDropboxServer %1 %2 returned invalid JSON: %3")
                                        .arg(verb, path, parseErr.errorString())),
                         __FILE__, __LINE__);
            return {};
        }
        return doc.object();
    }

    QProcess proc_;
    quint16 port_ = 0;
};

// Cancel (if timed out), join all background worker threads, and flush their queued completion
// callbacks before stack-owned test state goes out of scope.
bool drainSignIn(DropboxProvider& provider, const std::shared_ptr<std::atomic_bool>& cancelled,
                 bool& finished, QList<QThread*>& threads) {
    const bool timedOut = !finished;
    if (timedOut) {
        cancelled->store(true);
        if (!putgd::test::waitFor([&] { return finished; }, 15000)) {
            provider.shutdown();
            (void)putgd::test::waitFor([&] { return finished; }, 5000);
        }
    }
    while (!threads.isEmpty()) {
        QList<QThread*> batch;
        batch.swap(threads);
        for (QThread* t : batch) {
            t->wait();
            delete t;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents);
    }
    return !timedOut;
}

// Mock keychain store supporting controlled updateIfGeneration failure / recovery for #2349 tests.
class MockKeychainStore final : public CredentialStore {
public:
    std::atomic_bool failNextUpdate{false};
    int updateCalls = 0;
    QString unlockFailWithAppKey;

    void seed(const QString& profileId, const QJsonObject& ref, Credentials value) {
        rememberRead(profileId, ref, std::move(value));
    }

    void unlock(const QString& profileId, const QJsonObject& ref, std::function<void(Error)> reply) override {
        if (!unlockFailWithAppKey.isEmpty()) {
            Credentials c;
            c.values.insert(appKeyKey(), unlockFailWithAppKey);
            rememberRead(profileId, ref, std::move(c));
            reply({QStringLiteral("keychain_locked"), QStringLiteral("Keychain locked"), {}});
            return;
        }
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

        // Occupy port 45821 to verify the worker falls back to the next free port in the
        // exact-match pool. Other processes on a shared host can hold any loopback port:
        // the pool sits inside Linux's ephemeral range (32768-60999), so a parallel test's
        // port-0 listener or client socket sometimes lands on 45822. Expect the first port
        // this process could bind after the blocker, not a fixed 45822.
        QTcpServer blocker;
        blocker.listen(QHostAddress::LocalHost, redirectPortMin);
        quint16 expectedRedirectPort = 0;
        for (quint16 port = redirectPortMin; port <= redirectPortMax && expectedRedirectPort == 0; ++port) {
            QTcpServer probe;
            if (probe.listen(QHostAddress::LocalHost, port)) expectedRedirectPort = port;
        }
        if (expectedRedirectPort == 0)
            QSKIP("Every Dropbox redirect port 45821-45824 is held by another process on this host.");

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

        auto cancelled = std::make_shared<std::atomic_bool>(false);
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
            cancelled);

        QTimer::singleShot(putgd::test::scaled(15000), &loop, &QEventLoop::quit);
        if (!finished) loop.exec();
        const bool completedInTime = drainSignIn(provider, cancelled, finished, bgThreads);
        QVERIFY2(completedInTime && finished, "Dropbox signIn timed out");

        QVERIFY2(!setupErr, qPrintable(setupErr.code + ": " + setupErr.message));
        QVERIFY(emittedAuthUrl.isValid());
        QVERIFY(authUrlAllowed(emittedAuthUrl, dest.settings));
        const QUrl redir(QUrlQuery(emittedAuthUrl).queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded));
        QCOMPARE(redir.port(), int(expectedRedirectPort));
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
        QTimer::singleShot(putgd::test::scaled(15000), &concLoop, &QEventLoop::quit);
        if (remaining.load() > 0) concLoop.exec();
        if (remaining.load() > 0) provider.shutdown();
        t1.join();
        t2.join();
        QCOMPARE(remaining.load(), 0);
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
        auto partialCancelled = std::make_shared<std::atomic_bool>(false);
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
            partialCancelled);
        QTimer::singleShot(putgd::test::scaled(15000), &partialLoop, &QEventLoop::quit);
        if (!partialDone) partialLoop.exec();
        const bool partialCompletedInTime = drainSignIn(provider, partialCancelled, partialDone, partialThreads);
        QVERIFY2(partialCompletedInTime && partialDone, "Partial signIn timed out");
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
        PUTGD_TRY_COMPARE(inspectJob(connectJobId)["state"].toString(), QStringLiteral("completed"));
        QVERIFY(status.keychainSaved(QStringLiteral("putgd/dropbox/u1")));

        // Simulate restart: cache is empty and keychain unlock returns missing (locked keychain).
        // Storing an App key alone MUST refuse with credential_incomplete instead of overwriting!
        QString storeJobId;
        setup.start(QStringLiteral("storeCredentials"), QStringLiteral("u1"), settings.revision(),
                    {{"values", QJsonObject{{appKeyKey(), QStringLiteral("override-app-key")}}}},
                    [&](Error e, QJsonObject r) { QVERIFY(!e); storeJobId = r["setupId"].toString(); });
        PUTGD_TRY_COMPARE(inspectJob(storeJobId)["state"].toString(), QStringLiteral("failed"));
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
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(ops.ready(), 5000);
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
        Error detailErr;
        bool detailDone = false;
        history.detail(QStringLiteral("h-u2"), [&](Error e, QJsonObject r) { detailErr = std::move(e); detailRes = std::move(r); detailDone = true; });
        PUTGD_TRY_VERIFY(detailDone);
        QVERIFY2(!detailErr, qPrintable(detailErr.code + ": " + detailErr.message));
        QVERIFY(!detailRes["destinationRemoved"].toBool());

        QJsonObject prepRes;
        Error prepErr;
        bool prepDone = false;
        history.prepareDelete({QStringLiteral("h-u2")}, [&](Error e, QJsonObject r) { prepErr = std::move(e); prepRes = std::move(r); prepDone = true; });
        PUTGD_TRY_VERIFY(prepDone);
        QVERIFY2(!prepErr, qPrintable(prepErr.code + ": " + prepErr.message));
        const auto target = prepRes["targets"].toArray().first().toObject();
        QVERIFY(!target["destinationRemoved"].toBool());
        QCOMPARE(target["currentProfileId"].toString(), QStringLiteral("new-u2"));

        // Confirm actual HistoryService deletion through the re-added destination!
        QString delOpId;
        Error delErr;
        bool delStarted = false;
        history.deleteConfirmed({QStringLiteral("h-u2")}, prepRes["acknowledgement"].toString(),
                                [&](Error e, QJsonObject r) { delErr = std::move(e); delOpId = r["deleteOperationId"].toString(); delStarted = true; });
        PUTGD_TRY_VERIFY(delStarted);
        QVERIFY2(!delErr, qPrintable(delErr.code + ": " + delErr.message));
        QVERIFY(!delOpId.isEmpty());
        const auto inspectDel = [&]() {
            struct State {
                QJsonObject out;
                Error err;
                bool done = false;
            };
            auto st = std::make_shared<State>();
            history.inspectDelete(delOpId, [st](Error e, QJsonObject r) {
                st->err = std::move(e);
                st->out = std::move(r);
                st->done = true;
            });
            if (!putgd::test::waitFor([st] { return st->done; }, 5000)) {
                QTest::qFail("history.inspectDelete timed out", __FILE__, __LINE__);
            } else if (st->err) {
                QTest::qFail(qPrintable(QStringLiteral("history.inspectDelete failed: %1: %2")
                                            .arg(st->err.code, st->err.message)),
                             __FILE__, __LINE__);
            }
            return st->out;
        };
        QJsonObject finalDel;
        PUTGD_TRY_VERIFY_WITH_TIMEOUT(([&] {
            finalDel = inspectDel();
            return finalDel["state"].toString() == QLatin1String("completed");
        }()), 15000);
        QCOMPARE(finalDel["items"].toArray().first().toObject()["status"].toString(), QStringLiteral("removed"));
        ops.shutdown();
    }

    void solRound2HardeningRegressions() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        UploadPolicy policy;
        policy.resumableThresholdBytes = 20 * 1024;
        policy.chunkBytes = 16 * 1024;
        DropboxProvider provider(store, policy);
        const Destination dest = makeDest(srv.baseUrl(), QStringLiteral("r2"));
        seedSession(store, srv, dest);

        QTemporaryDir dir;
        auto stageFile = [&](const QString& name, const QByteArray& bytes) -> Artifact {
            const QString p = dir.filePath(name);
            QFile f(p);
            if (!f.open(QIODevice::WriteOnly)) return {};
            f.write(bytes);
            f.close();
            Artifact a;
            a.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            a.path = p;
            a.name = name;
            a.bytes = bytes.size();
            a.sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
            return a;
        };
        auto uploadFile = [&](const QString& name, const QByteArray& bytes) {
            UploadRequest req;
            req.destination = dest;
            const auto bindErr = provider.bindAcceptedDestination(req.destination);
            Q_ASSERT(!bindErr);
            req.artifact = stageFile(name, bytes);
            req.candidate = name;
            req.publicationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            req.condition = QStringLiteral("absent");
            UploadResult res;
            provider.upload(req, [&](UploadResult r) { res = r; });
            return res;
        };

        // --- R2-1: Share metadata validation fails closed (missing id; missing rev + concurrent rev change; revoke id check) ---
        {
            const auto up1 = uploadFile(QStringLiteral("r2-noid.txt"), "hello-r2-noid");
            QCOMPARE(up1.status, QStringLiteral("uploaded"));
            srv.control({{"omit_share_link_fields_once", QJsonArray{QStringLiteral("id")}}});
            ShareRequest sreq;
            sreq.id = QStringLiteral("r2-s1");
            sreq.action = QStringLiteral("create");
            sreq.receipt = up1.receipt;
            ShareResult sres;
            provider.share(sreq, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { sres = r; });
            QCOMPARE(sres.status, QStringLiteral("unknown"));
            QCOMPARE(sres.error.code, QStringLiteral("dropbox_file_changed"));

            const auto up2 = uploadFile(QStringLiteral("r2-norev.txt"), "hello-r2-norev");
            QCOMPARE(up2.status, QStringLiteral("uploaded"));
            srv.control({{"omit_share_link_fields_once", QJsonArray{QStringLiteral("rev")}},
                         {"mutate_file_rev_after_share_create", up2.receipt.objectReference["fileId"].toString()}});
            ShareRequest sreq2;
            sreq2.id = QStringLiteral("r2-s2");
            sreq2.action = QStringLiteral("create");
            sreq2.receipt = up2.receipt;
            ShareResult sres2;
            provider.share(sreq2, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { sres2 = r; });
            QCOMPARE(sres2.status, QStringLiteral("unknown"));
            QCOMPARE(sres2.error.code, QStringLiteral("dropbox_file_changed"));

            const auto up3 = uploadFile(QStringLiteral("r2-revcheck.txt"), "hello-r2-revcheck");
            QCOMPARE(up3.status, QStringLiteral("uploaded"));
            ShareRequest c3;
            c3.id = QStringLiteral("r2-c3");
            c3.action = QStringLiteral("create");
            c3.receipt = up3.receipt;
            ShareResult c3res;
            provider.share(c3, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { c3res = r; });
            QCOMPARE(c3res.status, QStringLiteral("shared"));
            const int revokeBefore = srv.state()["counts"].toObject()["share_revoke"].toInt();
            srv.control({{"omit_share_link_fields_once", QJsonArray{QStringLiteral("id")}}});
            ShareRequest r3;
            r3.id = QStringLiteral("r2-r3");
            r3.action = QStringLiteral("revoke");
            r3.receipt = c3res.receipt;
            r3.progress = c3res.progress;
            ShareResult r3res;
            provider.share(r3, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { r3res = r; });
            QCOMPARE(r3res.status, QStringLiteral("failed"));
            QCOMPARE(r3res.error.code, QStringLiteral("dropbox_file_changed"));
            QCOMPARE(srv.state()["counts"].toObject()["share_revoke"].toInt(), revokeBefore);
        }

        // --- R2-4: Malformed/incomplete list_shared_links fails closed during policy-restricted cleanup ---
        for (const QString& malform : {QStringLiteral("missing_links"), QStringLiteral("has_more_no_cursor")}) {
            const auto up = uploadFile(QStringLiteral("r2-malform-") + malform + QStringLiteral(".txt"), "policy-body");
            QCOMPARE(up.status, QStringLiteral("uploaded"));
            srv.control({{"share_team_only", true}, {"malform_next_list_links", malform}});
            ShareRequest sreq;
            sreq.id = QStringLiteral("r2-m-") + malform;
            sreq.action = QStringLiteral("create");
            sreq.receipt = up.receipt;
            ShareResult sres;
            provider.share(sreq, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { sres = r; });
            srv.control({{"share_team_only", false}});
            QCOMPARE(sres.status, QStringLiteral("unknown"));
            QCOMPARE(sres.progress["phase"].toString(), QStringLiteral("create_intent"));
            QVERIFY(!sres.progress["shareUrl"].toString().isEmpty());
        }

        // --- R2-5: Initial 0-byte resume probe incorrect_offset requires durable checkpoint before finish ---
        {
            const QByteArray payload(40 * 1024, 'R');
            const auto seeded = srv.control({{"seed_upload_session", QJsonObject{{"data_len", payload.size()}}}});
            const QString sid = seeded["session_id"].toString();
            QVERIFY(!sid.isEmpty());
            const int finishBefore = srv.state()["counts"].toObject()["session_finish"].toInt();

            UploadRequest ureq;
            ureq.destination = dest;
            QVERIFY(!provider.bindAcceptedDestination(ureq.destination));
            ureq.artifact = stageFile(QStringLiteral("r2-probe-cp.bin"), payload);
            ureq.candidate = QStringLiteral("r2-probe-cp.bin");
            ureq.publicationId = QStringLiteral("pub-r2-probe");
            ureq.condition = QStringLiteral("absent");
            ureq.resume = QJsonObject{{"sessionId", sid},
                                      {"offset", 0},
                                      {"publicationId", QStringLiteral("pub-r2-probe")},
                                      {"appNamespace", appNamespaceHash(QStringLiteral("test-dropbox-app-key"))}};
            int cpCalls = 0;
            ureq.checkpoint = [&](const QJsonObject&, std::function<void(Error)> ack) {
                ++cpCalls;
                ack({QStringLiteral("storage_error"), QStringLiteral("disk full"), {}});
            };
            UploadResult ures;
            provider.upload(ureq, [&](UploadResult r) { ures = r; });
            QCOMPARE(ures.status, QStringLiteral("unknown"));
            QCOMPARE(cpCalls, 1);
            QCOMPARE(srv.state()["counts"].toObject()["session_finish"].toInt(), finishBefore);
        }

        // --- R2-6: Path-only receipt (without immutable fileId) rejected by receiptCapabilities, share, and remove ---
        {
            const auto up = uploadFile(QStringLiteral("r2-pathonly.txt"), "path-only-body");
            QCOMPARE(up.status, QStringLiteral("uploaded"));
            StorageReceipt pathOnly = up.receipt;
            pathOnly.objectReference.remove(QStringLiteral("fileId"));
            const auto caps = provider.receiptCapabilities(pathOnly);
            QVERIFY(!caps.remove);
            QVERIFY(!caps.sharing);

            ShareRequest sreq;
            sreq.id = QStringLiteral("r2-po-share");
            sreq.action = QStringLiteral("create");
            sreq.receipt = pathOnly;
            ShareResult sres;
            provider.share(sreq, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { sres = r; });
            QCOMPARE(sres.status, QStringLiteral("failed"));
            QCOMPARE(sres.error.code, QStringLiteral("unsupported_capability"));

            DeleteRequest dreq;
            dreq.id = QStringLiteral("r2-po-del");
            dreq.receipt = pathOnly;
            DeleteResult dres;
            provider.remove(dreq, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                            [&](DeleteResult r) { dres = r; });
            QCOMPARE(dres.status, QStringLiteral("failed"));
            QCOMPARE(dres.error.code, QStringLiteral("unsupported_capability"));
        }

        // --- R2-8 / R3-5 / R4-5: True TOCTOU move-and-replace AFTER get_metadata across create, inspect, revoke, and remove ---
        {
            srv.control({{"reset_replacements", true}});
            const auto up = uploadFile(QStringLiteral("r2-toctou.txt"), "original-toctou-body");
            QCOMPARE(up.status, QStringLiteral("uploaded"));
            const QString origId = up.receipt.objectReference["fileId"].toString();
            QVERIFY(origId.startsWith(QStringLiteral("id:")));

            auto sharedLinks = [&]() {
                QStringList urls;
                for (const auto& v : srv.state()["shared_links"].toArray()) urls.append(v.toString());
                return urls;
            };
            auto assertMatchesCreationBaseline = [&](const QJsonObject& cur, const QJsonObject& baseline,
                                                     const QByteArray& expectedBody) {
                QVERIFY(!baseline["id"].toString().isEmpty());
                QVERIFY(baseline["id"].toString() != origId);
                QVERIFY(!baseline["rev"].toString().isEmpty());
                QCOMPARE(baseline["content_hash"].toString(), QString::fromLatin1(computeContentHash(expectedBody)));
                QCOMPARE(cur["id"].toString(), baseline["id"].toString());
                QCOMPARE(cur["rev"].toString(), baseline["rev"].toString());
                QCOMPARE(cur["content_hash"].toString(), baseline["content_hash"].toString());
            };

            // 1. share(create) across move-and-replace after get_metadata
            srv.control({{"move_and_replace_after_metadata", QJsonObject{
                {"id", origId}, {"from", QStringLiteral("/r2-toctou.txt")},
                {"to", QStringLiteral("/r2-toctou-m1.txt")}, {"replacement", QStringLiteral("repl-1")}}}});
            ShareRequest sc;
            sc.id = QStringLiteral("r2-tc-c");
            sc.action = QStringLiteral("create");
            sc.receipt = up.receipt;
            ShareResult scr;
            provider.share(sc, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { scr = r; });
            QCOMPARE(scr.status, QStringLiteral("shared"));
            QVERIFY(scr.receipt.directUrl.contains(QUrl::toPercentEncoding(origId)) || scr.receipt.directUrl.contains(origId));
            QVERIFY(sharedLinks().contains(scr.receipt.directUrl));
            const auto st1 = srv.state();
            const auto created1 = st1["created_replacements"].toArray();
            QCOMPARE(created1.size(), 1);
            const QJsonObject repl1Baseline = created1[0].toObject();
            assertMatchesCreationBaseline(st1["files"].toObject()[QStringLiteral("/r2-toctou.txt")].toObject(),
                                          repl1Baseline, "repl-1");

            // 2. share(inspect) across move-and-replace after get_metadata
            srv.control({{"move_and_replace_after_metadata", QJsonObject{
                {"id", origId}, {"from", QStringLiteral("/r2-toctou-m1.txt")},
                {"to", QStringLiteral("/r2-toctou-m2.txt")}, {"replacement", QStringLiteral("repl-2")}}}});
            ShareRequest si;
            si.id = QStringLiteral("r2-tc-i");
            si.action = QStringLiteral("inspect");
            si.receipt = scr.receipt;
            si.progress = scr.progress;
            ShareResult sir;
            provider.share(si, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { sir = r; });
            QCOMPARE(sir.status, QStringLiteral("shared"));
            QVERIFY(sharedLinks().contains(scr.receipt.directUrl));
            const auto st2 = srv.state();
            const auto created2 = st2["created_replacements"].toArray();
            QCOMPARE(created2.size(), 2);
            const QJsonObject repl2Baseline = created2[1].toObject();
            assertMatchesCreationBaseline(st2["files"].toObject()[QStringLiteral("/r2-toctou-m1.txt")].toObject(),
                                          repl2Baseline, "repl-2");

            // 3. share(revoke) across move-and-replace after get_metadata
            srv.control({{"move_and_replace_after_metadata", QJsonObject{
                {"id", origId}, {"from", QStringLiteral("/r2-toctou-m2.txt")},
                {"to", QStringLiteral("/r2-toctou-m3.txt")}, {"replacement", QStringLiteral("repl-3")}}}});
            ShareRequest sr;
            sr.id = QStringLiteral("r2-tc-r");
            sr.action = QStringLiteral("revoke");
            sr.receipt = scr.receipt;
            sr.progress = scr.progress;
            ShareResult srr;
            provider.share(sr, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { srr = r; });
            QCOMPARE(srr.status, QStringLiteral("private"));
            QVERIFY(!sharedLinks().contains(scr.receipt.directUrl));
            const auto st3 = srv.state();
            const auto created3 = st3["created_replacements"].toArray();
            QCOMPARE(created3.size(), 3);
            const QJsonObject repl3Baseline = created3[2].toObject();
            assertMatchesCreationBaseline(st3["files"].toObject()[QStringLiteral("/r2-toctou-m2.txt")].toObject(),
                                          repl3Baseline, "repl-3");

            // 4. remove across move-and-replace after get_metadata: deletes ONLY origId, leaving all 4 replacements unchanged from creation!
            srv.control({{"move_and_replace_after_metadata", QJsonObject{
                {"id", origId}, {"from", QStringLiteral("/r2-toctou-m3.txt")},
                {"to", QStringLiteral("/r2-toctou-m4.txt")}, {"replacement", QStringLiteral("repl-4")}}}});
            DeleteRequest dr;
            dr.id = QStringLiteral("r2-tc-d");
            dr.receipt = up.receipt;
            DeleteResult drr;
            provider.remove(dr, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                            [&](DeleteResult r) { drr = r; });
            QCOMPARE(drr.status, QStringLiteral("removed"));
            const auto st4 = srv.state();
            const auto created4 = st4["created_replacements"].toArray();
            QCOMPARE(created4.size(), 4);
            const QJsonObject repl4Baseline = created4[3].toObject();
            const auto filesAfter = st4["files"].toObject();
            QVERIFY(!filesAfter.contains(QStringLiteral("/r2-toctou-m4.txt")));
            assertMatchesCreationBaseline(filesAfter[QStringLiteral("/r2-toctou.txt")].toObject(), repl1Baseline, "repl-1");
            assertMatchesCreationBaseline(filesAfter[QStringLiteral("/r2-toctou-m1.txt")].toObject(), repl2Baseline, "repl-2");
            assertMatchesCreationBaseline(filesAfter[QStringLiteral("/r2-toctou-m2.txt")].toObject(), repl3Baseline, "repl-3");
            assertMatchesCreationBaseline(filesAfter[QStringLiteral("/r2-toctou-m3.txt")].toObject(), repl4Baseline, "repl-4");
        }

        // --- R2-3: Accepted destination binds App namespace BEFORE first checkName; resumable journal also bound ---
        {
            Destination acceptedDest = dest;
            QVERIFY(!provider.bindAcceptedDestination(acceptedDest));
            QCOMPARE(acceptedDest.binding["appNamespace"].toString(),
                     appNamespaceHash(QStringLiteral("test-dropbox-app-key")));

            // Switch to App B BEFORE the first checkName!
            srv.control({{"add_app_key", QStringLiteral("app-key-B-r2")}});
            seedSession(store, srv, dest, QStringLiteral("app-key-B-r2"));

            NameCheck nc;
            provider.checkName(acceptedDest, QStringLiteral("queued-before-check.txt"),
                               [&](NameCheck r) { nc = r; });
            QCOMPARE(nc.status, QStringLiteral("inconclusive"));
            QCOMPARE(nc.error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(nc.error.details["reason"].toString(), QStringLiteral("binding"));

            // Resumable journal from App A is rejected under App B even with unbound Destination!
            UploadRequest ureq;
            ureq.destination = dest; // unbound destination
            ureq.artifact = stageFile(QStringLiteral("r2-journal-ns.bin"), QByteArray(32 * 1024, 'J'));
            ureq.candidate = QStringLiteral("r2-journal-ns.bin");
            ureq.publicationId = QStringLiteral("pub-r2-jns");
            ureq.condition = QStringLiteral("absent");
            ureq.resume = QJsonObject{{"sessionId", QStringLiteral("sess-from-app-a")},
                                      {"offset", 16384},
                                      {"publicationId", QStringLiteral("pub-r2-jns")},
                                      {"appNamespace", appNamespaceHash(QStringLiteral("test-dropbox-app-key"))}};
            UploadResult ures;
            provider.upload(ureq, [&](UploadResult r) { ures = r; });
            QCOMPARE(ures.status, QStringLiteral("failed"));
            QCOMPARE(ures.error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(ures.error.details["reason"].toString(), QStringLiteral("binding"));

            // Restore App A session for subsequent subtests.
            seedSession(store, srv, dest, QStringLiteral("test-dropbox-app-key"));
        }

        // --- R2-2: Atomic worker admission boundary against sign-out ---
        {
            std::atomic_bool op1Admitted{false};
            std::atomic_bool releaseOp1{false};
            std::atomic_bool signOutDone{false};
            std::atomic_bool signOutFinishedBeforeOp1Released{false};

            provider.setAfterWorkerAdmissionHook([&](const QString& method) {
                if (method != QLatin1String("checkName")) return;
                op1Admitted.store(true);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(putgd::test::scaled(15000));
                while (!releaseOp1.load() && std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                if (signOutDone.load()) signOutFinishedBeforeOp1Released.store(true);
            });

            NameCheck nc1;
            std::atomic_bool nc1Done{false};
            std::thread t1([&] {
                provider.checkName(dest, QStringLiteral("r2-admit-1.txt"), [&](NameCheck r) { nc1 = r; nc1Done.store(true); });
            });
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(op1Admitted.load(), 5000);

            // Start local-only sign-out while op1 is admitted and paused right before invokeWorker!
            Error soErr;
            QJsonObject soRes;
            QList<QThread*> bgThreads;
            auto bg = [&](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
                auto* t = QThread::create([work = std::move(work), done = std::move(done), &store]() mutable {
                    Error e;
                    QJsonObject r = work(e);
                    QMetaObject::invokeMethod(&store, [done = std::move(done), e, r]() mutable { done(e, r); }, Qt::QueuedConnection);
                });
                bgThreads.append(t);
                t->start();
            };
            provider.setup(QStringLiteral("signOut"), dest, QJsonObject{{"localOnly", true}}, bg,
                           [&](Error e, QJsonObject r) { soErr = e; soRes = r; signOutDone.store(true); },
                           {}, {});

            // Give sign-out time to enterSignOut and block on waitForCoordToSettle(admittedOps > 0).
            PUTGD_VERIFY_STEADY(!signOutDone.load(), 80);

            // Meanwhile, a SECOND operation arriving while sign-out is active MUST be rejected at admission!
            NameCheck nc2;
            std::atomic_bool nc2Done{false};
            std::thread t2([&] {
                provider.checkName(dest, QStringLiteral("r2-admit-2.txt"), [&](NameCheck r) { nc2 = r; nc2Done.store(true); });
            });
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(nc2Done.load(), 5000);
            t2.join();
            QCOMPARE(nc2.status, QStringLiteral("inconclusive"));
            QCOMPARE(nc2.error.code, QStringLiteral("credential_setup_required"));

            // Now release op1; both op1 and sign-out complete cleanly, in order!
            releaseOp1.store(true);
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(nc1Done.load() && signOutDone.load(), 10000);
            t1.join();
            provider.setAfterWorkerAdmissionHook({});
            for (QThread* t : bgThreads) { t->wait(); delete t; }
            QVERIFY(!signOutFinishedBeforeOp1Released.load());
            QVERIFY(!soErr);
            QCOMPARE(nc1.status, QStringLiteral("absent"));
        }

        // --- R2-7: Partial sign-in during reauthorization of an existing account preserves its grant ---
        for (bool omitTokenAccount : {false, true}) {
            const Destination reauthDest = makeDest(srv.baseUrl(), omitTokenAccount ? QStringLiteral("r2-p2") : QStringLiteral("r2-p1"));
            seedSession(store, srv, reauthDest, QStringLiteral("test-dropbox-app-key"));
            srv.control({{"reset_counts", true},
                         {"fail_get_current_account_once", true},
                         {"omit_token_account_id_once", omitTokenAccount}});

            QList<QThread*> pThreads;
            auto bg = [&](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
                auto* t = QThread::create([work = std::move(work), done = std::move(done), &store]() mutable {
                    Error e;
                    QJsonObject r = work(e);
                    QMetaObject::invokeMethod(&store, [done = std::move(done), e, r]() mutable { done(e, r); }, Qt::QueuedConnection);
                });
                pThreads.append(t);
                t->start();
            };
            Error pErr;
            bool pDone = false;
            QEventLoop pLoop;
            auto pCancelled = std::make_shared<std::atomic_bool>(false);
            provider.setup(
                QStringLiteral("connectAccount"), reauthDest, {}, bg,
                [&](Error e, QJsonObject) { pErr = e; pDone = true; pLoop.quit(); },
                [&](QJsonObject ev) {
                    if (ev["event"] == QLatin1String("signIn")) {
                        const QString urlStr = ev["url"].toString();
                        QMetaObject::invokeMethod(&pLoop, [&pLoop, &srv, urlStr]() {
                            const QUrl authUrl(urlStr, QUrl::StrictMode);
                            const QUrlQuery q(authUrl);
                            const QString redir = q.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded);
                            const QString state = q.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
                            const QString challenge = q.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded);
                            const auto reg = srv.control({{"register_code", QJsonObject{
                                {"client_id", QStringLiteral("test-dropbox-app-key")},
                                {"redirect_uri", redir},
                                {"code_challenge", challenge}}}});
                            auto* nam = new QNetworkAccessManager(&pLoop);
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
                pCancelled);
            QTimer::singleShot(putgd::test::scaled(15000), &pLoop, &QEventLoop::quit);
            if (!pDone) pLoop.exec();
            const bool pCompletedInTime = drainSignIn(provider, pCancelled, pDone, pThreads);
            QVERIFY2(pCompletedInTime && pDone, "Reauth signIn timed out");
            QVERIFY(pErr);
            QCOMPARE(pErr.details["grantRevoked"].toBool(), false);
            QCOMPARE(pErr.details["sharedGrantPreserved"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 0);
        }
    }

    void solRound3HardeningRegressions() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        DropboxProvider provider(store);
        const Destination dest = makeDest(srv.baseUrl(), QStringLiteral("r3"));
        seedSession(store, srv, dest);

        // --- R3-1: testDestination never revokes links that fail identity verification ---
        {
            // Case A: create_shared_link_with_settings omits `id` -> zero revoke calls, shareCleanupStatus == "unconfirmed".
            srv.control({{"reset_counts", true}, {"omit_share_link_fields_once", QJsonArray{QStringLiteral("id")}}});
            QJsonObject tRes;
            Error tErr;
            provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                                     [&](QJsonObject r, Error e) { tRes = r; tErr = e; });
            QVERIFY(tErr);
            QCOMPARE(tErr.code, QStringLiteral("dropbox_file_changed"));
            QCOMPARE(tRes["shareCleanupStatus"].toString(), QStringLiteral("unconfirmed"));
            QCOMPARE(srv.state()["counts"].toObject()["share_revoke"].toInt(), 0);

            // Case B: create succeeds, but list_shared_links omits `id` -> zero revoke calls, shareCleanupStatus == "unconfirmed".
            srv.control({{"reset_counts", true}, {"omit_list_link_fields_once", QJsonArray{QStringLiteral("id")}}});
            QJsonObject tRes2;
            Error tErr2;
            provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                                     [&](QJsonObject r, Error e) { tRes2 = r; tErr2 = e; });
            QVERIFY(tErr2);
            QCOMPARE(tRes2["shareVerified"].toBool(), false);
            QCOMPARE(tRes2["shareCleanupStatus"].toString(), QStringLiteral("unconfirmed"));
            QCOMPARE(srv.state()["counts"].toObject()["share_revoke"].toInt(), 0);
        }

        // --- R3-2: OperationService refuses uncached Dropbox destination acceptance; binds namespace once cached ---
        {
            QTemporaryDir dir;
            SettingsService settings(dir.filePath(QStringLiteral("r3-ops-config.json")),
                                     [](const QString& p, const QJsonObject& cfg) {
                                         return p == providerId ? validateSettings(cfg) : Error{};
                                     });
            const QJsonObject kcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/r3-op")}};
            auto cfg = defaults();
            cfg["apiUrl"] = srv.baseUrl();
            cfg["accountId"] = QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc");
            QJsonObject doc = Settings::developmentTemplate();
            QJsonArray profs = doc["profiles"].toArray();
            profs.append(QJsonObject{
                {"id", QStringLiteral("r3-op")}, {"label", QStringLiteral("Dropbox R3 Op")},
                {"provider", providerId}, {"settings", cfg}, {"credentials", kcRef}});
            doc["profiles"] = profs;
            const auto saveRes = settings.save(doc, {});
            QVERIFY2(saveRes, qPrintable(saveRes.error.code + ": " + saveRes.error.message));

            MockKeychainStore opStore; // initially uncached (locked keychain)
            ProviderRegistry providers;
            auto dbx = std::make_shared<DropboxProvider>(opStore);
            providers.add(providerId, dbx);
            UnavailableSource source;
            OperationService ops(dir.filePath(QStringLiteral("r3-ops-data")), settings, providers, source);
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(ops.ready(), 5000);

            const QString filePath = dir.filePath(QStringLiteral("queued.txt"));
            {
                QFile f(filePath);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("r3-acceptance-payload");
            }

            // 1. With uncached credentials, OperationService::uploadFiles MUST refuse acceptance!
            Error uncachedErr;
            bool uncachedDone = false;
            ops.uploadFiles({filePath}, QStringLiteral("r3-op"), {},
                            [&](Error e, QJsonObject) { uncachedErr = e; uncachedDone = true; });
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(uncachedDone, 5000);
            QCOMPARE(uncachedErr.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(uncachedErr.details["reason"].toString(), QStringLiteral("unlock_required"));

            // 2. Cache App A session, accept upload -> persisted op.destination.binding carries App A's namespace!
            const Destination opDest = makeDest(srv.baseUrl(), QStringLiteral("r3-op"), QString(), true,
                                                QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), kcRef);
            seedSession(opStore, srv, opDest, QStringLiteral("test-dropbox-app-key"));

            // Pre-build App B credentials so we can switch them atomically before checkName runs
            // without doing blocking HTTP/event-loop calls inside the worker thread hook.
            srv.control({{"add_app_key", QStringLiteral("app-key-B-r3")}, {"reset_counts", true}});
            const auto tokB = srv.control({{"seed_session", QJsonObject{
                {"client_id", QStringLiteral("app-key-B-r3")},
                {"account_id", opDest.settings["accountId"].toString()},
                {"expired", false}}}});
            OAuthSession sessB;
            sessB.refreshToken = tokB["refresh_token"].toString();
            sessB.accessToken = tokB["access_token"].toString();
            sessB.expiresAt = QDateTime::currentSecsSinceEpoch() + 14400;
            sessB.appKey = QStringLiteral("app-key-B-r3");
            sessB.tokenUri = tokenUriFor(opDest.settings);
            sessB.revokeUri = revokeUriFor(opDest.settings);
            sessB.accountId = opDest.settings["accountId"].toString();
            sessB.accountName = QStringLiteral("Alex Synthetic");
            sessB.accountEmail = QStringLiteral("alex@example.test");
            sessB.apiOrigin = canonicalApiUrl(opDest.settings);
            Credentials credsB;
            credsB.values.insert(appKeyKey(), sessB.appKey);
            credsB.values.insert(oauthSessionKey(), serializeOAuthSession(sessB));

            std::atomic_bool switchedToB{false};
            dbx->setBeforeWorkerLaunchHook([&](const QString& method) {
                if (method == QLatin1String("checkName") && !switchedToB.exchange(true)) {
                    opStore.seed(opDest.profileId, opDest.credentialReference, credsB);
                }
            });

            Error accErr;
            QString opId;
            bool accDone = false;
            ops.uploadFiles({filePath}, QStringLiteral("r3-op"), {},
                            [&](Error e, QJsonObject r) { accErr = e; opId = r["operationId"].toString(); accDone = true; });
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(accDone, 5000);
            QVERIFY(!accErr);
            QVERIFY(!opId.isEmpty());

            // Wait for the operation to settle with upload failed (credential_setup_required) and ZERO uploads!
            HistoryStore hs(ops.databasePath());
            Operation persistedOp;
            PUTGD_TRY_VERIFY2_WITH_TIMEOUT(([&] {
                Error loadErr;
                persistedOp = hs.operation(opId, &loadErr);
                return !loadErr &&
                       (persistedOp.state() == OperationState::Failed ||
                        persistedOp.state() == OperationState::Partial ||
                        persistedOp.state() == OperationState::Completed);
            }()), qPrintable(operationStateName(persistedOp.state()) + "/" + persistedOp.phase), 10000);
            dbx->setBeforeWorkerLaunchHook({});

            QCOMPARE(persistedOp.destination.binding["appNamespace"].toString(),
                     appNamespaceHash(QStringLiteral("test-dropbox-app-key")));
            QVERIFY(!persistedOp.items.isEmpty());
            QCOMPARE(persistedOp.items.first().uploadStatus, QStringLiteral("failed"));
            QCOMPARE(persistedOp.items.first().error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(srv.state()["counts"].toObject()["upload"].toInt(), 0);
            ops.shutdown();
        }

        // --- R3-3: reconcile forwards and validates resume["appNamespace"] before launching worker ---
        {
            srv.control({{"add_app_key", QStringLiteral("app-key-B-r3rec")}, {"reset_counts", true}});
            const Destination recDest = makeDest(srv.baseUrl(), QStringLiteral("r3-rec"));
            seedSession(store, srv, recDest, QStringLiteral("app-key-B-r3rec"));

            QTemporaryDir artDir;
            const QString fp = artDir.filePath(QStringLiteral("rec.bin"));
            {
                QFile f(fp);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("reconcile-bytes");
            }
            UploadRequest rreq;
            rreq.destination = recDest; // unbound destination
            rreq.artifact.id = QStringLiteral("art-rec");
            rreq.artifact.path = fp;
            rreq.artifact.name = QStringLiteral("rec.bin");
            rreq.artifact.bytes = 15;
            rreq.candidate = QStringLiteral("rec.bin");
            rreq.publicationId = QStringLiteral("pub-r3-rec");
            // Only the resume journal identifies App A!
            rreq.resume = QJsonObject{{"sessionId", QStringLiteral("sess-a")},
                                      {"offset", 8},
                                      {"publicationId", QStringLiteral("pub-r3-rec")},
                                      {"appNamespace", appNamespaceHash(QStringLiteral("test-dropbox-app-key"))}};
            StatResult sres;
            provider.reconcile(rreq, [&](StatResult r) { sres = r; });
            QCOMPARE(sres.status, QStringLiteral("unknown"));
            QCOMPARE(sres.error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(sres.error.details["reason"].toString(), QStringLiteral("binding"));
            QCOMPARE(srv.state()["counts"].toObject()["get_metadata"].toInt(), 0);
        }

        // --- R3-4: Centralized partial sign-in grant preservation (missing scope, missing refresh, locked keychain, shared profile, unshared revoke) ---
        {
            auto runSignIn = [&](DropboxProvider& prov, CredentialStore& cs, const Destination& d,
                                 DropboxProvider::SharedGrantCheck shares) -> Error {
                QList<QThread*> threads;
                auto bg = [&](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
                    auto* t = QThread::create([work = std::move(work), done = std::move(done), &cs]() mutable {
                        Error e;
                        QJsonObject r = work(e);
                        QMetaObject::invokeMethod(&cs, [done = std::move(done), e, r]() mutable { done(e, r); }, Qt::QueuedConnection);
                    });
                    threads.append(t);
                    t->start();
                };
                Error outErr;
                bool done = false;
                QEventLoop loop;
                auto cancelled = std::make_shared<std::atomic_bool>(false);
                prov.setup(
                    QStringLiteral("connectAccount"), d, {}, bg,
                    [&](Error e, QJsonObject) { outErr = e; done = true; loop.quit(); },
                    [&](QJsonObject ev) {
                        if (ev["event"] == QLatin1String("signIn")) {
                            const QString urlStr = ev["url"].toString();
                            QMetaObject::invokeMethod(&loop, [&loop, &srv, urlStr]() {
                                const QUrl authUrl(urlStr, QUrl::StrictMode);
                                const QUrlQuery q(authUrl);
                                const QString redir = q.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded);
                                const QString state = q.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
                                const QString challenge = q.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded);
                                const auto reg = srv.control({{"register_code", QJsonObject{
                                    {"client_id", QStringLiteral("test-dropbox-app-key")},
                                    {"redirect_uri", redir},
                                    {"code_challenge", challenge}}}});
                                auto* nam = new QNetworkAccessManager(&loop);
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
                    cancelled, {}, shares);
                QTimer::singleShot(putgd::test::scaled(15000), &loop, &QEventLoop::quit);
                if (!done) loop.exec();
                if (!drainSignIn(prov, cancelled, done, threads) || !done) {
                    return {QStringLiteral("test_timeout"), QStringLiteral("Dropbox signIn timed out"), {}};
                }
                return outErr;
            };

            // 1. Missing scope on reauth of same saved profile -> preserved (0 revokes)!
            const Destination sameDest = makeDest(srv.baseUrl(), QStringLiteral("r3-same"));
            seedSession(store, srv, sameDest, QStringLiteral("test-dropbox-app-key"));
            srv.control({{"reset_counts", true}, {"force_missing_scope", true}});
            const Error e1 = runSignIn(provider, store, sameDest, {});
            srv.control({{"force_missing_scope", false}});
            QCOMPARE(e1.code, QStringLiteral("dropbox_scope_missing"));
            QCOMPARE(e1.details["grantRevoked"].toBool(), false);
            QCOMPARE(e1.details["sharedGrantPreserved"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 0);

            // 2. Missing refresh token on a new profile when another profile shares the grant -> preserved (0 revokes)!
            const Destination sharedDest = makeDest(srv.baseUrl(), QStringLiteral("r3-shared"));
            {
                Credentials c;
                c.values.insert(appKeyKey(), QStringLiteral("test-dropbox-app-key"));
                store.save(sharedDest.profileId, sharedDest.credentialReference, std::move(c), [](Error) {});
            }
            srv.control({{"reset_counts", true}, {"force_missing_refresh", true}});
            const Error e2 = runSignIn(provider, store, sharedDest,
                                       [](const QString&, const QString& acct, const QString& key) {
                                           return acct == QLatin1String("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc") &&
                                                  key == QLatin1String("test-dropbox-app-key");
                                       });
            srv.control({{"force_missing_refresh", false}});
            QCOMPARE(e2.code, QStringLiteral("dropbox_missing_refresh_token"));
            QCOMPARE(e2.details["grantRevoked"].toBool(), false);
            QCOMPARE(e2.details["sharedGrantPreserved"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 0);

            // 3. Locked keychain (unlockFailed == true, previousSession unavailable) -> preserved (0 revokes)!
            const QJsonObject lockedKcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/r3-locked")}};
            const Destination lockedDest = makeDest(srv.baseUrl(), QStringLiteral("r3-locked"), QString(), true,
                                                    QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), lockedKcRef);
            MockKeychainStore pufStore;
            pufStore.unlockFailWithAppKey = QStringLiteral("test-dropbox-app-key");
            DropboxProvider pufProv(pufStore);
            srv.control({{"reset_counts", true}, {"fail_get_current_account_once", true}});
            const Error e3 = runSignIn(pufProv, pufStore, lockedDest, {});
            QVERIFY(e3);
            QCOMPARE(e3.details["grantRevoked"].toBool(), false);
            QCOMPARE(e3.details["sharedGrantPreserved"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 0);

            // 4. Brand-new unshared profile with missing scope -> revoked cleanly (token_revoke == 1)!
            const Destination freshDest = makeDest(srv.baseUrl(), QStringLiteral("r3-fresh"));
            {
                Credentials c;
                c.values.insert(appKeyKey(), QStringLiteral("test-dropbox-app-key"));
                store.save(freshDest.profileId, freshDest.credentialReference, std::move(c), [](Error) {});
            }
            srv.control({{"reset_counts", true}, {"force_missing_scope", true}});
            const Error e4 = runSignIn(provider, store, freshDest, {});
            srv.control({{"force_missing_scope", false}});
            QCOMPARE(e4.code, QStringLiteral("dropbox_scope_missing"));
            QCOMPARE(e4.details["grantRevoked"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 1);
        }
    }

    void solRound4HardeningRegressions() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        DropboxProvider provider(store);
        const Destination dest = makeDest(srv.baseUrl(), QStringLiteral("r4"));
        seedSession(store, srv, dest);

        // --- R4-1: testDestination already_exists recovery reports error + shareCleanupStatus:"unconfirmed" with 0 revokes ---
        {
            srv.control({{"reset_counts", true},
                         {"force_share_already_exists_once", true},
                         {"omit_list_link_fields_once", QJsonArray{QStringLiteral("id")}}});
            QJsonObject tRes;
            Error tErr;
            provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                                     [&](QJsonObject r, Error e) { tRes = r; tErr = e; });
            QVERIFY(tErr);
            QCOMPARE(tErr.code, QStringLiteral("dropbox_file_changed"));
            QCOMPARE(tRes["shareVerified"].toBool(), false);
            QCOMPARE(tRes["publicReachable"].toBool(), false);
            QCOMPARE(tRes["shareCleanupStatus"].toString(), QStringLiteral("unconfirmed"));
            QCOMPARE(srv.state()["counts"].toObject()["share_revoke"].toInt(), 0);
        }

        // --- R4-2: Empty settings.accountId still binds accountId + appNamespace and rejects same-App-key account switch ---
        {
            QTemporaryDir dir;
            SettingsService settings(dir.filePath(QStringLiteral("r4-ops-config.json")),
                                     [](const QString& p, const QJsonObject& cfg) {
                                         return p == providerId ? validateSettings(cfg) : Error{};
                                     });
            const QJsonObject kcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/r4-acct")}};
            auto cfg = defaults();
            cfg["apiUrl"] = srv.baseUrl();
            cfg["accountId"] = QString(); // Intentionally empty configured accountId!
            QJsonObject doc = Settings::developmentTemplate();
            QJsonArray profs = doc["profiles"].toArray();
            profs.append(QJsonObject{
                {"id", QStringLiteral("r4-acct")}, {"label", QStringLiteral("Dropbox R4 Acct")},
                {"provider", providerId}, {"settings", cfg}, {"credentials", kcRef}});
            doc["profiles"] = profs;
            const auto saveRes = settings.save(doc, {});
            QVERIFY2(saveRes, qPrintable(saveRes.error.code + ": " + saveRes.error.message));

            MockKeychainStore opStore;
            ProviderRegistry providers;
            auto dbx = std::make_shared<DropboxProvider>(opStore);
            providers.add(providerId, dbx);
            UnavailableSource source;
            OperationService ops(dir.filePath(QStringLiteral("r4-ops-data")), settings, providers, source);
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(ops.ready(), 5000);

            const QString filePath = dir.filePath(QStringLiteral("queued-r4.txt"));
            {
                QFile f(filePath);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("r4-account-binding-payload");
            }

            // Seed Account A with App key test-dropbox-app-key.
            const QString acctA = QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc");
            const QString acctB = QStringLiteral("dbid:BBBB-Different-Dropbox-Account-Same-App");
            const Destination seedDestA = makeDest(srv.baseUrl(), QStringLiteral("r4-acct"), QString(), true, acctA, kcRef);
            seedSession(opStore, srv, seedDestA, QStringLiteral("test-dropbox-app-key"));

            // Pre-build Account B credentials using the EXACT SAME App key!
            srv.control({{"reset_counts", true}});
            const auto tokB = srv.control({{"seed_session", QJsonObject{
                {"client_id", QStringLiteral("test-dropbox-app-key")},
                {"account_id", acctB},
                {"expired", false}}}});
            OAuthSession sessB;
            sessB.refreshToken = tokB["refresh_token"].toString();
            sessB.accessToken = tokB["access_token"].toString();
            sessB.expiresAt = QDateTime::currentSecsSinceEpoch() + 14400;
            sessB.appKey = QStringLiteral("test-dropbox-app-key");
            sessB.tokenUri = tokenUriFor(seedDestA.settings);
            sessB.revokeUri = revokeUriFor(seedDestA.settings);
            sessB.accountId = acctB;
            sessB.accountName = QStringLiteral("Account B Synthetic");
            sessB.accountEmail = QStringLiteral("b@example.test");
            sessB.apiOrigin = canonicalApiUrl(seedDestA.settings);
            Credentials credsB;
            credsB.values.insert(appKeyKey(), sessB.appKey);
            credsB.values.insert(oauthSessionKey(), serializeOAuthSession(sessB));

            std::atomic_bool switchedToAcctB{false};
            dbx->setBeforeWorkerLaunchHook([&](const QString& method) {
                if (method == QLatin1String("checkName") && !switchedToAcctB.exchange(true)) {
                    opStore.seed(seedDestA.profileId, seedDestA.credentialReference, credsB);
                }
            });

            Error accErr;
            QString opId;
            bool accDone = false;
            ops.uploadFiles({filePath}, QStringLiteral("r4-acct"), {},
                            [&](Error e, QJsonObject r) { accErr = e; opId = r["operationId"].toString(); accDone = true; });
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(accDone, 5000);
            QVERIFY(!accErr);
            QVERIFY(!opId.isEmpty());

            HistoryStore hs(ops.databasePath());
            Operation persistedOp;
            PUTGD_TRY_VERIFY2_WITH_TIMEOUT(([&] {
                Error loadErr;
                persistedOp = hs.operation(opId, &loadErr);
                return !loadErr &&
                       (persistedOp.state() == OperationState::Failed ||
                        persistedOp.state() == OperationState::Partial ||
                        persistedOp.state() == OperationState::Completed);
            }()), qPrintable(operationStateName(persistedOp.state()) + "/" + persistedOp.phase), 10000);
            dbx->setBeforeWorkerLaunchHook({});

            QCOMPARE(persistedOp.destination.binding["appNamespace"].toString(),
                     appNamespaceHash(QStringLiteral("test-dropbox-app-key")));
            QCOMPARE(persistedOp.destination.binding["accountId"].toString(), acctA);
            QVERIFY(!persistedOp.items.isEmpty());
            QCOMPARE(persistedOp.items.first().uploadStatus, QStringLiteral("failed"));
            QCOMPARE(persistedOp.items.first().error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(persistedOp.items.first().error.details["reason"].toString(), QStringLiteral("binding"));
            QVERIFY(switchedToAcctB.load());
            QCOMPARE(srv.state()["counts"].toObject()["get_metadata"].toInt(), 0);
            QCOMPARE(srv.state()["counts"].toObject()["upload"].toInt(), 0);
            // Direct pre-call check on the persisted accepted destination (empty settings.accountId) under Account B (same App key):
            NameCheck ncAcctB;
            dbx->checkName(persistedOp.destination, QStringLiteral("after-switch.txt"), [&](NameCheck r) { ncAcctB = r; });
            QCOMPARE(ncAcctB.status, QStringLiteral("inconclusive"));
            QCOMPARE(ncAcctB.error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(ncAcctB.error.details["reason"].toString(), QStringLiteral("binding"));
            QCOMPARE(srv.state()["counts"].toObject()["get_metadata"].toInt(), 0);
            QCOMPARE(srv.state()["counts"].toObject()["upload"].toInt(), 0);
            ops.shutdown();

            // Also verify reconcile rejects resume["accountId"] mismatch under the same App key with zero get_metadata calls.
            srv.control({{"reset_counts", true}});
            const Destination recEmptyDest = makeDest(srv.baseUrl(), QStringLiteral("r4-rec-acct"), QString(), true, QString());
            const Destination seedRecB = makeDest(srv.baseUrl(), QStringLiteral("r4-rec-acct"), QString(), true, acctB);
            seedSession(store, srv, seedRecB, QStringLiteral("test-dropbox-app-key"));
            UploadRequest rreq;
            rreq.destination = recEmptyDest;
            rreq.artifact.id = QStringLiteral("art-r4-rec");
            rreq.artifact.path = filePath;
            rreq.artifact.name = QStringLiteral("queued-r4.txt");
            rreq.artifact.bytes = 26;
            rreq.candidate = QStringLiteral("queued-r4.txt");
            rreq.publicationId = QStringLiteral("pub-r4-rec");
            rreq.resume = QJsonObject{{"sessionId", QStringLiteral("sess-acct-a")},
                                      {"offset", 8},
                                      {"publicationId", QStringLiteral("pub-r4-rec")},
                                      {"appNamespace", appNamespaceHash(QStringLiteral("test-dropbox-app-key"))},
                                      {"accountId", acctA}};
            StatResult sres;
            provider.reconcile(rreq, [&](StatResult r) { sres = r; });
            QCOMPARE(sres.status, QStringLiteral("unknown"));
            QCOMPARE(sres.error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(sres.error.details["reason"].toString(), QStringLiteral("binding"));
            QCOMPARE(srv.state()["counts"].toObject()["get_metadata"].toInt(), 0);
        }

        // --- R4-3: bindAcceptedDestination normalizes malformed sessions and invalid App keys to credential_setup_required(binding) ---
        {
            const Destination badDest = makeDest(srv.baseUrl(), QStringLiteral("r4-bad-creds"));
            // 1. Malformed JSON in oauthSession
            {
                Credentials malformed;
                malformed.values.insert(appKeyKey(), QStringLiteral("test-dropbox-app-key"));
                malformed.values.insert(oauthSessionKey(), QStringLiteral("{not-valid-json"));
                store.setSession(badDest.profileId, malformed);
                Destination d = badDest;
                const Error err = provider.bindAcceptedDestination(d);
                QCOMPARE(err.code, QStringLiteral("credential_setup_required"));
                QCOMPARE(err.details["reason"].toString(), QStringLiteral("binding"));
            }
            // 2. Valid session but invalid App key override
            {
                seedSession(store, srv, badDest, QStringLiteral("test-dropbox-app-key"));
                const auto cur = store.cached(badDest.profileId, badDest.credentialReference);
                QVERIFY(cur.has_value());
                Credentials badKey = *cur;
                badKey.values.insert(appKeyKey(), QStringLiteral("invalid key with spaces!"));
                store.setSession(badDest.profileId, badKey);
                Destination d = badDest;
                const Error err = provider.bindAcceptedDestination(d);
                QCOMPARE(err.code, QStringLiteral("credential_setup_required"));
                QCOMPARE(err.details["reason"].toString(), QStringLiteral("binding"));
            }
            // 3. Valid session with empty App key when built-in OAuth client is absent
            if (!hasBuiltInOAuthClient()) {
                seedSession(store, srv, badDest, QStringLiteral("test-dropbox-app-key"));
                const auto cur = store.cached(badDest.profileId, badDest.credentialReference);
                QVERIFY(cur.has_value());
                Credentials noKey = *cur;
                noKey.values.remove(appKeyKey());
                store.setSession(badDest.profileId, noKey);
                Destination d = badDest;
                const Error err = provider.bindAcceptedDestination(d);
                QCOMPARE(err.code, QStringLiteral("credential_setup_required"));
                QCOMPARE(err.details["reason"].toString(), QStringLiteral("binding"));
            }
        }

        // --- R4-4: Failed keychain unlock ALWAYS preserves the grant, even with stale configured accountId ---
        {
            const QJsonObject staleKcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/r4-stale-locked")}};
            const Destination staleLockedDest = makeDest(
                srv.baseUrl(), QStringLiteral("r4-stale-locked"), QString(), true,
                QStringLiteral("dbid:STALE-DIFFERENT-ACCOUNT-IN-SETTINGS"), staleKcRef);
            MockKeychainStore staleStore;
            staleStore.unlockFailWithAppKey = QStringLiteral("test-dropbox-app-key");
            DropboxProvider staleProv(staleStore);

            QList<QThread*> threads;
            auto bg = [&](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
                auto* t = QThread::create([work = std::move(work), done = std::move(done), &staleStore]() mutable {
                    Error e;
                    QJsonObject r = work(e);
                    QMetaObject::invokeMethod(&staleStore, [done = std::move(done), e, r]() mutable { done(e, r); }, Qt::QueuedConnection);
                });
                threads.append(t);
                t->start();
            };
            srv.control({{"reset_counts", true}, {"force_missing_scope", true}});
            Error outErr;
            bool done = false;
            QEventLoop loop;
            auto cancelled = std::make_shared<std::atomic_bool>(false);
            staleProv.setup(
                QStringLiteral("connectAccount"), staleLockedDest, {}, bg,
                [&](Error e, QJsonObject) { outErr = e; done = true; loop.quit(); },
                [&](QJsonObject ev) {
                    if (ev["event"] == QLatin1String("signIn")) {
                        const QString urlStr = ev["url"].toString();
                        QMetaObject::invokeMethod(&loop, [&loop, &srv, urlStr]() {
                            const QUrl authUrl(urlStr, QUrl::StrictMode);
                            const QUrlQuery q(authUrl);
                            const QString redir = q.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded);
                            const QString state = q.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
                            const QString challenge = q.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded);
                            const auto reg = srv.control({{"register_code", QJsonObject{
                                {"client_id", QStringLiteral("test-dropbox-app-key")},
                                {"redirect_uri", redir},
                                {"code_challenge", challenge}}}});
                            auto* nam = new QNetworkAccessManager(&loop);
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
                cancelled);
            QTimer::singleShot(putgd::test::scaled(15000), &loop, &QEventLoop::quit);
            if (!done) loop.exec();
            const bool completedInTime = drainSignIn(staleProv, cancelled, done, threads);
            QVERIFY2(completedInTime && done, "Stale locked signIn timed out");
            srv.control({{"force_missing_scope", false}});
            QCOMPARE(outErr.code, QStringLiteral("dropbox_scope_missing"));
            QCOMPARE(outErr.details["grantRevoked"].toBool(), false);
            QCOMPARE(outErr.details["sharedGrantPreserved"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 0);
        }
    }

    void solRound5HardeningRegressions() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        DropboxProvider provider(store);

        // --- R5-1: Clearing a custom App key override when the built-in client differs is refused at acceptance ---
        {
            const QString builtInKey = QStringLiteral("builtin-app-key-r5");
            const QString customKey = QStringLiteral("test-dropbox-app-key");
            provider.setBuiltInAppNamespaceForTests(appNamespaceHash(builtInKey));

            const Destination d = makeDest(srv.baseUrl(), QStringLiteral("r5-builtin-mismatch"));
            // Session was signed in with customKey, then user cleared the custom App key override.
            seedSession(store, srv, d, customKey);
            const auto cur = store.cached(d.profileId, d.credentialReference);
            QVERIFY(cur.has_value());
            Credentials clearedOverride = *cur;
            clearedOverride.values.remove(appKeyKey());
            store.setSession(d.profileId, clearedOverride);

            Destination destCopy = d;
            const Error err = provider.bindAcceptedDestination(destCopy);
            QCOMPARE(err.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(err.details["reason"].toString(), QStringLiteral("binding"));
            QVERIFY(destCopy.binding.isEmpty());

            // Also verify direct call refuses before launching worker (zero get_metadata).
            srv.control({{"reset_counts", true}});
            NameCheck nc;
            provider.checkName(d, QStringLiteral("r5-mismatch.txt"), [&](NameCheck r) { nc = r; });
            QCOMPARE(nc.status, QStringLiteral("inconclusive"));
            QCOMPARE(nc.error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(nc.error.details["reason"].toString(), QStringLiteral("binding"));
            QCOMPARE(srv.state()["counts"].toObject()["get_metadata"].toInt(), 0);

            // When the cached session matches the built-in App key fingerprint with no override, acceptance succeeds!
            srv.control({{"add_app_key", builtInKey}});
            seedSession(store, srv, d, builtInKey);
            const auto curBuiltIn = store.cached(d.profileId, d.credentialReference);
            QVERIFY(curBuiltIn.has_value());
            Credentials builtInNoOverride = *curBuiltIn;
            builtInNoOverride.values.remove(appKeyKey());
            store.setSession(d.profileId, builtInNoOverride);

            Destination okDest = d;
            QVERIFY(!provider.bindAcceptedDestination(okDest));
            QCOMPARE(okDest.binding["appNamespace"].toString(), appNamespaceHash(builtInKey));
            QCOMPARE(okDest.binding["accountId"].toString(), d.settings["accountId"].toString());

            provider.setBuiltInAppNamespaceForTests(std::nullopt);
        }

        // --- R5-2: Empty configured accountId + malformed/whitespace cached accountId is refused at acceptance ---
        {
            const Destination emptyAcctDest = makeDest(srv.baseUrl(), QStringLiteral("r5-malformed-acct"), QString(), true, QString());
            const auto tok = srv.control({{"seed_session", QJsonObject{
                {"client_id", QStringLiteral("test-dropbox-app-key")},
                {"account_id", QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc")},
                {"expired", false}}}});
            for (const QString& badAccount : {QStringLiteral("   "), QStringLiteral("dbid:has spaces"), QStringLiteral("\t\n")}) {
                OAuthSession badSess;
                badSess.refreshToken = tok["refresh_token"].toString();
                badSess.accessToken = tok["access_token"].toString();
                badSess.expiresAt = QDateTime::currentSecsSinceEpoch() + 14400;
                badSess.appKey = QStringLiteral("test-dropbox-app-key");
                badSess.tokenUri = tokenUriFor(emptyAcctDest.settings);
                badSess.revokeUri = revokeUriFor(emptyAcctDest.settings);
                badSess.accountId = badAccount;
                badSess.apiOrigin = canonicalApiUrl(emptyAcctDest.settings);
                Credentials creds;
                creds.values.insert(appKeyKey(), badSess.appKey);
                creds.values.insert(oauthSessionKey(), serializeOAuthSession(badSess));
                store.setSession(emptyAcctDest.profileId, creds);

                Destination d = emptyAcctDest;
                const Error err = provider.bindAcceptedDestination(d);
                QCOMPARE(err.code, QStringLiteral("credential_setup_required"));
                QCOMPARE(err.details["reason"].toString(), QStringLiteral("binding"));
                QVERIFY(d.binding.isEmpty());
            }
        }

        // --- Inspect preserves recorded restricted link URL so subsequent revoke still targets it ---
        {
            const Destination d = makeDest(srv.baseUrl(), QStringLiteral("r5-inspect-restricted"));
            seedSession(store, srv, d);
            QTemporaryDir tmp;
            const auto art = writeArtifact(tmp, QStringLiteral("r5-restricted.txt"), QByteArray("r5-restricted-body"));
            UploadRequest ureq;
            ureq.destination = d;
            ureq.artifact = art;
            ureq.candidate = QStringLiteral("r5-restricted.txt");
            ureq.publicationId = QStringLiteral("pub-r5-restr");
            ureq.condition = QStringLiteral("absent");
            UploadResult ures;
            provider.upload(ureq, [&](UploadResult r) { ures = r; });
            QCOMPARE(ures.status, QStringLiteral("uploaded"));

            // Create team-only link whose immediate rollback revoke fails -> returns unknown with shareUrl in progress.
            srv.control({{"share_team_only", true}, {"share_revoke_fail_once", true}});
            ShareResult cr;
            provider.share({QStringLiteral("r5-cr"), QStringLiteral("create"), ures.receipt, {}, {}, {}},
                           [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { cr = r; });
            srv.control({{"share_team_only", false}});
            QCOMPARE(cr.status, QStringLiteral("unknown"));
            const QString recorded = cr.progress["shareUrl"].toString();
            QVERIFY(!recorded.isEmpty());

            // Inspect finds the restricted link -> returns unknown and preserves recorded shareUrl in progress!
            ShareResult insp;
            provider.share({QStringLiteral("r5-in"), QStringLiteral("inspect"), ures.receipt, {}, cr.progress, {}},
                           [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { insp = r; });
            QCOMPARE(insp.status, QStringLiteral("unknown"));
            QCOMPARE(insp.progress["shareUrl"].toString(), recorded);

            // Subsequent revoke still targets the preserved URL and succeeds!
            ShareResult rev;
            provider.share({QStringLiteral("r5-rv"), QStringLiteral("revoke"), ures.receipt, {}, insp.progress, {}},
                           [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                           [&](ShareResult r) { rev = r; });
            QCOMPARE(rev.status, QStringLiteral("private"));
        }
    }

    void solRound6HardeningRegressions() {
        MockDropboxServer srv;
        QVERIFY(srv.start());
        CredentialStore store;
        DropboxProvider provider(store);
        const Destination dest = makeDest(srv.baseUrl(), QStringLiteral("r6"));
        seedSession(store, srv, dest);

        // --- R6-1: Production HistoryService workflow revokes a recorded restricted Dropbox link from shareStatus:"unknown" ---
        {
            QTemporaryDir dir;
            SettingsService settings(dir.filePath(QStringLiteral("r6-hist-config.json")),
                                     [](const QString& p, const QJsonObject& cfg) {
                                         return p == providerId ? validateSettings(cfg) : Error{};
                                     });
            auto cfg = defaults();
            cfg["apiUrl"] = srv.baseUrl();
            cfg["accountId"] = QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc");
            cfg["shareByDefault"] = false;
            const QJsonObject sessRef{{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}};
            QJsonObject doc = Settings::developmentTemplate();
            QJsonArray profs = doc["profiles"].toArray();
            profs.append(QJsonObject{
                {"id", QStringLiteral("r6-hist")}, {"label", QStringLiteral("Dropbox R6 Hist")},
                {"provider", providerId}, {"settings", cfg}, {"credentials", sessRef}});
            doc["profiles"] = profs;
            const auto saved = settings.save(doc, {});
            QVERIFY2(saved, qPrintable(saved.error.code + ": " + saved.error.message));

            CredentialStore histStore;
            const Destination hDest = makeDest(srv.baseUrl(), QStringLiteral("r6-hist"), QString(), false);
            seedSession(histStore, srv, hDest);

            ProviderRegistry providers;
            auto dbx = std::make_shared<DropboxProvider>(histStore);
            providers.add(providerId, dbx);
            UnavailableSource source;
            OperationService ops(dir.filePath(QStringLiteral("r6-hist-data")), settings, providers, source);
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(ops.ready(), 5000);
            HistoryService history(ops);

            const QString filePath = dir.filePath(QStringLiteral("r6-restricted-hist.txt"));
            {
                QFile f(filePath);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("r6-history-restricted-link");
            }

            Error upErr;
            QString opId;
            bool upDone = false;
            ops.uploadFiles({filePath}, QStringLiteral("r6-hist"), {},
                            [&](Error e, QJsonObject r) { upErr = e; opId = r["operationId"].toString(); upDone = true; });
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(upDone, 5000);
            QVERIFY(!upErr);

            HistoryStore hs(ops.databasePath());
            Operation op;
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(([&] {
                Error le;
                op = hs.operation(opId, &le);
                return !le && op.state() == OperationState::Completed;
            }()), 10000);
            QVERIFY(!op.items.isEmpty());
            const QString historyId = op.items.first().artifact.id;

            auto runHistoryShare = [&](const QString& action, QJsonObject& out) {
                out = {};
                struct ReqState {
                    Error err;
                    QString shareOpId;
                    bool done = false;
                };
                auto req = std::make_shared<ReqState>();
                history.changeSharing(historyId, action, {}, [req](Error e, QJsonObject r) {
                    req->err = std::move(e);
                    req->shareOpId = r["shareOperationId"].toString();
                    req->done = true;
                });
                PUTGD_TRY_VERIFY_WITH_TIMEOUT(req->done, 5000);
                if (req->err) {
                    out = QJsonObject{{"acceptError", req->err.code}, {"acceptErrorMessage", req->err.message}};
                    return;
                }
                const QString shareOpId = req->shareOpId;
                QJsonObject det;
                Error lastDetailErr;
                const bool settled = putgd::test::waitFor([&] {
                    struct DetailState {
                        bool done = false;
                        Error err;
                        QJsonObject data;
                    };
                    auto detailState = std::make_shared<DetailState>();
                    history.detail(historyId, [detailState](Error e, QJsonObject d) {
                        detailState->err = std::move(e);
                        detailState->data = std::move(d);
                        detailState->done = true;
                    });
                    if (!putgd::test::waitFor([detailState] { return detailState->done; }, 5000)) return false;
                    lastDetailErr = detailState->err;
                    if (detailState->err) return false;
                    det = detailState->data;
                    return det["shareOperationId"].toString() == shareOpId &&
                           det["shareStatus"].toString() != QLatin1String("pending");
                }, 10000);
                out = det;
                QVERIFY2(settled, qPrintable(QStringLiteral("share(%1) did not settle: expected shareOpId=%2 actual=%3 shareStatus=%4 detailErr=%5:%6")
                                                 .arg(action, shareOpId, det["shareOperationId"].toString(),
                                                      det["shareStatus"].toString(), lastDetailErr.code, lastDetailErr.message)));
            };

            // 1. Create team-only link whose immediate rollback revoke fails -> unknown with shareUrl preserved.
            srv.control({{"share_team_only", true}, {"share_revoke_fail_once", true}});
            QJsonObject afterCreate;
            runHistoryShare(QStringLiteral("create"), afterCreate);
            srv.control({{"share_team_only", false}});
            QVERIFY2(!afterCreate.contains(QStringLiteral("acceptError")),
                     qPrintable(afterCreate["acceptError"].toString() + ": " + afterCreate["acceptErrorMessage"].toString()));
            QCOMPARE(afterCreate["shareStatus"].toString(), QStringLiteral("unknown"));
            const QString recordedUrl = afterCreate["shareProgress"].toObject()["shareUrl"].toString();
            QVERIFY(!recordedUrl.isEmpty());

            // 2. Inspect keeps shareStatus:"unknown" and preserves shareUrl.
            QJsonObject afterInspect;
            runHistoryShare(QStringLiteral("inspect"), afterInspect);
            QVERIFY2(!afterInspect.contains(QStringLiteral("acceptError")),
                     qPrintable(afterInspect["acceptError"].toString() + ": " + afterInspect["acceptErrorMessage"].toString()));
            QCOMPARE(afterInspect["shareStatus"].toString(), QStringLiteral("unknown"));
            QCOMPARE(afterInspect["shareProgress"].toObject()["shareUrl"].toString(), recordedUrl);

            // 3. Revoke through HistoryService succeeds from shareStatus:"unknown" and leaves zero active links!
            QJsonObject afterRevoke;
            runHistoryShare(QStringLiteral("revoke"), afterRevoke);
            QVERIFY2(!afterRevoke.contains(QStringLiteral("acceptError")),
                     qPrintable(afterRevoke["acceptError"].toString() + ": " + afterRevoke["acceptErrorMessage"].toString()));
            QCOMPARE(afterRevoke["shareStatus"].toString(), QStringLiteral("private"));
            QVERIFY(afterRevoke["shareProgress"].toObject()["shareUrl"].toString().isEmpty());
            QVERIFY(!srv.state()["shared_links"].toArray().contains(recordedUrl));
            ops.shutdown();
        }

        // --- R6-2: Failed test-link revocation reports both error and shareCleanupStatus:"unconfirmed" ---
        {
            srv.control({{"reset_counts", true}, {"share_revoke_fail_once", true}});
            QJsonObject tRes;
            Error tErr;
            provider.testDestination(dest, [](const QJsonObject&, std::function<void(Error)> ack) { ack({}); },
                                     [&](QJsonObject r, Error e) { tRes = r; tErr = e; });
            QVERIFY(tErr);
            QCOMPARE(tErr.code, QStringLiteral("dropbox_share_revoke_failed"));
            QCOMPARE(tRes["shareCleanupStatus"].toString(), QStringLiteral("unconfirmed"));
            QCOMPARE(tRes["cleanupStatus"].toString(), QStringLiteral("removed"));
        }

        // --- R6-3: Rejected sign-in with malformed token-response account_id still runs partial-session preservation/revocation ---
        {
            auto runSignIn = [&](const Destination& d) -> Error {
                QList<QThread*> threads;
                auto bg = [&](std::function<QJsonObject(Error&)> work, std::function<void(Error, QJsonObject)> done) {
                    auto* t = QThread::create([work = std::move(work), done = std::move(done), &store]() mutable {
                        Error e;
                        QJsonObject r = work(e);
                        QMetaObject::invokeMethod(&store, [done = std::move(done), e, r]() mutable { done(e, r); }, Qt::QueuedConnection);
                    });
                    threads.append(t);
                    t->start();
                };
                Error outErr;
                bool done = false;
                QEventLoop loop;
                auto cancelled = std::make_shared<std::atomic_bool>(false);
                provider.setup(
                    QStringLiteral("connectAccount"), d, {}, bg,
                    [&](Error e, QJsonObject) { outErr = e; done = true; loop.quit(); },
                    [&](QJsonObject ev) {
                        if (ev["event"] == QLatin1String("signIn")) {
                            const QString urlStr = ev["url"].toString();
                            QMetaObject::invokeMethod(&loop, [&loop, &srv, urlStr]() {
                                const QUrl authUrl(urlStr, QUrl::StrictMode);
                                const QUrlQuery q(authUrl);
                                const QString redir = q.queryItemValue(QStringLiteral("redirect_uri"), QUrl::FullyDecoded);
                                const QString state = q.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);
                                const QString challenge = q.queryItemValue(QStringLiteral("code_challenge"), QUrl::FullyDecoded);
                                const auto reg = srv.control({{"register_code", QJsonObject{
                                    {"client_id", QStringLiteral("test-dropbox-app-key")},
                                    {"redirect_uri", redir},
                                    {"code_challenge", challenge}}}});
                                auto* nam = new QNetworkAccessManager(&loop);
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
                    cancelled);
                QTimer::singleShot(putgd::test::scaled(15000), &loop, &QEventLoop::quit);
                if (!done) loop.exec();
                if (!drainSignIn(provider, cancelled, done, threads) || !done) {
                    return {QStringLiteral("test_timeout"), QStringLiteral("Dropbox signIn timed out"), {}};
                }
                return outErr;
            };

            // 1. Existing saved profile -> malformed token account_id normalized to unresolved -> grant preserved (0 revokes)!
            const Destination savedDest = makeDest(srv.baseUrl(), QStringLiteral("r6-mal-saved"));
            seedSession(store, srv, savedDest, QStringLiteral("test-dropbox-app-key"));
            srv.control({{"reset_counts", true}, {"force_missing_scope", true},
                         {"token_account_id_override_once", QStringLiteral("bad account id")}});
            const Error eSaved = runSignIn(savedDest);
            srv.control({{"force_missing_scope", false}});
            QCOMPARE(eSaved.code, QStringLiteral("dropbox_scope_missing"));
            QCOMPARE(eSaved.details["grantRevoked"].toBool(), false);
            QCOMPARE(eSaved.details["sharedGrantPreserved"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 0);

            // 2. Fresh unshared profile -> malformed token account_id normalized to unresolved -> grant revoked (1 revoke)!
            const Destination freshDest = makeDest(srv.baseUrl(), QStringLiteral("r6-mal-fresh"));
            {
                Credentials c;
                c.values.insert(appKeyKey(), QStringLiteral("test-dropbox-app-key"));
                store.save(freshDest.profileId, freshDest.credentialReference, std::move(c), [](Error) {});
            }
            srv.control({{"reset_counts", true}, {"force_missing_scope", true},
                         {"token_account_id_override_once", QStringLiteral("bad account id")}});
            const Error eFresh = runSignIn(freshDest);
            srv.control({{"force_missing_scope", false}});
            QCOMPARE(eFresh.code, QStringLiteral("dropbox_scope_missing"));
            QCOMPARE(eFresh.details["grantRevoked"].toBool(), true);
            QCOMPARE(srv.state()["counts"].toObject()["token_revoke"].toInt(), 1);
        }

        // --- R6-4 / R7-2: Removing custom App key override during refresh persistence preserves reason:"binding" across all 3 branches ---
        struct RefreshCase {
            const char* id;
            bool rotated;
            bool failUpdate;
        };
        for (const auto& tc : {RefreshCase{"r6-refresh-bind", false, false},
                               RefreshCase{"r6-refresh-bind-stale", true, false},
                               RefreshCase{"r6-refresh-bind-fail", true, true}}) {
            const QString pid = QString::fromLatin1(tc.id);
            const QJsonObject kcRef{{"mode", QStringLiteral("keychain")}, {"reference", QStringLiteral("putgd/dropbox/") + pid}};
            const Destination kcDest = makeDest(srv.baseUrl(), pid, QString(), true,
                                                QStringLiteral("dbid:AAH4f99T0taONIb-OurWxbNQ6ywGRopQngc"), kcRef);
            MockKeychainStore kcStore;
            seedSession(kcStore, srv, kcDest, QStringLiteral("test-dropbox-app-key"), /*expired=*/true);
            DropboxProvider kcProv(kcStore);
            kcProv.setBuiltInAppNamespaceForTests(appNamespaceHash(QStringLiteral("builtin-app-key-r6")));

            srv.control({{"reset_counts", true}, {"rotate_refresh", tc.rotated}, {"hold_refresh_barrier", true}});
            NameCheck nc;
            std::atomic_bool ncDone{false};
            std::thread workerThread([&] {
                kcProv.checkName(kcDest, QStringLiteral("r6-refresh-race.txt"), [&](NameCheck r) {
                    nc = r;
                    ncDone.store(true);
                });
            });
            struct BarrierAndThreadGuard {
                MockDropboxServer& srv;
                std::thread& t;
                ~BarrierAndThreadGuard() {
                    srv.control({{"release_refresh_barrier", true}, {"rotate_refresh", false}});
                    if (t.joinable()) t.join();
                }
            } cleanupGuard{srv, workerThread};

            // Wait deterministically until refresh is paused at the explicit server barrier, then clear appKey!
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(srv.state()["counts"].toObject()["token_refresh_started"].toInt() >= 1, 5000);
            const auto cur = kcStore.cached(kcDest.profileId, kcDest.credentialReference);
            QVERIFY(cur.has_value());
            Credentials cleared = *cur;
            cleared.values.remove(appKeyKey());
            kcStore.seed(kcDest.profileId, kcDest.credentialReference, std::move(cleared));
            if (tc.failUpdate) kcStore.failNextUpdate.store(true);

            // Release the barrier so refresh completes and applyUpdatedSession runs against the cleared override.
            srv.control({{"release_refresh_barrier", true}});
            PUTGD_TRY_VERIFY_WITH_TIMEOUT(ncDone.load(), 10000);
            workerThread.join();
            srv.control({{"rotate_refresh", false}});
            QCOMPARE(srv.state()["counts"].toObject()["token_refresh"].toInt(), 1);
            QCOMPARE(kcStore.updateCalls, tc.rotated ? 1 : 0);
            QVERIFY(!kcStore.failNextUpdate.load());
            QCOMPARE(nc.status, QStringLiteral("inconclusive"));
            QCOMPARE(nc.error.code, QStringLiteral("credential_setup_required"));
            QCOMPARE(nc.error.details["reason"].toString(), QStringLiteral("binding"));
            QCOMPARE(srv.state()["counts"].toObject()["get_metadata"].toInt(), 0);
        }
    }
};

QTEST_GUILESS_MAIN(DropboxIntegrationTest)
#include "test_dropbox_integration.moc"
