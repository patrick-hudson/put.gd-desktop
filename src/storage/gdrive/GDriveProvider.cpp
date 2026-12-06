#include "GDriveProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <future>

namespace putgd {
namespace {
Error signInRequiredError() {
    return {QStringLiteral("credential_setup_required"),
            QStringLiteral("Not signed in to this Google Drive destination. Unlock saved credentials, or select Sign in with Google… in Destinations."),
            {}};
}

Error clientRequiredError() {
    return {QStringLiteral("gdrive_client_required"),
            QStringLiteral("Add a Google OAuth Desktop client JSON under Credentials first, then select Sign in with Google…"),
            {}};
}

Error parseError(const QJsonObject& value) {
    return {value["code"].toString(QStringLiteral("gdrive_failed")),
            value["message"].toString(QStringLiteral("Google Drive request failed.")),
            value["details"].toObject()};
}

// Errors the worker reports before any mutation can reach Drive.
bool definiteFailure(const QString& code) {
    static const QStringList codes{
        QStringLiteral("gdrive_settings_invalid"), QStringLiteral("gdrive_protocol"),
        QStringLiteral("gdrive_auth_failed"), QStringLiteral("gdrive_permission_denied"),
        QStringLiteral("gdrive_folder_unavailable"), QStringLiteral("gdrive_folder_required"),
        QStringLiteral("gdrive_name_invalid"), QStringLiteral("gdrive_quota_exceeded"),
        QStringLiteral("gdrive_rate_limited"), QStringLiteral("gdrive_client_required"),
        QStringLiteral("unsupported_capability"), QStringLiteral("credential_setup_required"),
        QStringLiteral("artifact_invalid"), QStringLiteral("artifact_changed")};
    return codes.contains(code);
}

std::optional<gdrive::OAuthSession> sessionFromJson(const QJsonObject& obj, const gdrive::OAuthSession* fallback = nullptr) {
    gdrive::OAuthSession out = fallback ? *fallback : gdrive::OAuthSession{};
    if (obj["refreshToken"].isString() && !obj["refreshToken"].toString().isEmpty())
        out.refreshToken = obj["refreshToken"].toString();
    if (obj["accessToken"].isString() && !obj["accessToken"].toString().isEmpty())
        out.accessToken = obj["accessToken"].toString();
    if (obj["expiresAt"].isDouble())
        out.expiresAt = qint64(obj["expiresAt"].toDouble(0));
    if (obj["clientId"].isString() && !obj["clientId"].toString().isEmpty())
        out.clientId = obj["clientId"].toString();
    if (obj["tokenUri"].isString() && !obj["tokenUri"].toString().isEmpty())
        out.tokenUri = obj["tokenUri"].toString();
    if (obj["revokeUri"].isString() && !obj["revokeUri"].toString().isEmpty())
        out.revokeUri = obj["revokeUri"].toString();
    if (obj["accountId"].isString() && !obj["accountId"].toString().isEmpty())
        out.accountId = obj["accountId"].toString();
    if (obj["accountEmail"].isString())
        out.accountEmail = obj["accountEmail"].toString();
    if (obj["accountName"].isString())
        out.accountName = obj["accountName"].toString();
    if (obj["apiOrigin"].isString() && !obj["apiOrigin"].toString().isEmpty())
        out.apiOrigin = obj["apiOrigin"].toString();
    if (out.refreshToken.isEmpty() || out.clientId.isEmpty() || out.tokenUri.isEmpty() ||
        out.accountId.isEmpty() || out.apiOrigin.isEmpty()) {
        return std::nullopt;
    }
    return out;
}
}

GDriveProvider::GDriveProvider(CredentialStore& credentials, gdrive::UploadPolicy policy)
    : credentials_(credentials), policy_(policy) {}

GDriveProvider::~GDriveProvider() { shutdown(); }

void GDriveProvider::shutdown() { stopping_ = true; }

QString GDriveProvider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_GDRIVE_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_GDRIVE_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_GDRIVE_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath(QStringLiteral("putgd-gdrive-worker"));
}

QString GDriveProvider::defaultPublicationMode(const Destination& destination) const {
    return destination.settings["shareByDefault"].toBool(true) ? QStringLiteral("share") : QStringLiteral("private");
}

QJsonObject GDriveProvider::diagnostics() const {
    return {{"activeHelpers", active_.load()}, {"protocolVersion", 1}, {"builtInOAuthClient", gdrive::hasBuiltInOAuthClient()}};
}

ProviderCapabilities GDriveProvider::capabilities(const Destination&) const {
    ProviderCapabilities caps;
    caps.conditionalCreate = true;
    caps.conditionalDelete = true;
    caps.stat = true;
    caps.remove = true;
    caps.urls = true;
    caps.sharing = true;
    caps.privateUploads = true;
    caps.maximumNameBytes = gdrive::maximumNameBytes;
    caps.maximumObjectBytes = gdrive::maximumObjectBytes;
    caps.encryptUnavailable = QStringLiteral("Google Drive share links open a viewer page instead of serving HTML files directly, so an encrypted page can't open there.");
    caps.encryptSplit = false;
    caps.pageUnavailable = QStringLiteral("Google Drive share links open a viewer page instead of serving HTML files directly, so an album can't open there.");
    caps.deletionEffect = QStringLiteral(
        "Permanently deletes the uploaded file from Google Drive (bypassing trash) after checking that its file ID, "
        "publication marker, content revision, and checksum still match. Google Drive has no atomic conditional delete, so a file "
        "replaced right after the check is still deleted. Its share link stops working.");
    return caps;
}

ProviderCapabilities GDriveProvider::receiptCapabilities(const StorageReceipt& receipt) const {
    auto caps = capabilities(receipt.destination);
    const auto ref = receipt.objectReference;
    if (ref["fileId"].toString().isEmpty() || receipt.concurrencyToken.isEmpty() || receipt.publicationId.isEmpty()) {
        caps.remove = false;
        caps.removeUnavailable = QStringLiteral("This upload receipt is missing the Google Drive file identity required for safe deletion.");
    }
    return caps;
}

QJsonObject GDriveProvider::diagnosticSettings(const QJsonObject& settings) const {
    return gdrive::diagnosticSettings(settings);
}

QString GDriveProvider::serializationKey(const Destination& destination, const QJsonObject& object, const QString& candidate) const {
    const auto account = object["accountId"].isString() && !object["accountId"].toString().isEmpty()
                             ? object["accountId"].toString()
                             : destination.settings["accountId"].toString();
    const auto folder = object["folderId"].isString() && !object["folderId"].toString().isEmpty()
                            ? object["folderId"].toString()
                            : destination.settings["folderId"].toString();
    const auto name = object["name"].isString() && !object["name"].toString().isEmpty()
                          ? object["name"].toString()
                          : candidate;
    return gdrive::canonicalApiUrl(destination.settings) + QLatin1Char('/') + account + QLatin1Char('/') + folder + QLatin1Char('/') + name;
}

Error GDriveProvider::validateSettings(const QJsonObject& settings) const {
    return gdrive::validateSettings(settings);
}

QString GDriveProvider::credentialKey(const Destination& destination) {
    const auto mode = destination.credentialReference["mode"].toString();
    const auto ref = destination.credentialReference["reference"].toString();
    if (mode == QLatin1String("keychain") && !ref.isEmpty()) return QStringLiteral("keychain:") + ref;
    return QStringLiteral("session:") + destination.profileId;
}

std::shared_ptr<std::mutex> GDriveProvider::refreshMutexFor(const QString& key) {
    std::lock_guard lock(cacheMutex_);
    auto it = refreshLocks_.find(key);
    if (it == refreshLocks_.end()) it = refreshLocks_.insert(key, std::make_shared<std::mutex>());
    return *it;
}

void GDriveProvider::clearLiveSession(const QString& key) {
    std::lock_guard lock(cacheMutex_);
    liveSessions_.remove(key);
}

bool GDriveProvider::applyUpdatedSession(const QString& key, const Destination& destination, quint64& generationInOut,
                                         const QString& oauthClientJson, const gdrive::OAuthSession& previous,
                                         const QJsonObject& updatedObj, Error& error) {
    const auto parsed = sessionFromJson(updatedObj, &previous);
    if (!parsed) return true;

    const bool refreshRotated = parsed->refreshToken != previous.refreshToken;
    const bool isSessionMode = destination.credentialReference["mode"].toString() == QLatin1String("session");

    // In keychain mode without refresh-token rotation, only update in-memory liveSessions_
    // (never prompting a locked keychain during an upload), verifying generation hasn't changed.
    if (!refreshRotated && !isSessionMode) {
        const auto nowCached = credentials_.cached(destination.profileId, destination.credentialReference);
        if (!nowCached || nowCached->generation != generationInOut) {
            error = {QStringLiteral("credential_setup_required"),
                     QStringLiteral("Google Drive credentials changed while refreshing the session."), {}};
            return false;
        }
        std::lock_guard lock(cacheMutex_);
        liveSessions_.insert(key, LiveSession{generationInOut, *parsed});
        return true;
    }

    // Session mode (always) and keychain mode when the refresh token rotated: atomically commit
    // through CredentialStore::updateIfGeneration so stale refreshes can never overwrite newer
    // sign-ins or restore signed-out sessions, and a rotated refresh token is persisted before
    // any subsequent Drive mutation runs.
    Credentials merged;
    if (!oauthClientJson.isEmpty()) merged.values.insert(gdrive::oauthClientKey(), oauthClientJson);
    merged.values.insert(gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(*parsed));

    Error saveErr;
    quint64 committedGen = 0;
    const quint64 expectedGen = generationInOut;
    if (isSessionMode) {
        // Session mode is purely synchronous under CredentialStore::mutex_.
        credentials_.updateIfGeneration(destination.profileId, destination.credentialReference, expectedGen,
                                        std::move(merged), [&saveErr, &committedGen](Error e, quint64 gen) {
                                            saveErr = std::move(e);
                                            committedGen = gen;
                                        });
    } else if (QThread::currentThread() == credentials_.thread()) {
        // Keychain mode completes asynchronously on CredentialStore's own thread: wait in a
        // local event loop with heap-owned state so the callback can never reference a dead frame.
        auto sharedErr = std::make_shared<Error>();
        auto sharedGen = std::make_shared<quint64>(0);
        auto completed = std::make_shared<bool>(false);
        auto loop = std::make_shared<QEventLoop>();
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, loop.get(), &QEventLoop::quit);
        timeout.start(15000);
        credentials_.updateIfGeneration(destination.profileId, destination.credentialReference, expectedGen,
                                        std::move(merged),
                                        [sharedErr, sharedGen, completed, loop](Error e, quint64 gen) {
                                            *sharedErr = std::move(e);
                                            *sharedGen = gen;
                                            *completed = true;
                                            if (loop->isRunning()) loop->quit();
                                        });
        if (!*completed) loop->exec();
        if (*completed) {
            saveErr = *sharedErr;
            committedGen = *sharedGen;
        } else {
            saveErr = {QStringLiteral("credential_store_unavailable"),
                       QStringLiteral("Timed out while saving rotated Google Drive credentials."), {}};
        }
    } else {
        auto done = std::make_shared<std::promise<std::pair<Error, quint64>>>();
        auto fut = done->get_future();
        QPointer<CredentialStore> guard(&credentials_);
        const auto profileId = destination.profileId;
        const auto reference = destination.credentialReference;
        const bool queued = QMetaObject::invokeMethod(
            &credentials_,
            [guard, profileId, reference, expectedGen, merged = std::move(merged), done]() mutable {
                if (!guard) {
                    done->set_value({{QStringLiteral("credential_store_unavailable"),
                                      QStringLiteral("Credential store is no longer available."), {}},
                                     0});
                    return;
                }
                guard->updateIfGeneration(profileId, reference, expectedGen, std::move(merged),
                                          [done](Error e, quint64 gen) { done->set_value({std::move(e), gen}); });
            },
            Qt::QueuedConnection);
        if (!queued) {
            saveErr = {QStringLiteral("credential_store_unavailable"),
                       QStringLiteral("Couldn't persist rotated Google Drive credentials."), {}};
        } else if (fut.wait_for(std::chrono::seconds(15)) == std::future_status::ready) {
            auto [e, gen] = fut.get();
            saveErr = std::move(e);
            committedGen = gen;
        } else {
            saveErr = {QStringLiteral("credential_store_unavailable"),
                       QStringLiteral("Timed out while saving rotated Google Drive credentials."), {}};
        }
    }

    if (saveErr) {
        if (saveErr.code == QLatin1String("credential_stale")) {
            clearLiveSession(key);
            error = {QStringLiteral("credential_setup_required"),
                     QStringLiteral("Google Drive credentials changed while refreshing the session."), {}};
        } else {
            error = saveErr;
        }
        return false;
    }

    // Confirm the exact committed generation and session are still current in CredentialStore
    // before adopting them: never associate a refreshed token with a newer replacement generation
    // or continue after credentials were erased.
    const auto after = credentials_.cached(destination.profileId, destination.credentialReference);
    if (committedGen == 0 || !after || after->generation != committedGen) {
        clearLiveSession(key);
        error = {QStringLiteral("credential_setup_required"),
                 QStringLiteral("Google Drive credentials changed while refreshing the session."), {}};
        return false;
    }
    const auto committedSession = gdrive::parseOAuthSessionJson(after->values.value(gdrive::oauthSessionKey()));
    if (!committedSession || committedSession->refreshToken != parsed->refreshToken ||
        committedSession->accountId != parsed->accountId || committedSession->clientId != parsed->clientId) {
        clearLiveSession(key);
        error = {QStringLiteral("credential_setup_required"),
                 QStringLiteral("Google Drive credentials changed while refreshing the session."), {}};
        return false;
    }
    generationInOut = committedGen;
    std::lock_guard lock(cacheMutex_);
    liveSessions_.insert(key, LiveSession{committedGen, *parsed});
    return true;
}

QJsonObject GDriveProvider::invokeWorker(const QString& method, const Destination& destination, QJsonObject params,
                                         Error& error, bool* uncertain, std::shared_ptr<std::atomic_bool> cancellation,
                                         std::function<void(const UploadProgress&)> progress,
                                         DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill,
                                         std::function<void(const QJsonObject&)> notice) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) {
        error = {QStringLiteral("operation_cancelled"), QStringLiteral("put.gd is closing, so the request didn't start."), {}};
        return {};
    }
    params["schemaVersion"] = 1;
    params["method"] = method;
    params["destination"] = destination.toJson();
    params["policy"] = QJsonObject{{"resumableThresholdBytes", double(policy_.resumableThresholdBytes)},
                                   {"chunkBytes", double(policy_.chunkBytes)}};
    ++active_;
    struct Release { std::atomic_int& count; ~Release() { --count; } } release{active_};
    const bool mutation = !QStringList{QStringLiteral("checkName"), QStringLiteral("stat"), QStringLiteral("reconcile"),
                                       QStringLiteral("inspectAccount"), QStringLiteral("signIn"),
                                       QStringLiteral("refreshToken")}.contains(method);
    const auto ending = worker::unconfirmedEnding(method, mutation, QStringLiteral("Google Drive"),
                                                  QStringLiteral(", so the file may already be in Google Drive. Select Retry upload to check before sending again."));
    const worker::ExchangePolicy policy{
        QStringLiteral("gdrive"), QStringLiteral("Google Drive"), QStringLiteral("Google Drive"), QStringLiteral("gdrive_transport_unknown"),
        QStringLiteral("Couldn't start the Google Drive helper. Reinstall put.gd."),
        QStringLiteral("The Google Drive helper stopped responding") + ending,
        QStringLiteral("The Google Drive helper exited without confirming the result") + ending,
        {QStringLiteral("upload"), QStringLiteral("remove"), QStringLiteral("share"), QStringLiteral("testDestination")},
        mutation, true};
    // Sign-in waits up to 20 minutes for the browser (3 * 7m + 1m = 22m silence budget).
    const qint64 perRequest = method == QLatin1String("signIn")
                                  ? 7LL * 60 * 1000
                                  : qMax(destination.settings["requestTimeoutMs"].toInt(600000),
                                         qMax(destination.settings["connectTimeoutMs"].toInt(10000), 30000));
    const auto final = worker::exchange(workerPath(), method, std::move(params), perRequest, policy, stopping_, error,
                                        uncertain, cancellation, progress, checkpoint, kill, {}, std::move(notice));
    if (error) return {};
    if (!final["ok"].toBool()) {
        error = parseError(final["error"].toObject());
        if (uncertain) *uncertain = final["uncertain"].toBool() && !definiteFailure(error.code);
        return final["result"].toObject();
    }
    if (uncertain) *uncertain = false;
    return final["result"].toObject();
}

QJsonObject GDriveProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error,
                                 bool* uncertain, std::shared_ptr<std::atomic_bool> cancellation,
                                 std::function<void(const UploadProgress&)> progress,
                                 DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) {
        error = {QStringLiteral("operation_cancelled"), QStringLiteral("put.gd is closing, so the request didn't start."), {}};
        return {};
    }
    if (auto e = gdrive::validateSettings(destination.settings)) { error = e; return {}; }

    // Resolve through the saved profile's current credential reference when wired:
    // - After shared-reference sign-out detachment or profile removal, historical operations and
    //   History receipts carrying the old shared reference never touch the peer's preserved entry.
    // - If the detached profile later signs back into the same Google account and API origin on
    //   its new reference, History operations recover cleanly through the current credentials.
    Destination credDest = destination;
    if (currentReference_) {
        const auto liveRef = currentReference_(destination.profileId);
        if (!liveRef) {
            error = signInRequiredError();
            return {};
        }
        credDest.credentialReference = *liveRef;
    }

    const auto cached = credentials_.cached(credDest.profileId, credDest.credentialReference);
    if (!cached) { error = signInRequiredError(); return {}; }
    const QString oauthClientJson = cached->values.value(gdrive::oauthClientKey());
    const auto baseSession = gdrive::parseOAuthSessionJson(cached->values.value(gdrive::oauthSessionKey()));
    if (!baseSession) { error = signInRequiredError(); return {}; }

    const QString expectedOrigin = gdrive::canonicalApiUrl(destination.settings);
    if (baseSession->apiOrigin != expectedOrigin) {
        error = {QStringLiteral("credential_setup_required"),
                 QStringLiteral("The saved Google Drive session belongs to a different API endpoint. Select Sign in again… to reconnect."),
                 {{"reason", QStringLiteral("binding")}}};
        return {};
    }
    QString expectedAccount = destination.settings["accountId"].toString();
    if (expectedAccount.isEmpty())
        expectedAccount = params["receipt"].toObject()["objectReference"].toObject()["accountId"].toString();
    if (expectedAccount.isEmpty())
        expectedAccount = params["objectReference"].toObject()["accountId"].toString();
    const bool referenceMigrated = credDest.credentialReference != destination.credentialReference;
    if ((referenceMigrated && expectedAccount.isEmpty()) ||
        (!expectedAccount.isEmpty() && baseSession->accountId != expectedAccount)) {
        error = {QStringLiteral("credential_setup_required"),
                 QStringLiteral("The saved Google Drive session belongs to a different Google account. Select Sign in again… to reconnect."),
                 {{"reason", QStringLiteral("binding")}}};
        return {};
    }
    if (!oauthClientJson.isEmpty()) {
        Error clientErr;
        const auto parsedClient = gdrive::parseOAuthClientJson(oauthClientJson, gdrive::isLoopbackUrl(expectedOrigin), &clientErr);
        if (!parsedClient) { error = clientErr; return {}; }
        if (parsedClient->clientId != baseSession->clientId) {
            error = {QStringLiteral("credential_setup_required"),
                     QStringLiteral("The OAuth client changed since you signed in. Select Sign in with Google… again."),
                     {{"reason", QStringLiteral("binding")}}};
            return {};
        }
    } else if (!gdrive::hasBuiltInOAuthClient()) {
        error = clientRequiredError();
        return {};
    }

    const QString key = credentialKey(credDest);
    quint64 currentGen = cached->generation;
    gdrive::OAuthSession activeSession = *baseSession;
    {
        std::lock_guard lock(cacheMutex_);
        const auto it = liveSessions_.constFind(key);
        if (it != liveSessions_.cend() && it->generation == currentGen &&
            it->session.accountId == activeSession.accountId && it->session.clientId == activeSession.clientId) {
            activeSession = it->session;
        }
    }

    // Centralized, per-credential serialized token refresh used for both preemptive expiry refresh
    // and reactive 401 authExpired retries from putgd-gdrive-worker.
    const auto ensureFreshToken = [&](bool forceRefresh, const QString& rejectedAccessToken) -> bool {
        auto refreshLock = refreshMutexFor(key);
        std::lock_guard guard(*refreshLock);
        const auto latestCached = credentials_.cached(credDest.profileId, credDest.credentialReference);
        if (!latestCached) {
            error = signInRequiredError();
            return false;
        }
        currentGen = latestCached->generation;
        const auto latestBase = gdrive::parseOAuthSessionJson(latestCached->values.value(gdrive::oauthSessionKey()));
        if (!latestBase) {
            clearLiveSession(key);
            error = signInRequiredError();
            return false;
        }
        if (latestBase->accountId != activeSession.accountId || latestBase->clientId != activeSession.clientId ||
            latestBase->apiOrigin != expectedOrigin) {
            clearLiveSession(key);
            error = {QStringLiteral("credential_setup_required"),
                     QStringLiteral("Google Drive credentials changed while refreshing the session."), {}};
            return false;
        }
        activeSession = *latestBase;
        {
            std::lock_guard lock(cacheMutex_);
            const auto it = liveSessions_.constFind(key);
            if (it != liveSessions_.cend() && it->generation == currentGen &&
                it->session.accountId == activeSession.accountId && it->session.clientId == activeSession.clientId) {
                activeSession = it->session;
            }
        }
        const bool alreadyRefreshedByPeer =
            !activeSession.accessToken.isEmpty() &&
            activeSession.expiresAt > QDateTime::currentSecsSinceEpoch() + 120 &&
            (!forceRefresh || activeSession.accessToken != rejectedAccessToken);
        if (alreadyRefreshedByPeer) return true;

        QJsonObject refreshParams;
        refreshParams["credentials"] = QJsonObject{
            {gdrive::oauthClientKey(), oauthClientJson},
            {gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(activeSession)}};
        Error refreshError;
        auto refreshResult = invokeWorker(QStringLiteral("refreshToken"), destination, std::move(refreshParams),
                                          refreshError, nullptr, cancellation, {}, {}, kill);
        if (refreshError) {
            error = refreshError;
            return false;
        }
        const auto updatedObj = refreshResult.take(QStringLiteral("updatedSession")).toObject();
        if (updatedObj.isEmpty()) {
            error = {QStringLiteral("gdrive_token_refresh_failed"),
                     QStringLiteral("Google didn't return a refreshed access token."), {}};
            return false;
        }
        if (!applyUpdatedSession(key, credDest, currentGen, oauthClientJson, activeSession, updatedObj, error)) {
            return false;
        }
        if (const auto updated = sessionFromJson(updatedObj, &activeSession)) activeSession = *updated;
        return true;
    };

    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    if (activeSession.accessToken.isEmpty() || activeSession.expiresAt <= nowSec + 120) {
        if (!ensureFreshToken(false, {})) return {};
    }

    auto runWithSession = [&](const QJsonObject& baseParams, DurableCheckpoint activeCheckpoint) {
        QJsonObject reqParams = baseParams;
        reqParams["credentials"] = QJsonObject{
            {gdrive::oauthClientKey(), oauthClientJson},
            {gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(activeSession)}};
        return invokeWorker(method, destination, std::move(reqParams), error, uncertain, cancellation, progress,
                            std::move(activeCheckpoint), kill);
    };

    bool checkpointed = false;
    DurableCheckpoint trackedCheckpoint;
    if (checkpoint) {
        trackedCheckpoint = [checkpoint, &checkpointed](const QJsonObject& journal, std::function<void(Error)> ack) {
            checkpointed = true;
            checkpoint(journal, std::move(ack));
        };
    }

    const QJsonObject savedParams = params;
    const QString firstAccessToken = activeSession.accessToken;
    auto result = runWithSession(savedParams, trackedCheckpoint);
    const bool authExpired = result.take(QStringLiteral("authExpired")).toBool();
    if (error && authExpired && !checkpointed &&
        !(cancellation && cancellation->load()) && !(kill && kill->load())) {
        const QJsonObject firstResult = result;
        const bool firstUncertain = (uncertain && *uncertain) ||
                                    firstResult["status"].toString() == QLatin1String("unknown");
        error = {};
        if (!ensureFreshToken(true, firstAccessToken)) {
            if (firstUncertain) {
                if (uncertain) *uncertain = true;
                return firstResult;
            }
            return {};
        }
        result = runWithSession(savedParams, checkpoint);
        result.remove(QStringLiteral("authExpired"));
    }
    return result;
}

void GDriveProvider::checkName(const Destination& destination, const QString& candidate, std::function<void(NameCheck)> reply,
                               std::shared_ptr<std::atomic_bool> cancellation) {
    Error e;
    const auto r = call(QStringLiteral("checkName"), destination, {{"candidate", candidate}}, e, nullptr, cancellation);
    reply({e ? QStringLiteral("inconclusive") : r["status"].toString(QStringLiteral("inconclusive")),
           r["objectReference"].toObject(), r["concurrencyToken"].toString(), e});
}

void GDriveProvider::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) {
    if (request.condition != QLatin1String("absent")) {
        reply({QStringLiteral("failed"), {},
               {QStringLiteral("unsupported_capability"),
                QStringLiteral("Google Drive uploads don't overwrite an existing file by name. Change When a name exists in Settings → Save & share to Add a unique suffix or Skip duplicate names."),
                {}}});
        return;
    }
    Error e;
    bool uncertain = false;
    QJsonObject uploadParams{{"artifact", request.artifact.toJson()},
                             {"candidate", request.candidate},
                             {"publicationId", request.publicationId},
                             {"condition", request.condition},
                             {"objectReference", request.objectReference},
                             {"resume", request.resume}};
    if (request.privateUpload.has_value()) uploadParams["privateUpload"] = *request.privateUpload;
    const auto r = call(QStringLiteral("upload"), request.destination, std::move(uploadParams),
                        e, &uncertain, request.cancellation, request.progress, request.checkpoint);
    const auto status = r["status"].toString();
    if (status == QLatin1String("uploaded") && !e) {
        reply({QStringLiteral("uploaded"), StorageReceipt::fromJson(r["receipt"].toObject()), {}});
        return;
    }
    if (status == QLatin1String("collision")) {
        reply({QStringLiteral("collision"), {}, e});
        return;
    }
    reply({uncertain || status == QLatin1String("unknown") ? QStringLiteral("unknown") : QStringLiteral("failed"), {},
           e ? e : Error{QStringLiteral("gdrive_failed"), QStringLiteral("Google Drive upload failed."), {}}});
}

void GDriveProvider::stat(const StorageReceipt& receipt, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("stat"), receipt.destination, {{"receipt", receipt.toJson()}}, e);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void GDriveProvider::statForRemoval(const StorageReceipt& receipt, std::shared_ptr<std::atomic_bool> kill,
                                    std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("stat"), receipt.destination, {{"receipt", receipt.toJson()}}, e, nullptr, {}, {}, {}, kill);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void GDriveProvider::reconcile(const UploadRequest& request, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("reconcile"), request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate},
                         {"publicationId", request.publicationId}, {"objectReference", request.objectReference}},
                        e, nullptr, request.cancellation);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void GDriveProvider::remove(const DeleteRequest& request, DurableCheckpoint checkpoint, std::function<void(DeleteResult)> reply) {
    Error e;
    bool uncertain = false;
    const auto r = call(QStringLiteral("remove"), request.receipt.destination,
                        {{"receipt", request.receipt.toJson()}, {"progress", request.progress}},
                        e, &uncertain, request.cancellation, {}, checkpoint, request.kill);
    auto status = r["status"].toString();
    if (status.isEmpty()) status = uncertain ? QStringLiteral("unknown") : QStringLiteral("failed");
    reply({status, r["progress"].toObject(), e});
}

void GDriveProvider::share(const ShareRequest& request, DurableCheckpoint checkpoint, std::function<void(ShareResult)> reply) {
    auto options = request.options;
    options["action"] = request.action;
    Error e;
    bool uncertain = false;
    auto last = std::make_shared<QJsonObject>(request.progress);
    const DurableCheckpoint kept = [checkpoint, last](const QJsonObject& journal, std::function<void(Error)> ack) {
        checkpoint(journal, [last, journal, ack](Error err) {
            if (!err) *last = journal;
            ack(err);
        });
    };
    const auto r = call(QStringLiteral("share"), request.receipt.destination,
                        {{"receipt", request.receipt.toJson()}, {"options", options}, {"progress", request.progress}},
                        e, &uncertain, request.cancellation, {}, kept);
    auto receipt = r.contains("receipt") ? StorageReceipt::fromJson(r["receipt"].toObject()) : request.receipt;
    const auto status = r["status"].toString(e ? (uncertain ? QStringLiteral("unknown") : QStringLiteral("failed")) : QStringLiteral("unknown"));
    if (status != QLatin1String("shared")) receipt.directUrl.clear();
    auto progress = r["progress"].toObject();
    if (progress.isEmpty()) progress = *last;
    const auto gone = r["forgetPermissionId"].toString();
    if (!gone.isEmpty() && progress["permissionId"].toString() == gone) progress.remove(QStringLiteral("permissionId"));
    else if (gone.isEmpty() && !progress.contains(QStringLiteral("permissionId")) && request.progress.contains(QStringLiteral("permissionId")))
        progress["permissionId"] = request.progress["permissionId"];
    reply({status, receipt, progress, e});
}

void GDriveProvider::abandonUpload(const Destination& destination, const QJsonObject& journal, std::function<void(Error)> reply) {
    if (!journal["uploadId"].isString() || journal["uploadId"].toString().isEmpty()) { reply({}); return; }
    Error e;
    call(QStringLiteral("abandon"), destination, {{"journal", journal}}, e);
    reply(e);
}

void GDriveProvider::unlockLinkCredentials(const StorageReceipt& receipt, std::function<void(Error)> reply) {
    QJsonObject activeRef = receipt.destination.credentialReference;
    if (currentReference_) {
        const auto liveRef = currentReference_(receipt.destination.profileId);
        if (!liveRef) {
            reply(signInRequiredError());
            return;
        }
        activeRef = *liveRef;
    }
    const bool referenceMigrated = activeRef != receipt.destination.credentialReference;
    const QString expectedOrigin = gdrive::canonicalApiUrl(receipt.destination.settings);
    QString expectedAccount = receipt.destination.settings["accountId"].toString();
    if (expectedAccount.isEmpty()) expectedAccount = receipt.objectReference["accountId"].toString();
    const QString profileId = receipt.destination.profileId;
    credentials_.unlock(profileId, activeRef, [this, profileId, activeRef, referenceMigrated, expectedOrigin, expectedAccount,
                                               reply = std::move(reply)](Error err) {
        if (err) {
            reply(std::move(err));
            return;
        }
        const auto loaded = credentials_.cached(profileId, activeRef);
        const auto session = loaded ? gdrive::parseOAuthSessionJson(loaded->values.value(gdrive::oauthSessionKey())) : std::nullopt;
        if (!session) {
            reply(signInRequiredError());
            return;
        }
        if (session->apiOrigin != expectedOrigin ||
            (referenceMigrated && expectedAccount.isEmpty()) ||
            (!expectedAccount.isEmpty() && session->accountId != expectedAccount)) {
            reply({QStringLiteral("credential_setup_required"),
                   QStringLiteral("The saved Google Drive session belongs to a different account or endpoint. Select Sign in again… to reconnect."),
                   {{"reason", QStringLiteral("binding")}}});
            return;
        }
        reply({});
    });
}

void GDriveProvider::testDestination(const Destination& destination, DurableCheckpoint checkpoint,
                                     std::function<void(QJsonObject, Error)> reply,
                                     std::shared_ptr<std::atomic_bool> cancellation) {
    Error e;
    const auto r = call(QStringLiteral("testDestination"), destination, {}, e, nullptr, std::move(cancellation), {}, checkpoint);
    reply(r, e);
}

void GDriveProvider::setup(const QString& kind, const Destination& destination, const QJsonObject& input,
                           const Background& background, std::function<void(Error, QJsonObject)> reply,
                           std::function<void(QJsonObject)> event, std::shared_ptr<std::atomic_bool> cancelled,
                           std::function<bool(const Destination&)> current, SharedGrantCheck sharesGrant,
                           SharedReferenceCheck sharesReference, DetachReference detachReference) {
    auto* store = &credentials_;
    const QString key = credentialKey(destination);
    const auto revokeRemote = [this, background, destination](const QString& oauthClientJson, const gdrive::OAuthSession& session,
                                                              std::function<void(bool, Error)> done) {
        background([this, destination, oauthClientJson, session](Error& error) {
            QJsonObject params;
            params["credentials"] = QJsonObject{
                {gdrive::oauthClientKey(), oauthClientJson},
                {gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(session)}};
            return invokeWorker(QStringLiteral("signOut"), destination, std::move(params), error);
        }, [done = std::move(done)](Error error, QJsonObject result) {
            done(!error && result["revoked"].toBool(), error);
        });
    };

    if (kind == QLatin1String("connectAccount")) {
        auto unlockFailed = std::make_shared<bool>(false);
        const auto start = [this, store, key, destination, background, reply, event, cancelled, current, sharesGrant, revokeRemote, unlockFailed]() {
            if (auto e = gdrive::validateSettings(destination.settings)) { reply(e, {}); return; }
            const auto existing = store->cached(destination.profileId, destination.credentialReference);
            const QString oauthClientJson = existing ? existing->values.value(gdrive::oauthClientKey()) : QString();
            if (oauthClientJson.isEmpty() && !gdrive::hasBuiltInOAuthClient()) {
                reply(clientRequiredError(), {});
                return;
            }
            if (!oauthClientJson.isEmpty()) {
                Error clientErr;
                if (!gdrive::parseOAuthClientJson(oauthClientJson, gdrive::isLoopbackUrl(destination.settings["apiUrl"].toString()), &clientErr)) {
                    reply(clientErr, {});
                    return;
                }
            }
            const auto previousSession = existing ? gdrive::parseOAuthSessionJson(existing->values.value(gdrive::oauthSessionKey())) : std::nullopt;
            background([this, destination, oauthClientJson, event, cancelled](Error& error) {
                QJsonObject params;
                params["credentials"] = QJsonObject{{gdrive::oauthClientKey(), oauthClientJson}};
                return invokeWorker(QStringLiteral("signIn"), destination, std::move(params), error, nullptr, cancelled,
                                    {}, {}, {}, [event, settings = destination.settings](const QJsonObject& value) {
                    const QUrl url(value["url"].toString(), QUrl::StrictMode);
                    if (event && value.size() == 2 && gdrive::authUrlAllowed(url, settings))
                        event({{"event", QStringLiteral("signIn")}, {"url", url.toString(QUrl::FullyEncoded)}});
                });
            }, [this, store, key, destination, oauthClientJson, previousSession, reply, cancelled, current, sharesGrant, revokeRemote, unlockFailed](Error error, QJsonObject result) mutable {
                const auto sessionObj = result.take(QStringLiteral("session")).toObject();
                const auto newSession = sessionFromJson(sessionObj);
                const auto refuse = [reply, revokeRemote, oauthClientJson, previousSession, newSession, destination, sharesGrant](Error e) {
                    if (!newSession) { reply(e, {}); return; }
                    // Google revocation revokes the entire account+client grant; skip remote revoke if
                    // this profile's existing saved session or another saved destination uses the same grant.
                    const bool matchesSaved = previousSession &&
                                              previousSession->accountId == newSession->accountId &&
                                              previousSession->clientId == newSession->clientId &&
                                              previousSession->apiOrigin == newSession->apiOrigin;
                    if (matchesSaved || (sharesGrant && sharesGrant(destination.profileId, newSession->accountId, newSession->clientId))) {
                        e.details["grantRevoked"] = false;
                        e.details["sharedGrantPreserved"] = true;
                        reply(e, {});
                        return;
                    }
                    revokeRemote(oauthClientJson, *newSession, [reply, e](bool revoked, Error) mutable {
                        e.details["grantRevoked"] = revoked;
                        if (!revoked)
                            e.message += QStringLiteral(" put.gd couldn't revoke the Google access grant it just received. You can remove it in your Google Account under Security → Third-party apps & services.");
                        reply(e, {});
                    });
                };

                if (error) {
                    if (newSession) { refuse(error); return; }
                    reply(error, {});
                    return;
                }
                if (!newSession) {
                    reply({QStringLiteral("gdrive_protocol"), QStringLiteral("Google Drive sign-in returned an incomplete session."), {}}, {});
                    return;
                }
                if ((cancelled && cancelled->load()) || (current && !current(destination))) {
                    refuse(cancelled && cancelled->load()
                               ? Error{QStringLiteral("gdrive_signin_cancelled"), QStringLiteral("Sign-in cancelled."), {}}
                               : Error{QStringLiteral("config_conflict"), QStringLiteral("The destination changed while you were signing in. Select Sign in with Google… to try again."), {}});
                    return;
                }

                Credentials merged;
                if (!oauthClientJson.isEmpty()) merged.values.insert(gdrive::oauthClientKey(), oauthClientJson);
                merged.values.insert(gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(*newSession));

                store->save(destination.profileId, destination.credentialReference, std::move(merged),
                            [this, store, key, destination, oauthClientJson, previousSession, newSession, result, reply, sharesGrant, revokeRemote, refuse, unlockFailed](Error saved) mutable {
                    if (saved) { refuse(saved); return; }
                    if (const auto updated = store->cached(destination.profileId, destination.credentialReference)) {
                        std::lock_guard lock(cacheMutex_);
                        liveSessions_.insert(key, LiveSession{updated->generation, *newSession});
                    }
                    // Only revoke a previous token when switching to a DIFFERENT Google account (and no other
                    // destination shares that grant): revoking the same account would revoke the new grant too.
                    if (previousSession &&
                        previousSession->accountId != newSession->accountId &&
                        previousSession->apiOrigin == newSession->apiOrigin &&
                        !(sharesGrant && sharesGrant(destination.profileId, previousSession->accountId, previousSession->clientId))) {
                        revokeRemote(oauthClientJson, *previousSession, [result, reply](bool revoked, Error) mutable {
                            result["previousRevoked"] = revoked;
                            if (!revoked)
                                result["revokeWarning"] = QStringLiteral("put.gd couldn't revoke the previous Google account's access. You can remove it in that Google Account under Security → Third-party apps & services.");
                            reply({}, result);
                        });
                        return;
                    }
                    if (*unlockFailed)
                        result["revokeWarning"] = QStringLiteral("put.gd couldn't read the earlier saved session from the keychain before replacing it.");
                    reply({}, result);
                });
            });
        };

        if (!store->cached(destination.profileId, destination.credentialReference) &&
            destination.credentialReference["mode"].toString() == QLatin1String("keychain")) {
            store->unlock(destination.profileId, destination.credentialReference, [start, unlockFailed](Error e) {
                *unlockFailed = e && !e.details.value("missing").toBool();
                start();
            });
            return;
        }
        start();
        return;
    }

    if (kind == QLatin1String("signOut")) {
        const bool localOnly = input["localOnly"].toBool(false);
        const bool eraseAll = input["eraseAll"].toBool(false);
        const auto proceed = [this, store, key, destination, localOnly, eraseAll, sharesGrant, sharesReference, detachReference, revokeRemote, reply]() {
            const auto loaded = store->cached(destination.profileId, destination.credentialReference);
            const QString oauthClientJson = loaded ? loaded->values.value(gdrive::oauthClientKey()) : QString();
            const auto session = loaded ? gdrive::parseOAuthSessionJson(loaded->values.value(gdrive::oauthSessionKey())) : std::nullopt;
            const bool sharedRef = destination.credentialReference["mode"].toString() == QLatin1String("keychain") &&
                                   sharesReference && sharesReference(destination.profileId, destination.credentialReference);

            const auto clearLocal = [this, store, key, destination, oauthClientJson, eraseAll, sharedRef, detachReference, reply](QJsonObject out) {
                if (sharedRef) {
                    // Another saved destination shares this exact keychain credential reference:
                    // preserve the shared keychain entry and live session for the other destination,
                    // and detach this destination onto its own unshared reference without any OAuth session.
                    if (!detachReference) {
                        reply({QStringLiteral("gdrive_signout_detach_failed"),
                               QStringLiteral("Couldn't detach this Google Drive destination from its shared keychain reference."), {}}, {});
                        return;
                    }
                    const QJsonObject detachedRef = eraseAll
                        ? QJsonObject{{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}
                        : QJsonObject{{"mode", QStringLiteral("keychain")},
                                      {"reference", QStringLiteral("putgd/gdrive/") + destination.profileId + QLatin1Char('-') +
                                                        QUuid::createUuid().toString(QUuid::WithoutBraces).left(8)}};
                    const auto completeDetach = [detachReference, destination, detachedRef, reply](QJsonObject resultOut) {
                        if (auto detachErr = detachReference(destination.profileId, detachedRef)) {
                            reply(detachErr, {});
                            return;
                        }
                        resultOut["sharedCredentialPreserved"] = true;
                        resultOut["credentialReferenceDetached"] = true;
                        resultOut["credentialReference"] = detachedRef;
                        reply({}, resultOut);
                    };
                    if (!eraseAll && !oauthClientJson.isEmpty()) {
                        Credentials kept;
                        kept.values.insert(gdrive::oauthClientKey(), oauthClientJson);
                        store->save(destination.profileId, detachedRef, std::move(kept),
                                    [completeDetach, out, reply](Error e) mutable {
                                        if (e) { reply(e, {}); return; }
                                        completeDetach(std::move(out));
                                    });
                        return;
                    }
                    completeDetach(std::move(out));
                    return;
                }
                clearLiveSession(key);
                if (!eraseAll && !oauthClientJson.isEmpty()) {
                    // Keep the user's custom OAuth Desktop client JSON so signing back in is one click.
                    Credentials kept;
                    kept.values.insert(gdrive::oauthClientKey(), oauthClientJson);
                    store->save(destination.profileId, destination.credentialReference, std::move(kept),
                                [reply, out](Error e) { reply(e, e ? QJsonObject{} : out); });
                    return;
                }
                store->erase(destination.profileId, destination.credentialReference,
                             [reply, out](Error e) { reply(e, e ? QJsonObject{} : out); });
            };

            const bool shared = sharedRef || (session && sharesGrant &&
                                              sharesGrant(destination.profileId, session->accountId, session->clientId));
            if (!session || localOnly || shared || session->apiOrigin != gdrive::canonicalApiUrl(destination.settings)) {
                QJsonObject out{{"revoked", false}};
                if (shared) out["sharedGrantPreserved"] = true;
                clearLocal(out);
                return;
            }
            revokeRemote(oauthClientJson, *session, [clearLocal](bool revoked, Error revokeErr) {
                QJsonObject out{{"revoked", revoked}};
                if (!revoked && revokeErr) out["revokeError"] = revokeErr.toJson();
                clearLocal(out);
            });
        };

        if (!store->cached(destination.profileId, destination.credentialReference) &&
            destination.credentialReference["mode"].toString() == QLatin1String("keychain")) {
            store->unlock(destination.profileId, destination.credentialReference, [proceed](Error) { proceed(); });
            return;
        }
        proceed();
        return;
    }

    if (kind == QLatin1String("inspectAccount")) {
        background([this, destination, cancelled](Error& error) {
            return call(QStringLiteral("inspectAccount"), destination, {}, error, nullptr, cancelled);
        }, std::move(reply));
        return;
    }

    if (kind == QLatin1String("createFolder")) {
        background([this, destination, input, cancelled](Error& error) {
            return call(QStringLiteral("createFolder"), destination, input, error, nullptr, cancelled);
        }, std::move(reply));
        return;
    }

    reply({QStringLiteral("setup_unsupported"), QStringLiteral("This destination has no such setup step."), {}}, {});
}
}
