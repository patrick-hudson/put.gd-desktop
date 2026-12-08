#include "FileUploads.h"
#include "core/ArtifactStore.h"
#include "core/ByteSize.h"
#include "core/CommandText.h"
#include "core/DestinationRules.h"
#include "core/FolderZip.h"
#include "core/UploadNaming.h"
#include "encrypt/EncryptPage.h"
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
namespace putgd::FileUploads {
namespace {
QString size(qint64 bytes){return ArtifactStore::sizeText(bytes);}
// At most this many bad files are listed in the message; details carry them all, bounded.
constexpr int listedProblems=8,maximumProblems=200;
}
Route resolve(const Settings& settings,const QString& requested){
 Route route;
 const auto defaults=settings.document["captureDefaults"].toObject();
 route.publicationMode=defaults["publicationMode"].toString("default");
 if(!requested.isEmpty()){
  if(!settings.profiles.contains(requested))route.error={"profile_not_found","No destination has this ID",{{"profileId",requested}}};
  else route.profileId=requested;
  return route;
 }
 // captureDefaults.profileId may be null even when its destination is upload.
 if(defaults["destination"]=="upload"&&defaults["profileId"].isString()&&settings.profiles.contains(defaults["profileId"].toString())){route.profileId=defaults["profileId"].toString();return route;}
 if(settings.profiles.size()==1){route.profileId=settings.profiles.cbegin().key();return route;}
 route.error={"destination_required",settings.profiles.isEmpty()?QStringLiteral("No upload destination is set up. Add one in Destinations, then try again."):QStringLiteral("Choose a default destination in Settings → Save & share, then try again."),{{"destinations",int(settings.profiles.size())}}};
 return route;
}
QJsonObject routedDocument(const Settings& settings,const Route& route){
 auto document=settings.document;
 document["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId",route.profileId},{"publicationMode",route.publicationMode}};
 return document;
}
Error matchInstallation(const QString& requested,const QString& resident){
 if(requested==resident)return {};
 const auto name=[](const QString& value){return value=="appimage"?QStringLiteral("the AppImage"):QStringLiteral("the installed package");};
 return {"installation_mismatch",QStringLiteral("put.gd is already running from %1. Quit it first from the tray menu or window, or use that installation's menu entry.").arg(name(resident)),{{"resident",resident},{"requested",requested}}};
}
Selection select(const QStringList& paths,const Settings& settings,const QString& action,const FileRule& destination,qint64 diskAvailable){
 ArtifactStore::DiskBudget disk;disk.freeBytes=diskAvailable;
 return select(paths,settings,action,destination,disk);
}
Selection select(const QStringList& paths,const Settings& settings,const QString& action,const FileRule& destination,const ArtifactStore::DiskBudget& disk){
 const auto diskAvailable=disk.available();
 Selection result;result.zipFolders=settings.fileManagerFolders!="files";
 const auto& limits=settings.limits;
 QJsonArray problems;QStringList listed;
 const auto reject=[&](const QString& path,const QString& code,const QString& reason){
  const auto name=QFileInfo(path).fileName().isEmpty()?path:QFileInfo(path).fileName();
  if(problems.size()<maximumProblems)problems.append(QJsonObject{{"path",path},{"code",code},{"message",reason}});
  if(listed.size()<listedProblems)listed.append(QStringLiteral("%1: %2").arg(name.left(120),reason));
 };
 // The name an item would upload under: the naming policy decides, as for every upload.
 const auto named=[&](const QString& path,const QString& name)->bool{
  Artifact artifact;artifact.name=name;artifact.originalFile=true;artifact.mime=QStringLiteral("application/octet-stream");
  const auto chosen=UploadNaming::acquiredName(artifact,settings,action,QDateTime::currentDateTime());
  if(chosen.error){reject(path,chosen.error.code,QStringLiteral("name contains a control character, newline, or backslash"));return false;}
  return true;
 };
 // What the destination takes: its own check's reason, or the plain limit's.
 const auto refusedBy=[&](const QString& path,const QString& name,qint64 bytes,const QString& plainReason,bool upTo=false){
  if(destination.check){if(auto e=upTo?destination.checkBound(name,bytes):destination.check(name,bytes)){reject(path,e.code,e.message);return true;}return false;}
  if(destination.maximumBytes>0&&bytes>destination.maximumBytes){reject(path,"destination_object_too_large",plainReason);return true;}
  return false;
 };
 const auto objectLimit=destination.maximumBytes;
 qint64 batch=0;bool counted=true;
 const auto addFile=[&](const QString& path,const QFileInfo& info,const QString& origin){
  if(!info.isReadable()){reject(path,"source_unavailable","can't be read");return;}
  if(info.size()==0){reject(path,"source_empty","is empty");return;}
  if(!named(path,info.fileName()))return;
  if(refusedBy(path,info.fileName(),info.size(),QStringLiteral("is %1 (this destination's limit is %2)").arg(size(info.size()),size(objectLimit))))return;
  if(info.size()>limits.maxFileBytes){reject(path,"input_excessive",QStringLiteral("is %1 (exceeds the Largest file limit of %2)").arg(size(info.size()),size(limits.maxFileBytes)));return;}
  result.files.append(path);result.origins.append(origin);batch+=info.size();result.diskBytes+=info.size();
 };
 for(const auto& path:paths){
  if(!QFileInfo(path).isAbsolute()){reject(path,"invalid_path","is not an absolute path");continue;}
  const QFileInfo info(path);
  if(!info.exists()){reject(path,"source_missing","no longer exists");continue;}
  if(info.isDir()){
   if(!info.isReadable()||!info.isExecutable()){reject(path,"source_unavailable","can't be read");continue;}
   if(result.zipFolders){
    const auto plan=FolderZip::plan(info.absoluteFilePath());
    if(plan.error){reject(path,plan.error.code,plan.error.message);continue;}
    if(!named(path,plan.archiveName))continue;
    // Checked against the archive's upper bound before writing: a compressible
    // folder whose archive would fit can still be refused here, and the message says so.
    const auto bound=std::max(plan.sourceBytes,plan.finalBound);
    if(refusedBy(path,plan.archiveName,bound,QStringLiteral("folder could zip to %1 (this destination's limit is %2)").arg(size(bound),size(objectLimit)),true))continue;
    if(bound>limits.maxFileBytes){reject(path,"input_excessive",QStringLiteral("folder could zip to %1 (exceeds the Largest file limit of %2)").arg(size(bound),size(limits.maxFileBytes)));continue;}
    result.files.append(info.absoluteFilePath());result.origins.append(path);batch+=plan.sourceBytes;result.diskBytes+=plan.peakBytes;
    continue;
   }
   // Files mode: every regular file under the folder; symlinks, sockets and devices are skipped.
   QDirIterator walk(info.absoluteFilePath(),QDir::Files|QDir::Hidden|QDir::NoSymLinks,QDirIterator::Subdirectories);
   while(walk.hasNext()){
    const auto file=walk.next();const auto entry=walk.fileInfo();
    if(!entry.isFile()||entry.isSymLink())continue;
    if(result.files.size()>=limits.maxFiles){counted=false;break;}
    addFile(file,entry,path);
   }
   if(!counted){reject(path,"input_excessive",QStringLiteral("folder has more than %1 files (the Files in a batch limit). Upload it as a .zip, or raise the limit in Settings → Advanced → Resource limits.").arg(limits.maxFiles));break;}
   continue;
  }
  if(!info.isFile()){reject(path,"source_unsupported","is not a regular file or folder");continue;}
  if(result.files.size()>=limits.maxFiles){reject(path,"input_excessive",QStringLiteral("exceeds the Files in a batch limit of %1").arg(limits.maxFiles));break;}
  addFile(info.absoluteFilePath(),info,path);
 }
 result.sourceBytes=batch;
 if(problems.isEmpty()&&result.files.isEmpty())reject(QStringLiteral("selection"),"input_excessive","contains no files to upload");
 if(problems.isEmpty()&&batch>limits.maxBatchBytes)reject(QStringLiteral("selection"),"input_excessive",QStringLiteral("totals %1 (exceeds the Largest batch limit of %2)").arg(size(batch),size(limits.maxBatchBytes)));
 if(problems.isEmpty()&&diskAvailable>=0&&result.diskBytes>diskAvailable) {
  // The cause is usually the reserve, not this file: say what's free, what's kept and what to do.
  const auto kept=QStringLiteral("%1 for the system").arg(ByteSize::fileSummary(disk.reserveBytes))+(disk.reservedBytes>0?QStringLiteral(" and %1 for uploads in progress").arg(ByteSize::fileSummary(disk.reservedBytes)):QString());
  // Up, so freeing this much is always enough.
  const auto shortfall=result.diskBytes+disk.reserveBytes+disk.reservedBytes-disk.freeBytes;
  const qint64 step=shortfall>=ByteSize::GiB?ByteSize::GiB/100:ByteSize::MiB;
  result.error={"disk_space_insufficient",QStringLiteral("Not enough free disk space. This upload needs %1. The disk with put.gd's data folder has %2 free, and put.gd reserves %3. Free up at least %4 and try again.").arg(ByteSize::fileSummary(result.diskBytes),ByteSize::fileSummary(disk.freeBytes),kept,ByteSize::summary((shortfall+step-1)/step*step)),{{"requiredBytes",double(result.diskBytes)},{"availableBytes",double(diskAvailable)},{"freeBytes",double(disk.freeBytes)},{"reserveBytes",double(disk.reserveBytes)},{"reservedBytes",double(disk.reservedBytes)}}};
 }
 if(!problems.isEmpty()){
  const auto more=problems.size()>listed.size()?QStringLiteral("\n… and %1 more").arg(problems.size()-listed.size()):QString();
  // Size refusals keep their own code when every problem is one; anything else is files_rejected.
  QString code=problems.first().toObject()["code"].toString();
  for(const auto& value:problems)if(value.toObject()["code"].toString()!=code)code.clear();
  if(code!="input_excessive"&&code!="destination_object_too_large"&&code!="destination_type_unsupported")code=QStringLiteral("files_rejected");
  result.error={code,(problems.size()==1?QStringLiteral("Upload didn't start. "):QStringLiteral("Upload didn't start.\n"))+listed.join('\n')+more,{{"files",problems}}};
  result.files.clear();result.origins.clear();
 }
 return result;
}
QString label(const Settings& settings,const QString& profileId){
 const auto value=settings.profiles.value(profileId).value("label").toString().trimmed();
 return value.isEmpty()?profileId:value;
}
namespace {
Destination destinationOf(const Settings& settings,const QString& profileId){
 const auto profile=settings.profiles.value(profileId);
 return {profile.value("provider").toString(),profileId,{},profile.value("settings").toObject(),profile.value("credentials").toObject()};
}
QString resolvedMode(const StorageProvider& provider,const Destination& destination,const QString& mode){
 return mode=="default"?provider.defaultPublicationMode(destination):mode;
}
// "A", "A or B", "A, B or C"; past three, "A, B, C or another saved destination".
QString spoken(const QList<Candidate>& alternatives){
 QStringList names;for(const auto& alternative:alternatives){if(names.size()==3)break;names.append(alternative.label.left(120));}
 if(alternatives.size()>3)names.append(QStringLiteral("another saved destination"));
 if(names.size()<2)return names.value(0);
 const auto last=names.takeLast();
 return names.join(QStringLiteral(", "))+QStringLiteral(" or ")+last;
}
}
bool servesSplit(const ProviderCapabilities& caps){return caps.encryptSplit&&!caps.serverNamesObjects;}
Error encryptedFileProblem(const ProviderCapabilities& caps,EncryptedPart part,qint64 bytes,const QString& label,bool upTo){
 const bool data=part==EncryptedPart::Data;
 const auto extension=data?QStringLiteral("bin"):QStringLiteral("html");
 auto problem=caps.fileProblem(QStringLiteral("encrypted.")+extension,bytes,label);
 if(!problem)return problem;
 const auto who=label.isEmpty()?QStringLiteral("This destination"):label;
 if(problem.code=="destination_type_unsupported")
  problem.message=data?QStringLiteral("%1 doesn't accept .bin files, and encrypted, a file over 64 MB uploads its data as a .bin file beside its page.").arg(who)
                      :QStringLiteral("%1 doesn't accept .html files, and encrypted, this file uploads as a .html page.").arg(who);
 else if(problem.code=="destination_object_too_large"){
  const auto limit=qint64(problem.details.value("maximumObjectBytes").toDouble());
  const auto kind=limit!=caps.maximumObjectBytes?"."+extension+" files ":QStringLiteral("files ");
  const auto amount=ByteSize::fileSummary(bytes);
  const auto sent=part==EncryptedPart::Data?(upTo?QStringLiteral("Encrypted, this file's data uploads beside its page as a file of up to %1.").arg(amount):QStringLiteral("Encrypted, this file's data uploads beside its page as a %1 file.").arg(amount))
                 :part==EncryptedPart::SplitPage?QStringLiteral("Encrypted, this file uploads as a %1 page, with its data in a file beside it.").arg(amount)
                 :(upTo?QStringLiteral("Encrypted, this file uploads as a page of up to %1.").arg(amount):QStringLiteral("Encrypted, this file uploads as a %1 page.").arg(amount));
  problem.message=QStringLiteral("%1 %2 accepts %3up to %4.").arg(sent,who,kind,ByteSize::fileSummary(limit));
 }
 problem.details.insert("encrypted",true);
 return problem;
}
Error fileProblem(const ProviderCapabilities& caps,const File& file,const QString& label,const Policy& policy,bool upTo){
 if(!policy.encrypt)return caps.fileProblem(file.first,file.second,label);
 // Unknown size: the page's type is all that's known (a negative size skips every size limit).
 if(file.second<0)return encryptedFileProblem(caps,EncryptedPart::Page,-1,label);
 // The inline form: one page holding the file, sized at its largest (encrypt::encryptedSize).
 const auto inlineProblem=[&](qint64 bytes){return encryptedFileProblem(caps,EncryptedPart::Page,encrypt::encryptedSize(bytes,false).page,label,true);};
 // The split form: the viewer page, exact, and the data file beside it at its largest.
 const auto splitProblem=[&](qint64 bytes)->Error{
  const auto sent=encrypt::encryptedSize(bytes,true);
  if(auto problem=encryptedFileProblem(caps,EncryptedPart::SplitPage,sent.page,label))return problem;
  return encryptedFileProblem(caps,EncryptedPart::Data,sent.data,label,true);
 };
 const bool split=file.second>policy.encryptInlineBytes;
 if(!upTo)return split?splitProblem(file.second):inlineProblem(file.second);
 // Only a bound: it may end up either form. Refused only when each form it could take is.
 auto inlined=inlineProblem(std::min(file.second,policy.encryptInlineBytes));
 if(!inlined||!split)return inlined;
 return splitProblem(file.second);
}
std::optional<Candidate> candidate(const Settings& settings,const ProviderRegistry& providers,const Policy& policy,const QString& profileId){
 if(!settings.profiles.contains(profileId))return std::nullopt;
 const auto profile=settings.profiles.value(profileId);
 const auto destination=destinationOf(settings,profileId);
 const auto provider=providers.find(destination.providerId);
 if(!provider||provider->validateSettings(destination.settings))return std::nullopt;
 const auto caps=provider->capabilities(destination);
 const auto mode=resolvedMode(*provider,destination,policy.publicationMode);
 if(mode=="private"&&!caps.privateUploads)return std::nullopt;
 if(policy.encrypt&&(!caps.encryptUnavailable.isEmpty()||mode=="private"||!policy.encryptReady||!policy.encryptReady(profileId,profile)))return std::nullopt;
 return Candidate{profileId,label(settings,profileId),caps};
}
QList<Candidate> eligibleDestinations(const Settings& settings,const ProviderRegistry& providers,const Policy& policy,const QList<File>& files,const QString& except){
 QList<Candidate> out;
 // Settings' own order, as Destinations lists them.
 for(const auto& value:settings.document.value("profiles").toArray()){
  const auto id=value.toObject().value("id").toString();
  if(id.isEmpty()||id==except)continue;
  auto found=candidate(settings,providers,policy,id);
  if(!found)continue;
  bool takes=true;for(const auto& file:files){
   if(fileProblem(found->caps,file,{},policy)){takes=false;break;}
   // Encrypted over the inline limit: a page and a data file beside it, which its links must serve.
   if(policy.encrypt&&file.second>policy.encryptInlineBytes&&!servesSplit(found->caps)){takes=false;break;}
  }
  if(takes)out.append(std::move(*found));
 }
 return out;
}
Fit fit(const Settings& settings,const ProviderRegistry& providers,const QString& profileId,const Policy& policy,const QList<File>& files){
 Fit result;
 const auto destination=destinationOf(settings,profileId);
 const auto provider=providers.find(destination.providerId);
 if(!provider)return result;
 const auto caps=provider->capabilities(destination);
 const auto name=label(settings,profileId);
 for(const auto& file:files)if(auto e=fileProblem(caps,file,name,policy)){result.problem=e;break;}
 if(!result.problem)return result;
 result.alternatives=eligibleDestinations(settings,providers,policy,files,profileId);
 return result;
}
Error withAlternatives(Error problem,const QList<Candidate>& alternatives){
 if(!problem||alternatives.isEmpty())return problem;
 problem.message+=QStringLiteral(" You can upload it to %1 instead.").arg(spoken(alternatives));
 QJsonArray listed;for(const auto& alternative:alternatives){if(listed.size()==10)break;listed.append(QJsonObject{{"profileId",alternative.profileId},{"label",alternative.label.left(120)}});}
 problem.details.insert("alternatives",listed);
 return problem;
}
QJsonObject describe(const Settings& settings,const ProviderRegistry& providers,const Candidate& candidate,const QString& publicationMode){
 const auto destination=destinationOf(settings,candidate.profileId);
 const auto provider=providers.find(destination.providerId);
 const auto mode=provider?resolvedMode(*provider,destination,publicationMode):publicationMode;
 const bool links=commandtext::givesLinks(settings.profiles.value(candidate.profileId));
 const auto name=candidate.label.left(120);
 const auto summary=mode=="private"?QStringLiteral("Private upload to %1").arg(name):links?QStringLiteral("Upload to %1 · Shared link").arg(name):QStringLiteral("Upload to %1").arg(name);
 return {{"profileId",candidate.profileId},{"label",name},{"fileRules",destinationrules::toJson(candidate.caps)},{"summary",summary},{"sharingMode",mode},{"links",links}};
}
}
