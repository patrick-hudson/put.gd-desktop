#include "ImgurProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDir>
#include <QUuid>
#include "putgd/strings/storage.h"
namespace putgd {
namespace {
Error parseError(const QJsonObject& value) { return {value["code"].toString("imgur_failed"), value["message"].toString("The request to Imgur failed"), value["details"].toObject()}; }
}
ImgurProvider::ImgurProvider() = default;
ImgurProvider::~ImgurProvider() { stopping_ = true; }
QString ImgurProvider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_IMGUR_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_IMGUR_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_IMGUR_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath("putgd-imgur-worker");
}
QJsonObject ImgurProvider::diagnostics() const { return {{"activeHelpers", active_.load()}, {"protocolVersion", 1}}; }
ProviderCapabilities ImgurProvider::capabilities(const Destination& destination) const {
    ProviderCapabilities caps;
    const bool account = imgur::signedIn(destination.settings);
    // Imgur names what it stores and answers with the link; nothing is created conditionally or by version.
    caps.serverNamesObjects = true;
    caps.referenceDelete = true;
    caps.urls = true;
    caps.sharing = false;
    caps.privateUploads = false;
    caps.maximumNameBytes = 255;
    // Images only. GIFs may be larger than still images, so the object limit is the GIF limit and
    // each still type has its own lower one.
    caps.acceptedTypes = imgur::acceptedTypes();
    caps.maximumObjectBytes = account ? imgur::signedInGifBytes : imgur::anonymousGifBytes;
    for (const auto& type : imgur::acceptedTypes())
        if (type != QLatin1String("gif")) caps.typeMaximumBytes.insert(type, account ? imgur::signedInImageBytes : imgur::anonymousImageBytes);
    caps.remove = true;
    caps.deletionEffect = QStringLiteral("Deletes the image and its album from Imgur with the delete keys Imgur gave this upload. Its link then shows Imgur's removed image.");
    caps.encryptUnavailable = QStringLiteral("Imgur only hosts images, so it can't serve encrypted links.");
    caps.encryptSplit = false;
    caps.pageUnavailable = QStringLiteral("Imgur only hosts images, so it can't show put.gd albums.");
    return caps;
}
ProviderCapabilities ImgurProvider::receiptCapabilities(const StorageReceipt& receipt) const {
    auto caps = capabilities(receipt.destination);
    // What this upload returned decides: without its image delete key it can't be deleted.
    caps.remove = !receipt.objectReference.value("deletehash").toString().isEmpty() && !imgur::acceptedLink(receipt.directUrl, receipt.destination.settings).isEmpty();
    if (!caps.remove) {
        caps.deletionEffect.clear();
        caps.removeUnavailable = QStringLiteral("Imgur didn't return a delete key for this upload, so put.gd can't delete it.");
    }
    return caps;
}
QString ImgurProvider::serializationKey(const Destination&, const QJsonObject& object, const QString& candidate) const {
    // Once stored, an upload is the image Imgur named. Before that, the name check's nonce makes every upload its own.
    if (const auto id = object.value("imageId").toString(); !id.isEmpty()) return "imgur#" + id;
    return "imgur#" + (object.value("nonce").isString() ? object.value("nonce").toString() : candidate);
}
Error ImgurProvider::validateSettings(const QJsonObject& settings) const { return imgur::validateSettings(settings); }
QJsonObject ImgurProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error, bool* uncertain,
                                std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress,
                                DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) { error = {"operation_cancelled", "put.gd is closing, so the request didn't start.", {}}; return {}; }
    if (destination.providerId != imgur::providerId && method != "detectBrowsers") { error = {"imgur_protocol", "This request is for another destination type.", {}}; return {}; }
    if (method != "detectBrowsers") if (auto e = imgur::validateSettings(destination.settings)) { error = e; return {}; }
    params["schemaVersion"] = 1;
    params["method"] = method;
    params["destination"] = destination.toJson();
    // The browser profile lives under the user's data folder, beside put.gd's own (ImgurCommon.h).
    params["secrets"] = QJsonObject{};
    ++active_;
    struct Release { std::atomic_int& count; ~Release() { --count; } } release{active_};
    // A helper that ends without an answer after it may have sent an upload or a deletion leaves it unknown.
    const bool sends = method == "upload" || method == "testUpload" || method == "remove";
    const auto& service = imgur::serviceName;
    const auto unconfirmed = [&](worker::Unconfirmed how, const QString& upload) {
        return worker::unconfirmedMessage(how, service, method, sends, worker::Place::Service, service, upload);
    };
    const worker::ExchangePolicy policy{"imgur", service, service, "imgur_outcome_unknown",
        putgd::strings::storage::exchange::start_installation(service),
        unconfirmed(worker::Unconfirmed::Stalled, putgd::strings::storage::exchange::stalled_upload_image(service)),
        unconfirmed(worker::Unconfirmed::Exited, putgd::strings::storage::exchange::exited_upload_image(service)),
        {"remove"}, sends};
    const int timeout = method == "signIn" ? 30 * 60 * 1000 : destination.settings.value("requestTimeoutMs").toInt(180000);
    const auto final = worker::exchange(workerPath(), method, std::move(params), timeout, policy, stopping_, error, uncertain, cancellation, progress, checkpoint, kill);
    if (error) return {};
    if (uncertain) *uncertain = final["uncertain"].toBool();
    if (!final["ok"].toBool()) error = parseError(final["error"].toObject());
    return final["result"].toObject();
}
void ImgurProvider::checkName(const Destination& destination, const QString&, std::function<void(NameCheck)> reply, std::shared_ptr<std::atomic_bool>) {
    // No request: Imgur picks the name, so a proposed one is always free.
    if (auto e = imgur::validateSettings(destination.settings)) { reply({"inconclusive", {}, {}, e}); return; }
    reply({"absent", {{"schemaVersion", 1}, {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)}}, {}, {}});
}
void ImgurProvider::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) {
    // Imgur's own rules first: a type it refuses or drops, or a file over its limit, never starts a browser.
    if (auto e = capabilities(request.destination).fileProblem(request.candidate.isEmpty() ? request.artifact.name : request.candidate, request.artifact.bytes, imgur::serviceName)) {
        reply({"failed", {}, e});
        return;
    }
    Error e;
    bool uncertain = false;
    const auto r = call("upload", request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate}, {"publicationId", request.publicationId},
                         {"objectReference", request.objectReference}},
                        e, &uncertain, request.cancellation, request.progress);
    const auto status = r["status"].toString();
    if (status == "uploaded" && !e) { reply({"uploaded", StorageReceipt::fromJson(r["receipt"].toObject()), {}}); return; }
    // No browser put.gd can drive: the person uploads it themselves (OperationService::handOff).
    if (e.code == QLatin1String("imgur_browser_missing")) {
        e.message += QStringLiteral(" put.gd opens imgur.com/upload in your default browser and, when it can, copies the image so you can paste it there.");
        e.details.insert(QStringLiteral("handoff"), QStringLiteral("https://imgur.com/upload"));
    }
    reply({uncertain || status == "unknown" ? "unknown" : "failed", {}, e ? e : Error{"imgur_failed", "The upload failed.", {}}});
}
void ImgurProvider::stat(const StorageReceipt& receipt, std::function<void(StatResult)> reply) {
    // The image link answers 200 while the image is there and redirects to Imgur's removed image once it isn't.
    Error e;
    const auto r = call("stat", receipt.destination, {{"receipt", receipt.toJson()}}, e);
    if (e) { reply({"unknown", receipt, e}); return; }
    const auto status = r["status"].toString();
    reply({status == "own" || status == "missing" ? status : QStringLiteral("unknown"), receipt, {}});
}
void ImgurProvider::reconcile(const UploadRequest&, std::function<void(StatResult)> reply) {
    reply({"unknown", {}, {"unsupported_capability", "Imgur can't check whether an anonymous upload was stored", {}}});
}
void ImgurProvider::remove(const DeleteRequest& request, DurableCheckpoint checkpoint, std::function<void(DeleteResult)> reply) {
    if (const auto caps = receiptCapabilities(request.receipt); !caps.remove) {
        reply({"failed", request.progress, {"delete_unsupported", caps.removeUnavailable, {}}});
        return;
    }
    Error e;
    bool uncertain = false;
    const auto r = call("remove", request.receipt.destination, {{"receipt", request.receipt.toJson()}, {"progress", request.progress}}, e, &uncertain,
                        request.cancellation, {}, checkpoint, request.kill);
    auto status = r["status"].toString();
    if (status.isEmpty()) status = uncertain ? "unknown" : "failed";
    reply({status, r["progress"].toObject(), e});
}
void ImgurProvider::testDestination(const Destination& destination, std::function<void(QJsonObject, Error)> reply) {
    Error e;
    const auto r = call("testDestination", destination, {}, e);
    reply(r, e);
}
void ImgurProvider::testUpload(const Destination& destination, std::function<void(QJsonObject, Error)> reply) {
    Error e;
    bool uncertain = false;
    const auto r = call("testUpload", destination, {}, e, &uncertain);
    reply(r, e);
}
void ImgurProvider::signIn(const Destination& destination, std::shared_ptr<std::atomic_bool> cancellation, std::function<void(QJsonObject, Error)> reply) {
    Error e;
    const auto r = call("signIn", destination, {}, e, nullptr, std::move(cancellation));
    reply(r, e);
}
void ImgurProvider::signOut(const Destination& destination, std::function<void(QJsonObject, Error)> reply) {
    Error e;
    const auto r = call("signOut", destination, {}, e);
    reply(r, e);
}
void ImgurProvider::detectBrowsers(std::function<void(QJsonObject, Error)> reply) {
    Error e;
    Destination none;
    none.providerId = imgur::providerId;
    const auto r = call("detectBrowsers", none, {}, e);
    reply(r, e);
}
}
