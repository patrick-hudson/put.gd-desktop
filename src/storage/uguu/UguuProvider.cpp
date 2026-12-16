#include "UguuProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDir>
#include <QUuid>
#include "putgd/strings/storage.h"
namespace putgd {
namespace {
Error parseError(const QJsonObject& value) { return {value["code"].toString("uguu_failed"), value["message"].toString(putgd::strings::storage::uguu_provider::the_request_to_the_uguu()), value["details"].toObject()}; }
const QString cannotDelete = putgd::strings::storage::uguu_provider::uguu_has_no_way_put();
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
    caps.encryptUnavailable = putgd::strings::storage::uguu_provider::uguu_servers_refuse_html_files();
    caps.encryptSplit = false;
    caps.pageUnavailable = putgd::strings::storage::uguu_provider::uguu_servers_refuse_html_files_2();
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
        return {"uguu_settings_invalid", putgd::strings::storage::uguu_provider::enter_your_uguu_servers_address(), {{"field", "server"}}};
    return {};
}

QJsonObject UguuProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error, bool* uncertain,
                               std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) { error = {"operation_cancelled", putgd::strings::storage::common::put_gd_is_closing_so(), {}}; return {}; }
    if (destination.providerId != uguu::providerId) { error = {"uguu_protocol", putgd::strings::storage::common::request_is_another_destination_type(), {}}; return {}; }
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
    reply({uncertain || status == "unknown" ? "unknown" : "failed", {}, e ? e : Error{"uguu_failed", putgd::strings::storage::common::the_upload_failed(), {}}});
}
void UguuProvider::stat(const StorageReceipt&, std::function<void(StatResult)> reply) {
    reply({"unknown", {}, {"unsupported_capability", putgd::strings::storage::uguu_provider::uguu_cant_look_up_a(), {}}});
}
void UguuProvider::reconcile(const UploadRequest&, std::function<void(StatResult)> reply) {
    reply({"unknown", {}, {"unsupported_capability", putgd::strings::storage::uguu_provider::uguu_cant_check_whether_an(), {}}});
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
