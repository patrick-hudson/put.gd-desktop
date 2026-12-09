#include "FileUploads.h"
#include "core/ArtifactStore.h"
#include "core/ByteSize.h"
#include "core/CommandText.h"
#include "core/DestinationRules.h"
#include "core/FolderZip.h"
#include "core/ImageTypes.h"
#include "core/UploadNaming.h"
#include "encrypt/EncryptPage.h"
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include "core/StringsList.h"
#include "putgd/strings/resident.h"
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
  if(!settings.profiles.contains(requested))route.error={"profile_not_found",putgd::strings::resident::file_uploads::no_destination_has_id(),{{"profileId",requested}}};
  else route.profileId=requested;
  return route;
 }
 // captureDefaults.profileId may be null even when its destination is upload.
 if(defaults["destination"]=="upload"&&defaults["profileId"].isString()&&settings.profiles.contains(defaults["profileId"].toString())){route.profileId=defaults["profileId"].toString();return route;}
 if(settings.profiles.size()==1){route.profileId=settings.profiles.cbegin().key();return route;}
 route.error={"destination_required",settings.profiles.isEmpty()?putgd::strings::resident::file_uploads::no_upload_destination_is_set():putgd::strings::resident::file_uploads::choose_a_destination_in_settings(),{{"destinations",int(settings.profiles.size())}}};
 return route;
}
QJsonObject routedDocument(const Settings& settings,const Route& route){
 auto document=settings.document;
 document["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId",route.profileId},{"publicationMode",route.publicationMode}};
 return document;
}
Error matchInstallation(const QString& requested,const QString& resident){
 if(requested==resident)return {};
 return {"installation_mismatch",resident=="appimage"?putgd::strings::resident::file_uploads::running_from_appimage():putgd::strings::resident::file_uploads::running_from_package(),{{"resident",resident},{"requested",requested}}};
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
  if(listed.size()<listedProblems)listed.append(putgd::strings::resident::file_uploads::problem_line(name.left(120),reason));
 };
 // The name an item would upload under: the naming policy decides, as for every upload.
 const auto named=[&](const QString& path,const QString& name)->bool{
  Artifact artifact;artifact.name=name;artifact.originalFile=true;artifact.mime=QStringLiteral("application/octet-stream");
  const auto chosen=UploadNaming::acquiredName(artifact,settings,action,QDateTime::currentDateTime());
  if(chosen.error){reject(path,chosen.error.code,putgd::strings::resident::file_uploads::name_contains_a_control_character());return false;}
  return true;
 };
 // #2428: a file too large for the destination, or for the Largest file limit, is left out while the rest
 // upload. Only the destination's own size rule: a linked destination's refusal (`followed`) stays whole-request.
 QJsonArray oversized;
 // Every one is kept (at most Files in a batch of them, which they count toward), so the counts said are true.
 const auto skip=[&](const QString& path,const QString& code,const QString& reason,qint64 bytes,qint64 limit,bool encrypted=false){
  oversized.append(QJsonObject{{"path",path},{"code",code},{"message",reason},{"bytes",double(bytes)},{"maximumObjectBytes",double(limit)},{"encrypted",encrypted}});
 };
 // What the destination takes: its own check's reason, or the plain limit's.
 const auto refusedBy=[&](const QString& path,const QString& name,qint64 bytes,const QString& plainReason,bool upTo=false){
  if(destination.check){
   if(auto e=upTo?destination.checkBound(name,bytes):destination.check(name,bytes)){
    const auto by=e.details.value("refusedBy").toString();
    if(e.code=="destination_object_too_large"&&!e.details.value("followed").toBool()&&(by.isEmpty()||by==e.details.value("profileId").toString())){skip(path,e.code,e.message,bytes,qint64(e.details.value("maximumObjectBytes").toDouble()),e.details.value("encrypted").toBool());}
    else reject(path,e.code,e.message);
    return true;
   }
   return false;
  }
  if(destination.maximumBytes>0&&bytes>destination.maximumBytes){skip(path,"destination_object_too_large",plainReason,bytes,destination.maximumBytes);return true;}
  return false;
 };
 const auto objectLimit=destination.maximumBytes;
 qint64 batch=0;bool counted=true;
 const auto addFile=[&](const QString& path,const QFileInfo& info,const QString& origin){
  if(!info.isReadable()){reject(path,"source_unavailable",putgd::strings::resident::file_uploads::cant_be_read());return;}
  if(info.size()==0){reject(path,"source_empty",putgd::strings::resident::file_uploads::is_empty());return;}
  if(!named(path,info.fileName()))return;
  if(refusedBy(path,info.fileName(),info.size(),putgd::strings::resident::file_uploads::is_size_destinations_limit_is(size(info.size()), size(objectLimit))))return;
  if(info.size()>limits.maxFileBytes){skip(path,"input_excessive",putgd::strings::resident::file_uploads::is_size_exceeds_the_largest(size(info.size()), size(limits.maxFileBytes)),info.size(),limits.maxFileBytes);return;}
  result.files.append(path);result.origins.append(origin);batch+=info.size();result.diskBytes+=info.size();
 };
 for(const auto& path:paths){
  if(!QFileInfo(path).isAbsolute()){reject(path,"invalid_path",putgd::strings::resident::file_uploads::is_an_absolute_path());continue;}
  const QFileInfo info(path);
  if(!info.exists()){reject(path,"source_missing",putgd::strings::resident::file_uploads::no_longer_exists());continue;}
  if(info.isDir()){
   if(!info.isReadable()||!info.isExecutable()){reject(path,"source_unavailable",putgd::strings::resident::file_uploads::cant_be_read());continue;}
   if(result.zipFolders){
    // A folder zipped is one file of the batch, left out or not.
    if(result.files.size()+oversized.size()>=limits.maxFiles){reject(path,"input_excessive",putgd::strings::resident::file_uploads::exceeds_the_files_in_a(limits.maxFiles));break;}
    const auto plan=FolderZip::plan(info.absoluteFilePath());
    if(plan.error){reject(path,plan.error.code,plan.error.message);continue;}
    if(!named(path,plan.archiveName))continue;
    // Checked against the archive's upper bound before writing: a compressible
    // folder whose archive would fit can still be refused here, and the message says so.
    const auto bound=std::max(plan.sourceBytes,plan.finalBound);
    if(refusedBy(path,plan.archiveName,bound,putgd::strings::resident::file_uploads::folder_could_zip_to_bound(size(bound), size(objectLimit)),true))continue;
    if(bound>limits.maxFileBytes){skip(path,"input_excessive",putgd::strings::resident::file_uploads::folder_could_zip_to_bound_2(size(bound), size(limits.maxFileBytes)),bound,limits.maxFileBytes);continue;}
    result.files.append(info.absoluteFilePath());result.origins.append(path);batch+=plan.sourceBytes;result.diskBytes+=plan.peakBytes;
    continue;
   }
   // Files mode: every regular file under the folder; symlinks, sockets and devices are skipped.
   QDirIterator walk(info.absoluteFilePath(),QDir::Files|QDir::Hidden|QDir::NoSymLinks,QDirIterator::Subdirectories);
   while(walk.hasNext()){
    const auto file=walk.next();const auto entry=walk.fileInfo();
    if(!entry.isFile()||entry.isSymLink())continue;
    if(result.files.size()+oversized.size()>=limits.maxFiles){counted=false;break;}
    addFile(file,entry,path);
   }
   if(!counted){reject(path,"input_excessive",putgd::strings::resident::file_uploads::folder_has_more_than_max(limits.maxFiles));break;}
   continue;
  }
  if(!info.isFile()){reject(path,"source_unsupported",putgd::strings::resident::file_uploads::is_a_regular_file_folder());continue;}
  if(result.files.size()+oversized.size()>=limits.maxFiles){reject(path,"input_excessive",putgd::strings::resident::file_uploads::exceeds_the_files_in_a(limits.maxFiles));break;}
  addFile(info.absoluteFilePath(),info,path);
 }
 // Left out only while something else uploads and no whole-request rule failed; otherwise they refuse
 // the request with the rest, as before (#2428).
 if(!problems.isEmpty()||result.files.isEmpty()){
  for(const auto& value:std::as_const(oversized)){const auto o=value.toObject();reject(o["path"].toString(),o["code"].toString(),o["message"].toString());}
 }else result.skipped=oversized;
 result.sourceBytes=batch;
 if(problems.isEmpty()&&result.files.isEmpty())reject(QStringLiteral("selection"),"input_excessive",putgd::strings::resident::file_uploads::contains_no_files_to_upload());
 if(problems.isEmpty()&&batch>limits.maxBatchBytes)reject(QStringLiteral("selection"),"input_excessive",putgd::strings::resident::file_uploads::totals_batch_exceeds_the_largest(size(batch), size(limits.maxBatchBytes)));
 if(problems.isEmpty()&&diskAvailable>=0&&result.diskBytes>diskAvailable) {
  // The cause is usually the reserve, not this file: say what's free, what's kept and what to do.
  const auto kept=disk.reservedBytes>0?putgd::strings::resident::file_uploads::kept_for_system_and_uploads(ByteSize::fileSummary(disk.reserveBytes),ByteSize::fileSummary(disk.reservedBytes))
                                      :putgd::strings::resident::file_uploads::kept_for_system(ByteSize::fileSummary(disk.reserveBytes));
  // Up, so freeing this much is always enough.
  const auto shortfall=result.diskBytes+disk.reserveBytes+disk.reservedBytes-disk.freeBytes;
  const qint64 step=shortfall>=ByteSize::GiB?ByteSize::GiB/100:ByteSize::MiB;
  result.error={"disk_space_insufficient",putgd::strings::resident::file_uploads::enough_free_disk_space_upload(ByteSize::fileSummary(result.diskBytes), ByteSize::fileSummary(disk.freeBytes), kept, ByteSize::summary((shortfall+step-1)/step*step)),{{"requiredBytes",double(result.diskBytes)},{"availableBytes",double(diskAvailable)},{"freeBytes",double(disk.freeBytes)},{"reserveBytes",double(disk.reserveBytes)},{"reservedBytes",double(disk.reservedBytes)}}};
 }
 if(!problems.isEmpty()){
  auto list=listed.join('\n');
  if(problems.size()>listed.size())list=putgd::strings::resident::file_uploads::more_problems(list,problems.size()-listed.size());
  // Size refusals keep their own code when every problem is one; anything else is files_rejected.
  QString code=problems.first().toObject()["code"].toString();
  for(const auto& value:problems)if(value.toObject()["code"].toString()!=code)code.clear();
  if(code!="input_excessive"&&code!="destination_object_too_large"&&code!="destination_type_unsupported")code=QStringLiteral("files_rejected");
  result.error={code,problems.size()==1?putgd::strings::resident::file_uploads::didnt_start_one(list):putgd::strings::resident::file_uploads::didnt_start_many(list),{{"files",problems}}};
  result.error.withoutLead=list;
  result.files.clear();result.origins.clear();
 }
 if(result.error)result.skipped={};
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
 if(alternatives.size()>3)names.append(putgd::strings::resident::file_uploads::another_saved_destination());
 return strings::list(names,strings::Conjunction::Or);
}
}
Error fileProblem(const ProviderCapabilities& caps,const File& file,const QString& label,const Policy& policy,bool upTo){
 if(!policy.encrypt)return caps.fileProblem(file.first,file.second,label);
 return destinationrules::encryptedProblem(caps,file.second,encrypt::encryptedForms(policy.encryptInlineBytes),label,upTo);
}
Error unusable(const Settings& settings,const ProviderRegistry& providers,const Policy& policy,const QString& profileId){
 const auto name=label(settings,profileId);
 auto plain=policy;plain.encrypt=false;
 if(policy.encrypt&&candidate(settings,providers,plain,profileId))
  {Error e{"destination_unavailable",putgd::strings::resident::file_uploads::name_cant_take_encrypted_uploads(name),{{"profileId",profileId}}};e.cause=putgd::strings::resident::file_uploads::cant_take_encrypted_uploads(name);return e;}
 plain.publicationMode=QStringLiteral("share");
 if(candidate(settings,providers,plain,profileId))
  {Error e{"destination_unavailable",putgd::strings::resident::file_uploads::name_doesnt_support_uploads_choose(name),{{"profileId",profileId}}};e.cause=putgd::strings::resident::file_uploads::doesnt_support_private_uploads(name);return e;}
 // Where to fix it, as OperationService's destinationPage names it (#2421): "Destinations → <name>", or Destinations.
 const auto own=settings.profiles.value(profileId).value("label").toString().trimmed();
 return {"destination_unavailable",own.isEmpty()?putgd::strings::resident::file_uploads::cant_take_uploads_check_destinations(name):putgd::strings::resident::file_uploads::cant_take_uploads_check_destination(name, own),{{"profileId",profileId}}};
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
QList<Candidate> eligibleDestinations(const Settings& settings,const ProviderRegistry& providers,const Policy& policy,const QList<File>& files,const QString& except,const QList<bool>& upTo){
 QList<Candidate> out;
 // Settings' own order, as Destinations lists them.
 for(const auto& value:settings.document.value("profiles").toArray()){
  const auto id=value.toObject().value("id").toString();
  if(id.isEmpty()||id==except)continue;
  auto found=candidate(settings,providers,policy,id);
  if(!found)continue;
  bool takes=true;for(qsizetype i=0;i<files.size();++i){
   const auto& file=files[i];const bool bound=upTo.value(i,false);
   if(fileProblem(found->caps,file,{},policy,bound)){takes=false;break;}
   // Encrypted over the inline limit: a page and a data file beside it, which its links must serve.
   if(policy.encrypt&&!bound&&file.second>policy.encryptInlineBytes&&!servesSplit(found->caps)){takes=false;break;}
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
 const auto where=spoken(alternatives);
 if(problem.cause.isEmpty())problem.cause=problem.message;
 problem.message=putgd::strings::resident::file_uploads::with_alternatives(problem.message,where);
 if(!problem.withoutLead.isEmpty())problem.withoutLead=putgd::strings::resident::file_uploads::with_alternatives(problem.withoutLead,where);
 QJsonArray listed;for(const auto& alternative:alternatives){if(listed.size()==10)break;listed.append(QJsonObject{{"profileId",alternative.profileId},{"label",alternative.label.left(120)}});}
 problem.details.insert("alternatives",listed);
 return problem;
}
namespace {
std::optional<ProviderCapabilities> capabilitiesOf(const Settings& settings,const ProviderRegistry& providers,const QString& profileId){
 if(!settings.profiles.contains(profileId))return std::nullopt;
 const auto destination=destinationOf(settings,profileId);
 const auto provider=providers.find(destination.providerId);
 if(!provider)return std::nullopt;
 return provider->capabilities(destination);
}
}
QStringList acceptedTypes(const Settings& settings,const ProviderRegistry& providers,const QString& profileId){
 const auto caps=capabilitiesOf(settings,providers,profileId);
 return caps?caps->acceptedTypes:QStringList{};
}
bool refusesType(const Settings& settings,const ProviderRegistry& providers,const QString& profileId,const QString& fileName){
 const auto caps=capabilitiesOf(settings,providers,profileId);
 return caps&&caps->fileProblem(fileName,0).code==QLatin1String("destination_type_unsupported");
}
Error linkRefusal(const Settings& settings,const ProviderRegistry& providers,const Policy& policy,const QString& profileId,const QString& linkId,const File& file,const Error& problem,bool copiedText){
 if(!problem)return {};
 Refusals refusals;refusals.profileId=profileId;refusals.linkId=linkId;refusals.policy=policy;refusals.total=1;refusals.copiedText=copiedText;
 if(problem.code==QLatin1String("destination_object_too_large"))refusals.tooLargeForLink.append(file);
 else if(problem.code==QLatin1String("destination_type_unsupported"))refusals.neitherTakes.append(file);
 else{refusals.linkUnusable.append(file);refusals.linkProblem=problem;}
 return refusal(settings,providers,refusals);
}
bool takesOnlySomeTypes(const Settings& settings,const ProviderRegistry& providers,const QString& profileId){
 const auto caps=capabilitiesOf(settings,providers,profileId);
 return caps&&!caps->acceptedTypes.isEmpty();
}
QString otherUploads(const Settings& settings,const ProviderRegistry& providers,const QString& profileId){
 const auto link=settings.profiles.value(profileId).value("otherUploads").toString();
 if(link==profileId||!settings.profiles.contains(link))return {};
 // #2465: the visible rule decides, not the stored link. Where the card doesn't show, the link does nothing.
 return takesOnlySomeTypes(settings,providers,profileId)?link:QString();
}
std::optional<Candidate> follow(const Settings& settings,const ProviderRegistry& providers,const Policy& policy,const QString& profileId,const File& file,bool upTo,Error* linkRefusal){
 if(linkRefusal)*linkRefusal={};
 const auto caps=capabilitiesOf(settings,providers,profileId);
 if(!caps||caps->fileProblem(file.first,file.second).code!=QLatin1String("destination_type_unsupported"))return std::nullopt;
 const auto link=otherUploads(settings,providers,profileId);
 if(link.isEmpty())return std::nullopt;
 auto found=candidate(settings,providers,policy,link);
 // The linked destination itself: why it can't be used for this upload, under its own name.
 if(!found){if(linkRefusal)*linkRefusal=unusable(settings,providers,policy,link);return std::nullopt;}
 // The linked destination takes it under its own rules, as this upload sends it (#2405: encrypted, a folder by its bound).
 if(auto problem=fileProblem(found->caps,file,found->label,policy,upTo)){if(linkRefusal)*linkRefusal=problem;return std::nullopt;}
 // Encrypted and over the inline limit, it goes as a page with a data file beside it, which the link's links must serve
 // together (CodeRabbit). An unknown size (a recording before its export) is checked once it is known.
 if(policy.encrypt&&!upTo&&file.second>policy.encryptInlineBytes&&!servesSplit(found->caps)){
  if(linkRefusal)*linkRefusal={"destination_unavailable",putgd::strings::resident::file_uploads::left_cant_serve_an_encrypted(found->label.left(120)),{{"profileId",found->profileId}}};
  return std::nullopt;
 }
 return found;
}
Error withOtherUploadsFix(Error problem,const Settings& settings,const ProviderRegistry& providers,const QString& profileId){
 if(problem.code!=QLatin1String("destination_type_unsupported")||!otherUploads(settings,providers,profileId).isEmpty()||!takesOnlySomeTypes(settings,providers,profileId))return problem;
 // The destination's own sentence ("Imgur doesn't accept .mp4 files."), the alternatives kept as data only, then R.
 const auto cause=problem.cause.isEmpty()?problem.message:problem.cause;
 problem.message=putgd::strings::resident::file_uploads::with_recovery(cause,recovery(label(settings,profileId)));
 problem.details.insert("profileId",profileId);
 problem.details.insert("otherUploads",QJsonValue::Null);
 problem.details.insert("refusedBy",profileId);
 problem.details.insert("cause",cause);
 return ruleRefusal(problem,true);
}
QString typePhrase(const QStringList& acceptedTypes,bool start){return destinationrules::typePhrase(acceptedTypes,start);}
QString recovery(const QString& name){return destinationrules::otherUploadsRecovery(name);}
QString typeWords(const QString& fileName){
 const auto base=fileName.section('/',-1);const auto dot=base.lastIndexOf('.');
 const auto extension=dot>0?base.mid(dot+1).toLower():QString();
 return extension.isEmpty()?putgd::strings::resident::file_uploads::files_without_extension():putgd::strings::resident::file_uploads::type_files(extension);
}
QString shortName(const QString& name){
 constexpr int most=28;
 if(name.size()<=most)return name;
 // The start and the end (its extension) stay; the middle goes.
 const int tail=qMin(10,int(name.size())/3);
 return name.left(most-tail-1)+QChar(0x2026)+name.right(tail);
}
namespace {
QString named(const QStringList& names){
 QStringList shown;for(const auto& name:names){if(shown.size()==2)break;shown.append(shortName(name.section('/',-1)));}
 if(names.size()==1)return shown.value(0);
 if(names.size()==2)return strings::list(shown,strings::Conjunction::And);
 return putgd::strings::resident::file_uploads::two_and_more(shown.value(0),shown.value(1),names.size()-2);
}
bool oneType(const QStringList& names){
 for(const auto& name:names)if(typeWords(name)!=typeWords(names.value(0)))return false;
 return true;
}
QStringList namesOf(const QList<File>& files){QStringList out;for(const auto& file:files)out.append(file.first);return out;}
}
QString refusedPhrase(const QStringList& names,int total){
 if(names.isEmpty())return {};
 if(names.size()>=total&&oneType(names))return typeWords(names.first());
 if(names.size()>=total)return putgd::strings::resident::file_uploads::these_files(names.size(),named(names));
 return putgd::strings::resident::file_uploads::some_of_these_files(names.size(),total,named(names));
}
QString typeBecause(const QStringList& names,bool copiedText){
 if(copiedText)return putgd::strings::resident::file_uploads::because_no_copied_text();
 if(!names.isEmpty()&&oneType(names))return putgd::strings::resident::file_uploads::because_no_type(typeWords(names.first()));
 return putgd::strings::resident::file_uploads::because_no_files();
}
QString followedBecause(Capability capability){
 return capability==Capability::EncryptedLinks?putgd::strings::resident::file_uploads::because_no_encrypted_links():putgd::strings::resident::file_uploads::because_no_albums();
}
QString destinationChangedNote(const Settings& settings,const QString& to,const QString& from,const QString& because){
 return putgd::strings::resident::file_uploads::destination_changed(label(settings,to).left(120),label(settings,from).left(120),because);
}
Error refusal(const Settings& settings,const ProviderRegistry& providers,const Refusals& r){
 if(r.notTaken.isEmpty()&&r.neitherTakes.isEmpty()&&r.tooLargeForLink.isEmpty()&&r.tooLarge.isEmpty()&&r.linkUnusable.isEmpty())return {};
 const auto own=label(settings,r.profileId).left(120);const auto link=r.linkId.isEmpty()?QString():label(settings,r.linkId).left(120);
 QStringList causes;QJsonArray files;bool typed=false,sized=false;
 const auto list=[&](const QList<File>& refused,const QString& code,const QString& by){
  for(const auto& file:refused)if(files.size()<200)files.append(QJsonObject{{"name",file.first.section('/',-1)},{"code",code},{"refusedBy",by}});
 };
 if(!r.notTaken.isEmpty()){
  typed=true;list(r.notTaken,"destination_type_unsupported",r.profileId);
  causes.append(r.copiedText?putgd::strings::resident::file_uploads::refuses_copied_text(own):putgd::strings::resident::file_uploads::refuses_files(own,refusedPhrase(namesOf(r.notTaken),r.total)));
 }
 if(!r.neitherTakes.isEmpty()){
  typed=true;list(r.neitherTakes,"destination_type_unsupported",r.linkId);
  causes.append(r.copiedText?putgd::strings::resident::file_uploads::neither_takes_copied_text(own,link):putgd::strings::resident::file_uploads::neither_takes_files(own,link,refusedPhrase(namesOf(r.neitherTakes),r.total)));
 }
 if(!r.linkUnusable.isEmpty()){
  // The link takes the type but can't take this upload (its settings, its sharing): its own reason (Sol A9).
  typed=true;list(r.linkUnusable,r.linkProblem.code.isEmpty()?QStringLiteral("destination_unavailable"):r.linkProblem.code,r.linkId);
  const auto reason=r.linkProblem.cause.isEmpty()?r.linkProblem.message:r.linkProblem.cause;
  causes.append(reason.isEmpty()?putgd::strings::resident::file_uploads::cant_take_this_upload(link):reason);
 }
 if(!r.tooLargeForLink.isEmpty()){
  sized=true;list(r.tooLargeForLink,"destination_object_too_large",r.linkId);
  const auto caps=capabilitiesOf(settings,providers,r.linkId);
  const auto first=r.tooLargeForLink.first();
  const auto limit=caps?caps->maximumBytesFor(first.first):0;
  const bool typedLimit=caps&&limit!=caps->maximumObjectBytes;
  if(r.tooLargeForLink.size()==1){
   const auto size=ByteSize::fileSummary(first.second),most=ByteSize::fileSummary(limit);
   if(r.copiedText)causes.append(typedLimit?putgd::strings::resident::file_uploads::copied_text_over_type_limit(size,link,typeWords(first.first),most):putgd::strings::resident::file_uploads::copied_text_over_limit(size,link,most));
   else{const auto name=shortName(first.first.section('/',-1));causes.append(typedLimit?putgd::strings::resident::file_uploads::file_over_type_limit(name,size,link,typeWords(first.first),most):putgd::strings::resident::file_uploads::file_over_limit(name,size,link,most));}
  }
  else if(int(r.tooLargeForLink.size())>=r.total)causes.append(putgd::strings::resident::file_uploads::these_files_too_large(r.tooLargeForLink.size(),link,ByteSize::fileSummary(limit)));
  else causes.append(putgd::strings::resident::file_uploads::some_files_too_large(r.tooLargeForLink.size(),r.total,link,ByteSize::fileSummary(limit)));
 }
 const bool fixable=!causes.isEmpty();
 if(!r.tooLarge.isEmpty()){
  sized=true;list(r.tooLarge,"destination_object_too_large",r.profileId);
  // Its existing explanation, without a leading "Upload didn't start." (the title says that).
  causes.append(r.tooLargeProblem.withoutLead.isEmpty()?r.tooLargeProblem.message:r.tooLargeProblem.withoutLead);
 }
 const auto cause=causes.join(' '); // whole sentences, side by side
 const auto refusedBy=!r.neitherTakes.isEmpty()||!r.tooLargeForLink.isEmpty()||!r.linkUnusable.isEmpty()?r.linkId:r.profileId;
 QJsonObject details{{"profileId",r.profileId},{"otherUploads",r.linkId.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(r.linkId)},{"refusedBy",refusedBy},{"files",files},{"cause",cause}};
 // The saved destinations that would take every refused item: data for agents, never said in the notice.
 QList<File> refused=r.notTaken+r.neitherTakes+r.tooLargeForLink+r.tooLarge+r.linkUnusable;
 QJsonArray alternatives;for(const auto& alternative:eligibleDestinations(settings,providers,r.policy,refused,r.profileId)){if(alternatives.size()==10)break;alternatives.append(QJsonObject{{"profileId",alternative.profileId},{"label",alternative.label.left(120)}});}
 details["alternatives"]=alternatives;
 const auto code=typed&&sized?QStringLiteral("files_rejected"):typed?QStringLiteral("destination_type_unsupported"):QStringLiteral("destination_object_too_large");
 return ruleRefusal({code,fixable?putgd::strings::resident::file_uploads::with_recovery(cause,recovery(own)):cause,details},fixable);
}
QString leftOut(const Settings& settings,const QString& profileId,const QJsonArray& skipped,int total){
 if(skipped.isEmpty())return {};
 const auto own=label(settings,profileId).left(120);
 const auto nameOf=[](const QJsonObject& entry){auto name=entry.value("name").toString();if(name.isEmpty())name=entry.value("path").toString().section('/',-1);return shortName(name);};
 if(skipped.size()==1){
  const auto entry=skipped.first().toObject();const auto name=nameOf(entry);
  const auto bytes=qint64(entry.value("bytes").toDouble()),limit=qint64(entry.value("maximumObjectBytes").toDouble());
  if(entry.value("code").toString()=="input_excessive")return putgd::strings::resident::file_uploads::name_is_bytes_over_the(name, ByteSize::fileSummary(bytes), ByteSize::fileSummary(limit));
  if(entry.value("encrypted").toBool()||limit<=0)return putgd::strings::resident::file_uploads::name_is_too_large_own(name, own);
  return putgd::strings::resident::file_uploads::name_is_bytes_own_accepts(name, ByteSize::fileSummary(bytes), own, ByteSize::fileSummary(limit));
 }
 // Several: by the one limit they share when they share it, else by name.
 qint64 limit=-1;bool shared=true;QStringList names;
 for(const auto& value:skipped){
  const auto entry=value.toObject();if(names.size()<3)names.append(nameOf(entry));
  const auto own=entry.value("code").toString()=="input_excessive"||entry.value("encrypted").toBool()?-2:qint64(entry.value("maximumObjectBytes").toDouble());
  if(limit==-1)limit=own;else if(limit!=own)shared=false;
 }
 const bool some=total>int(skipped.size());
 if(shared&&limit>0)return some?putgd::strings::resident::file_uploads::some_left_out_over_limit(skipped.size(),total,own,ByteSize::fileSummary(limit)):putgd::strings::resident::file_uploads::left_out_over_limit(skipped.size(),own,ByteSize::fileSummary(limit));
 const auto listed=skipped.size()<=2?strings::list(names.mid(0,2),strings::Conjunction::And):putgd::strings::resident::file_uploads::two_and_more(names.value(0),names.value(1),skipped.size()-2);
 return some?putgd::strings::resident::file_uploads::some_left_out(skipped.size(),total,listed):putgd::strings::resident::file_uploads::left_out(skipped.size(),listed);
}
void markLeftOut(QJsonObject& request,QString& note,const Settings& settings,const QString& profileId,const QJsonArray& skipped,int total){
 if(skipped.isEmpty())return;
 // Files left out earlier in the same request (an image-only check before acquisition) stay named with these, and the
 // count is still of everything the request named.
 auto kept=request.value("skipped").toArray();
 for(const auto& value:skipped){auto entry=value.toObject();if(entry.value("name").toString().isEmpty())entry["name"]=entry.value("path").toString().section('/',-1);entry.remove("path");entry.remove("index");kept.append(entry);}
 if(request.contains("selected"))total=request.value("selected").toInt();
 const auto before=request.value("leftOut").toString();
 if(!before.isEmpty()){note.remove(before);note=note.simplified();}
 const auto sentence=leftOut(settings,profileId,kept,total);
 request["skipped"]=kept;request["selected"]=total;request["leftOut"]=sentence;
 note=note.isEmpty()?sentence:note+" "+sentence;
}
Error capabilityRefusal(const Settings& settings,const ProviderRegistry& providers,const QString& profileId,Capability capability,bool linkCan){
 const auto link=otherUploads(settings,providers,profileId);
 if(!link.isEmpty()&&linkCan)return {};
 const auto own=label(settings,profileId).left(120);
 const bool encrypted=capability==Capability::EncryptedLinks;const auto other=label(settings,link).left(120);
 const auto cause=link.isEmpty()?(encrypted?putgd::strings::resident::file_uploads::cant_make_encrypted_links(own):putgd::strings::resident::file_uploads::cant_show_albums(own))
                                :(encrypted?putgd::strings::resident::file_uploads::neither_makes_encrypted_links(own,other):putgd::strings::resident::file_uploads::neither_shows_albums(own,other));
 const QJsonObject details{{"profileId",profileId},{"otherUploads",link.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(link)},{"refusedBy",link.isEmpty()?profileId:link},{"cause",cause},{"files",QJsonArray{}},{"alternatives",QJsonArray{}}};
 return ruleRefusal({capability==Capability::EncryptedLinks?QStringLiteral("encrypt_unavailable"):QStringLiteral("page_unavailable"),putgd::strings::resident::file_uploads::with_recovery(cause,recovery(own)),details},true);
}
QString followFor(const Settings& settings,const ProviderRegistry& providers,const QString& profileId,const std::function<bool(const QString&)>& usable){
 if(profileId.isEmpty()||usable(profileId))return profileId;
 const auto link=otherUploads(settings,providers,profileId);
 return !link.isEmpty()&&usable(link)?link:QString();
}
QJsonObject describe(const Settings& settings,const ProviderRegistry& providers,const Candidate& candidate,const QString& publicationMode){
 const auto destination=destinationOf(settings,candidate.profileId);
 const auto provider=providers.find(destination.providerId);
 const auto mode=provider?resolvedMode(*provider,destination,publicationMode):publicationMode;
 const bool links=commandtext::givesLinks(settings.profiles.value(candidate.profileId));
 const auto name=candidate.label.left(120);
 const auto summary=mode=="private"?putgd::strings::resident::file_uploads::upload_to_name(name):links?putgd::strings::resident::file_uploads::upload_to_name_shared_link(name):putgd::strings::resident::file_uploads::upload_to_name_2(name);
 return {{"profileId",candidate.profileId},{"label",name},{"fileRules",destinationrules::toJson(candidate.caps)},{"summary",summary},{"sharingMode",mode},{"links",links}};
}
}
