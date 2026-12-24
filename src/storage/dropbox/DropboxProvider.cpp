#include "DropboxProvider.h"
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
            locked ? putgd::strings::storage::dropbox_provider::not_in_to_dropbox_destination()
                   : putgd::strings::storage::dropbox_provider::not_signed_in(),
            std::move(details)};
}

Error clientRequiredError() {
    return {QStringLiteral("dropbox_client_required"),
            putgd::strings::storage::dropbox::add_a_dropbox_app_key(),
            {}};
}

Error parseError(const QJsonObject& value) {
    return {value["code"].toString(QStringLiteral("dropbox_failed")),
            value["message"].toString(putgd::strings::storage::dropbox_provider::dropbox_request_failed()),
            value["details"].toObject()};
}

// Errors the worker reports before any mutation can reach Dropbox.
bool definiteFailure(const QString& code) {
    static const QStringList codes{
        QStringLiteral("dropbox_settings_invalid"), QStringLiteral("dropbox_protocol"),
        QStringLiteral("dropbox_auth_failed"), QStringLiteral("dropbox_permission_denied"),
        QStringLiteral("dropbox_folder_unavailable"), QStringLiteral("dropbox_name_invalid"),
        QStringLiteral("dropbox_quota_exceeded"), QStringLiteral("dropbox_rate_limited"),
        QStringLiteral("dropbox_client_required"), QStringLiteral("dropbox_scope_missing"),
        QStringLiteral("unsupported_capability"), QStringLiteral("credential_setup_required"),
        QStringLiteral("artifact_invalid"), QStringLiteral("artifact_changed")};
    return codes.contains(code);
}

std::optional<dropbox::OAuthSession> sessionFromJson(const QJsonObject& obj, const dropbox::OAuthSession* fallback = nullptr,
                                                     bool allowPartial = false) {
    dropbox::OAuthSession out = fallback ? *fallback : dropbox::OAuthSession{};
    if (obj["refreshToken"].isString() && !obj["refreshToken"].toString().isEmpty())
        out.refreshToken = obj["refreshToken"].toString();
    if (obj["accessToken"].isString() && !obj["accessToken"].toString().isEmpty())
        out.accessToken = obj["accessToken"].toString();
    if (obj["expiresAt"].isDouble())
        out.expiresAt = qint64(obj["expiresAt"].toDouble(0));
    if (obj["appKey"].isString() && !obj["appKey"].toString().isEmpty())
        out.appKey = obj["appKey"].toString();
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
    const bool hasToken = allowPartial ? (!out.refreshToken.isEmpty() || !out.accessToken.isEmpty())
                                       : !out.refreshToken.isEmpty();
    if (!hasToken || !dropbox::validAppKey(out.appKey) || out.tokenUri.isEmpty() ||
        (!allowPartial && !dropbox::validAccountId(out.accountId)) ||
        (allowPartial && !out.accountId.isEmpty() && !dropbox::validAccountId(out.accountId)) ||
        out.apiOrigin.isEmpty()) {
        return std::nullopt;
    }
    return out;
}
}

bool DropboxProvider::validateAppKeyForSession(const QString& appKeyOverride, const dropbox::OAuthSession& session,
                                               Error& err) const {
    const QString trimmed = appKeyOverride.trimmed();
    if (!trimmed.isEmpty()) {
        if (!dropbox::validAppKey(trimmed)) {
            err = {QStringLiteral("credential_invalid"),
                   putgd::strings::storage::dropbox::enter_a_valid_dropbox_app(), {}};
            return false;
        }
        if (trimmed != session.appKey) {
            err = {QStringLiteral("credential_setup_required"),
                   putgd::strings::storage::dropbox::the_dropbox_app_key_changed(),
                   {{"reason", QStringLiteral("binding")}}};
            return false;
        }
        return true;
    }
    const QString builtInNs = builtInAppNamespaceOverride_.value_or(dropbox::builtInAppNamespace()).trimmed();
    if (builtInNs.isEmpty()) {
        err = clientRequiredError();
        return false;
    }
    const QString sessionNs = dropbox::appNamespaceHash(session.appKey);
    if (sessionNs.isEmpty() || sessionNs != builtInNs) {
        err = {QStringLiteral("credential_setup_required"),
               putgd::strings::storage::dropbox_provider::the_saved_dropbox_session_belongs(),
               {{"reason", QStringLiteral("binding")}}};
        return false;
    }
    return true;
}

DropboxProvider::DropboxProvider(CredentialStore& credentials, dropbox::UploadPolicy policy)
    : credentials_(credentials), policy_(policy) {}

DropboxProvider::~DropboxProvider() { shutdown(); }

void DropboxProvider::shutdown() {
    stopping_ = true;
    pool_.shutdown();
    coord_->cv.notify_all();
}

QString DropboxProvider::sessionScope(const Destination& destination) {
    const auto material = QJsonDocument(QJsonObject{
        {"profile", destination.profileId},
        {"credentials", destination.credentialReference},
        {"apiUrl", dropbox::canonicalApiUrl(destination.settings)}}).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(material, QCryptographicHash::Sha256).toHex());
}

std::shared_ptr<void> DropboxProvider::openSession(const Destination& destination) {
    return pool_.openSession(sessionScope(destination));
}

Error DropboxProvider::detachProfileInDocument(QJsonObject& document, const QString& profileId,
                                               const QJsonObject& expectedReference, const QJsonValue& expectedApiUrl,
                                               const QJsonObject& newReference) {
    auto profiles = document["profiles"].toArray();
    bool found = false;
    for (int i = 0; i < profiles.size(); ++i) {
        auto p = profiles[i].toObject();
        if (p["id"].toString() != profileId || p["provider"].toString() != dropbox::providerId) continue;
        if (p["credentials"].toObject() != expectedReference ||
            (!expectedApiUrl.isUndefined() && p["settings"].toObject()["apiUrl"] != expectedApiUrl)) {
            return {QStringLiteral("config_conflict"),
                    putgd::strings::storage::common::destination_changed_signing_out_reload(), {}};
        }
        p["credentials"] = newReference;
        auto s = p["settings"].toObject();
        s["accountId"] = QString();
        s["accountName"] = QString();
        s["folderPath"] = QString();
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

QString DropboxProvider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_DROPBOX_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_DROPBOX_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_DROPBOX_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath(QStringLiteral("putgd-dropbox-worker"));
}

QString DropboxProvider::defaultPublicationMode(const Destination& destination) const {
    return destination.settings["shareByDefault"].toBool(true) ? QStringLiteral("share") : QStringLiteral("private");
}

Error DropboxProvider::bindAcceptedDestination(Destination& destination) const {
    if (destination.providerId != dropbox::providerId) return {};
    const QString boundNs = destination.binding.value(QStringLiteral("appNamespace")).toString().trimmed();
    const QString boundAccount = destination.binding.value(QStringLiteral("accountId")).toString().trimmed();
    if (!boundNs.isEmpty() && dropbox::validAccountId(boundAccount)) return {};
    const auto cached = credentials_.cached(destination.profileId, destination.credentialReference);
    if (!cached) {
        auto details = credentials_.notLoaded(destination.profileId, destination.credentialReference);
        const bool locked = details.value("reason").toString() == QLatin1String("unlock_required");
        if (!locked && !details.contains("reason")) details["reason"] = QStringLiteral("missing");
        return {QStringLiteral("credential_setup_required"),
                locked ? putgd::strings::storage::dropbox_provider::unlock_saved_dropbox_credentials_sign()
                       : putgd::strings::storage::dropbox_provider::not_signed_in(),
                std::move(details)};
    }
    const auto session = dropbox::parseOAuthSessionJson(cached->values.value(dropbox::oauthSessionKey()));
    if (!session) {
        return {QStringLiteral("credential_setup_required"),
                putgd::strings::storage::dropbox_provider::the_saved_dropbox_session_is(),
                {{"reason", QStringLiteral("binding")}}};
    }
    const QString activeAppKey = cached->values.value(dropbox::appKeyKey()).trimmed();
    Error bindErr;
    if (!validateAppKeyForSession(activeAppKey, *session, bindErr)) {
        return {QStringLiteral("credential_setup_required"),
                bindErr.message.isEmpty()
                    ? putgd::strings::storage::dropbox_provider::the_saved_dropbox_app_key()
                    : bindErr.message,
                {{"reason", QStringLiteral("binding")}}};
    }
    const QString expectedOrigin = dropbox::canonicalApiUrl(destination.settings);
    if (session->apiOrigin != expectedOrigin) {
        return {QStringLiteral("credential_setup_required"),
                putgd::strings::storage::dropbox_provider::endpoint_mismatch(),
                {{"reason", QStringLiteral("binding")}}};
    }
    const QString expectedAccount = destination.settings.value(QStringLiteral("accountId")).toString().trimmed();
    if (!dropbox::validAccountId(session->accountId)) {
        return {QStringLiteral("credential_setup_required"),
                putgd::strings::storage::dropbox_provider::missing_account_identity(),
                {{"reason", QStringLiteral("binding")}}};
    }
    if (!expectedAccount.isEmpty() && session->accountId != expectedAccount) {
        return {QStringLiteral("credential_setup_required"),
                putgd::strings::storage::dropbox::account_mismatch(),
                {{"reason", QStringLiteral("binding")}}};
    }
    if (!boundAccount.isEmpty() && (!dropbox::validAccountId(boundAccount) || session->accountId != boundAccount)) {
        return {QStringLiteral("credential_setup_required"),
                putgd::strings::storage::dropbox::account_mismatch(),
                {{"reason", QStringLiteral("binding")}}};
    }
    const QString ns = dropbox::appNamespaceHash(session->appKey);
    if (ns.isEmpty()) {
        return {QStringLiteral("credential_setup_required"),
                putgd::strings::storage::dropbox_provider::missing_app_key(),
                {{"reason", QStringLiteral("binding")}}};
    }
    if (!boundNs.isEmpty() && ns != boundNs) {
        return {QStringLiteral("credential_setup_required"),
                putgd::strings::storage::dropbox::app_key_mismatch(),
                {{"reason", QStringLiteral("binding")}}};
    }
    destination.binding["appNamespace"] = ns;
    destination.binding["accountId"] = session->accountId;
    return {};
}

QJsonObject DropboxProvider::diagnostics() const {
    return {{"activeHelpers", active_.load()}, {"retainedHelpers", pool_.retainedWorkers()}, {"protocolVersion", 1}, {"builtInOAuthClient", dropbox::hasBuiltInOAuthClient()}};
}

ProviderCapabilities DropboxProvider::capabilities(const Destination&) const {
    ProviderCapabilities caps;
    caps.conditionalCreate = true;
    caps.conditionalDelete = true;
    caps.stat = true;
    caps.remove = true;
    caps.urls = true;
    caps.sharing = true;
    caps.privateUploads = true;
    // Dropbox add + strict_conflict only collides with a pre-existing foreign file, so OperationService
    // must treat confirmed collisions as foreign without invoking publication reconciliation.
    caps.settlesUploads = true;
    caps.maximumNameBytes = dropbox::maximumNameBytes;
    caps.maximumObjectBytes = dropbox::maximumObjectBytes;
    caps.encryptUnavailable = putgd::strings::storage::dropbox_provider::dropbox_share_links_open_a();
    caps.encryptSplit = false;
    caps.pageUnavailable = putgd::strings::storage::dropbox_provider::preview_page_only();
    caps.deletionEffect = putgd::strings::storage::dropbox_provider::deletes_the_uploaded_file_from();
    return caps;
}

ProviderCapabilities DropboxProvider::receiptCapabilities(const StorageReceipt& receipt) const {
    auto caps = capabilities(receipt.destination);
    const auto ref = receipt.objectReference;
    const QString fileId = ref["fileId"].toString().trimmed();
    const bool hasImmutableId = fileId.startsWith(QLatin1String("id:")) && fileId.size() > 3;
    if (!hasImmutableId || receipt.concurrencyToken.isEmpty() || ref["contentHash"].toString().isEmpty()) {
        caps.remove = false;
        caps.sharing = false;
        caps.removeUnavailable = putgd::strings::storage::dropbox_provider::upload_receipt_is_missing_the();
    }
    return caps;
}

QJsonObject DropboxProvider::diagnosticSettings(const QJsonObject& settings) const {
    return dropbox::diagnosticSettings(settings);
}

QString DropboxProvider::serializationKey(const Destination& destination, const QJsonObject& object, const QString& candidate) const {
    const auto account = object["accountId"].isString() && !object["accountId"].toString().isEmpty()
                             ? object["accountId"].toString()
                             : (!destination.binding["accountId"].toString().isEmpty()
                                    ? destination.binding["accountId"].toString()
                                    : destination.settings["accountId"].toString());
    const auto folder = object["folderPath"].isString()
                            ? object["folderPath"].toString().toLower()
                            : destination.settings["folderPath"].toString().toLower();
    const auto name = (object["name"].isString() && !object["name"].toString().isEmpty()
                           ? object["name"].toString()
                           : candidate)
                          .toLower();
    return dropbox::canonicalApiUrl(destination.settings) + QLatin1Char('/') + account + dropbox::joinDropboxPath(folder, name);
}

Error DropboxProvider::validateSettings(const QJsonObject& settings) const {
    return dropbox::validateSettings(settings);
}

QString DropboxProvider::credentialKey(const Destination& destination) {
    const auto mode = destination.credentialReference["mode"].toString();
    const auto ref = destination.credentialReference["reference"].toString();
    if (mode == QLatin1String("keychain") && !ref.isEmpty()) return QStringLiteral("keychain:") + ref;
    return QStringLiteral("session:") + destination.profileId;
}

bool DropboxProvider::pendingMatchesSession(const PendingRotation& pending, const dropbox::OAuthSession& cachedSession) {
    return pending.supersededRefreshToken == cachedSession.refreshToken &&
           pending.rotatedSession.accountId == cachedSession.accountId &&
           pending.rotatedSession.appKey == cachedSession.appKey &&
           pending.rotatedSession.apiOrigin == cachedSession.apiOrigin;
}

void DropboxProvider::clearLiveSession(const QString& key, std::optional<quint64> expectedGen) {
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

bool DropboxProvider::hasPendingRotation(const QString& key, const dropbox::OAuthSession& cachedSession) const {
    std::lock_guard lock(cacheMutex_);
    const auto it = pendingRotations_.constFind(key);
    return it != pendingRotations_.cend() && pendingMatchesSession(*it, cachedSession);
}

bool DropboxProvider::acquireRefreshSlot(const QString& key, Error& error) {
    const auto ready = [this, &key]() {
        if (stopping_.load()) return true;
        const auto it = coord_->map.constFind(key);
        if (it == coord_->map.cend()) return true;
        return it->signOutCount > 0 || !it->refreshInFlight;
    };
    std::unique_lock lock(coord_->mutex);
    if (QThread::currentThread() == credentials_.thread()) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                error = {QStringLiteral("dropbox_token_refresh_failed"),
                         putgd::strings::storage::dropbox_provider::timed_out_waiting_another_dropbox(), {}};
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

void DropboxProvider::releaseRefreshSlot(const QString& key) {
    {
        std::lock_guard lock(coord_->mutex);
        auto it = coord_->map.find(key);
        if (it != coord_->map.end()) {
            it->refreshInFlight = false;
            if (it->signOutCount <= 0 && it->admittedOps <= 0) coord_->map.erase(it);
        }
    }
    coord_->cv.notify_all();
}

void DropboxProvider::releaseAdmittedOp(const QString& key) {
    {
        std::lock_guard lock(coord_->mutex);
        auto it = coord_->map.find(key);
        if (it != coord_->map.end()) {
            if (it->admittedOps > 0) --it->admittedOps;
            if (it->signOutCount <= 0 && !it->refreshInFlight && it->admittedOps <= 0) coord_->map.erase(it);
        }
    }
    coord_->cv.notify_all();
}

bool DropboxProvider::hasRefreshInFlight(const QString& key) const {
    std::lock_guard lock(coord_->mutex);
    const auto it = coord_->map.constFind(key);
    return it != coord_->map.cend() && it->refreshInFlight;
}

bool DropboxProvider::hasActiveWork(const QString& key) const {
    std::lock_guard lock(coord_->mutex);
    const auto it = coord_->map.constFind(key);
    return it != coord_->map.cend() && (it->refreshInFlight || it->admittedOps > 0);
}

bool DropboxProvider::isSigningOut(const QString& key) const {
    std::lock_guard lock(coord_->mutex);
    const auto it = coord_->map.constFind(key);
    return it != coord_->map.cend() && it->signOutCount > 0;
}

std::shared_ptr<void> DropboxProvider::enterSignOut(const QString& key) {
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
                if (it->signOutCount <= 0 && !it->refreshInFlight && it->admittedOps <= 0) table->map.erase(it);
            }
        }
        table->cv.notify_all();
    });
}

bool DropboxProvider::waitForCoordToSettle(const QString& key, int timeoutMs) {
    const auto isClear = [this, &key]() {
        const auto it = coord_->map.constFind(key);
        return it == coord_->map.cend() || (!it->refreshInFlight && it->admittedOps <= 0);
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

bool DropboxProvider::applyUpdatedSession(const QString& key, const Destination& destination, quint64& generationInOut,
                                          QString& appKeyInOut, const dropbox::OAuthSession& previous,
                                          const dropbox::OAuthSession& updated, Error& error) {
    const bool refreshRotated = updated.refreshToken != previous.refreshToken;
    const bool isSessionMode = destination.credentialReference["mode"].toString() == QLatin1String("session");

    if (!refreshRotated && !isSessionMode) {
        const auto nowCached = credentials_.cached(destination.profileId, destination.credentialReference);
        const auto nowBase = nowCached ? dropbox::parseOAuthSessionJson(nowCached->values.value(dropbox::oauthSessionKey())) : std::nullopt;
        const QString nowAppKey = nowCached ? nowCached->values.value(dropbox::appKeyKey()).trimmed() : QString();
        Error clientErr;
        if (!nowCached || !nowBase ||
            nowBase->refreshToken != previous.refreshToken ||
            nowBase->accountId != previous.accountId ||
            nowBase->appKey != previous.appKey ||
            nowBase->apiOrigin != previous.apiOrigin) {
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
            return false;
        }
        if (!validateAppKeyForSession(nowAppKey, *nowBase, clientErr)) {
            error = clientErr;
            return false;
        }
        generationInOut = nowCached->generation;
        appKeyInOut = nowAppKey;
        std::lock_guard lock(cacheMutex_);
        liveSessions_.insert(key, LiveSession{generationInOut, updated});
        return true;
    }

    constexpr int maxRebaseAttempts = 3;
    quint64 expectedGen = generationInOut;
    QString currentAppKey = appKeyInOut;

    for (int attempt = 0; attempt <= maxRebaseAttempts; ++attempt) {
        Credentials merged;
        if (!currentAppKey.isEmpty()) merged.values.insert(dropbox::appKeyKey(), currentAppKey);
        merged.values.insert(dropbox::oauthSessionKey(), dropbox::serializeOAuthSession(updated));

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
                           putgd::strings::storage::dropbox_provider::timed_out_saving_rotated_dropbox(), {}};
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
                           putgd::strings::storage::dropbox_provider::couldnt_persist_rotated_dropbox_credentials(), {}};
            } else if (fut.wait_for(std::chrono::seconds(15)) == std::future_status::ready) {
                auto [e, gen] = fut.get();
                saveErr = std::move(e);
                committedGen = gen;
            } else {
                saveErr = {QStringLiteral("credential_store_unavailable"),
                           putgd::strings::storage::dropbox_provider::timed_out_saving_rotated_dropbox(), {}};
            }
        }

        if (!saveErr) {
            const auto after = credentials_.cached(destination.profileId, destination.credentialReference);
            if (committedGen == 0 || !after || after->generation != committedGen) {
                clearLiveSession(key, expectedGen);
                error = {QStringLiteral("credential_setup_required"),
                         putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
                return false;
            }
            const auto committedSession = dropbox::parseOAuthSessionJson(after->values.value(dropbox::oauthSessionKey()));
            if (!committedSession || committedSession->refreshToken != updated.refreshToken ||
                committedSession->accountId != updated.accountId || committedSession->appKey != updated.appKey) {
                clearLiveSession(key, expectedGen);
                error = {QStringLiteral("credential_setup_required"),
                         putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
                return false;
            }
            generationInOut = committedGen;
            appKeyInOut = currentAppKey;
            std::lock_guard lock(cacheMutex_);
            pendingRotations_.remove(key);
            liveSessions_.insert(key, LiveSession{committedGen, updated});
            return true;
        }

        if (saveErr.details["durableWriteCommitted"].toBool()) {
            clearLiveSession(key, expectedGen);
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
            return false;
        }

        if (saveErr.code == QLatin1String("credential_stale")) {
            const auto latest = credentials_.cached(destination.profileId, destination.credentialReference);
            const auto latestBase = latest ? dropbox::parseOAuthSessionJson(latest->values.value(dropbox::oauthSessionKey())) : std::nullopt;
            const QString latestAppKey = latest ? latest->values.value(dropbox::appKeyKey()).trimmed() : QString();
            Error clientErr;
            const bool sessionSame =
                latest && latest->generation != expectedGen && latestBase &&
                latestBase->refreshToken == previous.refreshToken &&
                latestBase->accountId == previous.accountId &&
                latestBase->appKey == previous.appKey &&
                latestBase->apiOrigin == previous.apiOrigin;
            const bool unchangedSession =
                sessionSame && validateAppKeyForSession(latestAppKey, *latestBase, clientErr);
            if (unchangedSession) {
                expectedGen = latest->generation;
                currentAppKey = latestAppKey;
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
            error = (sessionSame && clientErr)
                        ? clientErr
                        : Error{QStringLiteral("credential_setup_required"),
                                putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
            return false;
        }

        if (refreshRotated) {
            const auto still = credentials_.cached(destination.profileId, destination.credentialReference);
            const auto stillBase = still ? dropbox::parseOAuthSessionJson(still->values.value(dropbox::oauthSessionKey())) : std::nullopt;
            const QString stillAppKey = still ? still->values.value(dropbox::appKeyKey()).trimmed() : QString();
            Error clientErr;
            const bool sessionSame =
                still && stillBase &&
                stillBase->refreshToken == previous.refreshToken &&
                stillBase->accountId == previous.accountId &&
                stillBase->appKey == previous.appKey &&
                stillBase->apiOrigin == previous.apiOrigin;
            if (sessionSame && validateAppKeyForSession(stillAppKey, *stillBase, clientErr)) {
                std::lock_guard lock(cacheMutex_);
                liveSessions_.remove(key);
                pendingRotations_.insert(key, PendingRotation{still->generation, previous.refreshToken, updated});
                error = saveErr;
                return false;
            }
            clearLiveSession(key, expectedGen);
            error = (sessionSame && clientErr)
                        ? clientErr
                        : Error{QStringLiteral("credential_setup_required"),
                                putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
            return false;
        }
        error = saveErr;
        return false;
    }

    error = {QStringLiteral("credential_setup_required"),
             putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
    return false;
}

QJsonObject DropboxProvider::invokeWorker(const QString& method, const Destination& destination, QJsonObject params,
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
    const auto service = putgd::strings::storage::brand::dropbox();
    const auto unconfirmed = [&](worker::Unconfirmed how, const QString& upload) {
        return worker::unconfirmedMessage(how, service, method, mutation, worker::Place::Service, service, upload);
    };
    const worker::ExchangePolicy policy{
        QStringLiteral("dropbox"), service, service, QStringLiteral("dropbox_transport_unknown"),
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

QJsonObject DropboxProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error,
                                  bool* uncertain, std::shared_ptr<std::atomic_bool> cancellation,
                                  std::function<void(const UploadProgress&)> progress,
                                  DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) {
        error = {QStringLiteral("operation_cancelled"), putgd::strings::storage::common::put_gd_is_closing_so(), {}};
        return {};
    }
    if (auto e = dropbox::validateSettings(destination.settings)) { error = e; return {}; }

    const auto receiptObj = params["receipt"].toObject();
    QStringList expectedAccounts;
    const auto addAccount = [&expectedAccounts](const QString& raw) {
        const QString trimmed = raw.trimmed();
        if (!trimmed.isEmpty() && !expectedAccounts.contains(trimmed))
            expectedAccounts.append(trimmed);
    };
    addAccount(destination.settings["accountId"].toString());
    addAccount(destination.binding["accountId"].toString());
    addAccount(receiptObj["destination"].toObject()["binding"].toObject()["accountId"].toString());
    addAccount(receiptObj["objectReference"].toObject()["accountId"].toString());
    addAccount(params["objectReference"].toObject()["accountId"].toString());
    addAccount(params["resume"].toObject()["accountId"].toString());

    Destination lookupDest = destination;
    if (lookupDest.settings["accountId"].toString().isEmpty() && !expectedAccounts.isEmpty())
        lookupDest.settings["accountId"] = expectedAccounts.first();
    if (lookupDest.settings["folderPath"].toString().isEmpty()) {
        QString fallbackFolder = receiptObj["objectReference"].toObject()["folderPath"].toString();
        if (fallbackFolder.isEmpty()) fallbackFolder = params["objectReference"].toObject()["folderPath"].toString();
        if (!fallbackFolder.isEmpty()) lookupDest.settings["folderPath"] = fallbackFolder;
    }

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
    QString activeAppKey = cached->values.value(dropbox::appKeyKey()).trimmed();
    const auto baseSession = dropbox::parseOAuthSessionJson(cached->values.value(dropbox::oauthSessionKey()));
    if (!baseSession) { error = signInRequiredError(); return {}; }

    const QString expectedOrigin = dropbox::canonicalApiUrl(destination.settings);
    if (baseSession->apiOrigin != expectedOrigin) {
        error = {QStringLiteral("credential_setup_required"),
                 putgd::strings::storage::dropbox_provider::endpoint_mismatch(),
                 {{"reason", QStringLiteral("binding")}}};
        return {};
    }
    const bool referenceMigrated =
        credDest.profileId != destination.profileId ||
        credDest.credentialReference != destination.credentialReference;
    if (referenceMigrated && expectedAccounts.isEmpty()) {
        error = {QStringLiteral("credential_setup_required"),
                 putgd::strings::storage::dropbox::account_mismatch(),
                 {{"reason", QStringLiteral("binding")}}};
        return {};
    }
    for (const auto& expectedAccount : std::as_const(expectedAccounts)) {
        if (baseSession->accountId.isEmpty() || baseSession->accountId != expectedAccount) {
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::dropbox::account_mismatch(),
                     {{"reason", QStringLiteral("binding")}}};
            return {};
        }
    }

    QStringList expectedAppNamespaces;
    const auto addNs = [&expectedAppNamespaces](const QString& raw) {
        const QString trimmed = raw.trimmed();
        if (!trimmed.isEmpty() && !expectedAppNamespaces.contains(trimmed))
            expectedAppNamespaces.append(trimmed);
    };
    addNs(destination.binding["appNamespace"].toString());
    addNs(receiptObj["destination"].toObject()["binding"].toObject()["appNamespace"].toString());
    addNs(receiptObj["objectReference"].toObject()["appNamespace"].toString());
    addNs(params["objectReference"].toObject()["appNamespace"].toString());
    addNs(params["resume"].toObject()["appNamespace"].toString());

    const auto checkAppNamespace = [&](const dropbox::OAuthSession& session) -> bool {
        if (expectedAppNamespaces.isEmpty()) return true;
        const QString actual = dropbox::appNamespaceHash(session.appKey);
        for (const auto& expected : std::as_const(expectedAppNamespaces)) {
            if (actual.isEmpty() || actual != expected) {
                error = {QStringLiteral("credential_setup_required"),
                         putgd::strings::storage::dropbox::app_key_mismatch(),
                         {{"reason", QStringLiteral("binding")}}};
                return false;
            }
        }
        return true;
    };

    if (!validateAppKeyForSession(activeAppKey, *baseSession, error)) return {};
    if (!checkAppNamespace(*baseSession)) return {};

    const QString key = credentialKey(credDest);
    quint64 currentGen = cached->generation;
    dropbox::OAuthSession activeSession = *baseSession;
    {
        std::lock_guard lock(cacheMutex_);
        const auto it = liveSessions_.constFind(key);
        if (it != liveSessions_.cend() && it->generation == currentGen &&
            it->session.accountId == activeSession.accountId && it->session.appKey == activeSession.appKey) {
            activeSession = it->session;
        }
    }

    const auto ensureFreshToken = [&](bool forceRefresh, const QString& rejectedAccessToken) -> bool {
        if (!acquireRefreshSlot(key, error)) return false;
        struct RefreshSlotGuard {
            DropboxProvider* self;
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
        const auto latestBase = dropbox::parseOAuthSessionJson(latestCached->values.value(dropbox::oauthSessionKey()));
        if (!latestBase) {
            clearLiveSession(key);
            error = signInRequiredError();
            return false;
        }
        if (latestBase->accountId != activeSession.accountId || latestBase->appKey != activeSession.appKey ||
            latestBase->apiOrigin != expectedOrigin) {
            clearLiveSession(key);
            error = {QStringLiteral("credential_setup_required"),
                     putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_refreshing_the(), {}};
            return false;
        }

        const QString latestAppKey = latestCached->values.value(dropbox::appKeyKey()).trimmed();
        if (latestAppKey != activeAppKey) {
            if (!validateAppKeyForSession(latestAppKey, *latestBase, error)) {
                clearLiveSession(key);
                return false;
            }
            activeAppKey = latestAppKey;
        }

        activeSession = *latestBase;

        std::optional<dropbox::OAuthSession> pendingRotated;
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
            if (!applyUpdatedSession(key, credDest, currentGen, activeAppKey, *latestBase, *pendingRotated, error)) {
                return false;
            }
            activeSession = *pendingRotated;
        } else {
            std::lock_guard lock(cacheMutex_);
            const auto it = liveSessions_.constFind(key);
            if (it != liveSessions_.cend() && it->generation == currentGen &&
                it->session.accountId == activeSession.accountId && it->session.appKey == activeSession.appKey) {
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
            {dropbox::appKeyKey(), activeAppKey},
            {dropbox::oauthSessionKey(), dropbox::serializeOAuthSession(activeSession)}};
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
            error = {QStringLiteral("dropbox_token_refresh_failed"),
                     putgd::strings::storage::dropbox_provider::dropbox_didnt_a_refreshed_access(), {}};
            return false;
        }
        if (!applyUpdatedSession(key, credDest, currentGen, activeAppKey, activeSession, *updatedSession, error)) {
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
        if (beforeWorkerLaunchHook_) beforeWorkerLaunchHook_(method);
        if (!verifyBindingCurrent()) return {};
        struct AdmittedOpGuard {
            DropboxProvider* self = nullptr;
            QString key;
            AdmittedOpGuard() = default;
            AdmittedOpGuard(const AdmittedOpGuard&) = delete;
            AdmittedOpGuard& operator=(const AdmittedOpGuard&) = delete;
            ~AdmittedOpGuard() { if (self) self->releaseAdmittedOp(key); }
        } admittedGuard;
        {
            std::lock_guard lock(coord_->mutex);
            const auto cit = coord_->map.constFind(key);
            if (cit != coord_->map.cend() && cit->signOutCount > 0) {
                error = signInRequiredError();
                return {};
            }
            // Revalidate current cached credential generation and session under coord_->mutex
            // and atomically register this operation as admitted before releasing the lock.
            // Sign-out waits for admittedOps to settle, and any sign-out started first rejects
            // admission above, eliminating the TOCTOU window between admission and launch.
            const auto admitCached = credentials_.cached(credDest.profileId, credDest.credentialReference);
            const auto admitBase = admitCached
                ? dropbox::parseOAuthSessionJson(admitCached->values.value(dropbox::oauthSessionKey()))
                : std::nullopt;
            const QString admitAppKey = admitCached ? admitCached->values.value(dropbox::appKeyKey()).trimmed() : QString();
            if (!admitCached || !admitBase) {
                clearLiveSession(key);
                error = signInRequiredError();
                return {};
            }
            if (admitBase->accountId != activeSession.accountId ||
                admitBase->appKey != activeSession.appKey ||
                admitBase->apiOrigin != expectedOrigin) {
                clearLiveSession(key);
                error = {QStringLiteral("credential_setup_required"),
                         putgd::strings::storage::dropbox_provider::dropbox_credentials_changed_to_a(),
                         {{"reason", QStringLiteral("binding")}}};
                return {};
            }
            if (!validateAppKeyForSession(admitAppKey, *admitBase, error)) {
                clearLiveSession(key);
                return {};
            }
            if (!checkAppNamespace(*admitBase)) return {};
            if (admitCached->generation != currentGen) {
                if (admitBase->refreshToken != activeSession.refreshToken) {
                    clearLiveSession(key);
                    error = signInRequiredError();
                    return {};
                }
                currentGen = admitCached->generation;
                activeAppKey = admitAppKey;
            }
            ++coord_->map[key].admittedOps;
            admittedGuard.self = this;
            admittedGuard.key = key;
        }
        if (afterWorkerAdmissionHook_) afterWorkerAdmissionHook_(method);
        QJsonObject reqParams = baseParams;
        reqParams["credentials"] = QJsonObject{
            {dropbox::appKeyKey(), activeAppKey},
            {dropbox::oauthSessionKey(), dropbox::serializeOAuthSession(activeSession)}};
        const auto scopeKey = sessionScope(destination);
        const auto identityMaterial = QJsonDocument(QJsonObject{
            {"profile", credDest.profileId},
            {"credentials", credDest.credentialReference},
            {"apiOrigin", expectedOrigin},
            {"accountId", activeSession.accountId},
            {"appKey", activeSession.appKey}}).toJson(QJsonDocument::Compact);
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

void DropboxProvider::checkName(const Destination& destination, const QString& candidate, std::function<void(NameCheck)> reply,
                                std::shared_ptr<std::atomic_bool> cancellation) {
    Error e;
    const auto r = call(QStringLiteral("checkName"), destination, {{"candidate", candidate}}, e, nullptr, cancellation);
    reply({e ? QStringLiteral("inconclusive") : r["status"].toString(QStringLiteral("inconclusive")),
           r["objectReference"].toObject(), r["concurrencyToken"].toString(), e});
}

void DropboxProvider::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) {
    if (request.condition != QLatin1String("absent")) {
        reply({QStringLiteral("failed"), {},
               {QStringLiteral("unsupported_capability"),
                putgd::strings::storage::common::replace_unsupported(putgd::strings::storage::brand::dropbox()),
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
           e ? e : Error{QStringLiteral("dropbox_failed"), putgd::strings::storage::dropbox_provider::dropbox_upload_failed(), {}}});
}

void DropboxProvider::stat(const StorageReceipt& receipt, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("stat"), receipt.destination, {{"receipt", receipt.toJson()}}, e);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void DropboxProvider::statForRemoval(const StorageReceipt& receipt, std::shared_ptr<std::atomic_bool> kill,
                                     std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("stat"), receipt.destination, {{"receipt", receipt.toJson()}}, e, nullptr, {}, {}, {}, kill);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void DropboxProvider::reconcile(const UploadRequest& request, std::function<void(StatResult)> reply) {
    Error e;
    QJsonObject params{{"artifact", request.artifact.toJson()},
                       {"candidate", request.candidate},
                       {"publicationId", request.publicationId},
                       {"objectReference", request.objectReference}};
    if (!request.resume.isEmpty()) params["resume"] = request.resume;
    const auto r = call(QStringLiteral("reconcile"), request.destination, std::move(params),
                        e, nullptr, request.cancellation);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void DropboxProvider::remove(const DeleteRequest& request, DurableCheckpoint checkpoint, std::function<void(DeleteResult)> reply) {
    Error e;
    bool uncertain = false;
    const auto r = call(QStringLiteral("remove"), request.receipt.destination,
                        {{"receipt", request.receipt.toJson()}, {"progress", request.progress}},
                        e, &uncertain, request.cancellation, {}, checkpoint, request.kill);
    auto status = r["status"].toString();
    if (status.isEmpty()) status = uncertain ? QStringLiteral("unknown") : QStringLiteral("failed");
    reply({status, r["progress"].toObject(), e});
}

void DropboxProvider::share(const ShareRequest& request, DurableCheckpoint checkpoint, std::function<void(ShareResult)> reply) {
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
    const auto gone = r["forgetShareUrl"].toString();
    if (!gone.isEmpty() && progress["shareUrl"].toString() == gone) progress.remove(QStringLiteral("shareUrl"));
    else if (gone.isEmpty() && !progress.contains(QStringLiteral("shareUrl")) && request.progress.contains(QStringLiteral("shareUrl")))
        progress["shareUrl"] = request.progress["shareUrl"];
    reply({status, receipt, progress, e});
}

void DropboxProvider::abandonUpload(const Destination&, const QJsonObject&, std::function<void(Error)> reply) {
    // Dropbox uncommitted upload sessions expire automatically on Dropbox's servers without
    // creating any file; there is no remote abort endpoint.
    reply({});
}

void DropboxProvider::unlockLinkCredentials(const StorageReceipt& receipt, std::function<void(Error)> reply) {
    QString expectedAccount = receipt.destination.settings["accountId"].toString();
    if (expectedAccount.isEmpty()) expectedAccount = receipt.objectReference["accountId"].toString();
    Destination lookupDest = receipt.destination;
    if (lookupDest.settings["accountId"].toString().isEmpty() && !expectedAccount.isEmpty())
        lookupDest.settings["accountId"] = expectedAccount;
    if (lookupDest.settings["folderPath"].toString().isEmpty() && !receipt.objectReference["folderPath"].toString().isEmpty())
        lookupDest.settings["folderPath"] = receipt.objectReference["folderPath"];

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
    const QString expectedOrigin = dropbox::canonicalApiUrl(receipt.destination.settings);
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
        const auto session = loaded ? dropbox::parseOAuthSessionJson(loaded->values.value(dropbox::oauthSessionKey())) : std::nullopt;
        if (!session) {
            reply(signInRequiredError());
            return;
        }
        if (session->apiOrigin != expectedOrigin ||
            (referenceMigrated && expectedAccount.isEmpty()) ||
            (!expectedAccount.isEmpty() && session->accountId != expectedAccount)) {
            reply({QStringLiteral("credential_setup_required"),
                   putgd::strings::storage::dropbox_provider::account_or_endpoint_mismatch(),
                   {{"reason", QStringLiteral("binding")}}});
            return;
        }
        reply({});
    });
}

void DropboxProvider::testDestination(const Destination& destination, DurableCheckpoint checkpoint,
                                      std::function<void(QJsonObject, Error)> reply,
                                      std::shared_ptr<std::atomic_bool> cancellation) {
    Error e;
    const auto r = call(QStringLiteral("testDestination"), destination, {}, e, nullptr, std::move(cancellation), {}, checkpoint);
    reply(r, e);
}

void DropboxProvider::setup(const QString& kind, const Destination& destination, const QJsonObject& input,
                            const Background& background, std::function<void(Error, QJsonObject)> reply,
                            std::function<void(QJsonObject)> event, std::shared_ptr<std::atomic_bool> cancelled,
                            std::function<bool(const Destination&)> current, SharedGrantCheck sharesGrant,
                            SharedReferenceCheck sharesReference, DetachReference detachReference) {
    auto* store = &credentials_;
    const QString key = credentialKey(destination);
    const auto revokeRemote = [this, background, destination](const QString& appKey, const dropbox::OAuthSession& session,
                                                              std::function<void(bool, Error)> done) {
        background([this, destination, appKey, session](Error& error) {
            QJsonObject params;
            params["credentials"] = QJsonObject{
                {dropbox::appKeyKey(), appKey},
                {dropbox::oauthSessionKey(), dropbox::serializeOAuthSession(session)}};
            return invokeWorker(QStringLiteral("signOut"), destination, std::move(params), error);
        }, [done = std::move(done)](Error error, QJsonObject result) {
            done(!error && result["revoked"].toBool(), error);
        });
    };

    if (kind == QLatin1String("connectAccount")) {
        auto unlockFailed = std::make_shared<bool>(false);
        const auto start = [this, store, key, destination, background, reply, event, cancelled, current, sharesGrant, revokeRemote, unlockFailed]() {
            if (auto e = dropbox::validateSettings(destination.settings)) { reply(e, {}); return; }
            const auto existing = store->cached(destination.profileId, destination.credentialReference);
            const QString appKey = existing ? existing->values.value(dropbox::appKeyKey()).trimmed() : QString();
            if (appKey.isEmpty() && !dropbox::hasBuiltInOAuthClient()) {
                reply(clientRequiredError(), {});
                return;
            }
            if (!appKey.isEmpty() && !dropbox::validAppKey(appKey)) {
                reply({QStringLiteral("credential_invalid"),
                       putgd::strings::storage::dropbox::enter_a_valid_dropbox_app(), {}}, {});
                return;
            }
            const auto previousSession = existing ? dropbox::parseOAuthSessionJson(existing->values.value(dropbox::oauthSessionKey())) : std::nullopt;
            background([this, destination, appKey, event, cancelled](Error& error) {
                QJsonObject params;
                params["credentials"] = QJsonObject{{dropbox::appKeyKey(), appKey}};
                return invokeWorker(QStringLiteral("signIn"), destination, std::move(params), error, nullptr, cancelled,
                                    {}, {}, {}, [event, settings = destination.settings](const QJsonObject& value) {
                    const QUrl url(value["url"].toString(), QUrl::StrictMode);
                    if (event && value.size() == 2 && dropbox::authUrlAllowed(url, settings))
                        event({{"event", QStringLiteral("signIn")}, {"url", url.toString(QUrl::FullyEncoded)}});
                });
            }, [this, store, key, destination, appKey, previousSession, reply, cancelled, current, sharesGrant, revokeRemote, unlockFailed](Error error, QJsonObject result) mutable {
                const auto sessionObj = result.take(QStringLiteral("session")).toObject();
                const auto partialSessionObj = result.take(QStringLiteral("partialSession")).toObject();
                const auto newSession = sessionFromJson(sessionObj);
                const auto partialSession = newSession ? std::nullopt
                                                       : sessionFromJson(partialSessionObj, nullptr, /*allowPartial=*/true);
                const auto refuse = [reply, revokeRemote, previousSession, newSession, partialSession, destination, sharesGrant, unlockFailed](Error e) {
                    const auto candidate = newSession ? newSession : partialSession;
                    if (!candidate) { reply(e, {}); return; }
                    const bool unresolvedAccount = candidate->accountId.isEmpty();
                    const bool matchesSaved =
                        (previousSession &&
                         previousSession->appKey == candidate->appKey &&
                         previousSession->apiOrigin == candidate->apiOrigin &&
                         (unresolvedAccount || previousSession->accountId == candidate->accountId)) ||
                        *unlockFailed;
                    const bool shared =
                        sharesGrant && sharesGrant(destination.profileId, candidate->accountId, candidate->appKey);
                    if (matchesSaved || shared) {
                        e.details["grantRevoked"] = false;
                        e.details["sharedGrantPreserved"] = true;
                        reply(e, {});
                        return;
                    }
                    revokeRemote(candidate->appKey, *candidate, [reply, e](bool revoked, Error) mutable {
                        e.details["grantRevoked"] = revoked;
                        if (!revoked)
                            e.message = putgd::strings::storage::common::two_sentences(e.message, putgd::strings::storage::dropbox_provider::revoke_new_failed());
                        reply(e, {});
                    });
                };

                if (error) {
                    if (newSession || partialSession) { refuse(error); return; }
                    reply(error, {});
                    return;
                }
                if (!newSession) {
                    if (partialSession) {
                        refuse({QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_provider::dropbox_sign_in_returned_an(), {}});
                        return;
                    }
                    reply({QStringLiteral("dropbox_protocol"), putgd::strings::storage::dropbox_provider::dropbox_sign_in_returned_an(), {}}, {});
                    return;
                }
                if ((cancelled && cancelled->load()) || (current && !current(destination))) {
                    refuse(cancelled && cancelled->load()
                               ? Error{QStringLiteral("dropbox_signin_cancelled"), putgd::strings::storage::common::sign_in_cancelled(), {}}
                               : Error{QStringLiteral("config_conflict"), putgd::strings::storage::dropbox_provider::the_destination_changed_you_were(), {}});
                    return;
                }

                Credentials merged;
                if (!appKey.isEmpty()) merged.values.insert(dropbox::appKeyKey(), appKey);
                merged.values.insert(dropbox::oauthSessionKey(), dropbox::serializeOAuthSession(*newSession));

                store->save(destination.profileId, destination.credentialReference, std::move(merged),
                            [this, store, key, destination, previousSession, newSession, result, reply, sharesGrant, revokeRemote, refuse, unlockFailed](Error saved) mutable {
                    if (saved) { refuse(saved); return; }
                    if (const auto updated = store->cached(destination.profileId, destination.credentialReference)) {
                        std::lock_guard lock(cacheMutex_);
                        pendingRotations_.remove(key);
                        liveSessions_.insert(key, LiveSession{updated->generation, *newSession});
                    }
                    // Revoke previous token when replacing it with a different refresh token on the same origin
                    // and no other saved destination shares that grant, using the previous session's bound App key.
                    if (previousSession &&
                        previousSession->refreshToken != newSession->refreshToken &&
                        previousSession->accountId != newSession->accountId &&
                        previousSession->apiOrigin == newSession->apiOrigin &&
                        !(sharesGrant && sharesGrant(destination.profileId, previousSession->accountId, previousSession->appKey))) {
                        revokeRemote(previousSession->appKey, *previousSession, [result, reply](bool revoked, Error) mutable {
                            result["previousRevoked"] = revoked;
                            if (!revoked)
                                result["revokeWarning"] = putgd::strings::storage::dropbox_provider::previous_account_revoke_failed();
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

            std::shared_ptr<void> signOutScope = initialSharedRef ? std::shared_ptr<void>{} : enterSignOut(key);

            const auto continueAfterSettle = [this, store, key, destination, localOnly, eraseAll, current, sharesGrant, sharesReference, detachReference, revokeRemote, reply, signOutScope, initialSharedRef](bool settled) {
                if (!settled || (!initialSharedRef && hasActiveWork(key))) {
                    reply(stopping_.load()
                              ? Error{QStringLiteral("operation_cancelled"),
                                      putgd::strings::storage::common::sign_out_interrupted(), {}}
                              : Error{QStringLiteral("dropbox_signout_busy"),
                                      putgd::strings::storage::dropbox_provider::a_dropbox_request_token_refresh(), {}},
                          {});
                    return;
                }
                if (current && !current(destination)) {
                    reply({QStringLiteral("config_conflict"),
                           putgd::strings::storage::common::destination_changed_signing_out_reload(), {}}, {});
                    return;
                }
                const auto loaded = store->cached(destination.profileId, destination.credentialReference);
                const QString appKey = loaded ? loaded->values.value(dropbox::appKeyKey()).trimmed() : QString();
                std::optional<dropbox::OAuthSession> session =
                    loaded ? dropbox::parseOAuthSessionJson(loaded->values.value(dropbox::oauthSessionKey())) : std::nullopt;
                if (loaded && session) {
                    std::lock_guard lock(cacheMutex_);
                    const auto pit = pendingRotations_.constFind(key);
                    if (pit != pendingRotations_.cend() && pendingMatchesSession(*pit, *session)) {
                        session = pit->rotatedSession;
                    } else if (const auto lit = liveSessions_.constFind(key);
                               lit != liveSessions_.cend() && lit->generation == loaded->generation &&
                               lit->session.accountId == session->accountId && lit->session.appKey == session->appKey) {
                        session = lit->session;
                    }
                }
                const bool sharedRef = destination.credentialReference["mode"].toString() == QLatin1String("keychain") &&
                                       sharesReference && sharesReference(destination.profileId, destination.credentialReference);

                const auto clearLocal = [this, store, key, destination, appKey, eraseAll, sharedRef, current, detachReference, reply, signOutScope](QJsonObject out) {
                    if (current && !current(destination)) {
                        reply({QStringLiteral("config_conflict"),
                               putgd::strings::storage::common::destination_changed_signing_out_reload(), {}}, {});
                        return;
                    }
                    if (sharedRef) {
                        if (!detachReference) {
                            reply({QStringLiteral("dropbox_signout_detach_failed"),
                                   putgd::strings::storage::dropbox_provider::couldnt_detach_dropbox_destination_from(), {}}, {});
                            return;
                        }
                        const QJsonObject detachedRef = eraseAll
                            ? QJsonObject{{"mode", QStringLiteral("session")}, {"reference", QJsonValue::Null}}
                            : QJsonObject{{"mode", QStringLiteral("keychain")},
                                          {"reference", QStringLiteral("putgd/dropbox/") + destination.profileId + QLatin1Char('-') +
                                                            QUuid::createUuid().toString(QUuid::WithoutBraces).left(8)}};
                        const auto completeDetach = [store, detachReference, destination, detachedRef, reply, signOutScope](QJsonObject resultOut, bool wroteDetachedEntry) {
                            const auto detachRes = detachReference(destination.profileId, destination.credentialReference, detachedRef);
                            if (detachRes.error) {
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
                        if (!eraseAll && !appKey.isEmpty()) {
                            Credentials kept;
                            kept.values.insert(dropbox::appKeyKey(), appKey);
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
                    if (!eraseAll && !appKey.isEmpty()) {
                        {
                            std::lock_guard lock(cacheMutex_);
                            liveSessions_.remove(key);
                            if (out["revoked"].toBool()) pendingRotations_.remove(key);
                        }
                        Credentials kept;
                        kept.values.insert(dropbox::appKeyKey(), appKey);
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
                                                  sharesGrant(destination.profileId, session->accountId, session->appKey));
                if (!session || localOnly || shared || session->apiOrigin != dropbox::canonicalApiUrl(destination.settings)) {
                    QJsonObject out{{"revoked", false}};
                    if (shared) out["sharedGrantPreserved"] = true;
                    clearLocal(out);
                    return;
                }
                revokeRemote(session->appKey, *session, [clearLocal, signOutScope](bool revoked, Error revokeErr) {
                    QJsonObject out{{"revoked", revoked}};
                    if (!revoked && revokeErr) out["revokeError"] = revokeErr.toJson();
                    clearLocal(out);
                });
            };

            if (!initialSharedRef && hasActiveWork(key)) {
                const int settleTimeoutMs = qBound(1000, destination.settings["requestTimeoutMs"].toInt(20000), 30000);
                background([this, key, settleTimeoutMs](Error&) {
                    return QJsonObject{{"settled", waitForCoordToSettle(key, settleTimeoutMs)}};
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
