#pragma once
#include "StorageReceipt.h"
#include "ArtifactStore.h"
#include <functional>
#include <memory>
#include <atomic>
#include <QHash>
#include <QMap>
#include <QStringList>
#include <optional>
#include "putgd/strings/core.h"
namespace putgd {
// The sentence that gives a destination's size limit: "Catbox accepts .mp4 files up to 200 MB." An empty
// label says "This destination"; an empty extension says "files", for the limit every file has.
QString acceptsUpTo(const QString& label,const QString& extension,qint64 limit);
struct ProviderCapabilities {
 bool conditionalCreate=false,conditionalReplace=false,conditionalDelete=false,versionAddressing=false,stat=false,remove=false;
 bool urls=false;
 int maximumNameBytes=255;
 QString deletionEffect;
 bool sharing=false,privateUploads=false;
 // Largest object the provider accepts in one upload; zero when it reports no
 // fixed limit (a server may still refuse a file for quota or plan reasons).
 qint64 maximumObjectBytes=0;
 // What a destination takes, by file name, for hosts with their own rules (Catbox, Litterbox;
 // an image-only host lists its image types). Extensions are lowercase without the dot, and
 // one ending in '*' matches every extension it starts ("doc*": .doc, .docx, .docm).
 // refusedTypes: never taken. acceptedTypes: the only ones taken; empty takes any.
 // typeMaximumBytes: a lower limit than maximumObjectBytes for some types (Catbox: gif).
 QStringList refusedTypes,acceptedTypes;
 QMap<QString,qint64> typeMaximumBytes;
 // The largest file of this name the destination takes; zero when it has no limit.
 qint64 maximumBytesFor(const QString& fileName) const;
 // Why a file of this name and size can't go to the destination `label` names (its
 // label as the user knows it, or empty for "This destination"); empty when it can.
 // Every surface that offers an upload asks this one rule, before anything is sent.
 Error fileProblem(const QString& fileName,qint64 bytes,const QString& label={}) const;
 // Whether the destination has any rule fileProblem applies.
 bool hasFileRules() const {return maximumObjectBytes>0||!refusedTypes.isEmpty()||!acceptedTypes.isEmpty()||!typeMaximumBytes.isEmpty();}
 // The server names what it stores (a custom HTTP uploader, #1361): the proposed name
 // is only sent along, the collision policy does not apply, and an upload whose
 // outcome is unknown cannot be checked, so an explicit Retry sends it again.
 bool serverNamesObjects=false;
 // Deletion goes through a reference the upload itself returned and addresses exactly
 // that upload, so it needs no stat, precondition or version.
 bool referenceDelete=false;
 // The provider checks the key itself before it reports a collision or ends an uncertain
 // upload, and its answer stands: History neither checks the key again after the upload
 // nor before a Retry of an upload the provider journaled (S3, #1627).
 bool settlesUploads=false;
 // Why this recorded upload cannot be deleted, when remove is false for it alone.
 QString removeUnavailable;
 // Encrypted links (#2079): why an encrypted page can't be uploaded here, in one sentence; empty
 // when it can (the destination's Test check still decides). encryptSplit: the two-file form
 // also works, a page and its data file side by side under one public Link address, which
 // per-file presigned or authorized links can't give.
 QString encryptUnavailable=putgd::strings::core::storage_provider::destination_type_doesnt_support_encrypted();
 bool encryptSplit=false;
 // Share as one page (#2179): why this destination type can never show a put.gd page, in one sentence; empty
 // when it can (the destination's Test check still decides). Separate from encryptUnavailable, which is about encryption.
 QString pageUnavailable=putgd::strings::core::storage_provider::destination_type_cant_show_put();
 bool previewDownload=false;
 // Whether a recorded object can be deleted without risking another object.
 bool safeRemoval() const {return remove&&!deletionEffect.isEmpty()&&(referenceDelete||(stat&&(conditionalDelete||versionAddressing)));}
 QJsonObject toJson() const;
};
struct NameCheck {
 QString status; // absent, present, inconclusive
 QJsonObject objectReference;
 QString concurrencyToken;
 Error error;
};
// Informational provider byte counters, never publication/ownership evidence.
// Total must use the same accounting as transferred bytes; unknown totals stay
// absent. Retries may reduce the current counter. Reports stop before completion.
struct UploadProgress {
 QString phase="uploading"; // preparing, uploading, finalizing
 std::optional<qint64> bytesTransferred,bytesTotal;
 bool valid() const;
 QJsonObject toJson() const;
 static std::optional<UploadProgress> fromJson(const QJsonObject&);
};
struct UploadRequest {
 Destination destination; Artifact artifact;
 QString candidate,publicationId,condition; // absent or match
 QJsonObject objectReference;
 QString concurrencyToken;
 std::shared_ptr<std::atomic_bool> cancellation;
 std::function<void(const UploadProgress&)> progress={};
 std::optional<int> requestTimeoutMs={}; // Attempt budget; accepted destination identity stays unchanged.
 // Opaque adapter-owned journal of a resumable upload (for example an S3
 // multipart upload ID), last acknowledged through `checkpoint`. Empty starts fresh.
 QJsonObject resume={};
 // A resumable upload awaits this durable acknowledgement before it relies on
 // remote state it created; an empty journal means none remains to resume or abort.
 std::function<void(const QJsonObject&,std::function<void(Error)>)> checkpoint={};
 // How many extra requests a resumable upload may run beside its own right now:
 // upload slots other files leave idle (#174). The adapter polls it with the most
 // it could use; the answer can drop to zero at any time, and the upload then lets
 // its requests in flight finish and starts no more beyond it.
 std::function<int(int wanted)> extraLanes={};
 // Informational per-request records for diagnostics (#148): bounded fields only,
 // never names, object keys, URLs, credentials or payload. "event" is "part" (one
 // successful part request, kept with debug logging) or "complete".
 std::function<void(const QJsonObject&)> trace={};
 // The operation makes a share link for this file as soon as it is uploaded. A provider
 // whose link costs local work may do that work while the file is in transit.
 bool linkFollows=false;
 // Explicit per-item publication intent: true when this file is uploaded privately (no share
 // link requested), false when a share link will be created, unset for direct callers that
 // defer to the destination's default sharing setting.
 std::optional<bool> privateUpload={};
};
struct UploadResult { QString status; StorageReceipt receipt; Error error; }; // uploaded, collision, failed, unknown
struct StatResult { QString status; StorageReceipt receipt; Error error; }; // own, foreign, missing, unknown
struct DeleteRequest {
 QString id; StorageReceipt receipt;
 QJsonObject progress;
 std::shared_ptr<std::atomic_bool> cancellation;
 // Quit (#1602): the helper process doing this deletion is killed at once, with no
 // cancel exchange, so it sends nothing more. A request it had sent may or may not have
 // reached the server: the result is unknown, with the last acknowledged progress kept.
 std::shared_ptr<std::atomic_bool> kill={};
};
struct DeleteResult { QString status; QJsonObject progress; Error error; }; // removed, missing, changed, failed, unknown, hidden_version_retained
// A driver must await a successful durable checkpoint callback BEFORE the associated
// destructive network step. Progress is versioned opaque adapter-owned data.
using DurableCheckpoint=std::function<void(const QJsonObject&,std::function<void(Error)>)>;
struct ShareRequest {
 QString id,action; // create, revoke, inspect
 StorageReceipt receipt;
 QJsonObject options,progress; // non-secret options and opaque driver progress
 std::shared_ptr<std::atomic_bool> cancellation;
};
struct ShareResult {
 QString status; StorageReceipt receipt; QJsonObject progress; Error error;
 // The provider-confirmed link expiry (ISO 8601 UTC), also once it has passed; empty when none.
 QString expiresAt={};
};
bool shareResultMatchesReceipt(const ShareResult&,const StorageReceipt&);
class StorageProvider {
public:
 virtual ~StorageProvider()=default;
 // Explicit recovery only. Write to a fresh path in the caller's private temporary directory.
 virtual Error downloadPreviewSource(const StorageReceipt&,const Artifact&,std::shared_ptr<std::atomic_bool>){
  return {"unsupported_capability",putgd::strings::core::storage_provider::preview_download_unavailable(),{}};
 }
 // Explicit user action only: never called by refreshLink or background history reads.
 virtual void unlockLinkCredentials(const StorageReceipt&,std::function<void(Error)> reply) {reply({"link_refresh_unsupported",putgd::strings::core::storage_provider::no_saved_link_credentials_are(),{}});}
 // Copy Link's renewal of an expiring link. A provider whose renewal runs in a helper
 // kills it when `kill` is set (quit, #1602) and answers unknown: the recorded link stays.
 virtual void refreshLinkForCopy(const StorageReceipt& receipt,std::shared_ptr<std::atomic_bool> /*kill*/,std::function<void(StatResult)> reply) {refreshLink(receipt,std::move(reply));}
 // Explicit copy-time renewal. Implementations use only this saved receipt and cached credentials.
 virtual void refreshLink(const StorageReceipt& receipt,std::function<void(StatResult)> reply) {
  reply({"unknown",receipt,{"link_refresh_unsupported",putgd::strings::core::storage_provider::provider_cannot_refresh_an_expiring(),{}}});
 }
 // True when uploads reliably report preparing/uploading/finalizing phases.
 // Such uploads become active only upon uploading/finalizing; telemetry remains optional.
 virtual bool reportsUploadProgress() const { return false; }
 virtual bool reconcilesDeleteProgress() const { return false; }
 // How many requests the provider runs at once for one destination. One means the
 // destination takes a single request at a time (Proton locks its account), so an
 // operation holds it for all of its provider work; more lets uploads overlap.
 virtual int maximumConcurrentRequests(const Destination&) const { return 1; }
 // Lets the provider keep what it can reuse between one operation's requests to this
 // destination (Proton: one signed-in helper for the name check, upload and link) until
 // the handle is released. Requests made on the calling thread meanwhile use it. Release
 // the handle on that thread; a provider with nothing to keep returns none. A provider that
 // runs requests in parallel may keep it for its requests from any thread (S3 keeps its
 // workers and their connections until every handle is released).
 virtual std::shared_ptr<void> openSession(const Destination&) { return {}; }
 // A hint that requests to this destination are about to follow: an action that uploads
 // there was just invoked. The provider may get ready ahead of them (Proton starts and
 // signs in a helper). Never waits, and is callable from any thread; whatever it readied
 // and no request used ends when the handle is released.
 virtual std::shared_ptr<void> anticipate(const Destination&) { return {}; }
 // Providers may adopt longer execution budgets on explicit retry, without changing destination identity.
 virtual std::optional<int> retryRequestTimeout(const Destination&,const QJsonObject&) const { return {}; }
 virtual QString defaultPublicationMode(const Destination&) const { return "share"; }
 // Captures provider-specific non-secret binding metadata when an upload operation accepts
 // a destination (kept in Destination::binding across queues, renames, and retries). Returns
 // an error to refuse acceptance when required destination binding cannot be established.
 virtual Error bindAcceptedDestination(Destination&) const { return {}; }
 virtual void share(const ShareRequest& request,DurableCheckpoint,std::function<void(ShareResult)> reply) {
  reply({"unsupported",request.receipt,{}, {"sharing_unsupported",putgd::strings::core::storage_provider::provider_cannot_create_revoke_share(),{}}});
 }
 // Bounded non-secret resource counters only; no settings, payloads or credentials.
 virtual QJsonObject diagnostics() const { return {}; }
 virtual ProviderCapabilities capabilities(const Destination&) const=0;
 // The capabilities of one recorded upload, for a provider where they depend on
 // what that upload returned (its deletion URL) and not on the destination alone.
 virtual ProviderCapabilities receiptCapabilities(const StorageReceipt& receipt) const { return capabilities(receipt.destination); }
 // A profile's settings as a diagnostics package may carry them. Settings hold no
 // credentials; a provider whose settings carry free-form values drops those too.
 virtual QJsonObject diagnosticSettings(const QJsonObject& settings) const { return settings; }
 virtual QString serializationKey(const Destination&,const QJsonObject& objectReference,const QString& candidate) const=0;
 virtual Error validateSettings(const QJsonObject&) const=0;
 // Saved settings that met an earlier version's rules: they still load and can be
 // fixed in Settings. New settings and new uploads use validateSettings.
 virtual Error validateStoredSettings(const QJsonObject& settings) const { return validateSettings(settings); }
 virtual Error validateCredentials(const QJsonObject&) const { return {}; }
 // A cancelled name check must stop queued/in-flight work and complete promptly.
 // It is read-only: an inconclusive/cancelled result never reserves a target.
 virtual void checkName(const Destination&,const QString&,std::function<void(NameCheck)>, std::shared_ptr<std::atomic_bool> cancellation = {})=0;
 virtual void upload(const UploadRequest&,std::function<void(UploadResult)>)=0;
 virtual void stat(const StorageReceipt&,std::function<void(StatResult)>)=0;
 // The identity check before a deletion. A provider whose check runs in a helper kills it
 // when `kill` is set (quit, #1602) and answers unknown.
 virtual void statForRemoval(const StorageReceipt& receipt,std::shared_ptr<std::atomic_bool> /*kill*/,std::function<void(StatResult)> reply) {stat(receipt,std::move(reply));}
 virtual void reconcile(const UploadRequest&,std::function<void(StatResult)>)=0;
 virtual void remove(const DeleteRequest&,DurableCheckpoint,std::function<void(DeleteResult)>)=0;
 // Removes the remote state a failed upload's journal (UploadRequest::resume) still
 // holds, such as an S3 multipart upload's parts, once no Retry can resume it (#146).
 // Best effort; an empty error means nothing of it remains.
 virtual void abandonUpload(const Destination&,const QJsonObject& /*journal*/,std::function<void(Error)> reply) {reply({});}
};
class ProviderRegistry {
public:
 void add(const QString&,std::shared_ptr<StorageProvider>);
 std::shared_ptr<StorageProvider> find(const QString&) const;
 Error validate(const QString&,const QJsonObject&) const;
 Error validateStored(const QString&,const QJsonObject&) const;
 Error validateCredentials(const QString&,const QJsonObject&) const;
 QJsonObject capabilities() const;
 QJsonObject diagnostics() const;
private: QHash<QString,std::shared_ptr<StorageProvider>> providers_;
};
}
