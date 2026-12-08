#pragma once
#include "UguuCommon.h"
#include "core/StorageProvider.h"
#include <atomic>
namespace putgd {
// Uguu: a self-hosted server that names what it stores and answers an upload with its link.
// Every request runs in its own putgd-uguu-worker process, so the resident links no network
// code. Calls block the calling worker thread.
//
// There is no conditional create, no stat, no versions and no deletion: the collision policy
// does not apply, an upload whose reply was lost cannot be checked, and History can't delete
// a file (the server's owner removes it, or the server's own expiry does).
class UguuProvider final : public StorageProvider {
public:
    UguuProvider();
    ~UguuProvider() override;
    // put.gd is quitting: a running request is cancelled and no new one starts.
    void shutdown() { stopping_ = true; }
    bool reportsUploadProgress() const override { return true; }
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
    // Explicit setup: asks the server's upload route for Uguu's "no file" answer. It uploads
    // nothing, so nothing is left behind on a server put.gd can't delete from.
    void testDestination(const Destination&, std::function<void(QJsonObject, Error)>);
    // Empty when an upload can start; otherwise what is missing (the server address).
    Error readiness(const Destination&) const;
    // The worker executable: the installed sibling, or the build tree's.
    static QString workerPath();
private:
    QJsonObject call(const QString& method, const Destination&, QJsonObject params, Error&, bool* uncertain = nullptr,
                     std::shared_ptr<std::atomic_bool> cancellation = {}, std::function<void(const UploadProgress&)> progress = {});
    std::atomic_int active_{0};
    std::atomic_bool stopping_{false};
};
}
