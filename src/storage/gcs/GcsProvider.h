#pragma once
#include "GcsCommon.h"
#include "core/StorageProvider.h"
#include "secrets/CredentialStore.h"
#include "storage/worker/ProviderExchange.h"
#include <atomic>

namespace putgd {
// Google Cloud Storage through JSON API v1 (#2339). Every request runs in its own
// putgd-gcs-worker process, so the resident links neither Qt Network nor OpenSSL.
class GcsProvider final : public StorageProvider {
public:
    explicit GcsProvider(CredentialStore&, gcs::UploadPolicy = {});
    ~GcsProvider() override;
    bool reportsUploadProgress() const override { return true; }
    bool reconcilesDeleteProgress() const override { return true; }
    int maximumConcurrentRequests(const Destination&) const override { return 8; }
    QJsonObject diagnostics() const override;
    ProviderCapabilities capabilities(const Destination&) const override;
    QJsonObject diagnosticSettings(const QJsonObject& settings) const override;
    QString serializationKey(const Destination&, const QJsonObject&, const QString&) const override;
    Error validateSettings(const QJsonObject&) const override;
    void checkName(const Destination&, const QString&, std::function<void(NameCheck)>, std::shared_ptr<std::atomic_bool> cancellation = {}) override;
    void upload(const UploadRequest&, std::function<void(UploadResult)>) override;
    void unlockLinkCredentials(const StorageReceipt&, std::function<void(Error)>) override;
    void refreshLink(const StorageReceipt&, std::function<void(StatResult)>) override;
    void refreshLinkForCopy(const StorageReceipt&, std::shared_ptr<std::atomic_bool> kill, std::function<void(StatResult)>) override;
    void stat(const StorageReceipt&, std::function<void(StatResult)>) override;
    void statForRemoval(const StorageReceipt&, std::shared_ptr<std::atomic_bool> kill, std::function<void(StatResult)>) override;
    void reconcile(const UploadRequest&, std::function<void(StatResult)>) override;
    void remove(const DeleteRequest&, DurableCheckpoint, std::function<void(DeleteResult)>) override;
    void abandonUpload(const Destination&, const QJsonObject& journal, std::function<void(Error)>) override;
    std::shared_ptr<void> openSession(const Destination&) override;
    void testDestination(const Destination&, DurableCheckpoint, std::function<void(QJsonObject, Error)>,
                         std::shared_ptr<std::atomic_bool> cancellation = {},
                         std::optional<Credentials> overrideCredentials = std::nullopt);
    void shutdown();
    static QString workerPath();

private:
    static QString sessionScope(const Destination&);
    QJsonObject call(const QString& method, const Destination&, QJsonObject params, Error&, bool* uncertain = nullptr,
                     std::shared_ptr<std::atomic_bool> cancellation = {}, std::function<void(const UploadProgress&)> progress = {},
                     DurableCheckpoint checkpoint = {}, std::shared_ptr<std::atomic_bool> kill = {},
                     const Credentials* overrideCredentials = nullptr);
    CredentialStore& credentials_;
    gcs::UploadPolicy policy_;
    worker::SessionPool pool_{8};
    std::atomic_int active_{0};
    std::atomic_bool stopping_{false};
};
}
