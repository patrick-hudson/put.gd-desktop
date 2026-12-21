#pragma once
#include "ArtifactStore.h"
#include "LocalArchive.h"
#include "StorageProvider.h"
#include <QJsonArray>
namespace putgd {
struct OperationItem {
 Artifact artifact; QString uploadStatus="stored",candidate,condition,concurrencyToken,publicationId;
 QJsonObject objectReference;
 StorageReceipt receipt; LocalCopy local;
 QString remoteStatus="not_requested";
 QString shareStatus="not_requested";
 QString shareIntent; // pending explicit create; inspection must not erase it
 QJsonObject shortening; // Optional delivery result, separate from the provider receipt.
 QJsonObject shareIntentOptions; // non-secret options of that original intent
 Error error;
 QString phase;std::optional<UploadProgress> uploadProgress;
 // The provider's last acknowledged resumable-upload journal (UploadRequest::resume).
 // Durable but private: never part of publicJson().
 QJsonObject uploadJournal;
 // Encrypted links (#2079). Empty when the upload wasn't to be encrypted. Otherwise:
 //  status   "encrypted" (a file that can't be encrypted fails before anything is sent, and stays unencrypted here)
 //  form     "inline" (one page) or "split" (the page and a data file beside it)
 //  key      the link fragment "v1.<43 chars>", a bearer secret kept with History's links;
 //           empty with keyForgotten true after Forget key
 //  passphrase  true when the link also needs a passphrase (never the passphrase itself)
 //  page     the encrypted page's private artifact, which is what uploads under `candidate`
 //  data     split form only: {artifact, candidate, uploadStatus, receipt, objectReference,
 //           condition, concurrencyToken, publicationId, uploadJournal, error}
 // Retry uploads these same files, so a link already shared keeps working.
 QJsonObject encrypt;
 // Share as one page (#2179): set only on a page operation's one item. Its artifact is the page's plaintext
 // bundle; the built page (viewer and data element) is `file`, which uploads under `candidate`.
 //  manifest  the page's manifest {v, title, items:[{name, type, size, caption}]}
 //  items     each item's source, in order: {historyId, operationId, sha256, bytes, name, type, caption,
 //            covered?, path? (a covered copy's private file in this operation's folder), pageSource?}
 //  encrypted whether the page was built encrypted (never true for a plain page)
 //  contentBytes  the bundle's bytes (4 + manifest + items); pageBytes the built page's, once built
 //  file      the built page's private artifact (also encrypt.page when encrypted)
 //  draft     the composer draft it was shared from, for Edit page
 //  built     set once a build finished: a Retry sends that file and never builds again
 //  draftReturned, sharedAgain, secondCopy: what History says about it
 QJsonObject page;
 bool isPage() const {return !page.isEmpty();}
 bool encrypted() const {return encrypt.value("status")==QLatin1String("encrypted");}
 // What uploads under `candidate`: the encrypted page, a page's built file, or the file itself.
 Artifact uploadArtifact() const;
 // The link to copy: the destination's link, with the key after # when encrypted.
 QString link() const;
 // The same for a History record's data (its receipt and encrypt).
 static QString recordLink(const QJsonObject& record);
 // #2179: a page's public form: private paths and the draft left out, `file` replaced by `built` (the built page
 // is still on disk, so a Retry sends it). Read the private paths before calling this.
 static QJsonObject publicPage(QJsonObject page);
 QJsonObject toJson() const;
 static OperationItem fromJson(const QJsonObject&);
 UploadRequest uploadRequest(const Destination&,std::optional<int> requestTimeoutMs={}) const;
 bool linkAvailable() const;
 // Whether a put.gd page (encrypted link or album) at this link opens safely: https, or http on this computer.
 static bool safePageLink(const QString& url);
 // An encrypted item or page with an address that isn't safe to give out: its page's, or its data file's (#2436).
 bool unsafePageAddress() const;
 // Forgets an encrypted item's key, as Forget key does.
 void forgetKey();

 // An uploaded file whose wanted link was not confirmed or not yet made: one
 // link-only retry finishes it with the options kept at upload (#1496).
 bool linkFinishable() const;
 // The remote states in which a stored file may still be shared.
 static bool shareableRemote(const QString& remoteStatus);
};
// An operation's state (#1433). Its name is the journal's and the wire's string;
// never rename one. Unknown is a string no build of put.gd writes (a newer
// build's journal), kept verbatim and never changed by a step.
enum class OperationState {Accepted,Acquiring,Editing,Recording,Recognizing,Stored,Running,Completed,Partial,Failed,Cancelled,Interrupted,Unknown};
QString operationStateName(OperationState);
OperationState operationState(const QString&);
// The one table of allowed steps. Staying in the same state is not a step.
bool operationStep(OperationState from,OperationState to);
struct Operation {
 QString id,action,settingsRevision,created;
 Settings settings; Destination destination;
 QList<OperationItem> items;
 quint64 invocation=0,clipboardRevision=0;
 QString note;
 QString copyStatus="pending";
 bool cancelled=false;
 QString phase="accepted";
 // #1804: what the sensitive text check found, kinds and counts only ({found, complete, reason?}); empty when none ran.
 QJsonObject sensitive;
 // #1893: the capture style applied at export ({applied: true, original?: {status, paths}}); empty when none was.
 QJsonObject style;
 // #2079: the upload's own Encrypt choice ({requested: bool}); empty: the destination's Encrypted links setting.
 QJsonObject encrypt;
 // #2127: the automatic copy's links ({links, copied, encrypted, separately?, format?}): how many it was to copy,
 // how many the successful clipboard commits held, and whether those were all encrypted links. `separately`
 // (#2289): several were copied one at a time (each_link), so the clipboard holds the last. Empty before it is recorded.
 QJsonObject copy;
 // Image-only council 2026-12-08: the request this operation is part of ({id, parts: [operation ids]}), when it
 // split, and why it went to another destination than its own ({routedFrom: {profileId, label}, because:
 // "doesn't accept .txt files"}). The tray gives one notice per request, after its last part ends.
 QJsonObject request;
 std::optional<int> requestTimeoutMs; // Explicit retry budget, separate from immutable settings.
 Error error;
 QJsonObject toJson() const;
 QJsonObject publicJson() const;
 static Operation fromJson(const QJsonObject&);
 static bool activeState(const QString&);
 OperationState state() const {return state_;}
 QString stateName() const;
 bool active() const;
 // Every state change goes through here. A step the table does not allow
 // is refused and logged with its from and to; the state stays as it was.
 bool advance(OperationState to);
 // A state read from elsewhere, unchecked: a journal row or a test fixture.
 void restore(OperationState state) {state_=state;unknownState_.clear();}
private:
 OperationState state_=OperationState::Accepted;
 QString unknownState_;
};
}
