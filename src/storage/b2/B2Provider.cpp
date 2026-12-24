#include "B2Provider.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include "putgd/strings/storage.h"
namespace putgd {
namespace {
Error accessError(QJsonObject details) {
    const bool locked = details.value("reason").toString() == QLatin1String("unlock_required");
    if (!locked && !details.contains("reason")) details["reason"] = QStringLiteral("missing");
    return {"credential_setup_required",
            locked ? putgd::strings::storage::b2_provider::credentials_destination_are_locked_missing()
                   : putgd::strings::storage::b2_provider::credentials_destination_missing(),
            std::move(details)};
}
Error parseError(const QJsonObject& value) { return {value["code"].toString("b2_failed"), value["message"].toString(putgd::strings::storage::b2_provider::backblaze_b2_request_failed()), value["details"].toObject()}; }
// Errors the worker reports before any request that could change B2.
bool definite(const QString& code) {
    static const QStringList codes{"b2_settings_invalid", "b2_protocol", "b2_authentication_failed", "b2_key_restricted", "b2_bucket_not_found",
                                   "b2_name_check_required", "b2_name_invalid", "unsupported_capability", "artifact_invalid", "artifact_changed",
                                   "b2_plan_invalid", "credential_setup_required", "b2_bucket_private"};
    return codes.contains(code);
}
}
B2Provider::B2Provider(CredentialStore& credentials, b2::UploadPolicy policy) : credentials_(credentials), policy_(policy) {}
B2Provider::~B2Provider() { stopping_ = true; pool_.shutdown(); }
QString B2Provider::sessionScope(const Destination& destination) {
    const auto material = QJsonDocument(QJsonObject{
        {"profile", destination.profileId},
        {"credentials", destination.credentialReference},
        {"apiUrl", destination.settings["apiUrl"]},
        {"bucket", destination.settings["bucket"]}}).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(material, QCryptographicHash::Sha256).toHex());
}
std::shared_ptr<void> B2Provider::openSession(const Destination& destination) {
    return pool_.openSession(sessionScope(destination));
}
QString B2Provider::workerPath() {
    const auto app = QDir::cleanPath(QCoreApplication::applicationDirPath());
#ifdef PUTGD_B2_BUILD_APP_DIR
    if (app == QString::fromUtf8(PUTGD_B2_BUILD_APP_DIR)) return QString::fromUtf8(PUTGD_B2_WORKER_PATH);
#endif
    return QDir(app).absoluteFilePath("putgd-b2-worker");
}
QJsonObject B2Provider::diagnostics() const { return {{"activeHelpers", active_.load()}, {"retainedHelpers", pool_.retainedWorkers()}, {"protocolVersion", 1}}; }
ProviderCapabilities B2Provider::capabilities(const Destination& destination) const {
    ProviderCapabilities caps;
    // No conditional create in B2: the worker checks the name's versions before the
    // upload and removes its own version when another appeared meanwhile (#282).
    caps.conditionalCreate = true;
    caps.versionAddressing = true;
    caps.stat = true;
    caps.remove = true;
    caps.urls = true;
    caps.maximumNameBytes = b2::maximumNameBytes - 1 - int(destination.settings["objectPrefix"].toString().toUtf8().size());
    caps.maximumObjectBytes = b2::maximumFileBytes;
    // An authorized link's token is in its query, which a page's relative ./NAME.bin drops.
    caps.encryptUnavailable.clear();
    caps.pageUnavailable.clear();
    caps.encryptSplit = destination.settings["linkMode"].toString() == QLatin1String("public");
    caps.deletionEffect = putgd::strings::storage::b2_provider::deletes_exactly_the_uploaded_b2();
    return caps;
}
QString B2Provider::serializationKey(const Destination& destination, const QJsonObject& object, const QString& candidate) const {
    return destination.settings["apiUrl"].toString() + "/" + destination.settings["bucket"].toString() + "/" +
           (object["key"].isString() ? object["key"].toString() : b2::fileName(destination.settings, candidate));
}
Error B2Provider::validateSettings(const QJsonObject& settings) const { return b2::validateSettings(settings); }

QJsonObject B2Provider::call(const QString& method, const Destination& destination, QJsonObject params, Error& error, bool* uncertain,
                             std::shared_ptr<std::atomic_bool> cancellation, std::function<void(const UploadProgress&)> progress,
                             DurableCheckpoint checkpoint, std::shared_ptr<std::atomic_bool> kill, std::function<int()> lanes,
                             const Credentials* overrideCredentials) {
    if (uncertain) *uncertain = false;
    if (stopping_.load()) { error = {"operation_cancelled", putgd::strings::storage::common::put_gd_is_closing_so(), {}}; return {}; }
    if (auto e = b2::validateSettings(destination.settings)) { error = e; return {}; }
    const auto credential = overrideCredentials ? std::optional<Credentials>(*overrideCredentials) : credentials_.cached(destination.profileId, destination.credentialReference);
    if (!credential || credential->accessKey.isEmpty() || credential->secretKey.isEmpty()) { error = accessError(overrideCredentials ? QJsonObject{{"reason", "incomplete"}} : credentials_.notLoaded(destination.profileId, destination.credentialReference)); return {}; }
    params["schemaVersion"] = 1;
    params["method"] = method;
    params["destination"] = destination.toJson();
    params["credentials"] = QJsonObject{{"keyId", credential->accessKey}, {"applicationKey", credential->secretKey}};
    // A B2 authorization token lasts 24 hours; one reused for up to 12 is renewed by the worker if B2 says it expired.
    const auto sessionKey = destination.profileId + '\n' + QJsonDocument(destination.credentialReference).toJson(QJsonDocument::Compact) + '\n' +
        QCryptographicHash::hash((credential->accessKey + ':' + credential->secretKey).toUtf8(), QCryptographicHash::Sha256).toHex() + '\n' +
        destination.settings["apiUrl"].toString() + '\n' + destination.settings["bucket"].toString();
    constexpr qint64 sessionLifetimeMs = 12LL * 3600 * 1000;
    if (method != "testDestination") {
        std::lock_guard lock(sessionsMutex_);
        const auto found = sessions_.constFind(sessionKey);
        if (found != sessions_.cend() && found->age.isValid() && !found->age.hasExpired(sessionLifetimeMs)) params["session"] = found->value;
    }
    ++active_;
    struct Release { std::atomic_int& count; ~Release() { --count; } } release{active_};
    // Reconcile and refreshLink only read the bucket (a download authorization changes nothing in it).
    const bool mutation = !QStringList{"checkName", "stat", "reconcile", "refreshLink"}.contains(method);
    const auto helper = putgd::strings::storage::brand::backblaze_b2();
    const auto unconfirmed = [&](worker::Unconfirmed how, const QString& upload) {
        return worker::unconfirmedMessage(how, helper, method, mutation, worker::Place::Bucket, {}, upload);
    };
    const worker::ExchangePolicy policy{"b2", "B2", "B2", "b2_transport_unknown",
        putgd::strings::storage::exchange::start_installation(helper),
        unconfirmed(worker::Unconfirmed::Stalled, putgd::strings::storage::exchange::stalled_upload_bucket(helper)),
        unconfirmed(worker::Unconfirmed::Exited, putgd::strings::storage::exchange::exited_upload_bucket(helper)),
        {"upload", "remove", "testDestination"}, mutation, true, method == "upload" ? strings::storage::recovery::check_before_resending() : QString{}};
    // File data has no request timeout (#1782), only the worker's stall limit: never cut a worker
    // while one of its requests may still be inside that limit.
    const auto perRequest = qMax(destination.settings["requestTimeoutMs"].toInt(600000), qMax(destination.settings["connectTimeoutMs"].toInt(10000), 30000));
    const auto sentSession = params.value("session").toObject();
    const auto scopeKey = sessionScope(destination);
    const auto workerIdentity = QString::fromLatin1(QCryptographicHash::hash(sessionKey.toUtf8(), QCryptographicHash::Sha256).toHex());
    const auto evictionKey = QString::fromLatin1(QCryptographicHash::hash(
        (destination.profileId + '\n' + QJsonDocument(destination.credentialReference).toJson(QJsonDocument::Compact)).toUtf8(),
        QCryptographicHash::Sha256).toHex());
    const bool allowKeep = method != QLatin1String("testDestination");
    const auto final = pool_.exchange(workerPath(), method, std::move(params), perRequest,
                                      policy, stopping_, error, uncertain, scopeKey, workerIdentity, evictionKey,
                                      allowKeep, cancellation, progress, checkpoint, kill, std::move(lanes));
    auto result = final["result"].toObject();
    const auto session = result.take("session").toObject();
    if (!overrideCredentials) {
        // Kept only after a request that worked: any failure, an authorization one included, drops it.
        std::lock_guard lock(sessionsMutex_);
        if (error || !final["ok"].toBool() || session.isEmpty()) sessions_.remove(sessionKey);
        else if (sentSession != session) {
            if (sessions_.size() >= 32) sessions_.clear();
            Session kept{session, {}};
            kept.age.start();
            sessions_.insert(sessionKey, kept);
        }
    }
    if (error) return {};
    if (!final["ok"].toBool()) {
        error = parseError(final["error"].toObject());
        if (uncertain) *uncertain = final["uncertain"].toBool() && !definite(error.code);
        return result;
    }
    if (uncertain) *uncertain = false;
    return result;
}
void B2Provider::checkName(const Destination& destination, const QString& candidate, std::function<void(NameCheck)> reply, std::shared_ptr<std::atomic_bool> cancellation) {
    Error e;
    const auto r = call("checkName", destination, {{"candidate", candidate}}, e, nullptr, cancellation);
    reply({e ? "inconclusive" : r["status"].toString("inconclusive"), r["objectReference"].toObject(), r["concurrencyToken"].toString(), e});
}
void B2Provider::upload(const UploadRequest& request, std::function<void(UploadResult)> reply) {
    if (request.condition != "absent") {
        reply({"failed", {}, {"unsupported_capability", putgd::strings::storage::common::replace_unsupported(putgd::strings::storage::brand::backblaze_b2()), {}}});
        return;
    }
    // A new large upload starts with a part plan; an existing journal keeps its own.
    auto resume = request.resume;
    if (resume.isEmpty())
        if (const auto part = b2::partBytes(request.artifact.bytes, policy_)) resume = {{"schemaVersion", 1}, {"partBytes", double(part)}};
    // A large file borrows idle upload slots for extra parts (#1792), at most one per
    // part beyond the first and three in all; the resident takes them back when a file waits.
    std::function<int()> lanes;
    const auto planned = qint64(resume["partBytes"].toDouble());
    if (request.extraLanes && planned > 0 && b2::partCount(request.artifact.bytes, planned) > 1) {
        const int wanted = int(qMin<qint64>(b2::maximumPartLanes - 1, b2::partCount(request.artifact.bytes, planned) - 1));
        lanes = [extra = request.extraLanes, wanted] { return qBound(0, extra(wanted), wanted); };
    }
    Error e;
    bool uncertain = false;
    const auto r = call("upload", request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate}, {"publicationId", request.publicationId},
                         {"condition", request.condition}, {"objectReference", request.objectReference}, {"resume", resume}},
                        e, &uncertain, request.cancellation, request.progress, request.checkpoint, {}, std::move(lanes));
    const auto status = r["status"].toString();
    if (status == "uploaded" && !e) { reply({"uploaded", StorageReceipt::fromJson(r["receipt"].toObject()), {}}); return; }
    if (status == "collision") { reply({"collision", {}, e}); return; }
    reply({uncertain || status == "unknown" ? "unknown" : "failed", {}, e ? e : Error{"b2_failed", putgd::strings::storage::b2_provider::backblaze_b2_upload_failed(), {}}});
}
void B2Provider::stat(const StorageReceipt& receipt, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call("stat", receipt.destination, {{"receipt", receipt.toJson()}}, e);
    reply({e ? "unknown" : r["status"].toString("unknown"), StorageReceipt::fromJson(r["receipt"].toObject()), e});
}
void B2Provider::statForRemoval(const StorageReceipt& receipt, std::shared_ptr<std::atomic_bool> kill, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call("stat", receipt.destination, {{"receipt", receipt.toJson()}}, e, nullptr, {}, {}, {}, kill);
    reply({e ? "unknown" : r["status"].toString("unknown"), StorageReceipt::fromJson(r["receipt"].toObject()), e});
}
void B2Provider::reconcile(const UploadRequest& request, std::function<void(StatResult)> reply) {
    Error e;
    const auto r = call("reconcile", request.destination,
                        {{"artifact", request.artifact.toJson()}, {"candidate", request.candidate}, {"publicationId", request.publicationId},
                         {"objectReference", request.objectReference}}, e);
    reply({e ? "unknown" : r["status"].toString("unknown"), StorageReceipt::fromJson(r["receipt"].toObject()), e});
}
void B2Provider::remove(const DeleteRequest& request, DurableCheckpoint checkpoint, std::function<void(DeleteResult)> reply) {
    Error e;
    bool uncertain = false;
    const auto r = call("remove", request.receipt.destination, {{"receipt", request.receipt.toJson()}, {"progress", request.progress}}, e, &uncertain,
                        request.cancellation, {}, checkpoint, request.kill);
    auto status = r["status"].toString();
    if (status.isEmpty()) status = uncertain ? "unknown" : "failed";
    reply({status, r["progress"].toObject(), e});
}
void B2Provider::abandonUpload(const Destination& destination, const QJsonObject& journal, std::function<void(Error)> reply) {
    if (!journal["uploadId"].isString()) { reply({}); return; }
    Error e;
    call("abandon", destination, {{"journal", journal}}, e);
    reply(e);
}
void B2Provider::testDestination(const Destination& destination, DurableCheckpoint checkpoint, std::function<void(QJsonObject, Error)> reply,
                                 std::optional<Credentials> overrideCredentials) {
    Error e;
    const auto r = call("testDestination", destination, {}, e, nullptr, {}, {}, checkpoint, {}, {}, overrideCredentials ? &*overrideCredentials : nullptr);
    reply(r, e);
}
}

namespace putgd {
void B2Provider::refreshLink(const StorageReceipt& receipt, std::function<void(StatResult)> reply) {refreshLinkForCopy(receipt,{},std::move(reply));}
void B2Provider::refreshLinkForCopy(const StorageReceipt& receipt, std::shared_ptr<std::atomic_bool> kill, std::function<void(StatResult)> reply) {
    Error e;const auto result=call("refreshLink",receipt.destination,{{"receipt",receipt.toJson()}},e,nullptr,{},{},{},kill);
    reply({e?"unknown":result["status"].toString("unknown"),StorageReceipt::fromJson(result["receipt"].toObject()),e});
}
}

namespace putgd {
void B2Provider::unlockLinkCredentials(const StorageReceipt& receipt,std::function<void(Error)> reply) {
    credentials_.unlock(receipt.destination.profileId,receipt.destination.credentialReference,std::move(reply));
}
}
