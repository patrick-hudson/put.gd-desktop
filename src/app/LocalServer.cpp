#include "core/ByteSize.h"
#include "putgd/strings/resident.h"
#include "core/LinkFormat.h"
#include "core/StorageReceipt.h"
#include "LocalServer.h"
#include "RecordingBackend.h"
#include "ScrollBackend.h"
#include "FalseAlarmReports.h"
#include "client/SessionProtocol.h"
#include "core/BuildInfo.h"
#include "core/Log.h"
#include <QUuid>
#include <QRandomGenerator>
#include <array>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <cmath>
#include <climits>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif
namespace putgd {
namespace {
constexpr qsizetype maximumRequest=1024*1024;
Error invalid() {return {"invalid_request",putgd::strings::resident::failure::invalid_request(),{}};}
bool fields(const QJsonObject& object,const QStringList& required,const QStringList& optional={}) {for(auto it=object.begin();it!=object.end();++it)if(!required.contains(it.key())&&!optional.contains(it.key()))return false;for(const auto& key:required)if(!object.contains(key))return false;return true;}
bool string(const QJsonObject& object,const QString& key,int max=256) {return object[key].isString()&&!object[key].toString().isEmpty()&&object[key].toString().size()<=max;}
// Protocol rejections are logged with the method name only, never parameters.
void logRejection(const QString& method,const Error& error) {
 static const QStringList codes{"invalid_request","invalid_json","request_too_large","unsupported_version","wrong_session","unknown_method"};
 if(!codes.contains(error.code))return;
 static const QRegularExpression name("^[A-Za-z][A-Za-z0-9._]{0,63}$");
 logging::warning(logIpc(),"Session request rejected",{{"method",name.match(method).hasMatch()?method:QStringLiteral("<invalid>")},{"code",error.code}});
}
}
LocalServer::LocalServer(SettingsService& settings,OperationService& operations,HistoryService& history,QObject* parent):QObject(parent),residentEpoch_(QUuid::createUuid().toString(QUuid::WithoutBraces)),personToken_(QString::fromLatin1(QByteArray::fromStdString([]{std::array<quint32,8> words{};QRandomGenerator::system()->fillRange(words.data(),words.size());return std::string(reinterpret_cast<const char*>(words.data()),sizeof(words));}()).toHex())),settings_(settings),operations_(operations),history_(history) {connect(&server_,&LocalIpcServer::newConnection,this,&LocalServer::accept);}
QString LocalServer::defaultRuntimeDirectory() {const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);return runtime.isEmpty()?QString{}:QDir(runtime).filePath("putgd");}
QString LocalServer::defaultSocketPath() {return QDir(defaultRuntimeDirectory()).filePath("session.sock");}
Result LocalServer::listen(const QString& supplied) {
 const auto runtime=supplied.isEmpty()?defaultRuntimeDirectory():supplied;
 if(runtime.isEmpty()||!QDir::isAbsolutePath(runtime))return {{"session_unavailable",putgd::strings::resident::local_server::no_user_runtime_directory(),{}},false};
 QFileInfo fi(runtime);if(fi.isSymLink())return {{"session_unavailable",putgd::strings::resident::local_server::runtime_directory_must_not_be(),{}},false};
 if(!QDir().mkpath(runtime))return {{"session_unavailable",putgd::strings::resident::local_server::cannot_create_runtime_directory(),{}},false};
#ifdef Q_OS_UNIX
 struct stat status{};const auto bytes=QFile::encodeName(runtime);if(::lstat(bytes.constData(),&status)!=0||status.st_uid!=::getuid()||!S_ISDIR(status.st_mode))return {{"session_unavailable",putgd::strings::resident::local_server::runtime_directory_has_a_different(),{}},false};
#endif
 if(!QFile::setPermissions(runtime,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner))return {{"session_unavailable",putgd::strings::resident::local_server::cannot_restrict_runtime_permissions(),{}},false};
 const auto path=QDir(runtime).filePath("session.sock");
 // Probe an existing endpoint. Never unlink a live resident session.
 if(QFileInfo::exists(path)) {const auto probe=probeLocalSession(path,200);if(probe==LocalSessionState::Connected)return {{"session_running",putgd::strings::resident::local_server::a_resident_process_already_owns(),{}},false};
#ifdef Q_OS_UNIX
  struct stat socketStatus{};const auto encoded=QFile::encodeName(path);if(::lstat(encoded.constData(),&socketStatus)!=0||socketStatus.st_uid!=::getuid()||!S_ISSOCK(socketStatus.st_mode))return {{"session_unavailable",putgd::strings::resident::local_server::existing_endpoint_is_not_an(),{}},false};
#endif
  if(probe!=LocalSessionState::Absent)return {{"session_unavailable",putgd::strings::resident::local_server::cannot_establish_whether_the_existing(),{}},false};
  if(!LocalIpcServer::removeServer(path))return {{"session_unavailable",putgd::strings::resident::local_server::cannot_remove_stale_session_socket(),{}},false};
 }
 if(!server_.listen(path))return {{"session_unavailable",putgd::strings::resident::local_server::cannot_listen_on_user_session(),{}},false};
 return {{},true};
}
// Most methods answer at once. Recording commands that wait on the helper are
// answered only after it, so their wait outlasts its deadline; exports reply
// when they start (see RecordingService::exportTo) and need no longer wait.
int LocalServer::replyDeadlineMs(const QString& method) {
 constexpr int base=15000;
 static_assert(recording::helperProbeMs+recording::helperStartupMs<=recordingProbeReplyMs);
 static_assert(recording::helperStopMs<=recordingStopReplyMs);
 static_assert(scroll::helperProbeMs<=scrollProbeReplyMs);
 static_assert(scroll::helperProbeMs+scroll::helperStartupMs+scroll::helperCommandMs<=scrollPrepareReplyMs);
 // A record or scroll invoke can run the first capability probe or stop the helper (#3607).
 if(method=="scroll.prepare"||method=="action.invoke")return scrollPrepareReplyMs+base;
 if(method=="scroll.capabilities")return scrollProbeReplyMs+base;
 if(method=="scroll.stop")return scroll::helperStopMs+base;
 if(method.startsWith("scroll."))return scroll::helperStartupMs+scroll::helperCommandMs+base;
 if(method=="recording.stop")return recordingStopReplyMs+base;
 if(QStringList{"recording.capabilities","recording.microphones","recording.prepare"}.contains(method))return recordingProbeReplyMs+base;
 // Answered once the running job has stopped.
 if(method=="text.cancel")return textjob::maximumDeadlineMs+base;
 if(QStringList{"recording.select","recording.start","recording.pause","recording.resume","recording.raise","recording.overlay","recording.audio","recording.preview","recording.review"}.contains(method))return recording::helperCommandMs+base;
 // Reading the logs and compressing up to 20 MiB stays well inside 45 s; an
 // upload adds the destination test and the upload itself (#123).
 if(method=="diagnostics.bundle")return diagnosticsBundleReplyMs;
 if(method=="diagnostics.uploadTarget")return diagnosticsUploadTargetReplyMs;
 if(method=="history.preview")return historyPreviewReplyMs;
 // history.qr refreshes an expired link first, as Copy link does (#1428).
 if(method=="history.copyLink"||method=="history.copyLinks"||method=="history.qr")return 630000;
 // editor.apply with redactText answers when recognition is done, not at once.
 if(method=="editor.apply")return textjob::maximumDeadlineMs+base;
 if(method=="history.unlockLinkCredentials"||method=="history.unlockCredentials")return 300000;
 // An error log step runs the session method it stands for: unlocking can wait on a keyring prompt (#1753).
 if(method=="errors.act")return 300000;
 // Checking a large folder over GVfs or KIOFuse stats every file before the reply.
 if(method=="upload.files")return uploadFilesReplyMs;
 // #2179: a share waits for automatic cleanup to stop and checks every item's copy before it answers.
 if(method=="page.share"||method=="page.addToDraft"||method=="page.draft")return pageShareReplyMs;
 if(method=="settings.importUploader")return uploaderImportReplyMs;
 if(method=="operation.reportFalseAlarm")return falseAlarmReplyMs;
 // #2183: Save a copy of a capture too large to edit writes it whole, under a 65 s helper deadline.
 if(method=="editor.saveCopy")return 65000+base;
 // Setup runs gsettings and waits for the Shell, each with its own bound.
 if(method=="desktop.setup.recheck")return desktopSetupRecheckReplyMs;
 // The checker child has 40 s of its own (#293).
 if(method=="update.check")return UpdateService::childTimeoutMs+base;
 // PaddleOCR model SHA-256 verification and lifecycle calls (#2364).
 if(method=="text.status"||method=="text.downloadModel"||method=="text.cancelModelDownload"||method=="text.deleteModel")return 30000+base;
 if(method=="app.handover")return 10000;
 return base;
}
// A host's delete keys (Imgur's) delete an upload by themselves: History's store keeps them, and no reply carries them,
// whichever method's document holds them (history.list and .detail, a deletion's preparation, acceptance and progress).
QJsonObject LocalServer::response(const QString& requestId,const Error& error,const QJsonObject& result) {return {{"schemaVersion",1},{"requestId",requestId},{"ok",!error},{"result",error?QJsonObject{}:StorageReceipt::withoutDeleteKeys(result).toObject()},{"error",StorageReceipt::withoutDeleteKeys(error.toJson())}};}
void LocalServer::accept() {
 while(auto* socket=server_.nextPendingConnection()) {
  if(clients_.size()>=64) {socket->disconnectFromServer();socket->deleteLater();continue;}
  clients_.insert(socket);socket->setReadBufferSize(maximumRequest+1);socket->setProperty("bytes",QByteArray{});socket->setProperty("handled",false);
  auto* deadline=new QTimer(socket);deadline->setSingleShot(true);deadline->start(10000);connect(deadline,&QTimer::timeout,socket,[socket] {socket->disconnectFromServer();});
  connect(socket,&LocalIpcConnection::disconnected,this,[this,socket] {clients_.remove(socket);socket->deleteLater();});
  connect(socket,&LocalIpcConnection::readyRead,this,[this,socket,deadline] {
   if(socket->property("handled").toBool())return;
   auto bytes=socket->property("bytes").toByteArray();bytes+=socket->readAll();
   auto send=[socket](QString id,Error e,QJsonObject result) {logRejection({},e);socket->sendAndClose(QJsonDocument(response(id,e,result)).toJson(QJsonDocument::Compact)+'\n');};
   if(bytes.size()>maximumRequest) {socket->setProperty("bytes",QByteArray{});socket->setProperty("handled",true);socket->stopReading();deadline->stop();send({}, {"request_too_large",putgd::strings::resident::local_server::request_too_large(),{}},{});return;}
   if(!bytes.contains('\n')) {socket->setProperty("bytes",bytes);return;}
   socket->setProperty("bytes",QByteArray{});
   socket->setProperty("handled",true);socket->stopReading();deadline->stop();
   if(bytes.indexOf('\n')!=bytes.size()-1) {send({},invalid(),{});return;}
   QJsonParseError parseError;auto doc=QJsonDocument::fromJson(bytes,&parseError);if(parseError.error!=QJsonParseError::NoError||!doc.isObject()) {send({}, {"invalid_json",putgd::strings::resident::local_server::request_must_be_a_json(),{}},{});return;}
   auto request=doc.object();const auto id=request["requestId"].toString();QPointer<LocalIpcConnection> guarded(socket);
   dispatch(request,[guarded,id](Error e,QJsonObject result) {if(guarded) {guarded->sendAndClose(QJsonDocument(response(id,e,result)).toJson(QJsonDocument::Compact)+'\n');}});
  });
 }
}
bool LocalServer::fromPerson(const QJsonObject& params) const {
 const auto given=params["person"].toString().toLatin1();const auto token=personToken_.toLatin1();
 if(token.isEmpty()||given.size()!=token.size())return false;
 char difference=0;for(qsizetype i=0;i<token.size();++i)difference|=char(given.at(i)^token.at(i));
 return difference==0;
}
void LocalServer::dispatch(const QJsonObject& request,JsonReply reply) {
 reply=[guarded=QPointer<LocalServer>(this),reply=std::move(reply),method=request["method"].toString().left(64),params=request["params"].toObject()](Error error,QJsonObject result){if(error)logRejection(method,error);if(guarded)guarded->noteOutcome(method,params,error);reply(std::move(error),std::move(result));};
 if(!fields(request,{"schemaVersion","requestId","session","method","params"})||!string(request,"requestId",128)||!string(request,"method",64)||!request["params"].isObject()||!request["session"].isString()) {reply(invalid(),{});return;}
 if(!request["schemaVersion"].isDouble()||request["schemaVersion"].toDouble()!=1) {reply({"unsupported_version",putgd::strings::resident::local_server::request_schema_version(),{}},{});return;}
 if(request["session"].toString()!=socketPath()) {reply({"wrong_session",putgd::strings::resident::local_server::request_targets_a_different_resident(),{}},{});return;}
 const auto method=request["method"].toString();const auto p=request["params"].toObject();
 if(stopping_){reply({"ui_stopping",putgd::strings::resident::handover::stopping(),{}},{});return;}
 if(method=="app.handover") {
  if(!fields(p,{"image","version","channel","view","background"})||
     !string(p,"image",4096)||!QDir::isAbsolutePath(p["image"].toString())||
     !p["version"].isString()||p["version"].toString().size()>128||
     !p["channel"].isString()||!QStringList{"","stable","nightly"}.contains(p["channel"].toString())||
     !p["view"].isString()||!QStringList{"settings","history","activity"}.contains(p["view"].toString())||
     !p["background"].isBool()){reply(invalid(),{});return;}
  if(!handover_){reply({"handover_unavailable",putgd::strings::resident::local_server::handover_unavailable(),{}},{});return;}
  handover_(p,std::move(reply));
  return;
 }
 if(!operations_.ready()&&(method.startsWith("operation.")||method.startsWith("history.")||method.startsWith("delete.")||method=="cache.clear"||(method.startsWith("recording.")&&method!="recording.capabilities"&&method!="recording.windows"&&method!="recording.microphones"))) {reply(operations_.notReadyError(),{});return;}
 if(method=="ui.quit") {
  if(!p.isEmpty()){reply(invalid(),{});return;}
  if(!uiQuit_){reply({"ui_unavailable",putgd::strings::resident::local_server::resident_has_no_application_quit(),{}},{});return;}
  // No deletion is admitted once the quit is accepted, not only once it runs (#1602).
  history_.stopDeletions();
  const auto quit=uiQuit_;QPointer<LocalServer> guarded(this);
  reply({},{{"quitting",true}});
  if(guarded)QTimer::singleShot(0,guarded,quit);
  return;
 }
 if(method=="ui.show") {
  // updates: Settings scrolled to Updates, as the rail's Update available link opens it (#293).
  // Council 2026-12-02: uploadFiles (encrypt: Upload encrypted files…) and albumImages open their pickers.
  // otherUploads (profileId): that destination's "Other uploads go to", focused, as a refusal's Choose what happens opens it.
  if(!fields(p,{"view"},{"encrypt","profileId"})||!QStringList{"settings","updates","history","activity","destinations","about","editFile","errors","uploadFiles","albumImages","otherUploads"}.contains(p["view"].toString())
     ||(p.contains("encrypt")&&(p["view"]!="uploadFiles"||!p["encrypt"].isBool()))||(p["view"]=="otherUploads")!=p.contains("profileId")||(p.contains("profileId")&&!string(p,"profileId",64))){reply(invalid(),{});return;}
  if(!uiActivation_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  if(p["view"]=="otherUploads"){
   const auto id=p["profileId"].toString();if(!settings_.snapshot().profiles.contains(id)){reply({"profile_not_found",putgd::strings::resident::local_server::no_destination_has_id(),{}},{});return;}
   uiActivation_("otherUploads:"+id,[reply=std::move(reply),id](Error error){reply(error,{{"shown","otherUploads"},{"profileId",id}});});return;
  }
  auto view=p["view"].toString();
  // The bar, the tray and agents decide alike (OperationService::uploadFilesView): an encrypted upload whose check
  // hasn't passed opens that destination's Encrypted links card and answers its refusal; nothing else opens.
  if(view=="uploadFiles"){
   Error refusal;view=operations_.uploadFilesView(p["encrypt"].toBool(),refusal);
   if(view.isEmpty()){reply(refusal,{});return;}
   if(refusal){uiActivation_(view,[reply=std::move(reply),refusal](Error error){reply(error?error:refusal,{});});return;}
  }
  uiActivation_(view,[reply=std::move(reply),view](Error error){reply(error,{{"shown",view.section(':',0,0)}});});return;
 }
 // Drives the open Settings window the way a user does (Move up / Move down).
 if(method=="ui.moveDestination") {
  if(!fields(p,{"direction"},{"profileId"})||!QStringList{"up","down"}.contains(p["direction"].toString())||(p.contains("profileId")&&!string(p,"profileId",64))){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("moveDestination",p,std::move(reply));return;
 }
 // #1361: drives the Custom uploader form in the open Destinations page the way a
 // user does. import reads a .sxcu file into the form, where its secret values wait,
 // masked, until store; the reply is the form's state and never carries a value.
 if(method=="ui.customUploader") {
  static const QStringList actions{"inspect","import","openImport","closeImport","store","test"};const auto action=p["action"].toString();
  if(!fields(p,{"action"},{"path","profileId"})||!actions.contains(action)||(action=="import")!=p.contains("path")||(p.contains("path")&&(!string(p,"path",4096)||!QDir::isAbsolutePath(p["path"].toString())))||(p.contains("profileId")&&!string(p,"profileId",64))){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("customUploader",p,std::move(reply));return;
 }
 // #2149: the shown Proton destination and what its helper is loading now; inspect only.
 if(method=="ui.protonDestination") {
  if(!fields(p,{"action"},{})||p["action"]!="inspect"){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("protonDestination",p,std::move(reply));return;
 }
 // #1871: the SFTP form in the open Destinations page, edited, pasted into, tested, trusted and
 // its folder created as a user does. Settings values only (the SSH key file's path among them,
 // #1892), never a password or passphrase.
 if(method=="ui.sftpDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"paste",{"text","profileId"}},{"add",{"label"}},
   {"test",{"profileId"}},{"trust",{"fingerprint","profileId"}},{"createFolder",{"profileId"}},{"store",{"profileId"}},{"clear",{"field","profileId"}}};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  // keyFile (#1892): the SSH key file's path, a setting like the others; empty clears it.
  if(valid&&action=="set")valid=QStringList{"server","user","folder","publicUrlBase","keyFile"}.contains(p["field"].toString())&&p["value"].isString()&&p["value"].toString().size()<=4096;
  if(valid&&action=="paste")valid=string(p,"text",4096);
  if(valid&&action=="trust")valid=string(p,"fingerprint",128);
  if(valid&&action=="clear")valid=p["field"]=="password"||p["field"]=="passphrase";
  if(valid&&action=="add")valid=string(p,"label",128);
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("sftpDestination",p,std::move(reply));return;
 }
 // #1678: the Cloudflare R2 form in the open Destinations page, edited, pasted into and moved to
 // (from an S3 destination on R2) as a user does. Settings values only, never credentials.
 if(method=="ui.r2Destination") {
  // Each action takes only its own fields (#1699): add a label; set a field and value; paste text;
  // inspect, set, paste and move an optional profileId.
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"paste",{"text","profileId"}},{"move",{"profileId"}},{"add",{"label"}}};
  static const QStringList fieldNames{"accountId","jurisdiction","bucket","objectPrefix","linkMode","linkValidityDays","publicUrlBase","connectTimeoutMs","requestTimeoutMs","lowSpeedBytesPerSecond","lowSpeedTimeSeconds","advanced"};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=p.contains("field")&&p.contains("value")&&fieldNames.contains(p["field"].toString())&&p["value"].isString()&&p["value"].toString().size()<=2048
   &&(p["field"]!="advanced"||p["value"]=="open"||p["value"]=="closed");
  if(valid&&action=="paste")valid=string(p,"text",2048);
  if(valid&&action=="add")valid=string(p,"label",128);
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("r2Destination",p,std::move(reply));return;
 }
 // #2339: the Google Cloud Storage form in the open Destinations page, edited and tested as a
 // user does. Settings values only, never Service Account JSON credentials.
 if(method=="ui.gcsDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"add",{"label"}},
   {"test",{"profileId"}},{"store",{"profileId"}}};
  static const QStringList fieldNames{"bucket","objectPrefix","linkMode","linkValidityDays","publicUrlBase","storageClass","connectTimeoutMs","requestTimeoutMs","advanced"};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=p.contains("field")&&p.contains("value")&&fieldNames.contains(p["field"].toString())&&p["value"].isString()&&p["value"].toString().size()<=2048
   &&(p["field"]!="advanced"||p["value"]=="open"||p["value"]=="closed");
  if(valid&&action=="add")valid=string(p,"label",128);
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("gcsDestination",p,std::move(reply));return;
 }
 // #2346: the Google Drive form in the open Destinations page, driven as a user drives it.
 // Settings values and button presses only, never OAuth client secrets or tokens.
 if(method=="ui.gdriveDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"add",{"label"}},
   {"signIn",{"profileId"}},{"cancelSignIn",{"profileId"}},{"openBrowser",{"profileId"}},{"signOut",{"profileId"}},
   {"refreshFolders",{"profileId"}},{"createFolder",{"name","profileId"}},{"customClient",{"value","profileId"}},
   {"clearClient",{"profileId"}},{"store",{"profileId"}},{"test",{"profileId"}},{"unlock",{"profileId"}}};
  static const QStringList fieldNames{"folderId","shareByDefault","connectTimeoutMs","requestTimeoutMs"};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=p.contains("field")&&p.contains("value")&&fieldNames.contains(p["field"].toString())&&p["value"].isString()&&p["value"].toString().size()<=512;
  if(valid&&action=="add")valid=string(p,"label",128);
  if(valid&&action=="createFolder")valid=string(p,"name",255);
  if(valid&&action=="customClient")valid=p["value"]=="show"||p["value"]=="hide";
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("gdriveDestination",p,std::move(reply));return;
 }
 // Uguu: its form in the open Destinations page, driven as a user drives it. Settings values
 // and button presses only; Uguu takes no credentials.
 if(method=="ui.uguuDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"add",{"label"}},{"test",{"profileId"}}};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=p["value"].isString()&&((p["field"]=="server"&&p["value"].toString().size()<=2048)||(p["field"]=="allowInsecureHttp"&&(p["value"]=="true"||p["value"]=="false")));
  if(valid&&action=="add")valid=string(p,"label",128);
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("uguuDestination",p,std::move(reply));return;
 }
 // #2359: the Dropbox form in the open Destinations page, driven as a user drives it.
 // Settings values and button presses only, never App key overrides or OAuth tokens.
 if(method=="ui.dropboxDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"add",{"label"}},
   {"signIn",{"profileId"}},{"cancelSignIn",{"profileId"}},{"openBrowser",{"profileId"}},{"signOut",{"profileId"}},
   {"refreshFolders",{"profileId"}},{"createFolder",{"name","profileId"}},{"customClient",{"value","profileId"}},
   {"clearClient",{"profileId"}},{"store",{"profileId"}},{"test",{"profileId"}},{"unlock",{"profileId"}}};
  static const QStringList fieldNames{"folderPath","shareByDefault","connectTimeoutMs","requestTimeoutMs"};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=p.contains("field")&&p.contains("value")&&fieldNames.contains(p["field"].toString())&&p["value"].isString()&&p["value"].toString().size()<=1024;
  if(valid&&action=="add")valid=string(p,"label",128);
  if(valid&&action=="createFolder")valid=string(p,"name",255);
  if(valid&&action=="customClient")valid=p["value"]=="show"||p["value"]=="hide";
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("dropboxDestination",p,std::move(reply));return;
 }
 // Catbox and Litterbox: their form in the open Destinations page, driven as a user drives it.
 // Settings values and button presses only; a userhash is typed in the window, never sent here.
 if(method=="ui.catboxDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"add",{"label","provider"}},
   {"test",{"profileId"}},{"store",{"profileId"}},{"clearUserhash",{"profileId"}},{"unlock",{"profileId"}}};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=p["value"].isString()&&((p["field"]=="uploads"&&(p["value"]=="anonymous"||p["value"]=="userhash"))||(p["field"]=="expiry"&&QStringList{"1h","12h","24h","72h"}.contains(p["value"].toString())));
  if(valid&&action=="add")valid=string(p,"label",128)&&(!p.contains("provider")||p["provider"]=="catbox"||p["provider"]=="litterbox");
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("catboxDestination",p,std::move(reply));return;
 }
 // Imgur: its form in the open Destinations page, driven as a user drives it, and the "Other uploads
 // go to" card of any destination that shows it. Settings values and button presses only; Imgur
 // takes no credentials, and signing in happens in the browser window Sign in opens.
 if(method=="ui.imgurDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"add",{"label"}},{"set",{"field","value","profileId"}},
   {"setOtherUploads",{"otherUploads","profileId"}},{"addOtherUploads",{"provider","label","profileId"}},
   {"test",{"profileId"}},{"check",{"profileId"}},{"signIn",{"profileId"}},{"signOut",{"profileId"}}};
  const auto action=p["action"].toString();
  bool valid=allowed.contains(action)&&p["action"].isString();
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=p["value"].isString()&&((p["field"]=="account"&&(p["value"]=="anonymous"||p["value"]=="signedIn"))||(p["field"]=="browser"&&QStringList{"auto","chromium","firefox"}.contains(p["value"].toString()))||(p["field"]=="browserPath"&&p["value"].toString().size()<=4096&&!p["value"].toString().contains('\n')));
  if(valid&&action=="add")valid=string(p,"label",128);
  if(valid&&action=="setOtherUploads")valid=p["otherUploads"].isString()&&p["otherUploads"].toString().size()<=64;
  if(valid&&action=="addOtherUploads")valid=string(p,"label",128)&&string(p,"provider",64);
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("imgurDestination",p,std::move(reply));return;
 }
 // #1872: the Nextcloud and WebDAV forms in the open Destinations page, edited and signed in as a
 // user does. Settings values and button presses only, never a credential.
 // #2079: Destinations → Encrypted links as a user drives it: inspect, mode {mode}, unlock or (#2118) test.
 // #2118: show {profileId} opens Destinations at that destination's card, as the tray's Capture region
 // (encrypted) does while its check doesn't pass.
 if(method=="ui.encryptedLinks") {
  if(!fields(p,{"action"},{"profileId","mode"})||!QStringList{"inspect","mode","unlock","test","show"}.contains(p["action"].toString())||(p["action"]=="mode")!=p.contains("mode")||(p.contains("mode")&&!QStringList{"off","on","passphrase"}.contains(p["mode"].toString()))||(p.contains("profileId")&&!string(p,"profileId",64))||(p["action"]=="show"&&!p.contains("profileId"))){reply(invalid(),{});return;}
  if(p["action"]=="show"){
   if(!uiActivation_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
   const auto id=p["profileId"].toString();if(!settings_.snapshot().profiles.contains(id)){reply({"profile_not_found",putgd::strings::resident::local_server::no_destination_has_id(),{}},{});return;}
   // #2145: a destination that can never encrypt has no card to open; nothing opens, and the answer says why.
   // One whose mode is still on keeps its card in Settings (so Off is reachable), and opens as usual.
   const auto mode=settings_.snapshot().profiles.value(id).value("encrypt").toObject().value("mode").toString(QStringLiteral("off"));
   if(const auto unavailable=operations_.encryptUnavailableFor(id);!unavailable.isEmpty()&&mode=="off"){reply({"encrypt_unavailable",unavailable,{{"profileId",id}}},{});return;}
   uiActivation_("encryptedLinks:"+id,[reply=std::move(reply),id](Error error){reply(error,{{"shown","encryptedLinks"},{"profileId",id}});});return;
  }
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("encryptedLinks",p,std::move(reply));return;
 }
 // Share as one page (#2179). Every field is checked here; unknown fields are refused.
 if(method=="page.share"||method=="page.inspect"||method=="page.draft"||method=="page.addToDraft") {
  if(!pages_){reply({"page_unavailable",putgd::strings::resident::local_server::resident_cant_share_albums(),{}},{});return;}
  const auto oneLine=[](const QString& text){return !text.contains('\n')&&!text.contains('\r');};
  if(method=="page.share") {
   const auto whole=[&](const char* key){return p[key].isDouble()&&p[key].toDouble()>=0&&p[key].toDouble()==double(p[key].toInteger());};
   bool valid=fields(p,{},{"items","fromDraft","revision","expectRevision","destinationFingerprint","title","profileId","encrypt","sensitiveText"})&&(p.contains("items")!=p.contains("fromDraft"))
    &&(!p.contains("fromDraft")||p["fromDraft"]==true)&&(!p.contains("title")||(p["title"].isString()&&p["title"].toString().size()<=PageService::maximumTitle&&oneLine(p["title"].toString())))
    &&(!p.contains("profileId")||string(p,"profileId",64))
    // #2179: the fingerprint of the destination the window showed, only with fromDraft.
    &&(!p.contains("destinationFingerprint")||(p.contains("fromDraft")&&string(p,"destinationFingerprint",64)))&&(!p.contains("sensitiveText")||p["sensitiveText"]=="prompt"||p["sensitiveText"]=="report")
    // #2179: the draft revision the window showed (expectRevision, or its older name revision), only with fromDraft:
    // a whole number.
    &&(!p.contains("revision")||(p.contains("fromDraft")&&whole("revision")))&&(!p.contains("expectRevision")||(p.contains("fromDraft")&&whole("expectRevision")))
    // One name or the other, never both (two values would leave one unchecked).
    &&!(p.contains("revision")&&p.contains("expectRevision"));
   if(valid&&p.contains("items")){const auto items=p["items"].toArray();valid=p["items"].isArray()&&!items.isEmpty()&&items.size()<=PageService::maximumItems;
    for(const auto& value:items){const auto item=value.toObject();valid=valid&&value.isObject()&&fields(item,{"historyId"},{"caption"})&&string(item,"historyId",128)&&(!item.contains("caption")||(item["caption"].isString()&&item["caption"].toString().size()<=PageService::maximumCaption));}}
   const auto encrypt=p["encrypt"].toObject();
   if(valid&&p.contains("encrypt"))valid=p["encrypt"].isObject()&&fields(encrypt,{"enabled"},{"passphrase"})&&encrypt["enabled"].isBool()
    &&(!encrypt.contains("passphrase")||(encrypt["enabled"].toBool()&&string(encrypt,"passphrase",1024)&&encrypt["passphrase"].toString().normalized(QString::NormalizationForm_C).toUtf8().size()<=1024&&oneLine(encrypt["passphrase"].toString())));
   if(!valid){reply(invalid(),{});return;}
   pages_->share(p,std::move(reply));return;
  }
  if(method=="page.inspect"){if(!fields(p,{"id"})||!string(p,"id",128)){reply(invalid(),{});return;}pages_->inspect(p["id"].toString(),std::move(reply));return;}
  if(method=="page.draft"){
   const auto action=p["action"].toString();
   // A revision is a whole number; discard may name the one it was based on (expectRevision, or its older name
   // revision), set must.
   const auto wholeAt=[&](const char* key){const auto v=p[key];return v.isDouble()&&v.toDouble()>=0&&v.toDouble()==double(v.toInteger());};
   const bool valid=p["action"].isString()&&(action=="set"?fields(p,{"action","draft","revision"})&&p["draft"].isObject()&&wholeAt("revision")
    :action=="discard"?fields(p,{"action"},{"revision","expectRevision"})&&(!p.contains("revision")||wholeAt("revision"))&&(!p.contains("expectRevision")||wholeAt("expectRevision"))
     &&!(p.contains("revision")&&p.contains("expectRevision"))
    :action=="get"&&fields(p,{"action"}));
   if(!valid){reply(invalid(),{});return;}
   pages_->draft(action,p,std::move(reply));return;
  }
  // Exactly one of historyIds (History items) and paths (images on this computer, each an absolute path), with the
  // same answer.
  if(fields(p,{"paths"})){
   if(!p["paths"].isArray()||p["paths"].toArray().isEmpty()||p["paths"].toArray().size()>PageService::maximumPaths){reply(invalid(),{});return;}
   QStringList paths;for(const auto& path:p["paths"].toArray()){const auto text=path.toString();if(!path.isString()||text.isEmpty()||text.size()>4096||!text.startsWith('/')||text.contains(QChar(0))){reply(invalid(),{});return;}paths.append(text);}
   pages_->addImages(paths,std::move(reply));return;
  }
  if(!fields(p,{"historyIds"})||!p["historyIds"].isArray()||p["historyIds"].toArray().isEmpty()||p["historyIds"].toArray().size()>PageService::maximumAdd){reply(invalid(),{});return;}
  QStringList ids;for(const auto& id:p["historyIds"].toArray()){if(!id.isString()||id.toString().isEmpty()||id.toString().size()>128){reply(invalid(),{});return;}ids.append(id.toString());}
  pages_->addToDraft(ids,std::move(reply));return;
 }
 // The composer window as a user drives it; the window answers with its state. open and editPage open it first.
 if(method=="ui.page") {
  static const QHash<QString,QStringList> required{{"add",{"historyIds"}},{"move",{"from","to"}},{"caption",{"index","text"}},{"title",{"text"}},{"destination",{"profileId"}},{"encrypt",{"on"}},{"editPage",{"id"}},{"remove",{"index"}}};
  static const QHash<QString,QStringList> optional{{"remove",{"confirm"}},{"removeUnavailable",{"confirm"}},{"replaceEarlier",{"confirm"}},{"discard",{"confirm"}},{"editPage",{"asNew"}}};
  static const QStringList actions{"open","inspect","add","move","remove","removeUnavailable","replaceEarlier","caption","title","destination","encrypt","discard","share","close","editPage"};
  const auto action=p["action"].toString();
  auto rest=p;rest.remove("action");
  // add takes images on this computer (paths) in place of History items.
  const bool addPaths=action=="add"&&p.contains("paths")&&!p.contains("historyIds");
  if(addPaths){rest.remove("paths");rest["historyIds"]=QJsonArray{};}
  const auto index=[&p](const QString& key){const auto v=p[key];return v.isDouble()&&v.toDouble()==double(v.toInteger())&&v.toInteger()>=0&&v.toInteger()<PageService::maximumItems;};
  bool valid=p["action"].isString()&&actions.contains(action)&&fields(rest,required.value(action),optional.value(action));
  if(valid&&p.contains("confirm"))valid=p["confirm"].isBool();
  if(valid&&p.contains("asNew"))valid=p["asNew"].isBool();
  if(valid&&p.contains("on"))valid=p["on"].isBool();
  if(valid&&p.contains("index"))valid=index("index");
  if(valid&&action=="move")valid=index("from")&&index("to");
  if(valid&&action=="caption")valid=p["text"].isString()&&p["text"].toString().size()<=PageService::maximumCaption;
  if(valid&&action=="title")valid=p["text"].isString()&&p["text"].toString().size()<=PageService::maximumTitle&&!p["text"].toString().contains('\n')&&!p["text"].toString().contains('\r');
  if(valid&&action=="destination")valid=string(p,"profileId",64);
  if(valid&&action=="editPage")valid=string(p,"id",128);
  if(valid&&action=="add"&&addPaths){const auto paths=p["paths"].toArray();valid=p["paths"].isArray()&&!paths.isEmpty()&&paths.size()<=PageService::maximumPaths;for(const auto& path:paths)valid=valid&&path.isString()&&path.toString().startsWith('/')&&path.toString().size()<=4096&&!path.toString().contains(QChar(0));}
  else if(valid&&action=="add"){const auto ids=p["historyIds"].toArray();valid=p["historyIds"].isArray()&&!ids.isEmpty()&&ids.size()<=PageService::maximumAdd;for(const auto& id:ids)valid=valid&&id.isString()&&!id.toString().isEmpty()&&id.toString().size()<=128;}
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_||!uiActivation_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  if(action=="open"||action=="editPage"){
   const auto view=action=="open"?QStringLiteral("page"):QStringLiteral("page:edit:")+p["id"].toString();
   QPointer<LocalServer> guarded(this);
   uiActivation_(view,[guarded,p,reply=std::move(reply)](Error error) mutable {
    if(error||!guarded||!guarded->uiCommand_){reply(error?error:Error{"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
    guarded->uiCommand_("page",p,std::move(reply));
   });
   return;
  }
  uiCommand_("page",p,std::move(reply));return;
 }
 if(method=="ui.davDestination") {
  static const QHash<QString,QStringList> allowed{{"inspect",{"profileId"}},{"set",{"field","value","profileId"}},{"add",{"label","provider"}},{"appPassword",{"value","profileId"}},
   {"signIn",{"profileId"}},{"cancelSignIn",{"profileId"}},{"openBrowser",{"profileId"}},{"signOut",{"profileId"}},{"createFolder",{"profileId"}},{"test",{"profileId"}},{"unlock",{"profileId"}}};
  static const QStringList fieldNames{"server","folder","address","linkBase","allowInsecureHttp"};
  const auto action=p["action"].toString();
  bool valid=p["action"].isString()&&allowed.contains(action);
  for(auto it=p.begin();valid&&it!=p.end();++it)valid=it.key()=="action"||allowed.value(action).contains(it.key());
  if(valid&&action=="set")valid=fieldNames.contains(p["field"].toString())&&p["value"].isString()&&p["value"].toString().size()<=2048;
  if(valid&&action=="add")valid=string(p,"label",128)&&(p["provider"]=="nextcloud"||p["provider"]=="webdav");
  if(valid&&action=="appPassword")valid=p["value"]=="show"||p["value"]=="hide";
  if(valid&&p.contains("profileId"))valid=string(p,"profileId",64);
  if(!valid){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("davDestination",p,std::move(reply));return;
 }
 if(method=="action.invoke") {
  if(!fields(p,{"action"},{"source","path","mode","delaySeconds","sensitiveText","captureStyle","person","encrypt"})||(p.contains("encrypt")&&!p["encrypt"].isBool())||(p.contains("person")&&!string(p,"person",128))||(p.contains("captureStyle")&&(p["action"]!="edit"||!p["captureStyle"].isBool()))||!string(p,"action")||(p.contains("source")&&!string(p,"source",32))||(p.contains("path")&&!string(p,"path",4096))||(p.contains("mode")&&(p["action"]!="record"||!string(p,"mode",16)))){reply(invalid(),{});return;}
  auto options=p;options.remove("action");options.remove("person");operations_.invoke(p["action"].toString(),reply,options,!fromPerson(p));return;
 }
 // "Upload with put.gd" from a file manager (#1105): absolute paths only; the
 // client resolves URIs first. A menu entry's client names its installation and
 // the resident refuses another's; the CLI and MCP name none.
 if(method=="upload.files") {
  // #2079: encrypt {enabled, passphrase?}: this upload's own Encrypt choice, and putgd-cli upload --passphrase-file's passphrase.
  const auto encrypt=p["encrypt"].toObject();
  if(p.contains("encrypt")&&(!p["encrypt"].isObject()||!encrypt["enabled"].isBool()||!fields(encrypt,{"enabled"},{"passphrase"})||(encrypt.contains("passphrase")&&(!encrypt["enabled"].toBool()||!string(encrypt,"passphrase",1024)||encrypt["passphrase"].toString().normalized(QString::NormalizationForm_C).toUtf8().size()>1024||encrypt["passphrase"].toString().contains('\n')||encrypt["passphrase"].toString().contains('\r'))))){reply(invalid(),{});return;}
  if(!fields(p,{"paths"},{"installation","profileId","sensitiveText","encrypt"})||!p["paths"].isArray()||p["paths"].toArray().isEmpty()||p["paths"].toArray().size()>10000
     ||(p.contains("installation")&&!QStringList{"system","appimage"}.contains(p["installation"].toString()))||(p.contains("sensitiveText")&&p["sensitiveText"]!="prompt"&&p["sensitiveText"]!="report")||(p.contains("profileId")&&!string(p,"profileId",64))){reply(invalid(),{});return;}
  QStringList paths;for(const auto& value:p["paths"].toArray()){if(!value.isString()||value.toString().isEmpty()||value.toString().size()>4096||!QDir::isAbsolutePath(value.toString())){reply(invalid(),{});return;}paths.append(value.toString());}
  // #1804: put.gd's own menu entry (it names its installation) asks a person; the CLI and MCP get operation.decide.
  const auto sensitive=p["sensitiveText"].toString(p.contains("installation")?QStringLiteral("prompt"):QStringLiteral("report"));
  // #2118: putgd-cli upload --encrypt where the encrypted-page check hasn't passed sends nothing and says why.
  if(encrypt["enabled"].toBool())if(auto refusal=operations_.encryptRefusal(QString::fromLatin1(OperationService::fileManagerAction),p["profileId"].toString(),p["installation"].toString())){
   // #2119: a menu entry's person gets that destination's Encrypted links card, with its Test, beside the notice.
   if(p.contains("installation")&&refusal.code=="encrypt_check_required")operations_.announceEncryptCheckRequired(refusal.details["profileId"].toString());
   // A destination rule's refusal is said by the resident; the menu entry's client posts nothing of its own.
   operations_.announceRefusal(p["installation"].toString(),refusal);
   reply(refusal,{});return;
  }
  operations_.uploadFiles(paths,p["profileId"].toString(),p["installation"].toString(),std::move(reply),sensitive,encrypt);return;
 }
 if(method=="editor.open") {
  if(!fields(p,{},{"source","path","captureStyle"})||(p.contains("source")&&!string(p,"source",32))||(p.contains("path")&&!string(p,"path",4096))||(p.contains("captureStyle")&&!p["captureStyle"].isBool())){reply(invalid(),{});return;}
  operations_.invoke("edit",reply,p);return;
 }
 // Agent control of the one open editor; the helper validates each command.
 if(QStringList{"editor.inspect","editor.apply","editor.preview","editor.saveCopy","editor.copy","editor.fileDialog","editor.encrypt","editor.destination","editor.submit","editor.cancel","editor.raise"}.contains(method)) {
  if(!string(p,"id")){reply(invalid(),{});return;}
  auto params=p;params.remove("id");operations_.editorCommand(p["id"].toString(),method.mid(7),params,reply);return;
 }
 // The editor window's view and selection controls, one per call; the helper checks the values.
 if(method=="editor.view") {
  static const QStringList actions{"inspect","tool","select","selectNext","selectPrevious","selectAffectedText","removeMark","removeSuggestions","place","geometry","applyCrop","cancelCrop","zoom","fit","actualSize","pan","showSavedCopy","copySavedPath","dismissSavedCopy","discard","keepEditing","confirmDiscard","keyboardHelp","geometryDetails","saveDetails","propertiesWidth","blurStyle","stepNumber"};
  if(!fields(p,{"id"},{"action","tool","shapeId","rect","percent","delta","pixels","style","number"})||!string(p,"id")||(p.contains("action")&&(!string(p,"action",32)||!actions.contains(p["action"].toString())))
     ||(p.contains("tool")&&!string(p,"tool",16))||(p.contains("style")&&!string(p,"style",16))||(p.contains("number")&&!p["number"].isDouble())||(p.contains("shapeId")&&!p["shapeId"].isNull()&&!p["shapeId"].isDouble())
     ||(p.contains("rect")&&(!p["rect"].isArray()||p["rect"].toArray().size()!=4))||(p.contains("percent")&&!p["percent"].isDouble())||(p.contains("pixels")&&!p["pixels"].isDouble())
     ||(p.contains("delta")&&(!p["delta"].isArray()||p["delta"].toArray().size()!=2))){reply(invalid(),{});return;}
  auto params=p;params.remove("id");operations_.editorCommand(p["id"].toString(),"view",params,reply);return;
 }
 if(method.startsWith("scroll.")){operations_.scrollCommand(method.mid(7),p,reply);return;}
 // Text recognition and QR codes (#1428). Every method of the agent contract is
 // registered and its fields are checked here (schemas/text-recognition.schema.json
 // states the same shapes).
 const auto wholeNumber=[&p](const QString& key,qint64 minimum,qint64 maximum){const auto value=p[key];return value.isDouble()&&value.toDouble()==double(value.toInteger())&&value.toInteger()>=minimum&&value.toInteger()<=maximum;};
 if(method=="text.recognize") {
  const auto source=p["source"].toString();const bool screen=QStringList{"region","window","monitor","desktop"}.contains(source);QStringList languages;
  bool valid=fields(p,{"source"},{"path","historyId","languages","copy","delaySeconds"})&&p["source"].isString()&&TextService::sources().contains(source)
   &&(source=="file")==p.contains("path")&&(!p.contains("path")||(string(p,"path",4096)&&QDir::isAbsolutePath(p["path"].toString())))
   &&(source=="history")==p.contains("historyId")&&(!p.contains("historyId")||string(p,"historyId"))
   &&(!p.contains("copy")||p["copy"].isBool())&&(!p.contains("delaySeconds")||(screen&&wholeNumber("delaySeconds",0,10)&&Settings::captureDelayChoices().contains(p["delaySeconds"].toInt())))
   &&(!p.contains("languages")||p["languages"].isArray());
  if(valid&&p.contains("languages")){for(const auto& language:p["languages"].toArray()){valid=valid&&language.isString();languages.append(language.toString());}valid=valid&&textjob::validLanguages(languages);}
  if(!valid){reply(invalid(),{});return;}
  // An agent's recognition keeps its result for text.inspect; copying is its choice.
  auto params=p;params["keepResult"]=true;params["agent"]=true;
  operations_.recognizeText(params,reply);return;
 }
 if(method=="text.inspect"||method=="text.cancel") {
  if(!fields(p,{"id"})||!string(p,"id")){reply(invalid(),{});return;}
  operations_.textCommand(method.mid(5),p,reply);return;
 }
 // PaddleOCR engine & model status, download, cancel and delete (#2364).
 if(method=="text.status") {
  if(!fields(p,{},{"verify"})||(p.contains("verify")&&!p["verify"].isBool())){reply(invalid(),{});return;}
  const bool verify=p["verify"].toBool(false);
  if(ocrModels_){
   QPointer<LocalServer> guarded(this);
   ocrModels_->inspectStatus(verify,[guarded,reply=std::move(reply)](Error error,QJsonObject paddleStatus){
    if(error||!guarded){reply(error,{});return;}
    reply({},guarded->operations_.textCapabilities(paddleStatus));
   });
   return;
  }
  if(verify){
   const auto verified=paddleModel::inspect(paddleModel::defaultDirectory(),true);
   const bool ortOk=paddleModel::ortLibraryPresent();
   const QJsonObject paddle{
    {"engine",settings_.snapshot().textRecognitionEngine},
    {"available",ortOk&&verified.installed},
    {"pack",paddleModel::defaultPack().toJson()},
    {"ort",QJsonObject{{"available",ortOk},{"probed",false},{"hint",paddleModel::ortInstallHint()}}},
    {"model",verified.toJson()},
    {"download",QJsonObject{{"state","idle"},{"running",false},{"bytes",0},{"total",double(verified.totalBytes)}}},
   };
   reply({},operations_.textCapabilities(paddle));return;
  }
  reply({},operations_.textCapabilities());return;
 }
 if(method=="text.downloadModel"||method=="text.cancelModelDownload"||method=="text.deleteModel") {
  if(!p.isEmpty()){reply(invalid(),{});return;}
  if(!ocrModels_){reply({"ocr_model_unavailable",putgd::strings::resident::local_server::resident_cannot_manage_paddleocr_models(),{}},{});return;}
  if(method=="text.downloadModel")ocrModels_->download(std::move(reply));
  else if(method=="text.cancelModelDownload")ocrModels_->cancelDownload(std::move(reply));
  else ocrModels_->removeModel(std::move(reply));
  return;
 }
 if(method=="editor.recognize") {
  if(!fields(p,{"id"})||!string(p,"id")){reply(invalid(),{});return;}
  {auto params=p;params.remove("id");operations_.editorCommand(p["id"].toString(),method.mid(7),params,reply);}return;
 }
 // `result` is the recognition result's identity from editor.inspect; one that
 // is no longer current is refused by the editor with edit_stale.
 if(method=="editor.selectText") {
  const bool range=p.contains("from")||p.contains("to");
  if(!fields(p,{"id","result"},{"from","to","all","none"})||!string(p,"id")||!wholeNumber("result",1,2147483647)||(range?1:0)+(p.contains("all")?1:0)+(p.contains("none")?1:0)!=1
     ||(range&&(!wholeNumber("from",0,textjob::maximumWords-1)||!wholeNumber("to",0,textjob::maximumWords-1)))||(p.contains("all")&&p["all"]!=true)||(p.contains("none")&&p["none"]!=true)){reply(invalid(),{});return;}
  {auto params=p;params.remove("id");operations_.editorCommand(p["id"].toString(),method.mid(7),params,reply);}return;
 }
 if(method=="editor.copyText") {
  if(!fields(p,{"id","result"},{"all"})||!string(p,"id")||!wholeNumber("result",1,2147483647)||(p.contains("all")&&!p["all"].isBool())){reply(invalid(),{});return;}
  {auto params=p;params.remove("id");operations_.editorCommand(p["id"].toString(),method.mid(7),params,reply);}return;
 }
 if(method=="editor.copyCode"||method=="editor.openCode") {
  if(!fields(p,{"id","result","index"})||!string(p,"id")||!wholeNumber("result",1,2147483647)||!wholeNumber("index",0,textjob::maximumCodes-1)){reply(invalid(),{});return;}
  {auto params=p;params.remove("id");operations_.editorCommand(p["id"].toString(),method.mid(7),params,reply);}return;
 }
 if(method=="history.copyText") {
  if(!fields(p,{"id"},{"keepResult","person"})||!string(p,"id")||(p.contains("keepResult")&&!p["keepResult"].isBool())||(p.contains("person")&&!string(p,"person",128))){reply(invalid(),{});return;}
  // History's Copy text: the retained local copy, one clipboard write; counts only unless asked to keep the result.
  // #1962: an agent's copy withholds a code that holds a secret; the person's History keeps it.
  operations_.recognizeText({{"source","history"},{"historyId",p["id"]},{"copy",true},{"keepResult",p["keepResult"].toBool()},{"agent",!fromPerson(p)}},reply);return;
 }
 // save needs an absolute path and may overwrite; copy and show take neither.
 if(method=="history.qr") {
  const auto mode=p["mode"].toString();const bool save=mode=="save";
  if(!fields(p,{"id","mode"},{"path","overwrite"})||!string(p,"id")||!p["mode"].isString()||!QStringList{"copy","save","show"}.contains(mode)||save!=p.contains("path")
     ||(save&&(!string(p,"path",4096)||!QDir::isAbsolutePath(p["path"].toString())))||(p.contains("overwrite")&&(!save||!p["overwrite"].isBool()))){reply(invalid(),{});return;}
  // show opens the code in the History window, which the user (or ui.show) opened.
  QPointer<LocalServer> guarded(this);
  const auto show=[guarded](const QJsonObject& link,JsonReply done){if(!guarded||!guarded->uiCommand_){done({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}guarded->uiCommand_("historyQr",link,std::move(done));};
  history_.qr(p["id"].toString(),mode,p["path"].toString(),p["overwrite"].toBool(),reply,uiCommand_?HistoryService::QrShow(show):HistoryService::QrShow{});return;
 }
 // Screen recording: one session, backend-neutral; the service validates semantics.
 if(method=="recording.capabilities") {if(!p.isEmpty())reply(invalid(),{});else operations_.recordingCommand("capabilities",{},reply);return;}
 if(method=="recording.windows") {if(!p.isEmpty())reply(invalid(),{});else operations_.recordingCommand("windows",{},reply);return;}
 if(method=="recording.microphones") {if(!fields(p,{},{"device"})||(p.contains("device")&&!string(p,"device",256))){reply(invalid(),{});return;}operations_.recordingCommand("microphones",p,reply);return;}
 if(method=="recording.prepare") {
  if(!fields(p,{"target","format"},{"codec","fps","adaptiveFps","audio","clickHighlights","maxEdge"})||!p["target"].isObject()||!string(p,"format",8)||(p.contains("codec")&&!string(p,"codec",8))||(p.contains("audio")&&!p["audio"].isObject())||(p.contains("adaptiveFps")&&!p["adaptiveFps"].isBool())||(p.contains("clickHighlights")&&!p["clickHighlights"].isBool())){reply(invalid(),{});return;}
  operations_.recordingCommand("prepare",p,reply);return;
 }
 if(QStringList{"recording.start","recording.pause","recording.resume","recording.stop","recording.cancel","recording.inspect","recording.raise"}.contains(method)) {
  if(!fields(p,{"id"})||!string(p,"id")){reply(invalid(),{});return;}
  operations_.recordingCommand(method.mid(10),p,reply);return;
 }
 if(method=="recording.select") {if(!fields(p,{"id","rect"})||!string(p,"id")||!p["rect"].isArray()||p["rect"].toArray().size()!=4){reply(invalid(),{});return;}operations_.recordingCommand("select",p,reply);return;}
 if(method=="recording.overlay") {if(!fields(p,{"id","visible"})||!string(p,"id")||!p["visible"].isBool()){reply(invalid(),{});return;}operations_.recordingCommand("overlay",p,reply);return;}
 // #1364: the ready bar's audio toggles. At least one of the two, each a boolean.
 if(method=="recording.audio") {if(!fields(p,{"id"},{"system","microphone"})||!string(p,"id")||(!p.contains("system")&&!p.contains("microphone"))||(p.contains("system")&&!p["system"].isBool())||(p.contains("microphone")&&!p["microphone"].isBool())){reply(invalid(),{});return;}operations_.recordingCommand("audio",p,reply);return;}
 if(method=="recording.edit") {if(!fields(p,{"id","revision","commands"})||!string(p,"id")||!p["revision"].isDouble()||!p["commands"].isArray()||p["commands"].toArray().size()>100){reply(invalid(),{});return;}operations_.recordingCommand("edit",p,reply);return;}
 if(method=="recording.preview") {if(!fields(p,{"id","time"},{"maxEdge"})||!string(p,"id")||!p["time"].isDouble()||(p.contains("maxEdge")&&!p["maxEdge"].isDouble())){reply(invalid(),{});return;}operations_.recordingCommand("preview",p,reply);return;}
 if(method=="recording.review") {
  // #283: one review-window control per call; the helper checks the values.
  static const QStringList actions{"inspect","seek","play","pause","speed","setIn","setOut","resetTrim","addMask","selectMask","setMaskIn","setMaskOut","strength","removeMask","format","saveCopyDialog","closeFileDialog","cancelExport","placeMask","useSolidCover","trimToLimit","dismissStatus","showAdvice","showInFolder","copyPath","dismissSavedCopy","retryExport","retryPreview","discard","keepReviewing","confirmDiscard",
   // #1613: the redesigned window's controls.
   "selectRange","clearSelection","cut","selectCut","adjustCut","restoreCut","playAcross","undo","redo","armRedact","armBlur","armAnnotation","placeAnnotation","updateAnnotation","cancelPlacement","selectEdit","nextEdit","previousEdit","seekCoverStart","seekCoverEnd","setCoverEdgeToPlayhead","setCoverEdge","coverKind","timelineZoom","timelineFit","viewerZoom","viewerPan","frameStep","skim","skimEnd","panel","resize","setTrim",
   // The review window's feel controls (S, N, = / -, a cover bar's slide, the "+n" chip, [ ], Up / Down).
   "setSkimming","setSnapping","zoomIn","zoomOut","retimeCover","moreCovers","markSelection","editPoint",
   // A cut's Set to playhead and the overview track.
   "setCutEdge","scrollTimeline",
   // #2079: the Encrypt toggle beside Upload.
   "encrypt",
   // The destination switcher beside Upload, shown when the clip won't fit its destination: {profileId}, "" for the recording's own.
   "destination",
   // #2538: expandable multi-lane timeline height and vertical lane scroll.
   "timelineHeight","scrollLanes"};
  // The numbers are plain JSON numbers (the window checks ranges and whole values); the strings are bounded.
  const auto number=[&](const char* key){return !p.contains(key)||p[key].isDouble();};
  if(!fields(p,{"id","action"},{"time","speed","kind","rect","maskId","strength","format","codec","start","end","cutId","editId","edge","level","mode","dx","dy","delta","open","width","height","on","at","profileId","lanes","offset","annotation"})||!string(p,"id")||!string(p,"action",32)||!actions.contains(p["action"].toString())
     ||(p.contains("time")&&!p["time"].isDouble())||(p.contains("speed")&&!p["speed"].isDouble())||(p.contains("kind")&&!string(p,"kind",16))
     ||(p.contains("annotation")&&!p["annotation"].isObject())
     ||(p.contains("rect")&&(!p["rect"].isArray()||p["rect"].toArray().size()!=4))||(p.contains("maskId")&&!p["maskId"].isNull()&&!string(p,"maskId"))
     ||(p.contains("strength")&&!p["strength"].isDouble())||(p.contains("format")&&!string(p,"format",8))||(p.contains("codec")&&!p["codec"].isString())
     ||!number("start")||!(number("end")||p["end"].isNull())||(p.contains("cutId")&&!string(p,"cutId"))||(p.contains("editId")&&!string(p,"editId"))||(p.contains("edge")&&!string(p,"edge",8))
     ||!number("level")||(p.contains("mode")&&!string(p,"mode",8))||!number("dx")||!number("dy")||!number("delta")||(p.contains("open")&&!p["open"].isBool())||(p.contains("on")&&!p["on"].isBool())||(p.contains("profileId")&&(!p["profileId"].isString()||p["profileId"].toString().size()>128))||(p.contains("at")&&(!p["at"].isArray()||p["at"].toArray().size()!=2))||!number("width")||!number("height")||!number("lanes")||!number("offset")){reply(invalid(),{});return;}
  operations_.recordingCommand("review",p,reply);return;
 }
 if(method=="recording.saveCopy") {if(!fields(p,{"id","path"},{"overwrite"})||!string(p,"id")||!string(p,"path",4096)||(p.contains("overwrite")&&!p["overwrite"].isBool())){reply(invalid(),{});return;}operations_.recordingCommand("saveCopy",p,reply);return;}
 // #2079: encrypt decides this upload alone; the review's Encrypt toggle is left as the user set it.
 // profileId: another saved destination for this upload, checked with the exported file before anything is sent.
 if(method=="recording.upload") {if(!fields(p,{"id","revision"},{"encrypt","profileId"})||!string(p,"id")||!p["revision"].isDouble()||(p.contains("encrypt")&&!p["encrypt"].isBool())||(p.contains("profileId")&&!string(p,"profileId",128))){reply(invalid(),{});return;}
  operations_.recordingCommand("upload",p,reply);return;}
 // #2079: the Encrypt toggle beside Upload in the editor and recording review, for a capture that hasn't started uploading.
 if(method=="operation.encrypt") {if(!fields(p,{"id","enabled"})||!string(p,"id")||!p["enabled"].isBool()){reply(invalid(),{});return;}operations_.setEncrypt(p["id"].toString(),p["enabled"].toBool(),reply);return;}
 if(method=="operation.recent") {if(!p.isEmpty())reply(invalid(),{});else operations_.recent(reply);return;}
 // #1804, #1898: Redact and upload, Open in editor, Upload anyway or Cancel for a capture waiting in sensitive_text_found.
 if(method=="operation.decide") {
  if(!fields(p,{"id","choice"},{"prompt"})||!string(p,"id")||!string(p,"choice",16)||(p.contains("prompt")&&(!p["prompt"].isDouble()||p["prompt"].toDouble()!=p["prompt"].toInt()||p["prompt"].toInt()<1))){reply(invalid(),{});return;}
  operations_.decideSensitive(p["id"].toString(),p["choice"].toString(),reply,p["prompt"].toInt());return;
 }
 // #2134: Not sensitive for a capture's sensitive text warning, or in the editor it opened: a false-alarm report.
 if(method=="operation.reportFalseAlarm") {
  if(!fields(p,{"id"})||!string(p,"id")){reply(invalid(),{});return;}
  operations_.reportFalseAlarm(p["id"].toString(),reply);return;
 }
 if(method=="operation.cancel"&&p.contains("itemId")) {if(!fields(p,{"id","itemId"})||!string(p,"id")||!string(p,"itemId")) {reply(invalid(),{});return;}operations_.cancel(p["id"].toString(),reply,p["itemId"].toString());return;}
 if(method.startsWith("operation.")) {
  // operation.retry alone takes scope "sharing": finish wanted share links only (#1496).
  const bool scoped=method=="operation.retry"&&p.contains("scope");if(scoped&&p["scope"]!="sharing") {reply(invalid(),{});return;}
  if(!fields(p,{"id"},scoped?QStringList{"scope"}:QStringList{})||!string(p,"id")) {reply(invalid(),{});return;}const auto id=p["id"].toString();if(method=="operation.inspect")operations_.inspect(id,reply);else if(method=="operation.cancel")operations_.cancel(id,reply);else if(method=="operation.retry")operations_.retry(id,reply,scoped);else if(method=="operation.copy")operations_.copyResult(id,reply);else if(method=="operation.retryLocalSave")operations_.retryLocalSave(id,reply);else reply({"unknown_method",putgd::strings::resident::local_server::unknown_operation_method(),{}},{});return;}
 if(method=="history.share"||method=="history.revokeLink"||method=="history.inspectLink") {
  if(!fields(p,{"id"})||!string(p,"id")){reply(invalid(),{});return;}
  history_.changeSharing(p["id"].toString(),method=="history.share"?"create":method=="history.revokeLink"?"revoke":"inspect",{},std::move(reply));return;
 }
 if(method=="share.inspect") {if(!fields(p,{"id"})||!string(p,"id")){reply(invalid(),{});return;}history_.inspectSharing(p["id"].toString(),std::move(reply));return;}
 if(method=="history.previews"){
  const auto action=p["action"].toString();
  const bool recovery=action=="restore"||action=="refresh",clear=action=="clearDetails"||action=="clearAll";
  QStringList required{"action"},optional;
  if(action=="restore"||action=="cancel")required<<"jobId";
  if(action=="refresh")required<<"id";
  if(recovery)optional<<"allowRemote";
  if(clear)required<<"confirm";
  if(!fields(p,required,optional)||(!recovery&&!clear&&action!="usage"&&action!="status"&&action!="scan"&&action!="cancel")||
     (clear&&p["confirm"]!=true)||(p.contains("allowRemote")&&!p["allowRemote"].isBool())||
     (p.contains("id")&&!string(p,"id"))||(p.contains("jobId")&&!string(p,"jobId"))){reply(invalid(),{});return;}
  history_.previewStorage(p,reply);return;
 }
 if(method=="history.list") {
  const QStringList allowed{"limit","offset","search","category","mime","profileId","uploadStatus","localStatus","remoteStatus","from","to"};if(!fields(p,{},allowed)) {reply(invalid(),{});return;}
  for(auto it=p.begin();it!=p.end();++it) {if(it.key()=="limit"||it.key()=="offset") {if(!it.value().isDouble()||std::floor(it.value().toDouble())!=it.value().toDouble()||it.value().toDouble()>INT_MAX||it.value().toDouble()<0) {reply(invalid(),{});return;}}else if(!it.value().isString()||it.value().toString().size()>256) {reply(invalid(),{});return;}}
  HistoryQuery q;q.limit=p["limit"].toInt(50);q.offset=p["offset"].toInt();q.search=p["search"].toString();q.category=p["category"].toString();q.mime=p["mime"].toString();q.profileId=p["profileId"].toString();q.uploadStatus=p["uploadStatus"].toString();q.localStatus=p["localStatus"].toString();q.remoteStatus=p["remoteStatus"].toString();q.from=p["from"].toString();q.to=p["to"].toString();history_.list(q,[this,reply](Error e,QJsonObject page){
   // History hides Retry and Finish share link while the row's operation still settles, whatever recent lists (#1578).
   auto records=page["records"].toArray();for(qsizetype i=0;i<records.size();++i){auto record=records[i].toObject();if(operations_.operationSettling(record.value("operationId").toString())){record["settling"]=true;records[i]=record;}}
   if(!e)page["records"]=records;reply(e,page);});return;
 }
 // History's counts: the same filters as history.list (no paging) and up to
 // 64 [from, to] day ranges; category totals ignore the filters.
 if(method=="history.counts") {
  const QStringList allowed{"search","category","mime","profileId","uploadStatus","localStatus","remoteStatus","from","to","days"};if(!fields(p,{},allowed)) {reply(invalid(),{});return;}
  QList<std::pair<QString,QString>> days;
  for(auto it=p.begin();it!=p.end();++it) {
   if(it.key()=="days") {
    if(!it.value().isArray()||it.value().toArray().size()>64) {reply(invalid(),{});return;}
    for(const auto& value:it.value().toArray()) {const auto day=value.toObject();if(!value.isObject()||!fields(day,{"from","to"})||!string(day,"from",64)||!string(day,"to",64)) {reply(invalid(),{});return;}days.append({day["from"].toString(),day["to"].toString()});}
   }else if(!it.value().isString()||it.value().toString().size()>256) {reply(invalid(),{});return;}
  }
  HistoryQuery q;q.search=p["search"].toString();q.category=p["category"].toString();q.mime=p["mime"].toString();q.profileId=p["profileId"].toString();q.uploadStatus=p["uploadStatus"].toString();q.localStatus=p["localStatus"].toString();q.remoteStatus=p["remoteStatus"].toString();q.from=p["from"].toString();q.to=p["to"].toString();history_.counts(q,days,reply);return;
 }
 if(method=="history.detail"||method=="history.preview"||method=="history.forgetKey"||method=="history.unlockLinkCredentials"||method=="history.unlockCredentials"||method=="history.copyImage"||(method.startsWith("delete.")&&method!="delete.prepare"&&method!="delete.confirm")) {
  // history.preview alone takes an optional boolean retry (Retry preview).
  if(!fields(p,{"id"},method=="history.preview"?QStringList{"retry"}:QStringList{})||!string(p,"id")||(p.contains("retry")&&!p["retry"].isBool())) {reply(invalid(),{});return;}const auto id=p["id"].toString();if(method=="history.detail")history_.detail(id,[this,reply](Error e,QJsonObject data){if(!e&&operations_.operationSettling(data.value("operationId").toString()))data["settling"]=true;reply(e,data);});else if(method=="history.preview")history_.preview(id,reply,p["retry"].toBool());else if(method=="history.forgetKey")history_.forgetEncryptKey(id,reply);else if(method=="history.unlockLinkCredentials")history_.unlockLinkCredentials(id,reply);else if(method=="history.unlockCredentials")history_.unlockItemCredentials(id,reply);else if(method=="history.copyImage")history_.copyImage(id,reply);else if(method=="delete.inspect")history_.inspectDelete(id,reply);else if(method=="delete.retry")history_.retryDelete(id,reply);else if(method=="delete.cancel")history_.cancelDelete(id,reply);else reply({"unknown_method",putgd::strings::resident::local_server::unknown_deletion_method(),{}},{});return;
 }
 // #2180: Copy link, Copy as Markdown (format markdown) and the HTML form; the bare link by default.
 if(method=="history.copyLink") {
  if(!fields(p,{"id"},{"format"})||!string(p,"id")||(p.contains("format")&&!linkformat::valid(p["format"].toString()))) {reply(invalid(),{});return;}
  history_.copyLink(p["id"].toString(),reply,p["format"].toString("link"));return;
 }
 if(method=="history.copyLinks") {
  if(!fields(p,{"ids"},{"format"})||(p.contains("format")&&!linkformat::valid(p["format"].toString()))||!p["ids"].isArray()||p["ids"].toArray().isEmpty()||p["ids"].toArray().size()>1000) {reply(invalid(),{});return;}
  QStringList ids;for(const auto& id:p["ids"].toArray()) {if(!id.isString()||id.toString().isEmpty()||id.toString().size()>128||ids.contains(id.toString())) {reply(invalid(),{});return;}ids.append(id.toString());}
  history_.copyLinks(ids,reply,p["format"].toString("link"));return;
 }
 // Remove from History only (#1759): local records, never a remote file.
 if(method=="history.deleteShortLink"){
  if(!fields(p,{"id"})||!string(p,"id")){reply(invalid(),{});return;}
  operations_.deleteShortLink(p["id"].toString(),reply);return;
 }
 if(method=="history.forget") {
  if(!fields(p,{"ids"})||!p["ids"].isArray()||p["ids"].toArray().isEmpty()||p["ids"].toArray().size()>1000){reply(invalid(),{});return;}
  QStringList ids;for(const auto& id:p["ids"].toArray()){if(!id.isString()||id.toString().isEmpty()||id.toString().size()>138){reply(invalid(),{});return;}ids<<id.toString();}
  history_.forget(ids,std::move(reply));return;
 }
 if(method=="delete.prepare"||method=="delete.confirm") {
  if(!fields(p,method=="delete.confirm"?QStringList{"ids","acknowledgement"}:QStringList{"ids"})||!p["ids"].isArray()||p["ids"].toArray().size()>1000||(method=="delete.confirm"&&!string(p,"acknowledgement",64))) {reply(invalid(),{});return;}
  QStringList ids;for(const auto& id:p["ids"].toArray()) {if(!id.isString()||id.toString().isEmpty()||id.toString().size()>128) {reply(invalid(),{});return;}ids.append(id.toString());}
  if(method=="delete.prepare")history_.prepareDelete(ids,reply);else history_.deleteConfirmed(ids,p["acknowledgement"].toString(),reply);return;
 }
 if(QStringList{"setup.connectAccount","setup.inspectAccount","setup.createFolder","setup.storeSharePassword","setup.signOut","setup.forgetCredentials","setup.trustHostKey","setup.storeEncryptPassphrase","setup.unlockEncryptPassphrase","setup.storeShortenerKey","setup.unlockShortener","setup.testShortener"}.contains(method)) {
  const bool hasInput=method=="setup.storeShortenerKey"||method=="setup.createFolder"||method=="setup.storeSharePassword"||method=="setup.trustHostKey"||method=="setup.storeEncryptPassphrase";
  const bool optionalInput=method=="setup.signOut"||method=="setup.testShortener";
  const bool validFields=optionalInput
      ? fields(p,{"profileId","expectedRevision"},{"input"})
      : fields(p,hasInput?QStringList{"profileId","expectedRevision","input"}:QStringList{"profileId","expectedRevision"});
  bool validInput=true;
  if(p.contains("input")) {
   validInput=p["input"].isObject();
   if(validInput&&method=="setup.signOut") {
    const auto obj=p["input"].toObject();
    // Provider-specific sign-out options (localOnly, eraseAll) are further validated against
    // the saved profile's provider in SetupService::start before any sign-out job starts.
    for(auto it=obj.begin();it!=obj.end();++it)
     if((it.key()!="localOnly"&&it.key()!="eraseAll")||!it.value().isBool()){validInput=false;break;}
   }
  }
  if(!validFields||!string(p,"profileId")||!p["expectedRevision"].isString()||(hasInput&&!p["input"].isObject())||!validInput){reply(invalid(),{});return;}
  if(!setup_){reply({"setup_unavailable",putgd::strings::resident::local_server::resident_has_no_setup_service(),{}},{});return;}
  setup_->start(method.mid(6),p["profileId"].toString(),p["expectedRevision"].toString(),p["input"].toObject(),std::move(reply));return;
 }
 if(method=="setup.storeCredentials"||method=="setup.unlockCredentials"||method=="setup.testDestination") {
  const bool store=method=="setup.storeCredentials";
  const bool test=method=="setup.testDestination";
  const bool validFields=store?fields(p,{"profileId","expectedRevision","credentials"})
   :test?fields(p,{"profileId","expectedRevision"},{"credentials"})
   :fields(p,{"profileId","expectedRevision"});
  if(!validFields||!string(p,"profileId")||!p["expectedRevision"].isString()||((store||p.contains("credentials"))&&!p["credentials"].isObject())) {reply(invalid(),{});return;}
  if(!setup_) {reply({"setup_unavailable",putgd::strings::resident::local_server::resident_has_no_setup_service(),{}},{});return;}
  setup_->start(method.mid(6),p["profileId"].toString(),p["expectedRevision"].toString(),p["credentials"].toObject(),std::move(reply));return;
 }
 if(method=="setup.credentialHint"||method=="setup.revealCredentialSecret") {
  if(!fields(p,{"profileId","expectedRevision"})||!string(p,"profileId")||!p["expectedRevision"].isString()){reply(invalid(),{});return;}
  if(!setup_){reply({"setup_unavailable",putgd::strings::resident::local_server::resident_has_no_setup_service(),{}},{});return;}
  if(method=="setup.credentialHint")setup_->credentialHint(p["profileId"].toString(),p["expectedRevision"].toString(),std::move(reply));
  else setup_->revealCredentialSecret(p["profileId"].toString(),p["expectedRevision"].toString(),std::move(reply));
  return;
 }
 if(method=="setup.inspect"||method=="setup.cancel") {
  if(!fields(p,{"id"})||!string(p,"id")) {reply(invalid(),{});return;}
  if(!setup_) {reply({"setup_unavailable",putgd::strings::resident::local_server::resident_has_no_setup_service(),{}},{});return;}
  if(method=="setup.cancel")setup_->cancel(p["id"].toString(),std::move(reply));else setup_->inspect(p["id"].toString(),std::move(reply));return;
 }
 // A diagnostics package, always saved locally first, then optionally
 // uploaded to a working destination (#74 §3, #123, docs/design/diagnostics.md).
 // notify (#122): after saving, the resident posts "diagnostics saved" with Show in folder.
 if(method=="diagnostics.bundle") {
  auto params=p;const auto notify=params.take("notify");
  BundleRequest bundle;if(auto error=DiagnosticsBundles::parse(params,bundle)){reply(error,{});return;}
  if(!(notify.isUndefined()||notify.isBool())||(notify.toBool()&&bundle.preview)){reply(invalid(),{});return;}
  if(!bundles_){reply({"diagnostics_unavailable",putgd::strings::resident::local_server::resident_cannot_create_diagnostics_packages(),{}},{});return;}
  if(!notify.toBool()){bundles_->create(bundle,std::move(reply));return;}
  QPointer<LocalServer> guarded(this);
  bundles_->create(bundle,[guarded,reply=std::move(reply)](Error error,QJsonObject result){if(!error&&guarded&&guarded->diagnosticsSaved_)guarded->diagnosticsSaved_(result);reply(error,result);});return;
 }
 // A recorded link in the default browser, as the link-ready notification opens
 // it (#326); the reply says which way it went: portal, launcher.
 if(method=="history.openLink") {
  if(!fields(p,{"id"})||!string(p,"id")) {reply(invalid(),{});return;}
  if(!openLink_){reply({"ui_unavailable",putgd::strings::resident::local_server::resident_cannot_open_links(),{}},{});return;}
  history_.detail(p["id"].toString(),[open=openLink_,reply](Error e,QJsonObject data){
   if(e){reply(e,{});return;}
   if(!data["linkAvailable"].toBool()){reply({"link_unavailable",putgd::strings::resident::failure::link_unavailable(),{}},{});return;}
   open(QUrl(data["link"].toString()),[reply](const QJsonObject& result){
    if(result["opened"].toBool())reply({},result);else reply({"link_not_opened",putgd::strings::resident::local_server::couldnt_open_the_link_in(),result},{});
   });
  });
  return;
 }
 // Show in folder for a saved package: the file manager selects it (#122).
 if(method=="diagnostics.reveal") {
  if(!fields(p,{"path"})||!string(p,"path",4096)){reply(invalid(),{});return;}
  if(!revealPackage_){reply({"ui_unavailable",putgd::strings::resident::local_server::resident_cannot_open_a_file(),{}},{});return;}
  const auto error=revealPackage_(p["path"].toString());reply(error,error?QJsonObject{}:QJsonObject{{"revealed",p["path"]}});return;
 }
 // Drives the open Settings window's Diagnostics group and package dialog, and the
 // History window's Save diagnostics row action, the way a user does (#122).
 if(method=="ui.diagnostics") {
  static const QStringList actions{"inspect","setDebugLogging","setDesktopDetails","copyDetails","showConfigFolder","refreshDesktopSupport","clearLogs","openPackage","setPackage","savePackage","showInFolder","closePackage"};
  if(!fields(p,{"action"},{"enabled","includeNames","folder","operation","upload"})||!actions.contains(p["action"].toString())||(p.contains("enabled")&&!p["enabled"].isBool())||(p.contains("includeNames")&&!p["includeNames"].isBool())||(p.contains("upload")&&!p["upload"].isBool())
     ||(p.contains("folder")&&(!string(p,"folder",4096)||!QDir::isAbsolutePath(p["folder"].toString())))||(p.contains("operation")&&!string(p,"operation",128))){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("diagnostics",p,std::move(reply));return;
 }
 // Drives the open History page: filters, selection and the compact details view.
 if(method=="ui.history") {
  static const QStringList actions{"inspect","clearFilters","retryLoading","copyDeletionDetails","select","clearSelection","openDetails","closeDetails","toggleDetails","nextPage","previousPage","goToPage","setFilter","removeFilter","showCategory","setView","copySelectedLinks","copySelectedMarkdown","finishShareLink","deleteSelected","cancelConfirmation","expandPreview","closePreview","retryPreview","showSavedCopy","copySavedPath","dismissSavedCopy","cancelAll","confirmCancelAll","keepUploading","removeFromHistoryOnly","openErrorLog","dismissNotice","unlockDeletionCredentials","dragPayload",
   // #2179: Share as one page (or Add to page draft) with the selection, Edit page / Edit as new page, Page draft (N), Show all N items.
   "sharePage","editPage","openPageDraft","showAllPageItems"};const auto action=p["action"].toString();
  static const QStringList filterKeys{"from","to","mime","profileId","uploadStatus","localStatus","remoteStatus","exactRemoteStatus","includeCanceled"};
  // Each parameter belongs to exactly the actions that take it.
  if(!fields(p,{"action"},{"scope","ids","page","key","value","category","view","pressed","id"})||(p.contains("pressed")&&(action!="dragPayload"||!string(p,"pressed",138)))||(action=="editPage")!=p.contains("id")||(p.contains("id")&&!string(p,"id",138))||!actions.contains(action)||(p.contains("scope")&&(action!="clearFilters"||!QStringList{"filters","all"}.contains(p["scope"].toString())))
     ||(action=="select")!=p.contains("ids")||(p.contains("ids")&&(!p["ids"].isArray()||p["ids"].toArray().isEmpty()||p["ids"].toArray().size()>1000))
     ||(action=="goToPage")!=p.contains("page")||(p.contains("page")&&(!p["page"].isDouble()||std::floor(p["page"].toDouble())!=p["page"].toDouble()||p["page"].toDouble()<1||p["page"].toDouble()>INT_MAX))
     ||(action=="setFilter"||action=="removeFilter")!=p.contains("key")||(p.contains("key")&&!filterKeys.contains(p["key"].toString()))
     ||(action=="setFilter")!=p.contains("value")||(p.contains("value")&&(!p["value"].isString()||p["value"].toString().size()>256))
     ||(action=="showCategory")!=p.contains("category")||(p.contains("category")&&!QStringList{"all","images","videos","text+other","links","failed"}.contains(p["category"].toString()))
     ||(action=="setView")!=p.contains("view")||(p.contains("view")&&!QStringList{"list","gallery","filmstrip"}.contains(p["view"].toString()))){reply(invalid(),{});return;}
  for(const auto& id:p["ids"].toArray())if(!id.isString()||id.toString().isEmpty()||id.toString().size()>138){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("history",p,std::move(reply));return;
 }
 // The error log (#1753): read, act on and clear its entries, and drive Settings → Error log.
 if(method.startsWith("errors.")&&!errorLog_){reply({"error_log_unavailable",putgd::strings::resident::local_server::resident_keeps_no_error_log(),{}},{});return;}
 if(method=="errors.list") {
  bool valid=fields(p,{},{"limit","offset","kind","search","resolved","historyId","operationId"})
   &&(!p.contains("limit")||(p["limit"].isDouble()&&std::floor(p["limit"].toDouble())==p["limit"].toDouble()&&p["limit"].toDouble()>=1&&p["limit"].toDouble()<=200))
   &&(!p.contains("offset")||(p["offset"].isDouble()&&std::floor(p["offset"].toDouble())==p["offset"].toDouble()&&p["offset"].toDouble()>=0&&p["offset"].toDouble()<=INT_MAX))
   &&(!p.contains("kind")||(p["kind"].isString()&&ErrorLog::kinds().contains(p["kind"].toString())))
   &&(!p.contains("search")||(p["search"].isString()&&p["search"].toString().size()<=256))
   &&(!p.contains("resolved")||p["resolved"].isBool())
   &&(!p.contains("historyId")||string(p,"historyId",138))&&(!p.contains("operationId")||string(p,"operationId",128));
  if(!valid){reply(invalid(),{});return;}
  ErrorLogQuery query;query.limit=p.contains("limit")?p["limit"].toInt():50;query.offset=p["offset"].toInt();query.kind=p["kind"].toString();query.search=p["search"].toString();
  query.resolved=p.contains("resolved")?int(p["resolved"].toBool()):-1;query.historyId=p["historyId"].toString();query.operationId=p["operationId"].toString();
  errorLog_->list(query,std::move(reply));return;
 }
 if(method=="errors.inspect") {
  if(!fields(p,{"id"})||!string(p,"id",64)){reply(invalid(),{});return;}
  errorLog_->inspect(p["id"].toString(),std::move(reply));return;
 }
 if(method=="errors.act") {
  static const QStringList actions{"unlock_credentials","retry","save_diagnostics","remove_from_history"};
  if(!fields(p,{"id","action"})||!string(p,"id",64)||!p["action"].isString()||!actions.contains(p["action"].toString())){reply(invalid(),{});return;}
  QPointer<LocalServer> guarded(this);const auto action=p["action"].toString();
  errorLog_->inspect(p["id"].toString(),[guarded,action,reply=std::move(reply)](Error error,QJsonObject entry){
   if(error){reply(error,{});return;}
   if(!guarded){reply({"error_log_unavailable",putgd::strings::resident::local_server::resident_keeps_no_error_log(),{}},{});return;}
   guarded->actOnError(entry,action,std::move(reply));
  });return;
 }
 if(method=="errors.clear") {
  if(!fields(p,{},{"ids","resolvedOnly"})||(p.contains("resolvedOnly")&&!p["resolvedOnly"].isBool())||(p.contains("ids")&&(!p["ids"].isArray()||p["ids"].toArray().isEmpty()||p["ids"].toArray().size()>500))){reply(invalid(),{});return;}
  QStringList ids;for(const auto& id:p["ids"].toArray()){if(!id.isString()||id.toString().isEmpty()||id.toString().size()>64){reply(invalid(),{});return;}ids<<id.toString();}
  errorLog_->clear(ids,p["resolvedOnly"].toBool(),std::move(reply));return;
 }
 // A failure put.gd's own window found itself (a file copy, a browser that would not
 // open): recorded like any other, and answered with the entry's ID for its link.
 if(method=="errors.record") {
  static const QStringList kinds=ErrorLog::kinds();
  static const QRegularExpression codePattern("^[a-z][a-z0-9_]{0,63}$"),idPattern("^[A-Za-z0-9][A-Za-z0-9._:-]{0,137}$");
  const auto identifier=[&p](const char* key){return !p.contains(QLatin1String(key))||(p[QLatin1String(key)].isString()&&idPattern.match(p[QLatin1String(key)].toString()).hasMatch());};
  if(!fields(p,{"kind","code","message"},{"historyId","operationId","profileId","itemName"})||!p["kind"].isString()||!kinds.contains(p["kind"].toString())||!string(p,"code",64)||!codePattern.match(p["code"].toString()).hasMatch()||!string(p,"message",4096)
     ||!identifier("historyId")||!identifier("operationId")||!identifier("profileId")||(p.contains("itemName")&&!string(p,"itemName",512))){reply(invalid(),{});return;}
  ErrorLog::Entry entry;entry.kind=p["kind"].toString();entry.code=p["code"].toString();entry.message=p["message"].toString();entry.historyId=p["historyId"].toString();entry.itemId=entry.historyId;
  entry.operationId=p["operationId"].toString();entry.profileId=p["profileId"].toString();entry.itemName=p["itemName"].toString();
  entry.subject=entry.kind+":"+entry.code+":"+(entry.historyId.isEmpty()?entry.operationId:entry.historyId);
  const auto id=errorLog_->record(entry);
  if(id.isEmpty()){reply({"error_log_full",putgd::strings::resident::failure::log_queue_full(),{}},{});return;}
  reply({},{{"id",id}});return;
 }
 // Drives the open Settings → Error log page the way a user does.
 if(method=="ui.errorLog") {
  static const QStringList actions{"inspect","refresh","select","step","setFilter","clear","confirmClear","cancelClear","confirmRemove","cancelRemove","nextPage","previousPage"};
  static const QStringList steps{"unlock_credentials","open_destination","retry","remove_from_history","show_in_history","save_diagnostics"};
  const auto action=p["action"].toString();
  if(!fields(p,{"action"},{"id","step","kind","search","showResolved","resolvedOnly"})||!p["action"].isString()||!actions.contains(action)
     ||(action=="select")!=p.contains("id")||(p.contains("id")&&!string(p,"id",64))
     ||(action=="step")!=p.contains("step")||(p.contains("step")&&(!p["step"].isString()||!steps.contains(p["step"].toString())))
     ||(action!="setFilter"&&(p.contains("kind")||p.contains("search")||p.contains("showResolved")))
     ||(p.contains("kind")&&(!p["kind"].isString()||(!p["kind"].toString().isEmpty()&&!ErrorLog::kinds().contains(p["kind"].toString()))))
     ||(p.contains("search")&&(!p["search"].isString()||p["search"].toString().size()>256))||(p.contains("showResolved")&&!p["showResolved"].isBool())
     ||(p.contains("resolvedOnly")&&(action!="clear"||!p["resolvedOnly"].isBool()))){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("errorLog",p,std::move(reply));return;
 }
 // #2151: show a Settings page by key, or read one's cards and visible rows.
 if(method=="ui.settingsPage") {
  static const QStringList pages{"General","Capture","Output","Shorteners","Text","Shortcuts","Advanced","Errors"};
  if(!fields(p,{"action"},{"page"})||!p["action"].isString()||!QStringList{"inspect","show"}.contains(p["action"].toString())
     ||(p["action"]=="show"&&!p.contains("page"))||(p.contains("page")&&(!p["page"].isString()||!pages.contains(p["page"].toString())))){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("settingsPage",p,std::move(reply));return;
 }
 // Settings → Hotkeys: inspect rows and page state, or set, clear, restore or check hotkeys through the page's path.
 if(method=="ui.hotkeys") {
  static const QStringList actions{"inspect","set","clear","restore","check"};
  const auto action=p["action"].toString();
  const auto hotkeyAction=p["hotkeyAction"].toString();
  const bool needsHotkey=action=="set"||action=="clear"||action=="restore";
  if(!fields(p,{"action"},{"hotkeyAction","shortcut"})||!p["action"].isString()||!actions.contains(action)
     ||(needsHotkey&&(!string(p,"hotkeyAction",32)||!Settings::shortcutOrder().contains(hotkeyAction)))
     ||(!needsHotkey&&p.contains("hotkeyAction"))
     ||(action=="set"&&(!p.contains("shortcut")||!p["shortcut"].isString()||p["shortcut"].toString().isEmpty()||p["shortcut"].toString().size()>128))
     ||(action!="set"&&p.contains("shortcut"))){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("hotkeys",p,std::move(reply));return;
 }
 if(method=="shortcuts.check") {
  if(!p.isEmpty()){reply(invalid(),{});return;}
  if(!shortcutControl_){reply({},{{"shortcuts",operations_.shortcutStatus()}});return;}
  shortcutControl_("check",{},std::move(reply));return;
 }
 if(method=="shortcuts.restore"||method=="shortcuts.clear") {
  const auto action=p["action"].toString();
  if(!fields(p,{"action"})||!string(p,"action",32)||!Settings::shortcutOrder().contains(action)){reply(invalid(),{});return;}
  if(!shortcutControl_){reply({"unsupported",putgd::strings::resident::local_server::resident_has_no_shortcut_backend(),{}},{});return;}
  shortcutControl_(method=="shortcuts.restore"?QStringLiteral("restore"):QStringLiteral("clear"),action,std::move(reply));return;
 }
 if(method=="ui.historySaveDiagnostics") {
  if(!fields(p,{"id"})||!string(p,"id",128)){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  uiCommand_("historySaveDiagnostics",p,std::move(reply));return;
 }
 // #259: open, inspect or cancel a file chooser in the open put.gd window, as its
 // button opens it: the desktop's own through the XDG portal, or the fallback.
 if(method=="ui.fileDialog") {
  static const QStringList dialogs{"editImage","historySaveAs","outputFolder","diagnosticsFolder","sftpKey","gcsKey","gdriveClient","uploadFiles","albumImages"};
  static const QStringList actions{"open","inspect","cancel"};
  static const QStringList folderFields{"root","images","videos","text","other"};
  const auto dialog=p["dialog"].toString();
  if(!fields(p,{"dialog","action"},{"field","id"})||!string(p,"dialog",32)||!dialogs.contains(dialog)||!string(p,"action",16)||!actions.contains(p["action"].toString())
     ||(p.contains("field")&&(dialog!="outputFolder"||!string(p,"field",16)||!folderFields.contains(p["field"].toString())))
     ||(p.contains("id")&&(dialog!="historySaveAs"||!string(p,"id",128)))){reply(invalid(),{});return;}
  if(!uiCommand_){reply({"ui_unavailable",putgd::strings::resident::failure::headless(),{}},{});return;}
  // Upload files… opens only where its route can take the files, as ui.show uploadFiles; the encrypted picker opens
  // through ui.show uploadFiles encrypt, which runs the destination's check first.
  if(dialog=="uploadFiles"&&p["action"]=="open"){Error refusal;if(operations_.uploadFilesView(false,refusal).isEmpty()){reply(refusal,{});return;}}
  uiCommand_("fileDialog",p,std::move(reply));return;
 }
 // Where a package would upload and whether that destination works now.
 if(method=="diagnostics.uploadTarget") {
  if(!fields(p,{},{"profileId"})||(p.contains("profileId")&&!string(p,"profileId",64))){reply(invalid(),{});return;}
  if(!bundles_){reply({"diagnostics_unavailable",putgd::strings::resident::local_server::resident_cannot_create_diagnostics_packages(),{}},{});return;}
  bundles_->uploadTarget(p["profileId"].toString(),std::move(reply));return;
 }
 if(method=="settings.save") {
  if(!fields(p,{"document","expectedRevision"})||!p["document"].isObject()||!p["expectedRevision"].isString()) {reply(invalid(),{});return;}
  QPointer<LocalServer> guarded(this);settings_.saveAsync(p["document"].toObject(),p["expectedRevision"].toString(),[guarded,reply](Result result) {if(guarded)reply(result.error,{{"document",guarded->settings_.document()},{"metadata",guarded->settings_.metadata()}});});return;
 }
 if(method=="settings.patch") {if(!fields(p,{"patch","expectedRevision"})||!p["patch"].isObject()||!p["expectedRevision"].isString()) {reply(invalid(),{});return;}QPointer<LocalServer> guarded(this);settings_.patchAsync(p["patch"].toObject(),p["expectedRevision"].toString(),[guarded,reply](Result result) {if(guarded)reply(result.error,guarded->settings_.metadata());});return;}
 // Display order only: routing, exceptions and history refer to profiles by ID.
 if(method=="settings.reorderProfiles") {
  if(!fields(p,{"order","expectedRevision"})||!p["order"].isArray()||p["order"].toArray().size()>64||!p["expectedRevision"].isString()) {reply(invalid(),{});return;}
  // Reorder only the accepted document it was read from; the save rechecks the file under its lock.
  if(p["expectedRevision"].toString()!=settings_.revision()) {reply({"config_conflict",putgd::strings::resident::local_server::settings_changed_elsewhere_reload_before(),{{"observedRevision",settings_.metadata()["observedRevision"]}}},{});return;}
  QJsonObject document;if(auto error=Settings::reorderProfiles(settings_.document(),p["order"].toArray(),document)) {reply(error,{});return;}
  if(document==settings_.document()) {reply({},{{"changed",false},{"metadata",settings_.metadata()}});return;}
  QPointer<LocalServer> guarded(this);settings_.saveAsync(document,p["expectedRevision"].toString(),[guarded,reply](Result result) {if(guarded)reply(result.error,{{"changed",true},{"metadata",guarded->settings_.metadata()}});});return;
 }
 if(method=="settings.importUploader") {
  if(!uploaderImport_) {reply({"import_unavailable",putgd::strings::resident::local_server::resident_cannot_import_an_uploader(),{}},{});return;}
  // put.gd wrote the keychain entry of an imported login too, so removing the destination deletes it (#3090).
  uploaderImport_(p,[guarded=QPointer<LocalServer>(this),reply=std::move(reply)](Error error,QJsonObject result) {
   if(!error&&guarded&&guarded->destinationStatus_&&!result["storedValues"].toArray().isEmpty()&&result["credentials"].toObject()["mode"]=="keychain")
    for(const auto& profile:guarded->settings_.document()["profiles"].toArray())if(profile.toObject()["id"]==result["profileId"])guarded->destinationStatus_->keychainWritten(profile.toObject()["credentials"].toObject()["reference"].toString());
   reply(error,result);
  });return;
 }
 if(method=="settings.importDevelopment") {
  if(!fields(p,{"expectedRevision"})||!p["expectedRevision"].isString()) {reply(invalid(),{});return;}
  QPointer<LocalServer> guarded(this);settings_.saveAsync(Settings::developmentTemplate(),p["expectedRevision"].toString(),[guarded,reply](Result result) {if(guarded)reply(result.error,guarded->settings_.metadata());});return;
 }
 if(method=="settings.validate") {if(!fields(p,{"document"})||!p["document"].isObject()) {reply(invalid(),{});return;}auto error=settings_.validateDocument(p["document"].toObject());reply(error,{{"valid",!error}});return;}
 // AppImage installs (#293 phase 3): only with confirm: true.
 if(method=="update.install"||method=="update.restart") {
  if(!updates_){reply({"update_check_unavailable",putgd::strings::resident::local_server::resident_does_not_check_updates(),{}},{});return;}
  if(method=="update.install")updates_->install(p,reply);else updates_->restart(p,reply);
  return;
 }
 if(!p.isEmpty()) {reply(invalid(),{});return;}
 if(method=="ui.snapshot"){
  QJsonObject snapshot{{"build",QJsonDocument::fromJson(buildManifestJson()).object()},{"residentEpoch",residentEpoch_},{"operationsReady",operations_.ready()},{"settings",QJsonObject{{"document",settings_.document()},{"metadata",settings_.metadata()}}},{"diagnostics",uiDiagnostics_?uiDiagnostics_():operations_.diagnostics()}};
  // Why the journal is unavailable, while it is: History shows this instead of a bare wait (#1576).
  if(!operations_.ready())snapshot["operationsError"]=operations_.notReadyError().toJson();
  // A changed generation tells an open window that a credential read or store ended (#600).
  if(setup_)snapshot["credentials"]=QJsonObject{{"generation",double(setup_->credentialGeneration())}};
  if(setup_)snapshot["shortenerStatus"]=setup_->shortenerStatus();
  if(setup_)snapshot["destinationCredentials"]=setup_->destinationCredentials();
  if(destinationStatus_)snapshot["destinationStatus"]=destinationStatus_->publicJson();
  // The error log's counts and revision (#1753): an open Error log page reloads when it changes.
  if(errorLog_)snapshot["errorLog"]=errorLog_->summary();
  // #2179: the page draft's revision and row count: History's Page draft (N) and an open composer follow it.
  if(pages_)snapshot["pageDraft"]=pages_->snapshot();
  reply({},snapshot);
 }
 else if(method=="ui.viewState"){if(uiViewState_)reply({},uiViewState_());else reply({"ui_unavailable",putgd::strings::resident::local_server::resident_has_no_interface_view(),{}},{});}
 // effectiveLimits: the resolved byte limits (null for none) and the disk that bounds imports.
 else if(method=="settings.get"){auto limits=settings_.snapshot().effectiveArtifactLimits();limits["disk"]=operations_.artifactDisk();QJsonObject result{{"document",settings_.document()},{"metadata",settings_.metadata()},{"effectiveLimits",limits}};if(setup_)result["shortenerStatus"]=setup_->shortenerStatus();if(destinationStatus_)result["destinationStatus"]=destinationStatus_->publicJson();reply({},result);}
 else if(method=="settings.developmentTemplate")reply({},{{"document",Settings::developmentTemplate()},{"explicitImportRequired",true}});
 else if(method=="settings.reload") {QPointer<LocalServer> guarded(this);settings_.reloadAsync([guarded,reply](Result result) {if(guarded)reply(result.error,guarded->settings_.metadata());});}
 else if(method=="capabilities")reply({},operations_.capabilities());
 else if(method=="desktop.setup")reply({},operations_.desktopSetup());
 else if(method=="desktop.setup.recheck")operations_.recheckDesktopSetup([reply](QJsonObject result){reply({},result);});
 else if(method=="diagnostics"){auto d=operations_.diagnostics();if(commandLineToolsDiagnostics_)if(const auto cli=commandLineToolsDiagnostics_();!cli.isEmpty())d["commandLineTools"]=cli;reply({},d);}
 // The daily update check (#293): its state, and a check now.
 else if(method=="update.status"){if(updates_)reply({},updates_->status());else reply({"update_check_unavailable",putgd::strings::resident::local_server::resident_does_not_check_updates(),{}},{});}
 else if(method=="update.check"){if(updates_)updates_->check(reply);else reply({"update_check_unavailable",putgd::strings::resident::local_server::resident_does_not_check_updates(),{}},{});}
 // Repository installs (#293 phase 2): the desktop's software updater.
 else if(method=="update.openSoftwareUpdates"){if(updates_)updates_->openSoftwareUpdates(reply);else reply({"update_check_unavailable",putgd::strings::resident::local_server::resident_does_not_check_updates(),{}},{});}
 else if(method=="history.clear")history_.clear(reply);
 else if(method=="cache.clear")operations_.cleanup(reply);
 // Removes every persistent log file and starts a new one (#74).
 else if(method=="logs.clear")operations_.background([reports=operations_.falseAlarmReports()](Error& error){
  // #2134: Clear logs removes the false-alarm reports too: they live beside the logs and hold screen content. They go
  // even when clearing the logs fails, and the answer says how both went.
  Error logsError;auto result=logging::clear(logsError);
  const auto removed=reports?reports->clear():FalseAlarmReports::Removed{};
  result["removedReports"]=removed.reports;result["removedReportBytes"]=double(removed.bytes);
  if(removed.reports)logging::info(logApp(),"False alarm reports cleared",{{"reports",removed.reports},{"bytes",double(removed.bytes)}});
  if(logsError){
   auto details=logsError.details;details["removedReports"]=removed.reports;details["removedReportBytes"]=double(removed.bytes);if(removed.left)details["reportsLeft"]=removed.left;
   const auto message=removed.left?putgd::strings::resident::local_server::reports_not_all_deleted_either(logsError.message):removed.reports>0?putgd::strings::resident::local_server::reports_deleted(removed.reports,logsError.message):logsError.message;
   error={logsError.code,message,details};
   return QJsonObject{};
  }
  // A report still there afterwards is said, never passed over: the logs are cleared, the reports are not all gone.
  if(removed.left){
   auto details=result;details["reportsLeft"]=removed.left;
   error={"false_alarm_clear_incomplete",removed.left<0?putgd::strings::resident::local_server::logs_cleared_but_the_alarm():putgd::strings::resident::local_server::report_folders_left(removed.left),details};
   logging::warning(logApp(),"False alarm reports not all cleared",{{"left",removed.left}});
   return QJsonObject{};
  }
  return result;},reply);
 // #2134: the saved false-alarm reports, without their contents.
 else if(method=="diagnostics.falseAlarms"){if(!p.isEmpty()){reply(invalid(),{});return;}auto* reports=operations_.falseAlarmReports();if(!reports){reply({"false_alarm_unavailable",putgd::strings::resident::local_server::reports_cant_be_saved_here(),{}},{});return;}operations_.background([reports](Error&){return reports->list();},reply);}
 else reply({"unknown_method",putgd::strings::resident::local_server::unknown_session_method(),{}},{});
}

// Which session methods are a person's actions whose errors belong in the error log, by
// the kind of action (#1753). Read-only calls (history.detail, delete.inspect, the
// inspect and list methods) and the windows' own drivers are left out.
void LocalServer::noteOutcome(const QString& method,const QJsonObject& p,Error& error) {
 if(!errorLog_)return;
 static const QHash<QString,QString> kinds{
  {"history.copyLink","copy"},{"history.copyLinks","copy"},{"history.forgetKey","history"},{"history.copyImage","copy"},{"history.qr","copy"},{"operation.copy","copy"},
  {"history.copyText","text_recognition"},{"text.recognize","text_recognition"},{"text.downloadModel","text_recognition"},{"text.deleteModel","text_recognition"},
  {"history.share","share_link"},{"history.revokeLink","share_link"},{"history.openLink","share_link"},
  {"history.unlockLinkCredentials","credentials"},{"history.unlockCredentials","credentials"},{"setup.unlockCredentials","credentials"},{"setup.storeCredentials","credentials"},{"setup.storeSharePassword","credentials"},{"setup.storeEncryptPassphrase","credentials"},{"setup.unlockEncryptPassphrase","credentials"},
  {"setup.testDestination","destination_test"},{"setup.connectAccount","destination_setup"},{"setup.createFolder","destination_setup"},{"setup.signOut","destination_setup"},{"setup.forgetCredentials","destination_setup"},{"setup.trustHostKey","destination_setup"},
  {"delete.prepare","deletion"},{"delete.confirm","deletion"},{"delete.retry","deletion"},{"delete.cancel","deletion"},
  {"operation.retry","upload"},{"page.share","upload"},{"operation.retryLocalSave","local_save"},{"operation.cancel","upload"},{"operation.encrypt","upload"},{"upload.files","upload"},
  {"recording.start","recording"},{"recording.stop","recording"},{"recording.upload","recording"},{"recording.saveCopy","recording"},
  {"diagnostics.bundle","diagnostics"},{"operation.reportFalseAlarm","diagnostics"},{"settings.save","settings_save"},{"settings.patch","settings_save"},{"settings.reorderProfiles","settings_save"},{"settings.importUploader","settings_save"},
  {"history.deleteShortLink","history"},{"history.clear","history"},{"history.forget","history"},{"cache.clear","history"},{"action.invoke",""}};
 if(!kinds.contains(method))return;
 // A diagnostics preview writes nothing; its refusal is the dialog's own message.
 if(method=="diagnostics.bundle"&&p["preview"].toBool())return;
 const auto kind=method=="action.invoke"?ErrorLog::kindForAction(p["action"].toString()):kinds.value(method);
 QString key;
 if(method.startsWith("history.")||method.startsWith("operation.")||method.startsWith("recording.")||method=="delete.retry"||method=="delete.cancel")key=p["id"].toString();
 else if(method=="delete.prepare"||method=="delete.confirm"){key=error.details.value("historyId").toString();if(key.isEmpty()&&p["ids"].toArray().size()==1)key=p["ids"].toArray().first().toString();}
 else if(method.startsWith("setup."))key=p["profileId"].toString();
 // Remove from History only takes a list; an entry names its one record.
 if(method=="history.forget")key=error.details.value("historyId").toString(p["ids"].toArray().size()==1?p["ids"].toArray().first().toString():QString());
 else if(method=="action.invoke")key=p["action"].toString();
 else if(method=="text.recognize")key=p["historyId"].toString(p["source"].toString());
 else if(method=="upload.files"||method=="page.share")key=p["profileId"].toString();
 // A settings save carries the whole document, so a later save that works says nothing about the
 // field an earlier one refused: those entries are never resolved here, only kept per field.
 const bool settings=method.startsWith("settings.");
 const auto subject=settings?"settings:"+error.details.value("field").toString(error.details.value("pointer").toString(error.details.value("path").toString())):method+':'+key;
 if(!error){if(!settings)errorLog_->resolve(subject,putgd::strings::resident::local_server::it_worked_when_tried_again());return;}
 if(!ErrorLog::userFacing(error))return;
 ErrorLog::Entry context;context.subject=subject;context.action=p["action"].toString();context.details={{"method",method}};
 if(method.startsWith("history.")||method=="delete.prepare"||method=="delete.confirm"||method=="history.copyText"){context.historyId=key;context.itemId=key;}
 if(method=="text.recognize"){context.historyId=p["historyId"].toString();context.itemId=context.historyId;}
 if(method.startsWith("operation.")||method.startsWith("recording.")){context.operationId=key;}
 if(method=="delete.retry"||method=="delete.cancel")context.deletionId=key;
 if(method.startsWith("setup.")||method=="upload.files"||method=="page.share")context.profileId=method.startsWith("setup.")?key:p["profileId"].toString();
 if(method=="history.unlockCredentials"||method=="history.unlockLinkCredentials")context.profileId=error.details.value("profileId").toString();
 if(const auto id=errorLog_->record(kind,error,context);!id.isEmpty())error.details["errorLogId"]=id;
}
// One of an entry's next steps, through the same session method its button stands for,
// so the step's own result (and any error it records) is what the caller gets.
void LocalServer::actOnError(const QJsonObject& entry,const QString& action,JsonReply reply) {
 const auto steps=entry["nextSteps"].toArray();
 if(!steps.contains(QJsonValue(action))){reply({"error_action_unavailable",putgd::strings::resident::local_server::error_log_entry_doesnt_offer(),{{"id",entry["id"]},{"nextSteps",steps}}},{});return;}
 const auto kind=entry["kind"].toString(),historyId=entry["historyId"].toString(),profileId=entry["profileId"].toString(),operationId=entry["operationId"].toString();
 const auto request=[session=socketPath()](const QString& method,const QJsonObject& params){return QJsonObject{{"schemaVersion",1},{"requestId","errors.act"},{"session",session},{"method",method},{"params",params}};};
 // Remove from History only (#1759): what History's deletion dialog offers for a removed destination,
 // refused as it is there: delete.prepare says whether the record may go, then history.forget takes it.
 if(action=="remove_from_history"){
  // Already gone (removed here or from History): answered without a preview that would log a new error.
  if(entry.contains("itemPresent")&&!entry["itemPresent"].toBool()){reply({"history_not_found",putgd::strings::resident::local_server::item_is_no_longer_in(),{{"historyId",historyId}}},{});return;}
  QPointer<LocalServer> guarded(this);const auto ids=QJsonArray{historyId};
  const auto answer=[id=entry["id"],reply](Error error,QJsonObject result){reply(error,{{"id",id},{"action","remove_from_history"},{"method","history.forget"},{"result",result}});};
  dispatch(request("delete.prepare",{{"ids",ids}}),[guarded,request,historyId,ids,answer](Error error,QJsonObject preview){
   if(error){answer(error,{});return;}
   const auto target=preview["targets"].toArray().first().toObject();
   if(!target["destinationRemoved"].toBool()){answer({"destination_not_removed",putgd::strings::resident::local_server::files_destination_is_back_in(),{{"historyId",historyId}}},{});return;}
   const auto retainedBy=target["retainedBy"].toString();
   if(!target["forgettable"].toBool()){answer({"history_record_retained",retainedBy=="sharing"?putgd::strings::resident::local_server::couldnt_remove_file_from_history():putgd::strings::resident::local_server::pending_delete_progress(),{{"historyId",historyId},{"retainedBy",retainedBy}}},{});return;}
   if(!guarded){answer({"error_log_unavailable",putgd::strings::resident::local_server::resident_keeps_no_error_log(),{}},{});return;}
   guarded->dispatch(request("history.forget",{{"ids",ids}}),[historyId,answer](Error error,QJsonObject result){
    if(!error&&result["removed"].toInt()<1)error={"history_record_retained",putgd::strings::resident::local_server::deletion_in_progress(),{{"historyId",historyId}}};
    answer(error,result);
   });
  });
  return;
 }
 // A deletion's Retry (#1773): when a newer deletion of the file took it over, retrying this one would skip the
 // file the entry names, so the step is refused and the newer deletion is retried from History.
 if(action=="retry"&&kind=="deletion"&&!historyId.isEmpty()){
  const auto deletionId=entry["deletionId"].toString();
  const auto answer=[id=entry["id"],reply](Error error,QJsonObject result){reply(error,{{"id",id},{"action","retry"},{"method","delete.retry"},{"result",result}});};
  dispatch(request("history.detail",{{"id",historyId}}),[this,guarded=QPointer<LocalServer>(this),request,historyId,deletionId,answer](Error error,QJsonObject record){
   const auto current=record["deleteOperationId"].toString();
   if(!error&&!current.isEmpty()&&current!=deletionId){answer({"delete_taken_over",putgd::strings::resident::local_server::a_newer_deletion_of_file(),{{"historyId",historyId},{"deleteOperationId",current}}},{});return;}
   if(!guarded){answer({"error_log_unavailable",putgd::strings::resident::local_server::resident_keeps_no_error_log(),{}},{});return;}
   dispatch(request("delete.retry",{{"id",deletionId}}),answer);
  });
  return;
 }
 QString method;QJsonObject params;
 if(action=="unlock_credentials"){
  // A failed upload has no receipt to unlock by (#3125). Its Retry uses the destination as it is now.
  const bool upload=(kind=="upload"||kind=="diagnostics")&&!profileId.isEmpty();
  if(!historyId.isEmpty()&&!upload){method="history.unlockCredentials";params={{"id",historyId}};}
  else{method="setup.unlockCredentials";params={{"profileId",profileId},{"expectedRevision",settings_.revision()}};}
 }
 else if(action=="retry"){
  if(kind=="deletion"){method="delete.retry";params={{"id",entry["deletionId"]}};}
  else if(kind=="destination_test"){method="setup.testDestination";params={{"profileId",profileId},{"expectedRevision",settings_.revision()}};}
  else if(kind=="copy"){method="operation.copy";params={{"id",operationId}};}
  else if(kind=="local_save"){method="operation.retryLocalSave";params={{"id",operationId}};}
  else{method="operation.retry";params={{"id",operationId}};}
 }
 else{method="diagnostics.bundle";params={{"operation",operationId}};}
 dispatch(request(method,params),[method,action,id=entry["id"],reply=std::move(reply)](Error error,QJsonObject result){reply(error,{{"id",id},{"action",action},{"method",method},{"result",result}});});
}
}
