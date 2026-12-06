#include "GcsProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDir>

namespace putgd {
namespace {
Error accessError() {
    return {QStringLiteral("credential_setup_required"),
            QStringLiteral("Credentials for this destination are locked or missing. Unlock saved credentials, or import/paste the Google Cloud Service Account JSON key and select Save to keychain or Use for this session."),
            {}};
}
Error parseError(const QJsonObject& value) {
    return {value["code"].toString(QStringLiteral("gcs_failed")),
            value["message"].toString(QStringLiteral("Google Cloud Storage request failed.")),
            value["details"].toObject()};
}
// Errors the worker reports before any request that could change GCS.
bool definite(const QString& code) {
    static const QStringList codes{
        QStringLiteral("gcs_settings_invalid"), QStringLiteral("gcs_protocol"), QStringLiteral("gcs_authentication_failed"),
        QStringLiteral("gcs_key_invalid"), QStringLiteral("gcs_permission_denied"), QStringLiteral("gcs_bucket_not_found"),
        QStringLiteral("gcs_name_invalid"), QStringLiteral("unsupported_capability"), QStringLiteral("artifact_invalid"),
        QStringLiteral("artifact_changed"), QStringLiteral("credential_setup_required"), QStringLiteral("credential_invalid"),
        QStringLiteral("gcs_crypto_error"), QStringLiteral("link_refresh_unsupported")};
    return codes.contains(code);
}
}

GcsProvider::GcsProvider(CredentialStore& credentials, gcs::UploadPolicy policy)
    : credentials_(credentials), policy_(policy) {}

GcsProvider::~GcsProvider() { stopping_ = true; }

QString GcsProvider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_GCS_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_GCS_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_GCS_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath(QStringLiteral("putgd-gcs-worker"));
}

QJsonObject GcsProvider::diagnostics() const {
    return {{"activeHelpers", active_.load()}, {"protocolVersion", 1}};
}

ProviderCapabilities GcsProvider::capabilities(const Destination& destination) const {
    ProviderCapabilities caps;
    caps.conditionalCreate = true;
    caps.conditionalReplace = true;
    caps.conditionalDelete = true;
    caps.versionAddressing = true;
    caps.stat = true;
    caps.remove = true;
    caps.urls = true;
    const int prefixBytes = int(destination.settings["objectPrefix"].toString().toUtf8().size());
    caps.maximumNameBytes = qMax(1, gcs::maximumNameBytes - prefixBytes - (prefixBytes ? 1 : 0));
    caps.maximumObjectBytes = gcs::maximumObjectBytes;
    caps.encryptUnavailable.clear();
    caps.pageUnavailable.clear();
    // Signed URLs sign one object, so two-file split encryption only works with public links.
    caps.encryptSplit = destination.settings["linkMode"].toString() == QLatin1String("public");
    caps.deletionEffect = QStringLiteral(
        "Deletes only the uploaded Google Cloud Storage object generation if its generation and metageneration still match. "
        "Browser or CDN caches may keep serving it.");
    return caps;
}

QJsonObject GcsProvider::diagnosticSettings(const QJsonObject& settings) const {
    return gcs::diagnosticSettings(settings);
}

QString GcsProvider::serializationKey(const Destination& destination, const QJsonObject& object, const QString& candidate) const {
    return destination.settings["apiUrl"].toString() + QLatin1Char('/') + destination.settings["bucket"].toString() + QLatin1Char('/') +
           (object["key"].isString() ? object["key"].toString() : gcs::objectName(destination.settings, candidate));
}

Error GcsProvider::validateSettings(const QJsonObject& settings) const {
    return gcs::validateSettings(settings);
}

QJsonObject GcsProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error, bool* uncertain,
                              std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress,
                              DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) {
        error = {QStringLiteral("operation_cancelled"), QStringLiteral("put.gd is closing, so the request didn't start."), {}};
        return {};
    }
    if (auto e = gcs::validateSettings(destination.settings)) { error = e; return {}; }
    const auto credential = credentials_.cached(destination.profileId, destination.credentialReference);
    const auto serviceAccountJson = credential ? credential->values.value(gcs::serviceAccountKey()) : QString();
    if (serviceAccountJson.isEmpty()) { error = accessError(); return {}; }
    params["schemaVersion"] = 1;
    params["method"] = method;
    params["destination"] = destination.toJson();
    params["credentials"] = QJsonObject{{gcs::serviceAccountKey(), serviceAccountJson}};
    params["policy"] = QJsonObject{{"resumableThresholdBytes", double(policy_.resumableThresholdBytes)},
                                   {"chunkBytes", double(policy_.chunkBytes)}};
    ++active_;
    struct Release { std::atomic_int& count; ~Release() { --count; } } release{active_};
    const bool mutation = !QStringList{QStringLiteral("checkName"), QStringLiteral("stat"), QStringLiteral("reconcile"), QStringLiteral("refreshLink")}.contains(method);
    const auto ending = worker::unconfirmedEnding(method, mutation, QStringLiteral("the bucket"),
                                                  QStringLiteral(", so the file may already be uploaded. Select Retry upload to check before sending again."));
    const worker::ExchangePolicy policy{
        QStringLiteral("gcs"), QStringLiteral("Google Cloud Storage"), QStringLiteral("GCS"), QStringLiteral("gcs_transport_unknown"),
        QStringLiteral("Couldn't start the Google Cloud Storage helper. Reinstall put.gd."),
        QStringLiteral("The Google Cloud Storage helper stopped responding") + ending,
        QStringLiteral("The Google Cloud Storage helper exited without confirming the result") + ending,
        {QStringLiteral("upload"), QStringLiteral("remove"), QStringLiteral("testDestination")}, mutation, true};
    const auto perRequest = qMax(destination.settings["requestTimeoutMs"].toInt(600000),
                                 qMax(destination.settings["connectTimeoutMs"].toInt(10000), 30000));
    const auto final = worker::exchange(workerPath(), method, std::move(params), perRequest,
                                        policy, stopping_, error, uncertain, cancellation, progress, checkpoint, kill);
    if (error) return {};
    if (!final["ok"].toBool()) {
        error = parseError(final["error"].toObject());
        if (uncertain) *uncertain = final["uncertain"].toBool() && !definite(error.code);
        return final["result"].toObject();
    }
    if (uncertain) *uncertain = false;
    return final["result"].toObject();
}

void GcsProvider::checkName(const Destination& destination, const QString& candidate, std::function<void(NameCheck)> reply,
                            std::shared_ptr<std::atomic_bool> cancellation) {
    Error e;
    const auto r = call(QStringLiteral("checkName"), destination, {{"candidate", candidate}}, e, nullptr, cancellation);
    reply({e ? QStringLiteral("inconclusive") : r["status"].toString(QStringLiteral("inconclusive")),
           r["objectReference"].toObject(), r["concurrencyToken"].toString(), e});
}

void GcsProvider::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) {
    if (request.condition != QLatin1String("absent") && request.condition != QLatin1String("match")) {
        reply({QStringLiteral("failed"), {}, {QStringLiteral("unsupported_capability"),
               QStringLiteral("Unsupported upload precondition for Google Cloud Storage."), {}}});
        return;
    }
    Error e;
    bool uncertain = false;
    const auto r = call(QStringLiteral("upload"), request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate},
                         {"publicationId", request.publicationId}, {"condition", request.condition},
                         {"objectReference", request.objectReference}, {"concurrencyToken", request.concurrencyToken},
                         {"resume", request.resume}},
                        e, &uncertain, request.cancellation, request.progress, request.checkpoint);
    const auto status = r["status"].toString();
    if (status == QLatin1String("uploaded") && !e) {
        reply({QStringLiteral("uploaded"), StorageReceipt::fromJson(r["receipt"].toObject()), {}});
        return;
    }
    if (status == QLatin1String("collision")) {
        reply({QStringLiteral("collision"), {}, e});
        return;
    }
    reply({uncertain || status == QLatin1String("unknown") ? QStringLiteral("unknown") : QStringLiteral("failed"), {},
           e ? e : Error{QStringLiteral("gcs_failed"), QStringLiteral("Google Cloud Storage upload failed."), {}}});
}

void GcsProvider::stat(const StorageReceipt& receipt, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("stat"), receipt.destination, {{"receipt", receipt.toJson()}}, e);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void GcsProvider::statForRemoval(const StorageReceipt& receipt, std::shared_ptr<std::atomic_bool> kill,
                                 std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("stat"), receipt.destination, {{"receipt", receipt.toJson()}}, e, nullptr, {}, {}, {}, kill);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void GcsProvider::reconcile(const UploadRequest& request, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call(QStringLiteral("reconcile"), request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate},
                         {"publicationId", request.publicationId}, {"objectReference", request.objectReference}}, e);
    reply({e ? QStringLiteral("unknown") : r["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(r["receipt"].toObject()), e});
}

void GcsProvider::remove(const DeleteRequest& request, DurableCheckpoint checkpoint, std::function<void(DeleteResult)> reply) {
    Error e;
    bool uncertain = false;
    const auto r = call(QStringLiteral("remove"), request.receipt.destination,
                        {{"receipt", request.receipt.toJson()}, {"progress", request.progress}},
                        e, &uncertain, request.cancellation, {}, checkpoint, request.kill);
    auto status = r["status"].toString();
    if (status.isEmpty()) status = uncertain ? QStringLiteral("unknown") : QStringLiteral("failed");
    reply({status, r["progress"].toObject(), e});
}

void GcsProvider::abandonUpload(const Destination& destination, const QJsonObject& journal, std::function<void(Error)> reply) {
    if (!journal["uploadUri"].isString() || journal["uploadUri"].toString().isEmpty()) { reply({}); return; }
    Error e;
    call(QStringLiteral("abandon"), destination, {{"journal", journal}}, e);
    reply(e);
}

void GcsProvider::testDestination(const Destination& destination, DurableCheckpoint checkpoint,
                                  std::function<void(QJsonObject, Error)> reply) {
    Error e;
    const auto r = call(QStringLiteral("testDestination"), destination, {}, e, nullptr, {}, {}, checkpoint);
    reply(r, e);
}

void GcsProvider::refreshLink(const StorageReceipt& receipt, std::function<void(StatResult)> reply) {
    refreshLinkForCopy(receipt, {}, std::move(reply));
}

void GcsProvider::refreshLinkForCopy(const StorageReceipt& receipt, std::shared_ptr<std::atomic_bool> kill,
                                     std::function<void(StatResult)> reply) {
    Error e;
    const auto result = call(QStringLiteral("refreshLink"), receipt.destination, {{"receipt", receipt.toJson()}},
                             e, nullptr, {}, {}, {}, kill);
    reply({e ? QStringLiteral("unknown") : result["status"].toString(QStringLiteral("unknown")),
           StorageReceipt::fromJson(result["receipt"].toObject()), e});
}

void GcsProvider::unlockLinkCredentials(const StorageReceipt& receipt, std::function<void(Error)> reply) {
    credentials_.unlock(receipt.destination.profileId, receipt.destination.credentialReference, std::move(reply));
}
}
