#include "core/Recovery.h"
#include "OperationService.h"
#include "ShortenerClient.h"
#include "core/Shorteners.h"
#include "putgd/strings/core.h"
#include "putgd/strings/resident.h"
#include "encrypt/EncryptPage.h"
#include "HistoryService.h"
#include "StorageLocations.h"
#include "DestinationTestJournal.h"
#include "core/DestinationCheck.h"
#include "core/LinkFormat.h"
#include "core/CommandText.h"
#include "core/ImagePages.h"
#include "client/SessionProtocol.h"
#include "core/BuildInfo.h"
#include "core/Log.h"
#include "core/RunMarker.h"
#include "core/ReleaseLink.h"
#include <QBuffer>
#include <QTemporaryDir>
#include <future>
#include <QSet>
#include <QSysInfo>
#include <QElapsedTimer>
#include <QImageReader>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include "core/UploadNaming.h"
#include "core/EncryptJob.h"
#include "core/HelperFiles.h"
#include "encrypt/PageBundle.h"
#include "core/HostEnvironment.h"
#include "FileUploads.h"
#include "core/DestinationRules.h"
#include "core/ImageTypes.h"
#include "FalseAlarmReports.h"
#include "core/ImageJob.h"
#include "core/ImageFormat.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QScopeGuard>
#include <QTimer>
#include <QUuid>
#include <QLocale>
#include <QtEndian>
#include <chrono>
#include <thread>
#include <vector>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <QBuffer>
#include <QSet>
#include <QImageReader>
#endif
namespace putgd {
namespace {
// #2429/#2430: what the input or a limit refused before anything was sent (a file moved since it was copied, an empty
// or oversized item, a destination's own rule, not enough room to queue it) is a refusal, not a failure. The title
// already says the upload didn't start, so the message doesn't repeat it.
// `clipboardRead`: the clipboard itself was read, where an empty clipboard or one holding nothing put.gd uploads
// (source_unsupported) is the input's refusal too.
Error inputRefusal(Error e,bool clipboardRead=false){
 static const QStringList codes{"source_missing","source_empty","invalid_path","input_excessive","destination_object_too_large","destination_type_unsupported","files_rejected","disk_space_insufficient"};
 if(!e||isRuleRefusal(e)||!(codes.contains(e.code)||(clipboardRead&&e.code=="source_unsupported")))return e;
 // The network-share diagnosis stays the file manager client's (UploadClient unreachableOverFuse): a file on a GVfs mount that is gone is not
 // "moved or deleted", so that refusal keeps its failure path and the client's own words.
 const auto gvfs=QDir(qEnvironmentVariable("XDG_RUNTIME_DIR")).filePath(QStringLiteral("gvfs"))+'/';
 // Only when the mount itself is gone, as the client checks: a file deleted from a connected share was deleted.
 for(const auto& value:e.details.value("files").toArray()){
  const auto path=value.toObject().value("path").toString();
  if(value.toObject().value("code").toString()=="source_missing"&&path.startsWith(gvfs)&&!QFileInfo::exists(gvfs+path.mid(gvfs.size()).section('/',0,0)))return e;
 }
 if(e.code=="files_rejected")for(const auto& value:e.details.value("files").toArray())if(value.toObject().value("code").toString()=="source_unavailable")return e;
 if(!e.withoutLead.isEmpty())e.message=std::exchange(e.withoutLead,{});
 // Selected files that are gone: what happened and what to do, not a bare "no longer exists".
 if(const auto files=e.details.value("files").toArray();e.code=="files_rejected"&&!files.isEmpty()){
  QStringList names;bool missing=true;
  for(const auto& value:files){const auto file=value.toObject();missing&=file.value("code").toString()=="source_missing";if(names.size()<3)names.append(file.value("path").toString().section('/',-1).left(120));}
  if(missing){
   auto shown=names.value(0);for(qsizetype i=1;i<names.size();++i)shown=strings::core::list::middle(shown,names[i]);
   e.message=files.size()==1?putgd::strings::resident::operation_service::file_moved(names.first()):putgd::strings::resident::operation_service::files_moved(files.size(),files.size()>3?putgd::strings::resident::operation_service::names_and_more(shown):shown);
  }
 }
 if(!e.details.contains("cause"))e.details.insert("cause",e.message);
 return ruleRefusal(e);
}
// Another name for a taken candidate. A fresh random-characters name (#1729) can repeat another
// item's pending name in the batch, so it is drawn again, up to 32 times, until it does not.
QString renamedAwayFrom(const Settings& settings,const QString& name,int maximumBytes,const QSet<QString>& taken) {
 const auto* fresh=settings.namingMode=="generated"?&settings.randomName:nullptr;
 auto renamed=UploadNaming::renamedCandidate(name,maximumBytes,fresh);
 for(int draws=1;draws<32&&taken.contains(renamed);++draws)renamed=UploadNaming::renamedCandidate(name,maximumBytes,fresh);
 // Still another item's name: fall back to the UUID suffix, which does not repeat.
 if(taken.contains(renamed))renamed=UploadNaming::renamedCandidate(name,maximumBytes);
 return renamed;
}
QSet<QString> otherCandidates(const QList<OperationItem>& items,int index) {
 QSet<QString> names;for(int other=0;other<items.size();++other)if(other!=index)names.insert(items[other].candidate);return names;
}
// Clean library pages leave this process once it has been quiet for this long.
constexpr int imagePageDelayMs=30*1000;
QString uuid() {return QUuid::createUuid().toString(QUuid::WithoutBraces);}
Error unsupported() {return {"source_unsupported",putgd::strings::resident::operation_service::screen_capture_clipboard_access_arent(),{}};}
bool terminalUpload(const QString& s) {return s=="uploaded"||s=="skipped"||s=="conflict"||s=="local_only";}
const QLoggingCategory& providerLog(const QString& provider) {return provider=="s3"||provider=="cloudflare-r2"?logS3():provider=="proton-drive"?logProton():logOperation();}
// #2118: why a destination whose encrypted-page check hasn't passed can't encrypt, and what to do.
// Every per-upload place says it the same way: the editor, recording review, putgd-cli and MCP.
// #2420: where a destination's own settings are, as the main window shows them: its page on the
// Destinations tab (not Settings), named when it has a name.
QString destinationPage(const QString& label) {return label.isEmpty()?putgd::strings::resident::operation_service::destinations():putgd::strings::resident::operation_service::destinations_label(label);}
QString encryptCheckMessage(const QJsonObject& check,const QJsonObject& profile) {
 const auto label=profile.value("label").toString().trimmed();const auto name=label.isEmpty()?putgd::strings::resident::operation_service::destination():label;
 const auto state=check.value("state").toString();
 if(state=="failed")return putgd::strings::resident::operation_service::encrypt_check_failed(name,check.value("reason").toString(),destinationPage(label));
 if(state=="changed")return putgd::strings::resident::operation_service::name_changed_after_its_encrypted(name, destinationPage(label));
 return putgd::strings::resident::operation_service::name_needs_one_passed_test(name, destinationPage(label));
}
// #2079: an encrypted file opens only from its link, which a private upload doesn't get.
QString encryptNeedsLink() {return putgd::strings::resident::operation_service::encrypted_files_open_only_from();}
qint64 artifactBytes(const Operation& op) {qint64 total=0;for(const auto& item:op.items)total+=item.artifact.bytes;return total;}
QJsonObject itemFields(const Operation& op,const OperationItem& item) {return {{"operationId",op.id},{"itemId",item.artifact.id},{"provider",op.destination.providerId}};}
// A diagnostics upload (#123) has no action route: it goes to the destination
// it was accepted for and asks for a link.
// A file-manager upload (#1105) goes to the destination and publication mode
// resolved when it was accepted, stored in its own captureDefaults.
ActionSettings routeOf(const Operation& op) {
 if(op.action==OperationService::diagnosticsAction)return {"upload",op.destination.profileId,{},"share"};
 // #2179: a page goes to the destination it was shared to, always with a link.
 if(op.action==OperationService::pageAction)return {"upload",op.destination.profileId,{},"share"};
 if(op.action==OperationService::fileManagerAction){
  const auto defaults=op.settings.document["captureDefaults"].toObject();
  // #2407: an edit the editor's destination choice kept on this computer stays local, on Retry and after a restart too.
  if(defaults["destination"].toString()=="local")return {"local",{},{},"default"};
  return {"upload",op.destination.profileId,{},defaults["publicationMode"].toString("default")};
 }
 return op.settings.actions.value(op.action);
}
QJsonObject uploadReviewOptions(const Operation& op,const ProviderRegistry& providers) {
 const auto route=routeOf(op);
 if(route.destination!="upload"||op.destination.profileId.isEmpty()){
  const bool archive=op.settings.archive.keepUploads;
  return {{"destination","local"},{"sharingMode",archive?"local":"none"},{"links",false},{"summary",archive?putgd::strings::resident::operation_service::save_to_the_local_archive():putgd::strings::resident::operation_service::no_output_enabled_save_a()}};
 }
 const auto profile=op.settings.profiles.value(op.destination.profileId);
 auto mode=route.publicationMode;
 if(mode=="default")if(auto provider=providers.find(op.destination.providerId))mode=provider->defaultPublicationMode(op.destination);
 const auto label=profile["label"].toString(op.destination.profileId);
 // A destination that gives no links (an SFTP server without a Link address, #1871) never promises one.
 const bool links=commandtext::givesLinks(profile);
 const auto summary=mode=="private"?putgd::strings::resident::operation_service::upload_to_label(label):links?putgd::strings::resident::operation_service::upload_to_label_shared_link(label):putgd::strings::resident::operation_service::upload_target(label);
 return {{"destination",label},{"sharingMode",mode},{"summary",summary},{"links",links}};
}
// On-demand previews (#190) answer within historyPreviewReplyMs: at most this
// long queued, then a local copy check and a decode of up to 10 s each.
constexpr qsizetype maximumQueuedPreviews=3;
constexpr qint64 maximumPreviewWaitMs=20000;
constexpr int maximumPreviewVerifyMs=10000;
static_assert(maximumPreviewWaitMs+maximumPreviewVerifyMs+10000<historyPreviewReplyMs);
// Regeneration uses a retained artifact or local copy only while its size
// and SHA-256 still match the stored file.
Error sameFile(const Artifact& copy,const std::shared_ptr<std::atomic_bool>& cancelled,int deadlineMs,const QString& snapshot) {
 const Error missing{"preview_source_missing",putgd::strings::resident::operation_service::neither_the_stored_file_nor(),{}};
 const QFileInfo info(copy.path);if(!info.isFile()||info.isSymLink()||info.size()!=copy.bytes||copy.sha256.isEmpty())return missing;
 qint64 remaining=copy.bytes;
 QFile file(copy.path),output(snapshot);if(!file.open(QIODevice::ReadOnly))return missing;
 if(!snapshot.isEmpty()&&!output.open(QIODevice::WriteOnly|QIODevice::Truncate))return missing;
 QCryptographicHash hash(QCryptographicHash::Sha256);QByteArray chunk(1<<20,Qt::Uninitialized);QElapsedTimer clock;clock.start();
 for(;;) {
  if(cancelled->load())return {"cancelled",putgd::strings::resident::operation_service::preview_cancelled(),{}};
  if(clock.elapsed()>deadlineMs)return {"preview_timeout",putgd::strings::resident::operation_service::checking_the_local_file_took(),{}};
  const auto read=file.read(chunk.data(),chunk.size());if(read<0)return missing;if(read==0)break;
  if(read>remaining)return missing;
  remaining-=read;
  if(!snapshot.isEmpty()&&output.write(chunk.constData(),read)!=read)return missing;
  hash.addData(QByteArrayView(chunk.constData(),read));
 }
 if(remaining||(!snapshot.isEmpty()&&!output.flush()))return missing;
 if(QString::fromLatin1(hash.result().toHex())!=copy.sha256)return {"preview_source_changed",putgd::strings::resident::operation_service::the_local_file_changed_since(),{}};
 return {};
}
}
QJsonObject UnavailableSource::capabilities() const {return {{"region",false},{"window",false},{"desktop",false},{"clipboardImport",QJsonArray{}},{"clipboardResult",QJsonArray{}},{"shortcuts",false},{"reason","native_adapter_unavailable"}};}
void UnavailableSource::acquire(const QString&,const ResourceLimits&,std::function<void(PayloadResult)> cb) {cb({{},unsupported()});}
void UnavailableSource::copy(const CopyPayload&,std::function<void(Error)> cb) {cb(unsupported());}
OperationService::OperationService(QString root,SettingsService& settings,ProviderRegistry& providers,SourceAdapter& source,QObject* parent):QObject(parent),root_(std::move(root)),settings_(settings),providers_(providers),source_(source),heapReclamationTimer_(this),observationTimer_(this),installation_(host::installationClass()) {
 // Workers consult the current selection after routing, including on a retry of an old operation.
 const auto refreshShorteners=[this]{
  const auto snapshot=settings_.snapshot();
  std::lock_guard guard(shortenerMutex_);
  shortenersByProfile_.clear();
  for(auto it=snapshot.profiles.cbegin();it!=snapshot.profiles.cend();++it)
   if(const auto def=shorteners::find(snapshot.document,it.value()["shortener"].toString());!def.isEmpty())
    shortenersByProfile_.insert(it.key(),def);
 };
 refreshShorteners();
 connect(&settings_,&SettingsService::accepted,this,refreshShorteners);
 connect(&settings_,&SettingsService::accepted,this,[this](const QString&){emit settingsAccepted();});
 observationTimer_.setSingleShot(true);observationTimer_.setInterval(250);
 connect(&observationTimer_,&QTimer::timeout,this,[this]{
  QSet<QString> ids;{std::lock_guard lock(observationsMutex_);ids=std::exchange(observationsDirty_,{});observationScheduled_=false;}
  for(const auto& id:ids)emit changed(id);
  if(!ids.isEmpty())emit observationsChanged();
 });
 uploadSlots_.setCapacity(settings_.snapshot().limits.concurrentUploads);
 source_.setRegionScreenshotFirst(settings_.snapshot().regionSelectionMode=="screenshot_first");
 connect(&settings_,&SettingsService::accepted,this,[this]{uploadSlots_.setCapacity(settings_.snapshot().limits.concurrentUploads);source_.setRegionScreenshotFirst(settings_.snapshot().regionSelectionMode=="screenshot_first");pump();});
 RecordingService::Host host;
 host.reviewOptions=[this](const Operation& op){
  auto options=uploadReviewOptions(op,providers_);
  options["annotationDefaults"]=op.settings.annotationDefaults["video"].toObject();
  // What the destination takes and where else the clip could go, so the review says a
  // clip won't fit before Upload and offers a destination that would take it.
  if(const auto choices=uploadChoices(op);!choices.isEmpty())options["upload"]=choices;
  // #2079: the review's Encrypt toggle starts from the destination's setting.
  // Shown for an upload route, whatever the destination is called.
  if(const auto encrypt=encryptToggle(op);!encrypt.isEmpty())options["encrypt"]=encrypt;
  return options;
 };
 host.encrypt=[this](const QString& id,bool on){recordEncrypt(id,on);};
 host.encryptRefusal=[this](const Operation& op)->Error{
  const auto options=encryptOptions(op);
  // #2118: only the encrypted-page check missing is encrypt_check_required, as on every other path.
  if(options["checkRequired"].toBool())return {"encrypt_check_required",putgd::strings::resident::operation_service::or_without_encryption(options["reason"].toString()),{}};
  if(!options["available"].toBool())return {"encrypt_unavailable",putgd::strings::resident::operation_service::upload_without_encryption(options["reason"].toString(putgd::strings::resident::operation_service::encrypted_links_arent_available_upload())),{}};
  // A saved passphrase that isn't loaded is said now, as the upload would say it after the export.
  if(options["passphrase"].toBool()){QString loaded;{std::lock_guard lock(encryptHooksMutex_);if(encryptPassphrase_)loaded=encryptPassphrase_(op.destination.profileId,op.settings.profiles.value(op.destination.profileId));}
   if(loaded.isEmpty())return {"encrypt_passphrase_locked",putgd::strings::resident::operation_service::the_encrypted_links_passphrase_isnt(),{}};}
  return {};
 };
 host.encryptChoice=[this](const Operation& op){return encryptOptions(op)["on"].toBool();};
 host.uploadCheck=[this](const Operation& op,const QString& profileId,const QString& name,qint64 bytes,bool encrypt){return recordingUploadCheck(op,profileId,name,bytes,encrypt);};
 // "Other uploads go to": a clip its own destination refuses for its format (an MP4 on an image host) goes to the linked one.
 host.follow=[this](const Operation& op,const QString& name,qint64 bytes,bool encrypt){
  // An encrypted clip its image-only destination can't encrypt goes where encrypted uploads go, whatever its format
  // (an encrypted GIF on an Images-only uploader); a plain one follows only a type refusal (CodeRabbit).
  // The accepted destination, as the rest of this check reads op.settings (CodeRabbit).
  const auto provider=providers_.find(op.destination.providerId);
  if(encrypt&&FileUploads::takesOnlySomeTypes(op.settings,providers_,op.destination.profileId)&&(!provider||!provider->capabilities(op.destination).encryptUnavailable.isEmpty()))
   if(const auto link=encryptingProfile(op.settings,op.destination.profileId);!link.isEmpty()&&link!=op.destination.profileId)return link;
  const auto link=FileUploads::follow(op.settings,providers_,uploadPolicy(op,encrypt),op.destination.profileId,{name,bytes});
  return link?link->profileId:QString();
 };
 host.rebind=[this](Operation& op,const QString& profileId){return rebindDestination(op,profileId);};
 host.followed=[](Operation& op,const QString& from,const QString& fileName){routed(op,op.settings,from,FileUploads::typeBecause({fileName},false));};
 host.settings=[this]{return settings_.snapshot();};
 host.accept=[this](Operation& op){return acceptRecording(op);};
 host.persist=[this](const Operation& op,std::function<void(Error)> done){const auto path=databasePath();background([path,op](Error& e){HistoryStore store(path);e=store.saveOperation(op);return QJsonObject{};},[done](Error e,QJsonObject){done(e);});};
 host.observe=[this](const Operation& op){observe(op.publicJson());emit changed(op.id);emit observationsChanged();};
 host.admit=[this](Operation op,ClipboardPayload payload,std::function<void()> released){
  auto flag=active_.value(op.id);if(!flag){released();return;}
  // #2079: an upload request that said encrypt decides; the review toggle's choice doesn't override it.
  if(op.encrypt.contains("requested")){std::lock_guard lock(encryptHooksMutex_);encryptChoices_.remove(op.id);}
  Job job{op,std::move(payload),true,flag,{}};
  // The staged export stays until the artifact store has streamed it.
  job.payloadLease=std::shared_ptr<qint64>(new qint64(0),[released](qint64* value){released();delete value;});
  admitUpload(std::move(job));
 };
 host.finish=[this](Operation op){finish(op);};
 host.remember=[this](const QJsonObject& preferences){settings_.patchAsync({{"preferences",preferences}},settings_.revision(),[](Result){});};
 auto scrollHost=host;
 scrollHost.shortcuts=[this]{return shortcutStatus();};
 scrollHost.accept=[this](Operation& op){return acceptScroll(op);};
 scrollHost.admit=[this,admit=host.admit](Operation op,ClipboardPayload payload,std::function<void()> released){
  if(op.action=="edit") {editingId_=op.id;editor_=std::make_shared<EditorSession>();scrollEditorReleases_[op.id]=std::move(released);if(op.settings.captureStyle.enabled)styledEdits_.insert(op.id);startEditing(op,active_.value(op.id),std::move(payload));}
  // One scrolling capture at a time: the mode is the one its invoke or scroll.prepare set (#1804).
  else {if(!sensitiveModes_.contains(op.id))sensitiveModes_.insert(op.id,scrollSensitiveMode_);admit(op,std::move(payload),std::move(released));}
 };
 scroll_=std::make_unique<ScrollCaptureService>(root_+"/scroll",std::move(scrollHost),this);
 TextService::Host textHost;
 textHost.settings=host.settings;textHost.persist=host.persist;textHost.observe=host.observe;
 textHost.accept=[this](Operation& op,const TextService::Acceptance& acceptance){return acceptText(op,acceptance);};
 textHost.finish=[this](Operation op){finishText(std::move(op));};
 textHost.copy=[this](const Operation& op,const QString& text,std::function<void(Error)> done){copyRecognizedText(op,text,std::move(done));};
 textHost.background=[this](std::function<void()> work,std::function<void()> done){background([work=std::move(work)](Error&){work();return QJsonObject{};},[done=std::move(done)](Error,QJsonObject){done();});};
 textHost.reclaim=[this]{requestHeapReclamation();};
 text_=std::make_unique<TextService>(std::move(textHost),this);
 connect(text_.get(),&TextService::finished,this,&OperationService::textFinished);
 recording_=std::make_unique<RecordingService>(root_+"/recording",std::move(host),this);
 connect(recording_.get(),&RecordingService::changed,this,[this](const QString& id){emit changed(id);emit observationsChanged();});
 cleanupTimer_.setInterval(cleanupSchedule_.intervalMs);
 connect(&cleanupTimer_,&QTimer::timeout,this,&OperationService::cleanupExpired);
 heapReclamationTimer_.setSingleShot(true);
 connect(&heapReclamationTimer_,&QTimer::timeout,this,[this] {
  if(!heapReclamationPending_||!heapReclamationIdle())return;
#ifdef __GLIBC__
  // Return only allocator-owned free pages. Live Qt widgets and clipboard MIME
  // remain owned by their existing objects; no cache or native theme is purged.
  QElapsedTimer elapsed;elapsed.start();
  malloc_trim(0);
  lastHeapReclamationUsec_=elapsed.nsecsElapsed()/1000;
  ++heapReclamationCount_;
  imagePagesPending_=true;
#endif
  heapReclamationPending_=false;
  scheduleHeapReclamation();
 });
 imagePageTimer_.setSingleShot(true);
 connect(&imagePageTimer_,&QTimer::timeout,this,[this] {
  if(!imagePagesPending_||!heapReclamationIdle())return;
  // Runs after the quiet that follows an interaction, so none of its own pages fault back mid-way.
  QElapsedTimer elapsed;elapsed.start();
  const auto release=releaseCleanImagePages();
  lastImagePageReleaseUsec_=elapsed.nsecsElapsed()/1000;lastImagePageReleaseBytes_=release.bytes;
  ++imagePageReleaseCount_;
  imagePagesPending_=false;
 });
 recoverJournal();
}
void OperationService::recoverJournal() {
 if(stopping_)return;
 const auto path=databasePath(),artifactsRoot=root_+"/artifacts";
 background([this,path,artifactsRoot](Error& e) {
  if(!QDir().mkpath(root_)||!QFile::setPermissions(root_,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner)) {e={"history_io",putgd::strings::resident::operation_service::couldnt_create_put_gds_data(),{}};return QJsonObject{};}
  if(!journalOwner_||!journalOwner_->isLocked()) {journalOwner_=std::make_unique<QLockFile>(root_+"/resident.lock");journalOwner_->setStaleLockTime(0);}
  if(!journalOwner_->isLocked()&&!journalOwner_->tryLock(0)) {
   // Qt removes a well-formed lock whose owner is gone; one it cannot verify as stale (malformed or unreadable) is left
   // alone, with the manual step, and no owner is ever named (#1576).
   e=journalOwner_->error()==QLockFile::LockFailedError?StorageLocations::journalLockBusy("journal_busy",root_+"/resident.lock"):Error{"history_io",putgd::strings::resident::failure::journal_lock(),{}};return QJsonObject{};
  }
  // Unsubmitted editor sources and recording exports never survive their resident.
  EditorJob::discardStaging(root_+"/editing");
  // #1820: covered copies of a selection's files wait here only until their upload acquires them.
  EditorJob::discardStaging(root_+"/covered");
  EditorJob::discardStaging(root_+"/styled");
  RecordingService::discardStaging(root_+"/recording");
  // Earlier destination tests' journals lose their signed links before any test is admitted (#1680).
  scrubDestinationTestJournals(root_+"/destination-tests");
  destinationTestsReady_=true;
  HistoryStore store(path);e=store.error();if(e)return QJsonObject{};e=store.indexPublications(providers_);if(e)return QJsonObject{};e=store.forgetUnsafeKeys();if(e)return QJsonObject{};ArtifactStore artifacts(artifactsRoot);artifacts.discardIncomplete();const auto recovered=store.recover(&e);
  // A recovery that failed partway is retried whole: a later write below must not clear its error (#1576).
  if(e)return QJsonObject{};
  for(auto op:recovered)if(op.items.isEmpty()) {auto batch=artifacts.recover(op.id);if(batch.error) {op.error=batch.error;e=store.saveOperation(op);if(e)break;}else if(!batch.artifacts.isEmpty()) {for(const auto& artifact:std::as_const(batch.artifacts)) {OperationItem item;item.artifact=artifact;item.publicationId=uuid();op.items.append(item);}op.error=recoveryError("operation_interrupted", putgd::strings::resident::operation_service::upload_was_interrupted_before_it(), strings::resident::recovery::retry_in_history(), {});e=store.saveOperation(op);if(e)break;}}
  return QJsonObject{};
 },[this](Error e,QJsonObject) {
  startupError_=e;ready_=!e;
#ifdef __GLIBC__
  if(ready_) {heapReclamationPending_=true;scheduleHeapReclamation();}
#endif
  emit initialized();
  if(ready_) {cleanupTimer_.start();QTimer::singleShot(cleanupSchedule_.startupDelayMs,this,&OperationService::cleanupExpired);}
  else if(!stopping_) {
   const int pause=std::min(recoveryRetryMs_<<std::min(recoveryAttempts_,4),30000);
   ++recoveryAttempts_;
   QTimer::singleShot(pause,this,&OperationService::recoverJournal);
  }
 });
}
OperationService::~OperationService() {shutdown();}
void OperationService::shutdown() {if(stopping_)return;stopping_=true;shutdownCancel_->store(true);cleanupTimer_.stop();if(cleanupStop_)cleanupStop_->store(true);heapReclamationTimer_.stop();imagePageTimer_.stop();observationTimer_.stop();for(auto flag:std::as_const(active_)) flag->store(true);{std::lock_guard lock(itemCancelsMutex_);for(const auto& items:std::as_const(itemCancels_))for(const auto& flag:items)flag->store(true);}uploadSlots_.close();if(scroll_)scroll_->shutdown();if(text_)text_->shutdown();if(recording_)recording_->shutdown();if(ocrModels_)ocrModels_->shutdown();if(editor_)editor_->cancel();for(const auto& check:std::as_const(checkSessions_))check->cancel();checkQueue_.clear();invalidateCopyEligibility();source_.cancelAcquisition();
 // Cancelling scrolling capture and text recognition above can enqueue final journal writes.
 workersClosed_=true;
 for(auto* thread:threads_) {thread->wait();delete thread;}
 threads_.clear();
}
bool OperationService::heapReclamationIdle() const {
 return !stopping_&&threads_.isEmpty()&&queue_.isEmpty()&&running_==0&&active_.isEmpty()&&copies_.isEmpty()&&!currentCopy_&&selectingId_.isEmpty()&&payloadBytes_->load()==0&&!(recording_&&recording_->active());
}
void OperationService::scheduleHeapReclamation() {
 if(!heapReclamationIdle())return;
 if(heapReclamationPending_)heapReclamationTimer_.start(2000);
 else if(imagePagesPending_)imagePageTimer_.start(imagePageDelayMs);
}
void OperationService::requestHeapReclamation() {
 if(stopping_)return;
 heapReclamationPending_=true;scheduleHeapReclamation();
}
void OperationService::requestImagePageRelease() {
 if(stopping_)return;
 imagePagesPending_=true;
 // A pending trim schedules the release itself; work that is still running
 // schedules it when it drains.
 if(!heapReclamationPending_&&!imagePageTimer_.isActive()&&heapReclamationIdle())imagePageTimer_.start(imagePageDelayMs);
}
void OperationService::background(std::function<QJsonObject(Error&)> work,JsonReply reply) {
 if(workersClosed_)return;
 heapReclamationTimer_.stop();imagePageTimer_.stop();
 QPointer<OperationService> self(this);auto* thread=QThread::create([self,work=std::move(work),reply=std::move(reply)] {Error error;auto result=work(error);if(self) QMetaObject::invokeMethod(self,[self,reply,error,result] {if(self&&!self->stopping_) reply(error,result);},Qt::QueuedConnection);});
 threads_.append(thread);connect(thread,&QThread::finished,this,[this,thread=QPointer<QThread>(thread)] {
  // shutdown() may have waited for and deleted it already.
  if(!thread)return;
  threads_.removeOne(thread);thread->deleteLater();
  // Every worker opens its own journal connection and frees its page cache and
  // query results on exit, read-only ones included (#1184). Arm the idle gate
  // here so no caller has to remember to; failed startup has nothing to return.
  if(ready_&&!stopping_)heapReclamationPending_=true;
  scheduleHeapReclamation();
 });thread->start();
}
std::shared_ptr<std::timed_mutex> OperationService::objectLock(const Destination& d,const QJsonObject& object,const QString& name) {
 // Adapters supply their real destination/object identity, independent of profile revisions.
 auto provider=providers_.find(d.providerId);
 const auto key=provider?provider->serializationKey(d,object,name):d.providerId+name;
 std::lock_guard guard(locksMutex_);
 for(auto it=locks_.begin();it!=locks_.end();) {
  if(it.value().expired())it=locks_.erase(it);
  else ++it;
 }
 auto lock=locks_.value(key).lock();
 if(!lock) {
  lock=std::make_shared<std::timed_mutex>();
  locks_.insert(key,lock);
 }
 return lock;
}
std::shared_ptr<DestinationLease> OperationService::destinationLease(const Destination& d) {
 // Proton serializes per account, so the credential reference names the destination.
 const auto key=d.providerId+"\n"+QString::fromUtf8(QJsonDocument(d.credentialReference).toJson(QJsonDocument::Compact));
 std::lock_guard guard(locksMutex_);
 for(auto it=leases_.begin();it!=leases_.end();) {if(it.value().expired())it=leases_.erase(it);else ++it;}
 auto lease=leases_.value(key).lock();
 if(!lease){lease=std::make_shared<DestinationLease>();leases_.insert(key,lease);}
 return lease;
}
std::shared_ptr<std::atomic_bool> OperationService::itemCancellation(const QString& operation,const QString& item) {
 std::lock_guard lock(itemCancelsMutex_);auto& flag=itemCancels_[operation][item];
 if(!flag)flag=std::make_shared<std::atomic_bool>(false);
 return flag;
}
void OperationService::forgetItemCancellations(const QString& operation) {std::lock_guard lock(itemCancelsMutex_);itemCancels_.remove(operation);}
void OperationService::storageActivityDelta(int delta) {
 QPointer<OperationService> owner(this);
 QMetaObject::invokeMethod(this,[owner,delta] {
  if(!owner||owner->stopping_)return;
  const bool before=owner->storageActive();owner->storageRequests_+=delta;
  if(before!=owner->storageActive())emit owner->storageActivityChanged();
 },Qt::QueuedConnection);
}
// Coalesce transient progress without rewriting the durable publication journal.
// The map has at most the existing active-operation limit; one timer wake is
// queued regardless of how often a provider reports. No payload bytes are copied.
void OperationService::observe(const QJsonObject& document){
 const auto id=document["id"].toString();bool schedule=false;
 {std::lock_guard lock(observationsMutex_);const auto existing=observations_.constFind(id);if(existing!=observations_.cend()&&*existing==document)return;observations_[id]=document;observationsDirty_.insert(id);if(!observationScheduled_){observationScheduled_=true;schedule=true;}}
 if(schedule){QPointer<OperationService> owner(this);QMetaObject::invokeMethod(this,[owner]{if(owner&&!owner->stopping_)owner->observationTimer_.start();},Qt::QueuedConnection);}
}
QJsonArray OperationService::activeObservations() const {
 QJsonArray result;std::lock_guard lock(observationsMutex_);
 for(const auto& document:observations_)if(Operation::activeState(document["state"].toString()))result.append(document);
 return result;
}
void OperationService::clearObservation(const QString& id){std::lock_guard lock(observationsMutex_);observations_.remove(id);observationsDirty_.remove(id);}
QJsonObject OperationService::currentObservation(QJsonObject document)const{
 // A finished operation that still holds its slot says so: Retry waits for it to clear (#1578).
 if(settling(document["id"].toString()))document["settling"]=true;
 if(QStringList{"completed","partial","failed","cancelled","interrupted"}.contains(document["state"].toString()))return document;
 QJsonObject live;{std::lock_guard lock(observationsMutex_);live=observations_.value(document["id"].toString());}if(live.isEmpty())return document;
 document["phase"]=live["phase"];if(live.contains("sensitive"))document["sensitive"]=live["sensitive"]; // #1804: kinds and counts
 auto items=document["items"].toArray();QHash<QString,QJsonObject> observedItems;
 for(const auto& value:live["items"].toArray()){const auto observed=value.toObject();const auto id=observed["artifact"].toObject()["id"].toString();if(!observedItems.contains(id))observedItems.insert(id,observed);}
 for(qsizetype i=0;i<items.size();++i){auto item=items[i].toObject();const auto observed=observedItems.constFind(item["artifact"].toObject()["id"].toString());if(observed!=observedItems.cend()){item["phase"]=(*observed)["phase"];item["uploadProgress"]=(*observed)["uploadProgress"]; }items[i]=item;}
 document["items"]=items;return document;
}
void OperationService::invoke(const QString& action,JsonReply reply,const QJsonObject& requested,bool agent) {
 // A tray click's xdg-activation token brings an open editor forward (#657);
 // only the tray passes it, session requests cannot.
 auto stripped=requested;const auto activationToken=stripped.take("activationToken").toString();
 // #1804: who answers a sensitive text finding: a person at a prompt, or the caller through operation.decide.
 const auto sensitiveValue=stripped.take("sensitiveText");
 const QJsonObject options=stripped; // const: operator[] must not insert
 emit explicitRequest();
 if(!ready_) {reply(notReadyError(),{});return;}
 if(!sensitiveValue.isUndefined()&&sensitiveValue!="prompt"&&sensitiveValue!="report"){reply({"invalid_request",putgd::strings::resident::operation_service::sensitivetext_is_prompt_report(),{}},{});return;}
 const auto sensitiveMode=sensitiveValue.toString(QStringLiteral("report"));
 // Screen recording is its own session: the tray opens or raises it, a global
 // shortcut toggles it (prepare, start, stop) so the keyboard can end a recording.
 // Capture scrolling region & edit (#2183): its own hotkey and menu entry, the same capture as edit with source scroll.
 if(action==Settings::scrollEditActionName()){if(!options.isEmpty()){reply({"invalid_request",putgd::strings::resident::operation_service::capture_scrolling_region_edit_takes(),{}},{});return;}if(const auto refusal=desktopLoginRefusal()){reply(refusal,{});return;}if(!scroll_->active())scrollSensitiveMode_=sensitiveMode;scroll_->invoke(true,reply);return;}
 if(action=="scroll"||(action=="edit"&&options["source"]=="scroll")){if((action=="scroll"&&!options.isEmpty())||(action=="edit"&&options.size()!=1)){reply({"invalid_request",putgd::strings::resident::operation_service::invalid_scroll_action_parameters(),{}},{});return;}if(const auto refusal=desktopLoginRefusal()){reply(refusal,{});return;}if(!scroll_->active())scrollSensitiveMode_=sensitiveMode; /* a running capture keeps the mode it started with */scroll_->invoke(action=="edit",reply);return;}
 if(scroll_->active()){reply({"scroll_active",putgd::strings::resident::failure::scroll_active(),{{"operationId",scroll_->activeId()}}},{});return;}
 if(action==Settings::recordingActionName()) {
  const auto mode=options["mode"].toString("open");
  if((!options.isEmpty()&&!(options.size()==1&&options.contains("mode")))||(mode!="open"&&mode!="toggle")){reply({"invalid_request",putgd::strings::resident::operation_service::the_record_action_takes_mode(),{}},{});return;}
  if(const auto refusal=desktopLoginRefusal()){reply(refusal,{});return;}
  if(editor_){reply({"editor_active",putgd::strings::resident::operation_service::an_image_edit_is_already(),{{"operationId",editingId_}}},{});return;}
  recording_->invoke(mode,reply,activationToken);return;
 }
 if(action==Settings::shortenActionName()){
  if(!options.isEmpty()){reply({"invalid_request",strings::resident::shorteners::no_options(),{}},{});return;}
  shortenClipboard(std::move(reply));return;
 }
 // Copy text (#1428) is route-free and never reaches the upload pipeline: a
 // region selected as for Capture region, read by the helper, then one copy.
 if(action==Settings::textActionName()) {
  const auto delay=options["delaySeconds"];
  if((!options.isEmpty()&&!(options.size()==1&&options.contains("delaySeconds")))||(!delay.isUndefined()&&(!delay.isDouble()||delay.toDouble()!=delay.toInt()||!Settings::captureDelayChoices().contains(delay.toInt())))){reply({"invalid_request",putgd::strings::resident::operation_service::the_text_action_takes_delayseconds(),{}},{});return;}
  QJsonObject params{{"source","region"},{"copy",true},{"agent",agent}};if(delay.toInt()>0)params["delaySeconds"]=delay.toInt();
  recognizeText(params,std::move(reply));return;
 }
 // Copy image (#2178) is route-free too: a region, then its PNG on the clipboard only.
 if(action==Settings::imageCopyActionName()){copyRegionImage(options,std::move(reply));return;}
 return invokeCapture(action,std::move(reply),options,activationToken,sensitiveMode);
}
void OperationService::invokeCapture(const QString& requestedAction,JsonReply reply,const QJsonObject& requested,const QString& activationToken,const QString& sensitiveMode) {
 // Repeat last region (#1363) is a region capture of a remembered rectangle: it
 // has its own key and entry, and the region action's output, name and history.
 const bool repeat=requestedAction==Settings::repeatActionName();
 const QString action=repeat?QStringLiteral("region"):requestedAction;
 if(!Settings::actionNames().contains(action)) {reply({"invalid_action",putgd::strings::resident::operation_service::unknown_sharing_action(),{}},{});return;}
 // delaySeconds (#1363): region, window, monitor and desktop captures, a repeat
 // and an edit of a screen capture can start after 3, 5 or 10 seconds; 0 is immediate.
 auto stripped=requested;const auto delayValue=stripped.take("delaySeconds");
 // #1893: captureStyle true opens a file's edit with the capture style on (Edit again of a styled capture's original).
 const auto styleValue=stripped.take("captureStyle");
 // #2079: encrypt true or false overrides the destination's Encrypted links setting for this upload.
 const auto encryptValue=stripped.take("encrypt");
 const QJsonObject options=stripped; // const: operator[] must not insert
 const int delay=delayValue.toInt();
 if(!delayValue.isUndefined()&&(!Settings::delayableAction(requestedAction)||!delayValue.isDouble()||delayValue.toDouble()!=delay||!Settings::captureDelayChoices().contains(delay))){reply({"invalid_request",putgd::strings::resident::operation_service::capture_delay_rules(),{}},{});return;}
 // Edit & upload acquires from a chosen source, by default the native region
 // selector; every other action is its own source and takes no other options.
 const auto source=repeat?requestedAction:action=="edit"?options["source"].toString("region"):action;
 const auto sourcePath=options["path"].toString();
 if((action!="edit"&&!options.isEmpty())||(action=="edit"&&(!QStringList{"region","window","desktop","clipboard","file"}.contains(source)||(source=="file")!=options.contains("path")||(source=="file"&&!QDir::isAbsolutePath(sourcePath))))){reply({"invalid_request",putgd::strings::resident::operation_service::edit_sources_are_region_window(),{}},{});return;}
 // An edit of the clipboard or a file reads no screen, so it has nothing to delay.
 if(!styleValue.isUndefined()&&(action!="edit"||source!="file"||!styleValue.isBool())){reply({"invalid_request",putgd::strings::resident::operation_service::capturestyle_is_an_edit_of(),{}},{});return;}
 if(!encryptValue.isUndefined()&&!encryptValue.isBool()){reply({"invalid_request",putgd::strings::resident::operation_service::encrypt_is(),{}},{});return;}
 if(action=="edit"&&delay>0&&!Settings::delayableEditSource(source)){reply({"invalid_request",putgd::strings::resident::operation_service::delayseconds_applies_to_an_edit(),{}},{});return;}
 if(action=="edit"&&editor_){editor_->request("raise",activationToken.isEmpty()?QJsonObject{}:QJsonObject{{"activationToken",activationToken}},[](Error,QJsonObject){});reply({"editor_active",putgd::strings::resident::operation_service::edit_in_progress(),{{"operationId",editingId_}}},{});return;}
 if(action=="edit"&&recording_->active()){reply({"recording_active",putgd::strings::resident::operation_service::a_recording_is_already_running(),{{"operationId",recording_->activeId()}}},{});return;}
 // #2118: encrypt true where the destination's encrypted-page check hasn't passed captures nothing,
 // once the request is otherwise valid.
 if(encryptValue.toBool())if(auto refusal=encryptRefusal(action)){reply(refusal,{});return;}
 const bool interactive=source!="clipboard"&&source!="file";
 // #3767: on GNOME before the first post-install re-login, screen capture cannot start yet; refuse
 // synchronously so the UI restores its window instead of closing it onto an empty desktop.
 if(interactive)if(const auto refusal=desktopLoginRefusal()){reply(refusal,{});return;}
 auto snapshot=settings_.snapshot();if(active_.size()>=snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads) {reply({"queue_full",putgd::strings::resident::failure::action_limit(),{}},{});return;}
 if(interactive&&!selectingId_.isEmpty()) {reply({"busy_selecting",putgd::strings::resident::failure::selection_active(),{}},{});return;}
 const auto route=snapshot.actions.value(action);
 const bool upload=route.destination=="upload"&&!route.profileId.isEmpty();
 if(!upload&&!snapshot.archive.keepUploads&&!(action=="edit"&&(source=="clipboard"||source=="file"))){reply({"output_required",putgd::strings::resident::failure::output_disabled(),{}},{});return;}
 Operation op;op.id=uuid();op.action=action;op.settings=snapshot;op.settingsRevision=settings_.revision();op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.invocation=upload?++invocation_:invalidateCopyEligibility();op.clipboardRevision=source_.clipboardRevision();
 if(upload) {const auto profile=snapshot.profiles.value(route.profileId);op.destination={profile["provider"].toString(),route.profileId,settings_.revision(),profile["settings"].toObject(),profile["credentials"].toObject()};if(auto bindErr=acceptDestination(op.destination)){reply(bindErr,{});return;}
  // "Other uploads go to": an encrypted capture goes to the linked destination of one that can't encrypt.
  // The upload's own choice, else the destination's Encrypted links setting.
  const bool encrypting=encryptValue.isBool()?encryptValue.toBool():profile["encrypt"].toObject().value("mode").toString(QStringLiteral("off"))!="off";
  if(encrypting)if(const auto link=encryptingProfile(snapshot,route.profileId);!link.isEmpty()&&link!=route.profileId){if(auto weaker=passphraseCarried(snapshot,route.profileId,link,false)){reply(weaker,{});return;}if(auto moved=moveDestination(op,link,true)){reply(moved,{});return;}op.encrypt={{"requested",true}};routed(op,snapshot,route.profileId,FileUploads::followedBecause(FileUploads::Capability::EncryptedLinks),QStringLiteral("encryptedLinks"));}
  // #2431: a private upload to a destination that takes only some types goes to its linked destination when that one
  // can upload privately; otherwise nothing starts (a rule, not a failure).
  if(op.request.isEmpty()){Error privateRefusal;const auto to=privateProfile(snapshot,route.profileId,route.publicationMode,privateRefusal);
   if(privateRefusal){reply(privateRefusal,{});return;}
   if(to!=route.profileId){if(auto moved=moveDestination(op,to,encrypting)){reply(moved,{});return;}routed(op,snapshot,route.profileId,privateBecause(),QStringLiteral("private"));}}}
 if(encryptValue.isBool())op.encrypt={{"requested",encryptValue.toBool()}};
 auto flag=std::make_shared<std::atomic_bool>(false);active_.insert(op.id,flag);sensitiveModes_.insert(op.id,sensitiveMode);if(upload)beginUploadCopies(op,source=="clipboard");if(interactive)selectingId_=op.id;if(action=="edit"){editingId_=op.id;editor_=std::make_shared<EditorSession>();{std::lock_guard lock(encryptHooksMutex_);encryptOpen_.insert(op.id);}if((interactive&&snapshot.captureStyle.enabled)||styleValue.toBool())styledEdits_.insert(op.id);}
 // An edit uploads only when its editor is done; every other upload follows its capture at once.
 if(upload&&action!="edit")anticipate(op);
#ifdef __GLIBC__
 heapReclamationPending_=true;
#endif
 // Preview reports terminal metadata only. Latch it on the session thread so
 // it can stop either checkpoint continuation without ever delivering pixels.
 auto earlyError=std::make_shared<Error>();QPointer<OperationService> owner(this);
 auto earlyTerminal=[owner,id=op.id,earlyError](Error error) {
  if(!owner||!error)return;
  auto latch=[owner,id,earlyError,error=std::move(error)]() mutable {
   if(owner&&!owner->stopping_&&owner->active_.contains(id)&&!*earlyError)*earlyError=std::move(error);
  };
  if(QThread::currentThread()==owner->thread())latch();
  else QMetaObject::invokeMethod(owner,std::move(latch),Qt::QueuedConnection);
 };
 preparedOwners_.insert(op.id);
 auto released=[owner,id=op.id,earlyError,flag] {
  if(!owner)return;
  auto release=[owner,id,earlyError,flag] {
   if(!owner||owner->stopping_||!owner->active_.contains(id)||!owner->preparedOwners_.remove(id))return;
   const bool finished=owner->finishedPrepared_.remove(id);
   // A legacy adapter reports no independent helper during preparation. Keep
   // its ordinary interactive reservation; early terminal/drain can release it.
   if(owner->selectingId_==id&&(*earlyError||flag->load()||finished))owner->selectingId_.clear();
   if(finished){owner->active_.remove(id);owner->settled(id);}
  };
  if(QThread::currentThread()==owner->thread())release();
  else QMetaObject::invokeMethod(owner,std::move(release),Qt::QueuedConnection);
 };
 SourceAdapter::PreparedAcquisition acquisition;
 // A delayed capture prepares nothing until its countdown ends, so no adapter
 // holds its reservation yet. When the operation ends before the acquisition is
 // ever started (a cancel in that gap, a failed journal save), nothing else would
 // release it, and every later interactive capture would be busy_selecting.
 std::function<void()> releaseUnused;
 if(source=="file"){
  // A file is read and decoded by the editor stage; no native source is involved.
  acquisition=[sourcePath](const ResourceLimits&,std::function<void(PayloadResult)> deliver){ClipboardPayload payload;payload.kind="files";payload.files={sourcePath};deliver({payload,{}});};
  released();
 }else {
  const auto output=uploadReviewOptions(op,providers_);
  source_.setCaptureOutcome(action=="edit"?putgd::strings::resident::operation_service::opens_the_image_editor():upload?putgd::strings::resident::operation_service::uploads_right_away_to(output["destination"].toString(),output["sharingMode"]=="private"?strings::core::command_text::private_upload():output["links"].toBool(true)?strings::core::command_text::shared_link():strings::core::command_text::upload_only()):putgd::strings::resident::operation_service::saves_locally());
  const bool screenshotFirst=snapshot.regionSelectionMode=="screenshot_first";
  source_.setRegionScreenshotFirst(screenshotFirst);
  if(const auto refused=SourceAdapter::knownPermissionRefusal(source_.capabilities(),source);refused) {
   // The compositor is known to refuse: fail with its error now, as the
   // capture would after a selection, and show no selector or countdown.
   earlyTerminal(refused);released();
   acquisition=[refused](const ResourceLimits&,std::function<void(PayloadResult)> deliver){deliver({{},refused});};
  }else if(delay>0&&!(source=="region"&&!screenshotFirst)) {
   // The countdown runs first and the target is frozen when it ends: the window
   // then active, the monitor then under the pointer, the screen as it then is
   // (in screenshot-first mode, before the freeze). Nothing is prepared, shown
   // or read until Accepted is durable and the countdown has ended.
   const auto outcome=source_.captureOutcome();
   releaseUnused=released;
   acquisition=[owner,source,delay,screenshotFirst,outcome,flag,earlyTerminal=std::function<void(Error)>(std::move(earlyTerminal)),released=std::function<void()>(std::move(released))](const ResourceLimits& limits,std::function<void(PayloadResult)> deliver) mutable {
    if(!owner){deliver({{},{"source_unavailable",putgd::strings::resident::failure::capture_shutdown(),{}}});return;}
    owner->source_.delayed(delay,[owner,source,screenshotFirst,outcome,limits,flag,earlyTerminal=std::move(earlyTerminal),released=std::move(released),deliver=std::move(deliver)](Error error) mutable {
     // A cancel that arrives after the countdown, while the lock is being asked
     // about, finds nothing to stop: it must still keep every pixel unread.
     if(!owner||owner->stopping_||flag->load()){if(released)released();deliver({{},{"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}}});return;}
     if(error){if(released)released();deliver({{},std::move(error)});return;}
     owner->afterOwnBanners(source,[owner,source,screenshotFirst,outcome,limits,flag,earlyTerminal=std::move(earlyTerminal),released=std::move(released),deliver=std::move(deliver)]() mutable {
      if(!owner||owner->stopping_||flag->load()){if(released)released();deliver({{},{"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}}});return;}
      owner->source_.setCaptureOutcome(outcome);owner->source_.setRegionScreenshotFirst(screenshotFirst);owner->source_.setCaptureDelay(0);
      owner->source_.prepareAcquisition(source,limits,std::move(earlyTerminal),std::move(released))(limits,std::move(deliver));
     });
    });
   };
  }else {
   // A live region is chosen first; its adapter then counts down before the pixels.
   source_.setCaptureDelay(delay);
   acquisition=source_.prepareAcquisition(source,snapshot.limits,std::move(earlyTerminal),std::move(released));
   source_.setCaptureDelay(0);
  }
 }
 const bool delayedBeforeFreeze=delay>0&&!(source=="region"&&snapshot.regionSelectionMode!="screenshot_first");
 const auto path=databasePath();background([path,op](Error& e) {HistoryStore store(path);e=store.saveOperation(op);return op.publicJson();},[this,op,flag,reply,source,delayedBeforeFreeze,acquisition,earlyError,releaseUnused](Error e,QJsonObject result) mutable {
  if(e) {if(releaseUnused)releaseUnused();abandonUploadCopies(op.id);releaseActive(op.id);if(selectingId_==op.id&&!preparedOwners_.contains(op.id))selectingId_.clear();if(editingId_==op.id){editor_.reset();editingId_.clear();}reply(e,{});return;}
  observe(op.publicJson());reply({},{{"operationId",op.id},{"operation",result}});emit changed(op.id);emit observationsChanged();
  logging::info(logOperation(),"Operation accepted",{{"operationId",op.id},{"action",op.action},{"output",op.destination.providerId.isEmpty()?"local":"upload"},{"provider",op.destination.providerId},{"profileId",op.destination.profileId}});
  // Acceptance stays durable and observable before acquiring pixels. Region
  // preview may already be visible; a terminal event skips the remaining work.
  QTimer::singleShot(0,this,[this,op,flag,source,delayedBeforeFreeze,acquisition,earlyError,releaseUnused]() mutable {
   // The release comes before finish(), which frees the selection only once no owner is left.
   if(flag->load()) {if(releaseUnused)releaseUnused();op.advance(OperationState::Cancelled);op.cancelled=true;finish(op);return;}
   if(*earlyError) {if(releaseUnused)releaseUnused();op.error=*earlyError;op.cancelled=op.error.code=="cancelled"||op.error.code=="source_cancelled";op.advance(op.cancelled?OperationState::Cancelled:OperationState::Failed);finish(op);return;}
   // Pure progress state: Accepted is already durable and recovers identically (#3259).
   op.advance(OperationState::Acquiring);op.phase="acquiring";observe(op.publicJson());
   QPointer<OperationService> guarded(this);
   auto start=[guarded,op,flag,acquisition,earlyError,releaseUnused]() mutable {
    if(!guarded||guarded->stopping_)return;
    if(flag->load()) {if(releaseUnused)releaseUnused();op.advance(OperationState::Cancelled);op.cancelled=true;guarded->finish(op);return;}
    if(*earlyError) {if(releaseUnused)releaseUnused();op.error=*earlyError;op.cancelled=op.error.code=="cancelled"||op.error.code=="source_cancelled";op.advance(op.cancelled?OperationState::Cancelled:OperationState::Failed);guarded->finish(op);return;}
    acquisition(op.settings.limits,[guarded,op,flag](PayloadResult r) {
     if(!guarded)return;
     QMetaObject::invokeMethod(guarded,[guarded,op,flag,r=std::move(r)]() mutable {
      if(!guarded||guarded->stopping_)return;
      if(guarded->selectingId_==op.id&&!guarded->preparedOwners_.contains(op.id))guarded->selectingId_.clear();
      if(r.error||flag->load()) {op.error=op.action=="clipboard"?inputRefusal(r.error,true):r.error;op.cancelled=flag->load()||r.error.code=="cancelled"||r.error.code=="source_cancelled";op.advance(op.cancelled?OperationState::Cancelled:OperationState::Failed);guarded->finish(op);return;}
      guarded->clipboardImports_.remove(op.id);
      if(op.action=="edit")guarded->startEditing(op,flag,std::move(r.payload));
      else guarded->admitImported(op,flag,std::move(r.payload));
      guarded->pumpCopies();
     },Qt::QueuedConnection);
    });
   };
   if(delayedBeforeFreeze)start();
   else afterOwnBanners(source,std::move(start));
  });
 });
}
void OperationService::admitImported(Operation op,std::shared_ptr<std::atomic_bool> flag,ClipboardPayload payload) {
 // Image-only council 2026-12-08: copied text or a copied file list going to a destination that takes only some types
 // is checked as one request before anything is stored: what it refuses for its type goes to its linked destination
 // (a mixed list splits in two operations), and when that can't happen the whole request doesn't start.
 const bool text=payload.kind=="text",files=payload.kind=="files";
 if(op.destination.profileId.isEmpty()||!(text||files)||!FileUploads::takesOnlySomeTypes(op.settings,providers_,op.destination.profileId)){admitUpload({op,std::move(payload),true,flag,{}});return;}
 const auto policy=uploadPolicy(op,encryptWanted(op));const auto settings=op.settings;const auto profileId=op.destination.profileId;
 const auto linkId=FileUploads::otherUploads(settings,providers_,profileId);
 const auto paths=payload.files;const auto textBytes=qint64(payload.bytes.size());const bool zipFolders=payload.zipFolders;
 auto shared=std::make_shared<ClipboardPayload>(std::move(payload));
 // Each file's name and size are read off the session thread: a copied file may sit on a slow mount.
 const auto action=op.action;
 background([this,settings,profileId,linkId,policy,paths,textBytes,text,zipFolders,action](Error&){
  QList<FileUploads::File> items;
  if(text)items.append({QStringLiteral("text.txt"),textBytes});
  else for(const auto& path:paths){const QFileInfo info(path);
   // Sol A12: a folder this payload doesn't zip is refused by its acquisition. The request isn't split around it: it is
   // acquired whole and refused as one, as before, so nothing of it uploads.
   if(info.isDir()&&!zipFolders)return QJsonObject{{"admit",true}};
   items.append({info.isDir()?info.fileName()+".zip":info.fileName(),info.isFile()?info.size():-1});}
  const auto caps=FileUploads::candidate(settings,providers_,policy,profileId);
  const auto link=linkId.isEmpty()?std::nullopt:FileUploads::candidate(settings,providers_,policy,linkId);
  FileUploads::Refusals refusals;refusals.profileId=profileId;refusals.linkId=linkId;refusals.policy=policy;refusals.total=int(items.size());refusals.copiedText=text;
  QJsonArray kept,moved,leftOut;QStringList movedNames,tooLargeLines;
  if(!caps)return QJsonObject{{"admit",true}};
  for(int i=0;i<items.size();++i){
   const auto& item=items.at(i);
   const auto own=FileUploads::fileProblem(caps->caps,item,caps->label,policy);
   if(own.code=="destination_type_unsupported"){
    if(linkId.isEmpty()){refusals.notTaken.append(item);continue;}
    if(!link){refusals.linkUnusable.append(item);if(!refusals.linkProblem)refusals.linkProblem=FileUploads::unusable(settings,providers_,policy,linkId);continue;}
    const auto there=FileUploads::fileProblem(link->caps,item,link->label,policy);
    if(there.code=="destination_object_too_large")refusals.tooLargeForLink.append(item);
    else if(there)refusals.neitherTakes.append(item);
    else{moved.append(i);movedNames.append(item.first);}
    continue;
   }
   if(own.code=="destination_object_too_large"){refusals.tooLarge.append(item);if(tooLargeLines.size()<8)tooLargeLines.append(paths.isEmpty()?own.message:item.first.left(120)+": "+own.message);
    leftOut.append(QJsonObject{{"index",i},{"name",item.first},{"code",own.code},{"bytes",double(item.second)},{"maximumObjectBytes",own.details.value("maximumObjectBytes")},{"encrypted",own.details.value("encrypted").toBool()}});continue;}
   kept.append(i);
  }
  // #2428: in a copied list, a file too large for this destination alone is left out while the rest go on; with any
  // other refusal, or nothing else left, the whole request doesn't start as before.
  const bool leaveOut=!text&&!refusals.tooLarge.isEmpty()&&refusals.notTaken.isEmpty()&&refusals.neitherTakes.isEmpty()&&refusals.tooLargeForLink.isEmpty()&&refusals.linkUnusable.isEmpty()&&!(kept.isEmpty()&&moved.isEmpty());
  if(leaveOut)refusals.tooLarge.clear();else leftOut={};
  if(!refusals.tooLarge.isEmpty())refusals.tooLargeProblem=FileUploads::withAlternatives({"destination_object_too_large",tooLargeLines.join('\n'),{}},FileUploads::eligibleDestinations(settings,providers_,policy,refusals.tooLarge,profileId));
  if(const auto refused=FileUploads::refusal(settings,providers_,refusals))return QJsonObject{{"refusal",refused.toJson()}};
  // Sol A1: a split's parts are each under the limits a whole selection must meet (file count, largest file, largest
  // batch, free disk). The selection is checked as one, as its acquisition would have been, before it splits.
  // What is left out for its size isn't sent, so it isn't counted (#2428).
  if(!kept.isEmpty()&&!moved.isEmpty()){
   // Under the payload's own folder policy, as its acquisition reads it (Sol A12).
   auto folders=settings;folders.fileManagerFolders=zipFolders?QStringLiteral("zip"):QStringLiteral("files");
   QStringList sent;for(const auto& index:kept)sent.append(paths.value(index.toInt()));for(const auto& index:moved)sent.append(paths.value(index.toInt()));
   const auto whole=FileUploads::select(sent,folders,action,FileRule{},ArtifactStore::diskBudget(root_+"/artifacts"));
   if(whole.error)return QJsonObject{{"limits",whole.error.toJson()}};
   // What the whole selection leaves out for the Largest file limit is left out of both parts too.
   for(const auto& value:whole.skipped){
    // Every place the list names that path: a copied list can name a file twice.
    const auto entry=value.toObject();const auto path=entry.value("path").toString();
    for(auto* list:{&kept,&moved})for(qsizetype at=list->size()-1;at>=0;--at){
     const int index=list->at(at).toInt();if(paths.value(index)!=path)continue;
     list->removeAt(at);auto left=entry;left.remove("path");left["index"]=index;left["name"]=items.value(index).first;leftOut.append(left);
    }
   }
   if(kept.isEmpty()&&moved.isEmpty())return QJsonObject{{"limits",Error{leftOut.first().toObject().value("code").toString(),leftOut.first().toObject().value("message").toString(),{}}.toJson()}};
  }
  QJsonObject admitted{{"kept",kept},{"moved",moved},{"because",FileUploads::typeBecause(movedNames,text)}};
  if(!leftOut.isEmpty())admitted["skipped"]=leftOut;
  return admitted;
 },[this,op,flag,shared,linkId](Error,QJsonObject result) mutable {
  if(stopping_)return;
  if(flag->load()){op.cancelled=true;op.advance(OperationState::Cancelled);finish(op);return;}
  if(result.contains("refusal")){
   const auto e=result.value("refusal").toObject();op.error={e.value("code").toString(),e.value("message").toString(),e.value("details").toObject()};
   // History names what was copied: "Copied text", "Copied file" or "Copied files".
   op.error.details["copied"]=QJsonObject{{"kind",shared->kind=="text"?QStringLiteral("text"):QStringLiteral("files")},{"count",shared->kind=="text"?1:int(shared->files.size())}};
   logging::info(logOperation(),"Upload refused by a destination rule",{{"operationId",op.id},{"action",op.action},{"error",logging::errorFields(op.error)}});
   op.advance(OperationState::Failed);finish(op);return;
  }
  if(result.contains("limits")){
   const auto e=result.value("limits").toObject();op.error=inputRefusal({e.value("code").toString(),e.value("message").toString(),e.value("details").toObject()});
   if(isRuleRefusal(op.error))op.error.details["copied"]=QJsonObject{{"kind",QStringLiteral("files")},{"count",int(shared->files.size())}};
   logging::warning(logOperation(),"Clipboard upload refused",{{"operationId",op.id},{"action",op.action},{"error",logging::errorFields(op.error)}});
   op.advance(OperationState::Failed);finish(op);return;
  }
  const auto moved=result.value("moved").toArray();const auto kept=result.value("kept").toArray();
  // #2428: what was left out for its size never goes anywhere; the request names it once, on this operation.
  // A split names it on this operation only, after its sibling is copied from it.
  const auto skipped=result.value("skipped").toArray();const int selected=int(shared->files.size());
  const auto markSkipped=[&skipped,selected](Operation& part,const QString& profileId){FileUploads::markLeftOut(part.request,part.note,part.settings,profileId,skipped,selected);};
  if(!skipped.isEmpty()&&(moved.isEmpty()||kept.isEmpty())){
   markSkipped(op,op.destination.profileId);
   QStringList files;for(const auto& index:moved.isEmpty()?kept:moved)files.append(shared->files.value(index.toInt()));
   shared->files=files;
  }
  if(moved.isEmpty()){admitUpload({op,std::move(*shared),true,flag,{}});return;}
  const auto from=op.destination.profileId;const bool encrypt=encryptWanted(op);const auto because=result.value("because").toString();
  if(kept.isEmpty()){
   // Everything goes to the linked destination.
   if(auto e=moveDestination(op,linkId,encrypt)){op.error=e;op.advance(OperationState::Failed);finish(op);return;}
   if(!op.encrypt.contains("requested"))op.encrypt["requested"]=encrypt;
   routed(op,op.settings,from,because);anticipated_.remove(op.id);
   logging::info(logOperation(),"Operation followed Other uploads",{{"operationId",op.id},{"action",op.action},{"from",from},{"profileId",op.destination.profileId}});
   admitUpload({op,std::move(*shared),true,flag,{}});return;
  }
  // A mixed copied file list splits (build note 4): this operation keeps what its destination takes, and a second one
  // takes the rest to the linked destination. Each names the other; both join the clipboard's copy now, before any link
  // is committed, and both are recorded before either sends.
  // The second part takes an action slot of its own, as upload.files counts a split's parts (CodeRabbit).
  if(active_.size()+1>op.settings.limits.pendingOperations+op.settings.limits.concurrentUploads){
   op.error={"queue_full",putgd::strings::resident::failure::action_limit(),{}};
   op.advance(OperationState::Failed);finish(op);return;
  }
  Operation sibling=op;sibling.id=uuid();sibling.invocation=++invocation_;
  if(!skipped.isEmpty())markSkipped(op,from);
  if(auto e=moveDestination(sibling,linkId,encrypt)){op.error=e;op.advance(OperationState::Failed);finish(op);return;}
  if(!sibling.encrypt.contains("requested"))sibling.encrypt["requested"]=encrypt;
  routed(sibling,sibling.settings,from,because);
  ClipboardPayload own=*shared,other=*shared;own.files.clear();other.files.clear();
  for(const auto& index:kept)own.files.append(shared->files.value(index.toInt()));
  for(const auto& index:moved)other.files.append(shared->files.value(index.toInt()));
  const auto request=uuid();const QJsonArray parts{op.id,sibling.id};
  for(auto* part:{&op,&sibling}){part->request["id"]=request;part->request["parts"]=parts;}
  op.request["files"]=int(own.files.size());sibling.request["files"]=int(other.files.size());
  auto siblingFlag=std::make_shared<std::atomic_bool>(false);active_.insert(sibling.id,siblingFlag);sensitiveModes_.insert(sibling.id,sensitiveModes_.value(op.id));
  joinUploadCopies(sibling,op.id);
  const auto database=databasePath();
  background([database,op,sibling](Error& e){
   HistoryStore store(database);e=store.saveOperation(op);if(!e)e=store.saveOperation(sibling);
   if(e){auto ended=sibling;ended.error={"operation_not_started",putgd::strings::resident::operation_service::upload_didnt_start_because_put(),{}};ended.advance(OperationState::Failed);if(store.saveOperation(ended))return QJsonObject{{"unsaved",ended.id}};}
   return QJsonObject{};
  },[this,op,sibling,flag,siblingFlag,own=std::move(own),other=std::move(other)](Error e,QJsonObject saved) mutable {
   if(e){
    if(const auto id=saved.value("unsaved").toString();!id.isEmpty())rememberUnsavedHistory(id);
    abandonUploadCopies(sibling.id);releaseActive(sibling.id);sensitiveModes_.remove(sibling.id);
    op.error={"operation_not_started",putgd::strings::resident::operation_service::upload_didnt_start_because_put(),{}};op.advance(OperationState::Failed);finish(op);return;
   }
   // Cancelled while the split was being recorded, when the caller knew only the first part: neither part starts
   // (CodeRabbit). Once both are visible, each part's own cancel is its own.
   if(flag->load()){
    for(auto* part:{&op,&sibling}){part->cancelled=true;part->advance(OperationState::Cancelled);}
    logging::info(logOperation(),"Split request cancelled before it started",{{"operationId",op.id},{"sibling",sibling.id}});
    finish(op);finish(sibling);return;
   }
   observe(op.publicJson());observe(sibling.publicJson());emit changed(op.id);emit changed(sibling.id);emit observationsChanged();
   logging::info(logOperation(),"Operation split for Other uploads",{{"operationId",op.id},{"sibling",sibling.id},{"profileId",sibling.destination.profileId},{"kept",own.files.size()},{"moved",other.files.size()}});
   admitUpload({op,std::move(own),true,flag,{}});
   admitUpload({sibling,std::move(other),true,siblingFlag,{}});
   pumpCopies();
  });
 });
}
void OperationService::uploadDiagnostics(const QString& path,const QString& profileId,JsonReply accepted,std::function<void(const Operation&)> finished) {
 if(!ready_) {accepted(notReadyError(),{});return;}
 auto snapshot=settings_.snapshot();
 if(!snapshot.profiles.contains(profileId)){accepted({"profile_not_found",putgd::strings::resident::failure::unknown_destination(),{{"profileId",profileId}}},{});return;}
 if(active_.size()>=snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads) {accepted({"queue_full",putgd::strings::resident::failure::action_limit(),{}},{});return;}
 // This operation's own settings: the package keeps its file name in history,
 // is never archived a second time, and a name clash never overwrites.
 auto document=snapshot.document;
 auto archive=document["archive"].toObject();archive["keepUploads"]=false;document["archive"]=archive;
 auto naming=document["naming"].toObject();naming["mode"]="original";naming["collisionPolicy"]="rename";document["naming"]=naming;
 const auto profile=snapshot.profiles.value(profileId);
 Operation op;op.id=uuid();op.action=diagnosticsAction;op.settings=Settings::fromValidated(document);op.settingsRevision=settings_.revision();
 op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.clipboardRevision=source_.clipboardRevision();
 op.destination={profile["provider"].toString(),profileId,settings_.revision(),profile["settings"].toObject(),profile["credentials"].toObject()};
 if(auto bindErr=acceptDestination(op.destination)){accepted(bindErr,{});return;}
 auto flag=std::make_shared<std::atomic_bool>(false);active_.insert(op.id,flag);
 if(finished)finishWatchers_.insert(op.id,std::move(finished));
 const auto database=databasePath();
 background([database,op](Error& e) {HistoryStore store(database);e=store.saveOperation(op);return op.publicJson();},[this,op,flag,path,accepted](Error e,QJsonObject result) mutable {
  if(e) {finishWatchers_.remove(op.id);releaseActive(op.id);accepted(e,{});return;}
  observe(op.publicJson());accepted({},{{"operationId",op.id},{"operation",result}});emit changed(op.id);emit observationsChanged();
  logging::info(logOperation(),"Operation accepted",{{"operationId",op.id},{"action",op.action},{"output","upload"},{"provider",op.destination.providerId},{"profileId",op.destination.profileId}});
  ClipboardPayload payload;payload.kind="files";payload.files={path};
  op.advance(OperationState::Acquiring);enqueue({op,std::move(payload),true,flag,{}});
 });
}
void OperationService::uploadFiles(const QStringList& paths,const QString& profileId,const QString& installation,JsonReply reply,const QString& sensitiveMode,const QJsonObject& encrypt) {
 // The installation identity comes first: one install's menu entry never
 // uploads through another install's resident, whatever it asks for.
 if(!installation.isEmpty())if(auto error=FileUploads::matchInstallation(installation,installation_)){logging::warning(logOperation(),"File upload refused",{{"action",fileManagerAction},{"error",logging::errorFields(error)}});reply(error,{});return;}
 if(!ready_) {reply(notReadyError(),{});return;}
 if(uploadGate_)if(auto error=uploadGate_()){reply(error,{});return;}
 const auto snapshot=settings_.snapshot();const auto revision=settings_.revision();
 if(active_.size()>=snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads) {reply({"queue_full",putgd::strings::resident::failure::action_limit(),{}},{});return;}
 auto route=FileUploads::resolve(snapshot,profileId);
 // "Other uploads go to": an encrypted upload goes to the linked destination of one that can't encrypt.
 // The request's choice, else the destination's own Encrypted links setting: what every operation of this request keeps.
 const bool encryptChoice=!route.error&&(encrypt.contains("enabled")?encrypt.value("enabled").toBool():snapshot.profiles.value(route.profileId).value("encrypt").toObject().value("mode").toString(QStringLiteral("off"))!="off");
 bool rerouted=false;const auto requested=route.profileId;QString routedBecause,routedReason;
 // CodeRabbit (security): an encrypted upload that goes to the linked destination keeps the passphrase its own
 // destination requires; a link that would encrypt it with a key only refuses it instead.
 if(encryptChoice)if(const auto encrypting=encryptingProfile(snapshot,route.profileId);!encrypting.isEmpty()&&encrypting!=route.profileId)
  if(auto weaker=passphraseCarried(snapshot,route.profileId,encrypting,!encrypt.value("passphrase").toString().isEmpty())){announceRefusal(installation,weaker);reply(weaker,{});return;}
 if(encryptChoice)if(const auto encrypting=encryptingProfile(snapshot,route.profileId);!encrypting.isEmpty()&&encrypting!=route.profileId){route.profileId=encrypting;rerouted=true;routedBecause=FileUploads::followedBecause(FileUploads::Capability::EncryptedLinks);routedReason=QStringLiteral("encryptedLinks");}
 // #2431: a private upload to a destination that takes only some types and can't upload privately goes to its linked
 // destination when that one can; otherwise the whole request doesn't start (a rule, not a failure).
 if(!route.error&&!rerouted){Error privateRefusal;const auto moved=privateProfile(snapshot,route.profileId,route.publicationMode,privateRefusal);
  if(privateRefusal){logging::info(logOperation(),"File upload refused",{{"action",fileManagerAction},{"error",logging::errorFields(privateRefusal)}});announceRefusal(installation,privateRefusal);reply(privateRefusal,{});return;}
  if(moved!=route.profileId){route.profileId=moved;rerouted=true;routedBecause=privateBecause();routedReason=QStringLiteral("private");}}
 Destination destination;
 if(!route.error){const auto profile=snapshot.profiles.value(route.profileId);destination={profile["provider"].toString(),route.profileId,revision,profile["settings"].toObject(),profile["credentials"].toObject()};}
 // Paths are checked before the destination is reported, so a bad file is named
 // even without one; the destination's largest object bounds the files when known.
 auto selected=std::make_shared<FileUploads::Selection>();const auto artifactsRoot=root_+"/artifacts";
 // The shared destination check's policy: this upload's sharing, and its Encrypt choice (the request's, else the destination's).
 const bool encrypting=encryptChoice;
 Operation routed;routed.action=fileManagerAction;routed.settings=snapshot;routed.destination=destination;
 if(!route.error)routed.settings=Settings::fromValidated(FileUploads::routedDocument(snapshot,route));
 const auto policy=uploadPolicy(routed,encrypting);
 // "Other uploads go to": with a linked destination, files this one refuses for their type go there as a
 // second operation of the same batch (council 2026-12-08); without one, the whole selection is refused.
 const auto linkId=route.error?QString():FileUploads::otherUploads(snapshot,providers_,route.profileId);
 auto others=std::make_shared<QList<int>>();
 background([this,paths,snapshot,destination,selected,artifactsRoot,policy,linkId,others](Error& e){
  // Every file is asked the destination's own rules (Catbox: no .exe, 200 MB); when some
  // don't fit, the saved destinations that take all of them are said with the refusal.
  FileRule rule;QList<FileUploads::File> asked;QList<bool> askedUpTo;
  const auto provider=destination.providerId.isEmpty()?nullptr:providers_.find(destination.providerId);
  const auto link=linkId.isEmpty()?std::nullopt:FileUploads::candidate(snapshot,providers_,policy,linkId);
  std::optional<ProviderCapabilities> caps;
  // Image-only council 2026-12-08: what each rule refused, for the one refusal of the whole request.
  QList<FileUploads::File> notTaken,neitherTakes,tooLargeForLink,tooLarge,linkUnusable;QStringList tooLargeLines;
  // Sol A9: why the link itself can't take this upload (its settings, its sharing), when it can't.
  const Error linkProblem=!linkId.isEmpty()&&!link?FileUploads::unusable(snapshot,providers_,policy,linkId):Error{};
  if(provider){
   caps=provider->capabilities(destination);const auto label=FileUploads::label(snapshot,destination.profileId);
   // #2405: an encrypted upload is checked by what encrypting sends (its page, and a data file over 64 MB).
   // Every file asked about is kept, folders by their bound, for the destinations that would take them all.
   // A type the destination refuses goes to its linked destination, under that one's own rules.
   const bool linked=!linkId.isEmpty();
   const auto check=[caps,label,link,linked,linkProblem,&asked,&askedUpTo,policy,&notTaken,&neitherTakes,&tooLargeForLink,&tooLarge,&linkUnusable,&tooLargeLines](const QString& name,qint64 bytes,bool upTo){
    if(asked.size()<10000){asked.push_back(FileUploads::File(name,bytes));askedUpTo.push_back(upTo);}
    if(caps->fileProblem(name,bytes).code=="destination_type_unsupported"){
     if(!linked){if(notTaken.size()<10000)notTaken.append({name,bytes});return FileUploads::fileProblem(*caps,{name,bytes},label,policy,upTo);}
     // The linked destination's own rules decide, and its own reason is the one said (build note 6).
     if(!link){if(linkUnusable.size()<10000)linkUnusable.append({name,bytes});auto refused=linkProblem;refused.details.insert("followed",true);return refused;}
     Error problem=FileUploads::fileProblem(link->caps,{name,bytes},link->label,policy,upTo);
     problem.details.insert("followed",true);
     if(problem&&neitherTakes.size()+tooLargeForLink.size()<10000)(problem.code=="destination_object_too_large"?tooLargeForLink:neitherTakes).append({name,bytes});
     return problem;
    }
    auto problem=FileUploads::fileProblem(*caps,{name,bytes},label,policy,upTo);
    if(problem.code=="destination_object_too_large"&&tooLarge.size()<10000){tooLarge.append({name,bytes});if(tooLargeLines.size()<8)tooLargeLines.append(name.left(120)+": "+problem.message);}
    return problem;
   };
   rule.check=[check](const QString& name,qint64 bytes){return check(name,bytes,false);};
   rule.checkUpTo=[check](const QString& name,qint64 bytes){return check(name,bytes,true);};
  }
  *selected=FileUploads::select(paths,snapshot,fileManagerAction,rule,ArtifactStore::diskBudget(artifactsRoot));
  e=selected->error;
  bool destinationProblem=false,typeProblem=false,otherProblem=false;
  for(const auto& value:e.details.value("files").toArray()){const auto code=value.toObject().value("code").toString();if(code.startsWith(QLatin1String("destination_")))destinationProblem=true;else otherProblem=true;if(code=="destination_type_unsupported")typeProblem=true;}
  const bool onlySome=caps&&!caps->acceptedTypes.isEmpty();
  if(e&&destinationProblem&&!otherProblem&&(onlySome||!linkId.isEmpty())){
   // Image-only council 2026-12-08: only destination rules stopped it, so the whole request didn't start, said once
   // for the request; a size refusal by the destination itself keeps its own explanation and never follows the link.
   FileUploads::Refusals refusals;refusals.profileId=destination.profileId;refusals.linkId=linkId;refusals.policy=policy;refusals.total=int(asked.size());
   refusals.notTaken=notTaken;refusals.neitherTakes=neitherTakes;refusals.tooLargeForLink=tooLargeForLink;refusals.tooLarge=tooLarge;refusals.linkUnusable=linkUnusable;refusals.linkProblem=linkProblem;
   if(!tooLarge.isEmpty()){
    auto own=FileUploads::withAlternatives({"destination_object_too_large",tooLargeLines.join('\n'),{}},FileUploads::eligibleDestinations(snapshot,providers_,policy,tooLarge,destination.profileId));
    // Alone, its explanation exactly as before, without the leading "Upload didn't start.".
    if(notTaken.isEmpty()&&neitherTakes.isEmpty()&&tooLargeForLink.isEmpty()){
     const auto alone=FileUploads::withAlternatives(e,FileUploads::eligibleDestinations(snapshot,providers_,policy,asked,destination.profileId,askedUpTo));
     own.message=alone.message;own.withoutLead=alone.withoutLead;
    }
    refusals.tooLargeProblem=own;
   }
   // details.files is the selection's own list: each file's path, code and reason.
   if(auto refused=FileUploads::refusal(snapshot,providers_,refusals)){refused.details.insert("files",e.details.value("files"));e=refused;}
   selected->error=e;
  }
  else if(e&&destinationProblem){
   if(typeProblem&&!link&&onlySome){
    e.message+=" "+FileUploads::recovery(FileUploads::label(snapshot,destination.profileId));
    e.details.insert("profileId",destination.profileId);e.details.insert("otherUploads",QJsonValue::Null);
   }
   e=FileUploads::withAlternatives(e,FileUploads::eligibleDestinations(snapshot,providers_,policy,asked,destination.profileId,askedUpTo));selected->error=e;
  }
  // The accepted files the destination refuses for their type: they follow the link. A folder uploads as a .zip.
  if(!e&&link&&caps)for(int i=0;i<selected->files.size();++i){
   const QFileInfo info(selected->files.at(i));
   const auto name=info.isDir()&&selected->zipFolders?info.fileName()+QStringLiteral(".zip"):info.fileName();
   if(caps->fileProblem(name,0).code=="destination_type_unsupported")others->append(i);
  }
  return QJsonObject{};
 },[this,paths,snapshot,revision,route,destination,selected,reply,sensitiveMode,encrypt,linkId,others,encryptChoice,rerouted,requested,routedBecause,routedReason,installation](Error e,QJsonObject) mutable {
  // #2429/#2430: a selection refused before anything was sent is a refusal, recorded in History as "Didn't start".
  const bool refused=e&&!route.error;
  if(refused)e=inputRefusal(e);
  if(!e)e=route.error;
  if(e){
   logging::warning(logOperation(),"File upload refused",{{"action",fileManagerAction},{"error",logging::errorFields(e)},{"requested",selected->files.size()}});
   // The reply and the notice wait for the row, so the operationId they name already exists.
   if(refused&&isRuleRefusal(e)){
    recordRefusal(snapshot,revision,route,destination,e,int(paths.size()),[this,e,installation,reply](const QString& id) mutable {
     if(!id.isEmpty())e.details["operationId"]=id;
     announceRefusal(installation,e);reply(e,{});
    });
    return;
   }
   announceRefusal(installation,e);
   if(e.code=="destination_required")emit destinationRequired();
   reply(e,{});return;
  }
  // One operation per destination: the files it takes, then (split) the ones its linked destination takes.
  struct Part { FileUploads::Route route; Destination destination; QStringList files,origins; };
  QList<Part> parts;
  {Part own{route,destination,{},{}},moved{route,{},{},{}};
   for(int i=0;i<selected->files.size();++i){auto& part=others->contains(i)?moved:own;part.files.append(selected->files.at(i));part.origins.append(selected->origins.value(i));}
   if(!own.files.isEmpty())parts.append(own);
   if(!moved.files.isEmpty()){
    const auto profile=snapshot.profiles.value(linkId);
    moved.route.profileId=linkId;moved.destination={profile["provider"].toString(),linkId,revision,profile["settings"].toObject(),profile["credentials"].toObject()};
    parts.append(moved);
   }}
  if(active_.size()+parts.size()>snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads) {reply({"queue_full",putgd::strings::resident::failure::action_limit(),{}},{});return;}
  QList<Operation> ops;
  for(const auto& part:std::as_const(parts)){
   Operation op;op.id=uuid();op.action=fileManagerAction;op.settings=Settings::fromValidated(FileUploads::routedDocument(snapshot,part.route));op.settingsRevision=revision;
   op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.invocation=++invocation_;op.clipboardRevision=source_.clipboardRevision();op.destination=part.destination;
   if(auto bindErr=acceptDestination(op.destination)){reply(bindErr,{});return;}
   if(encrypt.contains("enabled"))op.encrypt={{"requested",encrypt["enabled"].toBool()}};
   // An operation on another destination than the request's own keeps the choice the request started with.
   else if(rerouted||part.route.profileId!=route.profileId)op.encrypt={{"requested",encryptChoice}};
   // The passphrase itself is never kept; a Retry that still has to encrypt refuses without it.
   if(!encrypt["passphrase"].toString().isEmpty())op.encrypt["passphraseFrom"]="request";
   // Why it went elsewhere: History's note and the request's notice (image-only council 2026-12-08).
   if(part.route.profileId==linkId&&!linkId.isEmpty()){
    QStringList names;for(const auto& file:part.files){const QFileInfo info(file);names.append(info.isDir()&&selected->zipFolders?info.fileName()+".zip":info.fileName());}
    OperationService::routed(op,snapshot,route.profileId,FileUploads::typeBecause(names,false));
   }
   else if(rerouted)OperationService::routed(op,snapshot,requested,routedBecause,routedReason);
   ops.append(op);
  }
  // #2428: files left out for their size are named once, on the request's first operation, and in its History note.
  if(!ops.isEmpty())FileUploads::markLeftOut(ops.first().request,ops.first().note,snapshot,route.profileId,selected->skipped,int(selected->files.size()+selected->skipped.size()));
  // One notice for the request: every part names the request and its siblings (build note 1).
  // Each part's file count: the notice counts the request's files ("3 of 4 uploaded").
  if(ops.size()>1){QJsonArray ids;for(const auto& op:std::as_const(ops))ids.append(op.id);const auto request=uuid();for(int i=0;i<ops.size();++i){ops[i].request["id"]=request;ops[i].request["parts"]=ids;ops[i].request["files"]=int(parts.at(i).files.size());}}
  const auto encryptPassphrase=encrypt["passphrase"].toString();
  // Every part joins the clipboard's copy now, so a list copy waits for all of them. The reply names the
  // first, and every one under operations.
  QList<std::shared_ptr<std::atomic_bool>> flags;
  for(const auto& op:std::as_const(ops)){auto flag=std::make_shared<std::atomic_bool>(false);flags.append(flag);active_.insert(op.id,flag);sensitiveModes_.insert(op.id,sensitiveMode);beginUploadCopies(op,false);anticipate(op);}
  // Every record is saved before any part starts, so a request either starts all its parts or none: a part
  // saved before a later one failed is ended as not started, and nothing of the request is uploaded.
  const auto database=databasePath();
  background([database,ops](Error& e) {
   HistoryStore store(database);QJsonArray saved;
   for(const auto& op:ops){e=store.saveOperation(op);if(e)break;saved.append(op.publicJson());}
   QJsonArray unsaved;
   if(e)for(qsizetype done=0;done<saved.size();++done){auto ended=ops.at(done);ended.error={"operation_not_started",putgd::strings::resident::operation_service::upload_didnt_start_because_put(),{}};ended.advance(OperationState::Failed);if(store.saveOperation(ended))unsaved.append(ended.id);}
   return QJsonObject{{"operations",saved},{"unsaved",unsaved}};
  },[this,ops,parts,flags,selected,reply,encryptPassphrase](Error e,QJsonObject result) mutable {
   if(e) {
    // A part whose record still says accepted (its ending couldn't be saved either) is never retried from that row (#1579).
    for(const auto& id:result.value("unsaved").toArray())rememberUnsavedHistory(id.toString());
    for(const auto& op:std::as_const(ops)){abandonUploadCopies(op.id);releaseActive(op.id);emit changed(op.id);}
    reply(e,{});return;
   }
   const auto saved=result.value("operations").toArray();
   QJsonObject out{{"operationId",ops.first().id},{"operation",saved.first()}};
   if(ops.size()>1){QJsonArray ids;for(const auto& op:std::as_const(ops))ids.append(op.id);out["operations"]=ids;}
   // #2428: what was left out for its size, each with its path, code and reason; the rest uploads.
   if(!selected->skipped.isEmpty())out["skipped"]=selected->skipped;
   for(const auto& op:std::as_const(ops))observe(op.publicJson());
   reply({},out);
   for(int index=0;index<ops.size();++index){
    auto op=ops.at(index);const auto& part=parts.at(index);
    ClipboardPayload payload;payload.kind="files";payload.files=part.files;payload.zipFolders=selected->zipFolders;
    emit changed(op.id);emit observationsChanged();
    logging::info(logOperation(),"Operation accepted",{{"operationId",op.id},{"action",op.action},{"output","upload"},{"provider",op.destination.providerId},{"profileId",op.destination.profileId},{"items",payload.files.size()},{"zipFolders",payload.zipFolders},{"encrypt",op.encrypt}});
    op.advance(OperationState::Acquiring);op.phase="acquiring";Job job{op,std::move(payload),true,flags.at(index),{},part.origins};job.encryptPassphrase=encryptPassphrase;admitUpload(std::move(job));
   }
  });
 });
}
namespace {
// A PNG or JPEG by its signature: what the editor helper can open and check.
// A file's identity as the sensitive text check saw it: device, inode, size and modification time.
QString fileIdentity(const QString& path){
 struct stat s{};if(::stat(QFile::encodeName(path).constData(),&s)!=0)return {};
 return QStringLiteral("%1:%2:%3:%4.%5").arg(s.st_dev).arg(s.st_ino).arg(s.st_size).arg(s.st_mtim.tv_sec).arg(s.st_mtim.tv_nsec);
}
bool checkableImage(const QString& path){
 const QFileInfo info(path);if(!info.isFile()||info.size()<8)return false;
 QFile file(path);if(!file.open(QIODevice::ReadOnly))return false;
 const auto head=file.read(8);return head.startsWith("\x89PNG\r\n\x1a\n")||head.startsWith("\xff\xd8\xff");
}
QJsonObject sensitiveLog(const QJsonObject& findings){
 // Kinds and counts only: what was matched never leaves the helper.
 QJsonObject fields{{"complete",findings["complete"].toBool(true)}};
 const auto found=findings["found"].toObject();for(auto it=found.begin();it!=found.end();++it)fields[it.key()]=it.value();
 if(findings.contains("reason"))fields["reason"]=findings["reason"];
 return fields;
}
}
// #1804: an image capture, clipboard image or file-manager image going to a destination,
// with Settings → Text & redaction → Check captures for sensitive text before uploading on.
bool OperationService::needsSensitiveCheck(const Job& job) const {
 const auto& op=job.op;
 // #2179: a page is a new disclosure: every PNG and JPEG item on it is checked, uploaded before or not.
 if(op.action==pageAction)return op.settings.sensitiveTextCheck&&!op.settings.sensitiveTextCategories.isEmpty()&&!job.sharingOnly&&job.payload.kind=="files"&&!job.payload.files.isEmpty()&&!job.pageLabels.isEmpty();
 if(!op.settings.sensitiveTextCheck||op.settings.sensitiveTextCategories.isEmpty()||job.sharingOnly||!job.acquire)return false;
 static const QStringList actions{"region","window","monitor","desktop","clipboard","scroll",fileManagerAction};
 if(!actions.contains(op.action))return false;
 const auto route=routeOf(op);
 if(route.destination!="upload"||route.profileId.isEmpty()||op.destination.profileId.isEmpty())return false;
 if(job.payload.kind=="image")return !job.payload.image.isNull();
 // A scrolling capture arrives as its encoded PNG.
 if(job.payload.kind=="png")return !job.payload.bytes.isEmpty();
 // Which files are images is read on the check's worker.
 return job.payload.kind=="files"&&!job.payload.files.isEmpty();
}
void OperationService::admitUpload(Job job) {
 if(!needsSensitiveCheck(job)){enqueue(std::move(job));return;}
 // #2079: the jobs a check rebuilds carry the request's passphrase on to enqueue().
 if(!job.encryptPassphrase.isEmpty())checkPassphrases_.insert(job.op.id,job.encryptPassphrase);
 if(job.cancelled->load()){job.payload={};job.op.cancelled=true;job.op.advance(OperationState::Cancelled);finish(job.op);return;}
 job.op.phase="checking";observe(job.op.publicJson());emit changed(job.op.id);emit observationsChanged();
 checkQueue_.enqueue(std::move(job));pumpChecks();
}
void OperationService::pumpChecks() {
 // One check at a time: a capture taken while a prompt is open waits, checking.
 while(!stopping_&&checkingId_.isEmpty()&&!checkQueue_.isEmpty()){
  if(ocrModels_&&ocrModels_->needsInitialProbe()&&checkQueue_.head().op.settings.textRecognitionEngine!="tesseract"){
   if(checkWaitingForProbe_)return;
   checkWaitingForProbe_=true;
   ocrModels_->inspectStatus(false,[owner=QPointer<OperationService>(this)](Error error,QJsonObject){
    if(!owner||owner->stopping_)return;
    owner->checkWaitingForProbe_=false;
    if(error)for(auto& job:owner->checkQueue_)job.cancelled->store(true);
    owner->pumpChecks();
   });
   return;
  }
  auto job=checkQueue_.dequeue();
  if(job.cancelled->load()){job.payload={};job.op.cancelled=true;job.op.advance(OperationState::Cancelled);finish(job.op);continue;}
  runCheck(std::move(job));
 }
}
void OperationService::runCheck(Job job) {
 const auto id=job.op.id;checkingId_=id;checkOperations_.insert(id,job.op);
 // #2079: Open in editor offers the Encrypt toggle too, until the checked image uploads.
 {std::lock_guard lock(encryptHooksMutex_);encryptOpen_.insert(id);}
 auto session=std::make_shared<EditorSession>();checkSessions_.insert(id,session);
 const bool prompt=sensitiveModes_.value(id)=="prompt";
 QPointer<OperationService> owner(this);
 session->setPhaseHandler([owner,id](const QString& phase,const QJsonObject& findings){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,phase,findings]{if(owner&&!owner->stopping_)owner->checkPhase(id,phase,findings);},Qt::QueuedConnection);
 });
 // After Open in editor the helper is an ordinary editor: the same copy paths as Edit & upload.
 session->setCopyHandler([owner,id](QByteArray png,std::function<void(Error)> done){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,png=std::move(png),done=std::move(done)]() mutable {
   if(!owner||owner->stopping_){done({"editor_closed",putgd::strings::resident::operation_service::the_editor_closed_before_the(),{}});return;}
   owner->copyEditedImage(id,std::move(png),std::move(done));
  },Qt::QueuedConnection);
 });
 session->setTextCopyHandler([owner,id](QString text,std::function<void(Error)> done){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,text=std::move(text),done=std::move(done)]() mutable {
   if(!owner||owner->stopping_){done({"editor_closed",putgd::strings::resident::operation_service::editor_closed_before_copy(),{}});return;}
   owner->copyEditedText(id,std::move(text),std::move(done));
  },Qt::QueuedConnection);
 });
 // #2134: Not sensitive: the report the helper handed over, saved off this thread with the capture's details.
 // Which file of a selection was being checked is set by the check's worker below.
 auto checkPlace=std::make_shared<std::atomic_int>(0),checkPlaces=std::make_shared<std::atomic_int>(0);
 {
  const auto& checked=job.op;
  QJsonObject capture{{"action",checked.action},{"source",checked.action=="clipboard"?QStringLiteral("clipboard"):checked.action==fileManagerAction?QStringLiteral("file"):QStringLiteral("capture")},{"mode",prompt?"prompt":"report"}};
  if(job.payload.kind=="image"&&!job.payload.image.isNull())capture["devicePixelRatio"]=job.payload.image.devicePixelRatio();
  const auto summary=FalseAlarmReports::settingsSummary(checked.settings,checked.destination.providerId);
  session->setReportHandler([owner,id,capture,summary,checkPlace,checkPlaces](EditorSession::Report report,std::function<void(Error,QJsonObject)> done){
   auto shown=capture;
   // A selection names the file by its place only, never its name.
   if(checkPlaces->load()>1)shown["file"]=putgd::strings::resident::operation_service::place_of_places(checkPlace->load()+1, checkPlaces->load());
   QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,report=std::move(report),resident=QJsonObject{{"capture",shown},{"settings",summary}},done=std::move(done)]() mutable {
    if(!owner||owner->stopping_){done({"editor_closed",putgd::strings::resident::operation_service::put_gd_is_closing_so(),{}},{});return;}
    owner->saveFalseAlarm(id,std::move(report),std::move(resident),std::move(done));
   },Qt::QueuedConnection);
  });
 }
 session->setAppearance(editorAppearance_);
 const auto& op=job.op;
 const auto staging=root_+"/editing",destination=editorDestination(op),appearance=editorAppearance_;
 const auto review=uploadReviewOptions(op,providers_);const bool links=review["links"].toBool(false);
 // The editor's upload bar names the destination and its sharing from these, never from the summary's words.
 const auto routeLabel=review["destination"].toString(),sharingMode=review["sharingMode"].toString();
 const auto photoDefaults=op.settings.annotationDefaults.value("photo").toObject();
 const auto recentColors=settings_.snapshot().editorRecentColors;const auto languages=op.settings.textRecognitionLanguages;const bool allCores=op.settings.unhingedMode;
 const auto textEngine=op.settings.recognitionEngine(ocrModels_&&ocrModels_->status()["available"].toBool());
 const auto textModelDir=textEngine==QLatin1String("paddle")?(ocrModels_?ocrModels_->recognitionDirectory():paddleModel::defaultDirectory()):QString();
 const auto terms=op.settings.quickRedactTerms,patterns=op.settings.quickRedactPatterns,categories=op.settings.sensitiveTextCategories,cover=op.settings.sensitiveTextCover;
 const auto captureStyle=op.settings.captureStyle;const auto styleLimit=std::min(op.settings.limits.imagePixels,op.settings.limits.imageBytes/4);
 const auto coveredRoot=root_+"/covered/"+id;
 // #2079: Open in editor offers the Encrypt toggle beside Upload, as Capture region & edit does.
 const auto encryptStart=encryptToggle(op);const bool failStage=stageFailureForTesting_.load();
 session->setEncryptHandler([owner=QPointer<OperationService>(this),id](bool on){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,on]{if(owner&&!owner->stopping_)owner->recordEncrypt(id,on);},Qt::QueuedConnection);
 });
 // #2407: Open in editor offers the destination's limits and the Upload to switcher, as Edit & upload does;
 // the switcher's choice applies when the edit is handed off (checkFinished).
 const auto uploadStart=uploadChoices(op);
 session->setDestinationHandler([owner=QPointer<OperationService>(this),id](QString profileId){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,profileId]{if(owner&&!owner->stopping_)owner->recordDestination(id,profileId);},Qt::QueuedConnection);
 });
 const auto outputBytes=std::min<qint64>(op.settings.limits.maxFileBytes,qint64(512)*1024*1024);
 const auto inputBytes=std::min<qint64>(op.settings.limits.maxFileBytes,256*1024*1024);
 logging::info(logOperation(),"Sensitive text check started",{{"operationId",id},{"action",op.action},{"mode",prompt?"prompt":"report"}});
 auto shared=std::make_shared<Job>(std::move(job));auto outcome=std::make_shared<EditorResult>();checkJobs_.insert(id,shared);
 auto clock=std::make_shared<QElapsedTimer>();clock->start();
 background([=](Error&){
  // #1893: Open in editor (the sensitive prompt) of a capture opens with its capture style on; a selected file's starts plain.
  const auto make=[&](EditorJob::Check check){return EditorJob(staging).withRecentColors(recentColors).withAnnotationDefaults(photoDefaults).withAppearance(appearance).withTextLanguages(languages).withTextEngine(textEngine,textModelDir).withAllCores(allCores).withRedactList(terms,patterns).withLinks(links).withRoute(routeLabel,sharingMode).withEncrypt(encryptStart).withUpload(uploadStart).withStyle(captureStyle,captureStyle.enabled&&QStringList{"region","window","monitor","desktop","scroll"}.contains(shared->op.action),styleLimit).withCheck(std::move(check));};
  if(shared->payload.kind=="image"){
   // The original stays here for Upload anyway; the helper reads a staged copy.
   QImage copy=shared->payload.image;*outcome=make({categories,prompt,true,{},cover}).run(copy,destination,outputBytes,session);
   return QJsonObject{};
  }
  if(shared->payload.kind=="png"){*outcome=make({categories,prompt,true,{},cover}).runEncoded(shared->payload.bytes,destination,outputBytes,session);return QJsonObject{};}
  // Each image with its place in the selection: a file chosen twice is answered, and covered, once per place (#1898).
  QStringList images;QList<int> places;
  // #2179: a page's check never opens the editor; each item is named by its place on the page. Every item is first
  // copied privately and its size and SHA-256 compared with what the page recorded; what is classified, checked and
  // covered is only that verified copy, never the file it came from, which may change at any time.
  const bool page=!shared->pageLabels.isEmpty();
  QStringList snapshots;const auto removeSnapshots=qScopeGuard([&snapshots]{for(const auto& path:std::as_const(snapshots))QFile::remove(path);});
  if(page){
   const auto entries=shared->op.items.first().page.value("items").toArray();
   for(int place=0;place<shared->payload.files.size();++place){
    const auto entry=entries.at(place).toObject();const auto bytes=qint64(entry.value("bytes").toDouble());
    const auto staged=QStringLiteral("%1/source-%2").arg(coveredRoot).arg(place);
    QString sha;
    if(QDir().mkpath(coveredRoot)&&QFile::setPermissions(coveredRoot,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner)&&QFileInfo(shared->payload.files[place]).size()==bytes&&copySlice(shared->payload.files[place],0,bytes,staged)){
     snapshots.append(staged);QFile copy(staged);if(copy.open(QIODevice::ReadOnly))sha=helperfiles::digest(copy,copy.size());}
    if(sha.isEmpty()||sha!=entry.value("sha256").toString()){
     outcome->error=recoveryError("page_item_changed", putgd::strings::resident::operation_service::item_changed(int(place)+1,entry.value("name").toString()), strings::resident::recovery::edit_to_fix(), {{"index",place}});
     return QJsonObject{};
    }
    if(checkableImage(staged)){images.append(staged);places.append(place);}
   }
  }
  else for(int place=0;place<shared->payload.files.size();++place)if(checkableImage(shared->payload.files[place])){images.append(shared->payload.files[place]);places.append(place);}
  if(images.isEmpty()){outcome->check="clean";return QJsonObject{};}
  // The editor edits one image: Open in editor is offered only for a selection of one; Redact and upload for every file.
  const bool single=!page&&shared->payload.files.size()==1&&images.size()==1;
  for(qsizetype index=0;index<images.size();++index){
   if(session->cancelled()){outcome->error={"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}};break;}
   EditorJob::Check check{categories,prompt,single,{},cover};
   checkPlace->store(int(index));checkPlaces->store(int(images.size()));
   if(page){check.file=shared->pageLabels.value(places[index]);check.page=shared->pageMode;}
   else if(!single)check.file=putgd::strings::resident::operation_service::file_of_files(index+1, images.size(), QFileInfo(images[index]).fileName());
   // A file chosen twice that changed between its checks matches neither: its uncovered place fails as changed (#1898).
   const auto identity=fileIdentity(images[index]);
   {const auto known=shared->checkedFiles.constFind(images[index]);
    shared->checkedFiles.insert(images[index],known!=shared->checkedFiles.cend()&&*known!=identity?QStringLiteral("-"):identity);}
   *outcome=make(check).runFile(images[index],inputBytes,destination,outputBytes,session);
   // #1820: a file covered automatically uploads as its covered PNG, staged privately in its place; the selection goes on.
   if(!outcome->png.isEmpty()&&!outcome->covered.isEmpty()){
    const auto folder=QStringLiteral("%1/%2").arg(coveredRoot).arg(index);
    // Within the 255-byte name limit after ".png" is added, cut at a whole character (#1898).
    auto base=QFileInfo(images[index]).completeBaseName();
    while(base.toUtf8().size()>200){base.chop(1);if(!base.isEmpty()&&base.back().isHighSurrogate())base.chop(1);}
    const auto name=base+QStringLiteral(".png");
    QFile staged(folder+"/"+name);
    if(failStage||!QDir().mkpath(folder)||!QFile::setPermissions(coveredRoot,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner)||!staged.open(QIODevice::WriteOnly|QIODevice::NewOnly)||staged.write(outcome->png)!=outcome->png.size()||!staged.flush()){
     staged.close();QFile::remove(staged.fileName());
     if(page)shared->coverLost.insert(QString::number(places[index]));
     outcome->png.clear();outcome->error={"image_job_io",putgd::strings::resident::operation_service::couldnt_save_the_redacted_image(),{}};break;
    }
    staged.close();
    for(auto it=outcome->covered.begin();it!=outcome->covered.end();++it)shared->covered[it.key()]=shared->covered[it.key()].toInt()+it.value().toInt();
    const auto place=QString::number(places[index]);
    shared->replacedFiles.insert(place,staged.fileName());shared->originalIdentities.insert(place,identity);
    outcome->png.clear();outcome->covered={};outcome->check="upload";
    continue;
   }
   // Upload anyway goes on to check the files after this one; anything else ends the selection.
   if(outcome->check!="clean"&&outcome->check!="upload")break;
  }
  return QJsonObject{};
 },[owner,id,shared,outcome,clock](Error,QJsonObject){if(owner)owner->checkFinished(id,shared,outcome,clock->elapsed());});
}
void OperationService::checkPhase(const QString& id,const QString& phase,const QJsonObject& findings) {
 if(!checkOperations_.contains(id))return;
 auto& op=checkOperations_[id];
 if(phase=="prompt"){
  // Each prompt of a file selection is numbered, so a decision can name the one it answers.
  const int prompt=op.sensitive["prompt"].toInt()+1;
  op.phase="sensitive_text_found";op.sensitive=findings;op.sensitive["prompt"]=prompt;
  if(!findings["complete"].toBool(true))unfinishedChecks_.insert(id);
  auto fields=sensitiveLog(findings);fields["operationId"]=id;
  logging::info(logOperation(),"Sensitive text check needs a decision",fields);
  observe(op.publicJson());emit changed(id);emit observationsChanged();
  if(sensitiveModes_.value(id)=="prompt")emit sensitivePromptShown(id);
  return;
 }
 if(phase=="checking"){
  // A decision was taken: until the next prompt of a file selection, if any, nothing waits on one.
  if(op.phase=="sensitive_text_found"){op.phase="checking";observe(op.publicJson());emit changed(id);emit observationsChanged();}
  return;
 }
 if(phase=="editing"){
  // Open in editor: an edit now, outside the one-at-a-time check slot.
  op.advance(OperationState::Editing);op.phase="editing";
  logging::info(logOperation(),"Sensitive text check opened the editor",{{"operationId",id}});
  // Only the edited PNG can upload now: let the original go. The worker is inside the editor
  // and reads the payload no more. The journal keeps its acquiring row, which recovery ends.
  if(const auto job=checkJobs_.value(id);job&&job->payload.kind!="files"){job->payload.image=QImage();job->payload.encodedPng.clear();job->payload.bytes.clear();}
  observe(op.publicJson());emit changed(id);emit observationsChanged();
  if(checkingId_==id){checkingId_.clear();pumpChecks();}
 }
}
void OperationService::checkFinished(const QString& id,std::shared_ptr<Job> shared,std::shared_ptr<EditorResult> outcome,qint64 elapsedMs) {
 auto job=std::move(*shared);
 if(checkOperations_.contains(id))job.op=checkOperations_.take(id);
 checkSessions_.remove(id);checkJobs_.remove(id);
 if(stopping_)return;
 if(outcome->recentColors)rememberEditorColors(*outcome->recentColors);
 auto& op=job.op;
 {
  auto fields=sensitiveLog(op.sensitive);fields["operationId"]=id;fields["durationMs"]=double(elapsedMs);
  fields["outcome"]=!outcome->png.isEmpty()?QStringLiteral("redacted"):outcome->error?QStringLiteral("failed"):outcome->check;
  if(outcome->error)fields["error"]=logging::errorFields(outcome->error);
  logging::info(logOperation(),"Sensitive text check ended",fields);
 }
 const auto next=[this,id]{if(checkingId_==id)checkingId_.clear();pumpChecks();};
 const bool unfinished=unfinishedChecks_.remove(id);
 // A prompt's covered counts stand only where those covers upload (set again below): never after Open in
 // editor's edit, a Cancel or a failure.
 op.sensitive.remove("covered");
 // #1820: what the check covered on its own, summed over a selection; reported only for a check that finished.
 const auto recordCovered=[&op,unfinished](const QJsonObject& covered){
  if(covered.isEmpty())return;
  if(op.sensitive.isEmpty())op.sensitive={{"found",QJsonObject{}},{"complete",true}};
  op.sensitive.remove("prompt");op.sensitive["covered"]=covered;if(unfinished)op.sensitive["complete"]=false;
  auto fields=sensitiveLog(op.sensitive);fields["operationId"]=op.id;for(auto it=covered.begin();it!=covered.end();++it)fields["covered_"+it.key()]=it.value();
  logging::info(logOperation(),"Sensitive text covered automatically",fields);
 };
 // Covered copies of selected files that will not upload now.
 const auto dropCovered=[&job]{discardCovered(job.replacedFiles);job.replacedFiles.clear();};
 const auto cancelled=job.cancelled->load()||outcome->error.code=="cancelled";
 // #2179 Sol P12: a page cancelled once the check covered some of its items keeps those covers: they are adopted
 // (journaled with the page) and its draft comes back with them, so a cancel never undoes a redaction.
 if(cancelled&&op.action==pageAction&&(!job.replacedFiles.isEmpty()||!job.coverLost.isEmpty())){job.payload={};adoptPageCovers(std::move(job),true);next();return;}
 if(cancelled){dropCovered();job.payload={};op.cancelled=true;returnPageDraft(op);op.advance(OperationState::Cancelled);finish(op);next();return;}
 if(!outcome->png.isEmpty()){
  // Open in editor: only the editor's sanitized PNG goes on, as for Edit & upload.
  // #1820: or the check's own covered PNG, with no prompt or after Upload anyway, or (#1898) after Redact and
  // upload with every suggestion covered; the original then stays in memory until it is saved locally, with
  // Keep a local copy on.
  ClipboardPayload finalized;finalized.kind="png";finalized.bytes=std::move(outcome->png);finalized.mime="image/png";
  // #1893: Open in editor's edit drew the style the user chose; the check's own covers get it below.
  // An editor opened only after Open in editor, which moved the operation to editing.
  const bool fromEditor=op.state()==OperationState::Editing;
  // #2407: the editor's Upload to choice, as for Edit & upload; only an edit made in the editor has one.
  const bool keepOnly=fromEditor?applyEditorDestination(op):(destinationChoices_.remove(op.id),false);
  ClipboardPayload original;
  if(!outcome->covered.isEmpty()){recordCovered(outcome->covered);if(op.settings.archive.keepUploads)original=std::move(job.payload);}
  job.payload={};
  // The original is written out as a private PNG with the journal row, off this thread, and its raster freed:
  // nothing uncounted waits in memory behind other uploads.
  const auto originalPath=original.kind.isEmpty()?QString():root_+"/covered/"+id+"-original.png";
  op.advance(OperationState::Acquiring);op.phase="queued";
  const auto path=databasePath();auto flag=job.cancelled;
  background([path,op,original=std::move(original),originalPath,root=root_](Error& e) mutable {
   HistoryStore store(path);e=store.saveOperation(op);
   QJsonObject written;
   if(!originalPath.isEmpty()){
    QByteArray png=original.kind=="png"?std::move(original.bytes):QByteArray();
    if(original.kind=="image"&&!original.encodedPng.isEmpty())png=std::move(original.encodedPng);
    else if(original.kind=="image"){QBuffer buffer(&png);buffer.open(QIODevice::WriteOnly);if(!original.image.save(&buffer,"PNG"))png.clear();}
    original={};
    // The same reserve of free disk as any import: the PNG is written only where it fits.
    const auto reserved=png.isEmpty()?nullptr:ArtifactStore::reserveDisk(root,png.size());
    QFile file(originalPath);bool ok=false;
    if(reserved&&QDir().mkpath(QFileInfo(originalPath).absolutePath())&&file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.setPermissions(QFile::ReadOwner|QFile::WriteOwner)&&file.write(png)==png.size()&&file.flush())ok=true;
    file.close();if(!ok)QFile::remove(originalPath);
    written["original"]=ok?originalPath:QStringLiteral("-");
   }
   return written;
  },[this,op,flag,finalized=std::move(finalized),fromEditor,keepOnly](Error e,QJsonObject written) mutable {
   if(e){if(const auto kept=written["original"].toString();!kept.isEmpty()&&kept!="-")QFile::remove(kept);op.error=e;op.advance(OperationState::Failed);finish(op);return;}
   Job covered{op,std::move(finalized),true,flag,{}};covered.originalPath=written["original"].toString();covered.fromEditor=fromEditor;covered.localOnly=keepOnly;
   enqueue(std::move(covered));
  });
  next();return;
 }
 if(outcome->error){
  // #2179 Sol P12: a page whose check failed after covering some items keeps those covers on its row and draft.
  if(op.action==pageAction&&(!job.replacedFiles.isEmpty()||!job.coverLost.isEmpty())){
   job.payload={};
   // A changed item, or a covered copy that couldn't be saved (image_job_io: free disk space), says so itself.
   const auto failure=QStringList{"page_item_changed","image_job_io"}.contains(outcome->error.code)?outcome->error:Error{"sensitive_check_failed",putgd::strings::resident::operation_service::couldnt_check_sensitive_text_so(outcome->error.message),{{"cause",outcome->error.code}}};
   adoptPageCovers(std::move(job),false,failure);next();return;
  }
  dropCovered();
  // The helper could not check (it is missing, failed or gave no answer in time): nothing is uploaded.
  // With Keep a local copy on, the capture is still kept, as Cancel keeps it.
  if(op.settings.archive.keepUploads&&op.state()!=OperationState::Editing&&(!job.payload.image.isNull()||!job.payload.bytes.isEmpty()||!job.payload.files.isEmpty())){
   logging::warning(logOperation(),"Sensitive text check failed; saving the capture locally only",{{"operationId",id},{"error",logging::errorFields(outcome->error)}});
   // Added to a note the capture already has (a scrolling capture's), never in place of it.
   const auto why=putgd::strings::resident::operation_service::sensitive_check_failed();op.note=op.note.isEmpty()?why:op.note+" "+why;
   job.localOnly=true;op.destination={};enqueue(std::move(job));next();return;
  }
  job.payload={};
  // #2179: a page item that isn't the bytes the page recorded is named as changed, as the build would name it.
  op.error=outcome->error.code=="page_item_changed"?outcome->error:Error{"sensitive_check_failed",putgd::strings::resident::operation_service::couldnt_check_sensitive_text_so(outcome->error.message),{{"cause",outcome->error.code}}};
  returnPageDraft(op);op.advance(OperationState::Failed);finish(op);next();return;
 }
 if(outcome->check=="clean"||outcome->check=="upload"){
  // #2179: a page's covered items go into the page as copies kept in its own folder; then it builds.
  if(op.action==pageAction){if(!job.replacedFiles.isEmpty())recordCovered(job.covered);adoptPageCovers(std::move(job));next();return;}
  // #1820: a selection's covered files upload in their places; the originals are saved locally with Keep a local copy on.
  if(!job.replacedFiles.isEmpty()){
   recordCovered(job.covered);
   // Replacements are keyed by place in the selection. A file covered at every place it was chosen uploads only
   // covered copies, so it is not compared again; one also chosen uncovered still is.
   QSet<QString> uncovered,coveredPaths;
   for(int index=0;index<job.payload.files.size();++index){
    const auto& file=job.payload.files[index];const auto place=QString::number(index);
    if(!job.replacedFiles.contains(place)){uncovered.insert(file);continue;}
    coveredPaths.insert(file);
    if(op.settings.archive.keepUploads)job.originalFiles.append({index,file,job.originalIdentities.value(place)});
   }
   for(const auto& file:std::as_const(coveredPaths))if(!uncovered.contains(file))job.checkedFiles.remove(file);
   for(int index=0;index<job.payload.files.size();++index)job.payload.files[index]=job.replacedFiles.value(QString::number(index),job.payload.files[index]);
  }
  enqueue(std::move(job));next();return;
 }
 // #2179 Sol P12: Cancel at a later item keeps the covers the check made for earlier ones.
 if(op.action==pageAction&&(!job.replacedFiles.isEmpty()||!job.coverLost.isEmpty())){job.payload={};adoptPageCovers(std::move(job),true);next();return;}
 dropCovered();
 // Cancel, or an agent's decision that never came: nothing is uploaded; the local copy follows Keep a local copy.
 // #2179: never for a page, whose own settings keep no local copy.
 if(op.action==pageAction){job.payload={};op.cancelled=true;returnPageDraft(op);op.advance(OperationState::Cancelled);finish(op);next();return;}
 if(op.settings.archive.keepUploads){job.localOnly=true;op.destination={};enqueue(std::move(job));next();return;}
 job.payload={};op.cancelled=true;op.advance(OperationState::Cancelled);finish(op);next();
}
// #1893: region, window, monitor, desktop, Repeat last region (a region capture) and scrolling captures,
// newly acquired, with Settings → Capture → Capture style on. Never an edit, a file, the clipboard or a retry.
bool OperationService::needsStyle(const Job& job) {
 const auto& op=job.op;
 if(!op.settings.captureStyle.enabled||!job.acquire||job.sharingOnly||job.fromEditor)return false;
 static const QStringList actions{"region","window","monitor","desktop","scroll"};
 if(!actions.contains(op.action))return false;
 return (job.payload.kind=="image"&&!job.payload.image.isNull())||(job.payload.kind=="png"&&!job.payload.bytes.isEmpty());
}
void OperationService::styleCapture(Job& job,Operation& op) {
 // The same PNG the artifact store would encode; the image-job child decodes, styles and encodes it.
 QByteArray png;
 if(job.payload.kind=="png")png=job.payload.bytes;
 else if(!job.payload.encodedPng.isEmpty())png=job.payload.encodedPng;
 else{QBuffer buffer(&png);buffer.open(QIODevice::WriteOnly);if(!job.payload.image.save(&buffer,"PNG",capturePngQuality))png.clear();}
 if(png.isEmpty())return; // the store reports the encoding failure as before
 QElapsedTimer clock;clock.start();
 Error error;QString note;auto styled=ImageJob().style(png,op.settings.captureStyle,op.settings.limits,error,&note,job.cancelled);
 if(error){
  if(error.code=="cancelled")return;
  // A style problem never fails or blocks a capture: it goes out as captured, with a note.
  const auto why=error.code=="input_excessive"?putgd::strings::resident::operation_service::saved_without_capture_style_because():putgd::strings::resident::operation_service::couldnt_apply_capture_style_so();
  op.note=op.note.isEmpty()?why:op.note+" "+why;
  logging::warning(logOperation(),"Capture style was not applied",{{"operationId",op.id},{"error",logging::errorFields(error)}});
  return;
 }
 // The capture as it was, for run() to store instead if the store refuses the larger styled PNG.
 job.unstyled=png;
 // With Keep a local copy on, the capture as it was is kept beside the styled copy, as for automatic covers.
 // A covered capture already keeps its original from before covering.
 if(op.settings.archive.keepUploads&&job.originalPath.isEmpty()){
  const auto originalPath=root_+"/styled/"+op.id+"-original.png";
  const auto reserved=ArtifactStore::reserveDisk(root_,png.size());
  QFile file(originalPath);bool ok=false;
  if(reserved&&QDir().mkpath(QFileInfo(originalPath).absolutePath())&&QFile::setPermissions(QFileInfo(originalPath).absolutePath(),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner)&&file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.setPermissions(QFile::ReadOwner|QFile::WriteOwner)&&file.write(png)==png.size()&&file.flush())ok=true;
  file.close();if(!ok)QFile::remove(originalPath);
  job.originalPath=ok?originalPath:QStringLiteral("-");job.styleOriginal=true;
 }
 job.payload={};job.payloadLease.reset();
 job.payload.kind="png";job.payload.bytes=std::move(styled);job.payload.mime="image/png";
 // Recorded on the operation only once the styled PNG is stored (run()).
 job.style={{"applied",true}};
 if(note=="picture_missing")job.style["pictureMissing"]=true;
 logging::info(logOperation(),"Capture style applied",{{"operationId",op.id},{"durationMs",double(clock.elapsed())},{"bytes",double(job.payload.bytes.size())}});
}
void OperationService::keepOriginals(Job& job,Operation& op) {
 // Straight to the archive, outside the artifact store: never uploaded, never counted as a waiting upload.
 QJsonArray paths;int failed=0;
 const auto keep=[&](Artifact artifact,const QString& path,const QString& name){
  const QFileInfo named(name);artifact.path=path;artifact.name=named.completeBaseName()+QStringLiteral("-original")+(named.suffix().isEmpty()?QString():"."+named.suffix());
  const auto copy=LocalArchive::save(artifact,op.settings.archive);if(copy.status=="saved")paths.append(copy.path);else ++failed;
 };
 if(!job.originalPath.isEmpty()){
  // A capture: its PNG, written privately when the check ended; removed once copied.
  if(job.originalPath!="-"&&!op.items.isEmpty())keep(op.items.first().artifact,job.originalPath,op.items.first().artifact.name);else ++failed;
  if(job.originalPath!="-")QFile::remove(job.originalPath);
  job.originalPath.clear();
 }
 // A selected file: the user's own file, only while it is still the one that was checked.
 for(const auto& [index,path,identity]:std::as_const(job.originalFiles)){
  if(index>=op.items.size()||identity.isEmpty()||fileIdentity(path)!=identity){++failed;continue;}
  keep(op.items[index].artifact,path,QFileInfo(path).fileName());
 }
 job.originalFiles.clear();
 const QJsonObject original{{"status",failed?"failed":"saved"},{"paths",paths}};
 if(job.styleOriginal)op.style["original"]=original;else op.sensitive["original"]=original;
 if(failed)logging::warning(logOperation(),"The original of a covered upload was not saved locally",{{"operationId",op.id},{"saved",paths.size()},{"failed",failed}});
}
void OperationService::discardCovered(const QHash<QString,QString>& replaced) {
 // Each covered copy sits alone in covered/<operation>/<index>/: the file, then its two folders if empty.
 for(const auto& path:replaced){QFile::remove(path);const QFileInfo file(path);QDir().rmdir(file.absolutePath());QDir().rmdir(QFileInfo(file.absolutePath()).absolutePath());}
}
bool OperationService::sensitivePromptWaiting(const QString& id) const {return sensitivePromptNumber(id)>0;}
int OperationService::sensitivePromptNumber(const QString& id) const {
 const auto session=checkSessions_.value(id);
 if(!session||sensitiveModes_.value(id)!="prompt")return -1;
 return session->waitingPrompt();
}
bool OperationService::raiseSensitivePrompt(const QString& activationToken) {
 for(auto it=checkOperations_.cbegin();it!=checkOperations_.cend();++it)if(it->phase=="sensitive_text_found"&&raiseSensitivePrompt(it.key(),activationToken))return true;
 return false;
}
bool OperationService::raiseSensitivePrompt(const QString& id,const QString& activationToken) {
 const auto session=checkSessions_.value(id);
 if(!session||session->phase()!="prompt"||sensitiveModes_.value(id)!="prompt")return false;
 session->request("raisePrompt",activationToken.isEmpty()?QJsonObject{}:QJsonObject{{"activationToken",activationToken}},[](Error,QJsonObject){});
 return true;
}
void OperationService::decideSensitive(const QString& id,const QString& choice,JsonReply reply,int prompt) {
 if(!QStringList{"redact_upload","edit","upload","cancel"}.contains(choice)){reply({"invalid_request",putgd::strings::resident::operation_service::choice_is_redact_upload_edit(),{}},{});return;}
 const auto session=checkSessions_.value(id);
 const bool queued=std::any_of(checkQueue_.cbegin(),checkQueue_.cend(),[&](const Job& job){return job.op.id==id;});
 if(queued||(session&&session->phase()=="checking")||(session&&session->phase()=="starting")){reply({"sensitive_check_running",putgd::strings::resident::operation_service::the_capture_is_still_being(),{{"operationId",id}}},{});return;}
 if(!session||session->phase()!="prompt"){reply({"sensitive_decision_unavailable",putgd::strings::resident::operation_service::operation_is_not_waiting_a(),{{"operationId",id}}},{});return;}
 QPointer<OperationService> owner(this);
 // The session checks the prompt number under the lock that queues the decision, so it can't reach the next file's prompt.
 session->decide(choice,prompt,[owner,id,reply](Error error,QJsonObject result){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,reply,error,result]() mutable {
   if(!owner||owner->stopping_)return;
   if(!error)result["operationId"]=id;
   reply(error,result);
  },Qt::QueuedConnection);
 });
}
void OperationService::reportFalseAlarm(const QString& id,JsonReply reply) {
 const auto session=checkSessions_.value(id);
 const bool queued=std::any_of(checkQueue_.cbegin(),checkQueue_.cend(),[&](const Job& job){return job.op.id==id;});
 if(queued||(session&&(session->phase()=="checking"||session->phase()=="starting"))){reply({"sensitive_check_running",putgd::strings::resident::operation_service::the_capture_is_still_being(),{{"operationId",id}}},{});return;}
 if(!session||(session->phase()!="prompt"&&session->phase()!="editing")){reply({"false_alarm_unavailable",putgd::strings::resident::operation_service::operation_has_no_sensitive_text(),{{"operationId",id}}},{});return;}
 if(!falseAlarms_){reply({"false_alarm_unavailable",putgd::strings::resident::operation_service::reports_cant_be_saved_here(),{{"operationId",id}}},{});return;}
 QPointer<OperationService> owner(this);const auto directory=falseAlarms_->directory();
 session->request("reportFalseAlarm",{},[owner,id,reply,directory](Error error,QJsonObject result){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,reply,error,result,directory]() mutable {
   if(!owner||owner->stopping_)return;
   if(!error){
    result["operationId"]=id;const auto name=result.value("name").toString();
    if(FalseAlarmReports::reportName(name))result["path"]=QDir(directory).filePath(name);
    result["bytes"]=double(result.value("bytes").toString().toLongLong());
   }
   reply(error,result);
  },Qt::QueuedConnection);
 });
}
void OperationService::saveFalseAlarm(const QString& id,EditorSession::Report report,QJsonObject resident,std::function<void(Error,QJsonObject)> done) {
 if(!falseAlarms_){done({"false_alarm_unavailable",putgd::strings::resident::operation_service::couldnt_save_the_report_reports(),{},strings::resident::operation_service::report_reason_reports()},{});return;}
 // Only for a check waiting at its prompt (or in the editor it opened, when asked from there) that found or
 // covered something: the findings are this resident's own, as the check reported them, never the helper's report.
 const auto checked=checkOperations_.constFind(id);
 const bool where=checked!=checkOperations_.cend()&&((checked->phase=="sensitive_text_found"&&report.from=="prompt")||(checked->phase=="editing"&&report.from=="editor"));
 const auto found=where?checked->sensitive.value("found").toObject():QJsonObject{},covered=where?checked->sensitive.value("covered").toObject():QJsonObject{};
 if(!where||(found.isEmpty()&&covered.isEmpty())){done({"false_alarm_unavailable",putgd::strings::resident::operation_service::couldnt_save_the_report_capture(),{},strings::resident::operation_service::report_reason_capture()},{});return;}
 {QJsonObject check{{"found",found},{"complete",checked->sensitive.value("complete").toBool(true)}};if(!covered.isEmpty())check["covered"]=covered;
  if(checked->sensitive.contains("reason"))check["reason"]=checked->sensitive.value("reason");resident["check"]=check;}
 resident["schemaVersion"]=1;resident["kind"]="false_alarm";resident["operationId"]=id;
 resident["prompt"]=checked->sensitive.value("prompt").toInt();
 resident["build"]=QJsonDocument::fromJson(buildManifestJson()).object();
 resident["environment"]=FalseAlarmReports::environment();
 {auto capture=resident.value("capture").toObject();capture["format"]=report.suffix;capture["bytes"]=double(report.original.size());resident["capture"]=capture;}
 // One report per prompt: a second request while one is saved or saving answers with that one (#2134 F3), so a
 // helper that gave up waiting and asked again never makes two.
 const int prompt=checked->sensitive.value("prompt").toInt();
 {const auto earlier=checked->sensitive.value("falseAlarm").toObject();
  if(earlier.value("state")=="saved"){done({},{{"name",earlier.value("name")},{"bytes",earlier.value("bytes")}});return;}
  if(earlier.value("state")=="saving"){done({"editor_busy",putgd::strings::resident::operation_service::the_report_is_still_being(),{}},{});return;}}
 const auto publish=[this,id,prompt](const QJsonObject& state){
  // On the operation, as inspect and observations show it: the state, and the report's name once saved (F4).
  auto it=checkOperations_.find(id);if(it==checkOperations_.end()||it->sensitive.value("prompt").toInt()!=prompt)return;
  it->sensitive["falseAlarm"]=state;observe(it->publicJson());emit changed(id);emit observationsChanged();
 };
 publish({{"state","saving"}});
 auto* reports=falseAlarms_;
 background([reports,report=std::move(report),resident](Error& error) mutable {
  const auto now=QDateTime::currentDateTimeUtc();
  resident["created"]=now.toString(Qt::ISODateWithMs);
  // The helper's part is what it recognized and matched; it is read here only to be written, never logged.
  const auto composed=FalseAlarmReports::compose(QJsonDocument::fromJson(report.json).object(),resident,error);if(error)return QJsonObject{};
  report.json.clear();
  const auto saved=reports->save(report.original,report.suffix,report.covered,composed,error,now);if(error)return QJsonObject{};
  return QJsonObject{{"name",saved.name},{"bytes",double(saved.bytes)},{"pruned",saved.pruned}};
 },[owner=QPointer<OperationService>(this),publish,id,done,found,covered](Error error,QJsonObject saved){
  if(error){
   logging::warning(logOperation(),"False alarm report not saved",{{"operationId",id},{"error",logging::errorFields(error)}});
   if(owner)publish({{"state","failed"},{"code",error.code}});
   done(error,{});return;
  }
  if(owner)publish({{"state","saved"},{"name",saved.value("name")},{"bytes",saved.value("bytes")}});
  // Kinds and counts only, as for the check itself.
  logging::info(logOperation(),"False alarm report saved",{{"operationId",id},{"report",saved.value("name")},{"bytes",saved.value("bytes")},{"pruned",saved.value("pruned")},{"found",found},{"covered",covered}});
  done({},{{"name",saved.value("name")},{"bytes",saved.value("bytes")}});
 });
}
void OperationService::enqueue(Job job) {
 // #2079: the Encrypt toggle's choice joins the operation before anything of it is stored, and the
 // toggle closes: from here on the upload has decided, and a later choice is refused.
 {std::lock_guard lock(encryptHooksMutex_);if(const auto choice=encryptChoices_.constFind(job.op.id);choice!=encryptChoices_.cend())job.op.encrypt["requested"]=*choice;encryptChoices_.remove(job.op.id);encryptOpen_.remove(job.op.id);}
 if(const auto passphrase=checkPassphrases_.take(job.op.id);job.encryptPassphrase.isEmpty())job.encryptPassphrase=passphrase;
 // The Encrypt choice is final now: an upload that waited for it gets its destination warm-up.
 if(job.acquire&&!job.localOnly&&!anticipated_.contains(job.op.id)&&!job.op.destination.providerId.isEmpty())anticipate(job.op,true);
#ifdef __GLIBC__
 if(job.acquire)heapReclamationPending_=true;
#endif
 // #1820: a job dropped here never reaches run(), so its staged covered copies and original go with it.
 if(job.cancelled->load()){discardCovered(job.replacedFiles);if(!job.originalPath.isEmpty()&&job.originalPath!="-")QFile::remove(job.originalPath);job.payload={};job.op.cancelled=true;job.op.advance(OperationState::Cancelled);finish(job.op);return;}
 if(job.payload.kind=="image"){
  const auto& img=job.payload.image;
  const bool verifiedPng=!job.payload.encodedPng.isEmpty()&&!img.isNull()&&
   qint64(img.width())*img.height()<=job.op.settings.limits.imagePixels&&
   img.sizeInBytes()<=job.op.settings.limits.imageBytes;
  // Once a capture enters the queue with a verified PNG, downstream styling and
  // storage read those bytes directly; drop the raw raster so queued memory
  // counts only the single copy still held (a 5K monitor or back-to-back 4K
  // captures must not be double-counted against pendingImageBytes).
  if(verifiedPng){
   job.payload.kind="png";job.payload.mime="image/png";
   job.payload.bytes=std::move(job.payload.encodedPng);
   job.payload.encodedPng.clear();job.payload.image={};
  }
  const auto bytes=job.payload.kind=="png"?qint64(job.payload.bytes.size()):qint64(job.payload.image.sizeInBytes())+qint64(job.payload.encodedPng.size());
  const auto used=payloadBytes_->load();
  if(bytes>job.op.settings.limits.pendingImageBytes-used){
   job.payload={};job.op.error={"image_memory_limit",putgd::strings::resident::operation_service::memory_queued_images_is_full(),{}};job.op.advance(OperationState::Failed);finish(job.op);return;
  }
  payloadBytes_->fetch_add(bytes);
  job.payloadLease=std::shared_ptr<qint64>(new qint64(bytes),[counter=payloadBytes_](qint64* value){counter->fetch_sub(*value);delete value;});
 }
 job.op.phase="queued";observe(job.op.publicJson());queue_.enqueue(std::move(job));pump();
}
QString OperationService::editorDestination(const Operation& op) const {
 return uploadReviewOptions(op,providers_)["summary"].toString();
}
// The acquired source stays private to the editor stage. Only the editor's
// validated PNG becomes an artifact, preview, archive or publication input.
void OperationService::startEditing(Operation op,std::shared_ptr<std::atomic_bool> flag,ClipboardPayload payload) {
 auto session=editor_;
 if(!session||editingId_!=op.id||flag->load()){op.cancelled=true;op.advance(OperationState::Cancelled);finish(op);return;}
 if(!(payload.kind=="image"||(payload.kind=="files"&&payload.files.size()==1))){op.error={"edit_source_unsupported",putgd::strings::resident::operation_service::the_editor_needs_exactly_one(),{}};op.advance(OperationState::Failed);finish(op);return;}
 if(ocrModels_&&ocrModels_->needsInitialProbe()&&op.settings.textRecognitionEngine!="tesseract"){
  ocrModels_->inspectStatus(false,[owner=QPointer<OperationService>(this),op=std::move(op),flag,payload=std::move(payload)](Error error,QJsonObject) mutable {
   if(!owner||owner->stopping_)return;
   if(error)flag->store(true);
   owner->startEditing(std::move(op),flag,std::move(payload));
  });
  return;
 }
 op.advance(OperationState::Editing);op.phase="editing";
 const auto path=databasePath(),staging=root_+"/editing",destination=editorDestination(op);
 const auto review=uploadReviewOptions(op,providers_);const bool links=review["links"].toBool(false);
 // The editor's upload bar names the destination and its sharing from these, never from the summary's words.
 const auto routeLabel=review["destination"].toString(),sharingMode=review["sharingMode"].toString();
 const auto route=routeOf(op);const Error submissionError=(route.destination!="upload"||route.profileId.isEmpty())&&!op.settings.archive.keepUploads?Error{"output_required",putgd::strings::resident::failure::output_disabled(),{}}:Error{};
 const auto photoDefaults=op.settings.annotationDefaults.value("photo").toObject();
 const auto recentColors=settings_.snapshot().editorRecentColors;const auto appearance=editorAppearance_;const auto textLanguages=op.settings.textRecognitionLanguages;const bool allCores=op.settings.unhingedMode;const auto redactTerms=op.settings.quickRedactTerms,redactPatterns=op.settings.quickRedactPatterns;
 const auto textEngine=op.settings.recognitionEngine(ocrModels_&&ocrModels_->status()["available"].toBool());
 const auto textModelDir=textEngine==QLatin1String("paddle")?(ocrModels_?ocrModels_->recognitionDirectory():paddleModel::defaultDirectory()):QString();
 const auto outputBytes=std::min<qint64>(op.settings.limits.maxFileBytes,qint64(512)*1024*1024);
 const auto style=op.settings.captureStyle;const bool styleStart=styledEdits_.remove(op.id);const auto styleLimit=std::min(op.settings.limits.imagePixels,op.settings.limits.imageBytes/4);
 auto image=std::make_shared<QImage>(payload.kind=="image"?std::move(payload.image):QImage());
 const auto file=payload.kind=="files"?payload.files.first():QString();payload={};
 auto edited=std::make_shared<EditorResult>();
 // #2183: a scrolling capture is offered without editing when it is over the editor's admission.
 const bool scrolled=scrollEditorReleases_.contains(op.id);
 // Copy image: the editor's checked PNG goes to the clipboard through the
 // native adapter as an explicit copy. It is not an artifact, a history item
 // or an upload input, and nothing of it is kept here after delivery.
 session->setCopyHandler([owner=QPointer<OperationService>(this),id=op.id](QByteArray png,std::function<void(Error)> done){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,png=std::move(png),done=std::move(done)]() mutable {
   if(!owner||owner->stopping_){done({"editor_closed",putgd::strings::resident::operation_service::the_editor_closed_before_the(),{}});return;}
   owner->copyEditedImage(id,std::move(png),std::move(done));
  },Qt::QueuedConnection);
 });
 // #2079: the Encrypt toggle beside Upload, starting from the destination's setting; each change is this upload's choice.
 const auto encryptStart=encryptToggle(op);
 session->setEncryptHandler([owner=QPointer<OperationService>(this),id=op.id](bool on){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,on]{if(owner&&!owner->stopping_)owner->recordEncrypt(id,on);},Qt::QueuedConnection);
 });
 // What the destination takes and the saved destinations the edit could go to instead; the switcher's choice applies at submission.
 const auto uploadStart=uploadChoices(op);
 session->setDestinationHandler([owner=QPointer<OperationService>(this),id=op.id](QString profileId){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,profileId]{if(owner&&!owner->stopping_)owner->recordDestination(id,profileId);},Qt::QueuedConnection);
 });
 session->setTextCopyHandler([owner=QPointer<OperationService>(this),id=op.id](QString text,std::function<void(Error)> done){
  QMetaObject::invokeMethod(QCoreApplication::instance(),[owner,id,text=std::move(text),done=std::move(done)]() mutable {
   if(!owner||owner->stopping_){done({"editor_closed",putgd::strings::resident::operation_service::editor_closed_before_copy(),{}});return;}
   owner->copyEditedText(id,std::move(text),std::move(done));
  },Qt::QueuedConnection);
 });
 background([path,op](Error& e){HistoryStore store(path);e=store.saveOperation(op);return QJsonObject{};},[=,this](Error e,QJsonObject) mutable {
  if(e){op.error=e;op.advance(OperationState::Failed);finish(op);return;}
  observe(op.publicJson());emit changed(op.id);emit observationsChanged();
  background([=](Error&){
   if(!file.isEmpty()){
    // Only the header is inspected here; the editor helper decodes the file once.
    QFile input(file);
    if(!QFileInfo(file).isFile()||!input.open(QIODevice::ReadOnly)){edited->error={"source_unavailable",putgd::strings::resident::operation_service::cannot_read_the_image_file(),{}};return QJsonObject{};}
    // #2183: a scrolling capture is bounded by the image limits it was admitted under, not the editor's file ceiling:
    // one too large to edit is offered without editing.
    const auto maximum=scrolled?std::min(op.settings.limits.maxFileBytes,op.settings.limits.imageBytes):std::min<qint64>(op.settings.limits.maxFileBytes,256*1024*1024);
    if(input.size()<1||input.size()>maximum){edited->error={"edit_input_too_large",putgd::strings::resident::operation_service::image_file_is_too_large(),{}};return QJsonObject{};}
    const auto header=input.read(64*1024);input.close();
    // Static PNG or JPEG by signature; an animated PNG declares acTL before its image data.
    const bool png=imageFormatHint(header)=="png",jpeg=header.startsWith(QByteArray::fromHex("ffd8ff"));
    const auto frames=header.indexOf("acTL"),data=header.indexOf("IDAT");
    if((!png&&!jpeg)||(png&&frames>=0&&(data<0||frames<data))){edited->error={"edit_source_unsupported",putgd::strings::resident::operation_service::the_editor_opens_png_jpeg(),{}};return QJsonObject{};}
    *edited=EditorJob(staging).withRecentColors(recentColors).withAnnotationDefaults(photoDefaults).withAppearance(appearance).withTextLanguages(textLanguages).withTextEngine(textEngine,textModelDir).withAllCores(allCores).withRedactList(redactTerms,redactPatterns).withSubmissionError(submissionError).withLinks(links).withRoute(routeLabel,sharingMode).withEncrypt(encryptStart).withUpload(uploadStart).withStyle(style,styleStart,styleLimit).withTooLarge(scrolled,op.settings.sensitiveTextCheck&&!op.settings.sensitiveTextCategories.isEmpty()).runFile(file,maximum,destination,outputBytes,session);
    if(edited->error.code=="source_unsupported")edited->error={"edit_source_unsupported",putgd::strings::resident::operation_service::the_editor_opens_png_jpeg(),{}};
    // #2183: Upload without editing hands back the staged original: the same PNG the panel was shown for.
    if(edited->check=="upload_original"){
     const auto& bytes=edited->png;
     if(bytes.size()<33||!bytes.startsWith(QByteArray::fromHex("89504e470d0a1a0a0000000d49484452"))||qFromBigEndian<quint32>(bytes.constData()+16)!=quint32(edited->width)||qFromBigEndian<quint32>(bytes.constData()+20)!=quint32(edited->height)){*edited={};edited->error={"scroll_output_invalid",putgd::strings::resident::operation_service::the_scrolling_capture_couldnt_be(),{}};}
    }
    return QJsonObject{};
   }
   *edited=EditorJob(staging).withRecentColors(recentColors).withAnnotationDefaults(photoDefaults).withAppearance(appearance).withTextLanguages(textLanguages).withTextEngine(textEngine,textModelDir).withAllCores(allCores).withRedactList(redactTerms,redactPatterns).withSubmissionError(submissionError).withLinks(links).withRoute(routeLabel,sharingMode).withEncrypt(encryptStart).withUpload(uploadStart).withStyle(style,styleStart,styleLimit).run(*image,destination,outputBytes,session);
   return QJsonObject{};
  },[=,this](Error,QJsonObject) mutable {
   if(editingId_==op.id){editor_.reset();editingId_.clear();}
   if(edited->recentColors)rememberEditorColors(*edited->recentColors);
   if(flag->load()||edited->error.code=="cancelled"){op.cancelled=true;op.advance(OperationState::Cancelled);op.error=flag->load()?Error{}:edited->error;finish(op);return;}
   if(edited->error){op.error=edited->error;op.advance(OperationState::Failed);finish(op);return;}
   // #2183: the History row says why this capture went without the editor.
   // The capture's own note (a height cap, lost track) stays; this one follows it.
   if(edited->check=="upload_original"){const auto width=QLocale(QLocale::English).toString(edited->width),height=QLocale(QLocale::English).toString(edited->height);const auto note=routeOf(op).destination=="upload"&&!op.destination.profileId.isEmpty()?putgd::strings::resident::operation_service::too_large_to_edit_sent(width,height):putgd::strings::resident::operation_service::too_large_to_edit_kept(width,height);op.note=op.note.isEmpty()?note:putgd::strings::resident::operation_service::notes(op.note,note);}
   const bool keepOnly=applyEditorDestination(op);
   ClipboardPayload finalized;finalized.kind="png";finalized.bytes=std::move(edited->png);finalized.mime="image/png";
   op.advance(OperationState::Acquiring);op.phase="queued";
   // The editor is gone, but the sanitized bytes are not an artifact yet.
   // Persist the handoff before queueing: readers and crash recovery must no
   // longer treat this operation as an open, unsubmitted editor.
   background([path,op](Error& e){HistoryStore store(path);e=store.saveOperation(op);return QJsonObject{};},
    [this,op,flag,keepOnly,finalized=std::move(finalized)](Error e,QJsonObject) mutable {
     if(e){op.error=e;op.advance(OperationState::Failed);finish(op);return;}
     Job job{op,std::move(finalized),true,flag,{}};job.localOnly=keepOnly;
     enqueue(std::move(job));
    });
  });
 });
}
// The editor's destination switcher chose another saved destination: the edit goes there. The
// editor has closed, so a choice that can no longer be used neither drops the finished edit nor
// sends it anywhere the user didn't choose: it is only kept on this computer, and History says why.
bool OperationService::applyEditorDestination(Operation& op) {
 const auto chosen=destinationChoices_.take(op.id);
 if(chosen.isEmpty())return false;
 // The editor's last Encrypt choice is this upload's, so the destination is judged with it (enqueue() applies it again).
 {std::lock_guard lock(encryptHooksMutex_);if(const auto choice=encryptChoices_.constFind(op.id);choice!=encryptChoices_.cend())op.encrypt["requested"]=*choice;}
 const auto e=rebindDestination(op,chosen);
 if(!e)return false;
 // Kept in the operation itself, saved with the handoff: a restart before it is stored
 // recovers a local-only capture, never one routed to the destination the user moved away from.
 {auto document=op.settings.document;auto actions=document.value("actions").toObject();
  const auto local=[&](const QString& name){auto action=actions.value(name).toObject();action["destination"]="local";action["profileId"]=QJsonValue::Null;actions[name]=action;};
  // A file-manager upload is routed by its captureDefaults (routeOf).
  if(op.action==fileManagerAction){auto defaults=document.value("captureDefaults").toObject();defaults["destination"]="local";defaults["profileId"]=QJsonValue::Null;document["captureDefaults"]=defaults;}
  else {local(op.action);if(op.action==Settings::scrollEditActionName())local(QStringLiteral("edit"));document["actions"]=actions;}
  op.settings=Settings::fromValidated(document);}
 // Kept locally, as the check's own local-only paths: no destination, so History files it on this computer.
 op.destination={};
 const auto note=putgd::strings::resident::operation_service::not_uploaded_the_destination_chosen(e.message);
 op.note=op.note.isEmpty()?note:op.note+" "+note;
 logging::info(logOperation(),"Editor destination choice not used",{{"operationId",op.id},{"profileId",chosen},{"code",e.code}});
 return true;
}
void OperationService::copyEditedText(const QString& id,QString text,std::function<void(Error)> done) {
 if(editingId_!=id&&!checkSessions_.contains(id)){done({"editor_closed",putgd::strings::resident::operation_service::editor_closed_before_copy(),{}});return;}
 // An explicit copy from the moment it is asked for: a later explicit copy, or
 // the user changing the clipboard before it lands, suppresses it.
 const auto ticket=invalidateCopyEligibility();const auto revision=source_.clipboardRevision();
 CopyPayload payload;payload.kind="text";payload.text=std::move(text);
 // Never the text itself in a log: only that one was copied.
 deliverCopy(payload,[id,done=std::move(done)](Error error){if(!error)logging::info(logOperation(),"Recognized text copied",{{"operationId",id}});done(error);},[this,ticket,revision]{return ticket==invocation_&&revision==source_.clipboardRevision();});
}
void OperationService::copyEditedImage(const QString& id,QByteArray png,std::function<void(Error)> done) {
 if(editingId_!=id&&!checkSessions_.contains(id)){done({"editor_closed",putgd::strings::resident::operation_service::the_editor_closed_before_the(),{}});return;}
 // An explicit copy supersedes pending automatic link copies, like history.copyImage.
 const auto ticket=invalidateCopyEligibility();const auto bytes=png.size();
#ifdef __GLIBC__
 heapReclamationPending_=true;
#endif
 CopyPayload payload;payload.kind="image";payload.encodedImage=std::move(png);
 deliverCopy(payload,[id,bytes,done=std::move(done)](Error error){
  if(!error)logging::info(logOperation(),"Edited image copied",{{"operationId",id},{"bytes",double(bytes)}});
  done(error);
 },[this,ticket]{return ticket==invocation_;});
}
// Custom colors picked in the editor persist as a settings preference. A
// conflicting concurrent save simply loses this update; colors are a convenience.
void OperationService::rememberEditorColors(const QStringList& colors) {
 if(colors==settings_.snapshot().editorRecentColors||!settings_.metadata()["validation"].toObject()["ok"].toBool())return;
 settings_.patchAsync({{"preferences",QJsonObject{{"editorRecentColors",QJsonArray::fromStringList(colors)}}}},settings_.revision(),[](Result){});
}
bool OperationService::holdMenuCapture(const QString& action) {
 const bool region=action=="region-encrypted"||SourceAdapter::selectsRegion(action);
 if(!region||settings_.snapshot().regionSelectionMode=="screenshot_first"||!source_.holdsPixels())return false;
 source_.holdPixels();return true;
}
void OperationService::afterOwnBanners(const QString& source,std::function<void()> run) {
 if(!bannerGate_||source_.hidesOwnBanners()||!bannerGate_(source,run))run();
}
void OperationService::setCaptureDelayPreference(int seconds) {
 if(!Settings::captureDelayChoices().contains(seconds)||seconds==settings_.snapshot().captureDelaySeconds||!settings_.metadata()["validation"].toObject()["ok"].toBool())return;
 settings_.patchAsync({{"preferences",QJsonObject{{"captureDelaySeconds",seconds}}}},settings_.revision(),[](Result){});
}
// Recording shares the editor's exclusivity: one interactive private review at a time.
Error OperationService::acceptDestination(Destination& destination) const {
 if(destination.providerId.isEmpty())return {};
 if(auto provider=providers_.find(destination.providerId))return provider->bindAcceptedDestination(destination);
 return {};
}
Error OperationService::acceptScroll(Operation& op) {
 if(recording_->active())return {"recording_active",putgd::strings::resident::failure::recording_active(),{}};
 const auto action=op.action;
 auto e=acceptRecording(op);if(e)return e;
 op.action=action;const auto route=op.settings.actions.value(action);op.destination={};
 if(route.destination=="upload"&&!route.profileId.isEmpty()){const auto profile=op.settings.profiles.value(route.profileId);op.destination={profile["provider"].toString(),route.profileId,settings_.revision(),profile["settings"].toObject(),profile["credentials"].toObject()};if(auto bindErr=acceptDestination(op.destination)){releaseActive(op.id);return bindErr;}}
 return {};
}
Error OperationService::acceptText(Operation& op,const TextService::Acceptance& acceptance) {
 if(!ready_)return notReadyError();
 // An interactive source holds the one interactive-acquisition slot, as a capture does.
 if(acceptance.interactive&&scroll_&&scroll_->active())return {"scroll_active",putgd::strings::resident::failure::scroll_active(),{{"operationId",scroll_->activeId()}}};
 if(acceptance.interactive&&!selectingId_.isEmpty())return {"busy_selecting",putgd::strings::resident::failure::selection_active(),{}};
 // Every source counts against the pending-operation limit. No output is needed.
 const auto snapshot=settings_.snapshot();if(active_.size()>=snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads)return {"queue_full",putgd::strings::resident::failure::action_limit(),{}};
 op.id=uuid();op.action=Settings::textActionName();op.settings=snapshot;op.settingsRevision=settings_.revision();op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
 // An explicit copy: it takes the ticket and the expected clipboard revision now,
 // which also moves the upload-copy epoch past any pending link copy. With
 // copy false the clipboard and every pending copy are left alone.
 op.invocation=acceptance.copy?invalidateCopyEligibility():0;op.clipboardRevision=source_.clipboardRevision();op.destination={};
 active_.insert(op.id,std::make_shared<std::atomic_bool>(false));if(acceptance.interactive)selectingId_=op.id;
#ifdef __GLIBC__
 heapReclamationPending_=true;
#endif
 // Never the source, a path or anything recognized: only that a text operation began.
 logging::info(logOperation(),"Operation accepted",{{"operationId",op.id},{"action",op.action},{"output","none"}});
 return {};
}
void OperationService::copyRecognizedText(const Operation& op,const QString& text,std::function<void(Error)> done) {
 const auto ticket=op.invocation;const auto revision=op.clipboardRevision;
 // Suppressed when the user changed the clipboard after acceptance, or a later explicit copy took the ticket.
 const auto eligible=[this,ticket,revision]{return ticket!=0&&ticket==invocation_&&revision==source_.clipboardRevision();};
 if(!eligible()){done({"copy_suppressed",putgd::strings::resident::operation_service::the_clipboard_changed_before_the(),{}});return;}
 CopyPayload payload;payload.kind="text";payload.text=text;
 deliverCopy(payload,std::move(done),eligible);
}
void OperationService::finishText(Operation op) {
 op.phase=op.stateName();if(selectingId_==op.id&&!preparedOwners_.contains(op.id))selectingId_.clear();
 if(clipboardImports_.remove(op.id))pumpCopies();
 // A completed or cancelled text operation leaves no journal row; a failed one is
 // kept and listed. Nothing recognized is in either.
 const bool kept=op.state()==OperationState::Failed||op.state()==OperationState::Interrupted;const auto path=databasePath();
 background([path,op,kept](Error& e) {HistoryStore store(path);e=kept?store.saveOperation(op):store.removeTextOperation(op.id);return QJsonObject{};},[this,op](Error e,QJsonObject) {
  clearObservation(op.id);emit changed(op.id);emit observationsChanged();
  if(e)logging::error(logHistory(),"Cannot record the operation result",{{"operationId",op.id},{"error",logging::errorFields(e)}});
  QJsonObject fields{{"operationId",op.id},{"action",op.action},{"state",op.stateName()},{"copyStatus",op.copyStatus}};
  if(op.error)fields["error"]=logging::errorFields(op.error);
  logging::write(logOperation(),op.state()==OperationState::Completed||op.state()==OperationState::Cancelled?QtInfoMsg:QtWarningMsg,"Operation finished",fields);
  releaseActive(op.id);
 });
}
namespace {
Error textSourceUnsupported(){return {"source_unsupported",putgd::strings::resident::operation_service::text_recognition_reads_an_image(),{}};}
// A PNG is decoded here by the built-in reader; a JPEG goes to the image worker.
QImage decodeTextImage(const QByteArray& bytes,const ResourceLimits& limits,Error& error) {
 if(imageFormatHint(bytes)=="png") {
  // Detection off: Qt 6.4.2 and 6.8.2 load every image plugin otherwise.
  auto copy=bytes;QBuffer buffer(&copy);buffer.open(QIODevice::ReadOnly);QImageReader reader(&buffer,"png");reader.setAutoDetectImageFormat(false);
  const auto size=reader.size();
  if(!size.isValid()){error=textSourceUnsupported();return {};}
  if(qint64(size.width())*size.height()>std::min<qint64>(limits.imagePixels,textjob::maximumInputPixels)||qint64(size.width())*size.height()>limits.imageBytes/4){error=textjob::failure("input_excessive");return {};}
  auto image=reader.read();if(image.isNull()){error=textSourceUnsupported();return {};}
  if(image.sizeInBytes()>limits.imageBytes){error=textjob::failure("input_excessive");return {};}
  return image;
 }
 if(!bytes.startsWith("\xff\xd8\xff")){error=textSourceUnsupported();return {};}
 auto bounded=limits;bounded.imagePixels=std::min<qint64>(limits.imagePixels,textjob::maximumInputPixels);
 return ImageJob().decode(bytes,bounded,error);
}
// One local regular file, opened once and never followed through a link.
QByteArray readTextImageFile(const QString& path,const ResourceLimits& limits,Error& error) {
 const Error unreadable{"source_unavailable",putgd::strings::resident::operation_service::cannot_read_image_file(),{}};
#ifdef Q_OS_UNIX
 const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);struct stat identity{};
 if(fd<0||::fstat(fd,&identity)||!S_ISREG(identity.st_mode)){if(fd>=0)::close(fd);error=unreadable;return {};}
 QFile file;if(!file.open(fd,QIODevice::ReadOnly,QFileDevice::AutoCloseHandle)){::close(fd);error=unreadable;return {};}
#else
 QFile file(path);if(!QFileInfo(file).isFile()||!file.open(QIODevice::ReadOnly)){error=unreadable;return {};}
#endif
 if(file.size()<1){error=textSourceUnsupported();return {};}
 if(file.size()>limits.imageBytes){error=textjob::failure("input_excessive");return {};}
 const auto bytes=file.read(limits.imageBytes+1);
 if(bytes.size()!=file.size()){error=unreadable;return {};}
 return bytes;
}
// What a source delivered, as pixels: a capture's image, or exactly one image file.
TextService::Load textPayloadLoader(ClipboardPayload delivered,ResourceLimits limits) {
 auto payload=std::make_shared<ClipboardPayload>(std::move(delivered));
 return [payload,limits](Error& error)->QImage {
  if(payload->kind=="image"&&!payload->image.isNull())return std::exchange(payload->image,{});
  if(!payload->bytes.isEmpty()&&payload->mime.startsWith("image/"))return decodeTextImage(std::exchange(payload->bytes,{}),limits,error);
  if(payload->kind=="files"&&payload->files.size()==1&&QDir::isAbsolutePath(payload->files.first())) {
   const auto bytes=readTextImageFile(payload->files.first(),limits,error);
   return error?QImage{}:decodeTextImage(bytes,limits,error);
  }
  error=textSourceUnsupported();return {};
 };
}
Error adapterSourceError(const QJsonObject& entry) {
 const auto reported=entry["error"];const auto object=reported.toObject();
 const auto code=entry["code"].toString(object["code"].toString("source_unavailable"));
 const auto message=reported.isString()?reported.toString():object["message"].toString();
 return {code,message.isEmpty()?putgd::strings::resident::operation_service::desktop_cannot_read_source():message,{}};
}
}
Error OperationService::desktopLoginRefusal() const {
 const auto helper=source_.capabilities().value(QLatin1String("helper")).toObject();
 if(helper.value(QLatin1String("available")).toBool(true))return {};
 const auto setup=source_.desktopSetup();
 if(setup.value(QLatin1String("state")).toString()!=QLatin1String("login_required"))return {};
 const auto code=setup.value(QLatin1String("code")).toString();
 const auto message=setup.value(QLatin1String("message")).toString();
 return {code.isEmpty()?QStringLiteral("gnome_login_required"):code,
         message.isEmpty()?putgd::strings::resident::failure::desktop_login_required():message,{}};
}
QHash<QString,Error> OperationService::textSourceErrors() const {
 QHash<QString,Error> errors;const auto report=source_.capabilities();
 // An adapter that reports no capture table is asked at acquisition instead.
 if(report["capture"].isObject()) {
  const auto capture=report["capture"].toObject();
  // A region for text is the adapter's own `text` action; one that has not
  // learned it yet has no entry.
  const auto region=capture[Settings::textActionName()];
  if(!region.isObject())errors.insert("region",{"source_unsupported",putgd::strings::resident::operation_service::copy_text_from_a_region(),{}});
  else if(!region.toObject()["available"].toBool())errors.insert("region",adapterSourceError(region.toObject()));
  for(const auto* source:{"window","monitor","desktop"}){const auto entry=capture[QLatin1String(source)].toObject();if(!entry["available"].toBool())errors.insert(QLatin1String(source),adapterSourceError(entry));}
 }
 if(report["clipboard"].isObject()&&!report["clipboard"].toObject()["available"].toBool())errors.insert("clipboard",adapterSourceError(report["clipboard"].toObject()));
 return errors;
}
void OperationService::recognizeText(const QJsonObject& params,JsonReply reply) {
 emit explicitRequest();
 const auto source=params["source"].toString();const bool screen=QStringList{"region","window","monitor","desktop"}.contains(source);
 if(screen&&scroll_->active()){reply({"scroll_active",putgd::strings::resident::failure::scroll_active(),{{"operationId",scroll_->activeId()}}},{});return;}
 // A source this desktop cannot read answers with its adapter's error; nothing else is read in its place.
 if(const auto unavailable=textSourceErrors();unavailable.contains(source)){reply(unavailable.value(source),{});return;}
 const auto snapshot=settings_.snapshot();const auto limits=snapshot.limits;const int delay=screen?params["delaySeconds"].toInt():0;
 TextService::Request request;request.source=source;request.copy=params["copy"].toBool();request.keepResult=params["keepResult"].toBool();request.interactive=screen;request.agent=params["agent"].toBool();
 for(const auto& language:params["languages"].toArray())request.languages.append(language.toString());
 QPointer<OperationService> owner(this);auto id=std::make_shared<QString>();
 // Hands what the adapter delivered to the service, on the session thread.
 const auto handOver=[owner,id,limits](TextService::Deliver deliver){
  return [owner,id,limits,deliver](PayloadResult result){
   if(!owner)return;
   QMetaObject::invokeMethod(owner.data(),[owner,id,limits,deliver,result=std::move(result)]() mutable {
    if(!owner||owner->stopping_)return;
    // The selection is over: the next interactive capture may start while this one is read.
    if(owner->selectingId_==*id&&!owner->preparedOwners_.contains(*id))owner->selectingId_.clear();
    if(owner->clipboardImports_.remove(*id))owner->pumpCopies();
    if(result.error)deliver(result.error,{});else deliver({},textPayloadLoader(std::move(result.payload),limits));
   },Qt::QueuedConnection);
  };
 };
 if(screen) {
  // A region is the adapter's `text` action: selected as a region is, never remembered for Repeat.
  const auto action=source=="region"?Settings::textActionName():source;const bool screenshotFirst=snapshot.regionSelectionMode=="screenshot_first";
  const QString outcome=putgd::strings::resident::operation_service::copies_text();
  auto prepared=std::make_shared<SourceAdapter::PreparedAcquisition>();
  request.prepare=[this,owner,id,prepared,action,source,delay,screenshotFirst,outcome,limits](const Operation& op,TextService::Deliver deliver) {
   *id=op.id;
   const std::function<void(Error)> early=[deliver](Error error){if(error)deliver(std::move(error),{});};
   // The adapter reports when its prepared helper has drained; the selection slot is held until then.
   const std::function<void()> released=[owner,id=op.id] {
    if(!owner)return;
    auto release=[owner,id] {
     if(!owner||owner->stopping_||!owner->preparedOwners_.remove(id))return;
     if(owner->finishedPrepared_.remove(id)){if(owner->selectingId_==id)owner->selectingId_.clear();owner->active_.remove(id);owner->settled(id);}
    };
    if(QThread::currentThread()==owner->thread())release();else QMetaObject::invokeMethod(owner.data(),std::move(release),Qt::QueuedConnection);
   };
   source_.setCaptureOutcome(outcome);source_.setRegionScreenshotFirst(screenshotFirst);
   if(delay>0&&!(source=="region"&&!screenshotFirst)) {
    // The countdown runs first and the target is frozen when it ends, as for a capture.
    *prepared=[owner,id=op.id,action,source,delay,screenshotFirst,outcome,early,released](const ResourceLimits& limits,std::function<void(PayloadResult)> done) {
     if(!owner){done({{},{"source_unavailable",putgd::strings::resident::failure::capture_shutdown(),{}}});return;}
     owner->source_.delayed(delay,[owner,id,action,source,screenshotFirst,outcome,early,released,limits,done=std::move(done)](Error error) mutable {
      if(!owner||owner->stopping_||!owner->active_.contains(id)){done({{},{"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}}});return;}
      if(error){done({{},std::move(error)});return;}
      owner->afterOwnBanners(source,[owner,id,action,screenshotFirst,outcome,early,released,limits,done=std::move(done)]() mutable {
       if(!owner||owner->stopping_||!owner->active_.contains(id)){done({{},{"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}}});return;}
       owner->source_.setCaptureOutcome(outcome);owner->source_.setRegionScreenshotFirst(screenshotFirst);owner->source_.setCaptureDelay(0);
       owner->preparedOwners_.insert(id);
       owner->source_.prepareAcquisition(action,limits,early,released)(limits,std::move(done));
      });
     });
    };
   }else {
    // A live region is chosen first; its adapter then counts down before the pixels.
    preparedOwners_.insert(op.id);
    source_.setCaptureDelay(delay);
    *prepared=source_.prepareAcquisition(action,limits,early,released);
    source_.setCaptureDelay(0);
   }
  };
  const bool delayedBeforeFreeze=delay>0&&!(source=="region"&&snapshot.regionSelectionMode!="screenshot_first");
  request.acquire=[owner,id,source,delayedBeforeFreeze,prepared,limits,handOver](TextService::Deliver deliver){
   auto start=[owner,id,prepared,limits,handOver,deliver]() mutable {
    if(!owner||owner->stopping_||!owner->active_.contains(*id)){deliver({"cancelled",putgd::strings::resident::failure::capture_cancelled(),{}},{});return;}
    (*prepared)(limits,handOver(std::move(deliver)));
   };
   if(delayedBeforeFreeze||!owner)start();
   else owner->afterOwnBanners(source,std::move(start));
  };
  request.cancelAcquisition=[owner]{if(owner)owner->source_.cancelAcquisition();};
 }else if(source=="clipboard") {
  // Reserved as a clipboard import is: no pending copy replaces the clipboard before it is read.
  auto prepared=std::make_shared<SourceAdapter::PreparedAcquisition>();
  request.prepare=[this,id,prepared](const Operation& op,TextService::Deliver){*id=op.id;clipboardImports_.insert(op.id);*prepared=source_.prepareAcquisition("clipboard");};
  request.acquire=[prepared,limits,handOver](TextService::Deliver deliver){(*prepared)(limits,handOver(std::move(deliver)));};
 }else if(source=="file") {
  const auto path=params["path"].toString();
  request.acquire=[path,limits](TextService::Deliver deliver){
   deliver({},[path,limits](Error& error)->QImage{const auto bytes=readTextImageFile(path,limits,error);return error?QImage{}:decodeTextImage(bytes,limits,error);});
  };
 }else {
  // History: the item's retained local copy, checked against its recorded hash. Nothing is downloaded.
  const auto database=databasePath();const auto historyId=params["historyId"].toString();
  request.acquire=[database,historyId,limits](TextService::Deliver deliver){
   deliver({},[database,historyId,limits](Error& error)->QImage{
    QJsonObject data;{HistoryStore store(database);data=store.detail(historyId,&error);}
    if(error)return {};
    const auto local=data["local"].toObject();
    if(local["status"]!="saved"||!data["mime"].toString().startsWith("image/")){error={"image_unavailable",putgd::strings::resident::operation_service::copy_text_needs_a_local(),{}};return {};}
    const auto bytes=readTextImageFile(local["path"].toString(),limits,error);
    if(error){error={"artifact_missing",putgd::strings::resident::operation_service::couldnt_read_the_local_copy(),{}};return {};}
    if(bytes.size()!=data["bytes"].toInteger()||QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())!=data["sha256"].toString()){error={"artifact_changed",putgd::strings::resident::operation_service::the_local_copy_of_image(),{}};return {};}
    return decodeTextImage(bytes,limits,error);
   });
  };
 }
 text_->recognize(std::move(request),std::move(reply));
}
void OperationService::setOcrModelService(OcrModelService* models) {
 ocrModels_=models;
 if(text_)text_->setOcrModelService(models);
 if(models){
  QPointer<OperationService> owner(this);
  models->setBusy([owner]()->QString{
   if(!owner)return {};
   if(owner->text_&&owner->text_->active())return putgd::strings::resident::operation_service::text_recognition_is_currently_running();
   if(owner->editor_||!owner->checkingId_.isEmpty()||!owner->checkSessions_.isEmpty())return putgd::strings::resident::operation_service::an_image_editor_sensitive_text();
   return {};
  });
  models->setBackground([owner](std::function<void()> work,std::function<void()> done){
   if(!owner){work();done();return;}
   owner->background([work=std::move(work)](Error&){work();return QJsonObject{};},[done=std::move(done)](Error,QJsonObject){done();});
  });
 }
}
void OperationService::textCommand(const QString& command,const QJsonObject& params,JsonReply reply) {
 const auto id=params["id"].toString();
 if(command=="inspect"){QJsonObject result;const auto error=text_->inspect(id,result);reply(error,result);}
 else if(command=="cancel")text_->cancel(id,std::move(reply));
 else reply({"not_implemented",putgd::strings::resident::operation_service::text_recognition_method_is_not(),{}},{});
}
Error OperationService::acceptRecording(Operation& op) {
 if(scroll_&&scroll_->active())return {"scroll_active",putgd::strings::resident::failure::scroll_active(),{}};
 if(!ready_)return notReadyError();
 if(editor_)return {"editor_active",putgd::strings::resident::operation_service::an_image_edit_is_already(),{{"operationId",editingId_}}};
 if(!selectingId_.isEmpty())return {"busy_selecting",putgd::strings::resident::failure::selection_active(),{}};
 auto snapshot=settings_.snapshot();if(active_.size()>=snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads)return {"queue_full",putgd::strings::resident::failure::action_limit(),{}};
 const auto acceptedAction=op.action.isEmpty()?Settings::recordingActionName():op.action;
 const auto route=snapshot.actions.value(acceptedAction);
 const bool upload=route.destination=="upload"&&!route.profileId.isEmpty();
 if(!upload&&!snapshot.archive.keepUploads)return {"output_required",putgd::strings::resident::failure::output_disabled(),{}};
 op.id=uuid();op.action=acceptedAction;op.settings=snapshot;op.settingsRevision=settings_.revision();op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.invocation=upload?++invocation_:invalidateCopyEligibility();op.clipboardRevision=source_.clipboardRevision();
 if(upload) {const auto profile=snapshot.profiles.value(route.profileId);op.destination={profile["provider"].toString(),route.profileId,settings_.revision(),profile["settings"].toObject(),profile["credentials"].toObject()};if(auto bindErr=acceptDestination(op.destination))return bindErr;}
 auto flag=std::make_shared<std::atomic_bool>(false);active_.insert(op.id,flag);if(upload)beginUploadCopies(op,false);
 if(upload){std::lock_guard lock(encryptHooksMutex_);encryptOpen_.insert(op.id);}
#ifdef __GLIBC__
 heapReclamationPending_=true;
#endif
 logging::info(logOperation(),"Operation accepted",{{"operationId",op.id},{"action",op.action},{"output",upload?"upload":"local"},{"provider",op.destination.providerId},{"profileId",op.destination.profileId}});
 return {};
}
void OperationService::recordingCommand(const QString& command,const QJsonObject& params,JsonReply reply) {
 if(command=="prepare"&&scroll_->active()){reply({"scroll_active",putgd::strings::resident::failure::scroll_active(),{{"operationId",scroll_->activeId()}}},{});return;}
 // recording.prepare opens the recording selector; the other commands drive the session it opened.
 if(command=="prepare")emit explicitRequest();
 if(!ready_&&command!="capabilities"&&command!="windows"&&command!="microphones") {reply(notReadyError(),{});return;}
 recording_->command(command,params,std::move(reply));
}
void OperationService::editorCommand(const QString& id,const QString& command,const QJsonObject& params,JsonReply reply) {
 // #1804: Open in editor turns a sensitive text check into an editor with the same ID.
 const auto session=editor_&&editingId_==id?editor_:checkSessions_.value(id);
 if(!session||(session!=editor_&&session->phase()!="editing")){reply({"editor_unavailable",putgd::strings::resident::operation_service::no_open_editor_has_operation(),{}},{});return;}
 QPointer<OperationService> owner(this);
 session->request(command,params,[owner,id,reply](Error error,QJsonObject result){
  if(!owner)return;
  QMetaObject::invokeMethod(owner,[owner,id,reply,error,result]() mutable {
   if(!owner||owner->stopping_)return;
   if(!error)result["operationId"]=id;
   reply(error,result);
  },Qt::QueuedConnection);
 });
}
void OperationService::pump() {
 while(!queue_.isEmpty()&&running_<queue_.head().op.settings.limits.concurrentUploads&&!stopping_) {auto job=queue_.dequeue();++running_;if(!job.op.destination.profileId.isEmpty())emit uploadStarting(job.op);background([this,job=std::move(job)](Error&) mutable {bool persistedFinal=false;auto done=run(std::move(job),&persistedFinal);return QJsonObject{{"operation",done.toJson()},{"alreadySaved",persistedFinal}};},[this](Error,QJsonObject doc) {--running_;auto op=Operation::fromJson(doc["operation"].toObject());finish(op,{},doc["alreadySaved"].toBool());pump();});}
}
bool OperationService::encryptAvailableFor(const QString& action) const {return encryptStateFor(action)["available"].toBool();}
Error OperationService::encryptRefusal(const QString& action,const QString& profileId,const QString& installation) const {
 QJsonObject state;
 if(action==fileManagerAction) {
  // Another installation's menu entry is refused for that first, as uploadFiles refuses it,
  // whatever this resident's destinations would say.
  if(!installation.isEmpty())if(auto error=FileUploads::matchInstallation(installation,installation_))return error;
  if(auto refused=imageHostEncryptRefusal(FileUploads::resolve(settings_.snapshot(),profileId).profileId))return refused;
  // The route upload.files takes: its profileId, else the file manager's destination.
  Operation op;op.action=fileManagerAction;const auto snapshot=settings_.snapshot();auto route=FileUploads::resolve(snapshot,profileId);if(route.error)return {};
  // "Other uploads go to": an encrypted upload goes to the linked destination of one that can't encrypt.
  if(const auto encrypting=encryptingProfile(snapshot,route.profileId);!encrypting.isEmpty())route.profileId=encrypting;
  op.settings=Settings::fromValidated(FileUploads::routedDocument(snapshot,route));const auto profile=snapshot.profiles.value(route.profileId);
  op.destination={profile["provider"].toString(),route.profileId,{},profile["settings"].toObject(),profile["credentials"].toObject()};state=encryptOptions(op);state["profileId"]=route.profileId;
 } else {
  const auto source=action==Settings::repeatActionName()?QStringLiteral("region"):action;
  if(const auto route=settings_.snapshot().actions.value(source);route.destination=="upload")if(auto refused=imageHostEncryptRefusal(route.profileId))return refused;
  state=encryptStateFor(source);
  // #2464: a capture asking to encrypt where its destination can never encrypt (Catbox, Proton Drive, SFTP
  // without a Link address) captures nothing: refused before the selector opens, as a destination rule
  // ("Upload didn't start"), not a failure. Uploading without encryption is the way on.
  if(const auto profileId=state.value("profileId").toString();!profileId.isEmpty()&&!state.value("available").toBool())
   if(const auto reason=encryptUnavailableFor(profileId);!reason.isEmpty())
    return ruleRefusal({"encrypt_unavailable",putgd::strings::resident::operation_service::encrypt_unavailable_refusal(reason),{{"profileId",profileId}}});
 }
 // #2136: a file manager's encrypted upload where encrypting can't work at all is refused before
 // anything is copied, with the provider's reason and the entry that does work.
 if(action==fileManagerAction&&!state.value("available").toBool()&&!state.value("checkRequired").toBool()) {
  const auto reason=state.value("reason").toString();const QJsonObject details{{"profileId",state.value("profileId")}};
  // A menu entry names what works instead of the editor's Encrypt toggle: Upload with put.gd, but
  // only while the destination's Encrypted links is off. When it's on, that entry encrypts too.
  const bool plainWorks=state.value("setting").toString(QStringLiteral("off"))=="off";
  if(state.value("reasonCode")=="encrypt_needs_link")return {"encrypt_needs_link",installation.isEmpty()?reason:plainWorks?
   putgd::strings::resident::operation_service::private_file_manager_upload():
   putgd::strings::resident::operation_service::private_encrypted_destination(),details};
  return {"encrypt_unavailable",installation.isEmpty()?putgd::strings::resident::operation_service::or_without_encryption(reason):
   plainWorks?putgd::strings::resident::operation_service::select_plain_upload_instead(reason):putgd::strings::resident::operation_service::turn_off_encrypted_links(reason),details};
 }
 if(!state["checkRequired"].toBool())return {};
 // #2119: the destination, so a file manager's encrypted upload can open it at its Test.
 return {"encrypt_check_required",putgd::strings::resident::operation_service::or_without_encryption(state["reason"].toString()),{{"profileId",state["profileId"]}}};
}
Error OperationService::imageHostEncryptRefusal(const QString& profileId) const {
 // Image-only council 2026-12-08: a destination that takes only some types can't make encrypted links; its linked
 // destination makes them when it can (encryptingProfile), else the whole request doesn't start.
 const auto snapshot=settings_.snapshot();
 if(profileId.isEmpty()||!snapshot.profiles.contains(profileId)||!FileUploads::takesOnlySomeTypes(snapshot,providers_,profileId)||encryptUnavailableFor(profileId).isEmpty())return {};
 const auto link=encryptingProfile(snapshot,profileId);
 return FileUploads::capabilityRefusal(snapshot,providers_,profileId,FileUploads::Capability::EncryptedLinks,!link.isEmpty()&&link!=profileId);
}
QJsonObject OperationService::encryptedEntryState() const {
 const auto snapshot=settings_.snapshot();
 auto route=FileUploads::resolve(snapshot);
 // Several destinations and no capture default: Upload with put.gd asks for one, and so does this.
 if(route.error)return snapshot.profiles.isEmpty()?QJsonObject{{"shown",false},{"reason","no_destination"}}:QJsonObject{{"shown",true}};
 // "Other uploads go to": encrypted uploads go to the linked destination of one that can't encrypt.
 if(const auto encrypting=encryptingProfile(snapshot,route.profileId);!encrypting.isEmpty())route.profileId=encrypting;
 const auto profile=snapshot.profiles.value(route.profileId);const auto providerId=profile["provider"].toString();
 const auto provider=providers_.find(providerId);
 const Destination destination{providerId,route.profileId,{},profile["settings"].toObject(),profile["credentials"].toObject()};
 const auto unavailable=provider?provider->capabilities(destination).encryptUnavailable:putgd::strings::resident::failure::destination_unavailable();
 QJsonObject out{{"shown",unavailable.isEmpty()},{"provider",providerId},{"profileId",route.profileId}};
 if(!unavailable.isEmpty()){out["reason"]="encrypt_unavailable";out["message"]=unavailable;}
 return out;
}
QStringList OperationService::fileManagerTypes() const {
 const auto snapshot=settings_.snapshot();const auto route=FileUploads::resolve(snapshot);
 if(route.error||!FileUploads::otherUploads(snapshot,providers_,route.profileId).isEmpty())return {};
 const auto profile=snapshot.profiles.value(route.profileId);const auto providerId=profile.value("provider").toString();
 const auto provider=providers_.find(providerId);
 return provider?provider->capabilities({providerId,route.profileId,{},profile.value("settings").toObject(),profile.value("credentials").toObject()}).acceptedTypes:QStringList{};
}
QString OperationService::uploadFilesView(bool encrypt,Error& refusal) {
 refusal={};
 // The file manager's route (Upload with put.gd): without a destination it can take, nothing opens, and with none set
 // up (or no default) Destinations opens, as for Upload with put.gd (Sol L5).
 if(const auto route=FileUploads::resolve(settings_.snapshot());route.error){refusal=route.error;if(refusal.code=="destination_required")emit destinationRequired();return {};}
 if(!encrypt)return QStringLiteral("uploadFiles");
 refusal=encryptRefusal(QString::fromLatin1(fileManagerAction));
 if(refusal.code=="encrypt_check_required"&&!refusal.details.value("profileId").toString().isEmpty())return "encryptedLinks:"+refusal.details.value("profileId").toString();
 return refusal?QString{}:QStringLiteral("uploadFiles:encrypted");
}
QJsonObject OperationService::encryptedRegionEntry() const {
 const auto encrypt=encryptStateFor("region");const bool check=encrypt["checkRequired"].toBool();
 QJsonObject out{{"shown",encrypt["available"].toBool()||(check&&encrypt["setting"].toString("off")!="off")},{"checkRequired",check},{"profileId",encrypt["profileId"].toString()},{"available",encrypt["available"].toBool()}};
 const auto route=settings_.snapshot().actions.value("region");
 auto reason=encrypt["reason"].toString();
 if(reason.isEmpty()&&!encrypt["available"].toBool()&&(route.destination!="upload"||route.profileId.isEmpty()))reason=putgd::strings::resident::operation_service::encrypted_links_need_an_upload();
 if(!reason.isEmpty()){
  out["reason"]=reason;
  const QString code=route.destination!="upload"||route.profileId.isEmpty()?QStringLiteral("no_destination"):check?QStringLiteral("encrypt_check_required"):encrypt["reasonCode"]=="encrypt_needs_link"?QStringLiteral("encrypt_needs_link"):QStringLiteral("encrypt_unavailable");
  out["reasonCode"]=code;
 }
 return out;
}
QString OperationService::encryptUnavailableFor(const QString& profileId) const {
 const auto snapshot=settings_.snapshot();if(!snapshot.profiles.contains(profileId))return {};
 const auto profile=snapshot.profiles.value(profileId);const auto providerId=profile["provider"].toString();
 const auto provider=providers_.find(providerId);
 const Destination destination{providerId,profileId,{},profile["settings"].toObject(),profile["credentials"].toObject()};
 return provider?provider->capabilities(destination).encryptUnavailable:putgd::strings::resident::failure::destination_unavailable();
}
QString OperationService::encryptingProfile(const Settings& settings,const QString& profileId) const {
 return FileUploads::followFor(settings,providers_,profileId,[&](const QString& id){
  const auto profile=settings.profiles.value(id);const auto providerId=profile.value("provider").toString();
  const auto provider=providers_.find(providerId);
  return provider&&provider->capabilities({providerId,id,{},profile.value("settings").toObject(),profile.value("credentials").toObject()}).encryptUnavailable.isEmpty();
 });
}
Error OperationService::recordingUploadCheck(const Operation& op,const QString& profileId,const QString& name,qint64 bytes,bool encrypt) const {
 // An encrypted clip that follows its image-only destination's link keeps that destination's passphrase rule
 // (passphraseCarried): a link that would encrypt with a key only refuses it (Sr Manager, security).
 if(encrypt&&!profileId.isEmpty()&&profileId!=op.destination.profileId&&profileId==encryptingProfile(op.settings,op.destination.profileId))
  if(auto weaker=passphraseCarried(op.settings,op.destination.profileId,profileId,false))return weaker;

  const auto refusal=uploadRefusal(op,settings_.snapshot(),profileId,{{name,bytes}},encrypt);
  // Sol A17: a clip its image-only destination refuses for its format and its link refuses too (can't take the upload
  // at all, or too large once exported): the council's body and recovery, refusedBy the link.
  const auto own=op.destination.profileId;const auto link=FileUploads::otherUploads(op.settings,providers_,own);
  if(!link.isEmpty()&&(profileId.isEmpty()||profileId==link)&&FileUploads::refusesType(op.settings,providers_,own,name)){
   const auto policy=uploadPolicy(op,encrypt);Error problem;
   if(profileId.isEmpty())FileUploads::follow(op.settings,providers_,policy,own,{name,bytes},false,&problem);else problem=refusal;
   if(problem)return FileUploads::linkRefusal(op.settings,providers_,policy,own,link,{name,bytes},problem);
  }
  return profileId.isEmpty()?FileUploads::withOtherUploadsFix(refusal,op.settings,providers_,op.destination.profileId):refusal;
}
Error OperationService::passphraseCarried(const Settings& settings,const QString& from,const QString& to,bool requestPassphrase) const {
 if(requestPassphrase||from.isEmpty()||to.isEmpty()||from==to)return {};
 const auto mode=[&](const QString& id){return settings.profiles.value(id).value("encrypt").toObject().value("mode").toString(QStringLiteral("off"));};
 if(mode(from)!="passphrase"||mode(to)=="passphrase")return {};
 const auto own=FileUploads::label(settings,from).left(120),link=FileUploads::label(settings,to).left(120);
 return {"encrypt_passphrase_required",putgd::strings::resident::operation_service::own_encrypts_with_a_passphrase(own, link),{{"profileId",from},{"otherUploads",to}}};
}
QString OperationService::privateProfile(const Settings& settings,const QString& profileId,const QString& publicationMode,Error& refusal) const {
 refusal={};
 const auto privateUploads=[&](const QString& id,bool& isPrivate){
  const auto profile=settings.profiles.value(id);const auto providerId=profile.value("provider").toString();const auto provider=providers_.find(providerId);
  if(!provider){isPrivate=false;return true;}
  const Destination destination{providerId,id,{},profile.value("settings").toObject(),profile.value("credentials").toObject()};
  isPrivate=(publicationMode=="default"?provider->defaultPublicationMode(destination):publicationMode)=="private";
  return provider->capabilities(destination).privateUploads;
 };
 bool isPrivate=false;
 if(profileId.isEmpty()||!FileUploads::takesOnlySomeTypes(settings,providers_,profileId)||privateUploads(profileId,isPrivate)||!isPrivate)return profileId;
 const auto link=FileUploads::otherUploads(settings,providers_,profileId);bool linkPrivate=false;
 if(!link.isEmpty()&&privateUploads(link,linkPrivate))return link;
 // Its existing explanation, naming the destination: Other uploads can't help a Sharing choice, so no "Choose what happens".
 const auto own=FileUploads::label(settings,profileId).left(120);
 const auto cause=link.isEmpty()?putgd::strings::resident::operation_service::own_doesnt_support_uploads(own):putgd::strings::resident::operation_service::neither_own_nor_left_supports(own, FileUploads::label(settings,link).left(120));
 refusal=ruleRefusal({"unsupported_capability",putgd::strings::resident::operation_service::change_sharing(cause),{{"profileId",profileId},{"otherUploads",link.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(link)},{"refusedBy",link.isEmpty()?profileId:link},{"cause",cause}}});
 return profileId;
}
void OperationService::routed(Operation& op,const Settings& settings,const QString& from,const QString& because,const QString& reason){
 op.request["reason"]=reason;
 op.request["label"]=FileUploads::label(settings,op.destination.profileId).left(120);
 const auto note=FileUploads::destinationChangedNote(settings,op.destination.profileId,from,because);
 op.note=op.note.isEmpty()?note:op.note+" "+note;
 op.request["routedFrom"]=QJsonObject{{"profileId",from},{"label",FileUploads::label(settings,from).left(120)}};
 op.request["because"]=because;
}
void OperationService::announceRefusal(const QString& installation,const Error& error){
 if(!installation.isEmpty()&&isRuleRefusal(error))emit ruleRefused(error);
}
void OperationService::recordRefusal(const Settings& snapshot,const QString& revision,const FileUploads::Route& route,const Destination& destination,const Error& error,int count,std::function<void(const QString&)> recorded){
 Operation op;op.id=uuid();op.action=fileManagerAction;op.settingsRevision=revision;op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
 op.settings=route.profileId.isEmpty()?snapshot:Settings::fromValidated(FileUploads::routedDocument(snapshot,route));
 op.invocation=++invocation_;op.clipboardRevision=source_.clipboardRevision();op.destination=destination;
 op.error=error;op.error.details["selected"]=QJsonObject{{"count",count}};
 // The bounded per-file list stays in the reply; History keeps the cause, not every path.
 op.error.details.remove("files");
 op.advance(OperationState::Acquiring);op.phase="failed";op.advance(OperationState::Failed);op.copyStatus="no_result";
 background([database=databasePath(),op](Error& e){HistoryStore store(database);e=store.saveOperation(op);return QJsonObject{};},[this,id=op.id,recorded=std::move(recorded)](Error e,QJsonObject){
  if(e){logging::warning(logHistory(),"Cannot record a refused file selection",{{"operationId",id},{"error",logging::errorFields(e)}});recorded({});return;}
  emit changed(id);emit observationsChanged();recorded(id);
 });
}
QJsonObject OperationService::encryptStateFor(const QString& action) const {
 Operation op;op.action=action;op.settings=settings_.snapshot();
 const auto route=op.settings.actions.value(action);
 if(route.destination!="upload"||route.profileId.isEmpty())return {{"available",false}};
 // "Other uploads go to": a destination that can't encrypt sends encrypted uploads to its linked one,
 // with the route's sharing, and that one's Encrypted links check decides.
 auto profileId=encryptingProfile(op.settings,route.profileId);if(profileId.isEmpty())profileId=route.profileId;
 const auto profile=op.settings.profiles.value(profileId);
 op.destination={profile["provider"].toString(),profileId,{},profile["settings"].toObject(),profile["credentials"].toObject()};
 auto out=encryptOptions(op);out["profileId"]=profileId;
 // The route's own destination, when it sent this to its linked one.
 if(profileId!=route.profileId)out["linkedFrom"]=route.profileId;
 return out;
}
bool OperationService::encryptWanted(const Operation& op) const {
 if(op.action==diagnosticsAction)return false;
 if(op.encrypt.contains("requested"))return op.encrypt.value("requested").toBool();
 return op.settings.profiles.value(op.destination.profileId).value("encrypt").toObject().value("mode").toString(QStringLiteral("off"))!="off";
}
QJsonObject OperationService::encryptOptions(const Operation& op) const {
 const auto route=routeOf(op);
 const auto setting=op.settings.profiles.value(op.destination.profileId).value("encrypt").toObject().value("mode").toString(QStringLiteral("off"));
 QJsonObject out{{"setting",setting},{"passphrase",setting=="passphrase"},{"available",false}};
 bool on=op.encrypt.contains("requested")?op.encrypt.value("requested").toBool():setting!="off";
 {std::lock_guard lock(encryptHooksMutex_);if(const auto choice=encryptChoices_.constFind(op.id);choice!=encryptChoices_.cend())on=*choice;
  if(route.destination!="upload"||op.destination.profileId.isEmpty()){out["on"]=false;out["reason"]=putgd::strings::resident::operation_service::encrypted_links_need_an_upload();return out;}
  const auto provider=providers_.find(op.destination.providerId);
  const auto unavailable=provider?provider->capabilities(op.destination).encryptUnavailable:putgd::strings::resident::failure::destination_unavailable();
  const auto check=encryptCheck_?encryptCheck_(op.destination.profileId,op.settings.profiles.value(op.destination.profileId)):QJsonObject{{"state","untested"}};
  auto mode=route.publicationMode;if(mode=="default"&&provider)mode=provider->defaultPublicationMode(op.destination);
  if(!unavailable.isEmpty())out["reason"]=unavailable;
  else if(mode=="private"){out["reason"]=encryptNeedsLink();out["reasonCode"]=QStringLiteral("encrypt_needs_link");}
  else if(check.value("state")!="passed"){out["reason"]=encryptCheckMessage(check,op.settings.profiles.value(op.destination.profileId));out["checkRequired"]=true;}
  else out["available"]=true;}
 out["on"]=on;return out;
}
QJsonObject OperationService::encryptToggle(const Operation& op) const {
 if(routeOf(op).destination!="upload"||op.destination.profileId.isEmpty())return {};
 const auto options=encryptOptions(op);
 QJsonObject start{{"available",options["available"]},{"on",options["on"]}};if(options.contains("reason"))start["reason"]=options["reason"];
 // #2145: a destination that can never encrypt shows no toggle; a private upload or a missing
 // check is a setting to change, so the toggle stays and a click says what. A choice still on
 // there (an SFTP Link address cleared with Encrypted links on) keeps it, so Off stays reachable.
 const auto provider=providers_.find(op.destination.providerId);
 if(!options["on"].toBool()&&(!provider||!provider->capabilities(op.destination).encryptUnavailable.isEmpty()))start["shown"]=false;
 return start;
}
void OperationService::setEncrypt(const QString& id,bool enabled,JsonReply reply) {
 const auto found=active_.constFind(id);
 if(found==active_.cend()){reply({"operation_not_found",putgd::strings::resident::operation_service::that_operation_has_finished_there(),{}},{});return;}
 {std::lock_guard lock(encryptHooksMutex_);if(!encryptOpen_.contains(id)){reply({"encrypt_too_late",putgd::strings::resident::operation_service::upload_has_already_started_so(),{{"operationId",id}}},{});return;}}
 // A change counts only while the window that shows the toggle is open and editing: a sensitive
 // text check's editor not yet opened, a recording not yet in review and an edit already
 // submitted all show (or showed) another state.
 if(checkSessions_.contains(id)&&checkSessions_.value(id)->phase()!="editing"){reply({"encrypt_unavailable",putgd::strings::resident::operation_service::encrypt_can_change_once_the(),{{"operationId",id}}},{});return;}
 if(recording_&&recording_->active()&&recording_->activeId()==id&&!recording_->reviewing()&&!recording_->exporting()){reply({"recording_state",putgd::strings::resident::operation_service::encrypt_during_review(),{{"operationId",id}}},{});return;}
 const bool editorOpen=editor_&&editingId_==id&&editor_->phase()=="editing";
 const bool checkOpen=checkSessions_.contains(id)&&checkSessions_.value(id)->phase()=="editing";
 const bool reviewOpen=recording_&&recording_->active()&&recording_->activeId()==id;
 if(!editorOpen&&!checkOpen&&!reviewOpen){reply({"encrypt_too_late",putgd::strings::resident::operation_service::upload_has_already_started_so(),{{"operationId",id}}},{});return;}
 // The open editor's own toggle, as a click sets it: its change comes back through recordEncrypt.
 if(editorOpen||checkOpen){editorCommand(id,"encrypt",{{"on",enabled}},[reply,id,enabled](Error e,QJsonObject state){if(e){reply(e,{});return;}reply({},{{"operationId",id},{"encrypt",enabled},{"editor",state}});});return;}
 // The recording review's own toggle, likewise; its change comes back as the review's encrypt event.
 // While an export runs nothing changes; before review the choice is kept and the window starts from it.
 if(recording_&&recording_->active()&&recording_->activeId()==id) {
  if(recording_->exporting()){reply({"recording_state",putgd::strings::resident::operation_service::encrypt_cant_change_an_runs(),{{"operationId",id}}},{});return;}
  if(recording_->reviewing()){recordingCommand("review",{{"id",id},{"action","encrypt"},{"on",enabled}},[reply,id,enabled](Error e,QJsonObject state){if(e){reply(e,{});return;}reply({},{{"operationId",id},{"encrypt",enabled},{"review",state}});});return;}
 }
 recordEncrypt(id,enabled);
 reply({},{{"operationId",id},{"encrypt",enabled}});
}
void OperationService::recordEncrypt(const QString& id,bool enabled) {
 if(!active_.contains(id))return;
 {std::lock_guard lock(encryptHooksMutex_);if(!encryptOpen_.contains(id))return;encryptChoices_.insert(id,enabled);}
 logging::info(logOperation(),"Encrypt choice set",{{"operationId",id},{"enabled",enabled}});
}
// The shared destination check (Catbox, Litterbox): one rule for the review, the editor,
// upload.files and the artifact store, so a file a destination can't take is said, with
// the saved destinations that would take it, before anything is sent.
FileUploads::Policy OperationService::uploadPolicy(const Operation& op,bool encrypt) const {
 FileUploads::Policy policy{routeOf(op).publicationMode,encrypt,[this](const QString& profileId,const QJsonObject& profile){
  std::function<QJsonObject(const QString&,const QJsonObject&)> check;
  {std::lock_guard lock(encryptHooksMutex_);check=encryptCheck_;}
  return check&&check(profileId,profile).value("state").toString()=="passed";
 }};
 policy.encryptInlineBytes=encryptInlineLimit_;
 return policy;
}
namespace {
// Why a saved destination can't take this upload at all, whatever the file.
Error unusableDestination(const Settings& settings,const ProviderRegistry& providers,const FileUploads::Policy& policy,const QString& profileId){
 return FileUploads::unusable(settings,providers,policy,profileId);
}
}
Error OperationService::uploadRefusal(const Operation& op,const Settings&,const QString& profileId,const QList<FileUploads::File>& files,bool encrypt,bool upTo) const {
 const auto route=routeOf(op);
 if(route.destination!="upload"||op.destination.profileId.isEmpty()){
  if(!profileId.isEmpty())return {"destination_unavailable",putgd::strings::resident::operation_service::capture_isnt_set_to_upload(),{{"profileId",profileId}}};
  return {};
 }
 const auto policy=uploadPolicy(op,encrypt);
 // Another destination is judged as the operation's own settings describe it, the ones its review
 // or editor offered: a profile changed in Settings meanwhile can't send it somewhere else unseen.
 if(!profileId.isEmpty()&&profileId!=op.destination.profileId){
  const auto& offered=op.settings;
  if(!offered.profiles.contains(profileId))return {"profile_not_found",putgd::strings::resident::failure::unknown_destination(),{{"profileId",profileId}}};
  if(!FileUploads::candidate(offered,providers_,policy,profileId))return unusableDestination(offered,providers_,policy,profileId);
  const auto fit=FileUploads::fit(offered,providers_,profileId,policy,files);
  return FileUploads::withAlternatives(fit.problem,fit.alternatives);
 }
 // The operation's own destination, as it was accepted.
 const auto provider=providers_.find(op.destination.providerId);
 if(!provider)return {};
 const auto caps=provider->capabilities(op.destination);
 const auto label=FileUploads::label(op.settings,op.destination.profileId);
 Error problem;
 for(const auto& file:files)if(auto e=FileUploads::fileProblem(caps,file,label,policy,upTo)){problem=e;break;}
 if(!problem)return {};
 return FileUploads::withAlternatives(problem,FileUploads::eligibleDestinations(op.settings,providers_,policy,files,op.destination.profileId,QList<bool>(files.size(),upTo)));
}
Error OperationService::moveDestination(Operation& op,const QString& profileId,bool encrypt) const {
 const auto route=routeOf(op);
 if(route.destination!="upload"||op.destination.profileId.isEmpty())return {"destination_unavailable",putgd::strings::resident::operation_service::capture_isnt_set_to_upload(),{{"profileId",profileId}}};
 // The destination as the operation's own settings describe it: what the review or editor offered.
 const auto& current=op.settings;
 if(!current.profiles.contains(profileId))return {"profile_not_found",putgd::strings::resident::failure::unknown_destination(),{{"profileId",profileId}}};
 const auto policy=uploadPolicy(op,encrypt);
 if(!FileUploads::candidate(current,providers_,policy,profileId))return unusableDestination(current,providers_,policy,profileId);
 const auto profile=current.profiles.value(profileId);
 Destination destination{profile.value("provider").toString(),profileId,op.destination.profileRevision,profile.value("settings").toObject(),profile.value("credentials").toObject()};
 if(auto e=acceptDestination(destination))return e;
 // The operation's own settings route its action there, with the same sharing. A file-manager
 // upload's route is its own captureDefaults (routeOf).
 auto document=op.settings.document;
 if(op.action==fileManagerAction){auto defaults=document.value("captureDefaults").toObject();defaults["destination"]="upload";defaults["profileId"]=profileId;defaults["publicationMode"]=route.publicationMode;document["captureDefaults"]=defaults;}
 else {
  auto actions=document.value("actions").toObject();
  const auto routed=[&](const QString& name){auto action=actions.value(name).toObject();action["destination"]="upload";action["profileId"]=profileId;action["publicationMode"]=route.publicationMode;actions[name]=action;};
  routed(op.action);
  // #2183: Capture scrolling region & edit follows the edit route.
  if(op.action==Settings::scrollEditActionName())routed(QStringLiteral("edit"));
  document["actions"]=actions;
 }
 auto moved=op;moved.settings=Settings::fromValidated(document);moved.destination=destination;
 const auto now=routeOf(moved);
 if(now.destination!="upload"||now.profileId!=profileId)return {"destination_unavailable",putgd::strings::resident::operation_service::captures_route_cant_change_so(),{{"profileId",profileId}}};
 op.settings=std::move(moved.settings);op.destination=destination;
 return {};
}
Error OperationService::rebindDestination(Operation& op,const QString& profileId) {
 if(profileId.isEmpty()||profileId==op.destination.profileId)return {};
 // The Encrypt choice the window shows stays this upload's, whichever destination's setting it started from.
 const bool encrypt=op.encrypt.contains("requested")?op.encrypt.value("requested").toBool():encryptOptions(op).value("on").toBool();
 const auto from=op.destination.profileId;
 // Sol A27 (security): an encrypted upload moved to where its destination sends encrypted uploads keeps that
 // destination's passphrase rule; a destination that would encrypt with a key only refuses it.
 if(encrypt&&profileId==encryptingProfile(op.settings,from))
  if(auto weaker=passphraseCarried(op.settings,from,profileId,op.encrypt.value("passphraseFrom").toString()=="request"))return weaker;
 if(auto e=moveDestination(op,profileId,encrypt))return e;
 if(!op.encrypt.contains("requested"))op.encrypt["requested"]=encrypt;
 // A warm-up for the old destination is let go; enqueue() warms the new one.
 anticipated_.remove(op.id);
 logging::info(logOperation(),"Operation destination changed",{{"operationId",op.id},{"action",op.action},{"from",from},{"profileId",profileId},{"provider",op.destination.providerId}});
 return {};
}
Error OperationService::retryRefusal(const Operation& op) const {
 // An outcome that isn't known may already have landed: such a Retry always starts and reconciles it first; whatever it
 // then sends meets the rules item by item before it goes (run()).
 for(const auto& item:op.items){
  if(item.uploadStatus=="unknown"||item.uploadStatus=="uploading")return {};
  if(QStringList{"unknown","uploading"}.contains(item.encrypt.value("data").toObject().value("uploadStatus").toString()))return {};
  // A share whose outcome isn't known is settled by Retry too.
  if(item.shareStatus=="unknown")return {};
 }
 const auto provider=providers_.find(op.destination.providerId);
 if(!provider||routeOf(op).destination!="upload")return {};
 const auto caps=provider->capabilities(op.destination);
 const auto label=FileUploads::label(op.settings,op.destination.profileId);
 const bool encrypt=encryptWanted(op);const auto policy=uploadPolicy(op,encrypt);
 QList<FileUploads::File> files;Error first;QString firstName,firstItem;
 for(const auto& item:op.items){
  if(terminalUpload(item.uploadStatus))continue;
  // An outcome that isn't known may already have landed: Retry reconciles it first, and nothing a rule says may stop that.
  if(item.uploadStatus=="unknown"||item.uploadStatus=="uploading")continue;
  Error problem;QString name=item.artifact.name;qint64 bytes=item.artifact.bytes;
  if(item.isPage()){
   // An album page that was built goes out as its .html file; one that wasn't is built (and checked) again.
   const auto file=item.page.value("file").toObject();if(file.isEmpty())continue;
   name=file.value("name").toString(QStringLiteral("page.html"));bytes=qint64(file.value("bytes").toDouble());
   problem=caps.fileProblem(name,bytes,label);
  } else if(!item.encrypt.isEmpty()){
   // Already encrypted: what encrypting wrote, by its exact size; a part already uploaded isn't sent again.
   const auto data=item.encrypt.value("data").toObject();
   problem=FileUploads::encryptedFileProblem(caps,data.isEmpty()?FileUploads::EncryptedPart::Page:FileUploads::EncryptedPart::SplitPage,qint64(item.encrypt.value("page").toObject().value("bytes").toDouble()),label);
   // A data file already uploaded, or whose outcome isn't known (reconciled first), isn't judged again.
   const bool dataToSend=!data.isEmpty()&&!QStringList{"uploaded","unknown","uploading"}.contains(data.value("uploadStatus").toString());
   if(!problem&&dataToSend)problem=FileUploads::encryptedFileProblem(caps,FileUploads::EncryptedPart::Data,qint64(data.value("artifact").toObject().value("bytes").toDouble()),label);
   // An encrypted page over the inline limit needs its data file served beside it.
   if(!problem&&dataToSend&&!FileUploads::servesSplit(caps))problem={"encrypt_split_unavailable",putgd::strings::resident::operation_service::files_over_64_mb_are(),{}};
  } else {
   // The name it goes out under, as the first attempt chose it.
   if(!item.candidate.isEmpty()&&!encrypt)name=item.candidate;
   problem=FileUploads::fileProblem(caps,{name,bytes},label,policy);
  }
  files.append({name,bytes});
  if(problem&&!first){first=problem;firstName=item.artifact.name;firstItem=item.artifact.id;}
 }
 if(!first)return {};
 first.message=putgd::strings::resident::operation_service::retry_didnt_start_left_message(firstName.left(200), first.message);
 first.details.insert("itemId",firstItem);
 // An album goes only where pages can be shown, which Edit album chooses: no other destination is named for one.
 if(op.action==pageAction)return first;
 // The destinations saved now: a new upload is how the file goes to one of them.
 return FileUploads::withAlternatives(first,FileUploads::eligibleDestinations(settings_.snapshot(),providers_,policy,files,op.destination.profileId));
}
QJsonObject OperationService::uploadChoices(const Operation& op) const {
 const auto route=routeOf(op);
 if(route.destination!="upload"||op.destination.profileId.isEmpty())return {};
 const auto provider=providers_.find(op.destination.providerId);
 if(!provider)return {};
 QJsonObject out{{"profileId",op.destination.profileId},{"label",FileUploads::label(op.settings,op.destination.profileId).left(120)},{"fileRules",destinationrules::toJson(provider->capabilities(op.destination))}};
 // Offered from the operation's own settings, the same ones a choice is bound with (rebindDestination).
 const auto& current=op.settings;
 const auto plain=uploadPolicy(op,false),encrypted=uploadPolicy(op,true);
 QJsonArray alternatives;
 for(const auto& candidate:FileUploads::eligibleDestinations(current,providers_,plain,{},op.destination.profileId)){
  // The linked destination is always offered, whatever the cap (CodeRabbit): the review follows it.
  if(alternatives.size()>=20&&candidate.profileId!=FileUploads::otherUploads(current,providers_,op.destination.profileId))continue;
  auto described=FileUploads::describe(current,providers_,candidate,route.publicationMode);
  described["encrypt"]=FileUploads::candidate(current,providers_,encrypted,candidate.profileId).has_value();
  alternatives.append(described);
 }
 out["alternatives"]=alternatives;
 // "Other uploads go to": what this destination refuses for its type goes there without a choice.
 if(const auto link=FileUploads::otherUploads(current,providers_,op.destination.profileId);!link.isEmpty())out["otherUploads"]=link;
 // #2405: what an encrypted upload's page and data file measure, so the review and the editor can check them too.
 out["encryptedForms"]=destinationrules::toJson(encrypt::encryptedForms(encryptInlineLimit_));
 return out;
}
void OperationService::recordDestination(const QString& id,const QString& profileId) {
 if(!active_.contains(id)||(editingId_!=id&&!checkSessions_.contains(id)))return;
 if(profileId.isEmpty())destinationChoices_.remove(id);else destinationChoices_.insert(id,profileId.left(128));
 logging::info(logOperation(),"Destination choice set",{{"operationId",id},{"profileId",profileId}});
}
// Encrypted links (#2079). An upload is encrypted when it asked to be (op.encrypt.requested), else when its
// destination's Encrypted links setting is on. An encrypted item uploads an encrypted page under a random name
// in place of its file; the file itself stays the item's artifact for previews and local copies.
bool OperationService::encryptItems(Operation& op,const ProviderCapabilities& capabilities,const QString& publicationMode,const QString& requestPassphrase,const std::shared_ptr<std::atomic_bool>& cancelled,const std::function<bool(const OperationItem&)>& saveItem) {
 const auto profile=op.settings.profiles.value(op.destination.profileId);
 const auto setting=profile.value("encrypt").toObject().value("mode").toString(QStringLiteral("off"));
 if(!encryptWanted(op))return true;
 QJsonObject check;QString passphrase=requestPassphrase;
 {std::lock_guard lock(encryptHooksMutex_);if(encryptCheck_)check=encryptCheck_(op.destination.profileId,profile);if(passphrase.isEmpty()&&setting=="passphrase"&&encryptPassphrase_)passphrase=encryptPassphrase_(op.destination.profileId,profile);}
 for(auto& item:op.items) {
  // A file a Retry sends again (stored, failed or cancelled) and never encrypted is encrypted now.
  if(!item.encrypt.isEmpty()||terminalUpload(item.uploadStatus)||item.uploadStatus=="unknown"||item.uploadStatus=="uploading"||!item.receipt.directUrl.isEmpty())continue;
  // #2179: a page is encrypted while it is built (buildPage), never here.
  if(item.isPage())continue;
  if(cancelled->load())return true;
  // Encrypting asked for and impossible here: the file doesn't go out unencrypted.
  Error refusal;
  if(!capabilities.encryptUnavailable.isEmpty())refusal={"encrypt_unavailable",putgd::strings::resident::operation_service::turn_off_encrypt_to_upload(capabilities.encryptUnavailable),{}};
  // An encrypted file opens only from its link, and a private upload gets none.
  else if(publicationMode=="private")refusal={"encrypt_needs_link",encryptNeedsLink(),{}};
  else if(check.value("state")!="passed")refusal={"encrypt_check_required",putgd::strings::resident::operation_service::or_turn_off_encrypt(encryptCheckMessage(check,profile)),{}};
  else if(op.encrypt.value("passphraseFrom")=="request"&&requestPassphrase.isEmpty())refusal={"encrypt_passphrase_missing",putgd::strings::resident::operation_service::uploads_passphrase_came_with_the(),{}};
  else if(setting=="passphrase"&&passphrase.isEmpty())refusal={"encrypt_passphrase_locked",putgd::strings::resident::operation_service::passphrase_locked(),{}};
  // The format's limits: a file encrypting can't take fails before anything is sent. It is never
  // uploaded unencrypted; the user turns off Encrypt and uploads again for an ordinary link.
  const bool split=item.artifact.bytes>encryptInlineLimit_;
  if(!refusal&&item.artifact.bytes>encryptTotalLimit_)refusal={"encrypt_too_large",putgd::strings::resident::operation_service::file_is_too_large_to(),{}};
  else if(!refusal&&split&&(!capabilities.encryptSplit||capabilities.serverNamesObjects))refusal={"encrypt_split_unavailable",putgd::strings::resident::operation_service::files_over_64_mb_are(),{}};
  if(refusal) {item.uploadStatus="failed";item.phase="failed";item.error=refusal;logging::info(logOperation(),"Upload not encrypted, so not sent",{{"operationId",op.id},{"itemId",item.artifact.id},{"code",refusal.code},{"bytes",double(item.artifact.bytes)}});if(!saveItem(item))return false;continue;}
  item.phase="encrypting";observe(op.publicJson());
  // The page and its data file share one random stem, as the design shows (k3Xq….html, k3Xq….bin).
  const auto pageName=EncryptJob::randomName("html"),binName=split?pageName.chopped(5)+".bin":QString();
  const EncryptJob encrypter(encryptHelper_);
  auto result=encrypter.run(item.artifact,QFileInfo(item.artifact.path).absolutePath(),split?"split":"inline",pageName,binName,passphrase,cancelled);
  if(result.error) {
   if(result.error.code=="cancelled"){item.uploadStatus="cancelled";item.phase="cancelled";item.error=recoveryError("cancelled", putgd::strings::resident::operation_service::upload_cancelled_before_it_started(), strings::resident::recovery::retry(), {});}
   else {item.uploadStatus="failed";item.phase="failed";item.error=result.error;}
   logging::warning(logOperation(),"Encryption failed",{{"operationId",op.id},{"itemId",item.artifact.id},{"error",logging::errorFields(result.error)}});
   if(!saveItem(item))return false;continue;
  }
  // #2405: what encrypting wrote is what goes out, so it meets the destination's file rules by its exact
  // size before anything is sent. The check before encrypting already allowed for the largest page, so
  // this refuses only an encryption that check didn't see (a Retry that encrypts now).
  {
   const auto label=FileUploads::label(op.settings,op.destination.profileId);
   auto problem=FileUploads::encryptedFileProblem(capabilities,split?FileUploads::EncryptedPart::SplitPage:FileUploads::EncryptedPart::Page,result.page.bytes,label);
   if(!problem&&split)problem=FileUploads::encryptedFileProblem(capabilities,FileUploads::EncryptedPart::Data,result.data.bytes,label);
   if(problem){
    // Removed only while each path still holds what encrypting wrote (its size and SHA-256), never a file put there since.
    const auto removeWritten=[](const Artifact& written){
     QFile file(written.path);if(written.path.isEmpty()||!file.open(QIODevice::ReadOnly)||file.size()!=written.bytes)return;
     const auto sha=helperfiles::digest(file,file.size());file.close();
     if(!sha.isEmpty()&&sha==written.sha256)QFile::remove(written.path);
    };
    removeWritten(result.page);if(split)removeWritten(result.data);
    problem=FileUploads::withAlternatives(problem,FileUploads::eligibleDestinations(op.settings,providers_,uploadPolicy(op,true),{{item.artifact.name,item.artifact.bytes}},op.destination.profileId));
    item.uploadStatus="failed";item.phase="failed";item.error=problem;
    logging::info(logOperation(),"Encrypted upload over the destination's file rules, so not sent",{{"operationId",op.id},{"itemId",item.artifact.id},{"code",problem.code},{"pageBytes",double(result.page.bytes)},{"dataBytes",double(result.data.bytes)}});
    if(!saveItem(item))return false;continue;
   }
  }
  QJsonObject encrypt{{"status","encrypted"},{"form",split?"split":"inline"},{"key",result.key},{"passphrase",!passphrase.isEmpty()},{"page",result.page.toJson()}};
  if(split)encrypt["data"]=QJsonObject{{"artifact",result.data.toJson()},{"candidate",binName},{"uploadStatus","stored"},{"publicationId",uuid()}};
  item.encrypt=encrypt;item.candidate=pageName;item.phase="stored";
  logging::info(logOperation(),"Upload encrypted",{{"operationId",op.id},{"itemId",item.artifact.id},{"form",split?"split":"inline"},{"passphrase",!passphrase.isEmpty()},{"pageBytes",double(result.page.bytes)}});
  if(!saveItem(item))return false;
 }
 return true;
}
// Share as one page (#2179).
namespace {
encrypt::PageManifest pageManifest(const QJsonObject& manifest) {
 encrypt::PageManifest out;out.title=manifest.value("title").toString();
 for(const auto& value:manifest.value("items").toArray()){const auto item=value.toObject();out.items.append({item.value("name").toString(),item.value("type").toString(),qint64(item.value("size").toDouble()),item.value("caption").toString()});}
 return out;
}
}
// The page format's own encoding and size (src/encrypt/PageBundle.h), from the manifest as an operation records it.
QByteArray OperationService::pageManifestBytes(const QJsonObject& manifest) {return encrypt::encodePageManifest(pageManifest(manifest));}
qint64 OperationService::pageBundleBytes(const QJsonObject& manifest) {
 QList<qint64> sizes;for(const auto& item:manifest.value("items").toArray())sizes.append(qint64(item.toObject().value("size").toDouble()));
 return encrypt::pageBundleBytes(pageManifestBytes(manifest).size(),sizes);
}
Error OperationService::checkPageManifest(const QJsonObject& manifest) {return encrypt::checkPageManifest(pageManifest(manifest));}
void OperationService::pinSources(const QStringList& ids) {std::lock_guard lock(pinsMutex_);for(const auto& id:ids)if(!id.isEmpty())++pins_[id];}
void OperationService::unpinSources(const QStringList& ids) {std::lock_guard lock(pinsMutex_);for(const auto& id:ids){auto it=pins_.find(id);if(it==pins_.end())continue;if(--*it<=0)pins_.erase(it);}}
void OperationService::releasePagePins(const QString& id) {if(const auto pins=pagePins_.take(id);!pins.isEmpty())unpinSources(pins);}
void OperationService::afterAutomaticCleanup(std::function<void()> next) {
 if(cleanupInProgress_&&automaticCleanup_){cleanupStop_->store(true);afterCleanup_.append(std::move(next));return;}
 next();
}
QString OperationService::defaultProfileId() const {
 const auto snapshot=settings_.snapshot();const auto route=FileUploads::resolve(snapshot);if(route.error)return {};
 // "Other uploads go to": an album goes to the linked destination of one that can't show albums (council 2026-12-08).
 const auto shows=FileUploads::followFor(snapshot,providers_,route.profileId,[&](const QString& id){
  const auto profile=snapshot.profiles.value(id);const auto providerId=profile.value("provider").toString();
  const auto provider=providers_.find(providerId);
  return provider&&provider->capabilities({providerId,id,{},profile.value("settings").toObject(),profile.value("credentials").toObject()}).pageUnavailable.isEmpty();
 });
 return shows.isEmpty()?route.profileId:shows;
}
QJsonArray OperationService::pageDestinations() const {
 const auto snapshot=settings_.snapshot();QJsonArray out;
 for(const auto& value:snapshot.document.value("profiles").toArray()){
  const auto saved=value.toObject();const auto id=saved.value("id").toString();if(id.isEmpty())continue;
  const auto profile=snapshot.profiles.value(id);const auto providerId=profile.value("provider").toString();
  const Destination destination{providerId,id,{},profile.value("settings").toObject(),profile.value("credentials").toObject()};
  const auto provider=providers_.find(providerId);
  const auto caps=provider?provider->capabilities(destination):ProviderCapabilities{};
  QJsonObject entry{{"profileId",id},{"label",profile.value("label").toString(id)},{"provider",providerId}};
  // Where it uploads: the connection the destination check fingerprints (timeouts and link preferences left out) and
  // Encrypted links.
  {const QJsonObject where{{"connection",destinationcheck::fingerprint(profile)},{"encrypt",profile.value("encrypt")}};
   entry["fingerprint"]=QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(where).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex().left(32));}
  if(!provider)entry["pageUnavailable"]=putgd::strings::resident::failure::destination_unavailable();
  else if(!caps.pageUnavailable.isEmpty())entry["pageUnavailable"]=caps.pageUnavailable;
  QJsonObject check;QString passphrase;const auto mode=profile.value("encrypt").toObject().value("mode").toString(QStringLiteral("off"));
  {std::lock_guard lock(encryptHooksMutex_);check=encryptCheck_?encryptCheck_(id,profile):QJsonObject{{"state","untested"}};if(mode=="passphrase"&&encryptPassphrase_)passphrase=encryptPassphrase_(id,profile);}
  const auto state=check.value("state").toString(QStringLiteral("untested"));
  QJsonObject checkOut{{"state",QStringList{"passed","failed","changed"}.contains(state)?state:QStringLiteral("untested")}};
  if(state!="passed")checkOut["reason"]=state=="failed"?check.value("reason").toString():encryptCheckMessage(check,profile);
  entry["check"]=checkOut;
  QJsonObject encrypt{{"available",provider&&caps.encryptUnavailable.isEmpty()},{"mode",mode},{"passphraseLoaded",!passphrase.isEmpty()}};
  if(!provider)encrypt["reason"]=putgd::strings::resident::failure::destination_unavailable();else if(!caps.encryptUnavailable.isEmpty())encrypt["reason"]=caps.encryptUnavailable;
  entry["encrypt"]=encrypt;
  // A custom uploader (the server names what it stores): whether it has a deletion URL, and the 16 MB request
  // limit of one that sends the file as text.
  entry["deletionUrl"]=caps.remove;
  if(caps.serverNamesObjects){const auto settings=destination.settings;const auto body=settings.value("body").toString();
   const bool file=body=="binary"||(body=="multipart"&&!settings.value("fileFormName").toString().isEmpty());
   if(!file)entry["textOnlyLimitBytes"]=double(16LL*1024*1024);}
  out.append(entry);
 }
 return out;
}
void OperationService::sharePage(PageAdmission admission,JsonReply reply) {
 const auto refuse=[this,pins=admission.pins,reply](const Error& error){unpinSources(pins);reply(error,{});};
 if(!ready_){refuse(notReadyError());return;}
 if(uploadGate_)if(auto error=uploadGate_()){refuse(error);return;}
 const auto snapshot=settings_.snapshot();const auto revision=settings_.revision();
 if(active_.size()>=snapshot.limits.pendingOperations+snapshot.limits.concurrentUploads){refuse({"queue_full",putgd::strings::resident::failure::action_limit(),{}});return;}
 if(!snapshot.profiles.contains(admission.profileId)){refuse({"profile_not_found",putgd::strings::resident::failure::unknown_destination(),{{"profileId",admission.profileId}}});return;}
 // The page's own settings: never copied to the local archive, and a name clash renames (its name is random).
 auto document=snapshot.document;
 auto archive=document["archive"].toObject();archive["keepUploads"]=false;document["archive"]=archive;
 auto naming=document["naming"].toObject();naming["collisionPolicy"]="rename";document["naming"]=naming;
 const auto profile=snapshot.profiles.value(admission.profileId);
 Operation op;op.id=uuid();op.action=pageAction;op.settings=Settings::fromValidated(document);op.settingsRevision=revision;
 op.created=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);op.invocation=++invocation_;op.clipboardRevision=source_.clipboardRevision();
 op.destination={profile["provider"].toString(),admission.profileId,revision,profile["settings"].toObject(),profile["credentials"].toObject()};
 if(auto bindErr=acceptDestination(op.destination)){refuse(bindErr);return;}
 if(!admission.routedFrom.isEmpty()&&admission.routedFrom!=admission.profileId)routed(op,snapshot,admission.routedFrom,FileUploads::followedBecause(FileUploads::Capability::Albums),QStringLiteral("albums"));
 op.encrypt={{"requested",admission.encrypt.value("enabled").toBool()}};
 // The passphrase itself is never kept; a rebuild that needs it refuses without it.
 if(!admission.passphrase.isEmpty())op.encrypt["passphraseFrom"]="request";
 const int count=int(admission.sources.size());
 OperationItem item;item.artifact.id=uuid();
 item.artifact.name=admission.title.isEmpty()?putgd::strings::resident::operation_service::album_items(count):admission.title;
 item.artifact.mime=pageMime;item.artifact.category="other";item.artifact.bytes=admission.contentBytes;item.artifact.namingPrepared=true;
 item.publicationId=uuid();item.phase="stored";
 QJsonArray items;QStringList labels;QStringList paths;
 for(int index=0;index<count;++index){
  const auto& source=admission.sources[index];
  QJsonObject entry{{"historyId",source.historyId},{"operationId",source.operationId},{"sha256",source.sha256},{"bytes",double(source.bytes)},{"name",source.name},{"type",source.type},{"caption",source.caption}};
  if(!source.coveredPath.isEmpty()){entry["covered"]=true;entry["path"]=source.coveredPath;}
  // A slice of another page's bundle becomes this page's own kept copy below; a redacted one stays marked so.
  if(source.offset>=0){entry["slice"]=QJsonObject{{"path",source.path},{"offset",double(source.offset)},{"link",source.copy}};if(source.covered)entry["covered"]=true;}
  if(!source.pageSource.isEmpty())entry["pageSource"]=source.pageSource;
  items.append(entry);paths.append(source.path);
  labels.append(putgd::strings::resident::operation_service::item_of(index+1,count,source.name));
 }
 item.page={{"manifest",admission.manifest},{"items",items},{"encrypted",false},{"contentBytes",double(admission.contentBytes)}};
 // What was asked for, apart from what was built: Edit page of a page that never built opens with this choice.
 item.page["encryptRequested"]=admission.encrypt.value("enabled").toBool();
 if(!admission.draft.isEmpty())item.page["draft"]=admission.draft;
 if(admission.composer)item.page["composer"]=true;
 op.items={item};
 auto flag=std::make_shared<std::atomic_bool>(false);active_.insert(op.id,flag);pagePins_.insert(op.id,admission.pins+QStringList{op.id});pinSources({op.id});
 sensitiveModes_.insert(op.id,admission.sensitiveMode);beginUploadCopies(op,false);anticipate(op,true);
 // Edit page of a page that failed before it was shared: that page's row now says it was shared again.
 const auto earlier=admission.draft.value("editKind").toString()=="edit"?admission.draft.value("fromPage").toString():QString();
 const auto database=databasePath();const auto passphrase=admission.passphrase;const bool composer=admission.composer;
 const auto folder=root_+"/artifacts/"+op.id;
 background([database,op,earlier,paths,folder](Error& e) mutable {
  // Slices of another page's bundle are copied into this page's own folder first, and each copy's SHA-256 must be
  // what that page held: the page job then reads them like any kept copy, and Retry keeps using them.
  auto items=op.items.first().page.value("items").toArray();QStringList made;
  const auto undo=[&made]{for(const auto& path:std::as_const(made))QFile::remove(path);};
  for(qsizetype index=0;index<items.size();++index){
   auto entry=items[index].toObject();const auto slice=entry.take("slice").toObject();if(slice.isEmpty())continue;
   const auto bytes=qint64(entry.value("bytes").toDouble());const auto target=folder+"/"+uuid();
   const bool copied=QDir().mkpath(folder)&&QFile::setPermissions(folder,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner)&&copySlice(slice.value("path").toString(),qint64(slice.value("offset").toDouble()),bytes,target,slice.value("link").toBool());
   if(copied)made.append(target);
   QString sha;if(copied){QFile file(target);if(file.open(QIODevice::ReadOnly))sha=helperfiles::digest(file,file.size());}
   if(!copied||sha!=entry.value("sha256").toString()){
    undo();e={"page_item_unavailable",putgd::strings::resident::operation_service::item_copy_unreadable(int(index)+1,entry.value("name").toString()),{{"index",int(index)},{"reason","cleaned_up"}}};
    return QJsonObject{};
   }
   entry["path"]=target;entry["kept"]=true;items[index]=entry;paths[index]=target;
  }
  op.items.first().page["items"]=items;
  HistoryStore store(database);e=store.saveOperation(op);if(e){undo();return QJsonObject{};}
  QJsonObject out{{"operation",op.publicJson()},{"internal",op.toJson()},{"paths",QJsonArray::fromStringList(paths)}};
  if(!earlier.isEmpty()){Error ignored;const auto record=store.detail(earlier,&ignored);const auto id=record.value("operationId").toString();
   if(!id.isEmpty()){out["earlier"]=id;}}
  return out;
 },[this,op,flag,paths,labels,reply,passphrase,composer](Error e,QJsonObject result) mutable {
  if(e){abandonUploadCopies(op.id);releaseActive(op.id);reply(e,{});return;}
  // The saved operation, with any slices copied into its folder.
  {const auto saved=Operation::fromJson(result.value("internal").toObject());op.items=saved.items;paths.clear();for(const auto& path:result.value("paths").toArray())paths.append(path.toString());}
  if(const auto earlier=result.value("earlier").toString();!earlier.isEmpty())markSharedAgain(earlier);
  observe(op.publicJson());reply({},{{"operationId",op.id},{"operation",result.value("operation").toObject()}});emit changed(op.id);emit observationsChanged();
  logging::info(logOperation(),"Operation accepted",{{"operationId",op.id},{"action",op.action},{"output","upload"},{"provider",op.destination.providerId},{"profileId",op.destination.profileId},{"items",paths.size()},{"encrypt",op.encrypt}});
  ClipboardPayload payload;payload.kind="files";payload.files=paths;
  Job job{op,std::move(payload),false,flag,{}};job.encryptPassphrase=passphrase;job.pageLabels=labels;
  job.pageMode=composer&&(!pageDraftEmpty_||pageDraftEmpty_())?QStringLiteral("composer"):QStringLiteral("row");
  job.op.advance(OperationState::Acquiring);job.op.phase="acquiring";
  if(needsSensitiveCheck(job)){admitUpload(std::move(job));return;}
  // No check runs (the setting is off): the page may build. A page whose check never finished never builds on Retry.
  job.payload={};job.op.items.first().page["checked"]=true;job.op.advance(OperationState::Stored);enqueue(std::move(job));
 });
}
bool OperationService::copySlice(const QString& from,qint64 offset,qint64 bytes,const QString& to,bool link) {
 QFile input(from),output(to);
 if(offset<0||!input.open(QIODevice::ReadOnly)||input.size()<offset+bytes||!input.seek(offset))return false;
 // Only an album's own copy of an image from this computer, whole: a second name for the same bytes, so a 64 MB album
 // isn't copied twice. Its SHA-256 is checked as a copy's is. Any other file (a History item, another page's bundle) is
 // never linked: the new file must be independent of it, and its permissions stay the owner's.
 if(link&&offset==0&&input.size()==bytes&&::link(QFile::encodeName(from).constData(),QFile::encodeName(to).constData())==0){QFile::setPermissions(to,QFile::ReadOwner|QFile::WriteOwner);return true;}
 if(!output.open(QIODevice::WriteOnly|QIODevice::NewOnly)||!output.setPermissions(QFile::ReadOwner|QFile::WriteOwner)){QFile::remove(to);return false;}
 // In bounded chunks: the resident never holds an item whole.
 QByteArray chunk;qint64 left=bytes;
 while(left>0){chunk=input.read(std::min<qint64>(left,1<<20));if(chunk.isEmpty()||output.write(chunk)!=chunk.size()){output.close();QFile::remove(to);return false;}left-=chunk.size();}
 if(!output.flush()){output.close();QFile::remove(to);return false;}
 return true;
}
void OperationService::markSharedAgain(const QString& id) {
 // Held while its record is rewritten, as Forget key does, so a Retry can't start from the copy read here.
 if(!holdOperation(id))return;
 const auto database=databasePath();
 background([database,id](Error& e){
  HistoryStore store(database);auto op=store.operation(id,&e);if(e||op.action!=pageAction||op.items.isEmpty())return QJsonObject{};
  op.items.first().page["sharedAgain"]=true;e=store.checkpointOperation(op,{op.items.first().artifact.id});return QJsonObject{};
 },[this,id](Error e,QJsonObject){releaseOperation(id);if(e)logging::warning(logOperation(),"Page not marked shared again",{{"operationId",id},{"error",logging::errorFields(e)}});emit changed(id);});
}
void OperationService::returnPageDraft(Operation& op) {
 if(op.action!=pageAction||op.items.isEmpty())return;
 auto& page=op.items.first().page;
 if(!page.value("composer").toBool()||page.value("draftReturned").toBool()||!pageDraftReturn_)return;
 // The draft as admitted, with every item the check covered taken from this page's covered copy (its bytes, name and
 // type, and this page as its source), so a returned draft never brings the original back.
 auto draft=page.value("draft").toObject();auto rows=draft.value("rows").toArray();const auto items=page.value("items").toArray();
 if(rows.size()==items.size())for(qsizetype k=0;k<items.size();++k){
  // An image from this computer moved into the page at admission: the row names the page's kept copy, never the
  // draft's copy, which went once the draft was emptied.
  const auto entry=items[k].toObject();auto row=rows[k].toObject();const bool copy=row.contains("copyId");
  if(!entry.value("covered").toBool()&&!copy)continue;
  if(copy){row.remove("copyId");row["historyId"]=QString();}
  row["sha256"]=entry.value("sha256");row["bytes"]=entry.value("bytes");row["name"]=entry.value("name");row["type"]=entry.value("type");row["pageSource"]=op.items.first().artifact.id;
  rows[k]=row;
 }
 draft["rows"]=rows;
 if(pageDraftReturn_(draft))page["draftReturned"]=true;
}
void OperationService::adoptPageCovers(Job job,bool cancel,Error failure) {
 // Each covered copy moves from the throw-away covered/ folder into the page's own folder, where it stays the
 // item's only source for Retry and Edit page: a rebuild never falls back to the original.
 const bool build=!cancel&&!failure;
 const auto folder=root_+"/artifacts/"+job.op.id;const auto limit=pageLimit_;const auto database=databasePath();
 auto shared=std::make_shared<Job>(std::move(job));
 background([shared,folder,limit,database,build,this](Error& e){
  auto& op=shared->op;auto& item=op.items.first();
  auto items=item.page.value("items").toArray();auto manifest=item.page.value("manifest").toObject();auto entries=manifest.value("items").toArray();
  HistoryStore store(database);
  const auto checkpoint=[&]{manifest["items"]=entries;item.page["manifest"]=manifest;item.page["items"]=items;return store.saveOperation(op,&providers_);};
  if(!shared->replacedFiles.isEmpty()||!shared->coverLost.isEmpty()){
   // #2179 Sol P4: first, before anything here can fail, every item the check covered is journaled as covered with
   // no copy yet: a failure or a quit from here on leaves it with no copy (Edit page shows it missing), never
   // pointing at its original. An item whose covered copy couldn't be saved (CR-04) stays that way.
   for(const auto& key:shared->replacedFiles.keys()+QStringList(shared->coverLost.cbegin(),shared->coverLost.cend())){
    const int place=key.toInt();if(place<0||place>=items.size())continue;
    // The marker in place of a SHA-256 keeps the row identifiable (a row with no History ID needs one): it
    // matches no bytes, so the row reads "no copy left" and never resolves to the original.
    auto entry=items[place].toObject();entry["covered"]=true;entry["path"]=QString();entry["sha256"]=QString::fromLatin1(coveredCopyLost);items[place]=entry;
   }
   if(auto error=checkpoint()){e=error;return QJsonObject{};}
  }
  if(!shared->replacedFiles.isEmpty()){
   if(adoptFailureForTesting_){e={"page_build_failed",putgd::strings::resident::operation_service::synthetic_failure_keeping_the_redacted(),{}};return QJsonObject{};}
   if(!QDir().mkpath(folder)||!QFile::setPermissions(folder,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner)){e={"page_build_failed",putgd::strings::resident::operation_service::couldnt_keep_the_redacted_copy(),{}};return QJsonObject{};}
   // Every substitution is journaled in one write, naming the place each covered copy is about to take, before any
   // copy moves: a failure or a quit after it leaves each covered item with its copy or with none (no copy left),
   // never one that points at its original.
   QList<std::pair<QString,QString>> moves;
   for(auto it=shared->replacedFiles.cbegin();it!=shared->replacedFiles.cend();++it){
    const int place=it.key().toInt();if(place<0||place>=items.size()){e={"page_build_failed",putgd::strings::resident::operation_service::album_redaction_failed(),{}};return QJsonObject{};}
    const auto target=folder+"/"+uuid();
    QFile file(it.value());if(!file.open(QIODevice::ReadOnly)){e={"page_build_failed",putgd::strings::resident::operation_service::couldnt_read_the_redacted_copy(),{}};return QJsonObject{};}
    const auto sha=helperfiles::digest(file,file.size(),[]{return false;});const auto bytes=file.size();file.close();
    auto entry=items[place].toObject();entry["covered"]=true;entry["path"]=target;entry["sha256"]=sha;entry["bytes"]=double(bytes);entry["type"]=QStringLiteral("image/png");
    // A covered copy is a PNG: its name says so.
    auto name=entry.value("name").toString();if(!name.endsWith(".png",Qt::CaseInsensitive)){const QFileInfo named(name);name=(named.completeBaseName().isEmpty()?name:named.completeBaseName())+".png";}
    entry["name"]=name;items[place]=entry;
    auto shown=entries[place].toObject();shown["size"]=double(bytes);shown["type"]=QStringLiteral("image/png");shown["name"]=name;entries[place]=shown;
    moves.append({it.value(),target});
   }
   const auto content=pageBundleBytes(QJsonObject{{"v",1},{"title",manifest.value("title")},{"items",entries}});item.page["contentBytes"]=double(content);item.artifact.bytes=content;
   if(auto error=checkpoint()){e=error;return QJsonObject{};}
   for(const auto& [from,to]:std::as_const(moves)){
    if(!QFile::rename(from,to)){e={"page_build_failed",putgd::strings::resident::operation_service::couldnt_keep_the_redacted_copy(),{}};return QJsonObject{};}
    QFile::setPermissions(to,QFile::ReadOwner|QFile::WriteOwner);
   }
   QDir().rmdir(QFileInfo(QFileInfo(shared->replacedFiles.cbegin().value()).absolutePath()).absolutePath());
   shared->replacedFiles.clear();
   // Covering can make an item larger; the 64 MB limit is counted again.
   if(build&&content>limit){e=recoveryError("page_too_large", putgd::strings::resident::operation_service::the_redacted_items_made_album(ArtifactStore::sizeText(content), ArtifactStore::sizeText(limit)), strings::resident::recovery::edit_to_remove(), {{"contentBytes",double(content)},{"limitBytes",double(limit)}});return QJsonObject{};}
  }
  // Checked only when the check finished for every item: a cancelled or failed check never lets Retry build.
  if(build){item.page["checked"]=true;if(auto error=checkpoint()){item.page.remove("checked");e=error;}}
  return QJsonObject{};
 },[this,shared,cancel,failure](Error e,QJsonObject){
  auto job=std::move(*shared);discardCovered(job.replacedFiles);job.replacedFiles.clear();job.payload={};
  if(stopping_)return;
  // Covers that couldn't be adopted are not on record: no draft goes back, since it could only name the originals.
  // The page stays on its History row, failed, saying why.
  if(e&&!job.op.items.isEmpty())job.op.items.first().page["composer"]=false;
  if(cancel&&!e){job.op.cancelled=true;job.op.advance(OperationState::Cancelled);finish(job.op);return;}
  if(failure||e){job.op.error=e?e:failure;if(!job.op.items.isEmpty()){job.op.items.first().uploadStatus="failed";job.op.items.first().error=job.op.error;}
   if(!e)returnPageDraft(job.op);job.op.advance(OperationState::Failed);finish(job.op);return;}
  job.op.advance(OperationState::Stored);enqueue(std::move(job));
 });
}
bool OperationService::buildPage(Operation& op,const Job& job,const ProviderCapabilities& capabilities,const std::function<bool(const OperationItem&)>& saveItem) {
 if(op.items.isEmpty())return true;
 auto& item=op.items.first();
 // Already sent, or its outcome is being settled: never built again.
 if(terminalUpload(item.uploadStatus)||item.uploadStatus=="unknown"||item.uploadStatus=="uploading"||!item.receipt.directUrl.isEmpty())return true;
 ArtifactStore artifacts(root_+"/artifacts");
 // The page fails before anything is sent; run() ends the operation failed with this error.
 const auto fail=[&](const Error& error){
  item.uploadStatus="failed";item.phase="failed";item.error=error;op.error=error;
  logging::warning(logOperation(),"Page not built",{{"operationId",op.id},{"error",logging::errorFields(error)}});
  return false;
 };
 const auto built=item.page.value("file").toObject();
 if(!built.isEmpty()){
  // Retry sends the same page bytes. Once cleanup retired them, only Edit page builds it again.
  if(!artifacts.verify(Artifact::fromJson(built)))return true;
  return fail(recoveryError("page_cleaned_up", putgd::strings::resident::operation_service::the_albums_file_was_cleaned(), strings::resident::recovery::edit_to_build(), {}));
 }
 const bool encrypting=encryptWanted(op);
 const auto profile=op.settings.profiles.value(op.destination.profileId);
 const auto setting=profile.value("encrypt").toObject().value("mode").toString(QStringLiteral("off"));
 QJsonObject check;QString passphrase=job.encryptPassphrase;
 {std::lock_guard lock(encryptHooksMutex_);if(encryptCheck_)check=encryptCheck_(op.destination.profileId,profile);if(encrypting&&passphrase.isEmpty()&&setting=="passphrase"&&encryptPassphrase_)passphrase=encryptPassphrase_(op.destination.profileId,profile);}
 const auto label=profile.value("label").toString().trimmed();const auto name=label.isEmpty()?putgd::strings::resident::operation_service::destination():label;
 if(!capabilities.pageUnavailable.isEmpty())return fail({"page_unavailable",capabilities.pageUnavailable,{}});
 if(check.value("state")!="passed")return fail({"page_check_required",putgd::strings::resident::operation_service::name_needs_a_passed_test(name, destinationPage(label)),{{"profileId",op.destination.profileId}}});
 if(encrypting){
  if(!capabilities.encryptUnavailable.isEmpty())return fail({"encrypt_unavailable",capabilities.encryptUnavailable,{}});
  if(op.encrypt.value("passphraseFrom")=="request"&&job.encryptPassphrase.isEmpty())return fail(recoveryError("encrypt_passphrase_missing", putgd::strings::resident::operation_service::albums_passphrase_came_with_its(), strings::resident::recovery::edit_to_share(), {}));
  if(setting=="passphrase"&&passphrase.isEmpty())return fail({"encrypt_passphrase_locked",putgd::strings::resident::operation_service::passphrase_locked(),{}});
 }
 // Each item's bytes, found again now: its covered copy, else its retained artifact, else a local copy of the same
 // size. The page job checks every size and SHA-256 while it reads.
 const auto sources=item.page.value("items").toArray();QList<EncryptJob::PageInput> inputs;
 HistoryStore store(databasePath());
 for(qsizetype index=0;index<sources.size();++index){
  const auto source=sources[index].toObject();const auto bytes=qint64(source.value("bytes").toDouble());const auto sha=source.value("sha256").toString();
  QString path;
  // A copy the page keeps in its own folder (covered, or a slice of the page it was made from) is the only source.
  if(source.value("covered").toBool()||source.value("kept").toBool())path=source.value("path").toString();
  else{
   Error ignored;const auto origin=store.operation(source.value("operationId").toString(),&ignored);
   for(const auto& candidate:origin.items)if(candidate.artifact.id==source.value("historyId").toString()){
    if(QFileInfo(candidate.artifact.path).size()==bytes&&candidate.artifact.sha256==sha)path=candidate.artifact.path;
    else if(candidate.local.status=="saved"&&QFileInfo(candidate.local.path).size()==bytes)path=candidate.local.path;
   }
  }
  // A kept or covered copy counts only at the size the page recorded, as History's detail counts it.
  if(path.isEmpty()||!QFileInfo(path).isFile()||QFileInfo(path).size()!=bytes)
   return fail(recoveryError("page_item_unavailable", putgd::strings::resident::operation_service::item_no_copy(int(index)+1,source.value("name").toString()), strings::resident::recovery::edit_to_fix(), {{"index",int(index)}}));
  inputs.append({path,bytes,sha});
 }
 const auto folder=root_+"/artifacts/"+op.id;
 if(!QDir().mkpath(folder)||!QFile::setPermissions(folder,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner))return fail({"page_build_failed",putgd::strings::resident::operation_service::couldnt_write_the_album_check(),{}});
 item.uploadStatus="stored";item.error={};op.error={};
 item.phase=encrypting?QStringLiteral("encrypting_page"):QStringLiteral("building_page");op.phase=item.phase;observe(op.publicJson());
 const auto manifest=item.page.value("manifest").toObject();
 const EncryptJob builder(encryptHelper_);
 auto result=builder.runPage(pageManifestBytes(manifest),inputs,manifest.value("title").toString(),encrypting,folder,passphrase,job.cancelled);
 if(result.error){
  // A page cancelled while it was being built is recovered with Edit page (History), not Retry upload.
  if(result.error.code=="cancelled"){item.uploadStatus="cancelled";item.phase="cancelled";item.error=recoveryError("cancelled", putgd::strings::resident::operation_service::sharing_was_cancelled_before_the(), strings::resident::recovery::edit_to_share_once(), {});op.cancelled=true;return false;}
  auto error=result.error;
  // The item that changed is named by its place and name.
  if(error.code=="page_item_changed"){const int index=error.details.value("index").toInt(-1);
   if(index>=0&&index<sources.size())error=recoveryError(error.code,strings::resident::operation_service::item_changed(index+1,sources[index].toObject().value("name").toString()),strings::resident::recovery::edit_to_fix(),error.details);}
  return fail(error);
 }
 // The bundle is the item's own artifact under the History ID it already has; the page uploads under a random name.
 item.artifact.path=result.bundle.path;item.artifact.sha256=result.bundle.sha256;item.artifact.bytes=result.bundle.bytes;
 // The job named the page randomly (12 letters and digits, .html): that is the upload's name, kept by Retry.
 const auto pageName=result.page.name;
 auto file=result.page;
 item.page["file"]=file.toJson();item.page["built"]=true;item.page["encrypted"]=encrypting;item.page["pageBytes"]=double(file.bytes);item.page["contentBytes"]=double(result.bundle.bytes);
 if(encrypting)item.encrypt={{"status","encrypted"},{"form","inline"},{"key",result.key},{"passphrase",!passphrase.isEmpty()},{"page",file.toJson()}};
 item.candidate=pageName;item.phase="stored";
 // History's preview: the first image item's.
 for(int index=0;index<inputs.size()&&item.artifact.previewPath.isEmpty();++index){
  const auto source=sources[index].toObject();if(!source.value("type").toString().startsWith("image/"))continue;
  Artifact shown;shown.id=item.artifact.id;shown.path=inputs[index].path;shown.mime=source.value("type").toString();shown.category="images";shown.bytes=inputs[index].bytes;
  item.artifact.previewPath=artifacts.preview(shown,op.settings.previewCacheBytes,op.settings.limits.imagePixels,op.settings.highResolutionPreviews,op.settings.keepHistoryThumbnails);
 }
 // #2406: the page is what goes out, so it meets the destination's file rules before it is sent (a Retry builds it again).
 if(auto problem=capabilities.fileProblem(pageName,file.bytes,FileUploads::label(op.settings,op.destination.profileId))){
  return fail(problem);
 }
 logging::info(logOperation(),"Page built",{{"operationId",op.id},{"items",int(inputs.size())},{"encrypted",encrypting},{"contentBytes",double(result.bundle.bytes)},{"pageBytes",double(file.bytes)}});
 if(!saveItem(item))return false;
 // The page job has ended: its sources may go to cleanup again.
 QPointer<OperationService> owner(this);QMetaObject::invokeMethod(this,[owner,id=op.id]{if(owner)owner->releasePagePins(id);},Qt::QueuedConnection);
 return true;
}
Operation OperationService::run(Job job,bool* persistedFinal) {
 auto op=job.op;HistoryStore store(databasePath());ArtifactStore artifacts(root_+"/artifacts");
 // Acquired images' History thumbnails are made one after another on one other thread while naming and the name
 // check run. A save records them once all are made; the upload, a local-only finish and a save that ends the
 // operation wait for them.
 std::future<QHash<QString,QString>> previews;
 const auto adoptPreviews=[&op,&previews](bool wait){
  if(!previews.valid()||(!wait&&previews.wait_for(std::chrono::seconds(0))!=std::future_status::ready))return;
  QHash<QString,QString> made;
  // A thumbnail is optional: whatever went wrong making one leaves only its preview out.
  try{made=previews.get();}catch(...){}
  for(auto& item:op.items)if(made.contains(item.artifact.id))item.artifact.previewPath=made.value(item.artifact.id);
 };
 // Any History write of this run that fails with history_io marks the operation, even if a later write succeeds:
 // a checkpoint it skipped can leave a row that only a restart's recovery fixes (#1579).
 const auto refused=[this,id=op.id](const Error& e){if(e.code=="history_io"){QPointer<OperationService> owner(this);QMetaObject::invokeMethod(this,[owner,id]{if(owner)owner->rememberUnsavedHistory(id);},Qt::QueuedConnection);}return e;};
 auto save=[&]() {adoptPreviews(!op.active());auto e=refused(store.saveOperation(op,&providers_));if(e) {adoptPreviews(true);op.error=e;op.advance(OperationState::Failed);}else observe(op.publicJson());return !e;};
 auto saveItem=[&](const OperationItem& item) {
  adoptPreviews(!op.active());
  auto e=refused(store.checkpointOperation(op,{item.artifact.id},&providers_));
  if(e){adoptPreviews(true);op.error=e;op.advance(OperationState::Failed);return false;}
  observe(op.publicJson());
  if(item.linkAvailable()) {
   int index=0;while(index<op.items.size()&&op.items[index].artifact.id!=item.artifact.id)++index;
   QPointer<OperationService> owner(this);
   QMetaObject::invokeMethod(this,[owner,id=op.id,itemId=item.artifact.id,index,url=item.link()]{if(owner&&!owner->stopping_)owner->uploadLinkReady(id,itemId,index,url);},Qt::QueuedConnection);
  }
  return true;
 };
 // #1820: covered copies of selected files are read once, by the acquisition below; then they go, whatever happens.
 const std::shared_ptr<void> coveredCopies(nullptr,[replaced=job.replacedFiles,original=job.originalPath](void*){discardCovered(replaced);if(!original.isEmpty()&&original!="-")QFile::remove(original);});
 // #1893: the capture before its style, written below; removed once copied, whatever happens.
 QString styledOriginal;const std::shared_ptr<void> styledCopy(nullptr,[&styledOriginal](void*){if(!styledOriginal.isEmpty()&&styledOriginal!="-")QFile::remove(styledOriginal);});
 // Always persist the terminal state before run() returns so Quit/SIGTERM between run() and finish() never loses it;
 // finish() skips the duplicate saveOperation() when persistedFinal is true (#3259).
 const auto finalizeRun=[&]() -> Operation {
  adoptPreviews(true);
  op.phase=op.stateName();
  if(op.action==diagnosticsAction&&op.copyStatus=="pending")op.copyStatus="suppressed";
  if((op.cancelled||op.state()==OperationState::Failed||op.state()==OperationState::Interrupted)&&op.copyStatus=="pending")op.copyStatus="no_result";
  const bool saved=save();
  if(persistedFinal)*persistedFinal=saved;
  return op;
 };
 if(job.cancelled->load()){job.payload={};job.payloadLease.reset();op.cancelled=true;op.advance(OperationState::Cancelled);op.phase=op.stateName();return finalizeRun();}
 if(job.acquire) {op.phase="preparing";observe(op.publicJson());
  // An upload route rejects files its destination can never store before copying them.
  // The shared destination check, with the saved destinations (as this operation's settings list them) that would take a refused file.
  // "Other uploads go to": a file the destination refuses for its type (text on an image host) is taken
  // for its linked destination instead, and the operation moves there once it is stored.
  struct Following { QString profileId; int followed=0,kept=0; QStringList names; };
  Following following;const bool copiedText=job.payload.kind=="text";
  FileRule objectLimit;{const auto output=routeOf(op);if(output.destination!="local"&&!output.profileId.isEmpty()&&!job.localOnly&&providers_.find(op.destination.providerId)){
   const bool encrypt=encryptWanted(op);
   const auto limit=[this,&op,encrypt,&following,copiedText](const QString& name,qint64 bytes,bool upTo){
    auto refusal=uploadRefusal(op,op.settings,{},{{name,bytes}},encrypt,upTo);
    // A diagnostics package goes only to the destination checked for it: never to Other uploads (CodeRabbit, security).
    if(op.action==diagnosticsAction)return refusal;
    // Sol A14: this operation already went to the link (a split part, or moved). What the link refuses is a rule refusal
    // of the whole request, said with its own reason, whatever types the link takes.
    if(const auto from=op.request.value("routedFrom").toObject().value("profileId").toString();!from.isEmpty()&&refusal&&(refusal.code=="destination_object_too_large"||refusal.code=="destination_type_unsupported"))
     return FileUploads::linkRefusal(op.settings,providers_,uploadPolicy(op,encrypt),from,op.destination.profileId,{name,bytes},refusal,copiedText);
    const bool onlySome=FileUploads::takesOnlySomeTypes(op.settings,providers_,op.destination.profileId);
    if(refusal.code=="destination_type_unsupported"){
     Error linkRefusal;const auto policy=uploadPolicy(op,encrypt);
     if(const auto link=FileUploads::follow(op.settings,providers_,policy,op.destination.profileId,{name,bytes},upTo,&linkRefusal)){following.profileId=link->profileId;++following.followed;if(following.names.size()<64)following.names.append(name);return Error{};}
     // The linked destination refuses it too: its own reason, for the whole request (build note 6).
     if(const auto linkId=FileUploads::otherUploads(op.settings,providers_,op.destination.profileId);!linkId.isEmpty()&&onlySome){
      FileUploads::Refusals refusals;refusals.profileId=op.destination.profileId;refusals.linkId=linkId;refusals.policy=policy;refusals.total=1;
      if(linkRefusal.code=="destination_unavailable"){refusals.linkUnusable.append({name,bytes});refusals.linkProblem=linkRefusal;}
      else (linkRefusal.code=="destination_object_too_large"?refusals.tooLargeForLink:refusals.neitherTakes).append({name,bytes});
      return FileUploads::refusal(op.settings,providers_,refusals);
     }
    }
    if(!refusal)++following.kept;
    // Too large for a destination that takes only some types: a rule, never sent elsewhere, and not a failure.
    if(refusal.code=="destination_object_too_large"&&onlySome)return ruleRefusal(refusal);
    return FileUploads::withOtherUploadsFix(refusal,op.settings,providers_,op.destination.profileId);
   };
   objectLimit.check=[limit](const QString& name,qint64 bytes){return limit(name,bytes,false);};
   objectLimit.checkUpTo=[limit](const QString& name,qint64 bytes){return limit(name,bytes,true);};
  }}
  // A fixed waiting-uploads budget is checked against bytes already stored, so such
  // imports run one at a time. Without one, free disk is the only bound and its
  // reservation is atomic: a new action's import never waits behind a large copy.
  std::unique_lock acquisitionGuard(acquisitionMutex_,std::defer_lock);if(op.settings.limits.pendingArtifactBytes<ResourceLimits::unlimitedBytes)acquisitionGuard.lock();
  // #1804: a file that changed after its sensitive text check is not uploaded unchecked.
  for(auto it=job.checkedFiles.cbegin();it!=job.checkedFiles.cend();++it)if(!job.localOnly&&fileIdentity(it.key())!=it.value()){
   job.payload={};job.payloadLease.reset();op.error={"sensitive_check_failed",putgd::strings::resident::operation_service::changed_after_check(QFileInfo(it.key()).fileName()),{{"cause","file_changed"}}};
   op.advance(OperationState::Failed);op.phase=op.stateName();return finalizeRun();
  }
  // #1893: a still capture goes on its capture style before it is stored. Off, nothing here runs.
  if(needsStyle(job)){
   styleCapture(job,op);if(job.styleOriginal)styledOriginal=job.originalPath;
   // A capture cancelled while it was being styled stores nothing.
   if(job.cancelled->load()){job.payload={};job.payloadLease.reset();op.cancelled=true;op.advance(OperationState::Cancelled);op.phase=op.stateName();return finalizeRun();}
  }
  following={};
  const bool uploadBound=objectLimit.check!=nullptr;
  const QJsonObject copied{{"kind",job.payload.kind=="text"?QStringLiteral("text"):job.payload.kind=="files"?QStringLiteral("files"):QStringLiteral("image")},{"count",job.payload.kind=="files"?int(job.payload.files.size()):1}};
  auto acquired=artifacts.acquire(op.id,job.payload,op.settings.limits,op.action,op.settings,QDateTime::fromString(op.created,Qt::ISODateWithMs),objectLimit);
  // #1893: a style problem never fails a capture. When the store refuses the styled PNG for its size or for disk space,
  // the capture as it was is stored instead, once, and History says why.
  if(acquired.error&&!job.unstyled.isEmpty()&&QStringList{"input_excessive","destination_object_too_large","disk_space_insufficient"}.contains(acquired.error.code)){
   logging::warning(logOperation(),"Capture style was not applied",{{"operationId",op.id},{"error",logging::errorFields(acquired.error)}});
   // The unstyled capture is what will be stored: no -original beside it, and its disk space is free for it first.
   // A covered capture's original from before covering stays.
   if(job.styleOriginal){if(!job.originalPath.isEmpty()&&job.originalPath!="-")QFile::remove(job.originalPath);job.originalPath.clear();job.styleOriginal=false;}
   job.style={};
   ClipboardPayload plain;plain.kind="png";plain.bytes=std::move(job.unstyled);plain.mime="image/png";
   following={};
   acquired=artifacts.acquire(op.id,plain,op.settings.limits,op.action,op.settings,QDateTime::fromString(op.created,Qt::ISODateWithMs),objectLimit);
   if(!acquired.error){
    const auto note=putgd::strings::resident::operation_service::style_size_limit();
    op.note=op.note.isEmpty()?note:op.note+" "+note;
   }
  }
  job.unstyled.clear();
  // #1893: the style stands on the operation only now that its PNG is stored.
  if(!acquired.error&&!job.style.isEmpty()){
   op.style=job.style;
   if(job.style["pictureMissing"].toBool()){const auto why=putgd::strings::resident::operation_service::the_backdrop_picture_couldnt_be();op.note=op.note.isEmpty()?why:op.note+" "+why;}
  }
  job.payload={};job.payloadLease.reset(); // Retry/upload ownership now belongs to the immutable disk artifact.
  // A file-manager upload names the requested file or folder a late failure came from.
  if(acquired.error&&!job.origins.isEmpty()){
   const auto index=acquired.error.details["itemIndex"].toInt(-1);
   if(index>=0&&index<job.origins.size()){const auto origin=job.origins[index];acquired.error.details["path"]=origin;acquired.error.message=QFileInfo(origin).fileName()+": "+acquired.error.message;}
  }
  // Stored files the destination refuses for their type go to its linked destination. One operation has one
  // destination, so files mixing both kinds in one acquisition (a copied file list) are refused: sending them all
  // to the link would put files the destination takes somewhere the user didn't route them. upload.files splits
  // such a selection into two operations before it gets here.
  if(!acquired.error&&following.followed>0){
   const auto from=op.destination.profileId;const bool encrypt=encryptWanted(op);
   auto moved=following.kept==0?moveDestination(op,following.profileId,encrypt):Error{"destination_type_unsupported",putgd::strings::resident::operation_service::from_takes_some_of_these(FileUploads::label(op.settings,from), FileUploads::label(op.settings,following.profileId)),{{"profileId",from},{"otherUploads",following.profileId}}};
   if(moved){
    for(const auto& artifact:std::as_const(acquired.artifacts))if(!artifact.path.isEmpty())QFile::remove(artifact.path);
    acquired.artifacts.clear();acquired.error=moved;
   }else{
    // The Encrypt choice the upload started with stays, as for a destination chosen in the review.
    if(!op.encrypt.contains("requested"))op.encrypt["requested"]=encrypt;
    routed(op,op.settings,from,FileUploads::typeBecause(following.names,copiedText));
    logging::info(logOperation(),"Operation followed Other uploads",{{"operationId",op.id},{"action",op.action},{"from",from},{"profileId",op.destination.profileId},{"provider",op.destination.providerId},{"followed",following.followed},{"kept",following.kept}});
   }
  }
  // #2429: what the input or a limit refused on an upload is a refusal; a clipboard one names what was copied.
  if(acquired.error&&uploadBound)acquired.error=inputRefusal(acquired.error);
  if(acquired.error&&isRuleRefusal(acquired.error)&&op.action=="clipboard"&&!acquired.error.details.contains("copied"))acquired.error.details["copied"]=copied;
  if(acquired.error) {op.error=acquired.error;op.advance(OperationState::Failed);op.phase=op.stateName();logging::warning(logOperation(),"Acquisition failed",{{"operationId",op.id},{"error",logging::errorFields(op.error)}});return finalizeRun();}
  // #2428: files of a copied list left out for their size are named on the request and in History.
  if(!acquired.skipped.isEmpty())FileUploads::markLeftOut(op.request,op.note,op.settings,op.destination.profileId,acquired.skipped,copied.value("count").toInt());
  QList<Artifact> images;
  for(const auto& a:std::as_const(acquired.artifacts)) {OperationItem item;item.phase="stored";item.artifact=a;item.publicationId=uuid();op.items.append(item);if(a.category=="images")images.append(a);}
  const auto acquiredRoute=routeOf(op);
  const bool acquiredLocal=job.localOnly||acquiredRoute.destination=="local"||acquiredRoute.profileId.isEmpty();
  // Local-only captures defer History previews until after the automatic clipboard copy
  // finishes, so saving and copying never wait on thumbnail generation.
  if(!acquiredLocal&&!images.isEmpty()&&op.settings.previewCacheBytes>0){
   const auto make=[root=root_+"/artifacts",images,budget=op.settings.previewCacheBytes,pixels=op.settings.limits.imagePixels,high=op.settings.highResolutionPreviews,keep=op.settings.keepHistoryThumbnails]{
    QHash<QString,QString> made;ArtifactStore store(root);
    for(const auto& image:images)if(const auto path=store.preview(image,budget,pixels,high,keep);!path.isEmpty())made.insert(image.id,path);
    return made;
   };
   // With no thread to spare they are made here, before the save, as they always were.
   try{previews=std::async(std::launch::async,make);}
   catch(...){try{const auto made=make();for(auto& item:op.items)if(made.contains(item.artifact.id))item.artifact.previewPath=made.value(item.artifact.id);}catch(...){}}
  }
  op.advance(OperationState::Stored);if(!save())return op;
  QJsonArray mimes;for(const auto& item:std::as_const(op.items))if(!mimes.contains(item.artifact.mime))mimes.append(item.artifact.mime);
  logging::info(logOperation(),"Artifacts acquired",{{"operationId",op.id},{"items",op.items.size()},{"byteCount",artifactBytes(op)},{"mimeTypes",mimes}});
 }
 // Archive every acquired item before any item in this batch is published.
 op.phase="saving_local";
 const auto route=routeOf(op);
 const bool local=job.localOnly||route.destination=="local"||route.profileId.isEmpty();
 for(auto& item:op.items) if(!job.sharingOnly&&(local||op.settings.archive.keepUploads)&&item.local.status!="saved") {item.phase="saving_local";observe(op.publicJson());item.local=LocalArchive::save(item.artifact,op.settings.archive);item.phase="stored";if(!saveItem(item))return op;}
 // #1820: with Keep a local copy on, a covered upload's original is kept locally too, beside the covered copy.
 if(!job.sharingOnly&&op.settings.archive.keepUploads&&(!job.originalPath.isEmpty()||!job.originalFiles.isEmpty())){keepOriginals(job,op);if(!save())return op;}
 if(local) {for(auto& item:op.items) item.uploadStatus="local_only";bool saved=true;for(const auto& item:std::as_const(op.items)) if(item.local.status!="saved")saved=false;op.advance(saved?OperationState::Completed:OperationState::Failed);op.phase=op.stateName();return finalizeRun();}
 auto provider=providers_.find(op.destination.providerId);if(!provider) {op.error={"provider_unavailable",putgd::strings::resident::failure::destination_access(),{}};op.advance(OperationState::Failed);op.phase=op.stateName();return finalizeRun();}
 const auto capabilities=provider->capabilities(op.destination);
 auto publicationMode=routeOf(op).publicationMode;
 if(publicationMode=="default")publicationMode=provider->defaultPublicationMode(op.destination);
 if(publicationMode=="private"&&!capabilities.privateUploads){op.error={"unsupported_capability",putgd::strings::resident::operation_service::destination_doesnt_support_uploads_change(),{}};op.advance(OperationState::Failed);op.phase=op.stateName();return finalizeRun();}
 // A server that names its own objects has no name to collide with: the policy does not apply (#1361).
 if(!capabilities.serverNamesObjects&&(!capabilities.conditionalCreate||(op.settings.collisionPolicy=="overwrite"&&!capabilities.conditionalReplace))) {op.error={"unsupported_capability",putgd::strings::resident::operation_service::destination_doesnt_support_the_selected(),{}};op.advance(OperationState::Failed);op.phase=op.stateName();return finalizeRun();}
 // #2179: a page is built (plain or encrypted) before naming, only when it has no built file yet.
 if(op.action==pageAction&&!job.sharingOnly&&!buildPage(op,job,capabilities,saveItem)){
  // A journal write that failed already ended it; otherwise it ends here, before anything was sent.
  if(op.state()!=OperationState::Failed)op.advance(op.cancelled?OperationState::Cancelled:OperationState::Failed);
  op.phase=op.stateName();return finalizeRun();
 }
 // #2079: encrypted items get their page and random name before naming; a retry keeps both.
 if(!job.sharingOnly&&!encryptItems(op,capabilities,publicationMode,job.encryptPassphrase,job.cancelled,saveItem))return op;
 const bool encrypting=encryptWanted(op);
 bool needsNames=job.acquire;for(const auto& item:std::as_const(op.items))if(!terminalUpload(item.uploadStatus)&&item.candidate.isEmpty())needsNames=true;
 if(needsNames) {QList<Artifact> list;for(const auto& item:std::as_const(op.items))list.append(item.artifact);auto names=UploadNaming::batch(list,op.settings.namingMode,capabilities.serverNamesObjects?QStringLiteral("keep"):op.settings.collisionPolicy,capabilities.maximumNameBytes,op.settings.randomName);QJsonArray chosen;
  for(int i=0;i<op.items.size();++i) {
   if(!op.items[i].candidate.isEmpty())continue;
   // #2079: an encrypted request's item that encrypting refused keeps its failure; it is never named or sent.
   if(!sendable(op.items[i],encrypting))continue;
   // A diagnostics package ignores naming templates: an unguessable name.
   if(op.action==diagnosticsAction)names[i]={"putgd-diagnostics-"+uuid()+".zip","pending"};
   op.items[i].candidate=names[i].name;if(names[i].status!="pending")op.items[i].uploadStatus=names[i].status;chosen.append(QJsonObject{{"itemId",op.items[i].artifact.id},{"name",names[i].name},{"status",names[i].status}});
  }
  logging::info(logOperation(),"Upload names chosen",{{"operationId",op.id},{"namingMode",op.settings.namingMode},{"collisionPolicy",op.settings.collisionPolicy},{"names",chosen}});
  // Candidate names are persisted right before upload starts (transfer's "uploading" checkpoint); nothing exists remotely yet (#3259).
  observe(op.publicJson());
 }
 // A provider that takes one request at a time (Proton locks its account) is leased
 // to this operation for all of its provider work, preflight to sharing.
 const bool parallel=provider->maximumConcurrentRequests(op.destination)>1;
 // What the provider keeps between this operation's requests ends before the lease passes on.
 struct Lease{std::shared_ptr<DestinationLease> held;std::shared_ptr<void> session;~Lease(){session.reset();if(held)held->release();}} lease;
 if(!parallel) {
  const auto destination=destinationLease(op.destination);op.phase="queued";observe(op.publicJson());
  if(!destination->acquire([&job]{return job.cancelled->load();})){op.cancelled=true;op.advance(OperationState::Cancelled);op.phase=op.stateName();return finalizeRun();}
  lease.held=destination;lease.session=provider->openSession(op.destination);
 }
 // A provider that runs several requests at once can still keep what serves them, such as an S3 worker and its
 // connection, from the name check to the link, until this operation ends.
 else lease.session=provider->openSession(op.destination);
 // Pure progress state before read-only preflight; recover() treats active Stored and Running identically (#3259).
 op.advance(OperationState::Running);op.phase="preflight";observe(op.publicJson());
 // Check all pending names before the first PUT, including opaque references that
 // may identify one target despite differing proposed display names.
 QHash<QByteArray,QList<int>> targets;
 bool preflightSettled=false;
 for(int index=0;index<op.items.size();++index) {
  auto& item=op.items[index];if(terminalUpload(item.uploadStatus)||item.uploadStatus=="unknown")continue;
  if(!sendable(item,encrypting))continue;
  if(job.cancelled->load())break;
  item.phase="preflight";observe(op.publicJson());
  if(auto e=artifacts.verify(item.uploadArtifact())) {item.error=e;item.uploadStatus="failed";preflightSettled=true;continue;}
  if(!item.objectReference.isEmpty()&&!item.condition.isEmpty()&&item.uploadStatus!="failed") {targets[QJsonDocument(item.objectReference).toJson(QJsonDocument::Compact)].append(index);continue;}
  bool checked=false;
  for(int attempts=0;attempts<32&&!job.cancelled->load();++attempts) {
   auto check=storageRequest<NameCheck>([&](auto cb) {provider->checkName(op.destination,item.candidate,cb,job.cancelled);});
   if(job.cancelled->load())break;
   if(check.error||check.status=="inconclusive"||check.objectReference.isEmpty()) {item.error=check.error?check.error:Error{"existence_unknown",putgd::strings::resident::operation_service::couldnt_check_whether_the_file(),{}};item.uploadStatus="failed";auto fields=itemFields(op,item);fields["status"]=check.status;fields["error"]=logging::errorFields(item.error);logging::warning(providerLog(op.destination.providerId),"Name check failed",fields);break;}
   if(check.status=="present"&&op.settings.collisionPolicy=="skip") {item.uploadStatus="skipped";break;}
   if(check.status=="present"&&op.settings.collisionPolicy=="rename") {item.candidate=renamedAwayFrom(op.settings,item.candidate,capabilities.maximumNameBytes,otherCandidates(op.items,index));observe(op.publicJson());continue;}
   item.objectReference=check.objectReference;item.concurrencyToken=check.concurrencyToken;item.condition=check.status=="present"?"match":"absent";
   if(item.condition=="match"&&item.concurrencyToken.isEmpty()) {item.error={"precondition_missing",putgd::strings::resident::operation_service::couldnt_verify_the_existing_file(),{}};item.uploadStatus="failed";break;}
   item.uploadStatus="stored";targets[QJsonDocument(item.objectReference).toJson(QJsonDocument::Compact)].append(index);checked=true;break;
  }
  if(job.cancelled->load()) {item.uploadStatus="cancelled";item.phase="cancelled";item.error=recoveryError("cancelled", putgd::strings::resident::operation_service::upload_cancelled_before_it_started(), strings::resident::recovery::retry(), {});}
  else if(!checked&&item.uploadStatus=="stored") {item.uploadStatus="failed";item.error={"collision_exhausted",putgd::strings::resident::operation_service::couldnt_find_an_unused_file(),{}};}
  if(item.uploadStatus!="stored")preflightSettled=true;
 }
 adoptPreviews(true);
 for(const auto& group:std::as_const(targets)) if(group.size()>1) {preflightSettled=true;if(op.settings.collisionPolicy=="overwrite") {for(int i:group)op.items[i].uploadStatus="conflict";}else if(op.settings.collisionPolicy=="skip") {for(int n=1;n<group.size();++n)op.items[group[n]].uploadStatus="skipped";}else {for(int n=1;n<group.size();++n) {auto& item=op.items[group[n]];item.uploadStatus="failed";item.error={"name_alias_conflict",putgd::strings::resident::operation_service::multiple_files_in_batch_map(),{}};}}}
 // Read-only preflight created nothing remotely: persist here only when preflight settled an item (failed/skipped/conflict/cancelled).
 // Normal items persist their chosen name, reference and condition in transfer()'s "uploading" checkpoint right before PUT (#3259).
 if(preflightSettled&&!save())return op;
 // Files upload in parallel up to "Uploads at once", shared fairly by every
 // operation (#28). Each file holds one slot for its whole transfer, so a large
 // multipart upload keeps one slot and never starves the others. Workers own a
 // local copy of their item; `op` changes only under itemsMutex, and every save
 // writes the whole operation from there, so a checkpoint never mixes item states.
 std::mutex itemsMutex;std::atomic_bool persisted=true;
 // #2179 Sol P14: a page's unconfirmed SFTP partial files go into the same checkpoint as the attempt that left them,
 // and every write keeps the ones already recorded (a worker's copy of the item may predate them).
 const auto place=[&op](const OperationItem& item,int index){
  const auto earlier=op.items[index].page.value("partials").toArray();op.items[index]=item;
  if(!item.isPage())return;
  auto partials=op.items[index].page.value("partials").toArray();
  for(const auto& path:earlier)if(!partials.contains(path))partials.append(path);
  if(item.error.details.value("cleanup").toString()==QLatin1String("unconfirmed"))if(const auto path=item.error.details.value("path").toString();!path.isEmpty()&&!partials.contains(QJsonValue(path)))partials.append(path);
  if(!partials.isEmpty())op.items[index].page["partials"]=partials;
 };
 std::function<Error(const OperationItem&,int)> persist=[&](const OperationItem& item,int index)->Error {
  std::lock_guard lock(itemsMutex);place(item,index);HistoryStore durable(databasePath());return refused(durable.checkpointOperation(op,{item.artifact.id},&providers_));
 };
 auto show=[&](const OperationItem& item,int index){std::lock_guard lock(itemsMutex);place(item,index);observe(op.publicJson());};
 QJsonObject shortener;
 if(publicationMode!="private"&&op.action!=diagnosticsAction&&shorteners::eligible(op.settings.profiles.value(op.destination.profileId))){
  std::lock_guard guard(shortenerMutex_);
  shortener=shortenersByProfile_.value(op.destination.profileId);
 }
 // Checkpoint the original before sending anything. A restart in the middle of a create
 // must keep the original and never automatically repeat an uncertain request.
 const auto shorten=[&](OperationItem& item,int index)->Error{
  if(shortener.isEmpty()||item.encrypted()||!item.linkAvailable()||!item.shortening.isEmpty()||job.cancelled->load())return {};
  const auto original=item.receipt.directUrl;
  if(original.contains('#')||item.receipt.destination.settings.value("linkMode").toString("public")!="public")return {};
  item.shortening={{"id",shortener["id"]},{"label",shortener["label"]},{"service",shortener["service"]},
                   {"baseUrl",shortener["baseUrl"]},{"target",shorteners::targetId(original)},{"status","unknown"}};
  if(auto e=persist(item,index))return e;
  const auto token=shortenerCredentials_?shorteners::key(shortener,*shortenerCredentials_):QString{};
  const auto result=shorteners::request(shortener,token,original,job.cancelled);
  if(result.error){
   item.shortening["status"]=result.unknown?"unknown":"failed";
   item.shortening["error"]=result.error.toJson();
  }else{
   item.shortening["status"]="shortened";
   item.shortening["url"]=result.url;
  }
  return {};
 };
 auto commit=[&](OperationItem& item,int index)->bool {
  if(auto e=shorten(item,index)){std::lock_guard lock(itemsMutex);op.error=e;op.advance(OperationState::Failed);persisted=false;return false;}
  if(auto e=persist(item,index)){std::lock_guard lock(itemsMutex);op.error=e;op.advance(OperationState::Failed);persisted=false;return false;}
  {std::lock_guard lock(itemsMutex);observe(op.publicJson());}
  if(item.linkAvailable()) {
   QPointer<OperationService> owner(this);
   QMetaObject::invokeMethod(this,[owner,id=op.id,itemId=item.artifact.id,index,url=item.link()]{if(owner&&!owner->stopping_)owner->uploadLinkReady(id,itemId,index,url);},Qt::QueuedConnection);
  }
  return true;
 };
 // #2079: a split encrypted item's data file goes first, under its own random name and
 // conditional create, with the same unknown-outcome rules: it is reconciled before it is
 // ever sent again. Its record lives in item.encrypt.data. False when the item settled here.
 auto sendData=[&](OperationItem& item,int index,const std::shared_ptr<std::atomic_bool>& cancel)->bool {
  auto encrypt=item.encrypt;auto data=encrypt["data"].toObject();
  OperationItem part;part.artifact=Artifact::fromJson(data["artifact"].toObject());part.candidate=data["candidate"].toString();part.publicationId=data["publicationId"].toString();
  part.uploadStatus=data["uploadStatus"].toString("stored");part.objectReference=data["objectReference"].toObject();part.condition=data["condition"].toString();
  part.concurrencyToken=data["concurrencyToken"].toString();part.receipt=StorageReceipt::fromJson(data["receipt"].toObject());part.uploadJournal=data["uploadJournal"].toObject();
  const auto keep=[&]()->bool{
   data["uploadStatus"]=part.uploadStatus;data["objectReference"]=part.objectReference;data["condition"]=part.condition;data["concurrencyToken"]=part.concurrencyToken;
   data["receipt"]=part.receipt.toJson();data["uploadJournal"]=part.uploadJournal;data["error"]=part.error.toJson();encrypt["data"]=data;item.encrypt=encrypt;return commit(item,index);
  };
  const auto settle=[&](const QString& status,const Error& error){item.uploadStatus=status;item.phase=status;item.error=error;keep();return false;};
  // #2436: a data file whose link isn't safe means the page's link isn't safe to give out either: the key is forgotten
  // at once, so no record pairs it with that address. The page is still sent, so the item settles as uploaded and Delete
  // removes both; settledLink says why.
  const auto forgetIfDataUnsafe=[&]{
   if(part.receipt.directUrl.isEmpty()||OperationItem::safePageLink(part.receipt.directUrl))return;
   encrypt["key"]=QString();encrypt["keyForgotten"]=true;
  };
  const auto own=[&](const StatResult& stat){return stat.status=="own"&&!stat.receipt.validate()&&stat.receipt.publicationId==part.publicationId&&stat.receipt.destination.toJson()==op.destination.toJson();};
  if(part.uploadStatus=="uploaded")return true;
  ArtifactStore artifacts(root_+"/artifacts");
  if(part.uploadStatus=="unknown") {
   item.phase="reconciling";show(item,index);
   auto stat=storageRequest<StatResult>([&](auto cb){auto request=part.uploadRequest(op.destination,op.requestTimeoutMs);request.cancellation=cancel;provider->reconcile(request,cb);});
   if(own(stat)){part.receipt=stat.receipt;part.uploadStatus="uploaded";part.uploadJournal={};part.error={};forgetIfDataUnsafe();return keep();}
   if(stat.status!="missing")return settle("unknown",stat.error?stat.error:Error{"publication_unknown",putgd::strings::resident::operation_service::couldnt_confirm_whether_the_encrypted(),{}});
   part.uploadStatus="stored";
  }
  if(auto e=artifacts.verify(part.artifact))return settle("failed",e);
  if(part.objectReference.isEmpty()||part.condition.isEmpty()) {
   item.phase="preflight";show(item,index);
   auto check=storageRequest<NameCheck>([&](auto cb){provider->checkName(op.destination,part.candidate,cb,cancel);});
   if(cancel->load())return settle("cancelled",recoveryError("cancelled", putgd::strings::resident::operation_service::upload_cancelled_before_it_started(), strings::resident::recovery::retry(), {}));
   if(check.error||check.objectReference.isEmpty()||check.status=="inconclusive")return settle("failed",check.error?check.error:Error{"existence_unknown",putgd::strings::resident::operation_service::couldnt_check_whether_the_encrypted(),{}});
   // Its name is in the page already: a taken one is never replaced or renamed.
   if(check.status=="present")return settle("failed",{"encrypt_name_taken",putgd::strings::resident::operation_service::the_encrypted_links_random_data(),{}});
   // Persisted together with uploadStatus="uploading" right below before any remote bytes are sent (#3259).
   part.objectReference=check.objectReference;part.concurrencyToken=check.concurrencyToken;part.condition="absent";
  }
  // #2406: new data bytes go out only when the destination's file rules take both the page and this data file, so a data
  // file is never sent for a page that can't go. A journaled upload stays unknown until the provider settles it.
  {const auto caps=provider->capabilities(op.destination);const auto label=FileUploads::label(op.settings,op.destination.profileId);
   auto problem=caps.fileProblem(item.candidate.isEmpty()?item.uploadArtifact().name:item.candidate,item.uploadArtifact().bytes,label);
   if(!problem)problem=caps.fileProblem(part.candidate,part.artifact.bytes,label);
   // And its links must still serve a page with a data file beside it.
   if(!problem&&!FileUploads::servesSplit(caps))problem={"encrypt_split_unavailable",putgd::strings::resident::operation_service::files_over_64_mb_are(),{}};
   if(problem){part.uploadStatus=part.uploadJournal.isEmpty()?QStringLiteral("failed"):QStringLiteral("unknown");part.error=problem;return settle(part.uploadStatus,problem);}}
  part.uploadStatus="uploading";item.phase="uploading";if(!keep())return false;
  auto activity=std::make_shared<StorageActivity>(*this,!provider->reportsUploadProgress());
  auto uploaded=awaitProvider<UploadResult>([&](auto cb){
   auto request=part.uploadRequest(op.destination,op.requestTimeoutMs);request.cancellation=cancel;
   request.checkpoint=[&](const QJsonObject& journal,std::function<void(Error)> ack){part.uploadJournal=journal;data["uploadJournal"]=journal;encrypt["data"]=data;item.encrypt=encrypt;ack(persist(item,index));};
   request.progress=[&,activity](const UploadProgress& value){if(!value.valid())return;activity->set(value.phase!="preparing");std::lock_guard lock(itemsMutex);op.items[index].phase=value.phase;op.items[index].uploadProgress=value;observe(op.publicJson());};
   provider->upload(request,cb);
  });
  activity->set(false);
  logging::write(providerLog(op.destination.providerId),uploaded.status=="uploaded"?QtInfoMsg:QtWarningMsg,"Encrypted data file upload",{{"operationId",op.id},{"itemId",item.artifact.id},{"status",uploaded.status},{"byteCount",double(part.artifact.bytes)}});
  if(uploaded.status=="uploaded") {
   const bool matches=!uploaded.receipt.validate()&&uploaded.receipt.publicationId==part.publicationId&&uploaded.receipt.destination.toJson()==op.destination.toJson();
   if(!matches){part.uploadStatus="unknown";return settle("unknown",{"receipt_invalid",putgd::strings::resident::operation_service::the_destinations_reply_didnt_match(),{}});}
   part.receipt=uploaded.receipt;part.uploadStatus="uploaded";part.uploadJournal={};part.error={};forgetIfDataUnsafe();return keep();
  }
  if(uploaded.status=="unknown"){part.uploadStatus="unknown";part.error=uploaded.error;return settle("unknown",uploaded.error);}
  if(uploaded.status=="collision") {
   // Ours from an earlier attempt whose reply was lost, or someone else's.
   auto stat=storageRequest<StatResult>([&](auto cb){auto request=part.uploadRequest(op.destination,op.requestTimeoutMs);request.cancellation=cancel;provider->reconcile(request,cb);});
   if(own(stat)){part.receipt=stat.receipt;part.uploadStatus="uploaded";part.uploadJournal={};part.error={};forgetIfDataUnsafe();return keep();}
   if(stat.status!="foreign"){part.uploadStatus="unknown";return settle("unknown",stat.error?stat.error:Error{"publication_unknown",putgd::strings::resident::operation_service::couldnt_confirm_whether_the_encrypted(),{}});}
   return settle("failed",{"encrypt_name_taken",putgd::strings::resident::operation_service::the_encrypted_links_random_data(),{}});
  }
  // A failure before the provider settled a journaled (multipart) upload leaves it unknown, as for the page.
  if(uploaded.status=="failed"&&!part.uploadJournal.isEmpty()&&!cancel->load()){part.uploadStatus="unknown";part.error=uploaded.error;return settle("unknown",uploaded.error);}
  part.uploadStatus=cancel->load()?QStringLiteral("cancelled"):QStringLiteral("failed");part.error=uploaded.error;
  return settle(part.uploadStatus,cancel->load()?recoveryError("cancelled", putgd::strings::resident::operation_service::upload_cancelled_select_retry_upload(), strings::resident::recovery::retry_file(), {}):uploaded.error);
 };
 // #2436: every upload settled as uploaded (sent now, or reconciled after a Retry, an interruption or a collision) whose
 // page link isn't safe to give out (plain http off this computer) gives out none: no link is copied or recorded
 // (OperationItem::linkAvailable), and an encrypted page's key is forgotten at once, as Forget key does, so no reply,
 // record or log carries it. What was uploaded is useless without the key; History keeps it, not shared, with Delete
 // where the destination can delete, and says why.
 const auto settledLink=[&](OperationItem& item){
  if(!item.unsafePageAddress())return;
  if(item.encrypted()){item.encrypt["key"]=QString();item.encrypt["keyForgotten"]=true;}
  const auto page=destinationPage(op.settings.profiles.value(op.destination.profileId).value("label").toString().trimmed());
  item.error={"page_link_insecure",item.encrypted()?putgd::strings::resident::operation_service::insecure_encrypted_link(page):putgd::strings::resident::operation_service::insecure_album_link(page),{}};
  logging::warning(logOperation(),"Page link not given out: plain http",{{"operationId",op.id},{"itemId",item.artifact.id},{"encrypted",item.encrypted()}});
 };
 auto transfer=[&](int index,const std::shared_ptr<std::atomic_bool>& cancel) {
  OperationItem item;{std::lock_guard lock(itemsMutex);item=op.items[index];}
  if(!sendable(item,encrypting))return;
  ArtifactStore artifacts(root_+"/artifacts");
  auto lock=objectLock(op.destination,item.objectReference,item.candidate);std::unique_lock guard(*lock);
  // What a failed or cancelled attempt leaves the item as.
  QString undone=QStringLiteral("failed");
  if(item.uploadStatus=="unknown"&&capabilities.serverNamesObjects) {
   // Nothing can tell whether the earlier request stored the file. This runs only
   // on an explicit Retry, which sends it again; the server may then hold two copies.
   logging::warning(providerLog(op.destination.providerId),"Uncertain upload sent again; the destination cannot be checked",itemFields(op,item));
   // The first request's copy may still be on the server whatever this resend
   // does, so a resend that does not finish leaves the item unknown, as it was
   // (with this attempt's error), never failed: History keeps saying so and
   // Retry stays the same. Only an upload confirmed here clears it. Nothing is
   // journaled before the attempt itself (uploading reads back as unknown).
   undone=QStringLiteral("unknown");
   // #2179: a page sent again here may leave its first copy at the destination, which put.gd can't find or delete.
   // (An album's possible second copy is recorded when the resend starts, below.)
   item.uploadStatus="stored";item.error={};if(auto error=artifacts.verify(item.uploadArtifact())) {item.uploadStatus=undone;item.error=error;commit(item,index);return;}
  }
  // A provider that settles its own uploads checks the key itself when it resumes a journaled
  // upload; checking it here as well could only overrule its answer (#1627).
  // An unknown item with a journaled multipart upload stays unknown until the provider settles
  // that upload: every settled outcome (uploaded, or a collision or failure after its abort)
  // clears the journal, so a failure that leaves the journal in place happened before it.
  const bool settling=item.uploadStatus=="unknown"&&capabilities.settlesUploads&&!item.uploadJournal.isEmpty();
  if(settling) {
   // First the saved identity: it needs neither the local file nor a new upload, so a missing
   // file, locked credentials or a worker that won't start leave the item unknown with its
   // journal (the check itself fails), never failed. Only the provider's own check may then
   // abort or replace the upload, for a key that is absent or holds another object.
   item.phase="reconciling";show(item,index);
   auto stat=storageRequest<StatResult>([&](auto cb) {auto request=item.uploadRequest(op.destination,op.requestTimeoutMs);request.cancellation=cancel;provider->reconcile(request,cb);});
   if(stat.status=="own"&&!stat.receipt.validate()&&stat.receipt.publicationId==item.publicationId&&stat.receipt.destination.toJson()==op.destination.toJson()) {item.receipt=stat.receipt;item.uploadStatus="uploaded";item.error={};item.uploadJournal={};settledLink(item);if(!commit(item,index))return;return;}
   if(stat.status!="missing"&&stat.status!="foreign") {item.phase="unknown";item.error=stat.error?stat.error:Error{"publication_unknown",putgd::strings::resident::operation_service::couldnt_confirm_whether_the_earlier(),{}};commit(item,index);return;}
   if(auto error=artifacts.verify(item.uploadArtifact())) {item.phase="unknown";item.error=error;commit(item,index);return;}
  }
  if(item.uploadStatus=="unknown"&&!settling) {
   item.phase="reconciling";show(item,index);
   auto stat=storageRequest<StatResult>([&](auto cb) {auto request=item.uploadRequest(op.destination,op.requestTimeoutMs);request.cancellation=cancel;provider->reconcile(request,cb);});
   if(stat.status=="own"&&!stat.receipt.validate()&&stat.receipt.publicationId==item.publicationId&&stat.receipt.destination.toJson()==op.destination.toJson()) {item.receipt=stat.receipt;item.uploadStatus="uploaded";item.error={};item.uploadJournal={};settledLink(item);if(!commit(item,index))return;return;}
   {auto fields=itemFields(op,item);fields["status"]=stat.status;if(stat.error)fields["error"]=logging::errorFields(stat.error);logging::write(providerLog(op.destination.providerId),stat.status=="own"||stat.status=="missing"?QtInfoMsg:QtWarningMsg,"Uncertain upload reconciled",fields);}
   if(stat.status!="missing") {item.phase="unknown";item.error=stat.error?stat.error:Error{"publication_unknown",putgd::strings::resident::operation_service::couldnt_confirm_whether_the_earlier(),{}};if(!commit(item,index))return;return;}
   item.uploadStatus="stored";if(auto error=artifacts.verify(item.uploadArtifact())) {item.uploadStatus="failed";item.error=error;commit(item,index);return;}if(!commit(item,index))return;
  }
  // #2406: new bytes go out only when the destination's file rules take them, whatever led here (a first attempt, a
  // Retry, an earlier outcome reconciled as missing), checked with the name each attempt sends. A refusal sends
  // nothing; an earlier outcome that may have landed (a server-named resend, a journaled upload) stays unknown.
  const auto refusedByRules=[&]{
   auto problem=capabilities.fileProblem(item.candidate.isEmpty()?item.uploadArtifact().name:item.candidate,item.uploadArtifact().bytes,FileUploads::label(op.settings,op.destination.profileId));
   if(!problem)return false;
   item.uploadStatus=undone=="unknown"||!item.uploadJournal.isEmpty()?QStringLiteral("unknown"):QStringLiteral("failed");item.phase=item.uploadStatus;item.error=problem;
   logging::info(logOperation(),"Upload not sent: the destination's file rules refuse it",{{"operationId",op.id},{"itemId",item.artifact.id},{"code",problem.code}});
   commit(item,index);return true;
  };
  // A split upload's data file is settled first (reconciled when its outcome isn't known); sendData checks the page and
  // the data file before it sends new data bytes.
  if(item.encrypted()&&item.encrypt.value("form")=="split"&&!sendData(item,index,cancel))return;
  for(int attempts=0;attempts<32;++attempts) {
   // Each attempt's name, as it sends it (a collision may choose another).
   if(refusedByRules())return;
   // #2179: a page sent again here may leave its first copy at the destination, which put.gd can't find or delete.
   if(attempts==0&&undone=="unknown"&&item.isPage())item.page["secondCopy"]=true;
   item.uploadStatus="uploading";item.phase="uploading";item.uploadProgress.reset();if(!commit(item,index))return;
   struct ProgressState{std::mutex mutex;bool closed=false;std::optional<UploadProgress> latest;};
   auto activity=std::make_shared<StorageActivity>(*this,!provider->reportsUploadProgress());
   auto progress=std::make_shared<ProgressState>();QPointer<OperationService> owner(this);
   {auto fields=itemFields(op,item);fields["attempt"]=attempts+1;fields["name"]=item.candidate;fields["byteCount"]=item.artifact.bytes;fields["mime"]=item.artifact.mime;logging::info(providerLog(op.destination.providerId),"Upload attempt",fields);}
   QElapsedTimer attemptClock;attemptClock.start();
   // Idle slots this file may borrow for extra multipart parts (#174), returned when it ends.
   struct Loan{UploadSlots& pool;quint64 id=0;~Loan(){if(id)pool.closeLoan(id);}} loan{uploadSlots_};
   auto uploaded=awaitProvider<UploadResult>([&](auto cb) {
    auto request=item.uploadRequest(op.destination,op.requestTimeoutMs);request.cancellation=cancel;
    // The sharing step below starts with the first file once the last has been uploaded.
    request.linkFollows=capabilities.sharing&&index==op.items.size()-1&&(publicationMode!="private"||item.shareIntent=="create");
    request.privateUpload=publicationMode=="private"&&item.shareIntent!="create";
    if(parallel)request.extraLanes=[&loan,this](int wanted){return uploadSlots_.lend(loan.id,wanted);};
    // Per-part records are debug-only; a multipart completion is kept at info (#148).
    request.trace=[fields=itemFields(op,item),log=&providerLog(op.destination.providerId)](const QJsonObject& record){
     const bool complete=record["event"]=="complete";if(!complete&&!logging::debug())return;
     auto values=fields;for(auto it=record.begin();it!=record.end();++it)if(it.key()!="event")values[it.key()]=it.value();
     logging::write(*log,complete?QtInfoMsg:QtDebugMsg,complete?QStringLiteral("Multipart upload completed"):QStringLiteral("Multipart part uploaded"),values);
    };
    // A resumable (multipart) upload journals its remote upload before relying on it.
    // This worker waits on the provider meanwhile, so the item is not touched concurrently.
    request.checkpoint=[&item,&persist,index](const QJsonObject& journal,std::function<void(Error)> ack){item.uploadJournal=journal;ack(persist(item,index));};
    // Overlapping items each update their own entry of the shared live operation.
    request.progress=[owner,progress,activity,&op,&itemsMutex,index](const UploadProgress& value){
     if(!value.valid())return;
     std::lock_guard lock(progress->mutex);if(progress->closed||!owner)return;progress->latest=value;activity->set(value.phase!="preparing");
     std::lock_guard items(itemsMutex);op.items[index].phase=value.phase;op.items[index].uploadProgress=value;
     // The operation shows the furthest phase any of its files has reached.
     bool transferring=value.phase!="preparing";for(qsizetype other=0;other<op.items.size()&&!transferring;++other)transferring=other!=index&&QStringList{"uploading","finalizing"}.contains(op.items[other].phase);
     op.phase=transferring&&value.phase=="preparing"?QStringLiteral("uploading"):value.phase;owner->observe(op.publicJson());
    };
    provider->upload(request,cb);
   });
   {std::lock_guard lock(progress->mutex);progress->closed=true;activity->set(false);item.uploadProgress=progress->latest;}
   {
    auto fields=itemFields(op,item);fields["attempt"]=attempts+1;fields["status"]=uploaded.status;fields["elapsedMs"]=attemptClock.elapsed();
    // "unknown" means the request may have taken effect: it is reconciled, never resent blindly.
    fields["uncertain"]=uploaded.status=="unknown";
    if(uploaded.error)fields["error"]=logging::errorFields(uploaded.error);
    logging::write(providerLog(op.destination.providerId),uploaded.status=="uploaded"||uploaded.status=="collision"?QtInfoMsg:QtWarningMsg,
     uploaded.status=="uploaded"?QStringLiteral("Upload finished"):uploaded.status=="collision"?QStringLiteral("Upload name collision"):QStringLiteral("Upload failed"),fields);
   }
   item.phase=uploaded.status;
   item.error=uploaded.error;
   if(uploaded.status=="uploaded") {
    auto e=uploaded.receipt.validate();if(!e&&(uploaded.receipt.publicationId!=item.publicationId||uploaded.receipt.destination.toJson()!=op.destination.toJson()))e={"receipt_invalid",putgd::strings::resident::operation_service::the_destinations_reply_didnt_match(),{}};
    if(e) {item.uploadStatus="unknown";item.error=e;}else {item.receipt=uploaded.receipt;item.uploadStatus="uploaded";item.error={};item.uploadJournal={};
     settledLink(item);}if(!commit(item,index))return;break;
   }
   if(uploaded.status=="unknown") {item.uploadStatus="unknown";if(!commit(item,index))return;break;}
   // A failure before the provider settled the journaled upload (its worker, credentials or the
   // retained file) leaves the item unknown with its journal and this error, never failed.
   if(settling&&uploaded.status=="failed"&&!item.uploadJournal.isEmpty()) {item.uploadStatus="unknown";item.phase="unknown";if(!commit(item,index))return;break;}
   // Cancelling one file leaves it pending for Retry; the rest of the batch continues.
   if(uploaded.status=="failed"&&cancel->load()&&!job.cancelled->load()) {item.uploadStatus=undone=="unknown"?undone:QStringLiteral("cancelled");item.phase="cancelled";item.error=recoveryError("cancelled", putgd::strings::resident::operation_service::upload_cancelled_select_retry_upload(), strings::resident::recovery::retry_file(), {});commit(item,index);break;}
   if(uploaded.status!="collision") {item.uploadStatus=undone;if(!commit(item,index))return;break;}
   // Reconcile our publication before changing any proposed target after a race, unless
   // the provider already did: its collision means another object holds the key (#1627).
   item.phase="reconciling";show(item,index);
   auto stat=capabilities.settlesUploads?StatResult{"foreign",{},{}}:storageRequest<StatResult>([&](auto cb) {auto request=item.uploadRequest(op.destination,op.requestTimeoutMs);request.cancellation=cancel;provider->reconcile(request,cb);});
   if(stat.status=="own"&&!stat.receipt.validate()&&stat.receipt.publicationId==item.publicationId&&stat.receipt.destination.toJson()==op.destination.toJson()) {item.receipt=stat.receipt;item.uploadStatus="uploaded";item.error={};item.uploadJournal={};settledLink(item);if(!commit(item,index))return;break;}
   const bool unpublishedDraft=stat.status=="missing"&&uploaded.error.code=="upload_draft_conflict";
   if(stat.status!="foreign"&&!unpublishedDraft) {item.uploadStatus="unknown";item.phase="unknown";item.error=stat.error?stat.error:Error{"publication_unknown",putgd::strings::resident::operation_service::a_file_with_name_already(),{}};if(!commit(item,index))return;break;}
   if(op.settings.collisionPolicy=="skip") {item.uploadStatus="skipped";if(!commit(item,index))return;break;}
   if(op.settings.collisionPolicy!="rename") {item.uploadStatus=undone;item.error={"precondition_changed",putgd::strings::resident::operation_service::couldnt_replace_the_existing_file(),{}};if(!commit(item,index))return;break;}
   // The last attempt has no upload left, so no replacement name is looked for.
   if(attempts==31) {item.uploadStatus=undone;item.error={"collision_exhausted",putgd::strings::resident::operation_service::name_attempts_exhausted(),{}};commit(item,index);break;}
   NameCheck check;
   // #1729: a short random name can be taken too; draw again while the check confirms it is.
   for(int draws=0;draws<32;++draws) {
    QSet<QString> taken;{std::lock_guard items(itemsMutex);taken=otherCandidates(op.items,index);}
    item.candidate=renamedAwayFrom(op.settings,item.candidate,capabilities.maximumNameBytes,taken);item.objectReference={};item.concurrencyToken={};item.condition="absent";item.uploadStatus="stored";item.phase="preflight";if(!commit(item,index))return;
    check=storageRequest<NameCheck>([&](auto cb) {provider->checkName(op.destination,item.candidate,cb,cancel);});
    if(cancel->load()||check.error||check.status!="present")break;
   }
   if(cancel->load()) {item.uploadStatus=undone=="unknown"?undone:QStringLiteral("cancelled");item.phase="cancelled";item.error=recoveryError("cancelled", putgd::strings::resident::operation_service::cancelled_checking_an_unused_file(), strings::resident::recovery::retry(), {});commit(item,index);break;}
   if(check.status!="absent"||check.error||check.objectReference.isEmpty()) {item.uploadStatus=undone;item.error=check.status=="present"&&!check.error?Error{"collision_exhausted",putgd::strings::resident::operation_service::every_generated_file_name_was(),{}}:Error{"existence_unknown",putgd::strings::resident::operation_service::couldnt_check_whether_the_renamed(),{}};if(!commit(item,index))return;break;}item.objectReference=check.objectReference;if(!commit(item,index))return;
   guard.unlock();lock=objectLock(op.destination,item.objectReference,item.candidate);guard=std::unique_lock<std::timed_mutex>(*lock);
  }
 };
 op.phase="uploading";
 std::vector<std::thread> workers;
 for(int index=0;index<op.items.size()&&persisted;++index) {
  OperationItem item;{std::lock_guard lock(itemsMutex);item=op.items[index];}
  if(terminalUpload(item.uploadStatus)||item.uploadStatus=="failed"||!sendable(item,encrypting))continue;
  if(job.cancelled->load()) {op.cancelled=true;break;}
  const auto cancel=itemCancellation(op.id,item.artifact.id);
  // Waiting for a slot: the operation reads as queued until one of its files transfers.
  {std::lock_guard lock(itemsMutex);item.phase="queued";op.items[index]=item;bool transferring=false;for(const auto& other:std::as_const(op.items))transferring=transferring||QStringList{"uploading","finalizing","preparing"}.contains(other.phase);if(!transferring)op.phase="queued";observe(op.publicJson());}
  const bool admitted=uploadSlots_.acquire(op.id,[&job,cancel]{return job.cancelled->load()||cancel->load();});
  {std::lock_guard lock(itemsMutex);op.phase="uploading";}
  if(!admitted) {
   if(job.cancelled->load()) {op.cancelled=true;break;}
   // An unknown item cancelled before its retry began is still unknown, with its own error.
   if(item.uploadStatus!="unknown"){item.uploadStatus="cancelled";item.error=recoveryError("cancelled", putgd::strings::resident::operation_service::upload_cancelled_before_it_started(), strings::resident::recovery::retry(), {});}item.phase="cancelled";commit(item,index);continue;
  }
  if(!parallel) {transfer(index,cancel);uploadSlots_.release(op.id);continue;}
  workers.emplace_back([&,index,cancel]{transfer(index,cancel);uploadSlots_.release(op.id);});
 }
 for(auto& worker:workers)worker.join();
 forgetItemCancellations(op.id);
 if(!persisted)return op;
 // Persist the uploaded receipt before the separate sharing mutation. Sharing
 // failure leaves an uploaded file and resumes only the link step on explicit retry.
 for(int index=0;index<op.items.size();++index) {
  auto& item=op.items[index];
  if(item.uploadStatus!="uploaded"||job.cancelled->load())continue;
  if(!capabilities.sharing)continue;
  auto lock=objectLock(item.receipt.destination,item.receipt.objectReference,{});std::unique_lock guard(*lock);
  const auto current=store.detail(item.artifact.id);
  if(current.contains("shareStatus")){item.shareStatus=current["shareStatus"].toString();item.shareIntent=current["shareIntent"].toString();item.shareIntentOptions=current["shareIntentOptions"].toObject();item.receipt=StorageReceipt::fromJson(current["receipt"].toObject());}
  // A file deleted, replaced or changed at the destination since its upload gets no link (#1496).
  // The durable item state stands in when the History row was cleared.
  if(!OperationItem::shareableRemote(current.contains("remoteStatus")?current["remoteStatus"].toString():item.remoteStatus))continue;
  if(!QStringList{"not_requested","unknown"}.contains(item.shareStatus)&&!(QStringList{"private","failed"}.contains(item.shareStatus)&&item.shareIntent=="create"))continue;
  if(publicationMode=="private"&&item.shareStatus!="unknown"&&item.shareIntent!="create"){item.shareStatus="private";if(!saveItem(item))return op;continue;}
  if(!item.receipt.directUrl.isEmpty())continue;
  // An uncertain share is inspected first. On the user's Retry, an inspection that
  // finds the file unshared while the create intent is still kept goes on to make
  // that link in the same run, through the same ownership checks as any create
  // (#1399). A found link is reported, never made twice; a changed or missing file
  // ends the step. A revoke clears the intent, so it is never repeated here, and a
  // new operation (`job.acquire`) never inspects.
  // Nextcloud (#1872): the share ID an earlier step recorded goes with each request, as the last step left it.
  auto carried=HistoryService::recordedShare(item.receipt,current.value("shareProgress").toObject(),QString());
  for(QString action=item.shareStatus=="unknown"?"inspect":"create";!action.isEmpty();) {
   // Pure progress phase; store.saveSharing() below durably records the running share intent before provider->share() (#3259).
   op.phase="sharing";item.phase="sharing";observe(op.publicJson());
   const auto shareId=uuid();
   // A diagnostics package's share link expires (#123).
   const auto options=op.action==diagnosticsAction&&item.shareIntentOptions.isEmpty()?QJsonObject{{"expirationDays",diagnosticsShareDays}}:item.shareIntentOptions;
   QJsonObject doc{{"id",shareId},{"historyId",item.artifact.id},{"action",action},{"state","running"},{"status","pending"},{"receipt",item.receipt.toJson()},{"progress",carried},{"options",options}};
   if(auto e=refused(store.saveSharing(doc))){item.error=e;op.advance(OperationState::Partial);saveItem(item);return op;}
   const auto path=root_+"/history.sqlite";
   auto checkpoint=[path,&doc,refused](const QJsonObject& progress,std::function<void(Error)> ack){
    auto proposed=doc;proposed["progress"]=progress;HistoryStore durable(path);const auto e=refused(durable.saveSharing(proposed));if(!e)doc=std::move(proposed);ack(e);
   };
   ShareRequest request{shareId,doc["action"].toString(),item.receipt,doc["options"].toObject(),doc["progress"].toObject(),job.cancelled};
   auto result=storageRequest<ShareResult>([&](auto cb){provider->share(request,checkpoint,cb);});
   if(!shareResultMatchesReceipt(result,item.receipt)){result.status="unknown";result.receipt=item.receipt;result.receipt.directUrl.clear();result.expiresAt.clear();result.error={"share_identity_changed",putgd::strings::resident::failure::share_identity(),{}};}
   if(result.status!="shared")result.receipt.directUrl.clear();
   item.receipt=result.receipt;item.shareStatus=result.status;item.phase=result.status;item.error=result.error;
   {auto fields=itemFields(op,item);fields["action"]=request.action;fields["status"]=result.status;if(result.error)fields["error"]=logging::errorFields(result.error);logging::write(providerLog(op.destination.providerId),result.status=="shared"||result.status=="private"?QtInfoMsg:QtWarningMsg,"Sharing finished",fields);}
   doc["state"]="completed";doc["status"]=result.status;doc["receipt"]=result.receipt.toJson();doc["progress"]=result.progress;doc["error"]=result.error.toJson();
   if(!result.expiresAt.isEmpty())doc["expiresAt"]=result.expiresAt;
   // What this step left is what the next one starts from: a share ID it found gone is gone.
   carried=HistoryService::recordedShare(item.receipt,result.progress,QString());
   if(auto e=refused(store.saveSharing(doc))){
    item.error=e;op.advance(OperationState::Partial);
    QPointer<OperationService> owner(this);QMetaObject::invokeMethod(this,[owner,doc,e]{if(owner)emit owner->sharingStopped(doc,e);},Qt::QueuedConnection);
    return op;
   }
   const auto committed=store.sharing(shareId);if(result.status=="shared"||result.status=="revoked"||result.status=="changed"){item.shareIntent.clear();item.shareIntentOptions={};}else if(committed["action"]=="create"){item.shareIntent="create";item.shareIntentOptions=committed["options"].toObject();}
   if(auto e=shorten(item,index)){op.error=e;op.advance(OperationState::Failed);return op;}
   if(!saveItem(item))return op;
   action=action=="inspect"&&!job.acquire&&result.status=="private"&&item.shareIntent=="create"&&!job.cancelled->load()?"create":QString{};
  }
 }
 op.cancelled=op.cancelled||job.cancelled->load();
 // #2179: an SFTP page attempt that left a partial file the server didn't confirm removed is remembered on the page,
 // whatever a later attempt does (a renamed Retry uploads elsewhere): that path may still hold the start of the page.
 for(auto& item:op.items)if(item.isPage()&&item.error.details.value("cleanup").toString()==QLatin1String("unconfirmed")){
  const auto path=item.error.details.value("path").toString();auto partials=item.page.value("partials").toArray();
  if(!path.isEmpty()&&!partials.contains(QJsonValue(path))){partials.append(path);item.page["partials"]=partials;}
 }
 bool partial=false;for(const auto& item:std::as_const(op.items)) if(item.uploadStatus=="failed"||item.uploadStatus=="unknown"||item.uploadStatus=="cancelled"||item.shareStatus=="failed"||item.shareStatus=="unknown"||item.shareStatus=="changed"||item.shareIntent=="create")partial=true;
 op.advance(op.cancelled?OperationState::Cancelled:partial?OperationState::Partial:OperationState::Completed);
 op.phase=op.stateName();return finalizeRun();
}
// Lets the destination's provider get ready while the operation's content is still being
// chosen, captured or copied. What it readied and the operation never used ends with it.
void OperationService::anticipate(const Operation& op,bool final) {
 // #2079: an encrypted request contacts its destination only once it is encrypted, so one that can't
 // be encrypted reaches nothing at all; it gives up the warm-up. Where Encrypt can still be turned on
 // later (a sensitive text check's editor), the warm-up waits for enqueue(), when the choice is final.
 // Where it can't (the editor refuses On where the toggle's answer is neither available nor a
 // check to pass first: Proton Drive, a private upload), the warm-up starts now, overlapping the capture.
 if(encryptWanted(op))return;
 if(!final&&op.settings.sensitiveTextCheck){
  const auto options=encryptOptions(op);
  if(options["available"].toBool()||options["checkRequired"].toBool())return;
 }
 if(const auto provider=providers_.find(op.destination.providerId))if(auto ready=provider->anticipate(op.destination))anticipated_.insert(op.id,std::move(ready));
}
namespace {
Error settlingError() {return {"operation_settling",putgd::strings::resident::operation_service::previous_attempt_is_still_finishing(),{}};}
}
void OperationService::releaseActive(const QString& id) {
 {std::lock_guard lock(encryptHooksMutex_);encryptChoices_.remove(id);encryptOpen_.remove(id);}
 destinationChoices_.remove(id);
 checkPassphrases_.remove(id);
 anticipated_.remove(id);
 releasePagePins(id);
 // Durable completion and source drain can arrive in either order. Retain the
 // bounded operation slot until both have happened; never unlock a live helper.
 if(preparedOwners_.contains(id))finishedPrepared_.insert(id);
 else {active_.remove(id);settled(id);}
}
// Settling: the slot is still held, but the outcome is out. finish() has started, or the worker has already
// stored and published the final state (run() saves it before finish() runs).
bool OperationService::settling(const QString& id) const {
 if(!active_.contains(id))return false;
 if(finishing_.contains(id))return true;
 std::lock_guard lock(observationsMutex_);const auto live=observations_.constFind(id);
 return live!=observations_.cend()&&!(*live)["state"].toString().isEmpty()&&!Operation::activeState((*live)["state"].toString());
}
void OperationService::settled(const QString& id) {
 if(finishing_.remove(id)){emit changed(id);emit observationsChanged();}
}
// Imgur with no browser put.gd can drive (none installed, or only one it can't, such as a Flatpak without network access): the upload is handed to the person.
// The image goes on the clipboard and imgur.com's upload page opens in their default browser, once, for the first
// such file of the upload. Nothing is uploaded by put.gd.
void OperationService::handOff(const Operation& op) {
 for(const auto& item:op.items){
  const QUrl page(item.error.details.value("handoff").toString());
  if(item.error.code!="imgur_browser_missing"||page!=QUrl(QStringLiteral("https://imgur.com/upload")))continue;
  // The page opens once the clipboard has the image (or couldn't take it): the person pastes it there. Only while
  // this upload's own action is still the newest, so a newer copy is never replaced.
  QPointer<OperationService> owner(this);
  const auto open=[owner,page,id=op.id](bool copied){
   if(!owner)return;
   logging::info(logOperation(),"Upload handed to the browser",{{"operationId",id},{"copied",copied}});
   emit owner->browserHandoff(page,copied);
  };
  QFile file(item.artifact.path);
  if(!file.open(QIODevice::ReadOnly)||file.size()>op.settings.limits.pendingImageBytes){open(false);return;}
  CopyPayload payload;
  const auto bytes=file.read(op.settings.limits.pendingImageBytes+1);
  if(bytes.startsWith("\x89PNG\r\n\x1a\n")){payload.kind="image";payload.encodedImage=bytes;}
  else{payload.kind="files";payload.files={item.artifact.path};}
  // Only while this upload's action is still the newest and nobody copied anything else since it started.
  const auto ticket=op.invocation;const auto revision=op.clipboardRevision;
  deliverCopy(payload,[open](Error error){open(!error);},[this,ticket,revision]{return ticket!=0&&ticket==invocation_&&revision==source_.clipboardRevision();});
  return;
 }
}
void OperationService::finish(Operation op,JsonReply reply,bool alreadySaved) {
 emit uploadSettled(op);
 // #2179: a composer page cancelled before it was built (its check queued or running, or waiting to build) gets its
 // draft back like Cancel at its check; returnPageDraft does it once.
 if(op.action==pageAction&&op.cancelled&&!op.items.isEmpty()&&op.items.first().page.value("file").toObject().isEmpty())returnPageDraft(op);
 // #2179: the page job has ended: cleanup may take its sources again.
 releasePagePins(op.id);
 sensitiveModes_.remove(op.id);
 if(scrollEditorReleases_.contains(op.id))scrollEditorReleases_.take(op.id)();
 anticipated_.remove(op.id);clipboardImports_.remove(op.id);pumpCopies();
 finishing_.insert(op.id);
 const auto beforeCopy=op.copyStatus;const auto beforePhase=op.phase;
 // Its link is copied only when asked for (diagnostics.bundle copyLink).
 if(op.action==diagnosticsAction&&op.copyStatus=="pending")op.copyStatus="suppressed";
 styledEdits_.remove(op.id);
 if(editingId_==op.id){if(editor_)editor_->cancel();editor_.reset();editingId_.clear();}
 op.phase=op.stateName();
 if(selectingId_==op.id&&!preparedOwners_.contains(op.id))selectingId_.clear();
 if((op.cancelled||op.state()==OperationState::Failed||op.state()==OperationState::Interrupted)&&op.copyStatus=="pending")op.copyStatus="no_result";
 const bool needSave=!alreadySaved||op.copyStatus!=beforeCopy||op.phase!=beforePhase;
 // Only a failed outcome write marks the operation; reading the saved row back is not a write (#1579).
 const auto path=databasePath();background([path,op,needSave,failReadback=failFinalReadbackForTesting_](Error& e) {HistoryStore store(path);if(needSave){e=store.saveOperation(op);if(e)return QJsonObject{{"writeFailed",true}};}if(failReadback){e={"history_io",putgd::strings::resident::operation_service::synthetic_readback_failure(),{}};return QJsonObject{};}return store.operation(op.id,&e).toJson();},[this,id=op.id,reply](Error e,QJsonObject document) {
  if(e.code=="history_io"&&document["writeFailed"].toBool())rememberUnsavedHistory(id);
  clearObservation(id);emit changed(id);emit observationsChanged();
  if(e) {logging::error(logHistory(),"Cannot record the operation result",{{"operationId",id},{"error",logging::errorFields(e)}});abandonUploadCopies(id);releaseActive(id);if(reply)reply(e,{});return;}
  const auto op=Operation::fromJson(document);
  {
   QJsonObject fields{{"operationId",op.id},{"action",op.action},{"state",op.stateName()},{"provider",op.destination.providerId},{"items",op.items.size()},{"byteCount",artifactBytes(op)}};
   const auto created=QDateTime::fromString(op.created,Qt::ISODateWithMs);if(created.isValid())fields["durationMs"]=created.msecsTo(QDateTime::currentDateTimeUtc());
   QJsonObject outcomes;for(const auto& item:op.items)outcomes[item.uploadStatus]=outcomes[item.uploadStatus].toInt()+1;fields["uploadStatus"]=outcomes;
   if(op.error)fields["error"]=logging::errorFields(op.error);
   QJsonArray failures;for(const auto& item:op.items)if(item.error)failures.append(QJsonObject{{"itemId",item.artifact.id},{"uploadStatus",item.uploadStatus},{"error",logging::errorFields(item.error)}});
   if(!failures.isEmpty())fields["itemErrors"]=failures;
   logging::write(logOperation(),op.state()==OperationState::Completed||op.state()==OperationState::Cancelled?QtInfoMsg:QtWarningMsg,"Operation finished",fields);
  }
  if(!op.active())handOff(op);
  if(!op.active())if(auto watcher=finishWatchers_.take(id))watcher(op);
  if(uploadCopies_.contains(id)){if(!op.active())queuePosters(op);finishUploadCopies(op,reply);return;}
  if(op.cancelled||op.state()==OperationState::Failed||op.state()==OperationState::Interrupted||op.action==diagnosticsAction) {if(!op.active())queuePosters(op);emit outcome(op.publicJson());emit resultReady(op.id);releaseActive(op.id);if(reply)reply({},op.publicJson());return;}
  performCopy(op,false,[this,op,id=op.id,reply](Error error,QJsonObject result) {if(!op.active())queuePosters(op);releaseActive(id);if(reply)reply(error,result);});
 });
}

void OperationService::queuePosters(const Operation& op) {
 if(op.settings.previewCacheBytes<=0)return;
 for(const auto& item:op.items) {
  const bool deferredImage=item.artifact.category=="images"&&item.uploadStatus=="local_only";
  if((item.artifact.category!="videos"&&!deferredImage)||!item.artifact.previewPath.isEmpty())continue;
  if(std::any_of(posterQueue_.cbegin(),posterQueue_.cend(),[&](const PosterTask& task){return task.itemId==item.artifact.id;}))continue;
  PosterTask task;task.operationId=op.id;task.itemId=item.artifact.id;task.keep=op.settings.keepHistoryThumbnails;task.highResolution=op.settings.highResolutionPreviews;task.budget=op.settings.previewCacheBytes;task.maximumPixels=op.settings.limits.imagePixels;task.allCores=op.settings.unhingedMode;task.waiting.start();
  posterQueue_.append(std::move(task));
 }
 pumpPosters();
}
void OperationService::makePreview(const QString& id,JsonReply reply,bool retry) {
 if(!ready_){reply(notReadyError(),{});return;}
 if(stopping_){reply({"cancelled",putgd::strings::resident::failure::shutting_down(),{}},{});return;}
 const auto snapshot=settings_.snapshot();
 if(snapshot.previewCacheBytes<=0){reply({"previews_disabled",putgd::strings::resident::operation_service::thumbnails_are_turned_off_raise(),{}},{});return;}
 if(retry)previewFailures_.remove(id);
 if(const auto failed=previewFailures_.find(id);failed!=previewFailures_.end()){reply(failed.value(),{});return;}
 // Asked for again (or already queued after its operation): answer both when it is made.
 for(auto& task:posterQueue_)if(task.itemId==id&&task.onDemand){task.replies.append(std::move(reply));return;}
 const auto onDemand=std::count_if(posterQueue_.cbegin(),posterQueue_.cend(),[](const PosterTask& task){return task.onDemand;});
 if(onDemand>=maximumQueuedPreviews){reply({"preview_busy",putgd::strings::resident::operation_service::other_previews_are_still_loading(),{}},{});return;}
 PosterTask task;task.itemId=id;task.onDemand=true;task.keep=snapshot.keepHistoryThumbnails;task.highResolution=snapshot.highResolutionPreviews;task.budget=snapshot.previewCacheBytes;task.maximumPixels=snapshot.limits.imagePixels;task.allCores=snapshot.unhingedMode;task.waiting.start();task.replies.append(std::move(reply));
 // Ahead of after-operation posters, behind earlier selections; an
 // after-operation task for the same item becomes this one.
 posterQueue_.removeIf([&](const PosterTask& queued){return queued.itemId==id;});
 const auto position=std::find_if(posterQueue_.begin(),posterQueue_.end(),[](const PosterTask& queued){return !queued.onDemand;});
 posterQueue_.insert(position,std::move(task));
 pumpPosters();
}
void OperationService::pumpPosters() {
 if(posterRunning_||posterQueue_.isEmpty()||stopping_)return;
 auto task=posterQueue_.takeFirst();
 // The reply deadline counts from the request: a selection that waited this
 // long behind other previews is answered instead of decoded.
 if(task.onDemand&&task.waiting.elapsed()>maximumPreviewWaitMs){settlePreview(task,{"preview_busy",putgd::strings::resident::operation_service::other_previews_are_still_loading(),{}},{});pumpPosters();return;}
 posterRunning_=true;const auto path=databasePath(),root=root_;const auto cancelled=shutdownCancel_;
 background([path,root,task,cancelled](Error& e) {
  QElapsedTimer clock;clock.start();
  HistoryStore store(path);e=store.error();if(e)return QJsonObject{};
  auto operationId=task.operationId;
  if(operationId.isEmpty()){const auto record=store.detail(task.itemId,&e);if(e)return QJsonObject{};operationId=record["operationId"].toString();}
  auto op=store.operation(operationId,&e);if(e){if(e.code=="operation_not_found")e={"preview_source_missing",putgd::strings::resident::operation_service::the_stored_file_is_no(),{}};return QJsonObject{};}
  const auto found=std::find_if(op.items.cbegin(),op.items.cend(),[&](const OperationItem& item){return item.artifact.id==task.itemId;});
  if(found==op.items.cend()){e={"history_not_found",putgd::strings::resident::operation_service::history_record_not_found(),{}};return QJsonObject{};}
  const auto& item=*found;const auto category=item.artifact.category;
  if(category!="videos"&&category!="images"){e={"preview_unsupported",putgd::strings::resident::operation_service::previews_are_made_images_videos(),{}};return QJsonObject{};}
  QJsonObject result{{"id",task.itemId},{"operationId",operationId}};
  const auto cached=item.artifact.previewPath;
  if(!cached.isEmpty()&&(QFileInfo(cached).exists()||QFileInfo(cached).isSymLink())){
   const QFileInfo file(cached);QImageReader reader(cached,"png");reader.setAutoDetectImageFormat(false);const auto size=reader.size();
   if(!file.isSymLink()&&file.size()<=8*1024*1024&&size.isValid()&&qint64(size.width())*size.height()<=16000000&&!reader.read().isNull()){result["state"]="ready";result["previewPath"]=cached;return result;}
   // Only this item's cache entry belongs to us; never remove a source or a foreign path.
   const auto expected=QDir(root+"/previews").absoluteFilePath(task.itemId+".png");
   if(QUuid(task.itemId).isNull()||QDir::cleanPath(file.absoluteFilePath())!=QDir::cleanPath(expected)||file.isSymLink()||QFileInfo(file.path()).isSymLink()||file.canonicalFilePath()==QFileInfo(item.artifact.path).canonicalFilePath()||file.canonicalFilePath()==QFileInfo(item.local.path).canonicalFilePath()||!QFile::remove(cached)){e={"preview_cache_invalid",putgd::strings::resident::operation_service::the_cached_preview_is_invalid(),{}};return QJsonObject{};}
  }
  if(op.active()){e={"operation_active",putgd::strings::resident::operation_service::the_preview_will_be_ready(),{}};return QJsonObject{};}
  // The retained artifact, or else the local copy when it is still the same file.
  Artifact source=item.artifact;QString from;
  const auto hold=ArtifactStore::reserveDisk(root,category=="images"?source.bytes:1);
  if(!hold){e={"preview_paused",strings::resident::history_service::preview_paused(),{}};return QJsonObject{};}
  QTemporaryDir temp(root+"/.preview-XXXXXX");
  if(!temp.isValid()){e={"preview_failed",strings::resident::operation_service::the_image_preview_could_not(),{}};return QJsonObject{};}
  const auto snapshot=category=="images"?temp.filePath("original"):QString{};
  e=sameFile(source,cancelled,maximumPreviewVerifyMs,snapshot);
  if(!e)from="artifact";
  else if(e.code=="preview_source_missing"&&item.local.status=="saved"&&!item.local.path.isEmpty()){
   source.path=item.local.path;
   e=sameFile(source,cancelled,maximumPreviewVerifyMs,snapshot);
   if(!e)from="local";
  }
  if(e)return QJsonObject{};
  if(!snapshot.isEmpty())source.path=snapshot;
  ArtifactStore artifacts(root+"/artifacts");Error failure;QString made;
  if(category=="videos")made=artifacts.poster(source,task.budget,task.maximumPixels,cancelled,&failure,task.allCores,task.keep);
  else if(!cancelled->load()){made=artifacts.preview(source,task.budget,task.maximumPixels,task.highResolution,task.keep);if(made.isEmpty())failure={"preview_failed",putgd::strings::resident::operation_service::the_image_preview_could_not(),{}};}
  else failure={"cancelled",putgd::strings::resident::operation_service::preview_cancelled(),{}};
  if(made.isEmpty()){e=failure;return QJsonObject{};}
  result["state"]="made";result["previewPath"]=made;result["source"]=from;result["elapsedMs"]=double(clock.elapsed());
  e=store.attachPreview(task.itemId,made);
  result["stored"]=!e;return e?QJsonObject{}:result;
 },[this,task](Error e,QJsonObject result) {
  posterRunning_=false;settlePreview(task,e,result);pumpPosters();
 });
}
void OperationService::settlePreview(const PosterTask& task,Error e,QJsonObject result) {
 QJsonObject fields{{"itemId",task.itemId},{"onDemand",task.onDemand},{"waitedMs",double(task.waiting.elapsed())}};
 if(!task.operationId.isEmpty())fields["operationId"]=task.operationId;
 if(e) {
  // A selection that failed is retried only after a restart. An
  // after-operation failure gets one more try when History selects the item,
  // and the transient refusals are never remembered.
  if(task.onDemand&&!QStringList{"cancelled","preview_busy","preview_paused","operation_active","initializing"}.contains(e.code)){if(previewFailures_.size()>=4096)previewFailures_.clear();previewFailures_.insert(task.itemId,e);}
  fields["error"]=logging::errorFields(e);logging::info(logHistory(),"No preview",fields);
 } else {
  for(const auto& key:{"operationId","state","source","elapsedMs","stored"})if(result.contains(key))fields[key]=result[key];
  logging::info(logHistory(),"Preview",fields);
  if(result["state"]=="made")emit changed(result["operationId"].toString());
 }
 for(const auto& reply:task.replies)reply(e,e?QJsonObject{}:result);
}
void OperationService::recent(JsonReply reply) {const auto path=databasePath();const int limit=settings_.snapshot().recentActivityLimit;background([path,limit](Error& e) {HistoryStore store(path);return QJsonObject{{"operations",store.recent(limit,&e)}};},[this,reply](Error e,QJsonObject data){auto values=data["operations"].toArray();for(qsizetype i=0;i<values.size();++i)values[i]=currentObservation(values[i].toObject());data["operations"]=values;reply(e,data);});}
void OperationService::inspect(const QString& id,JsonReply reply) {
 // A Copy image operation is never journaled (#2178): it is answered from memory.
 if(QJsonObject record;inspectImageCopy(id,record)){reply({},record);return;}
 const auto path=databasePath();background([path,id](Error& e) {HistoryStore store(path);return store.operation(id,&e).publicJson();},[this,reply](Error e,QJsonObject data){reply(e,currentObservation(data));});}
void OperationService::cancel(const QString& id,JsonReply reply,const QString& itemId) {
 if(!itemId.isEmpty()) {
  // One file of an active batch: waiting stops at once, a running transfer is
  // cancelled like an operation's, and the other files continue.
  if(!active_.contains(id)){reply({"operation_inactive",putgd::strings::resident::operation_service::only_an_active_operations_files(),{}},{});return;}
  itemCancellation(id,itemId)->store(true);uploadSlots_.wake();
  reply({},{{"operationId",id},{"itemId",itemId},{"cancellationRequested",true},{"effect",putgd::strings::resident::operation_service::only_file_stops_already_sent()}});return;
 }
 // A recording session lives in the recording service, not the upload queue:
 // cancelling its operation ends the capture or review and discards the clip.
 if(scroll_&&scroll_->activeId()==id){scroll_->command("cancel",{{"id",id}},std::move(reply));return;}
 // A text operation ends in its service, which also stops a running helper.
 // Copy image (#2178): the selector closes and nothing is copied.
 if(imageCopy_&&imageCopy_->op.id==id){imageCopy_->cancel->store(true);if(!imageCopy_->delivered)source_.cancelAcquisition();
  // A native copy of this image still being transferred (GNOME's chunked copy) is told to stop before it commits.
  if(imageCopy_->nativeCopy)source_.invalidateCopyEligibility();reply({},{{"operationId",id},{"cancellationRequested",true},{"effect",imageCopy_->delivered?putgd::strings::resident::operation_service::nothing_is_copied_unless_the():putgd::strings::resident::operation_service::the_selection_ends_nothing_is()}});return;}
 if(QJsonObject record;inspectImageCopy(id,record)){reply({"operation_inactive",putgd::strings::resident::operation_service::copy_image_operation_has_already(),{{"state",record.value("state")}}},{});return;}
 if(text_&&text_->activeId()==id){text_->cancel(id,[](Error,QJsonObject){});reply({},{{"operationId",id},{"cancellationRequested",true},{"effect",putgd::strings::resident::operation_service::text_recognition_stops_nothing_is()}});return;}
 if(recording_&&recording_->activeId()==id){recording_->command("cancel",{{"id",id}},[reply,id](Error error,QJsonObject){reply(error,error?QJsonObject{}:QJsonObject{{"operationId",id},{"cancellationRequested",true},{"effect",putgd::strings::resident::operation_service::the_recording_its_working_clip()}});});return;}
 if(active_.contains(id)) {active_[id]->store(true);{std::lock_guard lock(itemCancelsMutex_);for(const auto& flag:itemCancels_.value(id))flag->store(true);}uploadSlots_.wake();interruptUploadCopy(id);if(selectingId_==id)source_.cancelAcquisition();if(editingId_==id&&editor_)editor_->cancel();if(const auto check=checkSessions_.value(id))check->cancel();
  for(int index=0;index<checkQueue_.size();++index)if(checkQueue_[index].op.id==id){auto job=checkQueue_.takeAt(index);job.payload={};job.payloadLease.reset();job.op.cancelled=true;job.op.advance(OperationState::Cancelled);finish(job.op);break;}
  for(int index=0;index<queue_.size();++index)if(queue_[index].op.id==id){auto job=queue_.takeAt(index);discardCovered(job.replacedFiles);if(!job.originalPath.isEmpty()&&job.originalPath!="-")QFile::remove(job.originalPath);job.payload={};job.payloadLease.reset();job.op.cancelled=true;job.op.advance(OperationState::Cancelled);finish(job.op);break;}
  reply({},{{"operationId",id},{"cancellationRequested",true},{"effect",putgd::strings::resident::operation_service::already_sent_network_requests_cannot()}});return;}
 // A finished operation keeps its outcome: marking it cancelled would hide a live
 // link or a failure in History. Only a row a failed journal write left active is.
 const auto path=databasePath();background([path,id](Error& e) {HistoryStore store(path);auto op=store.operation(id,&e);if(e)return QJsonObject{};if(!op.active()){e={"operation_inactive",putgd::strings::resident::operation_service::upload_has_already_finished_cant(),{{"state",op.stateName()}}};return QJsonObject{};}op.cancelled=true;op.advance(OperationState::Cancelled);op.phase="cancelled";for(auto& item:op.items)item.phase=item.uploadStatus;e=store.saveOperation(op);return op.publicJson();},reply);
}
namespace {
Error unsavedHistoryError() {return {"history_io",putgd::strings::resident::operation_service::couldnt_save_uploads_result_to(),{}};}
}
void OperationService::rememberUnsavedHistory(const QString& id) {
 unsavedHistory_.insert(id);
 if(!unsavedHistoryNotified_){unsavedHistoryNotified_=true;emit historyResultsUnsaved();}
}
void OperationService::retry(const QString& id,JsonReply reply,bool sharingOnly) {
 // Its saved row is stale until a restart recovers it: retrying from it could upload again (#1579).
 if(unsavedHistory_.contains(id)){reply(unsavedHistoryError(),{});return;}
 // This operation's own state answers first: a Retry refused as settling or busy is never queued behind cleanup or
 // turned into queue_full (#1578).
 if(active_.contains(id)) {reply(settling(id)?settlingError():Error{"operation_busy",putgd::strings::resident::operation_service::upload_is_already_running(),{}},{});return;}
 // #2079: Forget key is writing this operation's record; a Retry now could put the key back.
 if(held_.contains(id)){reply({"operation_busy",putgd::strings::resident::operation_service::history_is_changing_upload_again(),{}},{});return;}
 if(cleanupInProgress_&&automaticCleanup_){cleanupStop_->store(true);afterCleanup_.append([this,id,reply,sharingOnly]{retry(id,reply,sharingOnly);});return;}
 if(cleanupInProgress_){reply({"cleanup_busy",putgd::strings::resident::operation_service::temporary_files_are_being_cleared(),{}},{});return;}
 if(!ready_) {reply(notReadyError(),{});return;}
 const auto limits=settings_.snapshot().limits;if(active_.size()>=limits.pendingOperations+limits.concurrentUploads) {reply({"queue_full",putgd::strings::resident::failure::action_limit(),{}},{});return;}
 auto reserved=std::make_shared<std::atomic_bool>(false);active_.insert(id,reserved);const auto path=databasePath();background([path,id](Error& e) {HistoryStore store(path);return store.operation(id,&e).toJson();},[this,reply,id,reserved,path,sharingOnly](Error e,QJsonObject doc) {
  if(e) {active_.remove(id);reply(e,{});return;}auto op=Operation::fromJson(doc);if(op.items.isEmpty()) {active_.remove(id);reply({"artifact_missing",putgd::strings::resident::operation_service::the_local_file_upload_is(),{}},{});return;}
  auto provider=providers_.find(op.destination.providerId);const bool sharing=provider&&provider->capabilities(op.destination).sharing;auto mode=routeOf(op).publicationMode;if(mode=="default"&&provider)mode=provider->defaultPublicationMode(op.destination);
  // The whole operation is checked here, not the History rows a client happened to load.
  if(sharingOnly)for(const auto& i:std::as_const(op.items))if(!terminalUpload(i.uploadStatus)){active_.remove(id);reply({"retry_would_upload",putgd::strings::resident::operation_service::a_file_in_batch_still(),{{"itemId",i.artifact.id}}},{});return;}
  bool pending=false;for(const auto& i:std::as_const(op.items))if(!terminalUpload(i.uploadStatus)||(sharing&&i.uploadStatus=="uploaded"&&(i.shareStatus=="unknown"||(i.shareStatus=="private"&&i.shareIntent=="create")||(mode=="share"&&(i.shareStatus=="not_requested"||(i.shareStatus=="failed"&&i.shareIntent=="create"))))))pending=true;
  if(!pending) {active_.remove(id);performCopy(op,true,reply);return;}
  // Sol A27 (security): an encrypted upload that went to Other uploads is retried only with its source's passphrase rule.
  if(const auto from=op.request.value("routedFrom").toObject().value("profileId").toString();!from.isEmpty()&&op.encrypt.value("requested").toBool())
   if(auto weaker=passphraseCarried(op.settings,from,op.destination.profileId,op.encrypt.value("passphraseFrom").toString()=="request")){active_.remove(id);reply(weaker,{});return;}
  // #2406: the destination's file rules (size, refused or accepted types) are checked again before any request,
  // as the first attempt's were; a file it is bound to refuse is said with the limit and where else it could go.
  if(!sharingOnly)if(auto refused=retryRefusal(op)){active_.remove(id);logging::info(logOperation(),"Retry refused by the destination's file rules",{{"operationId",id},{"code",refused.code}});reply(refused,{});return;}
  if(provider)if(auto timeout=provider->retryRequestTimeout(op.destination,settings_.snapshot().profiles.value(op.destination.profileId)))op.requestTimeoutMs=std::max(op.requestTimeoutMs.value_or(0),*timeout);
  if(!op.advance(OperationState::Stored)){active_.remove(id);reply({"operation_busy",putgd::strings::resident::operation_service::upload_is_already_running(),{}},{});return;}
  // #2179: a page that never built builds again from the same sources, which are pinned again until its job ends.
  if(op.action==pageAction&&!op.items.isEmpty()&&op.items.first().page.value("file").toObject().isEmpty()){
   // A page whose sensitive text check never finished (Cancel, or the check failed) was never checked: Retry would
   // build it unchecked. It is shared again only through Edit page.
   if(!op.items.first().page.value("checked").toBool()){active_.remove(id);reply({"page_not_checked",putgd::strings::resident::operation_service::album_wasnt_checked_sensitive_text(),{{"operationId",id}}},{});return;}
   QStringList sources;for(const auto& value:op.items.first().page.value("items").toArray()){const auto source=value.toObject().value("operationId").toString();if(!source.isEmpty()&&!sources.contains(source))sources.append(source);}
   sources.append(op.id);pinSources(sources);pagePins_.insert(op.id,sources);
  }
  // A retried part of a split request is its own request now: its siblings ended, and it notifies on its own (Sol A2).
  op.request.remove("id");op.request.remove("parts");op.request.remove("files");
  op.cancelled=reserved->load();op.error={};op.phase="queued";op.invocation=++invocation_;op.clipboardRevision=source_.clipboardRevision();op.copyStatus="pending";op.copy={};beginUploadCopies(op);
  background([path,op](Error& error){HistoryStore store(path);error=store.saveOperation(op);return QJsonObject{};},[this,reply,op,reserved,sharingOnly](Error error,QJsonObject)mutable{
   if(error){abandonUploadCopies(op.id);releaseActive(op.id);reply(error,{});return;}
   op.cancelled=reserved->load();Job job{op,{},false,reserved,{}};job.sharingOnly=sharingOnly;enqueue(std::move(job));reply({},{{"operationId",op.id},{"retryAccepted",true}});
   logging::info(logOperation(),"Retry accepted",{{"operationId",op.id},{"action",op.action},{"provider",op.destination.providerId},{"items",op.items.size()}});
  });
 });
}
void OperationService::retryLocalSave(const QString& id,JsonReply reply) {
 if(unsavedHistory_.contains(id)){reply(unsavedHistoryError(),{});return;}
 if(active_.contains(id)){reply(settling(id)?settlingError():Error{"operation_busy",putgd::strings::resident::operation_service::file_is_already_being_saved(),{}},{});return;}
 if(held_.contains(id)){reply({"operation_busy",putgd::strings::resident::operation_service::history_is_changing_upload_again(),{}},{});return;}
 if(cleanupInProgress_&&automaticCleanup_){cleanupStop_->store(true);afterCleanup_.append([this,id,reply]{retryLocalSave(id,reply);});return;}
 if(cleanupInProgress_){reply({"cleanup_busy",putgd::strings::resident::operation_service::temporary_files_are_being_cleared(),{}},{});return;}
 if(!ready_){reply(notReadyError(),{});return;}
 const auto limits=settings_.snapshot().limits;
 if(active_.size()>=limits.pendingOperations+limits.concurrentUploads){reply({"queue_full",putgd::strings::resident::failure::action_limit(),{}},{});return;}
 active_.insert(id,std::make_shared<std::atomic_bool>(false));
 // A local retry keeps its durable result; only its live observation is active.
 observe({{"id",id},{"state","running"},{"phase","saving_local"},{"created",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}});
 emit observationsChanged();
 const auto path=databasePath();
 background([this,path,id](Error& e) {
  HistoryStore store(path);auto op=store.operation(id,&e);if(e)return QJsonObject{};
  ArtifactStore artifacts(root_+"/artifacts");
  for(auto& item:op.items)if(item.local.status!="saved") {
   if(auto error=artifacts.verify(item.artifact)){item.local.status="failed";item.local.error=error;}
   else item.local=LocalArchive::save(item.artifact,op.settings.archive);
  }
  e=store.saveOperation(op);return QJsonObject{{"operation",op.publicJson()},{"writeFailed",bool(e)}};
 },[this,id,reply](Error e,QJsonObject result) {
  // A failed read of the operation changed nothing; only a failed write of its outcome marks it (#1579).
  // The snapshot stays with the failure: the tray names the files that failed from it.
  if(e.code=="history_io"&&result["writeFailed"].toBool())rememberUnsavedHistory(id);
  const auto r=result["operation"].toObject();
  clearObservation(id);emit changed(id);emit observationsChanged();releaseActive(id);
  bool failed=bool(e);for(const auto& value:r["items"].toArray())failed=failed||value.toObject()["local"].toObject()["status"]=="failed";
  if(failed)emit operationError(id,r);
  if(!e&&!r.isEmpty())emit outcome(r);
  reply(e,r);
 });
}
void OperationService::copyResult(const QString& id,JsonReply reply) {
 // #2079: it rewrites the operation's record, which Forget key may be writing.
 if(held_.contains(id)){reply({"operation_busy",putgd::strings::resident::operation_service::history_is_changing_upload_again(),{}},{});return;}
 JsonReply pendingReply;
 if(active_.contains(id)&&!detachCompletedUploadCopies(id,pendingReply)) {reply({"operation_busy",putgd::strings::resident::operation_service::wait_action_to_finish_before(),{}},{});return;}
 auto completed=[reply,pendingReply](Error error,QJsonObject result){if(pendingReply)pendingReply(error,result);reply(error,result);};
 const auto ticket=invalidateCopyEligibility();const auto path=databasePath();
 background([path,id](Error& e) {HistoryStore store(path);return store.operation(id,&e).toJson();},[this,completed,ticket](Error e,QJsonObject doc) {if(e)completed(e,{});else performCopy(Operation::fromJson(doc),true,completed,ticket);});
}
void OperationService::performCopy(Operation op,bool explicitCopy,JsonReply reply,quint64 ticket) {
 if(explicitCopy&&ticket==0)ticket=invalidateCopyEligibility();
 const bool eligible=(explicitCopy&&ticket==invocation_)||(!explicitCopy&&(op.invocation==invocation_&&op.clipboardRevision==source_.clipboardRevision()));
 const auto path=databasePath();
 QPointer<OperationService> guarded(this);
 // `copy` carries the copy's own error and suppression guard for the
 // putgd.clipboard record (#473); the operation's error may predate the copy.
 auto record=[guarded,path,reply,explicitCopy](Operation value,QJsonObject copy={}) {if(!guarded)return;
  copy["operationId"]=value.id;copy["action"]=value.action;copy["automatic"]=!explicitCopy;copy["copyStatus"]=value.copyStatus;
  logging::write(logClipboard(),value.copyStatus=="failed"?QtWarningMsg:QtInfoMsg,explicitCopy?"Copy finished":"Automatic copy finished",copy);
  guarded->background([path,value](Error& e) mutable {HistoryStore store(path);if(const auto current=store.operation(value.id);current.items.size()==value.items.size())for(int i=0;i<value.items.size();++i)if(current.items[i].artifact.id==value.items[i].artifact.id&&value.items[i].artifact.previewPath.isEmpty()&&!current.items[i].artifact.previewPath.isEmpty())value.items[i].artifact.previewPath=current.items[i].artifact.previewPath;e=store.saveOperation(value);return value.publicJson();},[guarded,value,reply,explicitCopy,copy](Error e,QJsonObject result) {if(!guarded)return;emit guarded->changed(value.id);if(!e){if(explicitCopy)emit guarded->copyFinished(result,copy);else emit guarded->outcome(result);emit guarded->resultReady(value.id);}if(reply)reply(e,result);});};
 if(!eligible) {
  op.copyStatus="suppressed";
  record(op,{{"suppression",explicitCopy?copyGuard(false,false,"superseded",ticket,invocation_,0,0):copyGuard(false,false,"newer_action",op.invocation,invocation_,op.clipboardRevision,source_.clipboardRevision())}});return;
 }
 QStringList urls,files;QString localKind;
 for(const auto& item:std::as_const(op.items)) {if(item.linkAvailable())urls.append(linkformat::text(item,op.settings.linkFormat));if(item.uploadStatus=="local_only"&&item.local.status=="saved") {files.append(item.local.path);localKind=item.artifact.category;}}
 if(urls.isEmpty()&&files.isEmpty()) {op.copyStatus="no_result";record(op);return;}
 CopyPayload payload;
 if(!urls.isEmpty()) {payload.kind="text";payload.text=urls.join('\n');
  // The completion notice counts and names what this copy holds (#2207), also when no automatic copy was
  // recorded: one upload detached from a pending list before its own copy. A Markdown or HTML copy says so (#2180).
  // Copied and encrypted describe what the clipboard took, so they're filled in only once it has.
  op.copy={{"links",int(urls.size())},{"copied",0},{"encrypted",false}};
  if(op.settings.linkFormat!="link")op.copy["format"]=op.settings.linkFormat;}
 else {payload.kind="files";payload.files=files;}
 bool sealed=!urls.isEmpty();for(const auto& item:std::as_const(op.items))if(item.linkAvailable())sealed&=item.encrypted();
 auto suppression=std::make_shared<QJsonObject>();
 const auto completeCopy=[op,record,suppression,links=int(urls.size()),sealed](Error error) mutable {
  op.copyStatus=error?(error.code=="copy_suppressed"?"suppressed":"failed"):"copied";
  if(!error&&links>0){op.copy["copied"]=links;op.copy["encrypted"]=sealed;}
  if(error)op.error=error;
  QJsonObject copy;
  if(error){copy["error"]=logging::errorFields(error);if(error.code=="copy_suppressed")copy["suppression"]=suppression->isEmpty()?nativeCopyGuard(error):*suppression;}
  record(op,copy);
 };
 // File batches always copy URIs. Detached text/image acquisitions copy their MIME;
 // a recording (video, or an animated GIF/WebP) is a file, never a still PNG.
 if(urls.isEmpty()&&op.items.size()==1&&!op.items[0].artifact.originalFile&&op.action!=Settings::recordingActionName()&&(localKind=="images"||localKind=="text")) {
#ifdef __GLIBC__
  heapReclamationPending_=true;
#endif
  auto artifact=op.items[0].artifact;if(!QFile::exists(artifact.path))artifact.path=op.items[0].local.path;
  const auto ticket=invocation_;const auto revision=source_.clipboardRevision();auto prepared=std::make_shared<CopyPayload>();
  background([artifact,localKind,prepared](Error& e) {
   QFile file(artifact.path);
   if(!file.open(QIODevice::ReadOnly)) {e={"artifact_missing",putgd::strings::resident::operation_service::couldnt_read_the_saved_file(),{}};return QJsonObject{};}
   if(file.size()!=artifact.bytes) {e={"artifact_changed",putgd::strings::resident::operation_service::the_saved_file_changed_before(),{}};return QJsonObject{};}
   const auto bytes=file.read(artifact.bytes+1);
   if(bytes.size()!=artifact.bytes||QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())!=artifact.sha256) {
    e={"artifact_changed",putgd::strings::resident::operation_service::the_saved_file_changed_before(),{}};return QJsonObject{};
   }
   if(localKind=="images") {
    prepared->kind="image";prepared->encodedImage=bytes;
    if(!bytes.startsWith(QByteArray::fromHex("89504e470d0a1a0a")))e={"artifact_invalid",putgd::strings::resident::operation_service::couldnt_copy_the_saved_image(),{}};
   }else {prepared->kind="text";prepared->text=QString::fromUtf8(bytes);}
   return QJsonObject{};
  },[this,op,ticket,revision,record,prepared,completeCopy,suppression](Error e,QJsonObject) mutable {
   if(e) {op.copyStatus="failed";op.error=e;record(op,{{"error",logging::errorFields(e)}});return;}
   if(const auto guard=copyGuard(false,false,"newer_action",ticket,invocation_,revision,source_.clipboardRevision());!guard.isEmpty()) {op.copyStatus="suppressed";record(op,{{"suppression",guard}});return;}
   deliverCopy(*prepared,completeCopy,[this,ticket,revision,suppression]{*suppression=copyGuard(false,false,"newer_action",ticket,invocation_,revision,source_.clipboardRevision());return suppression->isEmpty();});
  });return;
 }
 deliverCopy(payload,completeCopy,[this,op,explicitCopy,ticket,suppression]{
  *suppression=explicitCopy?copyGuard(false,false,"superseded",ticket,invocation_,0,0):copyGuard(false,false,"newer_action",op.invocation,invocation_,op.clipboardRevision,source_.clipboardRevision());
  return suppression->isEmpty();
 });
}
void OperationService::copyHistoryImage(const QString& id,JsonReply reply) {
 const auto ticket=invalidateCopyEligibility();auto preparation=std::make_shared<CopyPreparationState>();preparation->revision=source_.clipboardRevision();const auto path=databasePath();auto prepared=std::make_shared<CopyPayload>();
#ifdef __GLIBC__
 heapReclamationPending_=true;
#endif
 const auto eligible=[this,ticket,preparation]{return ticket==invocation_&&preparation->revision==source_.clipboardRevision();};
 queueCopy([prepared]{return *prepared;},[reply](Error e){reply(e,{{"copied",!e}});},eligible,false,[this,path,id,prepared,eligible,preparation](std::function<void(Error)> complete) {
  if(!eligible()){complete({"copy_suppressed",putgd::strings::resident::operation_service::image_wasnt_copied_because_your(),{}});return;}
  background([path,id,prepared,preparation](Error& e) {
  HistoryStore store(path);const auto data=store.detail(id,&e);if(e)return QJsonObject{};
  const auto local=data["local"].toObject();
  if(local["status"]!="saved"||!data["mime"].toString().startsWith("image/")){e={"image_unavailable",putgd::strings::resident::operation_service::copy_image_needs_a_local(),{}};return QJsonObject{};}
  QFile file(local["path"].toString());
#ifdef Q_OS_UNIX
  const int fd=::open(QFile::encodeName(file.fileName()).constData(),O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);struct stat identity{};
  if(fd<0||::fstat(fd,&identity)||!S_ISREG(identity.st_mode)){if(fd>=0)::close(fd);e={"artifact_missing",putgd::strings::resident::operation_service::couldnt_read_the_local_copy(),{}};return QJsonObject{};}
  if(!file.open(fd,QIODevice::ReadOnly,QFileDevice::AutoCloseHandle)){::close(fd);e={"artifact_missing",putgd::strings::resident::operation_service::couldnt_read_the_local_copy(),{}};return QJsonObject{};}
#else
  if(!QFileInfo(file).isFile()||!file.open(QIODevice::ReadOnly)){e={"artifact_missing",putgd::strings::resident::operation_service::couldnt_read_the_local_copy(),{}};return QJsonObject{};}
#endif
  constexpr qint64 inputLimit=32*1024*1024;
  if(file.size()<1||file.size()>inputLimit){e={"image_limit",putgd::strings::resident::operation_service::image_is_too_large_to(),{}};return QJsonObject{};}
  const auto bytes=file.read(inputLimit+1);
  if(bytes.size()!=data["bytes"].toInteger()||QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())!=data["sha256"].toString()){e={"artifact_changed",putgd::strings::resident::operation_service::the_local_copy_of_image(),{}};return QJsonObject{};}
  // Sixteen-bit RGBA uses eight bytes per pixel; retain that precision.
  ResourceLimits limits;limits.imagePixels=16000000;limits.imageBytes=128*1024*1024;limits.maxFileBytes=129*1024*1024;
  // Generic image codecs stay in the transient GUI worker; the resident owns
  // only the bounded full-size PNG, never a preview or a persistent GUI cache.
  prepared->kind="image";
#ifdef Q_OS_UNIX
  prepared->encodedImage=ImageJob().decodePng(bytes,limits,e,preparation->cancelled);
#else
  QBuffer input;input.setData(bytes);input.open(QIODevice::ReadOnly);QImageReader reader(&input);const auto size=reader.size();
  if(!size.isValid()||qint64(size.width())*size.height()>limits.imagePixels){e={"image_limit",putgd::strings::resident::operation_service::image_is_too_large_to(),{}};return QJsonObject{};}
  const auto image=reader.read();QBuffer output(&prepared->encodedImage);output.open(QIODevice::WriteOnly);
  if(image.isNull()||image.sizeInBytes()>limits.imageBytes||!image.save(&output,"PNG")||prepared->encodedImage.size()>limits.maxFileBytes)e={"image_read",putgd::strings::resident::operation_service::couldnt_prepare_the_local_image(),{}};
#endif
  return QJsonObject{};
  },[complete,eligible,preparation](Error e,QJsonObject){if(preparation->cancelled->load()||!eligible())e={"copy_suppressed",putgd::strings::resident::operation_service::image_wasnt_copied_because_your(),{}};complete(e);});
 },{},preparation);
}
void OperationService::copyHistoryUrl(const QString& url,JsonReply reply,quint64 ticket) {if(ticket==0)ticket=invalidateCopyEligibility();if(ticket!=invocation_) {reply({"copy_suppressed",putgd::strings::resident::operation_service::link_wasnt_copied_because_another(),{}},{});return;}if(url.isEmpty()) {reply({"link_unavailable",putgd::strings::resident::operation_service::item_has_no_available_link(),{}},{});return;}CopyPayload p;p.kind="text";p.text=url;deliverCopy(p,[reply](Error e) {reply(e,{{"copied",!e}});},[this,ticket]{return ticket==invocation_;});}
void OperationService::copyHistoryQr(QByteArray png,JsonReply reply,quint64 ticket,quint64 revision) {
 if(ticket!=invocation_||revision!=source_.clipboardRevision()){reply({"copy_suppressed",putgd::strings::resident::operation_service::qr_code_wasnt_copied_because(),{}},{});return;}
 CopyPayload payload;payload.kind="image";payload.encodedImage=std::move(png);
 deliverCopy(payload,[reply](Error e){reply(e,{{"copied",!e}});},[this,ticket,revision]{return ticket==invocation_&&revision==source_.clipboardRevision();});
}
QString OperationService::albumProfile(const QString& requested,QString& from,Error& refusal) const {
 from.clear();refusal={};
 const auto snapshot=settings_.snapshot();
 auto target=requested;if(target.isEmpty()){const auto route=FileUploads::resolve(snapshot);if(route.error)return {};target=route.profileId;}
 const auto shows=[&](const QString& id){
  const auto profile=snapshot.profiles.value(id);const auto providerId=profile.value("provider").toString();const auto provider=providers_.find(providerId);
  return provider&&provider->capabilities({providerId,id,{},profile.value("settings").toObject(),profile.value("credentials").toObject()}).pageUnavailable.isEmpty();
 };
 if(!snapshot.profiles.contains(target)||!FileUploads::takesOnlySomeTypes(snapshot,providers_,target)||shows(target))return target;
 const auto link=FileUploads::followFor(snapshot,providers_,target,shows);
 if(!link.isEmpty()&&link!=target){from=target;return link;}
 refusal=FileUploads::capabilityRefusal(snapshot,providers_,target,FileUploads::Capability::Albums,false);
 return target;
}
QJsonObject OperationService::albumEntry() const {
 // The composer offers only destinations that can show a page. With destinations but none that can
 // (only Catbox or Proton Drive, say), the album actions say why instead of opening a composer that
 // can't share; with none at all the composer opens as before and asks for one. Asked of each
 // provider, never of its type's name.
 // A destination whose provider this build lacks says nothing either way.
 const auto snapshot=settings_.snapshot();
 QString reason;int asked=0;
 for(auto it=snapshot.profiles.cbegin();it!=snapshot.profiles.cend();++it){
  const auto providerId=it.value().value("provider").toString();const auto provider=providers_.find(providerId);if(!provider)continue;
  const auto unavailable=provider->capabilities({providerId,it.key(),{},it.value().value("settings").toObject(),it.value().value("credentials").toObject()}).pageUnavailable;
  if(unavailable.isEmpty())return {{"available",true}};
  if(reason.isEmpty())reason=unavailable;++asked;
 }
 if(!asked)return {{"available",true}};
 // Image-only council 2026-12-08: the default destination takes only some types and nothing it links shows albums.
 {QString from;Error refusal;albumProfile({},from,refusal);if(refusal)return {{"available",false},{"reasonCode",refusal.code},{"reason",refusal.message},{"refusal",refusal.toJson()}};}
 return {{"available",false},{"reasonCode","page_unavailable"},{"reason",asked==1?putgd::strings::resident::operation_service::add_album_destination_after(reason):putgd::strings::resident::operation_service::add_album_destination()}};
}
QJsonObject OperationService::routes() const {
 const auto snapshot=settings_.snapshot();
 QJsonObject out;
 // A routed command's entry: its destination, and what of its content that destination refuses for its type.
 const auto routed=[&](const QString& profileId,const QStringList& samples,const QString& what){
  QJsonObject entry{{"available",true}};
  if(profileId.isEmpty())return entry;
  entry["profileId"]=profileId;
  const auto profile=snapshot.profiles.value(profileId);const auto providerId=profile.value("provider").toString();
  const auto provider=providers_.find(providerId);
  if(!provider)return entry;
  const auto caps=provider->capabilities({providerId,profileId,{},profile.value("settings").toObject(),profile.value("credentials").toObject()});
  if(caps.acceptedTypes.isEmpty())return entry;
  entry["acceptedTypes"]=QJsonArray::fromStringList(caps.acceptedTypes);
  bool refused=false;for(const auto& sample:samples)if(caps.fileProblem(sample,0).code=="destination_type_unsupported")refused=true;
  if(!refused)return entry;
  const auto link=FileUploads::otherUploads(snapshot,providers_,profileId);
  if(!link.isEmpty()){entry["otherUploads"]=link;return entry;}
  const auto phrase=FileUploads::typePhrase(caps.acceptedTypes);const auto name=FileUploads::label(snapshot,profileId).left(120);
  entry["reason"]=strings::resident::file_uploads::with_recovery(destinationrules::takesEveryImage(caps.acceptedTypes)?putgd::strings::resident::operation_service::takes_images_only(name,what):putgd::strings::resident::operation_service::takes_files_only(name,phrase,what),FileUploads::recovery(name));
  entry["reasonCode"]=QStringLiteral("destination_type_unsupported");
  return entry;
 };
 const auto profileOf=[&](const QString& action){const auto route=snapshot.actions.value(action);return route.destination=="upload"?route.profileId:QString();};
 for(const auto& action:Settings::shortcutOrder()){
  if(action==Settings::shortenActionName()||action==Settings::textActionName()||action==Settings::imageCopyActionName()){out[action]=QJsonObject{{"available",true}};continue;}
  if(action==Settings::regionEncryptedActionName()){
   const auto entry=encryptedRegionEntry();QJsonObject state{{"available",entry.value("available").toBool()||entry.value("checkRequired").toBool()}};
   for(const auto* key:{"profileId","reason","reasonCode"})if(!entry.value(key).toString().isEmpty())state[key]=entry.value(key);
   out[action]=state;continue;
  }
  if(action==Settings::albumActionName()||action==Settings::albumImagesActionName()){
   const auto entry=albumEntry();QJsonObject state{{"available",entry.value("available").toBool(true)}};
   for(const auto* key:{"reason","reasonCode"})if(entry.contains(key))state[key]=entry.value(key);
   if(const auto profile=defaultProfileId();!profile.isEmpty())state["profileId"]=profile;
   out[action]=state;continue;
  }
  if(action==Settings::uploadFilesActionName()||action==Settings::uploadEncryptedActionName()){
   const auto route=FileUploads::resolve(snapshot);
   if(route.error){out[action]=QJsonObject{{"available",false},{"reason",route.error.message},{"reasonCode",route.error.code}};continue;}
   if(action==Settings::uploadEncryptedActionName()){
    const auto refusal=encryptRefusal(QString::fromLatin1(fileManagerAction));
    // Available: the destination encrypted uploads really go to (its Other uploads one, for an image host).
    auto effective=encryptingProfile(snapshot,route.profileId);if(effective.isEmpty())effective=route.profileId;
    QJsonObject state{{"available",!refusal||refusal.code=="encrypt_check_required"},{"profileId",refusal.details.value("profileId").toString(effective)}};
    if(refusal){state["reason"]=refusal.message;state["reasonCode"]=refusal.code;}
    out[action]=state;continue;
   }
   out[action]=routed(route.profileId,{QStringLiteral("file.txt"),QStringLiteral("file.pdf"),QStringLiteral("file.zip")},strings::resident::operation_service::other_files());continue;
  }
  if(action=="clipboard"){out[action]=routed(profileOf(action),{QStringLiteral("clipboard.txt")},strings::resident::operation_service::copied_text_and_other_files());continue;}
  if(action==Settings::recordingActionName()){out[action]=routed(profileOf(action),{QStringLiteral("recording.mp4"),QStringLiteral("recording.webm")},strings::resident::operation_service::recordings());continue;}
  // Captures (PNG): their route, and nothing to refuse on an image host.
  const auto source=action==Settings::repeatActionName()?QStringLiteral("region"):action==Settings::scrollEditActionName()?QStringLiteral("edit"):action;
  out[action]=routed(profileOf(source),{QStringLiteral("capture.png")},strings::resident::operation_service::captures());
 }
 return out;
}
QJsonObject OperationService::capabilities() const {
#ifdef Q_OS_UNIX
 const bool editor=QFileInfo(QCoreApplication::applicationDirPath()+"/putgd-ui").isExecutable();
#else
 const bool editor=false;
#endif
 auto sourceCapabilities=source_.capabilities();sourceCapabilities["scroll"]=scroll_->capabilities();
 // #2119: the file manager's client asks this when an encrypted upload.files is refused as malformed.
 // #2136: encryptedEntry says whether file managers show Upload encrypted with put.gd now.
 auto uploadFilesState=QJsonObject{{"encrypt",true},{"encryptedEntry",encryptedEntryState()}};
 {const auto snapshot=settings_.snapshot();const auto route=FileUploads::resolve(snapshot);
  if(route.error){
   uploadFilesState["noDestination"]=true;
   uploadFilesState["unavailableReason"]=route.error.message;
   uploadFilesState["unavailableCode"]=route.error.code;
  }else{
   const auto refusal=encryptRefusal(QString::fromLatin1(fileManagerAction));
   if(refusal){
    if(refusal.code=="encrypt_check_required")uploadFilesState["encryptedCheckRequired"]=true;
    uploadFilesState["encryptedUnavailableReason"]=refusal.message;
    uploadFilesState["encryptedReasonCode"]=refusal.code;
   }
  }}
 return {{"source",sourceCapabilities},{"providers",providers_.capabilities()},{"uploadFiles",uploadFilesState},{"encryptedRegion",encryptedRegionEntry()},{"album",albumEntry()},{"routes",routes()},
  {"editor",QJsonObject{{"available",editor},{"admissionPixels",double(EditorJob::admissionPixels)},{"open",!editingId_.isEmpty()},
   {"sources",QJsonArray{"region","window","desktop","clipboard","file","scroll"}},{"fileFormats",QJsonArray{"png","jpeg"}},{"output","png"},
   {"shapes",QJsonArray{"redact","blur","arrow","rectangle","text","highlight","step","pen","ellipse","line"}},{"blurStyles",QJsonArray{"blur","pixelate"}},
   {"commands",QJsonArray{"inspect","apply","preview","saveCopy","copy","fileDialog","view","encrypt","submit","cancel","raise"}}}},
  {"scroll",scroll_->capabilities()},{"recording",recording_->capabilities()},{"text",text_->capabilities(textSourceErrors())}};
}
QJsonObject OperationService::textCapabilities(const QJsonObject& paddleOverride) const {
 return text_->capabilities(textSourceErrors(),paddleOverride);
}
QJsonObject OperationService::diagnostics() const {
#ifdef __GLIBC__
 constexpr bool reclaimSupported=true;
#else
 constexpr bool reclaimSupported=false;
#endif
 const auto build=QJsonDocument::fromJson(buildManifestJson()).object();
 const auto logStatus=logging::status();
 return {{"schemaVersion",1},{"build",build},{"release",releaseLink(build).toJson()},{"backend","Qt"},{"qtVersion",QT_VERSION_STR},{"activeOperations",active_.size()},{"text",QJsonObject{{"active",text_->active()},{"resultCacheBytes",double(text_->cachedBytes())}}},{"previews",QJsonObject{{"running",posterRunning_},{"queued",posterQueue_.size()}}},{"uploadSlots",uploadSlots_.diagnostics()},{"journalReady",ready_},{"unsavedHistoryResults",int(unsavedHistory_.size())},{"artifactCleanup",QJsonObject{{"running",cleanupInProgress_},{"automatic",automaticCleanup_},{"intervalMs",cleanupSchedule_.intervalMs},{"last",lastCleanup_.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(lastCleanup_)},{"incompleteUploadNotice",lastIncompleteNotice_.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(lastIncompleteNotice_)}}},{"capabilities",capabilities()},{"storage",providers_.diagnostics()},{"locations",locations_},
  {"logging",logStatus},{"loggingDegraded",logStatus["degraded"].toBool()},{"uncleanExit",RunMarker::report()},
  {"memory",QJsonObject{{"allocatorReclamationSupported",reclaimSupported},{"allocatorReclamationPending",heapReclamationPending_},{"allocatorReclamationCount",qint64(heapReclamationCount_)},{"lastAllocatorReclamationUsec",lastHeapReclamationUsec_},{"imagePageReleasePending",imagePagesPending_},{"imagePageReleaseCount",qint64(imagePageReleaseCount_)},{"lastImagePageReleaseUsec",lastImagePageReleaseUsec_},{"lastImagePageReleaseBytes",lastImagePageReleaseBytes_}}}};
}
void OperationService::abandonUploads(HistoryStore& store,Operation& op,QJsonObject& outcome) {
 QSet<QString> changed;
 // The user hears of each kept upload once (#226), with at most `bytes` stored in its parts.
 const auto notify=[&](const Error& error,double bytes){
  auto notice=outcome["incompleteUploadNotice"].toObject();
  const auto add=[&](const char* key,const QString& value){auto values=notice[key].toArray();if(!value.isEmpty()&&!values.contains(value))values.append(value);notice[key]=values;};
  notice["count"]=notice["count"].toInt()+1;notice["bytes"]=notice["bytes"].toDouble()+bytes;
  add("providers",op.destination.providerId);add("profiles",op.destination.profileId);add("buckets",op.destination.settings.value("bucket").toString());
  if(!notice.contains("error"))notice["error"]=error.toJson();
  outcome["incompleteUploadNotice"]=notice;
 };
 for(auto& item:op.items) {
  // #2079: a split encrypted link's data file may hold an unfinished multipart upload of its own.
  if(auto data=item.encrypt.value("data").toObject();!data.value("uploadJournal").toObject().value("uploadId").toString().isEmpty()&&data.value("uploadStatus")!="uploaded") {
   auto provider=providers_.find(op.destination.providerId);
   Error error=provider?Error{}:Error{"provider_unavailable",putgd::strings::resident::failure::destination_access(),{}};
   if(provider){auto lock=objectLock(op.destination,data.value("objectReference").toObject(),data.value("candidate").toString());std::unique_lock guard(*lock);
    error=storageRequest<Error>([&](auto cb){provider->abandonUpload(op.destination,data.value("uploadJournal").toObject(),cb);});}
   if(!error){data["uploadJournal"]=QJsonObject{};data.remove("incompleteUploadReported");item.encrypt["data"]=data;changed.insert(item.artifact.id);outcome["abortedUploads"]=outcome["abortedUploads"].toInt()+1;}
   else{
    // Its own once-only mark, beside the data file's journal: the page's upload has its own.
    const bool reported=data.value("incompleteUploadReported").toBool();data["incompleteUploadReported"]=true;item.encrypt["data"]=data;
    item.error.details["incompleteUpload"]=true;item.error.details["abortError"]=error.toJson();changed.insert(item.artifact.id);
    auto kept=outcome["incompleteUploads"].toArray();if(kept.size()<100)kept.append(QJsonObject{{"operationId",op.id},{"itemId",item.artifact.id},{"error",error.toJson()},{"reported",reported}});outcome["incompleteUploads"]=kept;
    if(!reported)notify(error,data.value("uploadJournal").toObject().value("bytes").toDouble(data.value("artifact").toObject().value("bytes").toDouble()));
   }
  }
  if(item.uploadJournal["uploadId"].toString().isEmpty()||item.uploadStatus=="uploaded")continue;
  auto provider=providers_.find(op.destination.providerId);
  Error error=provider?Error{}:Error{"provider_unavailable",putgd::strings::resident::failure::destination_access(),{}};
  if(provider) {
   auto lock=objectLock(op.destination,item.objectReference,item.candidate);std::unique_lock guard(*lock);
   error=storageRequest<Error>([&](auto cb) {provider->abandonUpload(op.destination,item.uploadJournal,cb);});
  }
  auto fields=itemFields(op,item);
  if(!error) {
   item.uploadJournal={};for(const auto* key:{"incompleteUpload","abortError","incompleteUploadReported"})item.error.details.remove(key);
   outcome["abortedUploads"]=outcome["abortedUploads"].toInt()+1;
   logging::info(providerLog(op.destination.providerId),"Incomplete upload aborted",fields);
  } else {
   // The journal stays, so the next cleanup tries again; the artifact still goes.
   // The user hears of each kept upload once (#226): the flag is saved with the item,
   // so neither the hourly pass nor a restart repeats the notice for it.
   const bool reported=item.error.details.value("incompleteUploadReported").toBool();
   item.error.details["incompleteUpload"]=true;item.error.details["abortError"]=error.toJson();item.error.details["incompleteUploadReported"]=true;
   auto kept=outcome["incompleteUploads"].toArray();
   if(kept.size()<100)kept.append(QJsonObject{{"operationId",op.id},{"itemId",item.artifact.id},{"error",error.toJson()},{"reported",reported}});
   outcome["incompleteUploads"]=kept;
   // The upload's whole size: at most this much is stored in its parts.
   if(!reported)notify(error,item.uploadJournal.value("bytes").toDouble(double(item.artifact.bytes)));
   fields["error"]=logging::errorFields(error);
   logging::warning(providerLog(op.destination.providerId),"Incomplete upload kept",fields);
  }
  changed.insert(item.artifact.id);
 }
 if(!changed.isEmpty())if(auto error=store.checkpointOperation(op,changed,&providers_))logging::warning(logOperation(),"Upload journal not saved",{{"operationId",op.id},{"error",logging::errorFields(error)}});
}
void OperationService::cleanup(JsonReply reply) {
 if(cleanupInProgress_&&automaticCleanup_){cleanupStop_->store(true);afterCleanup_.append([this,reply]{cleanup(reply);});return;}
 if(cleanupInProgress_){reply({"cleanup_busy",putgd::strings::resident::operation_service::temporary_files_are_being_cleared(),{}},{});return;}
 startCleanup(false,std::move(reply));
}
void OperationService::cleanupExpired() {
 if(!ready_||stopping_||cleanupInProgress_)return;
 startCleanup(true,{});
}
void OperationService::startCleanup(bool automatic,JsonReply reply) {
 cleanupInProgress_=true;automaticCleanup_=automatic;cleanupStop_=std::make_shared<std::atomic_bool>(false);
 // Retry is refused or waits while cleanup runs, and active operations are skipped,
 // so no upload aborted here is one a Retry is about to resume (#146).
 // #2179: the sources pinned by a page draft or a page job are skipped like active operations.
 auto skipped=active_.keys();for(const auto& id:pinnedSources())if(!skipped.contains(id))skipped.append(id);
 CleanupPass pass{automatic,settings_.snapshot().failedArtifactDays,cleanupSchedule_.batch,clock_(),skipped,cleanupStop_};
 background([this,pass](Error& e){return cleanArtifacts(pass,e);},[this,automatic,reply=std::move(reply)](Error e,QJsonObject result){
  if(e)logging::warning(logOperation(),"Artifact cleanup failed",{{"trigger",automatic?"automatic":"manual"},{"error",logging::errorFields(e)}});
  else announceIncompleteUploads(result,automatic);
  finishCleanup(result);
  if(reply)reply(e,result);
  // More expired operations than one pass takes: the next pass follows shortly.
  if(automatic&&!e&&result["more"].toBool()&&!stopping_)QTimer::singleShot(cleanupSchedule_.followUpMs,this,&OperationService::cleanupExpired);
  auto pending=std::exchange(afterCleanup_,{});for(const auto& next:std::as_const(pending))next();
 });
}
void OperationService::announceIncompleteUploads(QJsonObject& outcome,bool automatic) {
 auto notice=outcome.value("incompleteUploadNotice").toObject();if(notice.isEmpty())return;
 const auto snapshot=settings_.snapshot();
 QStringList labels,buckets;
 for(const auto& id:notice["profiles"].toArray()){const auto label=snapshot.profiles.value(id.toString()).value("label").toString();if(!label.isEmpty()&&!labels.contains(label))labels<<label;}
 for(const auto& bucket:notice["buckets"].toArray())buckets<<bucket.toString();
 const int count=notice["count"].toInt();const auto bytes=qint64(notice["bytes"].toDouble());
 const auto joined=[](const QStringList& items){auto out=items.value(0);for(qsizetype i=1;i<items.size();++i)out=strings::core::list::middle(out,items[i]);return out;};
 // The uploads, then where they are and how much they hold, each a noun phrase around the last.
 auto uploads=strings::resident::operation_service::incomplete_uploads(count);
 if(buckets.size()==1)uploads=strings::resident::operation_service::uploads_in_bucket(uploads,buckets[0]);
 else if(buckets.size()>1)uploads=strings::resident::operation_service::uploads_in_buckets(uploads,buckets.size(),joined(buckets));
 else if(!labels.isEmpty())uploads=strings::resident::operation_service::uploads_at(uploads,joined(labels));
 if(bytes>0)uploads=strings::resident::operation_service::uploads_up_to(uploads,ArtifactStore::sizeText(bytes));
 const auto reason=notice.value("error").toObject().value("message").toString();
 const auto providers=notice.value("providers").toArray();
 const auto hint=providers.contains("s3")
  ?putgd::strings::resident::operation_service::allow_s3_abortmultipartupload_put_gds()
  :providers.contains("cloudflare-r2")
  ?putgd::strings::resident::operation_service::give_put_gds_r2_api()
  :providers.contains("backblaze-b2")
  ?putgd::strings::resident::operation_service::give_put_gds_b2_application()
  :providers.contains("gcs")
  ?putgd::strings::resident::operation_service::give_put_gds_google_cloud()
  :providers.contains("google-drive")
  ?putgd::strings::resident::operation_service::sign_in_to_google_drive()
  :providers.contains("dropbox")
  ?putgd::strings::resident::operation_service::sign_in_to_dropbox_again()
  :putgd::strings::resident::operation_service::check_that_put_gds_account();
 notice["hint"]=hint;notice["labels"]=QJsonArray::fromStringList(labels);notice["notified"]=automatic;notice["at"]=outcome["finished"];
 // A refused S3 abort already names the permission and lifecycle rule.
 const auto error=notice.value("error").toObject();
 const bool hasAdvice=error.value("details").toObject().value("requestStage")=="upload_abort"
  &&(error.value("code")=="s3_permission_denied"||error.value("code")=="s3_unsupported_request");
 const auto kept=strings::resident::operation_service::parts_keep_storage(count,hint);
 const auto advice=reason.isEmpty()?kept:hasAdvice?reason:strings::resident::operation_service::reason_then(reason,kept);
 notice["message"]=automatic?strings::resident::operation_service::automatic_cleanup_left(uploads,advice):strings::resident::operation_service::cleanup_left(uploads,advice);
 outcome["incompleteUploadNotice"]=notice;lastIncompleteNotice_=notice;
 logging::warning(logOperation(),"Incomplete uploads left at the destination",{{"trigger",automatic?"automatic":"manual"},{"count",count},{"bytes",double(bytes)},{"providers",notice["providers"]}});
 // A manual pass answers its caller (the History window says it); only an automatic one notifies.
 if(automatic)emit incompleteUploadsKept(notice);
}
void OperationService::finishCleanup(const QJsonObject& outcome) {
 cleanupInProgress_=false;automaticCleanup_=false;cleanupStop_.reset();
 if(!outcome.isEmpty())lastCleanup_=outcome;
 // The pass frees its journal connection's page cache; hand that back too.
 requestHeapReclamation();
}
QJsonObject OperationService::cleanArtifacts(const CleanupPass& pass,Error& e) {
 QElapsedTimer elapsed;elapsed.start();
 const auto trigger=pass.automatic?QStringLiteral("automatic"):QStringLiteral("manual");
 HistoryStore store(databasePath());ArtifactStore artifacts(root_+"/artifacts");e=store.error();if(e)return QJsonObject{};
 int removed=0;QJsonObject outcome{{"trigger",trigger},{"abortedUploads",0},{"incompleteUploads",QJsonArray{}}};QSet<QString> visited;
 const auto stopped=[&]{if(!pass.stop||!pass.stop->load())return false;outcome["stopped"]=true;return true;};
 QDir dir(root_+"/artifacts");
 for(const auto& name:dir.entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
  if(stopped())break;
  if(pass.automatic&&removed>=pass.batch) {outcome["more"]=true;break;}
  if(pass.activeIds.contains(name))continue;
  Error error;auto op=store.operation(name,&error);if(error)continue;
  bool successful=true;for(const auto& item:std::as_const(op.items))if(item.uploadStatus=="unknown"||item.uploadStatus=="uploading")successful=false;
  const bool finished=op.state()==OperationState::Completed||op.state()==OperationState::Partial||op.state()==OperationState::Failed||op.state()==OperationState::Cancelled||op.state()==OperationState::Interrupted;
  bool uploaded=true;for(const auto& item:std::as_const(op.items))if(!terminalUpload(item.uploadStatus))uploaded=false;
  bool archivePending=false;for(const auto& item:std::as_const(op.items))if(item.local.status=="failed")archivePending=true;
  const auto date=QDateTime::fromString(op.created,Qt::ISODateWithMs);
  const qint64 age=date.isValid()?date.daysTo(pass.now):-1;
  const bool expired=pass.failedArtifactDays>0&&age>=pass.failedArtifactDays;
  if(finished&&successful&&((!pass.automatic&&uploaded&&!archivePending)||expired)) {
   // Without its artifact no Retry can resume the upload: abort it first, best effort.
   // #2179: a pin taken after this pass started (a page draft, a page job) still counts: it is read here, under the
   // lock pinSources takes, so a source is either pinned before its folder goes or seen gone after.
   if(cleanupVisitForTesting_)cleanupVisitForTesting_(name);
   if(cleanupMustKeep(name))continue;
   // The abort talks to the destination, so it runs outside the pin lock; the removal checks the pins again under it.
   abandonUploads(store,op,outcome);visited.insert(name);
   {std::unique_lock pinned(pinsMutex_);if(pinsPending_>0||pins_.contains(name))continue;
   if(auto error=artifacts.remove(name)) {e=error;break;}}++removed;
   logging::info(logOperation(),expired?"Expired artifacts removed":"Artifacts removed",{{"operationId",op.id},{"trigger",trigger},{"state",op.stateName()},{"items",op.items.size()},{"ageDays",age},{"failedArtifactDays",pass.failedArtifactDays}});
  }
 }
 // An abort refused earlier is tried again on every cleanup after its artifact went.
 if(!e)for(const auto& id:store.journaledOperations()) {
  if(stopped())break;
  if(pass.activeIds.contains(id)||visited.contains(id)||QFileInfo::exists(root_+"/artifacts/"+id))continue;
  Error error;auto op=store.operation(id,&error);if(!error)abandonUploads(store,op,outcome);
 }
 if(!pass.automatic)artifacts.clearPreviews();
 outcome["removedOperations"]=removed;outcome["finished"]=pass.now.toString(Qt::ISODateWithMs);outcome["elapsedMs"]=elapsed.elapsed();
 const int incomplete=outcome["incompleteUploads"].toArray().size();
 // An automatic pass that found nothing to do stays out of the log.
 if(!pass.automatic||removed>0||outcome["abortedUploads"].toInt()>0||incomplete>0)
  logging::info(logOperation(),"Artifact cleanup finished",{{"trigger",trigger},{"removedOperations",removed},{"abortedUploads",outcome["abortedUploads"].toInt()},{"incompleteUploads",incomplete},
   {"more",outcome.value("more").toBool()},{"stopped",outcome.value("stopped").toBool()},{"elapsedMs",outcome["elapsedMs"].toInteger()}});
 return outcome;
}
}
