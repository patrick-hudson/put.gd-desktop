#include "UguuProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDir>
#include <QUuid>
#include "putgd/strings/storage.h"
namespace putgd {
namespace {
Error parseError(const QJsonObject& value) { return {value["code"].toString("uguu_failed"), value["message"].toString("The request to the Uguu server failed"), value["details"].toObject()}; }
const QString cannotDelete = QStringLiteral(
    "Uguu has no way for put.gd to delete a file. Delete it on your Uguu server, or let the server remove it when its files expire.");
}
UguuProvider::UguuProvider() = default;
UguuProvider::~UguuProvider() { shutdown(); }
QString UguuProvider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_UGUU_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_UGUU_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_UGUU_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath("putgd-uguu-worker");
}
QJsonObject UguuProvider::diagnostics() const { return {{"activeHelpers", active_.load()}, {"protocolVersion", 1}}; }
ProviderCapabilities UguuProvider::capabilities(const Destination&) const {
    ProviderCapabilities caps;
    // The server picks the stored name and the link; nothing can be created conditionally,
    // looked up afterwards or addressed by version. Its owner sets the largest file and the
    // refused types in the server's config.json, so no limit is assumed here: the server's
    // own refusal is reported as it says it.
    caps.serverNamesObjects = true;
    caps.referenceDelete = false;
    caps.urls = true;
    caps.sharing = false;
    caps.privateUploads = false;
    caps.maximumNameBytes = 255;
    caps.remove = false;
    caps.removeUnavailable = cannotDelete;
    // Uguu refuses .html files by default, and a page can't be replaced or deleted later.
    caps.encryptUnavailable = QStringLiteral("Uguu servers refuse .html files by default and can't replace or delete a file, so an encrypted page can't be published there.");
    caps.encryptSplit = false;
    caps.pageUnavailable = QStringLiteral("Uguu servers refuse .html files by default and can't replace or delete a file, so an album can't be published there.");
    return caps;
}
ProviderCapabilities UguuProvider::receiptCapabilities(const StorageReceipt& receipt) const { return capabilities(receipt.destination); }
QString UguuProvider::serializationKey(const Destination& destination, const QJsonObject& object, const QString& candidate) const {
    // Each upload is its own object: the name check hands out a nonce the receipt keeps.
    return destination.settings.value("server").toString() + "#" + (object.value("nonce").isString() ? object.value("nonce").toString() : candidate);
}
Error UguuProvider::validateSettings(const QJsonObject& settings) const { return uguu::validateSettings(settings); }
Error UguuProvider::readiness(const Destination& destination) const {
    if (auto e = uguu::validateSettings(destination.settings)) return e;
    if (destination.settings.value("server").toString().isEmpty())
        return {"uguu_settings_invalid", "Enter your Uguu server's address in Destinations, such as https://files.example.com.", {{"field", "server"}}};
    return {};
}

QJsonObject UguuProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error, bool* uncertain,
                               std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) { error = {"operation_cancelled", "put.gd is closing, so the request didn't start.", {}}; return {}; }
    if (destination.providerId != uguu::providerId) { error = {"uguu_protocol", "This request is for another destination type.", {}}; return {}; }
    if (auto e = readiness(destination)) { error = e; return {}; }
    params["schemaVersion"] = 1;
    params["method"] = method;
    params["destination"] = destination.toJson();
    ++active_;
    struct Release { std::atomic_int& count; ~Release() { --count; } } release{active_};
    const bool mutation = method == "upload";
    const auto helper = putgd::strings::storage::brand::uguu();
    // Uguu has no deletion or other change: every request but an upload only reads.
    const auto unconfirmed = [&](worker::Unconfirmed how, const QString& upload) {
        return worker::unconfirmedMessage(how, helper, method, mutation, worker::Place::Server, {}, upload);
    };
    const worker::ExchangePolicy policy{"uguu", helper, helper, "uguu_outcome_unknown",
        putgd::strings::storage::exchange::start_installation(helper),
        unconfirmed(worker::Unconfirmed::Stalled, putgd::strings::storage::uguu_provider::stalled_upload()),
        unconfirmed(worker::Unconfirmed::Exited, putgd::strings::storage::uguu_provider::exited_upload()),
        {}, mutation};
    const auto final = worker::exchange(workerPath(), method, std::move(params), destination.settings.value("requestTimeoutMs").toInt(600000),
                                        policy, stopping_, error, uncertain, cancellation, progress, {});
    if (error) return {};
    if (uncertain) *uncertain = final["uncertain"].toBool();
    if (!final["ok"].toBool()) error = parseError(final["error"].toObject());
    return final["result"].toObject();
}
void UguuProvider::checkName(const Destination& destination, const QString&, std::function<void(NameCheck)> reply, std::shared_ptr<std::atomic_bool>) {
    // No request: the server picks the name, so a proposed name is always free. The nonce
    // makes every upload its own object, two files of one name included.
    if (auto e = readiness(destination)) { reply({"inconclusive", {}, {}, e}); return; }
    reply({"absent", {{"schemaVersion", 1}, {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)}}, {}, {}});
}
void UguuProvider::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) {
    Error e;
    bool uncertain = false;
    const auto r = call("upload", request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate}, {"publicationId", request.publicationId},
                         {"objectReference", request.objectReference}},
                        e, &uncertain, request.cancellation, request.progress);
    const auto status = r["status"].toString();
    if (status == "uploaded" && !e) { reply({"uploaded", StorageReceipt::fromJson(r["receipt"].toObject()), {}}); return; }
    reply({uncertain || status == "unknown" ? "unknown" : "failed", {}, e ? e : Error{"uguu_failed", "The upload failed.", {}}});
}
void UguuProvider::stat(const StorageReceipt&, std::function<void(StatResult)> reply) {
    reply({"unknown", {}, {"unsupported_capability", "Uguu can't look up a stored file", {}}});
}
void UguuProvider::reconcile(const UploadRequest&, std::function<void(StatResult)> reply) {
    reply({"unknown", {}, {"unsupported_capability", "Uguu can't check whether an upload was stored", {}}});
}
void UguuProvider::remove(const DeleteRequest& request, DurableCheckpoint, std::function<void(DeleteResult)> reply) {
    reply({"failed", request.progress, {"delete_unsupported", cannotDelete, {}}});
}
void UguuProvider::testDestination(const Destination& destination, std::function<void(QJsonObject, Error)> reply) {
    Error e;
    const auto r = call("testDestination", destination, {}, e);
    reply(r, e);
}
}
