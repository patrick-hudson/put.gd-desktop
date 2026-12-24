#include "GcsProvider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include "putgd/strings/storage.h"

namespace putgd {
namespace {
Error accessError(QJsonObject details) {
    const bool locked = details.value("reason").toString() == QLatin1String("unlock_required");
    if (!locked && !details.contains("reason")) details["reason"] = QStringLiteral("missing");
    return {QStringLiteral("credential_setup_required"),
            locked ? putgd::strings::storage::gcs_provider::credentials_destination_are_locked_missing()
                   : putgd::strings::storage::gcs_provider::credentials_destination_missing(),
            std::move(details)};
}
Error parseError(const QJsonObject& value) {
    return {value["code"].toString(QStringLiteral("gcs_failed")),
            value["message"].toString(putgd::strings::storage::gcs_provider::google_cloud_storage_request_failed()),
            value["details"].toObject()};
}
}

GcsProvider::GcsProvider(CredentialStore& credentials, gcs::UploadPolicy policy)
    : credentials_(credentials), policy_(policy) {}

GcsProvider::~GcsProvider() { shutdown(); }

void GcsProvider::shutdown() { stopping_ = true; pool_.shutdown(); }

QString GcsProvider::sessionScope(const Destination& destination) {
    const auto material = QJsonDocument(QJsonObject{
        {"profile", destination.profileId},
        {"credentials", destination.credentialReference},
        {"apiUrl", gcs::canonicalApiUrl(destination.settings)},
        {"bucket", destination.settings["bucket"]}}).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(material, QCryptographicHash::Sha256).toHex());
}

std::shared_ptr<void> GcsProvider::openSession(const Destination& destination) {
    return pool_.openSession(sessionScope(destination));
}

QString GcsProvider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_GCS_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_GCS_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_GCS_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath(QStringLiteral("putgd-gcs-worker"));
}

QJsonObject GcsProvider::diagnostics() const {
    return {{"activeHelpers", active_.load()}, {"retainedHelpers", pool_.retainedWorkers()}, {"protocolVersion", 1}};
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
    caps.deletionEffect = putgd::strings::storage::gcs_provider::deletes_only_the_uploaded_google();
    return caps;
}

QJsonObject GcsProvider::diagnosticSettings(const QJsonObject& settings) const {
    return gcs::diagnosticSettings(settings);
}

QString GcsProvider::serializationKey(const Destination& destination, const QJsonObject& object, const QString& candidate) const {
    return gcs::canonicalApiUrl(destination.settings) + QLatin1Char('/') + destination.settings["bucket"].toString() + QLatin1Char('/') +
           (object["key"].isString() ? object["key"].toString() : gcs::objectName(destination.settings, candidate));
}

Error GcsProvider::validateSettings(const QJsonObject& settings) const {
    return gcs::validateSettings(settings);
}

QJsonObject GcsProvider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error, bool* uncertain,
                              std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress,
                              DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill,
                              const Credentials* overrideCredentials) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) {
        error = {QStringLiteral("operation_cancelled"), putgd::strings::storage::common::put_gd_is_closing_so(), {}};
        return {};
    }
    if (auto e = gcs::validateSettings(destination.settings)) { error = e; return {}; }
    const auto credential = overrideCredentials ? std::optional<Credentials>(*overrideCredentials) : credentials_.cached(destination.profileId, destination.credentialReference);
    const auto serviceAccountJson = credential ? credential->values.value(gcs::serviceAccountKey()) : QString();
    if (serviceAccountJson.isEmpty()) { error = accessError(overrideCredentials ? QJsonObject{{"reason", "incomplete"}} : credentials_.notLoaded(destination.profileId, destination.credentialReference)); return {}; }
    params["schemaVersion"] = 1;
    params["method"] = method;
    params["destination"] = destination.toJson();
    params["credentials"] = QJsonObject{{gcs::serviceAccountKey(), serviceAccountJson}};
    params["policy"] = QJsonObject{{"resumableThresholdBytes", double(policy_.resumableThresholdBytes)},
                                   {"chunkBytes", double(policy_.chunkBytes)}};
    ++active_;
    struct Release { std::atomic_int& count; ~Release() { --count; } } release{active_};
    const bool mutation = !QStringList{QStringLiteral("checkName"), QStringLiteral("stat"), QStringLiteral("reconcile"), QStringLiteral("refreshLink")}.contains(method);
    const auto helper = putgd::strings::storage::brand::google_cloud_storage();
    const auto unconfirmed = [&](worker::Unconfirmed how, const QString& upload) {
        return worker::unconfirmedMessage(how, helper, method, mutation, worker::Place::Bucket, {}, upload);
    };
    const worker::ExchangePolicy policy{
        QStringLiteral("gcs"), helper, QStringLiteral("GCS"), QStringLiteral("gcs_transport_unknown"),
        putgd::strings::storage::exchange::start_installation(helper),
        unconfirmed(worker::Unconfirmed::Stalled, putgd::strings::storage::exchange::stalled_upload_bucket(helper)),
        unconfirmed(worker::Unconfirmed::Exited, putgd::strings::storage::exchange::exited_upload_bucket(helper)),
        {QStringLiteral("upload"), QStringLiteral("remove"), QStringLiteral("testDestination")}, mutation, true, method == "upload" ? strings::storage::recovery::check_before_resending() : QString{}};
    const auto perRequest = qMax(destination.settings["requestTimeoutMs"].toInt(600000),
                                 qMax(destination.settings["connectTimeoutMs"].toInt(10000), 30000));
    const auto scopeKey = sessionScope(destination);
    const auto workerIdentity = QString::fromLatin1(QCryptographicHash::hash(
        (scopeKey + QLatin1Char('\0') + serviceAccountJson).toUtf8(), QCryptographicHash::Sha256).toHex());
    const auto evictionKey = QString::fromLatin1(QCryptographicHash::hash(
        (destination.profileId + QLatin1Char('\0') +
         QString::fromUtf8(QJsonDocument(destination.credentialReference).toJson(QJsonDocument::Compact))).toUtf8(),
        QCryptographicHash::Sha256).toHex());
    const bool allowKeep = method != QLatin1String("testDestination");
    const auto final = pool_.exchange(workerPath(), method, std::move(params), perRequest,
                                      policy, stopping_, error, uncertain, scopeKey, workerIdentity, evictionKey,
                                      allowKeep, cancellation, progress, checkpoint, kill);
    if (error) return {};
    if (!final["ok"].toBool()) {
        error = parseError(final["error"].toObject());
        if (uncertain) *uncertain = final["uncertain"].toBool();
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
               putgd::strings::storage::gcs::unsupported_upload_precondition_google_cloud(), {}}});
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
           e ? e : Error{QStringLiteral("gcs_failed"), putgd::strings::storage::gcs_provider::google_cloud_storage_upload_failed(), {}}});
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
    if (!journal["uploadId"].isString() || journal["uploadId"].toString().isEmpty()) { reply({}); return; }
    Error e;
    call(QStringLiteral("abandon"), destination, {{"journal", journal}}, e);
    reply(e);
}

void GcsProvider::testDestination(const Destination& destination, DurableCheckpoint checkpoint,
                                  std::function<void(QJsonObject, Error)> reply,
                                  std::shared_ptr<std::atomic_bool> cancellation,
                                  std::optional<Credentials> overrideCredentials) {
    Error e;
    const auto r = call(QStringLiteral("testDestination"), destination, {}, e, nullptr, std::move(cancellation), {}, checkpoint, {},
                        overrideCredentials ? &*overrideCredentials : nullptr);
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
