#pragma once
#include "DropboxCommon.h"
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
// Dropbox API v2 destination (#2359). Every network request and loopback OAuth2 PKCE
// listener runs in its own putgd-dropbox-worker process, so the resident links neither
// Qt Network nor OpenSSL.
class DropboxProvider final : public StorageProvider {
public:
    explicit DropboxProvider(CredentialStore&, dropbox::UploadPolicy = {});
    ~DropboxProvider() override;
    bool reportsUploadProgress() const override { return true; }
    bool reconcilesDeleteProgress() const override { return true; }
    int maximumConcurrentRequests(const Destination&) const override { return 4; }
    QString defaultPublicationMode(const Destination&) const override;
    Error bindAcceptedDestination(Destination&) const override;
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
    // Checks whether another saved Dropbox destination shares the same Dropbox account & App key.
    using SharedGrantCheck = std::function<bool(const QString& profileId, const QString& accountId, const QString& appKey)>;
    // Checks whether another saved destination shares the exact same keychain credential reference.
    using SharedReferenceCheck = std::function<bool(const QString& profileId, const QJsonObject& credentialReference)>;
    // Detaches a signing-out destination from a shared keychain reference by verifying the profile
    // still holds expectedReference before giving it newReference and clearing bound account/folder settings.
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
    // Resolves the currently saved profile and credential reference serving a Dropbox destination
    // (exact profileId match, or a validated replacement for a removed/re-added destination), or
    // std::nullopt if no matching saved destination exists.
    using CurrentReferenceLookup = std::function<std::optional<ResolvedCredential>(const Destination& destination)>;
    void setCurrentReferenceLookup(CurrentReferenceLookup lookup) { currentReference_ = std::move(lookup); }

    // Test hooks around worker admission: beforeWorkerLaunchHook runs before acquiring the
    // admission lock; afterWorkerAdmissionHook runs after atomic admission while the operation
    // is registered under sign-out coordination and immediately before launching the worker.
    void setBeforeWorkerLaunchHook(std::function<void(const QString& method)> hook) {
        beforeWorkerLaunchHook_ = std::move(hook);
    }
    void setAfterWorkerAdmissionHook(std::function<void(const QString& method)> hook) {
        afterWorkerAdmissionHook_ = std::move(hook);
    }
    void setBuiltInAppNamespaceForTests(std::optional<QString> ns) {
        builtInAppNamespaceOverride_ = std::move(ns);
    }

    void shutdown();
    static QString workerPath();

private:
    struct LiveSession {
        quint64 generation = 0;
        dropbox::OAuthSession session;
    };
    struct PendingRotation {
        quint64 baseGeneration = 0;
        QString supersededRefreshToken;
        dropbox::OAuthSession rotatedSession;
    };
    struct CredentialCoord {
        bool refreshInFlight = false;
        int signOutCount = 0;
        int admittedOps = 0;
    };
    struct CoordTable {
        std::mutex mutex;
        std::condition_variable cv;
        QHash<QString, CredentialCoord> map;
    };

    static QString credentialKey(const Destination& destination);
    static QString sessionScope(const Destination& destination);
    bool validateAppKeyForSession(const QString& appKeyOverride, const dropbox::OAuthSession& session, Error& err) const;
    static bool pendingMatchesSession(const PendingRotation& pending, const dropbox::OAuthSession& cachedSession);
    void clearLiveSession(const QString& key, std::optional<quint64> expectedGen = std::nullopt);
    bool hasPendingRotation(const QString& key, const dropbox::OAuthSession& cachedSession) const;
    bool acquireRefreshSlot(const QString& key, Error& error);
    void releaseRefreshSlot(const QString& key);
    void releaseAdmittedOp(const QString& key);
    bool hasRefreshInFlight(const QString& key) const;
    bool hasActiveWork(const QString& key) const;
    bool isSigningOut(const QString& key) const;
    std::shared_ptr<void> enterSignOut(const QString& key);
    bool waitForCoordToSettle(const QString& key, int timeoutMs);
    bool applyUpdatedSession(const QString& key, const Destination& destination, quint64& generationInOut,
                             QString& appKeyInOut, const dropbox::OAuthSession& previous,
                             const dropbox::OAuthSession& updated, Error& error);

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
    dropbox::UploadPolicy policy_;
    worker::SessionPool pool_{4};
    CurrentReferenceLookup currentReference_;
    std::function<void(const QString& method)> beforeWorkerLaunchHook_;
    std::function<void(const QString& method)> afterWorkerAdmissionHook_;
    std::optional<QString> builtInAppNamespaceOverride_;
    mutable std::mutex cacheMutex_;
    std::shared_ptr<CoordTable> coord_ = std::make_shared<CoordTable>();
    QHash<QString, LiveSession> liveSessions_;
    QHash<QString, PendingRotation> pendingRotations_;
    std::atomic_int active_{0};
    std::atomic_bool stopping_{false};
};
}
