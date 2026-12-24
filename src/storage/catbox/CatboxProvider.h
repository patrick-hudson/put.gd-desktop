#pragma once
#include "CatboxCommon.h"
#include "core/StorageProvider.h"
#include "secrets/CredentialStore.h"
#include <atomic>
namespace putgd {
// Catbox and Litterbox: public hosts that name what they store and answer an upload with its
// link. One class serves both ids; every request runs in its own putgd-catbox-worker process,
// so the resident links no network code. Calls block the calling worker thread.
//
// There is no conditional create, no stat and no versions: the collision policy does not
// apply, and an upload whose reply was lost cannot be checked. Deletion exists only for a
// Catbox upload made with the user's userhash, and always goes by the stored file's name.
class CatboxProvider final : public StorageProvider {
public:
    CatboxProvider(CredentialStore&, QString providerId);
    ~CatboxProvider() override;
    bool reportsUploadProgress() const override { return true; }
    bool reconcilesDeleteProgress() const override { return true; }
    int maximumConcurrentRequests(const Destination&) const override { return 3; }
    QJsonObject diagnostics() const override;
    ProviderCapabilities capabilities(const Destination&) const override;
    ProviderCapabilities receiptCapabilities(const StorageReceipt&) const override;
    QString serializationKey(const Destination&, const QJsonObject&, const QString&) const override;
    Error validateSettings(const QJsonObject&) const override;
    void checkName(const Destination&, const QString&, std::function<void(NameCheck)>, std::shared_ptr<std::atomic_bool> cancellation = {}) override;
    void upload(const UploadRequest&, std::function<void(UploadResult)>) override;
    void stat(const StorageReceipt&, std::function<void(StatResult)>) override;
    void reconcile(const UploadRequest&, std::function<void(StatResult)>) override;
    void remove(const DeleteRequest&, DurableCheckpoint, std::function<void(DeleteResult)>) override;
    // Explicit setup: asks the service's site for an answer and checks the stored userhash's
    // shape. It uploads nothing, so nothing is left behind on a host put.gd can't clean up.
    void testDestination(const Destination&, std::function<void(QJsonObject, Error)>,
                         std::optional<Credentials> overrideCredentials = std::nullopt);
    // Empty when every value an upload needs is loaded; otherwise what is missing.
    Error readiness(const Destination&) const;
    // The worker executable: the installed sibling, or the build tree's.
    static QString workerPath();
private:
    QJsonObject call(const QString& method, const Destination&, QJsonObject params, Error&, bool* uncertain = nullptr,
                     std::shared_ptr<std::atomic_bool> cancellation = {}, std::function<void(const UploadProgress&)> progress = {},
                     DurableCheckpoint checkpoint = {}, std::shared_ptr<std::atomic_bool> kill = {},
                     const Credentials* overrideCredentials = nullptr);
    CredentialStore& credentials_;
    QString id_;
    std::atomic_int active_{0};
    std::atomic_bool stopping_{false};
};
}
