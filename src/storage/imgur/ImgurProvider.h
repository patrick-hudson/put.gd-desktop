#pragma once
#include "ImgurCommon.h"
#include "core/StorageProvider.h"
#include <atomic>
namespace putgd {
// Imgur through the user's own browser (ImgurCommon.h). Every request runs in its own
// putgd-imgur-worker process, which starts the browser for that one request and ends it with
// the request; the resident links no browser or network code. Calls block the calling worker
// thread. One request at a time per destination: each starts a browser of several hundred MB.
//
// Imgur names what it stores and returns the image's link with two delete keys, the image's and
// its album's (every web upload makes an album). Deletion sends both from inside imgur.com's
// own page, as its delete button does. There is no conditional create and no versions.
class ImgurProvider final : public StorageProvider {
public:
    ImgurProvider();
    ~ImgurProvider() override;
    bool reportsUploadProgress() const override { return true; }
    int maximumConcurrentRequests(const Destination&) const override { return 1; }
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
    // Explicit setup. testDestination finds the browser, opens imgur.com's upload page headless and
    // says whether the page is usable and whether the profile is signed in; it uploads nothing.
    // testUpload uploads a small synthetic PNG, fetches its link back, then deletes it and its album.
    void testDestination(const Destination&, std::function<void(QJsonObject, Error)>);
    void testUpload(const Destination&, std::function<void(QJsonObject, Error)>);
    // Opens a visible browser window on the destination's own profile at Imgur's sign-in page and
    // answers once the person signed in or closed it ({signedIn}).
    void signIn(const Destination&, std::shared_ptr<std::atomic_bool> cancellation, std::function<void(QJsonObject, Error)>);
    // Deletes the destination's browser profile, and with it the Imgur sign-in.
    void signOut(const Destination&, std::function<void(QJsonObject, Error)>);
    // The browsers found on PATH, preferred first: [{name, path, kind, snap}].
    void detectBrowsers(std::function<void(QJsonObject, Error)>);
    // The worker executable: the installed sibling, or the build tree's.
    static QString workerPath();
private:
    QJsonObject call(const QString& method, const Destination&, QJsonObject params, Error&, bool* uncertain = nullptr,
                     std::shared_ptr<std::atomic_bool> cancellation = {}, std::function<void(const UploadProgress&)> progress = {},
                     DurableCheckpoint checkpoint = {}, std::shared_ptr<std::atomic_bool> kill = {});
    std::atomic_int active_{0};
    std::atomic_bool stopping_{false};
};
}
