#include "GDriveProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <future>
#include "putgd/strings/storage.h"

namespace putgd {
namespace {
Error signInRequiredError(QJsonObject details = {}) {
    const bool locked = details.value("reason").toString() == QLatin1String("unlock_required");
    if (!locked && !details.contains("reason")) details["reason"] = QStringLiteral("missing");
    return {QStringLiteral("credential_setup_required"),
            locked ? putgd::strings::storage::gdrive_provider::not_in_to_google_drive()
                   : putgd::strings::storage::gdrive_provider::not_signed_in(),
            std::move(details)};
}

Error clientRequiredError() {
    return {QStringLiteral("gdrive_client_required"),
            putgd::strings::storage::gdrive::add_a_google_oauth_desktop(),
            {}};
}

Error parseError(const QJsonObject& value) {
    return {value["code"].toString(QStringLiteral("gdrive_failed")),
            value["message"].toString(putgd::strings::storage::gdrive_provider::google_drive_request_failed()),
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

bool validateOAuthClientForSession(const QString& clientJson, const gdrive::OAuthSession& session,
                                   const QString& expectedOrigin, Error& err) {
    if (!clientJson.isEmpty()) {
        Error clientErr;
        const auto parsedClient = gdrive::parseOAuthClientJson(clientJson, gdrive::isLoopbackUrl(expectedOrigin), &clientErr);
        if (!parsedClient) {
            err = clientErr;
            return false;
        }
        if (parsedClient->clientId != session.clientId) {
            err = {QStringLiteral("credential_setup_required"),
                   putgd::strings::storage::gdrive_provider::the_oauth_client_changed_since(),
                   {{"reason", QStringLiteral("binding")}}};
            return false;
        }
        return true;
    }
    if (!gdrive::hasBuiltInOAuthClient()) {
        err = clientRequiredError();
        return false;
    }
    return true;
}
}

GDriveProvider::GDriveProvider(CredentialStore& credentials, gdrive::UploadPolicy policy)
    : credentials_(credentials), policy_(policy) {}

GDriveProvider::~GDriveProvider() { shutdown(); }

void GDriveProvider::shutdown() {
    stopping_ = true;
    pool_.shutdown();
    coord_->cv.notify_all();
}

QString GDriveProvider::sessionScope(const Destination& destination) {
    const auto material = QJsonDocument(QJsonObject{
        {"profile", destination.profileId},
        {"credentials", destination.credentialReference},
        {"apiUrl", gdrive::canonicalApiUrl(destination.settings)}}).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(material, QCryptographicHash::Sha256).toHex());
}

std::shared_ptr<void> GDriveProvider::openSession(const Destination& destination) {
    return pool_.openSession(sessionScope(destination));
}

Error GDriveProvider::detachProfileInDocument(QJsonObject& document, const QString& profileId,
                                              const QJsonObject& expectedReference, const QJsonValue& expectedApiUrl,
                                              const QJsonObject& newReference) {
    auto profiles = document["profiles"].toArray();
    bool found = false;
    for (int i = 0; i < profiles.size(); ++i) {
        auto p = profiles[i].toObject();
        if (p["id"].toString() != profileId || p["provider"].toString() != gdrive::providerId) continue;
        if (p["credentials"].toObject() != expectedReference ||
            (!expectedApiUrl.isUndefined() && p["settings"].toObject()["apiUrl"] != expectedApiUrl)) {
            return {QStringLiteral("config_conflict"),
                    putgd::strings::storage::common::destination_changed_signing_out_reload(), {}};
        }
        p["credentials"] = newReference;
        auto s = p["settings"].toObject();
        s["accountId"] = QString();
        s["accountName"] = QString();
        s["folderId"] = QString();
        s["folderName"] = QString();
        p["settings"] = s;
        profiles[i] = p;
        found = true;
        break;
    }
    if (!found) {
        return {QStringLiteral("profile_not_found"), putgd::strings::storage::common::destination_is_no_longer_saved(), {}};
    }
    document["profiles"] = profiles;
    return {};
}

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
    return {{"activeHelpers", active_.load()}, {"retainedHelpers", pool_.retainedWorkers()}, {"protocolVersion", 1}, {"builtInOAuthClient", gdrive::hasBuiltInOAuthClient()}};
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
    caps.encryptUnavailable = putgd::strings::storage::gdrive_provider::google_drive_share_links_open();
    caps.encryptSplit = false;
    caps.pageUnavailable = putgd::strings::storage::gdrive_provider::viewer_page_only();
    caps.deletionEffect = putgd::strings::storage::gdrive_provider::permanently_deletes_the_uploaded_file();
    return caps;
}

ProviderCapabilities GDriveProvider::receiptCapabilities(const StorageReceipt& receipt) const {
    auto caps = capabilities(receipt.destination);
    const auto ref = receipt.objectReference;
    if (ref["fileId"].toString().isEmpty() || receipt.concurrencyToken.isEmpty() || receipt.publicationId.isEmpty()) {
        caps.remove = false;
        caps.removeUnavailable = putgd::strings::storage::gdrive::upload_receipt_is_missing_the();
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

bool GDriveProvider::pendingMatchesSession(const PendingRotation& pending, const gdrive::OAuthSession& cachedSession) {
    return pending.supersededRefreshToken == cachedSession.refreshToken &&
           pending.rotatedSession.accountId == cachedSession.accountId &&
           pending.rotatedSession.clientId == cachedSession.clientId &&
           pending.rotatedSession.apiOrigin == cachedSession.apiOrigin;
}

void GDriveProvider::clearLiveSession(const QString& key, std::optional<quint64> expectedGen) {
    {
        std::lock_guard lock(cacheMutex_);
        if (!expectedGen) {
            liveSessions_.remove(key);
            pendingRotations_.remove(key);
        } else {
            if (const auto it = liveSessions_.find(key); it != liveSessions_.end() && it->generation == *expectedGen)
                liveSessions_.erase(it);
            if (const auto pit = pendingRotations_.find(key); pit != pendingRotations_.end() && pit->baseGeneration == *expectedGen)
                pendingRotations_.erase(pit);
        }
    }
    pool_.evict(key);
}

bool GDriveProvider::hasPendingRotation(const QString& key, const gdrive::OAuthSession& cachedSession) const {
    std::lock_guard lock(cacheMutex_);
    const auto it = pendingRotations_.constFind(key);
    return it != pendingRotations_.cend() && pendingMatchesSession(*it, cachedSession);
}

bool GDriveProvider::acquireRefreshSlot(const QString& key, Error& error) {
    const auto ready = [this, &key]() {
        if (stopping_.load()) return true;
        const auto it = coord_->map.constFind(key);
        if (it == coord_->map.cend()) return true;
        return it->signOutCount > 0 || !it->refreshInFlight;
    };
    std::unique_lock lock(coord_->mutex);
    if (QThread::currentThread() == credentials_.thread()) {
        // Never block CredentialStore's thread without pumping events, or an in-flight
        // keychain write queued by another thread cannot complete.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                error = {QStringLiteral("gdrive_token_refresh_failed"),
                         putgd::strings::storage::gdrive_provider::timed_out_waiting_another_google(), {}};
                return false;
            }
            lock.unlock();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(2);
            lock.lock();
        }
    } else {
        coord_->cv.wait(lock, ready);
    }
    if (stopping_.load()) {
        error = {QStringLiteral("operation_cancelled"),
                 putgd::strings::storage::common::put_gd_is_closing_so(), {}};
        return false;
    }
    auto& coord = coord_->map[key];
    if (coord.signOutCount > 0) {
        error = signInRequiredError();
        return false;
    }
    coord.refreshInFlight = true;
    return true;
}

void GDriveProvider::releaseRefreshSlot(const QString& key) {
    {
        std::lock_guard lock(coord_->mutex);
        auto it = coord_->map.find(key);
        if (it != coord_->map.end()) {
            it->refreshInFlight = false;
            if (it->signOutCount <= 0) coord_->map.erase(it);
        }
    }
    coord_->cv.notify_all();
}

bool GDriveProvider::hasRefreshInFlight(const QString& key) const {
    std::lock_guard lock(coord_->mutex);
    const auto it = coord_->map.constFind(key);
    return it != coord_->map.cend() && it->refreshInFlight;
}

bool GDriveProvider::isSigningOut(const QString& key) const {
    std::lock_guard lock(coord_->mutex);
    const auto it = coord_->map.constFind(key);
    return it != coord_->map.cend() && it->signOutCount > 0;
}

std::shared_ptr<void> GDriveProvider::enterSignOut(const QString& key) {
    auto table = coord_;
    {
        std::lock_guard lock(table->mutex);
        ++table->map[key].signOutCount;
    }
    table->cv.notify_all();
    pool_.evict(key);
    return std::shared_ptr<void>(nullptr, [table = std::move(table), key](void*) {
        {
            std::lock_guard lock(table->mutex);
            auto it = table->map.find(key);
            if (it != table->map.end()) {
                --it->signOutCount;
                if (it->signOutCount <= 0 && !it->refreshInFlight) table->map.erase(it);
            }
        }
        table->cv.notify_all();
    });
}

bool GDriveProvider::waitForRefreshToSettle(const QString& key, int timeoutMs) {
    const auto isClear = [this, &key]() {
        const auto it = coord_->map.constFind(key);
        return it == coord_->map.cend() || !it->refreshInFlight;
    };
    const auto wakeCondition = [this, &isClear]() { return stopping_.load() || isClear(); };
    std::unique_lock lock(coord_->mutex);
    if (QThread::currentThread() == credentials_.thread()) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (!wakeCondition() && std::chrono::steady_clock::now() < deadline) {
            lock.unlock();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(2);
            lock.lock();
        }
    } else {
        coord_->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), wakeCondition);
    }
    return !stopping_.load() && isClear();
}

bool GDriveProvider::applyUpdatedSession(const QString& key, const Destination& destination, quint64& generationInOut,
                                         QString& oauthClientJsonInOut, const gdrive::OAuthSession& previous,
                                         const gdrive::OAuthSession& updated, Error& error) {
    const bool refreshRotated = updated.refreshToken != previous.refreshToken;
    const bool isSessionMode = destination.credentialReference["mode"].toString() == QLatin1String("session");

    // In keychain mode without refresh-token rotation, only update in-memory liveSessions_
    // (never prompting a locked keychain during an upload), verifying the underlying session
    // identity is unchanged (rebasing onto a newer generation if a client-only save or unlock
    // ran concurrently without changing the session).
    if (!refreshRotated && !isSessionMode) {
        const auto nowCached = credentials_.cached(destination.profileId, destination.credentialReference);
        const auto nowBase = nowCached ? gdrive::parseOAuthSessionJson(nowCached->values.value(gdrive::oauthSessionKey())) : std::nullopt;
        const QString nowClient = nowCached ? nowCached->values.value(gdrive::oauthClientKey()) : QString();
        Error clientErr;
        if (!nowCached || !nowBase ||
            nowBase->refreshToken != previous.refreshToken ||
            nowBase->accountId != previous.accountId ||
            nowBase->clientId != previous.clientId ||
            nowBase->apiOrigin != previous.apiOrigin ||
            !validateOAuthClientForSession(nowClient, *nowBase, previous.apiOrigin, clientErr)) {
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
            return false;
        }
        generationInOut = nowCached->generation;
        oauthClientJsonInOut = nowClient;
        std::lock_guard lock(cacheMutex_);
        liveSessions_.insert(key, LiveSession{generationInOut, updated});
        return true;
    }

    // Session mode (always) and keychain mode when the refresh token rotated: atomically commit
    // through CredentialStore::updateIfGeneration so stale refreshes can never overwrite newer
    // sign-ins or restore signed-out sessions, while safely rebasing onto an unchanged session
    // identity if a concurrent client-only save or explicit unlock advanced the generation.
    constexpr int maxRebaseAttempts = 3;
    quint64 expectedGen = generationInOut;
    QString currentClientJson = oauthClientJsonInOut;

    for (int attempt = 0; attempt <= maxRebaseAttempts; ++attempt) {
        Credentials merged;
        if (!currentClientJson.isEmpty()) merged.values.insert(gdrive::oauthClientKey(), currentClientJson);
        merged.values.insert(gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(updated));

        Error saveErr;
        quint64 committedGen = 0;
        if (isSessionMode) {
            credentials_.updateIfGeneration(destination.profileId, destination.credentialReference, expectedGen,
                                            std::move(merged), [&saveErr, &committedGen](Error e, quint64 gen) {
                                                saveErr = std::move(e);
                                                committedGen = gen;
                                            });
        } else if (QThread::currentThread() == credentials_.thread()) {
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
                           putgd::strings::storage::gdrive_provider::timed_out_saving_rotated_google(), {}};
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
                                          putgd::strings::storage::common::credential_store_is_no_longer(), {}},
                                         0});
                        return;
                    }
                    guard->updateIfGeneration(profileId, reference, expectedGen, std::move(merged),
                                              [done](Error e, quint64 gen) { done->set_value({std::move(e), gen}); });
                },
                Qt::QueuedConnection);
            if (!queued) {
                saveErr = {QStringLiteral("credential_store_unavailable"),
                           putgd::strings::storage::gdrive_provider::couldnt_persist_rotated_google_drive(), {}};
            } else if (fut.wait_for(std::chrono::seconds(15)) == std::future_status::ready) {
                auto [e, gen] = fut.get();
                saveErr = std::move(e);
                committedGen = gen;
            } else {
                saveErr = {QStringLiteral("credential_store_unavailable"),
                           putgd::strings::storage::gdrive_provider::timed_out_saving_rotated_google(), {}};
            }
        }

        if (!saveErr) {
            // Confirm the exact committed generation and session are still current in CredentialStore
            // before adopting them: never associate a refreshed token with a newer replacement generation
            // or continue after credentials were erased.
            const auto after = credentials_.cached(destination.profileId, destination.credentialReference);
            if (committedGen == 0 || !after || after->generation != committedGen) {
                clearLiveSession(key, expectedGen);
                error = {QStringLiteral("credential_setup_required"),
                         putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
                return false;
            }
            const auto committedSession = gdrive::parseOAuthSessionJson(after->values.value(gdrive::oauthSessionKey()));
            if (!committedSession || committedSession->refreshToken != updated.refreshToken ||
                committedSession->accountId != updated.accountId || committedSession->clientId != updated.clientId) {
                clearLiveSession(key, expectedGen);
                error = {QStringLiteral("credential_setup_required"),
                         putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
                return false;
            }
            generationInOut = committedGen;
            oauthClientJsonInOut = currentClientJson;
            std::lock_guard lock(cacheMutex_);
            pendingRotations_.remove(key);
            liveSessions_.insert(key, LiveSession{committedGen, updated});
            return true;
        }

        if (saveErr.details["durableWriteCommitted"].toBool()) {
            clearLiveSession(key, expectedGen);
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
            return false;
        }

        if (saveErr.code == QLatin1String("credential_stale")) {
            // A concurrent client-only save or explicit unlock may have advanced the generation
            // while leaving the underlying OAuth session identity (superseded refreshToken, accountId,
            // clientId, apiOrigin) unchanged. Rebase onto that newer generation + client JSON so
            // neither the client update nor a rotated refresh token is lost.
            const auto latest = credentials_.cached(destination.profileId, destination.credentialReference);
            const auto latestBase = latest ? gdrive::parseOAuthSessionJson(latest->values.value(gdrive::oauthSessionKey())) : std::nullopt;
            const QString latestClient = latest ? latest->values.value(gdrive::oauthClientKey()) : QString();
            Error clientErr;
            const bool unchangedSession =
                latest && latest->generation != expectedGen && latestBase &&
                latestBase->refreshToken == previous.refreshToken &&
                latestBase->accountId == previous.accountId &&
                latestBase->clientId == previous.clientId &&
                latestBase->apiOrigin == previous.apiOrigin &&
                validateOAuthClientForSession(latestClient, *latestBase, previous.apiOrigin, clientErr);
            if (unchangedSession) {
                expectedGen = latest->generation;
                currentClientJson = latestClient;
                if (attempt < maxRebaseAttempts) continue;
                if (refreshRotated) {
                    std::lock_guard lock(cacheMutex_);
                    liveSessions_.remove(key);
                    pendingRotations_.insert(key, PendingRotation{latest->generation, previous.refreshToken, updated});
                }
                error = saveErr;
                return false;
            }
            clearLiveSession(key, expectedGen);
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
            return false;
        }

        if (refreshRotated) {
            // Keep the rotated refresh token in a pending-persistence slot scoped to the unchanged
            // session identity so the next retry (even after an explicit unlock or client-only save)
            // persists it instead of re-exchanging the superseded refresh token, while continuing to
            // block Drive mutations until durable persistence succeeds.
            const auto still = credentials_.cached(destination.profileId, destination.credentialReference);
            const auto stillBase = still ? gdrive::parseOAuthSessionJson(still->values.value(gdrive::oauthSessionKey())) : std::nullopt;
            const QString stillClient = still ? still->values.value(gdrive::oauthClientKey()) : QString();
            Error clientErr;
            if (still && stillBase &&
                stillBase->refreshToken == previous.refreshToken &&
                stillBase->accountId == previous.accountId &&
                stillBase->clientId == previous.clientId &&
                stillBase->apiOrigin == previous.apiOrigin &&
                validateOAuthClientForSession(stillClient, *stillBase, previous.apiOrigin, clientErr)) {
                std::lock_guard lock(cacheMutex_);
                liveSessions_.remove(key);
                pendingRotations_.insert(key, PendingRotation{still->generation, previous.refreshToken, updated});
                error = saveErr;
                return false;
            }
            clearLiveSession(key, expectedGen);
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
            return false;
        }
        error = saveErr;
        return false;
    }

    error = {QStringLiteral("credential_setup_required"),
             putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
    return false;
}

QJsonObject GDriveProvider::invokeWorker(const QString& method, const Destination& destination, QJsonObject params,
                                         Error& error, bool* uncertain, std::shared_ptr<std::atomic_bool> cancellation,
                                         std::function<void(const UploadProgress&)> progress,
                                         DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill,
                                         std::function<void(const QJsonObject&)> notice,
                                         const QString& scopeKey, const QString& workerIdentity,
                                         const QString& evictionKey, bool allowKeep) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) {
        error = {QStringLiteral("operation_cancelled"), putgd::strings::storage::common::put_gd_is_closing_so(), {}};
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
    const auto service = putgd::strings::storage::brand::google_drive();
    const auto unconfirmed = [&](worker::Unconfirmed how, const QString& upload) {
        return worker::unconfirmedMessage(how, service, method, mutation, worker::Place::Service, service, upload);
    };
    const worker::ExchangePolicy policy{
        QStringLiteral("gdrive"), service, service, QStringLiteral("gdrive_transport_unknown"),
        putgd::strings::storage::exchange::start_installation(service),
        unconfirmed(worker::Unconfirmed::Stalled, putgd::strings::storage::exchange::stalled_upload_in_service(service)),
        unconfirmed(worker::Unconfirmed::Exited, putgd::strings::storage::exchange::exited_upload_in_service(service)),
        {QStringLiteral("upload"), QStringLiteral("remove"), QStringLiteral("share"), QStringLiteral("testDestination")},
        mutation, true, method == "upload" ? strings::storage::recovery::check_before_resending() : QString{}};
    // Sign-in waits up to 20 minutes for the browser (3 * 7m + 1m = 22m silence budget).
    const qint64 perRequest = method == QLatin1String("signIn")
                                  ? 7LL * 60 * 1000
                                  : qMax(destination.settings["requestTimeoutMs"].toInt(600000),
                                         qMax(destination.settings["connectTimeoutMs"].toInt(10000), 30000));
    const auto final = pool_.exchange(workerPath(), method, std::move(params), perRequest, policy, stopping_, error,
                                      uncertain, scopeKey, workerIdentity, evictionKey, allowKeep,
                                      cancellation, progress, checkpoint, kill, {}, std::move(notice));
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
        error = {QStringLiteral("operation_cancelled"), putgd::strings::storage::common::put_gd_is_closing_so(), {}};
        return {};
    }
    if (auto e = gdrive::validateSettings(destination.settings)) { error = e; return {}; }

    QString expectedAccount = destination.settings["accountId"].toString();
    if (expectedAccount.isEmpty())
        expectedAccount = params["receipt"].toObject()["objectReference"].toObject()["accountId"].toString();
    if (expectedAccount.isEmpty())
        expectedAccount = params["objectReference"].toObject()["accountId"].toString();

    Destination lookupDest = destination;
    if (lookupDest.settings["accountId"].toString().isEmpty() && !expectedAccount.isEmpty())
        lookupDest.settings["accountId"] = expectedAccount;
    if (lookupDest.settings["folderId"].toString().isEmpty()) {
        QString fallbackFolder = params["receipt"].toObject()["objectReference"].toObject()["folderId"].toString();
        if (fallbackFolder.isEmpty()) fallbackFolder = params["objectReference"].toObject()["folderId"].toString();
        if (!fallbackFolder.isEmpty()) lookupDest.settings["folderId"] = fallbackFolder;
    }

    // Resolve through the saved profile's current credential binding (or validated replacement
    // for a re-added destination) when wired:
    // - After shared-reference sign-out detachment or profile removal with no replacement,
    //   historical operations and History receipts never touch a peer's preserved entry.
    // - If a removed destination was re-added for the same API URL, account and folder, or a
    //   detached profile signed back into the same account, History operations recover cleanly
    //   without mutating the stored receipt.
    Destination credDest = destination;
    if (currentReference_) {
        const auto live = currentReference_(lookupDest);
        if (!live) {
            error = signInRequiredError();
            return {};
        }
        credDest.profileId = live->profileId;
        credDest.credentialReference = live->credentialReference;
    }

    const auto verifyBindingCurrent = [&]() -> bool {
        if (!currentReference_) return true;
        const auto live = currentReference_(lookupDest);
        if (!live || live->profileId != credDest.profileId ||
            live->credentialReference != credDest.credentialReference) {
            error = signInRequiredError();
            return false;
        }
        return true;
    };

    const auto cached = credentials_.cached(credDest.profileId, credDest.credentialReference);
    if (!cached) { error = signInRequiredError(credentials_.notLoaded(credDest.profileId, credDest.credentialReference)); return {}; }
    QString activeClientJson = cached->values.value(gdrive::oauthClientKey());
    const auto baseSession = gdrive::parseOAuthSessionJson(cached->values.value(gdrive::oauthSessionKey()));
    if (!baseSession) { error = signInRequiredError(); return {}; }

    const QString expectedOrigin = gdrive::canonicalApiUrl(destination.settings);
    if (baseSession->apiOrigin != expectedOrigin) {
        error = {QStringLiteral("credential_setup_required"),
                 putgd::strings::storage::gdrive_provider::the_saved_google_drive_session(),
                 {{"reason", QStringLiteral("binding")}}};
        return {};
    }
    const bool referenceMigrated =
        credDest.profileId != destination.profileId ||
        credDest.credentialReference != destination.credentialReference;
    if ((referenceMigrated && expectedAccount.isEmpty()) ||
        (!expectedAccount.isEmpty() && baseSession->accountId != expectedAccount)) {
        error = {QStringLiteral("credential_setup_required"),
                 putgd::strings::storage::gdrive_provider::account_mismatch(),
                 {{"reason", QStringLiteral("binding")}}};
        return {};
    }

    if (!validateOAuthClientForSession(activeClientJson, *baseSession, expectedOrigin, error)) return {};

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

    // Centralized, per-credential serialized token refresh coordinated with sign-out,
    // used for preemptive expiry refresh, pending rotated-token persistence retries, and
    // reactive 401 authExpired retries from putgd-gdrive-worker.
    const auto ensureFreshToken = [&](bool forceRefresh, const QString& rejectedAccessToken) -> bool {
        if (!acquireRefreshSlot(key, error)) return false;
        struct RefreshSlotGuard {
            GDriveProvider* self;
            QString key;
            ~RefreshSlotGuard() { self->releaseRefreshSlot(key); }
        } slotGuard{this, key};

        if (!verifyBindingCurrent()) return false;

        const auto latestCached = credentials_.cached(credDest.profileId, credDest.credentialReference);
        if (!latestCached) {
            clearLiveSession(key);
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
                     putgd::strings::storage::gdrive_provider::google_drive_credentials_changed_refreshing(), {}};
            return false;
        }

        // Read and validate OAuth client JSON from this same latestCached generation,
        // preserving the fast path when unchanged.
        const QString latestClientJson = latestCached->values.value(gdrive::oauthClientKey());
        if (latestClientJson != activeClientJson) {
            if (!validateOAuthClientForSession(latestClientJson, *latestBase, expectedOrigin, error)) {
                clearLiveSession(key);
                return false;
            }
            activeClientJson = latestClientJson;
        }

        activeSession = *latestBase;

        // If a prior refresh rotated the refresh token on Google's side but failed keychain persistence
        // for this unchanged session identity (even if an explicit unlock or client-only save advanced
        // the cache generation meanwhile), retry persisting that rotated token rather than re-exchanging
        // the superseded refresh token.
        std::optional<gdrive::OAuthSession> pendingRotated;
        {
            std::lock_guard lock(cacheMutex_);
            const auto pit = pendingRotations_.find(key);
            if (pit != pendingRotations_.end()) {
                if (pendingMatchesSession(*pit, *latestBase)) {
                    pendingRotated = pit->rotatedSession;
                } else {
                    pendingRotations_.erase(pit);
                }
            }
        }
        if (pendingRotated) {
            if (!applyUpdatedSession(key, credDest, currentGen, activeClientJson, *latestBase, *pendingRotated, error)) {
                return false;
            }
            activeSession = *pendingRotated;
        } else {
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

        if (!verifyBindingCurrent()) return false;

        QJsonObject refreshParams;
        refreshParams["credentials"] = QJsonObject{
            {gdrive::oauthClientKey(), activeClientJson},
            {gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(activeSession)}};
        Error refreshError;
        auto refreshResult = invokeWorker(QStringLiteral("refreshToken"), destination, std::move(refreshParams),
                                          refreshError, nullptr, cancellation, {}, {}, kill);
        if (refreshError) {
            error = refreshError;
            return false;
        }
        const auto updatedObj = refreshResult.take(QStringLiteral("updatedSession")).toObject();
        const auto updatedSession = sessionFromJson(updatedObj, &activeSession);
        if (updatedObj.isEmpty() || !updatedSession) {
            error = {QStringLiteral("gdrive_token_refresh_failed"),
                     putgd::strings::storage::gdrive_provider::google_didnt_a_refreshed_access(), {}};
            return false;
        }
        if (!applyUpdatedSession(key, credDest, currentGen, activeClientJson, activeSession, *updatedSession, error)) {
            return false;
        }
        activeSession = *updatedSession;
        return true;
    };

    const qint64 nowSec = QDateTime::currentSecsSinceEpoch();
    if (activeSession.accessToken.isEmpty() || activeSession.expiresAt <= nowSec + 120 ||
        hasPendingRotation(key, *baseSession)) {
        if (!ensureFreshToken(false, {})) return {};
    }

    auto runWithSession = [&](const QJsonObject& baseParams, DurableCheckpoint activeCheckpoint) -> QJsonObject {
        if (!verifyBindingCurrent()) return {};
        if (isSigningOut(key)) {
            error = signInRequiredError();
            return {};
        }
        QJsonObject reqParams = baseParams;
        reqParams["credentials"] = QJsonObject{
            {gdrive::oauthClientKey(), activeClientJson},
            {gdrive::oauthSessionKey(), gdrive::serializeOAuthSession(activeSession)}};
        const auto scopeKey = sessionScope(destination);
        const auto identityMaterial = QJsonDocument(QJsonObject{
            {"profile", credDest.profileId},
            {"credentials", credDest.credentialReference},
            {"apiOrigin", expectedOrigin},
            {"accountId", activeSession.accountId},
            {"clientId", activeSession.clientId}}).toJson(QJsonDocument::Compact);
        const auto workerIdentity = QString::fromLatin1(QCryptographicHash::hash(identityMaterial, QCryptographicHash::Sha256).toHex());
        const bool allowKeep = !QStringList{QStringLiteral("signIn"), QStringLiteral("signOut"),
                                            QStringLiteral("refreshToken"), QStringLiteral("inspectAccount"),
                                            QStringLiteral("createFolder"), QStringLiteral("testDestination")}.contains(method);
        return invokeWorker(method, destination, std::move(reqParams), error, uncertain, cancellation, progress,
                            std::move(activeCheckpoint), kill, {}, scopeKey, workerIdentity, key, allowKeep);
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
                putgd::strings::storage::common::replace_unsupported(putgd::strings::storage::brand::google_drive()),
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
           e ? e : Error{QStringLiteral("gdrive_failed"), putgd::strings::storage::gdrive_provider::google_drive_upload_failed(), {}}});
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
    QString expectedAccount = receipt.destination.settings["accountId"].toString();
    if (expectedAccount.isEmpty()) expectedAccount = receipt.objectReference["accountId"].toString();
    Destination lookupDest = receipt.destination;
    if (lookupDest.settings["accountId"].toString().isEmpty() && !expectedAccount.isEmpty())
        lookupDest.settings["accountId"] = expectedAccount;
    if (lookupDest.settings["folderId"].toString().isEmpty() && !receipt.objectReference["folderId"].toString().isEmpty())
        lookupDest.settings["folderId"] = receipt.objectReference["folderId"];

    QString activeProfileId = receipt.destination.profileId;
    QJsonObject activeRef = receipt.destination.credentialReference;
    if (currentReference_) {
        const auto live = currentReference_(lookupDest);
        if (!live) {
            reply(signInRequiredError());
            return;
        }
        activeProfileId = live->profileId;
        activeRef = live->credentialReference;
    }
    const bool referenceMigrated =
        activeProfileId != receipt.destination.profileId ||
        activeRef != receipt.destination.credentialReference;
    const QString expectedOrigin = gdrive::canonicalApiUrl(receipt.destination.settings);
    credentials_.unlock(activeProfileId, activeRef, [this, lookupDest, activeProfileId, activeRef, referenceMigrated,
                                                     expectedOrigin, expectedAccount, reply = std::move(reply)](Error err) {
        if (err) {
            reply(std::move(err));
            return;
        }
        if (currentReference_) {
            const auto live = currentReference_(lookupDest);
            if (!live || live->profileId != activeProfileId || live->credentialReference != activeRef) {
                reply(signInRequiredError());
                return;
            }
        }
        const auto loaded = credentials_.cached(activeProfileId, activeRef);
        const auto session = loaded ? gdrive::parseOAuthSessionJson(loaded->values.value(gdrive::oauthSessionKey())) : std::nullopt;
        if (!session) {
            reply(signInRequiredError());
            return;
        }
        if (session->apiOrigin != expectedOrigin ||
            (referenceMigrated && expectedAccount.isEmpty()) ||
            (!expectedAccount.isEmpty() && session->accountId != expectedAccount)) {
            reply({QStringLiteral("credential_setup_required"),
                   putgd::strings::storage::gdrive_provider::account_or_endpoint_mismatch(),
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
                            e.message = putgd::strings::storage::common::two_sentences(e.message, putgd::strings::storage::gdrive_provider::revoke_new_failed());
                        reply(e, {});
                    });
                };

                if (error) {
                    if (newSession) { refuse(error); return; }
                    reply(error, {});
                    return;
                }
                if (!newSession) {
                    reply({QStringLiteral("gdrive_protocol"), putgd::strings::storage::gdrive_provider::google_drive_sign_in_returned(), {}}, {});
                    return;
                }
                if ((cancelled && cancelled->load()) || (current && !current(destination))) {
                    refuse(cancelled && cancelled->load()
                               ? Error{QStringLiteral("gdrive_signin_cancelled"), putgd::strings::storage::common::sign_in_cancelled(), {}}
                               : Error{QStringLiteral("config_conflict"), putgd::strings::storage::gdrive_provider::the_destination_changed_you_were(), {}});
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
                        pendingRotations_.remove(key);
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
                                result["revokeWarning"] = putgd::strings::storage::gdrive_provider::previous_account_revoke_failed();
                            reply({}, result);
                        });
                        return;
                    }
                    if (*unlockFailed)
                        result["revokeWarning"] = putgd::strings::storage::common::put_gd_couldnt_read_the();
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
        const auto proceed = [this, store, key, destination, localOnly, eraseAll, current, sharesGrant, sharesReference, detachReference, revokeRemote, background, reply]() {
            if (current && !current(destination)) {
                reply({QStringLiteral("config_conflict"),
                       putgd::strings::storage::common::destination_changed_signing_out_reload(), {}}, {});
                return;
            }
            const bool initialSharedRef = destination.credentialReference["mode"].toString() == QLatin1String("keychain") &&
                                          sharesReference && sharesReference(destination.profileId, destination.credentialReference);

            // Non-shared sign-out blocks new refreshes immediately and settles any in-flight token
            // rotation off CredentialStore's thread before reloading the session to revoke.
            // Shared-reference sign-out detaches only this profile and preserves the peer's live entry.
            std::shared_ptr<void> signOutScope = initialSharedRef ? std::shared_ptr<void>{} : enterSignOut(key);

            const auto continueAfterSettle = [this, store, key, destination, localOnly, eraseAll, current, sharesGrant, sharesReference, detachReference, revokeRemote, reply, signOutScope, initialSharedRef](bool settled) {
                if (!settled || (!initialSharedRef && hasRefreshInFlight(key))) {
                    reply(stopping_.load()
                              ? Error{QStringLiteral("operation_cancelled"),
                                      putgd::strings::storage::common::sign_out_interrupted(), {}}
                              : Error{QStringLiteral("gdrive_signout_busy"),
                                      putgd::strings::storage::gdrive_provider::a_google_drive_token_refresh(), {}},
                          {});
                    return;
                }
                if (current && !current(destination)) {
                    reply({QStringLiteral("config_conflict"),
                           putgd::strings::storage::common::destination_changed_signing_out_reload(), {}}, {});
                    return;
                }
                const auto loaded = store->cached(destination.profileId, destination.credentialReference);
                const QString oauthClientJson = loaded ? loaded->values.value(gdrive::oauthClientKey()) : QString();
                std::optional<gdrive::OAuthSession> session =
                    loaded ? gdrive::parseOAuthSessionJson(loaded->values.value(gdrive::oauthSessionKey())) : std::nullopt;
                // If an earlier rotation succeeded on Google's side but failed keychain persistence
                // for this unchanged session identity, select that active rotated refresh token to revoke.
                if (loaded && session) {
                    std::lock_guard lock(cacheMutex_);
                    const auto pit = pendingRotations_.constFind(key);
                    if (pit != pendingRotations_.cend() && pendingMatchesSession(*pit, *session)) {
                        session = pit->rotatedSession;
                    }
                }
                const bool sharedRef = destination.credentialReference["mode"].toString() == QLatin1String("keychain") &&
                                       sharesReference && sharesReference(destination.profileId, destination.credentialReference);

                const auto clearLocal = [this, store, key, destination, oauthClientJson, eraseAll, sharedRef, current, detachReference, reply, signOutScope](QJsonObject out) {
                    if (current && !current(destination)) {
                        reply({QStringLiteral("config_conflict"),
                               putgd::strings::storage::common::destination_changed_signing_out_reload(), {}}, {});
                        return;
                    }
                    if (sharedRef) {
                        // Another saved destination shares this exact keychain credential reference:
                        // preserve the shared keychain entry and live session for the other destination,
                        // and detach this destination onto its own unshared reference without any OAuth session.
                        if (!detachReference) {
                            reply({QStringLiteral("gdrive_signout_detach_failed"),
                                   putgd::strings::storage::gdrive_provider::couldnt_detach_google_drive_destination(), {}}, {});
                            return;
                        }
                        const QJsonObject detachedRef = eraseAll
                            ? QJsonObject{{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}
                            : QJsonObject{{"mode", QStringLiteral("keychain")},
                                          {"reference", QStringLiteral("putgd/gdrive/") + destination.profileId + QLatin1Char('-') +
                                                            QUuid::createUuid().toString(QUuid::WithoutBraces).left(8)}};
                        const auto completeDetach = [store, detachReference, destination, detachedRef, reply, signOutScope](QJsonObject resultOut, bool wroteDetachedEntry) {
                            const auto detachRes = detachReference(destination.profileId, destination.credentialReference, detachedRef);
                            if (detachRes.error) {
                                // Only clean up the newly written detached keychain entry when the config
                                // save was NOT committed to disk; if the file was written and only read-back
                                // failed, the on-disk profile now references detachedRef, so keep it intact.
                                if (wroteDetachedEntry && !detachRes.written) {
                                    store->erase(destination.profileId, detachedRef, [reply, err = detachRes.error, signOutScope](Error) {
                                        reply(err, {});
                                    });
                                    return;
                                }
                                auto err = detachRes.error;
                                if (detachRes.written) err.details["destinationWritten"] = true;
                                reply(err, {});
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
                                        [completeDetach, out, reply, signOutScope](Error e) mutable {
                                            if (e) { reply(e, {}); return; }
                                            completeDetach(std::move(out), true);
                                        });
                            return;
                        }
                        completeDetach(std::move(out), false);
                        return;
                    }
                    if (!eraseAll && !oauthClientJson.isEmpty()) {
                        // Keep the user's custom OAuth Desktop client JSON so signing back in is one click.
                        // Clear liveSessions_ immediately, but preserve pendingRotations_ until the client-only
                        // save commits (or remote revocation already invalidated the grant), so a definite
                        // pre-write keychain failure on local-only sign-out never discards a pending rotated token.
                        {
                            std::lock_guard lock(cacheMutex_);
                            liveSessions_.remove(key);
                            if (out["revoked"].toBool()) pendingRotations_.remove(key);
                        }
                        Credentials kept;
                        kept.values.insert(gdrive::oauthClientKey(), oauthClientJson);
                        store->save(destination.profileId, destination.credentialReference, std::move(kept),
                                    [this, key, reply, out, signOutScope](Error e) {
                                        if (!e || e.details["durableWriteCommitted"].toBool()) clearLiveSession(key);
                                        reply(e, e ? QJsonObject{} : out);
                                    });
                        return;
                    }
                    clearLiveSession(key);
                    store->erase(destination.profileId, destination.credentialReference,
                                 [reply, out, signOutScope](Error e) { reply(e, e ? QJsonObject{} : out); });
                };

                const bool shared = sharedRef || (session && sharesGrant &&
                                                  sharesGrant(destination.profileId, session->accountId, session->clientId));
                if (!session || localOnly || shared || session->apiOrigin != gdrive::canonicalApiUrl(destination.settings)) {
                    QJsonObject out{{"revoked", false}};
                    if (shared) out["sharedGrantPreserved"] = true;
                    clearLocal(out);
                    return;
                }
                revokeRemote(oauthClientJson, *session, [clearLocal, signOutScope](bool revoked, Error revokeErr) {
                    QJsonObject out{{"revoked", revoked}};
                    if (!revoked && revokeErr) out["revokeError"] = revokeErr.toJson();
                    clearLocal(out);
                });
            };

            if (!initialSharedRef && hasRefreshInFlight(key)) {
                const int settleTimeoutMs = qBound(1000, destination.settings["requestTimeoutMs"].toInt(20000), 30000);
                background([this, key, settleTimeoutMs](Error&) {
                    return QJsonObject{{"settled", waitForRefreshToSettle(key, settleTimeoutMs)}};
                }, [continueAfterSettle](Error, QJsonObject res) {
                    continueAfterSettle(res["settled"].toBool(false));
                });
                return;
            }
            continueAfterSettle(true);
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

    reply({QStringLiteral("setup_unsupported"), putgd::strings::storage::common::destination_has_no_such_setup(), {}}, {});
}
}
