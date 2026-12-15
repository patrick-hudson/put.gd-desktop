#include "TextService.h"
#include "putgd/strings/resident.h"
#include "OcrModelService.h"
#include "core/BuildInfo.h"
#include "core/PaddleModel.h"
#include "editor/QuickRedact.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QPointer>
#ifdef Q_OS_LINUX
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace putgd {
namespace {
Error notFound(){return {"operation_not_found",putgd::strings::resident::text_service::operation_not_found(),{}};}
QJsonArray jsonStrings(const QStringList& values){QJsonArray array;for(const auto& value:values)array.append(value);return array;}
// "German" for deu; the identifier itself when Qt does not know the code.
QString languageName(const QString& identifier){
 const auto language=QLocale::codeToLanguage(identifier.section('_',0,0));
 return language==QLocale::AnyLanguage||language==QLocale::C?identifier:QLocale::languageToString(language);
}
}
HelperTextBackend::HelperTextBackend(QString helperPath,int timeoutMs,QStringList dataDirectories):job_(std::move(helperPath),timeoutMs),dataDirectories_(std::move(dataDirectories)){
 if(!dataDirectories_.isEmpty())job_.setDataDirectories(dataDirectories_);
}
QList<textjob::Language> HelperTextBackend::languages() const {
 if(dataDirectories_.isEmpty())return textjob::installedLanguages(textjob::dataDirectories(QDir::homePath(),QCoreApplication::applicationDirPath()));
 QList<textjob::DataDirectory> directories;for(const auto& path:dataDirectories_)directories.append({path,"user"});
 return textjob::installedLanguages(directories);
}
int HelperTextBackend::landlockAbi(){
#if defined(Q_OS_LINUX)&&defined(SYS_landlock_create_ruleset)
 // LANDLOCK_CREATE_RULESET_VERSION: asks for the ABI and creates nothing.
 const long abi=::syscall(SYS_landlock_create_ruleset,nullptr,0,1U);
 return abi>0?int(abi):0;
#else
 return 0;
#endif
}
QJsonObject HelperTextBackend::capabilities() const {
 QJsonArray languages;bool english=false;
 for(const auto& language:this->languages()){languages.append(QJsonObject{{"id",language.id},{"bytes",double(language.bytes)},{"kind",language.kind}});english=english||language.id=="eng";}
 const int abi=landlockAbi();const QFileInfo helper(job_.helper());Error error;
 if(!helper.isFile()||!helper.isExecutable())error=textjob::failure("text_helper_missing");
 else if(abi<3){error=textjob::failure("helper_sandbox_unavailable");error.details["landlockAbi"]=abi;}
 else if(!english)error=textjob::failure("engine_unavailable");
 QJsonObject report{{"available",!error},{"engines",QJsonDocument::fromJson(buildManifestJson()).object()["textEngines"].toObject()},{"landlockAbi",abi},{"languages",languages}};
 if(error)report["error"]=error.toJson();
 return report;
}

QStringList TextService::sources(){return {"region","window","monitor","desktop","clipboard","file","history"};}
TextService::TextService(Host host,QObject* parent):QObject(parent),host_(std::move(host)),backend_(std::make_shared<HelperTextBackend>()){
 expiry_.setSingleShot(true);connect(&expiry_,&QTimer::timeout,this,&TextService::dropCache);
}
TextService::~TextService(){shutdown();}
void TextService::setBackend(std::unique_ptr<TextBackend> backend){if(!active()&&backend)backend_=std::move(backend);}
QJsonObject TextService::capabilities(const QHash<QString,Error>& sourceErrors,const QJsonObject& paddleOverride) const {
 auto report=backend_->capabilities();
 const auto settings=host_.settings?host_.settings():Settings{};
 const QString baseErrorCode=report["error"].toObject()["code"].toString();
 const bool commonFailure=!report["available"].toBool()&&(baseErrorCode=="text_helper_missing"||baseErrorCode=="helper_sandbox_unavailable");

 QJsonObject tesseract{{"available",report["available"].toBool()}};
 if(!report["available"].toBool()&&report.contains("error"))tesseract["error"]=report["error"];

 QJsonObject paddle;
 if(!paddleOverride.isEmpty()){
  paddle=paddleOverride;
 }else if(ocrModels_){
  paddle=ocrModels_->status(false);
 }else{
  const auto modelStatus=paddleModel::inspect(paddleModel::defaultDirectory(),false);
  const bool ortOk=paddleModel::ortLibraryPresent();
  paddle=QJsonObject{
   {"engine",settings.textRecognitionEngine},
   {"available",ortOk&&modelStatus.installed},
   {"pack",paddleModel::defaultPack().toJson()},
   {"ort",QJsonObject{{"available",ortOk},{"probed",false},{"hint",paddleModel::ortInstallHint()}}},
   {"model",modelStatus.toJson()},
   {"download",QJsonObject{{"state","idle"},{"running",false},{"bytes",0},{"total",double(modelStatus.totalBytes)}}},
  };
 }
 if(commonFailure){
  paddle["available"]=false;
  paddle["error"]=report["error"];
 }else if(!paddle["available"].toBool()){
  const bool ortOk=paddle["ort"].toObject()["available"].toBool();
  const QString modelState=paddle["model"].toObject()["state"].toString();
  Error paddleError;
  if(!ortOk){
   paddleError={QStringLiteral("engine_unavailable"),
    putgd::strings::resident::text_service::paddleocr_needs_onnx_runtime(paddleModel::ortInstallHint()),
    {{QStringLiteral("engine"),QStringLiteral("paddle")},{QStringLiteral("reason"),QStringLiteral("ort_missing")}}};
  }else if(modelState==QLatin1String("unsafe")){
   paddleError={QStringLiteral("engine_unavailable"),
    putgd::strings::resident::text_service::the_paddleocr_model_folder_failed(paddleModel::displayDirectory(ocrModels_?ocrModels_->modelDirectory():paddleModel::defaultDirectory())),
    {{QStringLiteral("engine"),QStringLiteral("paddle")},{QStringLiteral("reason"),QStringLiteral("model_unsafe")}}};
  }else if(modelState==QLatin1String("corrupt")){
   const QString modelError=paddle["model"].toObject()["error"].toString();
   paddleError={QStringLiteral("engine_unavailable"),
    modelError==QLatin1String("outdated_pack")
     ?putgd::strings::resident::text_service::an_older_paddleocr_model_pack()
     :putgd::strings::resident::text_service::the_paddleocr_model_files_are(),
    {{QStringLiteral("engine"),QStringLiteral("paddle")},{QStringLiteral("reason"),modelError==QLatin1String("outdated_pack")?QStringLiteral("model_outdated"):QStringLiteral("model_corrupt")}}};
  }else{
   paddleError={QStringLiteral("engine_unavailable"),
    putgd::strings::resident::text_service::paddleocr_model_is_not_downloaded(),
    {{QStringLiteral("engine"),QStringLiteral("paddle")},{QStringLiteral("reason"),QStringLiteral("model_missing")}}};
  }
  paddle["error"]=paddleError.toJson();
 }else{
  paddle.remove("error");
 }

 const QString selectedEngine=settings.recognitionEngine(paddle["available"].toBool());
 report["preferredEngine"]=settings.textRecognitionEngine;
 report["engine"]=selectedEngine;
 report["tesseract"]=tesseract;
 report["paddle"]=paddle;
 if(selectedEngine==QLatin1String("paddle")&&!commonFailure){
  const bool paddleReady=paddle["available"].toBool();
  report["available"]=paddleReady;
  if(paddleReady)report.remove("error");
  else report["error"]=paddle["error"];
 }

 const bool available=report["available"].toBool();QJsonObject perSource;
 for(const auto& source:sources()){
  QJsonObject entry{{"available",available&&!sourceErrors.contains(source)}};
  if(sourceErrors.contains(source))entry["error"]=sourceErrors.value(source).toJson();
  else if(!available)entry["error"]=report["error"];
  perSource[source]=entry;
 }
 report["sources"]=perSource;return report;
}
void TextService::recognize(Request request,JsonReply reply){
 if(!sources().contains(request.source)||!request.acquire||(!request.languages.isEmpty()&&!textjob::validLanguages(request.languages))){reply({"invalid_request",putgd::strings::resident::text_service::invalid_text_recognition_parameters(),{}},{});return;}
 // Nothing queues: a second press hears that the first is still running.
 if(active()||waitingForProbe_){reply(textjob::failure("text_busy"),{});return;}
 if(ocrModels_&&ocrModels_->needsInitialProbe()&&(!host_.settings||host_.settings().textRecognitionEngine!="tesseract")){
  // Reserve the one request slot, but choose an engine only after the helper
  // has checked the runtime. No capture or journal entry exists yet.
  waitingForProbe_=true;
  ocrModels_->inspectStatus(false,[guard=QPointer<TextService>(this),request=std::move(request),reply=std::move(reply)](Error error,QJsonObject) mutable {
   if(!guard||!guard->waitingForProbe_){reply(textjob::failure("cancelled"),{});return;}
   guard->waitingForProbe_=false;
   if(error){reply(error,{});return;}
   guard->recognize(std::move(request),std::move(reply));
  });
  return;
 }
 const auto report=capabilities();
 if(!report["available"].toBool()){const auto error=report["error"].toObject();reply({error["code"].toString("engine_unavailable"),error["message"].toString(),error["details"].toObject()},{});return;}
 const QString selectedEngine=report["engine"].toString();
 // A language a caller names has to be supported by the selected engine; one from Settings may be skipped.
 if(!request.languages.isEmpty()){
  if(selectedEngine==QLatin1String("paddle")){
   const QStringList& supported=ocrModels_?ocrModels_->pack().languages:paddleModel::defaultPack().languages;
   for(const auto& language:std::as_const(request.languages)){
    if(!supported.contains(language)){
     auto err=textjob::failure("language_unavailable",language);
     err.message=putgd::strings::resident::text_service::paddleocrs_model_pack_does_not();
     err.details[QStringLiteral("engine")]=QStringLiteral("paddle");
     reply(err,{});return;
    }
   }
  }else{
   const auto installed=backend_->languages();
   for(const auto& language:std::as_const(request.languages))if(std::none_of(installed.begin(),installed.end(),[&](const textjob::Language& entry){return entry.id==language;})){reply(textjob::failure("language_unavailable",language),{});return;}
  }
 }
 Operation op;op.action=Settings::textActionName();
 if(auto error=host_.accept(op,{request.interactive,request.copy})){reply(error,{});return;}
 // Pin the validated engine onto the accepted operation snapshot so changing
 // settings during interactive/delayed acquisition cannot swap engines (Sol S7).
 op.settings.textRecognitionEngine=selectedEngine;
 // A kept result lasts until the next recognition is accepted.
 dropCache();
 op.phase="accepted";op.copyStatus=request.copy?"pending":"not_requested";
 id_=op.id;op_=op;request_=std::move(request);cancel_=std::make_shared<std::atomic_bool>(false);delivered_=false;waiting_.reset();copyMs_=0;
 const auto id=id_;QPointer<TextService> guard(this);
 // The adapter freezes its target, or shows its selector, before the journal yields.
 if(request_.prepare)request_.prepare(op_,deliverer(id));
 persisting_=true;
 host_.persist(op_,[guard,id,reply](Error error){
  if(!guard||guard->id_!=id){reply(textjob::failure("cancelled"),{});return;}
  guard->persisting_=false;
  if(error){guard->terminate(error,false);reply(error,{});return;}
  guard->host_.observe(guard->op_);reply({},{{"operationId",id},{"state","accepted"}});
  // Acceptance is durable and observable before the source is read.
  QTimer::singleShot(0,guard.data(),[guard,id]{
   if(!guard||guard->id_!=id)return;
   if(guard->cancel_->load()){guard->terminate({},true);return;}
   if(guard->settle(id))return;
   guard->advance(id,OperationState::Acquiring,[guard,id]{guard->request_.acquire(guard->deliverer(id));});
  });
 });
}
TextService::Deliver TextService::deliverer(const QString& id){
 QPointer<TextService> guard(this);
 return [guard,id](Error error,Load load){
  if(guard)QMetaObject::invokeMethod(guard.data(),[guard,id,error,load]{if(guard)guard->delivered(id,error,load);},Qt::QueuedConnection);
 };
}
void TextService::delivered(const QString& id,Error error,Load load){
 if(id_!=id||delivered_)return;
 delivered_=true;waiting_=Delivery{std::move(error),std::move(load)};
 // Before the operation is journaled as acquiring, the step that is running picks it up.
 if(!persisting_&&op_.state()==OperationState::Acquiring)settle(id);
}
bool TextService::settle(const QString& id){
 if(!waiting_)return false;
 auto delivery=*std::exchange(waiting_,std::nullopt);
 acquired(id,std::move(delivery.error),std::move(delivery.load));return true;
}
void TextService::advance(const QString& id,OperationState state,std::function<void()> next){
 op_.advance(state);op_.phase=op_.stateName();persisting_=true;QPointer<TextService> guard(this);
 host_.persist(op_,[guard,id,next=std::move(next)](Error error){
  if(!guard||guard->id_!=id)return;
  guard->persisting_=false;
  if(error){guard->terminate(error,false);return;}
  if(guard->cancel_->load()){guard->terminate({},true);return;}
  guard->host_.observe(guard->op_);
  if(guard->settle(id))return;
  next();
 });
}
void TextService::acquired(const QString& id,Error error,Load load){
 if(id_!=id)return;
 if(cancel_->load()||error.code=="cancelled"||error.code=="source_cancelled"){terminate({},true);return;}
 if(error){terminate(error,false);return;}
 if(!load){terminate({"source_unsupported",putgd::strings::resident::text_service::source_holds_no_image_to(),{}},false);return;}
 if(op_.state()!=OperationState::Acquiring){terminate({"source_unavailable",putgd::strings::resident::text_service::the_source_answered_before_it(),{}},false);return;}
 QPointer<TextService> guard(this);
 // Recognition never starts before the journal says so.
 advance(id,OperationState::Recognizing,[guard,id,load]{
  // Use the settings snapshot accepted for this operation (Sol S7).
  const auto& settingsSnapshot=guard->op_.settings;
  const QString locale=guard->host_.locale?guard->host_.locale():textjob::systemLocaleName();
  textjob::Options options;options.words=guard->request_.keepResult;options.languagesRequired=!guard->request_.languages.isEmpty();options.allCores=settingsSnapshot.unhingedMode;
  options.engine=settingsSnapshot.textRecognitionEngine;
  if(options.engine==QLatin1String("paddle")){
   options.modelDirectory=guard->ocrModels_?guard->ocrModels_->recognitionDirectory():paddleModel::defaultDirectory();
   if(options.languagesRequired){
    options.languages=guard->request_.languages;
   }else if(!settingsSnapshot.textRecognitionLanguages.isEmpty()){
    options.languages=settingsSnapshot.textRecognitionLanguages;
   }else{
    // Shared Automatic-mode policy distinguishing English/C/POSIX from mapped
    // and unmapped non-English locales (Sol S5).
    options.languages=textjob::paddleAutomaticLanguages(locale).languages;
   }
   options.detectScript=false;
  }else{
   options.languages=options.languagesRequired?guard->request_.languages
    :textjob::defaultLanguages(settingsSnapshot.textRecognitionLanguages,locale,guard->backend_->languages());
   // #1981: a page in another script may be read again in its language, unless someone chose the languages.
   options.detectScript=!options.languagesRequired&&settingsSnapshot.textRecognitionLanguages.isEmpty();
  }
  auto result=std::make_shared<TextResult>();auto failure=std::make_shared<Error>();
  guard->host_.background([backend=guard->backend_,load,options,result,failure,cancel=guard->cancel_]{
   auto pixels=load(*failure);if(*failure)return;
   if(pixels.isNull()){*failure={"source_unsupported",putgd::strings::resident::text_service::source_holds_no_image_to(),{}};return;}
   if(qint64(pixels.width())*pixels.height()>textjob::maximumInputPixels||pixels.width()>textjob::maximumEdge||pixels.height()>textjob::maximumEdge){*failure=textjob::failure("input_excessive");return;}
   if(cancel->load()){*failure=textjob::failure("cancelled");return;}
   // Taken by the job, which lets it go once its grey and colour planes are written.
   *result=backend->recognize(std::move(pixels),options,*failure,cancel);
  },[guard,id,result,failure]{if(guard)guard->recognized(id,*failure,result);});
 });
}
void TextService::recognized(const QString& id,Error error,std::shared_ptr<TextResult> result){
 if(id_!=id)return;
 if(cancel_->load()||error.code=="cancelled"){terminate({},true);return;}
 if(error){terminate(error,false);return;}
 if(!request_.copy){complete(id,result,"not_requested");return;}
 // #1941: an agent's copy carries a code holding a secret by its kind alone.
 auto copied=*result;
 if(request_.agent)for(auto& code:copied.codes)if(!code.binary)if(const auto kind=editor::quickRedact::codeSecret(code.text);!kind.isEmpty())code.text=editor::quickRedact::withheldText(kind);
 const auto text=textjob::copyText(copied);
 // Nothing found: the clipboard stays as it is.
 if(text.isEmpty()){complete(id,result,"no_result");return;}
 auto timer=std::make_shared<QElapsedTimer>();timer->start();QPointer<TextService> guard(this);
 host_.copy(op_,text,[guard,id,result,timer](Error copyError){
  if(!guard||guard->id_!=id)return;
  guard->copyMs_=timer->elapsed();
  guard->complete(id,result,!copyError?"copied":copyError.code=="copy_suppressed"?"suppressed":"failed");
 });
}
void TextService::complete(const QString& id,std::shared_ptr<TextResult> result,const QString& copyStatus){
 op_.advance(OperationState::Completed);op_.phase="completed";op_.copyStatus=copyStatus;
 QJsonObject record{{"operationId",id},{"state","completed"},{"source",request_.source},{"characterCount",double(textjob::characters(result->text))},{"codeCount",result->textCodes()},{"copyStatus",copyStatus},
  {"truncated",result->truncated},{"banded",result->banded},{"languagesUsed",jsonStrings(result->languagesUsed)},{"languagesSkipped",jsonStrings(result->languagesSkipped)},
  {"timings",QJsonObject{{"spawnMs",double(result->spawnMs)},{"engineStartMs",double(result->engineStartMs)},{"recognizeMs",double(result->recognizeMs)},{"copyMs",double(copyMs_)},{"totalMs",double(result->totalMs)}}}};
 // #1981: what the script check did, when it ran.
 if(!result->detectionOutcome.isEmpty())record["detection"]=textjob::detectionJson(*result);
 if(request_.keepResult)keep(id,*result);
 QString notification;
 if(request_.copy){QStringList missing;for(const auto& language:result->languagesSkipped)missing.append(languageName(language));
  // #1981: the page's script was found, but not its language's data.
  if(result->detectionOutcome=="language_missing"&&!result->languagesSkipped.contains(result->detectedLanguage))missing.append(languageName(result->detectedLanguage));notification=textjob::notification(*result,copyStatus,missing);}
 end(std::move(record),notification);
}
void TextService::terminate(Error error,bool cancelled){
 if(!active())return;
 // A selector that is still up, or a capture still running, ends with the operation.
 if(!delivered_&&request_.cancelAcquisition&&(request_.prepare||op_.state()==OperationState::Acquiring)){delivered_=true;request_.cancelAcquisition();}
 op_.error=cancelled?Error{}:error;op_.cancelled=cancelled;op_.advance(cancelled?OperationState::Cancelled:OperationState::Failed);op_.phase=op_.stateName();op_.copyStatus=request_.copy?"no_result":"not_requested";
 QJsonObject record{{"operationId",id_},{"state",op_.stateName()},{"source",request_.source},{"copyStatus",op_.copyStatus}};
 if(!cancelled)record["error"]=error.toJson();
 end(std::move(record),{});
}
void TextService::end(QJsonObject record,const QString& notification){
 const auto id=id_;const auto op=op_;
 records_[id]=record;recordOrder_.append(id);while(recordOrder_.size()>terminalRecords)records_.remove(recordOrder_.takeFirst());
 id_.clear();op_={};request_={};cancel_.reset();waiting_.reset();persisting_=false;
 const auto waiting=std::exchange(cancelReplies_,{});
 host_.finish(op);
 QJsonObject answer;inspect(id,answer);
 for(const auto& reply:waiting)reply({},answer);
 emit finished(id,record,notification);
}
void TextService::keep(const QString& id,const TextResult& result){
 // The text first, then codes, then as many words as fit.
 auto words=result.words;bool cut=result.truncated;QByteArray bytes;
 // #1941: a code that holds a secret (a 2FA enrolment, a Wi-Fi password, a key) is kept by kind and corners only:
 // an agent's text.inspect never reads its content.
 const auto codes=editor::quickRedact::withholdSecretCodes(textjob::codesJson(result.codes));
 const auto serialize=[&]{return QJsonDocument(QJsonObject{{"text",result.text},{"codes",codes},{"words",textjob::wordsJson(words)},{"truncated",cut}}).toJson(QJsonDocument::Compact);};
 bytes=serialize();
 while(bytes.size()>resultCacheBytes&&!words.isEmpty()){cut=true;words.resize(words.size()/2);bytes=serialize();}
 if(bytes.size()>resultCacheBytes)return; // the helper's own bounds keep text and codes far below this
 bytes.squeeze();cache_=std::move(bytes);cacheId_=id;expiry_.start(lifetimeMs_);
}
void TextService::dropCache(){
 expiry_.stop();
 if(cache_.isNull()&&cacheId_.isEmpty())return;
 cache_=QByteArray();cacheId_.clear();
 if(host_.reclaim)host_.reclaim();
}
Error TextService::inspect(const QString& id,QJsonObject& result) const {
 result={};
 if(active()&&id==id_){result={{"operationId",id},{"state",op_.stateName()},{"source",request_.source}};return {};}
 const auto record=records_.constFind(id);if(record==records_.cend())return notFound();
 result=*record;
 if(result["state"]!=QLatin1String("completed"))return {};
 // The result is attached only while it is kept; nothing else ever held it.
 const bool kept=cacheId_==id&&!cache_.isEmpty();result["resultExpired"]=!kept;
 if(kept){const auto cached=QJsonDocument::fromJson(cache_).object();for(const auto* key:{"text","words","codes"})result[QLatin1String(key)]=cached[QLatin1String(key)];if(cached["truncated"].toBool())result["truncated"]=true;}
 return {};
}
void TextService::cancel(const QString& id,JsonReply reply){
 if(!active()||id!=id_){QJsonObject record;const auto error=inspect(id,record);reply(error,record);return;}
 cancel_->store(true);cancelReplies_.append(std::move(reply));
 if(persisting_||op_.state()!=OperationState::Acquiring||delivered_)return; // the step that is running ends it
 if(request_.cancelAcquisition)request_.cancelAcquisition();
 // An acquisition that cannot be told to stop is left behind; what it delivers later is dropped.
 else terminate({},true);
}
void TextService::shutdown(){
 waitingForProbe_=false;
 if(active()){cancel_->store(true);terminate({},true);}
 expiry_.stop();cache_=QByteArray();cacheId_.clear();
}
}
