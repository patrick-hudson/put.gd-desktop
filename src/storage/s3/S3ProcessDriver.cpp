#include "core/Recovery.h"
#include "S3ProcessDriver.h"
#include "S3WorkerProtocol.h"
#include "S3Multipart.h"
#include "ipc/UiControl.h"
#include "core/BuildInfo.h"
#include "core/Log.h"
#include "storage/worker/ProviderExchange.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QProcess>
#include <QProcessEnvironment>
#include <QUuid>
#include <mutex>
#include "putgd/strings/storage.h"
namespace putgd {
namespace {
QJsonObject build(){return QJsonDocument::fromJson(buildManifestJson()).object();}
Error unavailable(){return {"s3_module_unavailable",putgd::strings::storage::s3::s3_support_is_missing_doesnt(),{}};}
bool noEffects(const Error& error){return error && error.code != "s3_transport_unknown";}
Error invalidRequest(const QString& method,const QJsonObject& request){
 if(method=="stat"||method=="remove")return {"receipt_invalid",putgd::strings::storage::s3_process_driver::recorded_storage_receipt_is_invalid(),{}};
 if(method=="checkName"){
  Destination destination;
  if(request["destination"].isObject()&&s3wire::decode(request["destination"].toObject(),destination)){
   auto prefix=destination.settings["objectPrefix"].toString();
   if(!prefix.isEmpty()&&!prefix.endsWith('/'))prefix+='/';
   const auto key=prefix+request["candidate"].toString();
   if(key.toUtf8().size()>1024||key.contains(QChar(0)))return {"s3_key_invalid",putgd::strings::storage::s3::the_object_key_exceeds_s3s(),{}};
  }
 }
 if(method=="upload"){
  Artifact artifact;
  if(!request["artifact"].isObject()||!s3wire::decode(request["artifact"].toObject(),artifact))return {"artifact_invalid",putgd::strings::storage::s3_process_driver::retained_artifact_metadata_is_invalid(),{}};
  const auto candidate=request["candidate"].toString();
  if(candidate.toUtf8().size()>1024||candidate.contains(QChar(0)))return {"s3_key_invalid",putgd::strings::storage::s3::the_object_key_exceeds_s3s(),{}};
  return {"s3_precondition_invalid",putgd::strings::storage::s3::persist_an_exact_object_key(),{}};
 }
 return {"s3_request_invalid",putgd::strings::storage::s3_process_driver::storage_request_does_not_match(),{}};
}
// What the helper may have done before it ended (#2028): an upload may have stored the file,
// a deletion may have deleted it, and requests that change nothing are simply tried again.
Error uncertain(const QString& method={}){
 if(method=="upload")return recoveryError("s3_transport_unknown", putgd::strings::storage::s3_process_driver::the_s3_helper_exited_unexpectedly(), strings::storage::recovery::check_before_resending(), {});
 if(method=="remove")return {"s3_transport_unknown",putgd::strings::storage::s3_process_driver::delete_outcome_unknown(),{}};
 if(QStringList{"checkName","stat","refreshLink","reconcile"}.contains(method))return {"s3_transport_unknown",putgd::strings::storage::s3_process_driver::helper_crashed(),{}};
 return {"s3_transport_unknown",putgd::strings::storage::s3::request_outcome_unknown(),{}};
}
QString helperPath(){
 if(QDir::cleanPath(QCoreApplication::applicationDirPath())==QString::fromUtf8(PUTGD_S3_BUILD_APP_DIR))return QString::fromUtf8(PUTGD_S3_WORKER_PATH);
 return QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("putgd-s3-worker");
}
struct Ack {std::mutex mutex;bool complete=false,closed=false;Error error;};
class ProcessDriver final:public S3Driver {
public:
 ProcessDriver(QString path,CredentialLookup credentials,ReadinessCheck readiness,S3ProcessLimits limits):path_(std::move(path)),credentials_(std::move(credentials)),readiness_(std::move(readiness)),limits_(limits){}
 ~ProcessDriver()override{closePrepared();}
 // Why the last prepare() failed, in words the user can act on.
 Error startFailure()const{return startError_?startError_:unavailable();}
 // `kill` and `cancellation` stop the startup handshake too: the helper is killed, and
 // startFailure() then says it was stopped (Quit, #1602), never that S3 is missing.
 void keepWorker(bool keep)override{keep_=keep;}
 bool prepare(const std::shared_ptr<std::atomic_bool>& kill={},const std::shared_ptr<std::atomic_bool>& cancellation={}){
  // A kept worker that has ended since its last call, or said anything while idle, is replaced. This
  // thread runs no event loop, so this short wait (1 ms; Qt doesn't poll at all for 0) is what lets
  // QProcess notice an exit.
  if(process_&&process_->state()!=QProcess::NotRunning)process_->waitForFinished(1);
  if(process_&&(process_->state()==QProcess::NotRunning||failed_))resetProcess();
  if(process_)return ready_&&!failed_;
  startError_={};
  ready_=activated_=activationAcknowledged_=terminal_=failed_=cancelSent_=checkpointException_=false;reply_={};pending_.reset();
  nonce_=QUuid::createUuid().toString(QUuid::WithoutBraces);++generation_;
  process_=std::make_unique<QProcess>();process_->setProcessChannelMode(QProcess::SeparateChannels);
  process_->setReadChannel(QProcess::StandardOutput);
  control_=std::make_unique<UiControl>(*process_);
  QObject::connect(control_.get(),&UiControl::failed,process_.get(),[this](Error error){refuse(error.code);});
  QObject::connect(process_.get(),&QProcess::readyReadStandardError,process_.get(),[this]{
   // AWS SDK warnings and errors arrive here; the resident log redacts them.
   const auto bytes=process_->readAllStandardError();stderrBytes_+=bytes.size();output_.append(bytes);if(stderrBytes_>1024*1024)refuse("too_much_output");
  });
  QObject::connect(control_.get(),&UiControl::frame,process_.get(),[this](const QString& type,const QString& sequence,const QJsonObject& value){receive(type,sequence,value);});
  auto environment=QProcessEnvironment::systemEnvironment();
  environment.insert("PUTGD_AWS_LOG_LEVEL",logging::debug()?"info":"warn");environment.insert("QT_FORCE_STDERR_LOGGING","1");
  process_->setProcessEnvironment(environment);
  process_->start(helperPath(),{});
  if(!process_->waitForStarted(10000)){
   // A worker that is installed but cannot start right now (no descriptors or memory left) is not a
   // missing or incompatible one: the message says whether trying again helps, as for the custom
   // uploader's helper (#1598). Qt's text can name the wrong cause, so it stays in the details.
   const auto reason=process_->errorString();output_.failedToStart(reason);
   startError_={"s3_module_unavailable",worker::startFailureMessage(worker::classifyStartFailure(helperPath(),reason),unavailable().message,worker::StartSubject::S3Support),{{"reason",reason}}};
   failed_=true;resetProcess();return false;
  }
  output_.started(process_->processId(),{{"generation",qint64(generation_)}});
  auto boot=envelope();boot["build"]=build();boot["contract"]=QString::fromUtf8(PUTGD_S3_BUILD_ID);boot["safeDelete"]=bool(PUTGD_SDK_CURL_TRANSPORT);boot["modulePath"]=path_;
  if(control_->send("bootstrap",boot).isEmpty())refuse("send_failed");
  QElapsedTimer clock;clock.start();
  const auto stop=[&]{return (kill&&kill->load())||(cancellation&&cancellation->load());};
  while(!ready_&&!failed_&&process_->state()!=QProcess::NotRunning&&clock.elapsed()<10000){
   if(stop()){output_.killing("cancelled");process_->kill();process_->waitForFinished(5000);startError_={"cancelled",putgd::strings::storage::s3_process_driver::cancelled_before_s3_support_started(),{}};failed_=true;break;}
   process_->waitForReadyRead(20);
  }
  if(!ready_||failed_){refuse("start_deadline");resetProcess();return false;}
  return true;
 }
 void checkName(const Destination& destination,const QString& candidate,std::function<void(NameCheck)> callback, std::shared_ptr<std::atomic_bool> cancellation = {})override{
  QJsonObject result;auto error=run("checkName",{{"destination",destination.toJson()},{"candidate",candidate}},destination,cancellation, {},result);
  NameCheck value;if(error||!decoded(s3wire::decode(result,value)))value={"inconclusive",{}, {},error?error:uncertain("checkName")};callback(std::move(value));
 }
 void upload(const UploadRequest& request,std::function<void(UploadResult)> callback)override{
  // A multipart journal is acknowledged by the caller's durable store. Callers
  // without one (synthetic tests) still get abort on cancel and final failure.
  DurableCheckpoint journal=request.checkpoint?DurableCheckpoint(request.checkpoint):DurableCheckpoint([](const QJsonObject&,std::function<void(Error)> ack){ack({});});
  lanes_=request.extraLanes;trace_=request.trace;
  QJsonObject result;auto error=run("upload",s3wire::encode(request),request.destination,request.cancellation,std::move(journal),result,request.progress);
  lanes_={};trace_={};
  UploadResult value;if(error||!decoded(s3wire::decode(result,value)))value={noEffects(error)?"failed":"unknown",{},error?error:uncertain("upload")};callback(std::move(value));
 }
 void refreshLink(const StorageReceipt& receipt,std::function<void(StatResult)> callback)override{refreshLinkForCopy(receipt,{},std::move(callback));}
 void refreshLinkForCopy(const StorageReceipt& receipt,std::shared_ptr<std::atomic_bool> kill,std::function<void(StatResult)> callback)override{
  QJsonObject result;auto error=run("refreshLink",receipt.toJson(),receipt.destination,{}, {},result,{},kill);
  StatResult value;if(error||!decoded(s3wire::decode(result,value,receipt)))value={"unknown",{},error?error:uncertain("refreshLink")};callback(std::move(value));
 }
 void stat(const StorageReceipt& receipt,std::function<void(StatResult)> callback)override{statForRemoval(receipt,{},std::move(callback));}
 void statForRemoval(const StorageReceipt& receipt,std::shared_ptr<std::atomic_bool> kill,std::function<void(StatResult)> callback)override{
  QJsonObject result;auto error=run("stat",receipt.toJson(),receipt.destination,{}, {},result,{},kill);
  StatResult value;if(error||!decoded(s3wire::decode(result,value,receipt)))value={"unknown",{},error?error:uncertain("stat")};callback(std::move(value));
 }
 void reconcile(const UploadRequest& request,std::function<void(StatResult)> callback)override{
  QJsonObject result;auto error=run("reconcile",s3wire::encode(request),request.destination,request.cancellation,{},result);
  StatResult value;if(error||!decoded(s3wire::decode(result,value)))value={"unknown",{},error?error:uncertain("reconcile")};callback(std::move(value));
 }
 void remove(const DeleteRequest& request,DurableCheckpoint checkpoint,std::function<void(DeleteResult)> callback)override{
  QJsonObject result;auto error=run("remove",s3wire::encode(request),request.receipt.destination,request.cancellation,std::move(checkpoint),result,{},request.kill);
  DeleteResult value;if(error||!decoded(s3wire::decode(result,value)))value={noEffects(error)?"failed":"unknown",noEffects(error)?request.progress:QJsonObject{},error?error:uncertain("remove")};callback(std::move(value));
 }
 void abandon(const Destination& destination,const QJsonObject& journal,std::function<void(Error)> callback)override{
  QJsonObject result;auto error=run("abandon",{{"destination",destination.toJson()},{"journal",journal}},destination,{},{},result);
  Error value;if(!error&&!decoded(result.size()==1&&result["error"].isObject()&&s3wire::decode(result["error"].toObject(),value)))error=uncertain();callback(error?error:value);
 }
 void testDestination(const Destination& destination,DurableCheckpoint checkpoint,std::function<void(QJsonObject,Error)> callback)override{
  QJsonObject result;auto error=run("testDestination",{{"destination",destination.toJson()}},destination,{},std::move(checkpoint),result);
  Error replyError;
  if(error||!decoded(result.size()==2&&result["result"].isObject()&&result["error"].isObject()&&s3wire::decode(result["error"].toObject(),replyError)&&s3wire::decodeTestDestinationResult(result["result"].toObject())))callback({},error?error:uncertain());
  else callback(result["result"].toObject(),replyError);
 }
private:
 // A result that doesn't decode means the worker can't be trusted: a kept one is not used again.
 bool decoded(bool valid){if(!valid&&process_){refuse("result_invalid");resetProcess();}return valid;}
 // put.gd gives this helper up. The first reason is the one its log names (#3078).
 void refuse(const QString& reason){failed_=true;if(stopReason_.isEmpty())stopReason_=reason;}
 qint64 checkpointLimit()const{return limits_.checkpointDeadlineMs>0?limits_.checkpointDeadlineMs:300000;}
 QJsonObject envelope()const{return {{"role","s3-worker"},{"nonce",nonce_},{"generation",QString::number(generation_)}};}
 bool validEnvelope(const QJsonObject& object)const{return object["role"]=="s3-worker"&&object["nonce"]==nonce_&&object["generation"]==QString::number(generation_);}
 void answer(const QString& kind,const QString& rpc,const QJsonObject& data){auto value=envelope();value["kind"]=kind;value["replyTo"]=rpc;value["data"]=data;if(control_->send("checkpointAccepted",value).isEmpty())refuse("send_failed");}
 void receive(const QString& type,const QString& sequence,const QJsonObject& object){
  if(failed_||!validEnvelope(object)){refuse("unexpected_message");return;}
  if(type=="ready"&&!ready_&&!activated_&&object.size()==6&&object["build"].toObject()==build()&&object["contract"]==QString::fromUtf8(PUTGD_S3_BUILD_ID)&&object["safeDelete"]==bool(PUTGD_SDK_CURL_TRANSPORT)){ready_=true;return;}
  if(type=="observed"&&activated_&&!terminal_&&object.size()==5&&object["data"].isObject()){
   if(object["kind"]=="activated"&&!activationAcknowledged_&&object["data"].toObject()==QJsonObject{{"method",activeMethod_}}){activationAcknowledged_=true;activity_.restart();return;}
   if(object["kind"]=="alive"&&activationAcknowledged_&&object["data"].toObject().isEmpty()){activity_.restart();return;}
   if(object["kind"]=="uploadProgress"&&activationAcknowledged_&&activeMethod_=="upload"){
    const auto progress=UploadProgress::fromJson(object["data"].toObject());
    if(!progress||!progress->bytesTransferred||progress->bytesTotal!=uploadBytes_){refuse("unexpected_message");return;}
    activity_.restart();
    if(progress_)try{progress_(*progress);}catch(...){}
    answer("uploadProgress",sequence,{});activity_.restart();return;
   }
   // Per-request diagnostics (#148), batched by the worker; informational only.
   if(object["kind"]=="uploadTrace"&&activationAcknowledged_&&activeMethod_=="upload"){
    const auto data=object["data"].toObject();
    if(data.size()!=2||!data["records"].isArray()||data["records"].toArray().size()>64||!data["dropped"].isDouble()||data["dropped"].toInteger()<0){refuse("unexpected_message");return;}
    for(const auto& value:data["records"].toArray())if(!value.isObject()||!s3wire::decodeUploadTrace(value.toObject())){refuse("unexpected_message");return;}
    activity_.restart();
    if(trace_)for(const auto& value:data["records"].toArray())try{trace_(value.toObject());}catch(...){}
    if(const auto dropped=data["dropped"].toInteger())logging::debug(logS3(),"Upload diagnostics dropped",{{"records",dropped}});
    return;
   }
   refuse("unexpected_message");return;
  }
  if(type=="checkpoint"&&activated_&&activationAcknowledged_&&!terminal_&&object.size()==5&&object["kind"]=="result"&&object["data"].isObject()&&!pending_){terminal_=true;reply_=object["data"].toObject();exitDeadline_.start();answer("result","terminal",{});return;}
  // A kept worker says it is ready for the next call once it has the acknowledgement: in place of a
  // normal exit, the sign that nothing went wrong after its result.
  if(type=="idle"&&activeKeep_&&terminal_&&!idle_&&object.size()==3){idle_=true;return;}
  if(type!="observed"||!activated_||!activationAcknowledged_||terminal_||object.size()!=6||!object["kind"].isString()||!object["rpc"].isString()||!object["data"].isObject()||pending_){refuse("unexpected_message");return;}
  activity_.restart();
  const auto kind=object["kind"].toString(),rpc=object["rpc"].toString();bool ok=false;const auto number=rpc.toULongLong(&ok);
  if(!ok||number!=rpc_+1||QString::number(number)!=rpc){refuse("unexpected_message");return;}rpc_=number;
  const auto data=object["data"].toObject();
  if(kind=="credentials"){
   if(data.size()!=2||data["profileId"]!=destination_.profileId||data["reference"].toObject()!=destination_.credentialReference||!data["reference"].isObject()){refuse("unexpected_message");return;}
   const auto credentials=credentials_(destination_.profileId,destination_.credentialReference);
   answer(kind,rpc,{{"credentials",credentials?QJsonValue(s3wire::encode(*credentials)):QJsonValue(QJsonValue::Null)}});activity_.restart();return;
  }
  if(kind=="readiness"){
   if(data.size()!=1||data["destination"].toObject()!=destination_.toJson()||!data["destination"].isObject()){refuse("unexpected_message");return;}
   answer(kind,rpc,{{"error",s3wire::encode(readiness_(destination_))}});activity_.restart();return;
  }
  if(kind=="checkpoint"&&checkpoint_){
   if(data.size()!=1||!data["progress"].isObject()){refuse("unexpected_message");return;}
   pending_=std::make_shared<Ack>();pendingRpc_=rpc;checkpointDeadline_.start();
   const auto ack=pending_;
   try{checkpoint_(data["progress"].toObject(),[ack](Error error){std::lock_guard lock(ack->mutex);if(!ack->closed&&!ack->complete){ack->error=std::move(error);ack->complete=true;}});}
   catch(...){checkpointException_=true;std::lock_guard lock(ack->mutex);ack->error=uncertain();ack->complete=true;}
   // The host journal/cache callback owns this thread while it runs. Its time
   // remains charged to the total/checkpoint bounds, never to child silence.
   activity_.restart();
   return;
  }
  refuse("unexpected_message");
 }
 void flushAck(){
  if(!pending_)return;
  if(checkpointDeadline_.elapsed()>checkpointLimit()){refuse("checkpoint_deadline");return;}
  Error error;
  {std::lock_guard lock(pending_->mutex);if(!pending_->complete)return;error=pending_->error;pending_->closed=true;}
  answer("checkpoint",pendingRpc_,{{"error",s3wire::encode(error)}});pending_.reset();pendingRpc_.clear();activity_.restart();
 }
 Error run(const QString& method,const QJsonObject& request,const Destination& destination,const std::shared_ptr<std::atomic_bool>& cancellation,DurableCheckpoint checkpoint,QJsonObject& result,std::function<void(const UploadProgress&)> progress={},const std::shared_ptr<std::atomic_bool>& kill={}){
  // A kept worker that died while it waited can still look alive to QProcess for a moment. If it never
  // acknowledged this activation, nothing reached S3, so the call runs once more on a new worker.
  bool retry=false;
  auto again=checkpoint;auto progressAgain=progress;
  const auto error=runOnce(method,request,destination,cancellation,std::move(checkpoint),result,std::move(progress),kill,retry);
  if(!retry)return error;
  return runOnce(method,request,destination,cancellation,std::move(again),result,std::move(progressAgain),kill,retry);
 }
 Error runOnce(const QString& method,const QJsonObject& request,const Destination& destination,const std::shared_ptr<std::atomic_bool>& cancellation,DurableCheckpoint checkpoint,QJsonObject& result,std::function<void(const UploadProgress&)> progress,const std::shared_ptr<std::atomic_bool>& kill,bool& retryable){
  retryable=false;
  if(!s3wire::validateRequest(method,request))return invalidRequest(method,request);
  const bool reused=keep_&&process_!=nullptr;
  destination_=destination;checkpoint_=std::move(checkpoint);rpc_=0;activeMethod_=method;idle_=false;
  progress_=std::move(progress);uploadBytes_=method=="upload"?request["artifact"].toObject()["bytes"].toInteger():0;
  // A kept driver outlives its calls: nothing of this one stays behind when its worker can't start.
  if(!prepare(kill,cancellation)){checkpoint_={};progress_={};destination_={};return startFailure();}
  auto activate=envelope();activate["method"]=method;activate["request"]=request;
  activeKeep_=keep_;if(activeKeep_)activate["keep"]=true;
  // SDK CURL bounds each HTTP exchange; allow the complete driver's bounded
  // call chain, slow local artifact hashing and durable persistence separately.
  // A multipart upload makes up to three attempts per part plus its create,
  // listing, completion and abort calls; each part is bounded like one PUT.
  const auto resume=request["resume"].toObject();const qint64 parts=method=="upload"?qBound<qint64>(0LL,s3PartCount(request["artifact"].toObject()["bytes"].toInteger(),qBound<qint64>(0LL,resume["partBytes"].toInteger(),s3MaximumPartBytes)),s3MaximumParts):0;
  // A check of a recorded version can take four: HEAD with the version, HEAD of the current
  // object, the bucket versioning check and HEAD again unversioned. Refresh signs with that
  // answer and adds none; reconcile adds the link's versioning check and its HEAD (#1677).
  const qint64 calls=method=="testDestination"?20:method=="remove"?8:method=="abandon"?3:method=="upload"?6+parts*3+(parts?16:0):
                     method=="stat"||method=="refreshLink"?4:method=="reconcile"?3:1;
  const auto settings=destination.settings;
  const auto timeout=[&](const char* key){return qBound<qint64>(1LL,settings[key].toInteger(),2147483647LL);};
  const qint64 perCall=qMax<qint64>(timeout("requestTimeoutMs"),timeout("connectTimeoutMs")+timeout("lowSpeedTimeSeconds")*1000)+1000;
  // Clamped protocol domains keep all budget arithmetic below 2^63 even for
  // malformed direct driver calls, before child request validation rejects them.
  const qint64 bytes=method=="upload"?qBound<qint64>(0LL,request["artifact"].toObject()["bytes"].toInteger(),1099511627776LL):0;
  const qint64 hashBudget=qMax<qint64>(60000,((bytes+16383)/16384)*4000);
  const qint64 checkpoints=method=="testDestination"?12:method=="remove"?8:method=="upload"&&parts?4:0;
  const qint64 cancellationGrace=limits_.cancellationGraceMs>0?limits_.cancellationGraceMs:qBound<qint64>(30000LL,perCall+5000,120000LL);
  QElapsedTimer cancelDeadline;
  // A request that sends file bytes isn't bound by the request timeout, only by the
  // low-speed limit (#1758): allow up to three sends of every byte at that minimum rate.
  const qint64 transferBudget=bytes>0?3*((bytes*1000+timeout("lowSpeedBytesPerSecond")-1)/timeout("lowSpeedBytesPerSecond")):0;
  // A read or a DELETE whose connection is never set up is sent up to twice more, 0.25 s and 1 s
  // later (#2051): each of those is bounded by the connect timeout.
  const qint64 reconnects=calls*(2*timeout("connectTimeoutMs")+1250);
  const qint64 totalBudget=calls*perCall+reconnects+transferBudget+hashBudget+checkpoints*300000+60000;
  QElapsedTimer workDeadline;workDeadline.start();activity_.start();
  // A multipart upload learns how many idle upload slots it may borrow (#174).
  QElapsedTimer lanesPoll;lanesPoll.start();int lentLanes=0;const bool borrows=lanes_&&parts>1;
  activated_=true;control_->startRequest();if(control_->send("activate",activate).isEmpty())refuse("send_failed");
  while(process_->state()!=QProcess::NotRunning&&!failed_){
   // Quit (#1602): the helper is killed, not asked to stop, so it sends nothing more;
   // the work ends uncertain and keeps the last acknowledged progress.
   if(kill&&kill->load()){output_.killing("cancelled");process_->kill();process_->waitForFinished(5000);refuse("cancelled");break;}
   flushAck();
   if(borrows&&activationAcknowledged_&&!terminal_&&lanesPoll.elapsed()>=100){
    lanesPoll.restart();int lent=0;try{lent=qBound(0,lanes_(s3MaximumPartLanes-1),s3MaximumPartLanes-1);}catch(...){}
    if(lent!=lentLanes){auto value=envelope();value["lanes"]=lent;if(control_->send("lanes",value).isEmpty())refuse("send_failed");lentLanes=lent;}
   }
   if(cancellation&&cancellation->load()&&!cancelSent_){auto cancel=envelope();cancel["cancel"]=true;if(control_->send("shutdown",cancel).isEmpty())refuse("send_failed");cancelSent_=true;cancelDeadline.start();}
   process_->waitForReadyRead(20);
   if(!activationAcknowledged_&&workDeadline.elapsed()>10000)refuse("activation_deadline");
   if(activationAcknowledged_&&!pending_&&activity_.elapsed()>(limits_.childSilenceMs>0?limits_.childSilenceMs:15000))refuse("silent");
   if(workDeadline.elapsed()>totalBudget)refuse("work_deadline");
   if(pending_&&checkpointDeadline_.elapsed()>checkpointLimit())refuse("checkpoint_deadline");
   if(terminal_&&exitDeadline_.elapsed()>5000)refuse("exit_deadline");
   if(cancelSent_&&cancelDeadline.elapsed()>cancellationGrace)refuse("cancellation_deadline");
   if(activeKeep_&&idle_)break;
  }
  // Process EOF may leave a final complete frame buffered.
  if(!failed_&&process_->bytesAvailable())process_->waitForReadyRead(1);
  // A one-shot worker's result counts only after it exits normally; a kept one's after it says it is idle.
  const bool success=!failed_&&!checkpointException_&&terminal_&&(activeKeep_?idle_&&process_->state()!=QProcess::NotRunning:
                     process_->state()==QProcess::NotRunning&&process_->exitStatus()==QProcess::NormalExit&&process_->exitCode()==0);
  if(success)result=reply_;
  retryable=!success&&reused&&!activationAcknowledged_&&!cancelSent_&&!(kill&&kill->load())&&!(cancellation&&cancellation->load());
  // A kept worker that was asked to cancel is not used again.
  if(success&&activeKeep_&&!cancelSent_){activated_=activationAcknowledged_=terminal_=idle_=cancelSent_=checkpointException_=false;reply_={};pending_.reset();}
  else {if(cancelSent_)refuse("cancelled");else if(checkpointException_)refuse("checkpoint_failed");resetProcess();}
  activeKeep_=false;checkpoint_={};progress_={};destination_={};return success?Error{}:uncertain(method);
 }
 void closePrepared(){
  if(process_&&ready_&&!activated_&&!failed_){auto value=envelope();value["cancel"]=true;control_->send("shutdown",value);process_->waitForFinished(10000);}
  resetProcess();
 }
 void resetProcess(){
  if(pending_){std::lock_guard lock(pending_->mutex);pending_->closed=true;}pending_.reset();
  if(control_)control_->stop();
  bool requested=false;
  if(process_&&process_->state()!=QProcess::NotRunning){requested=true;if(!stopReason_.isEmpty())output_.killing(stopReason_,{{"messages",control_?control_->recentFrames():0}});process_->closeWriteChannel();process_->terminate();if(!process_->waitForFinished(1000)){process_->kill();process_->waitForFinished(2000);}}
  if(process_&&output_.pid()>0) {
   output_.append(process_->readAllStandardError());
   output_.finished(process_->exitCode(),process_->exitStatus(),requested);
  }
  control_.reset();process_.reset();ready_=false;stderrBytes_=0;stopReason_.clear();
 }
 QString path_,nonce_,pendingRpc_,activeMethod_,stopReason_;QElapsedTimer activity_,checkpointDeadline_,exitDeadline_;quint64 generation_=0,rpc_=0;CredentialLookup credentials_;ReadinessCheck readiness_;
 std::unique_ptr<QProcess> process_;std::unique_ptr<UiControl> control_;std::shared_ptr<Ack> pending_;
 S3ProcessLimits limits_;Destination destination_;DurableCheckpoint checkpoint_;QJsonObject reply_;
 std::function<void(const UploadProgress&)> progress_;qint64 uploadBytes_=0;
 std::function<int(int)> lanes_;std::function<void(const QJsonObject&)> trace_;
 bool ready_=false,activated_=false,activationAcknowledged_=false,terminal_=false,failed_=false,cancelSent_=false,checkpointException_=false;qint64 stderrBytes_=0;
 bool keep_=false,activeKeep_=false,idle_=false;
 Error startError_;
 HelperOutput output_{"putgd-s3-worker",logS3(),true};
};
}
S3Driver* createS3ProcessDriver(const QString& path,CredentialLookup credentials,ReadinessCheck readiness,Error& error,S3ProcessLimits limits,std::shared_ptr<std::atomic_bool> stop){
 auto driver=std::make_unique<ProcessDriver>(path,std::move(credentials),std::move(readiness),limits);
 if(!driver->prepare(stop)){error=driver->startFailure();return nullptr;}return driver.release();
}
}
