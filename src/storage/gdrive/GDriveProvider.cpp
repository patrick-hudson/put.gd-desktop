#include "GDriveProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QThread>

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

QJsonObject sessionToJson(const gdrive::OAuthSession& s) {
    return {{"refreshToken", s.refreshToken},
            {"accessToken", s.accessToken},
            {"expiresAt", double(s.expiresAt)},
            {"clientId", s.clientId},
            {"tokenUri", s.tokenUri},
            {"revokeUri", s.revokeUri},
            {"accountId", s.accountId},
            {"accountEmail", s.accountEmail},
            {"accountName", s.accountName},
            {"apiOrigin", s.apiOrigin}};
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
        "publication marker, version, and checksum still match. Google Drive has no atomic conditional delete, so a file "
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

void GDriveProvider::applyUpdatedSession(const QString& key, const Destination& destination, quint64 usedGeneration,
                                         const QString& oauthClientJson, const gdrive::OAuthSession& previous,
                                         const QJsonObject& updatedObj) {
    const auto parsed = sessionFromJson(updatedObj, &previous);
    if (!parsed) return;
    // Reject stale updates if credentials changed or were cleared while the worker ran.
    const auto nowCached = credentials_.cached(destination.profileId, destination.credentialReference);
    if (!nowCached || nowCached->generation != usedGeneration) return;

    const bool refreshRotated = parsed->refreshToken != previous.refreshToken;
    {
        std::lock_guard lock(cacheMutex_);
        liveSessions_.insert(key, LiveSession{usedGeneration, *parsed});
    }

    // Persist rotated refresh tokens durably (and session-mode refreshes immediately in memory)
    // without ever prompting for a locked keychain during an upload.
    const bool isSessionMode = destination.credentialReference["mode"].toString() == QLatin1String("session");
    if (!refreshRotated && !isSessionMode) return;

    Credentials merged;
    if (!oauthClientJson.isEmpty()) merged.values.insert(gdrive::oauthClientKey(), oauthClientJson);
    merged.values.insert(gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(*parsed));

    if (isSessionMode) {
        credentials_.setSession(destination.profileId, merged);
        const auto after = credentials_.cached(destination.profileId, destination.credentialReference);
        if (after) {
            std::lock_guard lock(cacheMutex_);
            liveSessions_.insert(key, LiveSession{after->generation, *parsed});
        }
        return;
    }

    // Keychain mode with rotated refresh token: marshal save to CredentialStore's owning thread.
    const auto profileId = destination.profileId;
    const auto reference = destination.credentialReference;
    auto persist = [this, key, profileId, reference, usedGeneration, merged, session = *parsed]() mutable {
        const auto current = credentials_.cached(profileId, reference);
        if (!current || current->generation != usedGeneration) return;
        credentials_.save(profileId, reference, std::move(merged), [this, key, profileId, reference, session](Error e) {
            if (e) return;
            const auto updated = credentials_.cached(profileId, reference);
            if (updated) {
                std::lock_guard lock(cacheMutex_);
                liveSessions_.insert(key, LiveSession{updated->generation, session});
            }
        });
    };
    if (QThread::currentThread() == credentials_.thread()) {
        persist();
    } else {
        QPointer<CredentialStore> guard(&credentials_);
        QMetaObject::invokeMethod(&credentials_, [guard, persist = std::move(persist)]() mutable {
            if (guard) persist();
        }, Qt::QueuedConnection);
    }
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

    const auto cached = credentials_.cached(destination.profileId, destination.credentialReference);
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
    const QString expectedAccount = destination.settings["accountId"].toString();
    if (!expectedAccount.isEmpty() && baseSession->accountId != expectedAccount) {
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

    const QString key = credentialKey(destination);
    gdrive::OAuthSession activeSession = *baseSession;
    {
        std::lock_guard lock(cacheMutex_);
        const auto it = liveSessions_.constFind(key);
        if (it != liveSessions_.cend() && it->generation == cached->generation &&
            it->session.accountId == activeSession.accountId && it->session.clientId == activeSession.clientId) {
            activeSession = it->session;
        }
    }

    // Serialize preemptive access-token refresh per credential identity so concurrent uploads share one refresh.
    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    if (activeSession.accessToken.isEmpty() || activeSession.expiresAt <= nowSec + 120) {
        auto refreshLock = refreshMutexFor(key);
        std::lock_guard guard(*refreshLock);
        {
            std::lock_guard lock(cacheMutex_);
            const auto it = liveSessions_.constFind(key);
            if (it != liveSessions_.cend() && it->generation == cached->generation &&
                it->session.accountId == activeSession.accountId && it->session.clientId == activeSession.clientId) {
                activeSession = it->session;
            }
        }
        if (activeSession.accessToken.isEmpty() || activeSession.expiresAt <= QDateTime::currentSecsSinceEpoch() + 120) {
            QJsonObject refreshParams;
            refreshParams["credentials"] = QJsonObject{
                {gdrive::oauthClientKey(), oauthClientJson},
                {gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(activeSession)}};
            Error refreshError;
            auto refreshResult = invokeWorker(QStringLiteral("refreshToken"), destination, std::move(refreshParams),
                                              refreshError, nullptr, cancellation, {}, {}, kill);
            if (refreshError) {
                error = refreshError;
                return {};
            }
            const auto updatedObj = refreshResult.take(QStringLiteral("updatedSession")).toObject();
            if (!updatedObj.isEmpty()) {
                applyUpdatedSession(key, destination, cached->generation, oauthClientJson, activeSession, updatedObj);
                if (const auto updated = sessionFromJson(updatedObj, &activeSession)) activeSession = *updated;
            }
        }
    }

    params["credentials"] = QJsonObject{
        {gdrive::oauthClientKey(), oauthClientJson},
        {gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(activeSession)}};
    auto result = invokeWorker(method, destination, std::move(params), error, uncertain, cancellation, progress, checkpoint, kill);
    const auto updatedObj = result.take(QStringLiteral("updatedSession")).toObject();
    if (!updatedObj.isEmpty()) {
        auto refreshLock = refreshMutexFor(key);
        std::lock_guard guard(*refreshLock);
        applyUpdatedSession(key, destination, cached->generation, oauthClientJson, activeSession, updatedObj);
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
    const auto r = call(QStringLiteral("upload"), request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate},
                         {"publicationId", request.publicationId}, {"condition", request.condition},
                         {"objectReference", request.objectReference}, {"resume", request.resume}},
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
    credentials_.unlock(receipt.destination.profileId, receipt.destination.credentialReference, std::move(reply));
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
                           std::function<bool(const Destination&)> current, SharedGrantCheck sharesGrant) {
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
                const auto refuse = [reply, revokeRemote, oauthClientJson, newSession, destination, sharesGrant](Error e) {
                    if (!newSession) { reply(e, {}); return; }
                    // Google revocation revokes the entire account+client grant; skip remote revoke if another
                    // saved destination uses the same grant.
                    if (sharesGrant && sharesGrant(destination.profileId, newSession->accountId, newSession->clientId)) {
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
        const auto proceed = [this, store, key, destination, localOnly, eraseAll, sharesGrant, revokeRemote, reply]() {
            const auto loaded = store->cached(destination.profileId, destination.credentialReference);
            const QString oauthClientJson = loaded ? loaded->values.value(gdrive::oauthClientKey()) : QString();
            const auto session = loaded ? gdrive::parseOAuthSessionJson(loaded->values.value(gdrive::oauthSessionKey())) : std::nullopt;

            const auto clearLocal = [this, store, key, destination, oauthClientJson, eraseAll, reply](QJsonObject out) {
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

            const bool shared = session && sharesGrant &&
                                sharesGrant(destination.profileId, session->accountId, session->clientId);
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
