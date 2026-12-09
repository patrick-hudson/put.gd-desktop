#pragma once
#include "core/ArtifactStore.h"
#include "core/Settings.h"
#include "core/StorageProvider.h"
#include "core/DestinationRules.h"
#include <QJsonArray>
#include <QStringList>
#include <functional>
#include <optional>
#include <utility>
namespace putgd {
// "Upload with put.gd" from a file manager (#1105): the checks and routing the
// session method upload.files runs before any operation exists.
namespace FileUploads {
// The destination a file-manager upload goes to, resolved once at acceptance:
// the requested profile, else the capture default when it is an upload with a
// profile, else the only destination. Never a local-only save.
struct Route { Error error; QString profileId,publicationMode=QStringLiteral("default"); };
Route resolve(const Settings&,const QString& requestedProfile={});
// The operation's own settings document: captureDefaults names the resolved
// route, so routeOf, retry and a restarted resident read the same destination.
QJsonObject routedDocument(const Settings&,const Route&);
// Every requested path checked, folders expanded per preferences.fileManagerFolders,
// and the result bounded by the file count, the size limits, the destination's
// largest object (0: none) and the disk (negative: unknown). Runs on a worker:
// over GVfs or KIOFuse each stat may be slow. Rejections name every bad file.
struct Selection {
 Error error;
 QStringList files;   // the acquisition's sources: files, and folders in zip mode
 QStringList origins; // the requested path each source came from
 bool zipFolders=false;
 qint64 sourceBytes=0,diskBytes=0;
 // #2428: files left out for their size alone while the rest upload, each {path, code, message, bytes,
 // maximumObjectBytes}. A selection where every file is too large, or any whole-request rule fails, is refused instead.
 QJsonArray skipped;
};
Selection select(const QStringList& paths,const Settings&,const QString& action,const FileRule& destination,const ArtifactStore::DiskBudget& disk);
// As if diskAvailable were simply free, with nothing kept back; negative: unknown, not checked.
Selection select(const QStringList& paths,const Settings&,const QString& action,const FileRule& destination,qint64 diskAvailable);
// The destination check every surface that offers an upload shares (Catbox, Litterbox and
// any host with its own file rules): whether a saved destination takes a file of this
// name and size (ProviderCapabilities::fileProblem), and which other saved destinations
// do. The review window and the editor ask it before Upload, upload.files before it
// accepts, and the artifact store before anything is copied or sent.
// A destination this upload could use at all: its provider is in this build, its
// settings are valid, it uploads privately when the route does, and it can encrypt
// when this upload is encrypted.
struct Candidate { QString profileId,label; ProviderCapabilities caps; };
struct Policy {
 // The route's sharing: "default" (each destination's own), "share" or "private".
 QString publicationMode=QStringLiteral("default");
 bool encrypt=false;
 // Whether a destination's encrypted-page check passed (#2118); unset: none has.
 std::function<bool(const QString& profileId,const QJsonObject& profile)> encryptReady={};
 // Encrypted, a file over this many bytes uploads as a page and a data file beside it
 // (EncryptCrypto.h inlineLimit; OperationService's own limit, which tests may lower).
 qint64 encryptInlineBytes=67108864LL;
};
// The label a destination is known by, else its ID.
QString label(const Settings&,const QString& profileId);
// Why `profileId` isn't a candidate for this policy: it can't encrypt, it doesn't upload privately, or it can't take
// uploads at all (code destination_unavailable).
Error unusable(const Settings&,const ProviderRegistry&,const Policy&,const QString& profileId);
// The candidate for `profileId`, or none when it isn't usable for this policy.
std::optional<Candidate> candidate(const Settings&,const ProviderRegistry&,const Policy&,const QString& profileId);
using File=std::pair<QString,qint64>; // upload name, bytes
// Why a destination with these rules won't take this file as this upload sends it, said
// for the file; Error{} when it takes it. Unencrypted, that is the file itself
// (ProviderCapabilities::fileProblem). Encrypted (#2405), it is what encrypting sends in its
// place: a .html page and, over policy.encryptInlineBytes, a .bin data file beside it, at their
// largest sizes (encrypt::encryptedSize), so an upload a destination is bound to refuse is
// refused before anything is encrypted.
// A negative size is unknown (a recording before its export): only what no size changes is
// checked, the file's type, or encrypted, the page's. `upTo`: the size is only an upper bound
// (a folder before it is zipped); encrypted, whether a data file goes beside the page isn't
// known yet, so the file is refused only when every form it could take would be.
Error fileProblem(const ProviderCapabilities&,const File&,const QString& label,const Policy&,bool upTo=false);
// One output encrypting writes, said for the file (destinationrules::encryptedPartProblem).
using EncryptedPart=destinationrules::EncryptedPart;
inline Error encryptedFileProblem(const ProviderCapabilities& caps,EncryptedPart part,qint64 bytes,const QString& label,bool upTo=false){return destinationrules::encryptedPartProblem(caps,part,bytes,label,upTo);}
using destinationrules::servesSplit;
// The one list of alternatives: every usable saved destination but `except` that takes
// every one of these files (ProviderCapabilities::fileProblem), in the order Settings
// lists them. With no files, every usable one (the review and the editor check their
// own file against each one's rules). The resident's refusals, upload.files, the
// recording review and the editor all ask this.
// `upTo[i]`: files[i]'s size is only an upper bound (a folder before it is zipped; fileProblem).
QList<Candidate> eligibleDestinations(const Settings&,const ProviderRegistry&,const Policy&,const QList<File>& files,const QString& except={},const QList<bool>& upTo={});
struct Fit { Error problem; QList<Candidate> alternatives; };
// Why `profileId` can't take these files (the first that doesn't fit), and the other
// usable destinations that take every one of them. No problem: no alternatives either.
Fit fit(const Settings&,const ProviderRegistry&,const QString& profileId,const Policy&,const QList<File>& files);
// `problem` with the alternatives said ("You can upload it to Backup S3 or Litterbox
// instead.") and listed in details.alternatives [{profileId, label}], at most 10.
Error withAlternatives(Error problem,const QList<Candidate>& alternatives);
// "Other uploads go to" (otherUploads): a destination that takes only some files (an image
// host such as Imgur) names another saved destination for the rest. Text, other files, video
// recordings, encrypted links and albums it can't take go there without asking. Only a refusal
// of the file's type follows the link: a file too large stays refused, with its alternatives.
// The linked destination's ID, or empty when the destination names none (or it is gone). #2465: only a destination
// that takes only some types (takesOnlySomeTypes) has Other uploads, as only its Settings page shows the card: a link
// stored on any other destination (by hand, or through the settings API) is never followed.
QString otherUploads(const Settings&,const ProviderRegistry&,const QString& profileId);
// The types the destination takes (ProviderCapabilities::acceptedTypes); empty when it takes every type.
QStringList acceptedTypes(const Settings&,const ProviderRegistry&,const QString& profileId);
// Whether `profileId` refuses a file of this name for its type (destination_type_unsupported).
bool refusesType(const Settings&,const ProviderRegistry&,const QString& profileId,const QString& fileName);
// A refusal by the linked destination of something `profileId` sent there for its type (the link's own `problem`: its
// size, its type, or why it can't take the upload), as the whole request's rule refusal with refusedBy the link (build
// note 6). Error{} when `problem` is empty.
Error linkRefusal(const Settings&,const ProviderRegistry&,const Policy&,const QString& profileId,const QString& linkId,const File&,const Error& problem,bool copiedText=false);
// Whether the destination takes only some types of file (ProviderCapabilities::acceptedTypes).
bool takesOnlySomeTypes(const Settings&,const ProviderRegistry&,const QString& profileId);
// Where a file `profileId` refuses for its type goes instead: its linked destination, when that
// one is usable for this policy and takes the file. None when the file fits `profileId`, when the
// refusal isn't about its type, or when there is no usable link that takes it.
// Build note 6: `linkRefusal`, when given, receives why the linked destination itself won't take it (its type, its
// size, or why it can't be used for this upload), so a refusal names the destination that really refused.
std::optional<Candidate> follow(const Settings&,const ProviderRegistry&,const Policy&,const QString& profileId,const File&,bool upTo=false,Error* linkRefusal=nullptr);
// A type refusal from a destination that takes only some types and links none: a rule refusal (ruleRefusal) whose
// message is the destination's sentence and R ("Imgur doesn't accept .mp4 files. Choose where other uploads go in
// Destinations → Imgur, then upload again."), details.otherUploads null. Anything else comes back as it was.
Error withOtherUploadsFix(Error problem,const Settings&,const ProviderRegistry&,const QString& profileId);
// The destination for something only some destinations can do (an encrypted link, an album):
// `profileId` when `usable` says it can, else its linked destination when that one can, else empty.
QString followFor(const Settings&,const ProviderRegistry&,const QString& profileId,const std::function<bool(const QString&)>& usable);
// A destination's file rules and label for the review window and the editor:
// {profileId, label, fileRules, summary, encrypt?}.
QJsonObject describe(const Settings&,const ProviderRegistry&,const Candidate&,const QString& publicationMode);
// --- Refusals by a destination that takes only some types (image-only council 2026-12-08) ---
// The type phrase T built from ProviderCapabilities::acceptedTypes, for the Settings card, the tray's Output summary
// and the notices: png and apng read "PNG", jpg and jpeg "JPEG", any other type its extension in capitals, joined
// "PNG, JPEG and GIF"; "images" when every image type put.gd knows is taken (destinationrules::imageTypes, an
// uploader set to take Images only). Empty when it takes every type. Forwards to destinationrules::typePhrase
// (core/ImageTypes.h), which Settings uses too.
QString typePhrase(const QStringList& acceptedTypes, bool start = false);
// R, the recovery sentence: "Choose where other uploads go in Destinations → Imgur, then upload again."
QString recovery(const QString& label);
// A file's type as a refusal says it: ".txt files", or "files without an extension".
QString typeWords(const QString& fileName);
// A file name in a notice, shortened in the middle to about 28 characters.
QString shortName(const QString& name);
// What a destination refused of a request of `total` items: ".txt files" when every item is refused and they share
// one type; "these 2 files (payload.txt and notes.zip)" when every item is refused; else "1 of these 5 files
// (payload.txt)". At most two names, then "and N more".
QString refusedPhrase(const QStringList& names,int total);
// Why a whole request didn't start because of destination rules, as the notice, History and agents say it. Each list
// holds the items of the request refused for that reason.
struct Refusals {
 QString profileId;     // the destination the request was routed to (Imgur)
 QList<File> linkUnusable;      // refused for their type; the link can't take this upload at all (linkProblem says why)
 Error linkProblem;             // FileUploads::unusable for the link
 QString linkId;        // its Other uploads destination; empty when it names none
 Policy policy;         // for the alternatives listed in details (data only)
 int total=0;           // items in the request
 bool copiedText=false; // the request is copied text
 QList<File> notTaken;          // refused for their type, with no link to take them
 QList<File> neitherTakes;      // refused for their type, and the link refuses their type too
 QList<File> tooLargeForLink;   // refused for their type; the link takes the type but not the size
 QList<File> tooLarge;          // too large for the destination itself (never follows the link)
 Error tooLargeProblem;         // the destination's own explanation for tooLarge, as it is
};
// The rule refusal (ruleRefusal) for these, or Error{} when every list is empty. Its message is the notice's body: the
// cause sentences, then R where Other uploads can fix it. details: profileId, otherUploads (id or null), refusedBy,
// files [{name, code, refusedBy}], cause (the body without R), alternatives [{profileId, label}].
Error refusal(const Settings&,const ProviderRegistry&,const Refusals&);
// #2428: the sentence that names the files left out of a request for their size alone, said for the destination
// `profileId` they were too large for: "big.mov is 3.1 GB and Files accepts files up to 2 GB, so it wasn't sent."
// `skipped` holds {name or path, code, bytes, maximumObjectBytes, encrypted}; `total` counts every file the request named.
QString leftOut(const Settings&,const QString& profileId,const QJsonArray& skipped,int total);
// The request fields a left-out file puts on the first operation of its request (request.skipped, .selected, .leftOut),
// and its History note. Nothing when `skipped` is empty.
void markLeftOut(QJsonObject& request,QString& note,const Settings&,const QString& profileId,const QJsonArray& skipped,int total);
// Something only some destinations can do, refused by one that takes only some types: "Imgur can't make encrypted
// links." or "Imgur can't show albums." (no link, fixable), or "Neither Imgur nor Files can …" when its link can't
// either. `linkCan`: whether the link can (then Error{}). code: encrypt_unavailable or page_unavailable.
enum class Capability { EncryptedLinks, Albums };
Error capabilityRefusal(const Settings&,const ProviderRegistry&,const QString& profileId,Capability,bool linkCan);
// "doesn't accept .txt files", "doesn't accept these files", "can't make encrypted links": why an operation went to the
// linked destination, said after the destination's name.
QString followedBecause(Capability);
// The History note on an operation that went to the linked destination: "Destination changed to Files because Imgur
// doesn't accept .txt files."
QString destinationChangedNote(const Settings&,const QString& to,const QString& from,const QString& because);
// "doesn't accept .txt files" for one type among these names, else "doesn't accept these files"; copied text says so.
QString typeBecause(const QStringList& names,bool copiedText);
// The installation identity check, the first step of upload.files.
Error matchInstallation(const QString& requested,const QString& resident);
}
}
