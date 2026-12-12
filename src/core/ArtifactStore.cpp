#include "ArtifactStore.h"
#include "DiskSpace.h"
#include "FolderZip.h"
#include "ByteSize.h"
#include "UploadNaming.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMimeDatabase>
#include <QImageReader>
#include "ImageFormat.h"
#include "PreviewSize.h"
#include "PreviewImage.h"
#include "ImageJob.h"
#include "PosterJob.h"
#include <QRegularExpression>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QSaveFile>
#include <QStorageInfo>
#include <QUuid>
#include <atomic>
#include <cmath>
#include <mutex>
#include <utility>
#include "putgd/strings/core.h"
namespace putgd {
namespace {
QString category(const QString& mime) { if(mime.startsWith("image/")) return "images"; if(mime.startsWith("video/")) return "videos"; if(mime.startsWith("text/")) return "text"; return "other"; }
std::atomic<qint64> freeOverride{-1},totalOverride{-1};
std::mutex posterHelperMutex;QString posterHelper;
// Bytes of imports in progress per filesystem, so concurrent imports (#28) and a
// recording's budget never both count the same free space.
std::mutex reservationsMutex;QHash<QString,qint64> reservations;
QString filesystem(const QString& path){QStorageInfo volume(path);return volume.isValid()?volume.rootPath():QStringLiteral("/");}
struct Reservation {
 QString key;qint64 bytes=0;
 ~Reservation(){if(bytes<=0)return;std::lock_guard lock(reservationsMutex);if((reservations[key]-=bytes)<=0)reservations.remove(key);}
};
QString size(qint64 bytes) {return ByteSize::admissionLimit(bytes);}
}
QJsonObject ArtifactStore::DiskBudget::toJson() const {return {{"freeBytes",double(freeBytes)},{"totalBytes",double(totalBytes)},{"reserveBytes",double(reserveBytes)},{"reservedBytes",double(reservedBytes)},{"availableBytes",double(available())}};}
QString ArtifactStore::sizeText(qint64 bytes) {return size(bytes);}
qint64 ArtifactStore::reserveFor(qint64 total) {return systemDiskReserve(total);}
ArtifactStore::DiskBudget ArtifactStore::diskBudget(const QString& path) {
 DiskBudget budget;QStorageInfo volume(path);volume.refresh();
 budget.freeBytes=freeOverride.load()>=0?freeOverride.load():volume.isValid()?volume.bytesAvailable():-1;
 budget.totalBytes=totalOverride.load()>=0?totalOverride.load():volume.isValid()?volume.bytesTotal():-1;
 budget.reserveBytes=reserveFor(budget.totalBytes);
 std::lock_guard lock(reservationsMutex);budget.reservedBytes=reservations.value(filesystem(path));
 return budget;
}
std::shared_ptr<void> ArtifactStore::reserveDisk(const QString& path,qint64 bytes,DiskBudget* seen) {
 const auto key=filesystem(path);auto budget=diskBudget(path);
 std::lock_guard lock(reservationsMutex);budget.reservedBytes=reservations.value(key);
 if(seen)*seen=budget;
 if(budget.freeBytes>=0&&bytes>budget.available())return {};
 reservations[key]+=bytes;
 auto hold=std::make_shared<Reservation>();hold->key=key;hold->bytes=bytes;return hold;
}
void ArtifactStore::setDiskForTesting(qint64 freeBytes,qint64 totalBytes) {freeOverride.store(freeBytes);totalOverride.store(totalBytes);}
QJsonObject Artifact::toJson() const {return {{"id",id},{"path",path},{"name",name},{"mime",mime},{"category",category},{"bytes",double(bytes)},{"sha256",sha256},{"originalFile",originalFile},{"previewPath",previewPath},{"namingPrepared",namingPrepared}};}
namespace {
// A JSON number as a size. A saved value outside what a qint64 holds (a damaged journal row)
// reads as zero; NaN fails both comparisons.
qint64 wholeNumber(const QJsonValue& value) {
 const double number=value.toDouble();
 return number>=-9.2e18&&number<=9.2e18?qint64(number):0;
}
}
Artifact Artifact::fromJson(const QJsonObject& o) {return {o["id"].toString(),o["path"].toString(),o["name"].toString(),o["mime"].toString(),o["category"].toString(),o["sha256"].toString(),wholeNumber(o["bytes"]),o["originalFile"].toBool(),o["previewPath"].toString(),o["namingPrepared"].toBool()};}
ArtifactStore::ArtifactStore(QString root):root_(std::move(root)) {QDir().mkpath(root_); QFile::setPermissions(root_,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);}
qint64 ArtifactStore::bytes() const {qint64 n=0; QDirIterator it(root_,QDir::Files,QDirIterator::Subdirectories); while(it.hasNext()) {const QFileInfo file(it.next());if(!QUuid(file.fileName()).isNull())n+=file.size();} return n;}
Error ArtifactStore::remove(const QString& id) {
 if(QUuid(id).isNull())return {"invalid_id",putgd::strings::core::artifact_store::invalid_operation_id(),{}};
 QDir directory(root_+"/"+id);
 // Remove only spool filenames created by acquisition. User-owned archives or
 // unrelated files remain intact even if a user chose a folder inside this tree.
 for(const auto& name:directory.entryList(QDir::Files|QDir::Hidden))if(!QUuid(name).isNull()&&!QFile::remove(directory.filePath(name)))return {"artifact_io",putgd::strings::core::artifact_store::couldnt_remove_the_queued_files(),{}};
 QFile::remove(directory.filePath("_manifest.json"));QDir().rmdir(directory.path());return {};
}
void ArtifactStore::clearPreviews() {
 QDir cache(root_+"/../previews");
 for(const auto& name:cache.entryList(QDir::Files))if(name.endsWith(".png")&&!QUuid(name.chopped(4)).isNull())QFile::remove(cache.filePath(name));
}
QString ArtifactStore::preview(const Artifact& artifact,qint64 budget,qint64 maxPixels,bool highResolution) {
 const auto entryLimit=qMin(budget,preview::maxBytes);
 if(budget<=0||artifact.category!="images")return {};
 // UUID spool files have no suffix. Hint only a signature-proven PNG; keep
 // content detection for other formats, including inaccurate MIME metadata.
 QFile input(artifact.path);if(!input.open(QIODevice::ReadOnly))return {};
 QByteArray png;
#ifdef Q_OS_UNIX
 const bool useWorker=imageFormatHint(input.peek(8))!="png";
#else
 // Non-Unix residents retain GUI initialization and their existing codec path.
 const bool useWorker=false;
#endif
 if(!useWorker){
  const auto hint=imageFormatHint(input.peek(8));QImageReader reader(&input,hint);
  // Qt 6.4.2 and 6.8.2 instantiate every installed image plugin for a named
  // format unless detection is off. Only a signature-proven PNG is named.
  if(!hint.isEmpty())reader.setAutoDetectImageFormat(false);
  const auto size=reader.size();
  if(!size.isValid()||qint64(size.width())*size.height()>maxPixels)return {};
  const auto target=preview::target(size,highResolution?preview::highEdge:preview::lowEdge);
  if(target!=size)reader.setScaledSize(target);
  auto image=reader.read();if(image.isNull())return {};
  if(image.size()!=target)image=image.scaled(target,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
  QBuffer buffer(&png);buffer.open(QIODevice::WriteOnly);QImageWriter writer(&buffer,"png");if(!preview::writePixels(writer,image)||png.size()>entryLimit)return {};
 }else{
  // Generic codecs may render text (SVG), which requires GUI font services.
  // The transient job preserves content sniffing without adding those services
  // or plugin caches to a Core resident. Retained upload bytes are unchanged.
  input.close();Error error;png=ImageJob().preview(artifact.path,maxPixels,entryLimit,error,highResolution);if(error||png.isEmpty())return {};
 }
 return cache(artifact.id,png,budget);
}
void ArtifactStore::setPosterHelperForTesting(const QString& path) {std::lock_guard lock(posterHelperMutex);posterHelper=path;}
QString ArtifactStore::poster(const Artifact& artifact,qint64 budget,qint64 maxPixels,std::shared_ptr<std::atomic_bool> cancelled,Error* failure,bool allCores) {
 if(budget<=0||artifact.category!="videos"||QUuid(artifact.id).isNull())return {};
 QString helper;{std::lock_guard lock(posterHelperMutex);helper=posterHelper;}
 // A codec or helper this package lacks, or a corrupt, truncated or oversized
 // file, leaves no preview: History then says "Preview unavailable".
 Error error;const auto png=PosterJob(helper,10000,allCores).render(artifact.path,maxPixels,budget,error,std::move(cancelled));
 const auto path=error||png.isEmpty()?QString{}:cache(artifact.id,png,budget);
 if(failure)*failure=error?error:path.isEmpty()?Error{"artifact_io",putgd::strings::core::artifact_store::cannot_store_the_video_preview(),{}}:Error{};
 return path;
}
// Least recently written previews go first until the new one fits the budget.
QString ArtifactStore::cache(const QString& id,const QByteArray& png,qint64 budget) {
 QDir cache(root_+"/../previews");if(!QDir().mkpath(cache.path()))return {};QFile::setPermissions(cache.path(),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
 qint64 used=0;const auto files=cache.entryInfoList(QDir::Files,QDir::Time|QDir::Reversed);for(const auto& file:files)if(file.suffix()=="png"&&!QUuid(file.completeBaseName()).isNull())used+=file.size();
 for(const auto& file:files)if(used+png.size()>budget&&file.suffix()=="png"&&!QUuid(file.completeBaseName()).isNull()) {if(QFile::remove(file.absoluteFilePath()))used-=file.size();}
 const auto path=cache.filePath(id+".png");QSaveFile output(path);output.setDirectWriteFallback(false);if(!output.open(QIODevice::WriteOnly)||!output.setPermissions(QFile::ReadOwner|QFile::WriteOwner)||output.write(png)!=png.size()||!output.commit())return {};return path;
}

Acquisition ArtifactStore::recover(const QString& operationId) const {
 Acquisition result;if(QUuid(operationId).isNull())return result;
 QFile manifest(root_+"/"+operationId+"/_manifest.json");if(!manifest.exists())return result;
 if(!manifest.open(QIODevice::ReadOnly)||manifest.size()>16*1024*1024) {result.error={"artifact_recovery_failed",putgd::strings::core::artifact_store::couldnt_read_the_saved_upload(),{}};return result;}
 const auto document=QJsonDocument::fromJson(manifest.read(16*1024*1024+1)).object();const auto entries=document["artifacts"].toArray();
 if(document["schemaVersion"]!=1||document["operationId"]!=operationId||!document["artifacts"].isArray()||entries.isEmpty()||entries.size()>10000) {result.error={"artifact_recovery_failed",putgd::strings::core::artifact_store::the_saved_upload_batch_details(),{}};return result;}
 QSet<QString> ids;
 for(const auto& entry:entries) {auto artifact=Artifact::fromJson(entry.toObject());if(QUuid(artifact.id).isNull()||ids.contains(artifact.id)) {result.error={"artifact_recovery_failed",putgd::strings::core::artifact_store::a_queued_files_saved_details(),{}};result.artifacts.clear();return result;}ids.insert(artifact.id);artifact.path=root_+"/"+operationId+"/"+artifact.id;if(auto e=verify(artifact)) {result.error=e;result.artifacts.clear();return result;}result.artifacts.append(artifact);}
 return result;
}
void ArtifactStore::discardIncomplete() {
 QDir root(root_);
 for(const auto& name:root.entryList(QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot)) {
  if(!name.startsWith('.')||name.size()!=74||QUuid(name.mid(1,36)).isNull()||QUuid(name.right(36)).isNull())continue;
  QDir staging(root.filePath(name));for(const auto& file:staging.entryList(QDir::Files|QDir::Hidden))if(!QUuid(file).isNull()||file=="_manifest.json")QFile::remove(staging.filePath(file));QDir().rmdir(staging.path());
 }
}

Error ArtifactStore::verify(const Artifact& a) const {QFile f(a.path); if(!f.open(QIODevice::ReadOnly)) return {"artifact_missing",putgd::strings::core::artifact_store::put_gds_saved_copy_of(),{}}; QCryptographicHash hash(QCryptographicHash::Sha256); if(!hash.addData(&f)||f.size()!=a.bytes||QString::fromLatin1(hash.result().toHex())!=a.sha256) return {"artifact_changed",putgd::strings::core::artifact_store::put_gds_saved_copy_of_2(),{}}; return {};}
Acquisition ArtifactStore::acquire(const QString& op,const ClipboardPayload& p,const ResourceLimits& limits,
                                   const QString& action,const Settings& settings,const QDateTime& actionTime,const FileRule& destination) {
 Acquisition result; const QString staging=root_+"/."+op+"-"+QUuid::createUuid().toString(QUuid::WithoutBraces), target=root_+"/"+op;
 if(!QDir().mkpath(staging)) {result.error={"artifact_io",putgd::strings::core::artifact_store::couldnt_create_put_gds_queue(),{}}; return result;}
 QFile::setPermissions(staging,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
 auto fail=[&](QString code,QString message,int index) {result.error={code,message,{{"itemIndex",index}}}; result.artifacts.clear(); result.skipped={}; QDir(staging).removeRecursively();};
 auto failWith=[&](Error error,int index) {error.details.insert("itemIndex",index); result.error=error; result.artifacts.clear(); result.skipped={}; QDir(staging).removeRecursively();};
 int count=p.kind=="files"||p.kind=="recording"?p.files.size():1;
 // Why the destination can't take a file of this name and size: its own check's answer, or the plain limit's.
 const qint64 maximumObjectBytes=destination.check?0:destination.maximumBytes;
 const auto refused=[&](const QString& name,qint64 bytes,int index)->Error{
  Error e;
  if(destination.check)e=destination.check(name,bytes);
  else if(maximumObjectBytes>0&&bytes>maximumObjectBytes)e={"destination_object_too_large",putgd::strings::core::artifact_store::left_is_bytes_destination_accepts(name.left(255), size(bytes), size(maximumObjectBytes)),{{"bytes",double(bytes)},{"maximumObjectBytes",double(maximumObjectBytes)}}};
  if(e)e.details.insert("itemIndex",index);
  return e;
 };
 if(count<1 || count>limits.maxFiles) {fail("input_excessive",putgd::strings::core::artifact_store::these_are_more_than_max(limits.maxFiles),0); return result;}
 qint64 total=0,existing=bytes();
 const auto acquiredAt=actionTime.isValid()?actionTime.toLocalTime():QDateTime::currentDateTime();
 // Reject what the destination can never take, or what the disk cannot hold,
 // before copying anything. Sizes are rechecked while streaming below.
 qint64 required=p.kind=="text"||p.kind=="png"?p.bytes.size():p.kind=="image"?qMin<qint64>(p.image.sizeInBytes(),limits.imageBytes):0,planned=0;
 // A selected folder in zip mode (#1105) is checked by its files' total, the only size
 // known before writing; a compressible folder can be refused though its zip would fit.
 QList<FolderZip::Plan> folders(p.kind=="files"?count:0);
 // #2428: in a copied list of several, a file too large for the destination (its own rule, not a linked one's)
 // or for the Largest file limit is left out while the rest are stored; alone, or with nothing else left, it fails.
 QList<bool> left(count,false);
 // Only on the way to a destination (#2428 is about uploads): a local-only save fails on the first such file.
 const bool canLeaveOut=p.kind=="files"&&count>1&&(destination.check||destination.maximumBytes>0);
 const auto leaveOut=[&](int i,const QString& name,const QString& code,const QString& message,qint64 bytes,qint64 limit){
  left[i]=true;result.skipped.append(QJsonObject{{"index",i},{"name",name},{"code",code},{"message",message},{"bytes",double(bytes)},{"maximumObjectBytes",double(limit)}});
 };
 // Its own destination's size rule: not a linked destination's (it refuses the whole request, image-only council).
 const auto sizeOnly=[](const Error& e){
  const auto by=e.details.value("refusedBy").toString();
  return e.code=="destination_object_too_large"&&!e.details.value("followed").toBool()&&(by.isEmpty()||by==e.details.value("profileId").toString());
 };
 if(p.kind=="files"||p.kind=="recording")for(int i=0;i<count;++i){
  const QFileInfo source(p.files[i]);
  if(p.kind=="files"&&p.zipFolders&&source.isDir()&&!source.isSymLink()){
   auto plan=FolderZip::plan(source.absoluteFilePath());if(plan.error){failWith(plan.error,i);return result;}
   const auto name=QFileInfo(plan.folder).fileName().left(255),total=size(plan.sourceBytes),zipped=size(plan.finalBound);
   const QJsonObject details{{"itemIndex",i},{"bytes",double(plan.sourceBytes)},{"archiveBoundBytes",double(plan.finalBound)}};
   auto refuse=[&](QString code,QString message){result.error={code,message,details};result.skipped={};QDir(staging).removeRecursively();return result;};
   // A folder too large for one file (the destination's own size rule, or the Largest file limit) is left out of a longer list.
   const auto tooLarge=[&](const QString& code,const QString& message,qint64 bytes,qint64 limit){
    if(!canLeaveOut)return false;
    leaveOut(i,plan.archiveName,code,message,bytes,limit);return true;
   };
   if(maximumObjectBytes>0&&plan.sourceBytes>maximumObjectBytes){const auto message=putgd::strings::core::artifact_store::folder_totals_destination_limit(name,total,size(maximumObjectBytes));if(tooLarge("destination_object_too_large",message,plan.sourceBytes,maximumObjectBytes))continue;return refuse("destination_object_too_large",message);}
   if(destination.check)if(auto e=destination.checkBound(plan.archiveName,std::max(plan.sourceBytes,plan.finalBound))){
    if(sizeOnly(e)&&tooLarge(e.code,e.message,std::max(plan.sourceBytes,plan.finalBound),qint64(e.details.value("maximumObjectBytes").toDouble())))continue;
    e.details.insert("itemIndex",i);result.error=e;result.skipped={};QDir(staging).removeRecursively();return result;
   }
   if(plan.sourceBytes>limits.maxFileBytes){const auto message=putgd::strings::core::artifact_store::folder_totals_file_limit(name,total,size(limits.maxFileBytes));if(tooLarge("input_excessive",message,plan.sourceBytes,limits.maxFileBytes))continue;return refuse("input_excessive",message);}
   if(plan.sourceBytes>limits.maxBatchBytes-planned)return refuse("input_excessive",putgd::strings::core::artifact_store::folder_totals_batch_limit(name,total,size(limits.maxBatchBytes)));
   if(maximumObjectBytes>0&&plan.finalBound>maximumObjectBytes){const auto message=putgd::strings::core::artifact_store::folder_zips_destination_limit(name,zipped,size(maximumObjectBytes));if(tooLarge("destination_object_too_large",message,plan.finalBound,maximumObjectBytes))continue;return refuse("destination_object_too_large",message);}
   if(plan.finalBound>limits.maxFileBytes){const auto message=putgd::strings::core::artifact_store::folder_zips_file_limit(name,zipped,size(limits.maxFileBytes));if(tooLarge("input_excessive",message,plan.finalBound,limits.maxFileBytes))continue;return refuse("input_excessive",message);}
   // The reservation covers the archive and its spilled central directory together.
   required+=plan.peakBytes;planned+=plan.sourceBytes;folders[i]=plan;continue;
  }
  // #2429: a copied file moved or deleted since it was copied is the input's problem, said with what to do.
  if(p.kind=="files"&&!source.exists()&&!source.isSymLink()){fail("source_missing",putgd::strings::core::artifact_store::left_was_moved_deleted_after(source.fileName().left(255)),i);return result;}
  if(!source.isFile())continue;
  // A recording is uploaded as recording.<its type>; a file under its own name.
  if(auto e=refused(p.kind=="recording"?"recording."+source.suffix():source.fileName(),source.size(),i)){
   if(canLeaveOut&&sizeOnly(e)){leaveOut(i,source.fileName(),e.code,e.message,source.size(),qint64(e.details.value("maximumObjectBytes").toDouble()));if(e.details.value("encrypted").toBool()){auto last=result.skipped.last().toObject();last["encrypted"]=true;result.skipped.replace(result.skipped.size()-1,last);}continue;}
   result.error=e;result.skipped={};QDir(staging).removeRecursively();return result;
  }
  if(canLeaveOut&&source.size()>limits.maxFileBytes){leaveOut(i,source.fileName(),"input_excessive",putgd::strings::core::artifact_store::left_is_size_the_largest(source.fileName().left(255), size(source.size()), size(limits.maxFileBytes)),source.size(),limits.maxFileBytes);continue;}
  required+=source.size();planned+=source.size();
 }
 // Every file left out: the first one's reason fails the list, as it did before anything could be left out.
 if(canLeaveOut&&!result.skipped.isEmpty()&&!left.contains(false)){
  const auto first=result.skipped.first().toObject();
  result.error={first["code"].toString(),first["message"].toString(),{{"itemIndex",first["index"]},{"bytes",first["bytes"]},{"maximumObjectBytes",first["maximumObjectBytes"]}}};
  result.skipped={};QDir(staging).removeRecursively();return result;
 }
 // Check and reserve in one step, so a concurrent import sees these bytes as taken.
 DiskBudget budget;const auto hold=reserveDisk(root_,required,&budget);
 {
  if(!hold){
   result.error={"disk_space_insufficient",putgd::strings::core::artifact_store::not_enough_free_disk_space(ByteSize::fileSummary(required), ByteSize::fileSummary(budget.available()), ByteSize::fileSummary(budget.freeBytes), ByteSize::fileSummary(budget.reserveBytes)),
    {{"requiredBytes",double(required)},{"availableBytes",double(budget.available())},{"freeBytes",double(budget.freeBytes)},{"reserveBytes",double(budget.reserveBytes)}}};
   result.skipped={};QDir(staging).removeRecursively();return result;
  }
 }
 for(int i=0;i<count;++i) {
  if(left.value(i))continue;
  Artifact a; a.id=QUuid::createUuid().toString(QUuid::WithoutBraces); a.path=staging+"/"+a.id;
  if(i<folders.size()&&!folders[i].folder.isEmpty()) {
   const auto& plan=folders[i];a.originalFile=true;a.name=plan.archiveName;a.mime="application/zip";
   const auto named=UploadNaming::acquiredName(a,settings,action,acquiredAt);
   if(named.error) {fail(named.error.code,named.error.message,i);return result;}
   a.name=named.name;a.namingPrepared=true;
   if(auto e=FolderZip::write(plan,a.path)) {failWith(e,i);return result;}
   // Hashing reads the staged archive back; each source was still read only once.
   QFile archive(a.path);QCryptographicHash hash(QCryptographicHash::Sha256);
   if(!archive.open(QIODevice::ReadOnly)||!hash.addData(&archive)) {fail("artifact_io",putgd::strings::core::artifact_store::cannot_read_the_folder_archive(),i);return result;}
   a.bytes=archive.size();archive.close();
   if(auto e=refused(a.name,a.bytes,i)) {failWith(e,i); return result;}
   if(a.bytes>limits.maxFileBytes) {fail("input_excessive",putgd::strings::core::artifact_store::left_is_bytes_the_largest(a.name.left(255), size(a.bytes), size(limits.maxFileBytes)),i); return result;}
   if(a.bytes>limits.maxBatchBytes-total) {fail("input_excessive",putgd::strings::core::artifact_store::batch_is_over_the_largest(size(limits.maxBatchBytes)),i); return result;}
   if(a.bytes>limits.pendingArtifactBytes-existing-total) {fail("input_excessive",putgd::strings::core::artifact_store::queued_files_would_pass_the(size(limits.pendingArtifactBytes)),i); return result;}
   QFile::setPermissions(a.path,QFile::ReadOwner); a.sha256=QString::fromLatin1(hash.result().toHex()); a.category=category(a.mime); total+=a.bytes; result.artifacts.append(a);
   continue;
  }
  QFile input; QByteArray encoded;
  if(p.kind=="files"||p.kind=="recording") {
   QFileInfo fi(p.files[i]); if(!fi.isFile()) {fail("source_unavailable",putgd::strings::core::artifact_store::source_is_not_an_accessible(),i); return result;}
   input.setFileName(fi.absoluteFilePath()); if(!input.open(QIODevice::ReadOnly)) {fail("source_unavailable",putgd::strings::core::artifact_store::cannot_read_source_file(),i); return result;}
   // A finalized recording export is streamed exactly as validated, with its declared
   // type; it is a generated artifact, never an imported original.
   if(p.kind=="recording") {if(p.mime.isEmpty()||!(p.mime.startsWith("video/")||p.mime=="image/gif"||p.mime=="image/webp")) {fail("source_unsupported",putgd::strings::core::artifact_store::unsupported_recording_type(),i); return result;} a.mime=p.mime; a.name="recording."+fi.suffix();}
   else {a.originalFile=true; a.name=fi.fileName();}
  } else if(p.kind=="text") { encoded=p.bytes; a.mime="text/plain"; a.name="text.txt"; if(encoded.isEmpty()) {fail("source_empty",putgd::strings::core::artifact_store::the_copied_text_is_empty(),i); return result;}
   if(encoded.size()>limits.clipboardTextBytes) {fail("input_excessive",putgd::strings::core::artifact_store::the_copied_text_is_size(size(encoded.size()), size(limits.clipboardTextBytes)),i); return result;} }
  else if(p.kind=="image") {
   if(p.image.isNull()||qint64(p.image.width())*p.image.height()>limits.imagePixels||p.image.sizeInBytes()>limits.imageBytes) {fail("input_excessive",putgd::strings::core::artifact_store::the_image_is_larger_than(),i); return result;}
   // A capture that arrived as a verified PNG of exactly these pixels is stored as it is, not encoded again.
   if(!p.encodedPng.isEmpty())encoded=p.encodedPng;
   else {QBuffer buffer(&encoded); buffer.open(QIODevice::WriteOnly); if(!p.image.save(&buffer,"PNG",capturePngQuality)) {fail("encoding_failed",putgd::strings::core::artifact_store::cannot_encode_image(),i); return result;}}
   a.mime="image/png"; a.name="image.png";
  } else if(p.kind=="png") {
   // Finalized editor bytes are stored exactly as validated; never re-encoded.
   if(p.bytes.isEmpty()) {fail("source_empty",putgd::strings::core::artifact_store::the_file_is_empty(),i); return result;}
   encoded=p.bytes; a.mime="image/png"; a.name="image.png";
  } else {fail("source_unsupported",putgd::strings::core::artifact_store::unsupported_source(),i); return result;}
  const auto named=UploadNaming::acquiredName(a,settings,action,acquiredAt);
  if(named.error) {fail(named.error.code,named.error.message,i);return result;}
  a.name=named.name;a.namingPrepared=true;
  const qint64 expected=input.isOpen()?input.size():encoded.size();
  if(destination.check){if(auto e=refused(a.name,expected,i)) {failWith(e,i); return result;}}
  else if(maximumObjectBytes>0&&expected>maximumObjectBytes) {fail("destination_object_too_large",putgd::strings::core::artifact_store::file_is_expected_destination_accepts(size(expected), size(maximumObjectBytes)),i); return result;}
  if(expected>limits.maxFileBytes) {fail("input_excessive",putgd::strings::core::artifact_store::file_over_file_limit(size(expected),size(limits.maxFileBytes)),i); return result;}
  if(expected>limits.maxBatchBytes-total) {fail("input_excessive",putgd::strings::core::artifact_store::batch_is_over_the_largest(size(limits.maxBatchBytes)),i); return result;}
  if(expected>limits.pendingArtifactBytes-existing-total) {fail("input_excessive",putgd::strings::core::artifact_store::queued_files_would_pass_the(size(limits.pendingArtifactBytes)),i); return result;}
  QSaveFile output(a.path); output.setDirectWriteFallback(false); if(!output.open(QIODevice::WriteOnly)) {fail("artifact_io",putgd::strings::core::artifact_store::couldnt_save_a_copy_of(),i); return result;}
  output.setPermissions(QFile::ReadOwner|QFile::WriteOwner); QCryptographicHash hash(QCryptographicHash::Sha256);
  while(input.isOpen()?!input.atEnd():!encoded.isEmpty()) {
   QByteArray chunk=input.isOpen()?input.read(1024*1024):std::exchange(encoded,{});
   if(chunk.isEmpty()&&input.error()!=QFile::NoError) {fail("source_unavailable",putgd::strings::core::artifact_store::couldnt_read_the_source_file(),i); return result;}
   a.bytes+=chunk.size(); if(a.bytes>limits.maxFileBytes||a.bytes+total>limits.maxBatchBytes||a.bytes+total+existing>limits.pendingArtifactBytes) {fail("input_excessive",putgd::strings::core::artifact_store::file_exceeds_the_upload_size(),i); return result;}
   if(output.write(chunk)!=chunk.size()) {fail("artifact_io",putgd::strings::core::artifact_store::couldnt_write_the_queued_file(),i); return result;} hash.addData(chunk);
  }
  if(a.bytes==0) {fail("source_empty",putgd::strings::core::artifact_store::the_file_is_empty(),i); return result;}
  if(!output.commit()) {fail("artifact_io",putgd::strings::core::artifact_store::couldnt_finish_saving_the_queued(),i); return result;}
  QFile::setPermissions(a.path,QFile::ReadOwner); a.sha256=QString::fromLatin1(hash.result().toHex()); if(p.kind=="files")a.mime=QMimeDatabase().mimeTypeForFile(a.path,QMimeDatabase::MatchContent).name();a.category=category(a.mime); total+=a.bytes; result.artifacts.append(a);
 }
 QJsonArray entries;for(const auto& artifact:std::as_const(result.artifacts)) {auto stored=artifact;stored.path=target+"/"+artifact.id;entries.append(stored.toJson());}
 const auto metadata=QJsonDocument(QJsonObject{{"schemaVersion",1},{"operationId",op},{"artifacts",entries}}).toJson(QJsonDocument::Compact);
 QSaveFile manifest(staging+"/_manifest.json");manifest.setDirectWriteFallback(false);
 if(metadata.size()>16*1024*1024||!manifest.open(QIODevice::WriteOnly)||!manifest.setPermissions(QFile::ReadOwner)||manifest.write(metadata)!=metadata.size()||!manifest.commit()) {fail("artifact_io",putgd::strings::core::artifact_store::couldnt_save_the_upload_batch(),0);return result;}
 if(!QDir().rename(staging,target)) {fail("artifact_io",putgd::strings::core::artifact_store::couldnt_finish_preparing_the_upload(),0); return result;}
 for(auto& a:result.artifacts) a.path=target+"/"+a.id;
 return result;
}
}
