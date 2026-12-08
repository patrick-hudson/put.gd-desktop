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
// The linked destination's ID, or empty when the destination names none (or it is gone).
QString otherUploads(const Settings&,const QString& profileId);
// Whether the destination takes only some types of file (ProviderCapabilities::acceptedTypes).
bool takesOnlySomeTypes(const Settings&,const ProviderRegistry&,const QString& profileId);
// Where a file `profileId` refuses for its type goes instead: its linked destination, when that
// one is usable for this policy and takes the file. None when the file fits `profileId`, when the
// refusal isn't about its type, or when there is no usable link that takes it.
std::optional<Candidate> follow(const Settings&,const ProviderRegistry&,const Policy&,const QString& profileId,const File&,bool upTo=false);
// A type refusal from a destination that takes only some types and links none, with where to
// fix it said ("Choose where other uploads go in Destinations → Imgur.") and
// details.otherUploads null. Anything else comes back as it was.
Error withOtherUploadsFix(Error problem,const Settings&,const ProviderRegistry&,const QString& profileId);
// The destination for something only some destinations can do (an encrypted link, an album):
// `profileId` when `usable` says it can, else its linked destination when that one can, else empty.
QString followFor(const Settings&,const QString& profileId,const std::function<bool(const QString&)>& usable);
// A destination's file rules and label for the review window and the editor:
// {profileId, label, fileRules, summary, encrypt?}.
QJsonObject describe(const Settings&,const ProviderRegistry&,const Candidate&,const QString& publicationMode);
// The installation identity check, the first step of upload.files.
Error matchInstallation(const QString& requested,const QString& resident);
}
}
