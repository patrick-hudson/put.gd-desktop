#pragma once
#include "GDriveCommon.h"
#include "core/StorageProvider.h"
#include "secrets/CredentialStore.h"
#include "storage/worker/ProviderExchange.h"
#include <QHash>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace putgd {
// Google Drive API v3 destination (#2346). Every network request and loopback OAuth2
// listener runs in its own putgd-gdrive-worker process, so the resident links neither
// Qt Network nor OpenSSL.
class GDriveProvider final : public StorageProvider {
public:
    explicit GDriveProvider(CredentialStore&, gdrive::UploadPolicy = {});
    ~GDriveProvider() override;
    bool reportsUploadProgress() const override { return true; }
    bool reconcilesDeleteProgress() const override { return true; }
    int maximumConcurrentRequests(const Destination&) const override { return 4; }
    QString defaultPublicationMode(const Destination&) const override;
    QJsonObject diagnostics() const override;
    ProviderCapabilities capabilities(const Destination&) const override;
    ProviderCapabilities receiptCapabilities(const StorageReceipt&) const override;
    QJsonObject diagnosticSettings(const QJsonObject& settings) const override;
    QString serializationKey(const Destination&, const QJsonObject&, const QString&) const override;
    Error validateSettings(const QJsonObject&) const override;
    void checkName(const Destination&, const QString&, std::function<void(NameCheck)>, std::shared_ptr<std::atomic_bool> cancellation = {}) override;
    void upload(const UploadRequest&, std::function<void(UploadResult)>) override;
    void stat(const StorageReceipt&, std::function<void(StatResult)>) override;
    void statForRemoval(const StorageReceipt&, std::shared_ptr<std::atomic_bool> kill, std::function<void(StatResult)>) override;
    void reconcile(const UploadRequest&, std::function<void(StatResult)>) override;
    void remove(const DeleteRequest&, DurableCheckpoint, std::function<void(DeleteResult)>) override;
    void share(const ShareRequest&, DurableCheckpoint, std::function<void(ShareResult)>) override;
    void abandonUpload(const Destination&, const QJsonObject& journal, std::function<void(Error)>) override;
    std::shared_ptr<void> openSession(const Destination&) override;
    void unlockLinkCredentials(const StorageReceipt&, std::function<void(Error)>) override;
    void testDestination(const Destination&, DurableCheckpoint, std::function<void(QJsonObject, Error)>,
                         std::shared_ptr<std::atomic_bool> cancellation = {});

    using Background = std::function<void(std::function<QJsonObject(Error&)>, std::function<void(Error, QJsonObject)>)>;
    // Checks whether another saved Google Drive destination shares the same Google account & OAuth client
    // (Google's OAuth revoke endpoint revokes the grant project-wide for that user+client).
    using SharedGrantCheck = std::function<bool(const QString& profileId, const QString& accountId, const QString& clientId)>;
    // Checks whether another saved destination shares the exact same keychain credential reference.
    using SharedReferenceCheck = std::function<bool(const QString& profileId, const QJsonObject& credentialReference)>;
    // Detaches a signing-out destination from a shared keychain reference by verifying the profile
    // still holds expectedReference before giving it newReference and clearing bound account/folder settings.
    // Returns Result so callers can tell an uncommitted error from a write that succeeded on disk
    // before read-back failed (Result::written).
    using DetachReference = std::function<Result(const QString& profileId, const QJsonObject& expectedReference, const QJsonObject& newReference)>;

    // Verifies that profileId in a settings document still holds expectedReference and expectedApiUrl
    // before replacing its credential reference with newReference and clearing account/folder metadata.
    static Error detachProfileInDocument(QJsonObject& document, const QString& profileId,
                                         const QJsonObject& expectedReference, const QJsonValue& expectedApiUrl,
                                         const QJsonObject& newReference);

    void setup(const QString& kind, const Destination&, const QJsonObject& input, const Background&,
               std::function<void(Error, QJsonObject)> reply, std::function<void(QJsonObject)> event,
               std::shared_ptr<std::atomic_bool> cancelled,
               std::function<bool(const Destination&)> current = {},
               SharedGrantCheck sharesGrant = {},
               SharedReferenceCheck sharesReference = {},
               DetachReference detachReference = {});

    struct ResolvedCredential {
        QString profileId;
        QJsonObject credentialReference;
    };
    // Resolves the currently saved profile and credential reference serving a Google Drive destination
    // (exact profileId match, or a validated replacement for a removed/re-added destination), or
    // std::nullopt if no matching saved destination exists.
    using CurrentReferenceLookup = std::function<std::optional<ResolvedCredential>(const Destination& destination)>;
    void setCurrentReferenceLookup(CurrentReferenceLookup lookup) { currentReference_ = std::move(lookup); }

    void shutdown();
    static QString workerPath();

private:
    struct LiveSession {
        quint64 generation = 0;
        gdrive::OAuthSession session;
    };
    struct PendingRotation {
        quint64 baseGeneration = 0;
        QString supersededRefreshToken;
        gdrive::OAuthSession rotatedSession;
    };
    struct CredentialCoord {
        bool refreshInFlight = false;
        int signOutCount = 0;
    };
    struct CoordTable {
        std::mutex mutex;
        std::condition_variable cv;
        QHash<QString, CredentialCoord> map;
    };

    static QString credentialKey(const Destination& destination);
    static QString sessionScope(const Destination& destination);
    static bool pendingMatchesSession(const PendingRotation& pending, const gdrive::OAuthSession& cachedSession);
    void clearLiveSession(const QString& key, std::optional<quint64> expectedGen = std::nullopt);
    bool hasPendingRotation(const QString& key, const gdrive::OAuthSession& cachedSession) const;
    bool acquireRefreshSlot(const QString& key, Error& error);
    void releaseRefreshSlot(const QString& key);
    bool hasRefreshInFlight(const QString& key) const;
    bool isSigningOut(const QString& key) const;
    std::shared_ptr<void> enterSignOut(const QString& key);
    bool waitForRefreshToSettle(const QString& key, int timeoutMs);
    bool applyUpdatedSession(const QString& key, const Destination& destination, quint64& generationInOut,
                             QString& oauthClientJsonInOut, const gdrive::OAuthSession& previous,
                             const gdrive::OAuthSession& updated, Error& error);

    QJsonObject invokeWorker(const QString& method, const Destination&, QJsonObject params, Error&,
                             bool* uncertain = nullptr, std::shared_ptr<std::atomic_bool> cancellation = {},
                             std::function<void(const UploadProgress&)> progress = {},
                             DurableCheckpoint checkpoint = {}, std::shared_ptr<std::atomic_bool> kill = {},
                             std::function<void(const QJsonObject&)> notice = {},
                             const QString& scopeKey = {}, const QString& workerIdentity = {},
                             const QString& evictionKey = {}, bool allowKeep = false);

    QJsonObject call(const QString& method, const Destination&, QJsonObject params, Error&,
                     bool* uncertain = nullptr, std::shared_ptr<std::atomic_bool> cancellation = {},
                     std::function<void(const UploadProgress&)> progress = {},
                     DurableCheckpoint checkpoint = {}, std::shared_ptr<std::atomic_bool> kill = {});

    CredentialStore& credentials_;
    gdrive::UploadPolicy policy_;
    worker::SessionPool pool_{4};
    CurrentReferenceLookup currentReference_;
    mutable std::mutex cacheMutex_;
    std::shared_ptr<CoordTable> coord_ = std::make_shared<CoordTable>();
    QHash<QString, LiveSession> liveSessions_;
    QHash<QString, PendingRotation> pendingRotations_;
    std::atomic_int active_{0};
    std::atomic_bool stopping_{false};
};
}
