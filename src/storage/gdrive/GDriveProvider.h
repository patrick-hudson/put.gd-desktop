#pragma once
#include "GDriveCommon.h"
#include "core/StorageProvider.h"
#include "secrets/CredentialStore.h"
#include <QHash>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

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
    void unlockLinkCredentials(const StorageReceipt&, std::function<void(Error)>) override;
    void testDestination(const Destination&, DurableCheckpoint, std::function<void(QJsonObject, Error)>,
                         std::shared_ptr<std::atomic_bool> cancellation = {});

    using Background = std::function<void(std::function<QJsonObject(Error&)>, std::function<void(Error, QJsonObject)>)>;
    // Checks whether another saved Google Drive destination shares the same Google account & OAuth client
    // (Google's OAuth revoke endpoint revokes the grant project-wide for that user+client).
    using SharedGrantCheck = std::function<bool(const QString& profileId, const QString& accountId, const QString& clientId)>;
    // Checks whether another saved destination shares the exact same keychain credential reference.
    using SharedReferenceCheck = std::function<bool(const QString& profileId, const QJsonObject& credentialReference)>;
    // Detaches a signing-out destination from a shared keychain reference by giving it its own
    // unshared credential reference and clearing its bound account/folder settings.
    using DetachReference = std::function<Error(const QString& profileId, const QJsonObject& newReference)>;

    void setup(const QString& kind, const Destination&, const QJsonObject& input, const Background&,
               std::function<void(Error, QJsonObject)> reply, std::function<void(QJsonObject)> event,
               std::shared_ptr<std::atomic_bool> cancelled,
               std::function<bool(const Destination&)> current = {},
               SharedGrantCheck sharesGrant = {},
               SharedReferenceCheck sharesReference = {},
               DetachReference detachReference = {});

    // Returns the current saved credential reference for a Google Drive profile, or std::nullopt
    // if that profile no longer exists in settings. Prevents historical operations and receipts
    // from authenticating through a preserved shared keychain entry after detachment or removal.
    using CurrentReferenceLookup = std::function<std::optional<QJsonObject>(const QString& profileId)>;
    void setCurrentReferenceLookup(CurrentReferenceLookup lookup) { currentReference_ = std::move(lookup); }

    void shutdown();
    static QString workerPath();

private:
    struct LiveSession {
        quint64 generation = 0;
        gdrive::OAuthSession session;
    };

    static QString credentialKey(const Destination& destination);
    std::shared_ptr<std::mutex> refreshMutexFor(const QString& key);
    void clearLiveSession(const QString& key);
    bool applyUpdatedSession(const QString& key, const Destination& destination, quint64& generationInOut,
                             const QString& oauthClientJson, const gdrive::OAuthSession& previous,
                             const QJsonObject& updatedObj, Error& error);

    QJsonObject invokeWorker(const QString& method, const Destination&, QJsonObject params, Error&,
                             bool* uncertain = nullptr, std::shared_ptr<std::atomic_bool> cancellation = {},
                             std::function<void(const UploadProgress&)> progress = {},
                             DurableCheckpoint checkpoint = {}, std::shared_ptr<std::atomic_bool> kill = {},
                             std::function<void(const QJsonObject&)> notice = {});

    QJsonObject call(const QString& method, const Destination&, QJsonObject params, Error&,
                     bool* uncertain = nullptr, std::shared_ptr<std::atomic_bool> cancellation = {},
                     std::function<void(const UploadProgress&)> progress = {},
                     DurableCheckpoint checkpoint = {}, std::shared_ptr<std::atomic_bool> kill = {});

    CredentialStore& credentials_;
    gdrive::UploadPolicy policy_;
    CurrentReferenceLookup currentReference_;
    std::mutex cacheMutex_;
    QHash<QString, std::shared_ptr<std::mutex>> refreshLocks_;
    QHash<QString, LiveSession> liveSessions_;
    std::atomic_int active_{0};
    std::atomic_bool stopping_{false};
};
}
