#pragma once
#include <QJsonArray>
#include "ClipboardPayload.h"
#include <QJsonObject>
#include <QDateTime>
#include <QList>
#include <atomic>
#include <functional>
#include <memory>
namespace putgd {
struct Artifact {
 QString id,path,name,mime,category,sha256;
 qint64 bytes=0;
 bool originalFile=false;
 QString previewPath;
 bool namingPrepared=false;
 QJsonObject toJson() const;
 static Artifact fromJson(const QJsonObject&);
};
// `skipped` (#2428): files of a copied file list left out for their size alone while the rest are stored,
// each {index, name, code, message, bytes, maximumObjectBytes}; a list where every file is too large fails instead.
struct Acquisition { QList<Artifact> artifacts; Error error; QJsonArray skipped; };
// What a destination takes, asked of every file before any byte is copied and again of
// the stored file by its upload name: a plain per-file limit (zero: none), or `check`,
// which says why a file of this name and size can't go there (the resident's shared
// destination check, ProviderCapabilities::fileProblem with its alternatives).
struct FileRule {
 FileRule(qint64 maximumBytes=0):maximumBytes(maximumBytes){}
 qint64 maximumBytes=0;
 std::function<Error(const QString& fileName,qint64 bytes)> check={};
 // The same check for a size that is only an upper bound (a folder before it is zipped); unset: `check`.
 std::function<Error(const QString& fileName,qint64 bytes)> checkUpTo={};
 Error checkBound(const QString& fileName,qint64 bytes) const {return checkUpTo?checkUpTo(fileName,bytes):check(fileName,bytes);}
 bool empty() const {return !check&&maximumBytes<=0;}
};
class ArtifactStore {
public:
 explicit ArtifactStore(QString root);
 // `destination` is what the destination takes per file (empty: anything). Both it and
 // free disk space are checked before any byte is copied.
 Acquisition acquire(const QString& operationId,const ClipboardPayload&,const ResourceLimits&,
                     const QString& action="clipboard",const Settings& = Settings::fromValidated(Settings::defaults()),
                     const QDateTime& actionTime = {},const FileRule& destination={});
 // The disk under the artifact root. The reserve is min(5% of the filesystem, 4 GiB)
 // and never under 1 GiB: GNOME warns of low space at 5% free, and 1 GiB keeps logs,
 // the session and updates working on a small disk, so imports and recordings never
 // take /home down to where the desktop fails (#213; 15% refused most of a small
 // VM's free space, and every write here is bounded and refused up front). It
 // applies whatever the byte limits say. `reserved` counts other imports in flight.
 struct DiskBudget {
  qint64 freeBytes=-1,totalBytes=-1,reserveBytes=0,reservedBytes=0;
  qint64 available() const {return freeBytes<0?-1:qMax<qint64>(0,freeBytes-reserveBytes-reservedBytes);}
  QJsonObject toJson() const;
 };
 static qint64 reserveFor(qint64 filesystemBytes);
 // A byte count as the disk messages print it (MiB, GiB or TiB).
 static QString sizeText(qint64 bytes);
 static DiskBudget diskBudget(const QString& path);
 // Atomically checks that `bytes` fit beside the reserve and every other import in
 // flight on the same filesystem, and holds them until the returned token is released.
 // Null when they don't fit; `seen` then reports the budget that refused them.
 static std::shared_ptr<void> reserveDisk(const QString& path,qint64 bytes,DiskBudget* seen=nullptr);
 // Tests may substitute the filesystem's free and total bytes (negative: real).
 static void setDiskForTesting(qint64 freeBytes,qint64 totalBytes);
 Error verify(const Artifact&) const;
 Acquisition recover(const QString& operationId) const;
 void discardIncomplete();
 Error remove(const QString& operationId);
 QString preview(const Artifact&,qint64 budget,qint64 maximumPixels,bool highResolution=false,bool keep=true);
 // A video's poster frame (#112) in the same cache, budget and naming as image
 // previews. It decodes a whole process away and takes up to the job deadline,
 // so it runs after the operation ends, never on the upload or result path.
 // allCores: Unhinged mode (#1937), see PosterJob.
 QString poster(const Artifact&,qint64 budget,qint64 maximumPixels,std::shared_ptr<std::atomic_bool> cancelled={},Error* failure=nullptr,bool allCores=false,bool keep=true);
 // Tests may substitute the poster helper (empty: putgd-record beside the app).
 static void setPosterHelperForTesting(const QString& path);
 void clearPreviews(bool everything=false);
 static void removePreviews(const QString& root,const QStringList& ids);
 bool restoreThumbnail(const Artifact&,qint64 budget,bool keep);
 bool adoptPreview(const QString& id,qint64 budget,bool keep,bool high);
 void trimPreviews(qint64 budget,bool keep);
 qint64 bytes() const;
private:
 QString cache(const QString& id,const QByteArray& png,qint64 budget,bool keep,bool image,QByteArray small={});
 QString root_;
};
}
