#include "CatboxProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QUuid>
#include "putgd/strings/storage.h"
namespace putgd {
namespace {
Error parseError(const QJsonObject& value) { return {value["code"].toString("catbox_failed"), value["message"].toString(putgd::strings::storage::catbox_provider::the_request_to_the_host()), value["details"].toObject()}; }
}
CatboxProvider::CatboxProvider(CredentialStore& credentials, QString providerId) : credentials_(credentials), id_(std::move(providerId)) {}
CatboxProvider::~CatboxProvider() { stopping_ = true; }
QString CatboxProvider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_CATBOX_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_CATBOX_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_CATBOX_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath("putgd-catbox-worker");
}
QJsonObject CatboxProvider::diagnostics() const { return {{"activeHelpers", active_.load()}, {"protocolVersion", 1}}; }
ProviderCapabilities CatboxProvider::capabilities(const Destination& destination) const {
    ProviderCapabilities caps;
    const bool litter = id_ == catbox::litterboxId;
    // The host picks the stored name and the link; nothing can be created conditionally,
    // looked up afterwards or addressed by version.
    caps.serverNamesObjects = true;
    caps.referenceDelete = true;
    caps.urls = true;
    caps.sharing = false;
    caps.privateUploads = false;
    caps.maximumNameBytes = 255;
    caps.maximumObjectBytes = catbox::maximumBytes(id_);
    caps.refusedTypes = catbox::refusedTypes();
    if (!litter) caps.typeMaximumBytes.insert(QStringLiteral("gif"), catbox::catboxGifMaximumBytes);
    // Only Catbox, and only with the user's userhash, can delete; Litterbox files expire on their own.
    caps.remove = !litter && catbox::usesUserhash(id_, destination.settings);
    if (caps.remove)
        caps.deletionEffect = putgd::strings::storage::catbox_provider::asks_catbox_to_file_with();
    // Both hosts serve HTML as plain text, so neither an encrypted page nor an album can open there.
    const auto service = catbox::serviceName(id_);
    caps.encryptUnavailable = putgd::strings::storage::catbox_provider::encrypt_unavailable(service);
    caps.encryptSplit = false;
    caps.pageUnavailable = putgd::strings::storage::catbox_provider::page_unavailable(service);
    return caps;
}
ProviderCapabilities CatboxProvider::receiptCapabilities(const StorageReceipt& receipt) const {
    auto caps = capabilities(receipt.destination);
    // What this upload was made with decides, not today's settings: an anonymous Catbox file
    // stays undeletable after a userhash is added, and one made with a userhash stays deletable.
    const auto reference = receipt.objectReference;
    caps.remove = id_ == catbox::catboxId && reference.value("userhash").toBool() && !catbox::fileNameOfLink(reference.value("url").toString()).isEmpty();
    if (caps.remove) {
        caps.deletionEffect = putgd::strings::storage::catbox_provider::asks_catbox_to_file_with();
        caps.removeUnavailable.clear();
    } else {
        caps.deletionEffect.clear();
        if (id_ == catbox::litterboxId) {
            const auto expires = QDateTime::fromString(reference.value("linkExpiresAt").toString(), Qt::ISODateWithMs);
            caps.removeUnavailable = expires.isValid()
                ? putgd::strings::storage::catbox_provider::litterbox_expires_by(QLocale().toString(expires.toLocalTime(), QLocale::ShortFormat))
                : putgd::strings::storage::catbox_provider::litterbox_expiry();
        } else
            caps.removeUnavailable = putgd::strings::storage::catbox_provider::file_was_uploaded_to_catbox();
    }
    return caps;
}
QString CatboxProvider::serializationKey(const Destination& destination, const QJsonObject& object, const QString& candidate) const {
    // Once stored, an upload is the file at the address the host returned: two receipts of one
    // address (the host may answer a repeated file with its earlier link) are one object. Before
    // that, the name check's nonce makes every upload its own.
    if (const auto link = object.value("url").toString(); !link.isEmpty()) return destination.settings.value("apiUrl").toString() + "#" + link;
    return destination.settings.value("apiUrl").toString() + "#" + (object.value("nonce").isString() ? object.value("nonce").toString() : candidate);
}
Error CatboxProvider::validateSettings(const QJsonObject& settings) const { return catbox::validateSettings(id_, settings); }
Error CatboxProvider::readiness(const Destination& destination) const {
    if (auto e = catbox::validateSettings(id_, destination.settings)) return e;
    if (!catbox::usesUserhash(id_, destination.settings)) return {};
    const auto cached = credentials_.cached(destination.profileId, destination.credentialReference);
    if (!cached) {
        auto details = credentials_.notLoaded(destination.profileId, destination.credentialReference);
        const bool locked = details.value("reason").toString() == QLatin1String("unlock_required");
        if (!locked && !details.contains("reason")) details["reason"] = QStringLiteral("missing");
        return {"credential_setup_required",
                locked ? putgd::strings::storage::catbox_provider::catbox_destination_uploads_with_your()
                       : putgd::strings::storage::catbox_provider::userhash_not_entered(),
                std::move(details)};
    }
    if (!catbox::validUserhash(cached->values.value(catbox::userhashKey())))
        return {"credential_setup_required", putgd::strings::storage::catbox_provider::missing_userhash(), {{"reason", "missing"}}};
    return {};
}

QJsonObject CatboxProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error, bool* uncertain,
                                 std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress,
                                 DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill,
                                 const Credentials* overrideCredentials) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) { error = {"operation_cancelled", putgd::strings::storage::common::put_gd_is_closing_so(), {}}; return {}; }
    if (destination.providerId != id_) { error = {"catbox_protocol", putgd::strings::storage::common::request_is_another_destination_type(), {}}; return {}; }
    if (auto e = catbox::validateSettings(id_, destination.settings)) { error = e; return {}; }
    QJsonObject secrets;
    // A deletion always sends the userhash; an upload and a test only when the destination uses it.
    const bool needsUserhash = method == "remove" || catbox::usesUserhash(id_, destination.settings);
    if (needsUserhash) {
        const auto cached = overrideCredentials ? std::optional<Credentials>(*overrideCredentials) : credentials_.cached(destination.profileId, destination.credentialReference);
        const auto userhash = cached ? cached->values.value(catbox::userhashKey()) : QString();
        if (method == "testDestination") {
            // The test reports a missing userhash instead of failing on it.
            if (catbox::validUserhash(userhash)) secrets[catbox::userhashKey()] = userhash;
        } else if (!catbox::validUserhash(userhash)) {
            error = method == "remove"
                ? Error{"credential_setup_required", putgd::strings::storage::catbox_provider::deleting_catbox_file_needs_the(), {}}
                : readiness(destination);
            if (!error) error = {"credential_setup_required", putgd::strings::storage::catbox_provider::enter_your_catbox_userhash_in(), {{"reason", "missing"}}};
            return {};
        } else secrets[catbox::userhashKey()] = userhash;
    }
    params["schemaVersion"] = 1;
    params["method"] = method;
    params["destination"] = destination.toJson();
    params["secrets"] = secrets;
    secrets = {};
    ++active_;
    struct Release { std::atomic_int& count; ~Release() { --count; } } release{active_};
    const auto service = catbox::serviceName(id_);
    const bool mutation = method != "testDestination";
    const auto unconfirmed = [&](worker::Unconfirmed how, const QString& upload) {
        return worker::unconfirmedMessage(how, service, method, mutation, worker::Place::Service, service, upload);
    };
    const worker::ExchangePolicy policy{"catbox", service, service, "catbox_outcome_unknown",
        putgd::strings::storage::exchange::start_installation(service),
        unconfirmed(worker::Unconfirmed::Stalled, putgd::strings::storage::exchange::stalled_upload_second_copy(service)),
        unconfirmed(worker::Unconfirmed::Exited, putgd::strings::storage::exchange::exited_upload_second_copy(service)),
        {"remove"}, mutation};
    const auto final = worker::exchange(workerPath(), method, std::move(params), destination.settings.value("requestTimeoutMs").toInt(600000),
                                        policy, stopping_, error, uncertain, cancellation, progress, checkpoint, kill);
    if (error) return {};
    if (uncertain) *uncertain = final["uncertain"].toBool();
    if (!final["ok"].toBool()) error = parseError(final["error"].toObject());
    return final["result"].toObject();
}
void CatboxProvider::checkName(const Destination& destination, const QString&, std::function<void(NameCheck)> reply, std::shared_ptr<std::atomic_bool>) {
    // No request: the host picks the name, so a proposed name is always free. The nonce
    // makes every upload its own object, two files of one name included.
    if (auto e = readiness(destination)) { reply({"inconclusive", {}, {}, e}); return; }
    reply({"absent", {{"schemaVersion", 1}, {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)}}, {}, {}});
}
void CatboxProvider::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) {
    // The host's own rules first: a refused type or a file over its limit never starts a request.
    if (auto e = capabilities(request.destination).fileProblem(request.candidate.isEmpty() ? request.artifact.name : request.candidate, request.artifact.bytes,
                                                               catbox::serviceName(id_))) {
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
    reply({uncertain || status == "unknown" ? "unknown" : "failed", {}, e ? e : Error{"catbox_failed", putgd::strings::storage::common::the_upload_failed(), {}}});
}
void CatboxProvider::stat(const StorageReceipt&, std::function<void(StatResult)> reply) {
    reply({"unknown", {}, {"unsupported_capability", putgd::strings::storage::catbox_provider::stat_unsupported(catbox::serviceName(id_)), {}}});
}
void CatboxProvider::reconcile(const UploadRequest&, std::function<void(StatResult)> reply) {
    reply({"unknown", {}, {"unsupported_capability", putgd::strings::storage::catbox_provider::reconcile_unsupported(catbox::serviceName(id_)), {}}});
}
void CatboxProvider::remove(const DeleteRequest& request, DurableCheckpoint checkpoint, std::function<void(DeleteResult)> reply) {
    if (!receiptCapabilities(request.receipt).remove) {
        reply({"failed", request.progress, {"delete_unsupported", receiptCapabilities(request.receipt).removeUnavailable, {}}});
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
void CatboxProvider::testDestination(const Destination& destination, std::function<void(QJsonObject, Error)> reply,
                                     std::optional<Credentials> overrideCredentials) {
    Error e;
    const auto r = call("testDestination", destination, {}, e, nullptr, {}, {}, {}, {},
                        overrideCredentials ? &*overrideCredentials : nullptr);
    if (e.code == QLatin1String("credential_setup_required") && e.details.isEmpty()) {
        auto details = overrideCredentials ? QJsonObject{} : credentials_.notLoaded(destination.profileId, destination.credentialReference);
        if (details.isEmpty()) details["reason"] = QStringLiteral("missing");
        e.details = std::move(details);
    }
    reply(r, e);
}
}
